/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers.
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

#include <algorithm>
#include <cstdio>
#include <memory>
#include <queue>
#include <unordered_map>
#include <unordered_set>

#include <reporter.h>
#include <board.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_track.h>
#include <string_utils.h>

#include <pcbexpr_evaluator.h>

#include <connectivity/connectivity_data.h>
#include <connectivity/connectivity_algo.h>

#include <connectivity/from_to_cache.h>


void FROM_TO_CACHE::buildEndpointList( )
{
    m_ftEndpoints.clear();

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            FT_ENDPOINT ent;
            ent.name = footprint->GetReference() + wxT( "-" ) + pad->GetNumber();
            ent.parent = pad;
            m_ftEndpoints.push_back( ent );
            ent.name = footprint->GetReference();
            ent.parent = pad;
            m_ftEndpoints.push_back( std::move( ent ) );
        }
    }
}


enum PATH_STATUS {
    PS_OK = 0,
    PS_NO_PATH = -2
};


// ConnectedItems() is ordered by address, which changes from run to run
static bool stableItemOrder( const CN_ITEM* a, const CN_ITEM* b )
{
    if( a->Parent()->m_Uuid != b->Parent()->m_Uuid )
        return a->Parent()->m_Uuid < b->Parent()->m_Uuid;

    if( a->Layer() != b->Layer() )
        return a->Layer() < b->Layer();

    // Legacy boards can repeat a KIID, so fall back to board order
    return a->ListIndex() < b->ListIndex();
}


static int64_t routedLength( const CN_ITEM* aItem )
{
    const BOARD_CONNECTED_ITEM* parent = aItem->Parent();

    if( parent->Type() == PCB_TRACE_T || parent->Type() == PCB_ARC_T )
        return KiROUND<double, int64_t>( static_cast<const PCB_TRACK*>( parent )->GetLength() );

    return 0;
}


static PATH_STATUS shortestPathBetweenNodes( CN_ITEM* u, CN_ITEM* v, std::vector<CN_ITEM*>& outPath )
{
    // Copper graphics count first because length DRC cannot measure them
    using COST = std::pair<int, int64_t>;

    struct REACHED
    {
        COST     cost;
        CN_ITEM* prev;
    };

    using ENTRY = std::pair<COST, CN_ITEM*>;

    auto later =
            []( const ENTRY& a, const ENTRY& b )
            {
                if( a.first != b.first )
                    return a.first > b.first;

                return stableItemOrder( b.second, a.second );
            };

    std::unordered_map<CN_ITEM*, REACHED>                       reached = { { u, { COST(), nullptr } } };
    std::unordered_set<CN_ITEM*>                                settled;
    std::priority_queue<ENTRY, std::vector<ENTRY>, decltype( later )> open( later );

    open.emplace( COST(), u );

    // Overlapping copper makes loops, so keep the shortest route and break ties in a stable order
    while( !open.empty() )
    {
        auto [cost, item] = open.top();
        open.pop();

        if( !settled.insert( item ).second )
            continue;

        if( item == v )
        {
            for( CN_ITEM* step = v; step; step = reached[step].prev )
                outPath.push_back( step );

            std::reverse( outPath.begin(), outPath.end() );
            return PS_OK;
        }

        for( CN_ITEM* next : item->ConnectedItems() )
        {
            // A pour costs nothing and would short-cut the routed copper the length is measured on
            if( settled.count( next ) || next->Parent()->Type() == PCB_ZONE_T || next->Net() != u->Net() )
                continue;

            COST nextCost = { cost.first + ( next->Parent()->Type() == PCB_SHAPE_T ),
                              cost.second + routedLength( next ) };
            auto it = reached.find( next );

            if( it == reached.end() || nextCost < it->second.cost
                || ( nextCost == it->second.cost && stableItemOrder( item, it->second.prev ) ) )
            {
                reached[next] = { nextCost, item };
                open.emplace( nextCost, next );
            }
        }
    }

    return PS_NO_PATH;
}


int FROM_TO_CACHE::cacheFromToPaths( const wxString& aFrom, const wxString& aTo )
{
    std::vector<FT_PATH>                  paths;
    std::shared_ptr<CONNECTIVITY_DATA>    connectivity = m_board->GetConnectivity();
    std::shared_ptr<CN_CONNECTIVITY_ALGO> cnAlgo = connectivity->GetConnectivityAlgo();

    for( FT_ENDPOINT& endpoint : m_ftEndpoints )
    {
        if( WildCompareString( aFrom, endpoint.name, false ) )
        {
            FT_PATH p;
            p.net = endpoint.parent->GetNetCode();
            p.from = endpoint.parent;
            p.to = nullptr;
            paths.push_back( std::move( p ) );
        }
    }

    for( FT_PATH& path : paths )
    {
        int count = 0;

        wxString fromName = path.from->GetParentFootprint()->GetReference()
                                + wxT( "-" ) + path.from->GetNumber();

        auto padCandidates = connectivity->GetConnectedItems( path.from, EXCLUDE_ZONES );
        PAD* toPad = nullptr;

        for( BOARD_CONNECTED_ITEM* pitem : padCandidates )
        {
            if( pitem == path.from )
                continue;

            if( pitem->Type() != PCB_PAD_T )
                continue;

            const PAD *pad = static_cast<const PAD*>( pitem );

            wxString toName = pad->GetParentFootprint()->GetReference()
                                    + wxT( "-" ) + pad->GetNumber();

            for( const FT_ENDPOINT& endpoint : m_ftEndpoints )
            {
                if( pad == endpoint.parent )
                {
                    if( WildCompareString( aTo, endpoint.name, false ) )
                    {
                        count++;
                        toPad = endpoint.parent;

                        path.to = toPad;
                        path.fromName = fromName;
                        path.toName = toName;
                        path.fromWildcard = aFrom;
                        path.toWildcard = aTo;

                        if( count >= 2 )
                        {
                            // fixme: report this somewhere?
                            path.to = nullptr;
                        }
                    }
                }
            }
        }
    }

    int newPaths = 0;

    for( FT_PATH& path : paths )
    {
        if( !path.from || !path.to )
            continue;

        CN_ITEM*              cnFrom = cnAlgo->ItemEntry( path.from ).GetItems().front();
        CN_ITEM*              cnTo = cnAlgo->ItemEntry( path.to ).GetItems().front();
        std::vector<CN_ITEM*> upath;

        auto result = shortestPathBetweenNodes( cnFrom, cnTo, upath );

        if( result == PS_OK )
            path.isUnique = true;
        else
            path.isUnique = false;

        if( result == PS_NO_PATH )
            continue;

        for( const CN_ITEM* item : upath )
            path.pathItems.insert( item->Parent() );

        m_ftPaths.push_back( path );
        newPaths++;
    }

    return newPaths;
}

bool  FROM_TO_CACHE::IsOnFromToPath( BOARD_CONNECTED_ITEM* aItem, const wxString& aFrom, const wxString& aTo )
{
    std::lock_guard<std::recursive_mutex> lock( m_mutex );

    int nFromTosFound = 0;

    if( !m_board )
        return false;

    for( int attempt = 0; attempt < 2; attempt++ )
    {
        // item already belongs to path
        for( FT_PATH& ftPath : m_ftPaths )
        {
            if( aFrom == ftPath.fromWildcard && aTo == ftPath.toWildcard )
            {
                nFromTosFound++;

                if( ftPath.pathItems.count( aItem ) )
                    return true;
            }
        }

        if( !nFromTosFound )
            cacheFromToPaths( aFrom, aTo );
        else
            return false;
    }

    return false;
}


void FROM_TO_CACHE::Rebuild( BOARD* aBoard )
{
    std::lock_guard<std::recursive_mutex> lock( m_mutex );

    m_board = aBoard;
    buildEndpointList();
    m_ftPaths.clear();
}


FROM_TO_CACHE::FT_PATH* FROM_TO_CACHE::QueryFromToPath( const std::set<BOARD_CONNECTED_ITEM*>& aItems )
{
    std::lock_guard<std::recursive_mutex> lock( m_mutex );

    for( FT_PATH& ftPath : m_ftPaths )
    {
        if ( ftPath.pathItems == aItems )
            return &ftPath;
    }

    return nullptr;
}
