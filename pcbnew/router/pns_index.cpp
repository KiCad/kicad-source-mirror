/*
 * KiRouter - a push-and-(sometimes-)shove PCB router
 *
 * Copyright (C) 2013-2014 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * Author: Tomasz Wlostowski <tomasz.wlostowski@cern.ch>
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "pns_index.h"
#include "pns_router.h"

namespace PNS {


void INDEX::Add( ITEM* aItem )
{
    if( !m_allItems.insert( aItem ).second )
        return;

    const PNS_LAYER_RANGE& range = aItem->Layers();
    assert( range.Start() != -1 && range.End() != -1 );

    if( m_subIndices.size() <= static_cast<size_t>( range.End() ) )
    {
        int startIdx = static_cast<int>( m_subIndices.size() );

        for( int i = startIdx; i <= range.End(); ++i )
            m_subIndices.emplace_back( std::make_unique<ITEM_SHAPE_INDEX>( i ) );
    }

    if( !m_deferred )
    {
        for( int i = range.Start(); i <= range.End(); ++i )
            m_subIndices[i]->Add( aItem );
    }

    NET_HANDLE net = aItem->Net();

    if( net )
        m_netMap[net].push_back( aItem );

    if( BOARD_ITEM* parent = aItem->Parent(); m_parentMapBuilt && parent )
        m_parentMap[parent].push_back( aItem );
}


void INDEX::SetDeferred( bool aDeferred )
{
    m_deferred = aDeferred;
}


void INDEX::BuildSpatialIndex()
{
    // Group items by sub-index layer
    std::map<int, std::vector<std::pair<ITEM*, BOX2I>>> layerItems;

    for( ITEM* item : m_allItems )
    {
        const PNS_LAYER_RANGE& range = item->Layers();

        for( int i = range.Start(); i <= range.End(); ++i )
        {
            BOX2I box = boundingBox( item, i );
            layerItems[i].emplace_back( item, box );
        }
    }

    // Bulk load each sub-index
    for( auto& [layerId, items] : layerItems )
    {
        if( static_cast<size_t>( layerId ) < m_subIndices.size() )
            m_subIndices[layerId]->BulkLoad( items );
    }
}


void INDEX::Remove( ITEM* aItem )
{
    // Lines sharing a segment each add and remove it
    if( !m_allItems.erase( aItem ) )
        return;

    const PNS_LAYER_RANGE& range = aItem->Layers();
    assert( range.Start() != -1 && range.End() != -1 );

    if( m_subIndices.size() <= static_cast<size_t>( range.End() ) )
        return;

    for( int i = range.Start(); i <= range.End(); ++i )
    {
        // A miss would leave the tree pointing at an item its node is about to free
        bool removed = m_subIndices[i]->Remove( aItem );
        wxASSERT_MSG( removed || m_deferred, wxS( "Router item missing from its spatial index" ) );
    }

    NET_HANDLE net = aItem->Net();

    if( net && m_netMap.find( net ) != m_netMap.end() )
        m_netMap[net].remove( aItem );

    if( BOARD_ITEM* parent = aItem->Parent(); m_parentMapBuilt && parent )
    {
        auto it = m_parentMap.find( parent );

        if( it != m_parentMap.end() )
        {
            it->second.remove( aItem );

            if( it->second.empty() )
                m_parentMap.erase( it );
        }
    }
}


void INDEX::Replace( ITEM* aOldItem, ITEM* aNewItem )
{
    Remove( aOldItem );
    Add( aNewItem );
}


const INDEX::NET_ITEMS_LIST* INDEX::GetItemsForParent( const BOARD_ITEM* aParent ) const
{
    if( !m_parentMapBuilt )
    {
        for( ITEM* item : m_allItems )
        {
            if( BOARD_ITEM* parent = item->Parent() )
                m_parentMap[parent].push_back( item );
        }

        m_parentMapBuilt = true;
    }

    auto it = m_parentMap.find( aParent );

    return it == m_parentMap.end() ? nullptr : &it->second;
}


INDEX::NET_ITEMS_LIST* INDEX::GetItemsForNet( NET_HANDLE aNet )
{
    if( m_netMap.find( aNet ) == m_netMap.end() )
        return nullptr;

    return &m_netMap[aNet];
}

};
