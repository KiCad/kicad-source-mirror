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

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <gestfich.h>
#include <reporter.h>
#include <settings/settings_manager.h>
#include <exporters/step/exporter_step.h>


BOOST_AUTO_TEST_SUITE( StepExportDegenerateBSpline )


// Issue 20479, the embedded model holds a closed degree-3 B-spline with only two poles
BOOST_AUTO_TEST_CASE( DegeneratePeriodicBSplineExports )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue20479/WE_IC_LED", board );
    BOOST_REQUIRE( board );

    KI_TEST::SCOPED_TEMP_DIR workDir( wxS( "step_issue20479" ) );
    EXPORTER_STEP_PARAMS     params;

    // Only an unoptimized export writes pcurves, and it is the missing pcurve that faults here
    params.m_OptimizeStep = false;

    WX_STRING_REPORTER reporter;
    EXPORTER_STEP      exporter( board.get(), params, &reporter );
    exporter.m_outputFile = FromFsPath( workDir.Path() / "export.step" );

    BOOST_CHECK( exporter.Export() );
    BOOST_CHECK_MESSAGE( !reporter.HasMessageOfSeverity( RPT_SEVERITY_ERROR ), reporter.GetMessages() );
}


BOOST_AUTO_TEST_SUITE_END()
