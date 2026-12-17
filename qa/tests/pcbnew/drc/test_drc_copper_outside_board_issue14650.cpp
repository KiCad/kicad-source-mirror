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
#include <footprint.h>
#include <pad.h>
#include <drc/drc_item.h>
#include <drc/drc_engine.h>
#include <settings/settings_manager.h>
#include <widgets/report_severity.h>


struct DRC_COPPER_OUTSIDE_BOARD_FIXTURE
{
    DRC_COPPER_OUTSIDE_BOARD_FIXTURE() = default;

    ~DRC_COPPER_OUTSIDE_BOARD_FIXTURE()
    {
        if( m_board && m_board->GetDesignSettings().m_DRCEngine )
            m_board->GetDesignSettings().m_DRCEngine->ClearViolationHandler();

        if( m_board )
        {
            m_board->SetProject( nullptr );
            m_board = nullptr;
        }
    }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};


// FID2 sits in the notch of a C-shaped outline, clear of every edge; FID1 is on the board
BOOST_FIXTURE_TEST_CASE( CopperOutsideBoardIssue14650, DRC_COPPER_OUTSIDE_BOARD_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue14650/KiCAD_Fiducial", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue14650" );

    std::vector<std::shared_ptr<DRC_ITEM>> violations;
    BOARD_DESIGN_SETTINGS&                 bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_COPPER_OUTSIDE_BOARD] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& /*aPos*/, int /*aLayer*/,
                 const std::function<void( PCB_MARKER* )>& /*aPathGenerator*/ )
            {
                if( aItem->GetErrorCode() == DRCE_COPPER_OUTSIDE_BOARD )
                    violations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_REQUIRE_EQUAL( violations.size(), 1u );

    PAD* pad = dynamic_cast<PAD*>( m_board->ResolveItem( violations[0]->GetMainItemID(), true ) );

    BOOST_REQUIRE( pad );
    BOOST_CHECK_EQUAL( pad->GetParentFootprint()->GetReference(), wxT( "FID2" ) );
}
