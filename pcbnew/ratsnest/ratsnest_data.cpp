/*
 * This program source code file is part of KICAD, a free EDA CAD application.
 *
 * Copyright (C) 2013-2017 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * @author Maciej Suminski <maciej.suminski@cern.ch>
 * @author Tomasz Wlostowski <tomasz.wlostowski@cern.ch>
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

/**
 * @file ratsnest_data.cpp
 * @brief Class that computes missing connections on a PCB.
 */

#ifdef PROFILE
#include <core/profile.h>
#endif

#include <ratsnest/ratsnest_data.h>
#include <functional>
using namespace std::placeholders;

#include <algorithm>
#include <cassert>
#include <limits>
#include <list>
#include <span>
#include <tuple>

#include <core/filter_kruskal.h>
#include <core/union_find.h>

#include <delaunator.hpp>

void RN_NET::kruskalMST( std::vector<CN_EDGE>& aEdges )
{
    m_rnEdges.clear();

    int tag = 0;

    for( const std::shared_ptr<CN_ANCHOR>& node : m_nodes )
        node->SetTag( tag++ );

    KI_UNION_FIND forest( m_nodes.size() );

    // A zero-weight edge is a connection the board already makes and can never be a ratsnest
    // line, so uniting it here keeps it out of the sort where on a routed net it would dominate
    size_t candidateCount = 0;

    for( size_t ii = 0; ii < aEdges.size(); ++ii )
    {
        const std::shared_ptr<const CN_ANCHOR>& source = aEdges[ii].GetSourceNode();
        const std::shared_ptr<const CN_ANCHOR>& target = aEdges[ii].GetTargetNode();

        wxCHECK2( source && !source->Dirty() && target && !target->Dirty(), continue );

        if( aEdges[ii].GetWeight() > 0 )
        {
            if( candidateCount != ii )
                aEdges[candidateCount] = std::move( aEdges[ii] );

            ++candidateCount;
        }
        else
        {
            forest.Unite( source->GetTag(), target->GetTag() );
        }
    }

    auto endpoints =
            []( const CN_EDGE& aEdge )
            {
                return std::pair<size_t, size_t>( aEdge.GetSourceNode()->GetTag(),
                                                  aEdge.GetTargetNode()->GetTag() );
            };

    // Canonical because an edge is undirected and the triangulator may hand it to us either
    // way round; the tag then separates distinct anchors that share a position
    auto orderKey =
            []( const CN_EDGE& aEdge )
            {
                const std::shared_ptr<const CN_ANCHOR>& source = aEdge.GetSourceNode();
                const std::shared_ptr<const CN_ANCHOR>& target = aEdge.GetTargetNode();

                std::tuple<int, int, int> first( source->Pos().x, source->Pos().y,
                                                 source->GetTag() );
                std::tuple<int, int, int> second( target->Pos().x, target->Pos().y,
                                                  target->GetTag() );

                if( second < first )
                    std::swap( first, second );

                return std::tuple_cat( std::tuple( aEdge.GetWeight() ), first, second );
            };

    auto mstOrder =
            [&orderKey]( const CN_EDGE& aLhs, const CN_EDGE& aRhs )
            {
                return orderKey( aLhs ) < orderKey( aRhs );
            };

    m_rnEdges.reserve( m_nodes.size() );

    KI_MST::FilterKruskal<CN_EDGE>( std::span<CN_EDGE>( aEdges.data(), candidateCount ), forest,
                                    mstOrder, endpoints,
                                    [&]( const CN_EDGE& aEdge )
                                    {
                                        m_rnEdges.push_back( aEdge );
                                    } );
}


class RN_NET::TRIANGULATOR_STATE
{
private:
    std::multiset<std::shared_ptr<CN_ANCHOR>, CN_PTR_CMP> m_allNodes;


    // Checks if all nodes in aNodes lie on a single line. Requires the nodes to
    // have unique coordinates!
    bool areNodesColinear( const std::vector<std::shared_ptr<CN_ANCHOR>>& aNodes ) const
    {
        if ( aNodes.size() <= 2 )
            return true;

        const VECTOR2I p0( aNodes[0]->Pos() );
        const VECTOR2I v0( aNodes[1]->Pos() - p0 );

        for( unsigned i = 2; i < aNodes.size(); i++ )
        {
            const VECTOR2I v1 = aNodes[i]->Pos() - p0;

            if( v0.Cross( v1 ) != 0 )
                return false;
        }

        return true;
    }

public:

    void Clear()
    {
        m_allNodes.clear();
    }

    void AddNode( const std::shared_ptr<CN_ANCHOR>& aNode )
    {
        m_allNodes.insert( aNode );
    }

    void Triangulate( std::vector<CN_EDGE>& mstEdges )
    {
        std::vector<double>                                    node_pts;
        std::vector<std::shared_ptr<CN_ANCHOR>>                anchors;
        std::vector< std::vector<std::shared_ptr<CN_ANCHOR>> > anchorChains( m_allNodes.size() );

        node_pts.reserve( 2 * m_allNodes.size() );
        anchors.reserve( m_allNodes.size() );

        auto addEdge =
                [&]( const std::shared_ptr<CN_ANCHOR>& src, const std::shared_ptr<CN_ANCHOR>& dst )
                {
                    mstEdges.emplace_back( src, dst, src->Dist( *dst ) );
                };

        std::shared_ptr<CN_ANCHOR> prev = nullptr;

        for( const std::shared_ptr<CN_ANCHOR>& n : m_allNodes )
        {
            if( !prev || prev->Pos() != n->Pos() )
            {
                node_pts.push_back( n->Pos().x );
                node_pts.push_back( n->Pos().y );
                anchors.push_back( n );
                prev = n;
            }

            anchorChains[anchors.size() - 1].push_back( n );
        }

        if( anchors.empty() )
        {
            return;
        }
        else if( anchors.size() == 1 )
        {
            // The anchors all have the same position, but may not have overlapping layers.
            prev = nullptr;

            for( const std::shared_ptr<CN_ANCHOR>& n : m_allNodes )
            {
                if( prev && !( prev->Parent()->GetLayerSet() & n->Parent()->GetLayerSet() ).any() )
                {
                    // Use a minimal but non-zero distance or the edge will be ignored
                    mstEdges.emplace_back( prev, n, 1 );
                }

                prev = n;
            }

            return;
        }
        else if( areNodesColinear( anchors ) )
        {
            // special case: all nodes are on the same line - there's no
            // triangulation for such set. In this case, we sort along any coordinate
            // and chain the nodes together.
            for( size_t i = 0; i < anchors.size() - 1; i++ )
                addEdge( anchors[i], anchors[i + 1] );
        }
        else
        {
            delaunator::Delaunator delaunator( node_pts );
            auto& triangles = delaunator.triangles;

            // Half-edge e runs from triangles[e] to triangles[next(e)], so keeping the
            // lower half of each opposite pair plus the hull edges visits each edge once
            for( size_t e = 0; e < triangles.size(); e++ )
            {
                size_t opposite = delaunator.halfedges[e];

                if( opposite != delaunator::INVALID_INDEX && opposite < e )
                    continue;

                size_t next = ( e % 3 == 2 ) ? e - 2 : e + 1;

                addEdge( anchors[triangles[e]], anchors[triangles[next]] );
            }
        }

        for( size_t i = 0; i < anchorChains.size(); i++ )
        {
            std::vector<std::shared_ptr<CN_ANCHOR>>& chain = anchorChains[i];

            if( chain.size() < 2 )
                continue;

            // Group by cluster in first-seen order; cluster addresses would vary the edges run to run
            std::vector<const CN_CLUSTER*> clusterOrder;

            for( const std::shared_ptr<CN_ANCHOR>& anchor : chain )
            {
                if( std::ranges::find( clusterOrder, anchor->GetCluster().get() ) == clusterOrder.end() )
                    clusterOrder.push_back( anchor->GetCluster().get() );
            }

            auto clusterRank =
                    [&]( const std::shared_ptr<CN_ANCHOR>& aAnchor )
                    {
                        return std::ranges::find( clusterOrder, aAnchor->GetCluster().get() ) - clusterOrder.begin();
                    };

            std::stable_sort( chain.begin(), chain.end(),
                    [&]( const std::shared_ptr<CN_ANCHOR>& a, const std::shared_ptr<CN_ANCHOR>& b )
                    {
                        return clusterRank( a ) < clusterRank( b );
                    } );

            for( unsigned int j = 1; j < chain.size(); j++ )
            {
                const std::shared_ptr<CN_ANCHOR>& prevNode = chain[j - 1];
                const std::shared_ptr<CN_ANCHOR>& curNode  = chain[j];
                int weight = prevNode->GetCluster() != curNode->GetCluster() ? 1 : 0;
                mstEdges.emplace_back( prevNode, curNode, weight );
            }
        }
    }
};


RN_NET::RN_NET() : m_dirty( true )
{
    m_triangulator.reset( new TRIANGULATOR_STATE );
}


void RN_NET::compute()
{
    // Special cases do not need complicated algorithms (actually, it does not work well with
    // the Delaunay triangulator)
    if( m_nodes.size() <= 2 )
    {
        m_rnEdges.clear();

        // Check if the only possible connection exists
        if( m_boardEdges.size() == 0 && m_nodes.size() == 2 )
        {
            // There can be only one possible connection, but it is missing
            auto                              it = m_nodes.begin();
            const std::shared_ptr<CN_ANCHOR>& source = *it++;
            const std::shared_ptr<CN_ANCHOR>& target = *it;

            source->SetTag( 0 );
            target->SetTag( 1 );
            m_rnEdges.emplace_back( source, target );
        }
        else
        {
            // Set tags to m_nodes as connected
            for( const std::shared_ptr<CN_ANCHOR>& node : m_nodes )
                node->SetTag( 0 );
        }

        return;
    }


    m_triangulator->Clear();

    for( const std::shared_ptr<CN_ANCHOR>& n : m_nodes )
        m_triangulator->AddNode( n );

    std::vector<CN_EDGE> triangEdges;

    // A Delaunay triangulation of n points has at most 3n-6 edges
    triangEdges.reserve( 3 * m_nodes.size() + m_boardEdges.size() );

#ifdef PROFILE
    PROF_TIMER cnt( "triangulate" );
#endif
    m_triangulator->Triangulate( triangEdges );
#ifdef PROFILE
    cnt.Show();
#endif

    for( const CN_EDGE& e : m_boardEdges )
        triangEdges.emplace_back( e );

// Get the minimal spanning tree
#ifdef PROFILE
    PROF_TIMER cnt2( "mst" );
#endif
    kruskalMST( triangEdges );
#ifdef PROFILE
    cnt2.Show();
#endif
}


void RN_NET::OptimizeRNEdges()
{
    // The moved end stays in the replaced end's cluster, which tools such as Shift+O match on
    auto makeOptimizedAnchor =
            []( const VECTOR2I& aPos, CN_ITEM* aItem, const std::shared_ptr<const CN_ANCHOR>& aReplaced )
            {
                auto                        anchor = std::make_shared<CN_ANCHOR>( aPos, aItem );
                std::shared_ptr<CN_CLUSTER> cluster = aReplaced->GetCluster();

                anchor->SetCluster( cluster );
                return anchor;
            };

    auto optimizeZoneAnchor =
            [&]( const VECTOR2I& aPos, const LSET& aLayerSet,
                 const std::shared_ptr<const CN_ANCHOR>& aAnchor,
                 const std::function<void( std::shared_ptr<const CN_ANCHOR> )>& setOptimizedTo )
            {
                SEG::ecoord closest_dist_sq = ( aAnchor->Pos() - aPos ).SquaredEuclideanNorm();
                VECTOR2I    closest_pt;
                CN_ITEM*    closest_item = nullptr;

                for( CN_ITEM* item : aAnchor->Item()->ConnectedItems() )
                {
                    // Don't consider shorted items
                    if( aAnchor->Item()->Net() != item->Net() )
                        continue;

                    CN_ZONE_LAYER* zoneLayer = dynamic_cast<CN_ZONE_LAYER*>( item );

                    if( zoneLayer && aLayerSet.test( zoneLayer->GetBoardLayer() ) )
                    {
                        const std::vector<VECTOR2I>& pts = zoneLayer->GetOutline().CPoints();

                        for( const VECTOR2I& pt : pts )
                        {
                            SEG::ecoord dist_sq = ( pt - aPos ).SquaredEuclideanNorm();

                            // Connected items come in pointer order, so break ties on the point
                            if( dist_sq < closest_dist_sq
                                    || ( closest_item && dist_sq == closest_dist_sq && pt < closest_pt ) )
                            {
                                closest_pt = pt;
                                closest_item = zoneLayer;
                                closest_dist_sq = dist_sq;
                            }
                        }
                    }
                }

                if( closest_item )
                    setOptimizedTo( makeOptimizedAnchor( closest_pt, closest_item, aAnchor ) );
            };

    auto optimizeZoneToZoneAnchors =
            [&]( const std::shared_ptr<const CN_ANCHOR>& a,
                 const std::shared_ptr<const CN_ANCHOR>& b,
                 const std::function<void( const std::shared_ptr<const CN_ANCHOR>& )>&
                         setOptimizedATo,
                 const std::function<void( const std::shared_ptr<const CN_ANCHOR>& )>&
                         setOptimizedBTo )
    {
        struct CENTER
        {
            VECTOR2I pt;
            bool     valid = false;
        };

        struct DIST_PAIR
        {
            DIST_PAIR( int64_t aDistSq, size_t aIdA, size_t aIdB )
                    : dist_sq( aDistSq ), idA( aIdA ), idB( aIdB )
            {}

            int64_t dist_sq;
            size_t  idA;
            size_t  idB;
        };

        const std::vector<CN_ITEM*>& connectedItemsA = a->Item()->ConnectedItems();
        const std::vector<CN_ITEM*>& connectedItemsB = b->Item()->ConnectedItems();

        std::vector<CENTER> centersA( connectedItemsA.size() );
        std::vector<CENTER> centersB( connectedItemsB.size() );

        for( size_t i = 0; i < connectedItemsA.size(); i++ )
        {
            CN_ITEM*       itemA = connectedItemsA[i];
            CN_ZONE_LAYER* zoneLayerA = dynamic_cast<CN_ZONE_LAYER*>( itemA );

            if( !zoneLayerA )
                continue;

            const SHAPE_LINE_CHAIN& shapeA = zoneLayerA->GetOutline();
            centersA[i].pt = shapeA.BBox().GetCenter();
            centersA[i].valid = true;
        }

        for( size_t i = 0; i < connectedItemsB.size(); i++ )
        {
            CN_ITEM*       itemB = connectedItemsB[i];
            CN_ZONE_LAYER* zoneLayerB = dynamic_cast<CN_ZONE_LAYER*>( itemB );

            if( !zoneLayerB )
                continue;

            const SHAPE_LINE_CHAIN& shapeB = zoneLayerB->GetOutline();
            centersB[i].pt = shapeB.BBox().GetCenter();
            centersB[i].valid = true;
        }

        std::vector<DIST_PAIR> pairsToTest;

        for( size_t ia = 0; ia < centersA.size(); ia++ )
        {
            for( size_t ib = 0; ib < centersB.size(); ib++ )
            {
                const CENTER& ca = centersA[ia];
                const CENTER& cb = centersB[ib];

                if( !ca.valid || !cb.valid )
                    continue;

                VECTOR2L pA( ca.pt );
                VECTOR2L pB( cb.pt );

                int64_t dist_sq = ( pB - pA ).SquaredEuclideanNorm();
                pairsToTest.emplace_back( dist_sq, ia, ib );
            }
        }

        // Connected items come in pointer order, so equal distances fall back to the zone islands
        auto islandKey =
                []( CN_ITEM* aItem )
                {
                    CN_ZONE_LAYER* zoneLayer = static_cast<CN_ZONE_LAYER*>( aItem );
                    return std::make_tuple( zoneLayer->Parent()->m_Uuid, zoneLayer->Layer(),
                                            zoneLayer->SubpolyIndex() );
                };

        std::sort( pairsToTest.begin(), pairsToTest.end(),
                   [&]( const DIST_PAIR& dp_a, const DIST_PAIR& dp_b )
                   {
                       if( dp_a.dist_sq != dp_b.dist_sq )
                           return dp_a.dist_sq < dp_b.dist_sq;

                       return std::make_tuple( islandKey( connectedItemsA[dp_a.idA] ),
                                               islandKey( connectedItemsB[dp_a.idB] ) )
                              < std::make_tuple( islandKey( connectedItemsA[dp_b.idA] ),
                                                 islandKey( connectedItemsB[dp_b.idB] ) );
                   } );

        const int c_polyPairsLimit = 3;

        SEG::ecoord    best_dist_sq = VECTOR2I::ECOORD_MAX;
        VECTOR2I       bestPtA;
        VECTOR2I       bestPtB;
        CN_ZONE_LAYER* bestZoneLayerA = nullptr;
        CN_ZONE_LAYER* bestZoneLayerB = nullptr;

        for( size_t i = 0; i < pairsToTest.size() && i < c_polyPairsLimit; i++ )
        {
            const DIST_PAIR& pair = pairsToTest[i];

            CN_ZONE_LAYER* zoneLayerA = static_cast<CN_ZONE_LAYER*>( connectedItemsA[pair.idA] );
            CN_ZONE_LAYER* zoneLayerB = static_cast<CN_ZONE_LAYER*>( connectedItemsB[pair.idB] );

            if( zoneLayerA == zoneLayerB )
                continue;

            const SHAPE_LINE_CHAIN& shapeA = zoneLayerA->GetOutline();
            const SHAPE_LINE_CHAIN& shapeB = zoneLayerB->GetOutline();

            VECTOR2I ptA;
            VECTOR2I ptB;

            if( !shapeA.ClosestSegmentsFast( shapeB, ptA, ptB ) )
                continue;

            // The pairs are sorted by island centres, not by gap, so a later pair can be closer
            SEG::ecoord dist_sq = ( ptB - ptA ).SquaredEuclideanNorm();

            if( dist_sq < best_dist_sq )
            {
                best_dist_sq = dist_sq;
                bestPtA = ptA;
                bestPtB = ptB;
                bestZoneLayerA = zoneLayerA;
                bestZoneLayerB = zoneLayerB;
            }
        }

        if( bestZoneLayerA )
        {
            setOptimizedATo( makeOptimizedAnchor( bestPtA, bestZoneLayerA, a ) );
            setOptimizedBTo( makeOptimizedAnchor( bestPtB, bestZoneLayerB, b ) );
        }
    };

    for( CN_EDGE& edge : m_rnEdges )
    {
        const std::shared_ptr<const CN_ANCHOR>& source = edge.GetSourceNode();
        const std::shared_ptr<const CN_ANCHOR>& target = edge.GetTargetNode();

        wxCHECK2( source && !source->Dirty() && target && !target->Dirty(), continue );

        if( source->ConnectedItemsCount() == 0 )
        {
            optimizeZoneAnchor( source->Pos(), source->Parent()->GetLayerSet(), target,
                                [&]( const std::shared_ptr<const CN_ANCHOR>& optimized )
                                {
                                    edge.SetTargetNode( optimized );
                                } );
        }
        else if( target->ConnectedItemsCount() == 0 )
        {
            optimizeZoneAnchor( target->Pos(), target->Parent()->GetLayerSet(), source,
                                [&]( const std::shared_ptr<const CN_ANCHOR>& optimized )
                                {
                                    edge.SetSourceNode( optimized );
                                } );
        }
        else
        {
            optimizeZoneToZoneAnchors( source, target,
                                       [&]( const std::shared_ptr<const CN_ANCHOR>& optimized )
                                       {
                                           edge.SetSourceNode( optimized );
                                       },
                                       [&]( const std::shared_ptr<const CN_ANCHOR>& optimized )
                                       {
                                           edge.SetTargetNode( optimized );
                                       } );
        }
    }
}


void RN_NET::UpdateNet()
{
    compute();

    m_dirty = false;
}


void RN_NET::RemoveInvalidRefs()
{
    for( CN_EDGE& edge : m_rnEdges )
        edge.RemoveInvalidRefs();

    for( CN_EDGE& edge : m_boardEdges )
        edge.RemoveInvalidRefs();

    auto is_invalid = []( const CN_EDGE& edge )
                      {
                          return !edge.GetSourceNode() || !edge.GetTargetNode();
                      };

    std::erase_if( m_rnEdges, is_invalid );
    std::erase_if( m_boardEdges, is_invalid );
}


void RN_NET::Clear()
{
    m_rnEdges.clear();
    m_boardEdges.clear();
    m_nodes.clear();

    // Nets of two or fewer nodes skip triangulation, so its anchors would outlive the net's items
    m_triangulator->Clear();

    m_dirty = true;
}


void RN_NET::AddCluster( std::shared_ptr<CN_CLUSTER> aCluster )
{
    std::shared_ptr<CN_ANCHOR> firstAnchor;

    for( CN_ITEM* item : *aCluster )
    {
        std::vector<std::shared_ptr<CN_ANCHOR>>& anchors = item->Anchors();
        unsigned int nAnchors = dynamic_cast<CN_ZONE_LAYER*>( item ) ? 1 : anchors.size();

        if( nAnchors > anchors.size() )
            nAnchors = anchors.size();

        for( unsigned int i = 0; i < nAnchors; i++ )
        {
            anchors[i]->SetCluster( aCluster );
            m_nodes.insert( anchors[i] );

            if( firstAnchor )
            {
                if( firstAnchor != anchors[i] )
                    m_boardEdges.emplace_back( firstAnchor, anchors[i], 0 );
            }
            else
            {
                firstAnchor = anchors[i];
            }
        }
    }
}


bool RN_NET::NearestBicoloredPair( RN_NET* aOtherNet, VECTOR2I& aPos1, VECTOR2I& aPos2 ) const
{
    bool rv = false;

    SEG::ecoord distMax_sq = VECTOR2I::ECOORD_MAX;

    auto verify =
            [&]( const std::shared_ptr<CN_ANCHOR>& aTestNode1,
                 const std::shared_ptr<CN_ANCHOR>& aTestNode2 )
            {
                VECTOR2I    diff = aTestNode1->Pos() - aTestNode2->Pos();
                SEG::ecoord dist_sq = diff.SquaredEuclideanNorm();

                if( dist_sq < distMax_sq )
                {
                    rv         = true;
                    distMax_sq = dist_sq;
                    aPos1     = aTestNode1->Pos();
                    aPos2     = aTestNode2->Pos();
                }
            };

    /// Sweep-line algorithm to cut the number of comparisons to find the closest point
    ///
    /// Step 1: The outer loop needs to be the subset (selected nodes) as it is a linear search
    for( const std::shared_ptr<CN_ANCHOR>& nodeA : aOtherNet->m_nodes )
    {

        if( nodeA->GetNoLine() )
            continue;

        /// Step 2: O( log n ) search to identify a close element ordered by x
        /// The fwd_it iterator will move forward through the elements while
        /// the rev_it iterator will move backward through the same set
        auto fwd_it = m_nodes.lower_bound( nodeA );
        auto rev_it = std::make_reverse_iterator( fwd_it );

        for( ; fwd_it != m_nodes.end(); ++fwd_it )
        {
            const std::shared_ptr<CN_ANCHOR>& nodeB = *fwd_it;

            if( nodeB->GetNoLine() )
                continue;

            SEG::ecoord distX_sq = SEG::Square( nodeA->Pos().x - nodeB->Pos().x );

            /// As soon as the x distance (primary sort) is larger than the smallest distance,
            /// stop checking further elements
            if( distX_sq > distMax_sq )
                break;

            verify( nodeA, nodeB );
        }

        /// Step 3: using the same starting point, check points backwards for closer points
        for( ; rev_it != m_nodes.rend(); ++rev_it )
        {
            const std::shared_ptr<CN_ANCHOR>& nodeB = *rev_it;

            if( nodeB->GetNoLine() )
                continue;

            SEG::ecoord distX_sq = SEG::Square( nodeA->Pos().x - nodeB->Pos().x );

            if( distX_sq > distMax_sq )
                break;

            verify( nodeA, nodeB );
        }
    }

    return rv;
}
