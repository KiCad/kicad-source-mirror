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
#include <sstream>

#include <qa_utils/env_var_utils.h>
#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <boost/test/unit_test.hpp>

#include <pcbnew_utils/board_file_utils.h>
#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <embedded_files.h>
#include <footprint.h>
#include <gestfich.h>
#include <paths.h>
#include <reporter.h>
#include <settings/settings_manager.h>
#include <exporters/step/exporter_step.h>

#include <wx/filename.h>
#include <wx/stdpaths.h>


BOOST_AUTO_TEST_SUITE( StepExportEmbeddedAlternates )


BOOST_AUTO_TEST_CASE( CompressedStepReplacesVrml )
{
    // A private embed cache keeps the checks below from touching entries other exports share
    KI_TEST::SCOPED_TEMP_DIR        cacheHome( wxS( "step_embedded_alternates" ) );
    KI_TEST::SCOPED_PROCESS_ENV_VAR cacheEnv( wxS( "KICAD_CACHE_HOME" ), cacheHome.PathStr() );

    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue16566", board );
    BOOST_REQUIRE( board );
    BOOST_REQUIRE_EQUAL( board->Footprints().size(), 1 );

    const std::filesystem::path dataDir =
            std::filesystem::path( KI_TEST::GetPcbnewTestDataDir() ) / "step_embedded_alternates";
    EMBEDDED_FILES* embedded = board->GetEmbeddedFiles();

    BOOST_REQUIRE( embedded->AddFile( wxFileName( FromFsPath( dataDir / "R_1206_3216Metric.wrl" ) ), false ) );

    // An unrelated gzip with the same stem sorts ahead of the compressed STEP model
    BOOST_REQUIRE( embedded->AddFile( wxFileName( FromFsPath( dataDir / "R_1206_3216Metric.gz" ) ), false ) );
    BOOST_REQUIRE( embedded->AddFile( wxFileName( FromFsPath( dataDir / "R_1206_3216Metric.step.gz" ) ), false ) );

    // A different model sharing the stem must not be written to the embed cache
    const std::filesystem::path otherModel = cacheHome.Path() / "R_1206_3216Metric.rev2.step";
    std::filesystem::copy_file( std::filesystem::path( KI_TEST::GetPcbnewTestDataDir() ) / "step_model_colors"
                                        / "TO-252-2.step",
                                otherModel, std::filesystem::copy_options::overwrite_existing );
    EMBEDDED_FILES::EMBEDDED_FILE* other = embedded->AddFile( wxFileName( FromFsPath( otherModel ) ), false );
    BOOST_REQUIRE( other );

    wxFileName otherCache( PATHS::GetUserCachePath(), wxS( "kicad_embedded_" ) + wxString( other->data_hash ),
                           wxS( "step" ) );
    otherCache.AppendDir( wxS( "embed" ) );

    FOOTPRINT* footprint = board->Footprints().front();
    BOOST_REQUIRE_EQUAL( footprint->Models().size(), 1 );
    footprint->Models().front().m_Filename = wxS( "kicad-embed://R_1206_3216Metric.wrl" );

    const std::filesystem::path outputFile = cacheHome.Path() / "export.step";

    // An exclusive temp dir lets the leak check ignore other processes
    KI_TEST::SCOPED_TEMP_DIR        exportTemp( wxS( "step_embedded_alternates_tmp" ) );
    KI_TEST::SCOPED_PROCESS_ENV_VAR tmpDirEnv( wxS( "TMPDIR" ), exportTemp.PathStr() );
    KI_TEST::SCOPED_PROCESS_ENV_VAR tmpEnv( wxS( "TMP" ), exportTemp.PathStr() );
    KI_TEST::SCOPED_PROCESS_ENV_VAR tempEnv( wxS( "TEMP" ), exportTemp.PathStr() );
    BOOST_REQUIRE( wxFileName::DirName( wxStandardPaths::Get().GetTempDir() )
                           .SameAs( wxFileName::DirName( exportTemp.PathStr() ) ) );

    EXPORTER_STEP_PARAMS params;
    params.m_SubstModels = true;

    NULL_REPORTER reporter;
    EXPORTER_STEP exporter( board.get(), params, &reporter );
    exporter.m_outputFile = FromFsPath( outputFile );

    BOOST_REQUIRE( exporter.Export() );

    std::ifstream     in( outputFile );
    std::stringstream contents;
    contents << in.rdbuf();
    in.close();

    BOOST_CHECK( contents.str().find( "PRODUCT('R_1206_3216Metric'" ) != std::string::npos );
    BOOST_CHECK( !otherCache.FileExists() );

    BOOST_CHECK( std::filesystem::is_empty( exportTemp.Path() ) );
}


BOOST_AUTO_TEST_CASE( UpperCaseCompressedStepReplacesVrml )
{
    KI_TEST::SCOPED_TEMP_DIR        cacheHome( wxS( "step_upper_case_alternate" ) );
    KI_TEST::SCOPED_PROCESS_ENV_VAR cacheEnv( wxS( "KICAD_CACHE_HOME" ), cacheHome.PathStr() );

    const std::filesystem::path dataDir =
            std::filesystem::path( KI_TEST::GetPcbnewTestDataDir() ) / "step_embedded_alternates";
    const std::filesystem::path upperModel = cacheHome.Path() / "R_1206_3216Metric.STEP.GZ";

    std::filesystem::copy_file( dataDir / "R_1206_3216Metric.step.gz", upperModel );

    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue16566", board );
    BOOST_REQUIRE( board );
    BOOST_REQUIRE_EQUAL( board->Footprints().size(), 1 );

    EMBEDDED_FILES* embedded = board->GetEmbeddedFiles();

    BOOST_REQUIRE( embedded->AddFile( wxFileName( FromFsPath( dataDir / "R_1206_3216Metric.wrl" ) ), false ) );
    BOOST_REQUIRE( embedded->AddFile( wxFileName( FromFsPath( upperModel ) ), false ) );

    FOOTPRINT* footprint = board->Footprints().front();
    BOOST_REQUIRE_EQUAL( footprint->Models().size(), 1 );
    footprint->Models().front().m_Filename = wxS( "kicad-embed://R_1206_3216Metric.wrl" );

    const std::filesystem::path outputFile = cacheHome.Path() / "export.step";

    EXPORTER_STEP_PARAMS params;
    params.m_SubstModels = true;

    NULL_REPORTER reporter;
    EXPORTER_STEP exporter( board.get(), params, &reporter );
    exporter.m_outputFile = FromFsPath( outputFile );

    BOOST_REQUIRE( exporter.Export() );

    std::ifstream     in( outputFile );
    std::stringstream contents;
    contents << in.rdbuf();
    in.close();

    BOOST_CHECK( contents.str().find( "PRODUCT('R_1206_3216Metric'" ) != std::string::npos );
}


BOOST_AUTO_TEST_CASE( UpperCaseCompressedStepOnDiskReplacesVrml )
{
    KI_TEST::SCOPED_TEMP_DIR libDir( wxS( "step_upper_case_disk_alternate" ) );

    const std::filesystem::path dataDir =
            std::filesystem::path( KI_TEST::GetPcbnewTestDataDir() ) / "step_embedded_alternates";

    std::filesystem::copy_file( dataDir / "R_1206_3216Metric.wrl", libDir.Path() / "R_1206_3216Metric.wrl" );
    std::filesystem::copy_file( dataDir / "R_1206_3216Metric.step.gz",
                                libDir.Path() / "R_1206_3216Metric.STEP.GZ" );

    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue16566", board );
    BOOST_REQUIRE( board );
    BOOST_REQUIRE_EQUAL( board->Footprints().size(), 1 );

    FOOTPRINT* footprint = board->Footprints().front();
    BOOST_REQUIRE_EQUAL( footprint->Models().size(), 1 );
    footprint->Models().front().m_Filename = FromFsPath( libDir.Path() / "R_1206_3216Metric.wrl" );

    const std::filesystem::path outputFile = libDir.Path() / "export.step";

    EXPORTER_STEP_PARAMS params;
    params.m_SubstModels = true;

    NULL_REPORTER reporter;
    EXPORTER_STEP exporter( board.get(), params, &reporter );
    exporter.m_outputFile = FromFsPath( outputFile );

    BOOST_REQUIRE( exporter.Export() );

    std::ifstream     in( outputFile );
    std::stringstream contents;
    contents << in.rdbuf();
    in.close();

    BOOST_CHECK( contents.str().find( "PRODUCT('R_1206_3216Metric'" ) != std::string::npos );
}


BOOST_AUTO_TEST_CASE( FailedAlternateFallsThroughToNextOne )
{
    KI_TEST::SCOPED_TEMP_DIR libDir( wxS( "step_failed_alternate" ) );

    const std::filesystem::path dataDir =
            std::filesystem::path( KI_TEST::GetPcbnewTestDataDir() ) / "step_embedded_alternates";

    std::filesystem::copy_file( dataDir / "R_1206_3216Metric.wrl", libDir.Path() / "R_1206_3216Metric.wrl" );
    std::filesystem::copy_file( dataDir / "R_1206_3216Metric.step.gz",
                                libDir.Path() / "R_1206_3216Metric.step.gz" );

    // An interrupted download leaves a truncated model, and .stp is probed ahead of .step.gz
    std::ifstream     stepIn( std::filesystem::path( KI_TEST::GetPcbnewTestDataDir() ) / "step_model_colors"
                                      / "TO-252-2.step",
                              std::ios::binary );
    std::stringstream step;
    step << stepIn.rdbuf();
    BOOST_REQUIRE_GE( step.str().size(), 60000U );
    std::ofstream( libDir.Path() / "R_1206_3216Metric.stp", std::ios::binary ) << step.str().substr( 0, 60000 );

    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue16566", board );
    BOOST_REQUIRE( board );
    BOOST_REQUIRE_EQUAL( board->Footprints().size(), 1 );

    FOOTPRINT* footprint = board->Footprints().front();
    BOOST_REQUIRE_EQUAL( footprint->Models().size(), 1 );
    footprint->Models().front().m_Filename = FromFsPath( libDir.Path() / "R_1206_3216Metric.wrl" );

    const std::filesystem::path outputFile = libDir.Path() / "export.step";

    EXPORTER_STEP_PARAMS params;
    params.m_SubstModels = true;

    WX_STRING_REPORTER reporter;
    EXPORTER_STEP      exporter( board.get(), params, &reporter );
    exporter.m_outputFile = FromFsPath( outputFile );

    BOOST_CHECK( exporter.Export() );
    BOOST_CHECK( !reporter.HasMessageOfSeverity( RPT_SEVERITY_ERROR ) );
    BOOST_CHECK( reporter.GetMessages().Contains( wxS( "R_1206_3216Metric.stp" ) ) );

    std::ifstream     in( outputFile );
    std::stringstream contents;
    contents << in.rdbuf();
    in.close();

    BOOST_CHECK( contents.str().find( "PRODUCT('R_1206_3216Metric'" ) != std::string::npos );
}


BOOST_AUTO_TEST_SUITE_END()
