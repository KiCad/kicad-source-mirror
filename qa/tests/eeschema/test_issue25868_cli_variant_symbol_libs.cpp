/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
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

// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25868

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <cli/exit_codes.h>
#include <eeschema_jobs_handler.h>
#include <jobs/job_export_bom.h>
#include <libraries/library_manager.h>
#include <pgm_base.h>
#include <reporter.h>
#include <settings/settings_manager.h>

#include <wx/ffile.h>
#include <wx/filename.h>


BOOST_AUTO_TEST_CASE( Issue25868_BomLoadsLibrariesForVariantSymbol )
{
    wxString schPath = wxString::FromUTF8( KI_TEST::GetEeschemaTestDataDir() )
                       + wxS( "issue25868/issue25868.kicad_sch" );
    wxString proPath = wxString::FromUTF8( KI_TEST::GetEeschemaTestDataDir() )
                       + wxS( "issue25868/issue25868.kicad_pro" );
    wxString outPath = wxFileName::CreateTempFileName( wxS( "kicad_issue25868" ) );

    // The headless test program does not notify the library manager of a loaded project
    Pgm().GetSettingsManager().LoadProject( proPath );
    Pgm().GetLibraryManager().LoadProjectTables( Pgm().GetSettingsManager().Prj().GetProjectDirectory() );

    JOB_EXPORT_BOM job;
    job.m_filename = schPath;
    job.m_fieldsOrdered = { wxS( "Reference" ), wxS( "Value" ), wxS( "Footprint" ), wxS( "MPN" ) };
    job.m_fieldsLabels = job.m_fieldsOrdered;
    job.m_fieldDelimiter = wxS( "," );
    job.m_stringDelimiter = wxS( "\"" );
    job.m_refDelimiter = wxS( "," );
    job.m_variantNames = { wxS( "Alt" ) };
    job.SetConfiguredOutputPath( outPath );

    WX_STRING_REPORTER    reporter;
    EESCHEMA_JOBS_HANDLER handler( nullptr );
    handler.SetReporter( &reporter );

    BOOST_REQUIRE_EQUAL( handler.JobExportBom( &job ), CLI::EXIT_CODES::OK );

    wxFFile  file( outPath, wxS( "rb" ) );
    wxString bom;

    BOOST_REQUIRE( file.IsOpened() );
    BOOST_REQUIRE( file.ReadAll( &bom ) );
    file.Close();
    wxRemoveFile( outPath );

    BOOST_CHECK( bom.Contains( wxS( "ALT-MPN" ) ) );
    BOOST_CHECK( !bom.Contains( wxS( "BASE-MPN" ) ) );
}
