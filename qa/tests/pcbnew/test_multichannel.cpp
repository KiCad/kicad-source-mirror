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
#include <pad.h>
#include <netinfo.h>
#include <base_units.h>
#include <pcb_group.h>
#include <pcb_generator.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <pcb_text.h>
#include <pcb_field.h>
#include <footprint.h>
#include <zone.h>
#include <drc/drc_item.h>
#include <settings/settings_manager.h>
#include <board_commit.h>
#include <tools/multichannel_tool.h>
#include <wx/filename.h>
#include <wx/ffile.h>
#include <pcb_io/kicad_sexpr/pcb_io_kicad_sexpr.h>
#include <tools/pcb_control.h>
#include <connectivity/topo_match.h>
#include <geometry/shape_line_chain.h>
#include <geometry/shape_utils.h>
#include <lib_id.h>
#include <string_utils.h>
#include <atomic>

struct MULTICHANNEL_TEST_FIXTURE
{
    MULTICHANNEL_TEST_FIXTURE() {}

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};

class MOCK_TOOLS_HOLDER : public TOOLS_HOLDER
{
public:
     MOCK_TOOLS_HOLDER(){};
    ~MOCK_TOOLS_HOLDER(){};

    virtual wxWindow* GetToolCanvas() const override { return nullptr; }
};

BOOST_FIXTURE_TEST_SUITE( MultichannelTool, MULTICHANNEL_TEST_FIXTURE )

RULE_AREA* findRuleAreaByPartialName( MULTICHANNEL_TOOL* aTool, const wxString& aName )
{
    for( RULE_AREA& ra : aTool->GetData()->m_areas )
    {
        if( ra.m_ruleName.Contains( ( aName ) ) )
            return &ra;
    }

    return nullptr;
}

RULE_AREA* findSheetRuleAreaByPath( MULTICHANNEL_TOOL* aTool, wxString aPath )
{
    if( aPath.EndsWith( wxT( "/" ) ) )
        aPath.RemoveLast();

    for( RULE_AREA& ra : aTool->GetData()->m_areas )
    {
        if( ra.m_sourceType != PLACEMENT_SOURCE_T::SHEETNAME )
            continue;

        wxString path = ra.m_sheetPath;

        if( path.EndsWith( wxT( "/" ) ) )
            path.RemoveLast();

        if( path == aPath )
            return &ra;
    }

    return nullptr;
}

RULE_AREA* findGroupRuleAreaByName( MULTICHANNEL_TOOL* aTool, const wxString& aGroupName )
{
    for( RULE_AREA& ra : aTool->GetData()->m_areas )
    {
        if( ra.m_sourceType == PLACEMENT_SOURCE_T::GROUP_PLACEMENT && ra.m_groupName == aGroupName )
            return &ra;
    }

    return nullptr;
}

RULE_AREA* findRuleAreaByPlacementGroup( MULTICHANNEL_TOOL* aTool, const wxString& aGroupName )
{
    for( RULE_AREA& ra : aTool->GetData()->m_areas )
    {
        if( ra.m_zone && ra.m_zone->GetPlacementAreaSource() == aGroupName )
            return &ra;
    }

    return nullptr;
}

int countTuningGensInArea( BOARD* aBoard, ZONE* aZone )
{
    int                     n = 0;
    const SHAPE_LINE_CHAIN& outline = aZone->Outline()->COutline( 0 );

    for( PCB_GENERATOR* gen : aBoard->Generators() )
    {
        if( gen->GetGeneratorType() != wxT( "tuning_pattern" ) )
            continue;

        if( gen->HitTest( outline, false ) )
            n++;
    }

    return n;
}


int countCopperZonesInArea( BOARD* aBoard, ZONE* aRAZone )
{
    int n = 0;

    for( ZONE* zone : aBoard->Zones() )
    {
        if( zone == aRAZone || zone->GetIsRuleArea() )
            continue;

        if( aRAZone->Outline()->Contains( zone->Outline()->COutline( 0 ).Centre() ) )
            n++;
    }

    return n;
}


int countZonesByNameInRuleArea( BOARD* aBoard, const wxString& aZoneName, const RULE_AREA& aRuleArea )
{
    int count = 0;

    for( const ZONE* zone : aBoard->Zones() )
    {
        if( zone == aRuleArea.m_zone )
            continue;

        if( zone->GetZoneName() != aZoneName )
            continue;

        if( aRuleArea.m_zone->Outline()->Contains( zone->Outline()->COutline( 0 ).Centre() ) )
            count++;
    }

    return count;
}


int countZonesByNamePrefixInRuleArea( BOARD* aBoard, const wxString& aBaseName, const RULE_AREA& aRuleArea )
{
    int count = 0;

    for( const ZONE* zone : aBoard->Zones() )
    {
        if( zone == aRuleArea.m_zone )
            continue;

        const wxString& name = zone->GetZoneName();

        // A copied zone may get a _<n> suffix for uniqueness (issue 23131).
        if( name != aBaseName && !name.StartsWith( aBaseName + wxT( "_" ) ) )
            continue;

        if( aRuleArea.m_zone->Outline()->Contains( zone->Outline()->COutline( 0 ).Centre() ) )
            count++;
    }

    return count;
}


BOOST_FIXTURE_TEST_CASE( MultichannelToolRegressions, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    std::vector<wxString> tests = { "vme-wren" };

    for( const wxString& relPath : tests )
    {
        KI_TEST::LoadBoard( m_settingsManager, relPath, m_board );

        TOOL_MANAGER       toolMgr;
        MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

        toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

        MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL; // TOOL_MANAGER owns the tools
        toolMgr.RegisterTool( mtTool );

        //RULE_AREAS_DATA* raData = m_parentTool->GetData();

        mtTool->GeneratePotentialRuleAreas();

        auto ruleData = mtTool->GetData();

        BOOST_TEST_MESSAGE( wxString::Format( "RA multichannel sheets = %d",
                                              static_cast<int>( ruleData->m_areas.size() ) ) );

        // 73 counts the /fpga/ container sheet, now offered as a channel.
        BOOST_CHECK_EQUAL( ruleData->m_areas.size(), 73 );

        int cnt = 0;

        ruleData->m_replaceExisting = true;

        for( RULE_AREA& ra : ruleData->m_areas )
        {
            if( ra.m_sheetName == wxT( "io_driver.kicad_sch" )
                || ra.m_sheetName == wxT( "pp_driver_2x.kicad_sch" ) )
            {
                ra.m_generateEnabled = true;
                cnt++;
            }
        }

        BOOST_TEST_MESSAGE( wxString::Format( "Autogenerating %d RAs", cnt ) );

        TOOL_EVENT dummyEvent;

        mtTool->AutogenerateRuleAreas( dummyEvent );
        mtTool->FindExistingRuleAreas();

        int n_areas_io = 0, n_areas_pp = 0, n_areas_other = 0;

        BOOST_TEST_MESSAGE( wxString::Format( "Found %d RAs after commit",
                                              static_cast<int>(ruleData->m_areas.size() ) ) );

        for( const RULE_AREA& ra : ruleData->m_areas )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "SN '%s'", ra.m_ruleName ) );

            if( ra.m_ruleName.Contains( wxT( "io_drivers_fp" ) ) )
            {
                n_areas_io++;
                BOOST_CHECK_EQUAL( ra.m_components.size(), 31 );
            }
            else if( ra.m_ruleName.Contains( wxT( "io_drivers_pp" ) ) )
            {
                n_areas_pp++;
                BOOST_CHECK_EQUAL( ra.m_components.size(), 11 );
            }
            else
            {
                n_areas_other++;
            }
        }

        BOOST_TEST_MESSAGE( wxString::Format( "IO areas=%d, PP areas=%d, others=%d",
                                              n_areas_io, n_areas_pp, n_areas_other ) );

        BOOST_CHECK_EQUAL( n_areas_io, 16 );
        BOOST_CHECK_EQUAL( n_areas_pp, 16 );
        BOOST_CHECK_EQUAL( n_areas_other, 0 );

        const std::vector<wxString> rulesToTest = { wxT( "io_drivers_fp" ),
                                                    wxT( "io_drivers_pp" ) };

        for( const wxString& ruleName : rulesToTest )
        {
            for( const RULE_AREA& refArea : ruleData->m_areas )
            {
                if( !refArea.m_ruleName.Contains( ruleName ) )
                    continue;

                BOOST_TEST_MESSAGE( wxString::Format( "REF AREA: '%s'", refArea.m_ruleName ) );

                for( const RULE_AREA& targetArea : ruleData->m_areas )
                {
                    if( targetArea.m_zone == refArea.m_zone )
                        continue;

                    if( !targetArea.m_ruleName.Contains( ruleName ) )
                        continue;

                    auto cgRef = CONNECTION_GRAPH::BuildFromFootprintSet( refArea.m_components,
                                                                          targetArea.m_components );
                    auto cgTarget =
                        CONNECTION_GRAPH::BuildFromFootprintSet( targetArea.m_components,
                                                                  refArea.m_components );

                    TMATCH::COMPONENT_MATCHES result;

                    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;
                    bool status = cgRef->FindIsomorphism( cgTarget.get(), result, details );

                    BOOST_TEST_MESSAGE( wxString::Format(
                            "topo match: '%s' [%d] -> '%s' [%d] result %d", refArea.m_ruleName.c_str().AsChar(),
                            static_cast<int>( refArea.m_components.size() ), targetArea.m_ruleName.c_str().AsChar(),
                            static_cast<int>( targetArea.m_components.size() ), status ? 1 : 0 ) );

                    for( const auto& iter : result )
                    {
                        BOOST_TEST_MESSAGE( wxString::Format( "%s : %s",
                                                              iter.second->GetReference(),
                                                              iter.first->GetReference() ) );
                    }

                    BOOST_CHECK( status );
                    BOOST_CHECK( details.empty() );
                }
            }
        }

        auto refArea = findRuleAreaByPartialName( mtTool, wxT( "io_drivers_fp/bank3/io78/" ) );

        BOOST_ASSERT( refArea );

        const std::vector<wxString> targetAreaNames( { wxT( "io_drivers_fp/bank2/io78/" ),
                                                       wxT( "io_drivers_fp/bank1/io78/" ),
                                                       wxT( "io_drivers_fp/bank0/io01/" ) } );

        for( const wxString& targetRaName : targetAreaNames )
        {
            auto targetRA = findRuleAreaByPartialName( mtTool, targetRaName );

            BOOST_ASSERT( targetRA != nullptr );

            BOOST_TEST_MESSAGE( wxString::Format( "Clone to: %s", targetRA->m_ruleName ) );

            ruleData->m_compatMap[targetRA].m_doCopy = true;
        }

        int result = mtTool->RepeatLayout( TOOL_EVENT(), refArea->m_zone );

        BOOST_ASSERT( result >= 0 );
    }
}


/**
 * Test that repeat layout copies footprint properties including field visibility,
 * text positions, and 3D models (issue 22548).
 */
BOOST_FIXTURE_TEST_CASE( RepeatLayoutCopiesFootprintProperties, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22548/issue22548", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->FindExistingRuleAreas();

    auto ruleData = mtTool->GetData();

    BOOST_TEST_MESSAGE( wxString::Format( "Found %d rule areas",
                                          static_cast<int>( ruleData->m_areas.size() ) ) );

    BOOST_CHECK( ruleData->m_areas.size() >= 2 );

    if( ruleData->m_areas.size() < 2 )
        return;

    RULE_AREA* refArea = nullptr;
    RULE_AREA* targetArea = nullptr;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_ruleName.Contains( wxT( "Untitled Sheet/" ) ) )
            refArea = &ra;
        else if( ra.m_ruleName.Contains( wxT( "Untitled Sheet1/" ) ) )
            targetArea = &ra;
    }

    if( !refArea || !targetArea )
    {
        BOOST_TEST_MESSAGE( "Could not find Untitled Sheet and Untitled Sheet1 rule areas, skipping test" );
        return;
    }

    BOOST_TEST_MESSAGE( wxString::Format( "Reference area: %s, Target area: %s",
                                          refArea->m_ruleName, targetArea->m_ruleName ) );

    FOOTPRINT* refFP = nullptr;
    FOOTPRINT* targetFP = nullptr;

    for( FOOTPRINT* fp : refArea->m_components )
    {
        if( fp->GetReference().StartsWith( wxT( "U1" ) ) )
        {
            refFP = fp;
            break;
        }
    }

    for( FOOTPRINT* fp : targetArea->m_components )
    {
        if( fp->GetReference().StartsWith( wxT( "U2" ) ) )
        {
            targetFP = fp;
            break;
        }
    }

    if( !refFP || !targetFP )
    {
        BOOST_TEST_MESSAGE( "Could not find matching footprints in the rule areas, skipping test" );
        return;
    }

    PCB_FIELD* refValueField = refFP->GetField( FIELD_T::VALUE );
    bool refValueVisible = refValueField ? refValueField->IsVisible() : true;

    std::vector<FP_3DMODEL> refModels = refFP->Models();

    mtTool->CheckRACompatibility( refArea->m_zone );

    ruleData->m_compatMap[targetArea].m_doCopy = true;
    ruleData->m_options.m_copyPlacement = true;

    int result = mtTool->RepeatLayout( TOOL_EVENT(), refArea->m_zone );

    BOOST_CHECK( result >= 0 );

    PCB_FIELD* targetValueField = targetFP->GetField( FIELD_T::VALUE );

    if( targetValueField && refValueField )
    {
        BOOST_CHECK_EQUAL( targetValueField->IsVisible(), refValueVisible );
        BOOST_TEST_MESSAGE( wxString::Format( "Value field visibility: ref=%d, target=%d",
                                              refValueVisible, targetValueField->IsVisible() ) );
    }

    BOOST_CHECK_EQUAL( targetFP->Models().size(), refModels.size() );

    if( !refModels.empty() )
    {
        BOOST_TEST_MESSAGE( wxString::Format( "3D models: ref=%d, target=%d",
                                              static_cast<int>( refModels.size() ),
                                              static_cast<int>( targetFP->Models().size() ) ) );
    }
}


/**
 * Test that repeat layout does not remove vias from the reference area when a copper zone
 * has the same name as one of the rule areas (issue 21184).
 *
 * The bug occurred because enclosedByArea() matched zones by name, and when a copper fill zone
 * shared a name with a rule area, items enclosed by either zone could be incorrectly affected.
 */
BOOST_FIXTURE_TEST_CASE( RepeatLayoutDoesNotRemoveReferenceVias, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue21184/issue21184", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->FindExistingRuleAreas();

    auto ruleData = mtTool->GetData();

    BOOST_TEST_MESSAGE( wxString::Format( "Found %d rule areas",
                                          static_cast<int>( ruleData->m_areas.size() ) ) );

    BOOST_CHECK_EQUAL( ruleData->m_areas.size(), 2 );

    if( ruleData->m_areas.size() < 2 )
        return;

    RULE_AREA* refArea = nullptr;
    RULE_AREA* targetArea = nullptr;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_ruleName == wxT( "Test1" ) )
            refArea = &ra;
        else if( ra.m_ruleName == wxT( "Test2" ) )
            targetArea = &ra;
    }

    BOOST_REQUIRE( refArea != nullptr );
    BOOST_REQUIRE( targetArea != nullptr );

    int refViaCountBefore = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() == PCB_VIA_T )
        {
            PCB_VIA* via = static_cast<PCB_VIA*>( track );
            VECTOR2I viaPos = via->GetPosition();

            if( refArea->m_zone->Outline()->Contains( viaPos ) )
                refViaCountBefore++;
        }
    }

    BOOST_TEST_MESSAGE( wxString::Format( "Reference area vias before repeat: %d", refViaCountBefore ) );
    BOOST_CHECK( refViaCountBefore > 0 );

    mtTool->CheckRACompatibility( refArea->m_zone );

    ruleData->m_compatMap[targetArea].m_doCopy = true;
    ruleData->m_options.m_copyPlacement = true;
    ruleData->m_options.m_copyRouting = true;

    int result = mtTool->RepeatLayout( TOOL_EVENT(), refArea->m_zone );

    BOOST_CHECK( result >= 0 );

    int refViaCountAfter = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() == PCB_VIA_T )
        {
            PCB_VIA* via = static_cast<PCB_VIA*>( track );
            VECTOR2I viaPos = via->GetPosition();

            if( refArea->m_zone->Outline()->Contains( viaPos ) )
                refViaCountAfter++;
        }
    }

    BOOST_TEST_MESSAGE( wxString::Format( "Reference area vias after repeat: %d", refViaCountAfter ) );

    BOOST_CHECK_EQUAL( refViaCountAfter, refViaCountBefore );
}


/**
 * Test that "copy other items" only copies zones whose full layer sets are inside both
 * source and target rule area layer sets (issue 22983).
 */
BOOST_FIXTURE_TEST_CASE( RepeatLayoutRespectsZoneLayerSetsForOtherItems, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22983/issue22983", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->FindExistingRuleAreas();

    RULE_AREA* sourceA = findRuleAreaByPlacementGroup( mtTool, wxT( "SourceA" ) );
    RULE_AREA* destA = findRuleAreaByPlacementGroup( mtTool, wxT( "DestA" ) );
    RULE_AREA* sourceB = findRuleAreaByPlacementGroup( mtTool, wxT( "SourceB" ) );
    RULE_AREA* destB = findRuleAreaByPlacementGroup( mtTool, wxT( "DestB" ) );

    BOOST_REQUIRE( sourceA != nullptr );
    BOOST_REQUIRE( destA != nullptr );
    BOOST_REQUIRE( sourceB != nullptr );
    BOOST_REQUIRE( destB != nullptr );

    BOOST_CHECK_EQUAL( countZonesByNameInRuleArea( m_board.get(), wxT( "MultilayerZoneFrontAndOne" ), *sourceA ), 1 );
    BOOST_CHECK_EQUAL( countZonesByNameInRuleArea( m_board.get(), wxT( "MultilayerZoneFrontAndOne" ), *destA ), 0 );
    BOOST_CHECK_EQUAL(
            countZonesByNameInRuleArea( m_board.get(), wxT( "MultilayerZoneSourceBLayerMismatch" ), *sourceB ), 1 );
    BOOST_CHECK_EQUAL( countZonesByNameInRuleArea( m_board.get(), wxT( "MultilayerZoneSourceBLayerMismatch" ), *destB ),
                       0 );
    BOOST_CHECK_EQUAL( countZonesByNameInRuleArea( m_board.get(), wxT( "BottomZoneDontCopyMe" ), *sourceB ), 1 );
    BOOST_CHECK_EQUAL( countZonesByNameInRuleArea( m_board.get(), wxT( "BottomZoneDontCopyMe" ), *destB ), 0 );

    REPEAT_LAYOUT_OPTIONS options;
    options.m_copyPlacement = false;
    options.m_copyRouting = false;
    options.m_copyOtherItems = true;
    options.m_includeLockedItems = true;

    int copyAStatus = mtTool->RepeatLayout( TOOL_EVENT(), *sourceA, *destA, options );
    BOOST_REQUIRE( copyAStatus >= 0 );

    int copyBStatus = mtTool->RepeatLayout( TOOL_EVENT(), *sourceB, *destB, options );
    BOOST_REQUIRE( copyBStatus >= 0 );

    // SourceA and DestA both include F.Cu+B.Cu, so this multilayer zone should copy.
    // The copy is renamed for uniqueness (issue 23131), so match the base name as a prefix.
    BOOST_CHECK_EQUAL( countZonesByNamePrefixInRuleArea( m_board.get(), wxT( "MultilayerZoneFrontAndOne" ), *destA ),
                       1 );

    // SourceB only includes F.Cu, so this F.Cu+B.Cu zone should not copy to DestB.
    BOOST_CHECK_EQUAL( countZonesByNameInRuleArea( m_board.get(), wxT( "MultilayerZoneSourceBLayerMismatch" ), *destB ),
                       0 );

    // SourceB excludes B.Cu, so this B.Cu-only zone should not copy either.
    BOOST_CHECK_EQUAL( countZonesByNameInRuleArea( m_board.get(), wxT( "BottomZoneDontCopyMe" ), *destB ), 0 );
}


/**
 * Test that topology matching works correctly with dotted reference designators
 * used in multi-channel designs (issue 20058).
 *
 * Reference designators like TRIM_1.1 and TRIM_2.1 should be considered the same
 * kind because they share the base prefix "TRIM_".
 */
BOOST_FIXTURE_TEST_CASE( TopologyMatchDottedRefDes, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;
    using TMATCH::COMPONENT;

    // Create two connection graphs with components that have dotted reference designators
    auto cgRef = std::make_unique<CONNECTION_GRAPH>();
    auto cgTarget = std::make_unique<CONNECTION_GRAPH>();

    // Create mock footprints with the same FPID
    LIB_ID fpid( wxT( "Package_SO" ), wxT( "SOIC-8_3.9x4.9mm_P1.27mm" ) );

    // Create reference footprint TRIM_1.1 and target footprint TRIM_2.1
    FOOTPRINT fpRef( nullptr );
    fpRef.SetFPID( fpid );
    fpRef.SetReference( wxT( "TRIM_1.1" ) );

    FOOTPRINT fpTarget( nullptr );
    fpTarget.SetFPID( fpid );
    fpTarget.SetReference( wxT( "TRIM_2.1" ) );

    // Create matching pad structures
    PAD padRef1( &fpRef );
    padRef1.SetNumber( wxT( "1" ) );
    padRef1.SetNetCode( 1 );
    fpRef.Add( &padRef1 );

    PAD padRef2( &fpRef );
    padRef2.SetNumber( wxT( "2" ) );
    padRef2.SetNetCode( 2 );
    fpRef.Add( &padRef2 );

    PAD padTarget1( &fpTarget );
    padTarget1.SetNumber( wxT( "1" ) );
    padTarget1.SetNetCode( 3 );
    fpTarget.Add( &padTarget1 );

    PAD padTarget2( &fpTarget );
    padTarget2.SetNumber( wxT( "2" ) );
    padTarget2.SetNetCode( 4 );
    fpTarget.Add( &padTarget2 );

    // Build connection graphs
    cgRef->AddFootprint( &fpRef, VECTOR2I( 0, 0 ) );
    cgTarget->AddFootprint( &fpTarget, VECTOR2I( 0, 0 ) );

    cgRef->BuildConnectivity();
    cgTarget->BuildConnectivity();

    // Check that the components are considered the same kind
    BOOST_CHECK_EQUAL( cgRef->Components().size(), 1 );
    BOOST_CHECK_EQUAL( cgTarget->Components().size(), 1 );

    COMPONENT* cmpRef = cgRef->Components()[0];
    COMPONENT* cmpTarget = cgTarget->Components()[0];

    bool sameKind = cmpRef->IsSameKind( *cmpTarget );

    BOOST_TEST_MESSAGE( wxString::Format( "TRIM_1.1 and TRIM_2.1 IsSameKind: %d", sameKind ? 1 : 0 ) );
    BOOST_CHECK( sameKind );

    // Test topology matching
    TMATCH::COMPONENT_MATCHES result;
    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;
    bool status = cgRef->FindIsomorphism( cgTarget.get(), result, details );

    BOOST_TEST_MESSAGE( wxString::Format( "Topology match result: %d", status ? 1 : 0 ) );

    if( !status && !details.empty() )
    {
        for( const auto& reason : details )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "Mismatch: %s <-> %s: %s",
                                                  reason.m_reference, reason.m_candidate, reason.m_reason ) );
        }
    }

    BOOST_CHECK( status );
    BOOST_CHECK( details.empty() );

    // Cleanup: remove pads before footprints go out of scope
    fpRef.Pads().clear();
    fpTarget.Pads().clear();
}


/**
 * A design block created from an un-annotated footprint stores the placeholder reference
 * REF**. Applying its layout to an annotated destination footprint must still match on
 * footprint ID and topology; the placeholder reference must act as a wildcard rather than
 * being compared literally against the destination prefix (issue 24585).
 */
BOOST_FIXTURE_TEST_CASE( TopologyMatchUnannotatedReference, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;
    using TMATCH::COMPONENT;

    auto cgRef = std::make_unique<CONNECTION_GRAPH>();
    auto cgTarget = std::make_unique<CONNECTION_GRAPH>();

    LIB_ID fpid( wxT( "_BugFpLib" ), wxT( "SW_Hotswap" ) );

    // Reference footprint as stored in the design block: never annotated, so it keeps the
    // default REF** placeholder.
    FOOTPRINT fpRef( nullptr );
    fpRef.SetFPID( fpid );
    fpRef.SetReference( wxT( "REF**" ) );

    // Destination footprint placed and annotated on the board.
    FOOTPRINT fpTarget( nullptr );
    fpTarget.SetFPID( fpid );
    fpTarget.SetReference( wxT( "SW1" ) );

    PAD padRef1( &fpRef );
    padRef1.SetNumber( wxT( "1" ) );
    padRef1.SetNetCode( 1 );
    fpRef.Add( &padRef1 );

    PAD padRef2( &fpRef );
    padRef2.SetNumber( wxT( "2" ) );
    padRef2.SetNetCode( 2 );
    fpRef.Add( &padRef2 );

    PAD padTarget1( &fpTarget );
    padTarget1.SetNumber( wxT( "1" ) );
    padTarget1.SetNetCode( 3 );
    fpTarget.Add( &padTarget1 );

    PAD padTarget2( &fpTarget );
    padTarget2.SetNumber( wxT( "2" ) );
    padTarget2.SetNetCode( 4 );
    fpTarget.Add( &padTarget2 );

    cgRef->AddFootprint( &fpRef, VECTOR2I( 0, 0 ) );
    cgTarget->AddFootprint( &fpTarget, VECTOR2I( 0, 0 ) );

    cgRef->BuildConnectivity();
    cgTarget->BuildConnectivity();

    BOOST_CHECK_EQUAL( cgRef->Components().size(), 1 );
    BOOST_CHECK_EQUAL( cgTarget->Components().size(), 1 );

    COMPONENT* cmpRef = cgRef->Components()[0];
    COMPONENT* cmpTarget = cgTarget->Components()[0];

    BOOST_CHECK_MESSAGE( cmpRef->IsSameKind( *cmpTarget ),
                         "REF** placeholder must be the same kind as an annotated footprint "
                         "with matching FPID (issue 24585)" );

    TMATCH::COMPONENT_MATCHES result;
    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;
    bool status = cgRef->FindIsomorphism( cgTarget.get(), result, details );

    if( !status )
    {
        for( const auto& reason : details )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "Mismatch: %s <-> %s: %s",
                                                  reason.m_reference, reason.m_candidate, reason.m_reason ) );
        }
    }

    BOOST_CHECK_MESSAGE( status,
                         "Design block layout with an un-annotated REF** footprint must match "
                         "an annotated destination (issue 24585)" );
    BOOST_CHECK( details.empty() );

    fpRef.Pads().clear();
    fpTarget.Pads().clear();
}


/**
 * The placeholder wildcard introduced for issue 24585 must stay narrow. Annotated footprints
 * with unrelated prefixes must keep the prefix check, and the placeholder wildcard must not
 * bypass the footprint-ID requirement.
 */
BOOST_FIXTURE_TEST_CASE( TopologyMatchAnnotatedReferencesKeepPrefixCheck, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::COMPONENT;

    LIB_ID fpid( wxT( "_BugFpLib" ), wxT( "SW_Hotswap" ) );
    LIB_ID otherFpid( wxT( "_BugFpLib" ), wxT( "R_0402" ) );

    FOOTPRINT fpTarget( nullptr );
    fpTarget.SetFPID( fpid );
    fpTarget.SetReference( wxT( "SW1" ) );
    COMPONENT cmpTarget( fpTarget.GetReference(), &fpTarget );

    // Unrelated annotated prefixes with the same FPID must not match.
    FOOTPRINT fpUnrelated( nullptr );
    fpUnrelated.SetFPID( fpid );
    fpUnrelated.SetReference( wxT( "U1A" ) );
    COMPONENT cmpUnrelated( fpUnrelated.GetReference(), &fpUnrelated );

    BOOST_CHECK_MESSAGE( !cmpUnrelated.IsSameKind( cmpTarget ),
                         "Two annotated footprints with unrelated prefixes must not match even "
                         "with the same FPID (issue 24585)" );

    // The placeholder wildcard must not bypass the footprint-ID requirement.
    FOOTPRINT fpPlaceholder( nullptr );
    fpPlaceholder.SetFPID( otherFpid );
    fpPlaceholder.SetReference( wxT( "REF**" ) );
    COMPONENT cmpPlaceholder( fpPlaceholder.GetReference(), &fpPlaceholder );

    BOOST_CHECK_MESSAGE( !cmpPlaceholder.IsSameKind( cmpTarget ),
                         "A REF** placeholder must not match a target with a different FPID "
                         "(issue 24585)" );
}


/**
 * Test that GeneratePotentialRuleAreas includes components from child sheets
 * when generating rule areas for a parent sheet (issue 20016).
 *
 * The vme-wren board has hierarchical sheets like /io_drivers_fp/bank0/ which
 * contains child sheets /io_drivers_fp/bank0/io01/ through io78/. The parent
 * sheet's rule area should include all components from child sheets.
 */
BOOST_FIXTURE_TEST_CASE( GenerateRuleAreasIncludesChildSheets, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "vme-wren", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    auto ruleData = mtTool->GetData();

    RULE_AREA* leafArea = nullptr;
    RULE_AREA* midArea = nullptr;
    RULE_AREA* topArea = nullptr;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_sheetPath == wxT( "/io_drivers_fp/bank0/io01/" ) )
            leafArea = &ra;
        else if( ra.m_sheetPath == wxT( "/io_drivers_fp/bank0/" ) )
            midArea = &ra;
        else if( ra.m_sheetPath == wxT( "/io_drivers_fp/" ) )
            topArea = &ra;
    }

    BOOST_REQUIRE( leafArea != nullptr );
    BOOST_REQUIRE( midArea != nullptr );
    BOOST_REQUIRE( topArea != nullptr );

    BOOST_TEST_MESSAGE( wxString::Format( "Leaf /io_drivers_fp/bank0/io01/ components: %d",
                                          static_cast<int>( leafArea->m_components.size() ) ) );
    BOOST_TEST_MESSAGE( wxString::Format( "Mid /io_drivers_fp/bank0/ components: %d",
                                          static_cast<int>( midArea->m_components.size() ) ) );
    BOOST_TEST_MESSAGE( wxString::Format( "Top /io_drivers_fp/ components: %d",
                                          static_cast<int>( topArea->m_components.size() ) ) );

    // Leaf sheet has 31 direct components and no children
    BOOST_CHECK_EQUAL( leafArea->m_components.size(), 31 );

    // Mid-level sheet has 7 direct + 4 child sheets * 31 each = 131
    BOOST_CHECK_EQUAL( midArea->m_components.size(), 131 );

    // Top-level sheet has 3 direct + 4 banks * 131 each = 527
    BOOST_CHECK_EQUAL( topArea->m_components.size(), 527 );

    // Mid-level components must be a superset of leaf components
    for( FOOTPRINT* fp : leafArea->m_components )
        BOOST_CHECK( midArea->m_components.count( fp ) > 0 );

    // Top-level components must be a superset of mid-level components
    for( FOOTPRINT* fp : midArea->m_components )
        BOOST_CHECK( topArea->m_components.count( fp ) > 0 );
}


/**
 * Test that FindIsomorphism respects cancellation and reports progress
 * through the ISOMORPHISM_PARAMS interface.
 */
BOOST_FIXTURE_TEST_CASE( FindIsomorphismCancellation, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    KI_TEST::LoadBoard( m_settingsManager, "vme-wren", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    auto ruleData = mtTool->GetData();

    ruleData->m_replaceExisting = true;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_sheetName == wxT( "io_driver.kicad_sch" ) )
            ra.m_generateEnabled = true;
    }

    TOOL_EVENT dummyEvent;
    mtTool->AutogenerateRuleAreas( dummyEvent );
    mtTool->FindExistingRuleAreas();

    RULE_AREA* refArea = findRuleAreaByPartialName( mtTool, wxT( "io_drivers_fp/bank3/io78/" ) );
    RULE_AREA* targetArea = findRuleAreaByPartialName( mtTool, wxT( "io_drivers_fp/bank2/io78/" ) );

    BOOST_REQUIRE( refArea != nullptr );
    BOOST_REQUIRE( targetArea != nullptr );

    auto cgRef = CONNECTION_GRAPH::BuildFromFootprintSet( refArea->m_components,
                                                          targetArea->m_components );
    auto cgTarget = CONNECTION_GRAPH::BuildFromFootprintSet( targetArea->m_components,
                                                              refArea->m_components );

    // Pre-cancelled: should return false immediately with empty result
    {
        std::atomic<bool> cancelled( true );
        std::atomic<int>  matched( 0 );
        std::atomic<int>  total( 0 );

        TMATCH::ISOMORPHISM_PARAMS params;
        params.m_cancelled = &cancelled;
        params.m_matchedComponents = &matched;
        params.m_totalComponents = &total;

        TMATCH::COMPONENT_MATCHES result;
        std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;

        bool status = cgRef->FindIsomorphism( cgTarget.get(), result, details, params );

        BOOST_CHECK( !status );
        BOOST_CHECK( result.empty() );

        BOOST_TEST_MESSAGE( "Pre-cancelled FindIsomorphism correctly returned false" );
    }

    // Normal run with progress reporting
    {
        std::atomic<bool> cancelled( false );
        std::atomic<int>  matched( 0 );
        std::atomic<int>  total( 0 );

        TMATCH::ISOMORPHISM_PARAMS params;
        params.m_cancelled = &cancelled;
        params.m_matchedComponents = &matched;
        params.m_totalComponents = &total;

        TMATCH::COMPONENT_MATCHES result;
        std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;

        bool status = cgRef->FindIsomorphism( cgTarget.get(), result, details, params );

        BOOST_CHECK( status );

        int finalMatched = matched.load();
        int finalTotal = total.load();

        BOOST_TEST_MESSAGE( wxString::Format( "Progress: matched=%d, total=%d", finalMatched, finalTotal ) );

        BOOST_CHECK( finalTotal > 0 );
        BOOST_CHECK_EQUAL( finalMatched, finalTotal );
    }

    // Sanity check: same graphs without params still succeed
    {
        TMATCH::COMPONENT_MATCHES result;
        std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;

        bool status = cgRef->FindIsomorphism( cgTarget.get(), result, details );

        BOOST_CHECK( status );
        BOOST_CHECK( !result.empty() );

        BOOST_TEST_MESSAGE( "Default params FindIsomorphism still succeeds" );
    }
}


/**
 * Test that topology matching succeeds when hierarchical pins are connected directly
 * to global nets (issue 21739).
 *
 * When address-select pins (AD0, AD2) are tied directly to GND or +3V3 in the parent
 * schematic, those pads end up on a global net that also includes power-supply and
 * pull-up pads from other components in the channel.  Without the fix this creates
 * different intra-channel connection counts between channels, producing a false
 * topology-mismatch error.
 */
BOOST_FIXTURE_TEST_CASE( TopoMatchGlobalNetHierarchicalPins, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    KI_TEST::LoadBoard( m_settingsManager, "issue21739/topology_mismatch", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->FindExistingRuleAreas();

    auto ruleData = mtTool->GetData();

    BOOST_TEST_MESSAGE( wxString::Format( "Found %d rule areas",
                                          static_cast<int>( ruleData->m_areas.size() ) ) );

    BOOST_REQUIRE( ruleData->m_areas.size() >= 2 );

    RULE_AREA* ch0Area = nullptr;
    RULE_AREA* ch1Area = nullptr;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( !ra.m_zone )
            continue;

        wxString source = ra.m_zone->GetPlacementAreaSource();

        if( source == wxT( "/i2c_thingy_ch0/" ) )
            ch0Area = &ra;
        else if( source == wxT( "/i2c_thingy_ch1/" ) )
            ch1Area = &ra;
    }

    BOOST_REQUIRE_MESSAGE( ch0Area != nullptr, "Could not find i2c_thingy_ch0 rule area" );
    BOOST_REQUIRE_MESSAGE( ch1Area != nullptr, "Could not find i2c_thingy_ch1 rule area" );

    BOOST_TEST_MESSAGE( wxString::Format( "ch0 components: %d, ch1 components: %d",
                                          static_cast<int>( ch0Area->m_components.size() ),
                                          static_cast<int>( ch1Area->m_components.size() ) ) );

    BOOST_CHECK_EQUAL( ch0Area->m_components.size(), ch1Area->m_components.size() );

    auto cgRef = CONNECTION_GRAPH::BuildFromFootprintSet( ch0Area->m_components,
                                                          ch1Area->m_components );
    auto cgTarget = CONNECTION_GRAPH::BuildFromFootprintSet( ch1Area->m_components,
                                                              ch0Area->m_components );

    TMATCH::COMPONENT_MATCHES result;
    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;
    bool status = cgRef->FindIsomorphism( cgTarget.get(), result, details );

    if( !status )
    {
        for( const auto& reason : details )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "Mismatch: %s <-> %s: %s",
                                                  reason.m_reference, reason.m_candidate,
                                                  reason.m_reason ) );
        }
    }

    BOOST_CHECK_MESSAGE( status,
                         "Topology match failed for channels with hierarchical pins "
                         "tied to global nets (issue 21739)" );
}


/**
 * A design block's daisy-chain output net feeds the target instance's inputs, so it appears in
 * both footprint sets with one pad on the reference side and several on the target side.  It must
 * not be excluded as a global rail; doing so asymmetrically broke the isomorphism and reported
 * "No compatible component found in the target area."  Regression test for that case.
 */
BOOST_FIXTURE_TEST_CASE( TopoMatchBoundarySignalNetNotExcluded, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    std::unique_ptr<BOARD> board = std::make_unique<BOARD>();

    // The board forces consecutive net codes, so register by name and use the assigned code.
    auto addNet = [&]( const wxString& aName ) -> int
    {
        NETINFO_ITEM* net = new NETINFO_ITEM( board.get(), aName );
        board->Add( net );
        return net->GetNetCode();
    };

    const int netGnd = addNet( wxT( "GND" ) );
    const int netVcc = addNet( wxT( "+5VP" ) );
    const int netChainInRef = addNet( wxT( "Net-(D-RefChainIn)" ) );
    const int netBridge = addNet( wxT( "Net-(D38-DOUT)" ) );  // reference output AND target input
    const int netChainOutTgt = addNet( wxT( "Net-(D43-DOUT)" ) );
    const int netD2Dout = addNet( wxT( "unconnected-(D2-DOUT)" ) );
    const int netD3Dout = addNet( wxT( "unconnected-(D3-DOUT)" ) );
    const int netD5Dout = addNet( wxT( "unconnected-(D5-DOUT)" ) );
    const int netD6Dout = addNet( wxT( "unconnected-(D6-DOUT)" ) );

    LIB_ID ledId( wxT( "TestLib" ), wxT( "WS2812" ) );

    // Four-pad addressable LED: pad 1 = DOUT, pad 2 = GND, pad 3 = DIN, pad 4 = VCC.
    auto makeLed =
            [&]( const wxString& aRef, int aDout, int aDin ) -> FOOTPRINT*
            {
                FOOTPRINT* fp = new FOOTPRINT( board.get() );
                fp->SetFPID( ledId );
                fp->SetReference( aRef );
                board->Add( fp );

                auto addPad =
                        [&]( const wxString& aNumber, int aNetCode )
                        {
                            PAD* pad = new PAD( fp );
                            pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
                            pad->SetNumber( aNumber );
                            pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
                            pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1 ),
                                                                          pcbIUScale.mmToIU( 1 ) ) );
                            pad->SetLayerSet( LSET( { F_Cu } ) );
                            pad->SetNetCode( aNetCode );
                            fp->Add( pad );
                        };

                addPad( wxT( "1" ), aDout );
                addPad( wxT( "2" ), netGnd );
                addPad( wxT( "3" ), aDin );
                addPad( wxT( "4" ), netVcc );

                return fp;
            };

    // Reference area (design block source instance): three LEDs share the DIN rail; only the
    // representative LED drives the chain output (the bridge net), the other two are unconnected.
    std::set<FOOTPRINT*> refFps;
    refFps.insert( makeLed( wxT( "D1" ), netBridge, netChainInRef ) );
    refFps.insert( makeLed( wxT( "D2" ), netD2Dout, netChainInRef ) );
    refFps.insert( makeLed( wxT( "D3" ), netD3Dout, netChainInRef ) );

    // Target area (downstream instance): the three LEDs' DIN rail IS the bridge net coming from
    // the design block source, and the representative LED drives a fresh chain output.
    std::set<FOOTPRINT*> tgtFps;
    tgtFps.insert( makeLed( wxT( "D4" ), netChainOutTgt, netBridge ) );
    tgtFps.insert( makeLed( wxT( "D5" ), netD5Dout, netBridge ) );
    tgtFps.insert( makeLed( wxT( "D6" ), netD6Dout, netBridge ) );

    auto cgRef = CONNECTION_GRAPH::BuildFromFootprintSet( refFps, tgtFps );
    auto cgTarget = CONNECTION_GRAPH::BuildFromFootprintSet( tgtFps, refFps );

    TMATCH::COMPONENT_MATCHES result;
    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;
    bool status = cgRef->FindIsomorphism( cgTarget.get(), result, details );

    if( !status )
    {
        for( const auto& reason : details )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "Mismatch: %s <-> %s: %s",
                                                  reason.m_reference, reason.m_candidate,
                                                  reason.m_reason ) );
        }
    }

    BOOST_CHECK_MESSAGE( status,
                         "Topology match failed because the design-block boundary signal net "
                         "was misclassified as a global rail and excluded asymmetrically" );
    BOOST_CHECK_EQUAL( result.size(), refFps.size() );
}


/**
 * A part given a new footprint after its design block was saved still has candidates to pair
 * with, so only the footprint counts show that no match exists. The search used to hit its
 * iteration limit and report a timeout instead of naming the part.
 */
BOOST_FIXTURE_TEST_CASE( TopoMatchReportsRefootprintedPart, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    std::unique_ptr<BOARD> board = std::make_unique<BOARD>();

    auto addNet = [&]( const wxString& aName ) -> int
    {
        NETINFO_ITEM* net = new NETINFO_ITEM( board.get(), aName );
        board->Add( net );
        return net->GetNetCode();
    };

    const int netGnd = addNet( wxT( "GND" ) );
    const int netVcc = addNet( wxT( "+3V3" ) );

    const LIB_ID cap0201( wxT( "Capacitor_SMD" ), wxT( "C_0201_0603Metric" ) );
    const LIB_ID cap0402( wxT( "Capacitor_SMD" ), wxT( "C_0402_1005Metric" ) );

    auto makeCap = [&]( const wxString& aRef, const LIB_ID& aFpId ) -> FOOTPRINT*
    {
        FOOTPRINT* fp = new FOOTPRINT( board.get() );
        fp->SetFPID( aFpId );
        fp->SetReference( aRef );
        board->Add( fp );

        for( const wxString& padNumber : { wxString( wxT( "1" ) ), wxString( wxT( "2" ) ) } )
        {
            PAD* pad = new PAD( fp );
            pad->SetNumber( padNumber );
            pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::RECTANGLE );
            pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 0.3 ), pcbIUScale.mmToIU( 0.3 ) ) );
            pad->SetLayerSet( LSET( { F_Cu } ) );
            pad->SetNetCode( padNumber == wxT( "1" ) ? netVcc : netGnd );
            fp->Add( pad );
        }

        return fp;
    };

    // Identical decoupling capacitors give the search more arrangements than it is allowed to
    // try. That is what turned this into a timeout.
    std::set<FOOTPRINT*> blockFps;
    std::set<FOOTPRINT*> groupFps;

    for( int i = 0; i < 8; i++ )
    {
        blockFps.insert( makeCap( wxString::Format( wxT( "C%d" ), 600 + i ), cap0201 ) );
        groupFps.insert( makeCap( wxString::Format( wxT( "C%d" ), 600 + i ), cap0201 ) );
    }

    blockFps.insert( makeCap( wxT( "C619" ), cap0201 ) );
    groupFps.insert( makeCap( wxT( "C619" ), cap0402 ) );

    auto cgRef = CONNECTION_GRAPH::BuildFromFootprintSet( blockFps, groupFps );
    auto cgTarget = CONNECTION_GRAPH::BuildFromFootprintSet( groupFps, blockFps );

    TMATCH::COMPONENT_MATCHES                     result;
    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;

    BOOST_CHECK( !cgRef->FindIsomorphism( cgTarget.get(), result, details ) );
    BOOST_REQUIRE( !details.empty() );

    for( const auto& reason : details )
    {
        BOOST_TEST_MESSAGE( wxString::Format( "Mismatch: %s <-> %s: %s", reason.m_reference, reason.m_candidate,
                                              reason.m_reason ) );
    }

    BOOST_CHECK_EQUAL( details.front().m_reference, wxString( wxT( "C619" ) ) );
    BOOST_CHECK_EQUAL( details.front().m_candidate, wxString( wxT( "C619" ) ) );
}


/**
 * Apply Design Block Layout must copy silkscreen graphics that are not associated with any
 * footprint from the design block source to the destination group (issue 24372).
 *
 * The bug was that copyRuleAreaContents filtered "other items" by the rule area zone's
 * LayerSet, but the synthetic rule area zones created for the design block / group placement
 * flow always use LSET::AllCuMask(). That filter rejected silkscreen, fab and user-layer
 * graphics even though they were explicitly enumerated in m_designBlockItems.
 */
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutCopiesSilkscreen, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    // Net for the single connection between the two footprints in each block.
    NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), wxT( "NET1" ), 1 );
    m_board->Add( net );

    auto makeFootprint =
            [&]( const wxString& aRef, const VECTOR2I& aPos ) -> FOOTPRINT*
            {
                FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
                fp->SetFPID( LIB_ID( wxT( "TestLib" ), wxT( "R" ) ) );
                fp->SetReference( aRef );
                fp->SetPosition( aPos );

                PAD* pad = new PAD( fp );
                pad->SetNumber( wxT( "1" ) );
                pad->SetNet( net );
                pad->SetPosition( aPos );
                pad->SetSize( F_Cu,
                              VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
                pad->SetLayerSet( LSET( { F_Cu } ) );
                fp->Add( pad );

                m_board->Add( fp );
                return fp;
            };

    // Source: a "design block" with two matched footprints, a silkscreen rectangle,
    // and a track that is not associated with any pad.
    FOOTPRINT* refFp1 = makeFootprint( wxT( "R1" ),
                                       VECTOR2I( pcbIUScale.mmToIU( 0 ), pcbIUScale.mmToIU( 0 ) ) );
    FOOTPRINT* refFp2 = makeFootprint( wxT( "R2" ),
                                       VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 0 ) ) );

    PCB_SHAPE* silkRect = new PCB_SHAPE( m_board.get(), SHAPE_T::RECTANGLE );
    silkRect->SetStart( VECTOR2I( pcbIUScale.mmToIU( -2 ), pcbIUScale.mmToIU( -2 ) ) );
    silkRect->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 12 ), pcbIUScale.mmToIU( 2 ) ) );
    silkRect->SetLayer( F_SilkS );
    silkRect->SetStroke( STROKE_PARAMS( pcbIUScale.mmToIU( 0.15 ), LINE_STYLE::SOLID ) );
    m_board->Add( silkRect );

    NETINFO_ITEM* unmappedNet = new NETINFO_ITEM( m_board.get(), wxT( "BLOCK_ONLY" ), 2 );
    m_board->Add( unmappedNet );

    PCB_TRACK* unmappedTrack = new PCB_TRACK( m_board.get() );
    unmappedTrack->SetLayer( F_Cu );
    unmappedTrack->SetWidth( pcbIUScale.mmToIU( 0.25 ) );
    unmappedTrack->SetStart( VECTOR2I( pcbIUScale.mmToIU( 4 ), pcbIUScale.mmToIU( 2 ) ) );
    unmappedTrack->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 6 ), pcbIUScale.mmToIU( 2 ) ) );
    unmappedTrack->SetNet( unmappedNet );
    m_board->Add( unmappedTrack );

    NETINFO_ITEM* retainedNet = new NETINFO_ITEM( m_board.get(), wxT( "BOARD_NET" ), 3 );
    m_board->Add( retainedNet );

    PCB_TRACK* retainedTrack = static_cast<PCB_TRACK*>( unmappedTrack->Duplicate( false ) );
    retainedTrack->Move( VECTOR2I( 0, pcbIUScale.mmToIU( -4 ) ) );
    retainedTrack->SetNet( retainedNet );
    m_board->Add( retainedTrack );

    // Destination: a group containing the matched pair so RepeatLayout can find a parent group.
    FOOTPRINT* destFp1 = makeFootprint( wxT( "R3" ),
                                        VECTOR2I( pcbIUScale.mmToIU( 50 ), pcbIUScale.mmToIU( 50 ) ) );
    FOOTPRINT* destFp2 = makeFootprint( wxT( "R4" ),
                                        VECTOR2I( pcbIUScale.mmToIU( 60 ), pcbIUScale.mmToIU( 50 ) ) );

    PCB_GROUP* destGroup = new PCB_GROUP( m_board.get() );
    destGroup->SetName( wxT( "design-block-dest" ) );
    destGroup->AddItem( destFp1 );
    destGroup->AddItem( destFp2 );
    m_board->Add( destGroup );

    // Unrelated silkscreen drawing inside the destination bounding box but not part of the
    // destination group. Apply Design Block Layout must not delete or claim this item.
    PCB_SHAPE* unrelatedSilk = new PCB_SHAPE( m_board.get(), SHAPE_T::SEGMENT );
    unrelatedSilk->SetStart( VECTOR2I( pcbIUScale.mmToIU( 52 ), pcbIUScale.mmToIU( 52 ) ) );
    unrelatedSilk->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 58 ), pcbIUScale.mmToIU( 52 ) ) );
    unrelatedSilk->SetLayer( F_SilkS );
    unrelatedSilk->SetStroke( STROKE_PARAMS( pcbIUScale.mmToIU( 0.15 ), LINE_STYLE::SOLID ) );
    m_board->Add( unrelatedSilk );

    int silkBefore = 0;

    for( BOARD_ITEM* item : m_board->Drawings() )
    {
        if( item->Type() == PCB_SHAPE_T && item->GetLayer() == F_SilkS )
            silkBefore++;
    }

    BOOST_REQUIRE_EQUAL( silkBefore, 2 );

    RULE_AREA dbRA;
    dbRA.m_sourceType = PLACEMENT_SOURCE_T::DESIGN_BLOCK;
    dbRA.m_components.insert( refFp1 );
    dbRA.m_components.insert( refFp2 );
    dbRA.m_designBlockItems.insert( refFp1 );
    dbRA.m_designBlockItems.insert( refFp2 );
    dbRA.m_designBlockItems.insert( silkRect );
    dbRA.m_designBlockItems.insert( unmappedTrack );
    dbRA.m_designBlockItems.insert( retainedTrack );
    dbRA.m_temporaryNets.insert( unmappedNet );

    // The Apply Design Block flow uses a synthetic copper-only rule area zone. The destination
    // zone is a temporary zone never added to the board.
    dbRA.m_zone = new ZONE( m_board.get() );
    dbRA.m_zone->SetIsRuleArea( true );
    dbRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    dbRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
            BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( -5 ), pcbIUScale.mmToIU( -5 ) ),
                              VECTOR2I( pcbIUScale.mmToIU( 15 ), pcbIUScale.mmToIU( 5 ) ) ) ) );

    RULE_AREA destRA;
    destRA.m_sourceType = PLACEMENT_SOURCE_T::GROUP_PLACEMENT;
    destRA.m_components.insert( destFp1 );
    destRA.m_components.insert( destFp2 );

    destRA.m_zone = new ZONE( m_board.get() );
    destRA.m_zone->SetIsRuleArea( true );
    destRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    destRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
            BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( 45 ), pcbIUScale.mmToIU( 45 ) ),
                              VECTOR2I( pcbIUScale.mmToIU( 65 ), pcbIUScale.mmToIU( 55 ) ) ) ) );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = true,
                                   .m_connectedRoutingOnly = false,
                                   .m_copyPlacement = true,
                                   .m_copyOtherItems = true,
                                   .m_groupItems = false,
                                   .m_includeLockedItems = true };

    int result = mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts );
    BOOST_CHECK_MESSAGE( result >= 0, "RepeatLayout failed" );

    int copiedTracks = 0;
    int copiedUnmapped = 0;
    int copiedRetained = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track != unmappedTrack && track != retainedTrack )
        {
            copiedTracks++;
            copiedUnmapped += track->GetNetCode() == 0;
            copiedRetained += track->GetNetCode() == retainedNet->GetNetCode();
        }
    }

    BOOST_CHECK_EQUAL( copiedTracks, 2 );
    BOOST_CHECK_EQUAL( copiedUnmapped, 1 );
    BOOST_CHECK_EQUAL( copiedRetained, 1 );

    dbRA.m_designBlockItems.erase( unmappedTrack );
    dbRA.m_temporaryNets.clear();
    m_board->Remove( unmappedTrack );
    m_board->Remove( unmappedNet );
    delete unmappedTrack;
    delete unmappedNet;
    m_board->BuildConnectivity();

    BOOST_CHECK_GE( mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts ), 0 );

    delete dbRA.m_zone;
    delete destRA.m_zone;

    // Verify a third silkscreen shape (the duplicated rectangle) was added and grouped under
    // the destination group, that the unrelated silk segment was preserved, and that the
    // duplicated rectangle landed inside the destination region.
    int        silkAfter = 0;
    int        silkInGroup = 0;
    bool       unrelatedSurvived = false;
    PCB_SHAPE* copiedRect = nullptr;

    for( BOARD_ITEM* item : m_board->Drawings() )
    {
        if( item->Type() != PCB_SHAPE_T || item->GetLayer() != F_SilkS )
            continue;

        silkAfter++;

        if( item == unrelatedSilk )
            unrelatedSurvived = true;

        if( item->GetParentGroup() == destGroup )
        {
            silkInGroup++;

            PCB_SHAPE* shape = static_cast<PCB_SHAPE*>( item );

            if( shape->GetShape() == SHAPE_T::RECTANGLE )
                copiedRect = shape;
        }
    }

    BOOST_CHECK_MESSAGE( silkAfter == 3,
                         wxString::Format( "Expected 3 silkscreen shapes after Apply Design Block "
                                           "Layout (2 original + 1 copy), found %d (issue 24372)",
                                           silkAfter ) );
    BOOST_CHECK_MESSAGE( silkInGroup == 1,
                         wxString::Format( "Expected 1 silkscreen shape in destination group, "
                                           "found %d (issue 24372)",
                                           silkInGroup ) );
    BOOST_CHECK_MESSAGE( unrelatedSurvived,
                         "Unrelated silkscreen drawing outside the design block group was "
                         "deleted by Apply Design Block Layout (issue 24372)" );
    BOOST_REQUIRE( copiedRect != nullptr );

    // The copied rectangle should sit near the destination footprints (offset by ~50mm from
    // the source position), not at the original source location.
    BOOST_CHECK_GT( copiedRect->GetStart().x, pcbIUScale.mmToIU( 30 ) );
}


/**
 * Apply Design Block Layout must rotate each footprint field exactly once. The footprint already
 * carries the block rotation into its fields, so a second explicit rotate double-rotated the text.
 * Block placed at 45 deg, source fields at 10 deg, so the copies must land at 55 deg not 90 deg.
 */
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutRotatesFieldsOnce, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), wxT( "NET1" ), 1 );
    m_board->Add( net );

    auto makeFootprint = [&]( const wxString& aRef, const VECTOR2I& aPos ) -> FOOTPRINT*
    {
        FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
        fp->SetFPID( LIB_ID( wxT( "TestLib" ), wxT( "R" ) ) );
        fp->SetReference( aRef );
        fp->SetPosition( aPos );

        PAD* pad = new PAD( fp );
        pad->SetNumber( wxT( "1" ) );
        pad->SetNet( net );
        pad->SetPosition( aPos );
        pad->SetSize( F_Cu, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
        pad->SetLayerSet( LSET( { F_Cu } ) );
        fp->Add( pad );

        m_board->Add( fp );
        return fp;
    };

    const EDA_ANGLE sourceFieldAngle( 10.0, DEGREES_T );
    const EDA_ANGLE blockRotation( 45.0, DEGREES_T );

    // Source design block: two matched footprints at orientation 0 with their Value field tilted.
    FOOTPRINT* refFp1 = makeFootprint( wxT( "R1" ), VECTOR2I( pcbIUScale.mmToIU( 0 ), 0 ) );
    FOOTPRINT* refFp2 = makeFootprint( wxT( "R2" ), VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ) );

    for( FOOTPRINT* fp : { refFp1, refFp2 } )
        fp->GetField( FIELD_T::VALUE )->SetTextAngle( sourceFieldAngle );

    // Destination: matched pair placed at 45 deg so the block is applied with a 45 deg rotation.
    FOOTPRINT* destFp1 = makeFootprint( wxT( "R3" ), VECTOR2I( pcbIUScale.mmToIU( 50 ), pcbIUScale.mmToIU( 50 ) ) );
    FOOTPRINT* destFp2 = makeFootprint( wxT( "R4" ), VECTOR2I( pcbIUScale.mmToIU( 60 ), pcbIUScale.mmToIU( 50 ) ) );

    for( FOOTPRINT* fp : { destFp1, destFp2 } )
        fp->SetOrientation( blockRotation );

    PCB_GROUP* destGroup = new PCB_GROUP( m_board.get() );
    destGroup->SetName( wxT( "design-block-dest" ) );
    destGroup->AddItem( destFp1 );
    destGroup->AddItem( destFp2 );
    m_board->Add( destGroup );

    RULE_AREA dbRA;
    dbRA.m_sourceType = PLACEMENT_SOURCE_T::DESIGN_BLOCK;
    dbRA.m_components.insert( refFp1 );
    dbRA.m_components.insert( refFp2 );
    dbRA.m_designBlockItems.insert( refFp1 );
    dbRA.m_designBlockItems.insert( refFp2 );

    dbRA.m_zone = new ZONE( m_board.get() );
    dbRA.m_zone->SetIsRuleArea( true );
    dbRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    dbRA.m_zone->AddPolygon(
            KIGEOM::BoxToLineChain( BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( -5 ), pcbIUScale.mmToIU( -5 ) ),
                                                      VECTOR2I( pcbIUScale.mmToIU( 15 ), pcbIUScale.mmToIU( 5 ) ) ) ) );

    RULE_AREA destRA;
    destRA.m_sourceType = PLACEMENT_SOURCE_T::GROUP_PLACEMENT;
    destRA.m_components.insert( destFp1 );
    destRA.m_components.insert( destFp2 );

    destRA.m_zone = new ZONE( m_board.get() );
    destRA.m_zone->SetIsRuleArea( true );
    destRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    destRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
            BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( 45 ), pcbIUScale.mmToIU( 45 ) ),
                              VECTOR2I( pcbIUScale.mmToIU( 65 ), pcbIUScale.mmToIU( 55 ) ) ) ) );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = true,
                                   .m_connectedRoutingOnly = false,
                                   .m_copyPlacement = true,
                                   .m_copyOtherItems = true,
                                   .m_groupItems = false,
                                   .m_includeLockedItems = true };

    int result = mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts );
    BOOST_REQUIRE_MESSAGE( result >= 0, "RepeatLayout failed" );

    delete dbRA.m_zone;
    delete destRA.m_zone;

    // Each placed field must be rotated by the block rotation exactly once: 10 deg + 45 deg = 55 deg.
    // The double-rotation regression produced 90 deg.
    const double expected = ( sourceFieldAngle + blockRotation ).AsDegrees();

    for( FOOTPRINT* fp : { destFp1, destFp2 } )
    {
        PCB_FIELD* valueField = fp->GetField( FIELD_T::VALUE );
        BOOST_REQUIRE( valueField != nullptr );

        double actual = valueField->GetTextAngle().Normalize().AsDegrees();

        BOOST_CHECK_MESSAGE( std::abs( actual - expected ) < 1e-3,
                             wxString::Format( "Field on %s rotated to %.3f deg, expected %.3f deg "
                                               "(field double-rotation regression)",
                                               fp->GetReference(), actual, expected ) );
    }
}


/**
 * Apply Design Block Layout maps block footprints to their placed instances by symbol instance
 * UUID when the board's net topology no longer matches the block (issue: a board wire makes the
 * two non isomorphic, which used to abort with "No compatible component found in the target area").
 */
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutMatchesBySymbolPathWhenTopologyDiffers, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    // Nested is a sheet reused twice inside a repeated sheet, where both instances share the symbol UUID
    for( bool nested : { false, true } )
    {
        BOOST_TEST_CONTEXT( ( nested ? "nested sheet paths" : "flat symbol paths" ) )
        {
            m_board = std::make_unique<BOARD>();
            m_board->SetEnabledLayers( LSET::AllCuMask() );

            NETINFO_ITEM* shared = new NETINFO_ITEM( m_board.get(), wxT( "Net-(J1-Pin_1)" ) );
            m_board->Add( shared );

            auto makeFootprint =
                    [&]( const wxString& aRef, const VECTOR2I& aPos, const KIID_PATH& aPath,
                         NETINFO_ITEM* aNet ) -> FOOTPRINT*
                    {
                        FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
                        fp->SetFPID( LIB_ID( wxT( "TestLib" ), wxT( "Receptacle" ) ) );
                        fp->SetReference( aRef );
                        fp->SetPosition( aPos );

                        // Symbol instance path, the link between a block footprint and its placed instance
                        fp->SetPath( aPath );

                        PAD* pad = new PAD( fp );
                        pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
                        pad->SetNumber( wxT( "1" ) );
                        pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
                        pad->SetPosition( aPos );
                        pad->SetSize( PADSTACK::ALL_LAYERS,
                                      VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
                        pad->SetLayerSet( LSET( { F_Cu } ) );

                        if( aNet )
                            pad->SetNet( aNet );

                        fp->Add( pad );
                        m_board->Add( fp );
                        return fp;
                    };

            const KIID refSheet, destSheet, innerA, innerB, symA;
            const KIID symB = nested ? symA : KIID();

            auto pathOf =
                    [&]( const KIID& aSheet, const KIID& aInner, const KIID& aSymbol )
                    {
                        if( nested )
                        {
                            return KIID_PATH( wxString::Format( "/%s/%s/%s", aSheet.AsString(),
                                                                aInner.AsString(), aSymbol.AsString() ) );
                        }

                        return KIID_PATH( wxT( "/" ) + aSymbol.AsString() );
                    };

            // Block source: both receptacles unconnected, so each pad has zero connections
            FOOTPRINT* refFpA =
                    makeFootprint( wxT( "J5" ), VECTOR2I( 0, 0 ), pathOf( refSheet, innerA, symA ), nullptr );
            FOOTPRINT* refFpB = makeFootprint( wxT( "J6" ), VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ),
                                               pathOf( refSheet, innerB, symB ), nullptr );

            // Board instance: same symbol instances, but a board wire ties both pads onto one net
            FOOTPRINT* destFpA =
                    makeFootprint( wxT( "J1" ), VECTOR2I( pcbIUScale.mmToIU( 50 ), pcbIUScale.mmToIU( 50 ) ),
                                   pathOf( destSheet, innerA, symA ), shared );
            FOOTPRINT* destFpB =
                    makeFootprint( wxT( "J2" ), VECTOR2I( pcbIUScale.mmToIU( 80 ), pcbIUScale.mmToIU( 80 ) ),
                                   pathOf( destSheet, innerB, symB ), shared );

            // Precondition: topology matching fails, so the symbol path fallback is what rescues the apply
            {
                std::set<FOOTPRINT*>      refSet{ refFpA, refFpB };
                std::set<FOOTPRINT*>      destSet{ destFpA, destFpB };
                auto                      cgRef = CONNECTION_GRAPH::BuildFromFootprintSet( refSet, destSet );
                auto                      cgTarget = CONNECTION_GRAPH::BuildFromFootprintSet( destSet, refSet );
                TMATCH::COMPONENT_MATCHES topoOnly;
                std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;
                BOOST_REQUIRE_MESSAGE( !cgRef->FindIsomorphism( cgTarget.get(), topoOnly, details ),
                                       "Test precondition broken: areas are net isomorphic" );
            }

            PCB_GROUP* destGroup = new PCB_GROUP( m_board.get() );
            destGroup->SetName( wxT( "design-block-dest" ) );
            destGroup->AddItem( destFpA );
            destGroup->AddItem( destFpB );
            m_board->Add( destGroup );

            RULE_AREA dbRA;
            dbRA.m_sourceType = PLACEMENT_SOURCE_T::DESIGN_BLOCK;
            dbRA.m_components.insert( refFpA );
            dbRA.m_components.insert( refFpB );
            dbRA.m_designBlockItems.insert( refFpA );
            dbRA.m_designBlockItems.insert( refFpB );
            dbRA.m_zone = new ZONE( m_board.get() );
            dbRA.m_zone->SetIsRuleArea( true );
            dbRA.m_zone->SetLayerSet( LSET::AllCuMask() );
            dbRA.m_zone->AddPolygon(
                    KIGEOM::BoxToLineChain( BOX2I::ByCorners(
                            VECTOR2I( pcbIUScale.mmToIU( -5 ), pcbIUScale.mmToIU( -5 ) ),
                            VECTOR2I( pcbIUScale.mmToIU( 15 ), pcbIUScale.mmToIU( 5 ) ) ) ) );

            RULE_AREA destRA;
            destRA.m_sourceType = PLACEMENT_SOURCE_T::GROUP_PLACEMENT;
            destRA.m_components.insert( destFpA );
            destRA.m_components.insert( destFpB );
            destRA.m_group = destGroup;
            destRA.m_zone = new ZONE( m_board.get() );
            destRA.m_zone->SetIsRuleArea( true );
            destRA.m_zone->SetLayerSet( LSET::AllCuMask() );
            destRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
                    BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( 40 ), pcbIUScale.mmToIU( 40 ) ),
                                      VECTOR2I( pcbIUScale.mmToIU( 90 ), pcbIUScale.mmToIU( 90 ) ) ) ) );

            TOOL_MANAGER       toolMgr;
            MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
            toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );
            MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
            toolMgr.RegisterTool( mtTool );

            REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = true,
                                           .m_connectedRoutingOnly = false,
                                           .m_copyPlacement = true,
                                           .m_copyOtherItems = true,
                                           .m_groupItems = false,
                                           .m_includeLockedItems = true };

            int result = mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts );

            delete dbRA.m_zone;
            delete destRA.m_zone;

            BOOST_CHECK_MESSAGE( result >= 0, "Apply Design Block Layout aborted even though the symbol instance paths "
                                              "give an unambiguous mapping (No compatible component regression)" );

            // Correct pairing (J5->J1, J6->J2) reproduces the source 10mm spacing, a swap would give -10mm
            VECTOR2I delta = destFpB->GetPosition() - destFpA->GetPosition();
            BOOST_CHECK_MESSAGE( delta == VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ),
                                 wxString::Format( "Destination relative placement wrong, expected "
                                                   "(10mm,0) got (%d,%d) IU",
                                                   delta.x, delta.y ) );
        }
    }
}


/**
 * Apply Design Block Layout must keep a footprint's silkscreen text when the footprint has
 * several text items with the same string (issue 24583).
 *
 * A flippable switch footprint has two "${REFERENCE}" texts, one on F.SilkS and one on B.SilkS.
 * The old code matched footprint texts by string only and stopped at the first match, so both
 * source texts went to the same target item and the front silkscreen text was lost.
 */
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutKeepsDuplicateSilkText, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), wxT( "NET1" ), 1 );
    m_board->Add( net );

    auto makeFootprint = [&]( const wxString& aRef, const VECTOR2I& aPos ) -> FOOTPRINT*
    {
        FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
        fp->SetFPID( LIB_ID( wxT( "TestLib" ), wxT( "SW" ) ) );
        fp->SetReference( aRef );
        fp->SetPosition( aPos );

        // Two silkscreen texts with the same content, one on each board side.
        for( PCB_LAYER_ID layer : { F_SilkS, B_SilkS } )
        {
            PCB_TEXT* txt = new PCB_TEXT( fp );
            txt->SetText( wxT( "${REFERENCE}" ) );
            txt->SetLayer( layer );
            txt->SetPosition( aPos + VECTOR2I( 0, pcbIUScale.mmToIU( -8 ) ) );
            fp->Add( txt );
        }

        PAD* pad = new PAD( fp );
        pad->SetNumber( wxT( "1" ) );
        pad->SetNet( net );
        pad->SetPosition( aPos );
        pad->SetSize( F_Cu, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
        pad->SetLayerSet( LSET( { F_Cu } ) );
        fp->Add( pad );

        m_board->Add( fp );
        return fp;
    };

    auto countSilkText = [&]( FOOTPRINT* fp, PCB_LAYER_ID layer ) -> int
    {
        int count = 0;

        for( BOARD_ITEM* item : fp->GraphicalItems() )
        {
            if( item->Type() == PCB_TEXT_T && item->GetLayer() == layer )
                count++;
        }

        return count;
    };

    FOOTPRINT* refFp1 = makeFootprint( wxT( "SW1" ), VECTOR2I( 0, 0 ) );
    FOOTPRINT* refFp2 = makeFootprint( wxT( "SW2" ), VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ) );

    FOOTPRINT* destFp1 = makeFootprint( wxT( "SW3" ), VECTOR2I( pcbIUScale.mmToIU( 50 ), pcbIUScale.mmToIU( 50 ) ) );
    FOOTPRINT* destFp2 = makeFootprint( wxT( "SW4" ), VECTOR2I( pcbIUScale.mmToIU( 60 ), pcbIUScale.mmToIU( 50 ) ) );

    PCB_GROUP* destGroup = new PCB_GROUP( m_board.get() );
    destGroup->SetName( wxT( "design-block-dest" ) );
    destGroup->AddItem( destFp1 );
    destGroup->AddItem( destFp2 );
    m_board->Add( destGroup );

    BOOST_REQUIRE_EQUAL( countSilkText( destFp1, F_SilkS ), 1 );
    BOOST_REQUIRE_EQUAL( countSilkText( destFp1, B_SilkS ), 1 );

    RULE_AREA dbRA;
    dbRA.m_sourceType = PLACEMENT_SOURCE_T::DESIGN_BLOCK;
    dbRA.m_components.insert( refFp1 );
    dbRA.m_components.insert( refFp2 );
    dbRA.m_designBlockItems.insert( refFp1 );
    dbRA.m_designBlockItems.insert( refFp2 );

    dbRA.m_zone = new ZONE( m_board.get() );
    dbRA.m_zone->SetIsRuleArea( true );
    dbRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    dbRA.m_zone->AddPolygon(
            KIGEOM::BoxToLineChain( BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( -5 ), pcbIUScale.mmToIU( -5 ) ),
                                                      VECTOR2I( pcbIUScale.mmToIU( 15 ), pcbIUScale.mmToIU( 5 ) ) ) ) );

    RULE_AREA destRA;
    destRA.m_sourceType = PLACEMENT_SOURCE_T::GROUP_PLACEMENT;
    destRA.m_components.insert( destFp1 );
    destRA.m_components.insert( destFp2 );

    destRA.m_zone = new ZONE( m_board.get() );
    destRA.m_zone->SetIsRuleArea( true );
    destRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    destRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
            BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( 45 ), pcbIUScale.mmToIU( 45 ) ),
                              VECTOR2I( pcbIUScale.mmToIU( 65 ), pcbIUScale.mmToIU( 55 ) ) ) ) );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = true,
                                   .m_connectedRoutingOnly = false,
                                   .m_copyPlacement = true,
                                   .m_copyOtherItems = true,
                                   .m_groupItems = false,
                                   .m_includeLockedItems = true };

    wxString err;
    int      result = mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts, nullptr, &err );
    BOOST_CHECK_MESSAGE( result >= 0, wxString::Format( "RepeatLayout failed: %s", err ) );

    delete dbRA.m_zone;
    delete destRA.m_zone;

    for( FOOTPRINT* destFp : { destFp1, destFp2 } )
    {
        BOOST_CHECK_MESSAGE( countSilkText( destFp, F_SilkS ) == 1,
                             wxString::Format( "%s lost its F.Silkscreen reference text "
                                               "(issue 24583): F=%d B=%d",
                                               destFp->GetReference(), countSilkText( destFp, F_SilkS ),
                                               countSilkText( destFp, B_SilkS ) ) );
        BOOST_CHECK_EQUAL( countSilkText( destFp, B_SilkS ), 1 );
    }
}


/**
 * Apply Design Block Layout must work for a footprint-free block, e.g. graphics-only silkscreen
 * (issue 24592). With no footprints the copy is center-anchored and re-grouped under the target.
 */
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutGraphicsOnlyBlock, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    auto makeSilkRect = [&]( const VECTOR2I& aStart, const VECTOR2I& aEnd ) -> PCB_SHAPE*
    {
        PCB_SHAPE* s = new PCB_SHAPE( m_board.get(), SHAPE_T::RECTANGLE );
        s->SetStart( aStart );
        s->SetEnd( aEnd );
        s->SetLayer( F_SilkS );
        s->SetStroke( STROKE_PARAMS( pcbIUScale.mmToIU( 0.15 ), LINE_STYLE::SOLID ) );
        m_board->Add( s );
        return s;
    };

    // Source: footprint-free block with one silkscreen rectangle centered on origin.
    PCB_SHAPE* srcRect = makeSilkRect( VECTOR2I( pcbIUScale.mmToIU( -2 ), pcbIUScale.mmToIU( -2 ) ),
                                       VECTOR2I( pcbIUScale.mmToIU( 2 ), pcbIUScale.mmToIU( 2 ) ) );

    // Destination: footprint-free group with one silkscreen item so the group exists.
    PCB_SHAPE* destPlaceholder = new PCB_SHAPE( m_board.get(), SHAPE_T::SEGMENT );
    destPlaceholder->SetStart( VECTOR2I( pcbIUScale.mmToIU( 49 ), pcbIUScale.mmToIU( 49 ) ) );
    destPlaceholder->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 51 ), pcbIUScale.mmToIU( 49 ) ) );
    destPlaceholder->SetLayer( F_SilkS );
    destPlaceholder->SetStroke( STROKE_PARAMS( pcbIUScale.mmToIU( 0.15 ), LINE_STYLE::SOLID ) );
    m_board->Add( destPlaceholder );

    PCB_GROUP* destGroup = new PCB_GROUP( m_board.get() );
    destGroup->SetName( wxT( "design-block-dest" ) );
    destGroup->AddItem( destPlaceholder );
    m_board->Add( destGroup );

    int silkBefore = 0;

    for( BOARD_ITEM* item : m_board->Drawings() )
    {
        if( item->Type() == PCB_SHAPE_T && item->GetLayer() == F_SilkS )
            silkBefore++;
    }

    BOOST_REQUIRE_EQUAL( silkBefore, 2 );

    RULE_AREA dbRA;
    dbRA.m_sourceType = PLACEMENT_SOURCE_T::DESIGN_BLOCK;
    dbRA.m_designBlockItems.insert( srcRect ); // no footprints -> m_components stays empty

    dbRA.m_zone = new ZONE( m_board.get() );
    dbRA.m_zone->SetIsRuleArea( true );
    dbRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    dbRA.m_zone->AddPolygon(
            KIGEOM::BoxToLineChain( BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( -5 ), pcbIUScale.mmToIU( -5 ) ),
                                                      VECTOR2I( pcbIUScale.mmToIU( 5 ), pcbIUScale.mmToIU( 5 ) ) ) ) );
    dbRA.m_center = dbRA.m_zone->Outline()->COutline( 0 ).Centre();

    RULE_AREA destRA;
    destRA.m_sourceType = PLACEMENT_SOURCE_T::GROUP_PLACEMENT;
    destRA.m_group = destGroup; // set explicitly: no footprint to recover it from

    destRA.m_zone = new ZONE( m_board.get() );
    destRA.m_zone->SetIsRuleArea( true );
    destRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    destRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
            BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( 45 ), pcbIUScale.mmToIU( 45 ) ),
                              VECTOR2I( pcbIUScale.mmToIU( 55 ), pcbIUScale.mmToIU( 55 ) ) ) ) );
    destRA.m_center = destRA.m_zone->Outline()->COutline( 0 ).Centre();

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = true,
                                   .m_connectedRoutingOnly = false,
                                   .m_copyPlacement = true,
                                   .m_copyOtherItems = true,
                                   .m_groupItems = false,
                                   .m_includeLockedItems = true };

    wxString err;
    int      result = mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts, nullptr, &err );

    delete dbRA.m_zone;
    delete destRA.m_zone;

    BOOST_REQUIRE_MESSAGE( result >= 0, wxString::Format( "RepeatLayout failed for a footprint-free "
                                                          "(graphics-only) design block (issue 24592): %s",
                                                          err ) );

    // The block's rectangle is copied into the target region and grouped, replacing the group's
    // prior placeholder graphic (source + 1 copy = 2 silkscreen shapes).
    int        silkAfter = 0;
    PCB_SHAPE* copiedRect = nullptr;

    for( BOARD_ITEM* item : m_board->Drawings() )
    {
        if( item->Type() != PCB_SHAPE_T || item->GetLayer() != F_SilkS )
            continue;

        silkAfter++;

        PCB_SHAPE* shape = static_cast<PCB_SHAPE*>( item );

        if( shape != srcRect && shape->GetShape() == SHAPE_T::RECTANGLE )
            copiedRect = shape;
    }

    BOOST_CHECK_MESSAGE( silkAfter == 2, wxString::Format( "Expected 2 silkscreen shapes after Apply Design Block "
                                                           "Layout (source + 1 copy, placeholder replaced), found "
                                                           "%d (issue 24592)",
                                                           silkAfter ) );
    BOOST_REQUIRE_MESSAGE( copiedRect != nullptr, "Footprint-free block graphic was not copied (issue 24592)" );
    BOOST_CHECK_MESSAGE( copiedRect->GetParentGroup() == destGroup,
                         "Copied block graphic was not added to the destination group (issue 24592)" );
    BOOST_CHECK_GT( copiedRect->GetStart().x, pcbIUScale.mmToIU( 30 ) );
}


/**
 * A footprint-free block may contain copper (e.g. an antenna). With no footprints there are no
 * pads to map nets through, so copied copper comes in as no-net (issue 24592).
 */
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutFootprintFreeCopperIsNoNet, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), wxT( "NET1" ), 1 );
    m_board->Add( net );

    // Source: footprint-free block with one track on a real net.
    PCB_TRACK* srcTrack = new PCB_TRACK( m_board.get() );
    srcTrack->SetLayer( F_Cu );
    srcTrack->SetWidth( pcbIUScale.mmToIU( 0.25 ) );
    srcTrack->SetStart( VECTOR2I( pcbIUScale.mmToIU( -2 ), pcbIUScale.mmToIU( 0 ) ) );
    srcTrack->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 2 ), pcbIUScale.mmToIU( 0 ) ) );
    srcTrack->SetNet( net );
    m_board->Add( srcTrack );

    BOOST_REQUIRE_EQUAL( srcTrack->GetNetCode(), 1 );

    // Destination: footprint-free group with a placeholder so the group exists.
    PCB_SHAPE* destPlaceholder = new PCB_SHAPE( m_board.get(), SHAPE_T::SEGMENT );
    destPlaceholder->SetStart( VECTOR2I( pcbIUScale.mmToIU( 49 ), pcbIUScale.mmToIU( 49 ) ) );
    destPlaceholder->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 51 ), pcbIUScale.mmToIU( 49 ) ) );
    destPlaceholder->SetLayer( F_SilkS );
    destPlaceholder->SetStroke( STROKE_PARAMS( pcbIUScale.mmToIU( 0.15 ), LINE_STYLE::SOLID ) );
    m_board->Add( destPlaceholder );

    PCB_GROUP* destGroup = new PCB_GROUP( m_board.get() );
    destGroup->SetName( wxT( "design-block-dest" ) );
    destGroup->AddItem( destPlaceholder );
    m_board->Add( destGroup );

    RULE_AREA dbRA;
    dbRA.m_sourceType = PLACEMENT_SOURCE_T::DESIGN_BLOCK;
    dbRA.m_designBlockItems.insert( srcTrack ); // no footprints -> m_components stays empty

    dbRA.m_zone = new ZONE( m_board.get() );
    dbRA.m_zone->SetIsRuleArea( true );
    dbRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    dbRA.m_zone->AddPolygon(
            KIGEOM::BoxToLineChain( BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( -5 ), pcbIUScale.mmToIU( -5 ) ),
                                                      VECTOR2I( pcbIUScale.mmToIU( 5 ), pcbIUScale.mmToIU( 5 ) ) ) ) );
    dbRA.m_center = dbRA.m_zone->Outline()->COutline( 0 ).Centre();

    RULE_AREA destRA;
    destRA.m_sourceType = PLACEMENT_SOURCE_T::GROUP_PLACEMENT;
    destRA.m_group = destGroup;

    destRA.m_zone = new ZONE( m_board.get() );
    destRA.m_zone->SetIsRuleArea( true );
    destRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    destRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
            BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( 45 ), pcbIUScale.mmToIU( 45 ) ),
                              VECTOR2I( pcbIUScale.mmToIU( 55 ), pcbIUScale.mmToIU( 55 ) ) ) ) );
    destRA.m_center = destRA.m_zone->Outline()->COutline( 0 ).Centre();

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = true,
                                   .m_connectedRoutingOnly = false,
                                   .m_copyPlacement = true,
                                   .m_copyOtherItems = true,
                                   .m_groupItems = false,
                                   .m_includeLockedItems = true };

    wxString err;
    int      result = mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts, nullptr, &err );

    delete dbRA.m_zone;
    delete destRA.m_zone;

    BOOST_REQUIRE_MESSAGE( result >= 0, wxString::Format( "RepeatLayout failed for a footprint-free copper "
                                                          "block (issue 24592): %s",
                                                          err ) );

    // Copied track should be in the target region, no-net, and grouped.
    PCB_TRACK* copiedTrack = nullptr;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track != srcTrack )
            copiedTrack = track;
    }

    BOOST_REQUIRE_MESSAGE( copiedTrack != nullptr, "Footprint-free block track was not copied (issue 24592)" );
    BOOST_CHECK_MESSAGE( copiedTrack->GetNetCode() == 0,
                         wxString::Format( "Copied copper should be no-net, got net code %d "
                                           "(issue 24592)",
                                           copiedTrack->GetNetCode() ) );
    BOOST_CHECK_MESSAGE( copiedTrack->GetParentGroup() == destGroup,
                         "Copied copper was not added to the destination group (issue 24592)" );
    BOOST_CHECK_GT( copiedTrack->GetStart().x, pcbIUScale.mmToIU( 30 ) );

    // The original source track must keep its net.
    BOOST_CHECK_EQUAL( srcTrack->GetNetCode(), 1 );
}


/**
 * Re-applying a footprint-free block must replace the group's previously-copied content, not
 * stack a fresh copy on top of it (issue 24592). The group is found via the target rule area's
 * explicit group, since there is no member footprint to recover it from.
 */
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutFootprintFreeReapplyReplaces, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    // Source: footprint-free block with one silkscreen rectangle centered on origin.
    PCB_SHAPE* srcRect = new PCB_SHAPE( m_board.get(), SHAPE_T::RECTANGLE );
    srcRect->SetStart( VECTOR2I( pcbIUScale.mmToIU( -2 ), pcbIUScale.mmToIU( -2 ) ) );
    srcRect->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 2 ), pcbIUScale.mmToIU( 2 ) ) );
    srcRect->SetLayer( F_SilkS );
    srcRect->SetStroke( STROKE_PARAMS( pcbIUScale.mmToIU( 0.15 ), LINE_STYLE::SOLID ) );
    m_board->Add( srcRect );

    // Destination: footprint-free group with a placeholder so the group exists.
    PCB_SHAPE* destPlaceholder = new PCB_SHAPE( m_board.get(), SHAPE_T::SEGMENT );
    destPlaceholder->SetStart( VECTOR2I( pcbIUScale.mmToIU( 49 ), pcbIUScale.mmToIU( 49 ) ) );
    destPlaceholder->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 51 ), pcbIUScale.mmToIU( 49 ) ) );
    destPlaceholder->SetLayer( F_SilkS );
    destPlaceholder->SetStroke( STROKE_PARAMS( pcbIUScale.mmToIU( 0.15 ), LINE_STYLE::SOLID ) );
    m_board->Add( destPlaceholder );

    PCB_GROUP* destGroup = new PCB_GROUP( m_board.get() );
    destGroup->SetName( wxT( "design-block-dest" ) );
    destGroup->AddItem( destPlaceholder );
    m_board->Add( destGroup );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    auto applyOnce = [&]() -> int
    {
        RULE_AREA dbRA;
        dbRA.m_sourceType = PLACEMENT_SOURCE_T::DESIGN_BLOCK;
        dbRA.m_designBlockItems.insert( srcRect );

        dbRA.m_zone = new ZONE( m_board.get() );
        dbRA.m_zone->SetIsRuleArea( true );
        dbRA.m_zone->SetLayerSet( LSET::AllCuMask() );
        dbRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
                BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( -5 ), pcbIUScale.mmToIU( -5 ) ),
                                  VECTOR2I( pcbIUScale.mmToIU( 5 ), pcbIUScale.mmToIU( 5 ) ) ) ) );
        dbRA.m_center = dbRA.m_zone->Outline()->COutline( 0 ).Centre();

        RULE_AREA destRA;
        destRA.m_sourceType = PLACEMENT_SOURCE_T::GROUP_PLACEMENT;
        destRA.m_group = destGroup;

        destRA.m_zone = new ZONE( m_board.get() );
        destRA.m_zone->SetIsRuleArea( true );
        destRA.m_zone->SetLayerSet( LSET::AllCuMask() );
        destRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
                BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( 45 ), pcbIUScale.mmToIU( 45 ) ),
                                  VECTOR2I( pcbIUScale.mmToIU( 55 ), pcbIUScale.mmToIU( 55 ) ) ) ) );
        destRA.m_center = destRA.m_zone->Outline()->COutline( 0 ).Centre();

        REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = true,
                                       .m_connectedRoutingOnly = false,
                                       .m_copyPlacement = true,
                                       .m_copyOtherItems = true,
                                       .m_groupItems = false,
                                       .m_includeLockedItems = true };

        int result = mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts );

        delete dbRA.m_zone;
        delete destRA.m_zone;
        return result;
    };

    BOOST_REQUIRE_MESSAGE( applyOnce() >= 0, "First apply failed (issue 24592)" );
    BOOST_REQUIRE_MESSAGE( applyOnce() >= 0, "Second apply failed (issue 24592)" );

    // After two applies there must be exactly the source rectangle plus one copy. A third
    // rectangle would mean the second apply stacked instead of replacing.
    int rects = 0;

    for( BOARD_ITEM* item : m_board->Drawings() )
    {
        if( item->Type() == PCB_SHAPE_T && item->GetLayer() == F_SilkS
            && static_cast<PCB_SHAPE*>( item )->GetShape() == SHAPE_T::RECTANGLE )
        {
            rects++;
        }
    }

    BOOST_CHECK_MESSAGE( rects == 2, wxString::Format( "Re-apply stacked copies: expected 2 rectangles "
                                                       "(source + 1 copy), found %d (issue 24592)",
                                                       rects ) );
}


/**
 * Applying a design block layout must not delete routing owned by another group. When several
 * instances of the same block overlap (e.g. stacked right after Update PCB) the target area
 * encloses a sibling instance's traces. Removing them made each apply wipe the previously applied
 * instance's routing, so only the last instance kept its layout (issue 24767). Loose routing
 * without a net is unrelated to the block and survives too (issue 24944).
 */
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutKeepsOtherGroupRouting, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), wxT( "NET1" ), 1 );
    m_board->Add( net );

    // Source block: one track centered on origin.
    PCB_TRACK* srcTrack = new PCB_TRACK( m_board.get() );
    srcTrack->SetLayer( F_Cu );
    srcTrack->SetWidth( pcbIUScale.mmToIU( 0.25 ) );
    srcTrack->SetStart( VECTOR2I( pcbIUScale.mmToIU( -2 ), 0 ) );
    srcTrack->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 2 ), 0 ) );
    srcTrack->SetNet( net );
    m_board->Add( srcTrack );

    // Destination group with a placeholder so the group exists.
    PCB_SHAPE* destPlaceholder = new PCB_SHAPE( m_board.get(), SHAPE_T::SEGMENT );
    destPlaceholder->SetStart( VECTOR2I( pcbIUScale.mmToIU( 49 ), pcbIUScale.mmToIU( 49 ) ) );
    destPlaceholder->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 51 ), pcbIUScale.mmToIU( 49 ) ) );
    destPlaceholder->SetLayer( F_SilkS );
    destPlaceholder->SetStroke( STROKE_PARAMS( pcbIUScale.mmToIU( 0.15 ), LINE_STYLE::SOLID ) );
    m_board->Add( destPlaceholder );

    PCB_GROUP* destGroup = new PCB_GROUP( m_board.get() );
    destGroup->SetName( wxT( "design-block-dest" ) );
    destGroup->AddItem( destPlaceholder );
    m_board->Add( destGroup );

    // A sibling instance's track, inside the destination area but owned by another group.
    PCB_TRACK* siblingTrack = new PCB_TRACK( m_board.get() );
    siblingTrack->SetLayer( F_Cu );
    siblingTrack->SetWidth( pcbIUScale.mmToIU( 0.25 ) );
    siblingTrack->SetStart( VECTOR2I( pcbIUScale.mmToIU( 47 ), pcbIUScale.mmToIU( 47 ) ) );
    siblingTrack->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 49 ), pcbIUScale.mmToIU( 47 ) ) );
    m_board->Add( siblingTrack );

    PCB_GROUP* siblingGroup = new PCB_GROUP( m_board.get() );
    siblingGroup->SetName( wxT( "design-block-sibling" ) );
    siblingGroup->AddItem( siblingTrack );
    m_board->Add( siblingGroup );

    // Loose, ungrouped routing without a net inside the destination area, unrelated to the block.
    PCB_TRACK* looseTrack = new PCB_TRACK( m_board.get() );
    looseTrack->SetLayer( F_Cu );
    looseTrack->SetWidth( pcbIUScale.mmToIU( 0.25 ) );
    looseTrack->SetStart( VECTOR2I( pcbIUScale.mmToIU( 47 ), pcbIUScale.mmToIU( 53 ) ) );
    looseTrack->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 49 ), pcbIUScale.mmToIU( 53 ) ) );
    m_board->Add( looseTrack );

    RULE_AREA dbRA;
    dbRA.m_sourceType = PLACEMENT_SOURCE_T::DESIGN_BLOCK;
    dbRA.m_designBlockItems.insert( srcTrack );

    dbRA.m_zone = new ZONE( m_board.get() );
    dbRA.m_zone->SetIsRuleArea( true );
    dbRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    dbRA.m_zone->AddPolygon(
            KIGEOM::BoxToLineChain( BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( -5 ), pcbIUScale.mmToIU( -5 ) ),
                                                      VECTOR2I( pcbIUScale.mmToIU( 5 ), pcbIUScale.mmToIU( 5 ) ) ) ) );
    dbRA.m_center = dbRA.m_zone->Outline()->COutline( 0 ).Centre();

    RULE_AREA destRA;
    destRA.m_sourceType = PLACEMENT_SOURCE_T::GROUP_PLACEMENT;
    destRA.m_group = destGroup;

    destRA.m_zone = new ZONE( m_board.get() );
    destRA.m_zone->SetIsRuleArea( true );
    destRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    destRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
            BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( 45 ), pcbIUScale.mmToIU( 45 ) ),
                              VECTOR2I( pcbIUScale.mmToIU( 55 ), pcbIUScale.mmToIU( 55 ) ) ) ) );
    destRA.m_center = destRA.m_zone->Outline()->COutline( 0 ).Centre();

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = true,
                                   .m_connectedRoutingOnly = false,
                                   .m_copyPlacement = true,
                                   .m_copyOtherItems = true,
                                   .m_groupItems = false,
                                   .m_includeLockedItems = true };

    wxString err;
    int      result = mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts, nullptr, &err );

    delete dbRA.m_zone;
    delete destRA.m_zone;

    BOOST_REQUIRE_MESSAGE( result >= 0, wxString::Format( "RepeatLayout failed: %s", err ) );

    // Pointers to removed tracks are deleted, so count survivors by location instead.
    int siblingTracks = 0;
    int looseTracks = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        int y = track->GetStart().y;

        if( y > pcbIUScale.mmToIU( 46 ) && y < pcbIUScale.mmToIU( 48 ) )
            siblingTracks++;
        else if( y > pcbIUScale.mmToIU( 52 ) && y < pcbIUScale.mmToIU( 54 ) )
            looseTracks++;
    }

    BOOST_CHECK_MESSAGE( siblingTracks == 1,
                         wxString::Format( "Sibling group routing was deleted (issue 24767): found %d, expected 1",
                                           siblingTracks ) );
    BOOST_CHECK_MESSAGE( looseTracks == 1,
                         wxString::Format( "Loose no-net routing in the target area was deleted (issue 24944): "
                                           "found %d, expected 1",
                                           looseTracks ) );
}


/**
 * Applying a design block layout must not rip up unrelated circuitry that merely sits inside the
 * group's bounding area (issue 24944). Only routing owned by the target group is replaced. Locked
 * bystander tracks are never removed.
 */
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutKeepsUnrelatedRouting, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    NETINFO_ITEM* net1 = new NETINFO_ITEM( m_board.get(), wxT( "NET1" ), 1 );
    NETINFO_ITEM* net2 = new NETINFO_ITEM( m_board.get(), wxT( "NET2" ), 2 );
    m_board->Add( net1 );
    m_board->Add( net2 );

    auto addTrack = [&]( double aStartX, double aStartY, double aEndX, double aEndY, NETINFO_ITEM* aNet )
    {
        PCB_TRACK* track = new PCB_TRACK( m_board.get() );
        track->SetLayer( F_Cu );
        track->SetWidth( pcbIUScale.mmToIU( 0.25 ) );
        track->SetStart( VECTOR2I( pcbIUScale.mmToIU( aStartX ), pcbIUScale.mmToIU( aStartY ) ) );
        track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( aEndX ), pcbIUScale.mmToIU( aEndY ) ) );
        track->SetNet( aNet );
        m_board->Add( track );
        return track;
    };

    // Source block: one track centered on origin.
    PCB_TRACK* srcTrack = addTrack( -2, 0, 2, 0, net1 );

    // Destination group with a placeholder and its own routing from a previous apply.
    PCB_SHAPE* destPlaceholder = new PCB_SHAPE( m_board.get(), SHAPE_T::SEGMENT );
    destPlaceholder->SetStart( VECTOR2I( pcbIUScale.mmToIU( 49 ), pcbIUScale.mmToIU( 49 ) ) );
    destPlaceholder->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 51 ), pcbIUScale.mmToIU( 49 ) ) );
    destPlaceholder->SetLayer( F_SilkS );
    destPlaceholder->SetStroke( STROKE_PARAMS( pcbIUScale.mmToIU( 0.15 ), LINE_STYLE::SOLID ) );
    m_board->Add( destPlaceholder );

    PCB_TRACK* prevTrack = addTrack( 46, 49, 48, 49, net1 );

    PCB_GROUP* destGroup = new PCB_GROUP( m_board.get() );
    destGroup->SetName( wxT( "design-block-dest" ) );
    destGroup->AddItem( destPlaceholder );
    destGroup->AddItem( prevTrack );
    m_board->Add( destGroup );

    // Bystanders inside the destination area: a track on an unrelated net and a locked track.
    // Both must survive the apply (issue 24944).
    addTrack( 46, 47, 48, 47, net2 );

    PCB_TRACK* lockedTrack = addTrack( 46, 51.5, 48, 51.5, net1 );
    lockedTrack->SetLocked( true );

    // Loose routing on the group's own net. The block did not place it, so it is left alone: by net
    // alone this is indistinguishable from a route out of the block that has not landed yet.
    addTrack( 46, 53, 48, 53, net1 );

    RULE_AREA dbRA;
    dbRA.m_sourceType = PLACEMENT_SOURCE_T::DESIGN_BLOCK;
    dbRA.m_designBlockItems.insert( srcTrack );

    dbRA.m_zone = new ZONE( m_board.get() );
    dbRA.m_zone->SetIsRuleArea( true );
    dbRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    dbRA.m_zone->AddPolygon(
            KIGEOM::BoxToLineChain( BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( -5 ), pcbIUScale.mmToIU( -5 ) ),
                                                      VECTOR2I( pcbIUScale.mmToIU( 5 ), pcbIUScale.mmToIU( 5 ) ) ) ) );
    dbRA.m_center = dbRA.m_zone->Outline()->COutline( 0 ).Centre();

    RULE_AREA destRA;
    destRA.m_sourceType = PLACEMENT_SOURCE_T::GROUP_PLACEMENT;
    destRA.m_group = destGroup;

    destRA.m_zone = new ZONE( m_board.get() );
    destRA.m_zone->SetIsRuleArea( true );
    destRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    destRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain(
            BOX2I::ByCorners( VECTOR2I( pcbIUScale.mmToIU( 45 ), pcbIUScale.mmToIU( 45 ) ),
                              VECTOR2I( pcbIUScale.mmToIU( 55 ), pcbIUScale.mmToIU( 55 ) ) ) ) );
    destRA.m_center = destRA.m_zone->Outline()->COutline( 0 ).Centre();

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = true,
                                   .m_connectedRoutingOnly = false,
                                   .m_copyPlacement = true,
                                   .m_copyOtherItems = true,
                                   .m_groupItems = false,
                                   .m_includeLockedItems = true };

    wxString err;
    int      result = mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts, nullptr, &err );

    delete dbRA.m_zone;
    delete destRA.m_zone;

    BOOST_REQUIRE_MESSAGE( result >= 0, wxString::Format( "RepeatLayout failed: %s", err ) );

    // Pointers to removed tracks are deleted, so count survivors by location instead.
    int unrelatedTracks = 0;
    int prevTracks = 0;
    int copiedTracks = 0;
    int lockedTracks = 0;
    int staleTweakTracks = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        int y = track->GetStart().y;

        if( y > pcbIUScale.mmToIU( 46.5 ) && y < pcbIUScale.mmToIU( 47.5 ) )
            unrelatedTracks++;
        else if( y > pcbIUScale.mmToIU( 48.5 ) && y < pcbIUScale.mmToIU( 49.5 ) )
            prevTracks++;
        else if( y > pcbIUScale.mmToIU( 49.5 ) && y < pcbIUScale.mmToIU( 50.5 ) )
            copiedTracks++;
        else if( y > pcbIUScale.mmToIU( 51 ) && y < pcbIUScale.mmToIU( 52 ) )
            lockedTracks++;
        else if( y > pcbIUScale.mmToIU( 52.5 ) && y < pcbIUScale.mmToIU( 53.5 ) )
            staleTweakTracks++;
    }

    BOOST_CHECK_MESSAGE( unrelatedTracks == 1,
                         wxString::Format( "Unrelated net routing in the target area was deleted (issue 24944): "
                                           "found %d, expected 1",
                                           unrelatedTracks ) );
    BOOST_CHECK_MESSAGE( lockedTracks == 1,
                         wxString::Format( "Locked bystander routing in the target area was deleted (issue 24944): "
                                           "found %d, expected 1",
                                           lockedTracks ) );
    BOOST_CHECK_MESSAGE(
            prevTracks == 0,
            wxString::Format( "The group's own routing should be replaced: found %d, expected 0", prevTracks ) );
    BOOST_CHECK_MESSAGE( staleTweakTracks == 1, wxString::Format( "Loose routing the block did not place was deleted "
                                                                  "(helpdesk #93008): found %d, expected 1",
                                                                  staleTweakTracks ) );
    BOOST_CHECK_MESSAGE( copiedTracks == 1,
                         wxString::Format( "Block routing was not copied into the target area: found %d, expected 1",
                                           copiedTracks ) );
}


/**
 * Repeat layout must refuse a target Rule Area that resolves to the same components as the
 * reference area (issue 22318). The repro board has four placement rule areas all bound to the
 * same sheet "/test sheet 1/", so each resolves to the identical footprint set; copying one onto
 * another would move and delete the reference's own items.
 */
BOOST_FIXTURE_TEST_CASE( RepeatLayoutRefusesDuplicatePlacementAreas, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22318/issue22318", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->FindExistingRuleAreas();

    auto ruleData = mtTool->GetData();

    BOOST_TEST_MESSAGE( wxString::Format( "Found %d rule areas",
                                          static_cast<int>( ruleData->m_areas.size() ) ) );

    BOOST_REQUIRE_EQUAL( ruleData->m_areas.size(), 4 );

    // The shared membership, not the exact count, is what makes the areas invalid targets.
    const size_t sharedCount = ruleData->m_areas.front().m_components.size();

    BOOST_REQUIRE( sharedCount > 0 );

    for( const RULE_AREA& ra : ruleData->m_areas )
        BOOST_CHECK_EQUAL( ra.m_components.size(), sharedCount );

    RULE_AREA* refArea = &ruleData->m_areas.front();

    BOOST_REQUIRE( mtTool->CheckRACompatibility( refArea->m_zone ) >= 0 );

    BOOST_REQUIRE_EQUAL( ruleData->m_compatMap.size(), ruleData->m_areas.size() - 1 );

    for( const auto& [targetArea, compatData] : ruleData->m_compatMap )
    {
        BOOST_CHECK_MESSAGE( !compatData.m_isOk,
                             "Duplicate placement area was wrongly reported as a valid copy target "
                             "(issue 22318)" );
        BOOST_CHECK( !compatData.m_mismatchReasons.empty() );
    }

    // The single-target overload must also refuse rather than corrupt the board.
    RULE_AREA* targetArea = &ruleData->m_areas[1];

    REPEAT_LAYOUT_OPTIONS opts;
    wxString              err;

    int result = mtTool->RepeatLayout( TOOL_EVENT(), *refArea, *targetArea, opts, nullptr, &err );

    BOOST_CHECK_MESSAGE( result < 0,
                         "RepeatLayout copied a Rule Area onto an identical-component area "
                         "(issue 22318)" );
    BOOST_CHECK( !err.IsEmpty() );
}


/**
 * Repeat layout with "group items with their target rule areas" must not duplicate unrelated
 * user groups that merely overlap the source rule area (issue 22316).
 *
 * The fixture has four sheet-based rule areas ("test 1".."test 4") and three user groups
 * ("test group A/B/C") that contain footprints and tracks.  Some of those grouped tracks fall
 * geometrically inside the source rule area, so the copy-routing pass duplicates them.  The bug
 * was that cloning the parent group of any single copied item produced partial "phantom" clones
 * of the unrelated user groups.  After the fix, a source group is only reconstructed in the
 * target when all of its members are part of the copied layout.
 */
BOOST_FIXTURE_TEST_CASE( RepeatLayoutDoesNotDuplicateUnrelatedGroups, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22316/issue22316", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->FindExistingRuleAreas();

    auto ruleData = mtTool->GetData();

    BOOST_TEST_MESSAGE( wxString::Format( "Found %d rule areas",
                                          static_cast<int>( ruleData->m_areas.size() ) ) );

    BOOST_REQUIRE_EQUAL( ruleData->m_areas.size(), 4 );

    RULE_AREA* refArea = nullptr;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_ruleName == wxT( "test 1" ) )
            refArea = &ra;
    }

    BOOST_REQUIRE( refArea != nullptr );

    std::set<KIID>     groupUuidsBefore;
    std::set<wxString> userGroupNamesBefore;

    for( PCB_GROUP* group : m_board->Groups() )
    {
        groupUuidsBefore.insert( group->m_Uuid );

        if( !group->GetName().IsEmpty() )
            userGroupNamesBefore.insert( group->GetName() );
    }

    mtTool->CheckRACompatibility( refArea->m_zone );

    for( auto& [targetArea, compatData] : ruleData->m_compatMap )
        compatData.m_doCopy = true;

    ruleData->m_options.m_copyPlacement = true;
    ruleData->m_options.m_copyRouting = true;
    ruleData->m_options.m_copyOtherItems = true;
    ruleData->m_options.m_groupItems = true;
    ruleData->m_options.m_includeLockedItems = true;

    int result = mtTool->RepeatLayout( TOOL_EVENT(), refArea->m_zone );

    BOOST_REQUIRE( result >= 0 );

    int clonedUserGroups = 0;

    for( PCB_GROUP* group : m_board->Groups() )
    {
        bool isNew = !groupUuidsBefore.contains( group->m_Uuid );

        if( isNew && userGroupNamesBefore.contains( group->GetName() ) )
            clonedUserGroups++;
    }

    BOOST_CHECK_MESSAGE( clonedUserGroups == 0,
                         wxString::Format( "Repeat layout cloned %d unrelated user groups "
                                           "(issue 22316)",
                                           clonedUserGroups ) );
}


/**
 * Two channels of the same hierarchical sheet can have genuinely different internal connectivity
 * when one channel's hierarchical pins are externally looped together on the parent sheet
 * (issue 24192).  In that case the topology match correctly fails, but the failure message must
 * explain the real connectivity difference instead of a generic "no compatible component found"
 * message that wrongly implies a missing or differently-counted part.
 */
BOOST_FIXTURE_TEST_CASE( TopoMatchExternalLoopReportsConnectivity, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    KI_TEST::LoadBoard( m_settingsManager, "issue24192/issue24192", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->FindExistingRuleAreas();

    auto ruleData = mtTool->GetData();

    BOOST_REQUIRE_EQUAL( ruleData->m_areas.size(), 2 );

    RULE_AREA* refArea = nullptr;
    RULE_AREA* targetArea = nullptr;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_ruleName.Contains( wxT( "Untitled Sheet/" ) ) )
            refArea = &ra;
        else if( ra.m_ruleName.Contains( wxT( "Untitled Sheet1/" ) ) )
            targetArea = &ra;
    }

    BOOST_REQUIRE( refArea != nullptr );
    BOOST_REQUIRE( targetArea != nullptr );

    // The component counts are identical; only the internal connectivity differs.
    BOOST_CHECK_EQUAL( refArea->m_components.size(), targetArea->m_components.size() );

    auto cgRef = CONNECTION_GRAPH::BuildFromFootprintSet( refArea->m_components,
                                                          targetArea->m_components );
    auto cgTarget = CONNECTION_GRAPH::BuildFromFootprintSet( targetArea->m_components,
                                                             refArea->m_components );

    TMATCH::COMPONENT_MATCHES result;
    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;
    bool status = cgRef->FindIsomorphism( cgTarget.get(), result, details );

    // The topology genuinely differs, so matching must fail and produce a reason.
    BOOST_CHECK( !status );
    BOOST_REQUIRE( !details.empty() );

    // Collect the reference designators that belong to each channel so we can verify the
    // reason's reference/candidate orientation matches the ref/target areas.
    std::set<wxString> refRefDes;
    std::set<wxString> targetRefDes;

    for( FOOTPRINT* fp : refArea->m_components )
        refRefDes.insert( fp->GetReference() );

    for( FOOTPRINT* fp : targetArea->m_components )
        targetRefDes.insert( fp->GetReference() );

    bool sawConnectivityReason = false;

    for( const auto& reason : details )
    {
        BOOST_TEST_MESSAGE( wxString::Format( "reason: %s <-> %s: %s", reason.m_reference,
                                              reason.m_candidate, reason.m_reason ) );

        // The generic fallback message must no longer be the only thing reported; instead the
        // connectivity difference detected by the per-pad isomorphism check must surface.
        BOOST_CHECK( !reason.m_reason.Contains( wxT( "No compatible component found" ) ) );

        if( reason.m_reason.Contains( wxT( "connects to" ) )
            || reason.m_reason.Contains( wxT( "connectivity" ) ) )
        {
            sawConnectivityReason = true;

            // The reference designator in the reason must come from the reference channel and
            // the candidate from the target channel, not the other way around (codex-review).
            BOOST_CHECK_MESSAGE( refRefDes.count( reason.m_reference ) > 0,
                                 wxString::Format( "Reason reference '%s' should be a reference-area "
                                                   "component", reason.m_reference ) );
            BOOST_CHECK_MESSAGE( targetRefDes.count( reason.m_candidate ) > 0,
                                 wxString::Format( "Reason candidate '%s' should be a target-area "
                                                   "component", reason.m_candidate ) );
        }
    }

    BOOST_CHECK_MESSAGE( sawConnectivityReason,
                         "Topology mismatch message should explain the connectivity difference "
                         "rather than report a generic missing-component error (issue 24192)" );
}


/**
 * Issue 24767: three copies of one design block, but apply works for only two of them.
 * The block's auto net name Net-(D3-A) clashes with a same name net on a different part in
 * the copy. They get merged, the matcher then drops them, and the wiring no longer matches.
 * Isolating the block's auto nets before matching lets every copy apply.
 */
BOOST_FIXTURE_TEST_CASE( TopoMatchCollidingAutoNetName, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    std::unique_ptr<BOARD> board = std::make_unique<BOARD>();

    auto addNet =
            [&]( const wxString& aName ) -> int
            {
                NETINFO_ITEM* net = new NETINFO_ITEM( board.get(), aName );
                board->Add( net );
                return net->GetNetCode();
            };

    const int netGnd = addNet( wxT( "GND" ) );
    const int netP3V3 = addNet( wxT( "+3V3" ) );
    const int netCollide = addNet( wxT( "Net-(D3-A)" ) ); // shared name, lands on a different part
    const int netRefY = addNet( wxT( "Net-(D4-A)" ) );    // block other LED anode
    const int netTgtX = addNet( wxT( "Net-(D2-A)" ) );    // copy other LED anode

    LIB_ID ledAId( wxT( "TestLib" ), wxT( "LED_A" ) );
    LIB_ID ledBId( wxT( "TestLib" ), wxT( "LED_B" ) );
    LIB_ID resId( wxT( "TestLib" ), wxT( "R" ) );

    auto addPad =
            [&]( FOOTPRINT* fp, const wxString& aNum, int aNet )
            {
                PAD* pad = new PAD( fp );
                pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
                pad->SetNumber( aNum );
                pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
                pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
                pad->SetLayerSet( LSET( { F_Cu } ) );
                pad->SetNetCode( aNet );
                fp->Add( pad );
            };

    auto addFp =
            [&]( const LIB_ID& aId, const wxString& aRef ) -> FOOTPRINT*
            {
                FOOTPRINT* fp = new FOOTPRINT( board.get() );
                fp->SetFPID( aId );
                fp->SetReference( aRef );
                board->Add( fp );
                return fp;
            };

    // One LED plus its series resistor. The LED anode net is the one that can clash.
    auto addLedAndRes =
            [&]( const LIB_ID& aLedId, const wxString& aLedRef, const wxString& aResRef, int aAnodeNet,
                 std::set<FOOTPRINT*>& aSet )
            {
                FOOTPRINT* led = addFp( aLedId, aLedRef );
                addPad( led, wxT( "1" ), netGnd );
                addPad( led, wxT( "2" ), aAnodeNet );
                aSet.insert( led );

                FOOTPRINT* res = addFp( resId, aResRef );
                addPad( res, wxT( "1" ), aAnodeNet );
                addPad( res, wxT( "2" ), netP3V3 );
                aSet.insert( res );
            };

    // The block: LED_A is D3 on the clashing net, LED_B is D4 on its own net.
    std::set<FOOTPRINT*> refFps;
    addLedAndRes( ledAId, wxT( "D3" ), wxT( "R27" ), netCollide, refFps );
    addLedAndRes( ledBId, wxT( "D4" ), wxT( "R30" ), netRefY, refFps );

    // The copy: same parts, but the clashing name now sits on LED_B (D3), a different part.
    std::set<FOOTPRINT*> tgtFps;
    addLedAndRes( ledAId, wxT( "D2" ), wxT( "R1" ), netTgtX, tgtFps );
    addLedAndRes( ledBId, wxT( "D3" ), wxT( "R2" ), netCollide, tgtFps );

    // The fix gives the block's auto nets private names so they cannot clash with the copy.
    std::unordered_set<EDA_ITEM*> refItems( refFps.begin(), refFps.end() );
    MULTICHANNEL_TOOL::IsolateDesignBlockAutoNets( board.get(), refFps, refItems );

    auto cgRef = CONNECTION_GRAPH::BuildFromFootprintSet( refFps, tgtFps );
    auto cgTarget = CONNECTION_GRAPH::BuildFromFootprintSet( tgtFps, refFps );

    TMATCH::COMPONENT_MATCHES                     result;
    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;
    bool                                          status = cgRef->FindIsomorphism( cgTarget.get(), result, details );

    if( !status )
    {
        for( const auto& reason : details )
        {
            BOOST_TEST_MESSAGE( wxString::Format( "Mismatch: %s to %s: %s", reason.m_reference, reason.m_candidate,
                                                  reason.m_reason ) );
        }
    }

    BOOST_CHECK_MESSAGE( status, "Topology match failed even after isolating the block's auto nets (issue 24767)" );
    BOOST_CHECK_EQUAL( result.size(), refFps.size() );
}


/**
 * Four single-pad footprints, identical except for their value (NC_0 / NC_1 / NO_0 / NO_1), used
 * to pair arbitrarily and swap NC with NO. The value breaks the tie. Regression test for the
 * "design blocks swap the schematic-to-PCB link" report.
 */
BOOST_FIXTURE_TEST_CASE( TopoMatchTieBreaksIdenticalPartsByValue, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    std::unique_ptr<BOARD> board = std::make_unique<BOARD>();

    const LIB_ID receptacleId( wxT( "Don-Con" ), wxT( "Mill-Max-Pin_Receptacle" ) );

    // Unique net per footprint, so the four are a topological tie and only the value differs.
    auto makeReceptacle =
            [&]( const wxString& aRef, const wxString& aValue, bool aWithSymbolPath ) -> FOOTPRINT*
            {
                FOOTPRINT* fp = new FOOTPRINT( board.get() );
                fp->SetFPID( receptacleId );
                fp->SetReference( aRef );
                fp->SetValue( aValue );

                if( aWithSymbolPath )
                {
                    KIID_PATH path;
                    path.push_back( KIID() );
                    fp->SetPath( path );
                }

                NETINFO_ITEM* net = new NETINFO_ITEM( board.get(), wxString::Format( "net_%s", aRef ) );
                board->Add( net );

                PAD* pad = new PAD( fp );
                pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
                pad->SetNumber( wxT( "1" ) );
                pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
                pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
                pad->SetLayerSet( LSET( { F_Cu } ) );
                pad->SetNet( net );
                fp->Add( pad );

                board->Add( fp );
                return fp;
            };

    // Block source: no symbol path (as after AppendBoard). Fixed order keeps the test deterministic.
    FOOTPRINT* refNC0 = makeReceptacle( wxT( "J3" ), wxT( "NC_0" ), false );
    FOOTPRINT* refNC1 = makeReceptacle( wxT( "J5" ), wxT( "NC_1" ), false );
    FOOTPRINT* refNO0 = makeReceptacle( wxT( "J6" ), wxT( "NO_0" ), false );
    FOOTPRINT* refNO1 = makeReceptacle( wxT( "J7" ), wxT( "NO_1" ), false );

    // Target refdes order is the reverse of value order, so a refdes fallback would swap NC and NO.
    FOOTPRINT* tgtNO1 = makeReceptacle( wxT( "J20" ), wxT( "NO_1" ), true );
    FOOTPRINT* tgtNO0 = makeReceptacle( wxT( "J21" ), wxT( "NO_0" ), true );
    FOOTPRINT* tgtNC1 = makeReceptacle( wxT( "J22" ), wxT( "NC_1" ), true );
    FOOTPRINT* tgtNC0 = makeReceptacle( wxT( "J23" ), wxT( "NC_0" ), true );

    auto cgRef = std::make_unique<CONNECTION_GRAPH>();
    cgRef->AddFootprint( refNC0, VECTOR2I( 0, 0 ) );
    cgRef->AddFootprint( refNC1, VECTOR2I( 0, 0 ) );
    cgRef->AddFootprint( refNO0, VECTOR2I( 0, 0 ) );
    cgRef->AddFootprint( refNO1, VECTOR2I( 0, 0 ) );
    cgRef->BuildConnectivity();

    auto cgTarget = std::make_unique<CONNECTION_GRAPH>();
    cgTarget->AddFootprint( tgtNO1, VECTOR2I( 0, 0 ) );
    cgTarget->AddFootprint( tgtNO0, VECTOR2I( 0, 0 ) );
    cgTarget->AddFootprint( tgtNC1, VECTOR2I( 0, 0 ) );
    cgTarget->AddFootprint( tgtNC0, VECTOR2I( 0, 0 ) );
    cgTarget->BuildConnectivity();

    TMATCH::COMPONENT_MATCHES                     result;
    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;
    bool                                          status = cgRef->FindIsomorphism( cgTarget.get(), result, details );

    BOOST_CHECK( status );
    BOOST_CHECK_EQUAL( result.size(), 4 );

    // Each reference must match the same-value target.
    for( const auto& [refFp, targetFp] : result )
    {
        BOOST_TEST_MESSAGE( wxString::Format( "%s (%s) -> %s (%s)", refFp->GetReference(), refFp->GetValue(),
                                              targetFp->GetReference(), targetFp->GetValue() ) );

        BOOST_CHECK_EQUAL( refFp->GetValue(), targetFp->GetValue() );
    }
}


// A sheet reused inside a repeated sheet repeats its symbol UUID, so only the inner sheet UUID
// tells instances apart (Zoho 2659)
BOOST_FIXTURE_TEST_CASE( TopoMatchTieBreaksNestedSheetInstancesByPath, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    std::unique_ptr<BOARD> board = std::make_unique<BOARD>();

    const KIID outerRef, outerTarget, inner1, inner2, symbol;

    // Unique net per footprint and one shared value, so topology and value are both a tie
    auto makePart =
            [&]( const wxString& aRef, const KIID& aOuter, const KIID& aInner ) -> FOOTPRINT*
            {
                FOOTPRINT* fp = new FOOTPRINT( board.get() );
                fp->SetFPID( LIB_ID( wxT( "TestLib" ), wxT( "R_0402" ) ) );
                fp->SetReference( aRef );
                fp->SetValue( wxT( "10k" ) );
                fp->SetPath( KIID_PATH( wxString::Format( "/%s/%s/%s", aOuter.AsString(), aInner.AsString(),
                                                          symbol.AsString() ) ) );

                NETINFO_ITEM* net = new NETINFO_ITEM( board.get(), wxString::Format( "net_%s", aRef ) );
                board->Add( net );

                PAD* pad = new PAD( fp );
                pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
                pad->SetNumber( wxT( "1" ) );
                pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
                pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
                pad->SetLayerSet( LSET( { F_Cu } ) );
                pad->SetNet( net );
                fp->Add( pad );

                board->Add( fp );
                return fp;
            };

    FOOTPRINT* ref1 = makePart( wxT( "R101" ), outerRef, inner1 );
    FOOTPRINT* ref2 = makePart( wxT( "R201" ), outerRef, inner2 );

    // Target refdes order is the reverse of instance order, so a refdes fallback pairs them crosswise
    FOOTPRINT* target2 = makePart( wxT( "R301" ), outerTarget, inner2 );
    FOOTPRINT* target1 = makePart( wxT( "R401" ), outerTarget, inner1 );

    auto cgRef = std::make_unique<CONNECTION_GRAPH>();
    cgRef->AddFootprint( ref1, VECTOR2I( 0, 0 ) );
    cgRef->AddFootprint( ref2, VECTOR2I( 0, 0 ) );
    cgRef->BuildConnectivity();

    auto cgTarget = std::make_unique<CONNECTION_GRAPH>();
    cgTarget->AddFootprint( target2, VECTOR2I( 0, 0 ) );
    cgTarget->AddFootprint( target1, VECTOR2I( 0, 0 ) );
    cgTarget->BuildConnectivity();

    TMATCH::COMPONENT_MATCHES                     result;
    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;

    BOOST_REQUIRE( cgRef->FindIsomorphism( cgTarget.get(), result, details ) );
    BOOST_CHECK( result[ref1] == target1 );
    BOOST_CHECK( result[ref2] == target2 );
}


/**
 * Same identical footprints, but run through the full Apply Design Block Layout. The destination
 * is placed as a mirror of the block, and applying must un-mirror it rather than keep the swap.
 */
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutUnmirrorsIdenticalReceptacles, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    auto makeReceptacle =
            [&]( const wxString& aRef, const wxString& aValue, const VECTOR2I& aPos,
                 bool aWithSymbolPath ) -> FOOTPRINT*
            {
                FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
                fp->SetFPID( LIB_ID( wxT( "Don-Con" ), wxT( "Mill-Max-Pin_Receptacle" ) ) );
                fp->SetReference( aRef );
                fp->SetValue( aValue );
                fp->SetPosition( aPos );

                if( aWithSymbolPath )
                {
                    KIID_PATH path;
                    path.push_back( KIID() );
                    fp->SetPath( path );
                }

                NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), wxString::Format( "net_%s", aRef ) );
                m_board->Add( net );

                PAD* pad = new PAD( fp );
                pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
                pad->SetNumber( wxT( "1" ) );
                pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
                pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
                pad->SetLayerSet( LSET( { F_Cu } ) );
                pad->SetNet( net );
                pad->SetPosition( aPos );
                fp->Add( pad );

                m_board->Add( fp );
                return fp;
            };

    auto mm =
            []( double a, double b )
            {
                return VECTOR2I( pcbIUScale.mmToIU( a ), pcbIUScale.mmToIU( b ) );
            };

    // Signed area of NC_0, NC_1, NO_0. Same sign as the block is correct, opposite sign is a mirror.
    auto chirality =
            []( const VECTOR2I& aNC0, const VECTOR2I& aNC1, const VECTOR2I& aNO0 ) -> double
            {
                return (double) ( aNC1.x - aNC0.x ) * ( aNO0.y - aNC0.y ) - (double) ( aNC1.y - aNC0.y ) * ( aNO0.x - aNC0.x );
            };

    // Block source: the reference arrangement, no symbol path (as after AppendBoard).
    FOOTPRINT* srcNC0 = makeReceptacle( wxT( "J3" ), wxT( "NC_0" ), mm( 0, 0 ), false );
    FOOTPRINT* srcNC1 = makeReceptacle( wxT( "J5" ), wxT( "NC_1" ), mm( 0, 7.9 ), false );
    FOOTPRINT* srcNO0 = makeReceptacle( wxT( "J6" ), wxT( "NO_0" ), mm( -3.58, 2.28 ), false );
    FOOTPRINT* srcNO1 = makeReceptacle( wxT( "J7" ), wxT( "NO_1" ), mm( 3.58, 5.62 ), false );

    const double srcChir = chirality( srcNC0->GetPosition(), srcNC1->GetPosition(), srcNO0->GetPosition() );

    // Destination placed as a mirror (NO_0 / NO_1 reflected across the NC axis).
    FOOTPRINT* dstNC0 = makeReceptacle( wxT( "J8" ), wxT( "NC_0" ), mm( 40, 40 ), true );
    FOOTPRINT* dstNC1 = makeReceptacle( wxT( "J9" ), wxT( "NC_1" ), mm( 40, 47.9 ), true );
    FOOTPRINT* dstNO0 = makeReceptacle( wxT( "J10" ), wxT( "NO_0" ), mm( 43.58, 42.28 ), true );
    FOOTPRINT* dstNO1 = makeReceptacle( wxT( "J11" ), wxT( "NO_1" ), mm( 36.42, 45.62 ), true );

    BOOST_REQUIRE_LT( srcChir * chirality( dstNC0->GetPosition(), dstNC1->GetPosition(), dstNO0->GetPosition() ), 0.0 );

    PCB_GROUP* destGroup = new PCB_GROUP( m_board.get() );
    destGroup->SetName( wxT( "Pin receptacles for safety switch" ) );

    for( FOOTPRINT* fp : { dstNC0, dstNC1, dstNO0, dstNO1 } )
        destGroup->AddItem( fp );

    m_board->Add( destGroup );

    RULE_AREA dbRA;
    dbRA.m_sourceType = PLACEMENT_SOURCE_T::DESIGN_BLOCK;

    for( FOOTPRINT* fp : { srcNC0, srcNC1, srcNO0, srcNO1 } )
    {
        dbRA.m_components.insert( fp );
        dbRA.m_designBlockItems.insert( fp );
    }

    dbRA.m_zone = new ZONE( m_board.get() );
    dbRA.m_zone->SetIsRuleArea( true );
    dbRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    dbRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain( BOX2I::ByCorners( mm( -6, -3 ), mm( 6, 11 ) ) ) );

    RULE_AREA destRA;
    destRA.m_sourceType = PLACEMENT_SOURCE_T::GROUP_PLACEMENT;

    for( FOOTPRINT* fp : { dstNC0, dstNC1, dstNO0, dstNO1 } )
        destRA.m_components.insert( fp );

    destRA.m_zone = new ZONE( m_board.get() );
    destRA.m_zone->SetIsRuleArea( true );
    destRA.m_zone->SetLayerSet( LSET::AllCuMask() );
    destRA.m_zone->AddPolygon( KIGEOM::BoxToLineChain( BOX2I::ByCorners( mm( 33, 37 ), mm( 47, 51 ) ) ) );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = false,
                                   .m_connectedRoutingOnly = false,
                                   .m_copyPlacement = true,
                                   .m_copyOtherItems = false,
                                   .m_groupItems = false,
                                   .m_includeLockedItems = true };

    int result = mtTool->RepeatLayout( TOOL_EVENT(), dbRA, destRA, opts );
    BOOST_REQUIRE_MESSAGE( result >= 0, "RepeatLayout failed" );

    delete dbRA.m_zone;
    delete destRA.m_zone;

    const double dstChir = chirality( dstNC0->GetPosition(), dstNC1->GetPosition(), dstNO0->GetPosition() );

    BOOST_TEST_MESSAGE( wxString::Format( wxT( "block chirality %.0f, destination chirality after apply %.0f" ),
                                          srcChir, dstChir ) );

    BOOST_CHECK_MESSAGE( srcChir * dstChir > 0.0, "Applied layout left the receptacles mirrored (NC/NO swapped)" );

    // Without an anchor the block's first part by reference holds its place
    BOOST_CHECK_EQUAL( dstNC0->GetPosition(), mm( 40, 40 ) );
}


/**
 * Issue 24019: a global rail with an uneven per-channel pad count (a config strap tied to GND in
 * some instances, another rail in others) must be excluded from the topology comparison for every
 * pairing, not just the targets that carry two or more pads on it, or isomorphic channels fail to
 * match.  Channel 3 straps to +3V3, leaving one lone GND pad; channel 2 must still match it.
 */
BOOST_FIXTURE_TEST_CASE( CheckRACompatGlobalRailAcrossChannels, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    auto addNet =
            [&]( const wxString& aName ) -> int
            {
                NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), aName );
                m_board->Add( net );
                return net->GetNetCode();
            };

    const int netGnd = addNet( wxT( "GND" ) );
    const int netVcc = addNet( wxT( "+3V3" ) );

    const LIB_ID icId( wxT( "TestLib" ), wxT( "SOT-23-6" ) );
    const LIB_ID rId( wxT( "TestLib" ), wxT( "R_0402" ) );

    // Each channel is an IC (OUT + GND) and a config resistor strapped to a rail: GND in channels
    // 1 and 2, +3V3 in channel 3.  That strap difference is intentional and must not defeat the match.
    auto makeChannel =
            [&]( int aIdx, int aStrapNet ) -> ZONE*
            {
                const int netOut = addNet( wxString::Format( wxT( "Net-(U%d-OUT)" ), aIdx ) );
                const int netCfg = addNet( wxString::Format( wxT( "Net-(U%d-CFG)" ), aIdx ) );

                auto addPad =
                        [&]( FOOTPRINT* aFp, const wxString& aNumber, int aNetCode )
                        {
                            PAD* pad = new PAD( aFp );
                            pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
                            pad->SetNumber( aNumber );
                            pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
                            pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1 ),
                                                                          pcbIUScale.mmToIU( 1 ) ) );
                            pad->SetLayerSet( LSET( { F_Cu } ) );
                            pad->SetNetCode( aNetCode );
                            aFp->Add( pad );
                        };

                FOOTPRINT* ic = new FOOTPRINT( m_board.get() );
                ic->SetFPID( icId );
                ic->SetReference( wxString::Format( wxT( "U%d" ), aIdx ) );
                m_board->Add( ic );
                addPad( ic, wxT( "1" ), netOut );
                addPad( ic, wxT( "2" ), netGnd );

                FOOTPRINT* r = new FOOTPRINT( m_board.get() );
                r->SetFPID( rId );
                r->SetReference( wxString::Format( wxT( "R%d" ), aIdx ) );
                m_board->Add( r );
                addPad( r, wxT( "1" ), netCfg );
                addPad( r, wxT( "2" ), aStrapNet );

                ZONE* zone = new ZONE( m_board.get() );
                m_board->Add( zone );

                return zone;
            };

    std::vector<std::pair<int, int>> channelStraps = { { 1, netGnd }, { 2, netGnd }, { 3, netVcc } };
    std::vector<ZONE*>               zones;

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    RULE_AREAS_DATA* ruleData = mtTool->GetData();
    ruleData->m_areas.reserve( channelStraps.size() );

    for( const auto& [idx, strap] : channelStraps )
    {
        ZONE* zone = makeChannel( idx, strap );
        zones.push_back( zone );

        RULE_AREA ra;
        ra.m_zone = zone;
        ra.m_ruleName = wxString::Format( wxT( "Channel %d" ), idx );

        for( FOOTPRINT* fp : m_board->Footprints() )
        {
            if( fp->GetReference() == wxString::Format( wxT( "U%d" ), idx )
                || fp->GetReference() == wxString::Format( wxT( "R%d" ), idx ) )
            {
                ra.m_components.insert( fp );
            }
        }

        ruleData->m_areas.push_back( ra );
    }

    // Before the fix, channel 3's lone GND pad hid the rail from that pairing and the match failed.
    int status = mtTool->CheckRACompatibility( zones[1] );
    BOOST_REQUIRE_EQUAL( status, 0 );

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_zone == zones[1] )
            continue;

        auto it = ruleData->m_compatMap.find( &ra );
        BOOST_REQUIRE( it != ruleData->m_compatMap.end() );

        for( const wxString& reason : it->second.m_mismatchReasons )
            BOOST_TEST_MESSAGE( wxString::Format( "%s: %s", ra.m_ruleName, reason ) );

        BOOST_CHECK_MESSAGE( it->second.m_isOk,
                             wxString::Format( "Channel 2 must match %s", ra.m_ruleName ) );
    }
}


/**
 * A duplicate rule area over a channel's footprints must not make that channel's own nets look
 * global.  Channels 1 and 2 genuinely differ on a local net, so the match must still fail even with
 * a second area covering channel 1.
 */
BOOST_FIXTURE_TEST_CASE( CheckRACompatOverlappingAreaKeepsLocalNet, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    auto addNet =
            [&]( const wxString& aName ) -> int
            {
                NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), aName );
                m_board->Add( net );
                return net->GetNetCode();
            };

    const int netGnd = addNet( wxT( "GND" ) );

    const LIB_ID icId( wxT( "TestLib" ), wxT( "SOT-23-6" ) );
    const LIB_ID rId( wxT( "TestLib" ), wxT( "R_0402" ) );

    auto addPad =
            [&]( FOOTPRINT* aFp, const wxString& aNumber, int aNetCode )
            {
                PAD* pad = new PAD( aFp );
                pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
                pad->SetNumber( aNumber );
                pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
                pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
                pad->SetLayerSet( LSET( { F_Cu } ) );
                pad->SetNetCode( aNetCode );
                aFp->Add( pad );
            };

    auto makeFp =
            [&]( const LIB_ID& aFpId, const wxString& aRef ) -> FOOTPRINT*
            {
                FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
                fp->SetFPID( aFpId );
                fp->SetReference( aRef );
                m_board->Add( fp );
                return fp;
            };

    // Channel 1: U1 pad 1 and R1 pad 1 share a per-channel net, giving that net two internal pads.
    const int netLocal1 = addNet( wxT( "Net-(U1-SIG)" ) );
    FOOTPRINT* u1 = makeFp( icId, wxT( "U1" ) );
    addPad( u1, wxT( "1" ), netLocal1 );
    addPad( u1, wxT( "2" ), netGnd );
    FOOTPRINT* r1 = makeFp( rId, wxT( "R1" ) );
    addPad( r1, wxT( "1" ), netLocal1 );
    addPad( r1, wxT( "2" ), netGnd );

    // Channel 2: U2 pad 1 is on its own net, so R2 does not share it -- a real difference from
    // channel 1 that must be reported as a mismatch.
    const int netLocal2a = addNet( wxT( "Net-(U2-SIG)" ) );
    const int netLocal2b = addNet( wxT( "Net-(R2-SIG)" ) );
    FOOTPRINT* u2 = makeFp( icId, wxT( "U2" ) );
    addPad( u2, wxT( "1" ), netLocal2a );
    addPad( u2, wxT( "2" ), netGnd );
    FOOTPRINT* r2 = makeFp( rId, wxT( "R2" ) );
    addPad( r2, wxT( "1" ), netLocal2b );
    addPad( r2, wxT( "2" ), netGnd );

    ZONE* zone1 = new ZONE( m_board.get() );
    m_board->Add( zone1 );
    ZONE* zone2 = new ZONE( m_board.get() );
    m_board->Add( zone2 );
    ZONE* zoneDup = new ZONE( m_board.get() );
    m_board->Add( zoneDup );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    RULE_AREAS_DATA* ruleData = mtTool->GetData();
    ruleData->m_areas.reserve( 3 );

    RULE_AREA ra1;
    ra1.m_zone = zone1;
    ra1.m_ruleName = wxT( "Channel 1" );
    ra1.m_components = { u1, r1 };
    ruleData->m_areas.push_back( ra1 );

    RULE_AREA ra2;
    ra2.m_zone = zone2;
    ra2.m_ruleName = wxT( "Channel 2" );
    ra2.m_components = { u2, r2 };
    ruleData->m_areas.push_back( ra2 );

    // A second rule area over channel 1's footprints.  Counting it as a distinct channel would make
    // Net-(U1-SIG) look global (two areas carry it) and hide the difference from channel 2.
    RULE_AREA raDup;
    raDup.m_zone = zoneDup;
    raDup.m_ruleName = wxT( "Channel 1 duplicate" );
    raDup.m_components = { u1, r1 };
    ruleData->m_areas.push_back( raDup );

    int status = mtTool->CheckRACompatibility( zone1 );
    BOOST_REQUIRE_EQUAL( status, 0 );

    RULE_AREA* channel2 = nullptr;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_zone == zone2 )
            channel2 = &ra;
    }

    BOOST_REQUIRE( channel2 != nullptr );

    auto it = ruleData->m_compatMap.find( channel2 );
    BOOST_REQUIRE( it != ruleData->m_compatMap.end() );

    BOOST_CHECK_MESSAGE( !it->second.m_isOk,
                         "Channel 1 and channel 2 differ on a local net and must not match; an "
                         "overlapping rule area must not hide that net by marking it global" );
}


// A sheet that holds only sub-sheets must still be offered as a channel and gather every
// footprint below it, not just the deepest sheet of each footprint.
BOOST_FIXTURE_TEST_CASE( MultichannelNestedSheetChannels, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "multichannel_nested", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    RULE_AREA* first = findSheetRuleAreaByPath( mtTool, wxT( "/FirstChannel/" ) );
    RULE_AREA* second = findSheetRuleAreaByPath( mtTool, wxT( "/SecondChannel/" ) );

    BOOST_REQUIRE( first );
    BOOST_REQUIRE( second );

    BOOST_CHECK_EQUAL( first->m_components.size(), 32 );
    BOOST_CHECK_EQUAL( second->m_components.size(), 32 );

    // Leaf sheets still work.
    RULE_AREA* leaf = findSheetRuleAreaByPath( mtTool, wxT( "/FirstChannel/Common emitter amplifier/" ) );
    BOOST_REQUIRE( leaf );
    BOOST_CHECK_EQUAL( leaf->m_components.size(), 8 );

    // The root is not a channel.
    BOOST_CHECK( findSheetRuleAreaByPath( mtTool, wxT( "/" ) ) == nullptr );
    BOOST_CHECK( findSheetRuleAreaByPath( mtTool, wxEmptyString ) == nullptr );
}


// A group that wraps several sub-groups must be offered as a channel and gather every
// footprint below it, same as the sheet case.
BOOST_FIXTURE_TEST_CASE( MultichannelNestedGroupChannels, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "multichannel_nested", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    RULE_AREA* first = findGroupRuleAreaByName( mtTool, wxT( "FirstChannel" ) );
    RULE_AREA* second = findGroupRuleAreaByName( mtTool, wxT( "SecondChannel" ) );

    BOOST_REQUIRE( first );
    BOOST_REQUIRE( second );

    BOOST_CHECK_EQUAL( first->m_components.size(), 32 );
    BOOST_CHECK_EQUAL( second->m_components.size(), 32 );

    // The inner sub-groups still work.
    RULE_AREA* sub = findGroupRuleAreaByName( mtTool, wxT( "Common emitter amplifier1 (/FirstChannel/)" ) );
    BOOST_REQUIRE( sub );
    BOOST_CHECK_EQUAL( sub->m_components.size(), 8 );
}


BOOST_FIXTURE_TEST_CASE( RuleAreaGroupSourcesWithWildcardsAndApostrophes, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "multichannel_nested", m_board );

    PCB_GROUP* first = nullptr;
    PCB_GROUP* second = nullptr;

    for( PCB_GROUP* group : m_board->Groups() )
    {
        if( group->GetName() == wxT( "FirstChannel" ) )
            first = group;
        else if( group->GetName() == wxT( "SecondChannel" ) )
            second = group;
    }

    BOOST_REQUIRE( first && second );

    first->SetName( wxT( "Channel'*" ) );
    second->SetName( wxT( "Channel'Other" ) );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    RULE_AREA* candidate = findGroupRuleAreaByName( mtTool, wxT( "Channel'*" ) );
    BOOST_REQUIRE( candidate );
    BOOST_REQUIRE_EQUAL( candidate->m_components.size(), 64 );

    std::set<FOOTPRINT*> expected = candidate->m_components;
    candidate->m_generateEnabled = true;

    mtTool->AutogenerateRuleAreas( TOOL_EVENT() );
    mtTool->FindExistingRuleAreas();

    RULE_AREA* area = findRuleAreaByPlacementGroup( mtTool, wxT( "Channel'*" ) );
    BOOST_REQUIRE( area && area->m_zone );
    BOOST_CHECK( area->m_components == expected );

    BOX2I outlineBounds = area->m_zone->Outline()->BBox();

    for( FOOTPRINT* fp : expected )
        BOOST_CHECK( outlineBounds.Contains( fp->GetPosition() ) );
}


// Sheet-level Repeat Layout with "group items" enabled must still reproduce tuning meanders
// as generators in the target, not flatten them to loose tracks.
BOOST_FIXTURE_TEST_CASE( RepeatLayoutSheetCopiesMeandersWhole, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "multichannel_nested", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    auto ruleData = mtTool->GetData();
    ruleData->m_replaceExisting = true;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_sourceType == PLACEMENT_SOURCE_T::SHEETNAME
            && ( ra.m_sheetPath == wxT( "/FirstChannel/" ) || ra.m_sheetPath == wxT( "/SecondChannel/" ) ) )
        {
            ra.m_generateEnabled = true;
        }
    }

    TOOL_EVENT dummy;
    mtTool->AutogenerateRuleAreas( dummy );
    mtTool->FindExistingRuleAreas();

    RULE_AREA* source = findRuleAreaByPlacementGroup( mtTool, wxT( "/FirstChannel/" ) );
    RULE_AREA* target = findRuleAreaByPlacementGroup( mtTool, wxT( "/SecondChannel/" ) );

    BOOST_REQUIRE( source && source->m_zone );
    BOOST_REQUIRE( target && target->m_zone );

    // Keep only the source channel's meanders so the copy delta is unambiguous.
    std::vector<PCB_GENERATOR*> strip;

    for( PCB_GENERATOR* gen : m_board->Generators() )
    {
        if( gen->GetGeneratorType() != wxT( "tuning_pattern" ) )
            continue;

        if( !gen->HitTest( source->m_zone->Outline()->COutline( 0 ), false ) )
            strip.push_back( gen );
    }

    for( PCB_GENERATOR* gen : strip )
    {
        for( EDA_ITEM* member : gen->GetItems() )
        {
            if( member->IsBOARD_ITEM() )
                static_cast<BOARD_ITEM*>( member )->SetParentGroup( nullptr );
        }

        m_board->Remove( gen );
    }

    int sourceMeanders = countTuningGensInArea( m_board.get(), source->m_zone );
    BOOST_REQUIRE( sourceMeanders > 0 );
    BOOST_REQUIRE_EQUAL( countTuningGensInArea( m_board.get(), target->m_zone ), 0 );

    ruleData->m_options.m_groupItems = true;

    mtTool->CheckRACompatibility( source->m_zone );
    ruleData->m_compatMap[target].m_doCopy = true;

    int result = mtTool->RepeatLayout( TOOL_EVENT(), source->m_zone );
    BOOST_REQUIRE( result >= 0 );

    BOOST_CHECK_EQUAL( countTuningGensInArea( m_board.get(), target->m_zone ), sourceMeanders );
}


// A sheet placement area outline must cover the channel's grouped content (meanders), not just
// its footprints, otherwise routing that extends past the parts is left behind on repeat.
BOOST_FIXTURE_TEST_CASE( SheetRuleAreaOutlineCoversMeanders, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "multichannel_nested", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    auto ruleData = mtTool->GetData();
    ruleData->m_replaceExisting = true;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_sourceType == PLACEMENT_SOURCE_T::SHEETNAME
            && ( ra.m_sheetPath == wxT( "/FirstChannel/" ) || ra.m_sheetPath == wxT( "/SecondChannel/" ) ) )
        {
            ra.m_generateEnabled = true;
            }
    }

    TOOL_EVENT dummy;
    mtTool->AutogenerateRuleAreas( dummy );
    mtTool->FindExistingRuleAreas();

    RULE_AREA* source = findRuleAreaByPlacementGroup( mtTool, wxT( "/FirstChannel/" ) );
    BOOST_REQUIRE( source && source->m_zone );

    std::set<EDA_GROUP*> groups;

    for( FOOTPRINT* fp : source->m_components )
    {
        for( EDA_GROUP* g = fp->GetParentGroup(); g; g = g->AsEdaItem()->GetParentGroup() )
            groups.insert( g );
    }

    int checked = 0;

    for( EDA_GROUP* g : groups )
    {
        for( EDA_ITEM* member : g->GetItems() )
        {
            if( member->Type() != PCB_GENERATOR_T )
                continue;

            BOX2I bb = static_cast<PCB_GENERATOR*>( member )->GetBoundingBox();

            BOOST_CHECK( source->m_zone->Outline()->Contains( bb.GetOrigin() ) );
            BOOST_CHECK( source->m_zone->Outline()->Contains( bb.GetEnd() ) );
            checked++;
        }
    }

    BOOST_REQUIRE( checked > 0 );
}


// Sheet-level Repeat Layout must reproduce the design-block GND zones in the target channel.
BOOST_FIXTURE_TEST_CASE( RepeatLayoutSheetCopiesBlockZones, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "multichannel_nested", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    auto ruleData = mtTool->GetData();
    ruleData->m_replaceExisting = true;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_sourceType == PLACEMENT_SOURCE_T::SHEETNAME
            && ( ra.m_sheetPath == wxT( "/FirstChannel/" ) || ra.m_sheetPath == wxT( "/SecondChannel/" ) ) )
        {
            ra.m_generateEnabled = true;
        }
    }

    TOOL_EVENT dummy;
    mtTool->AutogenerateRuleAreas( dummy );
    mtTool->FindExistingRuleAreas();

    RULE_AREA* source = findRuleAreaByPlacementGroup( mtTool, wxT( "/FirstChannel/" ) );
    RULE_AREA* target = findRuleAreaByPlacementGroup( mtTool, wxT( "/SecondChannel/" ) );

    BOOST_REQUIRE( source && source->m_zone );
    BOOST_REQUIRE( target && target->m_zone );

    // After the repeat the target should mirror the source's block zones.
    int expected = countCopperZonesInArea( m_board.get(), source->m_zone );
    BOOST_REQUIRE( expected > 0 );

    // Clear the target channel's zones so the copy delta is unambiguous.
    std::vector<ZONE*> stripZones;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetIsRuleArea() )
            continue;

        if( target->m_zone->Outline()->Contains( zone->Outline()->COutline( 0 ).Centre() ) )
            stripZones.push_back( zone );
    }

    for( ZONE* zone : stripZones )
    {
        if( EDA_GROUP* group = zone->GetParentGroup() )
            group->RemoveItem( zone );

        m_board->Remove( zone );
    }

    BOOST_REQUIRE_EQUAL( countCopperZonesInArea( m_board.get(), target->m_zone ), 0 );

    mtTool->CheckRACompatibility( source->m_zone );
    ruleData->m_compatMap[target].m_doCopy = true;

    int result = mtTool->RepeatLayout( TOOL_EVENT(), source->m_zone );
    BOOST_REQUIRE( result >= 0 );

    BOOST_CHECK_EQUAL( countCopperZonesInArea( m_board.get(), target->m_zone ), expected );
}


// The two channels must match by topology so one can be repeated onto the other.
BOOST_FIXTURE_TEST_CASE( MultichannelNestedChannelTopologyMatches, MULTICHANNEL_TEST_FIXTURE )
{
    using TMATCH::CONNECTION_GRAPH;

    KI_TEST::LoadBoard( m_settingsManager, "multichannel_nested", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    RULE_AREA* first = findSheetRuleAreaByPath( mtTool, wxT( "/FirstChannel/" ) );
    RULE_AREA* second = findSheetRuleAreaByPath( mtTool, wxT( "/SecondChannel/" ) );

    BOOST_REQUIRE( first );
    BOOST_REQUIRE( second );

    auto cgRef = CONNECTION_GRAPH::BuildFromFootprintSet( first->m_components, second->m_components );
    auto cgTarget = CONNECTION_GRAPH::BuildFromFootprintSet( second->m_components, first->m_components );

    TMATCH::COMPONENT_MATCHES                     result;
    std::vector<TMATCH::TOPOLOGY_MISMATCH_REASON> details;
    bool                                          status = cgRef->FindIsomorphism( cgTarget.get(), result, details );

    BOOST_CHECK( status );
    BOOST_CHECK( details.empty() );
}


/**
 * A channel placed as a sheet must include the tracks connecting its design blocks in the
 * generated rule area outline. Those tracks are loose at the sheet level, not in any group,
 * so before the fix the outline hugged the footprints and a track bulging past them fell
 * outside the area and was not repeated to other channels (issue 24983).
 */
BOOST_FIXTURE_TEST_CASE( GenerateSheetRAIncludesLooseInterBlockRouting, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    BOARD* board = m_board.get();

    board->Add( new NETINFO_ITEM( board, wxT( "N1" ), 1 ) );

    auto addFootprint =
            [&]( const wxString& aRef, const VECTOR2I& aPos )
            {
                FOOTPRINT* fp = new FOOTPRINT( board );
                fp->SetReference( aRef );
                fp->SetFPID( LIB_ID( wxT( "lib" ), wxT( "R_0402" ) ) );
                fp->SetSheetname( wxT( "/ChannelA/" ) );
                fp->SetSheetfile( wxT( "channelA.kicad_sch" ) );

                PAD* pad = new PAD( fp );
                pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
                pad->SetNumber( wxT( "1" ) );
                pad->SetAttribute( PAD_ATTRIB::SMD );
                pad->SetLayerSet( LSET( { F_Cu } ) );
                pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1.0 ), pcbIUScale.mmToIU( 1.0 ) ) );
                fp->Add( pad );

                fp->SetPosition( aPos );
                board->Add( fp );

                pad->SetNetCode( 1 );
            };

    addFootprint( wxT( "R1" ), VECTOR2I( 0, 0 ) );
    addFootprint( wxT( "R2" ), VECTOR2I( pcbIUScale.mmToIU( 10.0 ), 0 ) );

    // Track on the channel-local net, detouring far south of the footprints.
    PCB_TRACK* track = new PCB_TRACK( board );
    track->SetLayer( F_Cu );
    track->SetWidth( pcbIUScale.mmToIU( 0.25 ) );
    track->SetStart( VECTOR2I( 0, 0 ) );
    track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 5.0 ), pcbIUScale.mmToIU( 30.0 ) ) );
    board->Add( track );
    track->SetNetCode( 1 );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( board, nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    auto ruleData = mtTool->GetData();
    ruleData->m_replaceExisting = true;

    RULE_AREA* channelRA = findSheetRuleAreaByPath( mtTool, wxT( "/ChannelA/" ) );
    BOOST_REQUIRE( channelRA != nullptr );
    channelRA->m_generateEnabled = true;

    TOOL_EVENT dummyEvent;
    mtTool->AutogenerateRuleAreas( dummyEvent );

    ZONE* raZone = nullptr;

    for( ZONE* zone : board->Zones() )
    {
        if( zone->GetIsRuleArea() && zone->GetZoneName() == wxT( "auto-placement-area-/ChannelA/" ) )
        {
            raZone = zone;
            break;
        }
    }

    BOOST_REQUIRE( raZone != nullptr );

    // A point on the bulging track, well past the footprint band.
    VECTOR2I onTrack( pcbIUScale.mmToIU( 2.5 ), pcbIUScale.mmToIU( 15.0 ) );

    BOOST_CHECK_MESSAGE( raZone->Outline()->Contains( onTrack ),
                         "Sheet rule area outline must enclose loose inter-block routing (issue 24983)" );
}


/**
 * Test that repeat layout copies pad settings (zone connection style, clearance, 
 * solder mask margin, thermal spoke width) from the reference channel to the
 * target channel (issue 25244).
 */
BOOST_FIXTURE_TEST_CASE( RepeatLayoutCopiesPadOverrides, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22548/issue22548", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->FindExistingRuleAreas();

    auto ruleData = mtTool->GetData();

    RULE_AREA* refArea = nullptr;
    RULE_AREA* targetArea = nullptr;

    for( RULE_AREA& ra : ruleData->m_areas )
    {
        if( ra.m_ruleName.Contains( wxT( "Untitled Sheet/" ) ) )
            refArea = &ra;
        else if( ra.m_ruleName.Contains( wxT( "Untitled Sheet1/" ) ) )
            targetArea = &ra;
    }

    BOOST_REQUIRE( refArea );
    BOOST_REQUIRE( targetArea );

    FOOTPRINT* refFP = nullptr;
    FOOTPRINT* targetFP = nullptr;

    for( FOOTPRINT* fp : refArea->m_components )
    {
        if( fp->GetReference() == wxT( "U1" ) )
            refFP = fp;
    }

    for( FOOTPRINT* fp : targetArea->m_components )
    {
        if( fp->GetReference() == wxT( "U2" ) )
            targetFP = fp;
    }

    BOOST_REQUIRE( refFP );
    BOOST_REQUIRE( targetFP );

    PAD* refPad = refFP->FindPadByNumber( wxT( "1" ) );

    BOOST_REQUIRE( refPad );

    refPad->SetLocalZoneConnection( PADSTACK::ALL_LAYERS, ZONE_CONNECTION::NONE );
    refPad->SetLocalSolderMaskMargin( pcbIUScale.mmToIU( 0.15 ) );

    BOOST_REQUIRE( targetFP->FindPadByNumber( wxT( "1" ) )->GetLocalZoneConnection( PADSTACK::TEMP_ALL_LAYERS )
                    == ZONE_CONNECTION::INHERITED );

    mtTool->CheckRACompatibility( refArea->m_zone );

    ruleData->m_compatMap[targetArea].m_doCopy = true;
    ruleData->m_options.m_copyPlacement = true;

    BOOST_REQUIRE( mtTool->RepeatLayout( TOOL_EVENT(), refArea->m_zone ) >= 0 );

    PAD* targetPad = targetFP->FindPadByNumber( wxT( "1" ) );

    BOOST_REQUIRE( targetPad );

    BOOST_CHECK( targetPad->GetLocalZoneConnection( PADSTACK::ALL_LAYERS ) == ZONE_CONNECTION::NONE );
    BOOST_CHECK( targetPad->GetLocalSolderMaskMargin() == refPad->GetLocalSolderMaskMargin() );
}


static std::vector<PCB_GROUP*> findGroupsByName( BOARD* aBoard, const wxString& aName )
{
    std::vector<PCB_GROUP*> found;

    for( PCB_GROUP* group : aBoard->Groups() )
    {
        if( group->GetName() == aName )
            found.push_back( group );
    }

    return found;
}


static std::set<FOOTPRINT*> collectFootprints( const PCB_GROUP* aGroup )
{
    std::set<FOOTPRINT*> footprints;

    aGroup->RunOnChildren(
            [&]( BOARD_ITEM* child )
            {
                if( child->Type() == PCB_FOOTPRINT_T )
                    footprints.insert( static_cast<FOOTPRINT*>( child ) );
            },
            RECURSE_MODE::RECURSE );

    return footprints;
}


static void checkGroupChannelRepeatLayout( SETTINGS_MANAGER& aSettingsManager, std::unique_ptr<BOARD>& aBoard,
                                           bool aGroupItems )
{
    KI_TEST::LoadBoard( aSettingsManager, "multichannel_nested", aBoard );

    const wxString sourceChannel = wxT( "ChanA" );
    const wxString targetChannel = wxT( "ChanB" );

    // A schematic group linked to a placement area holds its footprints directly.
    const std::pair<wxString, wxString> channels[] = { { wxT( "FirstChannel" ), sourceChannel },
                                                       { wxT( "SecondChannel" ), targetChannel } };

    for( const auto& [nested, flat] : channels )
    {
        std::vector<PCB_GROUP*> found = findGroupsByName( aBoard.get(), nested );

        BOOST_REQUIRE_EQUAL( found.size(), 1 );

        std::set<FOOTPRINT*> footprints = collectFootprints( found[0] );

        BOOST_REQUIRE( !footprints.empty() );

        PCB_GROUP* channelGroup = new PCB_GROUP( aBoard.get() );
        channelGroup->SetName( flat );

        for( FOOTPRINT* fp : footprints )
            channelGroup->AddItem( fp );

        aBoard->Add( channelGroup );
    }

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;

    toolMgr.SetEnvironment( aBoard.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    for( const wxString& name : { sourceChannel, targetChannel } )
    {
        RULE_AREA* candidate = findGroupRuleAreaByName( mtTool, name );

        BOOST_REQUIRE( candidate );

        candidate->m_generateEnabled = true;
    }

    mtTool->AutogenerateRuleAreas( TOOL_EVENT() );
    mtTool->FindExistingRuleAreas();

    RULE_AREA* refArea = findRuleAreaByPlacementGroup( mtTool, sourceChannel );
    RULE_AREA* targetArea = findRuleAreaByPlacementGroup( mtTool, targetChannel );

    BOOST_REQUIRE( refArea && targetArea );

    // Both areas have to be driven by a group, or the test proves nothing.
    BOOST_REQUIRE( refArea->m_zone->GetPlacementAreaSourceType() == PLACEMENT_SOURCE_T::GROUP_PLACEMENT );
    BOOST_REQUIRE( targetArea->m_zone->GetPlacementAreaSourceType() == PLACEMENT_SOURCE_T::GROUP_PLACEMENT );

    std::vector<PCB_GROUP*> targetGroups = findGroupsByName( aBoard.get(), targetChannel );

    BOOST_REQUIRE_EQUAL( targetGroups.size(), 1 );

    const std::set<FOOTPRINT*> targetFootprints = collectFootprints( targetGroups[0] );

    mtTool->CheckRACompatibility( refArea->m_zone );

    for( auto& [area, compatData] : mtTool->GetData()->m_compatMap )
        compatData.m_doCopy = true;

    REPEAT_LAYOUT_OPTIONS& opts = mtTool->GetData()->m_options;

    opts.m_copyPlacement = true;
    opts.m_copyRouting = true;
    opts.m_copyOtherItems = true;
    opts.m_includeLockedItems = true;
    opts.m_groupItems = aGroupItems;

    // Every footprint of the target channel takes part, so the copy really does reach its group.
    const RULE_AREA_COMPAT_DATA& compat = mtTool->GetData()->m_compatMap.at( targetArea );

    BOOST_REQUIRE( compat.m_isOk );
    BOOST_REQUIRE_EQUAL( compat.m_matchingComponents.size(), targetFootprints.size() );

    BOOST_REQUIRE( mtTool->RepeatLayout( TOOL_EVENT(), refArea->m_zone ) >= 0 );

    // Nothing else may carry the source channel's name.
    BOOST_CHECK_EQUAL( findGroupsByName( aBoard.get(), sourceChannel ).size(), 1 );

    targetGroups = findGroupsByName( aBoard.get(), targetChannel );

    BOOST_REQUIRE_EQUAL( targetGroups.size(), 1 );
    BOOST_CHECK( collectFootprints( targetGroups[0] ) == targetFootprints );
}


// Repeat Layout must leave the group a target placement area is named after alone (issue 25622).
BOOST_FIXTURE_TEST_CASE( RepeatLayoutGroupAreaKeepsTargetGroup, MULTICHANNEL_TEST_FIXTURE )
{
    checkGroupChannelRepeatLayout( m_settingsManager, m_board, false );
}


// With "group items" the copies join the channel's own group instead of a new one (issue 25622).
BOOST_FIXTURE_TEST_CASE( RepeatLayoutGroupAreaGroupsIntoTargetGroup, MULTICHANNEL_TEST_FIXTURE )
{
    checkGroupChannelRepeatLayout( m_settingsManager, m_board, true );
}


// Repeating onto a group of design-block groups must leave each footprint in its block group
BOOST_FIXTURE_TEST_CASE( RepeatLayoutGroupAreaKeepsNestedGroups, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "multichannel_nested", m_board );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    for( const wxString& name : { wxString( wxT( "FirstChannel" ) ), wxString( wxT( "SecondChannel" ) ) } )
    {
        RULE_AREA* candidate = findGroupRuleAreaByName( mtTool, name );
        BOOST_REQUIRE( candidate );
        candidate->m_generateEnabled = true;
    }

    mtTool->AutogenerateRuleAreas( TOOL_EVENT() );
    mtTool->FindExistingRuleAreas();

    RULE_AREA* refArea = findRuleAreaByPlacementGroup( mtTool, wxT( "FirstChannel" ) );
    RULE_AREA* targetArea = findRuleAreaByPlacementGroup( mtTool, wxT( "SecondChannel" ) );
    BOOST_REQUIRE( refArea && targetArea );

    std::vector<PCB_GROUP*> refGroups = findGroupsByName( m_board.get(), wxT( "FirstChannel" ) );
    std::vector<PCB_GROUP*> targetGroups = findGroupsByName( m_board.get(), wxT( "SecondChannel" ) );
    BOOST_REQUIRE_EQUAL( refGroups.size(), 1 );
    BOOST_REQUIRE_EQUAL( targetGroups.size(), 1 );

    auto countTracks = [&]( PCB_GROUP* aGroup )
    {
        return std::count_if( m_board->Tracks().begin(), m_board->Tracks().end(),
                              [&]( PCB_TRACK* aTrack )
                              {
                                  return aGroup->ContainsItem( aTrack );
                              } );
    };

    long refTracks = countTracks( refGroups[0] );
    BOOST_REQUIRE( refTracks > 0 );

    // The rule-area overload is what Apply Design Block Layout drives
    REPEAT_LAYOUT_OPTIONS opts = { .m_copyRouting = true,
                                   .m_connectedRoutingOnly = false,
                                   .m_copyPlacement = true,
                                   .m_copyOtherItems = true,
                                   .m_groupItems = false,
                                   .m_includeLockedItems = true };

    wxString err;
    int      result = mtTool->RepeatLayout( TOOL_EVENT(), *refArea, *targetArea, opts, nullptr, &err );
    BOOST_REQUIRE_MESSAGE( result >= 0, wxString::Format( "RepeatLayout failed: %s", err ) );

    for( EDA_ITEM* member : targetGroups[0]->GetItems() )
        BOOST_CHECK_MESSAGE( member->Type() != PCB_FOOTPRINT_T, "footprint pulled out of its nested block group" );

    // Routing held by the nested block groups is replaced, not duplicated
    BOOST_CHECK_EQUAL( countTracks( targetGroups[0] ), refTracks );
}


BOOST_FIXTURE_TEST_CASE( LinkedRuleAreas, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22548/issue22548", m_board );

    TOOL_MANAGER toolMgr;

    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, new MOCK_TOOLS_HOLDER );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->FindExistingRuleAreas();

    RULE_AREA* refArea = findSheetRuleAreaByPath( mtTool, wxT( "/Untitled Sheet/" ) );
    BOOST_REQUIRE( refArea );
    BOOST_REQUIRE_EQUAL( refArea->m_components.size(), 1 );

    ZONE*      refZone = refArea->m_zone;
    FOOTPRINT* refFp = *refArea->m_components.begin();

    mtTool->CheckRACompatibility( refZone );

    for( auto& [area, compat] : mtTool->GetData()->m_compatMap )
        compat.m_doCopy = true;

    mtTool->GetData()->m_linkAreas = true;
    BOOST_REQUIRE_EQUAL( mtTool->RepeatLayout( TOOL_EVENT(), refZone ), 0 );

    std::vector<ZONE*> peers;

    for( auto& [area, compat] : mtTool->GetData()->m_compatMap )
        peers.push_back( area->m_zone );

    BOOST_REQUIRE_EQUAL( peers.size(), 3 );

    for( ZONE* peer : peers )
        BOOST_CHECK( peer->GetLinkSet() == refZone->GetLinkSet() );

    FOOTPRINT*     sharedFp = *mtTool->GetData()->m_compatMap.begin()->first->m_components.begin();
    FOOTPRINT*     cleanFp = nullptr;
    ZONE*          cleanZone = nullptr;
    const VECTOR2I delta( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 2 ) );

    // A copy of a linked target selects the same parts, so that target may not be updated
    ZONE* duplicate = static_cast<ZONE*>( peers[0]->Clone() );
    duplicate->ResetUuid();
    m_board->Add( duplicate );

    for( auto& [area, compat] : mtTool->GetData()->m_compatMap )
    {
        if( area->m_zone == peers[0] )
            sharedFp = *area->m_components.begin();
        else if( area->m_zone == peers[2] )
            cleanFp = *area->m_components.begin();
    }

    cleanZone = peers[2];
    BOOST_REQUIRE( sharedFp && cleanFp );

    const VECTOR2I sharedPos = sharedFp->GetPosition();
    const VECTOR2I cleanPos = cleanFp->GetPosition();
    const VECTOR2I refPos = refFp->GetPosition();

    BOARD_COMMIT commit( &toolMgr, true, false );
    commit.Modify( refFp );
    refFp->Move( delta );
    commit.Push( wxT( "Move reference" ) );

    // Edits wait for the explicit update
    BOOST_CHECK_EQUAL( cleanFp->GetPosition(), cleanPos );
    BOOST_CHECK( mtTool->UpdateLinkedLayouts( refZone ) );
    BOOST_CHECK_EQUAL( sharedFp->GetPosition(), sharedPos );
    BOOST_CHECK_EQUAL( cleanFp->GetPosition(), cleanPos + delta );

    // Any peer can be the source, so the reference follows a target that is updated from
    const VECTOR2I half( delta.x / 2, delta.y / 2 );

    BOARD_COMMIT peerCommit( &toolMgr, true, false );
    peerCommit.Modify( cleanFp );
    cleanFp->Move( -half );
    peerCommit.Push( wxT( "Move target" ) );

    BOOST_CHECK( mtTool->UpdateLinkedLayouts( cleanZone ) );
    BOOST_CHECK_EQUAL( refFp->GetPosition(), refPos + delta - half );

    m_board->Remove( duplicate );
    delete duplicate;

    // Re-linking a pair from either side leaves the other peers on the old set
    const KIID oldSet = refZone->GetLinkSet();

    for( ZONE* source : { refZone, peers[0] } )
    {
        ZONE* other = source == refZone ? peers[0] : refZone;

        mtTool->FindExistingRuleAreas();
        mtTool->CheckRACompatibility( source );

        for( auto& [area, compat] : mtTool->GetData()->m_compatMap )
            compat.m_doCopy = area->m_zone == other;

        mtTool->GetData()->m_linkAreas = true;
        BOOST_REQUIRE_EQUAL( mtTool->RepeatLayout( TOOL_EVENT(), source ), 0 );

        BOOST_CHECK( refZone->GetLinkSet() == peers[0]->GetLinkSet() );
        BOOST_CHECK( refZone->GetLinkSet() != oldSet );
        BOOST_CHECK( peers[1]->GetLinkSet() == oldSet );
        BOOST_CHECK( peers[2]->GetLinkSet() == oldSet );
    }

    // The link and its options survive the file, and appended copies get a link set of their own
    const KIID     pairSet = refZone->GetLinkSet();
    wxString       path = wxFileName::CreateTempFileName( wxT( "linked_rule_areas" ) );
    PCB_IO_KICAD_SEXPR io;
    wxString       text;

    io.SaveBoard( path, *m_board );

    std::unique_ptr<BOARD> reloaded = io.LoadBoard( path );

    wxFFile( path ).ReadAll( &text );
    io.LoadAndAppendBoard( path, *m_board );
    wxRemoveFile( path );
    BOOST_REQUIRE( reloaded );

    for( ZONE* zone : { refZone, peers[0], peers[1], peers[2] } )
    {
        ZONE* loaded = dynamic_cast<ZONE*>( reloaded->ResolveItem( zone->m_Uuid, true ) );

        BOOST_REQUIRE( loaded );
        BOOST_CHECK( loaded->GetLinkSet() == zone->GetLinkSet() );
        BOOST_CHECK( loaded->GetRepeatOptions() == zone->GetRepeatOptions() );
    }

    std::set<KIID> appendedSets;

    for( const ZONE* zone : m_board->Zones() )
    {
        if( zone->GetLinkSet() != niluuid && zone->GetLinkSet() != pairSet && zone->GetLinkSet() != oldSet )
            appendedSets.insert( zone->GetLinkSet() );
    }

    BOOST_CHECK_EQUAL( appendedSets.size(), 2 );

    // Only linked areas write the link, and the options live inside it
    BOOST_CHECK_EQUAL( text.Clone().Replace( wxT( "(link " ), wxT( "" ) ), 4 );
    BOOST_CHECK_EQUAL( text.Clone().Replace( wxT( "(repeat" ), wxT( "" ) ), 0 );

    // A set of one links nothing, so unlinking one of a pair frees the other too
    mtTool->UnlinkAreas( { peers[1] } );

    BOOST_CHECK( peers[1]->GetLinkSet() == niluuid );
    BOOST_CHECK( peers[2]->GetLinkSet() == niluuid );
    BOOST_CHECK( peers[2]->GetRepeatOptions() == REPEAT_LAYOUT_OPTIONS() );
    BOOST_CHECK( refZone->GetLinkSet() == pairSet );
}


static std::vector<EDA_ITEM*> sheetFootprints( BOARD* aBoard, const wxString& aSheet )
{
    std::vector<EDA_ITEM*> items;

    for( FOOTPRINT* fp : aBoard->Footprints() )
    {
        if( fp->GetSheetname() == aSheet )
            items.push_back( fp );
    }

    return items;
}


// A part whose every net reaches beyond its channel, such as a decoupler between two rails
static FOOTPRINT* railOnlyPart( BOARD* aBoard, const wxString& aSheet )
{
    std::set<int> outsideNets;

    for( FOOTPRINT* fp : aBoard->Footprints() )
    {
        if( fp->GetSheetname() != aSheet )
        {
            for( PAD* pad : fp->Pads() )
                outsideNets.insert( pad->GetNetCode() );
        }
    }

    for( FOOTPRINT* fp : aBoard->Footprints() )
    {
        auto outside = [&]( PAD* aPad ) { return outsideNets.contains( aPad->GetNetCode() ); };

        if( fp->GetSheetname() == aSheet && std::ranges::all_of( fp->Pads(), outside ) )
        {
            return fp;
        }
    }

    return nullptr;
}


struct REPEAT_TOOL_FIXTURE : public MULTICHANNEL_TEST_FIXTURE
{
    REPEAT_TOOL_FIXTURE()
    {
        KI_TEST::LoadBoard( m_settingsManager, "vme-wren", m_board );
        m_toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, new MOCK_TOOLS_HOLDER );
        m_tool = new MULTICHANNEL_TOOL;
        m_toolMgr.RegisterTool( m_tool );
    }

    int candidates()
    {
        return std::ranges::count_if( m_tool->GetData()->m_compatMap,
                                      []( const auto& aEntry ) { return aEntry.second.m_isOk; } );
    }

    TOOL_MANAGER       m_toolMgr;
    MULTICHANNEL_TOOL* m_tool = nullptr;
};


BOOST_FIXTURE_TEST_CASE( RepeatFromSelection, REPEAT_TOOL_FIXTURE )
{
    const wxString         ref = wxT( "/io_drivers_pp/bank0/out01/" );
    std::vector<EDA_ITEM*> selected = sheetFootprints( m_board.get(), ref );

    BOOST_REQUIRE_EQUAL( selected.size(), 11 );

    // Channels are found as sheet instances, and one part finds its counterpart in each
    m_tool->StartRepeatFromSelection( selected );
    BOOST_CHECK_EQUAL( candidates(), 15 );

    for( const auto& [area, compat] : m_tool->GetData()->m_compatMap )
    {
        BOOST_CHECK_EQUAL( area->m_components.size(), 11 );
        BOOST_CHECK( compat.m_unmatched.empty() );
    }

    std::vector<EDA_ITEM*> few( selected.begin(), selected.begin() + 4 );

    m_tool->StartRepeatFromSelection( few );
    BOOST_CHECK_EQUAL( candidates(), 15 );

    // Expanding one part reaches the whole sheet instance
    std::set<FOOTPRINT*> sheet;

    for( EDA_ITEM* item : selected )
        sheet.insert( static_cast<FOOTPRINT*>( item ) );

    BOOST_CHECK( m_tool->ExpandToMatchingTopology( { *sheet.begin() }, true ) == sheet );

    // Linked repeat places every channel part at its anchor counterpart and copies the routing in the area
    const size_t areasBefore = std::ranges::count_if(
            m_board->Zones(), []( ZONE* aZone ) { return aZone->GetPlacementAreaEnabled(); } );
    const size_t tracksBefore = m_board->Tracks().size();

    m_tool->StartRepeatFromSelection( selected );
    BOOST_REQUIRE_EQUAL( candidates(), 15 );
    m_tool->GetData()->m_linkAreas = true;

    FOOTPRINT* anchor = nullptr;

    for( FOOTPRINT* fp : m_tool->GetData()->m_refRA->m_components )
    {
        if( fp->m_Uuid == m_tool->GetData()->m_options.m_anchor )
            anchor = fp;
    }

    BOOST_REQUIRE( anchor );

    std::vector<std::pair<FOOTPRINT*, VECTOR2I>> expected;
    std::vector<std::pair<FOOTPRINT*, FOOTPRINT*>> probes;

    for( const auto& [area, compat] : m_tool->GetData()->m_compatMap )
    {
        FOOTPRINT* targetAnchor = compat.m_matchingComponents.at( anchor );

        if( targetAnchor->GetOrientation() != anchor->GetOrientation() )
            continue;

        for( const auto& [refFp, targetFp] : compat.m_matchingComponents )
        {
            expected.emplace_back( targetFp,
                                   targetAnchor->GetPosition() + refFp->GetPosition() - anchor->GetPosition() );

            if( refFp != anchor )
                probes.emplace_back( refFp, targetFp );
        }
    }

    BOOST_REQUIRE( !probes.empty() );

    // Drag the same part on every run, the first by reference
    const auto [probeRef, probeTarget] = *std::ranges::min_element(
            probes,
            []( const auto& aA, const auto& aB )
            {
                if( int cmp = StrNumCmp( aA.first->GetReference(), aB.first->GetReference() ) )
                    return cmp < 0;

                return StrNumCmp( aA.second->GetReference(), aB.second->GetReference() ) < 0;
            } );

    BOOST_CHECK_EQUAL( m_tool->ApplyRepeat(), 0 );
    BOOST_CHECK_GT( m_board->Tracks().size(), tracksBefore );

    for( const auto& [fp, pos] : expected )
        BOOST_CHECK_EQUAL( fp->GetPosition(), pos );

    std::vector<ZONE*> created;
    std::set<KIID>     linkSets;
    std::set<KIID>     anchors;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->GetPlacementAreaEnabled() )
            continue;

        created.push_back( zone );

        if( zone->GetLinkSet() != niluuid )
        {
            linkSets.insert( zone->GetLinkSet() );
            anchors.insert( zone->GetRepeatOptions().m_anchor );
        }
    }

    // Every channel, the reference included, is a peer holding the anchor part of its own
    BOOST_CHECK_EQUAL( created.size(), areasBefore + 16 );
    BOOST_CHECK_EQUAL( linkSets.size(), 1 );
    BOOST_CHECK_EQUAL( anchors.size(), 16 );

    // A part dragged out of the reference outline still follows on update
    ZONE* refZone = *std::ranges::find_if( created, [&]( ZONE* aZone )
                                           { return aZone->GetRepeatOptions().m_anchor == anchor->m_Uuid; } );

    const VECTOR2I outside( refZone->Outline()->BBox().GetRight() + 10000000, probeRef->GetPosition().y );
    const VECTOR2I delta = outside - probeRef->GetPosition();
    const VECTOR2I targetBefore = probeTarget->GetPosition();

    probeRef->SetPosition( outside );
    BOOST_CHECK( m_tool->UpdateLinkedLayouts( refZone ) );
    BOOST_CHECK_EQUAL( probeTarget->GetPosition(), targetBefore + delta );

    // Dragging D78 out sends its counterparts' copied exit routing over a neighbour's copper
    FOOTPRINT* diode = m_board->FindFootprintByReference( wxT( "D78" ) );

    BOOST_REQUIRE( diode );
    diode->SetPosition( VECTOR2I( outside.x, diode->GetPosition().y ) );
    BOOST_CHECK( m_tool->UpdateLinkedLayouts( refZone ) );

    // Repeating unlinked areas again replaces what was copied, boundary segments included. The first
    // repeats settle the target outlines, after which every repeat starts from identical geometry
    m_tool->UnlinkAreas( std::set<ZONE*>( created.begin(), created.end() ) );

    auto repeat =
            [&]()
            {
                m_tool->FindExistingRuleAreas();
                m_tool->CheckRACompatibility( refZone );

                for( auto& [area, compat] : m_tool->GetData()->m_compatMap )
                    compat.m_doCopy = true;

                m_tool->GetData()->m_options.m_connectedRoutingOnly = false;
                m_tool->GetData()->m_options.m_groupItems = false;

                std::set<KIID> before;

                for( PCB_TRACK* track : m_board->Tracks() )
                    before.insert( track->m_Uuid );

                BOOST_REQUIRE( m_tool->RepeatLayout( TOOL_EVENT(), refZone ) >= 0 );

                // Every copy lying in a target keeps a net of that channel
                for( const auto& [area, compat] : m_tool->GetData()->m_compatMap )
                {
                    std::set<int> nets;

                    for( const auto& [refFp, targetFp] : compat.m_matchingComponents )
                    {
                        for( PAD* pad : targetFp->Pads() )
                            nets.insert( pad->GetNetCode() );
                    }

                    for( PCB_TRACK* track : m_board->Tracks() )
                    {
                        if( !before.contains( track->m_Uuid ) && area->m_zone->Outline()->Contains( track->GetStart() )
                            && area->m_zone->Outline()->Contains( track->GetEnd() ) )
                        {
                            BOOST_CHECK_MESSAGE( nets.contains( track->GetNetCode() ),
                                                 track->GetNetname().ToStdString() );
                        }
                    }
                }
            };

    repeat();
    repeat();

    const size_t tracksAfterSettling = m_board->Tracks().size();

    repeat();
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), tracksAfterSettling );

    // The channel missing a leaf is only offered loosely, and prunes that part from every channel
    FOOTPRINT* leaf = railOnlyPart( m_board.get(), wxT( "/io_drivers_pp/bank1/out23/" ) );

    BOOST_REQUIRE( leaf );
    m_board->Remove( leaf );
    delete leaf;

    m_tool->StartRepeatFromSelection( sheetFootprints( m_board.get(), ref ) );
    BOOST_CHECK_EQUAL( candidates(), 14 );

    m_tool->DiscoverRepeatCandidates( true );
    BOOST_CHECK_EQUAL( candidates(), 15 );
    BOOST_CHECK_EQUAL( m_tool->GetData()->m_refRA->m_components.size(), 10 );

    // Without symbol paths the channels are found by their connections alone, and expansion steps
    // outward by shared nets
    for( FOOTPRINT* fp : m_board->Footprints() )
        fp->SetPath( KIID_PATH() );

    m_tool->StartRepeatFromSelection( sheetFootprints( m_board.get(), ref ) );
    BOOST_CHECK_EQUAL( candidates(), 0 );

    m_tool->DiscoverRepeatCandidates( true );
    BOOST_CHECK_EQUAL( candidates(), 15 );
    BOOST_CHECK_EQUAL( m_tool->GetData()->m_refRA->m_components.size(), 9 );

    FOOTPRINT* seed = nullptr;

    for( EDA_ITEM* item : sheetFootprints( m_board.get(), ref ) )
    {
        if( static_cast<FOOTPRINT*>( item )->GetReference().StartsWith( wxT( "IC" ) ) )
            seed = static_cast<FOOTPRINT*>( item );
    }

    BOOST_REQUIRE( seed );

    std::set<FOOTPRINT*> step = m_tool->ExpandToMatchingTopology( { seed }, false );
    std::set<int>        seedNets;

    for( PAD* pad : seed->Pads() )
        seedNets.insert( pad->GetNetCode() );

    BOOST_CHECK_GT( step.size(), 1 );

    for( FOOTPRINT* fp : step )
    {
        BOOST_CHECK( fp == seed || std::ranges::any_of( fp->Pads(), [&]( PAD* aPad )
                                                        { return aPad->GetNetCode() > 0
                                                                 && seedNets.contains( aPad->GetNetCode() ); } ) );
    }
}


// Reverting a design block append leaves its nets registered with nothing using them (issue 24447)
BOOST_FIXTURE_TEST_CASE( ApplyDesignBlockLayoutPrunesOrphanNets, MULTICHANNEL_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetEnabledLayers( LSET::AllCuMask() | LSET::AllTechMask() );

    TOOL_MANAGER       toolMgr;
    MOCK_TOOLS_HOLDER* toolsHolder = new MOCK_TOOLS_HOLDER;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, toolsHolder );

    NETINFO_ITEM* padNet = new NETINFO_ITEM( m_board.get(), wxT( "PAD_NET" ) );
    NETINFO_ITEM* trackNet = new NETINFO_ITEM( m_board.get(), wxT( "TRACK_NET" ) );
    NETINFO_ITEM* orphanNet = new NETINFO_ITEM( m_board.get(), wxT( "Net-(D3-A)" ) );
    m_board->Add( padNet );
    m_board->Add( trackNet );
    m_board->Add( orphanNet );

    FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
    PAD*       pad = new PAD( fp );
    pad->SetNet( padNet );
    fp->Add( pad );
    m_board->Add( fp );

    PCB_TRACK* track = new PCB_TRACK( m_board.get() );
    track->SetLayer( F_Cu );
    track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 2 ), 0 ) );
    track->SetNet( trackNet );
    m_board->Add( track );

    const int padCode = padNet->GetNetCode();
    const int trackCode = trackNet->GetNetCode();
    const int orphanCode = orphanNet->GetNetCode();

    BOARD_COMMIT commit( &toolMgr );
    PCB_CONTROL::PruneOrphanNets( m_board.get(), &commit );

    BOOST_CHECK( m_board->FindNet( padCode ) != nullptr );
    BOOST_CHECK( m_board->FindNet( trackCode ) != nullptr );
    BOOST_CHECK( m_board->FindNet( orphanCode ) == nullptr );
}


// A generated sheet rule area holds its channel routing but not the empty hull corners (issue 26109)
BOOST_FIXTURE_TEST_CASE( GeneratedAreaEnclosesChannelRouting, MULTICHANNEL_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue26109/issue26109", m_board );

    MOCK_TOOLS_HOLDER toolsHolder;
    TOOL_MANAGER      toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, &toolsHolder );

    MULTICHANNEL_TOOL* mtTool = new MULTICHANNEL_TOOL;
    toolMgr.RegisterTool( mtTool );

    mtTool->GeneratePotentialRuleAreas();

    RULE_AREA* sheetArea = findSheetRuleAreaByPath( mtTool, wxT( "/Channel 1/" ) );
    BOOST_REQUIRE( sheetArea );
    sheetArea->m_generateEnabled = true;

    mtTool->AutogenerateRuleAreas( TOOL_EVENT() );
    mtTool->FindExistingRuleAreas();

    RULE_AREA* area = findRuleAreaByPlacementGroup( mtTool, wxT( "/Channel 1/" ) );
    BOOST_REQUIRE( area && area->m_zone );

    const SHAPE_POLY_SET* outline = area->m_zone->Outline();

    // Empty hull corners stay outside
    BOOST_CHECK( !outline->Contains( VECTOR2I( pcbIUScale.mmToIU( 116.5 ), pcbIUScale.mmToIU( 99.3 ) ) ) );
    BOOST_CHECK( !outline->Contains( VECTOR2I( pcbIUScale.mmToIU( 109.3 ), pcbIUScale.mmToIU( 105.2 ) ) ) );

    const VECTOR2I stitch( pcbIUScale.mmToIU( 114.4 ), pcbIUScale.mmToIU( 101 ) );
    int            checked = 0;
    bool           stitchChecked = false;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        // Shared-net stitching via inside the channel
        const bool isStitch = track->Type() == PCB_VIA_T && track->GetPosition() == stitch;

        if( track->GetNetname() != wxT( "/Channel 1/MID" ) && !isStitch )
            continue;

        checked++;
        stitchChecked |= isStitch;

        // The arc bulges past its end points, so check the whole box
        const BOX2I    bb = track->GetBoundingBox();
        SHAPE_POLY_SET uncovered( BOX2D( bb.GetOrigin(), bb.GetSize() ) );
        uncovered.BooleanSubtract( *outline );
        BOOST_CHECK( uncovered.IsEmpty() );
    }

    BOOST_CHECK_GT( checked, 1 );
    BOOST_CHECK( stitchChecked );

    // A group's area follows its subgroups' members, not their padded boxes
    mtTool->GeneratePotentialRuleAreas();

    RULE_AREA* groupArea = findGroupRuleAreaByName( mtTool, wxT( "R4 outer" ) );
    sheetArea = findSheetRuleAreaByPath( mtTool, wxT( "/Channel 1/" ) );
    BOOST_REQUIRE( groupArea && sheetArea );

    groupArea->m_generateEnabled = true;
    mtTool->AutogenerateRuleAreas( TOOL_EVENT() );

    BOOST_REQUIRE( groupArea->m_zone );
    BOOST_CHECK( !groupArea->m_zone->Outline()->Contains( VECTOR2I( pcbIUScale.mmToIU( 116.9 ),
                                                                    pcbIUScale.mmToIU( 103 ) ) ) );

    // Once its footprints are regrouped, a regenerated area must not grow around the one it replaces
    groupArea->m_generateEnabled = false;
    sheetArea->m_generateEnabled = true;
    mtTool->GetData()->m_options.m_groupItems = true;
    mtTool->GetData()->m_replaceExisting = true;
    mtTool->AutogenerateRuleAreas( TOOL_EVENT() );
    mtTool->AutogenerateRuleAreas( TOOL_EVENT() );

    const double settled = sheetArea->m_zone->Outline()->Area();

    mtTool->AutogenerateRuleAreas( TOOL_EVENT() );
    BOOST_CHECK_CLOSE( sheetArea->m_zone->Outline()->Area(), settled, 1e-6 );
}


BOOST_AUTO_TEST_SUITE_END()
