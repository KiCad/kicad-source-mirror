/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2013-2023 CERN
 * @author Tomasz Wlostowski <tomasz.wlostowski@cern.ch>
 * @author Maciej Suminski <maciej.suminski@cern.ch>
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
#include <functional>
#include <iterator>
using namespace std::placeholders;

#include <pcb_view.h>
#include <pcb_display_options.h>
#include <gal/graphics_abstraction_layer.h>
#include <pcb_painter.h>
#include <footprint.h>
#include <board_connected_item.h>

namespace KIGFX {
PCB_VIEW::PCB_VIEW() :
    VIEW()
{
    // Set m_boundary to define the max area size. The default value is acceptable for Pcbnew
    // and Gerbview.
    // However, ensure this area has the right size (max size allowed by integer coordinates) in
    // case of the default value is changed. Could be a size depending on the drawing-sheet size.
    typedef std::numeric_limits<int> coord_limits;
    double pos = coord_limits::lowest() + coord_limits::epsilon();
    double size = static_cast<double>( coord_limits::max() - coord_limits::epsilon() )
                  - static_cast<double>( coord_limits::min() + coord_limits::epsilon() );
    m_boundary.SetOrigin( pos, pos );
    m_boundary.SetSize( size, size );
}


PCB_VIEW::~PCB_VIEW()
{
}


void PCB_VIEW::Add( KIGFX::VIEW_ITEM* aItem, int aDrawPriority )
{
    if( aItem->IsBOARD_ITEM() )
    {
        BOARD_ITEM* boardItem = static_cast<BOARD_ITEM*>( aItem );

        if( boardItem->Type() == PCB_FOOTPRINT_T )
        {
            static_cast<FOOTPRINT*>( boardItem )->RunOnChildren( std::bind( &PCB_VIEW::Add, this, _1, aDrawPriority ),
                                                                 RECURSE_MODE::NO_RECURSE );
        }
    }

    VIEW::Add( aItem, aDrawPriority );
}


void PCB_VIEW::Remove( KIGFX::VIEW_ITEM* aItem )
{
    if( aItem->IsBOARD_ITEM() )
    {
        BOARD_ITEM* boardItem = static_cast<BOARD_ITEM*>( aItem );

        if( boardItem->Type() == PCB_FOOTPRINT_T )
        {
            static_cast<FOOTPRINT*>( boardItem )->RunOnChildren( std::bind( &PCB_VIEW::Remove, this, _1 ),
                                                                 RECURSE_MODE::NO_RECURSE );
        }
    }

    VIEW::Remove( aItem );
}


void PCB_VIEW::Update( const KIGFX::VIEW_ITEM* aItem, int aUpdateFlags ) const
{
    if( aItem->IsBOARD_ITEM() )
    {
        const BOARD_ITEM* boardItem = static_cast<const BOARD_ITEM*>( aItem );

        if( boardItem->Type() == PCB_TABLECELL_T )
        {
            VIEW::Update( boardItem->GetParent() );
        }
        else
        {
            boardItem->RunOnChildren(
                    [this, aUpdateFlags]( BOARD_ITEM* child )
                    {
                        VIEW::Update( child, aUpdateFlags );
                    },
                    RECURSE_MODE::NO_RECURSE );
        }
    }

    VIEW::Update( aItem, aUpdateFlags );
}


void PCB_VIEW::Update( const KIGFX::VIEW_ITEM* aItem ) const
{
    PCB_VIEW::Update( aItem, KIGFX::ALL );
}


bool PCB_VIEW::DependsOnEnabledLayers( const VIEW_ITEM* aItem )
{
    if( !aItem->IsBOARD_ITEM() )
        return false;

    const KICAD_T type = static_cast<const BOARD_ITEM*>( aItem )->Type();

    return type == PCB_PAD_T || type == PCB_VIA_T || type == PCB_GENERATOR_T;
}


void PCB_VIEW::UpdateCollidingItems( const std::vector<BOX2I>& aStaleAreas,
                                     std::initializer_list<KICAD_T> aTypes )
{
    UpdateAllItemsConditionally(
            [&]( KIGFX::VIEW_ITEM* aItem ) -> int
            {
                if( aItem->IsBOARD_ITEM() )
                {
                    BOARD_ITEM* item = static_cast<BOARD_ITEM*>( aItem );

                    if( item->IsType( aTypes ) )
                    {
                        BOX2I itemBBox = item->GetBoundingBox();

                        for( const BOX2I& bbox : aStaleAreas )
                        {
                            if( itemBBox.Intersects( bbox ) )
                                return KIGFX::REPAINT;
                        }
                    }
                }

                return 0;
            } );
}


void PCB_VIEW::UpdateDisplayOptions( const PCB_DISPLAY_OPTIONS& aOptions )
{
    KIGFX::PCB_PAINTER*         painter  = static_cast<KIGFX::PCB_PAINTER*>( GetPainter() );
    KIGFX::PCB_RENDER_SETTINGS* settings = painter->GetSettings();

    settings->LoadDisplayOptions( aOptions );
}


void PCB_VIEW::UpdateBoardLayerColor( int aLayer )
{
    UpdateLayerColor( aLayer );
    UpdateLayerColor( GetNetnameLayer( aLayer ) );

    // SMD pad net names take the color of their side's copper net names
    if( aLayer == F_Cu )
        UpdateLayerColor( LAYER_PAD_FR_NETNAMES );
    else if( aLayer == B_Cu )
        UpdateLayerColor( LAYER_PAD_BK_NETNAMES );

    if( IsPcbLayer( aLayer ) )
    {
        UpdateLayerColor( ZONE_LAYER_FOR( aLayer ) );
        UpdateLayerColor( POINT_LAYER_FOR( aLayer ) );
    }

    // Point crosses are cached on the point layer of their board layer
    if( aLayer == LAYER_POINTS )
    {
        for( int layer = 0; layer < PCB_LAYER_ID_COUNT; ++layer )
            UpdateLayerColor( POINT_LAYER_FOR( layer ) );
    }

    if( IsCopperLayer( aLayer ) )
    {
        UpdateLayerColor( VIA_COPPER_LAYER_FOR( aLayer ) );
        UpdateLayerColor( PAD_COPPER_LAYER_FOR( aLayer ) );
        UpdateLayerColor( CLEARANCE_LAYER_FOR( aLayer ) );

        // Blind via layer pairs and backdrill marks in holes take copper layer colors
        UpdateLayerColor( LAYER_VIA_HOLES );
        UpdateLayerColor( LAYER_VIA_HOLEWALLS );
        UpdateLayerColor( LAYER_PAD_HOLEWALLS );
    }
}


bool PCB_VIEW::UpdateNetHighlightColors( bool aWasEnabled, const std::set<int>& aWasNetcodes )
{
    auto*                settings = static_cast<PCB_RENDER_SETTINGS*>( GetPainter()->GetSettings() );
    const bool           isEnabled = settings->IsHighlightEnabled();
    const std::set<int>& isNetcodes = settings->GetHighlightNetCodes();

    if( aWasEnabled == isEnabled && ( !isEnabled || aWasNetcodes == isNetcodes ) )
        return false;

    const std::set<int>  none;
    const std::set<int>& before = aWasEnabled ? aWasNetcodes : none;
    const std::set<int>& after = isEnabled ? isNetcodes : none;
    std::set<int>        changed;

    std::set_symmetric_difference( before.begin(), before.end(), after.begin(), after.end(),
                                   std::inserter( changed, changed.end() ) );

    const bool switchedNets = aWasEnabled && isEnabled;

    // Chain members gain or lose the chain color as the highlight starts or stops matching the chain
    if( const std::set<int>& chainNets = settings->GetHighlightedNetChainNets();
        !chainNets.empty() && ( before == chainNets ) != ( after == chainNets ) )
    {
        changed.insert( chainNets.begin(), chainNets.end() );
    }

    // GetColor gives every unconnected item net -1, so only a full recolor reaches them all
    if( changed.contains( -1 )
        || ( !switchedNets && !( GetGAL()->HasRetainedScene() && settings->HasCanvasFadedLayers() ) ) )
    {
        UpdateAllLayersColor();
        return true;
    }

    if( !switchedNets )
    {
        UpdateLayersColor( false,
                           [settings]( int aLayer )
                           {
                               return !settings->IsHighlightFadedLayer( aLayer )
                                      && !settings->IgnoresNetHighlight( aLayer );
                           } );
    }

    // Queued one by one, as flagging through UpdateAllItemsConditionally makes the next update scan every item
    // GetColor reads the net only of items that report IsConnected(), so no dynamic_cast is needed
    for( VIEW_ITEM* item : *m_allItems )
    {
        if( !item || !item->IsBOARD_ITEM() || !static_cast<BOARD_ITEM*>( item )->IsConnected() )
            continue;

        if( changed.contains( static_cast<BOARD_CONNECTED_ITEM*>( item )->GetNetCode() ) )
            Update( item, COLOR );
    }

    // Selected items, such as a terminal pad with its emphasis box, redraw on the overlay only when it is dirty
    MarkTargetDirty( TARGET_OVERLAY );

    return false;
}
}
