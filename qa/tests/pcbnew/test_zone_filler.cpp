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
#include <boost/test/data/test_case.hpp>

#include <chrono>
#include <cmath>

#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_commit.h>
#include <wx/log.h>
#include <zone_filler.h>
#include <tool/tool_manager.h>
#include <tools/zone_filler_tool.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <pad.h>
#include <pcb_track.h>
#include <footprint.h>
#include <zone.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <settings/settings_manager.h>
#include <geometry/shape_poly_set.h>
#include <advanced_config.h>
#include <connectivity/connectivity_data.h>
#include <teardrop/teardrop.h>
#include <project/net_settings.h>
#include <netclass.h>
#include <netinfo.h>


/// Assert every outline in @p aFill has at least @p aMinArea — used to verify
/// thieving stamps survived the fill unclipped.
static void CheckAllOutlineAreasAtLeast( const std::shared_ptr<SHAPE_POLY_SET>& aFill,
                                         double aMinArea, const wxString& aLabel )
{
    for( int ii = 0; ii < aFill->OutlineCount(); ++ii )
    {
        const double area = std::abs( aFill->Outline( ii ).Area() );

        BOOST_CHECK_MESSAGE( area >= aMinArea,
                             wxString::Format( "%s %d area %.0f IU^2 below %.0f IU^2; partial "
                                               "stamps should not survive.",
                                               aLabel, ii, area, aMinArea ) );
    }
}


struct ZONE_FILL_TEST_FIXTURE
{
    ZONE_FILL_TEST_FIXTURE()
    { }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};


int delta = KiROUND( 0.006 * pcbIUScale.IU_PER_MM );


BOOST_FIXTURE_TEST_CASE( BasicZoneFills, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "zone_filler", m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    KI_TEST::FillZones( m_board.get() );

    // Now that the zones are filled we're going to increase the size of -some- pads and
    // tracks so that they generate DRC errors.  The test then makes sure that those errors
    // are generated, and that the other pads and tracks do -not- generate errors.

    for( PAD* pad : m_board->Footprints()[0]->Pads() )
    {
        if( pad->GetNumber() == "2" || pad->GetNumber() == "4" || pad->GetNumber() == "6" )
            pad->SetSize( PADSTACK::ALL_LAYERS, pad->GetSize( PADSTACK::ALL_LAYERS ) + VECTOR2I( delta, delta ) );
    }

    int  ii = 0;
    KIID arc8;
    KIID arc12;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() == PCB_ARC_T )
        {
            ii++;

            if( ii == 8 )
            {
                arc8 = track->m_Uuid;
                track->SetWidth( track->GetWidth() + delta + delta );
            }
            else if( ii == 12 )
            {
                arc12 = track->m_Uuid;
                track->Move( VECTOR2I( -delta, -delta ) );
            }
        }
    }

    bool foundPad2Error = false;
    bool foundPad4Error = false;
    bool foundPad6Error = false;
    bool foundArc8Error = false;
    bool foundArc12Error = false;
    bool foundOtherError = false;

    bds.m_DRCEngine->InitEngine( wxFileName() );     // Just to be sure to be sure

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_CLEARANCE )
                {
                    BOARD_ITEM* item_a = m_board->ResolveItem( aItem->GetMainItemID() );
                    PAD*        pad_a = dynamic_cast<PAD*>( item_a );
                    PCB_TRACK*  trk_a = dynamic_cast<PCB_TRACK*>( item_a );

                    BOARD_ITEM* item_b = m_board->ResolveItem( aItem->GetAuxItemID() );
                    PAD*        pad_b = dynamic_cast<PAD*>( item_b );
                    PCB_TRACK*  trk_b = dynamic_cast<PCB_TRACK*>( item_b );

                    if(      pad_a && pad_a->GetNumber() == "2" ) foundPad2Error = true;
                    else if( pad_a && pad_a->GetNumber() == "4" ) foundPad4Error = true;
                    else if( pad_a && pad_a->GetNumber() == "6" ) foundPad6Error = true;
                    else if( pad_b && pad_b->GetNumber() == "2" ) foundPad2Error = true;
                    else if( pad_b && pad_b->GetNumber() == "4" ) foundPad4Error = true;
                    else if( pad_b && pad_b->GetNumber() == "6" ) foundPad6Error = true;
                    else if( trk_a && trk_a->m_Uuid == arc8 )     foundArc8Error = true;
                    else if( trk_a && trk_a->m_Uuid == arc12 )    foundArc12Error = true;
                    else if( trk_b && trk_b->m_Uuid == arc8 )     foundArc8Error = true;
                    else if( trk_b && trk_b->m_Uuid == arc12 )    foundArc12Error = true;
                    else                                          foundOtherError = true;

                }
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    BOOST_CHECK_EQUAL( foundPad2Error, true );
    BOOST_CHECK_EQUAL( foundPad4Error, true );
    BOOST_CHECK_EQUAL( foundPad6Error, true );
    BOOST_CHECK_EQUAL( foundArc8Error, true );
    BOOST_CHECK_EQUAL( foundArc12Error, true );
    BOOST_CHECK_EQUAL( foundOtherError, false );
}


BOOST_FIXTURE_TEST_CASE( NotchedZones, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "notched_zones", m_board );

    // Older algorithms had trouble where the filleted zones intersected and left notches.
    // See:
    //   https://gitlab.com/kicad/code/kicad/-/issues/2737
    //   https://gitlab.com/kicad/code/kicad/-/issues/2752
    SHAPE_POLY_SET frontCopper;

    KI_TEST::FillZones( m_board.get() );

    frontCopper = SHAPE_POLY_SET();

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetLayerSet().Contains( F_Cu ) )
        {
            frontCopper.BooleanAdd( *zone->GetFilledPolysList( F_Cu ) );
        }
    }

    BOOST_CHECK_EQUAL( frontCopper.OutlineCount(), 2 );
}


static const std::vector<wxString> RegressionZoneFillTests_tests = {
    "issue18",
    "issue2568",
    "issue3812",
    "issue5102",
    "issue5313",
    "issue5320",
    "issue5567",
    "issue5830",
    "issue6039",
    "issue6260",
    "issue6284",
    "issue7086",
    "issue14294",   // Bad Clipper2 fill
    "fill_bad"      // Missing zone clearance expansion
};


BOOST_DATA_TEST_CASE_F( ZONE_FILL_TEST_FIXTURE, RegressionZoneFillTests,
                        boost::unit_test::data::make( RegressionZoneFillTests_tests ), relPath )
{
    KI_TEST::LoadBoard( m_settingsManager, relPath, m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    KI_TEST::FillZones( m_board.get() );

    std::vector<DRC_ITEM> violations;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_CLEARANCE )
                    violations.push_back( *aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    if( violations.empty() )
    {
        BOOST_CHECK_EQUAL( 1, 1 );  // quiet "did not check any assertions" warning
        BOOST_TEST_MESSAGE( wxString::Format( "Zone fill regression: %s passed", relPath ) );
    }
    else
    {
        UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::INCH );

        BOARD_RC_ITEM_RESOLVER resolver( *m_board );

        for( const DRC_ITEM& item : violations )
            BOOST_TEST_MESSAGE( item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver ) );

        BOOST_ERROR( wxString::Format( "Zone fill regression: %s failed", relPath ) );
    }
}


BOOST_FIXTURE_TEST_CASE( ZoneFillClearsLineEndings, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "line_ending_zone_flood/line_ending_zone_flood", m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    KI_TEST::FillZones( m_board.get() );

    std::vector<DRC_ITEM> violations;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                 const std::function<void( PCB_MARKER* )>& )
            {
                if( aItem->GetErrorCode() == DRCE_CLEARANCE || aItem->GetErrorCode() == DRCE_SHORTING_ITEMS )
                {
                    violations.push_back( *aItem );
                }
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );
    bds.m_DRCEngine->ClearViolationHandler();

    if( violations.empty() )
    {
        BOOST_CHECK_EQUAL( violations.size(), 0 );
        return;
    }

    UNITS_PROVIDER            unitsProvider( pcbIUScale, EDA_UNITS::INCH );
    BOARD_RC_ITEM_RESOLVER    resolver( *m_board );

    for( const DRC_ITEM& item : violations )
        BOOST_TEST_MESSAGE( item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver ) );

    BOOST_ERROR( wxString::Format( "Zone fill line-ending regression failed with %d clearance/shorting violations",
                                   (int) violations.size() ) );
}


/**
 * Test for issue 23053: Zone clearance violations between zones with iterative refill.
 *
 * When iterative refill is enabled, zone-to-zone clearance knockouts were applied after
 * the min-width deflate/inflate cycle. The reinflation could push copper into the zone
 * clearance area, causing DRC clearance violations between different-net zones.
 *
 * Also verifies the non-iterative path produces no violations on the same board.
 */
BOOST_FIXTURE_TEST_CASE( RegressionZoneClearanceWithIterativeRefill, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };

    auto runDrcClearanceCheck =
            [this]( bool aIterative ) -> int
            {
                ADVANCED_CFG& innerCfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
                innerCfg.m_ZoneFillIterativeRefill = aIterative;

                KI_TEST::LoadBoard( m_settingsManager, "issue23053/issue23053", m_board );

                BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

                KI_TEST::FillZones( m_board.get() );

                std::vector<DRC_ITEM> violations;

                BOARD_RC_ITEM_RESOLVER resolver( *m_board );
                UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::MM );

                bds.m_DRCEngine->SetViolationHandler(
                        [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                             const std::function<void( PCB_MARKER* )>& aPathGenerator )
                        {
                            if( aItem->GetErrorCode() == DRCE_CLEARANCE )
                            {
                                BOARD_ITEM* itemA = m_board->ResolveItem( aItem->GetMainItemID() );
                                BOARD_ITEM* itemB = m_board->ResolveItem( aItem->GetAuxItemID() );

                                if( dynamic_cast<ZONE*>( itemA ) && dynamic_cast<ZONE*>( itemB ) )
                                {
                                    violations.push_back( *aItem );

                                    BOOST_TEST_MESSAGE( aItem->ShowReport( &unitsProvider, RPT_SEVERITY_ERROR,
                                                                           resolver ) );
                                }
                            }
                        } );

                bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

                return static_cast<int>( violations.size() );
            };

    int iterativeViolations = runDrcClearanceCheck( true );

    BOOST_CHECK_MESSAGE( iterativeViolations == 0,
                         wxString::Format( "Iterative refill produced %d zone-to-zone clearance "
                                           "violations (expected 0)", iterativeViolations ) );

    int nonIterativeViolations = runDrcClearanceCheck( false );

    BOOST_CHECK_MESSAGE( nonIterativeViolations == 0,
                         wxString::Format( "Non-iterative refill produced %d zone-to-zone clearance "
                                           "violations (expected 0)", nonIterativeViolations ) );
}


static const std::vector<wxString> RegressionSliverZoneFillTests_tests = {
    "issue16182"    // Slivers
};


BOOST_DATA_TEST_CASE_F( ZONE_FILL_TEST_FIXTURE, RegressionSliverZoneFillTests,
                        boost::unit_test::data::make( RegressionSliverZoneFillTests_tests ), relPath )
{
    KI_TEST::LoadBoard( m_settingsManager, relPath, m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    KI_TEST::FillZones( m_board.get() );

    std::vector<DRC_ITEM> violations;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_COPPER_SLIVER )
                    violations.push_back( *aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    if( violations.empty() )
    {
        BOOST_CHECK_EQUAL( 1, 1 );  // quiet "did not check any assertions" warning
        BOOST_TEST_MESSAGE( wxString::Format( "Zone fill copper sliver regression: %s passed", relPath ) );
    }
    else
    {
        UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::INCH );

        BOARD_RC_ITEM_RESOLVER resolver( *m_board );

        for( const DRC_ITEM& item : violations )
            BOOST_TEST_MESSAGE( item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver ) );

        BOOST_ERROR( wxString::Format( "Zone fill copper sliver regression: %s failed", relPath ) );
    }
}


static const std::vector<std::pair<wxString,int>> RegressionTeardropFill_tests = {
        { "teardrop_issue_JPC2", 5 },    // Arcs with teardrops connecting to pads
};


BOOST_DATA_TEST_CASE_F( ZONE_FILL_TEST_FIXTURE, RegressionTeardropFill,
                        boost::unit_test::data::make( RegressionTeardropFill_tests ), test )
{
    const wxString& relPath = test.first;
    const int count = test.second;

    KI_TEST::LoadBoard( m_settingsManager, relPath, m_board );
    KI_TEST::FillZones( m_board.get() );

    int zoneCount = 0;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->IsTeardropArea() )
            zoneCount++;
    }

    BOOST_CHECK_MESSAGE( zoneCount == count, "Expected " << count << " teardrop zones in " << relPath << ", found "
                                                         << zoneCount );
}


BOOST_FIXTURE_TEST_CASE( RegressionNetTie, ZONE_FILL_TEST_FIXTURE )
{

    std::vector<wxString> tests = { { "issue19956/issue19956" }    // Arcs with teardrops connecting to pads
                                  };

    for( const wxString& relPath : tests )
    {
        KI_TEST::LoadBoard( m_settingsManager, relPath, m_board );
        KI_TEST::FillZones( m_board.get() );

        for( ZONE* zone : m_board->Zones() )
        {
            for( PCB_LAYER_ID layer : zone->GetLayerSet() )
            {
                std::shared_ptr<SHAPE> a_shape( zone->GetEffectiveShape( layer ) );

                for( PAD* pad : m_board->GetPads() )
                {
                    std::shared_ptr<SHAPE> pad_shape( pad->GetEffectiveShape( layer ) );
                    int                    clearance = pad_shape->GetClearance( a_shape.get() );
                    BOOST_CHECK_MESSAGE( pad->GetNetCode() == zone->GetNetCode() || clearance != 0,
                                         wxString::Format( "Pad %s from Footprint %s has net code %s and "
                                                           "is connected to zone with net code %s",
                                                           pad->GetNumber(),
                                                           pad->GetParentFootprint()->GetReferenceAsString(),
                                                           pad->GetNetname(),
                                                           zone->GetNetname() ) );
                }
            }
        }
    }
}


/**
 * Test for issue 21746: Lower priority zones should fill areas where higher priority
 * zones have isolated islands that get removed.
 *
 * The test board has:
 * - A VDD zone with priority 1 (higher priority)
 * - A GND zone with priority 0 (lower priority, default)
 *
 * The VDD zone only connects to a small area, creating an isolated island that should
 * be removed. The GND zone should then fill that area.
 *
 * With the bug, GND is knocked out by VDD before VDD's isolated island is removed,
 * leaving GND mostly empty.
 */
BOOST_FIXTURE_TEST_CASE( RegressionZonePriorityIsolatedIslands, ZONE_FILL_TEST_FIXTURE )
{
    // Enable iterative refill to fix issue 21746
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;
    cfg.m_ZoneFillIterativeRefill = true;

    // Restore config at end of scope to avoid polluting other tests
    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };

    KI_TEST::LoadBoard( m_settingsManager, "issue21746/issue21746", m_board );

    KI_TEST::FillZones( m_board.get() );

    // Find the GND zone
    ZONE* gndZone = nullptr;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetNetname() == "GND" )
        {
            gndZone = zone;
            break;
        }
    }

    BOOST_REQUIRE_MESSAGE( gndZone != nullptr, "GND zone not found in test board" );

    // Calculate board outline area
    SHAPE_POLY_SET boardOutline;
    bool hasOutline = m_board->GetBoardPolygonOutlines( boardOutline, true );
    BOOST_REQUIRE_MESSAGE( hasOutline, "Board outline not found" );

    double boardArea = 0.0;

    for( int i = 0; i < boardOutline.OutlineCount(); i++ )
        boardArea += boardOutline.Outline( i ).Area();

    // Get GND zone filled area
    gndZone->CalculateFilledArea();
    double gndFilledArea = gndZone->GetFilledArea();

    // The GND zone should fill at least 25% of the board area
    // With the bug, it fills almost nothing because VDD knocks it out
    double fillRatio = gndFilledArea / boardArea;

    BOOST_TEST_MESSAGE( wxString::Format( "Board area: %.2f sq mm, GND filled area: %.2f sq mm, Fill ratio: %.1f%%",
                                          boardArea / 1e6,
                                          gndFilledArea / 1e6,
                                          fillRatio * 100.0 ) );

    BOOST_CHECK_MESSAGE( fillRatio >= 0.25,
                         wxString::Format( "GND zone fill ratio %.1f%% is less than expected 25%%. This indicates "
                                           "issue 21746 - lower priority zones not filling areas where higher "
                                           "priority isolated islands were removed.",
                                           fillRatio * 100.0 ) );
}


/**
 * Test for issue 22010: Via annular rings should not appear on zone layers when the
 * zone fill doesn't actually reach the via.
 *
 * The test board has:
 * - A GND zone on In1.Cu and In2.Cu with large clearance
 * - GND vias with "remove unused layers" and "keep start/end layers" enabled
 * - Tracks that block the zone fill from reaching some vias
 *
 * Before the fix, vias within the zone outline would flash even if the zone fill
 * didn't reach them due to obstacles (tracks). This caused false DRC violations
 * for clearances and blocked dense routing near the vias.
 */
BOOST_FIXTURE_TEST_CASE( RegressionViaFlashingUnreachableZone, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22010/issue22010", m_board );

    KI_TEST::FillZones( m_board.get() );

    // Find vias with zone_layer_connections set for In1.Cu or In2.Cu
    // After filling, vias that the zone doesn't actually reach should NOT be flashed
    int viasWithUnreachableFlashing = 0;
    int totalConditionalVias = 0;

    PCB_LAYER_ID in1Cu = m_board->GetLayerID( wxT( "In1.Cu" ) );
    PCB_LAYER_ID in2Cu = m_board->GetLayerID( wxT( "In2.Cu" ) );

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() != PCB_VIA_T )
            continue;

        PCB_VIA* via = static_cast<PCB_VIA*>( track );

        if( !via->GetRemoveUnconnected() )
            continue;

        totalConditionalVias++;

        // Check if via is flashed on In1.Cu or In2.Cu
        bool flashedOnIn1 = via->FlashLayer( in1Cu );
        bool flashedOnIn2 = via->FlashLayer( in2Cu );

        if( !flashedOnIn1 && !flashedOnIn2 )
            continue;

        VECTOR2I viaCenter = via->GetPosition();
        int      holeRadius = via->GetDrillValue() / 2;

        // Check if any zone fill actually reaches this via
        bool zoneReachesVia = false;

        for( ZONE* zone : m_board->Zones() )
        {
            if( zone->GetIsRuleArea() )
                continue;

            if( zone->GetNetCode() != via->GetNetCode() )
                continue;

            for( PCB_LAYER_ID layer : { in1Cu, in2Cu } )
            {
                if( !zone->IsOnLayer( layer ) )
                    continue;

                if( !zone->HasFilledPolysForLayer( layer ) )
                    continue;

                const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( layer );

                if( fill->Contains( viaCenter, -1, holeRadius ) )
                {
                    zoneReachesVia = true;
                    break;
                }
            }

            if( zoneReachesVia )
                break;
        }

        // If via is flashed but zone doesn't reach it, that's the bug
        if( !zoneReachesVia && ( flashedOnIn1 || flashedOnIn2 ) )
            viasWithUnreachableFlashing++;
    }

    BOOST_TEST_MESSAGE( wxString::Format( "Total conditional vias: %d, Vias with unreachable flashing: %d",
                                          totalConditionalVias,
                                          viasWithUnreachableFlashing ) );

    BOOST_CHECK_MESSAGE( viasWithUnreachableFlashing == 0,
                         wxString::Format( "Found %d vias flashed on zone layers where the zone fill doesn't "
                                           "actually reach them. This indicates issue 22010 is not fixed.",
                                           viasWithUnreachableFlashing ) );
}


/**
 * Test for issue 12964: Vias with remove_unused_layers should not flash on layers where
 * they would short to a zone with a different net.
 *
 * The test board has:
 * - GND vias (net 1) with remove_unused_layers enabled
 * - A +3.3V zone (net 2) on F.Cu that the vias pass through
 * - A GND zone (net 1) on F.Cu
 *
 * After zone fill, the vias should NOT flash on F.Cu in areas covered by the +3.3V zone,
 * as that would short GND to +3.3V.
 */
BOOST_FIXTURE_TEST_CASE( RegressionViaZoneNetShort, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue12964/issue12964", m_board );

    KI_TEST::FillZones( m_board.get() );

    int viasShortingZones = 0;
    int totalConditionalVias = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() != PCB_VIA_T )
            continue;

        PCB_VIA* via = static_cast<PCB_VIA*>( track );

        if( !via->GetRemoveUnconnected() )
            continue;

        totalConditionalVias++;

        VECTOR2I viaCenter = via->GetPosition();

        for( ZONE* zone : m_board->Zones() )
        {
            if( zone->GetIsRuleArea() )
                continue;

            if( zone->GetNetCode() == via->GetNetCode() )
                continue;

            for( PCB_LAYER_ID layer : zone->GetLayerSet().Seq() )
            {
                if( !via->FlashLayer( layer ) )
                    continue;

                if( !zone->HasFilledPolysForLayer( layer ) )
                    continue;

                const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( layer );
                int viaRadius = via->GetWidth( layer ) / 2;

                if( fill->Contains( viaCenter, -1, viaRadius ) )
                {
                    BOOST_TEST_MESSAGE( wxString::Format( "Via at (%d, %d) on net %s is flashing on layer %s where "
                                                          "zone net %s is filled - this creates a short!",
                                                          viaCenter.x, viaCenter.y,
                                                          via->GetNetname(),
                                                          m_board->GetLayerName( layer ),
                                                          zone->GetNetname() ) );
                    viasShortingZones++;
                }
            }
        }
    }

    BOOST_TEST_MESSAGE( wxString::Format( "Total conditional vias: %d, Vias shorting zones: %d",
                                          totalConditionalVias,
                                          viasShortingZones ) );

    BOOST_CHECK_MESSAGE( viasShortingZones == 0,
                         wxString::Format( "Found %d vias flashed on layers where they short to zones with "
                                           "different nets. This indicates issue 12964 is not fixed.",
                                           viasShortingZones ) );
}


/**
 * Test that hatch zone thermal reliefs maintain connectivity even when the hatch gap
 * is larger than the thermal ring diameter.
 *
 * The test board has:
 * - A hatch zone with large gap (6mm) and thermal relief settings
 * - A pad with thermal relief connection to the zone
 * - A track that should be connected to the pad via the zone
 *
 * Without the fix, the thermal ring around the pad could be entirely inside a hatch hole,
 * leaving it electrically isolated from the zone webbing.
 */
BOOST_FIXTURE_TEST_CASE( HatchZoneThermalConnectivity, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "hatch_thermal_connectivity/hatch_thermal_connectivity",
                        m_board );

    KI_TEST::FillZones( m_board.get() );

    m_board->BuildConnectivity();

    int unconnectedCount = m_board->GetConnectivity()->GetUnconnectedCount( false );

    BOOST_CHECK_MESSAGE( unconnectedCount == 0,
                         wxString::Format( "Found %d unconnected items after zone fill. Hatch zone thermal "
                                           "reliefs should maintain connectivity even with large hatch gaps.",
                                           unconnectedCount ) );
}


/**
 * Test for issue 22475: Zone fill should not produce artifacts when tracks contain
 * shallow-radius arcs (where the mid-point is nearly collinear with start and end).
 *
 * The test board has:
 * - A GND zone on In1.Cu
 * - PCB_ARC tracks with very shallow radii causing mid-points to be within 250µm of
 *   the start-end line
 *
 * Before the fix, these shallow arcs caused TransformArcToPolygon to compute extremely
 * large radii, leading to integer overflow and invalid clearance hole geometry. This
 * resulted in phantom voids and disconnected fill areas in the zone.
 *
 * The fix treats arcs with mid-point distance <= 250µm from the chord as straight
 * line segments, avoiding numerical instability.
 */
BOOST_FIXTURE_TEST_CASE( RegressionShallowArcZoneFill, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22475/issue22475", m_board );

    PCB_LAYER_ID in1Cu = m_board->GetLayerID( wxT( "In1.Cu" ) );

    ZONE* gndZone = nullptr;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetNetname() == "GND" && zone->IsOnLayer( in1Cu ) )
        {
            gndZone = zone;
            break;
        }
    }

    BOOST_REQUIRE_MESSAGE( gndZone != nullptr, "GND zone on In1.Cu not found in test board" );

    if( !gndZone )
        return;

    KI_TEST::FillZones( m_board.get() );

    BOOST_REQUIRE_MESSAGE( gndZone->HasFilledPolysForLayer( in1Cu ), "GND zone has no fill on In1.Cu" );

    const std::shared_ptr<SHAPE_POLY_SET>& fill = gndZone->GetFilledPolysList( in1Cu );

    // The zone fill should produce a single contiguous outline. Multiple outlines
    // indicate disconnected fill areas caused by malformed clearance holes.
    BOOST_CHECK_EQUAL( fill->OutlineCount(), 1 );

    double zoneOutlineArea = gndZone->Outline()->Area();

    BOOST_REQUIRE_MESSAGE( zoneOutlineArea > 0.0, "Zone outline area must be positive" );

    double fillArea = 0.0;

    for( int i = 0; i < fill->OutlineCount(); i++ )
        fillArea += std::abs( fill->Outline( i ).Area() );

    double fillRatio = fillArea / zoneOutlineArea;

    // The zone should be mostly filled. A low fill ratio indicates excessive voids
    // from malformed clearance holes around shallow arcs.
    BOOST_CHECK_GE( fillRatio, 0.90 );
}


/**
 * Test for issue 22809: Zone keepouts should be respected by iterative refiller.
 *
 * The test board has:
 * - A net zone that covers most of the board
 * - Several zone keepouts (rule areas with copperpour not_allowed)
 *
 * Before the fix, when iterative refill was enabled (ADVANCED_CFG::m_ZoneFillIterativeRefill),
 * zone keepouts were being completely ignored because the code path that handled keepouts
 * (buildCopperItemClearances with aIncludeZoneClearances=true) was skipped when iterative
 * refill was enabled. Additionally, refillZoneFromCache did not subtract keepouts.
 */
BOOST_FIXTURE_TEST_CASE( RegressionIterativeRefillRespectsKeepouts, ZONE_FILL_TEST_FIXTURE )
{
    // Enable iterative refill
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;
    cfg.m_ZoneFillIterativeRefill = true;

    struct ScopeGuard
    {
        bool& ref;
        bool orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };

    KI_TEST::LoadBoard( m_settingsManager, "issue22809/issue22809", m_board );

    KI_TEST::FillZones( m_board.get() );

    // Find all zone keepouts
    std::vector<ZONE*> keepouts;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetIsRuleArea() && zone->GetDoNotAllowZoneFills() )
            keepouts.push_back( zone );
    }

    BOOST_REQUIRE_MESSAGE( !keepouts.empty(), "No zone keepouts found in test board" );

    // For each keepout, check that no zone fill exists inside it
    int violationCount = 0;

    for( ZONE* keepout : keepouts )
    {
        for( PCB_LAYER_ID layer : keepout->GetLayerSet().Seq() )
        {
            SHAPE_POLY_SET keepoutOutline( *keepout->Outline() );
            keepoutOutline.ClearArcs();

            for( ZONE* zone : m_board->Zones() )
            {
                if( zone->GetIsRuleArea() )
                    continue;

                if( !zone->IsOnLayer( layer ) )
                    continue;

                if( !zone->HasFilledPolysForLayer( layer ) )
                    continue;

                const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( layer );

                // Check if any fill intersects the keepout
                SHAPE_POLY_SET intersection = *fill;
                intersection.BooleanIntersection( keepoutOutline );

                if( intersection.OutlineCount() > 0 )
                {
                    double intersectionArea = 0;

                    for( int i = 0; i < intersection.OutlineCount(); i++ )
                        intersectionArea += std::abs( intersection.Outline( i ).Area() );

                    // Allow for small numerical errors (less than 1 square mm)
                    if( intersectionArea > 1e6 )
                    {
                        BOOST_TEST_MESSAGE( wxString::Format( "Zone %s fill on layer %s overlaps keepout by %.2f sq mm",
                                                              zone->GetNetname(),
                                                              m_board->GetLayerName( layer ),
                                                              intersectionArea / 1e6 ) );
                        violationCount++;
                    }
                }
            }
        }
    }

    BOOST_CHECK_MESSAGE( violationCount == 0,
                         wxString::Format( "Found %d zone fills overlapping keepout areas. This indicates "
                                           "issue 22809 - iterative refiller ignores zone keepouts.",
                                           violationCount ) );
}


/**
 * Test for issue 22826: TH pads with remove_unused_layers should properly flash on inner
 * layers when inside a zone of the same net.
 *
 * The test board has:
 * - TH pads with remove_unused_layers enabled, on the VBUS_DUT net
 * - A VBUS_DUT zone on In2.Cu
 * - Pads that are within the zone boundary
 *
 * Before the fix, the zone filler checked if fill->Contains(pad_center) without tolerance,
 * which would fail because the fill has a thermal relief cutout around the pad. The fix
 * uses the pad's drill radius as tolerance, similar to how vias are handled.
 */
BOOST_FIXTURE_TEST_CASE( RegressionTHPadInnerLayerFlashing, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22826/issue22826", m_board );

    KI_TEST::FillZones( m_board.get() );

    PCB_LAYER_ID in2Cu = m_board->GetLayerID( wxT( "In2.Cu" ) );
    int padsWithMissingFlashing = 0;
    int totalConditionalPads = 0;

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            if( !pad->GetRemoveUnconnected() )
                continue;

            if( !pad->HasHole() )
                continue;

            if( pad->GetNetname() != "VBUS_DUT" && pad->GetNetname() != "VBUS_DBG" )
                continue;

            totalConditionalPads++;

            // Check if the pad should flash on In2.Cu
            bool shouldFlash = false;

            for( ZONE* zone : m_board->Zones() )
            {
                if( zone->GetIsRuleArea() )
                    continue;

                if( zone->GetNetCode() != pad->GetNetCode() )
                    continue;

                if( !zone->IsOnLayer( in2Cu ) )
                    continue;

                if( zone->Outline()->Contains( pad->GetPosition() ) )
                {
                    shouldFlash = true;
                    break;
                }
            }

            if( shouldFlash && !pad->FlashLayer( in2Cu ) )
            {
                BOOST_TEST_MESSAGE( wxString::Format( "Pad %s at (%d, %d) on net %s is inside zone but not flashing "
                                                      "on In2.Cu",
                                                      pad->GetNumber(),
                                                      pad->GetPosition().x,
                                                      pad->GetPosition().y,
                                                      pad->GetNetname() ) );
                padsWithMissingFlashing++;
            }
        }
    }

    BOOST_TEST_MESSAGE( wxString::Format( "Total conditional pads: %d, Pads with missing flashing: %d",
                                          totalConditionalPads,
                                          padsWithMissingFlashing ) );

    BOOST_CHECK_MESSAGE( padsWithMissingFlashing == 0,
                         wxString::Format( "Found %d TH pads that should flash on inner layers but don't. This "
                                           "indicates issue 22826 is not fixed.",
                                           padsWithMissingFlashing ) );
}


/**
 * Issue 24865: inner-layer annular rings vanish on some thermal reliefs.
 *
 * TH pads set to "Front, back and connected layers" sit inside same-net inner zones. The spokes
 * connect and the fill reaches the pad, but the post-fill flash check only accepted fill within
 * the hole radius of the pad center, which is exactly where the spoke ends. For some hole sizes
 * (drill 1.1 and 1.4 mm) that rounded out and a connected pad lost its ring. Every pad inside
 * its same-net inner zone must stay flashed after the fill.
 */
BOOST_FIXTURE_TEST_CASE( RegressionThermalReliefAnnularRing45, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24865/issue24865", m_board );

    KI_TEST::FillZones( m_board.get() );

    const PCB_LAYER_ID innerLayers[] = { m_board->GetLayerID( wxT( "In1.Cu" ) ),
                                         m_board->GetLayerID( wxT( "In2.Cu" ) ) };

    int padsWithMissingFlashing = 0;
    int totalConditionalPads = 0;

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            if( !pad->GetRemoveUnconnected() || !pad->HasHole() )
                continue;

            for( PCB_LAYER_ID layer : innerLayers )
            {
                bool shouldFlash = false;

                for( ZONE* zone : m_board->Zones() )
                {
                    if( zone->GetIsRuleArea() || zone->GetNetCode() != pad->GetNetCode() )
                        continue;

                    if( !zone->IsOnLayer( layer ) )
                        continue;

                    if( zone->Outline()->Contains( pad->GetPosition() ) )
                    {
                        shouldFlash = true;
                        break;
                    }
                }

                if( !shouldFlash )
                    continue;

                totalConditionalPads++;

                if( !pad->FlashLayer( layer ) )
                {
                    BOOST_TEST_MESSAGE( wxString::Format( "Pad %s (drill %.2f mm, spoke angle %.0f deg) on net %s "
                                                          "is inside the zone but not flashing on %s",
                                                          pad->GetNumber(),
                                                          pcbIUScale.IUTomm( pad->GetDrillSize().x ),
                                                          pad->GetThermalSpokeAngle( PADSTACK::ALL_LAYERS ).AsDegrees(),
                                                          pad->GetNetname(),
                                                          m_board->GetLayerName( layer ) ) );
                    padsWithMissingFlashing++;
                }
            }
        }
    }

    BOOST_TEST_MESSAGE( wxString::Format( "Pads inside inner-layer zones: %d, missing flashing: %d",
                                          totalConditionalPads,
                                          padsWithMissingFlashing ) );

    BOOST_CHECK_MESSAGE( padsWithMissingFlashing == 0,
                         wxString::Format( "Found %d TH pads inside a same-net inner-layer zone that lost their "
                                           "annular ring after fill. This indicates issue 24865 is not fixed.",
                                           padsWithMissingFlashing ) );
}


/**
 * Test for issue 19405: Rounded teardrop geometry should not create concave shapes
 * when connecting to rounded rectangle pads at corners.
 *
 * The test board has a rounded rectangle pad with a track connecting to its short side
 * (hitting the corner radius). With curved teardrops enabled, the teardrop should not
 * intersect the pad's corner radius, which would create sharp inside corners.
 */
BOOST_FIXTURE_TEST_CASE( RegressionRoundRectTeardropGeometry, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue19405_roundrect_teardrop", m_board );

    // Set up tool manager for teardrop generation
    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    // Generate teardrops
    BOARD_COMMIT commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    // Find teardrop zones
    int teardropCount = 0;
    bool foundBadTeardrop = false;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->IsTeardropArea() )
            continue;

        teardropCount++;

        // Get the teardrop outline
        const SHAPE_POLY_SET* outline = zone->Outline();

        if( !outline || outline->OutlineCount() == 0 )
            continue;

        const SHAPE_LINE_CHAIN& chain = outline->Outline( 0 );

        // Check that the teardrop polygon is convex or at least doesn't have
        // any sharp concave angles that would indicate intersection with the pad corner.
        // A well-formed teardrop should have all turns in the same direction
        // (or very close to it) except at the pad anchor points.
        int concaveCount = 0;

        for( int i = 0; i < chain.PointCount(); i++ )
        {
            int prev = ( i == 0 ) ? chain.PointCount() - 1 : i - 1;
            int next = ( i + 1 ) % chain.PointCount();

            VECTOR2I v1 = chain.CPoint( i ) - chain.CPoint( prev );
            VECTOR2I v2 = chain.CPoint( next ) - chain.CPoint( i );

            // Cross product gives handedness of turn
            int64_t cross = (int64_t) v1.x * v2.y - (int64_t) v1.y * v2.x;

            // Count significant concave turns (negative cross product for CCW polygons)
            // Small values are numerical noise
            if( cross < -1000 )
                concaveCount++;
        }

        // A teardrop should have at most 2-3 concave points (at the pad anchor points)
        // Many concave points indicate the curve is intersecting the pad corner
        if( concaveCount > 5 )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "Teardrop has %d concave vertices, indicating possible corner "
                                                  "intersection",
                                                   concaveCount ) );
            foundBadTeardrop = true;
        }
    }

    BOOST_CHECK_MESSAGE( teardropCount > 0, "Expected at least one teardrop zone" );

    BOOST_CHECK_MESSAGE( !foundBadTeardrop, "Found teardrop with excessive concave vertices, indicating "
                                            "issue 19405 - teardrop curve intersecting rounded rectangle corner" );
}


/**
 * Reproduction for the teardrop "spike" bug: a track entering a long thin roundrect pad
 * nearly parallel to the pad's long axis, then bending into a second segment toward a via,
 * must not produce a teardrop polygon with a vertex spiking far outside the track/pad corridor.
 */
BOOST_FIXTURE_TEST_CASE( RegressionTeardropSpike, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "teardrop_spike", m_board );

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    int  teardropCount = 0;
    bool foundSpike = false;

    const int maxError = m_board->GetDesignSettings().m_MaxError;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->IsTeardropArea() )
            continue;

        teardropCount++;

        PCB_LAYER_ID layer = zone->GetFirstLayer();
        int          netcode = zone->GetNetCode();

        // A well-formed teardrop only ever covers the copper it bridges: the pads/vias it
        // anchors on and the track(s) it follows. Build that corridor from all copper on the
        // teardrop's net and layer (generously inflated) and require the teardrop to lie
        // inside it. A spike sweeps area outside the corridor.
        SHAPE_POLY_SET corridor;

        for( FOOTPRINT* fp : m_board->Footprints() )
        {
            for( PAD* pad : fp->Pads() )
            {
                if( pad->GetNetCode() == netcode && pad->IsOnLayer( layer ) )
                    pad->TransformShapeToPolygon( corridor, layer, 0, maxError, ERROR_OUTSIDE );
            }
        }

        for( PCB_TRACK* track : m_board->Tracks() )
        {
            if( track->GetNetCode() == netcode && track->IsOnLayer( layer ) )
                track->TransformShapeToPolygon( corridor, layer, 0, maxError, ERROR_OUTSIDE );
        }

        // Inflate by a full track width so the teardrop's flare toward the pad, which is
        // legitimately wider than the bare track, is comfortably inside the corridor.
        corridor.Inflate( pcbIUScale.mmToIU( 0.127 ), CORNER_STRATEGY::ROUND_ALL_CORNERS,
                          maxError );
        corridor.Simplify();

        SHAPE_POLY_SET outside = *zone->Outline();
        outside.BooleanSubtract( corridor );

        double tdArea = std::abs( zone->Outline()->Area() );
        double outArea = std::abs( outside.Area() );
        double ratio = tdArea > 0 ? outArea / tdArea : 0.0;

        BOOST_TEST_MESSAGE( wxString::Format( "Teardrop on layer %d: area %.0f, area outside corridor %.0f (%.1f%%)",
                                              (int) layer,
                                              tdArea,
                                              outArea,
                                              ratio * 100.0 ) );

        if( ratio > 0.02 )
        {
            foundSpike = true;
            BOOST_TEST_MESSAGE( wxString::Format( "Teardrop on layer %d sweeps %.1f%% of its area outside the "
                                                  "track/pad corridor (spike)",
                                                  (int) layer,
                                                  ratio * 100.0 ) );
        }
    }

    BOOST_CHECK_MESSAGE( teardropCount > 0, "Expected at least one teardrop zone" );
    BOOST_CHECK_MESSAGE( !foundSpike, "A teardrop vertex spikes outside the track/pad corridor it should follow" );
}


/**
 * A track entering one lobe of a custom pad whose anchor sits ~7mm away, alongside a circular
 * pad of the same number covering the same track end.
 *
 * The teardrop must be built around the copper the track enters, not around the pad anchor.
 * Unlike RegressionTeardropSpike the bad vertex stays inside the pad's snake-shaped copper, so
 * a corridor test misses it; what marks it wrong is how far from the track the teardrop reaches.
 */
BOOST_FIXTURE_TEST_CASE( RegressionTeardropCustomPadAnchor, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "teardrop_custom_pad_anchor", m_board );

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT     commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    // A teardrop reaches at most its max length along the track plus the pad's minor width into
    // the pad, so their sum bounds every legitimate vertex and still sits far below the 7mm spike
    int maxReach = 0;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        for( PAD* pad : fp->Pads() )
        {
            const TEARDROP_PARAMETERS& prms = pad->GetTeardropParams();
            VECTOR2I                   size = pad->GetSize( PADSTACK::ALL_LAYERS );

            maxReach = std::max( maxReach, prms.m_TdMaxLen + std::min( size.x, size.y ) );
        }
    }

    BOOST_REQUIRE( maxReach > 0 );

    int  teardropCount = 0;
    bool foundSpike = false;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->IsTeardropArea() )
            continue;

        teardropCount++;

        PCB_LAYER_ID layer = zone->GetFirstLayer();

        for( const VECTOR2I& pt : zone->Outline()->Outline( 0 ).CPoints() )
        {
            SEG::ecoord bestSq = std::numeric_limits<SEG::ecoord>::max();

            for( PCB_TRACK* track : m_board->Tracks() )
            {
                if( !track->IsOnLayer( layer ) )
                    continue;

                bestSq = std::min( bestSq, SEG( track->GetStart(), track->GetEnd() ).SquaredDistance( pt ) );
            }

            double dist = std::sqrt( (double) bestSq );

            if( dist > maxReach )
            {
                foundSpike = true;
                BOOST_TEST_MESSAGE( wxString::Format( "Teardrop vertex (%.4f, %.4f) is %.4f mm from the nearest "
                                                      "track, max allowed %.4f mm",
                                                      pcbIUScale.IUTomm( pt.x ), pcbIUScale.IUTomm( pt.y ),
                                                      pcbIUScale.IUTomm( KiROUND( dist ) ),
                                                      pcbIUScale.IUTomm( maxReach ) ) );
            }
        }
    }

    // Both pads numbered "2" cover the track end, so without this a dropped custom-pad teardrop
    // would leave the circular pad's teardrop passing the spike check alone
    BOOST_CHECK_MESSAGE( teardropCount == 2, wxString::Format( "Expected a teardrop on each of the two pads covering "
                                                               "the track end, found %d",
                                                               teardropCount ) );
    BOOST_CHECK_MESSAGE( !foundSpike, "A teardrop reaches far past its anchor track, indicating it was built around "
                                      "the custom pad's anchor position instead of the copper the track enters" );
}


BOOST_FIXTURE_TEST_CASE( RegressionTeardropArcAnchor, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "teardrop_arc_anchor", m_board );

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT     commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    BOOST_REQUIRE( !m_board->Footprints().empty() );
    BOOST_REQUIRE( !m_board->Footprints().front()->Pads().empty() );

    PAD* pad = m_board->Footprints().front()->Pads().front();

    const int minEdgeLen = 2 * m_board->GetDesignSettings().m_MaxError;

    int teardropCount = 0;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->IsTeardropArea() )
            continue;

        teardropCount++;

        const SHAPE_LINE_CHAIN& chain = zone->Outline()->COutline( 0 );

        SEG         throat;
        SEG::ecoord bestSq = -1;

        for( int ii = 0; ii < chain.SegmentCount(); ii++ )
        {
            SEG seg = chain.CSegment( ii );

            if( seg.Length() < minEdgeLen )
                continue;

            SEG::ecoord distSq = ( seg.Center() - pad->GetPosition() ).SquaredEuclideanNorm();

            if( distSq > bestSq )
            {
                bestSq = distSq;
                throat = seg;
            }
        }

        BOOST_REQUIRE( bestSq >= 0 );

        for( const VECTOR2I& pt : { throat.A, throat.B } )
        {
            bool onTrack = false;

            for( PCB_TRACK* track : m_board->Tracks() )
                onTrack |= track->HitTest( pt, 0 );

            BOOST_CHECK_MESSAGE( onTrack, wxString::Format( "Teardrop anchor (%.6f, %.6f) mm is off the "
                                                            "track copper",
                                                            pcbIUScale.IUTomm( pt.x ), pcbIUScale.IUTomm( pt.y ) ) );
        }
    }

    BOOST_CHECK_MESSAGE( teardropCount == 1, wxString::Format( "Expected 1 teardrop zone, found %d", teardropCount ) );
}


/**
 * Test that teardrops connecting to oval pads at their curved ends have proper tangent curves.
 *
 * Oval pads have semicircular ends. When a track connects to the curved end, the teardrop
 * curve should be tangent to the semicircle, similar to how rounded rectangle corners are
 * handled.
 */
BOOST_FIXTURE_TEST_CASE( OvalPadTeardropGeometry, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "oval_teardrop", m_board );

    // Set up tool manager for teardrop generation
    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    // Generate teardrops
    BOARD_COMMIT commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    // Find teardrop zones
    int teardropCount = 0;
    bool foundBadTeardrop = false;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->IsTeardropArea() )
            continue;

        teardropCount++;

        const SHAPE_POLY_SET* outline = zone->Outline();

        if( !outline || outline->OutlineCount() == 0 )
            continue;

        const SHAPE_LINE_CHAIN& chain = outline->Outline( 0 );

        // Check for excessive concave vertices that would indicate the teardrop curve
        // is not tangent to the oval's semicircular end
        int concaveCount = 0;

        for( int i = 0; i < chain.PointCount(); i++ )
        {
            int prev = ( i == 0 ) ? chain.PointCount() - 1 : i - 1;
            int next = ( i + 1 ) % chain.PointCount();

            VECTOR2I v1 = chain.CPoint( i ) - chain.CPoint( prev );
            VECTOR2I v2 = chain.CPoint( next ) - chain.CPoint( i );

            int64_t cross = (int64_t) v1.x * v2.y - (int64_t) v1.y * v2.x;

            if( cross < -1000 )
                concaveCount++;
        }

        if( concaveCount > 5 )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "Oval teardrop has %d concave vertices", concaveCount ) );
            foundBadTeardrop = true;
        }
    }

    BOOST_CHECK_MESSAGE( teardropCount > 0, "Expected at least one teardrop zone" );

    BOOST_CHECK_MESSAGE( !foundBadTeardrop, "Found teardrop with excessive concave vertices on oval pad, "
                                            "indicating curve is not tangent to semicircular end" );
}


BOOST_FIXTURE_TEST_CASE( RotatedPadTeardropGeometry, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "oval_teardrop", m_board );

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    auto buildTeardrop = [&]() -> SHAPE_POLY_SET
    {
        BOARD_COMMIT commit( &toolMgr );
        TEARDROP_MANAGER( m_board.get(), &toolMgr ).UpdateTeardrops( commit, nullptr, nullptr, true );
        commit.Push( wxEmptyString, SKIP_UNDO | SKIP_SET_DIRTY );

        BOOST_REQUIRE_EQUAL( m_board->Zones().size(), 1 );
        return *m_board->Zones().front()->Outline();
    };

    PAD* pad = m_board->Footprints().front()->Pads().front();
    pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::ROUNDRECT );

    SHAPE_POLY_SET expected = buildTeardrop();
    expected.Rotate( ANGLE_45 );

    pad->Rotate( VECTOR2I(), ANGLE_45 );
    m_board->Tracks().front()->Rotate( VECTOR2I(), ANGLE_45 );

    SHAPE_POLY_SET difference = buildTeardrop();
    difference.BooleanXor( expected );

    BOOST_CHECK_LT( difference.Area(), expected.Area() * 0.01 );
}


/**
 * Test that teardrops connecting to large circular pads maintain proper tangent contact.
 *
 * When a circle is larger than the configured teardrop max width, the anchor points should
 * still be on the actual circle edge (not on a clipped boundary) to ensure the teardrop
 * curve is tangent to the circle.
 */
BOOST_FIXTURE_TEST_CASE( LargeCircleTeardropGeometry, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "large_circle_teardrop", m_board );

    // Set up tool manager for teardrop generation
    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    // Generate teardrops
    BOARD_COMMIT commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    // Find the pad and its teardrop
    PAD* largePad = nullptr;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        for( PAD* pad : fp->Pads() )
        {
            if( pad->GetShape( F_Cu ) == PAD_SHAPE::CIRCLE )
            {
                largePad = pad;
                break;
            }
        }
    }

    BOOST_REQUIRE_MESSAGE( largePad != nullptr, "Expected a circular pad in test board" );

    int padRadius = largePad->GetSize( F_Cu ).x / 2;
    VECTOR2I padCenter = largePad->GetPosition();

    // Find teardrop zones
    int teardropCount = 0;
    bool foundBadTeardrop = false;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->IsTeardropArea() )
            continue;

        teardropCount++;

        const SHAPE_POLY_SET* outline = zone->Outline();

        if( !outline || outline->OutlineCount() == 0 )
            continue;

        const SHAPE_LINE_CHAIN& chain = outline->Outline( 0 );

        // Check for excessive concave vertices
        int concaveCount = 0;

        for( int i = 0; i < chain.PointCount(); i++ )
        {
            int prev = ( i == 0 ) ? chain.PointCount() - 1 : i - 1;
            int next = ( i + 1 ) % chain.PointCount();

            VECTOR2I v1 = chain.CPoint( i ) - chain.CPoint( prev );
            VECTOR2I v2 = chain.CPoint( next ) - chain.CPoint( i );

            int64_t cross = (int64_t) v1.x * v2.y - (int64_t) v1.y * v2.x;

            if( cross < -1000 )
                concaveCount++;
        }

        if( concaveCount > 5 )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "Large circle teardrop has %d concave vertices", concaveCount ) );
            foundBadTeardrop = true;
        }

        // Also verify that the teardrop anchor points near the pad are approximately
        // on the circle edge (within tolerance)
        int maxError = m_board->GetDesignSettings().m_MaxError;

        for( int i = 0; i < chain.PointCount(); i++ )
        {
            VECTOR2I pt = chain.CPoint( i );
            double dist = ( pt - padCenter ).EuclideanNorm();

            // Points that are close to the circle should be approximately on it
            if( dist > padRadius * 0.5 && dist < padRadius * 1.5 )
            {
                double deviation = std::abs( dist - padRadius );

                // Allow some tolerance for polygon approximation
                if( deviation > maxError * 5 && deviation < padRadius * 0.2 )
                {
                    BOOST_TEST_MESSAGE( wxString::Format(
                            "Teardrop point at distance %.2f from pad center (radius %.2f), "
                            "deviation %.2f exceeds tolerance",
                            dist / 1000.0, padRadius / 1000.0, deviation / 1000.0 ) );
                }
            }
        }
    }

    BOOST_CHECK_MESSAGE( teardropCount > 0, "Expected at least one teardrop zone" );

    BOOST_CHECK_MESSAGE( !foundBadTeardrop,
                         "Found teardrop with excessive concave vertices on large circle, "
                         "indicating anchor points may not be on circle edge" );
}


/**
 * Test for issue 23123: Coincident pads from different footprints with different nets
 * must each get proper zone treatment.
 *
 * When two pads occupy the same position with the same geometry but different nets, the
 * zone filler's deduplication must not skip the second pad. A pad whose net differs from
 * the zone needs clearance; a pad matching the zone net gets thermal relief. If the
 * deduplication key omits the net code, the second pad is silently dropped and no
 * clearance is created.
 */
BOOST_FIXTURE_TEST_CASE( RegressionCoincidentPadClearance, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue23123_minimal", m_board );

    KI_TEST::FillZones( m_board.get() );

    // After filling, every pad whose net differs from the zone must have clearance.
    // Check each zone/pad combination on each shared layer.
    int violations = 0;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetIsRuleArea() )
            continue;

        for( PCB_LAYER_ID layer : zone->GetLayerSet().Seq() )
        {
            if( !zone->HasFilledPolysForLayer( layer ) )
                continue;

            const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( layer );

            for( PAD* pad : m_board->GetPads() )
            {
                if( !pad->IsOnLayer( layer ) )
                    continue;

                if( pad->GetNetCode() == zone->GetNetCode() )
                    continue;

                std::shared_ptr<SHAPE> padShape = pad->GetEffectiveShape( layer );
                int clearance = padShape->GetClearance( fill.get() );

                if( clearance < 1 )
                {
                    BOOST_TEST_MESSAGE( wxString::Format(
                            "Pad %s (net %s) at (%d, %d) has zero clearance to zone %s "
                            "on layer %s",
                            pad->GetNumber(), pad->GetNetname(),
                            pad->GetPosition().x, pad->GetPosition().y,
                            zone->GetNetname(), m_board->GetLayerName( layer ) ) );
                    violations++;
                }
            }
        }
    }

    BOOST_CHECK_MESSAGE( violations == 0,
                         wxString::Format( "Found %d pads with missing zone clearance. "
                                           "Coincident pads with different nets must not be "
                                           "deduplicated in zone fill knockout.",
                                           violations ) );
}


/**
 * Verify zone fills clear PTH pads on different nets.
 *
 * After fill, DRC must report zero zone-to-pad clearance violations.  Clipper2
 * rounds corridor-cut vertices to integer coordinates; they can land within 1nm
 * of a segment endpoint but are not true pinch points.  Exact collinearity
 * detection keeps them from triggering splits that extend triangles into knockout
 * areas.
 */
BOOST_FIXTURE_TEST_CASE( ZoneViaNetClearance, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "connect/connect", m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    KI_TEST::FillZones( m_board.get() );

    std::vector<DRC_ITEM> violations;

    bds.m_DRCEngine->InitEngine( wxFileName() );

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_CLEARANCE )
                {
                    BOARD_ITEM* item_a = m_board->ResolveItem( aItem->GetMainItemID() );
                    BOARD_ITEM* item_b = m_board->ResolveItem( aItem->GetAuxItemID() );

                    ZONE* zone_a = dynamic_cast<ZONE*>( item_a );
                    ZONE* zone_b = dynamic_cast<ZONE*>( item_b );

                    if( zone_a || zone_b )
                        violations.push_back( *aItem );
                }
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    BOOST_CHECK_EQUAL( violations.size(), 0 );
}


/**
 * Verify that custom DRC rules with identical conditions but different layer scopes
 * are both applied correctly during zone fill.
 *
 * Two rules: outer layer 4.6mm clearance, inner layer 2.3mm clearance, both with
 * the same condition "A.hasNetclass('HV') && B.hasNetclass('LV')". After fill,
 * the zone-to-zone clearance should match the rule for that layer.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23339
 */
BOOST_FIXTURE_TEST_CASE( ZoneLayerSpecificRules, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue23339_zone_layer_rules", m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    // First verify that EvalRules returns the correct clearance per layer
    ZONE* hvZone = nullptr;
    ZONE* lvZone = nullptr;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetNetname() == "HV_NET" )
            hvZone = zone;
        else if( zone->GetNetname() == "LV_NET" )
            lvZone = zone;
    }

    BOOST_REQUIRE( hvZone );
    BOOST_REQUIRE( lvZone );

    // Outer layer rule should give 4.6mm clearance on F.Cu
    DRC_CONSTRAINT outerConstraint = bds.m_DRCEngine->EvalRules( CLEARANCE_CONSTRAINT, hvZone, lvZone, F_Cu );

    BOOST_TEST_MESSAGE( "F.Cu clearance: " << outerConstraint.GetValue().Min()
                        << " (expected " << pcbIUScale.mmToIU( 4.6 ) << ")" );
    BOOST_CHECK_EQUAL( outerConstraint.GetValue().Min(), pcbIUScale.mmToIU( 4.6 ) );

    // Inner layer rule should give 2.3mm clearance on In1.Cu
    DRC_CONSTRAINT innerConstraint = bds.m_DRCEngine->EvalRules( CLEARANCE_CONSTRAINT, hvZone, lvZone, In1_Cu );

    BOOST_TEST_MESSAGE( "In1.Cu clearance: " << innerConstraint.GetValue().Min()
                        << " (expected " << pcbIUScale.mmToIU( 2.3 ) << ")" );
    BOOST_CHECK_EQUAL( innerConstraint.GetValue().Min(), pcbIUScale.mmToIU( 2.3 ) );

    // Now fill zones and check that fills actually respect the clearances
    KI_TEST::FillZones( m_board.get() );

    // Run DRC and verify no clearance violations between zones
    std::vector<DRC_ITEM> violations;

    bds.m_DRCEngine->InitEngine( wxFileName() );

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_CLEARANCE )
                {
                    BOARD_ITEM* item_a = m_board->ResolveItem( aItem->GetMainItemID() );
                    BOARD_ITEM* item_b = m_board->ResolveItem( aItem->GetAuxItemID() );

                    ZONE* zone_a = dynamic_cast<ZONE*>( item_a );
                    ZONE* zone_b = dynamic_cast<ZONE*>( item_b );

                    if( zone_a && zone_b )
                    {
                        BOOST_TEST_MESSAGE( "Zone-to-zone clearance violation on layer "
                                            << aLayer << ": " << aItem->GetErrorMessage( true ) );
                        violations.push_back( *aItem );
                    }
                }
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    BOOST_CHECK_EQUAL( violations.size(), 0 );
}


BOOST_FIXTURE_TEST_CASE( RegressionZoneFillMinWidthAfterKnockout, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue23332_min_width/issue23332_min_width", m_board );

    KI_TEST::FillZones( m_board.get() );

    int epsilon = pcbIUScale.mmToIU( 0.001 );

    for( ZONE* zone : m_board->Zones() )
    {
        int half_min_width = zone->GetMinThickness() / 2;

        if( half_min_width - epsilon <= epsilon )
            continue;

        for( PCB_LAYER_ID layer : zone->GetLayerSet().Seq() )
        {
            if( !zone->HasFilledPolysForLayer( layer ) )
                continue;

            std::shared_ptr<SHAPE_POLY_SET> fill = zone->GetFilledPolysList( layer );

            if( !fill || fill->OutlineCount() == 0 )
                continue;

            // Check each filled island individually so that a tiny thin sliver
            // isn't masked by a large zone's total area
            for( int ii = 0; ii < fill->OutlineCount(); ii++ )
            {
                SHAPE_POLY_SET island;
                island.AddOutline( fill->Outline( ii ) );

                for( int jj = 0; jj < fill->HoleCount( ii ); jj++ )
                    island.AddHole( fill->Hole( ii, jj ) );

                double originalArea = island.Area();

                if( originalArea <= 0 )
                    continue;

                SHAPE_POLY_SET test = island.CloneDropTriangulation();

                test.Deflate( half_min_width - epsilon, CORNER_STRATEGY::CHAMFER_ALL_CORNERS, ARC_HIGH_DEF );

                test.Inflate( half_min_width - epsilon, CORNER_STRATEGY::ROUND_ALL_CORNERS, ARC_HIGH_DEF, true );

                double prunedArea = test.Area();
                double areaLoss = ( originalArea - prunedArea ) / originalArea;

                BOOST_TEST_MESSAGE( wxString::Format( "Zone %s layer %d island %d: area=%.0f, loss=%.4f%%",
                                                      zone->GetNetname(),
                                                      static_cast<int>( layer ),
                                                      ii,
                                                      originalArea,
                                                      areaLoss * 100.0 ) );

                BOOST_CHECK_MESSAGE( areaLoss < 0.01,
                                     wxString::Format( "Zone %s layer %d island %d lost %.2f%% area from "
                                                       "min-width pruning (min_width=%.3fmm)",
                                                       zone->GetNetname(),
                                                       static_cast<int>( layer ),
                                                       ii,
                                                       areaLoss * 100.0,
                                                       zone->GetMinThickness() / (double) pcbIUScale.IU_PER_MM ) );
            }
        }
    }
}


BOOST_FIXTURE_TEST_CASE( RegressionSameNetOverlappingZones, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue23418/testing", m_board );

    KI_TEST::FillZones( m_board.get() );

    int epsilon = pcbIUScale.mmToIU( 0.001 );

    for( ZONE* zone : m_board->Zones() )
    {
        int half_min_width = zone->GetMinThickness() / 2;

        if( half_min_width - epsilon <= epsilon )
            continue;

        for( PCB_LAYER_ID layer : zone->GetLayerSet().Seq() )
        {
            if( !zone->HasFilledPolysForLayer( layer ) )
                continue;

            std::shared_ptr<SHAPE_POLY_SET> fill = zone->GetFilledPolysList( layer );

            if( !fill || fill->OutlineCount() == 0 )
                continue;

            for( int ii = 0; ii < fill->OutlineCount(); ii++ )
            {
                SHAPE_POLY_SET island;
                island.AddOutline( fill->Outline( ii ) );

                for( int jj = 0; jj < fill->HoleCount( ii ); jj++ )
                    island.AddHole( fill->Hole( ii, jj ) );

                double originalArea = island.Area();

                if( originalArea <= 0 )
                    continue;

                SHAPE_POLY_SET test = island.CloneDropTriangulation();

                test.Deflate( half_min_width - epsilon, CORNER_STRATEGY::CHAMFER_ALL_CORNERS, ARC_HIGH_DEF );

                test.Inflate( half_min_width - epsilon, CORNER_STRATEGY::ROUND_ALL_CORNERS, ARC_HIGH_DEF, true );

                double prunedArea = test.Area();
                double areaLoss = ( originalArea - prunedArea ) / originalArea;

                BOOST_CHECK_MESSAGE( areaLoss < 0.01,
                                     wxString::Format( "Zone %s (priority %d) layer %d island %d lost %.2f%% area "
                                                       "from min-width pruning, suggesting degenerate geometry "
                                                       "from overlapping same-net zones",
                                                       zone->GetNetname(),
                                                       zone->GetAssignedPriority(),
                                                       static_cast<int>( layer ),
                                                       ii,
                                                       areaLoss * 100.0 ) );
            }
        }
    }
}


BOOST_FIXTURE_TEST_CASE( RegressionDiffNetOverlappingZones, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };

    auto runAreaLossCheck =
            [this]( bool aIterative )
            {
                ADVANCED_CFG& innerCfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
                innerCfg.m_ZoneFillIterativeRefill = aIterative;

                KI_TEST::LoadBoard( m_settingsManager, "issue23418_diffnet/testing", m_board );
                KI_TEST::FillZones( m_board.get() );

                int epsilon = pcbIUScale.mmToIU( 0.001 );

                for( ZONE* zone : m_board->Zones() )
                {
                    int half_min_width = zone->GetMinThickness() / 2;

                    if( half_min_width - epsilon <= epsilon )
                        continue;

                    for( PCB_LAYER_ID layer : zone->GetLayerSet().Seq() )
                    {
                        if( !zone->HasFilledPolysForLayer( layer ) )
                            continue;

                        std::shared_ptr<SHAPE_POLY_SET> fill = zone->GetFilledPolysList( layer );

                        if( !fill || fill->OutlineCount() == 0 )
                            continue;

                        for( int ii = 0; ii < fill->OutlineCount(); ii++ )
                        {
                            SHAPE_POLY_SET island;
                            island.AddOutline( fill->Outline( ii ) );

                            for( int jj = 0; jj < fill->HoleCount( ii ); jj++ )
                                island.AddHole( fill->Hole( ii, jj ) );

                            double originalArea = island.Area();

                            if( originalArea <= 0 )
                                continue;

                            SHAPE_POLY_SET test = island.CloneDropTriangulation();

                            test.Deflate( half_min_width - epsilon, CORNER_STRATEGY::CHAMFER_ALL_CORNERS,
                                          ARC_HIGH_DEF );

                            test.Inflate( half_min_width - epsilon, CORNER_STRATEGY::ROUND_ALL_CORNERS,
                                          ARC_HIGH_DEF, true );

                            double prunedArea = test.Area();
                            double areaLoss = ( originalArea - prunedArea ) / originalArea;

                            BOOST_CHECK_MESSAGE( areaLoss < 0.01,
                                                 wxString::Format( "Zone %s (priority %d) layer %d island %d lost "
                                                                   "%.2f%% area (iterative=%d), suggesting degenerate "
                                                                   "geometry from different-net zone knockouts",
                                                                   zone->GetNetname(),
                                                                   zone->GetAssignedPriority(),
                                                                   static_cast<int>( layer ),
                                                                   ii,
                                                                   areaLoss * 100.0,
                                                                   aIterative ) );
                        }
                    }
                }
            };

    runAreaLossCheck( false );
    runAreaLossCheck( true );
}


/**
 * Test for issue 23535: Thermal relief spokes should not extend into areas knocked out
 * by higher-priority zones on different nets.
 *
 * The test board has:
 * - A GND zone (priority 0) covering x=0..12mm
 * - A VCC zone (priority 1) covering x=8..20mm
 * - An SMD pad at (6.5, 5) on net GND with thermal relief connection
 *
 * The VCC zone knockout removes GND copper from roughly x=7.5 onward (VCC boundary at
 * x=8 minus 0.5mm clearance).  The pad's thermal gap extends to x=7.75 on the right
 * side.  Without the fix, a right-pointing thermal spoke is incorrectly kept because
 * the spoke endpoint test area does not account for zone-to-zone clearances.  This
 * leaves a stub of copper in the thermal gap that does not connect to zone copper.
 */
BOOST_FIXTURE_TEST_CASE( RegressionThermalReliefsToNowhere, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;
    cfg.m_ZoneFillIterativeRefill = true;

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };

    KI_TEST::LoadBoard( m_settingsManager, "issue23535_minimal/issue23535_minimal", m_board );

    KI_TEST::FillZones( m_board.get() );

    ZONE* gndZone = nullptr;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetNetname() == "GND" )
            gndZone = zone;
    }

    BOOST_REQUIRE( gndZone );
    BOOST_REQUIRE( gndZone->HasFilledPolysForLayer( F_Cu ) );

    const std::shared_ptr<SHAPE_POLY_SET>& gndFill = gndZone->GetFilledPolysList( F_Cu );

    // The pad is at (6.5mm, 5mm) with size 1.5mm and thermal gap 0.5mm.
    // The right edge of the pad is at x=7.25mm, thermal gap extends to x=7.75mm.
    // After zone knockout, GND fill stops at roughly x=7.5mm.
    //
    // A thermal-relief-to-nowhere spoke would create copper at a point inside the
    // thermal gap but past the zone fill boundary.  Check a point at (7.4mm, 5mm)
    // which is in the thermal gap (x > 7.25) and near the knockout edge.
    VECTOR2I spokeTestPoint( pcbIUScale.mmToIU( 7.4 ), pcbIUScale.mmToIU( 5.0 ) );

    bool hasSpokeToNowhere = gndFill->Contains( spokeTestPoint );

    BOOST_CHECK_MESSAGE( !hasSpokeToNowhere, "GND zone fill contains copper at the thermal gap test point (7.4, 5.0), "
                                             "indicating a thermal relief spoke to nowhere (issue 23535)." );

    // Also verify that the left-pointing spoke still connects properly.
    // A point at (5.6mm, 5mm) is in the thermal gap on the left side and should have
    // copper from a valid left-pointing spoke.
    VECTOR2I validSpokePoint( pcbIUScale.mmToIU( 5.6 ), pcbIUScale.mmToIU( 5.0 ) );

    bool hasValidSpoke = gndFill->Contains( validSpokePoint );

    BOOST_CHECK_MESSAGE( hasValidSpoke, "GND zone fill does not contain copper at the valid spoke test point "
                                        "(5.6, 5.0). The fix may have incorrectly removed valid spokes." );
}


// J1 pad 1 regains its In3.Cu spokes once island removal clears the +3.3V copper round it (issue 24175)
BOOST_FIXTURE_TEST_CASE( RegressionSpokesRecoveredAfterIslandRemoval, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;
    cfg.m_ZoneFillIterativeRefill = true;

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };

    KI_TEST::LoadBoard( m_settingsManager, "issue24175/issue24175", m_board );

    KI_TEST::FillZones( m_board.get() );

    auto findPad =
            [&]( const wxString& aReference ) -> PAD*
            {
                for( FOOTPRINT* footprint : m_board->Footprints() )
                {
                    if( footprint->GetReference() == aReference )
                        return footprint->FindPadByNumber( wxT( "1" ) );
                }

                return nullptr;
            };

    // Thin strips along the four spoke directions, from aInner to aOuter mm off the pad centre
    auto spokeStrips =
            []( const PAD* aPad, double aInner, double aOuter ) -> SHAPE_POLY_SET
            {
                const EDA_ANGLE spokeAngle = aPad->GetOrientation() + aPad->GetThermalSpokeAngle( In3_Cu );
                const int       halfWidth = pcbIUScale.mmToIU( 0.01 );
                const int       inner = pcbIUScale.mmToIU( aInner );
                const int       outer = pcbIUScale.mmToIU( aOuter );
                SHAPE_POLY_SET  strips;

                for( int ii = 0; ii < 4; ++ii )
                {
                    SHAPE_LINE_CHAIN strip( { VECTOR2I( inner, -halfWidth ), VECTOR2I( outer, -halfWidth ),
                                              VECTOR2I( outer, halfWidth ), VECTOR2I( inner, halfWidth ) },
                                            true );

                    strip.Rotate( spokeAngle + ANGLE_90 * ii );
                    strip.Move( aPad->GetPosition() );
                    strips.AddOutline( strip );
                }

                return strips;
            };

    PAD* recovered = findPad( wxT( "J1" ) );

    BOOST_REQUIRE( recovered );

    SHAPE_POLY_SET gndFill;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetNetname() == wxT( "GND" ) && zone->HasFilledPolysForLayer( In3_Cu ) )
            gndFill.Append( *zone->GetFilledPolysList( In3_Cu ) );
    }

    // From just outside J1's 0.4 mm drill radius across the thermal gap into the plane
    SHAPE_POLY_SET strips = spokeStrips( recovered, 0.45, 0.80 );
    bool           connected = false;

    for( int ii = 0; ii < gndFill.OutlineCount() && !connected; ++ii )
    {
        SHAPE_POLY_SET uncovered = strips.CloneDropTriangulation();
        uncovered.BooleanSubtract( gndFill.UnitSet( ii ) );
        connected = uncovered.IsEmpty();
    }

    BOOST_CHECK_MESSAGE( connected, "J1 pad 1 lacks one of its four In3.Cu spokes" );

    SHAPE_POLY_SET drill;
    recovered->TransformHoleToPolygon( drill, 0, pcbIUScale.mmToIU( 0.001 ), ERROR_INSIDE );
    drill.BooleanIntersection( gndFill );

    BOOST_CHECK_MESSAGE( drill.IsEmpty(), "GND fill reaches into the J1 pad 1 drill" );
}


BOOST_AUTO_TEST_CASE( RegressionOvalPadDiagonalSpokes )
{
    const VECTOR2I padCenter( pcbIUScale.mmToIU( 100.0 ), pcbIUScale.mmToIU( 100.0 ) );

    BOARD board;
    board.Add( new NETINFO_ITEM( &board, wxT( "GND" ), 1 ) );
    board.Add( new NETINFO_ITEM( &board, wxT( "SIG" ), 2 ) );

    FOOTPRINT* footprint = new FOOTPRINT( &board );
    PAD*       pad = new PAD( footprint );

    pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::OVAL );
    pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 3.0 ), pcbIUScale.mmToIU( 3.2 ) ) );
    pad->SetPosition( padCenter );
    pad->SetThermalSpokeAngle( PADSTACK::ALL_LAYERS, ANGLE_45 );
    footprint->Add( pad );
    board.Add( footprint );
    pad->SetNetCode( 1 );

    PCB_TRACK* track = new PCB_TRACK( &board );

    track->SetLayer( F_Cu );
    track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
    track->SetStart( VECTOR2I( pcbIUScale.mmToIU( 100.0 ), pcbIUScale.mmToIU( 95.7 ) ) );
    track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 105.0 ), pcbIUScale.mmToIU( 100.7 ) ) );
    board.Add( track );
    track->SetNetCode( 2 );

    ZONE* zone = new ZONE( &board );

    zone->SetLayerSet( LSET( { F_Cu } ) );
    zone->SetNetCode( 1 );
    zone->Outline()->NewOutline();
    zone->Outline()->Append( pcbIUScale.mmToIU( 94.0 ), pcbIUScale.mmToIU( 94.0 ) );
    zone->Outline()->Append( pcbIUScale.mmToIU( 106.0 ), pcbIUScale.mmToIU( 94.0 ) );
    zone->Outline()->Append( pcbIUScale.mmToIU( 106.0 ), pcbIUScale.mmToIU( 106.0 ) );
    zone->Outline()->Append( pcbIUScale.mmToIU( 94.0 ), pcbIUScale.mmToIU( 106.0 ) );
    board.Add( zone );

    KI_TEST::FillZones( &board );

    SHAPE_POLY_SET midGap;
    pad->TransformShapeToPolygon( midGap, F_Cu, zone->GetThermalReliefGap() / 2, ARC_LOW_DEF, ERROR_OUTSIDE );

    std::shared_ptr<SHAPE_POLY_SET> fill = zone->GetFilledPolysList( F_Cu );
    std::vector<VECTOR2I>           spokeEdges;

    for( int ii = 0; ii < fill->OutlineCount(); ++ii )
    {
        std::vector<SHAPE_LINE_CHAIN::INTERSECTION> crossings;

        fill->Outline( ii ).Intersect( midGap.Outline( 0 ), crossings, true );

        for( const SHAPE_LINE_CHAIN::INTERSECTION& crossing : crossings )
        {
            if( !alg::contains( spokeEdges, crossing.p ) )
                spokeEdges.push_back( crossing.p );
        }
    }

    BOOST_CHECK_EQUAL( (int) spokeEdges.size() / 2, 4 );
}


/**
 * Test for issue 23380: Teardrops on off-center tracks should be approximately symmetric
 * about the track axis.
 *
 * When a track connects to a pad off-center (not through the pad center), the teardrop shape
 * should still flare out symmetrically from the track. Before the fix, the teardrop axis was
 * computed from the track to the pad center, causing the clipping rectangle (and thus the
 * anchor points) to be skewed relative to the track path.
 */
BOOST_FIXTURE_TEST_CASE( OffCenterTeardropSymmetry, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "off_center_teardrop", m_board );

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    // The test board has a 3mm circle pad at (100, 100) with a 0.25mm track connecting
    // at (100.75, 99) heading to (115, 99). The track enters the pad off-center: 1mm above
    // and 0.75mm right of center. The teardrop should be approximately symmetric about the
    // track's axis (the line from ~(100.75, 99) toward (115, 99), i.e., horizontal).

    int teardropCount = 0;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->IsTeardropArea() )
            continue;

        teardropCount++;

        const SHAPE_POLY_SET* outline = zone->Outline();

        if( !outline || outline->OutlineCount() == 0 )
            continue;

        const SHAPE_LINE_CHAIN& chain = outline->Outline( 0 );

        // The track axis is approximately at Y=99mm (in board coordinates = 99 * 1e6 nm).
        // Measure the maximum extent above and below this axis across all teardrop vertices.
        int trackY = pcbIUScale.mmToIU( 99 );
        int maxAbove = 0;
        int maxBelow = 0;

        for( int i = 0; i < chain.PointCount(); i++ )
        {
            int dy = chain.CPoint( i ).y - trackY;

            if( dy < 0 )
                maxAbove = std::max( maxAbove, -dy );
            else
                maxBelow = std::max( maxBelow, dy );
        }

        // Both sides should have some extent (the teardrop flares out on both sides)
        BOOST_CHECK_MESSAGE( maxAbove > 0 && maxBelow > 0,
                             "Teardrop should extend on both sides of the track axis" );

        if( maxAbove > 0 && maxBelow > 0 )
        {
            // The two sides should be approximately equal. Allow 30% asymmetry tolerance
            // to account for polygon approximation of the circular pad and convex hull rounding.
            double ratio = static_cast<double>( std::min( maxAbove, maxBelow ) )
                         / static_cast<double>( std::max( maxAbove, maxBelow ) );

            BOOST_CHECK_MESSAGE( ratio > 0.7,
                                 wxString::Format( "Teardrop asymmetry ratio %.2f is too low (above=%d, below=%d). "
                                                   "Expected roughly symmetric about the track axis.",
                                                   ratio,
                                                   maxAbove,
                                                   maxBelow ) );
        }
    }

    BOOST_CHECK_MESSAGE( teardropCount > 0, "Expected at least one teardrop zone for off-center track" );
}


// 0.1 mm beside the track axis and inside the 0.15 mm half width, so the track crosses the item.
static const VECTOR2I crossedPosition( pcbIUScale.mmToIU( 0.1 ), pcbIUScale.mmToIU( 10 ) );


static PCB_TRACK* addCrossingTrack( BOARD& aBoard )
{
    PCB_TRACK* track = new PCB_TRACK( &aBoard );
    track->SetLayer( F_Cu );
    track->SetWidth( pcbIUScale.mmToIU( 0.3 ) );
    track->SetStart( VECTOR2I( 0, 0 ) );
    track->SetEnd( VECTOR2I( 0, pcbIUScale.mmToIU( 20 ) ) );
    aBoard.Add( track );
    track->SetNetCode( 1 );

    return track;
}


static void checkCrossingTrackTeardropsStayOnCopper( BOARD& aBoard, const PCB_TRACK* aTrack,
                                                     const BOARD_ITEM* aCrossed )
{
    aBoard.BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( &aBoard, nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT     commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( &aBoard, &toolMgr );
    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    // A straight edged teardrop has five corners. Two sit on the track, two on the crossed item
    // and one behind its centre. The pad hit test uses an inscribed polygon, so allow its error.
    int tolerance = std::max( aBoard.GetDesignSettings().m_MaxError, pcbIUScale.mmToIU( 0.001 ) );
    int teardrops = 0;

    for( ZONE* zone : aBoard.Zones() )
    {
        if( !zone->IsTeardropArea() )
            continue;

        teardrops++;

        for( const VECTOR2I& pt : zone->Outline()->COutline( 0 ).CPoints() )
        {
            BOOST_CHECK_MESSAGE( aTrack->HitTest( pt, tolerance ) || aCrossed->HitTest( pt, tolerance ),
                                 wxString::Format( "Teardrop corner (%.3f, %.3f) mm lies outside both "
                                                   "the track and the crossed item",
                                                   pcbIUScale.IUTomm( pt.x ), pcbIUScale.IUTomm( pt.y ) ) );
        }
    }

    BOOST_CHECK_EQUAL( teardrops, 2 );
}


BOOST_AUTO_TEST_CASE( CrossingTrackTeardropOnViaStaysOnTrack )
{
    BOARD board;
    board.Add( new NETINFO_ITEM( &board, wxT( "N1" ), 1 ) );

    PCB_TRACK* track = addCrossingTrack( board );

    PCB_VIA* via = new PCB_VIA( &board );
    via->SetPadstackMode( PADSTACK::MODE::NORMAL );
    via->SetPosition( crossedPosition );
    via->SetLayerPair( F_Cu, B_Cu );
    via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 1.0 ) );
    via->GetTeardropParams().m_Enabled = true;
    via->GetTeardropParams().m_CurvedEdges = false;
    board.Add( via );
    via->SetNetCode( 1 );

    checkCrossingTrackTeardropsStayOnCopper( board, track, via );
}


BOOST_AUTO_TEST_CASE( CrossingTrackTeardropOnPadStaysOnTrack )
{
    BOARD board;
    board.Add( new NETINFO_ITEM( &board, wxT( "N1" ), 1 ) );

    PCB_TRACK* track = addCrossingTrack( board );

    FOOTPRINT* footprint = new FOOTPRINT( &board );
    PAD*       pad = new PAD( footprint );
    pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
    pad->SetAttribute( PAD_ATTRIB::PTH );
    pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
    pad->SetLayerSet( LSET::AllCuMask() );
    pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1.0 ), pcbIUScale.mmToIU( 1.0 ) ) );
    pad->SetDrillSize( VECTOR2I( pcbIUScale.mmToIU( 0.3 ), pcbIUScale.mmToIU( 0.3 ) ) );
    pad->SetPosition( crossedPosition );
    pad->GetTeardropParams().m_Enabled = true;
    pad->GetTeardropParams().m_CurvedEdges = false;
    footprint->Add( pad );
    board.Add( footprint );
    pad->SetNetCode( 1 );

    checkCrossingTrackTeardropsStayOnCopper( board, track, pad );
}


/**
 * Teardrop on an elongated rectangular pad should not extend outside the pad boundary.
 *
 * The test board has a 3.5mm x 0.3mm rectangular SMD pad (rotated 270 degrees in board
 * coordinates) with a 0.1mm track entering diagonally near the narrow end. Before the fix,
 * the teardrop's back point (pointD) was projected along the track axis past the pad center,
 * overshooting the narrow pad boundary by over 0.6mm.
 */
BOOST_FIXTURE_TEST_CASE( ElongatedPadTeardropContainment, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "teardrop_elongated_pad", m_board );

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    // Find the pad to build an expanded outline for containment checking.
    // The pad is at board position (136.45, 100.819) with size (3.5, 0.3) rotated 270 deg,
    // giving board extents X: [136.3, 136.6], Y: [99.069, 102.569].
    PAD* testPad = nullptr;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        for( PAD* pad : fp->Pads() )
        {
            if( pad->GetNumber() == "7" )
            {
                testPad = pad;
                break;
            }
        }
    }

    BOOST_REQUIRE_MESSAGE( testPad != nullptr, "Could not find pad 7 in test board" );

    // Build the pad outline polygon with a small tolerance for the track half-width
    int            tolerance = std::max( m_board->GetDesignSettings().m_MaxError, pcbIUScale.mmToIU( 0.001 ) );
    SHAPE_POLY_SET padPoly;
    testPad->TransformShapeToPolygon( padPoly, B_Cu, tolerance, m_board->GetDesignSettings().m_MaxError,
                                      ERROR_OUTSIDE );

    int teardropCount = 0;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->IsTeardropArea() )
            continue;

        const SHAPE_POLY_SET* outline = zone->Outline();

        BOOST_REQUIRE_MESSAGE( outline && outline->OutlineCount() > 0, "Teardrop zone has no outline" );

        teardropCount++;

        const SHAPE_LINE_CHAIN& chain = outline->Outline( 0 );

        // Check each vertex of the teardrop. Vertices on the pad side (closer to pad center
        // than to the track anchor) must be inside the expanded pad outline.
        VECTOR2I padCenter = testPad->GetPosition();

        // The track anchor region is near (136.45, 99.16) in mm, i.e., outside the pad.
        // We only check vertices that are closer to the pad center than to the track anchor.
        VECTOR2I trackAnchor( pcbIUScale.mmToIU( 136.45 ), pcbIUScale.mmToIU( 99.16 ) );

        for( int i = 0; i < chain.PointCount(); i++ )
        {
            VECTOR2I pt = chain.CPoint( i );
            double distToPad = ( VECTOR2D( pt ) - VECTOR2D( padCenter ) ).EuclideanNorm();
            double distToTrack = ( VECTOR2D( pt ) - VECTOR2D( trackAnchor ) ).EuclideanNorm();

            // Only check vertices on the pad side of the teardrop
            if( distToPad < distToTrack )
            {
                BOOST_CHECK_MESSAGE( padPoly.Contains( pt ),
                                     wxString::Format( "Teardrop vertex (%d, %d) is outside the pad outline with "
                                                       "%d nm tolerance",
                                                       pt.x, pt.y,
                                                       tolerance ) );
            }
        }
    }

    BOOST_CHECK_MESSAGE( teardropCount > 0, "Expected at least one teardrop zone for elongated pad" );
}


/**
 * Teardrop spanning two track segments at an angle should not produce self-intersecting
 * edges. When a teardrop extends from a via along a short horizontal segment then onto
 * an angled segment, the polygon must follow the track bend with proper junction
 * transition points rather than cutting diagonally across the bend.
 *
 * Tests both curved and straight edge modes since they use different polygon assembly paths.
 */
BOOST_FIXTURE_TEST_CASE( TwoSegmentAngledTeardropNoSelfIntersection, ZONE_FILL_TEST_FIXTURE )
{
    auto runVariant =
            [&]( bool aCurvedEdges )
            {
                KI_TEST::LoadBoard( m_settingsManager, "two_segment_teardrop", m_board );

                for( PCB_TRACK* track : m_board->Tracks() )
                {
                    if( track->Type() == PCB_VIA_T )
                    {
                        static_cast<PCB_VIA*>( track )->SetTeardropCurved( aCurvedEdges );
                        break;
                    }
                }

                TOOL_MANAGER toolMgr;
                toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

                KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
                toolMgr.RegisterTool( dummyTool );

                BOARD_COMMIT commit( dummyTool );
                TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
                teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

                if( !commit.Empty() )
                    commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

                int  teardropCount = 0;
                bool foundSelfIntersection = false;

                for( ZONE* zone : m_board->Zones() )
                {
                    if( !zone->IsTeardropArea() )
                        continue;

                    teardropCount++;

                    const SHAPE_POLY_SET* outline = zone->Outline();

                    if( !outline || outline->OutlineCount() == 0 )
                        continue;

                    const SHAPE_LINE_CHAIN& chain = outline->Outline( 0 );
                    int n = chain.PointCount();

                    for( int i = 0; i < n && !foundSelfIntersection; i++ )
                    {
                        SEG segA( chain.CPoint( i ), chain.CPoint( ( i + 1 ) % n ) );

                        for( int j = i + 2; j < n; j++ )
                        {
                            if( i == 0 && j == n - 1 )
                                continue;

                            SEG segB( chain.CPoint( j ), chain.CPoint( ( j + 1 ) % n ) );
                            OPT_VECTOR2I hit = segA.Intersect( segB );

                            if( hit.has_value() )
                            {
                                BOOST_TEST_MESSAGE( wxString::Format( "Self-intersection at (%d, %d) between edges "
                                                                      "%d and %d (curved=%s)",
                                                                      hit->x, hit->y,
                                                                      i,
                                                                      j,
                                                                      aCurvedEdges ? "yes" : "no" ) );

                                for( int k = 0; k < n; k++ )
                                {
                                    BOOST_TEST_MESSAGE( wxString::Format( "  pt[%d] = (%d, %d)", k,
                                                                          chain.CPoint( k ).x, chain.CPoint( k ).y ) );
                                }

                                foundSelfIntersection = true;
                                break;
                            }
                        }
                    }
                }

                BOOST_CHECK_MESSAGE( teardropCount > 0,
                                     wxString::Format( "Expected at least one teardrop zone (curved=%s)",
                                                       aCurvedEdges ? "yes" : "no" ) );

                BOOST_CHECK_MESSAGE( !foundSelfIntersection,
                                     wxString::Format( "Teardrop polygon has self-intersecting edges (curved=%s)",
                                                       aCurvedEdges ? "yes" : "no" ) );
            };

    runVariant( true );
    runVariant( false );
}


/**
 * Regression for issue 23916: Sharp spikes/protrusions generated during teardrop edit.
 *
 * Original symptom: a track whose centerline grazed a round via tangentially, with a short
 * first segment extended onto a second segment, produced pointD (the apex behind the via)
 * along a direction that was mostly perpendicular to the radius. pointD was projected
 * outside the via circle, producing a sharp copper spike on the back side of the pad.
 *
 * Root-cause fix: segments that emerge from the via copper by less than their own width are
 * treated as effectively fully covered and no longer anchor a teardrop. The grazing sliver
 * is not a credible entry; the teardrop that would have been built on it is also the one
 * that mis-orients along the tangent and produces the spike, so rejecting it at the
 * candidate filter removes the class of spikes entirely for round pads/vias.
 *
 * Also verifies that when a teardrop is created, no polygon vertex sits beyond a reasonable
 * envelope on the back side of the via (defense-in-depth against any residual spike, e.g.
 * for non-round pads where the geometry clamp in computeTeardropPolygon is still load-bearing).
 */
BOOST_FIXTURE_TEST_CASE( OffCenterTwoSegmentTeardropNoSpike, ZONE_FILL_TEST_FIXTURE )
{
    auto runVariant = [&]( bool aCurvedEdges )
    {
        KI_TEST::LoadBoard( m_settingsManager, "teardrop_offcenter_two_segment", m_board );

        VECTOR2I viaPos;
        int      viaRadius = 0;

        for( PCB_TRACK* track : m_board->Tracks() )
        {
            if( track->Type() == PCB_VIA_T )
            {
                PCB_VIA* via = static_cast<PCB_VIA*>( track );
                via->SetPadstackMode( PADSTACK::MODE::NORMAL );
                via->SetTeardropCurved( aCurvedEdges );
                viaPos = via->GetPosition();
                viaRadius = via->GetWidth( PADSTACK::ALL_LAYERS ) / 2;
                break;
            }
        }

        BOOST_REQUIRE( viaRadius > 0 );

        TOOL_MANAGER toolMgr;
        toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

        KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
        toolMgr.RegisterTool( dummyTool );

        BOARD_COMMIT commit( dummyTool );
        TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
        teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

        if( !commit.Empty() )
            commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

        // The crafted board's first segment emerges from the via by ~10 um on a 100 um
        // track width; the emerging-length filter rejects it and no teardrop is built.
        const double maxBackSideDist = viaRadius * 1.2;
        int      teardropCount = 0;
        int      spikingPoints = 0;
        VECTOR2I worstPoint;
        double   worstDistance = 0.0;

        for( ZONE* zone : m_board->Zones() )
        {
            if( !zone->IsTeardropArea() )
                continue;

            teardropCount++;

            const SHAPE_POLY_SET* outline = zone->Outline();

            if( !outline || outline->OutlineCount() == 0 )
                continue;

            const SHAPE_LINE_CHAIN& chain = outline->Outline( 0 );

            for( int i = 0; i < chain.PointCount(); i++ )
            {
                const VECTOR2I& pt = chain.CPoint( i );
                VECTOR2I        rel = pt - viaPos;

                // Only consider points on the back side (opposite the track entry).
                if( rel.x >= 0 )
                    continue;

                double dist = rel.EuclideanNorm();

                if( dist > maxBackSideDist )
                {
                    spikingPoints++;

                    if( dist > worstDistance )
                    {
                        worstDistance = dist;
                        worstPoint = pt;
                    }
                }
            }
        }

        BOOST_CHECK_MESSAGE( teardropCount == 0,
                             wxString::Format( "Expected no teardrop on grazing-entry track (emergence below "
                                               "track width), got %d (curved=%s)",
                                               teardropCount,
                                               aCurvedEdges ? "yes" : "no" ) );

        BOOST_CHECK_MESSAGE( spikingPoints == 0,
                             wxString::Format( "Found %d teardrop polygon vertex/vertices outside the expected "
                                               "envelope (worst at (%d, %d), %f mm from via center; curved=%s)",
                                               spikingPoints,
                                               worstPoint.x, worstPoint.y,
                                               worstDistance / pcbIUScale.IU_PER_MM,
                                               aCurvedEdges ? "yes" : "no" ) );
    };

    runVariant( true );
    runVariant( false );
}


/**
 * A via with many tracks radiating out, several of which share a junction that lies
 * inside the via copper (the junction is covered, but the tracks on each side emerge
 * from the via independently). Every emerging track must produce a well-formed
 * teardrop zone, and no teardrop polygon may self-intersect.
 *
 * Historical failure mode: when two tracks share a junction inside the via, the
 * teardrop built for each of them can wrap back on itself because the first-segment
 * direction used to orient the apex does not match the track's real entry direction
 * at the pad edge.
 */
BOOST_FIXTURE_TEST_CASE( MultiTrackSharedInsideJunctionNoSelfIntersection, ZONE_FILL_TEST_FIXTURE )
{
    auto runVariant = [&]( bool aCurvedEdges )
    {
        KI_TEST::LoadBoard( m_settingsManager, "teardrop_multi_inside_via", m_board );

        for( PCB_TRACK* track : m_board->Tracks() )
        {
            if( track->Type() == PCB_VIA_T )
            {
                static_cast<PCB_VIA*>( track )->SetTeardropCurved( aCurvedEdges );
                break;
            }
        }

        TOOL_MANAGER toolMgr;
        toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

        KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
        toolMgr.RegisterTool( dummyTool );

        BOARD_COMMIT commit( dummyTool );
        TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
        teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

        if( !commit.Empty() )
            commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

        int      teardropCount = 0;
        int      selfIntersectingCount = 0;
        VECTOR2I worstPoint;

        for( ZONE* zone : m_board->Zones() )
        {
            if( !zone->IsTeardropArea() )
                continue;

            teardropCount++;

            const SHAPE_POLY_SET* outline = zone->Outline();

            if( !outline || outline->OutlineCount() == 0 )
                continue;

            const SHAPE_LINE_CHAIN& chain = outline->Outline( 0 );
            int                     n = chain.PointCount();
            bool                    intersected = false;

            for( int i = 0; i < n && !intersected; i++ )
            {
                SEG segA( chain.CPoint( i ), chain.CPoint( ( i + 1 ) % n ) );

                for( int j = i + 2; j < n; j++ )
                {
                    if( i == 0 && j == n - 1 )
                        continue;

                    SEG          segB( chain.CPoint( j ), chain.CPoint( ( j + 1 ) % n ) );
                    OPT_VECTOR2I hit = segA.Intersect( segB );

                    if( hit.has_value() )
                    {
                        BOOST_TEST_MESSAGE( wxString::Format( "Teardrop polygon self-intersection at (%d, %d) "
                                                              "between edges %d and %d (curved=%s)",
                                                              hit->x, hit->y,
                                                              i,
                                                              j,
                                                              aCurvedEdges ? "yes" : "no" ) );

                        worstPoint = hit.value();
                        intersected = true;
                        break;
                    }
                }
            }

            if( intersected )
                selfIntersectingCount++;
        }

        BOOST_CHECK_MESSAGE( teardropCount > 0,
                             wxString::Format( "Expected at least one teardrop zone (curved=%s)",
                                               aCurvedEdges ? "yes" : "no" ) );

        BOOST_CHECK_MESSAGE( selfIntersectingCount == 0,
                             wxString::Format( "%d of %d teardrop polygon(s) self-intersect (worst at (%d, %d); "
                                               "curved=%s)",
                                               selfIntersectingCount,
                                               teardropCount,
                                               worstPoint.x, worstPoint.y,
                                               aCurvedEdges ? "yes" : "no" ) );
    };

    runVariant( true );
    runVariant( false );
}


/// Regression for #24426: short radial pad-via tracks still need teardrops.
/// Covers round and rotated elongated pads with curved and straight teardrop edges.
BOOST_FIXTURE_TEST_CASE( CloseViaShortRadialTrackTeardrop, ZONE_FILL_TEST_FIXTURE )
{
    auto runVariant = [&]( const wxString& aFixture, bool aCurvedEdges )
    {
        KI_TEST::LoadBoard( m_settingsManager, aFixture, m_board );

        for( PCB_TRACK* track : m_board->Tracks() )
        {
            if( track->Type() == PCB_VIA_T )
                static_cast<PCB_VIA*>( track )->SetTeardropCurved( aCurvedEdges );
        }

        for( FOOTPRINT* footprint : m_board->Footprints() )
        {
            for( PAD* pad : footprint->Pads() )
                pad->SetTeardropCurved( aCurvedEdges );
        }

        TOOL_MANAGER toolMgr;
        toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

        KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
        toolMgr.RegisterTool( dummyTool );

        BOARD_COMMIT     commit( dummyTool );
        TEARDROP_MANAGER teardropMgr( m_board.get(), &toolMgr );
        teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

        if( !commit.Empty() )
            commit.Push( _( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

        int      teardropCount = 0;
        VECTOR2I padPos = ( *m_board->Footprints().begin() )->Pads()[0]->GetPosition();
        bool     padHasTeardrop = false;

        for( ZONE* zone : m_board->Zones() )
        {
            if( !zone->IsTeardropArea() )
                continue;

            teardropCount++;

            if( zone->Outline()->Contains( padPos ) )
                padHasTeardrop = true;
        }

        BOOST_CHECK_MESSAGE( padHasTeardrop,
                             wxString::Format( "Expected the pad-anchored teardrop on the short track joining the "
                                               "pad and the close via in %s, got %d teardrop(s) (curved=%s)",
                                               aFixture,
                                               teardropCount,
                                               aCurvedEdges ? "yes" : "no" ) );
    };

    runVariant( "teardrop_close_via", true );
    runVariant( "teardrop_close_via", false );
    runVariant( "teardrop_close_via_rotated_pad", true );
    runVariant( "teardrop_close_via_rotated_pad", false );
}


/**
 * Test for issue 23515: Zone fills have random pieces missing near keepout boundaries.
 *
 * The test board is a reporter-provided v9 board file with stored zone fill from the v9
 * algorithm.  That stored fill is the oracle.  Re-filling the same board with the current
 * algorithm should not lose noticeable area near keepout boundaries.
 */
BOOST_FIXTURE_TEST_CASE( RegressionKeepoutBoundaryMissingFill, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };

    auto getTotalFilledArea =
            [this]() -> double
            {
                double totalArea = 0;

                for( ZONE* zone : m_board->Zones() )
                {
                    if( zone->GetIsRuleArea() )
                        continue;

                    for( PCB_LAYER_ID layer : zone->GetLayerSet().Seq() )
                    {
                        if( !zone->HasFilledPolysForLayer( layer ) )
                            continue;

                        std::shared_ptr<SHAPE_POLY_SET> fill = zone->GetFilledPolysList( layer );

                        if( fill )
                            totalArea += std::abs( fill->Area() );
                    }
                }

                return totalArea;
            };

    auto refillAndMeasure =
            [this, &cfg, &getTotalFilledArea]( bool aIterative ) -> double
            {
                cfg.m_ZoneFillIterativeRefill = aIterative;

                KI_TEST::LoadBoard( m_settingsManager, "issue23515/issue23515", m_board );

                double storedArea = getTotalFilledArea();

                BOOST_REQUIRE_MESSAGE( storedArea > 0, "Stored v9 fill has zero area" );

                KI_TEST::FillZones( m_board.get() );
                return getTotalFilledArea();
            };

    KI_TEST::LoadBoard( m_settingsManager, "issue23515/issue23515", m_board );

    double storedArea = getTotalFilledArea();

    BOOST_REQUIRE_MESSAGE( storedArea > 0, "Stored v9 fill has zero area" );

    double nonIterativeArea = refillAndMeasure( false );
    double iterativeArea = refillAndMeasure( true );
    double nonIterativeAreaRatio = nonIterativeArea / storedArea;
    double iterativeAreaRatio = iterativeArea / storedArea;

    BOOST_CHECK_MESSAGE( nonIterativeAreaRatio > 0.99999,
                         wxString::Format( "Non-iterative refill lost %.4f%% versus stored v9 fill "
                                           "(stored=%.2f mm^2, non-iterative=%.2f mm^2). This suggests "
                                           "missing pieces near keepout boundaries (issue 23515).",
                                           ( 1.0 - nonIterativeAreaRatio ) * 100.0,
                                           storedArea / 1e6,
                                           nonIterativeArea / 1e6 ) );

    BOOST_CHECK_MESSAGE( iterativeAreaRatio > 0.99999,
                         wxString::Format( "Iterative refill lost %.4f%% versus stored v9 fill "
                                           "(stored=%.2f mm^2, iterative=%.2f mm^2). "
                                           "This suggests missing pieces near keepout boundaries (issue 23515).",
                                           ( 1.0 - iterativeAreaRatio ) * 100.0,
                                           storedArea / 1e6,
                                           iterativeArea / 1e6 ) );
}


/**
 * Test for issue 23516: Vias in hatched fill zones should respect the zone connection
 * setting (FULL vs THERMAL). Before this fix, thermal relief was always forced on all
 * vias in hatch-fill zones regardless of the zone's "Pad connections" setting.
 *
 * With FULL connection, the zone fill should touch the via directly.
 * With THERMAL connection, the fill is cut away around the via with a thermal gap.
 */
BOOST_FIXTURE_TEST_CASE( HatchZoneViaConnectionRespectsSetting, ZONE_FILL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();

    // Two-layer board is sufficient for this test
    m_board->SetCopperLayerCount( 2 );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 2 );

    bds.m_MinClearance = pcbIUScale.mmToIU( 0.2 );

    // Add a GND net
    NETINFO_ITEM* gndNet = new NETINFO_ITEM( m_board.get(), wxT( "GND" ) );
    m_board->Add( gndNet );
    int gndNetCode = gndNet->GetNetCode();

    // Via dimensions: 2.0mm diameter, 1.0mm drill - large enough to span multiple hatch cells
    // so the via always touches webbing lines regardless of position within the hatch grid.
    int viaDiam  = pcbIUScale.mmToIU( 2.0 );
    int viaDrill = pcbIUScale.mmToIU( 1.0 );

    // Hatch zone parameters: 0.5mm gap, 0.3mm thickness.  The via (radius=1.0mm) is wider
    // than the gap, so it will always intersect webbing in FULL mode.  The thermal gap
    // (0.5mm) makes the knockout circle radius = 1.0+0.5 = 1.5mm.
    int hatchGap       = pcbIUScale.mmToIU( 0.5 );
    int hatchThickness = pcbIUScale.mmToIU( 0.3 );

    // Via center at 10mm,10mm (middle of the zone)
    VECTOR2I viaPos( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) );

    auto makeVia =
            [&]() -> PCB_VIA*
            {
                PCB_VIA* via = new PCB_VIA( m_board.get() );
                via->SetPadstackMode( PADSTACK::MODE::NORMAL );
                via->SetPosition( viaPos );
                via->SetLayerPair( F_Cu, B_Cu );
                via->SetDrill( viaDrill );
                via->SetWidth( PADSTACK::ALL_LAYERS, viaDiam );
                via->SetNetCode( gndNetCode );
                m_board->Add( via );
                return via;
            };

    auto makeHatchZone =
            [&]( ZONE_CONNECTION aConnection ) -> ZONE*
            {
                ZONE* zone = new ZONE( m_board.get() );
                zone->SetLayer( F_Cu );
                zone->SetNetCode( gndNetCode );
                zone->SetFillMode( ZONE_FILL_MODE::HATCH_PATTERN );
                zone->SetHatchGap( hatchGap );
                zone->SetHatchThickness( hatchThickness );
                zone->SetPadConnection( aConnection );
                zone->SetMinThickness( pcbIUScale.mmToIU( 0.2 ) );
                zone->SetThermalReliefGap( pcbIUScale.mmToIU( 0.5 ) );
                zone->SetThermalReliefSpokeWidth( pcbIUScale.mmToIU( 0.5 ) );

                SHAPE_POLY_SET outline;
                outline.NewOutline();
                outline.Append( VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
                outline.Append( VECTOR2I( pcbIUScale.mmToIU( 19 ), pcbIUScale.mmToIU( 1 ) ) );
                outline.Append( VECTOR2I( pcbIUScale.mmToIU( 19 ), pcbIUScale.mmToIU( 19 ) ) );
                outline.Append( VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 19 ) ) );
                zone->AddPolygon( outline.COutline( 0 ) );

                m_board->Add( zone );
                return zone;
            };

    auto initDRC =
            [&]()
            {
                m_board->BuildConnectivity();
                auto drcEngine = std::make_shared<DRC_ENGINE>( m_board.get(), &bds );
                drcEngine->InitEngine( wxFileName() );
                bds.m_DRCEngine = drcEngine;
            };

    // The thermal relief adds a circular ring around the via that covers hatch holes which
    // would otherwise be open.  With viaRadius=1.0mm, thermalGap=0.5mm, spokeWidth=0.5mm:
    //   ring outer radius = 1.75mm, inner radius = 1.25mm
    //   ring area added inside hatch holes > knockout area removed from webbing
    //   net result: THERMAL fill area > FULL fill area by ~0.4 sq mm
    // FULL connection skips both the knockout and the ring addition, so the THERMAL fill
    // should be measurably larger than the FULL fill.

    double fullFillArea    = 0.0;
    double thermalFillArea = 0.0;

    // Test 1: FULL connection
    {
        PCB_VIA* via  = makeVia();
        ZONE*    zone = makeHatchZone( ZONE_CONNECTION::FULL );

        initDRC();
        KI_TEST::FillZones( m_board.get() );

        BOOST_REQUIRE_MESSAGE( zone->HasFilledPolysForLayer( F_Cu ),
                               "Zone should have fill on F.Cu with FULL connection" );

        const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( F_Cu );

        for( int i = 0; i < fill->OutlineCount(); i++ )
            fullFillArea += std::abs( fill->Outline( i ).Area() );

        m_board->Remove( via );
        m_board->Remove( zone );
        delete via;
        delete zone;
    }

    // Test 2: THERMAL connection
    {
        PCB_VIA* via  = makeVia();
        ZONE*    zone = makeHatchZone( ZONE_CONNECTION::THERMAL );

        initDRC();
        KI_TEST::FillZones( m_board.get() );

        BOOST_REQUIRE_MESSAGE( zone->HasFilledPolysForLayer( F_Cu ),
                               "Zone should have fill on F.Cu with THERMAL connection" );

        const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( F_Cu );

        for( int i = 0; i < fill->OutlineCount(); i++ )
            thermalFillArea += std::abs( fill->Outline( i ).Area() );

        m_board->Remove( via );
        m_board->Remove( zone );
        delete via;
        delete zone;
    }

    // The THERMAL fill should have more area than the FULL fill because a thermal ring was
    // added around the via, filling hatch holes that would otherwise be open.
    // Use a 0.2 sq mm threshold to avoid sensitivity to small edge effects.
    double iuPerMM       = pcbIUScale.IU_PER_MM;
    double areaThreshold = 0.2 * iuPerMM * iuPerMM;  // 0.2 sq mm in IU^2

    double areaIU2toMM2 = 1.0 / ( iuPerMM * iuPerMM );

    BOOST_CHECK_MESSAGE( thermalFillArea > fullFillArea + areaThreshold,
                         wxString::Format( "THERMAL connection fill area (%.2f sq mm) should be larger than "
                                           "FULL fill area (%.2f sq mm) by at least 0.2 sq mm. If they are "
                                           "equal or FULL is larger, thermal ring was not added for THERMAL "
                                           "connection, or thermal ring was incorrectly added for FULL connection "
                                           "(issue 23516 regression).",
                                           thermalFillArea * areaIU2toMM2,
                                           fullFillArea * areaIU2toMM2 ) );
}


/**
 * Regression test for issue 24559: a same-net via in a SOLID (FULL) hatch-fill zone must stay
 * attached to the webbing.  The via is swept across a full hatch grid period so several
 * positions land inside a hole.  Before the fix those in-hole vias were left isolated because
 * no hatch hole was dropped around them.
 */
BOOST_FIXTURE_TEST_CASE( HatchZoneFullViaStaysConnected, ZONE_FILL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 2 );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 2 );
    bds.m_MinClearance = pcbIUScale.mmToIU( 0.2 );

    NETINFO_ITEM* gndNet = new NETINFO_ITEM( m_board.get(), wxT( "GND" ) );
    m_board->Add( gndNet );
    int gndNetCode = gndNet->GetNetCode();

    // Via diameter (0.4mm) is much smaller than the hatch gap (2.0mm), so a via centred in a
    // hole sits entirely inside that hole with no copper around it unless the hole is dropped.
    int viaDiam = pcbIUScale.mmToIU( 0.4 );
    int viaDrill = pcbIUScale.mmToIU( 0.2 );

    int hatchGap = pcbIUScale.mmToIU( 2.0 );
    int hatchThickness = pcbIUScale.mmToIU( 0.3 );

    auto makeHatchZone = [&]() -> ZONE*
    {
        ZONE* zone = new ZONE( m_board.get() );
        zone->SetLayer( F_Cu );
        zone->SetNetCode( gndNetCode );
        zone->SetFillMode( ZONE_FILL_MODE::HATCH_PATTERN );
        zone->SetHatchGap( hatchGap );
        zone->SetHatchThickness( hatchThickness );
        zone->SetPadConnection( ZONE_CONNECTION::FULL );
        zone->SetMinThickness( pcbIUScale.mmToIU( 0.2 ) );

        SHAPE_POLY_SET outline;
        outline.NewOutline();
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 0 ), pcbIUScale.mmToIU( 0 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 20 ), pcbIUScale.mmToIU( 0 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 20 ), pcbIUScale.mmToIU( 20 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 0 ), pcbIUScale.mmToIU( 20 ) ) );
        zone->AddPolygon( outline.COutline( 0 ) );

        m_board->Add( zone );
        return zone;
    };

    // Sweep over one full grid period (gridsize = hatchThickness + hatchGap = 2.3mm) so the
    // via is guaranteed to land inside a hole at several positions regardless of grid phase.
    const int    steps = 8;
    const double startMM = 9.0;
    const double stepMM = 2.3 / steps;

    int isolatedCount = 0;
    int testedCount = 0;

    for( int ix = 0; ix < steps; ix++ )
    {
        for( int iy = 0; iy < steps; iy++ )
        {
            VECTOR2I viaPos( pcbIUScale.mmToIU( startMM + ix * stepMM ), pcbIUScale.mmToIU( startMM + iy * stepMM ) );

            PCB_VIA* via = new PCB_VIA( m_board.get() );
            via->SetPadstackMode( PADSTACK::MODE::NORMAL );
            via->SetPosition( viaPos );
            via->SetLayerPair( F_Cu, B_Cu );
            via->SetDrill( viaDrill );
            via->SetWidth( PADSTACK::ALL_LAYERS, viaDiam );
            via->SetNetCode( gndNetCode );
            m_board->Add( via );

            ZONE* zone = makeHatchZone();

            m_board->BuildConnectivity();
            auto drcEngine = std::make_shared<DRC_ENGINE>( m_board.get(), &bds );
            drcEngine->InitEngine( wxFileName() );
            bds.m_DRCEngine = drcEngine;

            KI_TEST::FillZones( m_board.get() );

            BOOST_REQUIRE( zone->HasFilledPolysForLayer( F_Cu ) );

            const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( F_Cu );
            std::shared_ptr<SHAPE>                 viaShape = via->GetEffectiveShape( F_Cu );

            // The zone fill must touch the via.  If it does not, the via is isolated copper
            // inside a hatch hole (the issue 24559 regression).
            if( !fill->Collide( viaShape.get(), 0 ) )
                isolatedCount++;

            testedCount++;

            m_board->Remove( via );
            m_board->Remove( zone );
            delete via;
            delete zone;
        }
    }

    BOOST_CHECK_MESSAGE( isolatedCount == 0, wxString::Format( "%d of %d FULL-connection via positions were left "
                                                               "isolated from the hatch fill (issue 24559).",
                                                               isolatedCount, testedCount ) );
}


/**
 * Regression test for cascading island removal during iterative zone refill.
 *
 * Board layout (all zones on F.Cu):
 *   hi1           - fully filled plane (lowest priority, base zone)
 *   lo1,lo3,lo5   - small standalone zones, no merging with other zones
 *   hi2,hi4,hi6   - small standalone zones, no merging with other zones
 *   lo2,lo4,lo6   - each merged (same net, copper connects) with one part of
 *                   the corresponding hi zone: lo2↔hi3, lo4↔hi5, lo6↔hi7
 *   hi3,hi5,hi7   - each split into two copper islands: one standalone,
 *                   one merged with the corresponding lo zone above
 *
 * Expected island counts after correct iterative refill:
 *   2 islands: hi3, hi5, hi7
 *   1 island:  lo1, lo2, lo3, lo4, lo5, lo6, hi2, hi4, hi6
 *   hi1: at least one island (full plane, exact count not asserted)
 */
BOOST_FIXTURE_TEST_CASE( RegressionCascadingIslandRefill, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;
    cfg.m_ZoneFillIterativeRefill = true;

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };

    KI_TEST::LoadBoard( m_settingsManager, "zone_refill_cascading_islands", m_board );
    KI_TEST::FillZones( m_board.get() );

    const std::vector<std::string> checkedNames = { "hi1", "hi2", "hi3", "hi4", "hi5", "hi6", "hi7",
                                                    "lo1", "lo2", "lo3", "lo4", "lo5", "lo6" };
    std::map<std::string, ZONE*>   zoneByName;

    for( ZONE* zone : m_board->Zones() )
        zoneByName[zone->GetZoneName().ToStdString()] = zone;

    for( const std::string& name : checkedNames )
    {
        BOOST_REQUIRE_MESSAGE( zoneByName.count( name ), "Zone '" + name + "' not found in test board" );
        BOOST_REQUIRE_MESSAGE( zoneByName[name]->HasFilledPolysForLayer( F_Cu ),
                               "Zone '" + name + "' has no fill on F.Cu" );
    }

    // hi3, hi5, hi7 each split into two copper islands (one standalone, one merged with lo2/lo4/lo6).
    for( const std::string& name : { "hi3", "hi5", "hi7" } )
    {
        int islands = zoneByName[name]->GetFilledPolysList( F_Cu )->OutlineCount();

        BOOST_CHECK_MESSAGE( islands == 2, wxString::Format( "Zone '%s' should have 2 filled islands but has %d. "
                                                             "Cascading island removal did not converge correctly.",
                                                             name, islands ) );
    }

    // All lo zones and hi2/hi4/hi6 are single zones.
    for( const std::string& name : { "lo1", "lo2", "lo3", "lo4", "lo5", "lo6", "hi2", "hi4", "hi6" } )
    {
        int islands = zoneByName[name]->GetFilledPolysList( F_Cu )->OutlineCount();

        BOOST_CHECK_MESSAGE( islands == 1, wxString::Format( "Zone '%s' should have 1 filled island but has %d. "
                                                             "Iterative refill may have incorrectly blocked or "
                                                             "expanded this zone.",
                                                             name, islands ) );
    }
}


/**
 * A track bisecting a thieving hatch zone must not destroy the fill on the far
 * side of the track.  Clearance carves a notch, and the prior subtractive
 * implementation let void rectangles consume the resulting narrow strip
 * entirely; assert geometry survives on both sides.
 */
BOOST_FIXTURE_TEST_CASE( CopperThievingZone_HatchSurvivesTrackBisection, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "zone_thieving_track_bisection", m_board );
    KI_TEST::FillZones( m_board.get() );

    ZONE* thievingZone = nullptr;

    for( ZONE* z : m_board->Zones() )
    {
        if( z->GetFillMode() == ZONE_FILL_MODE::COPPER_THIEVING )
        {
            thievingZone = z;
            break;
        }
    }

    BOOST_REQUIRE( thievingZone );

    const std::shared_ptr<SHAPE_POLY_SET>& fill = thievingZone->GetFilledPolysList( F_Cu );
    BOOST_REQUIRE( fill );

    // The track splits the fill area in two; before the fix the connectivity
    // pass classified the narrow side as an isolated island and deleted it.
    // Expect at least two outlines covering both halves of the original zone.
    BOOST_CHECK_GE( fill->OutlineCount(), 2 );

    // The fill must span the full zone width (left edge through right edge).
    BOX2I fillBox = fill->BBox();
    BOX2I zoneBox = thievingZone->Outline()->BBox();

    BOOST_CHECK_LT( fillBox.GetLeft(),   zoneBox.GetLeft()  + pcbIUScale.mmToIU( 2.0 ) );
    BOOST_CHECK_GT( fillBox.GetRight(),  zoneBox.GetRight() - pcbIUScale.mmToIU( 2.0 ) );

    // The mesh must have real structure on both sides.
    BOOST_CHECK_GT( fill->TotalVertices(), 200 );
}


/**
 * Equal-priority zones on the same net must keep their shared copper during iterative refill.
 */
BOOST_FIXTURE_TEST_CASE( EqualPrioritySameNetRefillKeepsOverlap, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };

    for( bool iterative : { false, true } )
    {
        cfg.m_ZoneFillIterativeRefill = iterative;
        KI_TEST::LoadBoard( m_settingsManager, "zone_refill_equal_priority", m_board );

        std::map<wxString, ZONE*> zones;

        for( ZONE* zone : m_board->Zones() )
            zones[zone->GetZoneName()] = zone;

        BOOST_REQUIRE_EQUAL( zones.size(), 3 );
        BOOST_REQUIRE( zones.contains( wxS( "Equal A" ) ) );
        BOOST_REQUIRE( zones.contains( wxS( "Equal B" ) ) );
        BOOST_REQUIRE( zones.contains( wxS( "Refill trigger" ) ) );

        ZONE* a = zones.at( wxS( "Equal A" ) );
        ZONE* b = zones.at( wxS( "Equal B" ) );
        ZONE* trigger = zones.at( wxS( "Refill trigger" ) );

        BOOST_REQUIRE( a->SameNet( b ) );
        BOOST_REQUIRE( a->SameNet( trigger ) );
        BOOST_REQUIRE_EQUAL( a->GetAssignedPriority(), b->GetAssignedPriority() );
        BOOST_REQUIRE_GT( trigger->GetAssignedPriority(), a->GetAssignedPriority() );

        KI_TEST::FillZones( m_board.get() );

        const VECTOR2I sharedPoint( pcbIUScale.mmToIU( 68 ), pcbIUScale.mmToIU( 55 ) );

        for( ZONE* zone : { a, b } )
        {
            BOOST_REQUIRE( zone->HasFilledPolysForLayer( F_Cu ) );
            BOOST_CHECK_MESSAGE( zone->GetFilledPolysList( F_Cu )->Contains( sharedPoint ),
                                 wxString::Format( "%s lost shared copper with iterative refill %s",
                                                   zone->GetZoneName(), iterative ? wxS( "on" ) : wxS( "off" ) ) );
        }
    }
}


/**
 * Test that iterative zone refill terminates and warns when it cannot converge.
 *
 * The board has overlapping zones arranged so that island removal in one zone
 * triggers island removal in another in an oscillating pattern that cannot
 * reach a stable state - ever.
 *
 * The test verifies:
 *   1. Fill() completes without hanging (the iteration cap is enforced).
 *   2. A wxLogWarning is emitted, confirming the cap was hit rather than
 *      a silent wrong result being returned.
 */
BOOST_FIXTURE_TEST_CASE( IterativeRefillConvergenceLimit, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;
    cfg.m_ZoneFillIterativeRefill = true;

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };


    KI_TEST::SCOPED_COUNTING_WXLOG countingLog( nullptr, wxLOG_Warning );

    KI_TEST::LoadBoard( m_settingsManager, "zone_refill_convergence_limit", m_board );
    KI_TEST::FillZones( m_board.get() );

    BOOST_CHECK_MESSAGE( countingLog.GetCount() > 0, "Expected a wxLogWarning when iterative refill hits the iteration "
                                                     "limit, but none was emitted.  The convergence-limit board may no "
                                                     "longer trigger the cap, or the warning path has changed." );
}


/**
 * A copper-thieving zone placed on a non-copper layer (silkscreen, fab, etc.)
 * must still produce stamps rather than degenerating to a solid fill.
 * Regression for "fills with a solid" on non-copper layers.
 */
BOOST_FIXTURE_TEST_CASE( CopperThievingZone_NonCopperLayerStampsNotSolid, ZONE_FILL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();

    ZONE* zone = new ZONE( m_board.get() );
    zone->SetLayer( F_SilkS );
    zone->AppendCorner( VECTOR2I( 0, 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), -1 );
    zone->AppendCorner( VECTOR2I( 0, pcbIUScale.mmToIU( 10 ) ), -1 );
    zone->SetFillMode( ZONE_FILL_MODE::COPPER_THIEVING );

    THIEVING_SETTINGS thieving;
    thieving.pattern      = THIEVING_PATTERN::DOTS;
    thieving.element_size = pcbIUScale.mmToIU( 0.5 );
    thieving.gap          = pcbIUScale.mmToIU( 1.5 );
    zone->SetThievingSettings( thieving );
    zone->SetIslandRemovalMode( ISLAND_REMOVAL_MODE::NEVER );
    m_board->Add( zone );

    KI_TEST::FillZones( m_board.get() );

    const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( F_SilkS );
    BOOST_REQUIRE( fill );

    // A solid fill would have one outline (the zone polygon); a dots grid
    // produces dozens.  Lower bound is conservative to avoid edge-clipping flakiness.
    BOOST_CHECK_GT( fill->OutlineCount(), 5 );
}


/**
 * A copper-thieving zone on an empty board should produce a grid of dot
 * outlines whose count matches the geometric expectation.  No real board is
 * needed: a single square zone outline exercises the grid generator without
 * pad/track clearances confusing the count.  Only full dots survive: any
 * grid position whose disc would touch the zone outline is dropped.
 */
BOOST_FIXTURE_TEST_CASE( CopperThievingZone_DotsGrid, ZONE_FILL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 2 );

    // 10 mm x 10 mm zone outline
    ZONE* zone = new ZONE( m_board.get() );
    zone->SetLayer( F_Cu );
    zone->AppendCorner( VECTOR2I( 0, 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), -1 );
    zone->AppendCorner( VECTOR2I( 0, pcbIUScale.mmToIU( 10 ) ), -1 );

    zone->SetFillMode( ZONE_FILL_MODE::COPPER_THIEVING );

    THIEVING_SETTINGS thieving;
    thieving.pattern      = THIEVING_PATTERN::DOTS;
    thieving.element_size = pcbIUScale.mmToIU( 0.5 );
    thieving.gap        = pcbIUScale.mmToIU( 2.0 );
    thieving.line_width   = pcbIUScale.mmToIU( 0.3 );
    thieving.stagger      = false;
    thieving.orientation     = ANGLE_0;
    zone->SetThievingSettings( thieving );

    zone->SetIslandRemovalMode( ISLAND_REMOVAL_MODE::NEVER );

    m_board->Add( zone );

    KI_TEST::FillZones( m_board.get() );

    const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( F_Cu );
    BOOST_REQUIRE( fill );
    BOOST_REQUIRE_GT( fill->OutlineCount(), 0 );

    // 2.5 mm pitch, 0.5 mm dot.  The four positions whose disc touches the
    // zone edge (x or y at 0 or 10 mm) are dropped, leaving a 3 x 3 grid.
    BOOST_CHECK_GE( fill->OutlineCount(), 6 );
    BOOST_CHECK_LE( fill->OutlineCount(), 12 );

    // 10% slack covers the polygonal circle approximation plus post-fill corner rounding.
    const double fullDotArea = M_PI * std::pow( pcbIUScale.mmToIU( 0.25 ), 2 );
    CheckAllOutlineAreasAtLeast( fill, 0.9 * fullDotArea, wxT( "Dot" ) );
}


/**
 * Stagger should shift odd rows by pitch/2 without breaking the fill.  Easiest
 * positive signal is that staggered and unstaggered fills produce different
 * dot layouts (different total counts in a finite outline).  Within-a-factor
 * sanity bound catches the offset-walking-off-the-board failure modes.
 */
BOOST_FIXTURE_TEST_CASE( CopperThievingZone_StaggerProducesDifferentLayout, ZONE_FILL_TEST_FIXTURE )
{
    auto countDots = []( bool stagger ) -> int
    {
        auto board = std::make_unique<BOARD>();
        board->SetCopperLayerCount( 2 );

        ZONE* zone = new ZONE( board.get() );
        zone->SetLayer( F_Cu );
        zone->AppendCorner( VECTOR2I( 0, 0 ), -1 );
        zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 20 ), 0 ), -1 );
        zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 20 ), pcbIUScale.mmToIU( 20 ) ), -1 );
        zone->AppendCorner( VECTOR2I( 0, pcbIUScale.mmToIU( 20 ) ), -1 );
        zone->SetFillMode( ZONE_FILL_MODE::COPPER_THIEVING );

        THIEVING_SETTINGS thieving;
        thieving.pattern      = THIEVING_PATTERN::DOTS;
        thieving.element_size = pcbIUScale.mmToIU( 0.5 );
        thieving.gap        = pcbIUScale.mmToIU( 2.0 );
        thieving.stagger      = stagger;
        zone->SetThievingSettings( thieving );
        zone->SetIslandRemovalMode( ISLAND_REMOVAL_MODE::NEVER );
        board->Add( zone );

        KI_TEST::FillZones( board.get() );
        return zone->GetFilledPolysList( F_Cu )->OutlineCount();
    };

    int plain     = countDots( false );
    int staggered = countDots( true );

    BOOST_TEST_MESSAGE( "plain dots: " << plain << "  staggered dots: " << staggered );

    // Within a factor of two — catches the offset walking dots off the board
    // (returning ~0) without being brittle about edge-clipping rounding.
    BOOST_CHECK_NE( plain, staggered );
    BOOST_CHECK_GE( staggered, plain / 2 );
    BOOST_CHECK_LE( staggered, plain * 2 );
}


/**
 * A SQUARES pattern fills the zone with rectangular stamps on the same grid as
 * dots.  Verifies the dispatch reaches the squares branch and produces a
 * comparable stamp count.
 */
BOOST_FIXTURE_TEST_CASE( CopperThievingZone_SquaresGrid, ZONE_FILL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 2 );

    ZONE* zone = new ZONE( m_board.get() );
    zone->SetLayer( F_Cu );
    zone->AppendCorner( VECTOR2I( 0, 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), -1 );
    zone->AppendCorner( VECTOR2I( 0, pcbIUScale.mmToIU( 10 ) ), -1 );
    zone->SetFillMode( ZONE_FILL_MODE::COPPER_THIEVING );

    THIEVING_SETTINGS thieving;
    thieving.pattern      = THIEVING_PATTERN::SQUARES;
    thieving.element_size = pcbIUScale.mmToIU( 0.6 );
    thieving.gap        = pcbIUScale.mmToIU( 2.0 );
    zone->SetThievingSettings( thieving );
    zone->SetIslandRemovalMode( ISLAND_REMOVAL_MODE::NEVER );
    m_board->Add( zone );

    KI_TEST::FillZones( m_board.get() );

    const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( F_Cu );
    BOOST_REQUIRE( fill );
    BOOST_REQUIRE_GT( fill->OutlineCount(), 0 );

    // 2.6 mm pitch, 0.6 mm square.  Same edge-drop behavior as the dots test:
    // strict-containment leaves a 3 x 3 grid of full squares.
    BOOST_CHECK_GE( fill->OutlineCount(), 6 );
    BOOST_CHECK_LE( fill->OutlineCount(), 12 );

    const double fullSquareArea = std::pow( pcbIUScale.mmToIU( 0.6 ), 2 );
    CheckAllOutlineAreasAtLeast( fill, 0.9 * fullSquareArea, wxT( "Square" ) );
}


/**
 * Performance gate for high-density thieving fills.  100 x 100 mm zone with
 * 0.3 mm dots and 1 mm gap gives a 1.3 mm stride and roughly 5 900 stamps.
 * The filler stamps shapes into a single SHAPE_POLY_SET and performs one
 * BooleanIntersection at the end; a regression that switches to per-stamp
 * boolean ops would blow up to minutes.  Bound generously so the gate is not
 * flaky on slow CI but still catches an order-of-magnitude regression.
 */
BOOST_FIXTURE_TEST_CASE( CopperThievingZone_HighDensityPerformance, ZONE_FILL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 2 );

    ZONE* zone = new ZONE( m_board.get() );
    zone->SetLayer( F_Cu );
    zone->AppendCorner( VECTOR2I( 0, 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 100 ), 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 100 ), pcbIUScale.mmToIU( 100 ) ), -1 );
    zone->AppendCorner( VECTOR2I( 0, pcbIUScale.mmToIU( 100 ) ), -1 );
    zone->SetFillMode( ZONE_FILL_MODE::COPPER_THIEVING );

    THIEVING_SETTINGS thieving;
    thieving.pattern      = THIEVING_PATTERN::DOTS;
    thieving.element_size = pcbIUScale.mmToIU( 0.3 );
    thieving.gap          = pcbIUScale.mmToIU( 1.0 );
    zone->SetThievingSettings( thieving );
    zone->SetIslandRemovalMode( ISLAND_REMOVAL_MODE::NEVER );
    m_board->Add( zone );

    auto start = std::chrono::steady_clock::now();
    KI_TEST::FillZones( m_board.get() );
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start )
                           .count();

    BOOST_TEST_MESSAGE( "5.9k-dot fill elapsed: " << elapsed << " ms" );

    BOOST_REQUIRE( zone->GetFilledPolysList( F_Cu ) );
    BOOST_CHECK_GT( zone->GetFilledPolysList( F_Cu )->OutlineCount(), 4000 );

    // Sanitizer instrumentation changes execution cost, not the fill contract
#if !defined( KICAD_SANITIZE_THREADS ) && !defined( KICAD_SANITIZE_ADDRESS )
    // 30 s upper bound on QABUILD with assertions on; current implementation
    // measures in low seconds.
    BOOST_CHECK_LT( elapsed, 30000 );
#endif
}


/**
 * A HATCH pattern carves a regular grid of voids out of the zone outline,
 * leaving a perimeter border around an interior mesh.  The result is one
 * connected polygon with holes — not the dot-grid of disconnected stamps that
 * dots/squares produce.
 */
BOOST_FIXTURE_TEST_CASE( CopperThievingZone_HatchPattern, ZONE_FILL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 2 );

    ZONE* zone = new ZONE( m_board.get() );
    zone->SetLayer( F_Cu );
    zone->AppendCorner( VECTOR2I( 0, 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), -1 );
    zone->AppendCorner( VECTOR2I( 0, pcbIUScale.mmToIU( 10 ) ), -1 );
    zone->SetFillMode( ZONE_FILL_MODE::COPPER_THIEVING );

    THIEVING_SETTINGS thieving;
    thieving.pattern    = THIEVING_PATTERN::HATCH;
    thieving.gap        = pcbIUScale.mmToIU( 2.0 );
    thieving.line_width = pcbIUScale.mmToIU( 0.3 );
    zone->SetThievingSettings( thieving );
    zone->SetIslandRemovalMode( ISLAND_REMOVAL_MODE::NEVER );
    m_board->Add( zone );

    KI_TEST::FillZones( m_board.get() );

    const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( F_Cu );
    BOOST_REQUIRE( fill );
    BOOST_REQUIRE_GT( fill->TotalVertices(), 0 );

    // Subtractive hatch produces a single connected outline after fracturing
    // (perimeter border + interior mesh linked through bridges).  A dot grid
    // in the same outline would have dozens of disconnected pieces.
    BOOST_CHECK_EQUAL( fill->OutlineCount(), 1 );

    // The fill bounding box must reach the zone corners — the perimeter
    // border is what differentiates hatch from a dot grid.  Solid would also
    // reach the corners; the high vertex count below catches that case.
    BOX2I fillBox = fill->BBox();
    BOOST_CHECK_LT( fillBox.GetLeft(),   pcbIUScale.mmToIU( 0.5 ) );
    BOOST_CHECK_GT( fillBox.GetRight(),  pcbIUScale.mmToIU( 9.5 ) );
    BOOST_CHECK_LT( fillBox.GetTop(),    pcbIUScale.mmToIU( 0.5 ) );
    BOOST_CHECK_GT( fillBox.GetBottom(), pcbIUScale.mmToIU( 9.5 ) );

    // A solid 10x10 mm rectangle would have ~4 vertices.  A hatched mesh has
    // many vertices because each void cut adds outline segments.
    BOOST_CHECK_GT( fill->TotalVertices(), 30 );
}


/**
 * Regression test for issue 24089: refilling a non-copper (e.g. silkscreen) zone whose
 * outline is split into multiple islands by keepout rule areas dropped the first stored
 * island.  The cause was FillIsolatedIslandsMap unconditionally pushing outline 0 into
 * the isolated list when a zone had no connectivity entries; non-copper zones never
 * appear in connectivity, so this fired on every refill of a multi-island silk fill.
 */
BOOST_FIXTURE_TEST_CASE( RegressionNonCopperZoneKeepoutIslands, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24089/issue24089", m_board );

    auto countIslands =
            [this]() -> int
            {
                int total = 0;

                for( ZONE* zone : m_board->Zones() )
                {
                    if( zone->GetIsRuleArea() )
                        continue;

                    for( PCB_LAYER_ID layer : zone->GetLayerSet().Seq() )
                    {
                        if( !zone->HasFilledPolysForLayer( layer ) )
                            continue;

                        std::shared_ptr<SHAPE_POLY_SET> fill = zone->GetFilledPolysList( layer );

                        if( fill )
                            total += fill->OutlineCount();
                    }
                }

                return total;
            };

    int storedIslands = countIslands();

    BOOST_REQUIRE_MESSAGE( storedIslands >= 3,
                           wxString::Format( "Stored v9 fill should have at least 3 silk islands; "
                                             "found %d",
                                             storedIslands ) );

    KI_TEST::FillZones( m_board.get() );

    int refilledIslands = countIslands();

    BOOST_CHECK_MESSAGE( refilledIslands == storedIslands,
                         wxString::Format( "Refill lost silk islands: stored=%d, refilled=%d. "
                                           "Outline 0 of every non-copper multi-island zone "
                                           "was being incorrectly removed (issue 24089).",
                                           storedIslands, refilledIslands ) );
}


/**
 * A PTH pad on net A, sitting inside both a lower-priority same-net zone and a higher-priority
 * different-net zone, must still flash on inner layers where the higher-priority zone has no
 * copper but the same-net zone does.  https://gitlab.com/kicad/code/kicad/-/issues/24175
 */
BOOST_FIXTURE_TEST_CASE( OverlappingPriorityPadFlashing, ZONE_FILL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 4 );
    bds.m_MinClearance = pcbIUScale.mmToIU( 0.2 );

    NETINFO_ITEM* gndNet = new NETINFO_ITEM( m_board.get(), wxT( "GND" ) );
    m_board->Add( gndNet );
    int gndNetCode = gndNet->GetNetCode();

    NETINFO_ITEM* vccNet = new NETINFO_ITEM( m_board.get(), wxT( "VCC" ) );
    m_board->Add( vccNet );
    int vccNetCode = vccNet->GetNetCode();

    ZONE* gndZone = new ZONE( m_board.get() );
    gndZone->SetLayer( In1_Cu );
    gndZone->SetNetCode( gndNetCode );
    gndZone->SetAssignedPriority( 0 );
    gndZone->SetMinThickness( pcbIUScale.mmToIU( 0.2 ) );
    gndZone->SetThermalReliefGap( pcbIUScale.mmToIU( 0.5 ) );
    gndZone->SetThermalReliefSpokeWidth( pcbIUScale.mmToIU( 0.5 ) );
    gndZone->SetPadConnection( ZONE_CONNECTION::THERMAL );
    {
        SHAPE_POLY_SET outline;
        outline.NewOutline();
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 0 ),  pcbIUScale.mmToIU( 0 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 30 ), pcbIUScale.mmToIU( 0 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 30 ), pcbIUScale.mmToIU( 20 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 0 ),  pcbIUScale.mmToIU( 20 ) ) );
        gndZone->AddPolygon( outline.COutline( 0 ) );
    }
    m_board->Add( gndZone );

    ZONE* vccZone = new ZONE( m_board.get() );
    vccZone->SetLayer( In1_Cu );
    vccZone->SetNetCode( vccNetCode );
    vccZone->SetAssignedPriority( 5 );
    vccZone->SetMinThickness( pcbIUScale.mmToIU( 4.0 ) );
    vccZone->SetThermalReliefGap( pcbIUScale.mmToIU( 0.5 ) );
    vccZone->SetThermalReliefSpokeWidth( pcbIUScale.mmToIU( 0.5 ) );
    vccZone->SetPadConnection( ZONE_CONNECTION::FULL );
    {
        // A "barbell": a bulky right lobe joined to a thin left neck by a 0.5mm-tall corridor.
        // VCC's 4mm min-thickness prunes the neck and corridor in the deflate/inflate pass, so
        // VCC fills only the right lobe while its outline still encloses the pad at (15, 10).
        SHAPE_POLY_SET outline;
        outline.NewOutline();
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 13.5 ), pcbIUScale.mmToIU( 9.75 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 18 ),   pcbIUScale.mmToIU( 9.75 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 18 ),   pcbIUScale.mmToIU( 0 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 30 ),   pcbIUScale.mmToIU( 0 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 30 ),   pcbIUScale.mmToIU( 20 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 18 ),   pcbIUScale.mmToIU( 20 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 18 ),   pcbIUScale.mmToIU( 10.25 ) ) );
        outline.Append( VECTOR2I( pcbIUScale.mmToIU( 13.5 ), pcbIUScale.mmToIU( 10.25 ) ) );
        vccZone->AddPolygon( outline.COutline( 0 ) );
    }
    m_board->Add( vccZone );

    // REMOVE_EXCEPT_START_AND_END makes inner-layer flashing conditional on a same-net
    // connection, which is what issue 24175 gets wrong.
    auto footprint = std::make_unique<FOOTPRINT>( m_board.get() );

    PAD* pad = new PAD( footprint.get() );
    pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
    pad->SetAttribute( PAD_ATTRIB::PTH );
    pad->SetLayerSet( LSET::AllCuMask() );
    pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1.5 ), pcbIUScale.mmToIU( 1.5 ) ) );
    pad->SetDrillSize( VECTOR2I( pcbIUScale.mmToIU( 0.8 ), pcbIUScale.mmToIU( 0.8 ) ) );
    pad->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 15 ), pcbIUScale.mmToIU( 10 ) ) );
    pad->SetUnconnectedLayerMode( UNCONNECTED_LAYER_MODE::REMOVE_EXCEPT_START_AND_END );
    pad->SetNetCode( gndNetCode );

    footprint->Add( pad );
    footprint->SetPosition( VECTOR2I( 0, 0 ) );
    m_board->Add( footprint.release() );

    m_board->BuildConnectivity();
    auto drcEngine = std::make_shared<DRC_ENGINE>( m_board.get(), &bds );
    drcEngine->InitEngine( wxFileName() );
    bds.m_DRCEngine = drcEngine;

    KI_TEST::FillZones( m_board.get() );

    // Guard the preconditions so a future fill change cannot make this pass for the wrong
    // reason: VCC's outline must enclose the pad while its fill must not reach it.
    BOOST_REQUIRE_MESSAGE( vccZone->Outline()->Contains( pad->GetPosition() ),
                           "VCC outline must contain the pad position to reproduce issue 24175." );
    BOOST_REQUIRE_MESSAGE( vccZone->HasFilledPolysForLayer( In1_Cu ),
                           "VCC zone should still have fill in its right lobe." );

    {
        const std::shared_ptr<SHAPE_POLY_SET>& vccFill = vccZone->GetFilledPolysList( In1_Cu );

        BOOST_REQUIRE_MESSAGE( !vccFill->Contains( pad->GetPosition() ),
                               "VCC fill should NOT contain the pad position (corridor must be "
                               "pruned by min-thickness for the test to exercise issue 24175)." );
    }

    // Before the fix the higher-priority VCC outline forced ZLO_FORCE_NO_ZONE_CONNECTION on
    // the pad; now the same-net GND zone wins the flashing decision.
    BOOST_CHECK_MESSAGE( pad->FlashLayer( In1_Cu ),
                         "PTH pad inside higher-priority different-net zone must still flash "
                         "when a same-net lower-priority zone covers it (issue 24175)." );

    BOOST_REQUIRE_MESSAGE( gndZone->HasFilledPolysForLayer( In1_Cu ),
                           "GND zone should have fill on In1.Cu" );

    const std::shared_ptr<SHAPE_POLY_SET>& gndFill = gndZone->GetFilledPolysList( In1_Cu );

    // Sampling a ring just outside the pad proves the GND fill actually surrounds it.
    int  samples = 16;
    int  sampleR = pcbIUScale.mmToIU( 1.6 );  // just outside the pad (radius 0.75) + clearance
    bool foundCopperAround = false;

    for( int i = 0; i < samples; i++ )
    {
        double   angle = ( 2.0 * M_PI * i ) / samples;
        VECTOR2I p( pad->GetPosition().x + KiROUND( sampleR * std::cos( angle ) ),
                    pad->GetPosition().y + KiROUND( sampleR * std::sin( angle ) ) );

        if( gndFill->Contains( p ) )
        {
            foundCopperAround = true;
            break;
        }
    }

    BOOST_CHECK_MESSAGE( foundCopperAround,
                         "Lower-priority GND zone should have copper around GND pad even when "
                         "a higher-priority different-net zone outline contains the pad "
                         "(issue 24175)." );
}


// Reproduces the scripting/API zone-fill path used by KiKit panelization (issue 24643).
//
// The interactive GUI and the board loader always create and initialize the board's DRC engine
// before filling.  The Python/API ZONE_FILLER path can reach Fill() with no engine, so the
// worker-thread EvalRules() calls dereferenced a null engine and crashed the process.  This test
// drops the engine after loading to drive that path, then verifies Fill() completes and leaves a
// usable engine behind.
BOOST_FIXTURE_TEST_CASE( RegressionApiSubsetFillPanelized, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24643/issue24643", m_board );

    // The test harness loads boards with an initialized engine; the headless API path does not.
    // Drop it so Fill() must reconstruct one, which is the condition that crashed.
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.m_DRCEngine.reset();
    BOOST_REQUIRE( !bds.m_DRCEngine );

    // Mirror the script: select non-rule-area zones on B.Cu that are not already filled.
    PCB_LAYER_ID       targetLayer = m_board->GetLayerID( wxT( "B.Cu" ) );
    std::vector<ZONE*> toFill;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetIsRuleArea() )
            continue;

        if( !zone->IsOnLayer( targetLayer ) )
            continue;

        if( zone->IsFilled() )
            continue;

        toFill.push_back( zone );
    }

    BOOST_REQUIRE_MESSAGE( !toFill.empty(),
                           "Expected at least one unfilled B.Cu zone to exercise the API path." );

    // The API path builds the filler with a null commit (see new_ZONE_FILLER in the SWIG
    // wrapper) and fills only the selected subset.  This must complete without crashing
    // (issue 24643).
    ZONE_FILLER filler( m_board.get(), nullptr );

    BOOST_CHECK_NO_THROW( filler.Fill( toFill ) );

    // Fill() must have created and initialized a usable engine in place of the one we dropped.
    BOOST_REQUIRE( bds.m_DRCEngine );
    BOOST_CHECK( bds.m_DRCEngine->RulesValid() );
}


// Issue 23790: overlapping same-net zones must merge across a notch a higher-priority
// different-net zone carved into the higher-priority same-net zone.
BOOST_FIXTURE_TEST_CASE( RegressionSameNetMergeAroundHigherPriorityZone, ZONE_FILL_TEST_FIXTURE )
{
    // The reconciliation only runs inside the iterative refill.
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, cfg.m_ZoneFillIterativeRefill };

    cfg.m_ZoneFillIterativeRefill = true;

    KI_TEST::LoadBoard( m_settingsManager, "issue23790/issue23790", m_board );
    KI_TEST::FillZones( m_board.get() );

    const PCB_LAYER_ID layer = F_Cu;
    const int          margin = pcbIUScale.mmToIU( 0.05 );

    std::map<int, SHAPE_POLY_SET> mergedByNet;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetIsRuleArea() || !zone->HasFilledPolysForLayer( layer ) )
            continue;

        mergedByNet[zone->GetNetCode()].BooleanAdd( *zone->GetFilledPolysList( layer ) );
    }

    // Areas legitimately free of this net's copper: keepouts and higher-priority
    // different-net fills (grown by a clearance allowance).
    auto buildLegitVoids =
            [&]( const ZONE* aLower, const ZONE* aHigher ) -> SHAPE_POLY_SET
            {
                SHAPE_POLY_SET voids;
                int            allowance = pcbIUScale.mmToIU( 0.6 );

                for( ZONE* other : m_board->Zones() )
                {
                    if( !other->GetLayerSet().Contains( layer ) )
                        continue;

                    if( other->GetIsRuleArea() )
                    {
                        if( other->GetDoNotAllowZoneFills() )
                            voids.BooleanAdd( *other->Outline() );

                        continue;
                    }

                    if( other->GetNetCode() == aLower->GetNetCode()
                            || other->GetAssignedPriority() <= aLower->GetAssignedPriority()
                            || other->GetAssignedPriority() <= aHigher->GetAssignedPriority()
                            || !other->HasFilledPolysForLayer( layer ) )
                    {
                        continue;
                    }

                    SHAPE_POLY_SET fill = *other->GetFilledPolysList( layer );
                    fill.Inflate( allowance, CORNER_STRATEGY::ROUND_ALL_CORNERS, ARC_HIGH_DEF );
                    voids.BooleanAdd( fill );
                }

                return voids;
            };

    std::vector<ZONE*> zones;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->GetIsRuleArea() && zone->GetNetCode() > 0 && zone->GetLayerSet().Contains( layer ) )
            zones.push_back( zone );
    }

    int checkedPairs = 0;

    for( size_t i = 0; i < zones.size(); ++i )
    {
        for( size_t j = i + 1; j < zones.size(); ++j )
        {
            ZONE* a = zones[i];
            ZONE* b = zones[j];

            if( a->GetNetCode() != b->GetNetCode() )
                continue;

            SHAPE_POLY_SET overlap = *a->Outline();
            overlap.BooleanIntersection( *b->Outline() );

            if( overlap.OutlineCount() == 0 )
                continue;

            const ZONE* lower = a->GetAssignedPriority() <= b->GetAssignedPriority() ? a : b;
            const ZONE* higher = ( lower == a ) ? b : a;

            overlap.BooleanSubtract( buildLegitVoids( lower, higher ) );

            // Stay clear of outer-boundary min-width rounding.
            overlap.Deflate( margin, CORNER_STRATEGY::CHAMFER_ALL_CORNERS, ARC_HIGH_DEF );

            if( overlap.OutlineCount() == 0 )
                continue;

            SHAPE_POLY_SET uncovered = overlap;
            uncovered.BooleanSubtract( mergedByNet[a->GetNetCode()] );

            double uncoveredArea =
                    uncovered.Area() / ( pcbIUScale.IU_PER_MM * (double) pcbIUScale.IU_PER_MM );

            BOOST_CHECK_MESSAGE( uncoveredArea < 0.01,
                    wxString::Format( "Same-net zones (priorities %d and %d) left %.4f mm^2 of "
                                      "their overlap unfilled; overlapping same-net zones must "
                                      "merge (issue 23790).",
                                      a->GetAssignedPriority(), b->GetAssignedPriority(),
                                      uncoveredArea ) );
            checkedPairs++;
        }
    }

    BOOST_CHECK_MESSAGE( checkedPairs >= 2,
                         wxString::Format( "Expected at least two overlapping same-net zone pairs "
                                           "to exercise the merge, found %d.", checkedPairs ) );
}


// Issue 24935: a lower-priority same-net zone must not pour through the hatch windows of a
// higher-priority hatched zone during the iterative refill.
BOOST_FIXTURE_TEST_CASE( RegressionHatchedZonePriorityRefill, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, cfg.m_ZoneFillIterativeRefill };

    for( bool iterative : { true, false } )
    {
        cfg.m_ZoneFillIterativeRefill = iterative;

        KI_TEST::LoadBoard( m_settingsManager, "issue24935/issue24935", m_board );
        KI_TEST::FillZones( m_board.get() );

        const PCB_LAYER_ID layer = F_Cu;
        ZONE*              hatched = nullptr;
        ZONE*              solid = nullptr;

        for( ZONE* zone : m_board->Zones() )
        {
            if( zone->GetFillMode() == ZONE_FILL_MODE::HATCH_PATTERN )
                hatched = zone;
            else
                solid = zone;
        }

        BOOST_REQUIRE( hatched && solid );
        BOOST_REQUIRE( hatched->GetAssignedPriority() > solid->GetAssignedPriority() );
        BOOST_REQUIRE( hatched->SameNet( solid ) );
        BOOST_REQUIRE( hatched->HasFilledPolysForLayer( layer ) );
        BOOST_REQUIRE( solid->HasFilledPolysForLayer( layer ) );

        const double mm2 = pcbIUScale.IU_PER_MM * (double) pcbIUScale.IU_PER_MM;

        // Guard against a degenerate fixture: the hatch must leave most of its outline open,
        // otherwise the containment check below proves nothing.
        SHAPE_POLY_SET hatchedFill = hatched->GetFilledPolysList( layer )->CloneDropTriangulation();
        SHAPE_POLY_SET hatchedOutline = hatched->Outline()->CloneDropTriangulation();
        BOOST_REQUIRE( hatchedFill.Area() < 0.8 * hatchedOutline.Area() );

        // The lower-priority zone owns nothing inside the hatched zone's outline.
        SHAPE_POLY_SET window = hatchedOutline;
        window.Deflate( pcbIUScale.mmToIU( 0.05 ), CORNER_STRATEGY::CHAMFER_ALL_CORNERS, ARC_HIGH_DEF );

        SHAPE_POLY_SET leaked = solid->GetFilledPolysList( layer )->CloneDropTriangulation();
        leaked.BooleanIntersection( window );

        double leakedArea = leaked.Area() / mm2;

        BOOST_CHECK_MESSAGE( leakedArea < 0.01,
                             wxString::Format( "%s: lower-priority zone poured %.3f mm^2 inside the "
                                               "higher-priority hatched zone (issue 24935).",
                                               iterative ? wxS( "iterative refill" ) : wxS( "single pass" ),
                                               leakedArea ) );
    }
}


// Issue 24758: this board is densely tiled with same-net zones, so the zone-fill dependency-DAG
// scheduler builds a large successor graph.  The scheduler returned once its logical work counter
// reached zero while detached worker tasks -- which captured the successor/in-degree vectors by
// reference -- were still in flight, dereferencing the freed locals inside ZONE_FILLER::Fill.
// Filling repeatedly drives that window; under AddressSanitizer the use-after-free is reported
// deterministically without the fix.
BOOST_FIXTURE_TEST_CASE( RegressionSameNetZoneFillScheduler, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, cfg.m_ZoneFillIterativeRefill };

    cfg.m_ZoneFillIterativeRefill = true;

    KI_TEST::LoadBoard( m_settingsManager, "issue24758/issue24758", m_board );

    const PCB_LAYER_ID layer = F_Cu;

    // The race is only reported reliably under a sanitizer, so other builds just smoke test the fill
#if defined( KICAD_SANITIZE_THREADS ) || defined( KICAD_SANITIZE_ADDRESS )
    const int passes = 64;
#else
    const int passes = 8;
#endif

    for( int pass = 0; pass < passes; ++pass )
    {
        BOOST_REQUIRE_NO_THROW( KI_TEST::FillZones( m_board.get() ) );

        // Every same-net pour must come back with copper; a torn-down scheduler also corrupts
        // or drops fills, so assert the result is usable on every pass.
        SHAPE_POLY_SET merged;

        for( ZONE* zone : m_board->Zones() )
        {
            if( zone->GetIsRuleArea() || !zone->HasFilledPolysForLayer( layer ) )
                continue;

            std::shared_ptr<SHAPE_POLY_SET> fill = zone->GetFilledPolysList( layer );

            BOOST_REQUIRE( fill != nullptr );
            merged.BooleanAdd( *fill );
        }

        BOOST_CHECK_MESSAGE( merged.Area() > 0.0,
                             wxString::Format( "Fill pass %d produced no copper.", pass ) );
    }
}


// Issue 24758: a hatch zone must keep its solid border where a higher-priority zone carves into
// it, not run the mesh into the carved edge.  Board issue24758 carves net-B zones into net-A hatch.
BOOST_FIXTURE_TEST_CASE( RegressionHatchBorderAroundOverlap, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24758/issue24758", m_board );
    KI_TEST::FillZones( m_board.get() );

    const PCB_LAYER_ID layer = F_Cu;

    auto outlineNoArcs =
            []( ZONE* z )
            {
                SHAPE_POLY_SET o = *z->Outline();
                o.ClearArcs();
                return o;
            };

    int checkedPairs = 0;

    for( ZONE* hatch : m_board->Zones() )
    {
        if( hatch->GetIsRuleArea() || hatch->GetFillMode() != ZONE_FILL_MODE::HATCH_PATTERN
                || !hatch->HasFilledPolysForLayer( layer ) )
        {
            continue;
        }

        SHAPE_POLY_SET hatchOutline = outlineNoArcs( hatch );
        SHAPE_POLY_SET fill = *hatch->GetFilledPolysList( layer );

        for( ZONE* other : m_board->Zones() )
        {
            if( other == hatch || other->GetIsRuleArea() || !other->GetLayerSet().Contains( layer )
                    || other->GetAssignedPriority() <= hatch->GetAssignedPriority() )
            {
                continue;
            }

            SHAPE_POLY_SET carved = outlineNoArcs( other );
            carved.BooleanIntersection( hatchOutline );

            // Need real claimed area to have a border to test.
            if( carved.Area() < pcbIUScale.mmToIU( 0.1 ) * (double) pcbIUScale.mmToIU( 0.1 ) )
                continue;

            // Ring past the clearance void: solid with the border, ~half hatch holes without it.
            SHAPE_POLY_SET outer = carved;
            outer.Inflate( pcbIUScale.mmToIU( 0.35 ), CORNER_STRATEGY::ROUND_ALL_CORNERS, ARC_HIGH_DEF );

            SHAPE_POLY_SET inner = carved;
            inner.Inflate( pcbIUScale.mmToIU( 0.20 ), CORNER_STRATEGY::ROUND_ALL_CORNERS, ARC_HIGH_DEF );

            SHAPE_POLY_SET band = outer;
            band.BooleanSubtract( inner );
            band.BooleanIntersection( hatchOutline );

            if( band.Area() <= 0 )
                continue;

            SHAPE_POLY_SET covered = band;
            covered.BooleanIntersection( fill );

            double coverage = covered.Area() / band.Area();
            checkedPairs++;

            BOOST_CHECK_MESSAGE( coverage >= 0.85,
                    wxString::Format( "Hatch zone %s carved by %s: border ring only %.0f%% filled; "
                                      "the hatch border was not re-established around the carved "
                                      "area (issue 24758).",
                                      hatch->GetZoneName(), other->GetZoneName(),
                                      coverage * 100.0 ) );
        }
    }

    BOOST_CHECK_MESSAGE( checkedPairs >= 3,
                         wxString::Format( "Expected at least three carved hatch borders to check, "
                                           "found %d.", checkedPairs ) );
}


// A pair separated by more than the clearance but less than the knockout reach used to fill
// unordered, so the knocked-out copper depended on which task finished first.
BOOST_FIXTURE_TEST_CASE( ZoneFillDependencyKnockoutMargin, ZONE_FILL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    const int              clearance = pcbIUScale.mmToIU( 2 );

    // Also the board's worst clearance, so the separation below lands between the worst
    // clearance and the knockout reach.
    bds.m_NetSettings->GetDefaultNetclass()->SetClearance( clearance );

    NETINFO_ITEM* netA = new NETINFO_ITEM( m_board.get(), wxT( "NET_A" ), 1 );
    NETINFO_ITEM* netB = new NETINFO_ITEM( m_board.get(), wxT( "NET_B" ), 2 );
    m_board->Add( netA );
    m_board->Add( netB );

    // Separation lands inside the max-error part of the reach, so the gate's error term and
    // the fill ordering are both exercised.
    const int extraMargin = pcbIUScale.mmToIU( ADVANCED_CFG::GetCfg().m_ExtraClearance );
    const int maxError = bds.m_MaxError;
    const int sep = clearance + extraMargin + maxError / 2;
    const int ax = pcbIUScale.mmToIU( 100 ) + sep;

    ZONE* zoneA = new ZONE( m_board.get() );
    zoneA->SetLayer( F_Cu );
    zoneA->SetNet( netA );
    zoneA->SetAssignedPriority( 0 );
    zoneA->AppendCorner( VECTOR2I( ax, 0 ), -1 );
    zoneA->AppendCorner( VECTOR2I( ax + pcbIUScale.mmToIU( 2 ), 0 ), -1 );
    zoneA->AppendCorner( VECTOR2I( ax + pcbIUScale.mmToIU( 2 ), pcbIUScale.mmToIU( 10 ) ), -1 );
    zoneA->AppendCorner( VECTOR2I( ax, pcbIUScale.mmToIU( 10 ) ), -1 );
    m_board->Add( zoneA );

    // The sawtooth keeps this fill busy long enough that, without a dependency edge, the
    // small zone (seeded first) reliably fills before this fill publishes.
    ZONE* zoneB = new ZONE( m_board.get() );
    zoneB->SetLayer( F_Cu );
    zoneB->SetNet( netB );
    zoneB->SetAssignedPriority( 1 );
    zoneB->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 1 ), 0 ), -1 );
    zoneB->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 100 ), 0 ), -1 );
    zoneB->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 100 ), pcbIUScale.mmToIU( 100 ) ), -1 );
    zoneB->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 100 ) ), -1 );

    for( int ii = 0; ii < 1000; ++ii )
    {
        int yTop = pcbIUScale.mmToIU( 100 ) - ii * pcbIUScale.mmToIU( 0.1 );

        zoneB->AppendCorner( VECTOR2I( 0, yTop - pcbIUScale.mmToIU( 0.05 ) ), -1 );
        zoneB->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 1 ), yTop - pcbIUScale.mmToIU( 0.1 ) ), -1 );
    }

    m_board->Add( zoneB );

    KI_TEST::FillZones( m_board.get() );

    std::shared_ptr<SHAPE_POLY_SET> fillA = zoneA->GetFilledPolysList( F_Cu );
    std::shared_ptr<SHAPE_POLY_SET> fillB = zoneB->GetFilledPolysList( F_Cu );

    BOOST_REQUIRE( fillA && fillA->OutlineCount() > 0 );
    BOOST_REQUIRE( fillB && fillB->OutlineCount() > 0 );

    // Threshold sits between the knocked-out gap and the un-knocked outline separation, so the
    // check distinguishes an ordered fill from a raced one.
    BOOST_CHECK_MESSAGE( !fillA->Collide( fillB.get(), clearance + extraMargin + maxError * 3 / 4 ),
                         "Lower-priority zone filled before the higher-priority knockout was "
                         "published; the fill depends on thread scheduling." );
}


/**
 * Test for issue 24312: two zone-fill lobes left kissing at a sub-min-width point.
 *
 * The deflate separates two nearby lobes; connect_nearby_polys is supposed to bridge
 * them so the re-inflation produces a full min-width connection.  Near-coincident
 * vertices left by Fracture/Deflate corrupted the ear test, the bridge anchor was
 * missed, and the lobes re-touched only at a sliver narrower than the minimum
 * connection width, tripping a connection_width DRC.
 */
BOOST_FIXTURE_TEST_CASE( RegressionZoneFillNarrowBridge, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24312/issue24312", m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    // Force connection-width severity so the regression assertion does not silently
    // weaken if the reproduction project is updated to ignore this code.
    bds.m_DRCSeverities[ DRCE_CONNECTION_WIDTH ] = SEVERITY::RPT_SEVERITY_ERROR;

    KI_TEST::FillZones( m_board.get() );

    std::vector<DRC_ITEM> violations;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_CONNECTION_WIDTH )
                    violations.push_back( *aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    if( !violations.empty() )
    {
        UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::MM );

        BOARD_RC_ITEM_RESOLVER resolver( *m_board );

        for( const DRC_ITEM& item : violations )
            BOOST_TEST_MESSAGE( item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver ) );
    }

    BOOST_CHECK_MESSAGE( violations.empty(),
                         wxString::Format( "Zone fill produced %zu connection_width violations; "
                                           "expected 0 (issue 24312).",
                                           violations.size() ) );
}


BOOST_FIXTURE_TEST_CASE( RegressionIterativeRefillFullWidthBridge, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    bool          originalIterativeRefill = cfg.m_ZoneFillIterativeRefill;

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, originalIterativeRefill };

    cfg.m_ZoneFillIterativeRefill = true;
    KI_TEST::LoadBoard( m_settingsManager, "issue24835/issue24835-min", m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.m_MinConn = pcbIUScale.mmToIU( 0.1016 );
    bds.m_DRCSeverities[ DRCE_CONNECTION_WIDTH ] = SEVERITY::RPT_SEVERITY_ERROR;
    bds.m_DRCEngine->InitEngine( wxFileName() );

    KI_TEST::FillZones( m_board.get() );

    const VECTOR2I bridgeCenter( pcbIUScale.mmToIU( 104.220616 ),
                                 pcbIUScale.mmToIU( 103.646866 ) );

    for( PCB_LAYER_ID layer : { In1_Cu, In4_Cu } )
    {
        double localCopperArea = 0.0;

        for( ZONE* zone : m_board->Zones() )
        {
            if( !zone->IsOnLayer( layer ) )
                continue;

            std::shared_ptr<SHAPE_POLY_SET> fill = zone->GetFilledPolysList( layer );
            SHAPE_POLY_SET                 local;
            int                            radius = pcbIUScale.mmToIU( 0.2 );

            local.NewOutline();
            local.Append( bridgeCenter + VECTOR2I( -radius, -radius ) );
            local.Append( bridgeCenter + VECTOR2I( radius, -radius ) );
            local.Append( bridgeCenter + VECTOR2I( radius, radius ) );
            local.Append( bridgeCenter + VECTOR2I( -radius, radius ) );

            if( fill )
                local.BooleanIntersection( *fill );

            localCopperArea = std::max( localCopperArea, std::abs( local.Area() ) );
        }

        double minimumLocalCopperArea = 0.05 * pcbIUScale.IU_PER_MM * pcbIUScale.IU_PER_MM;

        BOOST_CHECK_MESSAGE( localCopperArea > minimumLocalCopperArea,
                             wxString::Format( "Expected copper around the bridge on %s; the "
                                               "bridge must be widened, not removed.",
                                               LSET::Name( layer ) ) );
    }

    std::vector<DRC_ITEM> violations;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                 const std::function<void( PCB_MARKER* )>& )
            {
                if( aItem->GetErrorCode() == DRCE_CONNECTION_WIDTH )
                    violations.push_back( *aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    BOOST_CHECK_MESSAGE( violations.empty(),
                         wxString::Format( "Iterative refill produced %zu connection_width "
                                           "violations; expected full-width bridges (issue 24835).",
                                           violations.size() ) );
}


// Issue 23790: the iterative refill's min-width cycle runs after the fill has been trimmed to the
// zone outline, so without the same-net apron a border shared with an abutting same-net zone looks
// like a free convex corner and gets rounded off.  Both fill modes must agree along such a border.
BOOST_FIXTURE_TEST_CASE( SameNetBorderIdenticalAcrossFillModes, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, cfg.m_ZoneFillIterativeRefill };

    const PCB_LAYER_ID layer = F_Cu;

    auto fill =
            [&]( bool aIterativeRefill, std::unique_ptr<BOARD>& aBoard )
            {
                cfg.m_ZoneFillIterativeRefill = aIterativeRefill;
                KI_TEST::LoadBoard( m_settingsManager, "issue23790/issue23790", aBoard );
                KI_TEST::FillZones( aBoard.get() );
            };

    std::unique_ptr<BOARD> incremental;
    std::unique_ptr<BOARD> oneShot;

    fill( true, incremental );
    fill( false, oneShot );

    std::map<KIID, SHAPE_POLY_SET> incrementalFills;

    for( ZONE* zone : incremental->Zones() )
    {
        if( !zone->GetIsRuleArea() && zone->HasFilledPolysForLayer( layer ) )
            incrementalFills[zone->m_Uuid] = *zone->GetFilledPolysList( layer );
    }

    // The band in which a zone can be reached by an abutting same-net zone's copper.  Confining the
    // comparison to it excludes free outer corners, where the two modes legitimately round a little
    // differently.
    auto sameNetBorderBand =
            [&]( ZONE* aZone ) -> SHAPE_POLY_SET
            {
                SHAPE_POLY_SET self = aZone->Outline()->CloneDropTriangulation();
                self.ClearArcs();
                self.Inflate( aZone->GetMinThickness(), CORNER_STRATEGY::ROUND_ALL_CORNERS, ARC_HIGH_DEF );

                SHAPE_POLY_SET band;

                for( ZONE* other : oneShot->Zones() )
                {
                    if( other == aZone || other->GetIsRuleArea()
                            || other->GetNetCode() != aZone->GetNetCode()
                            || !other->GetLayerSet().Contains( layer ) )
                    {
                        continue;
                    }

                    SHAPE_POLY_SET reach = other->Outline()->CloneDropTriangulation();
                    reach.ClearArcs();
                    reach.Inflate( other->GetMinThickness(), CORNER_STRATEGY::ROUND_ALL_CORNERS, ARC_HIGH_DEF );
                    reach.BooleanIntersection( self );
                    band.BooleanAdd( reach );
                }

                return band;
            };

    const double sqMM = pcbIUScale.IU_PER_MM * (double) pcbIUScale.IU_PER_MM;
    int          checkedZones = 0;

    for( ZONE* zone : oneShot->Zones() )
    {
        if( zone->GetIsRuleArea() || zone->GetNetCode() <= 0
                || !zone->HasFilledPolysForLayer( layer ) )
        {
            continue;
        }

        SHAPE_POLY_SET band = sameNetBorderBand( zone );

        if( band.OutlineCount() == 0 )
            continue;

        auto incrementalIt = incrementalFills.find( zone->m_Uuid );

        BOOST_REQUIRE_MESSAGE( incrementalIt != incrementalFills.end(),
                               wxString::Format( "Zone %s is missing from the incremental fill.",
                                                 zone->m_Uuid.AsString() ) );

        SHAPE_POLY_SET difference = *zone->GetFilledPolysList( layer );
        difference.BooleanXor( incrementalIt->second );
        difference.BooleanIntersection( band );

        const double differenceArea = difference.Area() / sqMM;

        BOOST_CHECK_MESSAGE( differenceArea < 0.01,
                             wxString::Format( "Zone %s (priority %d) fills %.4f mm^2 differently along a "
                                               "shared same-net border depending on the fill mode; the two "
                                               "must agree there (issue 23790).",
                                               zone->m_Uuid.AsString(),
                                               zone->GetAssignedPriority(),
                                               differenceArea ) );
        checkedZones++;
    }

    BOOST_REQUIRE_MESSAGE( checkedZones >= 3,
                           wxString::Format( "Expected at least three zones sharing a same-net "
                                             "border, found %d.",
                                             checkedZones ) );
}


/**
 * A pad or its footprint can override the zone connection. The fill builds the spoke test area
 * from the generated spokes, not from the zone setting, so the override still gets its relief.
 */
BOOST_FIXTURE_TEST_CASE( ThermalOverrideOnSolidZoneKeepsSpokes, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue24865/issue24865", m_board );

    // Move the zone default away from thermal, so only the override asks for a relief.
    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->GetIsRuleArea() )
            zone->SetPadConnection( ZONE_CONNECTION::FULL );
    }

    PAD*         overriddenPad = nullptr;
    ZONE*        hostZone = nullptr;
    PCB_LAYER_ID hostLayer = UNDEFINED_LAYER;

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            for( ZONE* zone : m_board->Zones() )
            {
                if( zone->GetIsRuleArea() || zone->GetNetCode() != pad->GetNetCode() )
                    continue;

                for( PCB_LAYER_ID layer : zone->GetLayerSet() )
                {
                    if( !pad->IsOnLayer( layer ) || !pad->FlashLayer( layer ) )
                        continue;

                    if( !zone->Outline()->Contains( pad->GetPosition() ) )
                        continue;

                    overriddenPad = pad;
                    hostZone = zone;
                    hostLayer = layer;
                    break;
                }

                if( overriddenPad )
                    break;
            }

            if( overriddenPad )
                break;
        }

        if( overriddenPad )
            break;
    }

    BOOST_REQUIRE_MESSAGE( overriddenPad, "No same-net pad sits inside a zone on this board." );

    overriddenPad->SetLocalZoneConnection( PADSTACK::ALL_LAYERS, ZONE_CONNECTION::THERMAL );

    KI_TEST::FillZones( m_board.get() );

    std::shared_ptr<SHAPE_POLY_SET> fill = hostZone->GetFilledPolysList( hostLayer );

    BOOST_REQUIRE_MESSAGE( fill && !fill->IsEmpty(),
                           wxString::Format( "Zone on %s did not fill.",
                                             m_board->GetLayerName( hostLayer ) ) );

    // A relief with spokes still overlaps the pad. A relief without them leaves a clear gap.
    std::shared_ptr<SHAPE> padShape = overriddenPad->GetEffectiveShape( hostLayer );

    BOOST_CHECK_MESSAGE( fill->Collide( padShape.get(), 0 ),
                         wxString::Format( "Pad %s on net %s overrides the zone to a thermal "
                                           "connection, but the fill no longer reaches it on %s.",
                                           overriddenPad->GetNumber(),
                                           overriddenPad->GetNetname(),
                                           m_board->GetLayerName( hostLayer ) ) );
}


// Issue 23790: a different-net knockout elsewhere in a zone must not notch the corner where it
// abuts a same-net zone along a shared edge
BOOST_FIXTURE_TEST_CASE( RegressionSameNetTouchingZonesCorner, ZONE_FILL_TEST_FIXTURE )
{
    ADVANCED_CFG& cfg = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );

    struct ScopeGuard
    {
        bool& ref;
        bool  orig;
        ~ScopeGuard() { ref = orig; }
    } guard{ cfg.m_ZoneFillIterativeRefill, cfg.m_ZoneFillIterativeRefill };

    cfg.m_ZoneFillIterativeRefill = true;

    KI_TEST::LoadBoard( m_settingsManager, "issue23790/touching_zones", m_board );
    KI_TEST::FillZones( m_board.get() );

    std::vector<ZONE*> rails;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetNetname() == wxS( "gate_drv_rail" ) )
            rails.push_back( zone );
    }

    BOOST_REQUIRE_EQUAL( rails.size(), 2 );

    const PCB_LAYER_ID layer = F_Cu;
    const int          reach = rails[0]->GetMinThickness();

    // The band either side of the shared edge, within the combined outline
    SHAPE_POLY_SET nearA = *rails[0]->Outline();
    SHAPE_POLY_SET nearB = *rails[1]->Outline();
    nearA.Inflate( reach, CORNER_STRATEGY::ROUND_ALL_CORNERS, ARC_HIGH_DEF );
    nearB.Inflate( reach, CORNER_STRATEGY::ROUND_ALL_CORNERS, ARC_HIGH_DEF );

    SHAPE_POLY_SET seam = *rails[0]->Outline();
    seam.BooleanAdd( *rails[1]->Outline() );
    seam.BooleanIntersection( nearA );
    seam.BooleanIntersection( nearB );

    seam.BooleanSubtract( *rails[0]->GetFilledPolysList( layer ) );
    seam.BooleanSubtract( *rails[1]->GetFilledPolysList( layer ) );

    double uncovered = seam.Area() / ( pcbIUScale.IU_PER_MM * (double) pcbIUScale.IU_PER_MM );

    BOOST_CHECK_MESSAGE( uncovered < 0.01,
                         wxString::Format( "%.4f mm^2 unfilled at the shared edge", uncovered ) );
}



// Filling one zone through an incremental commit must keep the ratsnest of every other net
BOOST_FIXTURE_TEST_CASE( FillKeepsRatsnestOfUntouchedNets, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22267", m_board );
    m_board->BuildConnectivity();

    BOOST_REQUIRE( m_board->GetConnectivity()->GetUnconnectedCount( false ) > 0 );

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    BOARD_COMMIT commit( &toolMgr, true, false );
    ZONE_FILLER  filler( m_board.get(), &commit );

    BOOST_REQUIRE( filler.Fill( { m_board->Zones().front() } ) );
    commit.Push( wxT( "Fill" ), SKIP_UNDO | SKIP_SET_DIRTY | ZONE_FILL_OP );

    unsigned incremental = m_board->GetConnectivity()->GetUnconnectedCount( false );

    m_board->BuildConnectivity();
    BOOST_CHECK_EQUAL( incremental, m_board->GetConnectivity()->GetUnconnectedCount( false ) );
}


struct RATSNEST_WATCHER : public BOARD_LISTENER
{
    void OnBoardRatsnestChanged( BOARD& aBoard ) override
    {
        m_unconnected = aBoard.GetConnectivity()->GetUnconnectedCount( false );
    }

    unsigned int m_unconnected = 0;
};


// SKIP_CONNECTIVITY clears the ratsnest, so a listener told only during the push sees none
BOOST_FIXTURE_TEST_CASE( FillRefreshNotifiesRatsnest, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22267", m_board );
    m_board->BuildConnectivity();

    const unsigned int unrouted = m_board->GetConnectivity()->GetUnconnectedCount( false );
    BOOST_REQUIRE( unrouted > 0 );

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    ZONE_FILLER_TOOL* fillerTool = new ZONE_FILLER_TOOL();
    toolMgr.RegisterTool( fillerTool );

    RATSNEST_WATCHER watcher;
    m_board->AddListener( &watcher );

    BOARD_COMMIT commit( &toolMgr, true, false );
    ZONE_FILLER  filler( m_board.get(), &commit );

    BOOST_REQUIRE( filler.Fill( { m_board->Zones().front() } ) );
    commit.Push( wxT( "Fill" ), SKIP_UNDO | SKIP_SET_DIRTY | SKIP_CONNECTIVITY | ZONE_FILL_OP );
    fillerTool->PostFillRefresh( true );

    m_board->RemoveListener( &watcher );

    BOOST_CHECK_EQUAL( watcher.m_unconnected, unrouted );
}


// OLIMEX solder jumpers stack a pad with a 0.0508 mm local clearance on one without
// Each needs its own knockout, not just the tighter one
BOOST_FIXTURE_TEST_CASE( StackedPadsKeepOwnClearance, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "stacked_pad_clearance/bb-ch340t", m_board );
    KI_TEST::FillZones( m_board.get() );

    std::shared_ptr<DRC_ENGINE> drcEngine = m_board->GetDesignSettings().m_DRCEngine;
    int                         checked = 0;

    auto isStacked =
            []( PAD* aPad )
            {
                for( PAD* other : aPad->GetParentFootprint()->Pads() )
                {
                    if( other != aPad && other->GetPosition() == aPad->GetPosition() )
                        return true;
                }

                return false;
            };

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetIsRuleArea() || zone->GetNetCode() == 0 )
            continue;

        for( PCB_LAYER_ID layer : zone->GetLayerSet().Seq() )
        {
            const std::shared_ptr<SHAPE_POLY_SET>& fill = zone->GetFilledPolysList( layer );

            for( PAD* pad : m_board->GetPads() )
            {
                if( !pad->IsOnLayer( layer ) || pad->GetNetCode() == zone->GetNetCode() || !isStacked( pad ) )
                    continue;

                int required = drcEngine->EvalRules( CLEARANCE_CONSTRAINT, pad, zone, layer ).GetValue().Min();
                int actual = required;

                fill->Collide( pad->GetEffectiveShape( layer ).get(), required, &actual );

                BOOST_CHECK_MESSAGE( actual >= required - delta,
                                     wxString::Format( "%s pad %s: clearance %d to %s fill, %d required",
                                                       pad->GetParentFootprint()->GetReference(),
                                                       pad->GetNumber(), actual, zone->GetNetname(),
                                                       required ) );
                checked++;
            }
        }
    }

    BOOST_CHECK_GT( checked, 0 );
}


// https://gitlab.com/kicad/code/kicad/-/issues/26055
BOOST_FIXTURE_TEST_CASE( RegressionDuplicateUuidZonesFill, ZONE_FILL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue26055/issue26055", m_board );

    BOOST_REQUIRE_EQUAL( m_board->Zones().size(), 2 );

    ZONE* a = m_board->Zones()[0];
    ZONE* b = m_board->Zones()[1];

    BOOST_REQUIRE( a->m_Uuid == b->m_Uuid );

    // Mutual non-priority makes the fill scheduler wait on a dependency cycle forever
    BOOST_REQUIRE( a->HigherPriority( b ) != b->HigherPriority( a ) );

    KI_TEST::FillZones( m_board.get() );

    for( ZONE* zone : m_board->Zones() )
        BOOST_CHECK( zone->GetFilledPolysList( F_Cu )->OutlineCount() > 0 );
}


// Issue 26287: a footprint's user fields live in a list of their own, and the filler only
// walked the reference and the value. A visible user field on copper was filled over.
BOOST_FIXTURE_TEST_CASE( CopperFieldGetsZoneClearance, ZONE_FILL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( m_board.get(), &bds );
    bds.m_DRCEngine->InitEngine( wxFileName() );

    FOOTPRINT* footprint = new FOOTPRINT( m_board.get() );
    m_board->Add( footprint );

    PCB_FIELD* field = new PCB_FIELD( footprint, FIELD_T::USER, wxT( "Label" ) );
    footprint->Add( field );

    field->SetText( wxT( "TEST" ) );
    field->SetLayer( F_Cu );
    field->SetVisible( true );
    field->SetTextSize( VECTOR2I( pcbIUScale.mmToIU( 1.5 ), pcbIUScale.mmToIU( 1.5 ) ) );
    field->SetTextThickness( pcbIUScale.mmToIU( 0.3 ) );
    field->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ) );

    ZONE* zone = new ZONE( m_board.get() );
    zone->SetLayer( F_Cu );
    zone->SetLocalClearance( pcbIUScale.mmToIU( 0.4 ) );
    zone->Outline()->NewOutline();
    zone->Outline()->Append( VECTOR2I( 0, 0 ) );
    zone->Outline()->Append( VECTOR2I( pcbIUScale.mmToIU( 20 ), 0 ) );
    zone->Outline()->Append( VECTOR2I( pcbIUScale.mmToIU( 20 ), pcbIUScale.mmToIU( 20 ) ) );
    zone->Outline()->Append( VECTOR2I( 0, pcbIUScale.mmToIU( 20 ) ) );
    m_board->Add( zone );

    KI_TEST::FillZones( m_board.get() );

    std::shared_ptr<SHAPE_POLY_SET> fill = zone->GetFilledPolysList( F_Cu );

    BOOST_REQUIRE_MESSAGE( fill && !fill->IsEmpty(), "Zone did not fill." );

    // The fill has to reach the field before its absence over the field means anything.
    BOOST_REQUIRE( fill->Contains( field->GetPosition() + VECTOR2I( 0, pcbIUScale.mmToIU( 5 ) ) ) );

    SHAPE_POLY_SET overlap;
    field->TransformShapeToPolygon( overlap, F_Cu, 0, ARC_HIGH_DEF, ERROR_INSIDE );
    overlap.BooleanIntersection( *fill );

    BOOST_CHECK_MESSAGE( overlap.IsEmpty(),
                         wxString::Format( "Fill covers the user field by %.4f mm^2.",
                                           overlap.Area() / ( pcbIUScale.IU_PER_MM * (double) pcbIUScale.IU_PER_MM ) ) );
}
