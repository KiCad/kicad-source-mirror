/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2004-2019 Jean-Pierre Charras, jp.charras at wanadoo.fr
 * Copyright (C) 2014 Dick Hollenbeck, dick@softplc.com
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

#include <atomic>
#include <set>
#include <wx/log.h>
#include <reporter.h>
#include <common.h>
#include <progress_reporter.h>
#include <string_utils.h>
#include <board_design_settings.h>
#include <board_design_settings_defaults.h>
#include <project/net_settings.h>
#include <component_classes/component_class_manager.h>
#include <drc/drc_engine.h>
#include <drc/drc_rtree.h>
#include <drc/drc_rule_parser.h>
#include <drc/drc_rule.h>
#include <drc/drc_rule_condition.h>
#include <libeval_compiler/libeval_compiler.h>
#include <drc/drc_provider.h>
#include <drc/drc_item.h>
#include <drc/drc_cache_generator.h>
#include <board.h>
#include <pcb_marker.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_track.h>
#include <pcb_shape.h>
#include <algorithm>
#include <core/profile.h>
#include <scoped_set_reset.h>
#include <thread_pool.h>
#include <zone.h>
#include <project/project_file.h>
#include <project/tuning_profiles.h>
#include <connectivity/connectivity_data.h>
#include <connectivity/from_to_cache.h>


// wxListBox's performance degrades horrifically with very large datasets.  It's not clear
// they're useful to the user anyway.
#define ERROR_LIMIT 199
#define EXTENDED_ERROR_LIMIT 499


/**
 * Flag to enable DRC profile timing logging.
 *
 * Use "KICAD_DRC_PROFILE" to enable.
 *
 * @ingroup trace_env_vars
 */
static const wxChar* traceDrcProfile = wxT( "KICAD_DRC_PROFILE" );


struct DRC_ENGINE::PENDING_VIOLATION
{
    std::shared_ptr<DRC_ITEM> item;
    VECTOR2I                  pos;
    int                       layer;
    std::vector<KIID>         ids;
    wxString                  message;
    std::vector<PCB_SHAPE>    path;
    VECTOR2I                  pathStart;
    VECTOR2I                  pathEnd;
};


void drcPrintDebugMessage( int level, const wxString& msg, const char *function, int line )
{
    wxString valueStr;

    if( wxGetEnv( wxT( "DRC_DEBUG" ), &valueStr ) )
    {
        int setLevel = wxAtoi( valueStr );

        if( level <= setLevel )
            printf( "%-30s:%d | %s\n", function, line, (const char *) msg.c_str() );
    }
}


DRC_ENGINE::DRC_ENGINE( BOARD* aBoard, BOARD_DESIGN_SETTINGS *aSettings ) :
        UNITS_PROVIDER( pcbIUScale, EDA_UNITS::MM ),
        m_designSettings ( aSettings ),
        m_board( aBoard ),
        m_drawingSheet( nullptr ),
        m_schematicNetlist( nullptr ),
        m_rulesValid( false ),
        m_reportAllTrackErrors( false ),
        m_testFootprints( false ),
        m_deferViolations( false ),
        m_flushingViolations( false ),
        m_pendingCount( 0 ),
        m_logReporter( nullptr ),
        m_progressReporter( nullptr )
{
    m_errorLimits.resize( DRCE_LAST + 1 );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        m_errorLimits[ii] = ERROR_LIMIT;
}


DRC_ENGINE::~DRC_ENGINE()
{
    m_rules.clear();

    for( std::pair<DRC_CONSTRAINT_T, std::vector<DRC_ENGINE_CONSTRAINT*>*> pair : m_constraintMap )
    {
        for( DRC_ENGINE_CONSTRAINT* constraint : *pair.second )
            delete constraint;

        delete pair.second;
    }
}


static bool isKeepoutZone( const BOARD_ITEM* aItem, bool aCheckFlags )
{
    if( !aItem || aItem->Type() != PCB_ZONE_T )
        return false;

    const ZONE* zone = static_cast<const ZONE*>( aItem );

    if( !zone->GetIsRuleArea() )
        return false;

    if( !zone->HasKeepoutParametersSet() )
        return false;

    if( aCheckFlags )
    {
        if(    !zone->GetDoNotAllowTracks()
            && !zone->GetDoNotAllowVias()
            && !zone->GetDoNotAllowPads()
            && !zone->GetDoNotAllowZoneFills()
            && !zone->GetDoNotAllowFootprints() )
        {
            return false;
        }
    }

    return true;
}


std::shared_ptr<DRC_RULE> DRC_ENGINE::createImplicitRule( const wxString&           name,
                                                          const DRC_IMPLICIT_SOURCE aImplicitSource )
{
    std::shared_ptr<DRC_RULE> rule = std::make_shared<DRC_RULE>();

    rule->m_Name = name;
    rule->SetImplicitSource( aImplicitSource );

    addRule( rule );

    return rule;
}


void DRC_ENGINE::loadImplicitRules()
{
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    wxString               expr, expr2, ncName;

    // 1) global defaults

    std::shared_ptr<DRC_RULE> rule = createImplicitRule( _( "board setup constraints" ),
                                                         DRC_IMPLICIT_SOURCE::BOARD_SETUP_CONSTRAINT );

    DRC_CONSTRAINT widthConstraint( TRACK_WIDTH_CONSTRAINT );
    widthConstraint.Value().SetMin( bds.m_TrackMinWidth );
    rule->AddConstraint( widthConstraint );

    DRC_CONSTRAINT connectionConstraint( CONNECTION_WIDTH_CONSTRAINT );
    connectionConstraint.Value().SetMin( bds.m_MinConn );
    rule->AddConstraint( connectionConstraint );

    DRC_CONSTRAINT drillConstraint( HOLE_SIZE_CONSTRAINT );
    drillConstraint.Value().SetMin( bds.m_MinThroughDrill );
    rule->AddConstraint( drillConstraint );

    DRC_CONSTRAINT annulusConstraint( ANNULAR_WIDTH_CONSTRAINT );
    annulusConstraint.Value().SetMin( bds.m_ViasMinAnnularWidth );
    rule->AddConstraint( annulusConstraint );

    DRC_CONSTRAINT diameterConstraint( VIA_DIAMETER_CONSTRAINT );
    diameterConstraint.Value().SetMin( bds.m_ViasMinSize );
    rule->AddConstraint( diameterConstraint );

    DRC_CONSTRAINT holeToHoleConstraint( HOLE_TO_HOLE_CONSTRAINT );
    holeToHoleConstraint.Value().SetMin( bds.m_HoleToHoleMin );
    rule->AddConstraint( holeToHoleConstraint );

    rule = createImplicitRule( _( "board setup constraints zone fill strategy" ),
                               DRC_IMPLICIT_SOURCE::BOARD_SETUP_CONSTRAINT );
    DRC_CONSTRAINT thermalSpokeCountConstraint( MIN_RESOLVED_SPOKES_CONSTRAINT );
    thermalSpokeCountConstraint.Value().SetMin( bds.m_MinResolvedSpokes );
    rule->AddConstraint( thermalSpokeCountConstraint );

    rule = createImplicitRule( _( "board setup constraints silk" ), DRC_IMPLICIT_SOURCE::BOARD_SETUP_CONSTRAINT );
    rule->m_LayerCondition = LSET( { F_SilkS, B_SilkS } );
    DRC_CONSTRAINT silkClearanceConstraint( SILK_CLEARANCE_CONSTRAINT );
    silkClearanceConstraint.Value().SetMin( bds.m_SilkClearance );
    rule->AddConstraint( silkClearanceConstraint );

    rule = createImplicitRule( _( "board setup constraints silk text height" ),
                               DRC_IMPLICIT_SOURCE::BOARD_SETUP_CONSTRAINT );
    rule->m_LayerCondition = LSET( { F_SilkS, B_SilkS } );
    DRC_CONSTRAINT silkTextHeightConstraint( TEXT_HEIGHT_CONSTRAINT );
    silkTextHeightConstraint.Value().SetMin( bds.m_MinSilkTextHeight );
    rule->AddConstraint( silkTextHeightConstraint );

    rule = createImplicitRule( _( "board setup constraints silk line width" ),
                               DRC_IMPLICIT_SOURCE::BOARD_SETUP_CONSTRAINT );
    rule->m_LayerCondition = LSET( { F_SilkS, B_SilkS } );
    DRC_CONSTRAINT lineWidthConstraint( LINE_WIDTH_CONSTRAINT );
    lineWidthConstraint.Value().SetMin( bds.m_MinSilkLineWidth );
    rule->AddConstraint( lineWidthConstraint );

    rule = createImplicitRule( _( "board setup constraints hole" ), DRC_IMPLICIT_SOURCE::BOARD_SETUP_CONSTRAINT );
    DRC_CONSTRAINT holeClearanceConstraint( HOLE_CLEARANCE_CONSTRAINT );
    holeClearanceConstraint.Value().SetMin( bds.m_HoleClearance );
    rule->AddConstraint( holeClearanceConstraint );

    rule = createImplicitRule( _( "board setup constraints edge" ), DRC_IMPLICIT_SOURCE::BOARD_SETUP_CONSTRAINT );
    DRC_CONSTRAINT edgeClearanceConstraint( EDGE_CLEARANCE_CONSTRAINT );
    edgeClearanceConstraint.Value().SetMin( bds.m_CopperEdgeClearance );
    rule->AddConstraint( edgeClearanceConstraint );

    rule = createImplicitRule( _( "board setup constraints courtyard" ), DRC_IMPLICIT_SOURCE::BOARD_SETUP_CONSTRAINT );
    DRC_CONSTRAINT courtyardClearanceConstraint( COURTYARD_CLEARANCE_CONSTRAINT );
    holeToHoleConstraint.Value().SetMin( 0 );
    rule->AddConstraint( courtyardClearanceConstraint );

    // 2a) micro-via specific defaults (new DRC doesn't treat microvias in any special way)

    std::shared_ptr<DRC_RULE> uViaRule = createImplicitRule( _( "board setup constraints micro-via" ),
                                                             DRC_IMPLICIT_SOURCE::BOARD_SETUP_CONSTRAINT );

    uViaRule->m_Condition = new DRC_RULE_CONDITION( wxT( "A.Via_Type == 'Micro'" ) );

    DRC_CONSTRAINT uViaDrillConstraint( HOLE_SIZE_CONSTRAINT );
    uViaDrillConstraint.Value().SetMin( bds.m_MicroViasMinDrill );
    uViaRule->AddConstraint( uViaDrillConstraint );

    DRC_CONSTRAINT uViaDiameterConstraint( VIA_DIAMETER_CONSTRAINT );
    uViaDiameterConstraint.Value().SetMin( bds.m_MicroViasMinSize );
    uViaRule->AddConstraint( uViaDiameterConstraint );

    // 2b) barcode-specific defaults

    std::shared_ptr<DRC_RULE> barcodeRule = createImplicitRule( _( "barcode visual separation default" ),
                                                                DRC_IMPLICIT_SOURCE::BARCODE_DEFAULTS );
    DRC_CONSTRAINT barcodeSeparationConstraint( PHYSICAL_CLEARANCE_CONSTRAINT );
    barcodeSeparationConstraint.Value().SetMin( GetIuScale().mmToIU( 1.0 ) );
    barcodeRule->AddConstraint( barcodeSeparationConstraint );
    barcodeRule->m_Condition = new DRC_RULE_CONDITION( wxT( "A.Type == 'Barcode'" ) );

    // 3) per-netclass rules

    std::vector<std::shared_ptr<DRC_RULE>> netclassClearanceRules;
    std::vector<std::shared_ptr<DRC_RULE>> netclassItemSpecificRules;

    auto makeNetclassRules =
            [&]( const std::shared_ptr<NETCLASS>& nc, bool isDefault )
            {
                std::optional<wxString> literal = LIBEVAL::EscapeStringLiteral( nc->GetName() );

                // DRC_TEST_PROVIDER_MISC reports the class, since a rule here cannot be compiled
                if( !literal )
                    return;

                ncName = *literal;

                if( nc->HasClearance() )
                {
                    std::shared_ptr<DRC_RULE> netclassRule = std::make_shared<DRC_RULE>();
                    netclassRule->m_Name = wxString::Format( _( "netclass '%s'" ),
                                                             nc->GetClearanceParent()->GetHumanReadableName() );
                    netclassRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::NET_CLASS );

                    expr = wxString::Format( wxT( "A.hasExactNetclass('%s')" ), ncName );
                    netclassRule->m_Condition = new DRC_RULE_CONDITION( expr );
                    netclassRule->m_ImplicitNetclass = nc->GetName();
                    netclassClearanceRules.push_back( netclassRule );

                    DRC_CONSTRAINT constraint( CLEARANCE_CONSTRAINT );
                    constraint.Value().SetMin( nc->GetClearance() );
                    netclassRule->AddConstraint( constraint );

                    {
                        std::unique_lock<std::shared_mutex> writeLock( m_clearanceCacheMutex );
                        m_netclassClearances[nc->GetName()] = netclassRule.get();
                    }
                }

                if( nc->HasTrackWidth() )
                {
                    std::shared_ptr<DRC_RULE> netclassRule = std::make_shared<DRC_RULE>();
                    netclassRule->m_Name = wxString::Format( _( "netclass '%s'" ),
                                                             nc->GetTrackWidthParent()->GetHumanReadableName() );
                    netclassRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::NET_CLASS );

                    expr = wxString::Format( wxT( "A.hasExactNetclass('%s')" ), ncName );
                    netclassRule->m_Condition = new DRC_RULE_CONDITION( expr );
                    netclassRule->m_ImplicitNetclass = nc->GetName();
                    netclassClearanceRules.push_back( netclassRule );

                    DRC_CONSTRAINT constraint( TRACK_WIDTH_CONSTRAINT );
                    constraint.Value().SetMin( bds.m_TrackMinWidth );
                    constraint.Value().SetOpt( nc->GetTrackWidth() );
                    netclassRule->AddConstraint( constraint );
                }

                if( nc->HasDiffPairWidth() )
                {
                    std::shared_ptr<DRC_RULE> netclassRule = std::make_shared<DRC_RULE>();
                    netclassRule->m_Name = wxString::Format( _( "netclass '%s' diff pair" ),
                                                             nc->GetDiffPairWidthParent()->GetHumanReadableName() );
                    netclassRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::NET_CLASS );

                    expr = wxString::Format( wxT( "A.hasExactNetclass('%s') && A.inDiffPair('*')" ), ncName );
                    netclassRule->m_Condition = new DRC_RULE_CONDITION( expr );
                    netclassRule->m_ImplicitNetclass = nc->GetName();
                    netclassItemSpecificRules.push_back( netclassRule );

                    DRC_CONSTRAINT constraint( TRACK_WIDTH_CONSTRAINT );
                    constraint.Value().SetMin( bds.m_TrackMinWidth );
                    constraint.Value().SetOpt( nc->GetDiffPairWidth() );
                    netclassRule->AddConstraint( constraint );
                }

                if( nc->HasDiffPairGap() )
                {
                    std::shared_ptr<DRC_RULE> netclassRule = std::make_shared<DRC_RULE>();
                    netclassRule->m_Name = wxString::Format( _( "netclass '%s'" ),
                                                             nc->GetDiffPairGapParent()->GetHumanReadableName() );
                    netclassRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::NET_CLASS );

                    expr = wxString::Format( wxT( "A.hasExactNetclass('%s')" ), ncName );
                    netclassRule->m_Condition = new DRC_RULE_CONDITION( expr );
                    netclassRule->m_ImplicitNetclass = nc->GetName();
                    netclassItemSpecificRules.push_back( netclassRule );

                    DRC_CONSTRAINT constraint( DIFF_PAIR_GAP_CONSTRAINT );
                    constraint.Value().SetMin( bds.m_MinClearance );
                    constraint.Value().SetOpt( nc->GetDiffPairGap() );
                    netclassRule->AddConstraint( constraint );

                    // A narrower diffpair gap overrides the netclass min clearance
                    if( nc->HasClearance() && nc->GetDiffPairGap() < nc->GetClearance() )
                    {
                        netclassRule = std::make_shared<DRC_RULE>();
                        netclassRule->m_Name = wxString::Format( _( "netclass '%s' diff pair" ),
                                                                 nc->GetDiffPairGapParent()->GetHumanReadableName() );
                        netclassRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::NET_CLASS );

                        expr = wxString::Format( wxT( "A.hasExactNetclass('%s') && AB.isCoupledDiffPair()" ), ncName );
                        netclassRule->m_Condition = new DRC_RULE_CONDITION( expr );
                        netclassRule->m_ImplicitNetclass = nc->GetName();
                        netclassItemSpecificRules.push_back( netclassRule );

                        DRC_CONSTRAINT min_clearanceConstraint( CLEARANCE_CONSTRAINT );
                        min_clearanceConstraint.Value().SetMin( nc->GetDiffPairGap() );
                        netclassRule->AddConstraint( min_clearanceConstraint );

                        m_hasDiffPairClearanceOverrides = true;
                    }
                }

                if( nc->HasViaDiameter() )
                {
                    std::shared_ptr<DRC_RULE> netclassRule = std::make_shared<DRC_RULE>();
                    netclassRule->m_Name = wxString::Format( _( "netclass '%s'" ),
                                                             nc->GetViaDiameterParent()->GetHumanReadableName() );
                    netclassRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::NET_CLASS );

                    expr = wxString::Format( wxT( "A.hasExactNetclass('%s') && A.Via_Type != 'Micro'" ), ncName );
                    netclassRule->m_Condition = new DRC_RULE_CONDITION( expr );
                    netclassRule->m_ImplicitNetclass = nc->GetName();
                    netclassItemSpecificRules.push_back( netclassRule );

                    DRC_CONSTRAINT constraint( VIA_DIAMETER_CONSTRAINT );
                    constraint.Value().SetMin( bds.m_ViasMinSize );
                    constraint.Value().SetOpt( nc->GetViaDiameter() );
                    netclassRule->AddConstraint( constraint );
                }

                if( nc->HasViaDrill() )
                {
                    std::shared_ptr<DRC_RULE> netclassRule = std::make_shared<DRC_RULE>();
                    netclassRule->m_Name = wxString::Format( _( "netclass '%s'" ),
                                                             nc->GetViaDrillParent()->GetHumanReadableName() );
                    netclassRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::NET_CLASS );

                    expr = wxString::Format( wxT( "A.hasExactNetclass('%s') && A.Via_Type != 'Micro'" ), ncName );
                    netclassRule->m_Condition = new DRC_RULE_CONDITION( expr );
                    netclassRule->m_ImplicitNetclass = nc->GetName();
                    netclassItemSpecificRules.push_back( netclassRule );

                    DRC_CONSTRAINT constraint( HOLE_SIZE_CONSTRAINT );
                    constraint.Value().SetMin( bds.m_MinThroughDrill );
                    constraint.Value().SetOpt( nc->GetViaDrill() );
                    netclassRule->AddConstraint( constraint );
                }

                if( nc->HasuViaDiameter() )
                {
                    std::shared_ptr<DRC_RULE> netclassRule = std::make_shared<DRC_RULE>();
                    netclassRule->m_Name = wxString::Format( _( "netclass '%s' uvia" ),
                                                             nc->GetuViaDiameterParent()->GetHumanReadableName() );
                    netclassRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::NET_CLASS );

                    expr = wxString::Format( wxT( "A.hasExactNetclass('%s') && A.Via_Type == 'Micro'" ), ncName );
                    netclassRule->m_Condition = new DRC_RULE_CONDITION( expr );
                    netclassRule->m_ImplicitNetclass = nc->GetName();
                    netclassItemSpecificRules.push_back( netclassRule );

                    DRC_CONSTRAINT constraint( VIA_DIAMETER_CONSTRAINT );
                    constraint.Value().SetMin( bds.m_MicroViasMinSize );
                    constraint.Value().SetOpt( nc->GetuViaDiameter() );
                    netclassRule->AddConstraint( constraint );
                }

                if( nc->HasuViaDrill() )
                {
                    std::shared_ptr<DRC_RULE> netclassRule = std::make_shared<DRC_RULE>();
                    netclassRule->m_Name = wxString::Format( _( "netclass '%s' uvia" ),
                                                             nc->GetuViaDrillParent()->GetHumanReadableName() );
                    netclassRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::NET_CLASS );

                    expr = wxString::Format( wxT( "A.hasExactNetclass('%s') && A.Via_Type == 'Micro'" ), ncName );
                    netclassRule->m_Condition = new DRC_RULE_CONDITION( expr );
                    netclassRule->m_ImplicitNetclass = nc->GetName();
                    netclassItemSpecificRules.push_back( netclassRule );

                    DRC_CONSTRAINT constraint( HOLE_SIZE_CONSTRAINT );
                    constraint.Value().SetMin( bds.m_MicroViasMinDrill );
                    constraint.Value().SetOpt( nc->GetuViaDrill() );
                    netclassRule->AddConstraint( constraint );
                }
            };

    m_board->SynchronizeNetsAndNetClasses( false );
    makeNetclassRules( bds.m_NetSettings->GetDefaultNetclass(), true );

    for( const auto& [name, netclass] : bds.m_NetSettings->GetNetclasses() )
        makeNetclassRules( netclass, false );

    for( const auto& [name, netclass] : bds.m_NetSettings->GetCompositeNetclasses() )
        makeNetclassRules( netclass, false );

    // The netclass clearance rules have to be sorted by min clearance so the right one fires
    // if 'A' and 'B' belong to two different netclasses.
    //
    // The item-specific netclass rules are all unary, so there's no 'A' vs 'B' issue.

    std::sort( netclassClearanceRules.begin(), netclassClearanceRules.end(),
               []( const std::shared_ptr<DRC_RULE>& lhs, const std::shared_ptr<DRC_RULE>& rhs )
               {
                   return lhs->m_Constraints[0].m_Value.Min() < rhs->m_Constraints[0].m_Value.Min();
               } );

    for( std::shared_ptr<DRC_RULE>& ncRule : netclassClearanceRules )
        addRule( ncRule );

    for( std::shared_ptr<DRC_RULE>& ncRule : netclassItemSpecificRules )
        addRule( ncRule );

    // 4) tuning profile rules
    auto addTuningSingleRule =
            [&]( const DELAY_PROFILE_TRACK_PROPAGATION_ENTRY& aLayerEntry, const wxString& aProfileName,
                 const wxString& aNetclassName )
            {
                if( aLayerEntry.GetWidth() <= 0 )
                    return;

                std::shared_ptr<DRC_RULE> tuningRule = std::make_shared<DRC_RULE>();
                tuningRule->m_Severity = bds.m_DRCSeverities[DRCE_TUNING_PROFILE_IMPLICIT_RULES];
                tuningRule->m_Name = wxString::Format( _( "tuning profile '%s'" ), aProfileName );
                tuningRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::TUNING_PROFILE );

                expr = wxString::Format( wxT( "A.hasExactNetclass('%s') && A.Layer == '%s'" ),
                                         aNetclassName,
                                         LSET::Name( aLayerEntry.GetSignalLayer() ) );
                tuningRule->m_Condition = new DRC_RULE_CONDITION( expr );

                DRC_CONSTRAINT constraint( TRACK_WIDTH_CONSTRAINT );
                constraint.Value().SetMin( std::max( bds.m_TrackMinWidth, aLayerEntry.GetWidth() ) );
                constraint.Value().SetOpt( aLayerEntry.GetWidth() );
                constraint.Value().SetMax( aLayerEntry.GetWidth() );
                tuningRule->AddConstraint( constraint );

                addRule( tuningRule );
            };

    auto addTuningDifferentialRules =
            [&]( const DELAY_PROFILE_TRACK_PROPAGATION_ENTRY& aLayerEntry, const wxString& aProfileName,
                 const NETCLASS* aNetclass, const wxString& aNetclassName )
            {
                if( aLayerEntry.GetWidth() <= 0 || aLayerEntry.GetDiffPairGap() <= 0 )
                    return;

                std::shared_ptr<DRC_RULE> tuningRule = std::make_shared<DRC_RULE>();
                tuningRule->m_Severity = bds.m_DRCSeverities[DRCE_TUNING_PROFILE_IMPLICIT_RULES];
                tuningRule->m_Name = wxString::Format( _( "tuning profile '%s'" ), aProfileName );
                tuningRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::TUNING_PROFILE );

                expr = wxString::Format( wxT( "A.hasExactNetclass('%s') && A.Layer == '%s' && A.inDiffPair('*')" ),
                                         aNetclassName,
                                         LSET::Name( aLayerEntry.GetSignalLayer() ) );
                tuningRule->m_Condition = new DRC_RULE_CONDITION( expr );

                DRC_CONSTRAINT constraint( TRACK_WIDTH_CONSTRAINT );
                constraint.Value().SetMin( std::max( bds.m_TrackMinWidth, aLayerEntry.GetWidth() ) );
                constraint.Value().SetOpt( aLayerEntry.GetWidth() );
                constraint.Value().SetMax( aLayerEntry.GetWidth() );
                tuningRule->AddConstraint( constraint );

                addRule( tuningRule );

                std::shared_ptr<DRC_RULE> tuningRule2 = std::make_shared<DRC_RULE>();
                tuningRule2->m_Severity = bds.m_DRCSeverities[DRCE_TUNING_PROFILE_IMPLICIT_RULES];
                tuningRule2->m_Name = wxString::Format( _( "tuning profile '%s'" ), aProfileName );
                tuningRule2->SetImplicitSource( DRC_IMPLICIT_SOURCE::TUNING_PROFILE );

                expr2 = wxString::Format( wxT( "A.hasExactNetclass('%s') && A.Layer == '%s' && A.inDiffPair('*')" ),
                                          aNetclassName,
                                          LSET::Name( aLayerEntry.GetSignalLayer() ) );
                tuningRule2->m_Condition = new DRC_RULE_CONDITION( expr2 );

                DRC_CONSTRAINT constraint2( DIFF_PAIR_GAP_CONSTRAINT );
                constraint2.Value().SetMin( std::max( bds.m_MinClearance, aLayerEntry.GetDiffPairGap() ) );
                constraint2.Value().SetOpt( aLayerEntry.GetDiffPairGap() );
                constraint2.Value().SetMax( aLayerEntry.GetDiffPairGap() );
                tuningRule2->AddConstraint( constraint2 );

                addRule( tuningRule2 );

                // A narrower diffpair gap overrides the netclass min clearance
                if( aNetclass->HasClearance() && aLayerEntry.GetDiffPairGap() < aNetclass->GetClearance() )
                {
                    std::shared_ptr<DRC_RULE> diffPairClearanceRule = std::make_shared<DRC_RULE>();
                    diffPairClearanceRule->m_Severity = bds.m_DRCSeverities[DRCE_TUNING_PROFILE_IMPLICIT_RULES];
                    diffPairClearanceRule->m_Name = wxString::Format( _( "tuning profile '%s'" ), aProfileName );
                    diffPairClearanceRule->SetImplicitSource( DRC_IMPLICIT_SOURCE::TUNING_PROFILE );

                    expr = wxString::Format(
                            wxT( "A.hasExactNetclass('%s') && A.Layer == '%s' && AB.isCoupledDiffPair()" ),
                            aNetclassName, LSET::Name( aLayerEntry.GetSignalLayer() ) );
                    diffPairClearanceRule->m_Condition = new DRC_RULE_CONDITION( expr );

                    DRC_CONSTRAINT min_clearanceConstraint( CLEARANCE_CONSTRAINT );
                    min_clearanceConstraint.Value().SetMin( aLayerEntry.GetDiffPairGap() );
                    diffPairClearanceRule->AddConstraint( min_clearanceConstraint );

                    addRule( diffPairClearanceRule );
                }
            };

    if( PROJECT* project = m_board->GetProject() )
    {
        std::shared_ptr<TUNING_PROFILES> tuningParams = project->GetProjectFile().TuningProfileParameters();

        auto addNetclassTuningProfileRules =
                [&tuningParams, &addTuningSingleRule, &addTuningDifferentialRules]( NETCLASS* aNetclass )
                {
                    std::optional<wxString> literal = LIBEVAL::EscapeStringLiteral( aNetclass->GetName() );

                    if( aNetclass->HasTuningProfile() && literal )
                    {
                        const wxString        delayProfileName = aNetclass->GetTuningProfile();
                        const TUNING_PROFILE& profile = tuningParams->GetTuningProfile( delayProfileName );

                        for( const DELAY_PROFILE_TRACK_PROPAGATION_ENTRY& entry : profile.m_TrackPropagationEntries )
                        {
                            if( entry.GetWidth() <= 0 )
                                continue;

                            if( profile.m_Type == TUNING_PROFILE::PROFILE_TYPE::SINGLE )
                                addTuningSingleRule( entry, delayProfileName, *literal );
                            else
                                addTuningDifferentialRules( entry, delayProfileName, aNetclass, *literal );
                        }
                    }
                };

        addNetclassTuningProfileRules( bds.m_NetSettings->GetDefaultNetclass().get() );

        for( const auto& [netclassName, netclass] : bds.m_NetSettings->GetNetclasses() )
            addNetclassTuningProfileRules( netclass.get() );

        for( const auto& [netclassName, netclass] : bds.m_NetSettings->GetCompositeNetclasses() )
            addNetclassTuningProfileRules( netclass.get() );
    }

    // 5) keepout area rules
    auto addKeepoutZoneRule =
            [&]( ZONE* zone, FOOTPRINT* parentFP )
            {
                const wxString& name = zone->GetZoneName();

                if( name.IsEmpty() )
                {
                    if( parentFP )
                    {
                        rule = createImplicitRule(
                                wxString::Format( _( "keepout area of %s" ), DescribeRef( parentFP->GetReference() ) ),
                                DRC_IMPLICIT_SOURCE::KEEPOUT );
                    }
                    else
                    {
                        rule = createImplicitRule( _( "keepout area" ), DRC_IMPLICIT_SOURCE::KEEPOUT );
                    }

                }
                else
                {
                    if( parentFP )
                    {
                        rule = createImplicitRule( wxString::Format( _( "keepout area '%s' of %s" ), name,
                                                                     DescribeRef( parentFP->GetReference() ) ),
                                                   DRC_IMPLICIT_SOURCE::KEEPOUT );
                    }
                    else
                    {
                        rule = createImplicitRule( wxString::Format( _( "keepout area '%s'" ), name ),
                                                   DRC_IMPLICIT_SOURCE::KEEPOUT );
                    }
                }

                rule->m_ImplicitItemId = zone->m_Uuid;
                rule->m_ImplicitItem = zone;

                rule->m_Condition = new DRC_RULE_CONDITION( wxString::Format( wxT( "A.intersectsKeepout('%s')" ),
                                                                              zone->m_Uuid.AsString() ) );

                rule->m_LayerCondition = zone->GetLayerSet();

                int disallowFlags = 0;

                if( zone->GetDoNotAllowTracks() )
                    disallowFlags |= DRC_DISALLOW_TRACKS;

                if( zone->GetDoNotAllowVias() )
                    disallowFlags |= DRC_DISALLOW_VIAS;

                if( zone->GetDoNotAllowPads() )
                    disallowFlags |= DRC_DISALLOW_PADS;

                if( zone->GetDoNotAllowZoneFills() )
                    disallowFlags |= DRC_DISALLOW_ZONES;

                if( zone->GetDoNotAllowFootprints() )
                    disallowFlags |= DRC_DISALLOW_FOOTPRINTS;

                DRC_CONSTRAINT disallowConstraint( DISALLOW_CONSTRAINT );
                disallowConstraint.m_DisallowFlags = disallowFlags;
                rule->AddConstraint( disallowConstraint );
            };

    for( ZONE* zone : m_board->Zones() )
    {
        if( isKeepoutZone( zone, true ) )
            addKeepoutZoneRule( zone, nullptr );
    }

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        for( ZONE* zone : footprint->Zones() )
        {
            if( isKeepoutZone( zone, true ) )
                addKeepoutZoneRule( zone, footprint );
        }
    }
}


void DRC_ENGINE::loadRules( const wxFileName& aPath )
{
    if( m_board && aPath.FileExists() )
    {
        std::vector<std::shared_ptr<DRC_RULE>> rules;

        if( FILE* fp = wxFopen( aPath.GetFullPath(), wxT( "rt" ) ) )
        {
            FILE_LINE_READER lineReader( fp, aPath.GetFullPath() );  // Will close rules file
            wxString         rulesText;

            std::function<bool( wxString* )> resolver =
                    [&]( wxString* token ) -> bool
                    {
                        if( IsComponentClassSelector( *token ) )
                            return false;

                        return m_board->ResolveTextVar( token, 0 );
                    };

            while( char* line = lineReader.ReadLine() )
            {
                wxString str = wxString::FromUTF8( line );
                str = m_board->ConvertCrossReferencesToKIIDs( str );
                str = ExpandTextVars( str, &resolver, INTERNAL );

                rulesText << str << '\n';
            }

            DRC_RULES_PARSER parser( rulesText, aPath.GetFullPath() );
            parser.Parse( rules, m_logReporter );
        }

        // Copy the rules into the member variable afterwards so that if Parse() throws then
        // the possibly malformed rules won't contaminate the current ruleset.

        for( std::shared_ptr<DRC_RULE>& rule : rules )
            m_rules.push_back( rule );
    }
}


void DRC_ENGINE::compileRules()
{
    if( m_logReporter )
        m_logReporter->Report( wxT( "Compiling Rules" ) );

    REPORTER error_semaphore;

    for( std::shared_ptr<DRC_RULE>& rule : m_rules )
    {
        DRC_RULE_CONDITION* condition = nullptr;

        if( rule->m_Condition && !rule->m_Condition->GetExpression().IsEmpty() )
        {
            condition = rule->m_Condition;
            condition->Compile( &error_semaphore );
        }

        if( error_semaphore.HasMessageOfSeverity( RPT_SEVERITY_ERROR ) )
            THROW_PARSE_ERROR( wxT( "Parse error" ), rule->m_Name, TO_UTF8( rule->m_Condition->GetExpression() ), 0, 0 );

        for( const DRC_CONSTRAINT& constraint : rule->m_Constraints )
        {
            auto& ruleVec = m_constraintMap[ constraint.m_Type ];

            if( !ruleVec )
                ruleVec = new std::vector<DRC_ENGINE_CONSTRAINT*>();

            DRC_ENGINE_CONSTRAINT* engineConstraint = new DRC_ENGINE_CONSTRAINT;

            engineConstraint->layerTest = rule->m_LayerCondition;
            engineConstraint->condition = condition;
            engineConstraint->constraint = constraint;
            engineConstraint->parentRule = rule;

            if( rule->IsImplicit() && constraint.m_Type == DISALLOW_CONSTRAINT
                && rule->m_ImplicitItem && rule->m_ImplicitItem->Type() == PCB_ZONE_T )
            {
                // Duplicate zone UUIDs make an item-by-id lookup return the wrong same-UUID
                // zone and defeat self-exclusion, so use the rule's own zone pointer
                engineConstraint->implicitKeepoutZone = static_cast<ZONE*>( rule->m_ImplicitItem );
                engineConstraint->implicitKeepoutOwner = rule->m_ImplicitItem->GetParentFootprint();
            }

            ruleVec->push_back( engineConstraint );
        }
    }

    m_hasExplicitClearanceRules = false;
    m_geometryDependentConstraints.clear();
    m_explicitConstraints.clear();

    for( auto& [constraintType, ruleList] : m_constraintMap )
    {
        for( DRC_ENGINE_CONSTRAINT* c : *ruleList )
        {
            if( c->parentRule && !c->parentRule->IsImplicit() )
            {
                m_explicitConstraints[constraintType].push_back( c );

                if( constraintType == CLEARANCE_CONSTRAINT )
                    m_hasExplicitClearanceRules = true;

                if( c->condition && c->condition->HasGeometryDependentFunctions() )
                    m_geometryDependentConstraints.insert( constraintType );
            }
        }
    }
}


void DRC_ENGINE::InitEngine( const std::shared_ptr<DRC_RULE>& rule )
{
    m_providers = DRC_SHOWMATCHES_PROVIDER_REGISTRY::Instance().GetShowMatchesProviders();

    for( DRC_PROVIDER* provider : m_providers )
    {
        if( m_logReporter )
            m_logReporter->Report( wxString::Format( wxT( "Create DRC provider: '%s'" ), provider->GetName() ) );

        provider->SetDRCEngine( this );
    }

    m_rules.clear();
    m_rulesValid = false;

    for( std::pair<DRC_CONSTRAINT_T, std::vector<DRC_ENGINE_CONSTRAINT*>*> pair : m_constraintMap )
    {
        for( DRC_ENGINE_CONSTRAINT* constraint : *pair.second )
            delete constraint;

        delete pair.second;
    }

    m_constraintMap.clear();

    // The netclass clearance cache points at the rules just destroyed
    {
        std::unique_lock<std::shared_mutex> writeLock( m_clearanceCacheMutex );
        m_netclassClearances.clear();
    }

    m_board->IncrementTimeStamp(); // Clear board-level caches

    try
    {
        m_rules.push_back( rule );
        compileRules();
    }
    catch( PARSE_ERROR& original_parse_error )
    {
        throw original_parse_error;
    }

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        m_errorLimits[ii] = ERROR_LIMIT;

    m_rulesValid = true;
}


void DRC_ENGINE::InitEngine( const wxFileName& aRulePath )
{
    m_providers = DRC_PROVIDER_REGISTRY::Instance().GetTestProviders();

    for( DRC_PROVIDER* provider : m_providers )
    {
        if( m_logReporter )
            m_logReporter->Report( wxString::Format( wxT( "Create DRC provider: '%s'" ), provider->GetName() ) );

        provider->SetDRCEngine( this );
    }

    m_rules.clear();
    m_rulesValid = false;

    for( std::pair<DRC_CONSTRAINT_T, std::vector<DRC_ENGINE_CONSTRAINT*>*> pair : m_constraintMap )
    {
        for( DRC_ENGINE_CONSTRAINT* constraint : *pair.second )
            delete constraint;

        delete pair.second;
    }

    m_constraintMap.clear();

    {
        std::unique_lock<std::shared_mutex> writeLock( m_clearanceCacheMutex );
        m_ownClearanceCache.clear();
        m_netclassClearances.clear();
    }

    m_hasExplicitClearanceRules = false;
    m_hasDiffPairClearanceOverrides = false;
    m_geometryDependentConstraints.clear();
    m_explicitConstraints.clear();

    m_board->IncrementTimeStamp();  // Clear board-level caches

    try         // attempt to load full set of rules (implicit + user rules)
    {
        loadImplicitRules();
        loadRules( aRulePath );
        compileRules();
    }
    catch( PARSE_ERROR& original_parse_error )
    {
        m_rules.clear();

        try     // try again with just our implicit rules
        {
            loadImplicitRules();
            compileRules();
        }
        catch( PARSE_ERROR& )
        {
            wxFAIL_MSG( wxT( "Compiling implicit rules failed." ) );
        }

        throw original_parse_error;
    }

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        m_errorLimits[ ii ] = ERROR_LIMIT;

    m_rulesValid = true;
}


void DRC_ENGINE::RunTests( EDA_UNITS aUnits, bool aReportAllTrackErrors, bool aTestFootprints, BOARD_COMMIT* aCommit )
{
    PROF_TIMER timer;

    SetUserUnits( aUnits );

    m_reportAllTrackErrors = aReportAllTrackErrors;
    m_testFootprints = aTestFootprints;

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
    {
        if( m_designSettings->Ignore( ii ) )
            m_errorLimits[ ii ] = 0;
        else if( ii == DRCE_CLEARANCE || ii == DRCE_UNCONNECTED_ITEMS )
            m_errorLimits[ ii ] = EXTENDED_ERROR_LIMIT;
        else
            m_errorLimits[ ii ] = ERROR_LIMIT;
    }

    DRC_PROVIDER::Init();

    m_board->IncrementTimeStamp();      // Invalidate all caches...

    DRC_CACHE_GENERATOR cacheGenerator;
    cacheGenerator.SetDRCEngine( this );

    if( !cacheGenerator.Run() )         // ... and regenerate them.
        return;

    // Recompute component classes
    m_board->GetComponentClassManager().ForceComponentClassRecalculation();

    // fromTo() conditions are evaluated by every provider, not only the length ones
    if( std::shared_ptr<CONNECTIVITY_DATA> connectivity = m_board->GetConnectivity() )
        connectivity->GetFromToCache()->Rebuild( m_board );

    int timestamp = m_board->GetTimeStamp();

    m_pendingViolations.clear();
    m_pendingViolations.resize( DRCE_LAST + 1 );
    m_pendingCount = 0;
    m_runTestsThread = std::this_thread::get_id();
    SCOPED_SET_RESET<bool> deferViolations( m_deferViolations, true );

    for( DRC_PROVIDER* provider : m_providers )
    {
        if( m_logReporter )
            m_logReporter->Report( wxString::Format( wxT( "Run DRC provider: '%s'" ), provider->GetName() ) );

        PROF_TIMER providerTimer;
        bool       keepGoing = provider->RunTests( aUnits );

        flushPendingViolations();

        if( !keepGoing )
            break;

        providerTimer.Stop();
        wxLogTrace( traceDrcProfile, "DRC provider '%s' took %0.3f ms", provider->GetName(), providerTimer.msecs() );
    }

    timer.Stop();
    wxLogTrace( traceDrcProfile, "DRC took %0.3f ms", timer.msecs() );

    // DRC tests are multi-threaded; anything that causes us to attempt to re-generate the
    // caches while DRC is running is problematic.
    wxASSERT( timestamp == m_board->GetTimeStamp() );
}


#define REPORT( s ) { if( aReporter ) { aReporter->Report( s ); } }

DRC_CONSTRAINT DRC_ENGINE::EvalZoneConnection( const BOARD_ITEM* a, const BOARD_ITEM* b, PCB_LAYER_ID aLayer,
                                               REPORTER* aReporter )
{
    DRC_CONSTRAINT constraint = EvalRules( ZONE_CONNECTION_CONSTRAINT, a, b, aLayer, aReporter );

    REPORT( "" )
    REPORT( wxString::Format( _( "Resolved zone connection type: %s." ),
                              PrintZoneConnection( constraint.m_ZoneConnection ) ) )

    if( constraint.m_ZoneConnection == ZONE_CONNECTION::THT_THERMAL )
    {
        const PAD* pad = nullptr;

        if( a->Type() == PCB_PAD_T )
            pad = static_cast<const PAD*>( a );
        else if( b->Type() == PCB_PAD_T )
            pad = static_cast<const PAD*>( b );

        if( pad && pad->GetAttribute() == PAD_ATTRIB::PTH )
        {
            constraint.m_ZoneConnection = ZONE_CONNECTION::THERMAL;
        }
        else
        {
            REPORT( wxString::Format( _( "Pad is not a through hole pad; connection will be: %s." ),
                                      PrintZoneConnection( ZONE_CONNECTION::FULL ) ) )
            constraint.m_ZoneConnection = ZONE_CONNECTION::FULL;
        }
    }

    return constraint;
}


DRC_CONSTRAINT DRC_ENGINE::EvalRules( DRC_CONSTRAINT_T aConstraintType, const BOARD_ITEM* a, const BOARD_ITEM* b,
                                      PCB_LAYER_ID aLayer, REPORTER* aReporter,
                                      DRC_GEOMETRY_INVARIANT_CONDITIONS* aInvariantConditions )
{
    /*
     * NOTE: all string manipulation MUST BE KEPT INSIDE the REPORT macro.  It absolutely
     * kills performance when running bulk DRC tests (where aReporter is nullptr).
     */

    const BOARD_CONNECTED_ITEM* ac = a && a->IsConnected() ? static_cast<const BOARD_CONNECTED_ITEM*>( a ) : nullptr;
    const BOARD_CONNECTED_ITEM* bc = b && b->IsConnected() ? static_cast<const BOARD_CONNECTED_ITEM*>( b ) : nullptr;
    const NETCLASS*             acNetclass = ac ? ac->GetEffectiveNetClass() : nullptr;
    const NETCLASS*             bcNetclass = bc ? bc->GetEffectiveNetClass() : nullptr;

    bool a_is_non_copper = a && ( !a->IsOnCopperLayer() || isKeepoutZone( a, false ) );
    bool b_is_non_copper = b && ( !b->IsOnCopperLayer() || isKeepoutZone( b, false ) );

    const PAD*       pad  = nullptr;
    const ZONE*      zone = nullptr;
    const FOOTPRINT* parentFootprint = nullptr;

    if(    aConstraintType == ZONE_CONNECTION_CONSTRAINT
        || aConstraintType == THERMAL_RELIEF_GAP_CONSTRAINT
        || aConstraintType == THERMAL_SPOKE_WIDTH_CONSTRAINT
        || aConstraintType == SOLDER_MASK_EXPANSION_CONSTRAINT
        || aConstraintType == SOLDER_PASTE_ABS_MARGIN_CONSTRAINT
        || aConstraintType == SOLDER_PASTE_REL_MARGIN_CONSTRAINT )
    {
        if( a && a->Type() == PCB_PAD_T )
            pad = static_cast<const PAD*>( a );
        else if( a && a->Type() == PCB_ZONE_T )
            zone = static_cast<const ZONE*>( a );

        if( b && b->Type() == PCB_PAD_T )
            pad = static_cast<const PAD*>( b );
        else if( b && b->Type() == PCB_ZONE_T )
            zone = static_cast<const ZONE*>( b );

        if( pad )
            parentFootprint = pad->GetParentFootprint();
    }

    DRC_CONSTRAINT constraint;
    constraint.m_Type = aConstraintType;

    auto applyConstraint =
            [&]( const DRC_ENGINE_CONSTRAINT* c )
            {
                DRC_RULE* rule = c->constraint.GetParentRule();
                DRC_RULE* minRule = constraint.GetMinRule();
                DRC_RULE* optRule = constraint.GetOptRule();
                DRC_RULE* maxRule = constraint.GetMaxRule();

                if( c->constraint.m_Value.HasMin() )
                {
                    if( c->parentRule && c->parentRule->IsImplicit() )
                        constraint.m_ImplicitMin = true;
                    else
                        constraint.m_ImplicitMin = false;

                    constraint.m_Value.SetMin( c->constraint.m_Value.Min() );
                    minRule = rule;
                }

                if( c->constraint.m_Value.HasOpt() )
                {
                    constraint.m_Value.SetOpt( c->constraint.m_Value.Opt() );
                    optRule = rule;
                }

                if( c->constraint.m_Value.HasMax() )
                {
                    constraint.m_Value.SetMax( c->constraint.m_Value.Max() );
                    maxRule = rule;
                }

                switch( c->constraint.m_Type )
                {
                case CLEARANCE_CONSTRAINT:
                case COURTYARD_CLEARANCE_CONSTRAINT:
                case SILK_CLEARANCE_CONSTRAINT:
                case HOLE_CLEARANCE_CONSTRAINT:
                case EDGE_CLEARANCE_CONSTRAINT:
                case PHYSICAL_CLEARANCE_CONSTRAINT:
                case PHYSICAL_HOLE_CLEARANCE_CONSTRAINT:
                    if( constraint.m_Value.Min() > MAXIMUM_CLEARANCE )
                        constraint.m_Value.SetMin( MAXIMUM_CLEARANCE );

                    break;

                default:
                    break;
                }

                // While the expectation would be to OR the disallow flags, we've already
                // masked them down to aItem's type -- so we're really only looking for a
                // boolean here.
                constraint.m_DisallowFlags = c->constraint.m_DisallowFlags;

                constraint.m_ZoneConnection = c->constraint.m_ZoneConnection;

                constraint.SetParentRule( rule );
                constraint.SetValueRules( minRule, optRule, maxRule );

                constraint.SetOptionsFromOther( c->constraint );
            };

    const FOOTPRINT* footprints[2] = { a ? a->GetParentFootprint() : nullptr,
                                       b ? b->GetParentFootprint() : nullptr };

    // Handle Footprint net ties, which will zero out the clearance for footprint objects
    if( aConstraintType == CLEARANCE_CONSTRAINT // Only zero clearance, other constraints still apply
        && ( ( ( !ac ) ^ ( !bc ) )// Only apply to cases where we are comparing a connected item to a non-connected item
                                  // and not both connected.  Connected items of different nets still need to be checked
                                  // for their standard clearance value
            || ( ( footprints[0] == footprints[1] )  // Unless both items are in the same footprint
                   && footprints[0] ) )              // And that footprint exists
        && !a_is_non_copper       // Also, both elements need to be on copper layers
        && !b_is_non_copper )
    {
        const BOARD_ITEM* child_items[2] = {a, b};

        // These are the items being compared against, so the order is reversed
        const BOARD_CONNECTED_ITEM* alt_items[2] = {bc, ac};

        for( int ii = 0; ii < 2; ++ii )
        {
            // We need both a footprint item and a connected item to check for a net tie
            if( !footprints[ii] || !alt_items[ii] )
                continue;

            const std::set<int>& netcodes = footprints[ii]->GetNetTieCache( child_items[ii] );

            auto it = netcodes.find( alt_items[ii]->GetNetCode() );

            if( it != netcodes.end() )
            {
                REPORT( "" )
                REPORT( wxString::Format( _( "Net tie on %s; clearance: 0." ),
                                          EscapeHTML( footprints[ii]->GetItemDescription( this, true ) ) ) )

                constraint.SetName( _( "net tie" ) );
                constraint.m_Value.SetMin( 0 );
                return constraint;
            }
        }
    }

    // Local overrides take precedence over everything *except* board min clearance
    if( aConstraintType == CLEARANCE_CONSTRAINT || aConstraintType == HOLE_CLEARANCE_CONSTRAINT )
    {
        int                override_val = 0;
        std::optional<int> overrideA;
        std::optional<int> overrideB;

        if( ac && !b_is_non_copper )
            overrideA = ac->GetClearanceOverrides( nullptr );

        if( bc && !a_is_non_copper )
            overrideB = bc->GetClearanceOverrides( nullptr );

        if( overrideA.has_value() || overrideB.has_value() )
        {
            wxString msg;

            if( overrideA.has_value() )
            {
                REPORT( "" )
                REPORT( wxString::Format( _( "Local override on %s; clearance: %s." ),
                                          EscapeHTML( a->GetItemDescription( this, true ) ),
                                          MessageTextFromValue( overrideA.value() ) ) )

                override_val = ac->GetClearanceOverrides( &msg ).value();
            }

            if( overrideB.has_value() )
            {
                REPORT( "" )
                REPORT( wxString::Format( _( "Local override on %s; clearance: %s." ),
                                          EscapeHTML( b->GetItemDescription( this, true ) ),
                                          MessageTextFromValue( overrideB.value() ) ) )

                if( overrideB > override_val )
                    override_val = bc->GetClearanceOverrides( &msg ).value();
            }

            if( override_val )
            {
                if( aConstraintType == CLEARANCE_CONSTRAINT )
                {
                    if( override_val < m_designSettings->m_MinClearance )
                    {
                        override_val = m_designSettings->m_MinClearance;
                        msg = _( "board minimum" );

                        REPORT( "" )
                        REPORT( wxString::Format( _( "Board minimum clearance: %s." ),
                                                  MessageTextFromValue( override_val ) ) )
                    }
                }
                else
                {
                    if( override_val < m_designSettings->m_HoleClearance )
                    {
                        override_val = m_designSettings->m_HoleClearance;
                        msg = _( "board minimum hole" );

                        REPORT( "" )
                        REPORT( wxString::Format( _( "Board minimum hole clearance: %s." ),
                                                  MessageTextFromValue( override_val ) ) )
                    }
                }

                constraint.SetName( msg );
                constraint.m_Value.SetMin( override_val );
                return constraint;
            }
        }
    }
    else if( aConstraintType == ZONE_CONNECTION_CONSTRAINT )
    {
        if( pad && pad->GetLocalZoneConnection( aLayer ) != ZONE_CONNECTION::INHERITED )
        {
            wxString msg;
            ZONE_CONNECTION override = pad->GetZoneConnectionOverrides( aLayer, &msg );

            REPORT( "" )
            REPORT( wxString::Format( _( "Local override on %s; zone connection: %s." ),
                                      EscapeHTML( pad->GetItemDescription( this, true ) ),
                                      PrintZoneConnection( override ) ) )

            constraint.SetName( msg );
            constraint.m_ZoneConnection = override;
            return constraint;
        }
    }
    else if( aConstraintType == THERMAL_RELIEF_GAP_CONSTRAINT )
    {
        if( pad && pad->GetLocalThermalGapOverride( aLayer, nullptr ) > 0 )
        {
            wxString msg;
            int gap_override = pad->GetLocalThermalGapOverride( aLayer, &msg );

            REPORT( "" )
            REPORT( wxString::Format( _( "Local override on %s; thermal relief gap: %s." ),
                                      EscapeHTML( pad->GetItemDescription( this, true ) ),
                                      MessageTextFromValue( gap_override ) ) )

            constraint.SetName( msg );
            constraint.m_Value.SetMin( gap_override );
            return constraint;
        }
    }
    else if( aConstraintType == THERMAL_SPOKE_WIDTH_CONSTRAINT )
    {
        if( pad && pad->GetLocalSpokeWidthOverride( aLayer, nullptr ) > 0 )
        {
            wxString msg;
            int spoke_override = pad->GetLocalSpokeWidthOverride( aLayer, &msg );

            REPORT( "" )
            REPORT( wxString::Format( _( "Local override on %s; thermal spoke width: %s." ),
                                      EscapeHTML( pad->GetItemDescription( this, true ) ),
                                      MessageTextFromValue( spoke_override ) ) )

            if( zone && zone->GetMinThickness() > spoke_override )
            {
                spoke_override = zone->GetMinThickness();

                REPORT( "" )
                REPORT( wxString::Format( _( "%s min thickness: %s." ),
                                          EscapeHTML( zone->GetItemDescription( this, true ) ),
                                          MessageTextFromValue( spoke_override ) ) )
            }

            constraint.SetName( msg );
            constraint.m_Value.SetMin( spoke_override );
            return constraint;
        }
    }
    else if( aConstraintType == SOLDER_MASK_EXPANSION_CONSTRAINT )
    {
        std::optional<int> override;
        const BOARD_ITEM* overrideItem = a;

        if( pad )
            override = pad->GetLocalSolderMaskMargin();
        else if( a->Type() == PCB_SHAPE_T )
            override = static_cast<const PCB_SHAPE*>( a )->GetLocalSolderMaskMargin();
        else if( const PCB_TRACK* track = dynamic_cast<const PCB_TRACK*>( a ) )
            override = track->GetLocalSolderMaskMargin();

        if( !override.has_value() && pad )
        {
            if( FOOTPRINT* overrideFootprint = pad->GetParentFootprint() )
            {
                override = overrideFootprint->GetLocalSolderMaskMargin();
                overrideItem = overrideFootprint;
            }
        }

        if( override )
        {
            REPORT( "" )
            REPORT( wxString::Format( _( "Local override on %s; solder mask expansion: %s." ),
                                      EscapeHTML( overrideItem->GetItemDescription( this, true ) ),
                                      MessageTextFromValue( override.value() ) ) )

            constraint.m_Value.SetOpt( override.value() );
            return constraint;
        }
    }
    else if( aConstraintType == SOLDER_PASTE_ABS_MARGIN_CONSTRAINT )
    {
        std::optional<int> override;
        const BOARD_ITEM* overrideItem = a;

        if( pad )
            override = pad->GetLocalSolderPasteMargin();

        if( !override.has_value() && pad )
        {
            if( FOOTPRINT* overrideFootprint = pad->GetParentFootprint() )
            {
                override = overrideFootprint->GetLocalSolderPasteMargin();
                overrideItem = overrideFootprint;
            }
        }

        if( override )
        {
            REPORT( "" )
            REPORT( wxString::Format( _( "Local override on %s; solder paste absolute clearance: %s." ),
                                      EscapeHTML( overrideItem->GetItemDescription( this, true ) ),
                                      MessageTextFromValue( override.value() ) ) )

            constraint.m_Value.SetOpt( override.value_or( 0 ) );
            return constraint;
        }
    }
    else if( aConstraintType == SOLDER_PASTE_REL_MARGIN_CONSTRAINT )
    {
        std::optional<double> overrideRatio;
        const BOARD_ITEM* overrideItem = a;

        if( pad )
            overrideRatio = pad->GetLocalSolderPasteMarginRatio();

        if( !overrideRatio.has_value() && pad )
        {
            if( FOOTPRINT* overrideFootprint = pad->GetParentFootprint() )
            {
                overrideRatio = overrideFootprint->GetLocalSolderPasteMarginRatio();
                overrideItem = overrideFootprint;
            }
        }

        if( overrideRatio )
        {
            REPORT( "" )
            REPORT( wxString::Format( _( "Local override on %s; solder paste relative clearance: %s." ),
                                      EscapeHTML( overrideItem->GetItemDescription( this, true ) ),
                                      MessageTextFromValue( overrideRatio.value() * 100.0 ) ) )

            constraint.m_Value.SetOpt( KiROUND( overrideRatio.value_or( 0 ) * 1000 ) );
            return constraint;
        }
    }

    auto testAssertion =
            [&]( const DRC_ENGINE_CONSTRAINT* c )
            {
                REPORT( wxString::Format( _( "Checking assertion '%s'." ),
                                          EscapeHTML( c->constraint.m_Test->GetExpression() ) ) )

                if( c->constraint.m_Test->EvaluateFor( a, b, c->constraint.m_Type, aLayer, aReporter ) )
                    REPORT( _( "Assertion passed." ) )
                else
                    REPORT( EscapeHTML( _( "--> Assertion failed. <--" ) ) )
            };

    // Within a single EvalRules call a, b, aLayer and the constraint type are fixed, so a rule
    // condition's result depends only on its expression. Large rule sets contain many rules with
    // identical conditions; caching by expression collapses those duplicates into one evaluation
    // each and avoids re-running the (allocation-heavy) expression VM. Only used on the bulk path
    // with no reporter, since the reporter path has reporting side effects.
    std::unordered_map<wxString, bool> conditionCache;
    DRC_GEOMETRY_INVARIANT_CONDITIONS* invariantConditions = aInvariantConditions;

    if( invariantConditions
        && ( invariantConditions->m_itemA != a || invariantConditions->m_itemB != b
             || invariantConditions->m_layer != aLayer ) )
    {
        invariantConditions->m_itemA = a;
        invariantConditions->m_itemB = b;
        invariantConditions->m_layer = aLayer;
        invariantConditions->m_results.clear();
    }

    auto reportConstraintHeader =
            [&]( const DRC_ENGINE_CONSTRAINT* c )
            {
                REPORT( "" )

                bool implicit = c->parentRule && c->parentRule->IsImplicit();

                switch( c->constraint.m_Type )
                {
                case CLEARANCE_CONSTRAINT:
                case COURTYARD_CLEARANCE_CONSTRAINT:
                case SILK_CLEARANCE_CONSTRAINT:
                case HOLE_CLEARANCE_CONSTRAINT:
                case EDGE_CLEARANCE_CONSTRAINT:
                case PHYSICAL_CLEARANCE_CONSTRAINT:
                case PHYSICAL_HOLE_CLEARANCE_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s clearance: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromValue( c->constraint.m_Value.Min() ) ) )
                    break;
                case CREEPAGE_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s creepage: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromValue( c->constraint.m_Value.Min() ) ) )
                    break;
                case MAX_UNCOUPLED_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s max uncoupled length: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromValue( c->constraint.m_Value.Max() ) ) )
                    break;

                case SKEW_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s max skew: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromValue( c->constraint.m_Value.Max() ) ) )
                    break;

                case THERMAL_RELIEF_GAP_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s gap: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromValue( c->constraint.m_Value.Min() ) ) )
                    break;

                case THERMAL_SPOKE_WIDTH_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s thermal spoke width: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromValue( c->constraint.m_Value.Opt() ) ) )
                    break;

                case SOLDER_MASK_EXPANSION_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s solder mask expansion: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromValue( c->constraint.m_Value.Opt() ) ) )
                    break;

                case SOLDER_PASTE_ABS_MARGIN_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s solder paste absolute clearance: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromValue( c->constraint.m_Value.Opt() ) ) )
                    break;

                case SOLDER_PASTE_REL_MARGIN_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s solder paste relative clearance: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromValue( c->constraint.m_Value.Opt() ) ) )
                    break;

                case MIN_RESOLVED_SPOKES_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s min spoke count: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromUnscaledValue( c->constraint.m_Value.Min() ) ) )
                    break;

                case MICROVIA_STACK_DEPTH_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s max microvia stack depth: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              MessageTextFromUnscaledValue( c->constraint.m_Value.Max() ) ) )
                    break;

                case HOLE_ASPECT_RATIO_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s max hole aspect ratio: %.3f." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              c->constraint.m_Value.Max() / 1000.0 ) )
                    break;

                case ZONE_CONNECTION_CONSTRAINT:
                    REPORT( wxString::Format( _( "Checking %s zone connection: %s." ),
                                              EscapeHTML( c->constraint.GetName() ),
                                              PrintZoneConnection( c->constraint.m_ZoneConnection ) ) )
                    break;

                case TRACK_WIDTH_CONSTRAINT:
                case ANNULAR_WIDTH_CONSTRAINT:
                case VIA_DIAMETER_CONSTRAINT:
                case HOLE_SIZE_CONSTRAINT:
                case TEXT_HEIGHT_CONSTRAINT:
                case DIFF_PAIR_GAP_CONSTRAINT:
                case LENGTH_CONSTRAINT:
                case NET_CHAIN_LENGTH_CONSTRAINT:
                case NET_CHAIN_STUB_LENGTH_CONSTRAINT:
                case NET_CHAIN_RETURN_PATH_CONSTRAINT:
                case LINE_WIDTH_CONSTRAINT:
                case CONNECTION_WIDTH_CONSTRAINT:
                case HOLE_TO_HOLE_CONSTRAINT:
                {
                    if( implicit )
                    {
                        switch( c->constraint.m_Type )
                        {
                        case TRACK_WIDTH_CONSTRAINT:
                            if( c->constraint.m_Value.HasOpt() )
                            {
                                REPORT( wxString::Format( _( "Checking %s track width: opt %s." ),
                                                          EscapeHTML( c->constraint.GetName() ),
                                                          MessageTextFromValue( c->constraint.m_Value.Opt() ) ) )
                            }
                            else if( c->constraint.m_Value.HasMin() )
                            {
                                REPORT( wxString::Format( _( "Checking %s track width: min %s." ),
                                                          EscapeHTML( c->constraint.GetName() ),
                                                          MessageTextFromValue( c->constraint.m_Value.Min() ) ) )
                            }

                            break;

                        case ANNULAR_WIDTH_CONSTRAINT:
                            REPORT( wxString::Format( _( "Checking %s annular width: min %s." ),
                                                      EscapeHTML( c->constraint.GetName() ),
                                                      MessageTextFromValue( c->constraint.m_Value.Opt() ) ) )
                            break;

                        case VIA_DIAMETER_CONSTRAINT:
                            if( c->constraint.m_Value.HasOpt() )
                            {
                                REPORT( wxString::Format( _( "Checking %s via diameter: opt %s." ),
                                                          EscapeHTML( c->constraint.GetName() ),
                                                          MessageTextFromValue( c->constraint.m_Value.Opt() ) ) )
                            }
                            else if( c->constraint.m_Value.HasMin() )
                            {
                                REPORT( wxString::Format( _( "Checking %s via diameter: min %s." ),
                                                          EscapeHTML( c->constraint.GetName() ),
                                                          MessageTextFromValue( c->constraint.m_Value.Min() ) ) )
                            }
                            break;

                        case HOLE_SIZE_CONSTRAINT:
                            if( c->constraint.m_Value.HasOpt() )
                            {
                                REPORT( wxString::Format( _( "Checking %s hole size: opt %s." ),
                                                          EscapeHTML( c->constraint.GetName() ),
                                                          MessageTextFromValue( c->constraint.m_Value.Opt() ) ) )
                            }
                            else if( c->constraint.m_Value.HasMin() )
                            {
                                REPORT( wxString::Format( _( "Checking %s hole size: min %s." ),
                                                          EscapeHTML( c->constraint.GetName() ),
                                                          MessageTextFromValue( c->constraint.m_Value.Min() ) ) )
                            }

                            break;

                        case TEXT_HEIGHT_CONSTRAINT:
                        case LINE_WIDTH_CONSTRAINT:
                        case CONNECTION_WIDTH_CONSTRAINT:
                            REPORT( wxString::Format( _( "Checking %s: min %s." ),
                                                      EscapeHTML( c->constraint.GetName() ),
                                                      MessageTextFromValue( c->constraint.m_Value.Min() ) ) )
                            break;

                        case DIFF_PAIR_GAP_CONSTRAINT:
                            if( c->constraint.m_Value.HasOpt() )
                            {
                                REPORT( wxString::Format( _( "Checking %s diff pair gap: opt %s." ),
                                                          EscapeHTML( c->constraint.GetName() ),
                                                          MessageTextFromValue( c->constraint.m_Value.Opt() ) ) )
                            }
                            else if( c->constraint.m_Value.HasMin() )
                            {
                                REPORT( wxString::Format( _( "Checking %s clearance: min %s." ),
                                                          EscapeHTML( c->constraint.GetName() ),
                                                          MessageTextFromValue( c->constraint.m_Value.Min() ) ) )
                            }

                            break;

                        case HOLE_TO_HOLE_CONSTRAINT:
                            REPORT( wxString::Format( _( "Checking %s hole to hole: min %s." ),
                                                      EscapeHTML( c->constraint.GetName() ),
                                                      MessageTextFromValue( c->constraint.m_Value.Min() ) ) )
                            break;

                        default:
                            REPORT( wxString::Format( _( "Checking %s." ),
                                                      EscapeHTML( c->constraint.GetName() ) ) )
                        }
                    }
                    else
                    {
                        REPORT( wxString::Format( _( "Checking %s: min %s; opt %s; max %s." ),
                                                  EscapeHTML( c->constraint.GetName() ),
                                                  c->constraint.m_Value.HasMin()
                                                                ? MessageTextFromValue( c->constraint.m_Value.Min() )
                                                                : wxT( "<i>" ) + _( "undefined" ) + wxT( "</i>" ),
                                                  c->constraint.m_Value.HasOpt()
                                                                ? MessageTextFromValue( c->constraint.m_Value.Opt() )
                                                                : wxT( "<i>" ) + _( "undefined" ) + wxT( "</i>" ),
                                                  c->constraint.m_Value.HasMax()
                                                                ? MessageTextFromValue( c->constraint.m_Value.Max() )
                                                                : wxT( "<i>" ) + _( "undefined" ) + wxT( "</i>" ) ) )
                    }
                    break;
                }

                default:
                    REPORT( wxString::Format( _( "Checking %s." ), EscapeHTML( c->constraint.GetName() ) ) )
                }
            };

    auto checkCondition =
            [&]( const DRC_ENGINE_CONSTRAINT* c, REPORTER* r )
            {
                bool condMatched = false;

                if( r )
                {
                    condMatched = c->condition->EvaluateFor( a, b, c->constraint.m_Type, aLayer, r );
                }
                else
                {
                    auto evaluate =
                            [&]()
                            {
                                const wxString& expr = c->condition->GetExpression();
                                auto            it = conditionCache.find( expr );

                                if( it != conditionCache.end() )
                                    return it->second;

                                bool matched = c->condition->EvaluateFor( a, b, c->constraint.m_Type, aLayer, r );
                                conditionCache[expr] = matched;
                                return matched;
                            };

                    if( invariantConditions && !c->condition->DependsOnItemGeometry() )
                    {
                        auto [it, inserted] = invariantConditions->m_results.try_emplace(
                                std::make_pair( c->condition, c->constraint.m_Type ), false );

                        if( inserted )
                            it->second = evaluate();

                        condMatched = it->second;
                    }
                    else
                    {
                        condMatched = evaluate();
                    }
                }

                return condMatched;
            };

    auto processConstraint =
            [&]( const DRC_ENGINE_CONSTRAINT* c )
            {
                bool implicit = c->parentRule && c->parentRule->IsImplicit();

                if( implicit && c->parentRule->GetImplicitSource() == DRC_IMPLICIT_SOURCE::NET_CLASS )
                {
                    if( c->constraint.m_Type == CLEARANCE_CONSTRAINT )
                    {
                        if( a_is_non_copper || b_is_non_copper )
                        {
                            reportConstraintHeader( c );
                            REPORT( _( "Netclass clearances apply only between copper items." ) )
                            return;
                        }
                    }

                    // The condition starts with A.hasExactNetclass( tag ) and is tried both ways round, so
                    // it cannot match unless one of the items is in that netclass
                    const wxString& netclassName = c->parentRule->m_ImplicitNetclass;

                    if( !netclassName.empty()
                        && !( acNetclass && acNetclass->NameEquals( netclassName ) )
                        && !( bcNetclass && bcNetclass->NameEquals( netclassName ) ) )
                    {
                        return;
                    }

                    if( !checkCondition( c, nullptr ) )
                        return;
                }

                reportConstraintHeader( c );

                if( c->constraint.m_Type == CLEARANCE_CONSTRAINT )
                {
                    if( a_is_non_copper )
                    {
                        REPORT( wxString::Format( _( "%s contains no copper.  Constraint ignored." ),
                                                  EscapeHTML( a->GetItemDescription( this, true ) ) ) )
                        return;
                    }
                    else if( b_is_non_copper )
                    {
                        REPORT( wxString::Format( _( "%s contains no copper.  Constraint ignored." ),
                                                  EscapeHTML( b->GetItemDescription( this, true ) ) ) )
                        return;
                    }
                }
                else if( c->constraint.m_Type == DISALLOW_CONSTRAINT )
                {
                    // A footprint's own keepout never applies to that footprint; decide
                    // ownership from the rule's zone so a hijacked UUID cache can't defeat it
                    if( c->implicitKeepoutOwner && a == c->implicitKeepoutOwner )
                    {
                        REPORT( _( "Keepout belongs to the footprint under test; constraint ignored." ) )
                        return;
                    }

                    int mask;

                    if( a->GetFlags() & HOLE_PROXY )
                    {
                        mask = DRC_DISALLOW_HOLES;
                    }
                    else if( a->Type() == PCB_VIA_T )
                    {
                        const PCB_VIA* via = static_cast<const PCB_VIA*>( a );

                        if( via->IsMicroVia() )
                            mask = DRC_DISALLOW_MICRO_VIAS;
                        else if( via->IsBlindVia() )
                            mask = DRC_DISALLOW_BLIND_VIAS;
                        else if( via->IsBuriedVia() )
                            mask = DRC_DISALLOW_BURIED_VIAS;
                        else
                            mask = DRC_DISALLOW_THROUGH_VIAS;
                    }
                    else
                    {
                        switch( a->Type() )
                        {
                        case PCB_TRACE_T:         mask = DRC_DISALLOW_TRACKS;     break;
                        case PCB_ARC_T:           mask = DRC_DISALLOW_TRACKS;     break;
                        case PCB_PAD_T:           mask = DRC_DISALLOW_PADS;       break;
                        case PCB_FOOTPRINT_T:     mask = DRC_DISALLOW_FOOTPRINTS; break;
                        case PCB_SHAPE_T:         mask = DRC_DISALLOW_GRAPHICS;   break;
                        case PCB_BARCODE_T:       mask = DRC_DISALLOW_GRAPHICS;   break;
                        case PCB_FIELD_T:         mask = DRC_DISALLOW_TEXTS;      break;
                        case PCB_TEXT_T:          mask = DRC_DISALLOW_TEXTS;      break;
                        case PCB_TEXTBOX_T:       mask = DRC_DISALLOW_TEXTS;      break;
                        case PCB_TABLE_T:
                        case PCB_DRILL_CHART_T:
                        case PCB_STACKUP_TABLE_T: mask = DRC_DISALLOW_TEXTS;      break;

                        case PCB_ZONE_T:
                            // Treat teardrop areas as tracks for DRC purposes
                            if( static_cast<const ZONE*>( a )->IsTeardropArea() )
                                mask = DRC_DISALLOW_TRACKS;
                            else
                                mask = DRC_DISALLOW_ZONES;

                            break;

                        case PCB_LOCATE_HOLE_T:
                            mask = DRC_DISALLOW_HOLES;
                            break;

                        default:
                            mask = 0;
                            break;
                        }
                    }

                    if( ( c->constraint.m_DisallowFlags & mask ) == 0 )
                    {
                        if( implicit )
                            REPORT( _( "Keepout constraint not met." ) )
                        else
                            REPORT( _( "Disallow constraint not met." ) )

                        return;
                    }

                    LSET itemLayers = a->GetLayerSet();

                    if( a->Type() == PCB_FOOTPRINT_T )
                    {
                        const FOOTPRINT* footprint = static_cast<const FOOTPRINT*>( a );

                        if( !footprint->GetCourtyard( F_CrtYd ).IsEmpty() )
                            itemLayers |= LSET::FrontMask();

                        if( !footprint->GetCourtyard( B_CrtYd ).IsEmpty() )
                            itemLayers |= LSET::BackMask();
                    }

                    if( !( c->layerTest & itemLayers ).any() )
                    {
                        if( implicit )
                        {
                            REPORT( _( "Keepout layer(s) not matched." ) )
                        }
                        else if( c->parentRule )
                        {
                            REPORT( wxString::Format( _( "Rule layer '%s' not matched; rule ignored." ),
                                                      EscapeHTML( c->parentRule->m_LayerSource ) ) )
                        }
                        else
                        {
                            REPORT( _( "Rule layer not matched; rule ignored." ) )
                        }

                        return;
                    }
                }

                if( ( IsPcbLayer( aLayer ) && !c->layerTest.test( aLayer ) )
                    || ( m_board->GetEnabledLayers() & c->layerTest ).count() == 0 )
                {
                    if( implicit )
                    {
                        REPORT( _( "Constraint layer not matched." ) )
                    }
                    else if( c->parentRule )
                    {
                        REPORT( wxString::Format( _( "Rule layer '%s' not matched; rule ignored." ),
                                                  EscapeHTML( c->parentRule->m_LayerSource ) ) )
                    }
                    else
                    {
                        REPORT( _( "Rule layer not matched; rule ignored." ) )
                    }
                }
                else if( c->constraint.m_Type == HOLE_TO_HOLE_CONSTRAINT
                        && ( !a->HasHole() || !b->HasHole() ) )
                {
                    // Hole-to-hole only applies between two mechanical holes; this covers both
                    // round drilled holes and milled (oval) slots, but not a hole paired with
                    // a non-hole item.
                    const BOARD_ITEM* nonHole = a->HasHole() ? b : a;

                    REPORT( wxString::Format( _( "%s does not have a hole; rule ignored." ),
                                              nonHole->GetItemDescription( this, true ) ) )
                }
                else if( !c->condition || c->condition->GetExpression().IsEmpty() )
                {
                    if( aReporter )
                    {
                        if( implicit )
                        {
                            REPORT( _( "Unconditional constraint applied." ) )
                        }
                        else if( constraint.m_Type == ASSERTION_CONSTRAINT )
                        {
                            REPORT( _( "Unconditional rule applied." ) )
                            testAssertion( c );
                        }
                        else
                        {
                            REPORT( _( "Unconditional rule applied; overrides previous constraints." ) )
                        }
                    }

                    applyConstraint( c );
                }
                else
                {
                    // For implicit keepout rules with a pre-resolved zone pointer, skip the
                    // expensive expression evaluation when the item doesn't overlap the
                    // zone's bounding box. This avoids UUID string parsing and cache lock
                    // contention for the vast majority of item-keepout pairs.
                    if( c->implicitKeepoutZone && !aReporter && m_board->IsItemIndexedById( c->implicitKeepoutZone ) )
                    {
                        BOX2I itemBBox = a->GetBoundingBox();
                        BOX2I zoneBBox = c->implicitKeepoutZone->GetBoundingBox();

                        if( !itemBBox.Intersects( zoneBBox ) )
                            return;
                    }

                    if( implicit )
                    {
                        // Don't report on implicit rule conditions; they're synthetic.
                    }
                    else
                    {
                        REPORT( wxString::Format( _( "Checking rule condition '%s'." ),
                                                  EscapeHTML( c->condition->GetExpression() ) ) )
                    }

                    bool condMatched;

                    if( implicit && c->parentRule->GetImplicitSource() == DRC_IMPLICIT_SOURCE::NET_CLASS )
                        condMatched = true;
                    else
                        condMatched = checkCondition( c, aReporter );

                    if( condMatched )
                    {
                        if( aReporter )
                        {
                            if( implicit )
                            {
                                REPORT( _( "Constraint applied." ) )
                            }
                            else if( constraint.m_Type == ASSERTION_CONSTRAINT )
                            {
                                REPORT( _( "Rule applied." ) )
                                testAssertion( c );
                            }
                            else
                            {
                                REPORT( _( "Rule applied; overrides previous constraints." ) )
                            }
                        }

                        applyConstraint( c );
                    }
                    else
                    {
                        REPORT( implicit ? _( "Membership not satisfied; constraint ignored." )
                                         : _( "Condition not satisfied; rule ignored." ) )
                    }
                }
            };

    // Fast-path for netclass clearance when no explicit or diff pair override rules exist
    if( aConstraintType == CLEARANCE_CONSTRAINT
        && !m_hasExplicitClearanceRules
        && !m_hasDiffPairClearanceOverrides
        && !aReporter
        && !a_is_non_copper
        && ( !b || !b_is_non_copper ) )
    {
        DRC_RULE* netclassRule = nullptr;
        int       clearance = 0;

        // Get netclass names outside of the lock to minimize critical section
        wxString ncNameA;
        wxString ncNameB;

        if( ac )
        {
            NETCLASS* ncA = ac->GetEffectiveNetClass();

            if( ncA )
                ncNameA = ncA->GetName();
        }

        if( bc )
        {
            NETCLASS* ncB = bc->GetEffectiveNetClass();

            if( ncB )
                ncNameB = ncB->GetName();
        }

        // Look up clearances with shared lock protection
        if( !ncNameA.empty() || !ncNameB.empty() )
        {
            std::shared_lock<std::shared_mutex> readLock( m_clearanceCacheMutex );

            if( !ncNameA.empty() )
            {
                auto it = m_netclassClearances.find( ncNameA );

                if( it != m_netclassClearances.end() )
                {
                    netclassRule = it->second;
                    clearance = netclassRule->m_Constraints[0].m_Value.Min();
                }
            }

            if( !ncNameB.empty() )
            {
                auto it = m_netclassClearances.find( ncNameB );

                if( it != m_netclassClearances.end() && it->second->m_Constraints[0].m_Value.Min() > clearance )
                {
                    netclassRule = it->second;
                    clearance = netclassRule->m_Constraints[0].m_Value.Min();
                }
            }
        }

        if( clearance > 0 )
        {
            constraint.m_Value.SetMin( clearance );
            constraint.m_ImplicitMin = true;
            constraint.SetParentRule( netclassRule );
        }
    }
    else
    {
        auto it = m_constraintMap.find( aConstraintType );

        if( it != m_constraintMap.end() )
        {
            for( DRC_ENGINE_CONSTRAINT* rule : *it->second )
                processConstraint( rule );
        }

        // DIFF_PAIR_GAP_CONSTRAINT must also respect CLEARANCE_CONSTRAINTs when called with two items
        if( aConstraintType == DIFF_PAIR_GAP_CONSTRAINT && b != nullptr )
        {
            DRC_CONSTRAINT clearanceConstraint =
                    EvalRules( CLEARANCE_CONSTRAINT, a, b, aLayer, nullptr, aInvariantConditions );

            REPORT( "" )
            REPORT( wxString::Format( _( "Resolved minimum clearance: %s." ),
                                      MessageTextFromValue( clearanceConstraint.m_Value.Min() ) ) )

            if( constraint.m_Value.Min() < clearanceConstraint.m_Value.Min() )
            {
                constraint.m_Value.SetMin( clearanceConstraint.m_Value.Min() );
                constraint.SetValueRules( clearanceConstraint.GetMinRule(), constraint.GetOptRule(),
                                          constraint.GetMaxRule() );
            }

            return constraint;
        }
    }

    if( constraint.GetParentRule() && !constraint.GetParentRule()->IsImplicit() )
        return constraint;

    // Special case for properties which can be inherited from parent footprints.  We've already
    // checked for local overrides, and there were no rules targetting the item itself, so we know
    // we're inheriting and need to see if there are any rules targetting the parent footprint.
    if( pad && parentFootprint && (   aConstraintType == ZONE_CONNECTION_CONSTRAINT
                                   || aConstraintType == THERMAL_RELIEF_GAP_CONSTRAINT
                                   || aConstraintType == THERMAL_SPOKE_WIDTH_CONSTRAINT
                                   || aConstraintType == SOLDER_MASK_EXPANSION_CONSTRAINT
                                   || aConstraintType == SOLDER_PASTE_ABS_MARGIN_CONSTRAINT
                                   || aConstraintType == SOLDER_PASTE_REL_MARGIN_CONSTRAINT ) )
    {
        REPORT( "" )
        REPORT( wxString::Format( _( "Inheriting from parent: %s." ),
                                  EscapeHTML( parentFootprint->GetItemDescription( this, true ) ) ) )

        if( a == pad )
            a = parentFootprint;
        else
            b = parentFootprint;

        // a/b just changed, so conditions evaluated against the pad must not be reused for the
        // parent footprint.
        conditionCache.clear();
        invariantConditions = nullptr;

        auto it = m_constraintMap.find( aConstraintType );

        if( it != m_constraintMap.end() )
        {
            for( DRC_ENGINE_CONSTRAINT* rule : *it->second )
                processConstraint( rule );

            if( constraint.GetParentRule() && !constraint.GetParentRule()->IsImplicit() )
                return constraint;
        }

        // Found nothing again?  Return the defaults.
        if( aConstraintType == SOLDER_MASK_EXPANSION_CONSTRAINT )
        {
            constraint.SetParentRule( nullptr );
            constraint.SetName( _( "board setup" ) );
            constraint.m_Value.SetOpt( m_designSettings->m_SolderMaskExpansion );
            return constraint;
        }
        else if( aConstraintType == SOLDER_PASTE_ABS_MARGIN_CONSTRAINT )
        {
            constraint.SetParentRule( nullptr );
            constraint.SetName( _( "board setup" ) );
            constraint.m_Value.SetOpt( m_designSettings->m_SolderPasteMargin );
            return constraint;
        }
        else if( aConstraintType == SOLDER_PASTE_REL_MARGIN_CONSTRAINT )
        {
            constraint.SetParentRule( nullptr );
            constraint.SetName( _( "board setup" ) );
            constraint.m_Value.SetOpt( KiROUND( m_designSettings->m_SolderPasteMarginRatio * 1000 ) );
            return constraint;
        }
    }

    // Unfortunately implicit rules don't work for local clearances (such as zones) because
    // they have to be max'ed with netclass values (which are already implicit rules), and our
    // rule selection paradigm is "winner takes all".
    if( aConstraintType == CLEARANCE_CONSTRAINT )
    {
        int  global = constraint.m_Value.Min();
        int  clearance = global;
        bool needBlankLine = true;

        if( ac && ac->GetLocalClearance().has_value() )
        {
            int localA = ac->GetLocalClearance().value();

            if( needBlankLine )
            {
                REPORT( "" )
                needBlankLine = false;
            }

            REPORT( wxString::Format( _( "Local clearance on %s: %s." ),
                                      EscapeHTML( a->GetItemDescription( this, true ) ),
                                      MessageTextFromValue( localA ) ) )

            if( localA > clearance )
            {
                wxString msg;
                clearance = ac->GetLocalClearance( &msg ).value();
                constraint.SetParentRule( nullptr );
                constraint.SetName( msg );
                constraint.m_Value.SetMin( clearance );
            }
        }

        if( bc && bc->GetLocalClearance().has_value() )
        {
            int localB = bc->GetLocalClearance().value();

            if( needBlankLine )
            {
                REPORT( "" )
                needBlankLine = false;
            }

            REPORT( wxString::Format( _( "Local clearance on %s: %s." ),
                                      EscapeHTML( b->GetItemDescription( this, true ) ),
                                      MessageTextFromValue( localB ) ) )

            if( localB > clearance )
            {
                wxString msg;
                clearance = bc->GetLocalClearance( &msg ).value();
                constraint.SetParentRule( nullptr );
                constraint.SetName( msg );
                constraint.m_Value.SetMin( clearance );
            }
        }

        if( !a_is_non_copper && !b_is_non_copper )
        {
            if( needBlankLine )
            {
                REPORT( "" )
                needBlankLine = false;
            }

            REPORT( wxString::Format( _( "Board minimum clearance: %s." ),
                                      MessageTextFromValue( m_designSettings->m_MinClearance ) ) )

            if( clearance < m_designSettings->m_MinClearance )
            {
                constraint.SetParentRule( nullptr );
                constraint.SetName( _( "board minimum" ) );
                constraint.m_Value.SetMin( m_designSettings->m_MinClearance );
            }
        }

        return constraint;
    }
    else if( aConstraintType == ZONE_CONNECTION_CONSTRAINT )
    {
        if( pad && parentFootprint )
        {
            ZONE_CONNECTION local = parentFootprint->GetLocalZoneConnection();

            if( local != ZONE_CONNECTION::INHERITED )
            {
                REPORT( "" )
                REPORT( wxString::Format( _( "%s zone connection: %s." ),
                                          EscapeHTML( parentFootprint->GetItemDescription( this, true ) ),
                                          PrintZoneConnection( local ) ) )

                constraint.SetParentRule( nullptr );
                constraint.SetName( _( "footprint" ) );
                constraint.m_ZoneConnection = local;
                return constraint;
            }
        }

        if( zone )
        {
            ZONE_CONNECTION local = zone->GetPadConnection();

            REPORT( "" )
            REPORT( wxString::Format( _( "%s pad connection: %s." ),
                                      EscapeHTML( zone->GetItemDescription( this, true ) ),
                                      PrintZoneConnection( local ) ) )

            constraint.SetParentRule( nullptr );
            constraint.SetName( _( "zone" ) );
            constraint.m_ZoneConnection = local;
            return constraint;
        }
    }
    else if( aConstraintType == THERMAL_RELIEF_GAP_CONSTRAINT )
    {
        if( zone )
        {
            int local = zone->GetThermalReliefGap();

            REPORT( "" )
            REPORT( wxString::Format( _( "%s thermal relief gap: %s." ),
                                      EscapeHTML( zone->GetItemDescription( this, true ) ),
                                      MessageTextFromValue( local ) ) )

            constraint.SetParentRule( nullptr );
            constraint.SetName( _( "zone" ) );
            constraint.m_Value.SetMin( local );
            return constraint;
        }
    }
    else if( aConstraintType == THERMAL_SPOKE_WIDTH_CONSTRAINT )
    {
        if( zone )
        {
            int local = zone->GetThermalReliefSpokeWidth();

            REPORT( "" )
            REPORT( wxString::Format( _( "%s thermal spoke width: %s." ),
                                      EscapeHTML( zone->GetItemDescription( this, true ) ),
                                      MessageTextFromValue( local ) ) )

            constraint.SetParentRule( nullptr );
            constraint.SetName( _( "zone" ) );
            constraint.m_Value.SetMin( local );
            return constraint;
        }
    }

    if( !constraint.GetParentRule() )
    {
        constraint.m_Type = NULL_CONSTRAINT;
        constraint.m_DisallowFlags = 0;
    }

    return constraint;
}


DRC_CLEARANCE_BATCH DRC_ENGINE::EvalClearanceBatch( const BOARD_ITEM* a, const BOARD_ITEM* b, PCB_LAYER_ID aLayer )
{
    DRC_CLEARANCE_BATCH result;
    DRC_CONSTRAINT c;

    c = EvalRules( CLEARANCE_CONSTRAINT, a, b, aLayer );

    if( c.m_Value.HasMin() )
        result.clearance = c.m_Value.Min();

    c = EvalRules( HOLE_CLEARANCE_CONSTRAINT, a, b, aLayer );

    if( c.m_Value.HasMin() )
        result.holeClearance = c.m_Value.Min();

    c = EvalRules( HOLE_TO_HOLE_CONSTRAINT, a, b, aLayer );

    if( c.m_Value.HasMin() )
        result.holeToHole = c.m_Value.Min();

    c = EvalRules( EDGE_CLEARANCE_CONSTRAINT, a, b, aLayer );

    if( c.m_Value.HasMin() )
        result.edgeClearance = c.m_Value.Min();

    c = EvalRules( PHYSICAL_CLEARANCE_CONSTRAINT, a, b, aLayer );

    if( c.m_Value.HasMin() )
        result.physicalClearance = c.m_Value.Min();

    return result;
}


// The layer an assertion tests aItem on, or none when aRuleLayers misses it
static std::optional<PCB_LAYER_ID> getAssertionLayer( const BOARD* aBoard, const BOARD_ITEM* aItem,
                                                      const LSET& aRuleLayers )
{
    LSET itemLayers = aItem->GetLayerSet();
    LSET ruleLayers = itemLayers & aRuleLayers;

    // A hole pad may have no layers at all and then has no layer to mismatch
    if( itemLayers.any() && !ruleLayers.any() )
        return std::nullopt;

    PCB_LAYER_ID layer = aItem->GetLayer();

    // A through via reports F.Cu but a B.Cu rule must test it on B.Cu
    if( IsPcbLayer( layer ) && ruleLayers.any() && !aRuleLayers.test( layer ) )
    {
        LSET enabledRuleLayers = ruleLayers & aBoard->GetEnabledLayers();

        if( !enabledRuleLayers.any() )
            return std::nullopt;

        layer = *enabledRuleLayers.begin();
    }

    return layer;
}


void DRC_ENGINE::ProcessAssertions( const BOARD_ITEM* a,
                                    std::function<void( const DRC_CONSTRAINT*, PCB_LAYER_ID )> aFailureHandler,
                                    REPORTER* aReporter )
{
    /*
     * NOTE: all string manipulation MUST BE KEPT INSIDE the REPORT macro.  It absolutely
     * kills performance when running bulk DRC tests (where aReporter is nullptr).
     */

    auto testAssertion =
            [&]( const DRC_ENGINE_CONSTRAINT* c, PCB_LAYER_ID aLayer )
            {
                REPORT( wxString::Format( _( "Checking rule assertion '%s'." ),
                                          EscapeHTML( c->constraint.m_Test->GetExpression() ) ) )

                if( c->constraint.m_Test->EvaluateFor( a, nullptr, c->constraint.m_Type, aLayer, aReporter ) )
                {
                    REPORT( _( "Assertion passed." ) )
                }
                else
                {
                    REPORT( EscapeHTML( _( "--> Assertion failed. <--" ) ) )
                    aFailureHandler( &c->constraint, aLayer );
                }
            };

    auto processConstraint =
            [&]( const DRC_ENGINE_CONSTRAINT* c )
            {
                REPORT( "" )
                REPORT( wxString::Format( _( "Checking %s." ), c->constraint.GetName() ) )

                std::optional<PCB_LAYER_ID> assertionLayer = getAssertionLayer( m_board, a, c->layerTest );

                if( !assertionLayer )
                {
                    REPORT( wxString::Format( _( "Rule layer '%s' not matched; rule ignored." ),
                                              EscapeHTML( c->parentRule->m_LayerSource ) ) )
                    return;
                }

                PCB_LAYER_ID layer = *assertionLayer;

                if( !c->condition || c->condition->GetExpression().IsEmpty() )
                {
                    REPORT( _( "Unconditional rule applied." ) )
                    testAssertion( c, layer );
                }
                else
                {
                    REPORT( wxString::Format( _( "Checking rule condition '%s'." ),
                                              EscapeHTML( c->condition->GetExpression() ) ) )

                    if( c->condition->EvaluateFor( a, nullptr, c->constraint.m_Type, layer, aReporter ) )
                    {
                        REPORT( _( "Rule applied." ) )
                        testAssertion( c, layer );
                    }
                    else
                    {
                        REPORT( _( "Condition not satisfied; rule ignored." ) )
                    }
                }
            };

    auto it = m_constraintMap.find( ASSERTION_CONSTRAINT );

    if( it != m_constraintMap.end() )
    {
        for( int ii = 0; ii < (int) it->second->size(); ++ii )
            processConstraint( it->second->at( ii ) );
    }
}


#undef REPORT


bool DRC_ENGINE::IsErrorLimitExceeded( int error_code )
{
    assert( error_code >= 0 && error_code <= DRCE_LAST );
    flushOnRunTestsThread();

    std::lock_guard<std::mutex> lock( m_errorLimitsMutex );
    return m_errorLimits[ error_code ] <= 0;
}


int DRC_ENGINE::GetErrorLimit( int error_code )
{
    assert( error_code >= 0 && error_code <= DRCE_LAST );
    flushOnRunTestsThread();

    std::lock_guard<std::mutex> lock( m_errorLimitsMutex );
    return std::max( 0, m_errorLimits[ error_code ] );
}


void DRC_ENGINE::flushOnRunTestsThread()
{
    // Workers have joined whenever the RunTests thread asks, so what it has pending is complete
    if( std::this_thread::get_id() == m_runTestsThread && m_deferViolations && !m_flushingViolations )
        flushPendingViolations();
}


void DRC_ENGINE::ReportViolation( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos,
                                  int aMarkerLayer, const std::function<void( PCB_MARKER* )>& aPathGenerator )
{
    std::lock_guard<std::mutex> guard( m_violationMutex );
    int                         code = aItem->GetErrorCode();
    int                         limit;

    {
        std::lock_guard<std::mutex> lock( m_errorLimitsMutex );

        // Providers pre-check IsErrorLimitExceeded(), but that check is racy when items
        // are processed in parallel, letting many threads slip past the cap and overshoot
        // it.  Enforce the per-code limit atomically here so the reported count is exact
        // and reproducible regardless of worker scheduling.
        if( m_errorLimits[ code ] <= 0 )
            return;

        // Deferred violations count against the limit when flushed, in sorted order, so the
        // kept subset does not depend on which thread found its violations first
        if( !m_deferViolations )
            m_errorLimits[ code ] -= 1;

        limit = m_errorLimits[ code ];
    }

    if( !m_deferViolations )
    {
        emitViolation( aItem, aPos, aMarkerLayer, aPathGenerator );
        return;
    }

    auto pending = std::make_unique<PENDING_VIOLATION>();
    pending->item = aItem;
    pending->pos = aPos;
    pending->layer = aMarkerLayer;
    pending->ids = aItem->GetIDs();
    pending->message = aItem->GetErrorMessage( false );

    // Keep only the lowest violations the limit can still take, as a max-heap per code
    std::vector<std::unique_ptr<PENDING_VIOLATION>>& heap = m_pendingViolations[ code ];

    if( static_cast<int>( heap.size() ) >= limit )
    {
        if( !pendingViolationLess( pending, heap.front() ) )
            return;

        std::pop_heap( heap.begin(), heap.end(), pendingViolationLess );
        heap.pop_back();
        m_pendingCount--;
    }

    // Path generators capture provider locals by reference, so run them now against a scratch marker
    if( aPathGenerator )
    {
        PCB_MARKER scratch( nullptr, aPos, aMarkerLayer );
        aPathGenerator( &scratch );
        pending->path = scratch.GetPath();
        pending->pathStart = scratch.GetPathStart();
        pending->pathEnd = scratch.GetPathEnd();
    }

    heap.push_back( std::move( pending ) );
    std::push_heap( heap.begin(), heap.end(), pendingViolationLess );
    m_pendingCount++;
}


bool DRC_ENGINE::pendingViolationLess( const std::unique_ptr<PENDING_VIOLATION>& a,
                                       const std::unique_ptr<PENDING_VIOLATION>& b )
{
    return std::forward_as_tuple( a->pos.x, a->pos.y, a->layer, a->ids, a->message )
           < std::forward_as_tuple( b->pos.x, b->pos.y, b->layer, b->ids, b->message );
}


void DRC_ENGINE::flushPendingViolations()
{
    std::lock_guard<std::mutex> guard( m_violationMutex );

    if( m_pendingCount == 0 )
        return;

    SCOPED_SET_RESET<bool> flushing( m_flushingViolations, true );

    for( int code = 0; code < static_cast<int>( m_pendingViolations.size() ); ++code )
    {
        std::vector<std::unique_ptr<PENDING_VIOLATION>>& heap = m_pendingViolations[ code ];

        std::sort_heap( heap.begin(), heap.end(), pendingViolationLess );

        for( const std::unique_ptr<PENDING_VIOLATION>& pending : heap )
        {
            {
                std::lock_guard<std::mutex> lock( m_errorLimitsMutex );
                int&                        limit = m_errorLimits[ code ];

                if( limit <= 0 )
                    break;

                limit -= 1;
            }

            emitViolation( pending->item, pending->pos, pending->layer,
                           [&]( PCB_MARKER* aMarker )
                           {
                               aMarker->SetPath( pending->path, pending->pathStart, pending->pathEnd );
                           } );
        }

        heap.clear();
    }

    m_pendingCount = 0;
}


void DRC_ENGINE::emitViolation( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aMarkerLayer,
                                const std::function<void( PCB_MARKER* )>& aPathGenerator )
{
    if( m_violationHandler )
        m_violationHandler( aItem, aPos, aMarkerLayer, aPathGenerator );

    if( m_logReporter )
    {
        wxString msg = wxString::Format( wxT( "Test '%s': %s (code %d)" ),
                                         aItem->GetViolatingTest()->GetName(),
                                         aItem->GetErrorMessage( false ),
                                         aItem->GetErrorCode() );

        DRC_RULE* rule = aItem->GetViolatingRule();

        if( rule )
            msg += wxString::Format( wxT( ", violating rule: '%s'" ), rule->m_Name );

        m_logReporter->Report( msg );

        m_logReporter->Report( wxString::Format( wxT( "  |- violating position (%d, %d)" ),
                                              aPos.x,
                                              aPos.y ) );
    }
}


bool DRC_ENGINE::KeepRefreshing( bool aWait )
{
    if( !m_progressReporter )
        return true;

    return m_progressReporter->KeepRefreshing( aWait );
}


void DRC_ENGINE::AdvanceProgress()
{
    if( m_progressReporter )
        m_progressReporter->AdvanceProgress();
}


void DRC_ENGINE::SetMaxProgress( int aSize )
{
    if( m_progressReporter )
        m_progressReporter->SetMaxProgress( aSize );
}


bool DRC_ENGINE::ReportProgress( double aProgress )
{
    if( !m_progressReporter )
        return true;

    m_progressReporter->SetCurrentProgress( aProgress );
    return m_progressReporter->KeepRefreshing( false );
}


bool DRC_ENGINE::ReportPhase( const wxString& aMessage )
{
    if( !m_progressReporter )
        return true;

    m_progressReporter->AdvancePhase( aMessage );
    return m_progressReporter->KeepRefreshing( false );
}


bool DRC_ENGINE::IsCancelled() const
{
    return m_progressReporter && m_progressReporter->IsCancelled();
}


bool DRC_ENGINE::HasRulesForConstraintType( DRC_CONSTRAINT_T constraintID )
{
    auto it = m_constraintMap.find( constraintID );
    return it != m_constraintMap.end() && !it->second->empty();
}


bool DRC_ENGINE::HasGeometryDependentRules( DRC_CONSTRAINT_T aConstraintType ) const
{
    if( m_geometryDependentConstraints.contains( aConstraintType ) )
        return true;

    // EvalRules folds clearance rules into the diff pair gap
    return aConstraintType == DIFF_PAIR_GAP_CONSTRAINT
           && m_geometryDependentConstraints.contains( CLEARANCE_CONSTRAINT );
}


bool DRC_ENGINE::QueryWorstConstraint( DRC_CONSTRAINT_T aConstraintId, DRC_CONSTRAINT& aConstraint,
                                       bool aUnconditionalOnly )
{
    int  worst = 0;
    auto it = m_constraintMap.find( aConstraintId );

    if( it != m_constraintMap.end() )
    {
        for( DRC_ENGINE_CONSTRAINT* c : *it->second )
        {
            if( aUnconditionalOnly && c->condition )
                continue;

            int current = c->constraint.GetValue().Min();

            if( current > worst )
            {
                worst = current;
                aConstraint = c->constraint;
            }
        }
    }

    return worst > 0;
}


bool DRC_ENGINE::HasItemDependentCondition( DRC_CONSTRAINT_T aConstraintId )
{
    auto it = m_constraintMap.find( aConstraintId );

    if( it != m_constraintMap.end() )
    {
        for( DRC_ENGINE_CONSTRAINT* c : *it->second )
        {
            if( c->condition && !c->condition->DependsOnlyOnNets() && c->parentRule && !c->parentRule->IsImplicit() )
                return true;
        }
    }

    return false;
}


bool DRC_ENGINE::HasUserDefinedConstraint( DRC_CONSTRAINT_T aConstraintId )
{
    auto it = m_constraintMap.find( aConstraintId );

    if( it != m_constraintMap.end() )
    {
        for( DRC_ENGINE_CONSTRAINT* c : *it->second )
        {
            if( c->parentRule && !c->parentRule->IsImplicit() )
                return true;
        }
    }

    return false;
}


bool DRC_ENGINE::HasUserDefinedPhysicalConstraint()
{
    return HasUserDefinedConstraint( PHYSICAL_CLEARANCE_CONSTRAINT )
           || HasUserDefinedConstraint( PHYSICAL_HOLE_CLEARANCE_CONSTRAINT );
}


std::set<int> DRC_ENGINE::QueryDistinctConstraints( DRC_CONSTRAINT_T aConstraintId )
{
    std::set<int> distinctMinimums;
    auto          it = m_constraintMap.find( aConstraintId );

    if( it != m_constraintMap.end() )
    {
        for( DRC_ENGINE_CONSTRAINT* c : *it->second )
            distinctMinimums.emplace( c->constraint.GetValue().Min() );
    }

    return distinctMinimums;
}


// fixme: move two functions below to pcbcommon?
int DRC_ENGINE::MatchDpSuffix( const wxString& aNetName, wxString& aComplementNet, wxString& aBaseDpName )
{
    int rv = 0;
    int count = 0;

    for( auto it = aNetName.rbegin(); it != aNetName.rend() && rv == 0; ++it, ++count )
    {
        int ch = *it;

        if( ( ch >= '0' && ch <= '9' ) || ch == '_' )
        {
            continue;
        }
        else if( ch == '+' )
        {
            aComplementNet = wxT( "-" );
            rv = 1;
        }
        else if( ch == '-' )
        {
            aComplementNet = wxT( "+" );
            rv = -1;
        }
        else if( ch == 'N' )
        {
            aComplementNet = wxT( "P" );
            rv = -1;
        }
        else if ( ch == 'P' )
        {
            aComplementNet = wxT( "N" );
            rv = 1;
        }
        else
        {
            break;
        }
    }

    if( rv != 0 && count >= 1 )
    {
        aBaseDpName = aNetName.Left( aNetName.Length() - count );
        aComplementNet = wxString( aBaseDpName ) << aComplementNet << aNetName.Right( count - 1 );
    }

    return rv;
}


bool DRC_ENGINE::IsNetADiffPair( BOARD* aBoard, const NETINFO_ITEM* aNet, int& aNetP, int& aNetN )
{
    const wxString& refName = aNet->GetNetname();
    wxString        dummy, coupledNetName;

    if( int polarity = MatchDpSuffix( refName, coupledNetName, dummy ) )
    {
        NETINFO_ITEM* net = aBoard->FindNet( coupledNetName );

        if( !net )
            return false;

        if( polarity > 0 )
        {
            aNetP = aNet->GetNetCode();
            aNetN = net->GetNetCode();
        }
        else
        {
            aNetP = net->GetNetCode();
            aNetN = aNet->GetNetCode();
        }

        return true;
    }

    return false;
}


/**
 * Check if the given collision between a track and another item occurs during the track's entry
 * into a net-tie pad.
 */
bool DRC_ENGINE::IsNetTieExclusion( int aTrackNetCode, PCB_LAYER_ID aTrackLayer,
                                    const VECTOR2I& aCollisionPos, BOARD_ITEM* aCollidingItem )
{
    FOOTPRINT* parentFootprint = aCollidingItem->GetParentFootprint();

    if( parentFootprint && parentFootprint->IsNetTie() )
    {
        int                     epsilon = GetDesignSettings()->GetDRCEpsilon();
        std::map<wxString, int> padToNetTieGroupMap = parentFootprint->MapPadNumbersToNetTieGroups();

        for( PAD* pad : parentFootprint->Pads() )
        {
            if( padToNetTieGroupMap[ pad->GetNumber() ] >= 0 && aTrackNetCode == pad->GetNetCode() )
            {
                if( pad->GetEffectiveShape( aTrackLayer )->Collide( aCollisionPos, epsilon ) )
                    return true;
            }
        }
    }

    return false;
}


namespace
{
enum class SHOWMATCH_DOMAIN
{
    ALL_ITEMS,
    COPPER_ITEMS,
    EDGE_ITEMS,
    FOOTPRINTS,
    HOLE_ITEMS,
    LINE_WIDTH_ITEMS,
    MASK_EXPANSION_ITEMS,
    MASK_ITEMS,
    PADS,
    PADS_AND_VIAS,
    PASTE_ITEMS,
    ROUTING_ITEMS,
    SILK_ITEMS,
    SILK_TARGET_ITEMS,
    TEXT_ITEMS,
    VIAS
};


struct SHOWMATCH_DOMAIN_SPEC
{
    SHOWMATCH_DOMAIN primary;
    SHOWMATCH_DOMAIN secondary = SHOWMATCH_DOMAIN::ALL_ITEMS;
    bool             hasSecondary = false;
    bool             secondaryUnary = false;
};


bool isShowMatchSkippable( const BOARD_ITEM* aItem )
{
    switch( aItem->Type() )
    {
    case PCB_NETINFO_T:
    case PCB_GENERATOR_T:
    case PCB_GROUP_T:
        return true;

    default:
        return false;
    }
}


bool matchesShowMatchDomain( const BOARD_ITEM* aItem, SHOWMATCH_DOMAIN aDomain )
{
    if( !aItem || isShowMatchSkippable( aItem ) )
        return false;

    switch( aDomain )
    {
    case SHOWMATCH_DOMAIN::ALL_ITEMS:
        return true;

    case SHOWMATCH_DOMAIN::COPPER_ITEMS:
        return aItem->IsOnCopperLayer();

    case SHOWMATCH_DOMAIN::EDGE_ITEMS:
        if( aItem->IsOnLayer( Edge_Cuts ) || aItem->IsOnLayer( Margin ) )
            return true;

        if( aItem->Type() == PCB_PAD_T )
        {
            const PAD* pad = static_cast<const PAD*>( aItem );
            return pad->GetAttribute() == PAD_ATTRIB::NPTH && pad->HasHole();
        }

        return false;

    case SHOWMATCH_DOMAIN::FOOTPRINTS:
        return aItem->Type() == PCB_FOOTPRINT_T;

    case SHOWMATCH_DOMAIN::HOLE_ITEMS:
        return aItem->HasHole();

    case SHOWMATCH_DOMAIN::LINE_WIDTH_ITEMS:
        if( aItem->Type() == PCB_SHAPE_T )
            return !static_cast<const PCB_SHAPE*>( aItem )->IsSolidFill();

        return matchesShowMatchDomain( aItem, SHOWMATCH_DOMAIN::TEXT_ITEMS );

    case SHOWMATCH_DOMAIN::MASK_EXPANSION_ITEMS:
        switch( aItem->Type() )
        {
        case PCB_PAD_T:
        case PCB_TRACE_T:
        case PCB_ARC_T:
        case PCB_VIA_T:
        case PCB_SHAPE_T:
        case PCB_ZONE_T:
            return true;

        default:
            return false;
        }

    case SHOWMATCH_DOMAIN::MASK_ITEMS:
        return aItem->IsOnLayer( F_Mask ) || aItem->IsOnLayer( B_Mask );

    case SHOWMATCH_DOMAIN::PADS:
        return aItem->Type() == PCB_PAD_T;

    case SHOWMATCH_DOMAIN::PADS_AND_VIAS:
        return aItem->Type() == PCB_PAD_T || aItem->Type() == PCB_VIA_T;

    case SHOWMATCH_DOMAIN::PASTE_ITEMS:
        return aItem->IsOnLayer( F_Paste ) || aItem->IsOnLayer( B_Paste );

    case SHOWMATCH_DOMAIN::ROUTING_ITEMS:
        switch( aItem->Type() )
        {
        case PCB_TRACE_T:
        case PCB_ARC_T:
        case PCB_VIA_T:
        case PCB_PAD_T:
            return true;

        default:
            return false;
        }

    case SHOWMATCH_DOMAIN::SILK_ITEMS:
        return aItem->IsOnLayer( F_SilkS ) || aItem->IsOnLayer( B_SilkS );

    case SHOWMATCH_DOMAIN::SILK_TARGET_ITEMS:
        return aItem->IsOnLayer( F_SilkS ) || aItem->IsOnLayer( B_SilkS ) || aItem->IsOnLayer( F_Mask )
               || aItem->IsOnLayer( B_Mask ) || aItem->IsOnLayer( F_Adhes ) || aItem->IsOnLayer( B_Adhes )
               || aItem->IsOnLayer( F_Paste ) || aItem->IsOnLayer( B_Paste ) || aItem->IsOnLayer( F_CrtYd )
               || aItem->IsOnLayer( B_CrtYd ) || aItem->IsOnLayer( F_Fab ) || aItem->IsOnLayer( B_Fab )
               || aItem->IsOnCopperLayer() || aItem->IsOnLayer( Edge_Cuts ) || aItem->IsOnLayer( Margin );

    case SHOWMATCH_DOMAIN::TEXT_ITEMS:
        return aItem->Type() == PCB_FIELD_T || aItem->Type() == PCB_TEXT_T || aItem->Type() == PCB_TEXTBOX_T
               || aItem->Type() == PCB_TABLECELL_T || BaseType( aItem->Type() ) == PCB_DIMENSION_T;

    case SHOWMATCH_DOMAIN::VIAS:
        return aItem->Type() == PCB_VIA_T;
    }

    return false;
}


SHOWMATCH_DOMAIN_SPEC getShowMatchDomainSpec( DRC_CONSTRAINT_T aConstraint )
{
    switch( aConstraint )
    {
    case CLEARANCE_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::COPPER_ITEMS };

    case EDGE_CLEARANCE_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::COPPER_ITEMS, SHOWMATCH_DOMAIN::EDGE_ITEMS, true, true };

    case HOLE_CLEARANCE_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::HOLE_ITEMS, SHOWMATCH_DOMAIN::ALL_ITEMS, true, false };

    case HOLE_TO_HOLE_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::HOLE_ITEMS };

    case COURTYARD_CLEARANCE_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::FOOTPRINTS };

    case PHYSICAL_CLEARANCE_CONSTRAINT:
    case PHYSICAL_HOLE_CLEARANCE_CONSTRAINT:
    case CREEPAGE_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::ALL_ITEMS };

    case SILK_CLEARANCE_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::SILK_ITEMS, SHOWMATCH_DOMAIN::SILK_TARGET_ITEMS, true, false };

    case SOLDER_MASK_SLIVER_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::MASK_ITEMS };

    case TRACK_WIDTH_CONSTRAINT:
    case TRACK_ANGLE_CONSTRAINT:
    case TRACK_SEGMENT_LENGTH_CONSTRAINT:
    case CONNECTION_WIDTH_CONSTRAINT:
    case DIFF_PAIR_GAP_CONSTRAINT:
    case MAX_UNCOUPLED_CONSTRAINT:
    case LENGTH_CONSTRAINT:
    case SKEW_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::ROUTING_ITEMS };

    case VIA_DIAMETER_CONSTRAINT:
    case VIA_COUNT_CONSTRAINT:
    case MICROVIA_STACK_DEPTH_CONSTRAINT:
    case HOLE_ASPECT_RATIO_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::HOLE_ITEMS };

    case HOLE_SIZE_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::HOLE_ITEMS };

    case ANNULAR_WIDTH_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::PADS_AND_VIAS };

    case MIN_RESOLVED_SPOKES_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::PADS };

    case TEXT_HEIGHT_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::TEXT_ITEMS };

    case LINE_WIDTH_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::LINE_WIDTH_ITEMS };

    case SOLDER_MASK_EXPANSION_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::MASK_EXPANSION_ITEMS };

    case SOLDER_PASTE_ABS_MARGIN_CONSTRAINT:
    case SOLDER_PASTE_REL_MARGIN_CONSTRAINT:
        return { SHOWMATCH_DOMAIN::PASTE_ITEMS };

    case ASSERTION_CONSTRAINT:
    case DISALLOW_CONSTRAINT:
    default:
        return { SHOWMATCH_DOMAIN::ALL_ITEMS };
    }
}


std::vector<BOARD_ITEM*> collectShowMatchCandidates( BOARD* aBoard, SHOWMATCH_DOMAIN aDomain )
{
    std::vector<BOARD_ITEM*> items;

    if( !aBoard )
        return items;

    aBoard->RunOnChildren(
            [&]( BOARD_ITEM* aItem )
            {
                if( matchesShowMatchDomain( aItem, aDomain ) )
                    items.push_back( aItem );
            },
            RECURSE_MODE::RECURSE );

    return items;
}


std::vector<PCB_LAYER_ID> getShowMatchLayers( const BOARD_ITEM* aItem )
{
    std::vector<PCB_LAYER_ID> layers;

    switch( aItem->Type() )
    {
    case PCB_PAD_T:
    case PCB_VIA_T:
    {
        LSET copper = aItem->GetLayerSet() & LSET::AllCuMask( aItem->BoardCopperLayerCount() );

        // Pads without copper keep their padstack layers
        if( copper.any() )
            layers = copper.Seq();
        else if( aItem->Type() == PCB_PAD_T )
            layers = static_cast<const PAD*>( aItem )->Padstack().UniqueLayers();

        break;
    }

    default:
        for( PCB_LAYER_ID layer : aItem->GetLayerSet() )
            layers.push_back( layer );

        break;
    }

    if( layers.empty() )
        layers.push_back( UNDEFINED_LAYER );

    return layers;
}


bool ruleMatchesUnary( const DRC_RULE& aRule, const BOARD_ITEM* aItem, DRC_CONSTRAINT_T aConstraint,
                       REPORTER* aReporter )
{
    // ProcessAssertions() tests a single layer, so match on that one
    if( aConstraint == ASSERTION_CONSTRAINT )
    {
        std::optional<PCB_LAYER_ID> layer = getAssertionLayer( aItem->GetBoard(), aItem, aRule.m_LayerCondition );

        return layer
               && ( !aRule.m_Condition
                    || aRule.m_Condition->EvaluateFor( aItem, nullptr, static_cast<int>( aConstraint ), *layer,
                                                       aReporter ) );
    }

    bool testedLayer = false;

    for( PCB_LAYER_ID layer : getShowMatchLayers( aItem ) )
    {
        if( layer != UNDEFINED_LAYER && !aRule.m_LayerCondition.test( layer ) )
            continue;

        testedLayer = true;

        if( !aRule.m_Condition
            || aRule.m_Condition->EvaluateFor( aItem, nullptr, static_cast<int>( aConstraint ), layer, aReporter ) )
        {
            return true;
        }
    }

    if( !testedLayer && aItem->GetLayerSet().none() )
    {
        return !aRule.m_Condition
               || aRule.m_Condition->EvaluateFor( aItem, nullptr, static_cast<int>( aConstraint ), UNDEFINED_LAYER,
                                                  aReporter );
    }

    return false;
}


std::vector<PCB_LAYER_ID> getShowMatchPairLayers( const DRC_RULE& aRule, const BOARD_ITEM* aItemA,
                                                  const BOARD_ITEM* aItemB, DRC_CONSTRAINT_T aConstraint )
{
    std::vector<PCB_LAYER_ID> layers;
    std::set<int>             seenLayers;

    auto addLayer =
            [&]( PCB_LAYER_ID aLayer )
            {
                if( aLayer != UNDEFINED_LAYER && !aRule.m_LayerCondition.test( aLayer ) )
                    return;

                if( seenLayers.insert( static_cast<int>( aLayer ) ).second )
                    layers.push_back( aLayer );
            };

    switch( aConstraint )
    {
    case EDGE_CLEARANCE_CONSTRAINT:
        for( PCB_LAYER_ID layer : getShowMatchLayers( aItemA ) )
            addLayer( layer );

        break;

    case COURTYARD_CLEARANCE_CONSTRAINT:
        addLayer( UNDEFINED_LAYER );
        break;

    default:
        for( PCB_LAYER_ID layer : getShowMatchLayers( aItemA ) )
            addLayer( layer );

        for( PCB_LAYER_ID layer : getShowMatchLayers( aItemB ) )
            addLayer( layer );

        break;
    }

    if( layers.empty() )
        layers.push_back( UNDEFINED_LAYER );

    return layers;
}


bool ruleMatchesPair( const DRC_RULE& aRule, const BOARD_ITEM* aItemA, const BOARD_ITEM* aItemB,
                      DRC_CONSTRAINT_T aConstraint, REPORTER* aReporter )
{
    for( PCB_LAYER_ID layer : getShowMatchPairLayers( aRule, aItemA, aItemB, aConstraint ) )
    {
        if( !aRule.m_Condition
            || aRule.m_Condition->EvaluateFor( aItemA, aItemB, static_cast<int>( aConstraint ), layer, aReporter ) )
        {
            return true;
        }
    }

    return false;
}
} // namespace


DRC_PROVIDER* DRC_ENGINE::GetProvider( const wxString& name ) const
{
    for( DRC_PROVIDER* provider : m_providers )
    {
        if( name == provider->GetName() )
            return provider;
    }

    return nullptr;
}


std::vector<BOARD_ITEM*> DRC_ENGINE::GetItemsMatchingCondition( const wxString& aExpression,
                                                                DRC_CONSTRAINT_T aConstraint )
{
    wxLogTrace( wxS( "KI_TRACE_DRC_RULE_EDITOR" ), wxS( "[ShowMatches] engine enter: expr='%s', constraint=%d" ),
                aExpression, (int) aConstraint );

    std::vector<BOARD_ITEM*> matches;

    if( !m_board )
        return matches;

    DRC_RULE_CONDITION condition( aExpression );

    if( !condition.Compile( m_logReporter ) )
    {
        wxLogTrace( wxS( "KI_TRACE_DRC_RULE_EDITOR" ), wxS( "[ShowMatches] engine: compile failed" ) );
        return matches;
    }

    // Rebuild the from-to cache so that fromTo() expressions can be evaluated.
    // This cache requires explicit rebuilding before use since it depends on the full
    // connectivity graph being available.
    if( std::shared_ptr<CONNECTIVITY_DATA> connectivity = m_board->GetConnectivity() )
    {
        if( std::shared_ptr<FROM_TO_CACHE> ftCache = connectivity->GetFromToCache() )
            ftCache->Rebuild( m_board );
    }

    size_t totalItems = 0;
    size_t skippedItems = 0;
    size_t noLayerItems = 0;
    size_t checkedItems = 0;

    const auto applyConditionToItemFunc =
            [&]( BOARD_ITEM* aItem )
            {
                totalItems++;

                // Skip items that don't have visible geometry or can't be meaningfully matched
                switch( aItem->Type() )
                {
                case PCB_NETINFO_T:
                case PCB_GENERATOR_T:
                case PCB_GROUP_T:
                case PCB_CONSTRAINT_T:
                    skippedItems++;
                    return;

                default:
                    break;
                }

                LSET itemLayers = aItem->GetLayerSet();

                if( itemLayers.none() )
                {
                    noLayerItems++;
                    return;
                }

                checkedItems++;
                bool matched = false;

                for( PCB_LAYER_ID layer : itemLayers )
                {
                    if( condition.EvaluateFor( aItem, nullptr, static_cast<int>( aConstraint ), layer ) )
                    {
                        matches.push_back( aItem );
                        wxLogTrace( wxS( "KI_TRACE_DRC_RULE_EDITOR" ),
                                    wxS( "[ShowMatches] engine: match type=%d kiid=%s layer=%d" ),
                                    (int) aItem->Type(), aItem->m_Uuid.AsString(), (int) layer );
                        matched = true;
                        break; // No need to check other layers
                    }
                }

                // Log a few non-matching items to help debug condition issues
                if( !matched && matches.size() == 0 && checkedItems <= 5 )
                {
                    wxLogTrace( wxS( "KI_TRACE_DRC_RULE_EDITOR" ),
                                wxS( "[ShowMatches] engine: no-match sample type=%d kiid=%s layers=%s" ),
                                (int) aItem->Type(), aItem->m_Uuid.AsString(), itemLayers.FmtHex() );
                }
            };

    m_board->RunOnChildren( applyConditionToItemFunc, RECURSE_MODE::RECURSE );

    wxLogTrace( wxS( "KI_TRACE_DRC_RULE_EDITOR" ),
                wxS( "[ShowMatches] engine stats: total=%zu skipped=%zu noLayer=%zu checked=%zu" ),
                totalItems, skippedItems, noLayerItems, checkedItems );

    wxLogTrace( wxS( "KI_TRACE_DRC_RULE_EDITOR" ), wxS( "[ShowMatches] engine exit: total=%zu" ), matches.size() );
    return matches;
}


std::vector<BOARD_ITEM*> DRC_ENGINE::GetItemsMatchingRule( const std::shared_ptr<DRC_RULE>& aRule, REPORTER* aReporter )
{
    std::vector<BOARD_ITEM*> matches;

    if( !m_board || !aRule )
        return matches;

    const bool requiresPairwise = aRule->m_Condition && aRule->m_Condition->RequiresPairItems();
    std::set<BOARD_ITEM*> matchedItems;

    if( std::shared_ptr<CONNECTIVITY_DATA> connectivity = m_board->GetConnectivity() )
    {
        if( std::shared_ptr<FROM_TO_CACHE> ftCache = connectivity->GetFromToCache() )
            ftCache->Rebuild( m_board );
    }

    for( const DRC_CONSTRAINT& constraint : aRule->m_Constraints )
    {
        if( constraint.m_Type == NULL_CONSTRAINT )
            continue;

        SHOWMATCH_DOMAIN_SPEC    domainSpec = getShowMatchDomainSpec( constraint.m_Type );
        std::vector<BOARD_ITEM*> primaryItems = collectShowMatchCandidates( m_board, domainSpec.primary );
        std::vector<BOARD_ITEM*> secondaryItems;

        if( domainSpec.hasSecondary )
            secondaryItems = collectShowMatchCandidates( m_board, domainSpec.secondary );

        if( requiresPairwise )
        {
            if( secondaryItems.empty() )
            {
                for( size_t ii = 0; ii < primaryItems.size(); ++ii )
                {
                    BOARD_ITEM* itemA = primaryItems[ii];

                    for( size_t jj = ii + 1; jj < primaryItems.size(); ++jj )
                    {
                        BOARD_ITEM* itemB = primaryItems[jj];

                        if( ruleMatchesPair( *aRule, itemA, itemB, constraint.m_Type, aReporter ) )
                        {
                            matchedItems.insert( itemA );
                            matchedItems.insert( itemB );
                        }
                    }
                }
            }
            else
            {
                for( BOARD_ITEM* itemA : primaryItems )
                {
                    for( BOARD_ITEM* itemB : secondaryItems )
                    {
                        if( itemA == itemB )
                            continue;

                        if( ruleMatchesPair( *aRule, itemA, itemB, constraint.m_Type, aReporter ) )
                        {
                            matchedItems.insert( itemA );
                            matchedItems.insert( itemB );
                        }
                    }
                }
            }
        }
        else
        {
            for( BOARD_ITEM* item : primaryItems )
            {
                if( ruleMatchesUnary( *aRule, item, constraint.m_Type, aReporter ) )
                    matchedItems.insert( item );
            }

            if( domainSpec.hasSecondary && domainSpec.secondaryUnary )
            {
                for( BOARD_ITEM* item : secondaryItems )
                {
                    if( ruleMatchesUnary( *aRule, item, constraint.m_Type, aReporter ) )
                        matchedItems.insert( item );
                }
            }
        }
    }

    matches.assign( matchedItems.begin(), matchedItems.end() );

    return matches;
}


int DRC_ENGINE::GetCachedOwnClearance( const BOARD_ITEM* aItem, PCB_LAYER_ID aLayer, wxString* aSource )
{
    DRC_OWN_CLEARANCE_CACHE_KEY key{ aItem->m_Uuid, aLayer };

    // Fast path: check cache with shared (read) lock
    {
        std::shared_lock<std::shared_mutex> readLock( m_clearanceCacheMutex );

        auto it = m_ownClearanceCache.find( key );

        if( it != m_ownClearanceCache.end() )
        {
            // Cache hit. We don't cache the source string since it's rarely requested
            // and caching it would add complexity.
            return it->second;
        }
    }

    // Cache miss - evaluate the constraint (outside lock to avoid blocking other threads)
    DRC_CONSTRAINT_T constraintType = CLEARANCE_CONSTRAINT;

    if( aItem->Type() == PCB_PAD_T )
    {
        const PAD* pad = static_cast<const PAD*>( aItem );

        if( pad->GetAttribute() == PAD_ATTRIB::NPTH )
            constraintType = HOLE_CLEARANCE_CONSTRAINT;
    }

    DRC_CONSTRAINT constraint = EvalRules( constraintType, aItem, nullptr, aLayer );

    int clearance = 0;

    if( constraint.Value().HasMin() )
    {
        clearance = constraint.Value().Min();

        if( aSource )
            *aSource = constraint.GetName();
    }

    // Store in cache with exclusive (write) lock using double-checked locking
    {
        std::unique_lock<std::shared_mutex> writeLock( m_clearanceCacheMutex );

        auto it = m_ownClearanceCache.find( key );

        if( it == m_ownClearanceCache.end() )
            m_ownClearanceCache[key] = clearance;
    }

    return clearance;
}


void DRC_ENGINE::InvalidateClearanceCache( const KIID& aUuid )
{
    std::unique_lock<std::shared_mutex> writeLock( m_clearanceCacheMutex );

    if( m_board )
    {
        LSET copperLayers = m_board->GetEnabledLayers() & LSET::AllCuMask();

        for( PCB_LAYER_ID layer : copperLayers.Seq() )
            m_ownClearanceCache.erase( DRC_OWN_CLEARANCE_CACHE_KEY{ aUuid, layer } );
    }
    else
    {
        std::erase_if( m_ownClearanceCache,
                       [&aUuid]( const auto& entry )
                       {
                           return entry.first.m_uuid == aUuid;
                       } );
    }
}


void DRC_ENGINE::ClearClearanceCache()
{
    std::unique_lock<std::shared_mutex> writeLock( m_clearanceCacheMutex );
    m_ownClearanceCache.clear();
}


void DRC_ENGINE::InitializeClearanceCache()
{
    if( !m_board )
        return;

    // Pre-populate the cache for all connected items to avoid delays during first render.
    // We only need to cache copper layers since clearance outlines are only drawn on copper.

    LSET copperLayers = m_board->GetEnabledLayers() & LSET::AllCuMask();

    using CLEARANCE_MAP = std::unordered_map<DRC_OWN_CLEARANCE_CACHE_KEY, int>;

    // Build flat list of (item, layer) pairs to process.
    // Estimate size based on tracks + pads * average layers (2 for typical TH pads).
    std::vector<std::pair<const BOARD_ITEM*, PCB_LAYER_ID>> itemsToProcess;
    size_t estimatedPads = 0;

    for( FOOTPRINT* footprint : m_board->Footprints() )
        estimatedPads += footprint->Pads().size();

    itemsToProcess.reserve( m_board->Tracks().size() + estimatedPads * 2 );

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() == PCB_VIA_T )
        {
            for( PCB_LAYER_ID layer : LSET( track->GetLayerSet() & copperLayers ).Seq() )
                itemsToProcess.emplace_back( track, layer );
        }
        else
        {
            itemsToProcess.emplace_back( track, track->GetLayer() );
        }
    }

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            for( PCB_LAYER_ID layer : LSET( pad->GetLayerSet() & copperLayers ).Seq() )
                itemsToProcess.emplace_back( pad, layer );
        }
    }

    if( itemsToProcess.empty() )
        return;

    {
        std::unique_lock<std::shared_mutex> writeLock( m_clearanceCacheMutex );
        m_ownClearanceCache.reserve( itemsToProcess.size() );
    }

    thread_pool& tp = GetKiCadThreadPool();

    auto processItems =
            [this]( size_t aStart, size_t aEnd, const std::vector<std::pair<const BOARD_ITEM*, PCB_LAYER_ID>>& aItems )
                                -> CLEARANCE_MAP
            {
                CLEARANCE_MAP localCache;

                for( size_t i = aStart; i < aEnd; ++i )
                {
                    const BOARD_ITEM* item = aItems[i].first;
                    PCB_LAYER_ID layer = aItems[i].second;

                    DRC_CONSTRAINT_T constraintType = CLEARANCE_CONSTRAINT;

                    if( item->Type() == PCB_PAD_T )
                    {
                        const PAD* pad = static_cast<const PAD*>( item );

                        if( pad->GetAttribute() == PAD_ATTRIB::NPTH )
                            constraintType = HOLE_CLEARANCE_CONSTRAINT;
                    }

                    DRC_CONSTRAINT constraint = EvalRules( constraintType, item, nullptr, layer );

                    int clearance = 0;

                    if( constraint.Value().HasMin() )
                        clearance = constraint.Value().Min();

                    localCache[{ item->m_Uuid, layer }] = clearance;
                }

                return localCache;
            };

    auto results = tp.submit_blocks( 0, itemsToProcess.size(),
            [&]( size_t aStart, size_t aEnd ) -> CLEARANCE_MAP
            {
                return processItems( aStart, aEnd, itemsToProcess );
            } );

    // Collect all results first WITHOUT holding the lock to avoid deadlock.
    // Worker threads call EvalRules() which needs a read lock on m_clearanceCacheMutex.
    // If we held a write lock while calling .get(), workers would block on the read lock
    // while we block waiting for them to complete.
    std::vector<CLEARANCE_MAP> collectedResults;
    collectedResults.reserve( results.size() );

    for( size_t i = 0; i < results.size(); ++i )
    {
        if( results[i].valid() )
            collectedResults.push_back( results[i].get() );
    }

    // Now merge with write lock held, but no blocking on futures
    {
        std::unique_lock<std::shared_mutex> writeLock( m_clearanceCacheMutex );

        for( const auto& localCache : collectedResults )
            m_ownClearanceCache.insert( localCache.begin(), localCache.end() );
    }
}
