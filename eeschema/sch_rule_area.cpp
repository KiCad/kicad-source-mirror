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

#include <algorithm>
#include <iterator>
#include <map>
#include <vector>

#include <eda_draw_frame.h>
#include <erc/erc_item.h>
#include <erc/erc_settings.h>
#include <geometry/shape_segment.h>
#include <geometry/shape_simple.h>
#include <sch_line.h>
#include <sch_marker.h>
#include <sch_rtree.h>
#include <project.h>
#include <schematic.h>
#include <sch_rule_area.h>
#include <sch_screen.h>
#include <sch_sheet_path.h>
#include <geometry/shape_rect.h>
#include <api/api_utils.h>
#include <api/schematic/schematic_types.pb.h>
#include <base_units.h>
#include <properties/property.h>
#include <properties/property_mgr.h>


SCH_RULE_AREA::~SCH_RULE_AREA()
{
    // Break bidirectional references so that items destroyed after this rule area
    // don't try to call RemoveItem() on freed memory.
    removeReciprocalLinks();
}


wxString SCH_RULE_AREA::GetClass() const
{
    return wxT( "SCH_RULE_AREA" );
}


wxString SCH_RULE_AREA::GetFriendlyName() const
{
    return _( "Rule Area" );
}


EDA_ITEM* SCH_RULE_AREA::Clone() const
{
    auto clone = new SCH_RULE_AREA( *this );

    // A clone has no reciprocal links to the source schematic's items.
    clone->resetCaches();
    return clone;
}


void SCH_RULE_AREA::Serialize( google::protobuf::Any& aContainer ) const
{
    kiapi::schematic::types::SchematicRuleArea ruleArea;

    ruleArea.mutable_id()->set_value( m_Uuid.AsStdString() );
    ruleArea.set_locked( IsLocked() ? kiapi::common::types::LockedState::LS_LOCKED
                                    : kiapi::common::types::LockedState::LS_UNLOCKED );
    ruleArea.set_exclude_from_sim( m_excludedFromSim );
    ruleArea.set_exclude_from_bom( m_excludedFromBOM );
    ruleArea.set_exclude_from_board( m_excludedFromBoard );
    ruleArea.set_dnp( m_DNP );

    EDA_SHAPE::Serialize( *ruleArea.mutable_shape(), schIUScale );

    kiapi::common::PackCustomProperties( ruleArea.mutable_custom_properties(), *this );

    if( !aContainer.PackFrom( ruleArea ) )
        wxFAIL_MSG( wxT( "Failed to pack SCH_RULE_AREA" ) );
}


bool SCH_RULE_AREA::Deserialize( const google::protobuf::Any& aContainer )
{
    kiapi::schematic::types::SchematicRuleArea ruleArea;

    if( !aContainer.UnpackTo( &ruleArea ) )
        return false;

    const_cast<KIID&>( m_Uuid ) = KIID( ruleArea.id().value() );
    SetLocked( ruleArea.locked() == kiapi::common::types::LockedState::LS_LOCKED );
    SetExcludedFromSim( ruleArea.exclude_from_sim() );
    SetExcludedFromBOM( ruleArea.exclude_from_bom() );
    SetExcludedFromBoard( ruleArea.exclude_from_board() );
    SetDNP( ruleArea.dnp() );
    kiapi::common::UnpackCustomProperties( ruleArea.custom_properties(), *this );

    if( !EDA_SHAPE::Deserialize( ruleArea.shape(), schIUScale ) )
        return false;

    if( GetShape() != SHAPE_T::POLY )
        return false;

    return true;
}


std::vector<int> SCH_RULE_AREA::ViewGetLayers() const
{
    return { LAYER_RULE_AREAS, LAYER_NOTES_BACKGROUND, LAYER_SELECTION_SHADOWS };
}


std::vector<SHAPE*> SCH_RULE_AREA::MakeEffectiveShapes( bool aEdgeOnly ) const
{
    std::vector<SHAPE*> effectiveShapes;
    int                 width = GetEffectiveWidth();

    switch( m_shape )
    {
    case SHAPE_T::POLY:
        if( GetPolyShape().OutlineCount() == 0 ) // malformed/empty polygon
            break;

        for( int ii = 0; ii < GetPolyShape().OutlineCount(); ++ii )
        {
            const SHAPE_LINE_CHAIN& l = GetPolyShape().COutline( ii );

            if( IsSolidFill() && !aEdgeOnly )
                effectiveShapes.emplace_back( new SHAPE_SIMPLE( l ) );

            if( width > 0 || !IsSolidFill() || aEdgeOnly )
            {
                int segCount = l.SegmentCount();

                for( int jj = 0; jj < segCount; jj++ )
                    effectiveShapes.emplace_back( new SHAPE_SEGMENT( l.CSegment( jj ), width ) );
            }
        }

        break;

    default:
        return SCH_SHAPE::MakeEffectiveShapes( aEdgeOnly );
    }

    return effectiveShapes;
}


void SCH_RULE_AREA::Plot( PLOTTER* aPlotter, bool aBackground, const SCH_PLOT_OPTS& aPlotOpts,
                          int aUnit, int aBodyStyle, const VECTOR2I& aOffset, bool aDimmed )
{
    if( IsPrivate() )
        return;

    SCH_RENDER_SETTINGS* renderSettings = getRenderSettings( aPlotter );
    int                  pen_size = GetEffectivePenWidth( renderSettings );

    if( GetShape() != SHAPE_T::POLY )
        SCH_SHAPE::Plot( aPlotter, aBackground, aPlotOpts, aUnit, aBodyStyle, aOffset, aDimmed );

    static std::vector<VECTOR2I> ptList;

    ptList.clear();

    if( GetPolyShape().IsEmpty() )
        return;

    const std::vector<VECTOR2I>& polyPoints = GetPolyShape().Outline( 0 ).CPoints();

    for( const VECTOR2I& pt : polyPoints )
        ptList.push_back( pt );

    ptList.push_back( polyPoints[0] );

    COLOR4D    color = GetStroke().GetColor();
    COLOR4D    bg = renderSettings->GetBackgroundColor();
    LINE_STYLE lineStyle = GetStroke().GetLineStyle();
    FILL_T     fill = m_fill;

    if( aBackground )
    {
        if( !aPlotter->GetColorMode() )
            return;

        switch( m_fill )
        {
        case FILL_T::FILLED_SHAPE:
            return;

        case FILL_T::FILLED_WITH_COLOR:
            color = GetFillColor();
            break;

        case FILL_T::FILLED_WITH_BG_BODYCOLOR:
            color = renderSettings->GetLayerColor( LAYER_DEVICE_BACKGROUND );
            break;

        default:
            return;
        }

        pen_size = 0;
        lineStyle = LINE_STYLE::SOLID;
    }
    else /* if( aForeground ) */
    {
        if( !aPlotter->GetColorMode() || color == COLOR4D::UNSPECIFIED )
            color = renderSettings->GetLayerColor( m_layer );

        if( lineStyle == LINE_STYLE::DEFAULT )
            lineStyle = LINE_STYLE::SOLID;

        if( m_fill == FILL_T::FILLED_SHAPE )
            fill = m_fill;
        else
            fill = FILL_T::NO_FILL;

        pen_size = GetEffectivePenWidth( renderSettings );
    }

    if( bg == COLOR4D::UNSPECIFIED || !aPlotter->GetColorMode() )
        bg = COLOR4D::WHITE;

    if( color.m_text && Schematic() )
        color = COLOR4D( ResolveText( *color.m_text, &Schematic()->CurrentSheet() ) );

    if( aDimmed )
    {
        color.Desaturate();
        color = color.Mix( bg, 0.5f );
    }

    aPlotter->SetColor( color );
    aPlotter->SetCurrentLineWidth( pen_size );
    aPlotter->SetDash( pen_size, lineStyle );

    aPlotter->PlotPoly( ptList, fill, pen_size, nullptr );

    aPlotter->SetDash( pen_size, LINE_STYLE::SOLID );
}


wxString SCH_RULE_AREA::GetItemDescription( UNITS_PROVIDER* aUnitsProvider, bool aFull ) const
{
    return _( "Schematic rule area" );
}


bool SCH_RULE_AREA::HasConnectivityChanges( const SCH_ITEM* aItem, const SCH_SHEET_PATH* aInstance ) const
{
    if( aItem == this )
        return false;

    const SCH_RULE_AREA* ruleArea = dynamic_cast<const SCH_RULE_AREA*>( aItem );

    wxCHECK( ruleArea, false );

    const SHAPE_POLY_SET& poly = GetPolyShape();
    const SHAPE_POLY_SET& otherPoly = ruleArea->GetPolyShape();

    if( poly.OutlineCount() != otherPoly.OutlineCount() )
        return true;

    for( int ii = 0; ii < poly.OutlineCount(); ++ii )
    {
        if( poly.COutline( ii ) != otherPoly.COutline( ii ) )
            return true;
    }

    return false;
}


void SCH_RULE_AREA_VARIANT::InitializeAttributes( const SCH_RULE_AREA& aRuleArea )
{
    m_DNP = aRuleArea.GetDNP();
    m_ExcludedFromBOM = aRuleArea.GetExcludedFromBOM();
    m_ExcludedFromSim = aRuleArea.GetExcludedFromSim();
}


bool SCH_RULE_AREA_VARIANT::HasDifferentials( const SCH_RULE_AREA& aRuleArea ) const
{
    return m_DNP != aRuleArea.GetDNP() || m_ExcludedFromBOM != aRuleArea.GetExcludedFromBOM()
           || m_ExcludedFromSim != aRuleArea.GetExcludedFromSim();
}


void SCH_RULE_AREA::swapData( SCH_ITEM* aItem )
{
    wxCHECK_RET( aItem->Type() == SCH_RULE_AREA_T,
                 wxString::Format( wxT( "SCH_RULE_AREA object cannot swap data with %s object." ),
                                   aItem->GetClass() ) );

    SCH_SHAPE::swapData( aItem );

    SCH_RULE_AREA* ruleArea = static_cast<SCH_RULE_AREA*>( aItem );

    std::swap( m_excludedFromSim, ruleArea->m_excludedFromSim );
    std::swap( m_excludedFromBOM, ruleArea->m_excludedFromBOM );
    std::swap( m_excludedFromBoard, ruleArea->m_excludedFromBoard );
    std::swap( m_DNP, ruleArea->m_DNP );
    std::swap( m_instances, ruleArea->m_instances );
}


SCH_RULE_AREA_INSTANCE* SCH_RULE_AREA::getInstance( const KIID_PATH& aPath )
{
    for( SCH_RULE_AREA_INSTANCE& instance : m_instances )
    {
        if( instance.m_Path == aPath )
            return &instance;
    }

    return nullptr;
}


const SCH_RULE_AREA_INSTANCE* SCH_RULE_AREA::getInstance( const KIID_PATH& aPath ) const
{
    return const_cast<SCH_RULE_AREA*>( this )->getInstance( aPath );
}


bool SCH_RULE_AREA::getVariantAttribute( const SCH_SHEET_PATH* aInstance, const wxString& aVariantName,
                                         bool SCH_RULE_AREA::*aBase, bool SCH_RULE_AREA_VARIANT::*aOverride ) const
{
    if( aInstance && !aVariantName.IsEmpty() )
    {
        if( const SCH_RULE_AREA_INSTANCE* instance = getInstance( aInstance->Path() ) )
        {
            if( auto it = instance->m_Variants.find( aVariantName ); it != instance->m_Variants.end() )
                return it->second.*aOverride;
        }
    }

    return this->*aBase;
}


void SCH_RULE_AREA::setVariantAttribute( bool aValue, const SCH_SHEET_PATH* aInstance, const wxString& aVariantName,
                                         bool SCH_RULE_AREA::*aBase, bool SCH_RULE_AREA_VARIANT::*aOverride )
{
    if( !aInstance || aVariantName.IsEmpty() )
    {
        this->*aBase = aValue;
        return;
    }

    SCH_RULE_AREA_INSTANCE* instance = getInstance( aInstance->Path() );

    if( instance )
    {
        if( auto it = instance->m_Variants.find( aVariantName ); it != instance->m_Variants.end() )
        {
            it->second.*aOverride = aValue;
            return;
        }
    }

    // A variant matching the base resolves the same as none, so it needs no instance data
    if( aValue == this->*aBase )
        return;

    // Unlike symbols and sheets, rule areas get instance data only once a variant needs it
    if( !instance )
    {
        instance = &m_instances.emplace_back();
        instance->m_Path = aInstance->Path();

        if( const SCHEMATIC* schematic = Schematic(); schematic && schematic->IsValid() )
            instance->m_ProjectName = schematic->Project().GetProjectName();
    }

    SCH_RULE_AREA_VARIANT& variant = instance->m_Variants[aVariantName];
    variant.m_Name = aVariantName;
    variant.InitializeAttributes( *this );
    variant.*aOverride = aValue;
}


void SCH_RULE_AREA::SetExcludedFromSim( bool aExcludeFromSim, const SCH_SHEET_PATH* aInstance,
                                        const wxString& aVariantName )
{
    setVariantAttribute( aExcludeFromSim, aInstance, aVariantName, &SCH_RULE_AREA::m_excludedFromSim,
                         &SCH_RULE_AREA_VARIANT::m_ExcludedFromSim );
}


bool SCH_RULE_AREA::GetExcludedFromSim( const SCH_SHEET_PATH* aInstance, const wxString& aVariantName ) const
{
    return getVariantAttribute( aInstance, aVariantName, &SCH_RULE_AREA::m_excludedFromSim,
                                &SCH_RULE_AREA_VARIANT::m_ExcludedFromSim );
}


void SCH_RULE_AREA::SetExcludedFromBOM( bool aExcludeFromBOM, const SCH_SHEET_PATH* aInstance,
                                        const wxString& aVariantName )
{
    setVariantAttribute( aExcludeFromBOM, aInstance, aVariantName, &SCH_RULE_AREA::m_excludedFromBOM,
                         &SCH_RULE_AREA_VARIANT::m_ExcludedFromBOM );
}


bool SCH_RULE_AREA::GetExcludedFromBOM( const SCH_SHEET_PATH* aInstance, const wxString& aVariantName ) const
{
    return getVariantAttribute( aInstance, aVariantName, &SCH_RULE_AREA::m_excludedFromBOM,
                                &SCH_RULE_AREA_VARIANT::m_ExcludedFromBOM );
}


void SCH_RULE_AREA::SetDNP( bool aDNP, const SCH_SHEET_PATH* aInstance, const wxString& aVariantName )
{
    setVariantAttribute( aDNP, aInstance, aVariantName, &SCH_RULE_AREA::m_DNP, &SCH_RULE_AREA_VARIANT::m_DNP );
}


bool SCH_RULE_AREA::GetDNP( const SCH_SHEET_PATH* aInstance, const wxString& aVariantName ) const
{
    return getVariantAttribute( aInstance, aVariantName, &SCH_RULE_AREA::m_DNP, &SCH_RULE_AREA_VARIANT::m_DNP );
}


void SCH_RULE_AREA::AddInstance( const SCH_RULE_AREA_INSTANCE& aInstance )
{
    if( SCH_RULE_AREA_INSTANCE* existing = getInstance( aInstance.m_Path ) )
        *existing = aInstance;
    else
        m_instances.push_back( aInstance );
}


void SCH_RULE_AREA::DeleteVariant( const wxString& aVariantName )
{
    for( SCH_RULE_AREA_INSTANCE& instance : m_instances )
        instance.m_Variants.erase( aVariantName );
}


void SCH_RULE_AREA::RenameVariant( const wxString& aOldName, const wxString& aNewName )
{
    for( SCH_RULE_AREA_INSTANCE& instance : m_instances )
    {
        if( auto node = instance.m_Variants.extract( aOldName ) )
        {
            node.key() = aNewName;
            node.mapped().m_Name = aNewName;
            instance.m_Variants.insert( std::move( node ) );
        }
    }
}


void SCH_RULE_AREA::CopyVariant( const wxString& aSourceVariant, const wxString& aNewVariant )
{
    for( SCH_RULE_AREA_INSTANCE& instance : m_instances )
    {
        if( auto it = instance.m_Variants.find( aSourceVariant ); it != instance.m_Variants.end() )
        {
            SCH_RULE_AREA_VARIANT variant = it->second;
            variant.m_Name = aNewVariant;
            instance.m_Variants.emplace( aNewVariant, variant );
        }
    }
}


bool SCH_RULE_AREA::HasVariant( const wxString& aVariantName ) const
{
    return std::ranges::any_of( m_instances,
                                [&]( const SCH_RULE_AREA_INSTANCE& aInstance )
                                {
                                    return aInstance.m_Variants.contains( aVariantName );
                                } );
}


bool SCH_RULE_AREA::HasVariantDifferentials() const
{
    for( const SCH_RULE_AREA_INSTANCE& instance : m_instances )
    {
        for( const auto& [name, variant] : instance.m_Variants )
        {
            if( variant.HasDifferentials( *this ) )
                return true;
        }
    }

    return false;
}


void SCH_RULE_AREA::resetCaches()
{
    // Save the current state
    m_prev_items = m_itemIDs;
    m_prev_directives = m_directiveIDs;

    // Reset the rule area
    // Do NOT assume these pointers are valid.
    m_items.clear();
    m_itemIDs.clear();
    m_directives.clear();
    m_directiveIDs.clear();
}


void SCH_RULE_AREA::removeReciprocalLinks()
{
    for( SCH_ITEM* item : m_items )
        item->RemoveRuleAreaFromCache( this );

    for( SCH_DIRECTIVE_LABEL* label : m_directives )
        label->RemoveConnectedRuleArea( this );
}


void SCH_RULE_AREA::RefreshContainedItemsAndDirectives( SCH_SCREEN* screen )
{
    EE_RTREE&   items = screen->Items();
    const BOX2I boundingBox = GetBoundingBox();

    // Get any SCH_DIRECTIVE_LABELs which are attached to the rule area border
    std::unordered_set<SCH_DIRECTIVE_LABEL*> attachedDirectives;
    EE_RTREE::EE_TYPE candidateDirectives = items.Overlapping( SCH_DIRECTIVE_LABEL_T, boundingBox );

    for( SCH_ITEM* candidateDirective : candidateDirectives )
    {
        SCH_DIRECTIVE_LABEL*        label = static_cast<SCH_DIRECTIVE_LABEL*>( candidateDirective );
        const std::vector<VECTOR2I> labelConnectionPoints = label->GetConnectionPoints();
        assert( labelConnectionPoints.size() == 1 );

        if( GetPolyShape().CollideEdge( labelConnectionPoints[0], nullptr, 5 ) )
        {
            AddDirective( label );
            m_directiveIDs.insert( label->m_Uuid );
        }
    }

    // Next find any connectable items which lie within the rule area
    EE_RTREE::EE_TYPE ruleAreaItems = items.Overlapping( boundingBox );

    for( SCH_ITEM* areaItem : ruleAreaItems )
    {
        if( areaItem->IsType( { SCH_ITEM_LOCATE_WIRE_T, SCH_ITEM_LOCATE_BUS_T } ) )
        {
            SCH_LINE*     lineItem = static_cast<SCH_LINE*>( areaItem );
            SHAPE_SEGMENT lineSeg( lineItem->GetStartPoint(), lineItem->GetEndPoint(),
                                   lineItem->GetLineWidth() );

            if( GetPolyShape().Collide( &lineSeg ) )
                addContainedItem( areaItem );
        }
        else if( areaItem->IsType( { SCH_PIN_T, SCH_LABEL_T, SCH_GLOBAL_LABEL_T, SCH_HIER_LABEL_T } ) )
        {
            std::vector<VECTOR2I> connectionPoints = areaItem->GetConnectionPoints();
            wxASSERT( connectionPoints.size() == 1 );

            if( GetPolyShape().Collide( connectionPoints[0] ) )
                addContainedItem( areaItem );
        }
        else if( areaItem->IsType( { SCH_SYMBOL_T } ) )
        {
            SCH_SYMBOL*      symbol = static_cast<SCH_SYMBOL*>( areaItem );
            const BOX2I      symbolBb = symbol->GetBoundingBox();
            const SHAPE_RECT rect( symbolBb );

            if( GetPolyShape().Collide( &rect ) )
            {
                addContainedItem( areaItem );

                // Add child pins which are within the rule area
                for( SCH_PIN* pin : symbol->GetGraphicalPins( ALL_UNITS, ALL_BODY_STYLES ) )
                {
                    if( GetPolyShape().Collide( pin->GetPosition() ) )
                        addContainedItem( pin );
                }
            }
        }
        else if( areaItem->IsType( { SCH_SHEET_T } ) )
        {
            const BOX2I      sheetBb = areaItem->GetBoundingBox();
            const SHAPE_RECT rect( sheetBb );

            if( GetPolyShape().Collide( &rect ) )
            {
                addContainedItem( areaItem );
            }
        }
    }
}


std::vector<std::pair<SCH_RULE_AREA*, SCH_SCREEN*>>
SCH_RULE_AREA::UpdateRuleAreasInScreens( std::unordered_set<SCH_SCREEN*>& screens, KIGFX::SCH_VIEW* view )
{
    std::vector<std::pair<SCH_RULE_AREA*, SCH_SCREEN*>> forceUpdateRuleAreas;

    auto clearItem = []( SCH_ITEM* item )
    {
        // Any remaining area is outside the screen being refreshed. Preserve the item's
        // ID so incremental connectivity can still find former members of a removed area.
        for( SCH_RULE_AREA* area : item->GetRuleAreaCache() )
        {
            area->m_items.erase( item );
            area->m_prev_items.insert( item->m_Uuid );
        }

        item->ClearRuleAreasCache();
    };

    for( SCH_SCREEN* screen : screens )
    {
        // First reset all item caches - must be done first to ensure two rule areas
        // on the same item don't overwrite each other's caches.  Pins are owned by
        // symbols and are not in the screen's item tree, so clear them through their parent.
        for( SCH_ITEM* item : screen->Items().OfType( SCH_RULE_AREA_T ) )
        {
            SCH_RULE_AREA* area = static_cast<SCH_RULE_AREA*>( item );

            // An area can still have members held by undo history, outside the screen's item tree.
            area->removeReciprocalLinks();
            area->resetCaches();
        }

        for( SCH_ITEM* item : screen->Items() )
        {
            if( item->Type() == SCH_DIRECTIVE_LABEL_T )
            {
                static_cast<SCH_DIRECTIVE_LABEL*>( item )->ClearConnectedRuleAreas();

                if( view )
                    view->Update( item, KIGFX::REPAINT );
            }

            clearItem( item );

            if( item->Type() == SCH_SYMBOL_T )
                item->RunOnChildren( clearItem, RECURSE_MODE::NO_RECURSE );
        }

        // Secondly refresh the contained items
        for( SCH_ITEM* ruleAreaAsItem : screen->Items().OfType( SCH_RULE_AREA_T ) )
        {
            SCH_RULE_AREA* ruleArea = static_cast<SCH_RULE_AREA*>( ruleAreaAsItem );

            ruleArea->RefreshContainedItemsAndDirectives( screen );

            if( ruleArea->m_directiveIDs != ruleArea->m_prev_directives )
                forceUpdateRuleAreas.push_back( { ruleArea, screen } );
        }
    }

    return forceUpdateRuleAreas;
}


const std::unordered_set<SCH_ITEM*>& SCH_RULE_AREA::GetContainedItems() const
{
    return m_items;
}


const std::unordered_set<SCH_DIRECTIVE_LABEL*>& SCH_RULE_AREA::GetDirectives() const
{
    return m_directives;
}


const std::unordered_set<KIID>& SCH_RULE_AREA::GetPastContainedItems() const
{
    return m_prev_items;
}


const std::vector<std::pair<wxString, SCH_ITEM*>>
SCH_RULE_AREA::GetResolvedNetclasses( const SCH_SHEET_PATH* aSheetPath ) const
{
    std::vector<std::pair<wxString, SCH_ITEM*>> resolvedNetclasses;

    for( SCH_DIRECTIVE_LABEL* directive : m_directives )
    {
        directive->RunOnChildren(
                [&]( SCH_ITEM* aChild )
                {
                    if( aChild->Type() == SCH_FIELD_T )
                    {
                        SCH_FIELD* field = static_cast<SCH_FIELD*>( aChild );

                        if( field->GetUntranslatedName() == wxT( "Netclass" ) )
                        {
                            wxString netclass = field->GetShownText( aSheetPath, FOR_NETNAME );

                            if( netclass != wxEmptyString )
                                resolvedNetclasses.push_back( { netclass, directive } );
                        }
                    }

                    return true;
                },
                RECURSE_MODE::NO_RECURSE );
    }

    return resolvedNetclasses;
}


void SCH_RULE_AREA::GetMsgPanelInfo( EDA_DRAW_FRAME* aFrame, std::vector<MSG_PANEL_ITEM>& aList )
{
    aList.emplace_back( _( "Rule Area" ), wxEmptyString );

    wxString msg = wxString::Format( wxS( "%d" ),
                                     GetPolyShape().IsEmpty() ? 0 : GetPolyShape().Outline( 0 ).PointCount() );
    aList.emplace_back( _( "Points" ), msg );

    m_stroke.GetMsgPanelInfo( aFrame, aList );

    const std::vector<std::pair<wxString, SCH_ITEM*>> netclasses = SCH_RULE_AREA::GetResolvedNetclasses( nullptr );
    wxString resolvedNetclass = _( "<None>" );

    if( netclasses.size() > 0 )
        resolvedNetclass = netclasses[0].first;

    aList.emplace_back( _( "Resolved netclass" ), resolvedNetclass );
}


void SCH_RULE_AREA::AddDirective( SCH_DIRECTIVE_LABEL* aLabel )
{
    aLabel->AddConnectedRuleArea( this );
    m_directives.insert( aLabel );
}


void SCH_RULE_AREA::addContainedItem( SCH_ITEM* item )
{
    item->AddRuleAreaToCache( this );
    m_items.insert( item );
    m_itemIDs.insert( item->m_Uuid );
}


void SCH_RULE_AREA::RemoveItem( SCH_ITEM* aItem )
{
    m_items.erase( aItem );
    m_prev_items.erase( aItem->m_Uuid );
}


void SCH_RULE_AREA::RemoveDirective( SCH_DIRECTIVE_LABEL* aLabel )
{
    m_directives.erase( aLabel );
    m_prev_directives.erase( aLabel->m_Uuid );
}


static struct SCH_RULE_AREA_DESC
{
    SCH_RULE_AREA_DESC()
    {
        PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
        REGISTER_TYPE( SCH_RULE_AREA );
        propMgr.AddTypeCast( new TYPE_CAST<SCH_RULE_AREA, SCH_SHAPE> );
        propMgr.AddTypeCast( new TYPE_CAST<SCH_RULE_AREA, SCH_ITEM> );
        propMgr.AddTypeCast( new TYPE_CAST<SCH_RULE_AREA, EDA_SHAPE> );
        propMgr.InheritsAfter( TYPE_HASH( SCH_RULE_AREA ), TYPE_HASH( SCH_SHAPE ) );
        propMgr.InheritsAfter( TYPE_HASH( SCH_RULE_AREA ), TYPE_HASH( SCH_ITEM ) );
        propMgr.InheritsAfter( TYPE_HASH( SCH_RULE_AREA ), TYPE_HASH( EDA_SHAPE ) );

        const wxString groupAttributes = _HKI( "Attributes" );

        propMgr.AddProperty( new PROPERTY<SCH_RULE_AREA, bool>( _HKI( "Exclude From Board" ),
                    &SCH_RULE_AREA::SetExcludedFromBoardProp, &SCH_RULE_AREA::GetExcludedFromBoardProp ),
                    groupAttributes );

        propMgr.AddProperty( new PROPERTY<SCH_RULE_AREA, bool>( _HKI( "Exclude From Simulation" ),
                    &SCH_RULE_AREA::SetExcludedFromSimProp, &SCH_RULE_AREA::GetExcludedFromSimProp ),
                    groupAttributes );

        propMgr.AddProperty( new PROPERTY<SCH_RULE_AREA, bool>( _HKI( "Exclude From Bill of Materials" ),
                    &SCH_RULE_AREA::SetExcludedFromBOMProp, &SCH_RULE_AREA::GetExcludedFromBOMProp ),
                    groupAttributes );

        propMgr.AddProperty( new PROPERTY<SCH_RULE_AREA, bool>( _HKI( "Do not Populate" ),
                    &SCH_RULE_AREA::SetDNPProp, &SCH_RULE_AREA::GetDNPProp ),
                    groupAttributes );
    }
} _SCH_RULE_AREA_DESC;
