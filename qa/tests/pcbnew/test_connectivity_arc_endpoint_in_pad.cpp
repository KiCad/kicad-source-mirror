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
#include <connectivity/connectivity_data.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_track.h>
#include <settings/settings_manager.h>

#include <core/kicad_algo.h>
#include <geometry/shape.h>

/*
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25395
 *
 * The board is the one attached to the issue, a single rectangular SMD pad at the origin
 * and one arc track ending at the pad centre.  DRC reported the two as unconnected.
 */

struct ARC_ENDPOINT_IN_PAD_FIXTURE
{
    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};


BOOST_FIXTURE_TEST_CASE( ArcEndingInsidePadIsConnected, ARC_ENDPOINT_IN_PAD_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "arc_endpoint_in_pad", m_board );

    BOOST_REQUIRE_EQUAL( m_board->Footprints().size(), 1 );
    BOOST_REQUIRE_EQUAL( m_board->Footprints().front()->Pads().size(), 1 );
    BOOST_REQUIRE_EQUAL( m_board->Tracks().size(), 1 );

    PAD*       pad = m_board->Footprints().front()->Pads().front();
    PCB_TRACK* track = m_board->Tracks().front();

    BOOST_REQUIRE( track->Type() == PCB_ARC_T );

    PCB_ARC* arc = static_cast<PCB_ARC*>( track );

    BOOST_REQUIRE_EQUAL( pad->GetNetCode(), arc->GetNetCode() );

    // Guard against a vacuous pass, the arc must really cross into the pad and end inside it
    std::shared_ptr<SHAPE> padShape = pad->GetEffectiveShape( F_Cu );

    BOOST_REQUIRE( padShape->Collide( arc->GetEnd(), 0 ) );
    BOOST_REQUIRE( !padShape->Collide( arc->GetStart(), 0 ) );

    m_board->BuildConnectivity();

    std::shared_ptr<CONNECTIVITY_DATA> connectivity = m_board->GetConnectivity();

    std::vector<BOARD_CONNECTED_ITEM*> connected = connectivity->GetConnectedItems( pad );

    BOOST_CHECK_MESSAGE( alg::contains( connected, arc ),
                         "arc ending inside the pad is not in the pad's cluster" );

    BOOST_CHECK_EQUAL( connectivity->GetUnconnectedCount( false ), 0 );
}
