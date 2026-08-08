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

#include <constraints/board_constraint_adapter.h>

#include <algorithm>
#include <iterator>
#include <ranges>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include <wx/debug.h>

#include <board.h>
#include <footprint.h>
#include <geometry/seg.h>
#include <math/util.h>
#include <pad.h>
#include <pcb_dimension.h>
#include <pcb_shape.h>

#include <constraints/constraint_builder.h>

#include <GCS.h>


// IU are nanometres; one normalized unit is one millimetre (1e6 IU).  Squaring raw IU in the
// residuals (~1e16) is badly conditioned, so the cluster is solved in this millimetre frame.
static constexpr double IU_PER_NORM_UNIT = 1e6;

// Bound the solver so an interactive drag can never stall the UI thread.
static constexpr int MAX_SOLVE_ITERATIONS = 100;

// Shares the drag and stabilize temporary subsystem kept far weaker so it only fills the null space
// and never fights a real drive or cursor pin
static constexpr double STAY_PUT_WEIGHT = 1e-4;
static constexpr double CURSOR_WEIGHT = 1e-2;


bool BoardHasConstraints( BOARD* aBoard )
{
    if( !aBoard )
        return false;

    if( !aBoard->Constraints().empty() )
        return true;

    return aBoard->IsFootprintHolder()
           && std::ranges::any_of( aBoard->Footprints(),
                                   []( const FOOTPRINT* aFootprint )
                                   { return !aFootprint->Constraints().empty(); } );
}


std::vector<VECTOR2I> ConstraintPinnedPositions( BOARD* aBoard, const std::set<KIID>& aItems )
{
    std::vector<VECTOR2I> positions;

    if( !aBoard )
        return positions;

    for( const PCB_CONSTRAINT* constraint : CollectResolvedConstraints( aBoard ) )
    {
        if( constraint->GetConstraintType() != PCB_CONSTRAINT_TYPE::FIXED_POSITION )
            continue;

        for( const CONSTRAINT_MEMBER& member : constraint->GetMembers() )
        {
            if( !aItems.contains( member.m_item ) )
                continue;

            std::optional<VECTOR2I> pos = ConstraintAnchorPosition( aBoard, member );

            if( pos && std::ranges::find( positions, *pos ) == positions.end() )
                positions.push_back( *pos );
        }
    }

    return positions;
}


bool ConstraintItemIsLocked( const BOARD_ITEM* aItem )
{
    if( !aItem )
        return false;

    if( aItem->IsLocked() )
        return true;

    const FOOTPRINT* parent = aItem->GetParentFootprint();

    return parent && parent->IsLocked();
}


// The footprint @p aItem moves with as one body, or nullptr inside the footprint editor where a
// footprint's children are the geometry being edited
static FOOTPRINT* boardFootprintOf( const BOARD_ITEM* aItem )
{
    FOOTPRINT* footprint = aItem ? aItem->GetParentFootprint() : nullptr;

    if( !footprint )
        return nullptr;

    const BOARD* board = footprint->GetBoard();

    return board && !board->IsFootprintHolder() ? footprint : nullptr;
}


// A board-wide pass checks members against the board's ids first since a missing id costs a full
// board scan in BOARD::ResolveItem()
static BOARD_ITEM* resolveMember( BOARD* aBoard, const std::unordered_set<KIID>* aOnBoard, const KIID& aId )
{
    if( aOnBoard && !aOnBoard->contains( aId ) )
        return nullptr;

    return aBoard->ResolveItem( aId, true );
}


// Constraint adjacency by member KIID plus, for each footprint on a board, links between its
// constrained children so the whole footprint lands in one cluster
struct CONSTRAINT_GRAPH
{
    std::unordered_map<KIID, std::vector<PCB_CONSTRAINT*>> byMember;
    std::unordered_map<KIID, std::vector<KIID>>            rigidSiblings;

    bool contains( const KIID& aId ) const { return byMember.contains( aId ); }
};


// Adjacency from a member KIID to the constraints touching it.  When @p aErrored is given, any
// constraint that cannot be satisfied -- it has no members, or a member that does not resolve to a
// constrainable item (a shape or dimension) -- is recorded there (error state), since such a
// constraint never reaches the solver's per-cluster mapping where the remaining error cases are caught.
static CONSTRAINT_GRAPH
buildShapeConstraintMap( BOARD* aBoard, const std::vector<PCB_CONSTRAINT*>& aConstraints,
                         std::vector<KIID>* aErrored = nullptr, const std::unordered_set<KIID>* aOnBoard = nullptr )
{
    CONSTRAINT_GRAPH                                        graph;
    std::unordered_map<KIID, std::vector<PCB_CONSTRAINT*>>& map = graph.byMember;

    for( PCB_CONSTRAINT* constraint : aConstraints )
    {
        bool errored = constraint->GetMembers().empty();

        for( const CONSTRAINT_MEMBER& member : constraint->GetMembers() )
        {
            map[member.m_item].push_back( constraint );

            // Members must resolve to a constrainable item (shape or dimension); a deleted or
            // wrong-typed item is an error.
            if( aErrored && !IsConstrainableItem( resolveMember( aBoard, aOnBoard, member.m_item ) ) )
                errored = true;
        }

        if( errored && aErrored )
            aErrored->push_back( constraint->m_Uuid );
    }

    if( aBoard->IsFootprintHolder() )
        return graph;

    // Walk footprint children rather than resolve members since a dangling member costs a full
    // board scan in BOARD::ResolveItem()
    for( FOOTPRINT* footprint : aBoard->Footprints() )
    {
        std::vector<KIID> constrained;

        auto visit = [&]( const BOARD_ITEM* aChild )
        {
            if( map.contains( aChild->m_Uuid ) )
                constrained.push_back( aChild->m_Uuid );
        };

        for( const BOARD_ITEM* child : footprint->GraphicalItems() )
            visit( child );

        for( const PAD* pad : footprint->Pads() )
            visit( pad );

        if( constrained.size() < 2 )
            continue;

        // A star keeps the children connected without a quadratic all-pairs link set
        for( size_t i = 1; i < constrained.size(); ++i )
        {
            graph.rigidSiblings[constrained.front()].push_back( constrained[i] );
            graph.rigidSiblings[constrained[i]].push_back( constrained.front() );
        }
    }

    return graph;
}


// Walk the connected component (shapes + constraints) that contains @p aSeed.  Shapes reached are
// added to @p aVisited when provided, so a caller iterating seeds can skip an already-walked one.
static void collectConstraintCluster(
        const CONSTRAINT_GRAPH& aGraph, const KIID& aSeed,
        std::unordered_set<KIID>& aClusterShapes, std::vector<PCB_CONSTRAINT*>& aClusterConstraints,
        std::set<KIID>* aVisited = nullptr )
{
    std::set<KIID>    used;
    std::vector<KIID> frontier{ aSeed };
    aClusterShapes.insert( aSeed );

    while( !frontier.empty() )
    {
        KIID shapeId = frontier.back();
        frontier.pop_back();

        if( aVisited )
            aVisited->insert( shapeId );

        if( auto siblings = aGraph.rigidSiblings.find( shapeId ); siblings != aGraph.rigidSiblings.end() )
        {
            for( const KIID& sibling : siblings->second )
            {
                if( aClusterShapes.insert( sibling ).second )
                    frontier.push_back( sibling );
            }
        }

        auto it = aGraph.byMember.find( shapeId );

        if( it == aGraph.byMember.end() )
            continue;

        for( PCB_CONSTRAINT* constraint : it->second )
        {
            if( used.insert( constraint->m_Uuid ).second )
                aClusterConstraints.push_back( constraint );

            for( const CONSTRAINT_MEMBER& member : constraint->GetMembers() )
            {
                if( aClusterShapes.insert( member.m_item ).second )
                    frontier.push_back( member.m_item );
            }
        }
    }
}


// Resolve a set of shape KIIDs to the live PCB_SHAPEs, dropping any that no longer exist.
// Resolve a set of KIIDs to the live items of type T among them, dropping other kinds and deleted
// items.
template <typename T>
static std::vector<T*> resolveClusterItems( BOARD* aBoard, const std::unordered_set<KIID>& aIds,
                                            const std::unordered_set<KIID>* aOnBoard )
{
    std::vector<T*> items;

    for( const KIID& id : aIds )
    {
        if( T* item = dynamic_cast<T*>( resolveMember( aBoard, aOnBoard, id ) ) )
            items.push_back( item );
    }

    return items;
}


static std::vector<PCB_SHAPE*> resolveClusterShapes( BOARD* aBoard, const std::unordered_set<KIID>& aIds,
                                                     const std::unordered_set<KIID>* aOnBoard = nullptr )
{
    return resolveClusterItems<PCB_SHAPE>( aBoard, aIds, aOnBoard );
}


static std::vector<PCB_DIMENSION_BASE*> resolveClusterDimensions( BOARD* aBoard,
                                                                  const std::unordered_set<KIID>& aIds,
                                                                  const std::unordered_set<KIID>* aOnBoard = nullptr )
{
    return resolveClusterItems<PCB_DIMENSION_BASE>( aBoard, aIds, aOnBoard );
}


static std::vector<PAD*> resolveClusterPads( BOARD* aBoard, const std::unordered_set<KIID>& aIds,
                                             const std::unordered_set<KIID>* aOnBoard = nullptr )
{
    return resolveClusterItems<PAD>( aBoard, aIds, aOnBoard );
}


// The stored angular value is the undirected corner angle [0, 180]; planegcs drives the directed
// angle from l1's direction (p1->p2) to l2's.  Return the directed target (radians) that realizes
// the corner for the present geometry.
//
// The corner rays run from the shared vertex outward, so the vertex's endpoint parity fixes how the
// corner maps to the directed angle: corner = |Normalize180( theta + (vB - vA) * pi )|, where vA/vB
// are the vertex endpoint indices (0 = p1, 1 = p2).  Only two directed targets realize the corner
// for that parity, { alpha, -alpha } shifted by (vB - vA) * pi; the one nearest the current directed
// angle keeps the configuration rather than flipping to the mirror.  Considering the other parity's
// targets too (the naive four-candidate set) would let an obtuse->acute value edit pick the stale
// complement and no-op the solve.  Not shared with the arc-sweep mapping, which is mod 2*pi.
// A zero-length line has no direction, so its angle equation is singular; skip mapping it.
static bool isDegenerateLine( const GCS::Line& aLine )
{
    return std::hypot( *aLine.p2.x - *aLine.p1.x, *aLine.p2.y - *aLine.p1.y ) < 1e-9;
}


static double directedAngleForCorner( const GCS::Line& aL1, const GCS::Line& aL2, double aCornerDeg )
{
    const double ax[2] = { *aL1.p1.x, *aL1.p2.x };
    const double ay[2] = { *aL1.p1.y, *aL1.p2.y };
    const double bx[2] = { *aL2.p1.x, *aL2.p2.x };
    const double by[2] = { *aL2.p1.y, *aL2.p2.y };

    int    vA = 0, vB = 0;
    double best = std::numeric_limits<double>::max();

    for( int i = 0; i < 2; ++i )
    {
        for( int j = 0; j < 2; ++j )
        {
            double dist = std::hypot( ax[i] - bx[j], ay[i] - by[j] );

            if( dist < best )
            {
                best = dist;
                vA = i;
                vB = j;
            }
        }
    }

    double d1x = ax[1] - ax[0], d1y = ay[1] - ay[0];
    double d2x = bx[1] - bx[0], d2y = by[1] - by[0];
    double theta = std::atan2( d1x * d2y - d1y * d2x, d1x * d2x + d1y * d2y );

    // Fold to [0, pi] so a value from an out-of-range file, API, or an earlier signed-angle board
    // still maps to a well-defined corner.
    double alpha = std::abs( std::remainder( aCornerDeg * M_PI / 180.0, 2.0 * M_PI ) );
    double shift = ( vB - vA ) * M_PI;
    double c1 = alpha - shift;
    double c2 = -alpha - shift;

    double d1 = std::abs( std::remainder( theta - c1, 2.0 * M_PI ) );
    double d2 = std::abs( std::remainder( theta - c2, 2.0 * M_PI ) );

    return d1 <= d2 ? c1 : c2;
}


// The stored value is the unsigned swept angle; the solver constrains the endpoints' polar
// separation endAngle - startAngle.  KiCad arcs are canonically positive-sweep (SetArcGeometry
// swaps the ends so IsClockwiseArc is always false), so the target is +alpha.  Return its
// representative (mod 2*pi) nearest the current separation, so the solver only rotates an endpoint
// rather than jumping the param a full turn.  This is the arc's own mod-2*pi mapping, deliberately
// not the line-angle mod-pi one.
static double arcSweepTarget( double aStartAngle, double aEndAngle, double aSweepDeg )
{
    double current = aEndAngle - aStartAngle;
    double alpha = std::abs( aSweepDeg ) * M_PI / 180.0;

    return current - std::remainder( current - alpha, 2.0 * M_PI );
}


BOARD_CONSTRAINT_ADAPTER::BOARD_CONSTRAINT_ADAPTER() :
        m_gcs( &m_system.Solver() ),
        m_params( m_system.ParameterStorage() )
{
}


BOARD_CONSTRAINT_ADAPTER::~BOARD_CONSTRAINT_ADAPTER()
{
}


int BOARD_CONSTRAINT_ADAPTER::pushParam( double aValue )
{
    return m_system.AddParameter( aValue );
}


int BOARD_CONSTRAINT_ADAPTER::temporaryParam( double aValue )
{
    if( m_nextTemporaryParam == m_temporaryParams.size() )
        m_temporaryParams.push_back( pushParam( aValue ) );

    int index = m_temporaryParams[m_nextTemporaryParam++];
    m_params[index] = aValue;
    return index;
}


void BOARD_CONSTRAINT_ADAPTER::beginTemporaryParameters()
{
    m_nextTemporaryParam = 0;
}


void BOARD_CONSTRAINT_ADAPTER::recordReferenceValue( PCB_CONSTRAINT* aConstraint )
{
    if( aConstraint && !aConstraint->IsDriving() )
        m_referenceConstraints.push_back( aConstraint );
}


void BOARD_CONSTRAINT_ADAPTER::ApplyReferenceValues( const std::function<void( BOARD_ITEM* )>& aBeforeWrite )
{
    if( !m_built )
        return;

    for( PCB_CONSTRAINT* constraint : m_referenceConstraints )
    {
        const std::vector<CONSTRAINT_MEMBER>& members = constraint->GetMembers();

        if( members.empty() )
            continue;

        auto it = m_shapeVars.find( members.front().m_item );

        if( it == m_shapeVars.end() )
            continue;

        const PCB_SHAPE*      shape = it->second.shape;
        std::optional<double> value;
        double                tol = 1.0;   // IU for a length/radius; degrees for an angle

        // Measure from the shape geometry Apply() just wrote, not the solver param, so a settled
        // solve re-measures the same rounded value and never churns undo.
        switch( constraint->GetConstraintType() )
        {
        case PCB_CONSTRAINT_TYPE::FIXED_LENGTH:

            // A two-point form has no owning segment so re-measure the distance between its two
            // member anchors from the same solved params Apply rounded from
            if( members.size() == 2 )
            {
                auto anchorPos = [&]( const CONSTRAINT_MEMBER& aMember ) -> std::optional<VECTOR2I>
                {
                    ANCHOR_PARAMS anchor = anchorParams( aMember );

                    if( !anchor.IsValid() )
                        return std::nullopt;

                    return VECTOR2I( KiROUND( denormalizeX( m_params[anchor.x] ) ),
                                     KiROUND( denormalizeY( m_params[anchor.y] ) ) );
                };

                std::optional<VECTOR2I> pa = anchorPos( members[0] );
                std::optional<VECTOR2I> pb = anchorPos( members[1] );

                if( pa && pb )
                {
                    // An orthogonal dimension measures one axis so re-measure that axis component
                    // an aligned or radial two-point form measures the euclidean distance instead
                    if( PCB_DIM_ORTHOGONAL* ortho = orthogonalDimensionForMembers( members ) )
                    {
                        bool horizontal = ortho->GetOrientation() == PCB_DIM_ORTHOGONAL::DIR::HORIZONTAL;
                        value = horizontal ? std::abs( pb->x - pa->x ) : std::abs( pb->y - pa->y );
                    }
                    else
                    {
                        value = ( *pb - *pa ).EuclideanNorm();
                    }
                }
            }
            else
            {
                value = ( shape->GetEnd() - shape->GetStart() ).EuclideanNorm();
            }

            break;

        case PCB_CONSTRAINT_TYPE::FIXED_RADIUS:
            value = shape->GetRadius();
            break;

        case PCB_CONSTRAINT_TYPE::ANGULAR_DIMENSION:
        {
            if( members.size() != 2 )
                break;

            auto other = m_shapeVars.find( members[1].m_item );

            if( other == m_shapeVars.end() )
                break;

            const PCB_SHAPE* shapeB = other->second.shape;
            value = MeasureCornerAngle( SEG( shape->GetStart(), shape->GetEnd() ),
                                        SEG( shapeB->GetStart(), shapeB->GetEnd() ) )
                            .AsDegrees();
            tol = 1e-3;
            break;
        }

        case PCB_CONSTRAINT_TYPE::ARC_ANGLE:
            value = shape->GetArcAngle().AsDegrees();
            tol = 1e-3;
            break;

        default:
            break;
        }

        if( !value )
            continue;

        std::optional<double> current = constraint->GetValue();

        if( current && std::abs( *value - *current ) <= tol )
            continue;

        if( aBeforeWrite )
            aBeforeWrite( constraint );

        constraint->SetValue( value );
    }
}


BOARD_CONSTRAINT_ADAPTER::ANCHOR_PARAMS BOARD_CONSTRAINT_ADAPTER::anchorParams( const CONSTRAINT_MEMBER& aMember ) const
{
    auto it = m_shapeVars.find( aMember.m_item );

    if( it == m_shapeVars.end() )
        return {};

    const SHAPE_VARS& vars = it->second;

    // Segment bezier and dimension point-pair store endpoints in startX and endX while a circle or
    // closed ellipse parks its centre in startX instead so those kinds must never alias endpoints
    bool hasEndpoints = vars.kind == SHAPE_KIND::SEGMENT || vars.kind == SHAPE_KIND::BEZIER
                        || vars.kind == SHAPE_KIND::POINT_PAIR;

    // Consecutive x and y pair for these kinds
    auto pairAt = []( int aXIndex ) -> ANCHOR_PARAMS
    {
        return aXIndex >= 0 ? ANCHOR_PARAMS{ aXIndex, aXIndex + 1 } : ANCHOR_PARAMS();
    };

    // A rect exposes only its four indexed corners each an alias over a mixed start and end pair so
    // START END and CENTER never resolve indices 0 to 3 follow the canonical TL TR BR BL order
    if( vars.kind == SHAPE_KIND::RECTANGLE )
    {
        if( aMember.m_anchor != CONSTRAINT_ANCHOR::VERTEX || aMember.m_index < 0 || aMember.m_index > 3 )
            return {};

        int leftX = vars.startIsLeft ? vars.startX : vars.endX;
        int rightX = vars.startIsLeft ? vars.endX : vars.startX;
        int topY = ( vars.startIsTop ? vars.startX : vars.endX ) + 1;
        int botY = ( vars.startIsTop ? vars.endX : vars.startX ) + 1;

        switch( aMember.m_index )
        {
        case 0: return { leftX, topY };
        case 1: return { rightX, topY };
        case 2: return { rightX, botY };
        default: return { leftX, botY };
        }
    }

    // A polygon exposes only its indexed outline-0 vertices each a consecutive pair at
    // startX plus 2 times index a stale index from a shrunk outline resolves to nothing
    if( vars.kind == SHAPE_KIND::POLYGON )
    {
        if( aMember.m_anchor != CONSTRAINT_ANCHOR::VERTEX || aMember.m_index < 0
            || aMember.m_index >= vars.vertexCount )
        {
            return {};
        }

        return pairAt( vars.startX + 2 * aMember.m_index );
    }

    switch( aMember.m_anchor )
    {
    case CONSTRAINT_ANCHOR::START:
        if( vars.kind == SHAPE_KIND::ARC || vars.kind == SHAPE_KIND::ELLIPSE_ARC )
            return pairAt( vars.arcStartX );

        return hasEndpoints ? pairAt( vars.startX ) : ANCHOR_PARAMS();
    case CONSTRAINT_ANCHOR::END:
        if( vars.kind == SHAPE_KIND::ARC || vars.kind == SHAPE_KIND::ELLIPSE_ARC )
            return pairAt( vars.arcEndX );

        return hasEndpoints ? pairAt( vars.endX ) : ANCHOR_PARAMS();
    case CONSTRAINT_ANCHOR::CENTER: return hasEndpoints ? ANCHOR_PARAMS() : pairAt( vars.startX );
    default: return {};
    }
}


PCB_DIM_ORTHOGONAL*
BOARD_CONSTRAINT_ADAPTER::orthogonalDimensionForMembers( const std::vector<CONSTRAINT_MEMBER>& aMembers ) const
{
    if( aMembers.size() != 2 || aMembers[0].m_item != aMembers[1].m_item )
        return nullptr;

    const CONSTRAINT_ANCHOR a0 = aMembers[0].m_anchor;
    const CONSTRAINT_ANCHOR a1 = aMembers[1].m_anchor;

    const bool startEnd = ( a0 == CONSTRAINT_ANCHOR::START && a1 == CONSTRAINT_ANCHOR::END )
                          || ( a0 == CONSTRAINT_ANCHOR::END && a1 == CONSTRAINT_ANCHOR::START );

    if( !startEnd )
        return nullptr;

    auto it = m_shapeVars.find( aMembers[0].m_item );

    if( it == m_shapeVars.end() || it->second.kind != SHAPE_KIND::POINT_PAIR || !it->second.dimension
            || it->second.dimension->Type() != PCB_DIM_ORTHOGONAL_T )
    {
        return nullptr;
    }

    return static_cast<PCB_DIM_ORTHOGONAL*>( it->second.dimension );
}


bool BOARD_CONSTRAINT_ADAPTER::Build( const std::vector<PCB_SHAPE*>&          aShapes,
                                      const std::vector<PCB_CONSTRAINT*>&     aConstraints,
                                      const std::set<KIID>*                   aFixedShapes,
                                      const std::vector<PCB_DIMENSION_BASE*>& aDimensions,
                                      const std::vector<PAD*>&                aPads )
{
    m_system.Clear();
    m_shapeVars.clear();
    m_rigidFootprints.clear();
    m_rigidMembers.clear();
    m_tagToConstraint.clear();
    m_droppedTags.clear();
    m_nonDrivingTags.clear();
    m_tagMembers.clear();
    m_referenceConstraints.clear();
    m_unmapped.clear();
    m_angleConstrainedShapes.clear();
    m_built = false;

    // The temporary-parameter pool aliases indices into the parameter store just cleared above.
    // Rebuilding without resetting it would hand out stale indices past the new store's end.
    m_temporaryParams.clear();
    m_nextTemporaryParam = 0;

    if( aShapes.empty() && aDimensions.empty() && aPads.empty() )
        return false;

    // Centre on the first item's start point so normalized coordinates stay small for a board far
    // from the origin.
    VECTOR2I origin = !aShapes.empty()       ? aShapes.front()->GetStart()
                      : !aDimensions.empty() ? aDimensions.front()->GetStart()
                                             : aPads.front()->GetPosition();
    m_scale = IU_PER_NORM_UNIT;
    m_invScale = 1.0 / m_scale;
    m_system.SetCoordinateFrame( origin, m_scale );

    // [first, last) parameter spans of locked shapes, folded into fixedParams below so the solver
    // treats a locked shape as an immovable reference.
    std::vector<std::pair<int, int>> lockedRanges;

    // Fixed focus-offset params of ellipses, folded into fixedParams below.
    std::vector<int> ellipseOffsetParams;

    for( PCB_SHAPE* shape : aShapes )
    {
        SHAPE_VARS vars;
        vars.shape = shape;
        int firstParam = static_cast<int>( m_params.size() );

        if( shape->GetShape() == SHAPE_T::SEGMENT )
        {
            vars.kind = SHAPE_KIND::SEGMENT;
            vars.startX = pushParam( normalizeX( shape->GetStart().x ) );
            pushParam( normalizeY( shape->GetStart().y ) );
            vars.endX = pushParam( normalizeX( shape->GetEnd().x ) );
            pushParam( normalizeY( shape->GetEnd().y ) );
        }
        else if( shape->GetShape() == SHAPE_T::RECTANGLE )
        {
            // Only the two stored corners are params the four VERTEX corners alias mixed pairs of
            // them through anchorParams so rectness can never be violated corner roles frozen here
            vars.kind = SHAPE_KIND::RECTANGLE;
            vars.startIsLeft = shape->GetStart().x <= shape->GetEnd().x;
            vars.startIsTop = shape->GetStart().y <= shape->GetEnd().y;
            vars.startX = pushParam( normalizeX( shape->GetStart().x ) );
            pushParam( normalizeY( shape->GetStart().y ) );
            vars.endX = pushParam( normalizeX( shape->GetEnd().x ) );
            pushParam( normalizeY( shape->GetEnd().y ) );
        }
        else if( shape->GetShape() == SHAPE_T::POLY )
        {
            // Only a single hole-free arc-free outline is modeled since write-back rebuilds one
            // outline and would destroy anything else so other polys are skipped and read unmapped
            if( !ConstraintPolygonIsModelable( shape ) )
                continue;

            const SHAPE_LINE_CHAIN& outline = shape->GetPolyShape().COutline( 0 );

            vars.kind = SHAPE_KIND::POLYGON;
            vars.vertexCount = outline.PointCount();
            vars.startX = pushParam( normalizeX( outline.CPoint( 0 ).x ) );
            pushParam( normalizeY( outline.CPoint( 0 ).y ) );

            for( int i = 1; i < outline.PointCount(); ++i )
            {
                pushParam( normalizeX( outline.CPoint( i ).x ) );
                pushParam( normalizeY( outline.CPoint( i ).y ) );
            }
        }
        else if( shape->GetShape() == SHAPE_T::BEZIER )
        {
            // Only the endpoints participate in the solve the control handles are not solver
            // variables and follow their adjacent endpoint in Apply
            vars.kind = SHAPE_KIND::BEZIER;
            vars.startX = pushParam( normalizeX( shape->GetStart().x ) );
            pushParam( normalizeY( shape->GetStart().y ) );
            vars.endX = pushParam( normalizeX( shape->GetEnd().x ) );
            pushParam( normalizeY( shape->GetEnd().y ) );
        }
        else if( shape->GetShape() == SHAPE_T::CIRCLE )
        {
            vars.kind = SHAPE_KIND::CIRCLE;
            vars.startX = pushParam( normalizeX( shape->GetCenter().x ) );
            pushParam( normalizeY( shape->GetCenter().y ) );
            vars.radius = pushParam( shape->GetRadius() * m_invScale );
        }
        else if( shape->GetShape() == SHAPE_T::ARC )
        {
            vars.kind = SHAPE_KIND::ARC;

            VECTOR2I center = shape->GetCenter();
            VECTOR2I start = shape->GetStart();
            VECTOR2I end = shape->GetEnd();

            double cx = normalizeX( center.x );
            double cy = normalizeY( center.y );
            double sx = normalizeX( start.x );
            double sy = normalizeY( start.y );
            double ex = normalizeX( end.x );
            double ey = normalizeY( end.y );

            vars.startX = pushParam( cx );
            pushParam( cy );
            vars.radius = pushParam( shape->GetRadius() * m_invScale );
            vars.arcStartX = pushParam( sx );
            pushParam( sy );
            vars.arcEndX = pushParam( ex );
            pushParam( ey );
            vars.startAngle = pushParam( std::atan2( sy - cy, sx - cx ) );
            vars.endAngle = pushParam( std::atan2( ey - cy, ex - cx ) );

            GCS::Arc arc;
            arc.center = GCS::Point{ &m_params[vars.startX], &m_params[vars.startX + 1] };
            arc.rad = &m_params[vars.radius];
            arc.start = GCS::Point{ &m_params[vars.arcStartX], &m_params[vars.arcStartX + 1] };
            arc.end = GCS::Point{ &m_params[vars.arcEndX], &m_params[vars.arcEndX + 1] };
            arc.startAngle = &m_params[vars.startAngle];
            arc.endAngle = &m_params[vars.endAngle];
            m_gcs->addConstraintArcRules( arc );
        }
        else if( shape->GetShape() == SHAPE_T::ELLIPSE || shape->GetShape() == SHAPE_T::ELLIPSE_ARC )
        {
            vars.kind = shape->GetShape() == SHAPE_T::ELLIPSE ? SHAPE_KIND::ELLIPSE : SHAPE_KIND::ELLIPSE_ARC;

            VECTOR2I  center = shape->GetEllipseCenter();
            double    major = shape->GetEllipseMajorRadius();
            double    minor = shape->GetEllipseMinorRadius();
            double    phi = shape->GetEllipseRotation().AsRadians();
            EDA_ANGLE startAngle = shape->GetEllipseStartAngle();
            EDA_ANGLE endAngle = shape->GetEllipseEndAngle();

            if( minor > major )
            {
                std::swap( major, minor );
                phi += M_PI / 2;
                startAngle -= ANGLE_90;
                endAngle -= ANGLE_90;
            }

            // GCS parameterizes an ellipse as center + first focus + minor radius.
            double focal = std::sqrt( major * major - minor * minor );
            double cx = normalizeX( center.x );
            double cy = normalizeY( center.y );

            vars.startX = pushParam( cx );
            pushParam( cy );
            vars.focusX = pushParam( cx + focal * m_invScale * std::cos( phi ) );
            pushParam( cy + focal * m_invScale * std::sin( phi ) );
            vars.radius = pushParam( minor * m_invScale );

            // Tie the focus to the center, or a solve moving the center would leave the focus
            // behind and distort the ellipse.
            int offX = pushParam( focal * m_invScale * std::cos( phi ) );
            int offY = pushParam( focal * m_invScale * std::sin( phi ) );
            ellipseOffsetParams.push_back( offX );
            ellipseOffsetParams.push_back( offY );

            m_gcs->addConstraintDifference( &m_params[vars.startX], &m_params[vars.focusX], &m_params[offX] );
            m_gcs->addConstraintDifference( &m_params[vars.startX + 1], &m_params[vars.focusX + 1], &m_params[offY] );

            if( vars.kind == SHAPE_KIND::ELLIPSE_ARC )
            {
                VECTOR2I start = shape->GetStart();
                VECTOR2I end = shape->GetEnd();

                vars.arcStartX = pushParam( normalizeX( start.x ) );
                pushParam( normalizeY( start.y ) );
                vars.arcEndX = pushParam( normalizeX( end.x ) );
                pushParam( normalizeY( end.y ) );
                vars.startAngle = pushParam( startAngle.AsRadians() );
                vars.endAngle = pushParam( endAngle.AsRadians() );

                GCS::ArcOfEllipse arc;
                arc.center = GCS::Point{ &m_params[vars.startX], &m_params[vars.startX + 1] };
                arc.focus1 = GCS::Point{ &m_params[vars.focusX], &m_params[vars.focusX + 1] };
                arc.radmin = &m_params[vars.radius];
                arc.start = GCS::Point{ &m_params[vars.arcStartX], &m_params[vars.arcStartX + 1] };
                arc.end = GCS::Point{ &m_params[vars.arcEndX], &m_params[vars.arcEndX + 1] };
                arc.startAngle = &m_params[vars.startAngle];
                arc.endAngle = &m_params[vars.endAngle];
                m_gcs->addConstraintArcOfEllipseRules( arc );
            }
        }
        else
        {
            continue;   // other shapes are not mapped
        }

        // Freeze a locked or caller-pinned shape's whole span so the solver moves only the rest of
        // the cluster.
        if( ConstraintItemIsLocked( shape ) || ( aFixedShapes && aFixedShapes->count( shape->m_Uuid ) ) )
            lockedRanges.emplace_back( firstParam, static_cast<int>( m_params.size() ) );

        m_shapeVars[shape->m_Uuid] = vars;
    }

    // Each dimension contributes its two feature points, so a coincident constraint can pull the
    // dimension along with the shape it is bound to.
    for( PCB_DIMENSION_BASE* dimension : aDimensions )
    {
        SHAPE_VARS vars;
        vars.kind = SHAPE_KIND::POINT_PAIR;
        vars.dimension = dimension;
        vars.startX = pushParam( normalizeX( dimension->GetStart().x ) );
        pushParam( normalizeY( dimension->GetStart().y ) );

        // Only aligned/orthogonal/radial dimensions have a second feature point; a leader or centre
        // mark's end is a control point, so it is never a bindable anchor (endX stays -1).
        switch( dimension->Type() )
        {
        case PCB_DIM_ALIGNED_T:
        case PCB_DIM_ORTHOGONAL_T:
        case PCB_DIM_RADIAL_T:
            vars.endX = pushParam( normalizeX( dimension->GetEnd().x ) );
            pushParam( normalizeY( dimension->GetEnd().y ) );
            break;

        default:
            break;
        }

        m_shapeVars[dimension->m_Uuid] = vars;
    }

    for( PAD* pad : aPads )
    {
        SHAPE_VARS vars;
        vars.kind = SHAPE_KIND::PAD_CENTER;
        vars.pad = pad;
        vars.startX = pushParam( normalizeX( pad->GetPosition().x ) );
        pushParam( normalizeY( pad->GetPosition().y ) );
        m_shapeVars[pad->m_Uuid] = vars;
    }

    // Params the solver may not change.  Grounded points, driving constants (lengths, radii) and
    // locked-shape params go here; everything else stays an unknown.
    std::set<int> fixedParams;

    // Of those, the ones a FIXED_POSITION constraint nails down, kept apart because a block
    // edit is allowed to place a locked shape but never a point the user pinned
    std::set<int> groundedPositions;

    for( const auto& [first, last] : lockedRanges )
    {
        for( int i = first; i < last; ++i )
            fixedParams.insert( i );
    }

    for( int i : ellipseOffsetParams )
        fixedParams.insert( i );

    std::set<FOOTPRINT*> rigidFootprints;

    for( const auto& [kiid, vars] : m_shapeVars )
    {
        if( FOOTPRINT* footprint = boardFootprintOf( itemOf( vars ) ) )
            rigidFootprints.insert( footprint );
    }

    coupleRigidFootprints( rigidFootprints, aFixedShapes, fixedParams );

    auto pointAt = [&]( int aXIndex ) -> GCS::Point
    {
        return GCS::Point{ &m_params[aXIndex], &m_params[aXIndex + 1] };
    };

    // Anchor x and y need not be consecutive since a rect corner aliases mixed start end params
    // pointAt stays for SHAPE_VARS internal consecutive pairs
    auto pointFor = [&]( const ANCHOR_PARAMS& aParams ) -> GCS::Point
    {
        return GCS::Point{ &m_params[aParams.x], &m_params[aParams.y] };
    };

    auto lineFor = [&]( const CONSTRAINT_MEMBER& aMember, GCS::Line& aLine ) -> bool
    {
        auto it = m_shapeVars.find( aMember.m_item );

        if( it == m_shapeVars.end() || it->second.kind != SHAPE_KIND::SEGMENT
                || aMember.m_anchor != CONSTRAINT_ANCHOR::WHOLE )
        {
            return false;
        }

        aLine.p1 = pointAt( it->second.startX );
        aLine.p2 = pointAt( it->second.endX );
        return true;
    };

    // A circle for radial constraints; an arc is accepted too (its center + radius are shared
    // with the Circle base, which is all addConstraintEqualRadius/CircleRadius/concentric need).
    auto circleFor = [&]( const CONSTRAINT_MEMBER& aMember, GCS::Circle& aCircle ) -> bool
    {
        auto it = m_shapeVars.find( aMember.m_item );

        if( it == m_shapeVars.end()
                || ( it->second.kind != SHAPE_KIND::CIRCLE && it->second.kind != SHAPE_KIND::ARC ) )
        {
            return false;
        }

        aCircle.center = pointAt( it->second.startX );
        aCircle.rad = &m_params[it->second.radius];
        return true;
    };

    // An ellipse for ellipse-target constraints; an elliptical arc is accepted too (its center,
    // focus and minor radius are shared with the Ellipse base).
    auto ellipseFor = [&]( const CONSTRAINT_MEMBER& aMember, GCS::Ellipse& aEllipse ) -> bool
    {
        auto it = m_shapeVars.find( aMember.m_item );

        if( it == m_shapeVars.end()
            || ( it->second.kind != SHAPE_KIND::ELLIPSE && it->second.kind != SHAPE_KIND::ELLIPSE_ARC ) )
        {
            return false;
        }

        aEllipse.center = pointAt( it->second.startX );
        aEllipse.focus1 = pointAt( it->second.focusX );
        aEllipse.radmin = &m_params[it->second.radius];
        return true;
    };

    // Push a driving constant (length/radius), normalized from IU, returning its stable index.
    auto pushConstant = [&]( double aIU ) -> int
    {
        int idx = pushParam( aIU * m_invScale );
        fixedParams.insert( idx );
        return idx;
    };

    int tag = 1;

    for( PCB_CONSTRAINT* constraint : aConstraints )
    {
        const std::vector<CONSTRAINT_MEMBER>& members = constraint->GetMembers();
        bool                                  mapped = false;

        switch( constraint->GetConstraintType() )
        {
        case PCB_CONSTRAINT_TYPE::PARALLEL:
        {
            GCS::Line l1, l2;

            if( members.size() == 2 && lineFor( members[0], l1 ) && lineFor( members[1], l2 ) )
            {
                m_gcs->addConstraintParallel( l1, l2, tag );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::HORIZONTAL:
        {
            // One whole segment aligns its own two endpoints while two point anchors align the pair
            // the user picked so a corner can be leveled without a segment between the points
            if( members.size() == 1 )
            {
                GCS::Line l;

                if( lineFor( members[0], l ) )
                {
                    m_gcs->addConstraintHorizontal( l, tag );
                    mapped = true;
                }
            }
            else if( members.size() == 2 )
            {
                ANCHOR_PARAMS a = anchorParams( members[0] );
                ANCHOR_PARAMS b = anchorParams( members[1] );

                if( a.IsValid() && b.IsValid() )
                {
                    GCS::Point p1 = pointFor( a );
                    GCS::Point p2 = pointFor( b );
                    m_gcs->addConstraintHorizontal( p1, p2, tag );
                    mapped = true;
                }
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::VERTICAL:
        {
            if( members.size() == 1 )
            {
                GCS::Line l;

                if( lineFor( members[0], l ) )
                {
                    m_gcs->addConstraintVertical( l, tag );
                    mapped = true;
                }
            }
            else if( members.size() == 2 )
            {
                ANCHOR_PARAMS a = anchorParams( members[0] );
                ANCHOR_PARAMS b = anchorParams( members[1] );

                if( a.IsValid() && b.IsValid() )
                {
                    GCS::Point p1 = pointFor( a );
                    GCS::Point p2 = pointFor( b );
                    m_gcs->addConstraintVertical( p1, p2, tag );
                    mapped = true;
                }
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::COINCIDENT:
        {
            ANCHOR_PARAMS a = members.size() == 2 ? anchorParams( members[0] ) : ANCHOR_PARAMS();
            ANCHOR_PARAMS b = members.size() == 2 ? anchorParams( members[1] ) : ANCHOR_PARAMS();

            if( a.IsValid() && b.IsValid() )
            {
                GCS::Point p1 = pointFor( a );
                GCS::Point p2 = pointFor( b );
                m_gcs->addConstraintP2PCoincident( p1, p2, tag );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::FIXED_POSITION:
        {
            ANCHOR_PARAMS a = members.size() == 1 ? anchorParams( members[0] ) : ANCHOR_PARAMS();

            if( a.IsValid() )
            {
                fixedParams.insert( a.x );
                fixedParams.insert( a.y );
                groundedPositions.insert( a.x );
                groundedPositions.insert( a.y );
                mapped = true;   // enforced by omission from the unknowns, not a solver constraint
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::PERPENDICULAR:
        {
            GCS::Line l1, l2;

            if( members.size() == 2 && lineFor( members[0], l1 ) && lineFor( members[1], l2 ) )
            {
                m_gcs->addConstraintPerpendicular( l1, l2, tag );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::EQUAL_LENGTH:
        {
            GCS::Line l1, l2;

            if( members.size() == 2 && lineFor( members[0], l1 ) && lineFor( members[1], l2 ) )
            {
                m_gcs->addConstraintEqualLength( l1, l2, tag );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::POINT_ON_LINE:
        {
            ANCHOR_PARAMS p = members.size() == 2 ? anchorParams( members[0] ) : ANCHOR_PARAMS();
            GCS::Line     l;
            GCS::Circle   circ;
            GCS::Ellipse  ell;

            if( p.IsValid() && lineFor( members[1], l ) )
            {
                GCS::Point point = pointFor( p );
                m_gcs->addConstraintPointOnLine( point, l, tag );
                mapped = true;
            }
            else if( p.IsValid() && circleFor( members[1], circ ) )
            {
                // A circle or arc target keeps the point on its circumference.
                GCS::Point point = pointFor( p );
                m_gcs->addConstraintPointOnCircle( point, circ, tag );
                mapped = true;
            }
            else if( p.IsValid() && ellipseFor( members[1], ell ) )
            {
                GCS::Point point = pointFor( p );
                m_gcs->addConstraintPointOnEllipse( point, ell, tag );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::MIDPOINT:
        {
            ANCHOR_PARAMS p = members.size() == 2 ? anchorParams( members[0] ) : ANCHOR_PARAMS();
            GCS::Line     seg;

            // A midpoint constraint is the segment's endpoints being symmetric about the point.
            if( p.IsValid() && lineFor( members[1], seg ) )
            {
                GCS::Point mid = pointFor( p );
                m_gcs->addConstraintP2PSymmetric( seg.p1, seg.p2, mid, tag );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::COLLINEAR:
        {
            GCS::Line l1, l2;

            // Both endpoints of the second segment lie on the first's supporting line.
            if( members.size() == 2 && lineFor( members[0], l1 ) && lineFor( members[1], l2 ) )
            {
                m_gcs->addConstraintPointOnLine( l2.p1, l1, tag );
                m_gcs->addConstraintPointOnLine( l2.p2, l1, tag );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::SYMMETRIC:
        {
            ANCHOR_PARAMS a = members.size() == 3 ? anchorParams( members[0] ) : ANCHOR_PARAMS();
            ANCHOR_PARAMS b = members.size() == 3 ? anchorParams( members[1] ) : ANCHOR_PARAMS();
            GCS::Line     axis;

            if( a.IsValid() && b.IsValid() && lineFor( members[2], axis ) )
            {
                GCS::Point pa = pointFor( a );
                GCS::Point pb = pointFor( b );
                m_gcs->addConstraintP2PSymmetric( pa, pb, axis, tag );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::FIXED_LENGTH:
        {
            GCS::Line l;

            if( members.size() == 1 && constraint->HasValue() && lineFor( members[0], l ) )
            {
                int len = pushConstant( *constraint->GetValue() );
                m_gcs->addConstraintP2PDistance( l.p1, l.p2, &m_params[len], tag, constraint->IsDriving() );
                recordReferenceValue( constraint );

                if( constraint->IsDriving() )
                {
                    if( auto it = m_shapeVars.find( members[0].m_item ); it != m_shapeVars.end() )
                        it->second.fixedLengthParam = len;
                }

                mapped = true;
            }
            // Two point anchors fix the distance between them with no segment between so a driving
            // aligned dimension can drive its own endpoints and the geometry coincident with them
            else if( members.size() == 2 && constraint->HasValue() )
            {
                ANCHOR_PARAMS a = anchorParams( members[0] );
                ANCHOR_PARAMS b = anchorParams( members[1] );

                if( a.IsValid() && b.IsValid() )
                {
                    PCB_DIM_ORTHOGONAL* ortho = orthogonalDimensionForMembers( members );

                    if( ortho )
                    {
                        // An orthogonal dimension measures one axis so the driving length fixes that
                        // axis and matches updateGeometry sign convention keeping the current side
                        bool   horiz = ortho->GetOrientation() == PCB_DIM_ORTHOGONAL::DIR::HORIZONTAL;
                        int    aAxis = horiz ? a.x : a.y;
                        int    bAxis = horiz ? b.x : b.y;
                        double gap = m_params[bAxis] - m_params[aAxis];
                        double sign = gap >= 0.0 ? 1.0 : -1.0;
                        int    len = pushConstant( sign * *constraint->GetValue() );

                        m_gcs->addConstraintDifference( &m_params[aAxis], &m_params[bAxis],
                                                        &m_params[len], tag, constraint->IsDriving() );
                    }
                    else
                    {
                        GCS::Point pa = pointFor( a );
                        GCS::Point pb = pointFor( b );
                        int        len = pushConstant( *constraint->GetValue() );
                        m_gcs->addConstraintP2PDistance( pa, pb, &m_params[len], tag,
                                                         constraint->IsDriving() );
                    }

                    recordReferenceValue( constraint );
                    mapped = true;
                }
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::FIXED_RADIUS:
        {
            GCS::Circle c;

            if( members.size() == 1 && constraint->HasValue() && circleFor( members[0], c ) )
            {
                int rad = pushConstant( *constraint->GetValue() );
                m_gcs->addConstraintCircleRadius( c, &m_params[rad], tag, constraint->IsDriving() );
                recordReferenceValue( constraint );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::EQUAL_RADIUS:
        {
            GCS::Circle c1, c2;

            if( members.size() == 2 && circleFor( members[0], c1 ) && circleFor( members[1], c2 ) )
            {
                m_gcs->addConstraintEqualRadius( c1, c2, tag );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::CONCENTRIC:
        {
            // Any center-bearing shape can be concentric, ellipses included.
            auto centerOf = [&]( const CONSTRAINT_MEMBER& aMember, GCS::Point& aOut ) -> bool
            {
                GCS::Circle  c;
                GCS::Ellipse e;

                if( circleFor( aMember, c ) )
                {
                    aOut = c.center;
                    return true;
                }

                if( ellipseFor( aMember, e ) )
                {
                    aOut = e.center;
                    return true;
                }

                return false;
            };

            GCS::Point p1, p2;

            if( members.size() == 2 && centerOf( members[0], p1 ) && centerOf( members[1], p2 ) )
            {
                m_gcs->addConstraintP2PCoincident( p1, p2, tag );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::ANGULAR_DIMENSION:
        {
            GCS::Line l1, l2;

            if( members.size() == 2 && constraint->HasValue() && lineFor( members[0], l1 )
                    && lineFor( members[1], l2 ) && !isDegenerateLine( l1 ) && !isDegenerateLine( l2 ) )
            {
                int angle = pushParam( directedAngleForCorner( l1, l2, *constraint->GetValue() ) );
                fixedParams.insert( angle );
                m_gcs->addConstraintL2LAngle( l1, l2, &m_params[angle], tag, constraint->IsDriving() );
                recordReferenceValue( constraint );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::ARC_ANGLE:
        {
            auto vit = members.size() == 1 ? m_shapeVars.find( members[0].m_item ) : m_shapeVars.end();

            // A value outside (0, 360) is a degenerate sweep (from a corrupt file or the API); leave
            // it unmapped so it reads as errored rather than merging the endpoints.
            bool validSweep = constraint->HasValue() && *constraint->GetValue() > 0.0
                              && *constraint->GetValue() < 360.0;

            if( vit != m_shapeVars.end() && vit->second.kind == SHAPE_KIND::ARC && validSweep )
            {
                const SHAPE_VARS& vars = vit->second;
                double target = arcSweepTarget( m_params[vars.startAngle], m_params[vars.endAngle],
                                                *constraint->GetValue() );
                int    tgt = pushParam( target );
                fixedParams.insert( tgt );
                m_gcs->addConstraintDifference( &m_params[vars.startAngle], &m_params[vars.endAngle],
                                                &m_params[tgt], tag, constraint->IsDriving() );
                recordReferenceValue( constraint );
                mapped = true;
            }

            break;
        }

        case PCB_CONSTRAINT_TYPE::TANGENT:
        {
            if( members.size() != 2 )
                break;

            GCS::Line    l;
            GCS::Circle  c1, c2;
            GCS::Ellipse ell;

            // The members may come in either order.
            int lineIdx = lineFor( members[0], l ) ? 0 : ( lineFor( members[1], l ) ? 1 : -1 );

            if( lineIdx >= 0 )
            {
                const CONSTRAINT_MEMBER& other = members[lineIdx == 0 ? 1 : 0];

                if( circleFor( other, c1 ) )
                {
                    // Keep the circle on the side of the line it is on now.
                    double dx = *l.p2.x - *l.p1.x;
                    double dy = *l.p2.y - *l.p1.y;
                    double cross = dx * ( *c1.center.y - *l.p1.y ) - dy * ( *c1.center.x - *l.p1.x );

                    m_gcs->addConstraintTangent( l, c1, cross > 0.0, tag );
                    mapped = true;
                }
                else if( ellipseFor( other, ell ) )
                {
                    m_gcs->addConstraintTangent( l, ell, tag );
                    mapped = true;
                }
            }
            else if( circleFor( members[0], c1 ) && circleFor( members[1], c2 ) )
            {
                m_gcs->addConstraintTangent( c1, c2, tag );
                mapped = true;
            }

            break;
        }

        default:
            break;   // UNDEFINED and point-anchored families handled elsewhere
        }

        // An unmappable constraint (wrong member count/kind for its type) is skipped so it cannot
        // disable solving for the whole connected cluster; the remaining constraints still solve.
        // It is recorded so the caller can flag it as errored rather than dropping it silently.
        if( !mapped )
        {
            m_unmapped.push_back( constraint->m_Uuid );
            continue;
        }

        // A fixed position is enforced by grounding, not by a solver constraint
        if( constraint->GetConstraintType() != PCB_CONSTRAINT_TYPE::FIXED_POSITION )
            m_tagToConstraint[tag] = constraint->m_Uuid;

        if( !constraint->IsDriving() )
            m_nonDrivingTags.insert( tag );

        for( const CONSTRAINT_MEMBER& member : constraint->GetMembers() )
            m_tagMembers[tag].push_back( member.m_item );

        // Remember shapes a direction or angle constraint could shrink to a point so the stabilize
        // solve length-holds just those and leaves dragged-along neighbours free to grow
        switch( constraint->GetConstraintType() )
        {
        case PCB_CONSTRAINT_TYPE::HORIZONTAL:
        case PCB_CONSTRAINT_TYPE::VERTICAL:

            // The two-point form aligns loose anchors not the owning segments lengths so only the
            // whole-segment form marks its member for the length-hold stabilization
            if( constraint->GetMembers().size() != 1 )
                break;

            [[fallthrough]];

        case PCB_CONSTRAINT_TYPE::PARALLEL:
        case PCB_CONSTRAINT_TYPE::PERPENDICULAR:
        case PCB_CONSTRAINT_TYPE::COLLINEAR:
        case PCB_CONSTRAINT_TYPE::ANGULAR_DIMENSION:
        case PCB_CONSTRAINT_TYPE::ARC_ANGLE:
            for( const CONSTRAINT_MEMBER& member : constraint->GetMembers() )
                m_angleConstrainedShapes.insert( member.m_item );

            break;

        default:
            break;
        }

        tag++;
    }

    // Reserve the hold tags just past the mapped constraints, so they can never collide with a
    // real constraint's tag however large the cluster grows.
    m_lengthHoldTag = tag;
    m_resizeRadiusTag = tag + 1;

    // Ground each dimension endpoint no mapped constraint bound, so an attached dimension adds zero
    // free DOF and only its bound point can move (through the shape it is coincident with).  A locked
    // dimension is grounded whole, like a locked shape.
    std::set<KIID> unmappedConstraints( m_unmapped.begin(), m_unmapped.end() );
    std::set<int>  referencedDimParams;

    for( PCB_CONSTRAINT* constraint : aConstraints )
    {
        if( unmappedConstraints.contains( constraint->m_Uuid ) )
            continue;   // an unmapped constraint enforces nothing, so it references no param

        for( const CONSTRAINT_MEMBER& member : constraint->GetMembers() )
        {
            auto it = m_shapeVars.find( member.m_item );

            if( it != m_shapeVars.end() && it->second.kind == SHAPE_KIND::POINT_PAIR )
            {
                if( ANCHOR_PARAMS anchor = anchorParams( member ); anchor.IsValid() )
                    referencedDimParams.insert( anchor.x );
            }
        }
    }

    for( const auto& [kiid, vars] : m_shapeVars )
    {
        // A rigid footprint's dimension travels with the footprint instead of staying grounded
        if( vars.kind != SHAPE_KIND::POINT_PAIR || m_rigidMembers.contains( kiid ) )
            continue;

        // A caller-pinned dimension is frozen whole like a locked one, so a moved dimension drives
        // the shapes bound to it instead of being pulled back onto them
        bool locked = ConstraintItemIsLocked( vars.dimension )
                      || ( aFixedShapes && aFixedShapes->contains( kiid ) );

        for( int pointX : { vars.startX, vars.endX } )
        {
            if( pointX >= 0 && ( locked || !referencedDimParams.contains( pointX ) ) )
            {
                fixedParams.insert( pointX );
                fixedParams.insert( pointX + 1 );
            }
        }
    }

    // Everything not grounded or held as a driving constant is an unknown the solver may move.
    GCS::VEC_pD unknowns;

    for( int i = 0; i < static_cast<int>( m_params.size() ); ++i )
    {
        if( !fixedParams.contains( i ) )
            unknowns.push_back( &m_params[i] );
    }

    m_fixedParams = fixedParams;
    m_groundedPositionParams = groundedPositions;
    m_gcs->declareUnknowns( unknowns );
    m_gcs->initSolution();
    m_gcs->maxIter = MAX_SOLVE_ITERATIONS;

    m_dragTargetX = pushParam( 0.0 );
    m_dragTargetY = pushParam( 0.0 );
    m_coDragTargetX = pushParam( 0.0 );
    m_coDragTargetY = pushParam( 0.0 );

    m_built = true;
    return true;
}


BOARD_ITEM* BOARD_CONSTRAINT_ADAPTER::itemOf( const SHAPE_VARS& aVars )
{
    if( aVars.shape )
        return aVars.shape;

    if( aVars.dimension )
        return aVars.dimension;

    return aVars.pad;
}


void BOARD_CONSTRAINT_ADAPTER::coupleRigidFootprints( const std::set<FOOTPRINT*>& aFootprints,
                                                      const std::set<KIID>* aFixedShapes, std::set<int>& aFixed )
{
    for( FOOTPRINT* footprint : aFootprints )
    {
        std::set<KIID> children;
        bool           frozen = false;

        for( const auto& [kiid, vars] : m_shapeVars )
        {
            BOARD_ITEM* item = itemOf( vars );

            if( boardFootprintOf( item ) != footprint )
                continue;

            children.insert( kiid );
            frozen |= ConstraintItemIsLocked( item ) || ( aFixedShapes && aFixedShapes->contains( kiid ) );
        }

        m_rigidMembers.insert( children.begin(), children.end() );

        RIGID_STATE state = collectRigidState( children );

        // Translation alone can never resize a child
        for( const RIGID_RADIUS_HOLD& hold : state.radii )
            aFixed.insert( hold.radius );

        if( frozen )
        {
            for( int pointX : state.points )
            {
                aFixed.insert( pointX );
                aFixed.insert( pointX + 1 );
            }

            continue;
        }

        RIGID_FOOTPRINT body;
        body.footprint = footprint;
        body.buildPosition = footprint->GetPosition();
        body.translationX = pushParam( 0.0 );
        pushParam( 0.0 );

        for( int pointX : state.points )
        {
            for( int axis : { 0, 1 } )
            {
                int origin = pushParam( m_params[pointX + axis] );
                aFixed.insert( origin );
                m_gcs->addConstraintDifference( &m_params[origin], &m_params[pointX + axis],
                                                &m_params[body.translationX + axis] );
            }
        }

        m_rigidFootprints.push_back( body );
    }
}


bool BOARD_CONSTRAINT_ADAPTER::Solve( bool aStabilize )
{
    if( !m_built )
        return false;

    beginTemporaryParameters();

    // A hard hold here (no drag pin) so a contradiction cannot hide by collapsing a segment or arc.
    if( aStabilize )
    {
        holdFreeSegmentLengths( m_lengthHoldTag, m_angleConstrainedShapes );
        holdFreeArcRadii( m_lengthHoldTag, m_angleConstrainedShapes );
    }

    // With no shape singled out as edited hold every shape where it sits for a minimal-movement solve
    // these soft pins live in the null space of the hard constraints so the diagnosis stays untouched
    pinUneditedShapes( {}, GCS::DefaultTemporaryConstraint );

    m_gcs->initSolution();
    int ret = m_gcs->solve();
    m_gcs->applySolution();

    bool solved = solveSucceeded( ret );

    m_gcs->clearByTag( GCS::DefaultTemporaryConstraint );

    if( aStabilize )
        m_gcs->clearByTag( m_lengthHoldTag );

    return solved;
}


bool BOARD_CONSTRAINT_ADAPTER::SolveAfterResize( const KIID& aResizedShape )
{
    if( !m_built )
        return false;

    beginTemporaryParameters();

    for( const auto& [kiid, vars] : m_shapeVars )
    {
        // Preserve every curve's free radius while re-solving the resized cluster.  This covers
        // ellipses too; their focus-to-center offset params are fixed at Build, so pinning the
        // minor radius pins the whole shape (focal distance and rotation cannot drift).
        if( vars.radius < 0 )
            continue;

        int         target = temporaryParam( m_params[vars.radius] );
        GCS::Circle c;
        c.center = GCS::Point{ &m_params[vars.startX], &m_params[vars.startX + 1] };
        c.rad = &m_params[vars.radius];

        if( kiid == aResizedShape )
        {
            // The user set this radius, so hold it hard. Pin the centre yielding so the shape moves
            // only if a locked neighbour leaves no other way to stay tangent.
            m_gcs->addConstraintCircleRadius( c, &m_params[target], m_resizeRadiusTag, true );

            int cx = temporaryParam( m_params[vars.startX] );
            int cy = temporaryParam( m_params[vars.startX + 1] );
            m_gcs->addConstraintCoordinateX( c.center, &m_params[cx], GCS::DefaultTemporaryConstraint );
            m_gcs->addConstraintCoordinateY( c.center, &m_params[cy], GCS::DefaultTemporaryConstraint );
        }
        else
        {
            // Neighbours keep their size unless a real radius constraint says otherwise.
            m_gcs->addConstraintCircleRadius( c, &m_params[target], GCS::DefaultTemporaryConstraint );
        }
    }

    // Hold every neighbour where it sits so a resize translates only the shapes a constraint forces
    // the resized shape's own centre is pinned above so exclude it here
    pinUneditedShapes( { aResizedShape }, GCS::DefaultTemporaryConstraint );

    // The radius loop above holds nothing of a polygon so a resized polygon needs its own
    // minimal-movement vertex pins here
    holdPolygonVertices( { aResizedShape }, GCS::DefaultTemporaryConstraint );

    m_gcs->initSolution();
    int ret = m_gcs->solve();
    m_gcs->applySolution();

    bool solved = solveSucceeded( ret );

    m_gcs->clearByTag( GCS::DefaultTemporaryConstraint );
    m_gcs->clearByTag( m_resizeRadiusTag );

    return solved;
}


bool BOARD_CONSTRAINT_ADAPTER::Solve( const CONSTRAINT_MEMBER& aDragged, const VECTOR2I& aCursor, bool aStabilize,
                                      const std::set<KIID>&                                        aEdited,
                                      const std::optional<std::pair<CONSTRAINT_MEMBER, VECTOR2I>>& aCoDragged,
                                      bool                                                         aHoldDraggedRigid )
{
    if( !m_built )
        return false;

    beginTemporaryParameters();

    ANCHOR_PARAMS params = anchorParams( aDragged );

    if( !params.IsValid() )
        return false;

    // Reuse fixed backing slots for the cursor target so repeated drag solves (warm-started from
    // the previous solution still in m_params) never grow the backing store.
    double targetX = normalizeX( aCursor.x );
    double targetY = normalizeY( aCursor.y );

    // For an arc endpoint, project the target onto the arc's current circle so the cursor pin agrees
    // with the centre + radius holds pinDraggedShapeRest adds, regardless of whether the caller
    // already projected.  Without this an off-circle target and the holds fight and the arc drifts.
    if( auto it = m_shapeVars.find( aDragged.m_item );
        !aStabilize && it != m_shapeVars.end() && it->second.kind == SHAPE_KIND::ARC
        && ( aDragged.m_anchor == CONSTRAINT_ANCHOR::START || aDragged.m_anchor == CONSTRAINT_ANCHOR::END ) )
    {
        const SHAPE_VARS& vars = it->second;
        double            dx = targetX - m_params[vars.startX];
        double            dy = targetY - m_params[vars.startX + 1];
        double            len = std::hypot( dx, dy );

        if( len > 1e-9 )
        {
            double radius = m_params[vars.radius];
            targetX = m_params[vars.startX] + dx * radius / len;
            targetY = m_params[vars.startX + 1] + dy * radius / len;
        }
    }

    if( auto it = m_shapeVars.find( aDragged.m_item );
        !aStabilize && it != m_shapeVars.end() && it->second.kind == SHAPE_KIND::SEGMENT
        && it->second.fixedLengthParam >= 0
        && ( aDragged.m_anchor == CONSTRAINT_ANCHOR::START || aDragged.m_anchor == CONSTRAINT_ANCHOR::END ) )
    {
        const SHAPE_VARS& vars = it->second;
        int               farX = aDragged.m_anchor == CONSTRAINT_ANCHOR::START ? vars.endX : vars.startX;
        double            segLen = m_params[vars.fixedLengthParam];
        double            dx = targetX - m_params[farX];
        double            dy = targetY - m_params[farX + 1];
        double            len = std::hypot( dx, dy );

        if( len > 1e-9 && segLen > 1e-9 )
        {
            targetX = m_params[farX] + dx * segLen / len;
            targetY = m_params[farX + 1] + dy * segLen / len;
        }
    }

    m_params[m_dragTargetX] = targetX;
    m_params[m_dragTargetY] = targetY;

    GCS::Point anchor = GCS::Point{ &m_params[params.x], &m_params[params.y] };

    // A temporary negatively tagged pin yields to the real constraints when over-constrained and
    // keeps the default weight far above the stay-put pins so a hard-linked neighbour follows it
    m_gcs->addConstraintCoordinateX( anchor, &m_params[m_dragTargetX], GCS::DefaultTemporaryConstraint );
    m_gcs->addConstraintCoordinateY( anchor, &m_params[m_dragTargetY], GCS::DefaultTemporaryConstraint );

    // The co-dragged anchor gets a plain pin at the same weight since only polygon edge drags carry
    // one the rest-hold exclusion below shares the same validity check so it is never left unheld
    const CONSTRAINT_MEMBER* coDragged = nullptr;

    if( aCoDragged )
    {
        ANCHOR_PARAMS coParams = anchorParams( aCoDragged->first );

        if( coParams.IsValid() )
        {
            coDragged = &aCoDragged->first;

            m_params[m_coDragTargetX] = normalizeX( aCoDragged->second.x );
            m_params[m_coDragTargetY] = normalizeY( aCoDragged->second.y );

            GCS::Point coAnchor = GCS::Point{ &m_params[coParams.x], &m_params[coParams.y] };

            m_gcs->addConstraintCoordinateX( coAnchor, &m_params[m_coDragTargetX], GCS::DefaultTemporaryConstraint );
            m_gcs->addConstraintCoordinateY( coAnchor, &m_params[m_coDragTargetY], GCS::DefaultTemporaryConstraint );
        }
    }

    // Only while live-dragging one handle.  The settle/apply paths (aStabilize) instead let the
    // pinned shape's rest move to meet a newly applied relation, e.g. a fixed-length shrink.
    if( !aStabilize )
        pinDraggedShapeRest( aDragged, GCS::DefaultTemporaryConstraint, coDragged );

    // Protect only shapes a direction or angle constraint could collapse a merely dragged-along
    // neighbour keeps its own stay-put pins instead
    if( aStabilize )
    {
        holdFreeSegmentLengths( GCS::DefaultTemporaryConstraint, m_angleConstrainedShapes );
        holdFreeArcRadii( GCS::DefaultTemporaryConstraint, m_angleConstrainedShapes );

        if( aHoldDraggedRigid )
            holdShapesRigid( GCS::DefaultTemporaryConstraint, { aDragged.m_item } );
    }

    // Hold every other cluster shape where it sits so only edited shapes and whatever a hard
    // constraint forces actually move every genuinely edited shape is excluded here
    std::set<KIID> editedShapes = aEdited;
    editedShapes.insert( aDragged.m_item );

    if( coDragged )
        editedShapes.insert( coDragged->m_item );

    pinUneditedShapes( editedShapes, GCS::DefaultTemporaryConstraint );

    // An edited polygon is excluded above but its unbound vertices still need minimal-movement pins
    // a live-dragged polygon is left out too since pinDraggedShapeRest already holds its other vertices
    std::set<KIID> heldPolygons = editedShapes;

    if( !aStabilize )
        heldPolygons.erase( aDragged.m_item );

    holdPolygonVertices( heldPolygons, GCS::DefaultTemporaryConstraint );

    m_gcs->initSolution();
    int ret = m_gcs->solve();
    m_gcs->applySolution();

    bool solved = solveSucceeded( ret );

    m_gcs->clearByTag( GCS::DefaultTemporaryConstraint );

    return solved;
}


bool BOARD_CONSTRAINT_ADAPTER::addSnapRelations( const ANCHOR_PARAMS&               aAnchor,
                                                 const std::vector<SNAP_CANDIDATE>& aCandidates,
                                                 const VECTOR2I&                    aOffset )
{
    GCS::Point anchor{ &m_params[aAnchor.x], &m_params[aAnchor.y] };
    bool       addedRelation = false;

    const auto addCoordinateX = [&]( double aCoordinate )
    {
        int target = temporaryParam( normalizeX( KiROUND( aCoordinate ) + aOffset.x ) );
        m_gcs->addConstraintCoordinateX( anchor, &m_params[target], GCS::DefaultTemporaryConstraint );
        addedRelation = true;
    };
    const auto addCoordinateY = [&]( double aCoordinate )
    {
        int target = temporaryParam( normalizeY( KiROUND( aCoordinate ) + aOffset.y ) );
        m_gcs->addConstraintCoordinateY( anchor, &m_params[target], GCS::DefaultTemporaryConstraint );
        addedRelation = true;
    };
    const auto addLine = [&]( const SNAP_CANDIDATE& aCandidate )
    {
        if( aCandidate.direction.SquaredEuclideanNorm() <= 1e-12 )
            return;

        VECTOR2D  direction = aCandidate.direction * ( 1000000.0 / aCandidate.direction.EuclideanNorm() );
        VECTOR2D  origin = aCandidate.origin + VECTOR2D( aOffset );
        int       x1 = temporaryParam( normalizeX( KiROUND( origin.x ) ) );
        int       y1 = temporaryParam( normalizeY( KiROUND( origin.y ) ) );
        int       x2 = temporaryParam( normalizeX( KiROUND( origin.x + direction.x ) ) );
        int       y2 = temporaryParam( normalizeY( KiROUND( origin.y + direction.y ) ) );
        GCS::Line line;
        line.p1 = GCS::Point{ &m_params[x1], &m_params[y1] };
        line.p2 = GCS::Point{ &m_params[x2], &m_params[y2] };
        m_gcs->addConstraintPointOnLine( anchor, line, GCS::DefaultTemporaryConstraint );
        addedRelation = true;
    };

    for( const SNAP_CANDIDATE& candidate : aCandidates )
    {
        switch( candidate.relation )
        {
        case SNAP_RELATION::COINCIDENCE:
        case SNAP_RELATION::TANGENT:
        case SNAP_RELATION::NORMAL:
            addCoordinateX( candidate.origin.x );
            addCoordinateY( candidate.origin.y );
            break;

        case SNAP_RELATION::X_COORDINATE:
        case SNAP_RELATION::GRID_X: addCoordinateX( candidate.origin.x ); break;

        case SNAP_RELATION::Y_COORDINATE:
        case SNAP_RELATION::GRID_Y: addCoordinateY( candidate.origin.y ); break;

        case SNAP_RELATION::BBOX_ALIGNMENT:
        case SNAP_RELATION::BBOX_EQUAL_GAP:
            if( candidate.direction.x != 0.0 )
                addCoordinateX( candidate.origin.x );
            else if( candidate.direction.y != 0.0 )
                addCoordinateY( candidate.origin.y );

            break;

        case SNAP_RELATION::POINT_ON_LINE:
        case SNAP_RELATION::POINT_ON_RAY:
        case SNAP_RELATION::POINT_ON_SEGMENT:
        case SNAP_RELATION::ANGLE: addLine( candidate ); break;

        case SNAP_RELATION::POINT_ON_CIRCLE:
        case SNAP_RELATION::POINT_ON_ARC:
        {
            if( !candidate.manifold )
                break;

            VECTOR2I center;
            int      radius = 0;

            if( const CIRCLE* circle = std::get_if<CIRCLE>( &*candidate.manifold ) )
            {
                center = circle->Center;
                radius = circle->Radius;
            }
            else if( const SHAPE_ARC* arc = std::get_if<SHAPE_ARC>( &*candidate.manifold ) )
            {
                center = arc->GetCenter();
                radius = arc->GetRadius();
            }
            else
            {
                break;
            }

            center += aOffset;
            int         centerX = temporaryParam( normalizeX( center.x ) );
            int         centerY = temporaryParam( normalizeY( center.y ) );
            int         radiusParam = temporaryParam( radius * m_invScale );
            GCS::Circle circle;
            circle.center = GCS::Point{ &m_params[centerX], &m_params[centerY] };
            circle.rad = &m_params[radiusParam];
            m_gcs->addConstraintPointOnCircle( anchor, circle, GCS::DefaultTemporaryConstraint );
            addedRelation = true;
            break;
        }
        }
    }

    return addedRelation;
}


BOARD_CONSTRAINT_ADAPTER::RIGID_STATE
BOARD_CONSTRAINT_ADAPTER::collectRigidState( const std::set<KIID>& aEditedShapes ) const
{
    RIGID_STATE state;

    const auto addPoint = [&]( int aPointX )
    {
        if( aPointX >= 0 )
            state.points.insert( aPointX );
    };

    for( const KIID& id : aEditedShapes )
    {
        auto it = m_shapeVars.find( id );

        if( it == m_shapeVars.end() )
            continue;

        const SHAPE_VARS& vars = it->second;

        switch( vars.kind )
        {
        case SHAPE_KIND::SEGMENT:
        case SHAPE_KIND::RECTANGLE:
        case SHAPE_KIND::BEZIER:
        case SHAPE_KIND::POINT_PAIR:
            addPoint( vars.startX );
            addPoint( vars.endX );
            break;

        case SHAPE_KIND::CIRCLE:
            addPoint( vars.startX );
            state.radii.push_back( { vars.startX, vars.radius } );
            break;

        case SHAPE_KIND::ELLIPSE:
            addPoint( vars.startX );
            addPoint( vars.focusX );
            state.radii.push_back( { vars.startX, vars.radius } );
            break;

        case SHAPE_KIND::ARC:
            addPoint( vars.startX );
            addPoint( vars.arcStartX );
            addPoint( vars.arcEndX );
            state.radii.push_back( { vars.startX, vars.radius } );
            break;

        case SHAPE_KIND::ELLIPSE_ARC:
            addPoint( vars.startX );
            addPoint( vars.focusX );
            addPoint( vars.arcStartX );
            addPoint( vars.arcEndX );
            state.radii.push_back( { vars.startX, vars.radius } );
            break;

        case SHAPE_KIND::POLYGON:
            for( int i = 0; i < vars.vertexCount; ++i )
                addPoint( vars.startX + 2 * i );

            break;

        case SHAPE_KIND::PAD_CENTER:
            addPoint( vars.startX );
            break;
        }
    }

    return state;
}


void BOARD_CONSTRAINT_ADAPTER::holdRigidRadii( const std::vector<RIGID_RADIUS_HOLD>& aRadii, int aTag )
{
    for( const RIGID_RADIUS_HOLD& hold : aRadii )
    {
        int         target = temporaryParam( m_params[hold.radius] );
        GCS::Circle circle;
        circle.center = GCS::Point{ &m_params[hold.centerX], &m_params[hold.centerX + 1] };
        circle.rad = &m_params[hold.radius];
        m_gcs->addConstraintCircleRadius( circle, &m_params[target], aTag );
    }
}


bool BOARD_CONSTRAINT_ADAPTER::SolveSnapRelations( const CONSTRAINT_MEMBER&           aDragged,
                                                   const std::vector<SNAP_CANDIDATE>& aCandidates,
                                                   const VECTOR2I&                    aCursor )
{
    if( !m_built )
        return false;

    ANCHOR_PARAMS params = anchorParams( aDragged );

    if( !params.IsValid() )
        return false;

    beginTemporaryParameters();

    if( !addSnapRelations( params, aCandidates, {} ) )
        return false;

    GCS::Point anchor{ &m_params[params.x], &m_params[params.y] };

    int cursorX = temporaryParam( normalizeX( aCursor.x ) );
    int cursorY = temporaryParam( normalizeY( aCursor.y ) );
    int xPin = m_gcs->addConstraintCoordinateX( anchor, &m_params[cursorX], GCS::DefaultTemporaryConstraint );
    int yPin = m_gcs->addConstraintCoordinateY( anchor, &m_params[cursorY], GCS::DefaultTemporaryConstraint );
    m_gcs->rescaleConstraint( xPin, CURSOR_WEIGHT );
    m_gcs->rescaleConstraint( yPin, CURSOR_WEIGHT );

    pinDraggedShapeRest( aDragged, GCS::DefaultTemporaryConstraint );
    pinUneditedShapes( { aDragged.m_item }, GCS::DefaultTemporaryConstraint );

    m_gcs->initSolution();
    int ret = m_gcs->solve();
    m_gcs->applySolution();
    bool solved = solveSucceeded( ret );

    m_gcs->clearByTag( GCS::DefaultTemporaryConstraint );
    return solved;
}


bool BOARD_CONSTRAINT_ADAPTER::TravelsWhole( const std::set<KIID>& aEditedShapes ) const
{
    return std::ranges::all_of( m_shapeVars,
                                [&]( const auto& aEntry )
                                {
                                    return aEditedShapes.contains( aEntry.first )
                                           && !ConstraintItemIsLocked( aEntry.second.shape )
                                           && !ConstraintItemIsLocked( aEntry.second.dimension );
                                } );
}


bool BOARD_CONSTRAINT_ADAPTER::SolveRigidTranslation( const std::set<KIID>& aEditedShapes,
                                                      const VECTOR2I&       aTranslation )
{
    if( !m_built || aEditedShapes.empty() )
        return false;

    RIGID_STATE state = collectRigidState( aEditedShapes );

    if( state.points.empty() )
        return false;

    const bool movesGroundedPoint =
            std::ranges::any_of( state.points,
                                 [&]( int aPointX )
                                 {
                                     return m_fixedParams.contains( aPointX ) || m_fixedParams.contains( aPointX + 1 );
                                 } );

    // A pinned or locked coordinate cannot travel
    if( movesGroundedPoint && aTranslation != VECTOR2I() )
        return false;

    const double            dx = aTranslation.x * m_invScale;
    const double            dy = aTranslation.y * m_invScale;
    std::map<int, VECTOR2I> exactTargets;

    for( int pointX : state.points )
    {
        m_params[pointX] += dx;
        m_params[pointX + 1] += dy;
        exactTargets.emplace( pointX, VECTOR2I( KiROUND( denormalizeX( m_params[pointX] ) ),
                                                KiROUND( denormalizeY( m_params[pointX + 1] ) ) ) );
    }

    // Moving every shape a constraint touches cannot change what it measures
    if( TravelsWhole( aEditedShapes ) )
        return true;

    beginTemporaryParameters();

    for( int pointX : state.points )
        softPinPoint( pointX, GCS::DefaultTemporaryConstraint );

    holdRigidRadii( state.radii, GCS::DefaultTemporaryConstraint );

    pinUneditedShapes( aEditedShapes, GCS::DefaultTemporaryConstraint );
    m_gcs->initSolution();
    int ret = m_gcs->solve();
    m_gcs->applySolution();
    bool solved = solveSucceeded( ret );

    for( const auto& [pointX, target] : exactTargets )
    {
        VECTOR2I resolved( KiROUND( denormalizeX( m_params[pointX] ) ),
                           KiROUND( denormalizeY( m_params[pointX + 1] ) ) );
        solved = solved && resolved == target;
    }

    m_gcs->clearByTag( GCS::DefaultTemporaryConstraint );
    return solved && QuantizedRelationsSatisfied();
}


CONSTRAINT_BLOCK_RESULT
BOARD_CONSTRAINT_ADAPTER::SolveBlockEdit( const std::vector<std::pair<CONSTRAINT_MEMBER, VECTOR2I>>& aPinnedAnchors,
                                          const std::set<KIID>& aTranslatedShapes, const VECTOR2I& aTranslation )
{
    if( !m_built )
        return CONSTRAINT_BLOCK_RESULT::NOT_MODELED;

    // The held coordinates and their IU targets, keyed by parameter index so a coordinate
    // two anchors name is held once. The axes are kept apart because a rectangle corner
    // shares one stored corner's x with the other's y.
    std::map<int, int> targetsX;
    std::map<int, int> targetsY;

    const RIGID_STATE carried = collectRigidState( aTranslatedShapes );

    // A shape travelling whole cannot carry a point the user pinned, the same refusal
    // SolveRigidTranslation makes. A locked shape is different and stays placeable, since
    // the caller has already put it where the user asked
    const bool carriesGroundedPoint = std::ranges::any_of(
            carried.points,
            [&]( int aPointX )
            {
                return m_groundedPositionParams.contains( aPointX ) || m_groundedPositionParams.contains( aPointX + 1 );
            } );

    if( carriesGroundedPoint && aTranslation != VECTOR2I() )
        return CONSTRAINT_BLOCK_RESULT::REFUSED;

    for( int pointX : carried.points )
    {
        targetsX[pointX] = KiROUND( denormalizeX( m_params[pointX] ) ) + aTranslation.x;
        targetsY[pointX + 1] = KiROUND( denormalizeY( m_params[pointX + 1] ) ) + aTranslation.y;
    }

    // Whether the user picked a point this cluster nails down. The solve still has to run in
    // that case, with nothing commanded, so the point is put back where the constraint says
    bool groundedAnchorPicked = false;

    for( const auto& [member, target] : aPinnedAnchors )
    {
        // An anchor this cluster does not cover, say a corner of a polygon the solver cannot
        // model, is skipped so the rest of the block still solves
        if( ANCHOR_PARAMS anchor = anchorParams( member ); anchor.IsValid() )
        {
            // A FIXED_POSITION constraint grounds this point. The caller has already written
            // the cursor into the item, so commanding it here would hold the violation and
            // then report it solved, because the check below reads back what was just written
            // A rectangle corner shares each axis with a different neighbour, so check them apart
            if( m_groundedPositionParams.contains( anchor.x ) )
                groundedAnchorPicked = true;
            else
                targetsX[anchor.x] = target.x;

            if( m_groundedPositionParams.contains( anchor.y ) )
                groundedAnchorPicked = true;
            else
                targetsY[anchor.y] = target.y;
        }
    }

    if( targetsX.empty() && targetsY.empty() && !groundedAnchorPicked )
        return CONSTRAINT_BLOCK_RESULT::NOT_MODELED;

    beginTemporaryParameters();

    std::set<int> commanded;

    for( const auto& [param, target] : targetsX )
    {
        m_params[param] = normalizeX( target );
        commanded.insert( param );
    }

    for( const auto& [param, target] : targetsY )
    {
        m_params[param] = normalizeY( target );
        commanded.insert( param );
    }

    // The anchors keep the default weight, far above the stay-put tier, and the whole
    // temporary subsystem is minimized inside the null space of the real constraints. A
    // constraint therefore always wins, and a contradiction turns up as an unreachable
    // target in the check below
    for( int param : commanded )
        softPinCoordinate( param, GCS::DefaultTemporaryConstraint );

    pinUncommandedCoordinates( commanded, GCS::DefaultTemporaryConstraint );

    m_gcs->initSolution();
    int ret = m_gcs->solve();
    m_gcs->applySolution();

    bool solved = solveSucceeded( ret );

    for( const auto& [param, target] : targetsX )
        solved = solved && KiROUND( denormalizeX( m_params[param] ) ) == target;

    for( const auto& [param, target] : targetsY )
        solved = solved && KiROUND( denormalizeY( m_params[param] ) ) == target;

    m_gcs->clearByTag( GCS::DefaultTemporaryConstraint );

    return solved ? CONSTRAINT_BLOCK_RESULT::SOLVED : CONSTRAINT_BLOCK_RESULT::REFUSED;
}


bool BOARD_CONSTRAINT_ADAPTER::SolveRigidSnapRelations( const std::set<KIID>& aEditedShapes, const VECTOR2I& aReference,
                                                        const std::vector<SNAP_CANDIDATE>& aCandidates,
                                                        const VECTOR2I& aCursor, VECTOR2I& aResolvedCursor )
{
    if( !m_built || aEditedShapes.empty() )
        return false;

    RIGID_STATE state = collectRigidState( aEditedShapes );

    if( state.points.empty() )
        return false;

    beginTemporaryParameters();
    const int               anchorX = *state.points.begin();
    const VECTOR2I          anchorAtBaseline( KiROUND( denormalizeX( m_params[anchorX] ) ),
                                              KiROUND( denormalizeY( m_params[anchorX + 1] ) ) );
    const VECTOR2I          cursorToAnchor = anchorAtBaseline - aReference;
    std::map<int, VECTOR2I> baselinePoints;

    for( int pointX : state.points )
    {
        baselinePoints.emplace( pointX, VECTOR2I( KiROUND( denormalizeX( m_params[pointX] ) ),
                                                  KiROUND( denormalizeY( m_params[pointX + 1] ) ) ) );

        if( pointX == anchorX )
            continue;

        int offsetX = temporaryParam( m_params[pointX] - m_params[anchorX] );
        int offsetY = temporaryParam( m_params[pointX + 1] - m_params[anchorX + 1] );
        m_gcs->addConstraintDifference( &m_params[anchorX], &m_params[pointX], &m_params[offsetX],
                                        GCS::DefaultTemporaryConstraint );
        m_gcs->addConstraintDifference( &m_params[anchorX + 1], &m_params[pointX + 1], &m_params[offsetY],
                                        GCS::DefaultTemporaryConstraint );
    }

    bool addedRelation = addSnapRelations( { anchorX, anchorX + 1 }, aCandidates, cursorToAnchor );
    holdRigidRadii( state.radii, GCS::DefaultTemporaryConstraint );

    GCS::Point anchor{ &m_params[anchorX], &m_params[anchorX + 1] };
    int        cursorX = temporaryParam( normalizeX( aCursor.x + cursorToAnchor.x ) );
    int        cursorY = temporaryParam( normalizeY( aCursor.y + cursorToAnchor.y ) );
    int        xPin = m_gcs->addConstraintCoordinateX( anchor, &m_params[cursorX], GCS::DefaultTemporaryConstraint );
    int        yPin = m_gcs->addConstraintCoordinateY( anchor, &m_params[cursorY], GCS::DefaultTemporaryConstraint );
    m_gcs->rescaleConstraint( xPin, CURSOR_WEIGHT );
    m_gcs->rescaleConstraint( yPin, CURSOR_WEIGHT );
    pinUneditedShapes( aEditedShapes, GCS::DefaultTemporaryConstraint );
    m_gcs->initSolution();
    int ret = m_gcs->solve();
    m_gcs->applySolution();
    bool solved = solveSucceeded( ret ) && ( addedRelation || aCandidates.empty() );

    VECTOR2I resolvedAnchor( KiROUND( denormalizeX( m_params[anchorX] ) ),
                             KiROUND( denormalizeY( m_params[anchorX + 1] ) ) );
    aResolvedCursor = resolvedAnchor - cursorToAnchor;
    VECTOR2I translation = aResolvedCursor - aReference;

    for( const auto& [pointX, baseline] : baselinePoints )
    {
        VECTOR2I resolved( KiROUND( denormalizeX( m_params[pointX] ) ),
                           KiROUND( denormalizeY( m_params[pointX + 1] ) ) );
        solved = solved && resolved == baseline + translation;
    }

    m_gcs->clearByTag( GCS::DefaultTemporaryConstraint );

    if( !solved || !QuantizedRelationsSatisfied() )
        return false;

    SNAP_SOURCE_CONTEXT verifyContext;
    verifyContext.sourcePoint = aResolvedCursor;
    SNAP_RESOLVER verify;

    for( const SNAP_CANDIDATE& candidate : aCandidates )
        verify.AddCandidate( candidate );

    SNAP_RESULT verified = verify.Resolve( verifyContext );

    for( const SNAP_CANDIDATE& candidate : aCandidates )
    {
        if( !verified.Accepted( candidate.id ) )
            return false;
    }

    return verified.position == aResolvedCursor;
}


std::optional<VECTOR2I> BOARD_CONSTRAINT_ADAPTER::AnchorPosition( const CONSTRAINT_MEMBER& aMember ) const
{
    ANCHOR_PARAMS params = anchorParams( aMember );

    if( !params.IsValid() )
        return std::nullopt;

    return VECTOR2I( KiROUND( denormalizeX( m_params[params.x] ) ),
                     KiROUND( denormalizeY( m_params[params.y] ) ) );
}


bool BOARD_CONSTRAINT_ADAPTER::solveSucceeded( int aSolveResult )
{
    if( ( aSolveResult == GCS::Success || aSolveResult == GCS::Converged ) && parametersFinite() )
        return true;

    return hardRelationsSatisfied();
}


bool BOARD_CONSTRAINT_ADAPTER::parametersFinite() const
{
    return std::ranges::all_of( m_params,
                                []( double aParam )
                                {
                                    return std::isfinite( aParam );
                                } );
}


bool BOARD_CONSTRAINT_ADAPTER::hardRelationsSatisfied() const
{
    // Every residual test below is false for NaN, so a diverged state would otherwise read as satisfied
    if( !parametersFinite() )
        return false;

    // planegcs bases Success only on the hard subsystem residual but the soft stay-put subsystem
    // perturbs the SQP trajectory so a valid solve often still reports Failed judge the hard
    // constraints directly instead a genuine contradiction still leaves a large or non-finite residual
    const double residualTol = 1e-3;

    // Tag-0 residual is the structural curve rules for arc ellipse and focus which must hold for
    // coherent geometry a NaN means no tag-0 constraint exists for a segment-only cluster not a failure
    double structuralErr = m_gcs->calculateConstraintErrorByTag( 0 );

    if( std::isfinite( structuralErr ) && std::abs( structuralErr ) > residualTol )
        return false;

    return staleRelationTags().empty();
}


std::vector<int> BOARD_CONSTRAINT_ADAPTER::staleRelationTags() const
{
    const double     residualTol = 1e-3;
    std::vector<int> stale;

    for( const auto& [tag, kiid] : m_tagToConstraint )
    {
        // A reference non-driving constraint only measures so its residual is never a failure
        if( m_nonDrivingTags.contains( tag ) || m_droppedTags.contains( tag ) )
            continue;

        double err = m_gcs->calculateConstraintErrorByTag( tag );

        if( !std::isfinite( err ) || std::abs( err ) > residualTol )
            stale.push_back( tag );
    }

    return stale;
}


int BOARD_CONSTRAINT_ADAPTER::DropStaleRelations()
{
    const std::vector<int> stale = staleRelationTags();

    for( int tag : stale )
    {
        m_gcs->clearByTag( tag );

        // The mapping stays so Diagnose() can still attribute the relation to its constraint
        m_droppedTags.insert( tag );
    }

    if( !stale.empty() )
        m_gcs->initSolution();

    return (int) stale.size();
}


void BOARD_CONSTRAINT_ADAPTER::SeedBoundDimensions( const std::vector<PCB_CONSTRAINT*>& aConstraints )
{
    struct BINDING
    {
        ANCHOR_PARAMS a;
        ANCHOR_PARAMS b;
        bool          aIsDimension;
        bool          bIsDimension;
    };

    const std::set<KIID> unmapped( m_unmapped.begin(), m_unmapped.end() );

    // A fixed point is held by dropping its params from the unknowns, so no residual would catch a move
    std::set<int> fixedPoints;

    for( const PCB_CONSTRAINT* constraint : aConstraints )
    {
        if( constraint->GetConstraintType() != PCB_CONSTRAINT_TYPE::FIXED_POSITION )
            continue;

        for( const CONSTRAINT_MEMBER& member : constraint->GetMembers() )
        {
            if( ANCHOR_PARAMS params = anchorParams( member ); params.IsValid() )
                fixedPoints.insert( params.x );
        }
    }

    auto isMovableDimension = [&]( const CONSTRAINT_MEMBER& aMember )
    {
        auto it = m_shapeVars.find( aMember.m_item );

        if( it == m_shapeVars.end() || it->second.kind != SHAPE_KIND::POINT_PAIR
            || ConstraintItemIsLocked( it->second.dimension ) )
        {
            return false;
        }

        ANCHOR_PARAMS params = anchorParams( aMember );

        return params.IsValid() && !fixedPoints.contains( params.x );
    };

    std::vector<BINDING> bindings;

    for( const PCB_CONSTRAINT* constraint : aConstraints )
    {
        const std::vector<CONSTRAINT_MEMBER>& members = constraint->GetMembers();

        if( constraint->GetConstraintType() != PCB_CONSTRAINT_TYPE::COINCIDENT || members.size() != 2
            || unmapped.contains( constraint->m_Uuid ) )
        {
            continue;
        }

        BINDING binding{ anchorParams( members[0] ), anchorParams( members[1] ), isMovableDimension( members[0] ),
                         isMovableDimension( members[1] ) };

        if( binding.a.IsValid() && binding.b.IsValid() && ( binding.aIsDimension || binding.bIsDimension ) )
            bindings.push_back( binding );
    }

    // A dimension param is a source once it holds a shape position, which is true from the start
    // for anything that is not a movable dimension
    std::set<int> seeded;

    auto isSource = [&]( const ANCHOR_PARAMS& aParams, bool aIsDimension )
    {
        return !aIsDimension || seeded.contains( aParams.x );
    };

    auto copyPoint = [&]( const ANCHOR_PARAMS& aFrom, const ANCHOR_PARAMS& aTo )
    {
        m_params[aTo.x] = m_params[aFrom.x];
        m_params[aTo.y] = m_params[aFrom.y];
        seeded.insert( aTo.x );
    };

    bool changed = true;

    while( changed )
    {
        changed = false;

        for( const BINDING& binding : bindings )
        {
            if( binding.bIsDimension && !seeded.contains( binding.b.x ) && isSource( binding.a, binding.aIsDimension ) )
            {
                copyPoint( binding.a, binding.b );
                changed = true;
            }
            else if( binding.aIsDimension && !seeded.contains( binding.a.x )
                     && isSource( binding.b, binding.bIsDimension ) )
            {
                copyPoint( binding.b, binding.a );
                changed = true;
            }
        }
    }
}


bool BOARD_CONSTRAINT_ADAPTER::QuantizedRelationsSatisfied()
{
    SNAPSHOT snapshot = Snapshot();
    std::set<int> xParams;
    std::set<int> yParams;
    std::set<int> radiusParams;

    const auto addPoint =
            [&]( int aX )
            {
                if( aX >= 0 )
                {
                    xParams.insert( aX );
                    yParams.insert( aX + 1 );
                }
            };

    for( const auto& [kiid, vars] : m_shapeVars )
    {
        addPoint( vars.startX );
        addPoint( vars.endX );
        addPoint( vars.arcStartX );
        addPoint( vars.arcEndX );
        addPoint( vars.focusX );

        if( vars.kind == SHAPE_KIND::POLYGON )
        {
            for( int i = 0; i < vars.vertexCount; ++i )
                addPoint( vars.startX + 2 * i );
        }

        if( vars.radius >= 0 )
            radiusParams.insert( vars.radius );
    }

    for( int index : xParams )
        m_params[index] = normalizeX( KiROUND( denormalizeX( m_params[index] ) ) );

    for( int index : yParams )
        m_params[index] = normalizeY( KiROUND( denormalizeY( m_params[index] ) ) );

    for( int index : radiusParams )
        m_params[index] = KiROUND( m_params[index] * m_scale ) * m_invScale;

    bool valid = hardRelationsSatisfied();
    Restore( snapshot );
    return valid;
}


void BOARD_CONSTRAINT_ADAPTER::softPinPoint( const ANCHOR_PARAMS& aPoint, int aTag, std::optional<double> aWeight )
{
    // A zero weight would neutralize the pin instead of tiering it
    wxASSERT( !aWeight || *aWeight > 0 );

    if( !aPoint.IsValid() )
        return;

    int        pinX = temporaryParam( m_params[aPoint.x] );
    int        pinY = temporaryParam( m_params[aPoint.y] );
    GCS::Point point{ &m_params[aPoint.x], &m_params[aPoint.y] };

    int cx = m_gcs->addConstraintCoordinateX( point, &m_params[pinX], aTag );
    int cy = m_gcs->addConstraintCoordinateY( point, &m_params[pinY], aTag );

    if( aWeight )
    {
        m_gcs->rescaleConstraint( cx, *aWeight );
        m_gcs->rescaleConstraint( cy, *aWeight );
    }
}


void BOARD_CONSTRAINT_ADAPTER::softPinPoint( int aPointX, int aTag, std::optional<double> aWeight )
{
    if( aPointX >= 0 )
        softPinPoint( ANCHOR_PARAMS{ aPointX, aPointX + 1 }, aTag, aWeight );
}


void BOARD_CONSTRAINT_ADAPTER::softPinCoordinate( int aParam, int aTag, std::optional<double> aWeight )
{
    // A zero weight would neutralize the pin instead of tiering it
    wxASSERT( !aWeight || *aWeight > 0 );

    if( aParam < 0 )
        return;

    int pin = temporaryParam( m_params[aParam] );
    int id = m_gcs->addConstraintEqual( &m_params[aParam], &m_params[pin], aTag );

    if( aWeight )
        m_gcs->rescaleConstraint( id, *aWeight );
}


void BOARD_CONSTRAINT_ADAPTER::pinUncommandedCoordinates( const std::set<int>& aCommanded, int aTag )
{
    for( const auto& [kiid, vars] : m_shapeVars )
    {
        // Build already froze a locked shape or dimension, so a pin here adds nothing
        if( ConstraintItemIsLocked( vars.shape ) || ConstraintItemIsLocked( vars.dimension ) )
            continue;

        const RIGID_STATE state = collectRigidState( { kiid } );
        bool              commandedShape = false;

        for( int pointX : state.points )
            commandedShape = commandedShape || aCommanded.contains( pointX ) || aCommanded.contains( pointX + 1 );

        // Holding one coordinate at a time keeps a rectangle corner the user placed apart
        // from the free corner it shares stored parameters with
        for( int pointX : state.points )
        {
            if( !aCommanded.contains( pointX ) )
                softPinCoordinate( pointX, aTag, STAY_PUT_WEIGHT );

            if( !aCommanded.contains( pointX + 1 ) )
                softPinCoordinate( pointX + 1, aTag, STAY_PUT_WEIGHT );
        }

        // A shape the user placed keeps its size exactly, while an untouched one only prefers to
        for( const RIGID_RADIUS_HOLD& hold : state.radii )
        {
            int         target = temporaryParam( m_params[hold.radius] );
            GCS::Circle circle;
            circle.center = GCS::Point{ &m_params[hold.centerX], &m_params[hold.centerX + 1] };
            circle.rad = &m_params[hold.radius];

            int id = m_gcs->addConstraintCircleRadius( circle, &m_params[target], aTag );

            if( !commandedShape )
                m_gcs->rescaleConstraint( id, STAY_PUT_WEIGHT );
        }
    }
}


void BOARD_CONSTRAINT_ADAPTER::pinDraggedShapeRest( const CONSTRAINT_MEMBER& aDragged, int aTag,
                                                    const CONSTRAINT_MEMBER* aCoDragged )
{
    auto it = m_shapeVars.find( aDragged.m_item );

    if( it == m_shapeVars.end() )
        return;

    const SHAPE_VARS& vars = it->second;

    // The pins are temporary and keep the default weight far above the stay-put pins so they hold
    // the dragged shape rest against a neighbour weaker stay-put pin while a real constraint still wins
    if( vars.kind == SHAPE_KIND::SEGMENT || vars.kind == SHAPE_KIND::BEZIER )
    {
        if( aDragged.m_anchor == CONSTRAINT_ANCHOR::START )
            softPinPoint( vars.endX, aTag );
        else if( aDragged.m_anchor == CONSTRAINT_ANCHOR::END )
            softPinPoint( vars.startX, aTag );
    }
    else if( vars.kind == SHAPE_KIND::ARC )
    {
        if( aDragged.m_anchor == CONSTRAINT_ANCHOR::START || aDragged.m_anchor == CONSTRAINT_ANCHOR::END )
        {
            // Hold the circle (centre + radius) and the far endpoint, so only the dragged endpoint
            // sweeps along the arc instead of the whole arc drifting or ballooning.
            softPinPoint( vars.startX, aTag );
            holdArcRadius( vars, aTag );
            softPinPoint( aDragged.m_anchor == CONSTRAINT_ANCHOR::START ? vars.arcEndX : vars.arcStartX, aTag );
        }
        else if( aDragged.m_anchor == CONSTRAINT_ANCHOR::CENTER )
        {
            // Hold both endpoints, so dragging the centre changes the radius but keeps the ends.
            softPinPoint( vars.arcStartX, aTag );
            softPinPoint( vars.arcEndX, aTag );
        }
    }
    else if( vars.kind == SHAPE_KIND::RECTANGLE && aDragged.m_anchor == CONSTRAINT_ANCHOR::VERTEX )
    {
        // Hold the diagonally opposite corner so grabbing a corner handle resizes the rectangle
        // about it instead of the whole shape drifting
        softPinPoint( anchorParams( CONSTRAINT_MEMBER( aDragged.m_item, CONSTRAINT_ANCHOR::VERTEX,
                                                       ( aDragged.m_index + 2 ) % 4 ) ),
                      aTag );
    }
    else if( vars.kind == SHAPE_KIND::POLYGON && aDragged.m_anchor == CONSTRAINT_ANCHOR::VERTEX )
    {
        // Hold every other vertex so grabbing one handle moves only its own vertices an edge drag
        // names its second vertex through the co-dragged member whose pin must not be fought here
        for( int i = 0; i < vars.vertexCount; ++i )
        {
            if( i == aDragged.m_index )
                continue;

            if( aCoDragged && aCoDragged->m_item == aDragged.m_item && i == aCoDragged->m_index )
                continue;

            softPinPoint( vars.startX + 2 * i, aTag );
        }
    }
}


void BOARD_CONSTRAINT_ADAPTER::pinUneditedShapes( const std::set<KIID>& aEdited, int aTag )
{
    // The stay-put pins are the weakest tier so the drive pins and hard constraints all win while a
    // neighbour with slack still holds exactly since nothing else acts on its coordinates

    // Hold a curve radius scalar so a circle or ellipse with slack keeps its size
    auto holdRadius = [&]( const SHAPE_VARS& aVars )
    {
        GCS::Circle circle;
        circle.center = GCS::Point{ &m_params[aVars.startX], &m_params[aVars.startX + 1] };
        circle.rad = &m_params[aVars.radius];

        int rad = temporaryParam( m_params[aVars.radius] );
        m_gcs->rescaleConstraint( m_gcs->addConstraintCircleRadius( circle, &m_params[rad], aTag ), STAY_PUT_WEIGHT );
    };

    for( const auto& [kiid, vars] : m_shapeVars )
    {
        if( aEdited.contains( kiid ) )
            continue;

        // A locked shape or dimension is already frozen at Build so a soft pin would only add
        // redundant work
        if( ConstraintItemIsLocked( vars.shape ) || ConstraintItemIsLocked( vars.dimension ) )
            continue;

        switch( vars.kind )
        {
        case SHAPE_KIND::SEGMENT:
        case SHAPE_KIND::BEZIER:
        case SHAPE_KIND::POINT_PAIR:
        case SHAPE_KIND::RECTANGLE:
            // Pinning both stored points fixes the whole shape a segment entirely and a rect four
            // corners with them since the corners alias these params
            softPinPoint( vars.startX, aTag, STAY_PUT_WEIGHT );
            softPinPoint( vars.endX, aTag, STAY_PUT_WEIGHT );
            break;

        case SHAPE_KIND::CIRCLE:
        case SHAPE_KIND::ELLIPSE:
            // A circle or closed ellipse has no endpoints so hold the centre and the radius scalar
            // the ellipse focus-to-centre offset is fixed at Build so this pins the whole shape
            softPinPoint( vars.startX, aTag, STAY_PUT_WEIGHT );
            holdRadius( vars );
            break;

        case SHAPE_KIND::ARC:
        case SHAPE_KIND::ELLIPSE_ARC:
            softPinPoint( vars.startX, aTag, STAY_PUT_WEIGHT );
            softPinPoint( vars.arcStartX, aTag, STAY_PUT_WEIGHT );
            softPinPoint( vars.arcEndX, aTag, STAY_PUT_WEIGHT );
            holdRadius( vars );
            break;

        case SHAPE_KIND::POLYGON:
            // Every vertex bound ones included the pins live in the null space of the hard
            // constraints so a driving length still moves the vertices it binds
            for( int i = 0; i < vars.vertexCount; ++i )
                softPinPoint( vars.startX + 2 * i, aTag, STAY_PUT_WEIGHT );

            break;

        case SHAPE_KIND::PAD_CENTER:
            softPinPoint( vars.startX, aTag, STAY_PUT_WEIGHT );
            break;
        }
    }
}


void BOARD_CONSTRAINT_ADAPTER::holdPolygonVertices( const std::set<KIID>& aShapes, int aTag )
{
    for( const auto& [kiid, vars] : m_shapeVars )
    {
        if( vars.kind != SHAPE_KIND::POLYGON || ConstraintItemIsLocked( vars.shape ) )
            continue;

        if( !aShapes.contains( kiid ) )
            continue;

        for( int i = 0; i < vars.vertexCount; ++i )
            softPinPoint( vars.startX + 2 * i, aTag, STAY_PUT_WEIGHT );
    }
}


void BOARD_CONSTRAINT_ADAPTER::holdFreeSegmentLengths( int aTag, const std::set<KIID>& aShapes )
{
    // Hold each named free segment length so an angle constraint cannot collapse it to a point
    for( const auto& [kiid, vars] : m_shapeVars )
    {
        if( vars.kind != SHAPE_KIND::SEGMENT || ConstraintItemIsLocked( vars.shape ) )
            continue;

        if( !aShapes.contains( kiid ) )
            continue;

        GCS::Point p1{ &m_params[vars.startX], &m_params[vars.startX + 1] };
        GCS::Point p2{ &m_params[vars.endX], &m_params[vars.endX + 1] };
        double     dx = m_params[vars.endX] - m_params[vars.startX];
        double     dy = m_params[vars.endX + 1] - m_params[vars.startX + 1];
        int        len = temporaryParam( std::hypot( dx, dy ) );
        m_gcs->addConstraintP2PDistance( p1, p2, &m_params[len], aTag );
    }
}


void BOARD_CONSTRAINT_ADAPTER::holdArcRadius( const SHAPE_VARS& aVars, int aTag )
{
    GCS::Circle circle;
    circle.center = GCS::Point{ &m_params[aVars.startX], &m_params[aVars.startX + 1] };
    circle.rad = &m_params[aVars.radius];

    int rad = temporaryParam( m_params[aVars.radius] );
    m_gcs->addConstraintCircleRadius( circle, &m_params[rad], aTag );
}


void BOARD_CONSTRAINT_ADAPTER::holdFreeArcRadii( int aTag, const std::set<KIID>& aShapes )
{
    // Hold each named free arc radius so an ARC_ANGLE change rotates an endpoint instead of the
    // solver collapsing the arc to a point a real FIXED_RADIUS still wins since this hold is temporary
    for( const auto& [kiid, vars] : m_shapeVars )
    {
        if( vars.kind != SHAPE_KIND::ARC || ConstraintItemIsLocked( vars.shape ) )
            continue;

        if( !aShapes.contains( kiid ) )
            continue;

        holdArcRadius( vars, aTag );
    }
}


void BOARD_CONSTRAINT_ADAPTER::holdShapesRigid( int aTag, const std::set<KIID>& aShapes )
{
    for( const auto& [kiid, vars] : m_shapeVars )
    {
        // A dimension has no shape params to hold, and a locked shape is frozen at Build already.
        if( !vars.shape || ConstraintItemIsLocked( vars.shape ) || !aShapes.contains( kiid ) )
            continue;

        RIGID_STATE state = collectRigidState( { kiid } );

        if( state.points.empty() )
            continue;

        // Every other point holds its offset from the first, so the shape travels but cannot deform.
        const int anchorX = *state.points.begin();

        for( int pointX : state.points )
        {
            if( pointX == anchorX )
                continue;

            int offsetX = temporaryParam( m_params[pointX] - m_params[anchorX] );
            int offsetY = temporaryParam( m_params[pointX + 1] - m_params[anchorX + 1] );

            m_gcs->addConstraintDifference( &m_params[anchorX], &m_params[pointX], &m_params[offsetX], aTag );
            m_gcs->addConstraintDifference( &m_params[anchorX + 1], &m_params[pointX + 1], &m_params[offsetY], aTag );
        }

        holdRigidRadii( state.radii, aTag );
    }
}


std::vector<PCB_SHAPE*> BOARD_CONSTRAINT_ADAPTER::Apply( const std::function<void( BOARD_ITEM* )>& aBeforeWrite )
{
    std::vector<PCB_SHAPE*> changed;

    if( !m_built )
        return changed;

    // The solved point at param index aX (its y is the next slot), back in IU.
    auto pointAt = [&]( int aX )
    {
        return VECTOR2I( KiROUND( denormalizeX( m_params[aX] ) ), KiROUND( denormalizeY( m_params[aX + 1] ) ) );
    };

    for( const RIGID_FOOTPRINT& body : m_rigidFootprints )
    {
        // A drag session re-applies every frame from its baseline so target the solved position
        // rather than stacking each frame's translation
        VECTOR2I translation( KiROUND( m_params[body.translationX] * m_scale ),
                              KiROUND( m_params[body.translationX + 1] * m_scale ) );
        VECTOR2I delta = body.buildPosition + translation - body.footprint->GetPosition();

        if( delta == VECTOR2I() )
            continue;

        if( aBeforeWrite )
            aBeforeWrite( body.footprint );

        body.footprint->Move( delta );
    }

    for( const auto& [kiid, vars] : m_shapeVars )
    {
        // Rigid children already moved with their footprint
        if( m_rigidMembers.contains( kiid ) )
            continue;

        if( vars.kind == SHAPE_KIND::PAD_CENTER )
        {
            VECTOR2I position = pointAt( vars.startX );

            if( position == vars.pad->GetPosition() )
                continue;

            if( aBeforeWrite )
                aBeforeWrite( vars.pad );

            vars.pad->SetPosition( position );
            continue;
        }

        if( vars.kind == SHAPE_KIND::POINT_PAIR )
        {
            VECTOR2I start = pointAt( vars.startX );

            // A leader or centre mark has no bindable end (endX == -1); leave its end untouched.
            VECTOR2I end = vars.endX >= 0 ? pointAt( vars.endX ) : vars.dimension->GetEnd();

            if( start == vars.dimension->GetStart() && end == vars.dimension->GetEnd() )
                continue;

            if( aBeforeWrite )
                aBeforeWrite( vars.dimension );

            PCB_DIM_RADIAL* radial = vars.dimension->Type() == PCB_DIM_RADIAL_T
                                             ? static_cast<PCB_DIM_RADIAL*>( vars.dimension )
                                             : nullptr;
            VECTOR2I        oldKnee = radial ? radial->GetKnee() : VECTOR2I();

            vars.dimension->SetStart( start );
            vars.dimension->SetEnd( end );

            if( radial )
                radial->SetTextPos( radial->GetTextPos() + radial->GetKnee() - oldKnee );

            vars.dimension->Update();   // SetStart/SetEnd alone do not re-derive the crossbar and text
            continue;
        }

        if( vars.kind == SHAPE_KIND::CIRCLE )
        {
            VECTOR2I center = pointAt( vars.startX );
            int      radius = KiROUND( m_params[vars.radius] * m_scale );

            if( center == vars.shape->GetCenter() && radius == vars.shape->GetRadius() )
                continue;

            if( aBeforeWrite )
                aBeforeWrite( vars.shape );

            vars.shape->SetCenter( center );
            vars.shape->SetRadius( radius );
            changed.push_back( vars.shape );
            continue;
        }

        if( vars.kind == SHAPE_KIND::ARC )
        {
            // A sub-micron radius is a collapse, not intent, so leave the arc as it was rather than
            // write a degenerate ring the diagnostics would not catch.
            if( m_params[vars.radius] * m_scale < 1000.0 && vars.shape->GetRadius() >= 1000 )
                continue;

            VECTOR2I center = pointAt( vars.startX );
            VECTOR2I start = pointAt( vars.arcStartX );
            VECTOR2I end = pointAt( vars.arcEndX );

            if( start == vars.shape->GetStart() && end == vars.shape->GetEnd()
                    && center == vars.shape->GetCenter() )
            {
                continue;
            }

            if( aBeforeWrite )
                aBeforeWrite( vars.shape );

            // The mid lies on the solved circle at the bisector of the swept angles.  Take the
            // bisector on the side that keeps the original winding so the arc does not flip.
            double rad = m_params[vars.radius] * m_scale;
            double sa = std::atan2( start.y - center.y, start.x - center.x );
            double ea = std::atan2( end.y - center.y, end.x - center.x );

            if( vars.shape->IsClockwiseArc() )
            {
                if( ea > sa )
                    ea -= 2.0 * M_PI;
            }
            else if( ea < sa )
            {
                ea += 2.0 * M_PI;
            }

            double   midAngle = 0.5 * ( sa + ea );
            VECTOR2I mid( KiROUND( center.x + rad * std::cos( midAngle ) ),
                          KiROUND( center.y + rad * std::sin( midAngle ) ) );

            vars.shape->SetArcGeometry( start, mid, end );
            changed.push_back( vars.shape );
            continue;
        }

        if( vars.kind == SHAPE_KIND::ELLIPSE || vars.kind == SHAPE_KIND::ELLIPSE_ARC )
        {
            VECTOR2I center = pointAt( vars.startX );

            // Recover major radius and rotation from the solved focus.
            double fx = ( m_params[vars.focusX] - m_params[vars.startX] ) * m_scale;
            double fy = ( m_params[vars.focusX + 1] - m_params[vars.startX + 1] ) * m_scale;
            double focal = std::hypot( fx, fy );
            double minor = m_params[vars.radius] * m_scale;
            double major = std::sqrt( focal * focal + minor * minor );

            // A focal distance below 1 IU means a circle-degenerate ellipse with no defined
            // rotation, so keep the shape's current one.
            EDA_ANGLE rotation =
                    focal > 1.0 ? EDA_ANGLE( std::atan2( fy, fx ), RADIANS_T ) : vars.shape->GetEllipseRotation();

            EDA_ANGLE startAngle = vars.shape->GetEllipseStartAngle();
            EDA_ANGLE endAngle = vars.shape->GetEllipseEndAngle();

            if( vars.kind == SHAPE_KIND::ELLIPSE_ARC )
            {
                startAngle = EDA_ANGLE( m_params[vars.startAngle], RADIANS_T );
                endAngle = EDA_ANGLE( m_params[vars.endAngle], RADIANS_T );
            }

            auto sameAngle = []( const EDA_ANGLE& aA, const EDA_ANGLE& aB )
            {
                return std::abs( ( aA - aB ).Normalize180().AsDegrees() ) < 1e-6;
            };

            if( center == vars.shape->GetEllipseCenter() && KiROUND( major ) == vars.shape->GetEllipseMajorRadius()
                && KiROUND( minor ) == vars.shape->GetEllipseMinorRadius()
                && sameAngle( rotation, vars.shape->GetEllipseRotation() )
                && sameAngle( startAngle, vars.shape->GetEllipseStartAngle() )
                && sameAngle( endAngle, vars.shape->GetEllipseEndAngle() ) )
            {
                continue;
            }

            if( aBeforeWrite )
                aBeforeWrite( vars.shape );

            vars.shape->SetEllipseCenter( center );
            vars.shape->SetEllipseRotation( rotation );
            vars.shape->SetEllipseMajorRadius( KiROUND( major ) );
            vars.shape->SetEllipseMinorRadius( KiROUND( minor ) );

            if( vars.kind == SHAPE_KIND::ELLIPSE_ARC )
            {
                vars.shape->SetEllipseStartAngle( startAngle );
                vars.shape->SetEllipseEndAngle( endAngle );
            }

            changed.push_back( vars.shape );
            continue;
        }

        if( vars.kind == SHAPE_KIND::BEZIER )
        {
            VECTOR2I start = pointAt( vars.startX );
            VECTOR2I end = pointAt( vars.endX );

            if( start == vars.shape->GetStart() && end == vars.shape->GetEnd() )
                continue;

            if( aBeforeWrite )
                aBeforeWrite( vars.shape );

            // Translate each control handle by its adjacent endpoint delta so the curve shape rides
            // along instead of shearing when an endpoint moves
            VECTOR2I startDelta = start - vars.shape->GetStart();
            VECTOR2I endDelta = end - vars.shape->GetEnd();

            vars.shape->SetBezierC1( vars.shape->GetBezierC1() + startDelta );
            vars.shape->SetBezierC2( vars.shape->GetBezierC2() + endDelta );
            vars.shape->SetStart( start );
            vars.shape->SetEnd( end );
            vars.shape->RebuildBezierToSegmentsPointsList();
            changed.push_back( vars.shape );
            continue;
        }

        if( vars.kind == SHAPE_KIND::POLYGON )
        {
            const SHAPE_POLY_SET& polySet = vars.shape->GetPolyShape();

            // A vertex-count mismatch means an external edit changed the outline CPoint wraps indices
            // so a stale count would silently resurrect dropped vertices skip the write instead
            if( polySet.OutlineCount() != 1 || polySet.HoleCount( 0 ) != 0
                    || polySet.COutline( 0 ).PointCount() != vars.vertexCount )
            {
                continue;
            }

            std::vector<VECTOR2I> points;
            points.reserve( vars.vertexCount );

            for( int i = 0; i < vars.vertexCount; ++i )
                points.push_back( pointAt( vars.startX + 2 * i ) );

            const SHAPE_LINE_CHAIN& outline = polySet.COutline( 0 );
            bool                    moved = false;

            for( int i = 0; i < vars.vertexCount; ++i )
            {
                if( points[i] != outline.CPoint( i ) )
                {
                    moved = true;
                    break;
                }
            }

            if( !moved )
                continue;

            if( aBeforeWrite )
                aBeforeWrite( vars.shape );

            // SetPolyPoints rebuilds the poly wholesale dropping cached derived geometry with it
            // ingestion only admits single-outline hole-free polys so nothing else is lost here
            vars.shape->SetPolyPoints( points );
            changed.push_back( vars.shape );
            continue;
        }

        if( vars.kind == SHAPE_KIND::RECTANGLE )
        {
            VECTOR2I start = pointAt( vars.startX );
            VECTOR2I end = pointAt( vars.endX );

            if( start == vars.shape->GetStart() && end == vars.shape->GetEnd() )
                continue;

            // A sub-micron side is a collapse not intent and a zero-area rect vanishes from the
            // canvas so drop the write using the segment guard floor applied per axis
            const int collapseFloor = 1000;
            int       newWidth = std::abs( end.x - start.x );
            int       newHeight = std::abs( end.y - start.y );
            int       curWidth = std::abs( vars.shape->GetEnd().x - vars.shape->GetStart().x );
            int       curHeight = std::abs( vars.shape->GetEnd().y - vars.shape->GetStart().y );

            if( ( newWidth < collapseFloor && curWidth >= collapseFloor )
                    || ( newHeight < collapseFloor && curHeight >= collapseFloor ) )
            {
                continue;
            }

            if( aBeforeWrite )
                aBeforeWrite( vars.shape );

            // SetStart and SetEnd do not re-clamp the stored corner radius so re-apply it through the
            // setter whose half-shorter-side clamp keeps a shrunk rect radius in range
            int cornerRadius = vars.shape->GetCornerRadius();

            vars.shape->SetStart( start );
            vars.shape->SetEnd( end );

            if( cornerRadius > 0 )
                vars.shape->SetCornerRadius( cornerRadius );

            changed.push_back( vars.shape );
            continue;
        }

        VECTOR2I start = pointAt( vars.startX );
        VECTOR2I end = pointAt( vars.endX );

        if( start == vars.shape->GetStart() && end == vars.shape->GetEnd() )
            continue;

        // A sub-micron result is a collapse, not intent, and a zero-length line vanishes from the
        // canvas, so drop it.
        const double collapseFloor = 1000.0;
        double       newLen = ( end - start ).EuclideanNorm();
        double       curLen = ( vars.shape->GetEnd() - vars.shape->GetStart() ).EuclideanNorm();

        if( newLen < collapseFloor && curLen >= collapseFloor )
            continue;

        if( aBeforeWrite )
            aBeforeWrite( vars.shape );

        vars.shape->SetStart( start );
        vars.shape->SetEnd( end );
        changed.push_back( vars.shape );
    }

    return changed;
}


CONSTRAINT_DIAGNOSIS BOARD_CONSTRAINT_ADAPTER::Diagnose()
{
    CONSTRAINT_DIAGNOSIS diag;

    if( !m_built )
        return diag;

    m_gcs->diagnose();
    diag.freeDof = m_gcs->dofsNumber();

    GCS::VEC_I conflictingTags;
    GCS::VEC_I redundantTags;
    m_gcs->getConflicting( conflictingTags );
    m_gcs->getRedundant( redundantTags );

    auto tagsToKiids = [&]( const GCS::VEC_I& aTags, std::vector<KIID>& aOut )
    {
        for( int t : aTags )
        {
            auto it = m_tagToConstraint.find( t );

            if( it != m_tagToConstraint.end() )
                aOut.push_back( it->second );
        }
    };

    tagsToKiids( conflictingTags, diag.conflicting );
    tagsToKiids( redundantTags, diag.redundant );

    auto flagConflict = [&]( const KIID& aKiid )
    {
        if( std::ranges::find( diag.conflicting, aKiid ) == diag.conflicting.end() )
            diag.conflicting.push_back( aKiid );
    };

    // Also flag any constraint the geometry does not satisfy. The rank analysis can miss it.
    const double residualTol = 1e-3;

    for( const auto& [tag, kiid] : m_tagToConstraint )
    {
        // A reference constraint only measures; its stored value drifting from the geometry is
        // never a contradiction.
        if( m_nonDrivingTags.contains( tag ) )
            continue;

        double err = m_gcs->calculateConstraintErrorByTag( tag );

        // A nan is a degenerate system, not a conflict. A real contradiction leaves a finite error.
        if( !std::isfinite( err ) || std::abs( err ) <= residualTol )
            continue;

        flagConflict( kiid );
    }

    // The solve collapsing a segment to a point (e.g. horizontal and vertical at once) satisfies the
    // constraints with zero residual, so flag the constraints incident on the collapsed segments.
    const double   normFloor = 1e-3;
    std::set<KIID> collapsedShapes;

    for( const auto& [k, vars] : m_shapeVars )
    {
        if( vars.kind != SHAPE_KIND::SEGMENT )
            continue;

        double solvedLen = std::hypot( m_params[vars.endX] - m_params[vars.startX],
                                       m_params[vars.endX + 1] - m_params[vars.startX + 1] );
        double origLen = ( vars.shape->GetEnd() - vars.shape->GetStart() ).EuclideanNorm() * m_invScale;

        if( origLen > normFloor && solvedLen < normFloor )
            collapsedShapes.insert( k );
    }

    if( !collapsedShapes.empty() )
    {
        bool attributed = false;

        for( const auto& [tag, kiid] : m_tagToConstraint )
        {
            // A reference measurement never causes a collapse.
            if( m_nonDrivingTags.contains( tag ) )
                continue;

            auto members = m_tagMembers.find( tag );

            if( members == m_tagMembers.end() )
                continue;

            bool incident = std::any_of( members->second.begin(), members->second.end(),
                                         [&]( const KIID& aMember )
                                         {
                                             return collapsedShapes.contains( aMember );
                                         } );

            if( incident )
            {
                flagConflict( kiid );
                attributed = true;
            }
        }

        // A collapse no mapped constraint touches should not happen; keep the whole-cluster flag
        // as a fallback so the contradiction is never silently dropped.
        if( !attributed )
        {
            for( const auto& [tag, kiid] : m_tagToConstraint )
            {
                if( !m_nonDrivingTags.contains( tag ) )
                    flagConflict( kiid );
            }
        }
    }

    // .solved reflects the last Solve(), which Diagnose() does not run; the caller sets it.
    return diag;
}


void BOARD_CONSTRAINT_SESSION::reset()
{
    m_adapter.reset();
    m_baseline.clear();
    m_boardBaseline.clear();
    m_baseConflict = false;
}


void BOARD_CONSTRAINT_SESSION::applyBoardBaseline( const std::function<void( BOARD_ITEM* )>& aBeforeModify )
{
    m_adapter->Restore( m_boardBaseline );
    m_adapter->Apply( aBeforeModify );
    rewind();
}


bool BOARD_CONSTRAINT_SESSION::buildCluster( BOARD* aBoard,
                                             const std::unordered_set<KIID>& aClusterShapes,
                                             const std::vector<PCB_CONSTRAINT*>& aConstraints )
{
    m_board = aBoard;
    reset();

    std::vector<PCB_SHAPE*>          shapes = resolveClusterShapes( aBoard, aClusterShapes );
    std::vector<PCB_DIMENSION_BASE*> dimensions = resolveClusterDimensions( aBoard, aClusterShapes );
    std::vector<PAD*>                pads = resolveClusterPads( aBoard, aClusterShapes );

    if( ( shapes.empty() && dimensions.empty() && pads.empty() ) || aConstraints.empty() )
        return false;

    auto adapter = std::make_unique<BOARD_CONSTRAINT_ADAPTER>();

    if( !adapter->Build( shapes, aConstraints, nullptr, dimensions, pads ) )
        return false;

    m_adapter = std::move( adapter );
    m_boardBaseline = m_adapter->Snapshot();
    m_adapter->SeedBoundDimensions( aConstraints );
    m_baseline = m_adapter->Snapshot();
    m_baseConflict = !m_adapter->CurrentRelationsSatisfied();
    return true;
}


SNAP_RESULT BOARD_CONSTRAINT_SESSION::startResult( const SNAP_SOURCE_CONTEXT& aContext ) const
{
    SNAP_RESULT result;
    result.position = aContext.sourcePoint;

    if( m_baseConflict )
        result.status = SNAP_RESULT_STATUS::BASE_CONFLICT;
    else if( !m_adapter )
        result.status = SNAP_RESULT_STATUS::INCOMPATIBLE;

    return result;
}


void BOARD_CONSTRAINT_SESSION::accept( SNAP_RESULT& aResult, const SNAP_CANDIDATE& aCandidate,
                                       double aResidual )
{
    aResult.quantizedResiduals.push_back( aResidual );
    aResult.remainingDof = std::max( 0, aResult.remainingDof - aCandidate.consumedDof );
}


bool BOARD_CONSTRAINT_MOVE_SESSION::Build( BOARD* aBoard,
                                           const std::vector<BOARD_ITEM*>& aEditedItems,
                                           const VECTOR2I& aReference )
{
    m_reference = aReference;
    m_edited.clear();
    reset();

    if( !aBoard || aEditedItems.empty() )
        return false;

    auto shapeToConstraints = buildShapeConstraintMap( aBoard, CollectResolvedConstraints( aBoard ) );
    std::set<KIID>               visited;
    std::unordered_set<KIID>     sessionShapes;
    std::vector<PCB_CONSTRAINT*> sessionConstraints;

    // Every seed's cluster joins one adapter: a move is rigid, so shapes that constrain each
    // other must be solved together even when the user grabbed them separately.
    for( BOARD_ITEM* seed : aEditedItems )
    {
        if( !seed || visited.contains( seed->m_Uuid )
            || !shapeToConstraints.contains( seed->m_Uuid ) )
        {
            continue;
        }

        std::unordered_set<KIID>     clusterShapes;
        std::vector<PCB_CONSTRAINT*> clusterConstraints;
        collectConstraintCluster( shapeToConstraints, seed->m_Uuid, clusterShapes,
                                  clusterConstraints, &visited );

        for( BOARD_ITEM* edited : aEditedItems )
        {
            if( !edited || !clusterShapes.contains( edited->m_Uuid ) )
                continue;

            // Build grounds a bound dimension's free end, so a rigid translation could never carry it
            if( edited->Type() != PCB_SHAPE_T )
                return false;

            m_edited.insert( edited->m_Uuid );
        }

        sessionShapes.insert( clusterShapes.begin(), clusterShapes.end() );
        sessionConstraints.insert( sessionConstraints.end(), clusterConstraints.begin(),
                                   clusterConstraints.end() );
    }

    if( m_edited.empty() )
        return false;

    return buildCluster( aBoard, sessionShapes, sessionConstraints );
}


bool BOARD_CONSTRAINT_MOVE_SESSION::feasibleAt( const VECTOR2I& aTarget )
{
    if( !usable() )
        return false;

    bool feasible = rewind() && m_adapter->SolveRigidTranslation( m_edited, aTarget - m_reference );
    rewind();
    return feasible;
}


SNAP_RESULT BOARD_CONSTRAINT_MOVE_SESSION::ResolveCandidates(
        const SNAP_SOURCE_CONTEXT& aContext, const std::vector<SNAP_CANDIDATE>& aCandidates )
{
    SNAP_RESULT result = startResult( aContext );

    if( result.status != SNAP_RESULT_STATUS::SUCCESS )
        return result;

    // The cluster may already sit on every candidate, in which case the move is a no-op and the
    // unconstrained answer is the right one.
    if( !aCandidates.empty() && feasibleAt( m_reference ) )
    {
        SNAP_SOURCE_CONTEXT referenceContext = aContext;
        referenceContext.sourcePoint = m_reference;
        SNAP_RESOLVER referenceResolver;

        for( const SNAP_CANDIDATE& candidate : aCandidates )
            referenceResolver.AddCandidate( candidate );

        SNAP_RESULT referenceResult = referenceResolver.Resolve( referenceContext );
        bool        allAccepted = referenceResult.position == m_reference;

        for( const SNAP_CANDIDATE& candidate : aCandidates )
            allAccepted = allAccepted && referenceResult.Accepted( candidate.id );

        if( allAccepted )
            return referenceResult;
    }

    VECTOR2I projected;
    bool     solved = rewind()
                  && m_adapter->SolveRigidSnapRelations( m_edited, m_reference, aCandidates,
                                                         aContext.sourcePoint, projected );
    rewind();

    if( !solved )
    {
        if( aCandidates.empty() && feasibleAt( m_reference ) )
        {
            result.position = m_reference;
            return result;
        }

        result.status = SNAP_RESULT_STATUS::INCOMPATIBLE;
        return result;
    }

    if( !feasibleAt( projected ) )
    {
        result.status = SNAP_RESULT_STATUS::INCOMPATIBLE;
        return result;
    }

    result.position = projected;

    // A rigid move lands the cluster exactly on whatever it accepted, so every residual is zero.
    for( const SNAP_CANDIDATE& candidate : aCandidates )
        accept( result, candidate, 0.0 );

    return result;
}


bool BOARD_CONSTRAINT_MOVE_SESSION::Solve(
        const VECTOR2I& aTarget, std::vector<PCB_SHAPE*>* aModified,
        const std::function<void( BOARD_ITEM* )>& aBeforeModify )
{
    // A cluster that travels whole carries any base conflict along unchanged, so the conflict is no
    // reason to refuse the move
    if( !m_adapter || ( HasBaseConflict() && !m_adapter->TravelsWhole( m_edited ) ) )
        return false;

    if( !rewind() || !m_adapter->SolveRigidTranslation( m_edited, aTarget - m_reference ) )
    {
        rewind();
        return false;
    }

    std::vector<PCB_SHAPE*> changed = m_adapter->Apply( aBeforeModify );
    m_adapter->ApplyReferenceValues( aBeforeModify );

    if( aModified )
        aModified->insert( aModified->end(), changed.begin(), changed.end() );

    return true;
}


bool BOARD_CONSTRAINT_BLOCK_SESSION::Build( BOARD* aBoard, const std::vector<BOARD_ITEM*>& aBlockItems )
{
    reset();

    if( !aBoard || aBlockItems.empty() )
        return false;

    auto shapeToConstraints = buildShapeConstraintMap( aBoard, CollectResolvedConstraints( aBoard ) );
    std::set<KIID>           visited;
    std::unordered_set<KIID> sessionShapes;
    std::vector<PCB_CONSTRAINT*> sessionConstraints;

    // Every cluster the block touches goes into one adapter. Two block shapes can constrain
    // each other, and a cluster solved on its own would pull the other's anchors back
    for( BOARD_ITEM* seed : aBlockItems )
    {
        if( !seed || visited.contains( seed->m_Uuid ) || !shapeToConstraints.contains( seed->m_Uuid ) )
            continue;

        std::unordered_set<KIID>     clusterShapes;
        std::vector<PCB_CONSTRAINT*> clusterConstraints;
        collectConstraintCluster( shapeToConstraints, seed->m_Uuid, clusterShapes, clusterConstraints, &visited );

        sessionShapes.insert( clusterShapes.begin(), clusterShapes.end() );
        sessionConstraints.insert( sessionConstraints.end(), clusterConstraints.begin(), clusterConstraints.end() );
    }

    if( sessionShapes.empty() )
        return false;

    if( !buildCluster( aBoard, sessionShapes, sessionConstraints ) )
        return false;

    // One constraint that the geometry already fails marks the whole cluster conflicted, and a
    // conflicted cluster is solved not at all, so the constraints that do hold are dropped with
    // it. Take the stale ones out instead and keep enforcing the rest
    if( m_baseConflict && m_adapter->DropStaleRelations() > 0 )
        m_baseConflict = !m_adapter->CurrentRelationsSatisfied();

    return true;
}


CONSTRAINT_BLOCK_RESULT
BOARD_CONSTRAINT_BLOCK_SESSION::Solve( const std::vector<std::pair<CONSTRAINT_MEMBER, VECTOR2I>>& aPinnedAnchors,
                                       const std::set<KIID>& aTranslatedShapes, const VECTOR2I& aTranslation,
                                       std::vector<PCB_SHAPE*>*                  aModified,
                                       const std::function<void( BOARD_ITEM* )>& aBeforeModify )
{
    // Leave a cluster that was already broken before the drag alone, so the drag does not
    // quietly repair geometry the user did not touch
    if( !usable() || !rewind() )
        return CONSTRAINT_BLOCK_RESULT::NOT_MODELED;

    CONSTRAINT_BLOCK_RESULT result = m_adapter->SolveBlockEdit( aPinnedAnchors, aTranslatedShapes, aTranslation );

    if( result != CONSTRAINT_BLOCK_RESULT::SOLVED )
    {
        rewind();
        return result;
    }

    // The starting geometry stays as it was when the session was built, so every frame
    // solves the same system and only the final offset decides the result
    std::vector<PCB_SHAPE*> changed = m_adapter->Apply( aBeforeModify );
    m_adapter->ApplyReferenceValues( aBeforeModify );

    if( aModified )
        aModified->insert( aModified->end(), changed.begin(), changed.end() );

    return result;
}


bool BOARD_CONSTRAINT_DRAG_SESSION::Build( BOARD* aBoard, const CONSTRAINT_MEMBER& aDragged )
{
    m_board = aBoard;
    m_dragged = aDragged;
    m_draggedShape = nullptr;
    reset();

    if( !m_board )
        return false;

    auto shapeToConstraints = buildShapeConstraintMap( m_board, CollectResolvedConstraints( m_board ) );
    std::unordered_set<KIID>     clusterShapes;
    std::vector<PCB_CONSTRAINT*> clusterConstraints;
    collectConstraintCluster( shapeToConstraints, m_dragged.m_item, clusterShapes, clusterConstraints );

    if( !buildCluster( m_board, clusterShapes, clusterConstraints ) )
        return false;

    m_draggedShape = dynamic_cast<PCB_SHAPE*>( m_board->ResolveItem( m_dragged.m_item, true ) );
    return true;
}


bool BOARD_CONSTRAINT_DRAG_SESSION::Matches( const CONSTRAINT_MEMBER& aDragged ) const
{
    return m_adapter && m_dragged.m_item == aDragged.m_item
           && m_dragged.m_anchor == aDragged.m_anchor && m_dragged.m_index == aDragged.m_index;
}


bool BOARD_CONSTRAINT_DRAG_SESSION::IsExactFeasible( const VECTOR2I& aTarget )
{
    if( !usable() || !rewind() )
        return false;

    bool solved = m_adapter->Solve( m_dragged, aTarget, false );
    std::optional<VECTOR2I> resolved = solved ? m_adapter->AnchorPosition( m_dragged ) : std::nullopt;
    bool quantizedValid = resolved && *resolved == aTarget && m_adapter->QuantizedRelationsSatisfied();
    rewind();
    return quantizedValid;
}


SNAP_RESULT BOARD_CONSTRAINT_DRAG_SESSION::ResolveCandidates(
        const SNAP_SOURCE_CONTEXT& aContext, const std::vector<SNAP_CANDIDATE>& aCandidates )
{
    SNAP_RESULT result = startResult( aContext );

    if( result.status != SNAP_RESULT_STATUS::SUCCESS || aCandidates.empty() )
        return result;

    if( !rewind() )
    {
        result.status = SNAP_RESULT_STATUS::INCOMPATIBLE;
        return result;
    }

    if( !m_adapter->SolveSnapRelations( m_dragged, aCandidates, aContext.sourcePoint ) )
    {
        rewind();
        result.status = SNAP_RESULT_STATUS::INCOMPATIBLE;
        return result;
    }

    std::optional<VECTOR2I> resolved = m_adapter->AnchorPosition( m_dragged );

    if( !resolved )
    {
        rewind();
        result.status = SNAP_RESULT_STATUS::INVALID_GEOMETRY;
        return result;
    }

    result.position = *resolved;

    const auto candidateResidual =
            [&]( const SNAP_CANDIDATE& aCandidate ) -> std::optional<double>
            {
                VECTOR2D point( result.position );

                switch( aCandidate.relation )
                {
                case SNAP_RELATION::COINCIDENCE:
                case SNAP_RELATION::TANGENT:
                case SNAP_RELATION::NORMAL:
                    return ( point - aCandidate.origin ).EuclideanNorm();

                case SNAP_RELATION::X_COORDINATE:
                case SNAP_RELATION::GRID_X:
                    return std::abs( point.x - aCandidate.origin.x );

                case SNAP_RELATION::Y_COORDINATE:
                case SNAP_RELATION::GRID_Y:
                    return std::abs( point.y - aCandidate.origin.y );

                case SNAP_RELATION::BBOX_ALIGNMENT:
                case SNAP_RELATION::BBOX_EQUAL_GAP:
                    if( aCandidate.direction.x != 0.0 )
                        return std::abs( point.x - aCandidate.origin.x );

                    if( aCandidate.direction.y != 0.0 )
                        return std::abs( point.y - aCandidate.origin.y );

                    return std::nullopt;

                case SNAP_RELATION::POINT_ON_LINE:
                case SNAP_RELATION::POINT_ON_RAY:
                case SNAP_RELATION::POINT_ON_SEGMENT:
                case SNAP_RELATION::ANGLE:
                {
                    double divisor = aCandidate.direction.SquaredEuclideanNorm();

                    if( divisor <= 1e-12 )
                        return std::nullopt;

                    VECTOR2D offset = point - aCandidate.origin;
                    double parameter = offset.Dot( aCandidate.direction ) / divisor;

                    if( aCandidate.relation == SNAP_RELATION::POINT_ON_RAY && parameter < 0.0 )
                        return std::nullopt;

                    if( aCandidate.relation == SNAP_RELATION::POINT_ON_SEGMENT
                        && ( parameter < 0.0 || parameter > 1.0 ) )
                    {
                        return std::nullopt;
                    }

                    return std::abs( offset.x * aCandidate.direction.y
                                     - offset.y * aCandidate.direction.x )
                           / std::sqrt( divisor );
                }

                case SNAP_RELATION::POINT_ON_CIRCLE:
                case SNAP_RELATION::POINT_ON_ARC:
                {
                    if( !aCandidate.manifold )
                        return std::nullopt;

                    if( const CIRCLE* circle = std::get_if<CIRCLE>( &*aCandidate.manifold ) )
                    {
                        return std::abs( result.position.Distance( circle->Center )
                                         - circle->Radius );
                    }

                    if( const SHAPE_ARC* arc = std::get_if<SHAPE_ARC>( &*aCandidate.manifold ) )
                    {
                        if( !arc->Collide( result.position, 2 ) )
                            return std::nullopt;

                        return std::abs( result.position.Distance( arc->GetCenter() )
                                         - arc->GetRadius() );
                    }

                    return std::nullopt;
                }
                }

                return std::nullopt;
            };

    for( const SNAP_CANDIDATE& candidate : aCandidates )
    {
        std::optional<double> residual = candidateResidual( candidate );
        bool discrete = candidate.relation == SNAP_RELATION::COINCIDENCE
                        || candidate.relation == SNAP_RELATION::TANGENT
                        || candidate.relation == SNAP_RELATION::NORMAL
                        || candidate.relation == SNAP_RELATION::X_COORDINATE
                        || candidate.relation == SNAP_RELATION::Y_COORDINATE
                        || candidate.relation == SNAP_RELATION::GRID_X
                        || candidate.relation == SNAP_RELATION::GRID_Y
                        || candidate.relation == SNAP_RELATION::BBOX_ALIGNMENT
                        || candidate.relation == SNAP_RELATION::BBOX_EQUAL_GAP;

        if( !residual || ( discrete ? *residual != 0.0 : *residual > 2.0 ) )
        {
            rewind();
            result.status = SNAP_RESULT_STATUS::INCOMPATIBLE;
            return result;
        }

        accept( result, candidate, *residual );
    }

    if( !m_adapter->QuantizedRelationsSatisfied() )
        result.status = SNAP_RESULT_STATUS::INCOMPATIBLE;

    rewind();
    return result;
}


CONSTRAINT_DIAGNOSIS BOARD_CONSTRAINT_DRAG_SESSION::Solve(
        const VECTOR2I& aCursor, std::vector<PCB_SHAPE*>* aModified,
        const std::function<void( BOARD_ITEM* )>& aBeforeModify, bool aIncludeDragged,
        bool aStabilize, const std::set<KIID>& aEdited,
        const std::optional<std::pair<CONSTRAINT_MEMBER, VECTOR2I>>& aCoDragged )
{
    CONSTRAINT_DIAGNOSIS diag;

    if( !rewind() )
        return diag;

    const auto notifyModify = [&]( BOARD_ITEM* aItem )
    {
        if( ( aIncludeDragged || aItem != m_draggedShape ) && aBeforeModify )
            aBeforeModify( aItem );
    };

    if( m_baseConflict )
    {
        applyBoardBaseline( notifyModify );
        return m_adapter->Diagnose();
    }

    if( !m_adapter->Solve( m_dragged, aCursor, aStabilize, aEdited, aCoDragged ) )
    {
        applyBoardBaseline( notifyModify );
        return diag;
    }

    std::vector<PCB_SHAPE*> changed = m_adapter->Apply( notifyModify );

    m_adapter->ApplyReferenceValues( aBeforeModify );
    m_baseline = m_adapter->Snapshot();
    m_boardBaseline = m_baseline;
    diag = m_adapter->Diagnose();
    diag.solved = true;

    if( aModified )
    {
        std::ranges::copy_if( changed, std::back_inserter( *aModified ),
                              [&]( const PCB_SHAPE* aShape )
                              {
                                  return aIncludeDragged || aShape != m_draggedShape;
                              } );
    }

    return diag;
}


CONSTRAINT_DIAGNOSIS SolveCluster( BOARD* aBoard, const CONSTRAINT_MEMBER& aDragged, const VECTOR2I& aCursor,
                                   std::vector<PCB_SHAPE*>*                  aModified,
                                   const std::function<void( BOARD_ITEM* )>& aBeforeModify, bool aIncludeDragged,
                                   bool aStabilize, const std::set<KIID>& aEdited,
                                   const std::optional<std::pair<CONSTRAINT_MEMBER, VECTOR2I>>& aCoDragged,
                                   const std::set<KIID>& aFixedShapes, bool aHoldDraggedRigid )
{
    CONSTRAINT_DIAGNOSIS diag;

    if( !aBoard )
        return diag;

    // The cluster is the connected component of the shape<->constraint graph containing the
    // dragged shape, since a constraint links the shapes of all its members.
    auto shapeToConstraints = buildShapeConstraintMap( aBoard, CollectResolvedConstraints( aBoard ) );

    std::unordered_set<KIID>     clusterShapes;
    std::vector<PCB_CONSTRAINT*> clusterConstraints;
    collectConstraintCluster( shapeToConstraints, aDragged.m_item, clusterShapes, clusterConstraints );

    std::vector<PCB_SHAPE*>          shapes = resolveClusterShapes( aBoard, clusterShapes );
    std::vector<PCB_DIMENSION_BASE*> dimensions = resolveClusterDimensions( aBoard, clusterShapes );
    std::vector<PAD*>                pads = resolveClusterPads( aBoard, clusterShapes );

    if( ( shapes.empty() && dimensions.empty() && pads.empty() ) || clusterConstraints.empty() )
        return diag;

    BOARD_CONSTRAINT_ADAPTER adapter;

    if( !adapter.Build( shapes, clusterConstraints, &aFixedShapes, dimensions, pads ) )
        return diag;

    bool solved = adapter.Solve( aDragged, aCursor, aStabilize, aEdited, aCoDragged, aHoldDraggedRigid );

    if( !solved )
        return diag;   // leave geometry untouched on a failed/diverged solve

    PCB_SHAPE* draggedShape = dynamic_cast<PCB_SHAPE*>( aBoard->ResolveItem( aDragged.m_item, true ) );

    // Stage each neighbor (not the dragged shape, which the caller stages itself) just before
    // its geometry is written, so the whole re-derivation is one undoable transaction.
    std::vector<PCB_SHAPE*> changed = adapter.Apply(
            [&]( BOARD_ITEM* aItem )
            {
                if( ( aIncludeDragged || aItem != draggedShape ) && aBeforeModify )
                    aBeforeModify( aItem );
            } );

    adapter.ApplyReferenceValues( aBeforeModify );

    diag = adapter.Diagnose();
    diag.solved = true;

    if( aModified )
    {
        std::ranges::copy_if( changed, std::back_inserter( *aModified ),
                              [&]( const PCB_SHAPE* aShape )
                              { return aIncludeDragged || aShape != draggedShape; } );
    }

    return diag;
}


std::set<KIID> ConstraintReferenceShapes( BOARD* aBoard, const PCB_CONSTRAINT* aConstraint )
{
    if( !aBoard || !aConstraint )
        return {};

    PCB_CONSTRAINT_TYPE type = aConstraint->GetConstraintType();

    if( type != PCB_CONSTRAINT_TYPE::POINT_ON_LINE && type != PCB_CONSTRAINT_TYPE::MIDPOINT )
        return {};

    const std::vector<CONSTRAINT_MEMBER>& members = aConstraint->GetMembers();

    if( members.size() != 2 || members.front().m_item == members.back().m_item )
        return {};

    // Build freezes shapes only, so a reference it cannot freeze must not be named as one.
    if( members.back().m_anchor != CONSTRAINT_ANCHOR::WHOLE
        || !dynamic_cast<PCB_SHAPE*>( aBoard->ResolveItem( members.back().m_item, true ) ) )
    {
        return {};
    }

    // Freezing the line as well would leave nothing able to move, so let the line move to the point.
    if( ConstraintItemIsLocked( aBoard->ResolveItem( members.front().m_item, true ) ) )
        return {};

    auto pinsThePoint = [&]( const PCB_CONSTRAINT* aOther )
    {
        return aOther->GetConstraintType() == PCB_CONSTRAINT_TYPE::FIXED_POSITION && !aOther->GetMembers().empty()
               && aOther->GetMembers().front() == members.front();
    };

    if( std::ranges::any_of( CollectResolvedConstraints( aBoard ), pinsThePoint ) )
        return {};

    return { members.back().m_item };
}


CONSTRAINT_DIAGNOSIS ApplyConstraintImmediately( BOARD* aBoard, const PCB_CONSTRAINT* aConstraint,
                                                 std::vector<PCB_SHAPE*>*                  aModified,
                                                 const std::function<void( BOARD_ITEM* )>& aBeforeModify,
                                                 const std::set<KIID>&                     aFixedShapes )
{
    if( !aBoard || !aConstraint || aConstraint->GetMembers().empty() )
        return {};

    // Pin the first member's anchor where it is; the solver moves the rest of the cluster (and the
    // pinned shape's own free geometry) to meet the new relation.  A WHOLE member is pinned at the
    // shape's first concrete anchor -- START for a segment/arc, CENTER for a circle.
    CONSTRAINT_MEMBER pin = aConstraint->GetMembers().front();

    if( pin.m_anchor == CONSTRAINT_ANCHOR::WHOLE )
    {
        PCB_SHAPE* shape = dynamic_cast<PCB_SHAPE*>( aBoard->ResolveItem( pin.m_item, true ) );

        if( !shape )
            return {};

        std::vector<CONSTRAINT_ANCHOR_POINT> anchors = ConstraintShapeAnchors( shape );

        if( anchors.empty() )
            return {};

        pin.m_anchor = anchors.front().anchor;
        pin.m_index = anchors.front().index;
    }

    std::optional<VECTOR2I> pos = ConstraintAnchorPosition( aBoard, pin );

    if( !pos )
        return {};

    // The pinned shape itself can move (e.g. a fixed-length segment's far end), and the caller does
    // not stage it separately, so report it too.
    return SolveCluster( aBoard, pin, *pos, aModified, aBeforeModify, /* aIncludeDragged */ true,
                         /* aStabilize */ true, /* aEdited */ {}, /* aCoDragged */ std::nullopt, aFixedShapes,
                         /* aHoldDraggedRigid */ !aFixedShapes.empty() );
}


void ReSolveShapeClusters( BOARD* aBoard, const std::vector<PCB_SHAPE*>& aShapes, std::vector<PCB_SHAPE*>* aModified,
                           const std::function<void( BOARD_ITEM* )>& aBeforeModify )
{
    if( !aBoard )
        return;

    auto shapeToConstraints = buildShapeConstraintMap( aBoard, CollectResolvedConstraints( aBoard ) );

    // Solve each affected cluster once, no matter how many of its shapes were edited.
    std::set<KIID> visited;

    for( PCB_SHAPE* shape : aShapes )
    {
        if( !shape || visited.contains( shape->m_Uuid ) || !shapeToConstraints.contains( shape->m_Uuid ) )
            continue;

        std::unordered_set<KIID>     clusterShapes;
        std::vector<PCB_CONSTRAINT*> clusterConstraints;
        collectConstraintCluster( shapeToConstraints, shape->m_Uuid, clusterShapes, clusterConstraints, &visited );

        std::vector<CONSTRAINT_ANCHOR_POINT> anchors = ConstraintShapeAnchors( shape );

        if( anchors.empty() )
            continue;

        // Every edited shape that fell into this cluster must stay free only the untouched
        // neighbours get stay-put pins solving from a single seed would pin the others back
        std::set<KIID> edited;

        for( PCB_SHAPE* other : aShapes )
        {
            if( other && clusterShapes.contains( other->m_Uuid ) )
                edited.insert( other->m_Uuid );
        }

        SolveCluster( aBoard, { shape->m_Uuid, anchors.front().anchor, anchors.front().index }, anchors.front().pos,
                      aModified, aBeforeModify,
                      /* aIncludeDragged */ true, /* aStabilize */ false, edited );
    }
}


void SwapReversedArcAnchors( BOARD* aBoard, const std::vector<PCB_SHAPE*>& aShapes,
                             const std::function<void( BOARD_ITEM* )>& aBeforeModify )
{
    if( !aBoard )
        return;

    std::set<KIID> swapped;

    for( const PCB_SHAPE* shape : aShapes )
    {
        if( !shape )
            continue;

        // Mirroring always reverses an elliptical arc but only sometimes a circular one
        if( shape->GetShape() == SHAPE_T::ELLIPSE_ARC || ( shape->GetShape() == SHAPE_T::ARC && shape->EndsSwapped() ) )
            swapped.insert( shape->m_Uuid );
    }

    if( swapped.empty() )
        return;

    for( PCB_CONSTRAINT* constraint : CollectResolvedConstraints( aBoard ) )
    {
        const auto isSwappedEnd = [&]( const CONSTRAINT_MEMBER& aMember )
        {
            return swapped.contains( aMember.m_item )
                   && ( aMember.m_anchor == CONSTRAINT_ANCHOR::START || aMember.m_anchor == CONSTRAINT_ANCHOR::END );
        };

        if( !std::ranges::any_of( constraint->GetMembers(), isSwappedEnd ) )
            continue;

        if( aBeforeModify )
            aBeforeModify( constraint );

        for( CONSTRAINT_MEMBER& member : constraint->Members() )
        {
            if( isSwappedEnd( member ) )
            {
                member.m_anchor = member.m_anchor == CONSTRAINT_ANCHOR::START ? CONSTRAINT_ANCHOR::END
                                                                               : CONSTRAINT_ANCHOR::START;
            }
        }
    }
}


bool ReSolveShapeClustersHoldingEdited( BOARD* aBoard, const std::vector<BOARD_ITEM*>& aEditedItems,
                                        std::vector<PCB_SHAPE*>*                  aModified,
                                        const std::function<void( BOARD_ITEM* )>& aBeforeModify,
                                        bool                                      aTranslated )
{
    if( !aBoard )
        return false;

    auto           shapeToConstraints = buildShapeConstraintMap( aBoard, CollectResolvedConstraints( aBoard ) );
    std::set<KIID> visited;
    std::vector<std::unique_ptr<BOARD_CONSTRAINT_ADAPTER>> solvedClusters;

    // A properties edit is authoritative since the user typed exact values so every edited shape
    // is held fixed across all its DOF and only constrained neighbours move to satisfy relations
    std::set<KIID> fixed;

    for( BOARD_ITEM* item : aEditedItems )
    {
        if( item )
            fixed.insert( item->m_Uuid );
    }

    for( BOARD_ITEM* seed : aEditedItems )
    {
        if( !seed || visited.contains( seed->m_Uuid ) || !shapeToConstraints.contains( seed->m_Uuid ) )
            continue;

        std::unordered_set<KIID>     clusterShapes;
        std::vector<PCB_CONSTRAINT*> clusterConstraints;
        collectConstraintCluster( shapeToConstraints, seed->m_Uuid, clusterShapes, clusterConstraints, &visited );

        std::vector<PCB_SHAPE*>          shapes = resolveClusterShapes( aBoard, clusterShapes );
        std::vector<PCB_DIMENSION_BASE*> dimensions = resolveClusterDimensions( aBoard, clusterShapes );
        std::vector<PAD*>                pads = resolveClusterPads( aBoard, clusterShapes );

        if( ( shapes.empty() && dimensions.empty() && pads.empty() ) || clusterConstraints.empty() )
            continue;

        auto adapter = std::make_unique<BOARD_CONSTRAINT_ADAPTER>();

        if( !adapter->Build( shapes, clusterConstraints, &fixed, dimensions, pads ) )
            return false;

        // A cluster translated whole carries any base conflict along unchanged, as in the rigid session
        if( aTranslated && adapter->TravelsWhole( fixed ) )
            continue;

        if( !adapter->Solve( true ) || !adapter->CurrentRelationsSatisfied() )
            return false;

        solvedClusters.push_back( std::move( adapter ) );
    }

    for( const std::unique_ptr<BOARD_CONSTRAINT_ADAPTER>& adapter : solvedClusters )
    {
        std::vector<PCB_SHAPE*> changed = adapter->Apply( aBeforeModify );

        // Driven reference values re-measure against the held geometry so a dimension bound to an
        // edited shape reads its new size instead of the stale one
        adapter->ApplyReferenceValues( aBeforeModify );

        if( aModified )
            aModified->insert( aModified->end(), changed.begin(), changed.end() );
    }

    return true;
}


void ReSolveAfterShapeResize( BOARD* aBoard, PCB_SHAPE* aShape, std::vector<PCB_SHAPE*>* aModified,
                              const std::function<void( BOARD_ITEM* )>& aBeforeModify )
{
    if( !aBoard || !aShape )
        return;

    auto shapeToConstraints = buildShapeConstraintMap( aBoard, CollectResolvedConstraints( aBoard ) );

    if( !shapeToConstraints.contains( aShape->m_Uuid ) )
        return;

    std::unordered_set<KIID>     clusterShapes;
    std::vector<PCB_CONSTRAINT*> clusterConstraints;
    collectConstraintCluster( shapeToConstraints, aShape->m_Uuid, clusterShapes, clusterConstraints );

    std::vector<PCB_SHAPE*>          shapes = resolveClusterShapes( aBoard, clusterShapes );
    std::vector<PCB_DIMENSION_BASE*> dimensions = resolveClusterDimensions( aBoard, clusterShapes );
    std::vector<PAD*>                pads = resolveClusterPads( aBoard, clusterShapes );

    if( shapes.empty() || clusterConstraints.empty() )
        return;

    BOARD_CONSTRAINT_ADAPTER adapter;

    if( !adapter.Build( shapes, clusterConstraints, nullptr, dimensions, pads )
        || !adapter.SolveAfterResize( aShape->m_Uuid ) )
    {
        return;
    }

    std::vector<PCB_SHAPE*> changed = adapter.Apply(
            [&]( BOARD_ITEM* aChanged )
            {
                if( aBeforeModify )
                    aBeforeModify( aChanged );
            } );

    adapter.ApplyReferenceValues( aBeforeModify );

    if( aModified )
        aModified->insert( aModified->end(), changed.begin(), changed.end() );
}


// Diagnose one cluster in isolation an unbuildable cluster with no resolvable members or no
// constraints contributes nothing so its result stays empty
static CLUSTER_DIAGNOSIS diagnoseSingleCluster( BOARD*                              aBoard,
                                                const std::unordered_set<KIID>&     aClusterShapes,
                                                const std::vector<PCB_CONSTRAINT*>& aClusterConstraints,
                                                const std::unordered_set<KIID>&     aOnBoard )
{
    CLUSTER_DIAGNOSIS result;

    std::vector<PCB_SHAPE*>          shapes = resolveClusterShapes( aBoard, aClusterShapes, &aOnBoard );
    std::vector<PCB_DIMENSION_BASE*> dimensions = resolveClusterDimensions( aBoard, aClusterShapes, &aOnBoard );
    std::vector<PAD*>                pads = resolveClusterPads( aBoard, aClusterShapes, &aOnBoard );

    BOARD_CONSTRAINT_ADAPTER adapter;

    if( ( shapes.empty() && dimensions.empty() && pads.empty() ) || aClusterConstraints.empty()
        || !adapter.Build( shapes, aClusterConstraints, nullptr, dimensions, pads ) )
    {
        return result;
    }

    // A constraint Build() could not map (e.g. a shape was changed to an incompatible kind) is not
    // enforced; flag it so the user sees it is broken rather than silently ignored.
    result.erroredUnmapped = adapter.UnmappedConstraints();

    // Solve first so the residual check sees a real contradiction not an unsolved constraint a
    // contradictory cluster deliberately diverges here since the stabilize holds forbid the escape
    adapter.Solve( true );

    CONSTRAINT_DIAGNOSIS diag = adapter.Diagnose();

    if( diag.IsOverConstrained() )
        result.state = CONSTRAINT_STATE::OVER_CONSTRAINED;
    else if( diag.IsUnderConstrained() )
        result.state = CONSTRAINT_STATE::UNDER_CONSTRAINED;
    else
        result.state = CONSTRAINT_STATE::WELL_CONSTRAINED;

    for( PCB_SHAPE* shape : shapes )
        result.shapeIds.push_back( shape->m_Uuid );

    // Bound dimensions join their cluster's verdict so the overlay can mark them; a free dimension
    // never reaches a cluster and so keeps no state.
    for( PCB_DIMENSION_BASE* dimension : dimensions )
        result.dimensionIds.push_back( dimension->m_Uuid );

    for( PAD* pad : pads )
        result.padIds.push_back( pad->m_Uuid );

    if( diag.freeDof > 0 )
        result.freeDof = diag.freeDof;

    result.conflicting = diag.conflicting;
    result.redundant = diag.redundant;

    return result;
}


// Fold one cluster's verdict into the board-wide result an empty unbuildable cluster leaves
// aResult untouched
static void assembleClusterInto( BOARD_CONSTRAINT_DIAGNOSTICS& aResult, const CLUSTER_DIAGNOSIS& aCluster )
{
    for( const KIID& id : aCluster.shapeIds )
        aResult.shapeStates[id] = aCluster.state;

    for( const KIID& id : aCluster.dimensionIds )
        aResult.shapeStates[id] = aCluster.state;

    for( const KIID& id : aCluster.padIds )
        aResult.shapeStates[id] = aCluster.state;

    aResult.totalFreeDof += aCluster.freeDof;

    aResult.conflicting.insert( aResult.conflicting.end(), aCluster.conflicting.begin(),
                                aCluster.conflicting.end() );
    aResult.redundant.insert( aResult.redundant.end(), aCluster.redundant.begin(),
                              aCluster.redundant.end() );
    aResult.errored.insert( aResult.errored.end(), aCluster.erroredUnmapped.begin(),
                            aCluster.erroredUnmapped.end() );
}


// A constraint with a dangling member is unmappable so it can be flagged by both the adjacency
// scan and Build report each errored constraint once here
static void dedupErrored( BOARD_CONSTRAINT_DIAGNOSTICS& aResult )
{
    std::sort( aResult.errored.begin(), aResult.errored.end() );
    aResult.errored.erase( std::unique( aResult.errored.begin(), aResult.errored.end() ),
                           aResult.errored.end() );
}


BOARD_CONSTRAINT_DIAGNOSTICS DiagnoseBoardConstraints( BOARD* aBoard )
{
    BOARD_CONSTRAINT_DIAGNOSTICS result;

    if( !aBoard )
        return result;

    std::vector<PCB_CONSTRAINT*> boardConstraints = CollectResolvedConstraints( aBoard );

    if( boardConstraints.empty() )
        return result;

    std::unordered_set<KIID> onBoard = CollectMemberCandidateIds( aBoard );

    CONSTRAINT_GRAPH shapeToConstraints =
            buildShapeConstraintMap( aBoard, boardConstraints, &result.errored, &onBoard );

    std::set<KIID> visitedShapes;

    for( const auto& [seedShape, seedConstraints] : shapeToConstraints.byMember )
    {
        if( visitedShapes.contains( seedShape ) )
            continue;

        std::unordered_set<KIID>     clusterShapes;
        std::vector<PCB_CONSTRAINT*> clusterConstraints;
        collectConstraintCluster( shapeToConstraints, seedShape, clusterShapes, clusterConstraints,
                                  &visitedShapes );

        assembleClusterInto( result,
                             diagnoseSingleCluster( aBoard, clusterShapes, clusterConstraints, onBoard ) );
    }

    dedupErrored( result );

    return result;
}


// Boost-style mix so a change in any hashed field changes the cluster hash
static void hashCombine( std::size_t& aSeed, std::size_t aValue )
{
    aSeed ^= aValue + 0x9e3779b97f4a7c15ULL + ( aSeed << 6 ) + ( aSeed >> 2 );
}


static void hashInt( std::size_t& aSeed, long long aValue )
{
    hashCombine( aSeed, static_cast<std::size_t>( aValue ) );
}


static void hashDouble( std::size_t& aSeed, double aValue )
{
    // Hash the exact bit pattern so any coordinate or value change invalidates the cache folding
    // both 32-bit halves so a double change is never lost where size_t is only 32 bits wide
    std::uint64_t bits = 0;
    static_assert( sizeof( bits ) == sizeof( aValue ) );
    std::memcpy( &bits, &aValue, sizeof( bits ) );
    hashCombine( aSeed, static_cast<std::size_t>( bits & 0xFFFFFFFFULL ) );
    hashCombine( aSeed, static_cast<std::size_t>( bits >> 32 ) );
}


static void hashPoint( std::size_t& aSeed, const VECTOR2I& aPoint )
{
    hashInt( aSeed, aPoint.x );
    hashInt( aSeed, aPoint.y );
}


static void hashKiid( std::size_t& aSeed, const KIID& aId )
{
    hashCombine( aSeed, std::hash<KIID>{}( aId ) );
}


// Hash every solve input a PCB_SHAPE contributes dispatched by kind so no getter is called on a
// shape type it asserts for since GetRadius and GetCenter are unimplemented for the wrong kinds
static void hashShape( std::size_t& aSeed, const PCB_SHAPE* aShape )
{
    hashInt( aSeed, static_cast<int>( aShape->GetShape() ) );

    // Build freezes a locked shape including via its parent footprint so the lock state changes
    // the solve even when the geometry does not
    hashInt( aSeed, ConstraintItemIsLocked( aShape ) ? 1 : 0 );

    switch( aShape->GetShape() )
    {
    case SHAPE_T::SEGMENT:
    case SHAPE_T::RECTANGLE:
        hashPoint( aSeed, aShape->GetStart() );
        hashPoint( aSeed, aShape->GetEnd() );
        break;

    case SHAPE_T::BEZIER:
        hashPoint( aSeed, aShape->GetStart() );
        hashPoint( aSeed, aShape->GetEnd() );
        hashPoint( aSeed, aShape->GetBezierC1() );
        hashPoint( aSeed, aShape->GetBezierC2() );
        break;

    case SHAPE_T::CIRCLE:
        hashPoint( aSeed, aShape->GetCenter() );
        hashInt( aSeed, aShape->GetRadius() );
        break;

    case SHAPE_T::POLY:
    {
        const SHAPE_POLY_SET& poly = aShape->GetPolyShape();

        // The outline hole and arc counts gate ingestion so any of them changing must invalidate
        // even when no vertex moved
        hashInt( aSeed, poly.OutlineCount() );

        if( poly.OutlineCount() > 0 )
        {
            hashInt( aSeed, poly.HoleCount( 0 ) );

            const SHAPE_LINE_CHAIN& outline = poly.COutline( 0 );

            hashInt( aSeed, static_cast<long long>( outline.ArcCount() ) );

            for( int i = 0; i < outline.PointCount(); ++i )
                hashPoint( aSeed, outline.CPoint( i ) );
        }

        break;
    }

    case SHAPE_T::ARC:
        hashPoint( aSeed, aShape->GetStart() );
        hashPoint( aSeed, aShape->GetEnd() );
        hashPoint( aSeed, aShape->GetCenter() );
        hashInt( aSeed, aShape->GetRadius() );
        break;

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        hashPoint( aSeed, aShape->GetEllipseCenter() );
        hashInt( aSeed, aShape->GetEllipseMajorRadius() );
        hashInt( aSeed, aShape->GetEllipseMinorRadius() );
        hashDouble( aSeed, aShape->GetEllipseRotation().AsRadians() );

        if( aShape->GetShape() == SHAPE_T::ELLIPSE_ARC )
        {
            hashPoint( aSeed, aShape->GetStart() );
            hashPoint( aSeed, aShape->GetEnd() );
            hashDouble( aSeed, aShape->GetEllipseStartAngle().AsRadians() );
            hashDouble( aSeed, aShape->GetEllipseEndAngle().AsRadians() );
        }

        break;

    default:
        // Build reads the front shape start for the cluster normalization origin even when the kind
        // is unmapped so a change there can still shift the solve hash it here too
        hashPoint( aSeed, aShape->GetStart() );
        break;
    }
}


static void hashDimension( std::size_t& aSeed, const PCB_DIMENSION_BASE* aDimension )
{
    hashInt( aSeed, static_cast<int>( aDimension->Type() ) );
    hashPoint( aSeed, aDimension->GetStart() );
    hashPoint( aSeed, aDimension->GetEnd() );

    // An orthogonal dimension driving length fixes the axis its orientation selects so a
    // horizontal to vertical flip changes the solve without moving the endpoints
    if( aDimension->Type() == PCB_DIM_ORTHOGONAL_T )
    {
        hashInt( aSeed, static_cast<int>(
                                static_cast<const PCB_DIM_ORTHOGONAL*>( aDimension )->GetOrientation() ) );
    }
}


static void hashConstraint( std::size_t& aSeed, const PCB_CONSTRAINT* aConstraint )
{
    hashKiid( aSeed, aConstraint->m_Uuid );
    hashInt( aSeed, static_cast<int>( aConstraint->GetConstraintType() ) );
    hashInt( aSeed, aConstraint->IsDriving() ? 1 : 0 );
    hashInt( aSeed, aConstraint->HasValue() ? 1 : 0 );

    if( aConstraint->HasValue() )
        hashDouble( aSeed, *aConstraint->GetValue() );

    for( const CONSTRAINT_MEMBER& member : aConstraint->GetMembers() )
    {
        hashKiid( aSeed, member.m_item );
        hashInt( aSeed, static_cast<int>( member.m_anchor ) );
        hashInt( aSeed, member.m_index );
    }
}


// A hash over every input diagnoseSingleCluster would solve on so any geometry value or membership
// change invalidates the cached result err toward hashing more since a missed field leaves it stale
static std::size_t hashCluster( BOARD* aBoard, const std::unordered_set<KIID>& aClusterShapes,
                                const std::vector<PCB_CONSTRAINT*>& aClusterConstraints,
                                const std::unordered_set<KIID>& aOnBoard )
{
    std::size_t seed = 0;

    std::vector<KIID> ids( aClusterShapes.begin(), aClusterShapes.end() );
    std::sort( ids.begin(), ids.end() );

    for( const KIID& id : ids )
    {
        BOARD_ITEM* item = resolveMember( aBoard, &aOnBoard, id );

        if( PCB_SHAPE* shape = dynamic_cast<PCB_SHAPE*>( item ) )
            hashShape( seed, shape );
        else if( PCB_DIMENSION_BASE* dimension = dynamic_cast<PCB_DIMENSION_BASE*>( item ) )
            hashDimension( seed, dimension );
        else if( PAD* pad = dynamic_cast<PAD*>( item ) )
        {
            hashInt( seed, ConstraintItemIsLocked( pad ) ? 1 : 0 );
            hashPoint( seed, pad->GetPosition() );
        }
    }

    std::vector<PCB_CONSTRAINT*> constraints = aClusterConstraints;
    std::sort( constraints.begin(), constraints.end(),
               []( const PCB_CONSTRAINT* aLhs, const PCB_CONSTRAINT* aRhs )
               { return aLhs->m_Uuid < aRhs->m_Uuid; } );

    for( const PCB_CONSTRAINT* constraint : constraints )
        hashConstraint( seed, constraint );

    return seed;
}


void BOARD_CONSTRAINT_DIAGNOSER::Clear()
{
    m_cache.clear();
}


BOARD_CONSTRAINT_DIAGNOSTICS BOARD_CONSTRAINT_DIAGNOSER::Diagnose( BOARD* aBoard )
{
    BOARD_CONSTRAINT_DIAGNOSTICS result;

    if( !aBoard )
    {
        m_cache.clear();
        return result;
    }

    std::vector<PCB_CONSTRAINT*> boardConstraints = CollectResolvedConstraints( aBoard );

    if( boardConstraints.empty() )
    {
        m_cache.clear();
        return result;
    }

    std::unordered_set<KIID> onBoard = CollectMemberCandidateIds( aBoard );

    // The map-scan errored dangling members is recomputed in full every call so it can never go
    // stale however aggressively the per-cluster diagnoses are cached
    CONSTRAINT_GRAPH shapeToConstraints =
            buildShapeConstraintMap( aBoard, boardConstraints, &result.errored, &onBoard );

    std::set<KIID>              visitedShapes;
    std::set<std::vector<KIID>> seenKeys;

    for( const auto& [seedShape, seedConstraints] : shapeToConstraints.byMember )
    {
        if( visitedShapes.contains( seedShape ) )
            continue;

        std::unordered_set<KIID>     clusterShapes;
        std::vector<PCB_CONSTRAINT*> clusterConstraints;
        collectConstraintCluster( shapeToConstraints, seedShape, clusterShapes, clusterConstraints,
                                  &visitedShapes );

        // Clusters partition the board constraints so the sorted constraint-id set uniquely
        // identifies a cluster and stays put across a geometry or value edit the hash catches those
        std::vector<KIID> key;

        for( const PCB_CONSTRAINT* constraint : clusterConstraints )
            key.push_back( constraint->m_Uuid );

        std::sort( key.begin(), key.end() );

        std::size_t hash = hashCluster( aBoard, clusterShapes, clusterConstraints, onBoard );
        auto        it = m_cache.find( key );

        if( it == m_cache.end() || it->second.hash != hash )
        {
            CLUSTER_DIAGNOSIS cluster =
                    diagnoseSingleCluster( aBoard, clusterShapes, clusterConstraints, onBoard );
            m_solveCount++;
            it = m_cache.insert_or_assign( key, CACHE_ENTRY{ hash, std::move( cluster ) } ).first;
        }

        assembleClusterInto( result, it->second.result );
        seenKeys.insert( key );
    }

    // Drop cache entries for clusters no longer present so a stale result can never leak into a
    // later pass that happens to rebuild the same key
    std::erase_if( m_cache, [&seenKeys]( const auto& entry ) { return !seenKeys.contains( entry.first ); } );

    dedupErrored( result );

    return result;
}
