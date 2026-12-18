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
#include <pcb_track.h>
#include <pcb_marker.h>
#include <drc/drc_item.h>
#include <settings/settings_manager.h>

#include <algorithm>
#include <array>
#include <utility>
#include <vector>


struct DRC_SOLDER_MASK_BRIDGING_TEST_FIXTURE
{
    DRC_SOLDER_MASK_BRIDGING_TEST_FIXTURE() = default;

    ~DRC_SOLDER_MASK_BRIDGING_TEST_FIXTURE()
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


BOOST_FIXTURE_TEST_CASE( DRCSolderMaskBridgingTest, DRC_SOLDER_MASK_BRIDGING_TEST_FIXTURE )
{
    wxString brd_name( wxT( "solder_mask_bridge_test" ) );
    KI_TEST::LoadBoard( m_settingsManager, brd_name, m_board );
    KI_TEST::FillZones( m_board.get() );

    std::vector<DRC_ITEM>  violations;
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    // Disable some DRC tests not useful in this testcase (and time consuming)
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_ISSUES ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_COPPER_SLIVER ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_STARVED_THERMAL ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_SILK_MASK_CLEARANCE ] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                PCB_MARKER temp( aItem, aPos );

                if( bds.m_DrcExclusions.find( DRC_EXCLUSION::FromMarker( temp ) ) == bds.m_DrcExclusions.end() )
                    violations.push_back( *aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    // Violation count after fix for deterministic cross-net reporting.
    // Previously 5, but that included potential duplicates from race conditions.
    const int expected_err_cnt = 4;

    if( violations.size() == expected_err_cnt )
    {
        BOOST_CHECK_EQUAL( 1, 1 );  // quiet "did not check any assertions" warning
        BOOST_TEST_MESSAGE( "DRC solder mask bridge test passed" );
    }
    else
    {
        BOOST_CHECK_EQUAL( violations.size(), expected_err_cnt );

        UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::INCH );

        BOARD_RC_ITEM_RESOLVER resolver( *m_board );

        for( const DRC_ITEM& item : violations )
            BOOST_TEST_MESSAGE( item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver ) );

        BOOST_ERROR( wxString::Format( "DRC solder mask bridge test failed board <%s>", brd_name ) );
    }
}


BOOST_FIXTURE_TEST_CASE( DRCSolderMaskBridgeDeterminismTest, DRC_SOLDER_MASK_BRIDGING_TEST_FIXTURE )
{
    // Dense autorouted board from issue 24951 has more solder_mask_bridge violations than the DRC
    // error-limit cap.  The count is stable at the cap, but which violations were kept depended on
    // worker arrival order, so the report entries wobbled run-to-run.  Require the full set of
    // reported violations (position + participating items) to be identical every run.
    KI_TEST::LoadBoard( m_settingsManager, wxT( "issue24951/issue24951" ), m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    std::vector<wxString>                            sig;
    std::vector<std::pair<int, std::array<KIID, 3>>> emissionKeys;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& )
            {
                if( aItem->GetErrorCode() != DRCE_SOLDERMASK_BRIDGE )
                    return;

                sig.push_back( wxString::Format( "%d,%d,%d,%s,%s,%s",
                                                 aLayer,
                                                 aPos.x, aPos.y,
                                                 aItem->GetMainItemID().AsString(),
                                                 aItem->GetAuxItemID().AsString(),
                                                 aItem->GetAuxItem2ID().AsString() ) );

                // Mirror of the provider's reporting order: layer, then the UUIDs of the
                // participating items.  Only the populated ids are sorted, so the unused third slot
                // of a two-item violation stays trailing exactly as the provider leaves it.
                std::array<KIID, 3> ids = { aItem->GetMainItemID(), aItem->GetAuxItemID(), aItem->GetAuxItem2ID() };

                std::sort( ids.begin(), ids.end() - ( ids[2] == niluuid ? 1 : 0 ) );

                emissionKeys.push_back( { aLayer, ids } );
            } );

    auto runDrc =
            [&]() -> std::vector<wxString>
            {
                KI_TEST::FillZones( m_board.get() );
                sig.clear();
                emissionKeys.clear();
                bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );
                return sig;
            };

    std::vector<wxString> ref = runDrc();

    BOOST_TEST_MESSAGE( wxString::Format( "solder_mask_bridge violations: %zu", ref.size() ) );

    // The board must saturate the cap, or the capped path this test exists for is never taken.
    BOOST_REQUIRE( bds.m_DRCEngine->IsErrorLimitExceeded( DRCE_SOLDERMASK_BRIDGE ) );
    BOOST_REQUIRE_GT( ref.size(), 100u );

    // The cap keeps a prefix of the provider's total order, so the kept violations must come out
    // in that order.  A broken heap would still report a stable set, just not the right one.
    // Mirrors PENDING_BRIDGE::operator<, so a change to that ordering must be made here too.
    BOOST_CHECK_MESSAGE( std::is_sorted( emissionKeys.begin(), emissionKeys.end() ),
                         "solder_mask_bridge violations not reported in sorted order" );

    for( int run = 0; run < 8; ++run )
    {
        std::vector<wxString> cur = runDrc();

        BOOST_CHECK_MESSAGE( cur == ref, wxString::Format( "solder_mask_bridge report differs on run %d "
                                                           "(%d vs %d violations)",
                                                           run,
                                                           (int) cur.size(),
                                                           (int) ref.size() ) );
    }
}


/**
 * Test that soldermask bridging reports all track combinations when "report all track errors"
 * is enabled.
 *
 * Bug description: When DRC checks for soldermask bridging between two nets, only one object
 * from net A is reported against all objects from net B. With "report all track errors" enabled,
 * all track combinations should be reported.
 */
BOOST_FIXTURE_TEST_CASE( DRCSolderMaskBridgeAllTracksTest, DRC_SOLDER_MASK_BRIDGING_TEST_FIXTURE )
{
    // Test board has:
    // - Net "a" with 4 track segments
    // - Net "b" with 4 track segments
    // - A soldermask opening (gr_rect on F.Mask) covering where tracks from both nets pass through
    //
    // With "report all track errors" enabled, we expect all combinations of net A tracks vs net B
    // tracks to be reported. Each track from net A that bridges with each track from net B should
    // generate a violation.

    wxString brd_name( wxT( "soldermask_bridge_all_tracks" ) );
    KI_TEST::LoadBoard( m_settingsManager, brd_name, m_board );

    std::vector<DRC_ITEM>  violations;
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    // Disable DRC tests not relevant to this test
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_ISSUES ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_COPPER_SLIVER ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_STARVED_THERMAL ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_SILK_CLEARANCE ] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_SOLDERMASK_BRIDGE )
                    violations.push_back( *aItem );
            } );

    // Count tracks per net to understand expected violations
    int netA_tracks = 0;
    int netB_tracks = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->GetNetname() == wxT( "a" ) )
            netA_tracks++;
        else if( track->GetNetname() == wxT( "b" ) )
            netB_tracks++;
    }

    BOOST_TEST_MESSAGE( wxString::Format( "Net A has %d tracks, Net B has %d tracks",
                                          netA_tracks,
                                          netB_tracks ) );

    // Run DRC with "report all track errors" = true
    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    // With "report all track errors" enabled, we expect all track pair combinations to be reported.
    // In the test board, both nets have 4 track segments each that pass through the soldermask
    // opening. The soldermask aperture (gr_rect) bridges copper from different nets.
    //
    // Each track from net A that is close enough to each track from net B within the soldermask
    // opening should generate a violation. For this test case, we expect multiple violations,
    // not just one.
    //
    // The exact number depends on which track segments are actually within clearance distance
    // in the soldermask opening area.

    // We expect MORE violations when reporting all track errors than in single error mode.
    // With 4 tracks + 1 pad on each net passing through the soldermask opening:
    // - Non-track items (pads) always get all combinations reported
    // - Track items get all combinations only when "report all track errors" is enabled
    //
    // The original bug was that all violations showed the same track from net A (the first
    // one cached), regardless of how many tracks actually violated. Now:
    // - All non-track items from net A are reported against each net B collision
    // - All track items from net A are reported (when option is set) against each net B collision
    BOOST_CHECK_GT( violations.size(), 5 );

    BOOST_TEST_MESSAGE( wxString::Format( "Found %zu soldermask bridge violations", violations.size() ) );

    // Verify that we're reporting different items from net A (not just the first cached one)
    std::set<KIID> netAItemIds;

    for( const DRC_ITEM& item : violations )
    {
        if( item.GetAuxItemID() != niluuid )
            netAItemIds.insert( item.GetAuxItemID() );
    }

    // With 4 tracks + 1 pad on net A, we should see multiple different items reported
    BOOST_CHECK_GE( netAItemIds.size(), 4 );

    BOOST_TEST_MESSAGE( wxString::Format( "Found %zu different net A items in violations", netAItemIds.size() ) );
}


BOOST_FIXTURE_TEST_CASE( DRCSolderMaskBridgeSingleErrorTest, DRC_SOLDER_MASK_BRIDGING_TEST_FIXTURE )
{
    // When "report all track errors" is disabled, we should get fewer violations
    // (the original behavior - only report one error per track connection)

    wxString brd_name( wxT( "soldermask_bridge_all_tracks" ) );
    KI_TEST::LoadBoard( m_settingsManager, brd_name, m_board );

    std::vector<DRC_ITEM>  violations;
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_ISSUES ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_COPPER_SLIVER ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_STARVED_THERMAL ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_SILK_CLEARANCE ] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_SOLDERMASK_BRIDGE )
                    violations.push_back( *aItem );
            } );

    // Run DRC with "report all track errors" = false
    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, !REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    size_t singleErrorViolations = violations.size();

    BOOST_TEST_MESSAGE( wxString::Format( "Single error mode: Found %zu soldermask bridge violations",
                                          singleErrorViolations ) );

    // Run again with "report all track errors" = true for comparison
    violations.clear();
    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    size_t allErrorsViolations = violations.size();

    BOOST_TEST_MESSAGE( wxString::Format( "All errors mode: Found %zu soldermask bridge violations",
                                          allErrorsViolations ) );

    // When reporting all errors, we should have at least as many (likely more) violations
    BOOST_CHECK_GE( allErrorsViolations, singleErrorViolations );
}


/**
 * Test soldermask bridging detection between tracks and pads from different nets.
 *
 * Bug description: When a track passes near a pad from a different net, and that track
 * is within the pad's soldermask aperture + SolderMaskToCopperClearance, a bridging error
 * should be reported. This was not happening because the R-tree query clearance did not
 * include SolderMaskToCopperClearance.
 */
BOOST_FIXTURE_TEST_CASE( DRCTrackToPadBridgeTest, DRC_SOLDER_MASK_BRIDGING_TEST_FIXTURE )
{
    // Test board has:
    // - A pad on B.Cu with B.Mask at position (100, 100) on net "netA"
    // - A track on B.Cu at x=100.6 (0.6mm from pad center) on net "netB"
    // - SolderMaskToCopperClearance set to 1.0mm
    //
    // The track is 0.6mm from the pad center. With a 1mm pad and 0.05mm mask expansion,
    // the pad edge is at 100.5mm and mask aperture edge is at 100.55mm.
    // The track (0.2mm wide) has its nearest edge at 100.5mm.
    //
    // The track copper is within the SolderMaskToCopperClearance of the pad's mask aperture,
    // so a violation should be reported.

    wxString brd_name( wxT( "soldermask_track_to_pad" ) );
    KI_TEST::LoadBoard( m_settingsManager, brd_name, m_board );

    std::vector<DRC_ITEM>  violations;
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    // Verify the clearance is set
    BOOST_TEST_MESSAGE( wxString::Format( "SolderMaskToCopperClearance: %d nm",
                                          bds.m_SolderMaskToCopperClearance ) );

    // Disable DRC tests not relevant to this test
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_ISSUES ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_COPPER_SLIVER ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_STARVED_THERMAL ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_SILK_CLEARANCE ] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_SOLDERMASK_BRIDGE )
                    violations.push_back( *aItem );
            } );

    // Run DRC
    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    BOOST_TEST_MESSAGE( wxString::Format( "Found %zu soldermask bridge violations", violations.size() ) );

    // We expect at least one violation: track from netB is within clearance of pad from netA
    BOOST_CHECK_GE( violations.size(), 1 );

    // Verify the violation involves the track by resolving the item IDs through the board
    bool foundTrackViolation = false;

    for( const DRC_ITEM& item : violations )
    {
        KIID mainId = item.GetMainItemID();
        KIID auxId = item.GetAuxItemID();

        BOARD_ITEM* mainItem = nullptr;
        BOARD_ITEM* auxItem = nullptr;

        if( mainId != niluuid )
            mainItem = m_board->ResolveItem( mainId, true );

        if( auxId != niluuid )
            auxItem = m_board->ResolveItem( auxId, true );

        BOOST_TEST_MESSAGE( wxString::Format( "Violation: main=%s aux=%s",
                                              mainItem ? mainItem->GetClass() : wxString( "null" ),
                                              auxItem ? auxItem->GetClass() : wxString( "null" ) ) );

        if( mainItem && mainItem->Type() == PCB_TRACE_T || auxItem && auxItem->Type() == PCB_TRACE_T )
            foundTrackViolation = true;
    }

    BOOST_CHECK_MESSAGE( foundTrackViolation, "Expected to find a track-to-pad soldermask violation" );
}


/**
 * F.Mask polygon over a GND zone, GND vias, and an NPTH with an annular ring must produce zero
 * DRCE_SOLDERMASK_BRIDGE.
 */
BOOST_FIXTURE_TEST_CASE( DRCSolderMaskNPTHBridge, DRC_SOLDER_MASK_BRIDGING_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "npth_mask_bridge_test", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load fixture" );

    KI_TEST::FillZones( m_board.get() );

    std::vector<std::shared_ptr<DRC_ITEM>> bridgeViolations;
    BOARD_DESIGN_SETTINGS&                 bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_SOLDERMASK_BRIDGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& /*aPos*/, int /*aLayer*/,
                 const std::function<void( PCB_MARKER* )>& /*aPathGen*/ )
            {
                if( aItem->GetErrorCode() == DRCE_SOLDERMASK_BRIDGE )
                    bridgeViolations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    BOOST_TEST_MESSAGE( wxString::Format( "Soldermask bridge violations: %d", (int) bridgeViolations.size() ) );

    if( !bridgeViolations.empty() )
    {
        UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::MM );

        BOARD_RC_ITEM_RESOLVER resolver( *m_board );

        for( const std::shared_ptr<DRC_ITEM>& item : bridgeViolations )
            BOOST_TEST_MESSAGE( item->ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver ) );
    }

    // Everything exposed by the F.Mask polygon is either GND (zone, vias) or an NPTH (no net).
    // No real bridge exists.
    BOOST_CHECK_EQUAL( bridgeViolations.size(), 0 );
}
