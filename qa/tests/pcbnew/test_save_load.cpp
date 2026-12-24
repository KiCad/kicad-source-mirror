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

#include <filesystem>
#include <fstream>

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <boost/test/data/test_case.hpp>
#include <qa_utils/file_utils.h>

#include <pcbnew_utils/board_test_utils.h>
#include <pcbnew_utils/board_file_utils.h>
#include <board.h>
#include <footprint.h>
#include <pcb_field.h>
#include <pcb_shape.h>
#include <settings/settings_manager.h>


namespace
{
struct SAVE_LOAD_TEST_FIXTURE
{
    SAVE_LOAD_TEST_FIXTURE()
    { }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};

const std::vector<wxString> RegressionSaveLoadTests_tests = {
    "issue18",
    "issue832",
    "issue2568",
    "issue5313",
    "issue5854",
    "issue6260",
    "issue6945",
    "issue7267",
    "padstacks",
    "padstacks_normal",
    "padstacks_complex"
    /* "issue8003", */    // issue8003 is flaky on some platforms
};

}; // namespace


BOOST_DATA_TEST_CASE_F( SAVE_LOAD_TEST_FIXTURE, RegressionSaveLoadTests,
                         boost::unit_test::data::make( RegressionSaveLoadTests_tests ), relPath )
{
    const std::filesystem::path savePath = std::filesystem::temp_directory_path() / "group_saveload_tst.kicad_pcb";

    KI_TEST::LoadBoard( m_settingsManager, relPath, m_board );
    KI_TEST::DumpBoardToFile( *m_board.get(), savePath.string() );

    std::unique_ptr<BOARD> board2 = KI_TEST::ReadBoardFromFileOrStream( savePath.string() );
}


// Hidden footprint text loads as a user field, which must keep the text's UUID
BOOST_FIXTURE_TEST_CASE( HiddenFootprintTextKeepsUuid, SAVE_LOAD_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue18878", m_board );

    BOARD_ITEM* item = m_board->ResolveItem( KIID( "bd990908-8def-4f9e-8ae6-da94382fc2d0" ), true );

    BOOST_REQUIRE( item && item->Type() == PCB_FIELD_T );
    BOOST_CHECK( static_cast<PCB_FIELD*>( item )->GetText() == wxS( "FP:R1206" ) );
}


static std::string readFile( const std::filesystem::path& aPath )
{
    std::ifstream file( aPath, std::ios::binary );
    return std::string( std::istreambuf_iterator<char>( file ), std::istreambuf_iterator<char>() );
}


const std::vector<std::string> ResaveIsIdempotent_boards = { "issue5830", "issue22475/issue22475", "issue25265" };


// A board saved and loaded again must save to the same bytes
BOOST_DATA_TEST_CASE( ResaveIsIdempotent, boost::unit_test::data::make( ResaveIsIdempotent_boards ), boardName )
{
    KI_TEST::SCOPED_TEMP_DIR    dir( wxS( "resave" ) );
    const std::filesystem::path firstPath = dir.Path() / "first.kicad_pcb";
    const std::filesystem::path secondPath = dir.Path() / "second.kicad_pcb";

    std::unique_ptr<BOARD> board =
            KI_TEST::ReadBoardFromFileOrStream( KI_TEST::GetPcbnewTestDataDir() + boardName + ".kicad_pcb" );

    BOOST_REQUIRE( board );
    KI_TEST::DumpBoardToFile( *board, firstPath );

    std::unique_ptr<BOARD> reloaded = KI_TEST::ReadBoardFromFile( firstPath );

    BOOST_REQUIRE( reloaded );
    KI_TEST::DumpBoardToFile( *reloaded, secondPath );

    BOOST_CHECK( readFile( firstPath ) == readFile( secondPath ) );
}


// The point editor rewrites every vertex, which flattens arcs without moving a point
BOOST_AUTO_TEST_CASE( ResaveKeepsFlattenedPolyArcs )
{
    KI_TEST::SCOPED_TEMP_DIR    dir( wxS( "resave" ) );
    const std::filesystem::path path = dir.Path() / "flattened.kicad_pcb";

    std::unique_ptr<BOARD> board =
            KI_TEST::ReadBoardFromFileOrStream( KI_TEST::GetPcbnewTestDataDir() + "issue23053/issue23053.kicad_pcb" );

    BOOST_REQUIRE( board );

    PCB_SHAPE* arcPoly = nullptr;

    for( FOOTPRINT* fp : board->Footprints() )
    {
        for( BOARD_ITEM* item : fp->GraphicalItems() )
        {
            PCB_SHAPE* shape = dynamic_cast<PCB_SHAPE*>( item );

            if( !arcPoly && shape && shape->GetShape() == SHAPE_T::POLY && shape->GetPolyShape().ArcCount() )
                arcPoly = shape;
        }
    }

    BOOST_REQUIRE( arcPoly );

    SHAPE_POLY_SET& poly = arcPoly->GetPolyShape();

    for( int ii = 0; ii < poly.TotalVertices(); ++ii )
        poly.SetVertex( ii, poly.CVertex( ii ) );

    BOOST_REQUIRE_EQUAL( poly.ArcCount(), 0 );

    KI_TEST::DumpBoardToFile( *board, path );

    std::unique_ptr<BOARD> reloaded = KI_TEST::ReadBoardFromFile( path );

    BOOST_REQUIRE( reloaded );

    PCB_SHAPE* saved = dynamic_cast<PCB_SHAPE*>( reloaded->ResolveItem( arcPoly->m_Uuid, true ) );

    BOOST_REQUIRE( saved );
    BOOST_CHECK_EQUAL( saved->GetPolyShape().ArcCount(), 0 );
}


// A footprint polygon that repeats its closing vertex is normalized on load from both board and
// library files, so the library parity check does not report a mismatch for a duplicate point
BOOST_AUTO_TEST_CASE( SavedPolyMatchesLibraryWithoutClosingVertex )
{
    const std::string dataDir = KI_TEST::GetPcbnewTestDataDir() + "issue25889/";

    // This file is hand-edited to have a duplicate first vertex; don't re-save it in KiCad as it will be dropped.
    std::unique_ptr<BOARD> board =
            KI_TEST::ReadBoardFromFileOrStream( dataDir + "issue25889.kicad_pcb" );

    BOOST_REQUIRE( board );
    BOOST_REQUIRE_EQUAL( board->Footprints().size(), 1u );

    FOOTPRINT* placed = board->Footprints().front();
    PCB_SHAPE* boardPoly = dynamic_cast<PCB_SHAPE*>(
            board->ResolveItem( KIID( "71908642-bc61-4e5e-8eff-5ca01d74e7dd" ), true ) );

    BOOST_REQUIRE( boardPoly );

    BOOST_REQUIRE_EQUAL( boardPoly->GetPolyShape().TotalVertices(), 3 );
    BOOST_REQUIRE_EQUAL( boardPoly->GetLibPoly().TotalVertices(), 3 );

    // This file is hand-edited to have a duplicate first vertex; don't re-save it in KiCad as it will be dropped.
    std::unique_ptr<FOOTPRINT> library = KI_TEST::ReadFootprintFromFile(
            dataDir + "poly-with-duplicate-points.kicad_mod", wxS( "poly-with-duplicate-points" ) );

    BOOST_REQUIRE( library );
    BOOST_REQUIRE_EQUAL( library->GraphicalItems().size(), 1u );

    PCB_SHAPE* libraryPoly = dynamic_cast<PCB_SHAPE*>( library->GraphicalItems().front() );
    BOOST_REQUIRE( libraryPoly );
    BOOST_CHECK_EQUAL( libraryPoly->GetPolyShape().TotalVertices(), 3 );
    BOOST_CHECK_EQUAL( libraryPoly->GetLibPoly().TotalVertices(), 3 );

    BOOST_CHECK( !placed->FootprintNeedsUpdate( library.get(), BOARD_ITEM::COMPARE_FLAGS::DRC ) );
}
