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
#include <pcbnew_utils/board_file_utils.h>

#include <footprint.h>
#include <pad.h>
#include <pcb_shape.h>

BOOST_AUTO_TEST_SUITE( Issue26015 )


BOOST_AUTO_TEST_CASE( RoundRectPadRoundTripsThroughPadEditMode )
{
    std::unique_ptr<FOOTPRINT> footprint = KI_TEST::ReadFootprintFromFile(
            KI_TEST::GetPcbnewTestDataDir() + "issue26015/Untitled.kicad_mod", wxS( "Untitled" ) );
    BOOST_REQUIRE( footprint );

    PAD*                    pad = footprint->Pads().front();
    std::vector<PCB_SHAPE*> exploded = pad->Explode( ARC_HIGH_DEF );

    BOOST_REQUIRE_EQUAL( exploded.size(), 1u );
    BOOST_CHECK( exploded[0]->GetShape() == SHAPE_T::POLY );

    footprint->Add( exploded[0] );

    std::vector<PCB_SHAPE*> merged = pad->Recombine( false, ARC_HIGH_DEF );

    BOOST_REQUIRE_EQUAL( merged.size(), 1u );
    BOOST_CHECK( pad->GetShape( F_Cu ) == PAD_SHAPE::ROUNDRECT );
    BOOST_CHECK_EQUAL( pad->GetSize( F_Cu ), VECTOR2I( pcbIUScale.mmToIU( 2.54 ), pcbIUScale.mmToIU( 1.27 ) ) );
}


BOOST_AUTO_TEST_SUITE_END()
