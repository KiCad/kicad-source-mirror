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

#include <tuple>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <qa_utils/file_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <pad.h>
#include <pcb_track.h>
#include <pcb_marker.h>
#include <footprint.h>
#include <zone.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <drc/drc_rule_parser.h>
#include <netlist_reader/pcb_netlist.h>
#include <settings/settings_manager.h>
#include <widgets/report_severity.h>
#include <qa_utils/file_utils.h>
#include <drc/rule_editor/drc_re_vias_under_smd_constraint_data.h>
#include <wx/ffile.h>

#include <fstream>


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


BOOST_FIXTURE_TEST_CASE( DRCFalsePositiveRegressions, DRC_REGRESSION_TEST_FIXTURE )
{
    // These documents at one time flagged DRC errors that they shouldn't have.

    std::vector<wxString> tests = {
        "issue4139",             // DRC fails wrongly with minimally-spaced pads at 45 degree
        "issue4774",             // Shape collisions missing SH_POLY_SET
        "issue5978",             // Hole clearance violation with non-copper pad
        "issue5990",             // DRC flags a board edge clearance violation although the clearance is respected
        "issue6443",             // Wrong DRC and rendering of THT pads with selective inner copper layers
        "issue7567",             // DRC constraint to disallow holes gets SMD pads also
        "issue7975",             // Differential pair gap out of range fault by DRC
        "issue8407",             // PCBNEW: Arc for diff pair has clearance DRC error
        "issue10906",            // Soldermask bridge for only one object
        "issue12609",            // Arc collison edge case
        "issue14412",            // Solder mask bridge between pads in a net-tie pad group
        "issue15280",            // Very wide spokes mis-counted as being single spoke
        "issue14008",            // Net-tie clearance error
        "issue17967/issue17967", // Arc dp coupling
        "issue18203",            // DRC error due to colliding arc and circle
        "issue18839",            // False positive board edge clearance between concentric arcs
        "issue26293",            // False clearance between a free pad and a same-net track
        "unconnected-netnames/unconnected-netnames", // Raised false schematic partity error
        "net_tie_drc",                               // Net tie bridging soldermask DRC test
        "net_tie_hole_clearance",                    // Net-tie hole clearance with layer-changing copper
        "issue24974",                    // Net-tie graphic copper on last pad, UUID-order-independent exemption
        "diff_pair_uncoupled_tuning_drc" // Tuning pattern length wrongly counted as uncoupled
    };

    for( const wxString& relPath : tests )
    {
        KI_TEST::LoadBoard( m_settingsManager, relPath, m_board );
        // Do not refill zones here because this is testing the DRC engine, not the zone filler

        std::vector<DRC_ITEM>  violations;
        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

        // Disable DRC tests not useful or not handled in this testcase
        bds.m_DRCSeverities[ DRCE_INVALID_OUTLINE ] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[ DRCE_UNCONNECTED_ITEMS ] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[ DRCE_COPPER_SLIVER ] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[ DRCE_STARVED_THERMAL ] = SEVERITY::RPT_SEVERITY_IGNORE;
        // These DRC tests are not useful and do not work because they need a footprint library
        // associated to the board
        bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_ISSUES ] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;

        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                     const std::function<void( PCB_MARKER* )>& aPathGenerator )
                {
                    if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                        violations.push_back( *aItem );
                } );

        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

        if( violations.empty() )
        {
            BOOST_CHECK_EQUAL( 1, 1 );  // quiet "did not check any assertions" warning
            BOOST_TEST_MESSAGE( wxString::Format( "DRC regression: %s, passed", relPath ) );
        }
        else
        {
            UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::INCH );

            wxString report;
            BOARD_RC_ITEM_RESOLVER resolver( *m_board );

            for( const DRC_ITEM& item : violations )
                report += item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver );

            BOOST_ERROR( wxString::Format( "DRC regression: %s\n"
                                           "%d violations found (expected 0)\n"
                                           "%s",
                                           relPath,
                                           (int) violations.size(),
                                           report ) );
        }
    }
}


BOOST_FIXTURE_TEST_CASE( DRCFalseNegativeRegressions, DRC_REGRESSION_TEST_FIXTURE )
{
    // These documents at one time failed to catch DRC errors that they should have

    std::map<int, SEVERITY> issue19325_ignore, issue22102_ignore, issue18142_ignore;
    issue19325_ignore[DRCE_DRILLED_HOLES_TOO_CLOSE] = SEVERITY::RPT_SEVERITY_IGNORE;
    issue22102_ignore[DRCE_UNCONNECTED_ITEMS] = SEVERITY::RPT_SEVERITY_IGNORE;
    issue22102_ignore[DRCE_DANGLING_TRACK] = SEVERITY::RPT_SEVERITY_IGNORE;
    issue18142_ignore[DRCE_MICROVIA_CROSSES_CORE] = SEVERITY::RPT_SEVERITY_IGNORE;
    issue18142_ignore[DRCE_MICROVIA_SPANS_DIELECTRICS] = SEVERITY::RPT_SEVERITY_IGNORE;

    std::vector<std::tuple<wxString, int, decltype( BOARD_DESIGN_SETTINGS::m_DRCSeverities )>> tests = {
        { "issue1358", 2, {} },
        { "issue2512", 5, {} },
        { "issue2528", 1, {} },
        { "issue5750", 4, {} }, // Shorting zone fills pass DRC in some cases
        { "issue5854", 3, {} },
        { "issue6879", 6, {} },
        { "issue6945", 2, {} },
        { "issue7241", 1, {} },
        { "issue7267", 6, {} },                            // One track sits wholly inside a footprint slot
        { "issue7325", 2, {} },
        { "issue8003", 2, {} },
        { "issue9081", 2, {} },
        { "issue12109", 8, {} },                           // Pads fail annular width test
        { "issue14334", 2, {} },                           // Thermal spoke to otherwise unconnected island
        { "issue16566", 6, {} },                           // Pad_Shape vs Shape property
        { "issue18142", 1, issue18142_ignore },            // blind/buried via to micro-via hole-to-hole
        { "reverse_via", 3, {} },                          // Via/track ordering
        { "intersectingzones", 1, {} },                    // zones are too close to each other
        { "fill_bad", 1, {} },                             // zone max BBox was too small
        { "issue18878", 12, {} },                          // Updated: fix reports all cross-net mask bridge pairs
        { "issue19325/issue19325", 4, issue19325_ignore }, // Overlapping pad annular ring calculation
        { "issue22102", 2, issue22102_ignore },            // arc-to-rect collision; colocated arcs collision
        { "issue11814", 2, {} },                           // Teardrop clearance to pad
    };

    for( const auto& [testName, expectedErrors, customSeverities] : tests )
    {
        KI_TEST::LoadBoard( m_settingsManager, testName, m_board );
        // Do not refill zones here because this is testing the DRC engine, not the zone filler

        std::vector<PCB_MARKER> markers;
        std::vector<DRC_ITEM>   violations;
        BOARD_DESIGN_SETTINGS&  bds = m_board->GetDesignSettings();

        // Disable DRC tests not useful in this testcase
        bds.m_DRCSeverities[DRCE_COPPER_SLIVER] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[DRCE_LIB_FOOTPRINT_ISSUES] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[DRCE_LIB_FOOTPRINT_MISMATCH] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[DRCE_TRACK_NOT_CENTERED_ON_VIA] = SEVERITY::RPT_SEVERITY_IGNORE;

        for(const auto [test, severity] : customSeverities)
            bds.m_DRCSeverities[test] = severity;

        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                     const std::function<void( PCB_MARKER* )>& aPathGenerator )
                {
                    markers.emplace_back( PCB_MARKER( aItem, aPos ) );

                    if( bds.m_DrcExclusions.find( DRC_EXCLUSION::FromMarker( markers.back() ) )
                        == bds.m_DrcExclusions.end() )
                    {
                        violations.push_back( *aItem );
                    }
                } );

        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

        if( violations.size() == expectedErrors )
        {
            BOOST_CHECK_EQUAL( 1, 1 ); // quiet "did not check any assertions" warning
            BOOST_TEST_MESSAGE( wxString::Format( "DRC regression: %s, passed", testName ) );
        }
        else
        {
            UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::INCH );

            wxString report;
            BOARD_RC_ITEM_RESOLVER resolver( *m_board );

            for( const DRC_ITEM& item : violations )
                report += item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver );

            BOOST_ERROR( wxString::Format( "DRC regression: %s\n"
                                           "%d violations found (expected %d)\n"
                                           "%s",
                                           testName,
                                           (int) violations.size(),
                                           expectedErrors,
                                           report ) );
        }
    }
}


BOOST_FIXTURE_TEST_CASE( DRCZoneFalsePositiveRegressions, DRC_REGRESSION_TEST_FIXTURE )
{
    // These documents at one time flagged DRC errors that they shouldn't have.
    // These tests require zone filling to properly test the DRC checks.

    std::vector<wxString> tests =
    {
        "issue19090/issue19090",  // Copper graphic shapes count as thermal spoke connections
        "issue23467/issue23467",  // Zones must respect clearance from NPTH pads with no copper layers
    };

    for( const wxString& relPath : tests )
    {
        KI_TEST::LoadBoard( m_settingsManager, relPath, m_board );
        KI_TEST::FillZones( m_board.get() );

        std::vector<DRC_ITEM>  violations;
        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

        // Disable DRC tests not useful or not handled in this testcase
        bds.m_DRCSeverities[ DRCE_INVALID_OUTLINE ] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[ DRCE_UNCONNECTED_ITEMS ] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[ DRCE_COPPER_SLIVER ] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_ISSUES ] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;

        // Ensure starved thermal is enabled for this test
        bds.m_DRCSeverities[ DRCE_STARVED_THERMAL ] = SEVERITY::RPT_SEVERITY_ERROR;

        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                     const std::function<void( PCB_MARKER* )>& aPathGenerator )
                {
                    if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                        violations.push_back( *aItem );
                } );

        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

        if( violations.empty() )
        {
            BOOST_CHECK_EQUAL( 1, 1 );  // quiet "did not check any assertions" warning
            BOOST_TEST_MESSAGE( wxString::Format( "DRC zone regression: %s, passed", relPath ) );
        }
        else
        {
            UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::INCH );

            wxString report;
            BOARD_RC_ITEM_RESOLVER resolver( *m_board );

            for( const DRC_ITEM& item : violations )
                report += item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver );

            BOOST_ERROR( wxString::Format( "DRC zone regression: %s\n"
                                           "%d violations found (expected 0)\n"
                                           "%s",
                                           relPath,
                                           (int) violations.size(),
                                           report ) );
        }
    }
}


BOOST_FIXTURE_TEST_CASE( DRCTeardropOverCopperField, DRC_REGRESSION_TEST_FIXTURE )
{
    // A knockout footprint reference designator on a copper layer fills as real copper, so a
    // teardrop zone of another net overlapping it bridges the two nets.  Footprint fields live in
    // their own list rather than the graphical-items list, so the copper clearance test must reach
    // them.  The board also carries a hidden knockout field bridging the same two zones; hidden
    // fields render no copper and must not produce a short.
    // See https://gitlab.com/kicad/code/kicad/-/issues/24649

    KI_TEST::LoadBoard( m_settingsManager, "issue24649", m_board );
    KI_TEST::FillZones( m_board.get() );

    std::vector<DRC_ITEM>  violations;
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    // The bare test board has unconnected fills by design; suppress checks unrelated to the
    // short under test.
    bds.m_DRCSeverities[ DRCE_UNCONNECTED_ITEMS ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_ISOLATED_COPPER ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_COPPER_SLIVER ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_ISSUES ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                 const std::function<void( PCB_MARKER* )>& )
            {
                violations.push_back( *aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    BOARD_RC_ITEM_RESOLVER resolver( *m_board );

    auto involvesCopperField =
            [&]( const DRC_ITEM& aItem )
            {
                for( const KIID& id : { aItem.GetMainItemID(), aItem.GetAuxItemID() } )
                {
                    const EDA_ITEM* resolved = resolver.ResolveItemById( id );

                    if( resolved && resolved->Type() == PCB_FIELD_T )
                        return true;
                }

                return false;
            };

    int fieldShorts = 0;

    for( const DRC_ITEM& item : violations )
    {
        if( item.GetErrorCode() == DRCE_SHORTING_ITEMS && involvesCopperField( item ) )
            fieldShorts++;
    }

    if( fieldShorts != 1 )
    {
        UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::MM );

        for( const DRC_ITEM& item : violations )
            BOOST_TEST_MESSAGE( item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver ) );
    }

    // Exactly one short: the visible field bridges the two nets; the hidden field does not.
    BOOST_CHECK_MESSAGE( fieldShorts == 1,
                         "Expected exactly one shorting-items violation involving a visible "
                         "knockout copper reference field; found "
                                 << fieldShorts );
}


BOOST_FIXTURE_TEST_CASE( DRCHoleToHoleReportsRuleValue, DRC_REGRESSION_TEST_FIXTURE )
{
    // The hole-to-hole test relaxes its comparison by the DRC epsilon, but it also reported that
    // relaxed value as the rule minimum, so the violation quoted a different number than the one
    // entered in Board Setup.
    // See https://gitlab.com/kicad/code/kicad/-/issues/22267

    KI_TEST::LoadBoard( m_settingsManager, "issue22267", m_board );

    std::vector<DRC_ITEM>  violations;
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    bds.m_DRCSeverities[ DRCE_UNCONNECTED_ITEMS ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_ISSUES ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                 const std::function<void( PCB_MARKER* )>& )
            {
                if( aItem->GetErrorCode() == DRCE_DRILLED_HOLES_TOO_CLOSE )
                    violations.push_back( *aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    BOOST_REQUIRE_MESSAGE( !violations.empty(), "Expected at least one hole-to-hole violation" );

    UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::MM );
    wxString       ruleValue = unitsProvider.MessageTextFromValue( bds.m_HoleToHoleMin );
    wxString       relaxedValue = unitsProvider.MessageTextFromValue( bds.m_HoleToHoleMin
                                                                     - bds.GetDRCEpsilon() );

    BOOST_REQUIRE( ruleValue != relaxedValue );

    // Match on the values alone; the surrounding detail text is translated at format time
    for( const DRC_ITEM& item : violations )
    {
        wxString msg = item.GetErrorMessage( false );

        BOOST_CHECK_MESSAGE( msg.Contains( ruleValue ),
                             wxString::Format( "Expected the configured minimum '%s' but got: %s",
                                               ruleValue, msg ) );

        BOOST_CHECK_MESSAGE( !msg.Contains( relaxedValue ),
                             wxString::Format( "Reported the epsilon-relaxed minimum '%s': %s",
                                               relaxedValue, msg ) );
    }
}


BOOST_FIXTURE_TEST_CASE( DRCAssertionHonorsRuleLayer, DRC_REGRESSION_TEST_FIXTURE )
{
    NULL_REPORTER devnull;

    // An assertion rule limited to F.Cu must not test tracks on other layers

    KI_TEST::LoadBoard( m_settingsManager, "issue17967/issue17967", m_board );

    std::vector<std::shared_ptr<DRC_RULE>> rules;
    DRC_RULES_PARSER parser( wxT( "(version 1) (rule fcu_only (layer F.Cu) (condition \"A.Type == 'Track'\") "
                                  "(constraint assertion \"A.Width > 100mm\"))" ),
                             wxT( "assertion layer" ) );

    parser.Parse( rules, nullptr );
    BOOST_REQUIRE_EQUAL( rules.size(), 1 );

    std::shared_ptr<DRC_ENGINE> engine = m_board->GetDesignSettings().m_DRCEngine;
    engine->InitEngine( rules[0] );

    int frontFailures = 0;
    int otherFailures = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        engine->ProcessAssertions( track,
                [&]( const DRC_CONSTRAINT*, PCB_LAYER_ID )
                {
                    if( track->GetLayer() == F_Cu )
                        frontFailures++;
                    else
                        otherFailures++;
                },
                &devnull );
    }

    BOOST_CHECK_GT( frontFailures, 0 );
    BOOST_CHECK_EQUAL( otherFailures, 0 );
}


BOOST_AUTO_TEST_CASE( PadViaClearanceDeDuplication )
{
    for( bool noNets : { false/*, true*/ } )
    {
        SETTINGS_MANAGER       settings;
        std::unique_ptr<BOARD> board;

        KI_TEST::LoadBoard( settings, "padvia", board );

        if( noNets )
        {
            for( FOOTPRINT* fp : board->Footprints() )
            {
                for( PAD* pad : fp->Pads() )
                    pad->SetNetCode( 0 );
            }

            for( PCB_TRACK* track : board->Tracks() )
                track->SetNetCode( 0 );

            board->BuildConnectivity();
        }

        int                         clearanceViolations = 0;
        int                         holeClearanceViolations = 0;
        std::shared_ptr<DRC_ENGINE> drcEngine = board->GetDesignSettings().m_DRCEngine;

        drcEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& item, const VECTOR2I&, int layer,
                     const std::function<void( PCB_MARKER* )>& )
                {
                    if( item->GetErrorCode() == DRCE_CLEARANCE )
                    {
                        ++clearanceViolations;
                    }
                    else if( item->GetErrorCode() == DRCE_HOLE_CLEARANCE )
                    {
                        ++holeClearanceViolations;
                    }
                    else if( item->GetErrorCode() == DRCE_EDGE_CLEARANCE )
                    {
                        BOOST_ERROR( "Board has no silk layers; it shouldn't be generating silk:edge collisions" );
                    }
                } );

        drcEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

        BOOST_CHECK_EQUAL( clearanceViolations, noNets ? 0 : 1 );
        BOOST_CHECK_EQUAL( holeClearanceViolations, 2 );
    }
}


BOOST_FIXTURE_TEST_CASE( DRCZoneFillNestedInOtherNetFill, DRC_REGRESSION_TEST_FIXTURE )
{
    // +3V3 pour dragged into solid GND copper after the last fill, every boundary beyond clearance
    KI_TEST::LoadBoard( m_settingsManager, "issue16182", m_board );

    ZONE* power = nullptr;
    ZONE* ground = nullptr;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetNetname() == wxT( "+3V3" ) )
            power = zone;
        else if( zone->GetZoneName() == wxT( "outer_pour" ) )
            ground = zone;
    }

    BOOST_REQUIRE( power && ground );
    power->Move( VECTOR2I( pcbIUScale.mmToIU( 6.94 ), pcbIUScale.mmToIU( 24.45 ) ) );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bool                   shorted = false;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                 const std::function<void( PCB_MARKER* )>& )
            {
                std::set<KIID> ids = { aItem->GetMainItemID(), aItem->GetAuxItemID() };

                if( aItem->GetErrorCode() == DRCE_CLEARANCE && ids == std::set<KIID>{ power->m_Uuid, ground->m_Uuid } )
                    shorted = true;
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, true, false, nullptr );

    BOOST_CHECK( shorted );
}


// The rule is taken from the page itself, so the page and the engine cannot drift apart
BOOST_AUTO_TEST_CASE( ViasUnderSMDPadsRuleFires )
{
    std::unique_ptr<BOARD> board = std::make_unique<BOARD>();

    FOOTPRINT* footprint = new FOOTPRINT( board.get() );
    board->Add( footprint );

    auto addPad = [&]( PAD_ATTRIB aAttribute, const VECTOR2I& aPos )
    {
        PAD* pad = new PAD( footprint );
        pad->SetPosition( aPos );
        pad->SetAttribute( aAttribute );
        pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 2 ), pcbIUScale.mmToIU( 2 ) ) );

        if( aAttribute == PAD_ATTRIB::SMD )
        {
            pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::RECTANGLE );
            pad->SetLayerSet( LSET( { F_Cu, F_Mask, F_Paste } ) );
        }
        else
        {
            pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
            pad->SetDrillSize( VECTOR2I( pcbIUScale.mmToIU( 0.8 ), pcbIUScale.mmToIU( 0.8 ) ) );
            pad->SetLayerSet( LSET::AllCuMask() | LSET( { F_Mask, B_Mask } ) );
        }

        footprint->Add( pad );
    };

    auto addVia = [&]( const VECTOR2I& aPos )
    {
        PCB_VIA* via = new PCB_VIA( board.get() );
        via->SetPosition( aPos );
        via->SetLayerPair( F_Cu, B_Cu );
        via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
        via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
        board->Add( via );
        return via;
    };

    const VECTOR2I smdPos( 0, 0 );
    const VECTOR2I thtPos( pcbIUScale.mmToIU( 5 ), 0 );

    addPad( PAD_ATTRIB::SMD, smdPos );
    addPad( PAD_ATTRIB::PTH, thtPos );

    PCB_VIA* inSMDPad = addVia( smdPos );
    addVia( thtPos );

    board->BuildConnectivity();

    DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA data( 0, wxT( "vias_under_smd" ), true, true, true );

    RULE_GENERATION_CONTEXT ctx;
    ctx.ruleName = data.GetRuleName();

    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "vias_under_smd" ) );
    wxString                 rulePath = tempDir.ChildPathStr( wxT( "rules.kicad_dru" ) );

    wxFFile ruleFile( rulePath, wxT( "w" ) );
    BOOST_REQUIRE( ruleFile.IsOpened() );
    ruleFile.Write( wxT( "(version 1)\n" ) + data.GenerateRule( ctx ) + wxT( "\n" ) );
    ruleFile.Close();

    BOARD_DESIGN_SETTINGS& bds = board->GetDesignSettings();

    bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( board.get(), &bds );
    bds.m_DRCEngine->InitEngine( wxFileName( rulePath ) );
    BOOST_REQUIRE_MESSAGE( bds.m_DRCEngine->RulesValid(), "the generated rule did not compile" );

    std::vector<KIID> flagged;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                 const std::function<void( PCB_MARKER* )>& )
            {
                // The board default raises hole clearances of its own, so only the rule counts
                if( aItem->GetViolatingRule() && aItem->GetViolatingRule()->m_Name == data.GetRuleName() )
                    flagged.push_back( aItem->GetMainItemID() );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    BOOST_REQUIRE_MESSAGE( flagged.size() == 1, "Expected only the via in the SMD pad, got "
                                                        << flagged.size()
                                                        << " from rule: " << data.GenerateRule( ctx ).ToStdString() );
    BOOST_CHECK_EQUAL( flagged[0].AsString(), inSMDPad->m_Uuid.AsString() );
}


BOOST_FIXTURE_TEST_CASE( DRCAssertionEvaluatesOnRuleLayer, DRC_REGRESSION_TEST_FIXTURE )
{
    // A through via under a B.Cu rule must be tested on B.Cu, so an F.Cu assertion fails on every via

    KI_TEST::LoadBoard( m_settingsManager, "issue17967/issue17967", m_board );

    const char* ruleText = "(version 1) (rule bcu_only (layer B.Cu) "
                           "(condition \"A.Type == 'Via' && L == 'B.Cu'\") "
                           "(constraint assertion \"L == 'F.Cu'\"))";

    std::vector<std::shared_ptr<DRC_RULE>> rules;
    DRC_RULES_PARSER parser( wxString::FromUTF8( ruleText ), wxT( "assertion layer context" ) );

    parser.Parse( rules, nullptr );
    BOOST_REQUIRE_EQUAL( rules.size(), 1 );

    std::shared_ptr<DRC_ENGINE> engine = m_board->GetDesignSettings().m_DRCEngine;
    engine->InitEngine( rules[0] );

    int vias = 0;
    int failures = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() != PCB_VIA_T )
            continue;

        vias++;
        engine->ProcessAssertions( track, [&]( const DRC_CONSTRAINT*, PCB_LAYER_ID ) { failures++; }, nullptr );
    }

    BOOST_REQUIRE_GT( vias, 0 );
    BOOST_CHECK_EQUAL( failures, vias );

    // The marker belongs on the layer the assertion failed on, not the via's F.Cu
    KI_TEST::SCOPED_TEMP_DIR tmpDir( wxS( "kicad_drc_assertion_layer" ) );
    std::filesystem::path    druPath = tmpDir.Path() / "assertion.kicad_dru";

    {
        std::ofstream druOut( druPath );
        druOut << ruleText;
    }

    int backMarkers = 0;
    int otherMarkers = 0;

    engine->InitEngine( wxFileName( FromFsPath( druPath ) ) );
    engine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int aLayer,
                 const std::function<void( PCB_MARKER* )>& )
            {
                if( aItem->GetErrorCode() != DRCE_ASSERTION_FAILURE )
                    return;

                if( aLayer == B_Cu )
                    backMarkers++;
                else
                    otherMarkers++;
            } );

    engine->RunTests( EDA_UNITS::MM, true, false, nullptr );

    BOOST_CHECK_EQUAL( backMarkers, vias );
    BOOST_CHECK_EQUAL( otherMarkers, 0 );
}


BOOST_FIXTURE_TEST_CASE( DRCShowMatchesOnRuleCopperLayer, DRC_REGRESSION_TEST_FIXTURE )
{
    // Through vias sit on B.Cu, while copperless NPTH pads keep only their padstack F.Cu

    auto countMatches =
            [&]( const wxString& aRules ) -> size_t
            {
                std::vector<std::shared_ptr<DRC_RULE>> rules;
                DRC_RULES_PARSER parser( aRules, wxT( "show matches layer" ) );

                parser.Parse( rules, nullptr );
                BOOST_REQUIRE_EQUAL( rules.size(), 1 );

                return m_board->GetDesignSettings().m_DRCEngine->GetItemsMatchingRule( rules[0], nullptr ).size();
            };

    KI_TEST::LoadBoard( m_settingsManager, "issue17967/issue17967", m_board );

    int vias = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() == PCB_VIA_T )
            vias++;
    }

    BOOST_REQUIRE_GT( vias, 0 );
    BOOST_CHECK_EQUAL( countMatches( wxT( "(version 1) (rule bcu_vias (layer B.Cu) (condition \"A.Type == 'Via'\") "
                                          "(constraint via_diameter (min 0.1mm)))" ) ),
                       static_cast<size_t>( vias ) );

    KI_TEST::LoadBoard( m_settingsManager, "issue23467/issue23467", m_board );

    BOOST_CHECK_EQUAL( countMatches( wxT( "(version 1) (rule fcu_holes (layer F.Cu) "
                                          "(constraint hole_clearance (min 0.2mm)))" ) ),
                       2u );
    BOOST_CHECK_EQUAL( countMatches( wxT( "(version 1) (rule bcu_holes (layer B.Cu) "
                                          "(constraint hole_clearance (min 0.2mm)))" ) ),
                       0u );
}


BOOST_FIXTURE_TEST_CASE( DRCPadstackRulesOnEveryCopperLayer, DRC_REGRESSION_TEST_FIXTURE )
{
    // Normal padstacks key their one shape on F.Cu, yet rules on their other flashed layers must test them

    KI_TEST::SCOPED_TEMP_DIR tmpDir( wxS( "kicad_drc_padstack_layers" ) );
    std::filesystem::path    druPath = tmpDir.Path() / "layers.kicad_dru";
    int                      backAnnularViolations = 0;
    int                      diameterViolations = 0;

    auto runDrc =
            [&]( const wxString& aBoard, const char* aRule )
            {
                KI_TEST::LoadBoard( m_settingsManager, aBoard, m_board );

                {
                    std::ofstream druOut( druPath );
                    druOut << "(version 1) " << aRule;
                }

                BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

                backAnnularViolations = 0;
                diameterViolations = 0;

                // Keep the board minimum from failing items on F.Cu before the B.Cu rule is reached
                bds.m_ViasMinAnnularWidth = 0;

                bds.m_DRCEngine->InitEngine( wxFileName( FromFsPath( druPath ) ) );
                bds.m_DRCEngine->SetViolationHandler(
                        [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int aLayer,
                             const std::function<void( PCB_MARKER* )>& )
                        {
                            if( aItem->GetErrorCode() == DRCE_ANNULAR_WIDTH && aLayer == B_Cu )
                                backAnnularViolations++;
                            else if( aItem->GetErrorCode() == DRCE_VIA_DIAMETER )
                                diameterViolations++;
                        } );

                bds.m_DRCEngine->RunTests( EDA_UNITS::MM, true, false, nullptr );
            };

    runDrc( "issue12109", "(rule bcu (layer B.Cu) (constraint annular_width (min 1mm)) "
                          "(constraint via_diameter (min 1mm)))" );

    int pads = 0;
    int vias = 0;

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            if( pad->GetAttribute() == PAD_ATTRIB::PTH )
                pads++;
        }
    }

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() == PCB_VIA_T )
            vias++;
    }

    BOOST_REQUIRE_GT( pads, 0 );
    BOOST_REQUIRE_GT( vias, 0 );
    BOOST_CHECK_EQUAL( backAnnularViolations, pads + vias );
    BOOST_CHECK_EQUAL( diameterViolations, vias );

    // A higher priority rule that only sets severity waives the merged constraint
    runDrc( "issue12109", "(rule bcu (layer B.Cu) (constraint via_diameter (min 1mm))) "
                          "(rule waive (constraint via_diameter) (severity ignore))" );

    BOOST_CHECK_EQUAL( diameterViolations, 0 );

    // Only 25 of these 100 through vias keep copper on an inner layer
    runDrc( "issue22010/issue22010", "(rule inner (layer inner) (constraint via_diameter (min 1mm)))" );

    BOOST_CHECK_EQUAL( diameterViolations, 25 );
}


BOOST_FIXTURE_TEST_CASE( DRCViaOnUnknownNet, DRC_REGRESSION_TEST_FIXTURE )
{
    // A via whose net is missing from the schematic was reported by Update PCB but not by DRC
    // See https://gitlab.com/kicad/code/kicad/-/issues/26082

    KI_TEST::LoadBoard( m_settingsManager, "issue9870", m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    NETLIST                netlist;
    COMPONENT*             component = new COMPONENT( LIB_ID(), wxS( "D1" ), wxEmptyString, KIID_PATH(), {} );
    int                    violations = 0;

    component->AddNet( wxS( "2" ), wxS( "Net-(D1-Pad2)" ), wxEmptyString, wxEmptyString );
    netlist.AddComponent( component );

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                 const std::function<void( PCB_MARKER* )>& )
            {
                if( aItem->GetErrorCode() == DRCE_NET_CONFLICT )
                    violations++;
            } );

    bds.m_DRCEngine->SetSchematicNetlist( &netlist );
    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, CHECK_PARITY, nullptr );
    bds.m_DRCEngine->SetSchematicNetlist( nullptr );

    // Two of the four vias have no net
    BOOST_CHECK_EQUAL( violations, 2 );
}
