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
#include <qa_utils/env_var_utils.h>
#include <qa_utils/file_utils.h>

#include <env_vars.h>
#include <jobs/job_export_pcb_svg.h>
#include <pcb_plot_params.h>
#include <pcb_plotter.h>
#include <pgm_base.h>
#include <reporter.h>
#include <settings/color_settings.h>
#include <settings/settings_manager.h>

#include <wx/filename.h>

#include <optional>


namespace
{

// A theme the Plugin and Content Manager installed: a json under the third-party colors
// directory, which the settings manager registers under its full path.
struct PCM_THEME_FIXTURE
{
    PCM_THEME_FIXTURE() :
            m_tempDir( wxS( "pcm-color-theme" ) )
    {
        const wxString colorsDir = m_tempDir.CreateChildDirStr( wxS( "colors" ) );

        COLOR_SETTINGS seed( wxFileName( colorsDir, wxS( "qa_pcm_theme" ) ).GetFullPath(), true );
        seed.SetName( wxS( "QA PCM Theme" ) );
        seed.SaveToFile( wxEmptyString, true );

        m_thirdParty.emplace( ENV_VAR::GetVersionedEnvVarName( wxS( "3RD_PARTY" ) ), m_tempDir.PathStr() );
        Pgm().GetSettingsManager().ReloadColorSettings();
    }

    ~PCM_THEME_FIXTURE()
    {
        // Leave the shared manager holding the themes the rest of the tests expect
        m_thirdParty.reset();
        Pgm().GetSettingsManager().ReloadColorSettings();
    }

    KI_TEST::SCOPED_TEMP_DIR                   m_tempDir;
    std::optional<KI_TEST::SCOPED_PGM_ENV_VAR> m_thirdParty;
};

} // namespace


BOOST_AUTO_TEST_SUITE( PlotJobColorTheme )


// https://gitlab.com/kicad/code/kicad/-/issues/24892
// A theme installed by the Plugin and Content Manager is registered under its full path, so the
// name a user passes on the command line is its display name. That theme is not missing.
BOOST_FIXTURE_TEST_CASE( ThemeNamedByDisplayNameIsNotReportedMissing, PCM_THEME_FIXTURE )
{
    JOB_EXPORT_PCB_SVG job;
    job.m_colorTheme = wxS( "QA PCM Theme" );

    WX_STRING_REPORTER reporter;
    PCB_PLOT_PARAMS    opts;

    PCB_PLOTTER::PlotJobToPlotOpts( opts, &job, reporter );

    BOOST_CHECK_MESSAGE( reporter.GetMessages().IsEmpty(), "unexpected report: " << reporter.GetMessages() );
    BOOST_REQUIRE( opts.ColorSettings() );
    BOOST_CHECK_EQUAL( opts.ColorSettings()->GetName(), wxS( "QA PCM Theme" ) );
}


// A theme that really is missing is still reported
BOOST_FIXTURE_TEST_CASE( UnknownThemeIsReportedMissing, PCM_THEME_FIXTURE )
{
    JOB_EXPORT_PCB_SVG job;
    job.m_colorTheme = wxS( "QA Theme That Does Not Exist" );

    WX_STRING_REPORTER reporter;
    PCB_PLOT_PARAMS    opts;

    PCB_PLOTTER::PlotJobToPlotOpts( opts, &job, reporter );

    BOOST_CHECK_MESSAGE( reporter.GetMessages().Contains( wxS( "QA Theme That Does Not Exist" ) ),
                         "the missing theme was not reported, got: " << reporter.GetMessages() );
}


// A black and white plot has no use for a theme, so a missing one is not worth a report
BOOST_FIXTURE_TEST_CASE( UnknownThemeIsNotReportedInBlackAndWhite, PCM_THEME_FIXTURE )
{
    JOB_EXPORT_PCB_SVG job;
    job.m_colorTheme = wxS( "QA Theme That Does Not Exist" );
    job.m_blackAndWhite = true;

    WX_STRING_REPORTER reporter;
    PCB_PLOT_PARAMS    opts;

    PCB_PLOTTER::PlotJobToPlotOpts( opts, &job, reporter );

    BOOST_CHECK_MESSAGE( reporter.GetMessages().IsEmpty(), "unexpected report: " << reporter.GetMessages() );
}


BOOST_AUTO_TEST_SUITE_END()
