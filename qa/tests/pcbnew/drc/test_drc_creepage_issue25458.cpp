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

// Pins the creepage sweep's work counters so bbox rejection stays cached and net-only rule conditions
// keep the tight per-pair target

#include <algorithm>
#include <array>
#include <regex>

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <board_design_settings.h>
#include <netinfo.h>
#include <reporter.h>
#include <drc/drc_item.h>
#include <drc/drc_rule.h>
#include <drc/drc_engine.h>
#include <settings/settings_manager.h>
#include <widgets/report_severity.h>


struct DRC_CREEPAGE_ISSUE25458_FIXTURE
{
    DRC_CREEPAGE_ISSUE25458_FIXTURE() = default;

    ~DRC_CREEPAGE_ISSUE25458_FIXTURE()
    {
        if( m_board && m_board->GetDesignSettings().m_DRCEngine )
            m_board->GetDesignSettings().m_DRCEngine->ClearViolationHandler();

        if( m_board )
        {
            m_board->SetProject( nullptr );
            m_board = nullptr;
        }
    }

    // Runs creepage alone and returns its net/layer pair, bbox request and bbox computed counts
    std::array<int, 3> runCreepage( const std::string& aBoard )
    {
        KI_TEST::LoadBoard( m_settingsManager, aBoard, m_board );

        BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board " << aBoard );

        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

        BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

        for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
            bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

        bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

        WX_STRING_REPORTER log;
        bds.m_DRCEngine->SetLogReporter( &log );

        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                     const std::function<void( PCB_MARKER* )>& )
                {
                    if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                        m_violations.push_back( aItem );
                } );

        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, true, false );
        bds.m_DRCEngine->ClearViolationHandler();
        bds.m_DRCEngine->SetLogReporter( nullptr );

        std::string logText = log.GetMessages().ToStdString();
        std::smatch match;
        std::regex  workRe( R"(Tested (\d+) creepage net/layer pairs; )"
                            R"((\d+) net bounding box requests, (\d+) computed)" );

        BOOST_REQUIRE_MESSAGE( std::regex_search( logText, match, workRe ),
                               "Creepage sweep did not report its work counters:\n" << logText );

        std::array<int, 3> counts = { std::stoi( match[1].str() ), std::stoi( match[2].str() ),
                                      std::stoi( match[3].str() ) };

        BOOST_TEST_MESSAGE( wxString::Format( "%d net/layer pairs, %d requests, %d computed, %d nets",
                                              counts[0], counts[1], counts[2],
                                              (int) m_board->GetNetInfo().GetNetCount() ) );

        return counts;
    }

    SETTINGS_MANAGER                       m_settingsManager;
    std::unique_ptr<BOARD>                 m_board;
    std::vector<std::shared_ptr<DRC_ITEM>> m_violations;
};


BOOST_FIXTURE_TEST_CASE( CreepageNetBBoxWorkIssue25458, DRC_CREEPAGE_ISSUE25458_FIXTURE )
{
    auto [pairs, requests, computed] = runCreepage( "issue25458/issue25458" );
    int nets = (int) m_board->GetNetInfo().GetNetCount();

    // Every rejection must still go through the cache, or the counters below measure nothing
    BOOST_REQUIRE_MESSAGE( requests > nets, "Creepage bypassed the net bounding box cache: only "
                                                    << requests << " requests over " << pairs
                                                    << " net/layer pairs" );
    BOOST_REQUIRE_MESSAGE( computed > 0, "Creepage computed no net bounding boxes at all" );

    // Board geometry is frozen for the run, so one box per net is all the sweep can need
    BOOST_CHECK_MESSAGE( computed <= nets, "Creepage recomputed net bounding boxes: "
                                                   << computed << " computed for " << nets
                                                   << " nets over " << requests << " requests" );

    // Guard against "faster because it found nothing": a dropped violation and a new spurious one
    // would cancel out in a bare count, so compare the violating rules themselves
    std::vector<std::string> firedRules;
    std::regex               actualRe( R"(actual\s+([0-9]+\.[0-9]+)\s*mm)" );

    for( const std::shared_ptr<DRC_ITEM>& v : m_violations )
    {
        BOOST_REQUIRE( v->GetViolatingRule() );
        firedRules.push_back( v->GetViolatingRule()->m_Name.ToStdString() );

        std::string msg = v->GetErrorMessage( false ).ToStdString();
        std::smatch m;

        BOOST_REQUIRE_MESSAGE( std::regex_search( msg, m, actualRe ),
                               "Could not parse creepage distance from: " << msg );

        BOOST_CHECK_MESSAGE( std::stod( m[1].str() ) < 8.0,
                             "Reported creepage " << m[1].str() << " mm is not below the 8mm rule" );
    }

    std::vector<std::string> expectedRules = { "D1 direct violation",
                                               "E1 EdgeCuts relevant violation",
                                               "IDX per-net candidate-index stress",
                                               "N1 NPTH relevant violation",
                                               "STRESS large-zone localization violation",
                                               "ZN localized zone plus NPTH violation" };

    std::sort( firedRules.begin(), firedRules.end() );

    BOOST_CHECK_EQUAL_COLLECTIONS( firedRules.begin(), firedRules.end(), expectedRules.begin(),
                                   expectedRules.end() );
}


BOOST_FIXTURE_TEST_CASE( CreepageNetClassPairsIssue25458, DRC_CREEPAGE_ISSUE25458_FIXTURE )
{
    auto [pairs, requests, computed] = runCreepage( "issue25458_garland/issue25458_garland" );
    int nets = (int) m_board->GetNetInfo().GetNetCount();

    BOOST_REQUIRE_MESSAGE( requests > 0, "No creepage net pair reached the bbox check" );

    // The rule is A.NetClass == 'MAINS' && B.NetClass != 'MAINS', so only the 7 MAINS nets against
    // every other net on the 4 copper layers can have a positive target
    BOOST_CHECK_MESSAGE( requests <= 2 * 7 * ( nets - 7 ) * 4,
                         "Creepage tested " << requests / 2 << " of " << pairs << " net/layer pairs" );
}
