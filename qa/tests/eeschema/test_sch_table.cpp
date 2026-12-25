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
#include <eeschema_test_utils.h>
#include <sch_group.h>
#include <sch_screen.h>
#include <sch_table.h>
#include <sch_tablecell.h>
#include <trigo.h>


BOOST_AUTO_TEST_SUITE( SchTable )


static SCH_TABLE* createTable( int aColCount, int aCellCount, int aX, int aY )
{
    SCH_TABLE* table = new SCH_TABLE( schIUScale.mmToIU( 0.1 ) );
    table->SetColCount( aColCount );

    for( int i = 0; i < aCellCount; ++i )
    {
        SCH_TABLECELL* cell = new SCH_TABLECELL();

        if( i == 0 )
            cell->SetPosition( VECTOR2I( aX, aY ) );

        table->AddCell( cell );
    }

    return table;
}


BOOST_AUTO_TEST_CASE( TableCompareByPosition )
{
    // Issue 22559: Tables with different positions were not compared correctly because
    // operator< had bugs comparing positions (comparing self to self instead of other).

    std::unique_ptr<SCH_TABLE> table1( createTable( 2, 4, 100, 200 ) );
    std::unique_ptr<SCH_TABLE> table2( createTable( 2, 4, 300, 200 ) );
    std::unique_ptr<SCH_TABLE> table3( createTable( 2, 4, 100, 400 ) );

    // Table1 should be < Table2 (different X positions)
    BOOST_CHECK( *table1 < *table2 );
    BOOST_CHECK( !( *table2 < *table1 ) );

    // Table1 should be < Table3 (same X, different Y positions)
    BOOST_CHECK( *table1 < *table3 );
    BOOST_CHECK( !( *table3 < *table1 ) );

    // Table2 should be > Table3 (X comparison takes precedence: 300 > 100)
    BOOST_CHECK( *table3 < *table2 );
    BOOST_CHECK( !( *table2 < *table3 ) );

    // Test reflexivity: table should not be less than itself
    BOOST_CHECK( !( *table1 < *table1 ) );
    BOOST_CHECK( !( *table2 < *table2 ) );
    BOOST_CHECK( !( *table3 < *table3 ) );
}


BOOST_AUTO_TEST_CASE( TableCompareOrdering )
{
    // Test that table comparison produces consistent ordering for sorting.

    std::unique_ptr<SCH_TABLE> tableA( createTable( 2, 4, 100, 100 ) );
    std::unique_ptr<SCH_TABLE> tableB( createTable( 2, 4, 200, 100 ) );
    std::unique_ptr<SCH_TABLE> tableC( createTable( 2, 4, 100, 200 ) );
    std::unique_ptr<SCH_TABLE> tableD( createTable( 2, 4, 200, 200 ) );

    // Verify strict weak ordering for all pairs
    // Each table should compare consistently against all others

    // A < B (X: 100 < 200)
    BOOST_CHECK( *tableA < *tableB );
    BOOST_CHECK( !( *tableB < *tableA ) );

    // A < C (same X, Y: 100 < 200)
    BOOST_CHECK( *tableA < *tableC );
    BOOST_CHECK( !( *tableC < *tableA ) );

    // A < D (X: 100 < 200)
    BOOST_CHECK( *tableA < *tableD );
    BOOST_CHECK( !( *tableD < *tableA ) );

    // B > C (X: 200 > 100)
    BOOST_CHECK( *tableC < *tableB );
    BOOST_CHECK( !( *tableB < *tableC ) );

    // B < D (same X: 200, Y: 100 < 200)
    BOOST_CHECK( *tableB < *tableD );
    BOOST_CHECK( !( *tableD < *tableB ) );

    // C < D (X: 100 < 200)
    BOOST_CHECK( *tableC < *tableD );
    BOOST_CHECK( !( *tableD < *tableC ) );
}


BOOST_AUTO_TEST_CASE( TableCompareByCellCount )
{
    // Tables with different cell counts should compare by cell count first

    std::unique_ptr<SCH_TABLE> smallTable( createTable( 2, 4, 100, 100 ) );
    std::unique_ptr<SCH_TABLE> largeTable( createTable( 3, 9, 100, 100 ) );

    // Smaller table should be < larger table
    BOOST_CHECK( *smallTable < *largeTable );
    BOOST_CHECK( !( *largeTable < *smallTable ) );
}


BOOST_AUTO_TEST_CASE( CellAddrCarriesPastZ )
{
    // Issue 25799: column 26 was named "A" again.

    std::unique_ptr<SCH_TABLE> table( createTable( 703, 1406, 0, 0 ) );

    BOOST_CHECK_EQUAL( table->GetCell( 0, 0 )->GetAddr(), "A0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 25 )->GetAddr(), "Z0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 26 )->GetAddr(), "AA0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 27 )->GetAddr(), "AB0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 51 )->GetAddr(), "AZ0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 52 )->GetAddr(), "BA0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 701 )->GetAddr(), "ZZ0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 702 )->GetAddr(), "AAA0" );
    BOOST_CHECK_EQUAL( table->GetCell( 1, 26 )->GetAddr(), "AA1" );
}


BOOST_AUTO_TEST_CASE( CellAddrResolvesThroughCellFunction )
{
    // A reference built from a cell's own address has to reach that cell.

    std::unique_ptr<SCH_TABLE> table( createTable( 30, 30, 0, 0 ) );

    SCH_TABLECELL* target = table->GetCell( 0, 26 );
    SCH_TABLECELL* source = table->GetCell( 0, 0 );

    target->SetText( wxT( "target" ) );
    source->SetText( wxString::Format( wxT( "${CELL(\"%s\")}" ), target->GetAddr() ) );

    BOOST_CHECK_EQUAL( source->GetShownText( nullptr, nullptr, INTERNAL ), "target" );
}


BOOST_AUTO_TEST_CASE( LockedTableLocksItsCells )
{
    // Locking a table has to reach the cells, or Delete still clears them.

    std::unique_ptr<SCH_TABLE> table( createTable( 2, 4, 0, 0 ) );

    table->SetLocked( true );

    BOOST_CHECK( table->GetCell( 0, 0 )->IsLocked() );
}


// Issue 26357, a group rotates its members directly, so a table must keep its own place
BOOST_FIXTURE_TEST_CASE( GroupedTableRotatesInPlace, KI_TEST::SCHEMATIC_TEST_FIXTURE )
{
    LoadSchematic( wxFileName( KI_TEST::GetEeschemaTestDataDir(), wxS( "api_kitchen_sink.kicad_sch" ) ) );

    SCH_TABLE* table = nullptr;

    for( SCH_ITEM* item : m_schematic->RootScreen()->Items().OfType( SCH_TABLE_T ) )
        table = static_cast<SCH_TABLE*>( item );

    BOOST_REQUIRE( table );

    VECTOR2I pivot = table->GetPosition();
    VECTOR2I expected = table->GetCenter();
    RotatePoint( expected, pivot, ANGLE_270 );

    SCH_GROUP group;
    group.AddItem( table );
    group.Rotate( pivot, false );
    group.RemoveAll();

    BOOST_CHECK_EQUAL( table->GetCenter(), expected );
}


BOOST_AUTO_TEST_SUITE_END()
