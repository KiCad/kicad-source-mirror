/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2017 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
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

#include <core/kicad_algo.h>
#include <geometry/geometry_utils.h>
#include <geometry/seg.h>               // for SEG
#include <geometry/shape_arc.h>
#include <geometry/shape_circle.h>
#include <geometry/shape_line_chain.h>
#include <geometry/shape_rect.h>
#include <convert_basic_shapes_to_polygon.h>
#include <trigo.h>


std::ostream& operator<<( std::ostream& aStream, const SHAPE_ARC& aArc )
{
    aStream << "Arc( P0=" << aArc.GetP0() << " P1=" << aArc.GetP1() << " Mid=" << aArc.GetArcMid()
            << " Width=" << aArc.GetWidth() << " )";
    return aStream;
}


SHAPE_ARC::SHAPE_ARC( const VECTOR2I& aArcCenter, const VECTOR2I& aArcStartPoint,
                      const EDA_ANGLE& aCenterAngle, int aWidth ) :
        SHAPE( SH_ARC ),
        m_width( aWidth )
{
    m_start = aArcStartPoint;

    VECTOR2D mid = aArcStartPoint;
    VECTOR2D end = aArcStartPoint;
    VECTOR2D center = aArcCenter;

    RotatePoint( mid, center, -aCenterAngle / 2.0 );
    RotatePoint( end, center, -aCenterAngle );

    m_mid = KiROUND( mid );
    m_end = KiROUND( end );

    update_values();
}


SHAPE_ARC::SHAPE_ARC( const VECTOR2I& aArcStart, const VECTOR2I& aArcMid,
                      const VECTOR2I& aArcEnd, int aWidth ) :
        SHAPE( SH_ARC ),
        m_start( aArcStart ),
        m_mid( aArcMid ),
        m_end( aArcEnd ),
        m_width( aWidth )
{
    update_values();
}


SHAPE_ARC::SHAPE_ARC( const SEG& aSegmentA, const SEG& aSegmentB, int aRadius, int aWidth ) :
        SHAPE( SH_ARC )
{
    m_width = aWidth;

    /*
     * Construct an arc that is tangent to two segments with a given radius.
     *
     *               p
     *                A
     *             A   \
     *            /     \
     *           /  . .  \ segB
     *          /.       .\
     *   segA  /     c     \
     *        /             B
     *       /
     *      /
     *     B
     *
     *
     * segA is the fist segment (with its points A and B)
     * segB is the second segment (with its points A and B)
     * p is the point at which segA and segB would intersect if they were projected
     * c is the centre of the arc to be constructed
     * rad is the radius of the arc to be constructed
     *
     * We can create two vectors, between point p and segA /segB
     *    pToA = p - segA.B   //< note that segA.A would also be valid as it is colinear
     *    pToB = p - segB.B   //< note that segB.A would also be valid as it is colinear
     *
     * Let the angle formed by segA and segB be called 'alpha':
     *   alpha = angle( pToA ) - angle( pToB )
     *
     * The distance PC can be computed as
     *   distPC = rad / abs( sin( alpha / 2 ) )
     *
     * The polar angle of the vector PC can be computed as:
     *   anglePC = angle( pToA ) + alpha / 2
     *
     * Therefore:
     *    C.x = P.x + distPC*cos( anglePC )
     *    C.y = P.y + distPC*sin( anglePC )
     */

    OPT_VECTOR2I p = aSegmentA.Intersect( aSegmentB, true, true );

    if( !p || aSegmentA.Length() == 0 || aSegmentB.Length() == 0 )
    {
        // Catch bugs in debug
        wxASSERT_MSG( false, "The input segments do not intersect or one is zero length." );

        // Make a 180 degree arc around aSegmentA in case we end up here in release
        m_start = aSegmentA.A;
        m_end   = aSegmentA.B;
        m_mid   = m_start;

        VECTOR2I arcCenter = aSegmentA.Center();
        RotatePoint( m_mid, arcCenter, ANGLE_90 ); // mid point at 90 degrees
    }
    else
    {
        VECTOR2I pToA = aSegmentA.B - *p;
        VECTOR2I pToB = aSegmentB.B - *p;

        if( pToA.EuclideanNorm() == 0 )
            pToA = aSegmentA.A - *p;

        if( pToB.EuclideanNorm() == 0 )
            pToB = aSegmentB.A - *p;

        EDA_ANGLE pToAangle( pToA );
        EDA_ANGLE pToBangle( pToB );

        EDA_ANGLE alpha = ( pToAangle - pToBangle ).Normalize180();

        double    distPC = (double) aRadius / abs( sin( alpha.AsRadians() / 2 ) );
        EDA_ANGLE angPC  = pToAangle - alpha / 2;
        VECTOR2I  arcCenter;

        arcCenter.x = p->x + KiROUND( distPC * angPC.Cos() );
        arcCenter.y = p->y + KiROUND( distPC * angPC.Sin() );

        // The end points of the arc are the orthogonal projected lines from the line segments
        // to the center of the arc
        m_start = aSegmentA.LineProject( arcCenter );
        m_end = aSegmentB.LineProject( arcCenter );

        //The mid point is rotated start point around center, half the angle of the arc.
        VECTOR2I startVector = m_start - arcCenter;
        VECTOR2I endVector   = m_end - arcCenter;

        EDA_ANGLE startAngle( startVector );
        EDA_ANGLE endAngle( endVector );
        EDA_ANGLE midPointRotAngle = ( startAngle - endAngle ).Normalize180() / 2;

        m_mid = m_start;
        RotatePoint( m_mid, arcCenter, midPointRotAngle );
    }

    update_values();
}


SHAPE_ARC::SHAPE_ARC( const SHAPE_ARC& aOther ) :
        SHAPE( SH_ARC )
{
    m_start = aOther.m_start;
    m_end = aOther.m_end;
    m_mid = aOther.m_mid;
    m_width = aOther.m_width;
    m_bbox = aOther.m_bbox;
    m_center = aOther.m_center;
    m_radius = aOther.m_radius;
    m_centerClamped = aOther.m_centerClamped;
}


SHAPE_ARC::SHAPE_ARC( const SHAPE_ARC& aOther, int aWidth ) :
        SHAPE_ARC( aOther )
{
    m_width = aWidth;
}


SHAPE_ARC& SHAPE_ARC::ConstructFromStartEndAngle( const VECTOR2I& aStart, const VECTOR2I& aEnd,
                                                  const EDA_ANGLE& aAngle, double aWidth )
{
    m_start = aStart;
    m_mid   = aStart;
    m_end   = aEnd;
    m_width = aWidth;

    VECTOR2I center( CalcArcCenter( aStart, aEnd, aAngle ) );

    RotatePoint( m_mid, center, -aAngle / 2.0 );

    update_values();

    return *this;
}


SHAPE_ARC& SHAPE_ARC::ConstructFromStartEndCenter( const VECTOR2I& aStart, const VECTOR2I& aEnd,
                                                   const VECTOR2I& aCenter, bool aClockwise,
                                                   double aWidth )
{
    VECTOR2I startLine = aStart - aCenter;
    VECTOR2I endLine = aEnd - aCenter;

    EDA_ANGLE startAngle( startLine );
    EDA_ANGLE endAngle( endLine );

    startAngle.Normalize();
    endAngle.Normalize();

    EDA_ANGLE angle = endAngle - startAngle;

    if( aClockwise )
        angle = angle.Normalize() - ANGLE_360;
    else
        angle = angle.Normalize();

    m_start = aStart;
    m_end = aEnd;
    m_mid = aStart;

    RotatePoint( m_mid, aCenter, -angle / 2.0 );

    update_values();

    return *this;
}


bool SHAPE_ARC::IsEffectiveLine() const
{
    SEG v1 = SEG( m_start, m_mid );
    SEG v2 = SEG( m_mid, m_end );

    return v1.ApproxCollinear( v2 ) && (v1.B - v1.A).Dot(v2.B - v2.A) > 0;
}


bool SHAPE_ARC::CollisionUsesFullCircle( int aClearance ) const
{
    // A stroked arc is measured against its stroke, and the circle only knows the centerline
    return m_width == 0 && GetCentralAngle().AsDegrees() > 180.0
           && ( m_start - m_end ).SquaredEuclideanNorm() < SEG::Square( aClearance );
}


// Report the closest colliding candidate, not just the last one that collided
static bool collideClosestCandidate( const SHAPE_ARC& aArc, const std::vector<VECTOR2I>& aCandidates, int aClearance,
                                     int* aActual, VECTOR2I* aLocation )
{
    bool     collides = false;
    int      closest = std::numeric_limits<int>::max();
    VECTOR2I nearest;

    for( const VECTOR2I& candidate : aCandidates )
    {
        int      actual = 0;
        VECTOR2I location;

        if( !aArc.Collide( candidate, aClearance, &actual, &location ) )
            continue;

        collides = true;

        if( actual < closest )
        {
            closest = actual;
            nearest = location;
        }

        // Zero cannot be beaten, and if we're not looking for aActual then any collision will do
        if( closest == 0 || !aActual )
            break;
    }

    if( collides )
    {
        if( aActual )
            *aActual = closest;

        if( aLocation )
            *aLocation = nearest;
    }

    return collides;
}


bool SHAPE_ARC::isNearlyStraight() const
{
    // The turn at the mid point is half the arc's angle, which puts this under 180 degrees
    return ( m_centerClamped || m_radius >= (double) std::numeric_limits<int>::max() / 2.0 )
           && ( VECTOR2D( m_mid ) - m_start ).Dot( VECTOR2D( m_end ) - m_mid ) > 0.0;
}


// Chord ends are rounded to whole units, and so are the points found on them
static constexpr double CHORD_ROUNDING = 2.0;


// Unlike the stored radius, this does not depend on a center that is rounded and may be clamped
// Positive for a counter-clockwise arc
static double signedRadius( const VECTOR2D& aStart, const VECTOR2D& aMid, const VECTOR2D& aEnd )
{
    const VECTOR2D startToMid = aMid - aStart;
    const VECTOR2D startToEnd = aEnd - aStart;
    const double   cross = startToMid.Cross( startToEnd );

    if( cross == 0.0 )
        return std::numeric_limits<double>::infinity();

    return startToMid.EuclideanNorm() * ( aEnd - aMid ).EuclideanNorm() * startToEnd.EuclideanNorm()
           / ( 2.0 * cross );
}


static double chordBulge( double aRadius, double aChordLength )
{
    const double halfChordSq = aChordLength * aChordLength / 4.0;
    return halfChordSq / ( std::abs( aRadius ) + sqrt( std::max( 0.0, aRadius * aRadius - halfChordSq ) ) );
}


static VECTOR2D arcPointOverChord( const VECTOR2D& aChordStart, const VECTOR2D& aChordEnd, double aSignedRadius )
{
    const VECTOR2D chord = aChordEnd - aChordStart;
    const double   length = chord.EuclideanNorm();
    const double   offset = std::copysign( chordBulge( aSignedRadius, length ) / length, -aSignedRadius );

    return aChordStart + chord / 2.0 + chord.Perpendicular() * offset;
}


// Points where an arc under 180 degrees runs parallel to an axis, measured from its chord because
// the center may be too far away to leave any precision
static std::vector<VECTOR2D> axisExtremes( const VECTOR2D& aStart, const VECTOR2D& aMid, const VECTOR2D& aEnd )
{
    std::vector<VECTOR2D> extremes;
    const VECTOR2D        chord = aEnd - aStart;
    const double          length = chord.EuclideanNorm();
    const double          radius = signedRadius( aStart, aMid, aEnd );

    if( !std::isfinite( radius ) || length == 0.0 )
        return extremes;

    const double   bulge = chordBulge( radius, length );
    const double   centerToChord = std::abs( radius ) - bulge;
    const VECTOR2D outward = chord.Perpendicular() / std::copysign( length, -radius );

    for( const VECTOR2D& axis : { VECTOR2D( 1, 0 ), VECTOR2D( -1, 0 ), VECTOR2D( 0, 1 ), VECTOR2D( 0, -1 ) } )
    {
        const double cosine = outward.Dot( axis );
        const double sine = std::abs( outward.Cross( axis ) );

        if( cosine <= 0.0 || sine * std::abs( radius ) >= length / 2.0 )
            continue;

        const double   height = bulge + centerToChord * sine * sine / ( 1.0 + cosine );
        const VECTOR2D sideways = ( outward - axis * cosine ) * centerToChord;

        extremes.push_back( aStart + chord / 2.0 + axis * height - sideways );
    }

    return extremes;
}


template <typename NEAREST>
SHAPE_ARC::CHORD_HIT SHAPE_ARC::nearestChord( double aMaxBulge, NEAREST aNearest, double aReach ) const
{
    const bool   isShallow = isNearlyStraight();
    const double radius = isShallow ? signedRadius( m_start, m_mid, m_end ) : m_radius;

    std::vector<std::pair<VECTOR2D, VECTOR2D>> chords = { { m_start, m_mid }, { m_mid, m_end } };

    while( true )
    {
        std::vector<double> distances;
        CHORD_HIT           closest;

        distances.reserve( chords.size() );

        for( const auto& [chordStart, chordEnd] : chords )
        {
            const SEG chord( KiROUND( chordStart ), KiROUND( chordEnd ) );
            VECTOR2I  ptChord;
            VECTOR2I  ptOther;

            distances.push_back( aNearest( chord, ptChord, ptOther ) );

            if( distances.back() < closest.distance )
            {
                closest.distance = distances.back();
                closest.ptArc = ptChord;
                closest.ptOther = ptOther;
            }

            closest.bulge = std::max( closest.bulge, chordBulge( radius, ( chordEnd - chordStart ).EuclideanNorm() ) );
        }

        if( closest.bulge <= aMaxBulge || !isShallow
            || closest.distance > aReach + ceil( closest.bulge + CHORD_ROUNDING ) )
        {
            return closest;
        }

        // Halving a chord quarters its bulge
        // Only chords within two bulges of the closest can hold the closest point of the arc
        std::vector<std::pair<VECTOR2D, VECTOR2D>> halved;
        halved.reserve( chords.size() * 2 );

        for( size_t ii = 0; ii < chords.size(); ++ii )
        {
            if( distances[ii] > closest.distance + 2.0 * ( closest.bulge + CHORD_ROUNDING ) )
                continue;

            const auto& [chordStart, chordEnd] = chords[ii];
            const double bulge = chordBulge( radius, ( chordEnd - chordStart ).EuclideanNorm() );

            // Uneven halves converge at different times, and a chord must not shrink to a point
            if( bulge <= aMaxBulge )
            {
                halved.push_back( chords[ii] );
                continue;
            }

            const VECTOR2D mid = arcPointOverChord( chordStart, chordEnd, radius );

            halved.emplace_back( chordStart, mid );
            halved.emplace_back( mid, chordEnd );
        }

        chords = std::move( halved );
    }
}


static double distanceToSeg( const SEG& aSeg, const SEG& aChord, VECTOR2I& aPtChord, VECTOR2I& aPtSeg )
{
    SEG::ecoord distSq;

    // Measures each candidate against the other segment
    aChord.NearestPoints( aSeg, aPtChord, aPtSeg, distSq );
    return std::sqrt( (double) distSq );
}


static double distanceToPoint( const VECTOR2I& aP, const SEG& aChord, VECTOR2I& aPtChord, VECTOR2I& aPtOther )
{
    aPtChord = aChord.NearestPoint( aP );
    aPtOther = aP;
    return aPtChord.Distance( aP );
}


bool SHAPE_ARC::Collide( const SEG& aSeg, int aClearance, int* aActual, VECTOR2I* aLocation ) const
{
    VECTOR2I center = GetCenter();
    double   radius = ( VECTOR2D( center ) - m_start ).EuclideanNorm();

    // CIRCLE and SHAPE_CIRCLE store radius as int.  When the radius exceeds representable range
    // the arc stands in as a run of chords, which makes this a segment to segment question.
    if( radius >= (double) std::numeric_limits<int>::max() / 2.0 || isNearlyStraight() )
    {
        const CHORD_HIT hit = nearestChord( 100.0,
                [&]( const SEG& aChord, VECTOR2I& aPtChord, VECTOR2I& aPtSeg )
                {
                    return distanceToSeg( aSeg, aChord, aPtChord, aPtSeg );
                },
                (double) aClearance + m_width / 2 );

        const int allowance = (int) ceil( hit.bulge + CHORD_ROUNDING ) + m_width / 2;

        if( hit.distance > (double) aClearance + allowance )
            return false;

        if( aActual )
            *aActual = std::max( 0, KiROUND( hit.distance ) - allowance );

        if( aLocation )
            *aLocation = hit.ptArc;

        return true;
    }

    SHAPE_CIRCLE circle( center, radius );

    if( CollisionUsesFullCircle( aClearance ) )
    {
        ecoord   a_dist_sq = ( aSeg.A - center ).SquaredEuclideanNorm();
        ecoord   b_dist_sq = ( aSeg.B - center ).SquaredEuclideanNorm();
        ecoord   radius_sq = SEG::Square( radius - aClearance );

        if( a_dist_sq < radius_sq && b_dist_sq < radius_sq )
            return false;


        return circle.Collide( aSeg, aClearance, aActual, aLocation );
    }

    // Possible points of the collision are:
    // 1. Intersetion of the segment with the full circle
    // 2. Closest point on the segment to the center of the circle
    // 3. Closest point on the segment to the end points of the arc
    // 4. End points of the segment

    std::vector<VECTOR2I> candidatePts = circle.GetCircle().Intersect( aSeg );

    candidatePts.push_back( aSeg.NearestPoint( center ) );
    candidatePts.push_back( aSeg.NearestPoint( m_start ) );
    candidatePts.push_back( aSeg.NearestPoint( m_end ) );
    candidatePts.push_back( aSeg.A );
    candidatePts.push_back( aSeg.B );

    return collideClosestCandidate( *this, candidatePts, aClearance, aActual, aLocation );
}


int SHAPE_ARC::IntersectLine( const SEG& aSeg, std::vector<VECTOR2I>* aIpsBuffer ) const
{
    if( aSeg.A == aSeg.B )      // One point does not define a line....
        return 0;

    if( GetRadius() >= (double) std::numeric_limits<int>::max() / 2.0 )
        return 0;

    CIRCLE circ( GetCenter(), GetRadius() );

    std::vector<VECTOR2I> intersections = circ.IntersectLine( aSeg );

    const size_t originalSize = aIpsBuffer->size();

    for( const VECTOR2I& intersection : intersections )
    {
        if( sliceContainsPoint( intersection ) )
            aIpsBuffer->push_back( intersection );
    }

    return aIpsBuffer->size() - originalSize;
}


int SHAPE_ARC::Intersect( const CIRCLE& aCircle, std::vector<VECTOR2I>* aIpsBuffer ) const
{
    if( GetRadius() >= (double) std::numeric_limits<int>::max() / 2.0 )
        return 0;

    CIRCLE thiscirc( GetCenter(), GetRadius() );

    std::vector<VECTOR2I> intersections = thiscirc.Intersect( aCircle );

    const size_t originalSize = aIpsBuffer->size();

    for( const VECTOR2I& intersection : intersections )
    {
        if( sliceContainsPoint( intersection ) )
            aIpsBuffer->push_back( intersection );
    }

    return aIpsBuffer->size() - originalSize;
}


int SHAPE_ARC::Intersect( const SHAPE_ARC& aArc, std::vector<VECTOR2I>* aIpsBuffer ) const
{
    if( GetRadius() >= (double) std::numeric_limits<int>::max() / 2.0
        || aArc.GetRadius() >= (double) std::numeric_limits<int>::max() / 2.0 )
    {
        return 0;
    }

    CIRCLE thiscirc( GetCenter(), GetRadius() );
    CIRCLE othercirc( aArc.GetCenter(), aArc.GetRadius() );

    std::vector<VECTOR2I> intersections = thiscirc.Intersect( othercirc );

    const size_t originalSize = aIpsBuffer->size();

    for( const VECTOR2I& intersection : intersections )
    {
        if( sliceContainsPoint( intersection ) && aArc.sliceContainsPoint( intersection ) )
            aIpsBuffer->push_back( intersection );
    }

    return aIpsBuffer->size() - originalSize;
}


void SHAPE_ARC::update_values()
{
    m_center = CalcArcCenter( m_start, m_mid, m_end );
    m_radius = std::sqrt( ( VECTOR2D( m_start ) - m_center ).SquaredEuclideanNorm() );

    // Only a center this far out can have been clamped, which spares most arcs the exact check
    m_centerClamped = std::max( std::abs( (double) m_center.x ), std::abs( (double) m_center.y ) ) > INT_MAX / 2
                      && IsStraightArc( m_start, m_mid, m_end );

    std::vector<VECTOR2I> points;
    // Put start, mid, and end points in the point list
    points.push_back( m_start );
    points.push_back( m_mid );
    points.push_back( m_end );

    EDA_ANGLE start_angle = GetStartAngle();
    EDA_ANGLE end_angle = start_angle + GetCentralAngle();

    // we always count quadrants clockwise (increasing angle)
    if( start_angle > end_angle )
        std::swap( start_angle, end_angle );

    int quad_angle_start = std::ceil( start_angle.AsDegrees() / 90.0 );
    int quad_angle_end = std::floor( end_angle.AsDegrees() / 90.0 );

    // A clamped center or an oversized radius puts the quadrant points in the wrong place
    if( isNearlyStraight() )
    {
        for( const VECTOR2D& extreme : axisExtremes( m_start, m_mid, m_end ) )
            points.push_back( KiROUND( extreme ) );
    }
    else if( m_radius < (double)INT_MAX/2.0 )
    {
        const int radius = KiROUND( m_radius );

        // count through quadrants included in arc
        for( int quad_angle = quad_angle_start; quad_angle <= quad_angle_end; ++quad_angle )
        {
            VECTOR2I quad_pt = m_center;

            switch( quad_angle % 4 )
            {
            case 0:          quad_pt += { radius, 0 };  break;
            case 1: case -3: quad_pt += { 0, radius };  break;
            case 2: case -2: quad_pt += { -radius, 0 }; break;
            case 3: case -1: quad_pt += { 0, -radius }; break;
            default:
                assert( false );
            }

            points.push_back( quad_pt );
        }
    }

    m_bbox.Compute( points );
}


const BOX2I SHAPE_ARC::BBox( int aClearance ) const
{
    BOX2I bbox( m_bbox );

    if( m_width != 0 )
        bbox.Inflate( KiROUND( m_width / 2.0 ) + 1 );

    if( aClearance != 0 )
        bbox.Inflate( aClearance );

    return bbox;
}


VECTOR2I SHAPE_ARC::NearestPoint( const VECTOR2I& aP ) const
{
    const static int s_epsilon = 8;

    const bool isChordRun = isNearlyStraight();
    VECTOR2I   nearestPt;

    if( isChordRun )
    {
        nearestPt = nearestChord( 1.0,
                [&]( const SEG& aChord, VECTOR2I& aPtChord, VECTOR2I& aPtOther )
                {
                    return distanceToPoint( aP, aChord, aPtChord, aPtOther );
                } ).ptArc;
    }
    else
    {
        nearestPt = CIRCLE( GetCenter(), GetRadius() ).NearestPoint( aP );
    }

    if( ( nearestPt - m_start ).SquaredEuclideanNorm() <= s_epsilon )
        return m_start;

    if( ( nearestPt - m_end ).SquaredEuclideanNorm() <= s_epsilon )
        return m_end;

    if( isChordRun || sliceContainsPoint( nearestPt ) )
        return nearestPt;

    if( ( aP - m_start ).SquaredEuclideanNorm() <= ( aP - m_end ).SquaredEuclideanNorm() )
        return m_start;
    else
        return m_end;
}


// Move aPt towards aTarget by aDist without passing it, so an overlap comes back as a
// coincident pair instead of one point shifted past the other
static void nudgeTowards( VECTOR2I& aPt, const VECTOR2I& aTarget, int aDist )
{
    if( aPt.SquaredDistance( aTarget ) <= SEG::Square( aDist ) )
        aPt = aTarget;
    else
        aPt += ( aTarget - aPt ).Resize( aDist );
}


bool SHAPE_ARC::NearestPoints( const SHAPE_CIRCLE& aCircle, VECTOR2I& aPtA, VECTOR2I& aPtB,
                               int64_t& aDistSq ) const
{
    if( GetCenter() == aCircle.GetCenter() && GetRadius() == aCircle.GetRadius() )
    {
        aPtA = aPtB = GetP0();
        aDistSq = 0;
        return true;
    }

    aDistSq = std::numeric_limits<int64_t>::max();

    auto adjustForArcWidth =
            [&]()
            {
                nudgeTowards( aPtA, aPtB, GetWidth() / 2 );
                aDistSq = aPtA.SquaredDistance( aPtB );
            };

    if( isNearlyStraight() )
    {
        const CIRCLE  circle = aCircle.GetCircle();
        const int64_t radiusSq = SEG::Square( circle.Radius );

        const CHORD_HIT hit = nearestChord( 1.0,
                [&]( const SEG& aChord, VECTOR2I& aPtChord, VECTOR2I& aPtCircle )
                {
                    const int64_t  startDistSq = aChord.A.SquaredDistance( circle.Center );
                    const int64_t  endDistSq = aChord.B.SquaredDistance( circle.Center );
                    const VECTOR2I farthest = startDistSq > endDistSq ? aChord.A : aChord.B;

                    aPtChord = aChord.NearestPoint( circle.Center );

                    // The distance is to the outline, which a chord inside the circle only nears at an end
                    if( std::max( startDistSq, endDistSq ) <= radiusSq )
                    {
                        aPtChord = farthest;
                    }
                    else if( aPtChord.SquaredDistance( circle.Center ) < radiusSq )
                    {
                        const std::vector<VECTOR2I> crossings = circle.Intersect( aChord );

                        if( !crossings.empty() )
                            aPtChord = crossings.front();

                        aPtCircle = aPtChord;
                        return 0.0;
                    }

                    aPtCircle = circle.NearestPoint( aPtChord );
                    return aPtChord.Distance( aPtCircle );
                } );

        aPtA = hit.ptArc;
        aPtB = hit.ptOther;
        aDistSq = aPtA.SquaredDistance( aPtB );
        adjustForArcWidth();
        return true;
    }

    CIRCLE circle1( GetCenter(), GetRadius() );
    CIRCLE circle2( aCircle.GetCircle() );
    std::vector<VECTOR2I> intersections = circle1.Intersect( circle2 );

    for( const VECTOR2I& pt : intersections )
    {
        if( sliceContainsPoint( pt ) )
        {
            aPtA = aPtB = pt;
            aDistSq = 0;
            return true;
        }
    }

    std::vector<VECTOR2I> pts = { m_start, m_end, circle1.NearestPoint( aCircle.GetCenter() ) };

    for( const VECTOR2I& pt : pts )
    {
        if( sliceContainsPoint( pt ) )
        {
            VECTOR2I nearestPt2 = circle2.NearestPoint( pt );
            int64_t distSq = pt.SquaredDistance( nearestPt2 );

            if( distSq < aDistSq )
            {
                aDistSq = distSq;
                aPtA = pt;
                aPtB = nearestPt2;
            }
        }
    }

    adjustForArcWidth();
    return true;
}


bool SHAPE_ARC::NearestPoints( const SEG& aSeg, VECTOR2I& aPtA, VECTOR2I& aPtB,
                               int64_t& aDistSq ) const
{
    // Point A belongs to this arc and point B to the segment, in every case below
    aDistSq = std::numeric_limits<int64_t>::max();

    auto adjustForArcWidth =
            [&]()
            {
                nudgeTowards( aPtA, aPtB, GetWidth() / 2 );
                aDistSq = aPtA.SquaredDistance( aPtB );
            };

    if( isNearlyStraight() )
    {
        const CHORD_HIT hit = nearestChord( 1.0,
                [&]( const SEG& aChord, VECTOR2I& aPtChord, VECTOR2I& aPtSeg )
                {
                    return distanceToSeg( aSeg, aChord, aPtChord, aPtSeg );
                } );

        aPtA = hit.ptArc;
        aPtB = hit.ptOther;
        aDistSq = aPtA.SquaredDistance( aPtB );
        adjustForArcWidth();
        return true;
    }

    CIRCLE circle( GetCenter(), GetRadius() );

    // First check for intersections on the circle
    std::vector<VECTOR2I> intersections = circle.Intersect( aSeg );

    for( const VECTOR2I& pt : intersections )
    {
        if( sliceContainsPoint( pt ) )
        {
            aPtA = aPtB = pt;
            aDistSq = 0;
            return true;
        }
    }

    // Check the endpoints of the segment against the nearest point on the arc
    for( const VECTOR2I& pt : { aSeg.A, aSeg.B } )
    {
        if( sliceContainsPoint( pt ) )
        {
            VECTOR2I ptOnArc = circle.NearestPoint( pt );
            int64_t  distSq = pt.SquaredDistance( ptOnArc );

            if( distSq < aDistSq )
            {
                aDistSq = distSq;
                aPtA = ptOnArc;
                aPtB = pt;
            }
        }
    }

    // Check the endpoints of the arc against the nearest point on the segment
    for( const VECTOR2I& pt : { m_start, m_end } )
    {
        VECTOR2I ptOnSeg = aSeg.NearestPoint( pt );
        int64_t  distSq = pt.SquaredDistance( ptOnSeg );

        if( distSq < aDistSq )
        {
            aDistSq = distSq;
            aPtA = pt;
            aPtB = ptOnSeg;
        }
    }

    // Check the closest points on the segment to the circle (for segments outside the arc)
    VECTOR2I ptOnSeg = aSeg.NearestPoint( GetCenter() );

    if( sliceContainsPoint( ptOnSeg ) )
    {
        VECTOR2I ptOnArc = circle.NearestPoint( ptOnSeg );
        int64_t  distSq = ptOnSeg.SquaredDistance( ptOnArc );

        if( distSq < aDistSq )
        {
            aDistSq = distSq;
            aPtA = ptOnArc;
            aPtB = ptOnSeg;
        }
    }

    adjustForArcWidth();
    return true;
}


bool SHAPE_ARC::NearestPoints( const SHAPE_RECT& aRect, VECTOR2I& aPtA, VECTOR2I& aPtB,
                               int64_t& aDistSq ) const
{
    SHAPE_LINE_CHAIN lineChain( aRect.Outline() );

    // Reverse the output points to match the rect_outline/arc order
    lineChain.NearestPoints( this, aPtB, aPtA );
    aDistSq = aPtA.SquaredDistance( aPtB );
    return true;
}


bool SHAPE_ARC::NearestPoints( const SHAPE_ARC& aArc, VECTOR2I& aPtA, VECTOR2I& aPtB,
                               int64_t& aDistSq ) const
{
    auto adjustForArcWidths =
            [&]()
            {
                nudgeTowards( aPtA, aPtB, GetWidth() / 2 );
                nudgeTowards( aPtB, aPtA, aArc.GetWidth() / 2 );
                aDistSq = aPtA.SquaredDistance( aPtB );
            };

    auto keepCloser =
            [&]( const VECTOR2I& aCandidateA, const VECTOR2I& aCandidateB )
            {
                int64_t distSq = aCandidateA.SquaredDistance( aCandidateB );

                if( distSq < aDistSq )
                {
                    aDistSq = distSq;
                    aPtA = aCandidateA;
                    aPtB = aCandidateB;
                }
            };

    aDistSq = std::numeric_limits<int64_t>::max();

    if( isNearlyStraight() )
    {
        const SHAPE_ARC centerline( aArc, 0 );
        const bool      otherIsStraight = aArc.isNearlyStraight();

        // Concentric arcs keep every chord in play, which rules out a finer bulge
        const CHORD_HIT hit = nearestChord( 100.0,
                [&]( const SEG& aChord, VECTOR2I& aPtChord, VECTOR2I& aPtArc )
                {
                    if( !otherIsStraight )
                    {
                        int64_t distSq;

                        centerline.NearestPoints( aChord, aPtArc, aPtChord, distSq );
                        return std::sqrt( (double) distSq );
                    }

                    const CHORD_HIT other = aArc.nearestChord( 100.0,
                            [&]( const SEG& aOtherChord, VECTOR2I& aPtOther, VECTOR2I& aPtThis )
                            {
                                return distanceToSeg( aChord, aOtherChord, aPtOther, aPtThis );
                            } );

                    aPtArc = other.ptArc;
                    aPtChord = other.ptOther;
                    return other.distance;
                } );

        aPtA = hit.ptArc;
        aPtB = hit.ptOther;
        aDistSq = aPtA.SquaredDistance( aPtB );
        adjustForArcWidths();
        return true;
    }

    if( aArc.isNearlyStraight() )
        return aArc.NearestPoints( *this, aPtB, aPtA, aDistSq );

    VECTOR2I center1 = GetCenter();
    VECTOR2I center2 = aArc.GetCenter();

    // Centers aren't exact, so center_dist_sq won't be exact either
    int64_t center_dist_sq = center1.SquaredDistance( center2 );
    int64_t center_epsilon = KiROUND( std::min( m_radius, aArc.GetRadius() ) / 1000 );
    bool    colocated = center_dist_sq < center_epsilon * center_epsilon;

    // Start by checking endpoints
    std::vector<VECTOR2I> pts1 = { m_start, m_end };
    std::vector<VECTOR2I> pts2 = { aArc.GetP0(), aArc.GetP1() };

    for( const VECTOR2I& pt1 : pts1 )
    {
        for( const VECTOR2I& pt2 : pts2 )
        {
            int64_t distSq = pt1.SquaredDistance( pt2 );

            if( distSq < aDistSq )
            {
                aDistSq = distSq;
                aPtA = pt1;
                aPtB = pt2;

                if( aDistSq == 0 )
                    return true;
            }
        }
    }

    for( const VECTOR2I& pt : pts1 )
    {
        if( aArc.sliceContainsPoint( pt ) )
        {
            CIRCLE circle( center2, aArc.GetRadius() );
            keepCloser( pt, circle.NearestPoint( pt ) );

            if( colocated || aDistSq == 0 )
            {
                if( aDistSq != 0 )
                    adjustForArcWidths();

                return true;
            }
        }
    }

    for( const VECTOR2I& pt : pts2 )
    {
        if( sliceContainsPoint( pt ) )
        {
            CIRCLE circle( center1, GetRadius() );
            keepCloser( circle.NearestPoint( pt ), pt );

            if( colocated || aDistSq == 0 )
            {
                if( aDistSq != 0 )
                    adjustForArcWidths();

                return true;
            }
        }
    }

    // The remaining checks are require the arcs to be on non-concentric circles
    if( colocated )
    {
        adjustForArcWidths();
        return true;
    }

    CIRCLE circle1( center1, GetRadius() );
    CIRCLE circle2( center2, aArc.GetRadius() );

    // First check for intersections on the circles
    std::vector<VECTOR2I> intersections = circle1.Intersect( circle2 );

    for( const VECTOR2I& pt : intersections )
    {
        if( sliceContainsPoint( pt ) && aArc.sliceContainsPoint( pt ) )
        {
            aPtA = pt;
            aPtB = pt;
            aDistSq = 0;
            return true;
        }
    }

    // Closest pair of points on the two full circles. For external the pair
    // faces each other between the centers, so each is the nearest point on
    // its circle to the other center. For one circle strictly inside the
    // other the pair lies on the same side, so the outer circle's pt is
    // nearest to the inner center and the inner circle's pt is furthest
    // from the outer center. Intersecting is handled by Intersect() above.
    double r1 = GetRadius();
    double r2 = aArc.GetRadius();
    bool   contained = double( center_dist_sq ) < ( r1 - r2 ) * ( r1 - r2 );

    VECTOR2I pt1;
    VECTOR2I pt2;

    if( contained && r1 > r2 )
    {
        pt1 = circle1.NearestPoint( center2 );
        pt2 = circle2.FurthestPoint( center1 );
    }
    else if( contained )
    {
        pt1 = circle1.FurthestPoint( center2 );
        pt2 = circle2.NearestPoint( center1 );
    }
    else
    {
        pt1 = circle1.NearestPoint( center2 );
        pt2 = circle2.NearestPoint( center1 );
    }

    bool pt1InSlice = sliceContainsPoint( pt1 );
    bool pt2InSlice = aArc.sliceContainsPoint( pt2 );

    if( pt1InSlice && pt2InSlice )
    {
        int64_t distSq = pt1.SquaredDistance( pt2 );

        if( distSq < aDistSq )
        {
            aDistSq = distSq;
            aPtA = pt1;
            aPtB = pt2;
        }

        adjustForArcWidths();
        return true;
    }

    // Check the endpoints of arc 1 against the nearest point on arc 2
    if( pt2InSlice )
    {
        for( const VECTOR2I& pt : pts1 )
        {
            int64_t distSq = pt.SquaredDistance( pt2 );

            if( distSq < aDistSq )
            {
                aDistSq = distSq;
                aPtA = pt;
                aPtB = pt2;
            }
        }
    }

    // Check the endpoints of arc 2 against the nearest point on arc 1
    if( pt1InSlice )
    {
        for( const VECTOR2I& pt : pts2 )
        {
            int64_t distSq = pt.SquaredDistance( pt1 );

            if( distSq < aDistSq )
            {
                aDistSq = distSq;
                aPtA = pt1;
                aPtB = pt;
            }
        }
    }

    adjustForArcWidths();
    return true;
}


bool SHAPE_ARC::Collide( const VECTOR2I& aP, int aClearance, int* aActual,
                         VECTOR2I* aLocation ) const
{
    int minDist = aClearance + m_width / 2;
    auto bbox = BBox( minDist );

    // Fast check using bounding box:
    if( !bbox.Contains( aP ) )
        return false;

    VECTOR2L  center = GetCenter();
    double    radius = VECTOR2D( center - m_start ).EuclideanNorm();

    // CIRCLE stores radius as int.  When the radius exceeds representable range the arc is
    // nearly straight, so it stands in as a run of chords.
    if( radius >= (double) std::numeric_limits<int>::max() / 2.0 || isNearlyStraight() )
    {
        const CHORD_HIT hit = nearestChord( 1.0,
                [&]( const SEG& aChord, VECTOR2I& aPtChord, VECTOR2I& aPtOther )
                {
                    return distanceToPoint( aP, aChord, aPtChord, aPtOther );
                },
                minDist );

        const int dist = KiROUND( hit.distance );

        if( dist <= minDist )
        {
            if( aActual )
                *aActual = std::max( 0, dist - m_width / 2 );

            if( aLocation )
                *aLocation = hit.ptArc;

            return true;
        }

        return false;
    }

    CIRCLE    fullCircle( center, radius );
    VECTOR2D  nearestPt = fullCircle.NearestPoint( VECTOR2D( aP ) );
    int       dist = KiROUND( nearestPt.Distance( aP ) );
    EDA_ANGLE angleToPt( aP - fullCircle.Center ); // Angle from center to the point

    if( !dist )
    {
        // Be sure to keep the sqrt of the squared distance instead of allowing a EuclideanNorm
        // because this trucates the distance to an integer before subtracting
        dist = KiROUND( radius - sqrt( ( aP - center ).SquaredEuclideanNorm() ) );
        nearestPt = center + VECTOR2I( radius, 0 );
        RotatePoint( nearestPt, center, -angleToPt );
    }

    // If not a 360 degree arc, need to use arc angles to decide if point collides
    if( m_start != m_end )
    {
        bool   ccw = GetCentralAngle() > ANGLE_0;
        EDA_ANGLE rotatedPtAngle = ( angleToPt.Normalize() - GetStartAngle() ).Normalize();
        EDA_ANGLE rotatedEndAngle = ( GetEndAngle() - GetStartAngle() ).Normalize();

        if( ( ccw && rotatedPtAngle > rotatedEndAngle )
            || ( !ccw && rotatedPtAngle < rotatedEndAngle ) )
        {
            int distStartpt = ( aP - m_start ).EuclideanNorm();
            int distEndpt = ( aP - m_end ).EuclideanNorm();

            if( distStartpt < distEndpt )
            {
                dist = distStartpt;
                nearestPt = m_start;
            }
            else
            {
                dist = distEndpt;
                nearestPt = m_end;
            }
        }
    }

    if( dist <= minDist )
    {
        if( aLocation )
            *aLocation = nearestPt;

        if( aActual )
            *aActual = std::max( 0, dist - m_width / 2 );

        return true;
    }

    return false;
}


EDA_ANGLE SHAPE_ARC::GetStartAngle() const
{
    VECTOR2L center = GetCenter();
    EDA_ANGLE angle( m_start - center );
    return angle.Normalize();
}


EDA_ANGLE SHAPE_ARC::GetEndAngle() const
{
    VECTOR2L center = GetCenter();
    EDA_ANGLE angle( m_end - center );
    return angle.Normalize();
}


const VECTOR2I& SHAPE_ARC::GetCenter() const
{
    return m_center;
}


double SHAPE_ARC::GetLength() const
{
    EDA_ANGLE includedAngle = GetCentralAngle();

    // A straight arc sweeps nothing, so radius times angle would report zero for a run of
    // real length.  The chord is all the length it has
    if( includedAngle == ANGLE_0 )
        return GetChord().Length();

    return std::abs( GetRadius() * includedAngle.AsRadians() );
}


EDA_ANGLE SHAPE_ARC::GetCentralAngle() const
{
    // Arcs with same start and end points can be 0 deg or 360 deg arcs.
    // However, they are expected to be circles.
    // So return 360 degrees as central arc:
    if( m_start == m_end )
        return ANGLE_360;

    // A straight arc has no circumcircle, so CalcArcCenter() hands back a bounded stand-in and
    // any angle measured about it is fabricated.  The chord midpoint stand-in in particular
    // puts start and end antipodal, which reads as a clean half turn
    if( IsEffectiveLine() )
        return ANGLE_0;

    VECTOR2L  center = GetCenter();
    EDA_ANGLE angle = EDA_ANGLE( m_end - center ) - EDA_ANGLE( m_start - center );

    // Using only m_start and m_end arc points to calculate the central arc is not enough
    // there are 2 arcs having the same center and end points.
    // Using the middle point is mandatory to know what arc is the right one.
    // IsCCW() uses m_start, m_middle and m_end arc points to know the arc orientation
    if( IsCCW() )
    {
        if( angle < ANGLE_0 )
            angle += ANGLE_360;
    }
    else
    {
        if( angle > ANGLE_0 )
            angle -= ANGLE_360;
    }

    return angle;
}


double SHAPE_ARC::GetRadius() const
{
    return m_radius;
}


const SHAPE_LINE_CHAIN SHAPE_ARC::ConvertToPolyline( int aMaxError, int* aActualError ) const
{
    SHAPE_LINE_CHAIN rv;
    double    r    = GetRadius();
    EDA_ANGLE sa   = GetStartAngle();
    VECTOR2I  c    = GetCenter();
    EDA_ANGLE ca   = GetCentralAngle();

    SEG    startToEnd( GetP0(), GetP1() );
    double halfMaxError = std::max( 1.0, aMaxError / 2.0 );

    int n;

    // To calculate the arc to segment count, use the external radius instead of the radius.
    // for a arc with small radius and large width, the difference can be significant
    double external_radius = r + ( m_width / 2.0 );
    double effectiveError;

    // The segment count below needs an int radius, and the vertices need the real center
    if( ( m_centerClamped || external_radius >= (double) std::numeric_limits<int>::max() ) && m_start != m_end )
    {
        const double          radius = signedRadius( m_start, m_mid, m_end );
        std::vector<VECTOR2D> points = { m_start, m_end };

        if( startToEnd.Distance( m_mid ) >= halfMaxError )
            points.insert( points.begin() + 1, m_mid );

        effectiveError = 0.0;
        rv.Append( m_start );

        for( size_t ii = 0; ii + 1 < points.size(); )
        {
            const double bulge = chordBulge( radius, ( points[ii + 1] - points[ii] ).EuclideanNorm() );

            if( bulge > halfMaxError )
            {
                points.insert( points.begin() + ii + 1, arcPointOverChord( points[ii], points[ii + 1], radius ) );
                continue;
            }

            effectiveError = std::max( effectiveError, 2.0 * bulge );
            rv.Append( KiROUND( points[++ii] ) );
        }

        if( aActualError )
            *aActualError = KiROUND( effectiveError );

        return rv;
    }

    // A zero sweep would divide by zero below, and there is no curve left to approximate anyway
    if( external_radius < halfMaxError || ca == ANGLE_0
        || startToEnd.Distance( GetArcMid() ) < halfMaxError ) // Should be a very rare case
    {
        // In this case, the arc is approximated by one segment, with a effective error
        // between -aMaxError/2 and +aMaxError/2, as expected.
        n = 0;
        effectiveError = external_radius;
    }
    else
    {
        n = GetArcToSegmentCount( external_radius, aMaxError, ca );

        // Recalculate the effective error of approximation, that can be < aMaxError
        int seg360 = n * 360.0 / fabs( ca.AsDegrees() );
        effectiveError = CircleToEndSegmentDeltaRadius( external_radius, seg360 );
    }

    // Split the error on either side of the arc.  Since we want the start and end points
    // to be exactly on the arc, the first and last segments need to be shorter to stay within
    // the error band (since segments normally start 1/2 the error band outside the arc).
    r += effectiveError / 2;
    n = n * 2;

    rv.Append( m_start );

    for( int i = 1; i < n ; i += 2 )
    {
        EDA_ANGLE a = sa;

        if( n != 0 )
            a += ( ca * i ) / n;

        double x = c.x + r * a.Cos();
        double y = c.y + r * a.Sin();

        rv.Append( KiROUND( x ), KiROUND( y ) );
    }

    rv.Append( m_end );

    if( aActualError )
        *aActualError = KiROUND( effectiveError );

    return rv;
}


void SHAPE_ARC::Move( const VECTOR2I& aVector )
{
    m_start += aVector;
    m_end += aVector;
    m_mid += aVector;
    update_values();
}


void SHAPE_ARC::Rotate( const EDA_ANGLE& aAngle, const VECTOR2I& aCenter )
{
    RotatePoint( m_start, aCenter, aAngle );
    RotatePoint( m_end, aCenter, aAngle );
    RotatePoint( m_mid, aCenter, aAngle );

    update_values();
}


void SHAPE_ARC::Mirror( const VECTOR2I& aVector, FLIP_DIRECTION aFlipDirection )
{
    if( aFlipDirection == FLIP_DIRECTION::LEFT_RIGHT )
    {
        m_start.x = -m_start.x + 2 * aVector.x;
        m_end.x = -m_end.x + 2 * aVector.x;
        m_mid.x = -m_mid.x + 2 * aVector.x;
    }
    else
    {
        m_start.y = -m_start.y + 2 * aVector.y;
        m_end.y = -m_end.y + 2 * aVector.y;
        m_mid.y = -m_mid.y + 2 * aVector.y;
    }

    update_values();
}


void SHAPE_ARC::Mirror( const SEG& axis )
{
    m_start = axis.ReflectPoint( m_start );
    m_end = axis.ReflectPoint( m_end );
    m_mid = axis.ReflectPoint( m_mid );

    update_values();
}


void SHAPE_ARC::Reverse()
{
    std::swap( m_start, m_end );
}


SHAPE_ARC SHAPE_ARC::Reversed() const
{
    return SHAPE_ARC( m_end, m_mid, m_start, m_width );
}


bool SHAPE_ARC::sliceContainsPoint( const VECTOR2I& p ) const
{
    EDA_ANGLE sa = GetStartAngle().Normalize();
    EDA_ANGLE ca = GetCentralAngle();
    EDA_ANGLE ea = sa + ca;

    EDA_ANGLE phi( p - GetCenter() ); // Angle from center to the point
    phi.Normalize();

    if( ca >= ANGLE_0 )
    {
        while( phi < sa )
            phi += ANGLE_360;

        return phi >= sa && phi <= ea;
    }
    else
    {
        while( phi > sa )
            phi -= ANGLE_360;

        return phi <= sa && phi >= ea;
    }
}


void SHAPE_ARC::TransformToPolygon( SHAPE_POLY_SET& aBuffer, int aError, ERROR_LOC aErrorLoc ) const
{
    TransformArcToPolygon( aBuffer, m_start, m_mid, m_end, m_width, aError, aErrorLoc );
}
