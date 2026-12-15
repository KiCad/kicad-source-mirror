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

#include <board.h>
#include <pcb_track.h>
#include <drc/drc_rule.h>
#include <drc/drc_rule_condition.h>


// A through via inside an F.Cu-only rule area is enclosed on F.Cu but not on B.Cu
BOOST_AUTO_TEST_CASE( EnclosedByAreaHonorsEvaluationLayer )
{
    std::unique_ptr<BOARD> board = KI_TEST::RequireBoardFromPcbnewQAData( "issue21184/issue21184.kicad_pcb" );

    DRC_RULE_CONDITION condition( wxT( "A.enclosedByArea('Test1')" ) );
    BOOST_REQUIRE( condition.Compile( nullptr ) );

    int frontEnclosed = 0;
    int backEnclosed = 0;

    for( PCB_TRACK* track : board->Tracks() )
    {
        if( track->Type() != PCB_VIA_T )
            continue;

        if( condition.EvaluateFor( track, nullptr, CLEARANCE_CONSTRAINT, F_Cu ) )
            frontEnclosed++;

        if( condition.EvaluateFor( track, nullptr, CLEARANCE_CONSTRAINT, B_Cu ) )
            backEnclosed++;
    }

    BOOST_CHECK_EQUAL( frontEnclosed, 4 );
    BOOST_CHECK_EQUAL( backEnclosed, 0 );
}
