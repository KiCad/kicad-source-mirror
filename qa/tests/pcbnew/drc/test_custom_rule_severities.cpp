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
#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <pcb_marker.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <settings/settings_manager.h>


namespace
{
struct DRC_REGRESSION_TEST_FIXTURE
{
    DRC_REGRESSION_TEST_FIXTURE()
    { }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};
} // namespace


BOOST_FIXTURE_TEST_CASE( DRCCustomRuleSeverityTest, DRC_REGRESSION_TEST_FIXTURE )
{
    // This board has two edge-connectors.  There is a custom DRC rule which conditionally
    // applies to one of them and sets the edge-clearance severity to "ignore".  It should
    // therefore only generate edge-clearance violations for the other edge connector.

    KI_TEST::LoadBoard( m_settingsManager, "severities", m_board );
    KI_TEST::FillZones( m_board.get() );

    std::vector<DRC_ITEM>  violations;
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    // Disable DRC tests not handled in this testcase
    // These DRC tests are not useful and do not work because they need a footprint library
    // associated to the board
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_ISSUES ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;

    // Also disable a couple of footprint checks which throw up errors on this board
    bds.m_DRCSeverities[ DRCE_FOOTPRINT_TYPE_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                PCB_MARKER temp( aItem, aPos );

                if( bds.m_DrcExclusions.find( DRC_EXCLUSION::FromMarker( temp ) ) == bds.m_DrcExclusions.end() )
                {
                    violations.push_back( *aItem );
                    // temp goes out of scope after the lambda. The copy in `violations`
                    // would otherwise carry a dangling marker pointer.
                    violations.back().SetParent( nullptr );
                }
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    if( violations.size() == 8 )
    {
        BOOST_CHECK_EQUAL( 1, 1 );  // quiet "did not check any assertions" warning
        BOOST_TEST_MESSAGE( "Custom rule severity test passed" );
    }
    else
    {
        BOOST_CHECK_EQUAL( violations.size(), 8 );

        UNITS_PROVIDER         unitsProvider( pcbIUScale, EDA_UNITS::INCH );
        BOARD_RC_ITEM_RESOLVER resolver( *m_board );

        for( const DRC_ITEM& item : violations )
            BOOST_TEST_MESSAGE( item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver ) );

        BOOST_ERROR( "Custom rule severity test failed" );
    }
}


BOOST_FIXTURE_TEST_CASE( DRCMarkerKeepsRuleSeverityAcrossRecompile, DRC_REGRESSION_TEST_FIXTURE )
{
    // The courtyard1 rule gives its violations exclusion severity, which the board default would make an error
    KI_TEST::LoadBoard( m_settingsManager, "issue24264/issue24264", m_board );

    std::shared_ptr<DRC_ENGINE> engine = m_board->GetDesignSettings().m_DRCEngine;

    engine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_OVERLAPPING_FOOTPRINTS )
                    m_board->Add( new PCB_MARKER( aItem, aPos, aLayer ) );
            } );

    engine->RunTests( EDA_UNITS::MM, true, false, nullptr );
    engine->ClearViolationHandler();

    BOOST_REQUIRE( !m_board->Markers().empty() );

    PCB_MARKER* marker = m_board->Markers().front();

    BOOST_REQUIRE_EQUAL( marker->GetSeverity(), RPT_SEVERITY_EXCLUSION );

    // Stands in for a marker held off the board by the undo list after canvas Delete
    std::unique_ptr<PCB_MARKER> removed( static_cast<PCB_MARKER*>( marker->Clone() ) );

    engine->InitEngine( m_board->GetDesignRulesPath() );

    BOOST_CHECK_EQUAL( marker->GetSeverity(), RPT_SEVERITY_EXCLUSION );
    BOOST_CHECK_EQUAL( removed->GetSeverity(), RPT_SEVERITY_EXCLUSION );
}
