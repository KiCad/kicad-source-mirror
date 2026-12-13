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

#include <map>
#include <memory>
#include <vector>

#include <board.h>
#include <pcb_shape.h>
#include <pcbnew_utils/board_file_utils.h>
#include <constraints/board_constraint_adapter.h>

BOOST_AUTO_TEST_SUITE( ConstraintMirror )


// Mirroring swaps arc start and end so their constraint anchors must follow
BOOST_AUTO_TEST_CASE( MirrorKeepsArcShape )
{
    std::unique_ptr<BOARD> board = KI_TEST::RequireBoardFromPcbnewQAData( "issue25626/constraints.kicad_pcb" );

    std::vector<PCB_SHAPE*> shapes;
    std::map<KIID, int>     chord;
    std::map<KIID, int>     radius;
    BOX2I                   bbox;

    for( BOARD_ITEM* item : board->Drawings() )
    {
        bbox.Merge( item->GetBoundingBox() );

        if( item->Type() != PCB_SHAPE_T )
            continue;

        PCB_SHAPE* shape = static_cast<PCB_SHAPE*>( item );
        shapes.push_back( shape );

        if( shape->GetShape() == SHAPE_T::ARC )
        {
            chord[shape->m_Uuid] = shape->GetStart().Distance( shape->GetEnd() );
            radius[shape->m_Uuid] = shape->GetRadius();
        }
    }

    BOOST_REQUIRE_EQUAL( chord.size(), 6 );

    const int axisX = bbox.GetCenter().x;

    for( BOARD_ITEM* item : board->Drawings() )
        item->Mirror( SEG( VECTOR2I( axisX, 0 ), VECTOR2I( axisX, 1000 ) ) );

    SwapReversedArcAnchors( board.get(), shapes );
    ReSolveShapeClusters( board.get(), shapes );

    for( PCB_SHAPE* shape : shapes )
    {
        if( shape->GetShape() != SHAPE_T::ARC )
            continue;

        BOOST_CHECK_SMALL( double( shape->GetStart().Distance( shape->GetEnd() ) - chord[shape->m_Uuid] ), 100000.0 );
        BOOST_CHECK_SMALL( double( shape->GetRadius() - radius[shape->m_Uuid] ), 100000.0 );
    }
}


BOOST_AUTO_TEST_SUITE_END()
