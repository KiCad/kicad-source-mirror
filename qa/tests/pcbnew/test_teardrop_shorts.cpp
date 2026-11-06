/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, you may find one here:
 * http://www.gnu.org/licenses/old-licenses/gpl-2.0.html
 * or you may search the http://www.gnu.org website for the version 2 license,
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_track.h>
#include <zone.h>
#include <zone_filler.h>
#include <settings/settings_manager.h>
#include <geometry/shape_poly_set.h>
#include <teardrop/teardrop.h>
#include <tool/tool_manager.h>
#include <connectivity/connectivity_data.h>

#include <algorithm>

#include <map>
#include <set>
#include <vector>


/**
 * The U2 corner of demos/royalblue54L_feather.  The QFN's 3.6 mm exposed pad is held by the GND
 * pour through thermal spokes so it wants no teardrop, but its centre falls in the thermal gap
 * punched for the via underneath it, where the fill reads as absent.
 */
BOOST_AUTO_TEST_CASE( NoTeardropOnZoneConnectedThermalPad )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "teardrop_qfn_thermal_pad_zone", board );
    KI_TEST::FillZones( board.get() );
    board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT     commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( board.get(), &toolMgr );

    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    PAD* exposedPad = nullptr;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            // The footprint splits the exposed pad into eleven sub-pads all numbered 33.
            if( footprint->GetReference() == wxT( "U2" ) && pad->GetNumber() == wxT( "33" )
                && pad->GetSize( F_Cu ).x > pcbIUScale.mmToIU( 3.0 ) )
            {
                exposedPad = pad;
            }
        }
    }

    BOOST_REQUIRE( exposedPad );

    SHAPE_POLY_SET padPoly;
    int            teardropsOnPad = 0;

    exposedPad->TransformShapeToPolygon( padPoly, F_Cu, 0,
                                         board->GetDesignSettings().m_MaxError, ERROR_INSIDE );

    for( ZONE* zone : board->Zones() )
    {
        if( !zone->IsTeardropArea() || zone->GetFirstLayer() != F_Cu )
            continue;

        SHAPE_POLY_SET overlap = *zone->Outline();
        overlap.BooleanIntersection( padPoly );

        if( !overlap.IsEmpty() )
            teardropsOnPad++;
    }

    BOOST_CHECK_EQUAL( teardropsOnPad, 0 );
}


// A board refilled from no fill must end with the teardrops a refill from its own fill gives
BOOST_AUTO_TEST_CASE( TeardropsIgnorePreviousFill )
{
    // As ZONE_FILLER_TOOL::FillAllZones, which the QA build mocks, or as it was before the prune
    auto fillAll =
            []( BOARD* aBoard, bool aDefer )
            {
                TOOL_MANAGER toolMgr;
                toolMgr.SetEnvironment( aBoard, nullptr, nullptr, nullptr, nullptr );

                KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
                toolMgr.RegisterTool( dummyTool );

                BOARD_COMMIT     commit( dummyTool );
                TEARDROP_MANAGER teardropMgr( aBoard, &toolMgr );

                teardropMgr.SetDeferZoneTest( aDefer );
                teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

                ZONE_FILLER filler( aBoard, &commit );
                BOOST_REQUIRE( filler.Fill( aBoard->Zones() ) );

                teardropMgr.PruneTeardropsInZones( commit );

                commit.Push( wxT( "Fill" ), SKIP_UNDO | SKIP_SET_DIRTY | ZONE_FILL_OP | SKIP_CONNECTIVITY );

                std::set<std::vector<std::pair<int, int>>> teardrops;

                for( ZONE* zone : aBoard->Zones() )
                {
                    if( !zone->IsTeardropArea() || !IsCopperLayer( zone->GetFirstLayer() ) )
                        continue;

                    std::vector<std::pair<int, int>> pts;

                    for( const VECTOR2I& pt : zone->Outline()->COutline( 0 ).CPoints() )
                        pts.emplace_back( pt.x, pt.y );

                    teardrops.insert( pts );
                }

                return teardrops;
            };

    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    // Saved unfilled, so the first refill finds no fill on the exposed pad's pour
    KI_TEST::LoadBoard( settingsManager, "teardrop_qfn_thermal_pad_zone", board );
    auto fromEmpty = fillAll( board.get(), true );

    // A current fill was always judged right, so it is the reference
    KI_TEST::LoadBoard( settingsManager, "teardrop_qfn_thermal_pad_zone", board );
    KI_TEST::FillZones( board.get() );
    auto reference = fillAll( board.get(), false );

    BOOST_CHECK( !reference.empty() );
    BOOST_CHECK_EQUAL( fromEmpty.size(), reference.size() );
    BOOST_CHECK( fromEmpty == reference );
}


// Teardrops of different nets fit around each other, so the result must not follow the order
// the tracks were added in
BOOST_AUTO_TEST_CASE( TeardropsIgnoreTrackOrder )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue11814", board );
    board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    auto rebuild =
            [&]()
            {
                BOARD_COMMIT     commit( &toolMgr, false, false );
                TEARDROP_MANAGER teardropMgr( board.get(), &toolMgr );

                teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );
                commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

                std::map<KIID, std::vector<VECTOR2I>> outlines;

                for( ZONE* zone : board->Zones() )
                {
                    if( zone->IsTeardropArea() && zone->Outline()->OutlineCount() > 0 )
                        outlines[zone->m_Uuid] = zone->Outline()->COutline( 0 ).CPoints();
                }

                return outlines;
            };

    std::map<KIID, std::vector<VECTOR2I>> before = rebuild();
    BOOST_REQUIRE( !before.empty() );

    std::vector<PCB_TRACK*> tracks( board->Tracks().begin(), board->Tracks().end() );

    for( PCB_TRACK* track : tracks )
        board->Remove( track );

    for( auto it = tracks.rbegin(); it != tracks.rend(); ++it )
        board->Add( *it, ADD_MODE::APPEND );

    board->BuildConnectivity();

    BOOST_CHECK( rebuild() == before );
}


BOOST_AUTO_TEST_CASE( CommitReportsTeardropSideEffects )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "teardrop_spike", board );
    board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );
    toolMgr.RegisterTool( new KI_TEST::DUMMY_TOOL() );

    auto countTeardrops =
            [&]()
            {
                return std::count_if( board->Zones().begin(), board->Zones().end(),
                                      []( ZONE* aZone )
                                      {
                                          return aZone->IsTeardropArea();
                                      } );
            };

    PCB_TRACK* track = nullptr;

    for( PCB_TRACK* candidate : board->Tracks() )
    {
        std::vector<PAD*>     pads;
        std::vector<PCB_VIA*> vias;

        if( candidate->Type() == PCB_TRACE_T )
            board->GetConnectivity()->GetConnectedPadsAndVias( candidate, &pads, &vias );

        if( !pads.empty() || !vias.empty() )
            track = candidate;
    }

    BOOST_REQUIRE( track );

    const auto teardropCount = countTeardrops();
    BOOST_REQUIRE( teardropCount > 0 );

    // Touching the track refits its teardrops, which the router must resync for
    {
        BOARD_COMMIT commit( &toolMgr, true, false );
        commit.Modify( track );
        commit.Push( wxT( "Touch track" ), SKIP_UNDO );

        BOOST_CHECK( commit.PushStagedSideEffects() );
        BOOST_CHECK( countTeardrops() > 0 );
    }

    for( PCB_TRACK* item : board->Tracks() )
        item->GetTeardropParams().m_Enabled = false;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
            pad->GetTeardropParams().m_Enabled = false;
    }

    for( ZONE* zone : std::vector<ZONE*>( board->Zones().begin(), board->Zones().end() ) )
    {
        if( zone->IsTeardropArea() )
        {
            board->Remove( zone );
            delete zone;
        }
    }

    board->BuildConnectivity();

    {
        BOARD_COMMIT commit( &toolMgr, true, false );
        commit.Modify( track );
        commit.Push( wxT( "Touch track" ), SKIP_UNDO );

        BOOST_CHECK( !commit.PushStagedSideEffects() );
    }
}


BOOST_AUTO_TEST_CASE( TeardropsIgnoreReferenceImageOnCopperLayer )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, wxT( "issue25955/issue25955" ), board );
    board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT     commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( board.get(), &toolMgr );

    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    int teardrops = 0;

    for( ZONE* zone : board->Zones() )
    {
        if( zone->IsTeardropArea() )
            teardrops++;
    }

    BOOST_CHECK_GT( teardrops, 0 );
}
