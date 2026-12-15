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

#include <boost/test/unit_test.hpp>

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <cli/exit_codes.h>
#include <eeschema_jobs_handler.h>
#include <jobs/job_export_bom.h>
#include <jobs/job_export_sch_netlist.h>
#include <jobs/job_export_sch_plot.h>
#include <jobs/job_export_sch_pythonbom.h>
#include <jobs/job_sch_erc.h>
#include <kiway.h>
#include <locale_io.h>
#include <reporter.h>

#include <wx/filename.h>

#include <filesystem>


// A schematic PDF job whose output is a folder names the file after the schematic
BOOST_AUTO_TEST_CASE( SchPlotJobOutputFolderGetsDefaultName )
{
    LOCALE_IO dummy;

    namespace fs = std::filesystem;

    KI_TEST::SCOPED_TEMP_DIR outputDir( wxS( "kicad_sch_plot_folder" ) );

    fs::path schematic = fs::path( KI_TEST::GetTestDataRootDir() ) / "eeschema" / "issue24217" / "issue24217.kicad_sch";

    JOB_EXPORT_SCH_PLOT_PDF job;
    job.m_filename = FromFsPath( schematic );

    // A path such as ${KIPRJMOD}/ resolves to a folder with a trailing separator
    job.SetConfiguredOutputPath( outputDir.PathStr() + wxFileName::GetPathSeparator() );

    EESCHEMA_JOBS_HANDLER handler( nullptr );
    WX_STRING_REPORTER    reporter;
    handler.SetReporter( &reporter );

    BOOST_CHECK_EQUAL( handler.JobExportPlot( &job ), CLI::EXIT_CODES::OK );
    BOOST_CHECK( fs::is_regular_file( outputDir.Path() / "issue24217.pdf" ) );
}


// ERC asks the kiway for CvPcb and runs without it
class NO_FACE_KIWAY : public KIWAY
{
public:
    NO_FACE_KIWAY() : KIWAY( KFCTL_STANDALONE ) {}

    KIFACE* KiFACE( FACE_T aFaceId, bool doLoad = true ) override { return nullptr; }
};


// Netlist, BOM and ERC jobs whose output is a folder also get their default file name
BOOST_AUTO_TEST_CASE( SchJobsOutputFolderGetDefaultName )
{
    LOCALE_IO dummy;

    namespace fs = std::filesystem;

    KI_TEST::SCOPED_TEMP_DIR outputDir( wxS( "kicad_sch_job_folder" ) );

    fs::path schematic = fs::path( KI_TEST::GetTestDataRootDir() ) / "eeschema" / "issue24217" / "issue24217.kicad_sch";
    wxString schPath = FromFsPath( schematic );
    wxString folder = outputDir.PathStr() + wxFileName::GetPathSeparator();

    JOB_EXPORT_SCH_NETLIST   netJob;
    JOB_EXPORT_BOM           bomJob;
    JOB_EXPORT_SCH_PYTHONBOM pyBomJob;
    JOB_SCH_ERC              ercJob;

    netJob.m_filename = schPath;
    bomJob.m_filename = schPath;
    pyBomJob.m_filename = schPath;
    ercJob.m_filename = schPath;
    ercJob.m_exitCodeViolations = false;

    NO_FACE_KIWAY         kiway;
    EESCHEMA_JOBS_HANDLER handler( &kiway );
    WX_STRING_REPORTER    reporter;
    handler.SetReporter( &reporter );

    using HANDLER_FN = int ( EESCHEMA_JOBS_HANDLER::* )( JOB* );

    std::vector<std::tuple<JOB*, HANDLER_FN, std::string>> cases = {
        { &netJob, &EESCHEMA_JOBS_HANDLER::JobExportNetlist, "issue24217.net" },
        { &bomJob, &EESCHEMA_JOBS_HANDLER::JobExportBom, "issue24217.csv" },
        { &pyBomJob, &EESCHEMA_JOBS_HANDLER::JobExportPythonBom, "issue24217-bom.xml" },
        { &ercJob, &EESCHEMA_JOBS_HANDLER::JobSchErc, "issue24217-erc.rpt" }
    };

    for( auto& [job, run, expected] : cases )
    {
        BOOST_TEST_CONTEXT( expected )
        {
            job->SetConfiguredOutputPath( folder );

            BOOST_CHECK_EQUAL( ( handler.*run )( job ), CLI::EXIT_CODES::OK );
            BOOST_CHECK_MESSAGE( fs::is_regular_file( outputDir.Path() / expected ), reporter.GetMessages() );
        }
    }
}


// Running a jobset job with no output path must not store the default name in the job
BOOST_AUTO_TEST_CASE( SchJobsRunKeepEmptyOutputPath )
{
    LOCALE_IO dummy;

    namespace fs = std::filesystem;

    KI_TEST::SCOPED_TEMP_DIR outputDir( wxS( "kicad_sch_job_empty" ) );

    fs::path schematic = fs::path( KI_TEST::GetTestDataRootDir() ) / "eeschema" / "issue24217" / "issue24217.kicad_sch";
    wxString schPath = FromFsPath( schematic );

    JOB_EXPORT_SCH_PLOT_PDF  plotJob;
    JOB_EXPORT_SCH_NETLIST   netJob;
    JOB_EXPORT_BOM           bomJob;
    JOB_EXPORT_SCH_PYTHONBOM pyBomJob;

    plotJob.m_filename = schPath;
    netJob.m_filename = schPath;
    bomJob.m_filename = schPath;
    pyBomJob.m_filename = schPath;

    EESCHEMA_JOBS_HANDLER handler( nullptr );
    WX_STRING_REPORTER    reporter;
    handler.SetReporter( &reporter );

    using HANDLER_FN = int ( EESCHEMA_JOBS_HANDLER::* )( JOB* );

    std::vector<std::tuple<JOB*, HANDLER_FN, std::string>> cases = {
        { &plotJob, &EESCHEMA_JOBS_HANDLER::JobExportPlot, "issue24217.pdf" },
        { &netJob, &EESCHEMA_JOBS_HANDLER::JobExportNetlist, "issue24217.net" },
        { &bomJob, &EESCHEMA_JOBS_HANDLER::JobExportBom, "issue24217.csv" },
        { &pyBomJob, &EESCHEMA_JOBS_HANDLER::JobExportPythonBom, "issue24217-bom.xml" }
    };

    for( auto& [job, run, expected] : cases )
    {
        BOOST_TEST_CONTEXT( expected )
        {
            job->SetTempOutputDirectory( outputDir.PathStr() );

            BOOST_CHECK_EQUAL( ( handler.*run )( job ), CLI::EXIT_CODES::OK );
            BOOST_CHECK_MESSAGE( fs::is_regular_file( outputDir.Path() / expected ), reporter.GetMessages() );
            BOOST_CHECK( job->GetConfiguredOutputPath().IsEmpty() );
        }
    }

    // A default name carrying ${VARIANT} still splits the BOM per variant
    fs::path variantsDir = outputDir.Path() / "variants";
    fs::copy( fs::path( KI_TEST::GetTestDataRootDir() ) / "eeschema" / "variants", variantsDir );
    fs::rename( variantsDir / "variants.kicad_sch", variantsDir / "variants-${VARIANT}.kicad_sch" );

    JOB_EXPORT_BOM variantBomJob;
    variantBomJob.m_filename = FromFsPath( variantsDir / "variants-${VARIANT}.kicad_sch" );
    variantBomJob.m_variantNames = { wxS( "Variant 1" ), wxS( "Variant2" ) };
    variantBomJob.SetTempOutputDirectory( outputDir.PathStr() );

    handler.ClearCachedSchematic();

    BOOST_CHECK_EQUAL( handler.JobExportBom( &variantBomJob ), CLI::EXIT_CODES::OK );
    BOOST_CHECK( fs::is_regular_file( outputDir.Path() / "variants-Variant 1.csv" ) );
    BOOST_CHECK( fs::is_regular_file( outputDir.Path() / "variants-Variant2.csv" ) );
}
