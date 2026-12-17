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
#include <board_design_settings.h>
#include <footprint.h>
#include <lib_id.h>
#include <pcb_field.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <netlist_reader/pcb_netlist.h>
#include <project.h>
#include <settings/settings_manager.h>


namespace
{

// A board that agrees with the schematic: one footprint, and a netlist component carrying the
// field text eeschema resolved before it handed the netlist over.
struct DRC_SCHEMATIC_PARITY_TEST_FIXTURE
{
    DRC_SCHEMATIC_PARITY_TEST_FIXTURE()
    {
        m_settingsManager.LoadProject( "" );

        m_board = std::make_unique<BOARD>();
        m_board->SetProject( &m_settingsManager.Prj() );
        m_settingsManager.Prj().GetTextVars()[wxS( "DOCS" )] = wxS( "docs" );

        LIB_ID fpid;
        BOOST_REQUIRE_EQUAL( fpid.Parse( wxS( "TestLib:R_0603" ) ), -1 );

        m_footprint = new FOOTPRINT( m_board.get() );
        m_footprint->SetReference( wxS( "R1" ) );
        m_footprint->SetValue( wxS( "10k" ) );
        m_footprint->SetFPID( fpid );
        m_footprint->GetField( FIELD_T::DATASHEET )->SetText( wxS( "docs/part.pdf" ) );
        m_board->Add( m_footprint );

        m_component = new COMPONENT( fpid, wxS( "R1" ), wxS( "10k" ), KIID_PATH(), {} );
        m_component->SetFields( { { wxS( "Datasheet" ), wxS( "docs/part.pdf" ) } } );
        m_netlist.AddComponent( m_component );

        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

        for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
            bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

        bds.m_DRCSeverities[DRCE_SCHEMATIC_PARITY] = SEVERITY::RPT_SEVERITY_ERROR;
        bds.m_DRCSeverities[DRCE_SCHEMATIC_FIELDS_PARITY] = SEVERITY::RPT_SEVERITY_ERROR;

        bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( m_board.get(), &bds );
        bds.m_DRCEngine->InitEngine( wxFileName() );
        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                     const std::function<void( PCB_MARKER* )>& aPathGenerator )
                {
                    m_violations.push_back( aItem->GetErrorMessage( false ) );
                } );
    }

    void runParity()
    {
        m_board->BuildListOfNets();
        m_board->BuildConnectivity();

        std::shared_ptr<DRC_ENGINE>& drcEngine = m_board->GetDesignSettings().m_DRCEngine;

        drcEngine->SetSchematicNetlist( &m_netlist );
        drcEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, CHECK_PARITY, nullptr );
        drcEngine->SetSchematicNetlist( nullptr );
    }

    wxString firstViolation() const
    {
        return m_violations.empty() ? wxString() : m_violations.front();
    }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
    FOOTPRINT*             m_footprint;
    NETLIST                m_netlist;
    COMPONENT*             m_component;
    std::vector<wxString>  m_violations;
};

} // namespace


// https://gitlab.com/kicad/code/kicad/-/issues/25687
// A footprint field holding a text variable reference carries the same content as the symbol
// field it came from, so the parity check must not report it as a difference.
BOOST_FIXTURE_TEST_CASE( DRCSchematicParityFieldTextVarIssue25687, DRC_SCHEMATIC_PARITY_TEST_FIXTURE )
{
    m_footprint->GetField( FIELD_T::DATASHEET )->SetText( wxS( "${DOCS}/part.pdf" ) );

    runParity();

    BOOST_CHECK_MESSAGE( m_violations.empty(), "unexpected parity violation: " << firstViolation() );
}


// The value is compared on its own, and carries a text variable just as well
BOOST_FIXTURE_TEST_CASE( DRCSchematicParityValueTextVarIssue25687, DRC_SCHEMATIC_PARITY_TEST_FIXTURE )
{
    m_footprint->SetValue( wxS( "${DOCS}" ) );
    m_component->SetValue( wxS( "docs" ) );

    runParity();

    BOOST_CHECK_MESSAGE( m_violations.empty(), "unexpected parity violation: " << firstViolation() );
}


// A field that really does differ is still reported
BOOST_FIXTURE_TEST_CASE( DRCSchematicParityFieldMismatchIssue25687, DRC_SCHEMATIC_PARITY_TEST_FIXTURE )
{
    m_footprint->GetField( FIELD_T::DATASHEET )->SetText( wxS( "${DOCS}/other.pdf" ) );

    runParity();

    BOOST_REQUIRE_EQUAL( m_violations.size(), 1u );
    BOOST_CHECK( m_violations.front().Contains( wxS( "Datasheet" ) ) );
}


// A value that really does differ is still reported
BOOST_FIXTURE_TEST_CASE( DRCSchematicParityValueMismatchIssue25687, DRC_SCHEMATIC_PARITY_TEST_FIXTURE )
{
    m_footprint->SetValue( wxS( "${DOCS}" ) );

    runParity();

    BOOST_REQUIRE_EQUAL( m_violations.size(), 1u );
    BOOST_CHECK( m_violations.front().Contains( wxS( "Value" ) ) );
}
