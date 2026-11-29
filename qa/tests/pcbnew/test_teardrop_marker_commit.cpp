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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_commit.h>
#include <drc/drc_item.h>
#include <pcb_marker.h>
#include <zone.h>
#include <settings/settings_manager.h>
#include <teardrop/teardrop.h>
#include <tool/tool_manager.h>

#include <set>


// The DRC dialog pushes markers through a board editor commit, and a marker on a teardrop's
// copper layer must not retire and rebuild it
BOOST_AUTO_TEST_CASE( DrcMarkerLeavesTeardropsAlone )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "teardrop_qfn_thermal_pad_zone", board );
    KI_TEST::FillZones( board.get() );
    board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    BOARD_COMMIT     teardropCommit( &toolMgr, false, false );
    TEARDROP_MANAGER teardropMgr( board.get(), &toolMgr );

    teardropMgr.UpdateTeardrops( teardropCommit, nullptr, nullptr, true );
    teardropCommit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    // As after a refill, so each teardrop knows the copper it anchors on
    board->BuildConnectivity();

    std::set<ZONE*> before;
    ZONE*           target = nullptr;

    for( ZONE* zone : board->Zones() )
    {
        if( !zone->IsTeardropArea() )
            continue;

        before.insert( zone );

        if( !target && zone->IsOnCopperLayer() )
            target = zone;
    }

    BOOST_REQUIRE( target );

    BOARD_COMMIT drcCommit( &toolMgr, true, false );

    drcCommit.Add( new PCB_MARKER( DRC_ITEM::Create( DRCE_CLEARANCE ), target->GetBoundingBox().GetCenter(),
                                   target->GetFirstLayer() ) );
    drcCommit.Push( wxT( "DRC" ), SKIP_UNDO | SKIP_SET_DIRTY );

    std::set<ZONE*> after;

    for( ZONE* zone : board->Zones() )
    {
        if( zone->IsTeardropArea() )
            after.insert( zone );
    }

    BOOST_CHECK( after == before );
}
