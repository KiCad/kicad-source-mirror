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

#include <algorithm>
#include <board.h>
#include <connectivity/connectivity_data.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_io/pads/pcb_io_pads.h>
#include <pcb_track.h>
#include <zone.h>
#include <zone_filler.h>

// Filled PADS copper must connect a pad in a narrow neck to the via without thermal relief
// https://gitlab.com/kicad/code/kicad/-/work_items/25474

BOOST_AUTO_TEST_SUITE( Issue25474 )


BOOST_AUTO_TEST_CASE( PadsCopperShapeConnectsPad )
{
    PCB_IO_PADS plugin;

    std::unique_ptr<BOARD> board =
            plugin.LoadBoard( KI_TEST::GetPcbnewTestDataDir() + "issue25474/260806.asc", nullptr, nullptr );
    BOOST_REQUIRE( board );

    FOOTPRINT* fp = board->FindFootprintByReference( wxT( "C61" ) );
    BOOST_REQUIRE( fp );

    PAD* pad = fp->FindPadByNumber( wxT( "2" ) );
    BOOST_REQUIRE( pad );

    PCB_VIA* via = nullptr;

    for( PCB_TRACK* track : board->Tracks() )
    {
        if( track->Type() == PCB_VIA_T
            && track->GetPosition() == VECTOR2I( pcbIUScale.mmToIU( -26 ), pcbIUScale.mmToIU( -14.5 ) ) )
        {
            via = static_cast<PCB_VIA*>( track );
        }
    }

    BOOST_REQUIRE( via );

    ZONE_FILLER filler( board.get(), nullptr );
    filler.Fill( board->Zones() );
    board->BuildConnectivity();

    std::vector<BOARD_CONNECTED_ITEM*> connected = board->GetConnectivity()->GetConnectedItems( pad );

    BOOST_CHECK( std::find( connected.begin(), connected.end(), via ) != connected.end() );
}


BOOST_AUTO_TEST_SUITE_END()
