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
#include <board.h>
#include <pcb_table.h>
#include <pcb_tablecell.h>


BOOST_AUTO_TEST_SUITE( PcbTable )


BOOST_AUTO_TEST_CASE( CellAddrCarriesPastZ )
{
    // Issue 25799: column 26 was named "A" again.

    BOARD     board;
    PCB_TABLE table( &board );

    table.SetColCount( 703 );

    for( int ii = 0; ii < 1406; ++ii )
        table.AddCell( new PCB_TABLECELL( &table ) );

    BOOST_CHECK_EQUAL( table.GetCell( 0, 0 )->GetAddr(), "A1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 25 )->GetAddr(), "Z1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 26 )->GetAddr(), "AA1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 27 )->GetAddr(), "AB1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 51 )->GetAddr(), "AZ1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 52 )->GetAddr(), "BA1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 701 )->GetAddr(), "ZZ1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 702 )->GetAddr(), "AAA1" );
    BOOST_CHECK_EQUAL( table.GetCell( 1, 26 )->GetAddr(), "AA2" );
}


BOOST_AUTO_TEST_SUITE_END()
