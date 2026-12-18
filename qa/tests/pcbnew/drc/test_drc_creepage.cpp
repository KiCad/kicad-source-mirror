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
#include <board_design_settings.h>
#include <drc/drc_item.h>
#include <drc/drc_engine.h>
#include <drc/drc_creepage_engine.h>
#include <settings/settings_manager.h>
#include <widgets/report_severity.h>
#include <base_units.h>
#include <netinfo.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <pcb_marker.h>
#include <zone.h>

#include <filesystem>
#include <fstream>
#include <regex>


struct DRC_CREEPAGE_TEST_FIXTURE
{
    DRC_CREEPAGE_TEST_FIXTURE() = default;

    ~DRC_CREEPAGE_TEST_FIXTURE()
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


/**
 * Creepage DRC test with HV/GND netclass constraints. The board has an HV trace
 * running near a GND trace. The custom rule requires 8mm creepage between HV and
 * GND netclasses, but the actual surface distance is ~3.25mm.
 */
BOOST_FIXTURE_TEST_CASE( CreepageHVvsGND, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "creepage/creepage", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board creepage" );

    std::vector<std::shared_ptr<DRC_ITEM>> violations;
    BOARD_DESIGN_SETTINGS&                 bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                    violations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( "Found " << violations.size() << " creepage violations" );

    for( const std::shared_ptr<DRC_ITEM>& v : violations )
        BOOST_TEST_MESSAGE( "  Violation: " << v->GetErrorMessage( false ) );

    // The board has HV and GND netclass traces ~3.25mm apart. The custom rule requires
    // 8mm creepage between HV and GND netclasses, so at least one violation must be detected.
    BOOST_CHECK_GE( violations.size(), 1 );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23653
 *
 * A board with an extra line on Edge.Cuts that prevents GetBoardPolygonOutlines
 * from forming a valid polygon should still produce creepage violations. Previously
 * the creepage test bailed out entirely when the outline was malformed.
 */
BOOST_FIXTURE_TEST_CASE( CreepageMalformedEdge, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "creepage/creepage_malformed_edge", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board creepage_malformed_edge" );

    std::vector<std::shared_ptr<DRC_ITEM>> violations;
    BOARD_DESIGN_SETTINGS&                 bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                    violations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( "Found " << violations.size() << " creepage violations (malformed edge)" );

    for( const std::shared_ptr<DRC_ITEM>& v : violations )
        BOOST_TEST_MESSAGE( "  Violation: " << v->GetErrorMessage( false ) );

    // Same board geometry as CreepageHVvsGND but with an extra malformed Edge.Cuts line.
    // The creepage DRC must still detect violations even when the board outline is invalid.
    BOOST_CHECK_GE( violations.size(), 1 );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25165
 *
 * A rule area has no net, so it lands on netcode 0 and used to be collected as copper.
 * The netless corner tracks give netcode 0 a bounding box wide enough to get past the
 * early reject in testCreepage. They sit too far from the HV track to violate anything.
 */
BOOST_FIXTURE_TEST_CASE( CreepageIgnoresRuleAreas, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::SCOPED_TEMP_DIR tmpDir( "kicad_creepage_rule_area" );

    const std::filesystem::path rulePath = tmpDir.Path() / "creepage_rule_area.kicad_dru";

    {
        std::ofstream ruleFile( rulePath );
        ruleFile << "(version 1)\n"
                 << "(rule OVC_3_Reinforced (constraint creepage (min 5.5mm)))\n";
    }

    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 2 );

    PCB_SHAPE* edge = new PCB_SHAPE( m_board.get(), SHAPE_T::RECTANGLE );
    edge->SetLayer( Edge_Cuts );
    edge->SetStart( VECTOR2I( pcbIUScale.mmToIU( 100 ), pcbIUScale.mmToIU( 80 ) ) );
    edge->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 170 ), pcbIUScale.mmToIU( 130 ) ) );
    m_board->Add( edge );

    // Restricts nothing and spans every copper layer, like the areas the Multi-Channel tool
    // generates.
    ZONE* ruleArea = new ZONE( m_board.get() );
    ruleArea->SetIsRuleArea( true );
    ruleArea->SetLayerSet( LSET( { F_Cu, B_Cu } ) );
    ruleArea->SetDoNotAllowZoneFills( false );
    ruleArea->SetDoNotAllowVias( false );
    ruleArea->SetDoNotAllowTracks( false );
    ruleArea->SetDoNotAllowPads( false );
    ruleArea->SetDoNotAllowFootprints( false );
    ruleArea->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 117 ), pcbIUScale.mmToIU( 97 ) ), -1 );
    ruleArea->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 153 ), pcbIUScale.mmToIU( 97 ) ), -1 );
    ruleArea->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 153 ), pcbIUScale.mmToIU( 103 ) ), -1 );
    ruleArea->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 117 ), pcbIUScale.mmToIU( 103 ) ), -1 );
    m_board->Add( ruleArea );

    NETINFO_ITEM* hvNet = new NETINFO_ITEM( m_board.get(), wxT( "HV" ), 1 );
    m_board->Add( hvNet );

    auto addTrack =
            [&]( const VECTOR2I& aStart, const VECTOR2I& aEnd, NETINFO_ITEM* aNet )
            {
                PCB_TRACK* track = new PCB_TRACK( m_board.get() );
                track->SetLayer( F_Cu );
                track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
                track->SetStart( aStart );
                track->SetEnd( aEnd );

                if( aNet )
                    track->SetNet( aNet );

                m_board->Add( track );
            };

    addTrack( VECTOR2I( pcbIUScale.mmToIU( 120 ), pcbIUScale.mmToIU( 100 ) ),
              VECTOR2I( pcbIUScale.mmToIU( 150 ), pcbIUScale.mmToIU( 100 ) ), hvNet );

    // Netless, and at right angles so netcode 0's bounding box spans the HV track. Two parallel
    // segments would give a flat box that the reject still throws out.
    addTrack( VECTOR2I( pcbIUScale.mmToIU( 103 ), pcbIUScale.mmToIU( 127 ) ),
              VECTOR2I( pcbIUScale.mmToIU( 167 ), pcbIUScale.mmToIU( 127 ) ), nullptr );
    addTrack( VECTOR2I( pcbIUScale.mmToIU( 167 ), pcbIUScale.mmToIU( 127 ) ),
              VECTOR2I( pcbIUScale.mmToIU( 167 ), pcbIUScale.mmToIU( 83 ) ), nullptr );

    m_board->BuildConnectivity();

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( m_board.get(), &bds );
    bds.m_DRCEngine->InitEngine( wxFileName( rulePath.string() ) );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    std::vector<std::shared_ptr<DRC_ITEM>> violations;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_CREEPAGE )
                    violations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    int ruleAreaHits = 0;

    for( const std::shared_ptr<DRC_ITEM>& item : violations )
    {
        BOOST_TEST_MESSAGE( "  Violation: " << item->GetErrorMessage( false ) );

        for( const KIID& id : { item->GetMainItemID(), item->GetAuxItemID() } )
        {
            BOARD_ITEM* boardItem = m_board->ResolveItem( id, true );

            if( boardItem && boardItem->Type() == PCB_ZONE_T && static_cast<ZONE*>( boardItem )->GetIsRuleArea() )
                ++ruleAreaHits;
        }
    }

    BOOST_CHECK_MESSAGE( ruleAreaHits == 0, wxString::Format( "%d creepage violations name the rule area as a "
                                                              "violating item. A rule area is a boundary, not copper.",
                                                              ruleAreaHits ) );

    BOOST_CHECK_MESSAGE( violations.empty(), wxString::Format( "Expected no creepage violations, got %d.",
                                                               (int) violations.size() ) );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26222
 *
 * An elliptical arc closed by a chord cuts a slot overlapping a rectangular slot. The graph
 * models no ellipse, so the arc used to be dropped and the path ran between the two slots at
 * 3.4mm instead of around the end of the ellipse at 4.4mm.
 */
BOOST_FIXTURE_TEST_CASE( CreepageRoutesAroundEllipticalSlot, DRC_CREEPAGE_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();

    auto addShape =
            [&]( SHAPE_T aType ) -> PCB_SHAPE*
            {
                PCB_SHAPE* shape = new PCB_SHAPE( m_board.get(), aType );
                shape->SetLayer( Edge_Cuts );
                m_board->Add( shape );
                return shape;
            };

    PCB_SHAPE* outline = addShape( SHAPE_T::RECTANGLE );
    outline->SetStart( VECTOR2I( pcbIUScale.mmToIU( 110 ), pcbIUScale.mmToIU( 55 ) ) );
    outline->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 145 ), pcbIUScale.mmToIU( 75 ) ) );

    PCB_SHAPE* ellipse = addShape( SHAPE_T::ELLIPSE_ARC );
    ellipse->SetEllipseCenter( VECTOR2I( pcbIUScale.mmToIU( 121.087612 ), pcbIUScale.mmToIU( 63.891353 ) ) );
    ellipse->SetEllipseMajorRadius( pcbIUScale.mmToIU( 1.19 ) );
    ellipse->SetEllipseMinorRadius( pcbIUScale.mmToIU( 0.325 ) );
    ellipse->SetEllipseStartAngle( EDA_ANGLE( 93.638, DEGREES_T ) );
    ellipse->SetEllipseEndAngle( EDA_ANGLE( 399.940, DEGREES_T ) );

    // Closes the ellipse over the top right
    PCB_SHAPE* chord = addShape( SHAPE_T::SEGMENT );
    chord->SetStart( VECTOR2I( pcbIUScale.mmToIU( 121.012103 ), pcbIUScale.mmToIU( 64.215698 ) ) );
    chord->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 122 ), pcbIUScale.mmToIU( 64.1 ) ) );

    PCB_SHAPE* slot = addShape( SHAPE_T::RECTANGLE );
    slot->SetStart( VECTOR2I( pcbIUScale.mmToIU( 121.68 ), pcbIUScale.mmToIU( 63.4 ) ) );
    slot->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 139.25 ), pcbIUScale.mmToIU( 64.4 ) ) );

    // Straddle the slot, just left of where the rectangle starts
    int netCode = 0;

    for( double y : { 62.137349, 65.637349 } )
    {
        wxString      name = wxString::Format( wxT( "N%d" ), ++netCode );
        NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), name, netCode );
        m_board->Add( net );

        PCB_TRACK* track = new PCB_TRACK( m_board.get() );
        track->SetLayer( F_Cu );
        track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
        track->SetStart( VECTOR2I( pcbIUScale.mmToIU( 121.42 ), pcbIUScale.mmToIU( y ) ) );
        track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 121.62 ), pcbIUScale.mmToIU( y ) ) );
        track->SetNet( net );
        m_board->Add( track );
    }

    m_board->BuildConnectivity();

    CREEPAGE_ENGINE                engine( *m_board );
    std::optional<CREEPAGE_RESULT> result = engine.SolveNetPairWholeBoard( 1, 2, F_Cu, pcbIUScale.mmToIU( 20 ) );

    BOOST_REQUIRE( result );
    BOOST_CHECK_GT( result->m_distance, pcbIUScale.mmToIU( 4 ) );
}


/**
 * Regression test for creepage DRC around slots. The creepage algorithm must
 * be able to route around slot edges even when all slot segments belong to
 * the same parent footprint.
 */
BOOST_FIXTURE_TEST_CASE( CreepageAroundSlotIssue20480, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue20480/issue20480", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue20480" );

    std::vector<std::shared_ptr<DRC_ITEM>> violations;
    BOARD_DESIGN_SETTINGS&                 bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                    violations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( "Found " << violations.size() << " creepage violations" );

    for( const std::shared_ptr<DRC_ITEM>& v : violations )
        BOOST_TEST_MESSAGE( "  Violation: " << v->GetErrorMessage( false ) );

    // The board has pads with netclasses L and N separated by a slot. The custom rule
    // requires 10mm creepage. The actual creepage around the slot is ~5mm, so the DRC
    // must detect at least one violation. Before the fix, the algorithm could not route
    // around slot edges that shared the same parent board item.
    BOOST_CHECK_GE( violations.size(), 1 );
}


/**
 * Test that creepage DRC check completes in a reasonable time.
 *
 * This test uses a board with:
 * - Components with creepage constraints (BI/RI netclasses)
 * - Many vias/tracks that are NOT in the creepage checking area
 *
 * The creepage check should NOT scale linearly with the number of
 * unrelated copper elements.
 */
BOOST_FIXTURE_TEST_CASE( CreepagePerformanceIssue21482, DRC_CREEPAGE_TEST_FIXTURE )
{
    // This only measures, and unoptimized MSVC needs 20 minutes to do so
#ifdef DEBUG
    BOOST_TEST_MESSAGE( "Skipping creepage performance measurement in a debug build" );
    return;
#endif

    // Load the test board with custom creepage rules
    KI_TEST::LoadBoard( m_settingsManager, "issue21482/issue21482", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue21482" );

    // Count board elements for reporting
    int trackCount = (int) m_board->Tracks().size();
    int padCount = 0;
    for( FOOTPRINT* fp : m_board->Footprints() )
        padCount += (int) fp->Pads().size();

    std::vector<DRC_ITEM>  violations;
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    // Disable all DRC tests except creepage
    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                    violations.push_back( *aItem );
            } );

    BOOST_TEST_CHECKPOINT( "Running creepage DRC" );

    // Time the DRC run
    auto start = std::chrono::high_resolution_clock::now();

    try
    {
        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );
    }
    catch( const std::exception& e )
    {
        BOOST_ERROR( "DRC creepage exception: " << e.what() );
        return;
    }

    auto end = std::chrono::high_resolution_clock::now();
    double elapsedSeconds = std::chrono::duration<double>( end - start ).count();

    BOOST_TEST_MESSAGE( wxString::Format( "DRC creepage completed in %.2f seconds", elapsedSeconds ) );
    BOOST_TEST_MESSAGE( "Found " << violations.size() << " creepage violations" );

    // Clear the violation handler
    bds.m_DRCEngine->ClearViolationHandler();

    // Check if running on GitLab CI
    bool onGitLabCI = std::getenv( "GITLAB_CI" ) != nullptr;

    // Check if running on Launchpad/Debian build (DEB_BUILD_OPTIONS contains "nocheck")
    bool onDebianBuild = false;
    const char* debBuildOpts = std::getenv( "DEB_BUILD_OPTIONS" );

    if( debBuildOpts && std::string( debBuildOpts ).find( "nocheck" ) != std::string::npos )
        onDebianBuild = true;

    if( onGitLabCI || onDebianBuild )
    {
        // On CI systems, write metrics to a file for collection as an artifact.
        // The timeout varies too much between runners, so we only record the time
        // without asserting on it.
        std::ofstream metricsFile( "creepage_perf_metrics.txt" );

        if( metricsFile.is_open() )
        {
            metricsFile << "creepage_drc_seconds " << elapsedSeconds << "\n";
            metricsFile << "creepage_violations " << violations.size() << "\n";
            metricsFile.close();
            BOOST_TEST_MESSAGE( "Metrics written to creepage_perf_metrics.txt" );
        }
    }
    else if( std::getenv( "KICAD_ENABLE_DRC_PERFORMANCE_QA" ) != nullptr )
    {
        // On local machines, enforce the timeout constraint
        BOOST_CHECK_MESSAGE( elapsedSeconds < 20.0, wxString::Format( "Creepage DRC too slow: %.2f seconds (target: "
                                                                      "< 20s)",
                                                                      elapsedSeconds ) );
    }

    // Performance tier feedback
    if( elapsedSeconds < 5.0 )
    {
        BOOST_TEST_MESSAGE( "Excellent performance: <5 seconds" );
    }
    else if( elapsedSeconds < 10.0 )
    {
        BOOST_TEST_MESSAGE( "Good performance: <10 seconds" );
    }
    else if( elapsedSeconds < 15.0 )
    {
        BOOST_TEST_MESSAGE( "Acceptable performance: <15 seconds" );
    }
}


/**
 * Regression test for creepage DRC with circular pad shapes. A member variable
 * shadowing bug in CU_SHAPE_CIRCLE caused GetPos() through a base pointer to
 * return (0,0), making spatial filtering reject all work items involving
 * circular pads. This test verifies that the creepage algorithm correctly
 * finds paths involving circular pad shapes.
 */
BOOST_FIXTURE_TEST_CASE( CreepageDualSlotsIssue23364, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "creepage_slots/creepage_slots", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board creepage_slots" );

    std::vector<std::shared_ptr<DRC_ITEM>> violations;
    BOARD_DESIGN_SETTINGS&                 bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                    violations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    // The board has circular pads in the 'Sitove' netclass separated by two rectangular slots on
    // Edge.Cuts. The creepage rule requires 5mm. Before the fix, CU_SHAPE_CIRCLE had a shadowed m_pos
    // member that caused GetPos() through a base pointer to return (0,0), making spatial filtering
    // reject all work items involving circular pads.
    BOOST_CHECK_GE( violations.size(), 1 );
}


/**
 * Regression test for issue #23389: creepage DRC must treat NPTH slots as board edges.
 *
 * The board has multiple 'Sitove' netclass pads around a 5mm x 1mm NPTH oval slot with
 * a 5mm creepage rule. Correct slot modeling (arcs + segments) produces 4 violations,
 * two with actual distances above 4mm. With the old oversized-circle representation
 * (radius 2.5mm instead of 0.5mm), those paths exceeded 5mm and were not reported.
 */
BOOST_FIXTURE_TEST_CASE( CreepageNPTHSlotIssue23389, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue23389/issue23389", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue23389" );

    std::vector<std::shared_ptr<DRC_ITEM>> violations;
    BOARD_DESIGN_SETTINGS&                 bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                    violations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( "Found " << violations.size() << " creepage violations" );

    double maxActual = 0.0;

    for( const std::shared_ptr<DRC_ITEM>& v : violations )
    {
        wxString msg = v->GetErrorMessage( false );
        BOOST_TEST_MESSAGE( "  Violation: " << msg );

        // Extract the reported actual distance from "actual X.XXXX mm"
        int pos = msg.Find( "actual " );

        if( pos != wxNOT_FOUND )
        {
            double   val = 0.0;
            wxString tail = msg.Mid( pos + 7 );
            int      spacePos = tail.Find( ' ' );

            if( spacePos != wxNOT_FOUND )
                tail = tail.Left( spacePos );

            if( tail.ToDouble( &val ) )
                maxActual = std::max( maxActual, val );
        }
    }

    // The board has multiple 'Sitove' netclass pad pairs around a 5mm x 1mm NPTH oval slot.
    // With correct slot modeling (arcs + segments), creepage paths must go around the actual
    // slot boundary. This produces 4 violations, two of which have actual distances above 4mm.
    // If the slot were modeled as an oversized circle (old bug, radius=2.5mm instead of 0.5mm),
    // those longer paths would exceed 5mm and not be reported, dropping the count to 2.
    BOOST_CHECK_EQUAL( violations.size(), 4u );

    // At least one violation must have a measured distance above 4mm, proving the path
    // correctly traverses the slot boundary rather than cutting through the slot interior
    // or detouring around an oversized circle.
    BOOST_CHECK_GT( maxActual, 4.0 );
}


/**
 * Regression test for issue #23576: creepage DRC path starts at incorrect point
 * when encountering NPTH slot.
 *
 * Uses the same board as issue #23389 (same NPTH slot geometry). Validates that
 * the creepage path start/end points lie on the physical edge of their respective
 * copper items, not at the centerline of a track.
 */
BOOST_FIXTURE_TEST_CASE( CreepagePathStartPointIssue23576, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue23389/issue23389", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue23389" );

    struct ViolationInfo
    {
        std::shared_ptr<DRC_ITEM> item;
        VECTOR2I                  pos;
        std::vector<PCB_SHAPE>    errorLegendShapes;
    };

    std::vector<ViolationInfo> violations;
    BOARD_DESIGN_SETTINGS&     bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) != SEVERITY::RPT_SEVERITY_ERROR )
                    return;

                ViolationInfo vi;
                vi.item = aItem;
                vi.pos = aPos;

                if( aPathGenerator )
                {
                    PCB_MARKER marker( aItem, aPos, aLayer );
                    aPathGenerator( &marker );
                    vi.errorLegendShapes = marker.GetErrorLegendShapes();
                }

                violations.push_back( vi );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_REQUIRE_GE( violations.size(), 1u );

    // Build a lookup of board items by UUID for resolving DRC item references
    std::map<KIID, BOARD_ITEM*> itemMap;

    for( PCB_TRACK* track : m_board->Tracks() )
        itemMap[track->m_Uuid] = track;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        itemMap[fp->m_Uuid] = fp;

        for( PAD* pad : fp->Pads() )
            itemMap[pad->m_Uuid] = pad;
    }

    for( size_t i = 0; i < violations.size(); i++ )
    {
        const ViolationInfo& vi = violations[i];

        BOOST_TEST_MESSAGE( "Violation " << i << ": " << vi.item->GetErrorMessage( false ) );
        BOOST_TEST_MESSAGE( wxString::Format( "  Pos: (%.4f, %.4f) mm, shapes: %d",
                                              vi.pos.x / 1e6, vi.pos.y / 1e6,
                                              (int) vi.errorLegendShapes.size() ) );

        for( size_t j = 0; j < vi.errorLegendShapes.size(); j++ )
        {
            const PCB_SHAPE& s = vi.errorLegendShapes[j];

            if( s.GetShape() == SHAPE_T::SEGMENT )
            {
                BOOST_TEST_MESSAGE( wxString::Format( "  [%zu] SEG: (%.4f,%.4f)->(%.4f,%.4f) mm", j,
                                                      s.GetStart().x / 1e6, s.GetStart().y / 1e6,
                                                      s.GetEnd().x / 1e6, s.GetEnd().y / 1e6 ) );
            }
            else if( s.GetShape() == SHAPE_T::ARC )
            {
                BOOST_TEST_MESSAGE( wxString::Format( "  [%zu] ARC: (%.4f,%.4f)->(%.4f,%.4f) c=(%.4f,%.4f) mm", j,
                                                      s.GetStart().x / 1e6, s.GetStart().y / 1e6,
                                                      s.GetEnd().x / 1e6, s.GetEnd().y / 1e6,
                                                      s.GetCenter().x / 1e6, s.GetCenter().y / 1e6 ) );
            }
        }

        if( vi.errorLegendShapes.empty() )
            continue;

        // Resolve the items from the violation
        BOARD_ITEM* itemA = nullptr;
        BOARD_ITEM* itemB = nullptr;

        KIID idA = vi.item->GetMainItemID();
        KIID idB = vi.item->GetAuxItemID();

        auto itA = itemMap.find( idA );
        auto itB = itemMap.find( idB );

        if( itA != itemMap.end() )
            itemA = itA->second;

        if( itB != itemMap.end() )
            itemB = itB->second;

        if( itemA )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "  ItemA: %s at (%.4f, %.4f) mm",
                                                  itemA->GetClass(),
                                                  itemA->GetPosition().x / 1e6, itemA->GetPosition().y / 1e6 ) );
        }

        if( itemB )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "  ItemB: %s at (%.4f, %.4f) mm",
                                                  itemB->GetClass(),
                                                  itemB->GetPosition().x / 1e6, itemB->GetPosition().y / 1e6 ) );
        }

        // The reported violation position (vi.pos) is m_pathStart — the arrow tip the user
        // sees. For a track-to-track or pad-to-track violation, this point must lie on the
        // outer copper boundary of the net, not inside overlapping copper from an adjacent
        // track/pad that shares an endpoint. We validate two conditions:
        //
        //   (a) The point is at least halfWidth from every track's centerline of the same
        //       net as itemA (or itemB respectively). Less than halfWidth would mean the
        //       point is strictly inside that track's copper body.
        //   (b) For the track that the path originates from, the point is at halfWidth
        //       from its centerline (on the copper edge).

        auto validateOnOuterBoundary =
                [&]( const BOARD_ITEM* anchor, const VECTOR2I& pt, const char* label )
                {
                    if( !anchor || anchor->Type() != PCB_TRACE_T )
                        return;

                    const PCB_TRACK* anchorTrack = static_cast<const PCB_TRACK*>( anchor );
                    int              anchorHalfWidth = anchorTrack->GetWidth() / 2;
                    int              netCode = anchorTrack->GetNetCode();
                    int              tolerance = 10000; // 10um

                    SEG anchorSeg( anchorTrack->GetStart(), anchorTrack->GetEnd() );
                    int distToAnchor = anchorSeg.Distance( pt );

                    BOOST_TEST_MESSAGE( wxString::Format( "  %s at (%.4f, %.4f): dist to anchor centerline=%d (hw=%d)",
                                                          label,
                                                          pt.x / 1e6, pt.y / 1e6,
                                                          distToAnchor,
                                                          anchorHalfWidth ) );

                    BOOST_CHECK_MESSAGE( std::abs( distToAnchor - anchorHalfWidth ) <= tolerance,
                                         wxString::Format( "Violation %zu %s: path endpoint is %d nm from anchor "
                                                           "track centerline, expected %d nm (halfWidth)",
                                                           i,
                                                           label,
                                                           distToAnchor,
                                                           anchorHalfWidth ) );

                    // Ensure the point is not inside any other same-net track's copper body.
                    for( PCB_TRACK* other : m_board->Tracks() )
                    {
                        if( other == anchorTrack )
                            continue;

                        if( other->GetNetCode() != netCode )
                            continue;

                        if( !other->IsOnLayer( anchorTrack->GetLayer() ) )
                            continue;

                        SEG otherSeg( other->GetStart(), other->GetEnd() );
                        int otherHalfWidth = other->GetWidth() / 2;
                        int distToOther = otherSeg.Distance( pt );

                        // A point strictly inside another same-net track's copper body
                        // (distance less than halfWidth by more than tolerance) means the
                        // creepage path starts at an "interior" point that isn't a physical
                        // copper edge once adjacent segments are accounted for.
                        BOOST_CHECK_MESSAGE( distToOther >= otherHalfWidth - tolerance,
                                             wxString::Format( "Violation %zu %s: path endpoint (%.4f, %.4f) is "
                                                               "%d nm inside adjacent same-net track "
                                                               "(%.4f,%.4f)->(%.4f,%.4f) hw=%d. The path starts "
                                                               "at an interior point, not a physical copper edge.",
                                                               i, label,
                                                               pt.x / 1e6, pt.y / 1e6,
                                                               otherHalfWidth - distToOther,
                                                               other->GetStart().x / 1e6,
                                                               other->GetStart().y / 1e6,
                                                               other->GetEnd().x / 1e6,
                                                               other->GetEnd().y / 1e6,
                                                               otherHalfWidth ) );
                    }
                };

        validateOnOuterBoundary( itemA, vi.pos, "startPoint" );

        if( itemB && itemB->Type() == PCB_TRACE_T )
        {
            const PCB_TRACK* trackB = static_cast<const PCB_TRACK*>( itemB );
            SEG              segB( trackB->GetStart(), trackB->GetEnd() );

            // The path vertex closest to trackB is taken as the path end point.
            int      bestDist = std::numeric_limits<int>::max();
            VECTOR2I endPt;

            for( const PCB_SHAPE& s : vi.errorLegendShapes )
            {
                int d = segB.Distance( s.GetStart() );

                if( d < bestDist )
                {
                    bestDist = d;
                    endPt = s.GetStart();
                }

                d = segB.Distance( s.GetEnd() );

                if( d < bestDist )
                {
                    bestDist = d;
                    endPt = s.GetEnd();
                }
            }

            validateOnOuterBoundary( itemB, endPt, "endPoint" );
        }
    }
}


/**
 * Regression test for issue #23578: creepage DRC must correctly model rounded
 * rectangle slots on Edge.Cuts.
 *
 * The board contains a gr_rect with radius=0.5mm (a fully-rounded stadium slot)
 * on Edge.Cuts, with Sitove-class copper traces within 5mm creepage distance
 * measured around the slot boundary. Before the fix, TransformEdgeToCreepShapes
 * ignored the corner radius and placed BE_SHAPE_POINT nodes at the raw rectangle
 * corners instead of BE_SHAPE_ARC nodes at the true rounded corners. This caused
 * the DRC to report no violation (false negative) for the fully-rounded case.
 */
BOOST_FIXTURE_TEST_CASE( CreepageRoundedRectSlotIssue23578, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue23578/issue23578", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue23578" );

    std::vector<std::shared_ptr<DRC_ITEM>> violations;
    BOARD_DESIGN_SETTINGS&                 bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                    violations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( "Found " << violations.size() << " creepage violations" );

    for( const std::shared_ptr<DRC_ITEM>& v : violations )
        BOOST_TEST_MESSAGE( "  Violation: " << v->GetErrorMessage( false ) );

    // The board has a rounded rectangle slot (gr_rect with radius=0.5mm, effectively a
    // stadium shape) on Edge.Cuts, with Sitove-class traces within 5mm creepage distance
    // of each other measured around the slot boundary. Without the fix, the DRC reported
    // zero violations because rounded corners were not modeled. With the fix, at least
    // one violation must be detected.
    BOOST_CHECK_GE( violations.size(), 1u );
}


/**
 * Regression test for issue #23658: creepage DRC fails to report a violation
 * when the slot bounding the offending pads is closed by Bezier curves on
 * Edge.Cuts.
 *
 * The board has a long Edge.Cuts slot whose fourth side is drawn as two
 * Bezier curves. Two capacitor pads on the 'Sitove' netclass straddle the
 * slot with actual creepage below the 5 mm rule. Before the fix, the creepage
 * graph skipped BEZIER shapes entirely, letting paths cut straight through
 * the slot and produce no violation.
 */
BOOST_FIXTURE_TEST_CASE( CreepageBezierSlotIssue23658, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue23658/issue23658", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue23658" );

    std::vector<std::shared_ptr<DRC_ITEM>> violations;
    BOARD_DESIGN_SETTINGS&                 bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& /*aPos*/, int /*aLayer*/,
                 const std::function<void( PCB_MARKER* )>& /*aPathGenerator*/ )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                    violations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( "Found " << violations.size() << " creepage violations" );

    for( const std::shared_ptr<DRC_ITEM>& v : violations )
        BOOST_TEST_MESSAGE( "  Violation: " << v->GetErrorMessage( false ) );

    // Bezier curves close one side of the slot that separates two capacitor pads.
    // With the creepage graph ignoring BEZIER shapes, the shortest path from one pad
    // to the other cut directly through the slot and no violation was reported for
    // that pair. Two other pad pairs (not obstructed by the bezier side) still
    // reported violations, so regressing the fix drops the count from 3 to 2.
    BOOST_CHECK_GE( violations.size(), 3u );
}


/**
 * Regression test for issue #24523: creepage DRC fails to find the shortest
 * surface path when it has to wind around two parallel NPTH slots.
 *
 * The repro board has two capacitors (C4, C5), each with a 10 mm x 1 mm NPTH
 * oval slot, placed side by side. Two nets ('Sitove' netclass, 5 mm creepage
 * rule) snake around both slots. The true creepage path between the nets wraps
 * around the slot end caps and threads the gap between the two slots, measuring
 * roughly 3 mm - well below the 5 mm requirement. Before the fix the path
 * search could not assemble this multi-leg route, so it overestimated the
 * creepage distance and reported no violation (a false negative).
 */
BOOST_FIXTURE_TEST_CASE( CreepageTwoNPTHSlotsIssue24523, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24523/issue24523", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue24523" );

    struct ViolationInfo
    {
        std::shared_ptr<DRC_ITEM> item;
        VECTOR2I                  pos;
        std::vector<PCB_SHAPE>    pathShapes;
        int                       layer = 0;
        double                    reportedActual = -1.0;
    };

    std::vector<ViolationInfo> violations;
    BOARD_DESIGN_SETTINGS&     bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    auto parseActual =
            []( const wxString& aMsg ) -> double
            {
                int actualPos = aMsg.Find( wxT( "actual " ) );

                if( actualPos == wxNOT_FOUND )
                    return -1.0;

                wxString tail = aMsg.Mid( actualPos + 7 );
                int      spacePos = tail.Find( ' ' );

                if( spacePos != wxNOT_FOUND )
                    tail = tail.Left( spacePos );

                double value = -1.0;
                tail.ToDouble( &value );
                return value;
            };

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) != SEVERITY::RPT_SEVERITY_ERROR )
                    return;

                ViolationInfo vi;
                vi.item = aItem;
                vi.pos = aPos;
                vi.layer = aLayer;
                vi.reportedActual = parseActual( aItem->GetErrorMessage( false ) );

                if( aPathGenerator )
                {
                    PCB_MARKER marker( aItem, aPos, aLayer );
                    aPathGenerator( &marker );
                    vi.pathShapes = marker.GetPath();
                }

                violations.push_back( vi );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( "Found " << violations.size() << " creepage violations" );

    double shortestActual = std::numeric_limits<double>::max();

    for( const ViolationInfo& vi : violations )
    {
        BOOST_TEST_MESSAGE( wxString::Format( "  layer=%d arrow=(%.4f,%.4f) shapes=%d actual=%.4f",
                                              vi.layer, vi.pos.x / 1e6, vi.pos.y / 1e6,
                                              (int) vi.pathShapes.size(),
                                              vi.reportedActual ) );

        if( vi.reportedActual >= 0.0 )
            shortestActual = std::min( shortestActual, vi.reportedActual );
    }

    // The two nets violate the 5 mm rule because the true surface path that winds
    // around the two NPTH slots is only ~3 mm. The path search must find it.
    BOOST_REQUIRE_MESSAGE( !violations.empty(), "No creepage violation reported; the path search failed to find the "
                                                "~3 mm route winding around the two NPTH slots and overestimated the "
                                                "creepage distance." );

    BOOST_TEST_MESSAGE( wxString::Format( "Shortest reported creepage actual: %.4f mm", shortestActual ) );

    // A violation is only emitted when the computed distance is below the 5 mm rule, so any
    // reported actual is already < 5 mm. Guard against a future regression that lets a grossly
    // overestimated (but still sub-5 mm) path through: the real path is ~3 mm.
    BOOST_CHECK_MESSAGE( shortestActual < 4.0, wxString::Format( "Shortest reported creepage %.4f mm is far longer "
                                                                 "than the true ~3 mm winding path, indicating the "
                                                                 "search is still missing the shortest route around "
                                                                 "the two slots.",
                                                                 shortestActual ) );
}


/**
 * Issue #24853, creepage ignored positional rule conditions.
 *
 * Repro board: tracks 'a' and 'b' both cross rule area 'forcreepage'. Rule 'creep' matches
 * in-area, complementary rule 'creep2' matches out-of-area, both 25mm. Placeholders at the
 * origin made intersectsArea() false, so 'creep2' won. Discriminator is the rule name.
 */
BOOST_FIXTURE_TEST_CASE( CreepageRuleAreaConditionIssue24853, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24853/issue24853", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue24853" );

    NETINFO_ITEM* netA = m_board->FindNet( wxT( "a" ) );
    NETINFO_ITEM* netB = m_board->FindNet( wxT( "b" ) );

    BOOST_REQUIRE_MESSAGE( netA && netB, "Nets 'a' and 'b' not found in board" );

    struct ViolationInfo
    {
        wxString rule;
        int      layer = 0;
    };

    std::vector<ViolationInfo> creepageViolations;
    BOARD_DESIGN_SETTINGS&     bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& /* aPos */, int aLayer,
                 const std::function<void( PCB_MARKER* )>& /* aPathGenerator */ )
            {
                if( aItem->GetErrorCode() != DRCE_CREEPAGE )
                    return;

                ViolationInfo vi;
                vi.layer = aLayer;

                if( DRC_RULE* rule = aItem->GetViolatingRule() )
                    vi.rule = rule->m_Name;

                creepageViolations.push_back( vi );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( "Found " << creepageViolations.size() << " creepage violations" );

    for( const ViolationInfo& vi : creepageViolations )
        BOOST_TEST_MESSAGE( wxString::Format( "  layer=%d rule=%s", vi.layer, vi.rule ) );

    BOOST_REQUIRE_MESSAGE( !creepageViolations.empty(), "Expected a creepage violation between the two tracks inside "
                                                        "the area" );

    // Both conductors cross the 'forcreepage' area, so every creepage violation between them
    // must resolve from the in-area rule 'creep'. The complementary 'creep2' rule requires both
    // conductors to be outside the area and must never fire here. Attribution to 'creep2' is the
    // exact #24853 failure mode where positional conditions were evaluated against origin
    // placeholders.
    for( const ViolationInfo& vi : creepageViolations )
    {
        BOOST_CHECK_MESSAGE( vi.rule == wxT( "creep" ), "Creepage violation resolved from rule '" << vi.rule << "'; "
                                                        "the conductors are inside 'forcreepage' so it must resolve "
                                                        "from 'creep'. Rule-area conditions are being ignored for "
                                                        "creepage." );
    }
}


/**
 * Regression test for issue #24597: creepage path cut across a rounded Edge.Cuts slot.
 *
 * A rounded rectangle slot is a single PCB_SHAPE, so its four corner arcs and
 * four straight edges share one parent. When a candidate path ended on one corner
 * arc, GeneratePaths used to exempt that whole parent from the board-edge crossing
 * test, which let a copper-to-far-corner chord cut straight across the slot's near
 * edge. The path then hugged only one arc instead of wrapping the rounded end, and
 * the reported creepage came out too short (and differed front vs back).
 *
 * With the fix the path wraps both corner arcs of the end cap, so the reported
 * creepage grows from ~2.68mm (corner-cut) to ~2.82mm and matches on both layers.
 */
BOOST_FIXTURE_TEST_CASE( CreepageSlotCornerIssue24597, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24597/issue24597", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue24597" );

    std::vector<std::shared_ptr<DRC_ITEM>> violations;
    BOARD_DESIGN_SETTINGS&                 bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                 const std::function<void( PCB_MARKER* )>& )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                    violations.push_back( aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );
    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_REQUIRE_MESSAGE( !violations.empty(), "Expected a creepage violation around the slot" );

    // Pull the reported "actual" creepage out of each violation message. The corner-cutting
    // bug measured <= 2.76mm on this board, the correct path around both corner arcs is
    // ~2.82mm. Any value below the wrapped length means the path shortcut across the slot.
    std::regex actualRe( R"(actual\s+([0-9]+\.[0-9]+)\s*mm)" );

    for( const std::shared_ptr<DRC_ITEM>& v : violations )
    {
        std::string msg = v->GetErrorMessage( false ).ToStdString();
        std::smatch m;

        BOOST_REQUIRE_MESSAGE( std::regex_search( msg, m, actualRe ), "Could not parse creepage distance from: "
                                                                      << msg );

        double actual = std::stod( m[1].str() );
        BOOST_TEST_MESSAGE( wxString::Format( "creepage actual = %.4f mm", actual ) );

        BOOST_CHECK_MESSAGE( actual > 2.78, "Creepage path cut across the slot (actual " << actual
                                            << " mm <= 2.78 mm); it should wrap both corner arcs" );
    }
}


/**
 * Regression test for issue #24543: creepage DRC calculates an incorrect path
 * from rectangular, chamfered-rectangular and trapezoidal pads placed at an
 * arbitrary (non-orthogonal) rotation. Rounded-rectangle pads are not affected.
 *
 * The repro board has a capacitor footprint C4 with two THT rectangular pads
 * straddling an NPTH oval slot. One pad is rotated by a non-orthogonal angle.
 * For such a pad PAD::GetEffectiveShape() returns a SHAPE_SIMPLE (an arbitrary
 * polygon) rather than the axis-aligned SHAPE_RECT used at orthogonal angles.
 * CREEPAGE_GRAPH::Addshape() had no SH_SIMPLE case, so the rotated pad's copper
 * outline was silently dropped from the creepage graph. With no copper anchor
 * the path search snapped the violation to the nearest remaining feature - the
 * pad's NPTH hole - so the reported creepage path started at the hole instead
 * of the copper edge.
 *
 * The geometric assertion below verifies that both endpoints of the reported
 * creepage path lie on (or very near) the pad copper outlines, and crucially
 * that neither endpoint snaps to the interior of an NPTH hole.
 */
BOOST_FIXTURE_TEST_CASE( CreepageRotatedRectPadIssue24543, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24543/issue24543", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue24543" );

    struct ViolationInfo
    {
        std::shared_ptr<DRC_ITEM> item;
        VECTOR2I                  pos;
        std::vector<PCB_SHAPE>    pathShapes;
        int                       layer = 0;
    };

    std::vector<ViolationInfo> violations;
    BOARD_DESIGN_SETTINGS&     bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) != SEVERITY::RPT_SEVERITY_ERROR )
                    return;

                ViolationInfo vi;
                vi.item = aItem;
                vi.pos = aPos;
                vi.layer = aLayer;

                if( aPathGenerator )
                {
                    PCB_MARKER marker( aItem, aPos, aLayer );
                    aPathGenerator( &marker );
                    vi.pathShapes = marker.GetPath();
                }

                violations.push_back( vi );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( "Found " << violations.size() << " creepage violations" );

    // Locate the C4 pads to drive the geometric assertions.
    PAD* pad1 = nullptr;
    PAD* pad2 = nullptr;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        if( fp->GetReference() != wxT( "C4" ) )
            continue;

        for( PAD* p : fp->Pads() )
        {
            if( p->GetNumber() == wxT( "1" ) )
                pad1 = p;
            else if( p->GetNumber() == wxT( "2" ) )
                pad2 = p;
        }
    }

    BOOST_REQUIRE_MESSAGE( pad1 && pad2, "C4 pads 1 and 2 not found in board" );

    // The bug is specific to a non-orthogonal rotation, so confirm at least one C4 pad
    // is rotated off-axis. If neither were, GetEffectiveShape() would emit a SHAPE_RECT
    // and the original (axis-aligned) path would already be correct.
    auto isOrthogonal =
            []( const PAD* aPad )
            {
                double deg = aPad->GetOrientation().Normalize().AsDegrees();
                double mod = std::fmod( deg, 90.0 );
                return mod < 0.01 || mod > 89.99;
            };

    BOOST_REQUIRE_MESSAGE( !isOrthogonal( pad1 ) || !isOrthogonal( pad2 ), "Expected at least one C4 pad to be "
                                                                           "rotated off-axis" );

    const ViolationInfo* c4Violation = nullptr;

    for( const ViolationInfo& vi : violations )
    {
        if( vi.layer != F_Cu )
            continue;

        const KIID idA = vi.item->GetMainItemID();
        const KIID idB = vi.item->GetAuxItemID();
        const bool matchA = ( idA == pad1->m_Uuid || idA == pad2->m_Uuid );
        const bool matchB = ( idB == pad1->m_Uuid || idB == pad2->m_Uuid );

        if( matchA && matchB && idA != idB )
        {
            c4Violation = &vi;
            break;
        }
    }

    BOOST_REQUIRE_MESSAGE( c4Violation, "No F.Cu creepage violation reported between C4 pad1 and pad2" );

    BOOST_REQUIRE_GE( c4Violation->pathShapes.size(), 1u );

    // Collect every endpoint of the reported creepage path.
    std::vector<VECTOR2I> endpoints;

    for( const PCB_SHAPE& s : c4Violation->pathShapes )
    {
        endpoints.push_back( s.GetStart() );
        endpoints.push_back( s.GetEnd() );
    }

    const std::shared_ptr<SHAPE_POLY_SET>& poly1 = pad1->GetEffectivePolygon( F_Cu );
    const std::shared_ptr<SHAPE_POLY_SET>& poly2 = pad2->GetEffectivePolygon( F_Cu );

    BOOST_REQUIRE( poly1 && poly2 );
    BOOST_REQUIRE( poly1->OutlineCount() > 0 && poly2->OutlineCount() > 0 );

    // Distance from a point to the copper edge (outline), not the solid interior. A creepage
    // anchor sits on the copper boundary, so the outline distance is ~0 there. We measure
    // against the outline (rather than SHAPE_POLY_SET::SquaredDistance with aOutlineOnly,
    // which is unimplemented) so a point inside the copper annulus does not score as 0.
    const SHAPE_LINE_CHAIN& edge1 = poly1->COutline( 0 );
    const SHAPE_LINE_CHAIN& edge2 = poly2->COutline( 0 );

    // Distance of a point from the nearest NPTH hole centre. The footprint slot is an oval
    // hole centred between the two pads; a path endpoint that snapped to "the hole" sits
    // near the hole boundary, well inside the pad-to-pad gap and far from any pad copper.
    auto distToNearestHoleMM =
            [&]( const VECTOR2I& aPt ) -> double
            {
                double best = std::numeric_limits<double>::max();

                for( const PAD* p : m_board->GetPads() )
                {
                    if( p->GetAttribute() != PAD_ATTRIB::NPTH )
                        continue;

                    std::shared_ptr<SHAPE_SEGMENT> hole = p->GetEffectiveHoleShape();

                    if( !hole )
                        continue;

                    int      r = hole->GetWidth() / 2;
                    SEG::ecoord d = hole->GetSeg().SquaredDistance( aPt );
                    double      edgeDist = std::abs( std::sqrt( (double) d ) - r ) / 1e6;
                    best = std::min( best, edgeDist );
                }

                return best;
            };

    // Examine the two extreme endpoints (closest to each pad). The reported creepage path
    // should anchor on the pad copper edges. Allow a generous tolerance for the rotated-pad
    // outline approximation but flag the failure mode where an endpoint sits at the hole.
    double closestToPad1 = std::numeric_limits<double>::max();
    double closestToPad2 = std::numeric_limits<double>::max();
    VECTOR2I anchor1, anchor2;

    for( const VECTOR2I& pt : endpoints )
    {
        double d1 = std::sqrt( (double) edge1.SquaredDistance( pt ) ) / 1e6;
        double d2 = std::sqrt( (double) edge2.SquaredDistance( pt ) ) / 1e6;

        if( d1 < closestToPad1 )
        {
            closestToPad1 = d1;
            anchor1 = pt;
        }

        if( d2 < closestToPad2 )
        {
            closestToPad2 = d2;
            anchor2 = pt;
        }
    }

    BOOST_TEST_MESSAGE( wxString::Format( "Path anchor nearest pad1 at (%.4f,%.4f) mm, dist-to-copper %.4f mm, "
                                          "dist-to-hole %.4f mm",
                                          anchor1.x / 1e6, anchor1.y / 1e6,
                                          closestToPad1,
                                          distToNearestHoleMM( anchor1 ) ) );
    BOOST_TEST_MESSAGE( wxString::Format( "Path anchor nearest pad2 at (%.4f,%.4f) mm, dist-to-copper %.4f mm, "
                                          "dist-to-hole %.4f mm",
                                          anchor2.x / 1e6, anchor2.y / 1e6,
                                          closestToPad2,
                                          distToNearestHoleMM( anchor2 ) ) );

    // Core assertion: the creepage path must terminate on each pad's copper outline.
    // Before the fix the rotated pad contributes no copper anchor, so the path endpoint
    // nearest that pad lands on the NPTH hole boundary instead - tens of mm of copper
    // distance away, but right on the hole.
    BOOST_CHECK_MESSAGE( closestToPad1 < 0.05, wxString::Format( "Creepage path endpoint nearest C4 pad1 is %.4f mm "
                                                                 "from the pad copper outline; it should anchor on "
                                                                 "the copper. dist-to-hole=%.4f mm",
                                                                 closestToPad1,
                                                                 distToNearestHoleMM( anchor1 ) ) );

    BOOST_CHECK_MESSAGE( closestToPad2 < 0.05, wxString::Format( "Creepage path endpoint nearest C4 pad2 is %.4f mm "
                                                                 "from the pad copper outline; it should anchor on "
                                                                 "the copper. dist-to-hole=%.4f mm",
                                                                 closestToPad2,
                                                                 distToNearestHoleMM( anchor2 ) ) );

    // The path must reach the copper of BOTH pads. The #24543 signature is that the rotated
    // pad contributes no copper anchor at all, so its endpoint snaps onto the NPTH hole edge
    // (right on the hole, far from any copper). Anchoring around the hole on intermediate
    // vertices is legitimate; what is not legitimate is an anchor sitting on the hole instead
    // of the copper. Verify each pad anchor is on copper and not pinned to the hole.
    BOOST_CHECK_MESSAGE( distToNearestHoleMM( anchor1 ) > 0.1 || closestToPad1 < 0.05,
                         wxString::Format( "Creepage path anchor for C4 pad1 is pinned to the NPTH hole edge "
                                           "(%.4f mm) instead of the pad copper (%.4f mm).",
                                           distToNearestHoleMM( anchor1 ),
                                           closestToPad1 ) );

    BOOST_CHECK_MESSAGE( distToNearestHoleMM( anchor2 ) > 0.1 || closestToPad2 < 0.05,
                         wxString::Format( "Creepage path anchor for C4 pad2 is pinned to the NPTH hole edge "
                                           "(%.4f mm) instead of the pad copper (%.4f mm).",
                                           distToNearestHoleMM( anchor2 ),
                                           closestToPad2 ) );
}


/**
 * Regression test for issue #24544: the creepage DRC path around a partially
 * rounded-rectangle slot on Edge.Cuts (a gr_rect with a corner radius) that
 * separates the two C4 pads of a footprint rotated to a non-orthogonal angle.
 *
 * #24544 was reported as #24543 "plus one extra problem": the path both started
 * at the pad hole and did not respect the slot's curved ends. The root cause of
 * BOTH symptoms is the same dropped rotated-pad copper outline fixed in #24543
 * (CREEPAGE_GRAPH::Addshape() had no SH_SIMPLE case). With the pad copper anchor
 * restored, the shortest creepage path correctly wraps a rounded end of the
 * slot, hugging the arc rather than cutting across the slot interior; the slot's
 * own rounded-rectangle modelling (commit "Model rounded-rect Edge.Cuts slots in
 * creepage") was already correct. There is no separate curve-handling defect.
 *
 * This test locks in the corrected behaviour: the reported creepage path between
 * the two pads must (1) never pass through the slot interior and (2) run flush
 * against a rounded end of the slot. It fails without the #24543 fix (the pad
 * pair reports no usable path) and passes with it.
 */
BOOST_FIXTURE_TEST_CASE( CreepageRoundedSlotIssue24544, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24544/issue24544", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue24544" );

    struct ViolationInfo
    {
        std::shared_ptr<DRC_ITEM> item;
        VECTOR2I                  pos;
        std::vector<PCB_SHAPE>    pathShapes;
        int                       layer = 0;
    };

    std::vector<ViolationInfo> violations;
    BOARD_DESIGN_SETTINGS&     bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) != SEVERITY::RPT_SEVERITY_ERROR )
                    return;

                ViolationInfo vi;
                vi.item = aItem;
                vi.pos = aPos;
                vi.layer = aLayer;

                if( aPathGenerator )
                {
                    PCB_MARKER marker( aItem, aPos, aLayer );
                    aPathGenerator( &marker );
                    vi.pathShapes = marker.GetPath();
                }

                violations.push_back( vi );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( "Found " << violations.size() << " creepage violations" );

    // Recover the rounded-rectangle slot geometry from Edge.Cuts. The repro draws the slot
    // as a gr_rect with a positive corner radius. We use the geometry directly (rather than a
    // hard-coded constant) so the test tracks the data file.
    VECTOR2I slotStart, slotEnd;
    int      slotRadius = 0;
    bool     slotFound = false;

    for( BOARD_ITEM* item : m_board->Drawings() )
    {
        PCB_SHAPE* s = dynamic_cast<PCB_SHAPE*>( item );

        if( !s || !s->IsOnLayer( Edge_Cuts ) )
            continue;

        if( s->GetShape() != SHAPE_T::RECTANGLE || s->GetCornerRadius() <= 0 )
            continue;

        slotStart = s->GetStart();
        slotEnd = s->GetEnd();
        slotRadius = s->GetCornerRadius();
        slotFound = true;
        break;
    }

    BOOST_REQUIRE_MESSAGE( slotFound, "Rounded-rectangle slot not found on Edge.Cuts" );

    const int x1 = std::min( slotStart.x, slotEnd.x );
    const int y1 = std::min( slotStart.y, slotEnd.y );
    const int x2 = std::max( slotStart.x, slotEnd.x );
    const int y2 = std::max( slotStart.y, slotEnd.y );
    const int r = slotRadius;

    BOOST_TEST_MESSAGE( wxString::Format( "Rounded slot box (%.4f,%.4f)-(%.4f,%.4f) mm, corner radius %.4f mm",
                                          x1 / 1e6, y1 / 1e6,
                                          x2 / 1e6, y2 / 1e6,
                                          r / 1e6 ) );

    // Build the exact rounded-rectangle slot outline as a polygon so we can test whether a
    // creepage path segment ever crosses into the slot interior. A correct path that respects
    // the rounded ends wraps the curved boundary and stays out of the slot region entirely.
    SHAPE_POLY_SET slotPoly;
    slotPoly.NewOutline();

    const int ERR = 1000;   // arc approximation error, 1 um

    // Top edge (left arc end -> right arc end), then right arc, bottom edge, left arc.
    slotPoly.Append( x1 + r, y1 );
    slotPoly.Append( x2 - r, y1 );

    auto appendArc =
            [&]( const VECTOR2I& aCenter, const EDA_ANGLE& aStart, const EDA_ANGLE& aEnd )
            {
                VECTOR2I  startPt( aCenter.x + KiROUND( r * aStart.Cos() ),
                                   aCenter.y + KiROUND( r * aStart.Sin() ) );
                SHAPE_ARC realArc( aCenter, startPt, aEnd - aStart, 0 );
                SHAPE_LINE_CHAIN chain = realArc.ConvertToPolyline( ERR );

                for( int i = 0; i < chain.PointCount(); ++i )
                    slotPoly.Append( chain.CPoint( i ) );
            };

    // Right-side end cap: from (x2-r, y1) sweeping to (x2-r, y2) through (x2, y1+r)..(x2, y2-r).
    appendArc( { x2 - r, y1 + r }, EDA_ANGLE( -90.0, DEGREES_T ), EDA_ANGLE( 0.0, DEGREES_T ) );

    if( ( y2 - y1 ) > 2 * r )
        appendArc( { x2 - r, y2 - r }, EDA_ANGLE( 0.0, DEGREES_T ), EDA_ANGLE( 90.0, DEGREES_T ) );

    slotPoly.Append( x2 - r, y2 );
    slotPoly.Append( x1 + r, y2 );

    // Left-side end cap.
    appendArc( { x1 + r, y2 - r }, EDA_ANGLE( 90.0, DEGREES_T ), EDA_ANGLE( 180.0, DEGREES_T ) );

    if( ( y2 - y1 ) > 2 * r )
        appendArc( { x1 + r, y1 + r }, EDA_ANGLE( 180.0, DEGREES_T ), EDA_ANGLE( 270.0, DEGREES_T ) );

    slotPoly.Outline( 0 ).SetClosed( true );

    // Identify the creepage violation whose path wraps the slot. We accept any F.Cu creepage
    // violation reported between two C4 pads (the pair separated by the slot).
    PAD* pad1 = nullptr;
    PAD* pad2 = nullptr;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        if( fp->GetReference() != wxT( "C4" ) )
            continue;

        for( PAD* p : fp->Pads() )
        {
            if( p->GetNumber() == wxT( "1" ) )
                pad1 = p;
            else if( p->GetNumber() == wxT( "2" ) )
                pad2 = p;
        }
    }

    BOOST_REQUIRE_MESSAGE( pad1 && pad2, "C4 pads 1 and 2 not found in board" );

    // The #24543 root cause only triggers when a pad is rotated off-axis (so GetEffectiveShape()
    // emits a SHAPE_SIMPLE rather than an axis-aligned SHAPE_RECT). Confirm the precondition so a
    // future data drift to orthogonal pads cannot silently neuter this regression.
    auto isOrthogonal =
            []( const PAD* aPad )
            {
                double deg = aPad->GetOrientation().Normalize().AsDegrees();
                double mod = std::fmod( deg, 90.0 );
                return mod < 0.01 || mod > 89.99;
            };

    BOOST_REQUIRE_MESSAGE( !isOrthogonal( pad1 ) || !isOrthogonal( pad2 ), "Expected at least one C4 pad to be "
                                                                           "rotated off-axis" );

    const ViolationInfo* slotViolation = nullptr;

    for( const ViolationInfo& vi : violations )
    {
        if( vi.layer != F_Cu )
            continue;

        const KIID idA = vi.item->GetMainItemID();
        const KIID idB = vi.item->GetAuxItemID();
        const bool matchA = ( idA == pad1->m_Uuid || idA == pad2->m_Uuid );
        const bool matchB = ( idB == pad1->m_Uuid || idB == pad2->m_Uuid );

        if( matchA && matchB && idA != idB && !vi.pathShapes.empty() )
        {
            slotViolation = &vi;
            break;
        }
    }

    BOOST_REQUIRE_MESSAGE( slotViolation, "No creepage violation reported between C4 pad1 and pad2" );

    // Densify the path into a point list. ARC path shapes are expanded along their true arc so
    // that a path correctly hugging the slot's rounded end is NOT misread as cutting the chord.
    std::vector<VECTOR2I> pathPts;

    auto pushPt = [&]( const VECTOR2I& aPt )
    {
        if( pathPts.empty() || pathPts.back() != aPt )
            pathPts.push_back( aPt );
    };

    for( const PCB_SHAPE& s : slotViolation->pathShapes )
    {
        BOOST_TEST_MESSAGE( wxString::Format( "  path shape type=%d start(%.4f,%.4f) end(%.4f,%.4f) mid(%.4f,%.4f)",
                                              (int) s.GetShape(),
                                              s.GetStart().x / 1e6, s.GetStart().y / 1e6,
                                              s.GetEnd().x / 1e6, s.GetEnd().y / 1e6,
                                              s.GetArcMid().x / 1e6, s.GetArcMid().y / 1e6 ) );

        if( s.GetShape() == SHAPE_T::ARC )
        {
            SHAPE_ARC        arc( s.GetStart(), s.GetArcMid(), s.GetEnd(), 0 );
            SHAPE_LINE_CHAIN chain = arc.ConvertToPolyline( 1000 );

            for( int i = 0; i < chain.PointCount(); ++i )
                pushPt( chain.CPoint( i ) );
        }
        else
        {
            pushPt( s.GetStart() );
            pushPt( s.GetEnd() );
        }
    }

    BOOST_REQUIRE_MESSAGE( pathPts.size() >= 2, "Reported creepage path has no usable geometry" );

    // (1) The path must respect the slot boundary - no point may fall inside the slot interior.
    // Sample each path span and the densified arc points against the true rounded-slot polygon.
    double   maxInsideMM = 0.0;
    VECTOR2I worstInside;

    for( size_t i = 0; i + 1 < pathPts.size(); ++i )
    {
        const VECTOR2I& a = pathPts[i];
        const VECTOR2I& b = pathPts[i + 1];
        const int       steps = 32;

        for( int k = 0; k <= steps; ++k )
        {
            VECTOR2I pt = a + ( b - a ) * k / steps;

            if( slotPoly.Contains( pt ) )
            {
                double depth = std::sqrt( (double) slotPoly.COutline( 0 ).SquaredDistance( pt ) ) / 1e6;

                if( depth > maxInsideMM )
                {
                    maxInsideMM = depth;
                    worstInside = pt;
                }
            }
        }
    }

    BOOST_TEST_MESSAGE( wxString::Format( "Path has %d shapes; deepest excursion into the slot interior is %.4f mm at "
                                          "(%.4f,%.4f)",
                                          (int) slotViolation->pathShapes.size(),
                                          maxInsideMM,
                                          worstInside.x / 1e6, worstInside.y / 1e6 ) );

    BOOST_CHECK_MESSAGE( maxInsideMM < 0.02, wxString::Format( "Creepage path passes through the slot interior by %.4f "
                                                               "mm at (%.4f,%.4f); it must route around the slot.",
                                                               maxInsideMM,
                                                               worstInside.x / 1e6, worstInside.y / 1e6 ) );

    // (2) The path must actually follow the CURVED part of a rounded end, not merely the straight
    // side between the two corners. The four rounded corners occupy the quadrants where x is within
    // r of a short end AND y is within r of a long side; only there does the boundary curve. A
    // point that is flush against the outline inside one of those quadrants proves the path hugged
    // an arc. A path that cuts a chord across the corner never touches the rounded boundary there.
    auto onRoundedCorner =
            [&]( const VECTOR2I& aPt ) -> bool
            {
                bool inEndBand = ( aPt.x < x1 + r ) || ( aPt.x > x2 - r );
                bool inSideBand = ( aPt.y < y1 + r ) || ( aPt.y > y2 - r );

                if( !inEndBand || !inSideBand )
                    return false;

                double distToOutline =
                        std::sqrt( (double) slotPoly.COutline( 0 ).SquaredDistance( aPt ) ) / 1e6;

                return distToOutline < 0.02;
            };

    bool wrapsRoundedCorner = false;

    for( const VECTOR2I& pt : pathPts )
    {
        if( onRoundedCorner( pt ) )
        {
            wrapsRoundedCorner = true;
            break;
        }
    }

    BOOST_CHECK_MESSAGE( wrapsRoundedCorner, "Creepage path does not run flush against a rounded corner of the slot; "
                                             "it is not respecting the slot's curved boundary." );
}


/**
 * Regression test for issue #24286: creepage DRC calculates incorrect path
 * between two THT pads when an NPTH oval slot lies between them.
 *
 * The repro board has a polarized capacitor footprint C4 with two THT pads
 * straddling an NPTH oval slot. Both pads are on the 'Sitove' netclass with a
 * 5 mm creepage rule. The expected behaviour is that the creepage path between
 * the pads must travel around the NPTH slot boundary, not straight through the
 * slot interior. Before the fix the candidate-path midpoint test used a board
 * outline polygon that did not have NPTH holes subtracted, so the direct
 * (interior) path was accepted as valid and the reported violation distance
 * was understated.
 */
BOOST_FIXTURE_TEST_CASE( CreepageNPTHBetweenPadsIssue24286, DRC_CREEPAGE_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24286/issue24286", m_board );

    BOOST_REQUIRE_MESSAGE( m_board, "Failed to load board issue24286" );

    struct ViolationInfo
    {
        std::shared_ptr<DRC_ITEM> item;
        VECTOR2I                  pos;
        std::vector<PCB_SHAPE>    pathShapes;
        int                       layer;
    };

    std::vector<ViolationInfo> violations;
    BOARD_DESIGN_SETTINGS&     bds = m_board->GetDesignSettings();

    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine, "DRC engine not initialized" );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_CREEPAGE] = SEVERITY::RPT_SEVERITY_ERROR;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( bds.GetSeverity( aItem->GetErrorCode() ) != SEVERITY::RPT_SEVERITY_ERROR )
                    return;

                ViolationInfo vi;
                vi.item = aItem;
                vi.pos = aPos;
                vi.layer = aLayer;

                if( aPathGenerator )
                {
                    PCB_MARKER marker( aItem, aPos, aLayer );
                    aPathGenerator( &marker );
                    vi.pathShapes = marker.GetPath();
                }

                violations.push_back( vi );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    bds.m_DRCEngine->ClearViolationHandler();

    BOOST_TEST_MESSAGE( wxString::Format( "Found %d creepage violations", (int) violations.size() ) );

    for( const ViolationInfo& vi : violations )
    {
        BOOST_TEST_MESSAGE( wxString::Format( "  layer=%d arrow=(%.4f,%.4f) shapes=%d msg=%s",
                                              vi.layer,
                                              vi.pos.x / 1e6, vi.pos.y / 1e6,
                                              (int) vi.pathShapes.size(),
                                              vi.item->GetErrorMessage( false ) ) );

        for( size_t j = 0; j < vi.pathShapes.size(); j++ )
        {
            const PCB_SHAPE& s = vi.pathShapes[j];

            if( s.GetShape() == SHAPE_T::SEGMENT )
            {
                BOOST_TEST_MESSAGE( wxString::Format( "    [%zu] SEG: (%.4f,%.4f)->(%.4f,%.4f)", j,
                                                      s.GetStart().x / 1e6, s.GetStart().y / 1e6,
                                                      s.GetEnd().x / 1e6, s.GetEnd().y / 1e6 ) );
            }
            else if( s.GetShape() == SHAPE_T::ARC )
            {
                BOOST_TEST_MESSAGE( wxString::Format( "    [%zu] ARC: (%.4f,%.4f)->(%.4f,%.4f) c=(%.4f,%.4f)", j,
                                                      s.GetStart().x / 1e6, s.GetStart().y / 1e6,
                                                      s.GetEnd().x / 1e6, s.GetEnd().y / 1e6,
                                                      s.GetCenter().x / 1e6, s.GetCenter().y / 1e6 ) );
            }
        }
    }

    // Locate the C4 pads to drive the geometric assertions.
    PAD* pad1 = nullptr;
    PAD* pad2 = nullptr;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        if( fp->GetReference() != wxT( "C4" ) )
            continue;

        for( PAD* p : fp->Pads() )
        {
            if( p->GetNumber() == wxT( "1" ) )
                pad1 = p;
            else if( p->GetNumber() == wxT( "2" ) )
                pad2 = p;
        }
    }

    BOOST_REQUIRE_MESSAGE( pad1 && pad2, "C4 pads 1 and 2 not found in board" );

    const VECTOR2I p1Pos = pad1->GetPosition();
    const VECTOR2I p2Pos = pad2->GetPosition();
    const SEG      directSeg( p1Pos, p2Pos );
    const double   directDist = ( p2Pos - p1Pos ).EuclideanNorm() / 1e6;

    BOOST_TEST_MESSAGE( wxString::Format( "C4 pad1 at (%.4f, %.4f) mm, pad2 at (%.4f, %.4f) mm, center-to-center "
                                          "%.4f mm",
                                          p1Pos.x / 1e6, p1Pos.y / 1e6,
                                          p2Pos.x / 1e6, p2Pos.y / 1e6,
                                          directDist ) );

    // Find the violation reported between pad1 and pad2 on the F.Cu layer. The bug
    // surfaces specifically on F.Cu (the user-reported "incorrect" path); B.Cu is
    // separately reported and not the regression target here.
    const ViolationInfo* c4Violation = nullptr;

    for( const ViolationInfo& vi : violations )
    {
        if( vi.layer != F_Cu )
            continue;

        const KIID idA = vi.item->GetMainItemID();
        const KIID idB = vi.item->GetAuxItemID();
        const bool matchA = ( idA == pad1->m_Uuid || idA == pad2->m_Uuid );
        const bool matchB = ( idB == pad1->m_Uuid || idB == pad2->m_Uuid );

        if( matchA && matchB && idA != idB )
        {
            c4Violation = &vi;
            break;
        }
    }

    BOOST_REQUIRE_MESSAGE( c4Violation, "No F.Cu creepage violation reported between C4 pad1 and pad2" );

    BOOST_TEST_MESSAGE( wxString::Format( "C4 violation: layer=%d shapes=%d arrow=(%.4f, %.4f) mm",
                                          c4Violation->layer,
                                          (int) c4Violation->pathShapes.size(),
                                          c4Violation->pos.x / 1e6, c4Violation->pos.y / 1e6 ) );

    BOOST_REQUIRE_GE( c4Violation->pathShapes.size(), 1u );

    // Sum the geometric length of the reported path.
    double pathLen = 0.0;

    for( const PCB_SHAPE& s : c4Violation->pathShapes )
    {
        if( s.GetShape() == SHAPE_T::SEGMENT )
        {
            pathLen += ( s.GetEnd() - s.GetStart() ).EuclideanNorm() / 1e6;
        }
        else if( s.GetShape() == SHAPE_T::ARC )
        {
            EDA_SHAPE arc( SHAPE_T::ARC, 0, FILL_T::NO_FILL );
            arc.SetArcGeometry( s.GetStart(), s.GetArcMid(), s.GetEnd() );
            pathLen += arc.GetLength() / 1e6;
        }
    }

    BOOST_TEST_MESSAGE( wxString::Format( "C4 path total length: %.4f mm (direct: %.4f mm)",
                                          pathLen,
                                          directDist ) );

    // Path must not cut through the NPTH slot interior. The capacitor is centred on the
    // NPTH oval so the direct centre-to-centre segment runs straight through the slot.
    // A correct creepage path must wrap around the slot, so every segment of the reported
    // path must lie at least 0.4 mm (half the slot's short axis, minus a 100 um tolerance)
    // off the direct line.
    bool pathLeavesDirectLine = false;

    for( const PCB_SHAPE& s : c4Violation->pathShapes )
    {
        const int distStart = directSeg.Distance( s.GetStart() );
        const int distEnd   = directSeg.Distance( s.GetEnd() );

        if( distStart > 400000 || distEnd > 400000 )
        {
            pathLeavesDirectLine = true;
            break;
        }
    }

    BOOST_CHECK_MESSAGE( pathLeavesDirectLine, "Creepage path between C4 pads stays on the centre line of the "
                                               "NPTH slot, indicating it cuts through the slot interior instead "
                                               "of going around it." );

    // The actual surface creepage between two THT pads centred on a 4mm x 1mm NPTH slot
    // must be appreciably longer than the centre-to-centre distance. A direct-through-slot
    // path would report ~ directDist - 1.6 mm (subtracting the two pad radii). The correct
    // path wraps around the slot end caps, adding at least the short-axis radius twice
    // (~1 mm) plus an arc length. Require the reported distance to exceed the direct
    // centre-to-centre distance (with a small margin) as a coarse sanity check on the
    // routing geometry.
    BOOST_CHECK_MESSAGE( pathLen >= directDist - 0.1, wxString::Format( "Reported creepage path length %.4f mm is "
                                                                        "shorter than the pad-centre to pad-centre "
                                                                        "distance %.4f mm, which is impossible for "
                                                                        "a path that routes around the NPTH slot.",
                                                                        pathLen,
                                                                        directDist ) );

    // Parse the violation message's reported "actual N.NNNN mm" and verify it lies in the
    // expected range. Before the fix the creepage validator rejected legitimate tangent
    // paths to BE_SHAPE_ARC obstacles (it failed to ignore the obstacle's own parent for
    // arc shapes), forcing Dijkstra onto a longer fallback that connected through arc
    // endpoints. The reported distance landed around 4.5 mm. With the fix the path uses
    // proper tangent points and the reported distance drops below 4 mm.
    wxString errMsg = c4Violation->item->GetErrorMessage( false );
    double   reportedActual = 0.0;
    int      actualPos = errMsg.Find( wxT( "actual " ) );

    BOOST_REQUIRE_MESSAGE( actualPos != wxNOT_FOUND, "Could not find 'actual' in error message: " << errMsg );

    wxString tail = errMsg.Mid( actualPos + 7 );
    int      spacePos = tail.Find( ' ' );

    if( spacePos != wxNOT_FOUND )
        tail = tail.Left( spacePos );

    BOOST_REQUIRE_MESSAGE( tail.ToDouble( &reportedActual ), "Could not parse reported actual from: " << tail );

    BOOST_CHECK_MESSAGE( reportedActual < 4.0, wxString::Format( "Reported creepage actual %.4f mm exceeds 4 mm; this "
                                                                 "indicates the validator is still falling back to "
                                                                 "arc-endpoint connections instead of tangent-on-arc "
                                                                 "paths.",
                                                                 reportedActual ) );
}


/**
 * Regression test for the early rejection in CU_SHAPE_CIRCLE::Paths( const BE_SHAPE_CIRCLE& ).
 * The path that must clear the target is the external tangent sqrt(dist^2 - R2^2) - R1 outside
 * the hole, or the radial gap R2 - dist - R1 inside it. Both are shorter than the centre
 * distance. These cases put the centres beyond the target and the surfaces inside it, where a
 * prune on the centre distance drops the pair.
 */
namespace
{
    // Callers select a side by index, so a reachable pair always yields both tangents
    constexpr size_t TANGENTS_PER_PAIR = 2;
}


BOOST_AUTO_TEST_CASE( CreepageCircleToHoleKeepsReachableTangent )
{
    const double R1 = pcbIUScale.mmToIU( 0.1 );
    const int    R2 = pcbIUScale.mmToIU( 10.0 );
    const int    dist = pcbIUScale.mmToIU( 10.2 );
    const double maxWeight = pcbIUScale.mmToIU( 9.0 );

    const double expectedWeight = sqrt( (double) dist * dist - (double) R2 * R2 ) - R1;

    // Outside the hole, centres beyond the target, tangent inside it
    BOOST_REQUIRE_GT( dist, R2 );
    BOOST_REQUIRE_GT( dist, maxWeight );
    BOOST_REQUIRE_LT( expectedWeight, maxWeight );

    CU_SHAPE_CIRCLE copper( VECTOR2I( 0, 0 ), R1 );
    BE_SHAPE_CIRCLE hole( VECTOR2I( dist, 0 ), R2 );

    std::vector<PATH_CONNECTION> paths = copper.Paths( hole, maxWeight, maxWeight * maxWeight );

    BOOST_REQUIRE_EQUAL( paths.size(), TANGENTS_PER_PAIR );

    for( const PATH_CONNECTION& pc : paths )
        BOOST_CHECK_CLOSE( pc.weight, expectedWeight, 0.1 );
}


BOOST_AUTO_TEST_CASE( CreepageCircleInsideHoleKeepsRadialGap )
{
    const double R1 = pcbIUScale.mmToIU( 0.1 );
    const int    R2 = pcbIUScale.mmToIU( 10.0 );
    const int    dist = pcbIUScale.mmToIU( 9.0 );
    const double maxWeight = pcbIUScale.mmToIU( 6.0 );

    const double expectedWeight = R2 - dist - R1;

    // Inside the hole, centres beyond the target, radial gap inside it
    BOOST_REQUIRE_LE( dist, R2 );
    BOOST_REQUIRE_GT( dist, maxWeight );
    BOOST_REQUIRE_LT( expectedWeight, maxWeight );

    CU_SHAPE_CIRCLE copper( VECTOR2I( 0, 0 ), R1 );
    BE_SHAPE_CIRCLE hole( VECTOR2I( dist, 0 ), R2 );

    std::vector<PATH_CONNECTION> paths = copper.Paths( hole, maxWeight, maxWeight * maxWeight );

    BOOST_REQUIRE_EQUAL( paths.size(), TANGENTS_PER_PAIR );

    for( const PATH_CONNECTION& pc : paths )
        BOOST_CHECK_CLOSE( pc.weight, expectedWeight, 0.1 );
}


/**
 * Regression test for issue #24524: creepage DRC computed an incorrect path
 * around the rounded end of a fully-rounded (stadium) rectangle slot on
 * Edge.Cuts. A horizontal stadium models its rounded ends as semicircular
 * caps; if a cap is swept over the inner half of its circle it bulges into the
 * slot instead of away from it, and the creepage path then cuts through the
 * wrong side of the rounded end.
 *
 * These tests drive the two production code paths that consume the cap
 * geometry: SegmentIntersectsBoard (validates candidate paths) and
 * CREEPAGE_GRAPH::TransformEdgeToCreepShapes (builds the boundary arcs the
 * graph routes around). Both must place the caps on the outer side.
 */
namespace
{
    // Build a horizontal stadium slot: 20 mm wide, 2 mm tall, 1 mm corner radius.
    // The left cap is centered at (1, 1) mm and the right cap at (19, 1) mm.
    PCB_SHAPE MakeHorizontalStadium()
    {
        PCB_SHAPE slot( nullptr, SHAPE_T::RECTANGLE );

        slot.SetStart( VECTOR2I( 0, 0 ) );
        slot.SetEnd( VECTOR2I( pcbIUScale.mmToIU( 20 ), pcbIUScale.mmToIU( 2 ) ) );
        slot.SetCornerRadius( pcbIUScale.mmToIU( 1 ) );

        return slot;
    }
}


// A path segment crossing the outer apex of a cap must be reported as crossing
// the board edge (return value false), while a segment grazing the inner half
// of the same circle stays inside the slot and must read as clear (true).
BOOST_AUTO_TEST_CASE( CreepageStadiumCapsBlockOuterSide )
{
    PCB_SHAPE                       slot = MakeHorizontalStadium();
    std::vector<BOARD_ITEM*>        edges = { &slot };
    std::vector<const BOARD_ITEM*>  dontTest;

    const int oneMM = pcbIUScale.mmToIU( 1 );
    const int halfMM = pcbIUScale.mmToIU( 0.5 );

    // Left cap apex sits at (0, 1) mm. A horizontal probe through it must be blocked.
    VECTOR2I leftOuterA( -halfMM, oneMM );
    VECTOR2I leftOuterB( halfMM, oneMM );
    BOOST_CHECK( !SegmentIntersectsBoard( leftOuterA, leftOuterB, edges, dontTest, 0 ) );

    // Right cap apex sits at (20, 1). A horizontal probe through it must be blocked.
    VECTOR2I rightOuterA( pcbIUScale.mmToIU( 19.5 ), oneMM );
    VECTOR2I rightOuterB( pcbIUScale.mmToIU( 20.5 ), oneMM );
    BOOST_CHECK( !SegmentIntersectsBoard( rightOuterA, rightOuterB, edges, dontTest, 0 ) );

    // A probe across the inner half of the left cap's circle (around (2, 1)) lies
    // inside the slot, away from any real boundary, so it must read as clear. A cap
    // mistakenly swept over the inner half would model a boundary here and block it.
    VECTOR2I innerA( pcbIUScale.mmToIU( 1.5 ), oneMM );
    VECTOR2I innerB( pcbIUScale.mmToIU( 2.5 ), oneMM );
    BOOST_CHECK( SegmentIntersectsBoard( innerA, innerB, edges, dontTest, 0 ) );
}


// The decomposition feeding the routing graph must emit two cap arcs whose
// swept midpoints fall on the outer side of each cap center.
BOOST_AUTO_TEST_CASE( CreepageStadiumCapsArcOutward )
{
    BOARD          board;
    CREEPAGE_GRAPH graph( board );
    PCB_SHAPE      slot = MakeHorizontalStadium();

    graph.m_boardEdge.push_back( &slot );
    graph.TransformEdgeToCreepShapes();

    std::vector<CREEP_SHAPE*> arcs;

    for( const std::unique_ptr<CREEP_SHAPE>& shape : graph.m_shapeCollection )
    {
        if( shape && shape->GetType() == CREEP_SHAPE::TYPE::ARC )
            arcs.push_back( shape.get() );
    }

    BOOST_REQUIRE_EQUAL( arcs.size(), 2u );

    const int oneMM = pcbIUScale.mmToIU( 1 );

    for( CREEP_SHAPE* arc : arcs )
    {
        VECTOR2I  center = arc->GetPos();
        EDA_ANGLE midAngle = ( arc->GetStartAngle() + arc->GetEndAngle() ) / 2.0;
        double    apexX = center.x + arc->GetRadius() * midAngle.Cos();

        BOOST_CHECK_EQUAL( arc->GetRadius(), oneMM );

        if( center.x < pcbIUScale.mmToIU( 10 ) )
            BOOST_CHECK_LT( apexX, center.x ); // left cap bulges left
        else
            BOOST_CHECK_GT( apexX, center.x ); // right cap bulges right
    }
}
