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
#include <pcb_io/pads/pcb_io_pads.h>
#include <zone.h>
#include <zone_filler.h>

// A PADS pour floods around static copper and must not take its area on refill
// https://gitlab.com/kicad/code/kicad/-/issues/26399

BOOST_AUTO_TEST_SUITE( Issue26399 )


BOOST_AUTO_TEST_CASE( PadsStaticCopperSurvivesRefill )
{
    PCB_IO_PADS plugin;

    std::unique_ptr<BOARD> board =
            plugin.LoadBoard( KI_TEST::GetPcbnewTestDataDir() + "plugins/pads/issue23856.asc", nullptr, nullptr );
    BOOST_REQUIRE( board );

    ZONE_FILLER filler( board.get(), nullptr );
    filler.Fill( board->Zones() );

    int copperShapes = 0;

    for( ZONE* zone : board->Zones() )
    {
        // The two B.Cu copper rectangles that lie under a pour, 153 x 297 and 189 x 303 mil
        BOX2I bbox = zone->GetBoundingBox();
        int   width = pcbIUScale.IUToMils( bbox.GetWidth() );

        if( zone->GetLayer() != B_Cu || ( width != 153 && width != 189 ) )
            continue;

        copperShapes++;
        zone->CalculateFilledArea();

        double outlineArea = zone->Outline()->Area();

        BOOST_CHECK_GT( zone->GetFilledArea(), 0.9 * outlineArea );
    }

    BOOST_CHECK_EQUAL( copperShapes, 2 );
}


BOOST_AUTO_TEST_SUITE_END()
