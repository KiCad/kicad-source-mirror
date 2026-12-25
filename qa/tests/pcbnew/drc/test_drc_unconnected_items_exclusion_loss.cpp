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
#include <iostream>
#include <string>

#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <board.h>
#include <boost/test/unit_test.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <boost/uuid/uuid.hpp>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_edit_frame.h>
#include <pcb_io/kicad_sexpr/pcb_io_kicad_sexpr.h>
#include <pcb_io/pcb_io_mgr.h>
#include <pcb_io/pcb_io.h>
#include <pcb_marker.h>
#include <api/board/board_rules.pb.h>
#include <pcb_track.h>
#include <pcbnew_utils/board_file_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <project.h>
#include <project/project_file.h>
#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>
#include <wx/ffile.h>
#include <wx/string.h>
#include <wx/utils.h>

struct FileCleaner
{
    std::vector<wxString> m_files_to_delete;
    std::vector<wxString> m_dirs_to_delete;

    FileCleaner() = default;
    ~FileCleaner()
    {
        for( const auto& f_path : m_files_to_delete )
        {
            if( wxFileName::Exists( f_path ) )
            {
                if( !wxRemoveFile( f_path ) )
                {
                    BOOST_TEST_MESSAGE( "Warning: Failed to delete temporary file " << f_path );
                }
            }
        }

        for( const wxString& dir : m_dirs_to_delete )
            wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
    }

    void AddFile( const wxString& f_path ) { m_files_to_delete.push_back( f_path ); }
    void AddDir( const wxString& d_path ) { m_dirs_to_delete.push_back( d_path ); }
};

struct DRC_EXCLUSION_BASE_FIXTURE
{
    DRC_EXCLUSION_BASE_FIXTURE()
    {
    }

    std::string generate_uuid();
    bool        SaveBoardToFile( BOARD* board, const wxString& filename );
    wxString    stageBoard( const wxString& aBoardNameStem, FileCleaner& aCleaner );
    void        loadBoardAndVerifyInitialExclusions( const wxString& aBoardNameStem, int aExpectedInitialExclusions );
    void        createAndVerifyInitialExclusionMarkers();
    int         createAndVerifyAdditionalUnconnectedExclusions( int aAdditionalExclusions, int aInitialExclusions );
    void        runDrcOnBoard();
    void        saveBoardAndProjectToTempFiles( const wxString& aBoardNameStem, FileCleaner& aCleaner,
                                                wxString& aTempBoardFullPath, wxString& aTempProjectFullPath,
                                                wxString& aTempBoardStemName, bool aCopyBoardVerbatim = false );
    void        reloadBoardAndVerifyExclusions( const wxString& aTempBoardStemName, int aExpectedExclusions );


    // declared first so the staged files go after the settings manager has released their project locks
    FileCleaner            m_tempFileCleaner;
    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;

    ///< Folder in the test data, relative to it, that holds this test's private copy of the board
    wxString m_stagedDir;
};

struct DRC_EXCLUSION_REGRESSION_FIXTURE : public DRC_EXCLUSION_BASE_FIXTURE
{
    DRC_EXCLUSION_REGRESSION_FIXTURE() :
            DRC_EXCLUSION_BASE_FIXTURE()
    {
    }
};


struct DRC_EXCLUSION_SAVE_FIXTURE : public DRC_EXCLUSION_BASE_FIXTURE
{
    DRC_EXCLUSION_SAVE_FIXTURE() :
            DRC_EXCLUSION_BASE_FIXTURE()
    {
        m_board = std::make_unique<BOARD>();
    }
};

std::string DRC_EXCLUSION_BASE_FIXTURE::generate_uuid()
{
    boost::uuids::uuid uuid = boost::uuids::random_generator()();
    return boost::uuids::to_string( uuid );
}

wxString DRC_EXCLUSION_BASE_FIXTURE::stageBoard( const wxString& aBoardNameStem, FileCleaner& aCleaner )
{
    // A project locks its file, so tests running at once must not share one
    wxFileName dir( KI_TEST::GetPcbnewTestDataDir() + wxString::Format( "tmp_test_drc_%lu_", wxGetProcessId() )
                            + aBoardNameStem,
                    wxEmptyString );

    BOOST_REQUIRE_MESSAGE( dir.Mkdir( wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ), "Create folder " << dir.GetPath() );
    aCleaner.AddDir( dir.GetPath() );

    for( const wxString& ext : { wxS( "kicad_pcb" ), wxS( "kicad_pro" ), wxS( "kicad_prl" ) } )
    {
        wxString source = KI_TEST::GetPcbnewTestDataDir() + aBoardNameStem + "." + ext;

        if( wxFileName::Exists( source ) )
            BOOST_REQUIRE( wxCopyFile( source, dir.GetPath() + wxFileName::GetPathSeparator() + aBoardNameStem + "."
                                                       + ext ) );
    }

    m_stagedDir = dir.GetDirs().Last();
    return m_stagedDir + "/" + aBoardNameStem;
}

void DRC_EXCLUSION_BASE_FIXTURE::loadBoardAndVerifyInitialExclusions( const wxString& aBoardNameStem,
                                                            int             aExpectedInitialExclusions )
{
    KI_TEST::LoadBoard( m_settingsManager, aBoardNameStem, m_board );
    BOOST_REQUIRE_MESSAGE( m_board,
                           "Could not load board " + aBoardNameStem ); // Ensure board loaded from test data directory
    PROJECT* pcb_project = m_board->GetProject();
    BOOST_REQUIRE_MESSAGE( pcb_project, "Get project pointer after initial loading." );

    // Board test file comes with initial exclusions, check if they are preserved after loading
    const BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    size_t                       initialExclusionsCount = bds.m_DrcExclusions.size();
    BOOST_TEST_MESSAGE( "Initial DRC exclusions count: " << initialExclusionsCount );
    BOOST_CHECK_EQUAL( initialExclusionsCount, (size_t) aExpectedInitialExclusions );
}

void DRC_EXCLUSION_BASE_FIXTURE::createAndVerifyInitialExclusionMarkers()
{
    const BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    std::vector<PCB_MARKER*>     markers;

    for( const DRC_EXCLUSION& exclusion : bds.m_DrcExclusions )
    {
        PCB_MARKER* marker = PCB_MARKER::FromProto( exclusion.ToProto().marker() );

        if( marker )
        {
            marker->SetExcluded( true, exclusion.GetComment() );
            markers.push_back( marker );
            m_board->Add( marker );
        }
    }
    size_t actualExclusionsCount = bds.m_DrcExclusions.size();
    size_t initialExclusionsCount = markers.size();
    BOOST_CHECK_EQUAL( actualExclusionsCount, initialExclusionsCount );
    BOOST_TEST_MESSAGE( std::string( "Actual DRC exclusions count: " ) + std::to_string( actualExclusionsCount )
                        + " after adding initial markers." );
}

int DRC_EXCLUSION_BASE_FIXTURE::createAndVerifyAdditionalUnconnectedExclusions( int aAdditionalExclusions,
                                                                      int aInitialExclusions )
{
    for( int i = 0; i < aAdditionalExclusions; ++i )
    {
        std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_UNCONNECTED_ITEMS );
        wxString                  id1 = wxString( generate_uuid() );
        wxString                  id2 = wxString( generate_uuid() );
        drcItem->SetItems( KIID( id1 ), KIID( id2 ) );

        PCB_MARKER* marker = new PCB_MARKER( drcItem, VECTOR2I( 1000 * i, 1000 * i ) );
        m_board->Add( marker );

        // Exclude odd-numbered markers
        if( i % 2 == 1 )
        {
            marker->SetExcluded( true, wxString::Format( "Exclusion %d", i ) );
        }
    }

    // Store the new exclusion markers in the board
    m_board->RecordDRCExclusions();

    // Verify the number of exclusions after adding unconnected items
    const BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    const int                    expectedExclusions =
            aInitialExclusions + aAdditionalExclusions / 2; // Only odd-numbered markers are excluded
    size_t newActualExclusionsCount = bds.m_DrcExclusions.size();
    BOOST_TEST_MESSAGE( std::string( "New actual DRC exclusions count: " ) + std::to_string( newActualExclusionsCount )
                        + " after adding unconnected items." );
    BOOST_CHECK_EQUAL( newActualExclusionsCount, (size_t) expectedExclusions );
    return expectedExclusions;
}

void DRC_EXCLUSION_BASE_FIXTURE::runDrcOnBoard()
{
    BOOST_TEST_MESSAGE( "Running DRC on board." );
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.m_DRCEngine->InitEngine( wxFileName() );
    m_board->RecordDRCExclusions();
    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, CHECK_PARITY, nullptr );
    m_board->ResolveDRCExclusions( false );
    BOOST_TEST_MESSAGE( "DRC done." );
}

void DRC_EXCLUSION_BASE_FIXTURE::saveBoardAndProjectToTempFiles( const wxString& aBoardNameStem, FileCleaner& aCleaner,
                                                                 wxString& aTempBoardFullPath,
                                                                 wxString& aTempProjectFullPath,
                                                                 wxString& aTempBoardStemName,
                                                                 bool aCopyBoardVerbatim )
{
    wxString tempPrefix = m_stagedDir + "/tmp_test_drc_";
    aTempBoardStemName = tempPrefix + aBoardNameStem.ToStdString();
    aTempBoardFullPath = KI_TEST::GetPcbnewTestDataDir() + aTempBoardStemName + ".kicad_pcb";
    aCleaner.AddFile( aTempBoardFullPath );
    wxString tempProjectStemName = tempPrefix + aBoardNameStem.ToStdString();
    aTempProjectFullPath = KI_TEST::GetPcbnewTestDataDir() + aTempBoardStemName + ".kicad_pro";
    aCleaner.AddFile( aTempProjectFullPath );

    bool boardSaved;

    if( aCopyBoardVerbatim )
    {
        // Re-saving perturbs geometry slightly, which moves violation positions
        boardSaved = wxCopyFile( KI_TEST::GetPcbnewTestDataDir() + m_stagedDir + "/" + aBoardNameStem + ".kicad_pcb",
                                 aTempBoardFullPath );
    }
    else
    {
        boardSaved = SaveBoardToFile( m_board->GetBoard(), aTempBoardFullPath );
    }

    BOOST_REQUIRE_MESSAGE( boardSaved, "Save board to temporary file: " << aTempBoardFullPath );

    m_settingsManager.SaveProjectAs( aTempProjectFullPath, m_board->GetProject() );
    BOOST_REQUIRE_MESSAGE( wxFileName::Exists( aTempProjectFullPath ),
                           "Save project to temporary file: " << aTempProjectFullPath );
}

void DRC_EXCLUSION_BASE_FIXTURE::reloadBoardAndVerifyExclusions( const wxString& aTempBoardStemName,
                                                                 int aExpectedExclusions )
{
    // clear the current board to ensure a fresh load
    m_board.reset();

    KI_TEST::LoadBoard( m_settingsManager, aTempBoardStemName, m_board );
    BOOST_REQUIRE_MESSAGE( m_board, "Could not load board from tempfile:"
                                            + aTempBoardStemName ); // Ensure board loaded from test data directory
    PROJECT* pcb_project = m_board->GetProject();
    BOOST_REQUIRE_MESSAGE( pcb_project, "Get project pointer after initial loading." );

    BOARD_DESIGN_SETTINGS& reloaded_bds = m_board->GetDesignSettings();
    size_t                 reloadedExclusionsCount = reloaded_bds.m_DrcExclusions.size();
    BOOST_TEST_MESSAGE( "Reloaded DRC exclusions count: " << reloadedExclusionsCount );
    BOOST_CHECK_EQUAL( reloadedExclusionsCount, aExpectedExclusions );
}

bool DRC_EXCLUSION_BASE_FIXTURE::SaveBoardToFile( BOARD* board, const wxString& filename )
{
    try
    {
        IO_RELEASER<PCB_IO> pi( PCB_IO_MGR::FindPlugin( PCB_IO_MGR::KICAD_SEXP ) );
        pi->SaveBoard( filename, *board, nullptr );
        return true;
    }
    catch( const IO_ERROR& error )
    {
        BOOST_TEST_MESSAGE( wxString::Format( "Save board to %s: %s", filename, error.What() ) );
        return false;
    }
}
BOOST_FIXTURE_TEST_CASE( DRCUnconnectedExclusionsLoss, DRC_EXCLUSION_SAVE_FIXTURE )
{
    // Test that unconnected item exclusions are not lost after multiple DRC runs.
    // This test is expected to fail if the bug (issue17429) is present.

    std::vector<std::pair<wxString, int>> tests = {
        { "issue17429", 10 }, // board name stem, expected initial exclusions
    };

    const int NUM_DRC_RUNS = 2;

    for( const std::pair<wxString, int>& test_params : tests )
    {
        FileCleaner& tempFileCleaner = m_tempFileCleaner;
        wxString    boardNameStem = test_params.first;
        int         expectedInitialExclusions = test_params.second;

        loadBoardAndVerifyInitialExclusions( stageBoard( boardNameStem, tempFileCleaner ), expectedInitialExclusions );
        createAndVerifyInitialExclusionMarkers();
        const int additionalExclusions = 5;
        int       expectedExclusions =
                createAndVerifyAdditionalUnconnectedExclusions( additionalExclusions, expectedInitialExclusions );

        runDrcOnBoard();

        const BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
        BOOST_TEST_MESSAGE( std::string( "DRC exclusions count after DRC run: " ) + std::to_string( expectedExclusions )
                            + " after adding unconnected items." );
        BOOST_CHECK_EQUAL( bds.m_DrcExclusions.size(), expectedExclusions );
    }
}

BOOST_FIXTURE_TEST_CASE( DRCUnconnectedItemsExclusionsSaveLoad, DRC_EXCLUSION_REGRESSION_FIXTURE )
{
    namespace fs = std::filesystem;

    // Test that unconnected item exclusions are not lost during save/load.
    // This test is expected to fail if the bug (issue17429) is present.

    std::vector<std::pair<wxString, int>> tests = {
        { "issue17429", 10 }, // board name stem, expected initial exclusions
    };


    for( const std::pair<wxString, int>& test_params : tests )
    {
        FileCleaner& tempFileCleaner = m_tempFileCleaner;
        wxString    boardNameStem = test_params.first;
        int         expectedInitialExclusions = test_params.second;

        loadBoardAndVerifyInitialExclusions( stageBoard( boardNameStem, tempFileCleaner ), expectedInitialExclusions );

        wxString tempBoardFullPath, tempProjectFullPath, tempBoardStemName;
        saveBoardAndProjectToTempFiles( boardNameStem, tempFileCleaner, tempBoardFullPath, tempProjectFullPath,
                                        tempBoardStemName );

        createAndVerifyInitialExclusionMarkers();

        const int additionalExclusions = 5;
        int       expectedExclusions = createAndVerifyAdditionalUnconnectedExclusions( additionalExclusions,
                                                                                       expectedInitialExclusions );

        bool boardSaved = SaveBoardToFile( m_board->GetBoard(), tempBoardFullPath );
        BOOST_REQUIRE_MESSAGE( boardSaved, "Save board to temporary file: " << tempBoardFullPath );

        m_settingsManager.SaveProjectAs( tempProjectFullPath, m_board->GetProject() );
        BOOST_REQUIRE_MESSAGE( wxFileName::Exists( tempProjectFullPath ),
                               "Save project to temporary file: " << tempProjectFullPath );

        reloadBoardAndVerifyExclusions( tempBoardStemName, expectedExclusions );
    }
}


static void runDrcAndCreateMarkers( BOARD* aBoard )
{
    aBoard->DeleteMARKERs();

    BOARD_DESIGN_SETTINGS& bds = aBoard->GetDesignSettings();

    bds.m_DRCEngine->InitEngine( wxFileName() );
    bds.m_DRCEngine->SetViolationHandler(
            [aBoard]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                      const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                PCB_MARKER* marker = new PCB_MARKER( aItem, aPos, aLayer );

                aPathGenerator( marker );
                aBoard->Add( marker );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, CHECK_PARITY, nullptr );
    bds.m_DRCEngine->ClearViolationHandler();
}


// Courtyard overlaps are positioned by SHAPE_POLY_SET::Collide(), which walks a triangulation
// whose triangle order is not reproducible between loads, so their keys move on their own.  That
// is a separate defect in the geometry layer, not in the exclusion bookkeeping under test here.
static bool isCourtyardOverlap( PCB_MARKER* aMarker )
{
    return aMarker->GetRCItem()->GetErrorCode() == DRCE_OVERLAPPING_FOOTPRINTS;
}


BOOST_FIXTURE_TEST_CASE( DRCExclusionsSurviveProjectRoundTrip, DRC_EXCLUSION_REGRESSION_FIXTURE )
{
    // Exclude every violation on the board, write the exclusions to the project file, then load
    // the project back and run DRC again.  Nothing may be reported the second time round.  The
    // board file itself is copied rather than re-saved, so both runs see identical geometry.

    FileCleaner& tempFileCleaner = m_tempFileCleaner;
    wxString    tempBoardPath, tempProjectPath, tempStem;

    KI_TEST::LoadBoard( m_settingsManager, stageBoard( "issue25101", tempFileCleaner ), m_board );
    BOOST_REQUIRE( m_board );

    runDrcAndCreateMarkers( m_board.get() );

    auto markerKey =
            []( const PCB_MARKER* aMarker ) -> std::string
            {
                return nlohmann::json( DRC_EXCLUSION::FromMarker( *aMarker ) ).dump();
            };

    std::map<std::string, int> keyCounts;
    std::map<std::string, int> expectedKeys;

    for( PCB_MARKER* marker : m_board->Markers() )
    {
        std::string serialized = markerKey( marker );

        keyCounts[serialized]++;

        if( !isCourtyardOverlap( marker ) )
            expectedKeys[serialized]++;
    }

    // A violation found on several copper layers is reported once per layer but serializes to a
    // single key, so one stored exclusion has to cover every marker that shares it
    bool sharedKeys = std::any_of( keyCounts.begin(), keyCounts.end(),
                                   []( const std::pair<const std::string, int>& aEntry )
                                   {
                                       return aEntry.second > 1;
                                   } );

    BOOST_REQUIRE_MESSAGE( sharedKeys, "board no longer produces multi-layer violations" );
    BOOST_TEST_MESSAGE( "Markers: " << m_board->Markers().size() << "  distinct keys: " << keyCounts.size() );

    for( PCB_MARKER* marker : m_board->Markers() )
        marker->SetExcluded( true );

    m_board->RecordDRCExclusions();
    BOOST_CHECK_EQUAL( m_board->GetDesignSettings().m_DrcExclusions.size(), keyCounts.size() );

    saveBoardAndProjectToTempFiles( "issue25101", tempFileCleaner, tempBoardPath, tempProjectPath, tempStem, true );

    KI_TEST::LoadBoard( m_settingsManager, tempStem, m_board );
    BOOST_REQUIRE( m_board );

    BOARD_DESIGN_SETTINGS& reloadedBds = m_board->GetDesignSettings();
    BOOST_REQUIRE_EQUAL( reloadedBds.m_DrcExclusions.size(), keyCounts.size() );

    runDrcAndCreateMarkers( m_board.get() );

    // Violations have to be reported against the same items, at the same place, and just as
    // often, on a board that has just been reloaded, or no exclusion can survive the trip
    std::map<std::string, int> reloadedKeys;

    for( PCB_MARKER* marker : m_board->Markers() )
    {
        if( !isCourtyardOverlap( marker ) )
            reloadedKeys[markerKey( marker )]++;
    }

    for( const std::pair<const std::string, int>& entry : expectedKeys )
        BOOST_CHECK_MESSAGE( reloadedKeys[entry.first] == entry.second, "key not reproduced: " << entry.first );

    for( const std::pair<const std::string, int>& entry : reloadedKeys )
        BOOST_CHECK_MESSAGE( expectedKeys.count( entry.first ), "key appeared only after reload: " << entry.first );

    m_board->ResolveDRCExclusions( false );

    for( PCB_MARKER* marker : m_board->Markers() )
    {
        BOOST_CHECK_MESSAGE( marker->IsExcluded() || isCourtyardOverlap( marker ),
                             "exclusion lost for " << markerKey( marker ) );
    }
}


BOOST_FIXTURE_TEST_CASE( DRCExclusionKeepsEveryItem, DRC_EXCLUSION_REGRESSION_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "length_calculations", m_board );

    // Shrink the length limits so that every net violates them
    KI_TEST::SCOPED_TEMP_DIR temp( "kicad_drc_exclusion_items" );
    wxString                 rulesPath = temp.ChildPathStr( "rules.kicad_dru" );
    wxString                 rules;

    BOOST_REQUIRE( wxFFile( KI_TEST::GetPcbnewTestDataDir() + "length_calculations.kicad_dru" ).ReadAll( &rules ) );
    rules.Replace( "mm)", "mil)" );
    BOOST_REQUIRE( wxFFile( rulesPath, "w" ).Write( rules ) );

    std::shared_ptr<DRC_ENGINE> engine = m_board->GetDesignSettings().m_DRCEngine;
    size_t                      mostItems = 0;

    engine->InitEngine( rulesPath );

    engine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                PCB_MARKER    marker( aItem, aPos, aLayer );
                DRC_EXCLUSION saved = DRC_EXCLUSION::FromMarker( marker );

                std::unique_ptr<PCB_MARKER> restored( PCB_MARKER::FromProto( saved.ToProto().marker() ) );

                BOOST_REQUIRE( restored );
                BOOST_CHECK( DRC_EXCLUSION::FromMarker( *restored ) == saved );

                mostItems = std::max( mostItems, aItem->GetIDs().size() );
            } );

    engine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );
    engine->ClearViolationHandler();

    // Require a violation with more items than the four named accessors cover
    BOOST_CHECK_GT( mostItems, 4 );
}
