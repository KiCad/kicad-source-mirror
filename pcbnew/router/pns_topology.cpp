/*
 * KiRouter - a push-and-(sometimes-)shove PCB router
 *
 * Copyright (C) 2013-2015 CERN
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

#include <wx/log.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <stack>

#include <advanced_config.h>

#include "pns_line.h"
#include "pns_segment.h"
#include "pns_arc.h"
#include "pns_node.h"
#include "pns_joint.h"
#include "pns_solid.h"
#include "pns_router.h"
#include "pns_utils.h"

#include "pns_diff_pair.h"
#include "pns_topology.h"

#include "pcb_track.h"

#include <board.h>
#include <length_delay_calculation/length_delay_calculation.h>
#include <pad.h>

namespace PNS {

bool TOPOLOGY::SimplifyLine( LINE* aLine )
{
    if( !aLine->IsLinked() || !aLine->SegmentCount() )
        return false;

    LINKED_ITEM* root = aLine->GetLink( 0 );
    LINE l = m_world->AssembleLine( root, nullptr, false, false, false );
    SHAPE_LINE_CHAIN simplified( l.CLine() );

    simplified.Simplify();

    if( simplified.PointCount() != l.PointCount() )
    {
        m_world->Remove( l );
        LINE lnew( l );
        lnew.SetShape( simplified );
        m_world->Add( lnew );
        return true;
    }

    return false;
}


const TOPOLOGY::JOINT_SET TOPOLOGY::ConnectedJoints( const JOINT* aStart )
{
    std::deque<const JOINT*> searchQueue;
    JOINT_SET                processed;

    searchQueue.push_back( aStart );
    processed.insert( aStart );

    while( !searchQueue.empty() )
    {
        const JOINT* current = searchQueue.front();
        searchQueue.pop_front();

        for( ITEM* item : current->LinkList() )
        {
            if( item->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) )
            {
                const JOINT* a = m_world->FindJoint( item->Anchor( 0 ), item );;
                const JOINT* b = m_world->FindJoint( item->Anchor( 1 ), item );;
                const JOINT* next = ( *a == *current ) ? b : a;

                if( processed.find( next ) == processed.end() )
                {
                    processed.insert( next );
                    searchQueue.push_back( next );
                }
            }
        }
    }

    return processed;
}


bool TOPOLOGY::NearestUnconnectedAnchorPoint( const LINE* aTrack, VECTOR2I& aPoint,
                                              PNS_LAYER_RANGE& aLayers, ITEM*& aItem )
{
    LINE track( *aTrack );
    VECTOR2I end;

    if( !track.PointCount() )
        return false;

    std::unique_ptr<NODE> tmpNode( m_world->Branch() );

    track.ClearLinks();
    tmpNode->Add( track );

    const JOINT* jt = tmpNode->FindJoint( track.CLastPoint(), &track );

    if( !jt || m_world->GetRuleResolver()->NetCode( jt->Net() ) <= 0 )
       return false;

    ITEM* connected = nullptr;

    if( ( !track.EndsWithVia() && jt->LinkCount() >= 2 )
            || ( track.EndsWithVia() && jt->LinkCount() >= 3 ) ) // we got something connected
    {
        // tmpNode's own track is freed on return, skip it to avoid a dangling anchor item
        for( ITEM* link : jt->LinkList() )
        {
            if( !link->BelongsTo( tmpNode.get() ) )
            {
                connected = link;
                break;
            }
        }
    }

    if( connected )
    {
        end = jt->Pos();
        aLayers = jt->Layers();
        aItem = connected;
    }
    else
    {
        int anchor;

        TOPOLOGY topo( tmpNode.get(), m_iface );
        ITEM* it = topo.NearestUnconnectedItem( jt, &anchor );

        if( !it )
            return false;

        end = it->Anchor( anchor );
        aLayers = it->Layers();
        aItem = it;
    }

    aPoint = end;
    return true;
}


bool TOPOLOGY::LeadingRatLine( const LINE* aTrack, SHAPE_LINE_CHAIN& aRatLine )
{
    VECTOR2I end;
    // Ratline doesn't care about the layer
    PNS_LAYER_RANGE layers;
    ITEM*       unusedItem;

    if( !NearestUnconnectedAnchorPoint( aTrack, end, layers, unusedItem ) )
        return false;

    aRatLine.Clear();
    aRatLine.Append( aTrack->CLastPoint() );
    aRatLine.Append( end );
    return true;
}


ITEM* TOPOLOGY::NearestUnconnectedItem( const JOINT* aStart, int* aAnchor, int aKindMask )
{
    std::set<ITEM*>          disconnected;
    std::vector<const ITEM*> joined;

    m_world->AllItemsInNet( aStart->Net(), disconnected );

    for( const JOINT* jt : ConnectedJoints( aStart ) )
    {
        for( ITEM* link : jt->LinkList() )
        {
            if( disconnected.find( link ) != disconnected.end() )
                disconnected.erase( link );

            joined.push_back( link );
        }
    }

    // The router does not model zones, so the board decides what they already join us to
    if( m_iface )
        m_iface->RemoveBoardConnected( joined, disconnected );

    int best_dist = INT_MAX;
    ITEM* best = nullptr;

    for( ITEM* item : disconnected )
    {
        if( item->OfKind( aKindMask ) )
        {
            for( int i = 0; i < item->AnchorCount(); i++ )
            {
                VECTOR2I p = item->Anchor( i );
                int d = ( p - aStart->Pos() ).EuclideanNorm();

                if( d < best_dist )
                {
                    best_dist = d;
                    best = item;

                    if( aAnchor )
                        *aAnchor = i;
                }
            }
        }
    }

    return best;
}


TOPOLOGY::PATH_RESULT TOPOLOGY::followBranch( const JOINT* aStartJoint, LINKED_ITEM* aPrev,
                                              std::set<ITEM*>& aVisited,
                                              bool aFollowLockedSegments )
{
    using clock = std::chrono::steady_clock;

    PATH_RESULT best;
    best.m_end = aStartJoint;

    const int timeoutMs = ADVANCED_CFG::GetCfg().m_FollowBranchTimeout;
    auto startTime = clock::now();

    // State for iterative DFS: current joint, previous item, accumulated path items,
    // accumulated length, and the set of visited joints for this path
    struct STATE
    {
        const JOINT*            joint;
        LINKED_ITEM*            prev;
        ITEM_SET                pathItems;
        int                     pathLength;
        std::set<const JOINT*>  visitedJoints;
        ITEM*                   via;
    };

    std::stack<STATE> stateStack;

    // Initialize with starting state
    STATE initial;
    initial.joint = aStartJoint;
    initial.prev = aPrev;
    initial.pathLength = 0;
    initial.visitedJoints.insert( aStartJoint );
    initial.via = nullptr;

    stateStack.push( std::move( initial ) );

    while( !stateStack.empty() )
    {
        // Check timeout
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                clock::now() - startTime ).count();

        if( elapsed > timeoutMs )
        {
            wxLogTrace( wxT( "PNS_TUNE" ),
                        wxT( "followBranch: timeout after %lld ms, returning best path found" ),
                        elapsed );
            break;
        }

        STATE current = std::move( stateStack.top() );
        stateStack.pop();

        const JOINT* joint = current.joint;
        ITEM_SET links( joint->CLinks() );

        // Check for via at this joint
        ITEM* via = nullptr;

        for( ITEM* link : links )
        {
            if( link->OfKind( ITEM::VIA_T ) && !aVisited.contains( link ) )
            {
                via = link;
                break;
            }
        }

        // Find all unvisited branches from this joint
        bool foundBranch = false;

        for( ITEM* link : links )
        {
            if( !link->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) )
                continue;

            if( link == current.prev )
                continue;

            if( aVisited.contains( link ) )
                continue;

            LINE l = m_world->AssembleLine( static_cast<LINKED_ITEM*>( link ), nullptr,
                                            false, aFollowLockedSegments );

            if( l.CPoint( 0 ) != joint->Pos() )
                l.Reverse();

            const JOINT* nextJoint = m_world->FindJoint( l.CLastPoint(), &l );

            // Skip if we've already visited this joint in the current path
            if( current.visitedJoints.count( nextJoint ) )
                continue;

            foundBranch = true;

            // Build new state for this branch
            STATE nextState;
            nextState.joint = nextJoint;
            nextState.prev = l.Links().back();
            nextState.pathItems = current.pathItems;
            nextState.pathLength = current.pathLength + l.CLine().Length();
            nextState.visitedJoints = current.visitedJoints;
            nextState.visitedJoints.insert( nextJoint );
            nextState.via = via;

            // Add via and line to path
            if( via )
                nextState.pathItems.Add( via );

            nextState.pathItems.Add( l );

            stateStack.push( std::move( nextState ) );
        }

        // If no branches found, this is a terminal joint - check if it's the best path
        if( !foundBranch )
        {
            if( current.pathLength > best.m_length )
            {
                best.m_length = current.pathLength;
                best.m_end = joint;
                best.m_items = current.pathItems;
            }
        }
    }

    wxLogTrace( wxT( "PNS_TUNE" ),
                wxT( "followBranch: completed with best path length=%d, %d items" ),
                best.m_length, best.m_items.Size() );

    return best;
}


ITEM_SET TOPOLOGY::followTrivialPath( LINE* aLine2, const JOINT** aTerminalJointA,
                                      const JOINT** aTerminalJointB,
                                      bool aFollowLockedSegments )
{
    assert( aLine2->IsLinked() );

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "=== followTrivialPath START ===" ) );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "followTrivialPath: initial line has %d segments, %zu links" ),
                aLine2->SegmentCount(), aLine2->Links().size() );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "followTrivialPath: line endpoints: (%d,%d) to (%d,%d)" ),
                aLine2->CPoint( 0 ).x, aLine2->CPoint( 0 ).y,
                aLine2->CLastPoint().x, aLine2->CLastPoint().y );

    ITEM_SET path;
    path.Add( *aLine2 );

    std::set<ITEM*> visited;

    for( LINKED_ITEM* link : aLine2->Links() )
        visited.insert( link );

    const JOINT* jtA = m_world->FindJoint( aLine2->CPoint( 0 ), aLine2 );
    const JOINT* jtB = m_world->FindJoint( aLine2->CLastPoint(), aLine2 );

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "followTrivialPath: LEFT branch starting from joint at (%d,%d)" ),
                jtA->Pos().x, jtA->Pos().y );
    PATH_RESULT left = followBranch( jtA, aLine2->Links().front(), visited, aFollowLockedSegments );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "followTrivialPath: LEFT branch result: length=%d, %d items" ),
                left.m_length, left.m_items.Size() );

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "followTrivialPath: RIGHT branch starting from joint at (%d,%d)" ),
                jtB->Pos().x, jtB->Pos().y );
    PATH_RESULT right = followBranch( jtB, aLine2->Links().back(), visited, aFollowLockedSegments );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "followTrivialPath: RIGHT branch result: length=%d, %d items" ),
                right.m_length, right.m_items.Size() );

    if( aTerminalJointA )
        *aTerminalJointA = left.m_end;

    if( aTerminalJointB )
        *aTerminalJointB = right.m_end;

    // Count segments as we build the final path
    int leftSegCount = 0;
    int rightSegCount = 0;
    int initialSegCount = 0;

    // Count initial segments
    for( int i = 0; i < aLine2->SegmentCount(); i++ )
        initialSegCount++;

    // Add left items
    for( ITEM* item : left.m_items )
    {
        path.Prepend( item );
        if( item->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) )
        {
            LINE* l = dynamic_cast<LINE*>( item );
            if( l )
                leftSegCount += l->SegmentCount();
            else
                leftSegCount++;
        }
    }

    // Add right items
    for( ITEM* item : right.m_items )
    {
        path.Add( item );
        if( item->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) )
        {
            LINE* l = dynamic_cast<LINE*>( item );
            if( l )
                rightSegCount += l->SegmentCount();
            else
                rightSegCount++;
        }
    }

    // Calculate total path length
    int totalLength = left.m_length + aLine2->CLine().Length() + right.m_length;

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "" ) );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "=== followTrivialPath SUMMARY ===" ) );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "Starting segment count: %d" ), initialSegCount );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "Left branch: %d segments, length=%d" ), leftSegCount, left.m_length );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "Initial line: %d segments, length=%lld" ), initialSegCount, aLine2->CLine().Length() );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "Right branch: %d segments, length=%d" ), rightSegCount, right.m_length );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "Total segments in path: %d" ), leftSegCount + initialSegCount + rightSegCount );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "Total path length: %d" ), totalLength );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "Total items in result: %d" ), path.Size() );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "=== followTrivialPath END ===" ) );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "" ) );

    return path;
}


const ITEM_SET TOPOLOGY::AssembleTrivialPath( ITEM* aStart,
                                              std::pair<const JOINT*, const JOINT*>* aTerminalJoints,
                                              bool aFollowLockedSegments )
{
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "*** AssembleTrivialPath: START ***" ) );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTrivialPath: aStart=%p, kind=%s" ),
                aStart, aStart->KindStr().c_str() );

    ITEM_SET        path;
    LINKED_ITEM*    seg = nullptr;

    if( aStart->Kind() == ITEM::VIA_T )
    {
        wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTrivialPath: starting from VIA" ) );
        VIA*         via = static_cast<VIA*>( aStart );
        const JOINT* jt  = m_world->FindJoint( via->Pos(), via );

        if( !jt->IsNonFanoutVia() )
        {
            wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTrivialPath: VIA is fanout, returning empty" ) );
            return ITEM_SET();
        }

        ITEM_SET links( jt->CLinks() );

        for( ITEM* item : links )
        {
            if( item->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) )
            {
                seg = static_cast<LINKED_ITEM*>( item );
                wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTrivialPath: found segment/arc from VIA" ) );
                break;
            }
        }
    }
    else if( aStart->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) )
    {
        seg = static_cast<LINKED_ITEM*>( aStart );
        wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTrivialPath: starting from SEGMENT/ARC" ) );
    }

    if( !seg )
    {
        wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTrivialPath: no segment found, returning empty" ) );
        return ITEM_SET();
    }

    // Assemble a line following through locked segments
    // TODO: consider if we want to allow tuning lines with different widths in the future
    LINE l = m_world->AssembleLine( seg, nullptr, false, aFollowLockedSegments );

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTrivialPath: assembled line with %d segments, length=%lld" ),
                l.SegmentCount(), l.CLine().Length() );

    const JOINT* jointA = nullptr;
    const JOINT* jointB = nullptr;

    path = followTrivialPath( &l, &jointA, &jointB, aFollowLockedSegments );

    if( aTerminalJoints )
    {
        wxASSERT( jointA && jointB );
        *aTerminalJoints = std::make_pair( jointA, jointB );
        wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTrivialPath: terminal joints at (%d,%d) and (%d,%d)" ),
                    jointA->Pos().x, jointA->Pos().y, jointB->Pos().x, jointB->Pos().y );
    }

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTrivialPath: returning path with %d items" ), path.Size() );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "*** AssembleTrivialPath: END ***" ) );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "" ) );

    return path;
}


std::vector<LINE> TOPOLOGY::findLinesFromVia( ROUTER_IFACE* aRouterIface, VIA* aVia, const std::set<ITEM*>& aVisited )
{
    std::vector<LINE>        result;
    NODE::OBSTACLES          obstacles;
    COLLISION_SEARCH_OPTIONS opts;

    opts.m_differentNetsOnly = false;
    opts.SetFixedClearanceOverride( 0 );
    opts.m_overrideExemptPairs = true;
    opts.m_kindMask = ITEM::SEGMENT_T | ITEM::ARC_T;

    m_world->QueryColliding( aVia, obstacles, opts );

    NET_HANDLE             net = aVia->Net();
    std::set<LINKED_ITEM*> assembled;

    const PCB_VIA* pcbVia = ( aVia->Parent() && aVia->Parent()->Type() == PCB_VIA_T )
                                    ? static_cast<const PCB_VIA*>( aVia->Parent() )
                                    : nullptr;


    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "findLinesFromVia: VIA at (%d,%d), net=%p, %zu obstacles" ), aVia->Pos().x,
                aVia->Pos().y, net, obstacles.size() );

    for( const OBSTACLE& obs : obstacles )
    {
        if( obs.m_item->Net() != net )
            continue;

        LINKED_ITEM* linked = static_cast<LINKED_ITEM*>( obs.m_item );

        if( aVisited.contains( linked ) )
            continue;

        if( assembled.contains( linked ) )
            continue;

        // Make sure at least one anchor is inside the via pad
        VECTOR2I anchor0 = linked->Anchor( 0 );
        VECTOR2I anchor1 = linked->Anchor( 1 );

        bool anchor0Inside, anchor1Inside;

        if( pcbVia )
        {
            PCB_LAYER_ID pcbLayer = aRouterIface->GetBoardLayerFromPNSLayer( linked->Layer() );
            anchor0Inside = LENGTH_DELAY_CALCULATION::IsPointInsideViaPad( pcbVia, anchor0, pcbLayer );
            anchor1Inside = LENGTH_DELAY_CALCULATION::IsPointInsideViaPad( pcbVia, anchor1, pcbLayer );
        }
        else
        {
            // Fallback to PNS shape collision
            const SHAPE* shape = aVia->Shape( aVia->Layer() );
            anchor0Inside = shape && shape->Collide( anchor0, 0 );
            anchor1Inside = shape && shape->Collide( anchor1, 0 );
        }

        if( !anchor0Inside && !anchor1Inside )
        {
            wxLogTrace( wxT( "PNS_TUNE" ), wxT( "  skip collision: layer=%d anchor0=(%d,%d) anchor1=(%d,%d)" ),
                        linked->Layer(), anchor0.x, anchor0.y, anchor1.x, anchor1.y );
            continue;
        }

        LINE l = m_world->AssembleLine( linked, nullptr, false, true );

        for( LINKED_ITEM* link : l.Links() )
            assembled.insert( link );

        result.push_back( l );
    }

    return result;
}


TOPOLOGY::WALK_RESULT TOPOLOGY::walkTuningPath( ROUTER_IFACE* aRouterIface, LINE& aStartLine, bool aStartFromBack,
                                                const std::set<ITEM*>& aVisited )
{
    using clock = std::chrono::steady_clock;

    WALK_RESULT best;

    NET_HANDLE net = aStartLine.Net();
    const int  timeoutMs = ADVANCED_CFG::GetCfg().m_FollowBranchTimeout;
    auto       startTime = clock::now();

    struct STATE
    {
        VECTOR2I        endpoint;
        ITEM_SET        pathItems;
        int64_t         pathLength;
        std::set<ITEM*> visited;
    };

    std::stack<STATE> stateStack;

    STATE initial;
    initial.endpoint = aStartFromBack ? aStartLine.CLastPoint() : aStartLine.CPoint( 0 );
    initial.pathLength = 0;
    initial.visited = aVisited;
    stateStack.push( std::move( initial ) );

    while( !stateStack.empty() )
    {
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>( clock::now() - startTime ).count();

        if( elapsed > timeoutMs )
        {
            wxLogTrace( wxT( "PNS_TUNE" ), wxT( "walkTuningPath: timeout after %lld ms" ), elapsed );
            break;
        }

        STATE current = std::move( stateStack.top() );
        stateStack.pop();

        ITEM_SET hits = m_world->HitTest( current.endpoint );

        SOLID* pad = nullptr;

        for( ITEM* item : hits )
        {
            if( item->OfKind( ITEM::SOLID_T ) && item->Net() == net && !current.visited.contains( item ) )
            {
                pad = static_cast<SOLID*>( item );
                break;
            }
        }

        if( pad )
        {
            if( current.pathLength > best.m_length )
            {
                best.m_length = current.pathLength;
                best.m_items = current.pathItems;
                best.m_endPad = pad;
            }

            // Continue through an in-line pad so tuning spans the whole net.
            current.visited.insert( pad );

            for( ITEM* item : hits )
            {
                if( !item->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) )
                    continue;

                if( item->Net() != net || current.visited.contains( item ) )
                    continue;

                LINE contLine = m_world->AssembleLine( static_cast<LINKED_ITEM*>( item ), nullptr, false, true );

                VECTOR2I ep = current.endpoint;
                bool     startNear = ( contLine.CPoint( 0 ) - ep ).SquaredEuclideanNorm()
                                 <= ( contLine.CLastPoint() - ep ).SquaredEuclideanNorm();

                STATE nextState;
                nextState.endpoint = startNear ? contLine.CLastPoint() : contLine.CPoint( 0 );
                nextState.pathItems = current.pathItems;
                nextState.pathItems.Add( contLine );
                nextState.pathLength = current.pathLength + contLine.CLine().Length();
                nextState.visited = current.visited;

                for( LINKED_ITEM* link : contLine.Links() )
                    nextState.visited.insert( link );

                stateStack.push( std::move( nextState ) );
            }

            continue;
        }

        VIA* via = nullptr;

        for( ITEM* item : hits )
        {
            if( item->OfKind( ITEM::VIA_T ) && item->Net() == net && !item->IsVirtual()
                && !current.visited.contains( item ) )
            {
                via = static_cast<VIA*>( item );
                break;
            }
        }

        if( via )
        {
            current.visited.insert( via );

            std::vector<LINE> continuations = findLinesFromVia( aRouterIface, via, current.visited );

            for( LINE& contLine : continuations )
            {
                VECTOR2I ep = current.endpoint;
                bool     startNearVia = ( contLine.CPoint( 0 ) - ep ).SquaredEuclideanNorm()
                                    <= ( contLine.CLastPoint() - ep ).SquaredEuclideanNorm();

                VECTOR2I forwardEndpoint = startNearVia ? contLine.CLastPoint() : contLine.CPoint( 0 );

                int64_t contLength = contLine.CLine().Length();

                if( const BOARD_ITEM* parent = via->Parent(); parent && parent->Type() == PCB_VIA_T )
                {
                    const PCB_VIA*      pcbVia = static_cast<const PCB_VIA*>( parent );
                    SHAPE_LINE_CHAIN    clipped = contLine.Line();
                    const PCB_LAYER_ID  pcbLayer = aRouterIface->GetBoardLayerFromPNSLayer( contLine.Layer() );

                    LENGTH_DELAY_CALCULATION::OptimiseTraceInVia( clipped, pcbVia, pcbLayer );
                    contLength = clipped.Length();
                }

                STATE nextState;
                nextState.endpoint = forwardEndpoint;
                nextState.pathItems = current.pathItems;
                nextState.pathItems.Add( via );
                nextState.pathItems.Add( contLine );
                nextState.pathLength = current.pathLength + contLength;
                nextState.visited = current.visited;

                for( LINKED_ITEM* link : contLine.Links() )
                    nextState.visited.insert( link );

                stateStack.push( std::move( nextState ) );
            }

            if( continuations.empty() )
            {
                if( current.pathLength > best.m_length )
                {
                    best.m_length = current.pathLength;
                    best.m_items = current.pathItems;
                    best.m_items.Add( via );
                    best.m_endPad = nullptr;
                }
            }
        }
        else
        {
            if( current.pathLength > best.m_length )
            {
                best.m_length = current.pathLength;
                best.m_items = current.pathItems;
                best.m_endPad = nullptr;
            }
        }
    }

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "walkTuningPath: completed, best length=%lld, %d items, pad=%p" ),
                best.m_length, best.m_items.Size(), best.m_endPad );

    return best;
}


const ITEM_SET TOPOLOGY::AssembleTuningPath( ROUTER_IFACE* aRouterIface, ITEM* aStart, SOLID** aStartPad,
                                             SOLID** aEndPad )
{
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "" ) );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "########## AssembleTuningPath: START ##########" ) );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTuningPath: aStart=%p, kind=%s" ),
                aStart, aStart->KindStr().c_str() );

    LINKED_ITEM* seg = nullptr;

    if( aStart->Kind() == ITEM::VIA_T )
    {
        VIA* via = static_cast<VIA*>( aStart );

        const JOINT* jt = m_world->FindJoint( via->Pos(), via );

        if( jt && jt->IsNonFanoutVia() )
        {
            ITEM_SET links( jt->CLinks() );

            for( ITEM* item : links )
            {
                if( item->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) )
                {
                    seg = static_cast<LINKED_ITEM*>( item );
                    break;
                }
            }
        }

        if( !seg )
        {
            std::vector<LINE> continuations = findLinesFromVia( aRouterIface, via, {} );

            if( continuations.empty() )
            {
                wxLogTrace( wxT( "PNS_TUNE" ),
                            wxT( "AssembleTuningPath: no via continuation found, returning empty" ) );
                return ITEM_SET();
            }

            for( LINKED_ITEM* link : continuations.front().Links() )
            {
                if( link->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) )
                {
                    seg = link;
                    break;
                }
            }
        }
    }
    else if( aStart->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) )
    {
        seg = static_cast<LINKED_ITEM*>( aStart );
    }

    if( !seg )
    {
        wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTuningPath: no segment found, returning empty" ) );
        return ITEM_SET();
    }

    LINE l = m_world->AssembleLine( seg, nullptr, false, true );

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTuningPath: initial line %d segments, length=%lld" ), l.SegmentCount(),
                l.CLine().Length() );

    std::set<ITEM*> visited;

    for( LINKED_ITEM* link : l.Links() )
        visited.insert( link );

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTuningPath: walking LEFT from (%d,%d)" ), l.CPoint( 0 ).x,
                l.CPoint( 0 ).y );
    WALK_RESULT left = walkTuningPath( aRouterIface, l, false, visited );

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTuningPath: walking RIGHT from (%d,%d)" ), l.CLastPoint().x,
                l.CLastPoint().y );
    WALK_RESULT right = walkTuningPath( aRouterIface, l, true, visited );

    ITEM_SET path;

    for( ITEM* item : left.m_items )
        path.Prepend( item );

    path.Add( l );

    for( ITEM* item : right.m_items )
        path.Add( item );

    PAD* padA = nullptr;
    PAD* padB = nullptr;

    if( left.m_endPad )
    {
        BOARD_ITEM* bi = left.m_endPad->Parent();

        if( bi && bi->Type() == PCB_PAD_T )
        {
            padA = static_cast<PAD*>( bi );

            if( aStartPad )
                *aStartPad = left.m_endPad;

            wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTuningPath: found start pad" ) );
        }
    }

    if( right.m_endPad )
    {
        BOARD_ITEM* bi = right.m_endPad->Parent();

        if( bi && bi->Type() == PCB_PAD_T )
        {
            padB = static_cast<PAD*>( bi );

            if( aEndPad )
                *aEndPad = right.m_endPad;

            wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTuningPath: found end pad" ) );
        }
    }

    if( !padA && !padB )
    {
        wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTuningPath: no pads found, returning path" ) );
        wxLogTrace( wxT( "PNS_TUNE" ), wxT( "########## AssembleTuningPath: END ##########" ) );
        return path;
    }

    auto processPad = [&]( PAD* aPad )
    {
        for( int idx = 0; idx < path.Size(); idx++ )
        {
            if( path[idx]->Kind() != ITEM::LINE_T )
                continue;

            LINE*              line = static_cast<LINE*>( path[idx] );
            SHAPE_LINE_CHAIN&  slc = line->Line();
            const PCB_LAYER_ID pcbLayer = aRouterIface->GetBoardLayerFromPNSLayer( line->Layer() );

            LENGTH_DELAY_CALCULATION::OptimiseTraceInPad( slc, aPad, pcbLayer );
        }
    };

    if( padA )
        processPad( padA );

    if( padB )
        processPad( padB );

    std::set<PAD*> processedPads;

    if( padA )
        processedPads.insert( padA );

    if( padB )
        processedPads.insert( padB );

    for( int idx = 0; idx < path.Size(); idx++ )
    {
        if( path[idx]->Kind() != ITEM::LINE_T )
            continue;

        LINE* line = static_cast<LINE*>( path[idx] );

        for( const VECTOR2I& pt : { line->CPoint( 0 ), line->CLastPoint() } )
        {
            ITEM_SET hits = m_world->HitTest( pt );

            for( ITEM* item : hits )
            {
                if( item->OfKind( ITEM::SOLID_T ) && item->Net() == line->Net() )
                {
                    SOLID*      solid = static_cast<SOLID*>( item );
                    BOARD_ITEM* bi = solid->Parent();

                    if( bi && bi->Type() == PCB_PAD_T )
                    {
                        PAD* intermediatePad = static_cast<PAD*>( bi );

                        if( processedPads.find( intermediatePad ) == processedPads.end() )
                        {
                            wxLogTrace( wxT( "PNS_TUNE" ),
                                        wxT( "AssembleTuningPath: processing intermediate"
                                             " pad at (%d,%d)" ),
                                        pt.x, pt.y );
                            processPad( intermediatePad );
                            processedPads.insert( intermediatePad );
                        }
                    }

                    break;
                }
            }
        }
    }

    // Clip in-VIA portions and add residual path to VIA centre.
    for( int idx = 0; idx < path.Size(); idx++ )
    {
        if( path[idx]->Kind() != ITEM::VIA_T )
            continue;

        VIA*        pnsVia = static_cast<VIA*>( path[idx] );
        BOARD_ITEM* parent = pnsVia->Parent();

        if( !parent || parent->Type() != PCB_VIA_T )
            continue;

        const PCB_VIA* pcbVia = static_cast<const PCB_VIA*>( parent );

        for( int delta : { -1, 1 } )
        {
            int j = idx + delta;

            if( j < 0 || j >= path.Size() || path[j]->Kind() != ITEM::LINE_T )
                continue;

            LINE*              line = static_cast<LINE*>( path[j] );
            SHAPE_LINE_CHAIN&  slc = line->Line();
            const PCB_LAYER_ID pcbLayer = aRouterIface->GetBoardLayerFromPNSLayer( line->Layer() );

            LENGTH_DELAY_CALCULATION::OptimiseTraceInVia( slc, pcbVia, pcbLayer );
        }
    }

    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "AssembleTuningPath: final path has %d items" ), path.Size() );
    wxLogTrace( wxT( "PNS_TUNE" ), wxT( "########## AssembleTuningPath: END ##########" ) );

    return path;
}


const ITEM_SET TOPOLOGY::ConnectedItems( const JOINT* aStart, int aKindMask )
{
    return ITEM_SET();
}


const ITEM_SET TOPOLOGY::ConnectedItems( ITEM* aStart, int aKindMask )
{
    return ITEM_SET();
}


bool commonParallelProjection( SEG p, SEG n, SEG &pClip, SEG& nClip );


bool TOPOLOGY::AssembleDiffPair( ITEM* aStart, DIFF_PAIR& aPair )
{
    NET_HANDLE   refNet = aStart->Net();
    NET_HANDLE   coupledNet = m_world->GetRuleResolver()->DpCoupledNet( refNet );
    LINKED_ITEM* startItem = dynamic_cast<LINKED_ITEM*>( aStart );

    if( !coupledNet || !startItem )
        return false;

    LINE lp = m_world->AssembleLine( startItem, nullptr, false, false, false );

    std::vector<ITEM*> pItems;
    std::vector<ITEM*> nItems;

    for( ITEM* item : lp.Links() )
    {
        if( item->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) && item->Layers() == startItem->Layers() )
            pItems.push_back( item );
    }

    std::set<ITEM*> coupledItems;
    m_world->AllItemsInNet( coupledNet, coupledItems );

    for( ITEM* item : coupledItems )
    {
        if( item->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) && item->Layers() == startItem->Layers() )
            nItems.push_back( item );
    }

    LINKED_ITEM* refItem = nullptr;
    LINKED_ITEM* coupledItem = nullptr;
    SEG::ecoord  minDist_sq = std::numeric_limits<SEG::ecoord>::max();
    SEG::ecoord  minDistTarget_sq = std::numeric_limits<SEG::ecoord>::max();
    VECTOR2I     targetPoint = aStart->Shape( -1 )->Centre();

    auto findNItem = [&]( ITEM* p_item )
    {
        for( ITEM* n_item : nItems )
        {
            SEG::ecoord dist_sq = std::numeric_limits<SEG::ecoord>::max();

            if( n_item->Kind() != p_item->Kind() )
                continue;

            if( p_item->Kind() == ITEM::SEGMENT_T )
            {
                const SEGMENT* p_seg = static_cast<const SEGMENT*>( p_item );
                const SEGMENT* n_seg = static_cast<const SEGMENT*>( n_item );

                if( n_seg->Width() != p_seg->Width() )
                    continue;

                if( !p_seg->Seg().ApproxParallel( n_seg->Seg(), DIFF_PAIR::DP_PARALLELITY_THRESHOLD ) )
                    continue;

                SEG p_clip, n_clip;

                if( !commonParallelProjection( p_seg->Seg(), n_seg->Seg(), p_clip, n_clip ) )
                    continue;

                dist_sq = n_seg->Seg().SquaredDistance( p_seg->Seg() );
            }
            else if( p_item->Kind() == ITEM::ARC_T )
            {
                const ARC* p_arc = static_cast<const ARC*>( p_item );
                const ARC* n_arc = static_cast<const ARC*>( n_item );

                if( n_arc->Width() != p_arc->Width() )
                    continue;

                VECTOR2I    centerDiff = n_arc->CArc().GetCenter() - p_arc->CArc().GetCenter();
                SEG::ecoord centerDist_sq = centerDiff.SquaredEuclideanNorm();

                if( centerDist_sq > SEG::Square( DIFF_PAIR::DP_PARALLELITY_THRESHOLD ) )
                    continue;

                dist_sq = SEG::Square( p_arc->CArc().GetRadius() - n_arc->CArc().GetRadius() );
            }

            if( dist_sq <= minDist_sq )
            {
                SEG::ecoord distTarget_sq = n_item->Shape( -1 )->SquaredDistance( targetPoint );
                if( distTarget_sq < minDistTarget_sq )
                {
                    minDistTarget_sq = distTarget_sq;
                    minDist_sq = dist_sq;

                    refItem = static_cast<LINKED_ITEM*>( p_item );
                    coupledItem = static_cast<LINKED_ITEM*>( n_item );
                }
            }
        }
    };

    findNItem( startItem );

    if( !coupledItem )
    {
        LINKED_ITEM*    linked = static_cast<LINKED_ITEM*>( startItem );
        std::set<ITEM*> linksToTest;

        for( int i = 0; i < linked->AnchorCount(); i++ )
        {
            const JOINT* jt = m_world->FindJoint( linked->Anchor( i ), linked );

            if( !jt )
                continue;

            for( ITEM* link : jt->LinkList() )
            {
                if( link != linked )
                    linksToTest.emplace( link );
            }
        }

        for( ITEM* link : linksToTest )
            findNItem( link );
    }

    if( !coupledItem )
        return false;

    LINE ln = m_world->AssembleLine( coupledItem, nullptr, false, false, false );

    if( m_world->GetRuleResolver()->DpNetPolarity( refNet ) < 0 )
        std::swap( lp, ln );

    int gap = -1;

    if( refItem && refItem->Kind() == ITEM::SEGMENT_T )
    {
        // Segments are parallel -> compute pair gap
        const VECTOR2I refDir       = refItem->Anchor( 1 ) - refItem->Anchor( 0 );
        const VECTOR2I displacement = refItem->Anchor( 1 ) - coupledItem->Anchor( 1 );
        gap = (int) std::abs( refDir.Cross( displacement ) / refDir.EuclideanNorm() ) - lp.Width();
    }
    else if( refItem && refItem->Kind() == ITEM::ARC_T )
    {
        const ARC* refArc = static_cast<ARC*>( refItem );
        const ARC* coupledArc = static_cast<ARC*>( coupledItem );
        gap = (int) std::abs( refArc->CArc().GetRadius() - coupledArc->CArc().GetRadius() ) - lp.Width();
    }

    aPair = DIFF_PAIR( lp, ln, DP_DIMENSIONS( lp.Width(), gap ) );
    aPair.SetLayers( lp.Layers() );

    return true;
}

namespace
{

using CLUSTER_ORDER_KEY = std::array<int64_t, 8>;


CLUSTER_ORDER_KEY clusterOrderKey( const ITEM* aItem, int aLayer, RULE_RESOLVER* aResolver )
{
    const SHAPE* shape = aItem->Shape( aLayer );
    const BOX2I  bbox = shape ? shape->BBox() : BOX2I();

    return { aItem->Kind(), aItem->Layers().Start(), aItem->Layers().End(), aResolver->NetCode( aItem->Net() ),
             bbox.GetX(), bbox.GetY(), bbox.GetWidth(), bbox.GetHeight() };
}


// Parentless items that tie here too are identical copies, so their order cannot change the result
bool clusterOrderTieLess( const ITEM* aA, const ITEM* aB )
{
    const int count = aA->AnchorCount();

    if( count != aB->AnchorCount() )
        return count < aB->AnchorCount();

    for( int i = 0; i < count; i++ )
    {
        const VECTOR2I anchorA = aA->Anchor( i );
        const VECTOR2I anchorB = aB->Anchor( i );

        if( anchorA != anchorB )
            return anchorA < anchorB;
    }

    const KIID& idA = aA->Parent() ? aA->Parent()->m_Uuid : niluuid;
    const KIID& idB = aB->Parent() ? aB->Parent()->m_Uuid : niluuid;

    return idA < idB;
}

} // namespace


const TOPOLOGY::CLUSTER TOPOLOGY::AssembleCluster( ITEM* aStart, int aLayer, double aAreaExpansionLimit,
                                                  NET_HANDLE aExcludedNet, int aOverrideClearance,
                                                  size_t aMaxItems, bool aOverrideExemptPairs )
{
    CLUSTER cluster;
    std::deque<ITEM*> pending;

    COLLISION_SEARCH_OPTIONS opts;

    opts.m_differentNetsOnly = false;
    opts.SetFixedClearanceOverride( aOverrideClearance );
    opts.m_overrideExemptPairs = aOverrideExemptPairs;

    pending.push_back( aStart );

    // Without an expansion limit the bounding box is never read, and growing it costs a full
    // line assembly per obstacle
    const bool limitArea = aAreaExpansionLimit > 0.0;
    BOX2I      clusterBBox;
    int64_t    initialArea = 0;

    if( limitArea )
    {
        clusterBBox = aStart->Shape( aLayer )->BBox();
        initialArea = clusterBBox.GetArea();
    }

    std::unordered_set<ITEM*> processed;

    RULE_RESOLVER* resolver = m_world->GetRuleResolver();
    std::vector<std::pair<CLUSTER_ORDER_KEY, const OBSTACLE*>> sortedObstacles;

    // Members that only collide through an exempt pair join but never expand, so a same-net run
    // cannot pull in its whole neighbourhood
    std::unordered_set<ITEM*> leaves;

    while( !pending.empty() )
    {
        NODE::OBSTACLES obstacles;
        ITEM* top = pending.front();

        pending.pop_front();

        if( processed.find( top ) == processed.end() )
        {
            cluster.m_items.push_back( top );
        }

        processed.insert( top );

        m_world->QueryColliding( top, obstacles, opts ); // only query touching objects

        // OBSTACLES follows heap addresses, which would make the area cap and the walk order vary per run
        sortedObstacles.clear();

        for( const OBSTACLE& obs : obstacles )
        {
            // Uncapped clusters ignore known items other than leaves, so only those need ordering
            if( aAreaExpansionLimit <= 0.0 && processed.count( obs.m_item ) && !leaves.count( obs.m_item ) )
                continue;

            sortedObstacles.emplace_back( clusterOrderKey( obs.m_item, aLayer, resolver ), &obs );
        }

        std::sort( sortedObstacles.begin(), sortedObstacles.end(),
                   []( const auto& aA, const auto& aB )
                   {
                       if( aA.first != aB.first )
                           return aA.first < aB.first;

                       return clusterOrderTieLess( aA.second->m_item, aB.second->m_item );
                   } );

        for( const auto& [key, obsPtr] : sortedObstacles )
        {
            const OBSTACLE& obs = *obsPtr;

            bool trackOnTrack = ( obs.m_item->Net() != top->Net() ) &&  obs.m_item->OfKind( ITEM::SEGMENT_T ) && top->OfKind( ITEM::SEGMENT_T );

            if( trackOnTrack )
                continue;

            if( aExcludedNet && obs.m_item->Net() == aExcludedNet )
                continue;

            if( limitArea )
            {
                if( obs.m_item->OfKind( ITEM::SEGMENT_T | ITEM::ARC_T ) && obs.m_item->Layers().Overlaps( aLayer ) )
                {
                    auto line = m_world->AssembleLine( static_cast<LINKED_ITEM*>(obs.m_item) );
                    clusterBBox.Merge( line.CLine().BBox() );
                }
                else
                {
                    clusterBBox.Merge( obs.m_item->Shape( aLayer )->BBox() );
                }

                const int64_t currentArea = clusterBBox.GetArea();
                const double areaRatio = (double) currentArea / (double) ( initialArea + 1 );

                if( areaRatio > aAreaExpansionLimit )
                    break;
            }

            if( !obs.m_item->Layers().Overlaps( aLayer ) || ( obs.m_item->Marker() & MK_HEAD ) )
                continue;

            const bool exemptLink =
                    aOverrideExemptPairs && resolver->Clearance( top, obs.m_item, opts.m_useClearanceEpsilon ) <= 0;

            if( processed.find( obs.m_item ) == processed.end() )
            {
                processed.insert( obs.m_item );
                cluster.m_items.push_back( obs.m_item );

                if( exemptLink )
                    leaves.insert( obs.m_item );
                else
                    pending.push_back( obs.m_item );

                if( aMaxItems && cluster.m_items.size() > aMaxItems )
                {
                    cluster.m_truncated = true;
                    return cluster;
                }
            }
            else if( !exemptLink && leaves.erase( obs.m_item ) )
            {
                pending.push_back( obs.m_item );
            }
        }
    }

    return cluster;
}

}
