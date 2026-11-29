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
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file test_teardrop_uuid.cpp
 * Test that deterministic UUID generation works correctly for teardrop scenarios.
 * The core KIID::Combine function is tested in test_kiid.cpp. These tests verify
 * the expected behavior when combining track and pad UUIDs as used by teardrops.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <kiid.h>
#include <pcb_io/kicad_sexpr/pcb_io_kicad_sexpr.h>
#include <settings/settings_manager.h>
#include <zone.h>

#include <algorithm>
#include <set>


BOOST_AUTO_TEST_SUITE( TeardropUUID )


BOOST_AUTO_TEST_CASE( CombineTrackAndPadUuids )
{
    // Simulate the teardrop UUID generation: combine track and pad UUIDs
    KIID trackUuid;
    KIID padUuid;

    KIID teardropUuid = KIID::Combine( trackUuid, padUuid );

    // The combined UUID should be different from both inputs
    BOOST_CHECK( teardropUuid != trackUuid );
    BOOST_CHECK( teardropUuid != padUuid );

    // The same inputs should always produce the same output
    KIID teardropUuid2 = KIID::Combine( trackUuid, padUuid );
    BOOST_CHECK_EQUAL( teardropUuid.AsString(), teardropUuid2.AsString() );
}


BOOST_AUTO_TEST_CASE( MaskUuidIsIncrementedFromTeardropUuid )
{
    // Teardrop masks use the combined UUID, then increment to differentiate
    KIID trackUuid;
    KIID padUuid;

    KIID teardropUuid = KIID::Combine( trackUuid, padUuid );

    KIID maskUuid = KIID::Combine( trackUuid, padUuid );
    maskUuid.Increment();

    // The mask UUID should be different from the teardrop UUID
    BOOST_CHECK( maskUuid != teardropUuid );

    // Both should be deterministic
    KIID teardropUuid2 = KIID::Combine( trackUuid, padUuid );
    KIID maskUuid2 = KIID::Combine( trackUuid, padUuid );
    maskUuid2.Increment();

    BOOST_CHECK_EQUAL( teardropUuid.AsString(), teardropUuid2.AsString() );
    BOOST_CHECK_EQUAL( maskUuid.AsString(), maskUuid2.AsString() );
}


BOOST_AUTO_TEST_CASE( DifferentTracksProduceDifferentTeardropUuids )
{
    // Two tracks connecting to the same pad should produce different teardrop UUIDs
    KIID track1Uuid;
    KIID track2Uuid;
    KIID padUuid;

    KIID teardrop1Uuid = KIID::Combine( track1Uuid, padUuid );
    KIID teardrop2Uuid = KIID::Combine( track2Uuid, padUuid );

    // Different tracks should produce different teardrops
    BOOST_CHECK( teardrop1Uuid != teardrop2Uuid );

    // Each should still be deterministic
    KIID teardrop1Uuid2 = KIID::Combine( track1Uuid, padUuid );
    KIID teardrop2Uuid2 = KIID::Combine( track2Uuid, padUuid );

    BOOST_CHECK_EQUAL( teardrop1Uuid.AsString(), teardrop1Uuid2.AsString() );
    BOOST_CHECK_EQUAL( teardrop2Uuid.AsString(), teardrop2Uuid2.AsString() );
}


BOOST_AUTO_TEST_CASE( StableAcrossRegenerations )
{
    // Simulates regenerating teardrops: same track+pad should always give same UUID
    KIID trackUuid( "12345678-1234-1234-1234-123456789012" );
    KIID padUuid( "abcdef01-abcd-abcd-abcd-abcdef012345" );

    // First generation
    KIID teardropUuid1 = KIID::Combine( trackUuid, padUuid );

    // Simulate regeneration by computing again
    KIID teardropUuid2 = KIID::Combine( trackUuid, padUuid );

    // Should be identical
    BOOST_CHECK_EQUAL( teardropUuid1.AsString(), teardropUuid2.AsString() );
}


BOOST_AUTO_TEST_CASE( LoadedTeardropsKeepTheirUuids )
{
    // The file omits teardrop UUIDs, so each load has to derive the same ones
    auto teardropIds =
            []()
            {
                SETTINGS_MANAGER       settingsManager;
                std::unique_ptr<BOARD> board;
                std::set<KIID>         ids;
                size_t                 count = 0;

                KI_TEST::LoadBoard( settingsManager, "issue25580", board );

                for( ZONE* zone : board->Zones() )
                {
                    if( zone->IsTeardropArea() )
                    {
                        ids.insert( zone->m_Uuid );
                        count++;
                    }
                }

                BOOST_CHECK_EQUAL( ids.size(), count );
                return ids;
            };

    std::set<KIID> first = teardropIds();

    BOOST_REQUIRE( !first.empty() );
    BOOST_CHECK( teardropIds() == first );
}


BOOST_AUTO_TEST_CASE( TeardropSaveOrderIgnoresUuids )
{
    // A refill gives each teardrop another UUID, which must not reorder the saved file
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue25580", board );

    auto save =
            [&]()
            {
                STRING_FORMATTER   formatter;
                PCB_IO_KICAD_SEXPR io;

                io.SetOutputFormatter( &formatter );
                io.Format( board.get() );
                return formatter.GetString();
            };

    std::string        before = save();
    std::vector<ZONE*> teardrops;

    for( ZONE* zone : board->Zones() )
    {
        if( zone->IsTeardropArea() )
            teardrops.push_back( zone );
    }

    BOOST_REQUIRE_GT( teardrops.size(), 1 );

    std::sort( teardrops.begin(), teardrops.end(),
               []( const ZONE* aLhs, const ZONE* aRhs )
               {
                   return aLhs->m_Uuid < aRhs->m_Uuid;
               } );

    // Reverse the UUID order, so sorting by UUID would reverse the teardrops too
    for( size_t ii = 0; ii < teardrops.size(); ++ii )
    {
        teardrops[ii]->SetUuidDirect(
                KIID( wxString::Format( wxS( "00000000-0000-0000-0000-%012zu" ), teardrops.size() - ii ) ) );
    }

    BOOST_CHECK( save() == before );
}


BOOST_AUTO_TEST_SUITE_END()
