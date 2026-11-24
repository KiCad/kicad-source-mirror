/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <mdw/client/mdw_event_notice.h>
#include <mdw/client/mdw_op.h>
#include <mdw/mdw_event_bus.h>
#include <mdw/mdw_event_ingress.h>

#include <api/workspace/workspace_types.pb.h>

#include <condition_variable>
#include <mutex>


namespace
{

const wxString PROJECT = wxS( "git:/srv/mdw/amp-board.git" );


MDW_EVENT eventOf( MDW_EVENT_TYPE aType, const wxString& aItem )
{
    MDW_EVENT event;
    event.type = aType;
    event.source = PROJECT;
    event.item_id = aItem;
    event.path_hint = wxS( "amp-board.kicad_pro" );
    return event;
}


/// An ITEM_UNLOCKED event for a lock that was aMine, removed by aBy for aReason
MDW_EVENT releaseOf( const wxString& aItem, bool aMine, const wxString& aBy, bool aByMe,
                     const wxString& aReason = wxString(), bool aAdvisory = true )
{
    MDW_EVENT event = eventOf( MDW_EVENT_TYPE::ITEM_UNLOCKED, aItem );
    event.lock = MDW_LOCK_INFO();
    event.lock->is_locked = true;
    event.lock->locked_by_me = aMine;
    event.lock->advisory = aAdvisory;
    event.release = MDW_LOCK_RELEASE{ aBy, aByMe, aReason };
    return event;
}

} // namespace


BOOST_AUTO_TEST_SUITE( MdwEventNotices )


// A claim is state the pill and tree show live, so only losing my own claim is news
BOOST_AUTO_TEST_CASE( ClaimEventsReachTheBellOnlyWhenMyClaimWasReleased )
{
    // Another user's claim is not actionable
    MDW_EVENT locked = eventOf( MDW_EVENT_TYPE::ITEM_LOCKED, wxS( "amp-board.kicad_pro" ) );
    locked.client_identity = wxS( "Dave" );
    BOOST_CHECK( !MdwEventNotice( locked, PROJECT ) );

    // Neither is a release of someone else's claim
    MDW_EVENT theirs = releaseOf( wxS( "amp-board.kicad_pro" ), false, wxS( "Dave" ), false );
    BOOST_CHECK( !MdwEventNotice( theirs, PROJECT ) );

    // Bob breaking my claim is
    MDW_EVENT mine = releaseOf( wxS( "amp-board.kicad_pro" ), true, wxS( "Bob" ), false,
                                wxS( "needs the board for the rev B respin" ) );
    mine.path_hint = wxS( "https://bob:qa-secret@cad.example/amp-board.kicad_pro" );

    std::optional<MDW_NOTICE> notice = MdwEventNotice( mine, PROJECT );

    BOOST_REQUIRE( notice );
    BOOST_CHECK( notice->message.Contains( wxS( "Bob" ) ) );
    BOOST_CHECK( notice->message.Contains( wxS( "rev B respin" ) ) );
    BOOST_CHECK( !notice->message.Contains( wxS( "qa-secret" ) ) );

    // Releasing my own claim from my other client is not
    MDW_EVENT myOwn = releaseOf( wxS( "amp-board.kicad_pro" ), true, wxS( "Alice Adams" ), true );
    BOOST_CHECK( !MdwEventNotice( myOwn, PROJECT ) );

    // An Odoo check out that vanished names nobody, since Odoo cannot say who cleared it
    MDW_EVENT gone = releaseOf( wxS( "amp-board.kicad_sch" ), true, wxString(), false, wxString(), false );

    std::optional<MDW_NOTICE> lost = MdwEventNotice( gone, PROJECT );

    BOOST_REQUIRE( lost );
    BOOST_CHECK( lost->message.Contains( wxS( "no longer held" ) ) );
}


// One item holds one notice, so a newer event replaces the older one instead of piling up beside it
BOOST_AUTO_TEST_CASE( OneItemSharesOneNoticeKey )
{
    MDW_EVENT checkedIn = eventOf( MDW_EVENT_TYPE::REVISION_CHECKED_IN, wxS( "amp-board.kicad_pro" ) );
    MDW_EVENT released = releaseOf( wxS( "amp-board.kicad_pro" ), true, wxS( "Bob" ), false );
    MDW_EVENT lifecycle = eventOf( MDW_EVENT_TYPE::LIFECYCLE_CATEGORY_CHANGED, wxS( "amp-board.kicad_pro" ) );
    MDW_EVENT other = eventOf( MDW_EVENT_TYPE::REVISION_CHECKED_IN, wxS( "psu.kicad_pro" ) );

    std::optional<MDW_NOTICE> a = MdwEventNotice( checkedIn, PROJECT );
    std::optional<MDW_NOTICE> b = MdwEventNotice( released, PROJECT );
    std::optional<MDW_NOTICE> c = MdwEventNotice( lifecycle, PROJECT );
    std::optional<MDW_NOTICE> d = MdwEventNotice( other, PROJECT );

    BOOST_REQUIRE( a && b && c && d );
    BOOST_CHECK( a->key.StartsWith( wxS( "mdw-" ) ) );
    BOOST_CHECK_EQUAL( a->key, b->key );
    BOOST_CHECK_EQUAL( a->key, c->key );
    BOOST_CHECK( a->key != d->key );

    checkedIn.from_this_client = true;
    BOOST_CHECK( !MdwEventNotice( checkedIn, PROJECT ) );
}


// Who checked in and where both come from the backend, so neither may show a credential
BOOST_AUTO_TEST_CASE( CheckInNoticeIsScrubbed )
{
    MDW_EVENT checkedIn = eventOf( MDW_EVENT_TYPE::REVISION_CHECKED_IN, wxS( "amp-board.kicad_pro" ) );
    checkedIn.client_identity = wxS( "https://dave:qa-secret@cad.example/u" );
    checkedIn.path_hint = wxS( "https://bob:qa-token@cad.example/amp-board.kicad_pro" );

    std::optional<MDW_NOTICE> notice = MdwEventNotice( checkedIn, PROJECT );

    BOOST_REQUIRE( notice );
    BOOST_CHECK( !notice->message.Contains( wxS( "qa-secret" ) ) );
    BOOST_CHECK( !notice->message.Contains( wxS( "qa-token" ) ) );
}


// A phase no translation names is the backend's own text, so it must not show a credential
BOOST_AUTO_TEST_CASE( ProgressPhaseIsScrubbed )
{
    MDW_PROGRESS progress;
    progress.phase = wxS( "Fetching https://dave:qa-secret@cad.example/acme.git" );

    BOOST_CHECK( !MdwProgressText( progress ).Contains( wxS( "qa-secret" ) ) );
}


// A team library is never the project's source, yet its holder must still hear that a claim was released
BOOST_AUTO_TEST_CASE( LibraryEventsReachTheBellOnlyForMyReleasedClaim )
{
    MDW_EVENT released = releaseOf( wxS( "passives.kicad_sym#R_TEST" ), true, wxS( "Bob" ), false,
                                    wxS( "needs R_TEST for the board review" ) );
    released.source = wxS( "git:/srv/mdw/acme-library.git" );
    released.path_hint = wxS( "passives.kicad_sym#R_TEST" );

    MDW_EVENT checkedIn = released;
    checkedIn.type = MDW_EVENT_TYPE::REVISION_CHECKED_IN;

    for( const wxString& project : { PROJECT, wxString() } )
    {
        std::optional<MDW_NOTICE> notice = MdwEventNotice( released, project );

        BOOST_REQUIRE( notice );
        BOOST_CHECK( notice->message.Contains( wxS( "board review" ) ) );
        BOOST_CHECK( !MdwEventNotice( checkedIn, project ) );
    }
}


BOOST_AUTO_TEST_CASE( UnreadableEventHoldsItsPlaceInTheSequence )
{
    MDW_EVENT_BUS               bus;
    std::mutex                  mutex;
    std::condition_variable     arrived;
    std::vector<MDW_EVENT_TYPE> seen;
    bool                        done = false;

    MDW_SUBSCRIPTION subscription = bus.Subscribe(
            [&]( const MDW_EVENT& aEvent )
            {
                std::lock_guard<std::mutex> lock( mutex );

                if( aEvent.item_id == wxS( "end" ) )
                    done = true;
                else
                    seen.push_back( aEvent.type );

                arrived.notify_all();
            } );

    auto publish = [&]( const char* aWorkspace, uint64_t aSeq, kiapi::workspace::EventType aType )
    {
        kiapi::workspace::EventEnvelope envelope;
        envelope.set_type( aType );
        envelope.set_workspace_id( aWorkspace );
        envelope.set_seq( aSeq );

        std::optional<MDW_EVENT> event = MdwEventFromWire( envelope );

        BOOST_REQUIRE( event );
        bus.PublishFromBackend( *event );
    };

    const auto unknown = static_cast<kiapi::workspace::EventType>( 99 );

    publish( "a", 1, kiapi::workspace::ET_ITEM_LOCKED );
    publish( "a", 2, unknown );
    publish( "a", 3, kiapi::workspace::ET_ITEM_UNLOCKED );
    publish( "b", 1, unknown );
    publish( "b", 3, kiapi::workspace::ET_ITEM_LOCKED );

    MDW_EVENT end;
    end.item_id = wxS( "end" );
    bus.Publish( end );

    std::unique_lock<std::mutex> lock( mutex );

    BOOST_REQUIRE( arrived.wait_for( lock, std::chrono::seconds( 10 ),
                                     [&]()
                                     {
                                         return done;
                                     } ) );

    const std::vector<MDW_EVENT_TYPE> expected = { MDW_EVENT_TYPE::ITEM_LOCKED, MDW_EVENT_TYPE::ITEM_UNLOCKED,
                                                   MDW_EVENT_TYPE::ITEM_LOCKED,
                                                   MDW_EVENT_TYPE::WORKSPACE_RECONNECTED };

    BOOST_CHECK( seen == expected );
}


BOOST_AUTO_TEST_SUITE_END()
