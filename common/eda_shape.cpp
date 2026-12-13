/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2018 Jean-Pierre Charras, jp.charras at wanadoo.fr
 * Copyright (C) 2012 SoftPLC Corporation, Dick Hollenbeck <dick@softplc.com>
 * Copyright (C) 2011 Wayne Stambaugh <stambaughw@gmail.com>
 * Copyright (C) 2023 CERN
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

#include <eda_shape.h>

#include <base_units.h>
#include <bezier_curves.h>
#include <convert_basic_shapes_to_polygon.h>
#include <eda_draw_frame.h>
#include <geometry/shape_arc.h>
#include <geometry/shape_circle.h>
#include <geometry/shape_compound.h>
#include <geometry/shape_ellipse.h>
#include <geometry/shape_line_chain.h>
#include <geometry/shape_simple.h>
#include <geometry/shape_segment.h>
#include <geometry/shape_rect.h>
#include <geometry/shape_utils.h>
#include <geometry/roundrect.h>
#include <geometry/geometry_utils.h>
#include <geometry/roundrect.h>
#include <macros.h>
#include <algorithm>
#include <iterator>
#include <properties/property_validators.h>
#include <properties/property.h>
#include <properties/property_mgr.h>
#include <math/util.h>      // for KiROUND
#include <eda_item.h>
#include <plotters/plotter.h>
#include <api/api_enums.h>
#include <api/api_utils.h>
#include <api/common/types/base_types.pb.h>


EDA_SHAPE::EDA_SHAPE( SHAPE_T aType, int aLineWidth, FILL_T aFill ) :
        m_endsSwapped( false ),
        m_shape( aType ),
        m_stroke( aLineWidth, LINE_STYLE::DEFAULT, COLOR4D::UNSPECIFIED ),
        m_startEnding(),
        m_endEnding(),
        m_fill( aFill ),
        m_fillColor( COLOR4D::UNSPECIFIED ),
        m_hatchingDirty( true ),
        m_rectangleHeight( 0 ),
        m_rectangleWidth( 0 ),
        m_cornerRadius( 0 ),
        m_editState( 0 ),
        m_proxyItem( false )
{
}


EDA_SHAPE::~EDA_SHAPE()
{
}


EDA_SHAPE::EDA_SHAPE( const SHAPE& aShape ) :
        m_endsSwapped( false ),
        m_stroke( 0, LINE_STYLE::DEFAULT, COLOR4D::UNSPECIFIED ),
        m_startEnding(),
        m_endEnding(),
        m_fill( FILL_T::NO_FILL ),
        m_hatchingDirty( true ),
        m_rectangleHeight( 0 ),
        m_rectangleWidth( 0 ),
        m_cornerRadius( 0 ),
        m_editState( 0 ),
        m_proxyItem( false )
{
    switch( aShape.Type() )
    {
    case SH_RECT:
    {
        auto rect = static_cast<const SHAPE_RECT&>( aShape );
        m_shape = SHAPE_T::RECTANGLE;
        SetStart( rect.GetPosition() );
        SetEnd( rect.GetPosition() + rect.GetSize() );
        break;
    }

    case SH_SEGMENT:
    {
        auto seg = static_cast<const SHAPE_SEGMENT&>( aShape );
        m_shape = SHAPE_T::SEGMENT;
        SetStart( seg.GetSeg().A );
        SetEnd( seg.GetSeg().B );
        SetWidth( seg.GetWidth() );
        break;
    }

    case SH_LINE_CHAIN:
    {
        auto line = static_cast<const SHAPE_LINE_CHAIN&>( aShape );
        m_shape = SHAPE_T::POLY;
        GetPolyShape() = SHAPE_POLY_SET();
        GetPolyShape().AddOutline( line );
        SetWidth( line.Width() );
        break;
    }

    case SH_CIRCLE:
    {
        auto circle = static_cast<const SHAPE_CIRCLE&>( aShape );
        m_shape = SHAPE_T::CIRCLE;
        SetStart( circle.GetCenter() );
        SetEnd( circle.GetCenter() + circle.GetRadius() );
        break;
    }

    case SH_ARC:
    {
        auto arc = static_cast<const SHAPE_ARC&>( aShape );
        m_shape = SHAPE_T::ARC;

        if( arc.IsClockwise() )
            SetArcGeometry( arc.GetP0(), arc.GetArcMid(), arc.GetP1() );
        else
            SetArcGeometry( arc.GetP1(), arc.GetArcMid(), arc.GetP0() );

        SetWidth( arc.GetWidth() );
        break;
    }

    case SH_SIMPLE:
    {
        auto poly = static_cast<const SHAPE_SIMPLE&>( aShape );
        m_shape = SHAPE_T::POLY;
        poly.TransformToPolygon( GetPolyShape(), 0, ERROR_INSIDE );
        break;
    }

    case SH_ELLIPSE:
    {
        auto ellipse = static_cast<const SHAPE_ELLIPSE&>( aShape );
        m_shape = ellipse.IsArc() ? SHAPE_T::ELLIPSE_ARC : SHAPE_T::ELLIPSE;
        SetEllipseCenter( ellipse.GetCenter() );
        SetEllipseMajorRadius( ellipse.GetMajorRadius() );
        SetEllipseMinorRadius( ellipse.GetMinorRadius() );
        SetEllipseRotation( ellipse.GetRotation() );

        if( ellipse.IsArc() )
        {
            SetEllipseStartAngle( ellipse.GetStartAngle() );
            SetEllipseEndAngle( ellipse.GetEndAngle() );
        }
        break;
    }

    // currently unhandled
    case SH_POLY_SET:
    case SH_COMPOUND:
    case SH_NULL:
    case SH_POLY_SET_TRIANGLE:
    default:
        m_shape = SHAPE_T::UNDEFINED;
        break;
    }
}


EDA_SHAPE::EDA_SHAPE( const EDA_SHAPE& aOther ) :
        m_endsSwapped( aOther.m_endsSwapped ),
        m_shape( aOther.m_shape ),
        m_stroke( aOther.m_stroke ),
        m_startEnding( aOther.m_startEnding ),
        m_endEnding( aOther.m_endEnding ),
        m_fill( aOther.m_fill ),
        m_fillColor( aOther.m_fillColor ),
        m_hatchingDirty( true ),
        m_rectangleHeight( aOther.m_rectangleHeight ),
        m_rectangleWidth( aOther.m_rectangleWidth ),
        m_cornerRadius( aOther.m_cornerRadius ),
        m_start( aOther.m_start ),
        m_end( aOther.m_end ),
        m_arcCenter( aOther.m_arcCenter ),
        m_arcMidData( aOther.m_arcMidData ),
        m_bezierC1( aOther.m_bezierC1 ),
        m_bezierC2( aOther.m_bezierC2 ),
        m_bezierPoints( aOther.m_bezierPoints ),
        m_ellipse( aOther.m_ellipse ),
        m_editState( aOther.m_editState ),
        m_proxyItem( aOther.m_proxyItem )
{
    if( aOther.m_poly )
        m_poly = std::make_unique<SHAPE_POLY_SET>( *aOther.m_poly );
}


EDA_SHAPE& EDA_SHAPE::operator=( const EDA_SHAPE& aOther )
{
    if( this == &aOther )
        return *this;

    m_endsSwapped = aOther.m_endsSwapped;
    m_shape = aOther.m_shape;
    m_stroke = aOther.m_stroke;
    m_fill = aOther.m_fill;
    m_fillColor = aOther.m_fillColor;
    m_hatchingCache.reset();
    m_hatchingDirty = true;
    m_rectangleHeight = aOther.m_rectangleHeight;
    m_rectangleWidth = aOther.m_rectangleWidth;
    m_cornerRadius = aOther.m_cornerRadius;
    m_start = aOther.m_start;
    m_end = aOther.m_end;
    m_arcCenter = aOther.m_arcCenter;
    m_arcMidData = aOther.m_arcMidData;
    m_bezierC1 = aOther.m_bezierC1;
    m_bezierC2 = aOther.m_bezierC2;
    m_bezierPoints = aOther.m_bezierPoints;
    m_ellipse = aOther.m_ellipse;
    if( aOther.m_poly )
        m_poly = std::make_unique<SHAPE_POLY_SET>( *aOther.m_poly );
    else
        m_poly.reset();
    m_startEnding = aOther.m_startEnding;
    m_endEnding = aOther.m_endEnding;
    m_editState = aOther.m_editState;
    m_proxyItem = aOther.m_proxyItem;

    return *this;
}


void EDA_SHAPE::Serialize( google::protobuf::Any &aContainer ) const
{
    Serialize( aContainer, pcbIUScale );
}


void EDA_SHAPE::Serialize( kiapi::common::types::GraphicShape& shape, const EDA_IU_SCALE &aScale ) const
{
    using namespace kiapi::common;

    types::GraphicFillAttributes* fill = shape.mutable_attributes()->mutable_fill();

    PackStroke( *shape.mutable_attributes()->mutable_stroke(), m_stroke, aScale );

    fill->set_fill_type( ToProtoEnum<FILL_T, types::GraphicFillType>( GetFillMode() ) );

    if( m_fillColor != COLOR4D::UNSPECIFIED )
        PackColor( *fill->mutable_color(), m_fillColor );

    switch( GetShape() )
    {
    case SHAPE_T::SEGMENT:
    {
        types::GraphicSegmentAttributes* segment = shape.mutable_segment();
        PackVector2( *segment->mutable_start(), GetStart(), aScale );
        PackVector2( *segment->mutable_end(), GetEnd(), aScale );
        break;
    }

    case SHAPE_T::RECTANGLE:
    {
        types::GraphicRectangleAttributes* rectangle = shape.mutable_rectangle();
        PackVector2( *rectangle->mutable_top_left(), GetStart(), aScale );
        PackVector2( *rectangle->mutable_bottom_right(), GetEnd(), aScale );
        PackDistance( *rectangle->mutable_corner_radius(), GetCornerRadius(), aScale );
        break;
    }

    case SHAPE_T::ARC:
    {
        types::GraphicArcAttributes* arc = shape.mutable_arc();
        PackVector2( *arc->mutable_start(), GetStart(), aScale );
        PackVector2( *arc->mutable_mid(), GetArcMid(), aScale );
        PackVector2( *arc->mutable_end(), GetEnd(), aScale );
        break;
    }

    case SHAPE_T::CIRCLE:
    {
        types::GraphicCircleAttributes* circle = shape.mutable_circle();
        PackVector2( *circle->mutable_center(), GetStart(), aScale );
        PackVector2( *circle->mutable_radius_point(), GetEnd(), aScale );
        break;
    }

    case SHAPE_T::POLY:
    {
        PackPolySet( *shape.mutable_polygon(), GetPolyShape(), aScale );
        break;
    }

    case SHAPE_T::BEZIER:
    {
        types::GraphicBezierAttributes* bezier = shape.mutable_bezier();
        PackVector2( *bezier->mutable_start(), GetStart(), aScale );
        PackVector2( *bezier->mutable_control1(), GetBezierC1(), aScale );
        PackVector2( *bezier->mutable_control2(), GetBezierC2(), aScale );
        PackVector2( *bezier->mutable_end(), GetEnd(), aScale );
        break;
    }

    case SHAPE_T::ELLIPSE:
    {
        types::GraphicEllipseAttributes* ellipse = shape.mutable_ellipse();
        PackVector2( *ellipse->mutable_center(), GetEllipseCenter(), aScale );
        PackDistance( *ellipse->mutable_major_radius(), GetEllipseMajorRadius(), aScale );
        PackDistance( *ellipse->mutable_minor_radius(), GetEllipseMinorRadius(), aScale );
        ellipse->mutable_rotation()->set_value_degrees( GetEllipseRotation().AsDegrees() );
        break;
    }

    case SHAPE_T::ELLIPSE_ARC:
    {
        types::GraphicEllipseArcAttributes* arc = shape.mutable_ellipse_arc();
        PackVector2( *arc->mutable_center(), GetEllipseCenter(), aScale );
        PackDistance( *arc->mutable_major_radius(), GetEllipseMajorRadius(), aScale );
        PackDistance( *arc->mutable_minor_radius(), GetEllipseMinorRadius(), aScale );
        arc->mutable_rotation()->set_value_degrees( GetEllipseRotation().AsDegrees() );
        arc->mutable_start_angle()->set_value_degrees( GetEllipseStartAngle().AsDegrees() );
        arc->mutable_end_angle()->set_value_degrees( GetEllipseEndAngle().AsDegrees() );
        break;
    }

    default:
        wxASSERT_MSG( false, "Unhandled shape in EDA_SHAPE::Serialize" );
    }

    if( m_startEnding.GetStyle() != LINE_ENDING_STYLE::NONE )
        PackLineEnding( *shape.mutable_start_ending(), m_startEnding, aScale );

    if( m_endEnding.GetStyle() != LINE_ENDING_STYLE::NONE )
        PackLineEnding( *shape.mutable_end_ending(), m_endEnding, aScale );

    // TODO m_hasSolderMask and m_solderMaskMargin

}


void EDA_SHAPE::Serialize( google::protobuf::Any &aContainer, const EDA_IU_SCALE &aScale ) const
{
    kiapi::common::types::GraphicShape shape;
    Serialize( shape, aScale );

    if( !aContainer.PackFrom( shape ) )
        wxFAIL_MSG( wxT( "Failed to pack EDA_SHAPE" ) );
}


bool EDA_SHAPE::Deserialize( const google::protobuf::Any &aContainer )
{
    return Deserialize( aContainer, pcbIUScale );
}


bool EDA_SHAPE::Deserialize( const kiapi::common::types::GraphicShape& shape, const EDA_IU_SCALE &aScale )
{
    using namespace kiapi::common;

    // Initialize everything to a known state that doesn't get touched by every
    // codepath below, to make sure the equality operator is consistent
    m_start = {};
    m_end = {};
    m_arcCenter = {};
    m_arcMidData = {};
    m_startEnding = {};
    m_endEnding = {};
    m_bezierC1 = {};
    m_bezierC2 = {};
    m_editState = 0;
    m_proxyItem = false;
    m_endsSwapped = false;
    m_fillColor = COLOR4D::UNSPECIFIED;

    UnpackStroke( m_stroke, shape.attributes().stroke(), aScale );

    if( shape.attributes().has_fill() )
    {
        SetFillMode( FromProtoEnum<FILL_T, types::GraphicFillType>( shape.attributes().fill().fill_type() ) );

        if( shape.attributes().fill().has_color() )
            SetFillColor( UnpackColor( shape.attributes().fill().color() ) );
    }

    if( shape.has_segment() )
    {
        SetShape( SHAPE_T::SEGMENT );
        SetStart( UnpackVector2( shape.segment().start(), aScale ) );
        SetEnd( UnpackVector2( shape.segment().end(), aScale ) );
    }
    else if( shape.has_rectangle() )
    {
        SetShape( SHAPE_T::RECTANGLE );
        SetStart( UnpackVector2( shape.rectangle().top_left(), aScale ) );
        SetEnd( UnpackVector2( shape.rectangle().bottom_right(), aScale ) );
        SetCornerRadius( UnpackDistance( shape.rectangle().corner_radius(), aScale ) );
    }
    else if( shape.has_arc() )
    {
        SetShape( SHAPE_T::ARC );
        SetArcGeometry( UnpackVector2( shape.arc().start(), aScale ),
                        UnpackVector2( shape.arc().mid(), aScale ),
                        UnpackVector2( shape.arc().end(), aScale ) );
    }
    else if( shape.has_circle() )
    {
        SetShape( SHAPE_T::CIRCLE );
        SetStart( UnpackVector2( shape.circle().center(), aScale ) );
        SetEnd( UnpackVector2( shape.circle().radius_point(), aScale ) );
    }
    else if( shape.has_polygon() )
    {
        SetShape( SHAPE_T::POLY );
        SetPolyShape( UnpackPolySet( shape.polygon(), aScale ) );
    }
    else if( shape.has_bezier() )
    {
        SetShape( SHAPE_T::BEZIER );
        SetStart( UnpackVector2( shape.bezier().start(), aScale ) );
        SetBezierC1( UnpackVector2( shape.bezier().control1(), aScale ) );
        SetBezierC2( UnpackVector2( shape.bezier().control2(), aScale ) );
        SetEnd( UnpackVector2( shape.bezier().end(), aScale ) );
        RebuildBezierToSegmentsPointsList( getMaxError() );
    }
    else if( shape.has_ellipse() )
    {
        SetShape( SHAPE_T::ELLIPSE );
        SetEllipseCenter( UnpackVector2( shape.ellipse().center(), aScale ) );
        SetEllipseMajorRadius( UnpackDistance( shape.ellipse().major_radius(), aScale ) );
        SetEllipseMinorRadius( UnpackDistance( shape.ellipse().minor_radius(), aScale ) );
        SetEllipseRotation( EDA_ANGLE( shape.ellipse().rotation().value_degrees(), DEGREES_T ) );
    }
    else if( shape.has_ellipse_arc() )
    {
        SetShape( SHAPE_T::ELLIPSE_ARC );
        SetEllipseCenter( UnpackVector2( shape.ellipse_arc().center(), aScale ) );
        SetEllipseMajorRadius( UnpackDistance( shape.ellipse_arc().major_radius(), aScale ) );
        SetEllipseMinorRadius( UnpackDistance( shape.ellipse_arc().minor_radius(), aScale ) );
        SetEllipseRotation( EDA_ANGLE( shape.ellipse_arc().rotation().value_degrees(), DEGREES_T ) );
        SetEllipseStartAngle( EDA_ANGLE( shape.ellipse_arc().start_angle().value_degrees(), DEGREES_T ) );
        SetEllipseEndAngle( EDA_ANGLE( shape.ellipse_arc().end_angle().value_degrees(), DEGREES_T ) );
    }

    if( shape.has_start_ending() )
        m_startEnding = UnpackLineEnding( shape.start_ending(), aScale );

    if( shape.has_end_ending() )
        m_endEnding = UnpackLineEnding( shape.end_ending(), aScale );

    return true;
}

bool EDA_SHAPE::Deserialize( const google::protobuf::Any &aContainer, const EDA_IU_SCALE &aScale )
{
    kiapi::common::types::GraphicShape shape;

    if( !aContainer.UnpackTo( &shape ) )
        return false;

    return Deserialize( shape, aScale );
}


wxString EDA_SHAPE::ShowShape() const
{
    if( IsProxyItem() )
    {
        switch( m_shape )
        {
        case SHAPE_T::SEGMENT:   return _( "Thermal Spoke" );
        case SHAPE_T::RECTANGLE: return _( "Number Box" );
        default:                 return wxT( "??" );
        }
    }
    else
    {
        switch( m_shape )
        {
        case SHAPE_T::SEGMENT:     return _( "Line" );
        case SHAPE_T::RECTANGLE:   return _( "Rect" );
        case SHAPE_T::ARC:         return _( "Arc" );
        case SHAPE_T::CIRCLE:      return _( "Circle" );
        case SHAPE_T::BEZIER:      return _( "Bezier Curve" );
        case SHAPE_T::POLY:        return _( "Polygon" );
        case SHAPE_T::ELLIPSE:     return _( "Ellipse" );
        case SHAPE_T::ELLIPSE_ARC: return _( "Elliptical Arc" );
        default:                   return wxT( "??" );
        }
    }
}


wxString EDA_SHAPE::SHAPE_T_asString() const
{
    switch( m_shape )
    {
    case SHAPE_T::SEGMENT:     return wxS( "S_SEGMENT" );
    case SHAPE_T::RECTANGLE:   return wxS( "S_RECT" );
    case SHAPE_T::ARC:         return wxS( "S_ARC" );
    case SHAPE_T::CIRCLE:      return wxS( "S_CIRCLE" );
    case SHAPE_T::POLY:        return wxS( "S_POLYGON" );
    case SHAPE_T::BEZIER:      return wxS( "S_CURVE" );
    case SHAPE_T::ELLIPSE:     return wxS( "S_ELLIPSE" );
    case SHAPE_T::ELLIPSE_ARC: return wxS( "S_ELLIPSE_ARC" );
    case SHAPE_T::UNDEFINED:   return wxS( "UNDEFINED" );
    }

    return wxEmptyString;  // Just to quiet GCC.
}


void EDA_SHAPE::setPosition( const VECTOR2I& aPos )
{
    move( aPos - getPosition() );
}


VECTOR2I EDA_SHAPE::getPosition() const
{
    if( m_shape == SHAPE_T::ARC || m_shape == SHAPE_T::ELLIPSE || m_shape == SHAPE_T::ELLIPSE_ARC )
        return getCenter();
    else if( m_shape == SHAPE_T::POLY )
        return GetPolyShape().CVertex( 0 );
    else
        return m_start;
}


double EDA_SHAPE::GetLength() const
{
    double length = 0.0;

    switch( m_shape )
    {
    case SHAPE_T::BEZIER:
        for( size_t ii = 1; ii < m_bezierPoints.size(); ++ii )
            length += m_bezierPoints[ ii - 1].Distance( m_bezierPoints[ii] );

        return length;

    case SHAPE_T::SEGMENT:
        return GetStart().Distance( GetEnd() );

    case SHAPE_T::POLY:
        for( int ii = 0; ii < GetPolyShape().COutline( 0 ).SegmentCount(); ii++ )
            length += GetPolyShape().COutline( 0 ).CSegment( ii ).Length();

        return length;

    case SHAPE_T::ARC:
        return GetRadius() * GetArcAngle().AsRadians();

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        return buildShapeEllipse().GetLength();

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        return 0.0;
    }
}


int EDA_SHAPE::GetRectangleHeight() const
{
    switch( m_shape )
    {
    case SHAPE_T::RECTANGLE:
        return GetEndY() - GetStartY();

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        return 0;
    }
}


int EDA_SHAPE::GetRectangleWidth() const
{
    switch( m_shape )
    {
    case SHAPE_T::RECTANGLE:
        return GetEndX() - GetStartX();

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        return 0;
    }
}


int EDA_SHAPE::GetCornerRadius() const
{
    return m_cornerRadius;
}


void EDA_SHAPE::SetCornerRadius( int aRadius )
{
    if( m_shape == SHAPE_T::RECTANGLE )
    {
        int width = std::abs( GetRectangleWidth() );
        int height = std::abs( GetRectangleHeight() );
        int maxRadius = std::min( width, height ) / 2;

        m_cornerRadius = std::clamp( aRadius, 0, maxRadius );
    }
    else
    {
        m_cornerRadius = aRadius;
    }

    m_hatchingDirty = true;
}


void EDA_SHAPE::SetRectangleHeight( const int& aHeight )
{
    switch ( m_shape )
    {
    case SHAPE_T::RECTANGLE:
        m_rectangleHeight = aHeight;
        SetEndY( GetStartY() + m_rectangleHeight );
        break;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
    }
}


void EDA_SHAPE::SetRectangleWidth( const int& aWidth )
{
    switch ( m_shape )
    {
    case SHAPE_T::RECTANGLE:
        m_rectangleWidth = aWidth;
        SetEndX( GetStartX() + m_rectangleWidth );
        break;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
    }
}


void EDA_SHAPE::SetRectangle( const long long int& aHeight, const long long int& aWidth )
{
    switch ( m_shape )
    {
    case SHAPE_T::RECTANGLE:
        SetRectangleHeight( aHeight );
        SetRectangleWidth( aWidth );
        break;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
    }
}


bool EDA_SHAPE::IsClosed() const
{
    switch( m_shape )
    {
    case SHAPE_T::CIRCLE:
    case SHAPE_T::RECTANGLE:
    case SHAPE_T::ELLIPSE:
        return true;

    case SHAPE_T::ARC:
    case SHAPE_T::SEGMENT:
    case SHAPE_T::ELLIPSE_ARC:
        return false;

    case SHAPE_T::POLY:
        if( GetPolyShape().IsEmpty() )
            return false;
        else
            return GetPolyShape().Outline( 0 ).IsClosed();

    case SHAPE_T::BEZIER:
        if( m_bezierPoints.size() < 3 )
            return false;
        else
            return m_bezierPoints[0] == m_bezierPoints[ m_bezierPoints.size() - 1 ];

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        return false;
    }
}


void EDA_SHAPE::SetFillMode( FILL_T aFill )
{
    m_fill = aFill;
    m_hatchingDirty = true;
}


void EDA_SHAPE::SetFillModeProp( UI_FILL_MODE aFill )
{
    switch( aFill )
    {
    case UI_FILL_MODE::NONE:          SetFillMode( FILL_T::NO_FILL );       break;
    case UI_FILL_MODE::HATCH:         SetFillMode( FILL_T::HATCH );         break;
    case UI_FILL_MODE::REVERSE_HATCH: SetFillMode( FILL_T::REVERSE_HATCH ); break;
    case UI_FILL_MODE::CROSS_HATCH:   SetFillMode( FILL_T::CROSS_HATCH );   break;
    default:                          SetFilled( true );                    break;
    }
}


UI_FILL_MODE EDA_SHAPE::GetFillModeProp() const
{
    switch( m_fill )
    {
    case FILL_T::NO_FILL:       return UI_FILL_MODE::NONE;
    case FILL_T::HATCH:         return UI_FILL_MODE::HATCH;
    case FILL_T::REVERSE_HATCH: return UI_FILL_MODE::REVERSE_HATCH;
    case FILL_T::CROSS_HATCH:   return UI_FILL_MODE::CROSS_HATCH;
    default:                    return UI_FILL_MODE::SOLID;
    }
}


const SHAPE_POLY_SET& EDA_SHAPE::GetHatching() const
{
    EDA_SHAPE::UpdateHatching();

    if( !m_hatchingCache )
        m_hatchingCache = std::make_unique<EDA_SHAPE_HATCH_CACHE_DATA>();

    return m_hatchingCache->hatching;
}


const std::vector<SEG>& EDA_SHAPE::GetHatchLines() const
{
    EDA_SHAPE::UpdateHatching();

    if( !m_hatchingCache )
        m_hatchingCache = std::make_unique<EDA_SHAPE_HATCH_CACHE_DATA>();

    return m_hatchingCache->hatchLines;
}


SHAPE_POLY_SET& EDA_SHAPE::hatching() const
{
    if( !m_hatchingCache )
        m_hatchingCache = std::make_unique<EDA_SHAPE_HATCH_CACHE_DATA>();

    return m_hatchingCache->hatching;
}


std::vector<SEG>& EDA_SHAPE::hatchLines() const
{
    if( !m_hatchingCache )
        m_hatchingCache = std::make_unique<EDA_SHAPE_HATCH_CACHE_DATA>();

    return m_hatchingCache->hatchLines;
}


void EDA_SHAPE::UpdateHatching() const
{
    if( !m_hatchingDirty )
        return;

    std::vector<double> slopes;
    int                 lineWidth = GetHatchLineWidth();
    int                 spacing = GetHatchLineSpacing();
    SHAPE_POLY_SET      shapeBuffer;

    // Validate state before clearing cached hatching. If we can't regenerate, keep existing cache.
    if( isMoving() )
        return;

    if( GetFillMode() == FILL_T::CROSS_HATCH )
        slopes = { 1.0, -1.0 };
    else if( GetFillMode() == FILL_T::HATCH )
        slopes = { -1.0 };
    else if( GetFillMode() == FILL_T::REVERSE_HATCH )
        slopes = { 1.0 };
    else
        return;

    if( spacing == 0 )
        return;

    switch( m_shape )
    {
    case SHAPE_T::SEGMENT: return;

    case SHAPE_T::ARC:
    {
        SHAPE_ARC        arc( GetStart(), GetArcMid(), GetEnd(), 0 );
        SHAPE_LINE_CHAIN chain = arc.ConvertToPolyline( getMaxError() );
        chain.Append( getCenter() );
        chain.SetClosed( true );
        shapeBuffer.AddOutline( chain );
        break;
    }

    case SHAPE_T::BEZIER:
    {
        BEZIER_POLY           converter( GetStart(), GetBezierC1(), GetBezierC2(), GetEnd() );
        std::vector<VECTOR2I> points;
        converter.GetPoly( points, getMaxError() );

        if( points.size() < 3 )
            return;

        SHAPE_LINE_CHAIN chain( points );
        chain.SetClosed( true );
        shapeBuffer.AddOutline( chain );
        break;
    }

    case SHAPE_T::RECTANGLE:
        {
            ROUNDRECT rr( SHAPE_RECT( getPosition(), GetRectangleWidth(), GetRectangleHeight() ), GetCornerRadius() );
            rr.TransformToPolygon( shapeBuffer, getMaxError() );
        }
        break;

    case SHAPE_T::CIRCLE:
        TransformCircleToPolygon( shapeBuffer, getCenter(), GetRadius(), getMaxError(), ERROR_INSIDE );
        break;

    case SHAPE_T::POLY:
        if( GetPolyShape().OutlineCount() == 0 )
            return;

        shapeBuffer = GetPolyShape().CloneDropTriangulation();

        for( int ii = 0; ii < shapeBuffer.OutlineCount(); ++ii )
        {
            SHAPE_LINE_CHAIN& outline = shapeBuffer.Outline( ii );

            if( outline.IsClosed() )
                continue;

            if( outline.PointCount() < 3 )
                continue;

            outline.SetClosed( true );
        }

        break;

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
    {
        SHAPE_ELLIPSE    e = buildShapeEllipse();
        SHAPE_LINE_CHAIN chain = e.ConvertToPolyline( getMaxError() );
        chain.SetClosed( true );
        shapeBuffer.AddOutline( chain );
        break;
    }

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        return;
    }

    shapeBuffer.ClearArcs();

    // Clear cached hatching only after all validation passes.
    // This prevents flickering when early returns would otherwise leave empty hatching.
    hatching().RemoveAllContours();
    hatchLines().clear();

    BOX2I extents = shapeBuffer.BBox();
    int   majorAxis = std::max( extents.GetWidth(), extents.GetHeight() );

    if( majorAxis / spacing > 100 )
        spacing = majorAxis / 100;

    SHAPE_POLY_SET knockouts = getHatchingKnockouts();

    if( !knockouts.IsEmpty() )
    {
        shapeBuffer.BooleanSubtract( knockouts );
        shapeBuffer.Fracture();
    }

    // Generate hatch lines for stroke-based rendering. All hatch types use line segments.
    std::vector<SEG> hatchSegs = shapeBuffer.GenerateHatchLines( slopes, spacing, -1 );
    hatchLines() = hatchSegs;

    // Also generate polygon representation for exports, 3D viewer, and hit testing
    if( GetFillMode() == FILL_T::HATCH || GetFillMode() == FILL_T::REVERSE_HATCH )
    {
        for( const SEG& seg : hatchSegs )
        {
            // We don't really need the rounded ends at all, so don't spend any extra time on them
            int maxError = lineWidth;

            TransformOvalToPolygon( hatching(), seg.A, seg.B, lineWidth, maxError,
                                    ERROR_INSIDE );
        }

        hatching().Fracture();
        m_hatchingDirty = false;
    }
    else
    {
        // Generate a grid of holes for a cross-hatch polygon representation.
        // This is used for exports, 3D viewer, and hit testing.

        int gridsize = spacing;
        int hole_size = gridsize - GetHatchLineWidth();

        hatching() = shapeBuffer.CloneDropTriangulation();
        hatching().Rotate( -ANGLE_45 );

        // Build hole shape
        SHAPE_LINE_CHAIN hole_base;
        VECTOR2I corner( 0, 0 );;
        hole_base.Append( corner );
        corner.x += hole_size;
        hole_base.Append( corner );
        corner.y += hole_size;
        hole_base.Append( corner );
        corner.x = 0;
        hole_base.Append( corner );
        hole_base.SetClosed( true );

        // Build holes
        BOX2I          bbox = hatching().BBox( 0 );
        SHAPE_POLY_SET holes;

        int x_offset = bbox.GetX() - ( bbox.GetX() ) % gridsize - gridsize;
        int y_offset = bbox.GetY() - ( bbox.GetY() ) % gridsize - gridsize;

        for( int xx = x_offset; xx <= bbox.GetRight(); xx += gridsize )
        {
            for( int yy = y_offset; yy <= bbox.GetBottom(); yy += gridsize )
            {
                SHAPE_LINE_CHAIN hole( hole_base );
                hole.Move( VECTOR2I( xx, yy ) );
                holes.AddOutline( hole );
            }
        }

        hatching().BooleanSubtract( holes );
        hatching().Fracture();

        // Must re-rotate after Fracture().  Clipper struggles mightily with fracturing
        // 45-degree holes.
        hatching().Rotate( ANGLE_45 );

        if( !knockouts.IsEmpty() )
        {
            hatching().BooleanSubtract( knockouts );
            hatching().Fracture();
        }

        m_hatchingDirty = false;
    }
}


void EDA_SHAPE::move( const VECTOR2I& aMoveVector )
{
    switch ( m_shape )
    {
    case SHAPE_T::ARC:
        m_arcCenter += aMoveVector;
        m_arcMidData.center += aMoveVector;
        m_arcMidData.start += aMoveVector;
        m_arcMidData.end += aMoveVector;
        m_arcMidData.mid += aMoveVector;
        KI_FALLTHROUGH;

    case SHAPE_T::SEGMENT:
    case SHAPE_T::RECTANGLE:
    case SHAPE_T::CIRCLE:
        m_start += aMoveVector;
        m_end += aMoveVector;
        break;

    case SHAPE_T::POLY:
        GetPolyShape().Move( aMoveVector );
        break;

    case SHAPE_T::BEZIER:
        m_start += aMoveVector;
        m_end += aMoveVector;
        m_bezierC1 += aMoveVector;
        m_bezierC2 += aMoveVector;

        for( VECTOR2I& pt : m_bezierPoints )
            pt += aMoveVector;

        break;

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        m_ellipse.Center += aMoveVector;
        m_start += aMoveVector;
        m_end += aMoveVector;
        break;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        break;
    }

    // Translate the cached hatch geometry instead of leaving it stale. The hatch pattern is
    // invariant under translation, so shifting line endpoints is sufficient and keeps the
    // display correct during interactive moves without hitting GenerateHatchLines().
    if( m_hatchingCache )
    {
        for( SEG& seg : m_hatchingCache->hatchLines )
        {
            seg.A += aMoveVector;
            seg.B += aMoveVector;
        }

        m_hatchingCache->hatching.Move( aMoveVector );
    }

    m_hatchingDirty = true;
}


void EDA_SHAPE::scale( double aScale )
{
    auto scalePt =
            [&]( VECTOR2I& pt )
            {
                pt.x = KiROUND( pt.x * aScale );
                pt.y = KiROUND( pt.y * aScale );
            };

    switch( m_shape )
    {
    case SHAPE_T::ARC:
        scalePt( m_arcCenter );
        KI_FALLTHROUGH;

    case SHAPE_T::SEGMENT:
    case SHAPE_T::RECTANGLE:
    case SHAPE_T::CIRCLE:
        scalePt( m_start );
        scalePt( m_end );
        break;

    case SHAPE_T::POLY: // polygon
    {
        std::vector<VECTOR2I> pts;

        for( int ii = 0; ii < GetPolyShape().OutlineCount(); ++ ii )
        {
            for( const VECTOR2I& pt : GetPolyShape().Outline( ii ).CPoints() )
            {
                pts.emplace_back( pt );
                scalePt( pts.back() );
            }
        }

        SetPolyPoints( pts );
    }
        break;

    case SHAPE_T::BEZIER:
        scalePt( m_start );
        scalePt( m_end );
        scalePt( m_bezierC1 );
        scalePt( m_bezierC2 );
        RebuildBezierToSegmentsPointsList( getMaxError() );
        break;

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        scalePt( m_ellipse.Center );
        m_ellipse.MajorRadius = KiROUND( std::abs( m_ellipse.MajorRadius * aScale ) );
        m_ellipse.MinorRadius = KiROUND( std::abs( m_ellipse.MinorRadius * aScale ) );
        recalcEllipseArcEndpoints();
        break;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        break;
    }

    m_hatchingDirty = true;
}


void EDA_SHAPE::rotate( const VECTOR2I& aRotCentre, const EDA_ANGLE& aAngle )
{
    switch( m_shape )
    {
    case SHAPE_T::SEGMENT:
    case SHAPE_T::CIRCLE:
        RotatePoint( m_start, aRotCentre, aAngle );
        RotatePoint( m_end, aRotCentre, aAngle );
        break;

    case SHAPE_T::ARC:
        RotatePoint( m_start, aRotCentre, aAngle );
        RotatePoint( m_end, aRotCentre, aAngle );
        RotatePoint( m_arcCenter, aRotCentre, aAngle );
        RotatePoint( m_arcMidData.start, aRotCentre, aAngle );
        RotatePoint( m_arcMidData.end, aRotCentre, aAngle );
        RotatePoint( m_arcMidData.mid, aRotCentre, aAngle );
        RotatePoint( m_arcMidData.center, aRotCentre, aAngle );
        break;

    case SHAPE_T::RECTANGLE:
        if( aAngle.IsCardinal() )
        {
            RotatePoint( m_start, aRotCentre, aAngle );
            RotatePoint( m_end, aRotCentre, aAngle );
        }
        else
        {
            // Convert non-cardinally-rotated rect to a polygon.
            ROUNDRECT rr( SHAPE_RECT( GetStart(), GetRectangleWidth(), GetRectangleHeight() ), m_cornerRadius );
            SetShape( SHAPE_T::POLY );
            rr.TransformToPolygon( GetPolyShape(), getMaxError() );
            GetPolyShape().Rotate( aAngle, aRotCentre );
        }

        break;

    case SHAPE_T::POLY:
        GetPolyShape().Rotate( aAngle, aRotCentre );
        break;

    case SHAPE_T::BEZIER:
        RotatePoint( m_start, aRotCentre, aAngle );
        RotatePoint( m_end, aRotCentre, aAngle );
        RotatePoint( m_bezierC1, aRotCentre, aAngle );
        RotatePoint( m_bezierC2, aRotCentre, aAngle );

        for( VECTOR2I& pt : m_bezierPoints )
            RotatePoint( pt, aRotCentre, aAngle);

        break;

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        RotatePoint( m_ellipse.Center, aRotCentre, aAngle );

        // Ellipse rotation is the CCW angle of the major axis in standard math
        // coordinates (Y-up).  RotatePoint uses KiCad's Y-down screen convention,
        // so a positive aAngle rotates visually CCW on screen but corresponds to
        // a negative rotation in the math frame.  Hence -= rather than +=.
        m_ellipse.Rotation -= aAngle;
        recalcEllipseArcEndpoints();
        break;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        break;
    }

    m_hatchingDirty = true;
}


void EDA_SHAPE::flip( const VECTOR2I& aCentre, FLIP_DIRECTION aFlipDirection )
{
    switch ( m_shape )
    {
    case SHAPE_T::SEGMENT:
    case SHAPE_T::RECTANGLE:
        MIRROR( m_start, aCentre, aFlipDirection );
        MIRROR( m_end, aCentre, aFlipDirection );
        break;

    case SHAPE_T::CIRCLE:
        MIRROR( m_start, aCentre, aFlipDirection );
        MIRROR( m_end, aCentre, aFlipDirection );
        break;

    case SHAPE_T::ARC:
        MIRROR( m_start, aCentre, aFlipDirection );
        MIRROR( m_end, aCentre, aFlipDirection );
        MIRROR( m_arcCenter, aCentre, aFlipDirection );

        // Keep the arc direction.  The line endings stay with their points.
        std::swap( m_start, m_end );
        std::swap( m_startEnding, m_endEnding );
        m_endsSwapped = true;
        break;

    case SHAPE_T::POLY:
        GetPolyShape().Mirror( aCentre, aFlipDirection );
        break;

    case SHAPE_T::BEZIER:
        MIRROR( m_start, aCentre, aFlipDirection );
        MIRROR( m_end, aCentre, aFlipDirection );
        MIRROR( m_bezierC1, aCentre, aFlipDirection );
        MIRROR( m_bezierC2, aCentre, aFlipDirection );

        RebuildBezierToSegmentsPointsList( getMaxError() );
        break;

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        m_ellipse.Mirror( aCentre, aFlipDirection );
        recalcEllipseArcEndpoints();
        break;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        break;
    }

    m_hatchingDirty = true;
}


void EDA_SHAPE::mirror( const SEG& aAxis )
{
    switch( m_shape )
    {
    case SHAPE_T::SEGMENT:
    case SHAPE_T::CIRCLE:
        m_start = aAxis.ReflectPoint( m_start );
        m_end = aAxis.ReflectPoint( m_end );
        break;

    case SHAPE_T::RECTANGLE:
        if( aAxis.A.x == aAxis.B.x || aAxis.A.y == aAxis.B.y )
        {
            // An axis-aligned rectangle stays a rectangle.
            m_start = aAxis.ReflectPoint( m_start );
            m_end = aAxis.ReflectPoint( m_end );
        }
        else
        {
            // Convert non-cardinally-mirrored rect to a polygon.
            ROUNDRECT rr( SHAPE_RECT( GetStart(), GetRectangleWidth(), GetRectangleHeight() ), m_cornerRadius );
            SetShape( SHAPE_T::POLY );
            rr.TransformToPolygon( GetPolyShape(), getMaxError() );
            GetPolyShape().Mirror( aAxis );
        }

        break;

    case SHAPE_T::ARC:
    {
        const VECTOR2I start = aAxis.ReflectPoint( m_start );

        SetArcGeometry( start, aAxis.ReflectPoint( GetArcMid() ), aAxis.ReflectPoint( m_end ) );

        // SetArcGeometry() swaps the ends of a reversed arc.  The line endings stay with their points.
        if( m_start != start )
            std::swap( m_startEnding, m_endEnding );

        break;
    }

    case SHAPE_T::POLY:
        GetPolyShape().Mirror( aAxis );
        break;

    case SHAPE_T::BEZIER:
        m_start = aAxis.ReflectPoint( m_start );
        m_end = aAxis.ReflectPoint( m_end );
        m_bezierC1 = aAxis.ReflectPoint( m_bezierC1 );
        m_bezierC2 = aAxis.ReflectPoint( m_bezierC2 );

        RebuildBezierToSegmentsPointsList( getMaxError() );
        break;

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
    {
        const EDA_ANGLE axisAngle = EDA_ANGLE( aAxis.B - aAxis.A );
        const EDA_ANGLE oldStart = m_ellipse.StartAngle;

        m_ellipse.Center = aAxis.ReflectPoint( m_ellipse.Center );
        m_ellipse.Rotation = m_ellipse.Rotation.Reflect( axisAngle );
        m_ellipse.Rotation.Normalize();

        // The mirrored parameterisation runs the other way round.
        m_ellipse.StartAngle = -m_ellipse.EndAngle;
        m_ellipse.EndAngle = -oldStart;

        recalcEllipseArcEndpoints();
        break;
    }

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        break;
    }

    m_hatchingDirty = true;
}


void EDA_SHAPE::RebuildBezierToSegmentsPointsList( int aMaxError )
{
    // Has meaning only for SHAPE_T::BEZIER
    if( m_shape != SHAPE_T::BEZIER )
    {
        m_bezierPoints.clear();
        return;
    }

    // Rebuild the m_BezierPoints vertex list that approximate the Bezier curve
    m_bezierPoints = buildBezierToSegmentsPointsList( aMaxError );
}


const std::vector<VECTOR2I> EDA_SHAPE::buildBezierToSegmentsPointsList( int aMaxError ) const
{
    std::vector<VECTOR2I> bezierPoints;

    // Rebuild the m_BezierPoints vertex list that approximate the Bezier curve
    std::vector<VECTOR2I> ctrlPoints = { m_start, m_bezierC1, m_bezierC2, m_end };
    BEZIER_POLY converter( ctrlPoints );
    converter.GetPoly( bezierPoints, aMaxError );

    return bezierPoints;
}


SHAPE_ELLIPSE EDA_SHAPE::buildShapeEllipse() const
{
    if( m_shape == SHAPE_T::ELLIPSE_ARC )
    {
        return SHAPE_ELLIPSE( m_ellipse.Center, m_ellipse.MajorRadius, m_ellipse.MinorRadius, m_ellipse.Rotation,
                              m_ellipse.StartAngle, m_ellipse.EndAngle );
    }

    return SHAPE_ELLIPSE( m_ellipse.Center, m_ellipse.MajorRadius, m_ellipse.MinorRadius, m_ellipse.Rotation );
}


void EDA_SHAPE::recalcEllipseArcEndpoints()
{
    if( m_editState != 0 )
        return;

    if( m_shape == SHAPE_T::ELLIPSE )
    {
        const double phi = m_ellipse.Rotation.AsRadians();
        m_start = m_ellipse.Center;
        m_end = m_start
                + VECTOR2I( KiROUND( m_ellipse.MajorRadius * std::cos( phi ) ),
                            KiROUND( m_ellipse.MajorRadius * std::sin( phi ) ) );
        return;
    }

    if( m_shape != SHAPE_T::ELLIPSE_ARC )
        return;

    m_arcCenter = m_ellipse.Center;

    const double   a = m_ellipse.MajorRadius;
    const double   b = m_ellipse.MinorRadius;
    const double   phi = m_ellipse.Rotation.AsRadians();
    const double   cosPhi = std::cos( phi );
    const double   sinPhi = std::sin( phi );
    const VECTOR2I c = m_ellipse.Center;

    auto eval = [&]( double theta ) -> VECTOR2I
    {
        const double lx = a * std::cos( theta );
        const double ly = b * std::sin( theta );
        return c + VECTOR2I( KiROUND( lx * cosPhi - ly * sinPhi ), KiROUND( lx * sinPhi + ly * cosPhi ) );
    };

    m_start = eval( m_ellipse.StartAngle.AsRadians() );
    m_end = eval( m_ellipse.EndAngle.AsRadians() );
}


VECTOR2I EDA_SHAPE::getCenter() const
{
    switch( m_shape )
    {
    case SHAPE_T::ARC:
        return m_arcCenter;

    case SHAPE_T::CIRCLE:
        return m_start;

    case SHAPE_T::SEGMENT:
        // Midpoint of the line
        return ( m_start + m_end ) / 2;

    case SHAPE_T::POLY:
    case SHAPE_T::RECTANGLE:
    case SHAPE_T::BEZIER:
        return getBoundingBox().Centre();

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        return m_ellipse.Center;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        return VECTOR2I();
    }
}


void EDA_SHAPE::SetCenter( const VECTOR2I& aCenter )
{
    switch( m_shape )
    {
    case SHAPE_T::ARC:
        m_arcCenter = aCenter;
        break;

    case SHAPE_T::CIRCLE:
    {
        // Route through SetStart / SetEnd so subclasses sync lib coords.
        const VECTOR2I delta = aCenter - m_start;
        SetEnd( m_end + delta );
        SetStart( aCenter );
        m_hatchingDirty = true;
        break;
    }

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        m_ellipse.Center = aCenter;
        m_hatchingDirty = true;
        recalcEllipseArcEndpoints();
        break;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
    }
}


VECTOR2I EDA_SHAPE::GetArcMid() const
{
    // If none of the input data have changed since we loaded the arc, keep the original mid point data
    // to minimize churn
    if( m_arcMidData.start == m_start && m_arcMidData.end == m_end && m_arcMidData.center == m_arcCenter )
        return m_arcMidData.mid;

    VECTOR2I mid = m_start;
    RotatePoint( mid, m_arcCenter, -GetArcAngle() / 2.0 );
    return mid;
}


void EDA_SHAPE::CalcArcAngles( EDA_ANGLE& aStartAngle, EDA_ANGLE& aEndAngle ) const
{
    VECTOR2D startRadial( GetStart() - getCenter() );
    VECTOR2D endRadial( GetEnd() - getCenter() );

    aStartAngle = EDA_ANGLE( startRadial );
    aEndAngle = EDA_ANGLE( endRadial );

    if( aEndAngle == aStartAngle )
        aEndAngle = aStartAngle + ANGLE_360; // ring, not null

    while( aEndAngle < aStartAngle )
        aEndAngle += ANGLE_360;
}


int EDA_SHAPE::GetRadius() const
{
    double radius = 0.0;

    switch( m_shape )
    {
    case SHAPE_T::ARC:
        radius = m_arcCenter.Distance( m_start );
        break;

    case SHAPE_T::CIRCLE:
        radius = m_start.Distance( m_end );
        break;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
    }

    // don't allow degenerate circles/arcs
    if( radius > (double) INT_MAX / 2.0 )
        radius = (double) INT_MAX / 2.0;

    return std::max( 1, KiROUND( radius ) );
}


void EDA_SHAPE::SetCachedArcData( const VECTOR2I& aStart, const VECTOR2I& aMid,
                                  const VECTOR2I& aEnd, const VECTOR2I& aCenter )
{
    m_arcMidData.start = aStart;
    m_arcMidData.end = aEnd;
    m_arcMidData.center = aCenter;
    m_arcMidData.mid = aMid;
}


void EDA_SHAPE::SetArcOrSegment( const VECTOR2I& aStart, const VECTOR2I& aMid, const VECTOR2I& aEnd )
{
    if( IsStraightArc( aStart, aMid, aEnd ) )
    {
        SetShape( SHAPE_T::SEGMENT );
        SetStart( aStart );
        SetEnd( aEnd );
    }
    else
    {
        SetArcGeometry( aStart, aMid, aEnd );
    }
}


void EDA_SHAPE::SetArcGeometry( const VECTOR2I& aStart, const VECTOR2I& aMid, const VECTOR2I& aEnd )
{
    m_arcMidData = {};
    m_start = aStart;
    m_end = aEnd;
    m_arcCenter = CalcArcCenter( aStart, aMid, aEnd );
    VECTOR2I new_mid = GetArcMid();

    m_endsSwapped = false;

    /*
     * If the input winding doesn't match our internal winding, the calculated midpoint will end
     * up on the other side of the arc.  In this case, we need to flip the start/end points and
     * flag this change for the system.
     */
    VECTOR2D dist( new_mid - aMid );
    VECTOR2D dist2( new_mid - m_arcCenter );

    if( dist.SquaredEuclideanNorm() > dist2.SquaredEuclideanNorm() )
    {
        std::swap( m_start, m_end );
        m_endsSwapped = true;
    }

    // Watch the ordering here.  GetArcMid above needs to be called prior to initializing the
    // m_arcMidData structure in order to ensure we get the calculated variant, not the cached.
    // The cache is keyed on the stored ends, so it must follow any swap or GetArcMid never hits it
    SetCachedArcData( m_start, aMid, m_end, m_arcCenter );

    m_hatchingDirty = true;
}


EDA_ANGLE EDA_SHAPE::GetSegmentAngle() const
{
    EDA_ANGLE angle( atan2( static_cast<double>( GetStart().y - GetEnd().y ),
                            static_cast<double>( GetEnd().x - GetStart().x ) ), RADIANS_T );

    return angle;
}


EDA_ANGLE EDA_SHAPE::GetArcAngle() const
{
    EDA_ANGLE startAngle;
    EDA_ANGLE endAngle;

    CalcArcAngles( startAngle, endAngle );

    return endAngle - startAngle;
}


bool EDA_SHAPE::IsClockwiseArc() const
{
    if( m_shape == SHAPE_T::ARC )
    {
        VECTOR2D mid = GetArcMid();

        double orient = ( mid.x - m_start.x ) * ( m_end.y - m_start.y )
                        - ( mid.y - m_start.y ) * ( m_end.x - m_start.x );

        return orient < 0;
    }

    UNIMPLEMENTED_FOR( SHAPE_T_asString() );
    return false;
}


void EDA_SHAPE::SetArcAngleAndEnd( const EDA_ANGLE& aAngle, bool aCheckNegativeAngle )
{
    EDA_ANGLE angle( aAngle );

    m_end = m_start;
    RotatePoint( m_end, m_arcCenter, -angle.Normalize720() );

    if( aCheckNegativeAngle && aAngle < ANGLE_0 )
    {
        std::swap( m_start, m_end );
        m_endsSwapped = true;
    }
}


wxString EDA_SHAPE::getFriendlyName( FRAME_T aFrameType ) const
{
    if( IsProxyItem() )
    {
        switch( m_shape )
        {
        case SHAPE_T::RECTANGLE: return _( "Pad Number Box" );
        case SHAPE_T::SEGMENT:   return _( "Thermal Spoke Template" );
        default:                 return _( "Unrecognized" );
        }
    }
    else if( aFrameType == FRAME_SCH_SYMBOL_EDITOR && m_shape == SHAPE_T::POLY )
    {
        return _( "Connected Lines" );
    }
    else
    {
        switch( m_shape )
        {
        case SHAPE_T::CIRCLE:      return _( "Circle" );
        case SHAPE_T::ARC:         return _( "Arc" );
        case SHAPE_T::BEZIER:      return _( "Curve" );
        case SHAPE_T::POLY:        return _( "Polygon" );
        case SHAPE_T::RECTANGLE:   return _( "Rectangle" );
        case SHAPE_T::SEGMENT:     return _( "Segment" );
        case SHAPE_T::ELLIPSE:     return _( "Ellipse" );
        case SHAPE_T::ELLIPSE_ARC: return _( "Elliptical Arc" );
        default:                   return _( "Unrecognized" );
        }
    }
}


void EDA_SHAPE::ShapeGetMsgPanelInfo( EDA_DRAW_FRAME* aFrame, std::vector<MSG_PANEL_ITEM>& aList )
{
    wxString msg;

    wxString shape = _( "Shape" );
    aList.emplace_back( shape, getFriendlyName( aFrame->GetFrameType() ) );

    switch( m_shape )
    {
    case SHAPE_T::CIRCLE:
        aList.emplace_back( _( "Radius" ), aFrame->MessageTextFromValue( GetRadius() ) );
        break;

    case SHAPE_T::ARC:
        aList.emplace_back( _( "Length" ), aFrame->MessageTextFromValue( GetLength() ) );

        msg = EDA_UNIT_UTILS::UI::MessageTextFromValue( GetArcAngle() );
        aList.emplace_back( _( "Angle" ), msg );

        aList.emplace_back( _( "Radius" ), aFrame->MessageTextFromValue( GetRadius() ) );
        break;

    case SHAPE_T::BEZIER:
        aList.emplace_back( _( "Length" ), aFrame->MessageTextFromValue( GetLength() ) );
        break;

    case SHAPE_T::ELLIPSE:
        aList.emplace_back( _( "Length" ), aFrame->MessageTextFromValue( GetLength() ) );
        aList.emplace_back( _( "Major Radius" ), aFrame->MessageTextFromValue( GetEllipseMajorRadius() ) );
        aList.emplace_back( _( "Minor Radius" ), aFrame->MessageTextFromValue( GetEllipseMinorRadius() ) );
        aList.emplace_back( _( "Rotation" ), EDA_UNIT_UTILS::UI::MessageTextFromValue( GetEllipseRotation() ) );
        break;

    case SHAPE_T::ELLIPSE_ARC:
        aList.emplace_back( _( "Length" ), aFrame->MessageTextFromValue( GetLength() ) );
        aList.emplace_back( _( "Major Radius" ), aFrame->MessageTextFromValue( GetEllipseMajorRadius() ) );
        aList.emplace_back( _( "Minor Radius" ), aFrame->MessageTextFromValue( GetEllipseMinorRadius() ) );
        aList.emplace_back( _( "Rotation" ), EDA_UNIT_UTILS::UI::MessageTextFromValue( GetEllipseRotation() ) );
        aList.emplace_back( _( "Start Angle" ), EDA_UNIT_UTILS::UI::MessageTextFromValue( GetEllipseStartAngle() ) );
        aList.emplace_back( _( "End Angle" ), EDA_UNIT_UTILS::UI::MessageTextFromValue( GetEllipseEndAngle() ) );
        break;

    case SHAPE_T::POLY:
    {
        int pointCount = 0;

        if( GetPolyShape().OutlineCount() > 0 )
            pointCount = GetPolyShape().Outline( 0 ).PointCount();

        msg.Printf( wxS( "%d" ), pointCount );
        aList.emplace_back( _( "Points" ), msg );
        break;
    }
    case SHAPE_T::RECTANGLE:
        aList.emplace_back( _( "Width" ), aFrame->MessageTextFromValue( std::abs( GetEnd().x - GetStart().x ) ) );
        aList.emplace_back( _( "Height" ), aFrame->MessageTextFromValue( std::abs( GetEnd().y - GetStart().y ) ) );
        break;

    case SHAPE_T::SEGMENT:
    {
        aList.emplace_back( _( "Length" ), aFrame->MessageTextFromValue( GetStart().Distance( GetEnd() ) ));

        // angle counter-clockwise from 3'o-clock
        EDA_ANGLE angle( atan2( (double)( GetStart().y - GetEnd().y ), (double)( GetEnd().x - GetStart().x ) ),
                         RADIANS_T );
        aList.emplace_back( _( "Angle" ), EDA_UNIT_UTILS::UI::MessageTextFromValue( angle ) );
        break;
    }

    default:
        break;
    }

    m_stroke.GetMsgPanelInfo( aFrame, aList );
}


const BOX2I EDA_SHAPE::getBoundingBox() const
{
    BOX2I bbox;

    switch( m_shape )
    {
    case SHAPE_T::RECTANGLE:
        for( VECTOR2I& pt : GetRectCorners() )
            bbox.Merge( pt );

        break;

    case SHAPE_T::SEGMENT:
        bbox.SetOrigin( GetStart() );
        bbox.SetEnd( GetEnd() );
        break;

    case SHAPE_T::CIRCLE:
        bbox.SetOrigin( GetStart() );
        bbox.Inflate( GetRadius() );
        break;

    case SHAPE_T::ARC:
        computeArcBBox( bbox );
        break;

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        bbox = buildShapeEllipse().BBox( 0 ); break;

    case SHAPE_T::POLY:
        if( GetPolyShape().IsEmpty() )
            break;

        for( auto iter = GetPolyShape().CIterate(); iter; iter++ )
            bbox.Merge( *iter );

        break;

    case SHAPE_T::BEZIER:
        // Bezier BBoxes are not trivial to compute, so we approximate it by
        // using the bounding box of the curve (not control!) points.
        for( const VECTOR2I& pt : m_bezierPoints )
            bbox.Merge( pt );

        break;

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        break;
    }

    bbox.Inflate( std::max( 0, GetWidth() ) / 2 );
    bbox.Normalize();

    return bbox;
}


static bool hasLineEnding( const LINE_ENDING& aStartEnding, const LINE_ENDING& aEndEnding );


bool EDA_SHAPE::hitTest( const VECTOR2I& aPosition, int aAccuracy ) const
{
    if( hasLineEnding( m_startEnding, m_endEnding ) )
    {
        SHAPE_COMPOUND shape( MakeEffectiveShapesWithLineEndings( GetEffectiveWidth() ) );
        const SHAPE&   hitShape = shape;

        return hitShape.Collide( aPosition, std::max( 0, aAccuracy ) );
    }

    double maxdist = aAccuracy;

    if( GetWidth() > 0 )
        maxdist += GetWidth() / 2.0;

    switch( m_shape )
    {
    case SHAPE_T::CIRCLE:
    {
        double radius = GetRadius();
        double dist = aPosition.Distance( getCenter() );

        if( IsFilledForHitTesting() )
            return dist <= radius + maxdist;          // Filled circle hit-test
        else if( abs( radius - dist ) <= maxdist )    // Ring hit-test
            return true;

        if( IsHatchedFill() && GetHatching().Collide( aPosition, maxdist ) )
            return true;

        return false;
    }

    case SHAPE_T::ARC:
    {
        if( aPosition.Distance( m_start ) <= maxdist )
            return true;

        if( aPosition.Distance( m_end ) <= maxdist )
            return true;

        if( IsHatchedFill() && GetHatching().Collide( aPosition, maxdist ) )
            return true;

        double   radius = GetRadius();
        VECTOR2D relPos( VECTOR2D( aPosition ) - getCenter() );
        double   dist = relPos.EuclideanNorm();

        if( IsFilledForHitTesting() )
        {
            // Check distance from arc center
            if( dist > radius + maxdist )
                return false;
        }
        else
        {
            // Check distance from arc circumference
            if( abs( radius - dist ) > maxdist )
                return false;
        }

        // Finally, check to see if it's within arc's swept angle.
        EDA_ANGLE startAngle;
        EDA_ANGLE endAngle;
        CalcArcAngles( startAngle, endAngle );

        EDA_ANGLE relPosAngle( relPos );

        startAngle.Normalize();
        endAngle.Normalize();
        relPosAngle.Normalize();

        if( endAngle > startAngle )
            return relPosAngle >= startAngle && relPosAngle <= endAngle;
        else
            return relPosAngle >= startAngle || relPosAngle <= endAngle;
    }

    case SHAPE_T::BEZIER:
    {
        const std::vector<VECTOR2I>* pts = &m_bezierPoints;
        std::vector<VECTOR2I> updatedBezierPoints;

        if( m_bezierPoints.empty() )
        {
            BEZIER_POLY converter( m_start, m_bezierC1, m_bezierC2, m_end );
            converter.GetPoly( updatedBezierPoints, aAccuracy / 2 );
            pts = &updatedBezierPoints;
        }

        for( unsigned int i = 1; i < pts->size(); i++ )
        {
            if( TestSegmentHit( aPosition, ( *pts )[i - 1], ( *pts )[i], maxdist ) )
                return true;
        }

        return false;
    }
    case SHAPE_T::SEGMENT:
        return TestSegmentHit( aPosition, GetStart(), GetEnd(), maxdist );

    case SHAPE_T::RECTANGLE:
        if( IsProxyItem() || IsFilledForHitTesting() )   // Filled rect hit-test
        {
            SHAPE_POLY_SET poly;
            poly.NewOutline();

            for( const VECTOR2I& pt : GetRectCorners() )
                poly.Append( pt );

            return poly.Collide( aPosition, maxdist );
        }
        else if( m_cornerRadius > 0 )
        {
            ROUNDRECT rr( SHAPE_RECT( GetStart(), GetRectangleWidth(), GetRectangleHeight() ), m_cornerRadius );
            SHAPE_POLY_SET poly;
            rr.TransformToPolygon( poly, getMaxError() );

            if( poly.CollideEdge( aPosition, nullptr, maxdist ) )
                return true;
        }
        else
        {
            std::vector<VECTOR2I> pts = GetRectCorners();

            if( TestSegmentHit( aPosition, pts[0], pts[1], maxdist )
                    || TestSegmentHit( aPosition, pts[1], pts[2], maxdist )
                    || TestSegmentHit( aPosition, pts[2], pts[3], maxdist )
                    || TestSegmentHit( aPosition, pts[3], pts[0], maxdist ) )
            {
                return true;
            }
        }

        if( IsHatchedFill() && GetHatching().Collide( aPosition, maxdist ) )
            return true;

        return false;

    case SHAPE_T::POLY:
        if( GetPolyShape().OutlineCount() < 1 )     // empty poly
            return false;

        if( IsFilledForHitTesting() )
        {
            if( !GetPolyShape().COutline( 0 ).IsClosed() )
            {
                // Only one outline is expected
                SHAPE_LINE_CHAIN copy( GetPolyShape().COutline( 0 ) );
                copy.SetClosed( true );
                return copy.Collide( aPosition, maxdist );
            }
            else
            {
                return GetPolyShape().Collide( aPosition, maxdist );
            }
        }
        else
        {
            if( GetPolyShape().CollideEdge( aPosition, nullptr, maxdist ) )
                return true;

            if( IsHatchedFill() && GetHatching().Collide( aPosition, maxdist ) )
                return true;

            return false;
        }

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
    {
        SHAPE_ELLIPSE e = buildShapeEllipse();

        const double maxdistSq = maxdist * maxdist;

        if( m_shape == SHAPE_T::ELLIPSE && IsFilledForHitTesting() )
        {
            // Filled closed ellipse
            if( static_cast<double>( e.SquaredDistance( aPosition, false ) ) <= maxdistSq )
                return true;
        }
        else
        {
            // Unfilled ring or arc
            if( static_cast<double>( e.SquaredDistance( aPosition, true ) ) <= maxdistSq )
                return true;
        }

        if( IsHatchedFill() && GetHatching().Collide( aPosition, maxdist ) )
            return true;

        return false;
    }

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        return false;
    }
}


bool EDA_SHAPE::hitTest( const BOX2I& aRect, bool aContained, int aAccuracy ) const
{
    BOX2I rect = aRect;
    rect.Normalize();
    rect.Inflate( aAccuracy );

    if( hasLineEnding( m_startEnding, m_endEnding ) )
    {
        SHAPE_LINE_CHAIN selection = KIGEOM::BoxToLineChain( rect );
        SHAPE_COMPOUND   shape( MakeEffectiveShapesWithLineEndings( GetEffectiveWidth() ) );

        return KIGEOM::ShapeHitTest( selection, shape, aContained );
    }

    BOX2I bbox = getBoundingBox();

    auto checkOutline =
            [&]( const SHAPE_LINE_CHAIN& outline )
            {
                int count = (int) outline.GetPointCount();

                for( int ii = 0; ii < count; ii++ )
                {
                    VECTOR2I vertex = outline.GetPoint( ii );

                    // Test if the point is within rect
                    if( rect.Contains( vertex ) )
                        return true;

                    if( ii + 1 < count )
                    {
                        VECTOR2I vertexNext = outline.GetPoint( ii + 1 );

                        // Test if this edge intersects rect
                        if( rect.Intersects( vertex, vertexNext ) )
                            return true;
                    }
                    else if( outline.IsClosed() )
                    {
                        VECTOR2I vertexNext = outline.GetPoint( 0 );

                        // Test if this edge intersects rect
                        if( rect.Intersects( vertex, vertexNext ) )
                            return true;
                    }
                }

                return false;
            };

    switch( m_shape )
    {
    case SHAPE_T::CIRCLE:
        // Test if area intersects or contains the circle:
        if( aContained )
        {
            return rect.Contains( bbox );
        }
        else
        {
            // If the rectangle does not intersect the bounding box, this is a much quicker test
            if( !rect.Intersects( bbox ) )
                return false;
            else
                return rect.IntersectsCircleEdge( getCenter(), GetRadius(), GetWidth() );
        }

    case SHAPE_T::ARC:
        // Test for full containment of this arc in the rect
        if( aContained )
        {
            return rect.Contains( bbox );
        }
        // Test if the rect crosses the arc
        else
        {
            if( !rect.Intersects( bbox ) )
                return false;

            if( IsAnyFill() )
            {
                return ( rect.Intersects( getCenter(), GetStart() )
                      || rect.Intersects( getCenter(), GetEnd() )
                      || rect.IntersectsCircleEdge( getCenter(), GetRadius(), GetWidth() ) );
            }
            else
            {
                return rect.IntersectsCircleEdge( getCenter(), GetRadius(), GetWidth() );
            }
        }

    case SHAPE_T::RECTANGLE:
        if( aContained )
        {
            return rect.Contains( bbox );
        }
        else if( m_cornerRadius > 0 )
        {
            ROUNDRECT rr( SHAPE_RECT( GetStart(), GetRectangleWidth(), GetRectangleHeight() ), m_cornerRadius );
            SHAPE_POLY_SET poly;
            rr.TransformToPolygon( poly, getMaxError() );

            // Account for the width of the line
            rect.Inflate( GetWidth() / 2 );

            return checkOutline( poly.Outline( 0 ) );
        }
        else
        {
            std::vector<VECTOR2I> pts = GetRectCorners();

            // Account for the width of the lines
            rect.Inflate( GetWidth() / 2 );
            return ( rect.Intersects( pts[0], pts[1] )
                  || rect.Intersects( pts[1], pts[2] )
                  || rect.Intersects( pts[2], pts[3] )
                  || rect.Intersects( pts[3], pts[0] ) );
        }

    case SHAPE_T::SEGMENT:
        if( aContained )
        {
            return rect.Contains( GetStart() ) && rect.Contains( GetEnd() );
        }
        else
        {
            // Account for the width of the line
            rect.Inflate( GetWidth() / 2 );
            return rect.Intersects( GetStart(), GetEnd() );
        }

    case SHAPE_T::POLY:
        if( aContained )
        {
            return rect.Contains( bbox );
        }
        else
        {
            // Fast test: if rect is outside the polygon bounding box,
            // rectangles cannot intersect
            if( !rect.Intersects( bbox ) )
                return false;

            // Account for the width of the line
            rect.Inflate( GetWidth() / 2 );

            for( int ii = 0; ii < GetPolyShape().OutlineCount(); ++ii )
            {
                if( checkOutline( GetPolyShape().Outline( ii ) ) )
                    return true;
            }

            return false;
        }

    case SHAPE_T::BEZIER:
        if( aContained )
        {
            return rect.Contains( bbox );
        }
        else
        {
            // Fast test: if rect is outside the polygon bounding box,
            // rectangles cannot intersect
            if( !rect.Intersects( bbox ) )
                return false;

            // Account for the width of the line
            rect.Inflate( GetWidth() / 2 );
            const std::vector<VECTOR2I>* pts = &m_bezierPoints;
            std::vector<VECTOR2I> updatedBezierPoints;

            if( m_bezierPoints.empty() )
            {
                BEZIER_POLY converter( m_start, m_bezierC1, m_bezierC2, m_end );
                converter.GetPoly( updatedBezierPoints, aAccuracy / 2 );
                pts = &updatedBezierPoints;
            }

            for( unsigned ii = 1; ii < pts->size(); ii++ )
            {
                VECTOR2I vertex = ( *pts )[ii - 1];
                VECTOR2I vertexNext = ( *pts )[ii];

                // Test if the point is within rect
                if( rect.Contains( vertex ) )
                    return true;

                // Test if this edge intersects rect
                if( rect.Intersects( vertex, vertexNext ) )
                    return true;
            }

            return false;
        }

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        if( aContained )
        {
            return rect.Contains( bbox );
        }
        else
        {
            if( !rect.Intersects( bbox ) )
                return false;

            SHAPE_ELLIPSE e = buildShapeEllipse();

            const int              tessError = std::max( 1, aAccuracy / 2 );
            const SHAPE_LINE_CHAIN chain = e.ConvertToPolyline( tessError );

            // Account for the width of the line
            rect.Inflate( GetWidth() / 2 );
            return checkOutline( chain );
        }

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        return false;
    }
}


bool EDA_SHAPE::hitTest( const SHAPE_LINE_CHAIN& aPoly, bool aContained ) const
{
    SHAPE_COMPOUND shape( hasLineEnding( m_startEnding, m_endEnding )
                                  ? MakeEffectiveShapesWithLineEndings( GetEffectiveWidth() )
                                  : MakeEffectiveShapes() );

    return KIGEOM::ShapeHitTest( aPoly, shape, aContained );
}


std::vector<VECTOR2I> EDA_SHAPE::GetRectCorners() const
{
    std::vector<VECTOR2I> pts;
    VECTOR2I              topLeft = GetStart();
    VECTOR2I              botRight = GetEnd();

    pts.emplace_back( topLeft );
    pts.emplace_back( botRight.x, topLeft.y );
    pts.emplace_back( botRight );
    pts.emplace_back( topLeft.x, botRight.y );

    return pts;
}


std::vector<VECTOR2I> EDA_SHAPE::GetCornersInSequence( EDA_ANGLE angle ) const
{
    std::vector<VECTOR2I> pts;

    angle.Normalize();

    BOX2I bbox = getBoundingBox();
    bbox.Normalize();

    if( angle.IsCardinal() )
    {
        if( angle == ANGLE_0 )
        {
            pts.emplace_back( VECTOR2I( bbox.GetLeft(), bbox.GetTop() ) );
            pts.emplace_back( VECTOR2I( bbox.GetRight(), bbox.GetTop() ) );
            pts.emplace_back( VECTOR2I( bbox.GetRight(), bbox.GetBottom() ) );
            pts.emplace_back( VECTOR2I( bbox.GetLeft(), bbox.GetBottom() ) );
        }
        else if( angle == ANGLE_90 )
        {
            pts.emplace_back( VECTOR2I( bbox.GetLeft(), bbox.GetBottom() ) );
            pts.emplace_back( VECTOR2I( bbox.GetLeft(), bbox.GetTop() ) );
            pts.emplace_back( VECTOR2I( bbox.GetRight(), bbox.GetTop() ) );
            pts.emplace_back( VECTOR2I( bbox.GetRight(), bbox.GetBottom() ) );
        }
        else if( angle == ANGLE_180 )
        {
            pts.emplace_back( VECTOR2I( bbox.GetRight(), bbox.GetBottom() ) );
            pts.emplace_back( VECTOR2I( bbox.GetLeft(), bbox.GetBottom() ) );
            pts.emplace_back( VECTOR2I( bbox.GetLeft(), bbox.GetTop() ) );
            pts.emplace_back( VECTOR2I( bbox.GetRight(), bbox.GetTop() ) );
        }
        else if( angle == ANGLE_270 )
        {
            pts.emplace_back( VECTOR2I( bbox.GetRight(), bbox.GetTop() ) );
            pts.emplace_back( VECTOR2I( bbox.GetRight(), bbox.GetBottom() ) );
            pts.emplace_back( VECTOR2I( bbox.GetLeft(), bbox.GetBottom() ) );
            pts.emplace_back( VECTOR2I( bbox.GetLeft(), bbox.GetTop() ) );
        }
    }
    else if( m_shape == SHAPE_T::RECTANGLE )
    {
        // Axis-aligned rectangle with non-cardinal rotation (used by textboxes).
        VECTOR2I center = bbox.GetCenter();

        VECTOR2I tl( bbox.GetLeft(), bbox.GetTop() );
        VECTOR2I tr( bbox.GetRight(), bbox.GetTop() );
        VECTOR2I br( bbox.GetRight(), bbox.GetBottom() );
        VECTOR2I bl( bbox.GetLeft(), bbox.GetBottom() );

        RotatePoint( tl, center, angle );
        RotatePoint( tr, center, angle );
        RotatePoint( br, center, angle );
        RotatePoint( bl, center, angle );

        pts.emplace_back( tl );
        pts.emplace_back( tr );
        pts.emplace_back( br );
        pts.emplace_back( bl );
    }
    else
    {
        // This function was originally located in pcb_textbox.cpp and was later moved to eda_shape.cpp.
        // As a result of this move, access to getCorners was lost, since it is defined in the PCB_SHAPE
        // class within pcb_shape.cpp and is not available in the current context.
        //
        // Additionally, GetRectCorners() cannot be used here, as it assumes the rectangle is rotated by
        // a cardinal angle. In non-cardinal cases, it returns incorrect values (e.g., (0, 0)).
        //
        // To address this, a portion of the getCorners implementation for SHAPE_T::POLY elements
        // has been replicated here to restore the correct behavior.
        std::vector<VECTOR2I> corners;

        for( int ii = 0; ii < GetPolyShape().OutlineCount(); ++ii )
        {
            for( const VECTOR2I& pt : GetPolyShape().Outline( ii ).CPoints() )
                corners.emplace_back( pt );
        }

        if( corners.empty() )
            return pts;

        while( corners.size() < 4 )
            corners.emplace_back( corners.back() + VECTOR2I( 10, 10 ) );

        VECTOR2I minX = corners[0];
        VECTOR2I maxX = corners[0];
        VECTOR2I minY = corners[0];
        VECTOR2I maxY = corners[0];

        for( const VECTOR2I& corner : corners )
        {
            if( corner.x < minX.x )
                minX = corner;

            if( corner.x > maxX.x )
                maxX = corner;

            if( corner.y < minY.y )
                minY = corner;

            if( corner.y > maxY.y )
                maxY = corner;
        }

        if( angle < ANGLE_90 )
        {
            pts.emplace_back( minX );
            pts.emplace_back( minY );
            pts.emplace_back( maxX );
            pts.emplace_back( maxY );
        }
        else if( angle < ANGLE_180 )
        {
            pts.emplace_back( maxY );
            pts.emplace_back( minX );
            pts.emplace_back( minY );
            pts.emplace_back( maxX );
        }
        else if( angle < ANGLE_270 )
        {
            pts.emplace_back( maxX );
            pts.emplace_back( maxY );
            pts.emplace_back( minX );
            pts.emplace_back( minY );
        }
        else
        {
            pts.emplace_back( minY );
            pts.emplace_back( maxX );
            pts.emplace_back( maxY );
            pts.emplace_back( minX );
        }
    }

    return pts;
}


void EDA_SHAPE::computeArcBBox( BOX2I& aBBox ) const
{
    // Start, end, and each inflection point the arc crosses will enclose the entire arc.
    // Only include the center when filled; it's not necessarily inside the BB of an unfilled
    // arc with a small included angle.
    aBBox.SetOrigin( m_start );
    aBBox.Merge( m_end );

    if( IsAnyFill() )
        aBBox.Merge( m_arcCenter );

    int       radius = GetRadius();
    EDA_ANGLE t1, t2;

    CalcArcAngles( t1, t2 );

    t1.Normalize();
    t2.Normalize();

    if( t2 > t1 )
    {
        if( t1 < ANGLE_0 && t2 > ANGLE_0 )
            aBBox.Merge( VECTOR2I( m_arcCenter.x + radius, m_arcCenter.y ) ); // right

        if( t1 < ANGLE_90 && t2 > ANGLE_90 )
            aBBox.Merge( VECTOR2I( m_arcCenter.x, m_arcCenter.y + radius ) ); // down

        if( t1 < ANGLE_180 && t2 > ANGLE_180 )
            aBBox.Merge( VECTOR2I( m_arcCenter.x - radius, m_arcCenter.y ) ); // left

        if( t1 < ANGLE_270 && t2 > ANGLE_270 )
            aBBox.Merge( VECTOR2I( m_arcCenter.x, m_arcCenter.y - radius ) ); // up
    }
    else
    {
        if( t1 < ANGLE_0 || t2 > ANGLE_0 )
            aBBox.Merge( VECTOR2I( m_arcCenter.x + radius, m_arcCenter.y ) ); // right

        if( t1 < ANGLE_90 || t2 > ANGLE_90 )
            aBBox.Merge( VECTOR2I( m_arcCenter.x, m_arcCenter.y + radius ) ); // down

        if( t1 < ANGLE_180 || t2 > ANGLE_180 )
            aBBox.Merge( VECTOR2I( m_arcCenter.x - radius, m_arcCenter.y ) ); // left

        if( t1 < ANGLE_270 || t2 > ANGLE_270 )
            aBBox.Merge( VECTOR2I( m_arcCenter.x, m_arcCenter.y - radius ) ); // up
    }
}


void EDA_SHAPE::SetPolyPoints( const std::vector<VECTOR2I>& aPoints )
{
    GetPolyShape().RemoveAllContours();
    GetPolyShape().NewOutline();

    for( const VECTOR2I& p : aPoints )
        GetPolyShape().Append( p.x, p.y );

    m_hatchingDirty = true;
}


std::vector<SHAPE*> EDA_SHAPE::MakeEffectiveShapesForStroking( int aLineWidth ) const
{
    if( aLineWidth < 0 )
        aLineWidth = GetEffectiveWidth();

    if( m_startEnding.GetShortenDepth( aLineWidth ) > 0 || m_endEnding.GetShortenDepth( aLineWidth ) > 0 )
    {
        switch( m_shape )
        {
        // Stroke() has no Bezier primitive, so it gets the flattened polyline.  One chain,
        // not loose segments, or the pattern restarts at every vertex (same reason as the
        // unshortened case below).
        case SHAPE_T::BEZIER:
        {
            std::vector<VECTOR2I> pts;

            for( const VECTOR2D& pt : ShortenedBezierPolyline( aLineWidth ) )
                pts.emplace_back( VECTOR2I( pt ) );

            return { new SHAPE_LINE_CHAIN( pts ) };
        }

        case SHAPE_T::SEGMENT:
        case SHAPE_T::ARC:
        case SHAPE_T::POLY:
        case SHAPE_T::ELLIPSE_ARC:
            return makeShortenedBodyShapes( aLineWidth, true );

        // Other shapes have no body shortening; fall through to the standard cases.
        default:
            break;
        }
    }

    switch( m_shape )
    {
    // Stroke() has no Bezier primitive, so it gets the flattened polyline.  One chain, not
    // loose segments, or the pattern restarts at every vertex.  This case goes away if
    // Bezier ever becomes a SHAPE of its own.
    case SHAPE_T::BEZIER:
        return { new SHAPE_LINE_CHAIN( buildBezierToSegmentsPointsList( getMaxError() ) ) };

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        return { new SHAPE_ELLIPSE( buildShapeEllipse() ) };

    default:
        return MakeEffectiveShapes( true );
    }
}


std::vector<SHAPE*> EDA_SHAPE::makeEffectiveShapes( bool aEdgeOnly, bool aLineChainOnly, bool aHittesting ) const
{
    std::vector<SHAPE*> effectiveShapes;
    int                 width = GetEffectiveWidth();
    bool                solidFill =   IsSolidFill()
                                   || IsHatchedFill()
                                   || IsProxyItem()
                                   || ( aHittesting && IsFilledForHitTesting() );

    if( aEdgeOnly )
        solidFill = false;

    switch( m_shape )
    {
    case SHAPE_T::ARC:
        effectiveShapes.emplace_back( new SHAPE_ARC( m_arcCenter, m_start, GetArcAngle(), width ) );
        break;

    case SHAPE_T::SEGMENT:
        effectiveShapes.emplace_back( new SHAPE_SEGMENT( m_start, m_end, width ) );
        break;

    case SHAPE_T::RECTANGLE:
    {
        if( m_cornerRadius > 0 )
        {
            ROUNDRECT rr( SHAPE_RECT( GetStart(), GetRectangleWidth(), GetRectangleHeight() ), m_cornerRadius );
            SHAPE_POLY_SET poly;
            rr.TransformToPolygon( poly, getMaxError() );
            SHAPE_LINE_CHAIN outline = poly.Outline( 0 );

            if( solidFill )
                effectiveShapes.emplace_back( new SHAPE_SIMPLE( outline ) );

            if( width > 0 || !solidFill )
            {
                std::set<size_t> arcsHandled;

                for( int ii = 0; ii < outline.SegmentCount(); ++ii )
                {
                    if( outline.IsArcSegment( ii ) )
                    {
                        size_t arcIndex = outline.ArcIndex( ii );

                        if( !arcsHandled.contains( arcIndex ) )
                        {
                            arcsHandled.insert( arcIndex );
                            effectiveShapes.emplace_back( new SHAPE_ARC( outline.Arc( arcIndex ), width ) );
                        }
                    }
                    else
                    {
                        effectiveShapes.emplace_back( new SHAPE_SEGMENT( outline.Segment( ii ), width ) );
                    }
                }
            }
        }
        else
        {
            std::vector<VECTOR2I> pts = GetRectCorners();

            if( solidFill )
                effectiveShapes.emplace_back( new SHAPE_SIMPLE( pts ) );

            if( width > 0 || !solidFill )
            {
                effectiveShapes.emplace_back( new SHAPE_SEGMENT( pts[0], pts[1], width ) );
                effectiveShapes.emplace_back( new SHAPE_SEGMENT( pts[1], pts[2], width ) );
                effectiveShapes.emplace_back( new SHAPE_SEGMENT( pts[2], pts[3], width ) );
                effectiveShapes.emplace_back( new SHAPE_SEGMENT( pts[3], pts[0], width ) );
            }
        }
        break;
    }

    case SHAPE_T::CIRCLE:
    {
        if( solidFill )
            effectiveShapes.emplace_back( new SHAPE_CIRCLE( getCenter(), GetRadius() ) );

        if( width > 0 || !solidFill )
            effectiveShapes.emplace_back( new SHAPE_ARC( getCenter(), GetEnd(), ANGLE_360, width ) );

        break;
    }

    case SHAPE_T::BEZIER:
    {
        std::vector<VECTOR2I> bezierPoints = buildBezierToSegmentsPointsList( getMaxError() );
        VECTOR2I              start_pt = bezierPoints[0];

        for( unsigned int jj = 1; jj < bezierPoints.size(); jj++ )
        {
            VECTOR2I end_pt = bezierPoints[jj];
            effectiveShapes.emplace_back( new SHAPE_SEGMENT( start_pt, end_pt, width ) );
            start_pt = end_pt;
        }

        break;
    }

    case SHAPE_T::POLY:
        if( GetPolyShape().OutlineCount() == 0 )    // malformed/empty polygon
            break;

        for( int ii = 0; ii < GetPolyShape().OutlineCount(); ++ii )
        {
            const SHAPE_LINE_CHAIN& l = GetPolyShape().COutline( ii );

            if( solidFill )
                effectiveShapes.emplace_back( new SHAPE_SIMPLE( l ) );

            if( width > 0 || !IsSolidFill() || aEdgeOnly )
            {
                int segCount = l.SegmentCount();

                if( aLineChainOnly && l.IsClosed() )
                    segCount--; // Treat closed chain as open

                for( int jj = 0; jj < segCount; jj++ )
                    effectiveShapes.emplace_back( new SHAPE_SEGMENT( l.CSegment( jj ), width ) );
            }
        }

        break;

        case SHAPE_T::ELLIPSE:
        case SHAPE_T::ELLIPSE_ARC:
        {
            if( solidFill && m_shape == SHAPE_T::ELLIPSE )
            {
                // Filled closed ellipse: emit a SHAPE_SIMPLE for the filled interior.
                SHAPE_ELLIPSE         e = buildShapeEllipse();
                SHAPE_LINE_CHAIN      chain = e.ConvertToPolyline( getMaxError() );
                std::vector<VECTOR2I> pts;

                for( int ii = 0; ii < chain.PointCount(); ++ii )
                    pts.emplace_back( chain.CPoint( ii ) );

                effectiveShapes.emplace_back( new SHAPE_SIMPLE( pts ) );
            }

            if( width > 0 || !solidFill )
            {
                SHAPE_ELLIPSE    e = buildShapeEllipse();
                SHAPE_LINE_CHAIN chain = e.ConvertToPolyline( getMaxError() );

                for( int ii = 0; ii < chain.SegmentCount(); ++ii )
                    effectiveShapes.emplace_back( new SHAPE_SEGMENT( chain.CSegment( ii ), width ) );
            }

            break;
        }

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        break;
    }

    return effectiveShapes;
}


static SHAPE_LINE_CHAIN lineEndingClosedChain( const std::vector<VECTOR2I>& aPolygon )
{
    SHAPE_LINE_CHAIN chain;

    for( size_t ii = 0; ii < aPolygon.size(); ++ii )
    {
        if( ii == aPolygon.size() - 1 && aPolygon[ii] == aPolygon.front() )
            continue;

        chain.Append( aPolygon[ii] );
    }

    chain.SetClosed( true );
    return chain;
}


static bool hasLineEnding( const LINE_ENDING& aStartEnding, const LINE_ENDING& aEndEnding )
{
    return aStartEnding.GetStyle() != LINE_ENDING_STYLE::NONE || aEndEnding.GetStyle() != LINE_ENDING_STYLE::NONE;
}


static void addLineEndingEffectiveShapes( std::vector<SHAPE*>& aShapes, const LINE_ENDING& aEnding,
                                          const VECTOR2I& aPoint, const EDA_ANGLE& aTangent, int aLineWidth )
{
    if( aEnding.GetStyle() == LINE_ENDING_STYLE::NONE )
        return;

    std::vector<VECTOR2I> polygon;
    aEnding.GetShapes( aPoint, aTangent, aLineWidth, polygon );

    if( polygon.empty() )
        return;

    if( aEnding.GetStyle() == LINE_ENDING_STYLE::ARROW_OPEN )
    {
        int width = aEnding.GetStrokeWidth() > 0 ? aEnding.GetStrokeWidth() : aLineWidth;

        if( polygon.size() >= 3 )
        {
            aShapes.emplace_back( new SHAPE_SEGMENT( polygon[0], polygon[1], std::max( 0, width ) ) );
            aShapes.emplace_back( new SHAPE_SEGMENT( polygon[1], polygon[2], std::max( 0, width ) ) );
        }

        return;
    }

    if( polygon.size() < 3 )
        return;

    SHAPE_LINE_CHAIN outline = lineEndingClosedChain( polygon );

    if( outline.PointCount() >= 3 )
        aShapes.emplace_back( new SHAPE_SIMPLE( outline ) );

    if( aEnding.GetStrokeWidth() > 0 )
    {
        for( int ii = 0; ii < outline.SegmentCount(); ++ii )
            aShapes.emplace_back( new SHAPE_SEGMENT( outline.CSegment( ii ), aEnding.GetStrokeWidth() ) );
    }
}


std::vector<SHAPE*> EDA_SHAPE::MakeLineEndingEffectiveShapes( int aLineWidth ) const
{
    std::vector<SHAPE*> effectiveShapes;
    VECTOR2I            startPoint;
    VECTOR2I            endPoint;

    if( !hasLineEnding( m_startEnding, m_endEnding ) )
        return effectiveShapes;

    if( !GetLineEndingEndpoints( startPoint, endPoint ) )
        return effectiveShapes;

    EDA_ANGLE startTangent;
    EDA_ANGLE endTangent;

    GetEndingTangents( startTangent, endTangent, aLineWidth );

    addLineEndingEffectiveShapes( effectiveShapes, m_startEnding, startPoint, startTangent, aLineWidth );
    addLineEndingEffectiveShapes( effectiveShapes, m_endEnding, endPoint, endTangent, aLineWidth );

    return effectiveShapes;
}


std::vector<SHAPE*> EDA_SHAPE::makeShortenedBodyShapes( int aLineWidth, bool aEdgeOnly ) const
{
    std::vector<SHAPE*> effectiveShapes;
    bool shortenBody = m_startEnding.GetShortenDepth( aLineWidth ) > 0 || m_endEnding.GetShortenDepth( aLineWidth ) > 0;

    if( !shortenBody )
    {
        effectiveShapes = makeEffectiveShapes( aEdgeOnly );
    }
    else
    {
        int width = GetEffectiveWidth();

        switch( m_shape )
        {
        case SHAPE_T::SEGMENT:
        {
            VECTOR2I start = GetStart();
            VECTOR2I end = GetEnd();

            if( ShortenSegmentForEndings( start, end, m_startEnding, m_endEnding, aLineWidth ) )
                effectiveShapes.emplace_back( new SHAPE_SEGMENT( start, end, width ) );

            break;
        }

        case SHAPE_T::ARC:
        {
            EDA_ANGLE startAngle;
            EDA_ANGLE endAngle;
            CalcArcAngles( startAngle, endAngle );

            EDA_ANGLE originalStartAngle = startAngle;
            EDA_ANGLE arcAngle = endAngle - startAngle;

            if( ShortenArcForEndings( startAngle, arcAngle, GetRadius(), aLineWidth ) )
            {
                VECTOR2I startPoint = GetStart();
                RotatePoint( startPoint, m_arcCenter, -( startAngle - originalStartAngle ) );
                effectiveShapes.emplace_back( new SHAPE_ARC( m_arcCenter, startPoint, arcAngle, width ) );
            }

            break;
        }

        case SHAPE_T::BEZIER:
        {
            std::vector<VECTOR2D> pts = ShortenedBezierPolyline( aLineWidth );

            for( size_t ii = 1; ii < pts.size(); ++ii )
            {
                effectiveShapes.emplace_back( new SHAPE_SEGMENT( VECTOR2I( pts[ii - 1] ), VECTOR2I( pts[ii] ),
                                                                 width ) );
            }

            break;
        }

        case SHAPE_T::POLY:
        {
            if( ( !aEdgeOnly && ( IsSolidFill() || IsHatchedFill() || IsProxyItem() ) )
                || GetPolyShape().OutlineCount() == 0 )
            {
                effectiveShapes = makeEffectiveShapes( aEdgeOnly );
                break;
            }

            for( int ii = 0; ii < GetPolyShape().OutlineCount(); ++ii )
            {
                const SHAPE_LINE_CHAIN& outline = GetPolyShape().COutline( ii );

                if( outline.PointCount() < 2 )
                    continue;

                std::vector<VECTOR2I> pts;

                if( GetShortenedBodyPolyPoints( outline, ii, pts, aLineWidth ) )
                {
                    for( size_t jj = 1; jj < pts.size(); ++jj )
                        effectiveShapes.emplace_back( new SHAPE_SEGMENT( pts[jj - 1], pts[jj], width ) );

                    if( outline.IsClosed() )
                        effectiveShapes.emplace_back( new SHAPE_SEGMENT( pts.back(), pts.front(), width ) );
                }
            }

            break;
        }

        case SHAPE_T::ELLIPSE_ARC:
        {
            SHAPE_LINE_CHAIN      chain = buildShapeEllipse().ConvertToPolyline( getMaxError() );
            std::vector<VECTOR2I> pts;

            if( GetShortenedBodyPolyPoints( chain, 0, pts, width ) )
            {
                for( size_t jj = 1; jj < pts.size(); ++jj )
                    effectiveShapes.emplace_back( new SHAPE_SEGMENT( pts[jj - 1], pts[jj], width ) );
            }

            break;
        }

        default:
            effectiveShapes = makeEffectiveShapes( aEdgeOnly );
            break;
        }
    }

    return effectiveShapes;
}


std::vector<SHAPE*> EDA_SHAPE::MakeEffectiveShapesWithLineEndings( int aLineWidth ) const
{
    std::vector<SHAPE*> effectiveShapes = makeShortenedBodyShapes( aLineWidth );

    for( SHAPE* shape : MakeLineEndingEffectiveShapes( aLineWidth ) )
        effectiveShapes.emplace_back( shape );

    return effectiveShapes;
}


static void addLineEndingPolygon( SHAPE_POLY_SET& aBuffer, const LINE_ENDING& aEnding, const VECTOR2I& aPoint,
                                  const EDA_ANGLE& aTangent, int aClearance, int aError, ERROR_LOC aErrorLoc,
                                  int aLineWidth )
{
    if( aEnding.GetStyle() == LINE_ENDING_STYLE::NONE )
        return;

    std::vector<VECTOR2I> polygon;
    aEnding.GetShapes( aPoint, aTangent, aLineWidth, polygon );

    if( polygon.empty() )
        return;

    auto addStrokedSegment = [&]( const VECTOR2I& aStart, const VECTOR2I& aEnd, int aStrokeWidth )
    {
        int width = std::max( 0, aStrokeWidth ) + 2 * aClearance;

        if( width > 0 )
            TransformOvalToPolygon( aBuffer, aStart, aEnd, width, aError, aErrorLoc );
    };

    if( aEnding.GetStyle() == LINE_ENDING_STYLE::ARROW_OPEN )
    {
        int strokeWidth = aEnding.GetStrokeWidth() > 0 ? aEnding.GetStrokeWidth() : aLineWidth;

        if( polygon.size() >= 3 )
        {
            addStrokedSegment( polygon[0], polygon[1], strokeWidth );
            addStrokedSegment( polygon[1], polygon[2], strokeWidth );
        }

        return;
    }

    if( polygon.size() < 3 )
        return;

    SHAPE_LINE_CHAIN outline = lineEndingClosedChain( polygon );

    if( outline.PointCount() >= 3 )
    {
        SHAPE_POLY_SET fill;
        fill.NewOutline();

        for( int ii = 0; ii < outline.PointCount(); ++ii )
            fill.Append( outline.CPoint( ii ) );

        if( aClearance > 0 )
        {
            int inflate = aClearance;

            if( aErrorLoc == ERROR_OUTSIDE )
                inflate += aError;

            fill.Inflate( inflate, CORNER_STRATEGY::ROUND_ALL_CORNERS, aError );
        }

        aBuffer.Append( fill );
    }

    if( aEnding.GetStrokeWidth() > 0 )
    {
        for( int ii = 0; ii < outline.SegmentCount(); ++ii )
        {
            const SEG& seg = outline.CSegment( ii );
            addStrokedSegment( seg.A, seg.B, aEnding.GetStrokeWidth() );
        }
    }
}


void EDA_SHAPE::TransformLineEndingsToPolygon( SHAPE_POLY_SET& aBuffer, int aClearance, int aError, ERROR_LOC aErrorLoc,
                                               int aLineWidth ) const
{
    VECTOR2I startPoint;
    VECTOR2I endPoint;

    if( !hasLineEnding( m_startEnding, m_endEnding ) )
        return;

    if( !GetLineEndingEndpoints( startPoint, endPoint ) )
        return;

    EDA_ANGLE startTangent;
    EDA_ANGLE endTangent;

    GetEndingTangents( startTangent, endTangent, aLineWidth );

    addLineEndingPolygon( aBuffer, m_startEnding, startPoint, startTangent, aClearance, aError, aErrorLoc, aLineWidth );
    addLineEndingPolygon( aBuffer, m_endEnding, endPoint, endTangent, aClearance, aError, aErrorLoc, aLineWidth );
}


void EDA_SHAPE::TransformWithLineEndingsToPolygon( SHAPE_POLY_SET& aBuffer, int aClearance, int aError,
                                                   ERROR_LOC aErrorLoc, bool ignoreLineWidth ) const
{
    int  lineWidth = ignoreLineWidth ? 0 : GetEffectiveWidth();
    bool shortenBody = m_startEnding.GetShortenDepth( lineWidth ) > 0 || m_endEnding.GetShortenDepth( lineWidth ) > 0;

    if( !shortenBody )
    {
        TransformShapeToPolygon( aBuffer, aClearance, aError, aErrorLoc, ignoreLineWidth );
    }
    else
    {
        int width = ignoreLineWidth ? 0 : GetWidth();
        width += 2 * aClearance;

        switch( m_shape )
        {
        case SHAPE_T::SEGMENT:
        {
            VECTOR2I start = GetStart();
            VECTOR2I end = GetEnd();

            if( ShortenSegmentForEndings( start, end, m_startEnding, m_endEnding, lineWidth ) )
                TransformOvalToPolygon( aBuffer, start, end, width, aError, aErrorLoc );

            break;
        }

        case SHAPE_T::ARC:
        {
            EDA_ANGLE startAngle;
            EDA_ANGLE endAngle;
            CalcArcAngles( startAngle, endAngle );

            EDA_ANGLE originalStartAngle = startAngle;
            EDA_ANGLE arcAngle = endAngle - startAngle;

            if( ShortenArcForEndings( startAngle, arcAngle, GetRadius(), lineWidth ) )
            {
                VECTOR2I startPoint = GetStart();
                RotatePoint( startPoint, m_arcCenter, -( startAngle - originalStartAngle ) );
                SHAPE_ARC arc( m_arcCenter, startPoint, arcAngle, width );

                TransformArcToPolygon( aBuffer, arc.GetP0(), arc.GetArcMid(), arc.GetP1(), width, aError, aErrorLoc );
            }

            break;
        }

        case SHAPE_T::BEZIER:
        {
            std::vector<VECTOR2D> pts = ShortenedBezierPolyline( lineWidth );

            for( size_t ii = 1; ii < pts.size(); ++ii )
            {
                TransformOvalToPolygon( aBuffer, VECTOR2I( pts[ii - 1] ), VECTOR2I( pts[ii] ), width, aError,
                                        aErrorLoc );
            }

            break;
        }

        case SHAPE_T::POLY:
        {
            bool solidFill = IsSolidFill() || IsHatchedFill() || IsProxyItem();

            if( solidFill || !IsPolyShapeValid() )
            {
                TransformShapeToPolygon( aBuffer, aClearance, aError, aErrorLoc, ignoreLineWidth );
                break;
            }

            for( int ii = 0; ii < GetPolyShape().OutlineCount(); ++ii )
            {
                const SHAPE_LINE_CHAIN& outline = GetPolyShape().COutline( ii );

                if( outline.PointCount() < 2 )
                    continue;

                std::vector<VECTOR2I> pts;

                if( !GetShortenedBodyPolyPoints( outline, ii, pts, lineWidth ) )
                    continue;

                for( size_t jj = 1; jj < pts.size(); ++jj )
                {
                    TransformOvalToPolygon( aBuffer, pts[jj - 1], pts[jj], width, aError, aErrorLoc );
                }

                if( outline.IsClosed() )
                {
                    TransformOvalToPolygon( aBuffer, pts.back(), pts.front(), width, aError, aErrorLoc );
                }
            }

            break;
        }

        case SHAPE_T::ELLIPSE:
        case SHAPE_T::ELLIPSE_ARC:
        {
            SHAPE_LINE_CHAIN      chain = buildShapeEllipse().ConvertToPolyline( getMaxError() );
            std::vector<VECTOR2I> pts;

            if( GetShortenedBodyPolyPoints( chain, 0, pts, width ) )
            {
                for( size_t jj = 1; jj < pts.size(); ++jj )
                    TransformOvalToPolygon( aBuffer, pts[jj - 1], pts[jj], width, aError, aErrorLoc );

                if( chain.IsClosed() )
                    TransformOvalToPolygon( aBuffer, pts.back(), pts.front(), width, aError, aErrorLoc );
            }

            break;
        }

        default:
            TransformShapeToPolygon( aBuffer, aClearance, aError, aErrorLoc, ignoreLineWidth );
            break;
        }
    }

    TransformLineEndingsToPolygon( aBuffer, aClearance, aError, aErrorLoc, lineWidth );
}


bool EDA_SHAPE::GetLineEndingsBoundingBox( BOX2I& aBBox, int aLineWidth ) const
{
    auto mergeEnding =
            [&]( const LINE_ENDING& aEnding, const VECTOR2I& aPoint, const EDA_ANGLE& aTangent, bool& aHasBox )
    {
        if( aEnding.GetStyle() == LINE_ENDING_STYLE::NONE )
            return;

        std::vector<VECTOR2I> polygon;
        aEnding.GetShapes( aPoint, aTangent, aLineWidth, polygon );

        if( polygon.empty() )
            return;

        BOX2I endingBBox( polygon.front(), VECTOR2I( 0, 0 ) );

        for( const VECTOR2I& point : polygon )
            endingBBox.Merge( point );

        int stroke = aEnding.GetStrokeWidth();

        if( aEnding.GetStyle() == LINE_ENDING_STYLE::ARROW_OPEN && stroke <= 0 )
            stroke = aLineWidth;

        endingBBox.Inflate( std::max( 0, stroke ) / 2 );

        if( !aHasBox )
        {
            aBBox = endingBBox;
            aHasBox = true;
        }
        else
        {
            aBBox.Merge( endingBBox );
        }
    };

    VECTOR2I startPoint;
    VECTOR2I endPoint;

    if( !hasLineEnding( m_startEnding, m_endEnding ) )
        return false;

    if( !GetLineEndingEndpoints( startPoint, endPoint ) )
        return false;

    bool      hasBox = false;
    EDA_ANGLE startTangent;
    EDA_ANGLE endTangent;

    GetEndingTangents( startTangent, endTangent, aLineWidth );

    mergeEnding( m_startEnding, startPoint, startTangent, hasBox );
    mergeEnding( m_endEnding, endPoint, endTangent, hasBox );

    if( hasBox )
    {
        aBBox.Normalize();
    }

    return hasBox;
}


std::vector<VECTOR2I> EDA_SHAPE::GetPolyPoints() const
{
    const SHAPE_POLY_SET& poly = GetPolyShape();
    std::vector<VECTOR2I> points;
    int                   totalCount = 0;

    for( int ii = 0; ii < poly.OutlineCount(); ++ii )
        totalCount += poly.COutline( ii ).PointCount();

    points.reserve( totalCount );

    for( int ii = 0; ii < poly.OutlineCount(); ++ii )
    {
        for( const VECTOR2I& pt : poly.COutline( ii ).CPoints() )
            points.emplace_back( pt );
    }

    return points;
}


SHAPE_POLY_SET& EDA_SHAPE::GetPolyShape()
{
    if( !m_poly )
        m_poly = std::make_unique<SHAPE_POLY_SET>();

    return *m_poly;
}

const SHAPE_POLY_SET& EDA_SHAPE::GetPolyShape() const
{
    if( !m_poly )
        m_poly = std::make_unique<SHAPE_POLY_SET>();

    return *m_poly;
}


bool EDA_SHAPE::IsPolyShapeValid() const
{
    // return true if the polygonal shape is valid (has more than 2 points)
    return GetPolyShape().OutlineCount() > 0 && GetPolyShape().Outline( 0 ).PointCount() > 2;
}


int EDA_SHAPE::GetPointCount() const
{
    // return the number of corners of the polygonal shape
    // this shape is expected to be only one polygon without hole
    return GetPolyShape().OutlineCount() ? GetPolyShape().VertexCount( 0 ) : 0;
}


void EDA_SHAPE::beginEdit( const VECTOR2I& aPosition )
{
    switch( GetShape() )
    {
    case SHAPE_T::SEGMENT:
    case SHAPE_T::CIRCLE:
    case SHAPE_T::RECTANGLE:
        SetStart( aPosition );
        SetEnd( aPosition );
        break;

    case SHAPE_T::ARC:
        SetArcGeometry( aPosition, aPosition, aPosition );
        m_editState = 1;
        break;

    case SHAPE_T::BEZIER:
        SetStart( aPosition );
        SetEnd( aPosition );
        SetBezierC1( aPosition );
        SetBezierC2( aPosition );
        m_editState = 1;

        RebuildBezierToSegmentsPointsList( getMaxError() );
        break;

    case SHAPE_T::POLY:
        GetPolyShape().NewOutline();
        GetPolyShape().Outline( 0 ).SetClosed( false );

        // Start and end of the first segment (co-located for now)
        GetPolyShape().Outline( 0 ).Append( aPosition );
        GetPolyShape().Outline( 0 ).Append( aPosition, true );
        break;

    case SHAPE_T::ELLIPSE:
        // m_start holds the first bbox corner and calcEdit derives the ellipse from it.
        m_editState = 1;
        SetStart( aPosition );
        SetEnd( aPosition );
        SetEllipseCenter( aPosition );
        SetEllipseMajorRadius( 1 );
        SetEllipseMinorRadius( 1 );
        SetEllipseRotation( ANGLE_0 );
        break;

    case SHAPE_T::ELLIPSE_ARC:
        // State 1: drag bbox. States 2-3: pick start then end angle.
        SetStart( aPosition );
        SetEnd( aPosition );
        SetEllipseCenter( aPosition );
        SetEllipseMajorRadius( 1 );
        SetEllipseMinorRadius( 1 );
        SetEllipseRotation( ANGLE_0 );
        SetEllipseStartAngle( ANGLE_0 );
        SetEllipseEndAngle( ANGLE_360 );
        m_editState = 1;
        break;

    default: UNIMPLEMENTED_FOR( SHAPE_T_asString() );
    }
}


bool EDA_SHAPE::continueEdit( const VECTOR2I& aPosition )
{
    switch( GetShape() )
    {
    case SHAPE_T::ARC:
    case SHAPE_T::SEGMENT:
    case SHAPE_T::CIRCLE:
    case SHAPE_T::RECTANGLE:
    case SHAPE_T::ELLIPSE:
        return false;

    case SHAPE_T::BEZIER:
        if( m_editState == 3 )
            return false;

        m_editState++;
        return true;

    case SHAPE_T::ELLIPSE_ARC:
        if( m_editState == 3 )
            return false;

        m_editState++;
        return true;

    case SHAPE_T::POLY:
    {
        SHAPE_LINE_CHAIN& poly = GetPolyShape().Outline( 0 );

        // do not add zero-length segments
        if( poly.CPoint( (int) poly.GetPointCount() - 2 ) != poly.CLastPoint() )
            poly.Append( aPosition, true );
    }
        return true;

    default: UNIMPLEMENTED_FOR( SHAPE_T_asString() ); return false;
    }
}


void EDA_SHAPE::calcEdit( const VECTOR2I& aPosition )
{
#define sq( x ) pow( x, 2 )

    switch( GetShape() )
    {
    case SHAPE_T::SEGMENT:
    case SHAPE_T::CIRCLE:
    case SHAPE_T::RECTANGLE:
        SetEnd( aPosition );
        break;

    case SHAPE_T::BEZIER:
    {
        switch( m_editState )
        {
        case 0:
            SetStart( aPosition );
            SetEnd( aPosition );
            SetBezierC1( aPosition );
            SetBezierC2( aPosition );
            break;

        case 1:
            SetBezierC2( aPosition );
            SetEnd( aPosition );
            break;

        case 2: SetBezierC1( aPosition );
            break;

        case 3: SetBezierC2( aPosition );
            break;
        }

        RebuildBezierToSegmentsPointsList( getMaxError() );
    }
    break;

    case SHAPE_T::ARC:
    {
        double    radius = GetRadius();
        EDA_ANGLE lastAngle = GetArcAngle();

        // Edit state 0: drawing: place start
        // Edit state 1: drawing: place end (center calculated for 90-degree subtended angle)
        // Edit state 2: point edit: move start (center calculated for invariant subtended angle)
        // Edit state 3: point edit: move end (center calculated for invariant subtended angle)
        // Edit state 4: point edit: move center
        // Edit state 5: point edit: move arc-mid-point

        switch( m_editState )
        {
        case 0:
            SetArcGeometry( aPosition, aPosition, aPosition );
            return;

        case 1:
            m_end = aPosition;
            radius = m_start.Distance( m_end ) * M_SQRT1_2;
            break;

        case 2:
        case 3:
        {
            VECTOR2I v = m_start - m_end;
            double   chordBefore = v.SquaredEuclideanNorm();

            if( m_editState == 2 )
                m_start = aPosition;
            else
                m_end = aPosition;

            v = m_start - m_end;

            double chordAfter = v.SquaredEuclideanNorm();
            double ratio = 0.0;

            if( chordBefore > 0 )
                ratio = chordAfter / chordBefore;

            if( ratio != 0 )
                radius = std::max( sqrt( sq( radius ) * ratio ), sqrt( chordAfter ) / 2 );

            break;
        }

        case 4:
        {
            double radialA = m_start.Distance( aPosition );
            double radialB = m_end.Distance( aPosition );
            radius = ( radialA + radialB ) / 2.0;
            break;
        }

        case 5:
            // A straight arc has no center, so hold the last valid geometry
            if( !IsStraightArc( GetStart(), aPosition, GetEnd() ) )
                SetArcGeometry( GetStart(), aPosition, GetEnd() );

            return;
        }

        // Calculate center based on start, end, and radius
        //
        // Let 'l' be the length of the chord and 'm' the middle point of the chord
        double   l = m_start.Distance( m_end );
        VECTOR2D m = ( m_start + m_end ) / 2;
        double   sqRadDiff = ( radius * radius ) - ( l * l ) / 4.0;

        // Calculate 'd', the vector from the chord midpoint to the center
        VECTOR2D d;

        if( l > 0 && sqRadDiff >= 0 )
        {
            d.x = sqrt( sqRadDiff ) * ( m_start.y - m_end.y ) / l;
            d.y = sqrt( sqRadDiff ) * ( m_end.x - m_start.x ) / l;
        }

        VECTOR2I c1 = KiROUND( m + d );
        VECTOR2I c2 = KiROUND( m - d );

        // Solution gives us 2 centers; we need to pick one:
        switch( m_editState )
        {
        case 1:
            // Keep arc clockwise while drawing i.e. arc angle = 90 deg.
            // it can be 90 or 270 deg depending on the arc center choice (c1 or c2)
            m_arcCenter = c1; // first trial

            if( GetArcAngle() > ANGLE_180 )
                m_arcCenter = c2;

            break;

        case 2:
        case 3:
            // Pick the one of c1, c2 to keep arc on the same side
            m_arcCenter = c1; // first trial

            if( ( lastAngle < ANGLE_180 ) != ( GetArcAngle() < ANGLE_180 ) )
                m_arcCenter = c2;

            break;

        case 4:
            // Pick the one closer to the mouse position
            m_arcCenter = c1.Distance( aPosition ) < c2.Distance( aPosition ) ? c1 : c2;
            break;
        }

        break;
    }

    case SHAPE_T::POLY:
        GetPolyShape().Outline( 0 ).SetPoint( GetPolyShape().Outline( 0 ).GetPointCount() - 1, aPosition );
        break;

    case SHAPE_T::ELLIPSE:
    {
        const VECTOR2I firstCorner = GetStart();
        const VECTOR2I secondCorner = aPosition;
        const VECTOR2I center = ( firstCorner + secondCorner ) / 2;
        const int      halfW = std::abs( secondCorner.x - firstCorner.x ) / 2;
        const int      halfH = std::abs( secondCorner.y - firstCorner.y ) / 2;

        int       majorRadius;
        int       minorRadius;
        EDA_ANGLE rotation;

        if( halfW >= halfH )
        {
            majorRadius = std::max( halfW, 1 );
            minorRadius = std::max( halfH, 1 );
            rotation = ANGLE_0;
        }
        else
        {
            majorRadius = std::max( halfH, 1 );
            minorRadius = std::max( halfW, 1 );
            rotation = ANGLE_90;
        }

        SetEllipseCenter( center );
        SetEllipseMajorRadius( majorRadius );
        SetEllipseMinorRadius( minorRadius );
        SetEllipseRotation( rotation );
        SetEnd( aPosition );
        break;
    }

    case SHAPE_T::ELLIPSE_ARC:
    {
        switch( m_editState )
        {
        case 0:
        case 1:
        {
            // Bbox
            const VECTOR2I firstCorner = GetStart();
            const VECTOR2I secondCorner = aPosition;
            const VECTOR2I center = ( firstCorner + secondCorner ) / 2;
            const int      halfW = std::abs( secondCorner.x - firstCorner.x ) / 2;
            const int      halfH = std::abs( secondCorner.y - firstCorner.y ) / 2;

            int       majorRadius;
            int       minorRadius;
            EDA_ANGLE rotation;

            if( halfW >= halfH )
            {
                majorRadius = std::max( halfW, 1 );
                minorRadius = std::max( halfH, 1 );
                rotation = ANGLE_0;
            }
            else
            {
                majorRadius = std::max( halfH, 1 );
                minorRadius = std::max( halfW, 1 );
                rotation = ANGLE_90;
            }

            SetEllipseCenter( center );
            SetEllipseMajorRadius( majorRadius );
            SetEllipseMinorRadius( minorRadius );
            SetEllipseRotation( rotation );
            SetEnd( aPosition );

            // Keep the preview rendering as a full closed ellipse during bbox build.
            SetEllipseStartAngle( ANGLE_0 );
            SetEllipseEndAngle( ANGLE_360 );

            break;
        }

        case 2:
        case 3:
        {
            // Project cursor onto the parametric form (a * cos t, b * sin t) to get t.
            const VECTOR2I  center = m_ellipse.Center;
            const double    a = std::max( 1, m_ellipse.MajorRadius );
            const double    b = std::max( 1, m_ellipse.MinorRadius );
            const EDA_ANGLE rotation = m_ellipse.Rotation;

            const double dx = aPosition.x - center.x;
            const double dy = aPosition.y - center.y;

            const double cosRot = rotation.Cos();
            const double sinRot = rotation.Sin();
            const double lx = dx * cosRot + dy * sinRot;
            const double ly = -dx * sinRot + dy * cosRot;

            const EDA_ANGLE paramAngle( std::atan2( ly / b, lx / a ), RADIANS_T );

            if( m_editState == 2 )
            {
                SetEllipseStartAngle( paramAngle );
                SetEllipseEndAngle( paramAngle + ANGLE_360 );
            }
            else
            {
                // Force end > start
                EDA_ANGLE cursorAngle = paramAngle;

                while( cursorAngle <= m_ellipse.StartAngle )
                    cursorAngle = cursorAngle + ANGLE_360;

                SetEllipseEndAngle( cursorAngle );
            }

            break;
        }
        }

        break;
    }

    default: UNIMPLEMENTED_FOR( SHAPE_T_asString() );
    }
}


void EDA_SHAPE::endEdit( bool aClosed )
{
    switch( GetShape() )
    {
    case SHAPE_T::ARC:
    case SHAPE_T::SEGMENT:
    case SHAPE_T::CIRCLE:
    case SHAPE_T::RECTANGLE:
    case SHAPE_T::BEZIER: break;

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        m_editState = 0;
        recalcEllipseArcEndpoints();
        break;

    case SHAPE_T::POLY:
    {
        SHAPE_LINE_CHAIN& poly = GetPolyShape().Outline( 0 );

        // do not include last point twice
        if( poly.GetPointCount() > 2 && poly.CPoint( (int) poly.GetPointCount() - 2 ) == poly.CLastPoint() )
            poly.Remove( (int) poly.GetPointCount() - 1 );

        poly.SetClosed( aClosed );

        break;
    }

    default: UNIMPLEMENTED_FOR( SHAPE_T_asString() );
    }
}


void EDA_SHAPE::SwapShape( EDA_SHAPE* aImage )
{
    EDA_SHAPE* image = dynamic_cast<EDA_SHAPE*>( aImage );
    assert( image );

#define SWAPITEM( x ) std::swap( x, image->x )
    SWAPITEM( m_stroke );
    SWAPITEM( m_start );
    SWAPITEM( m_end );
    SWAPITEM( m_arcCenter );
    SWAPITEM( m_shape );
    SWAPITEM( m_bezierC1 );
    SWAPITEM( m_bezierC2 );
    SWAPITEM( m_bezierPoints );
    SWAPITEM( m_poly );
    SWAPITEM( m_ellipse );
    SWAPITEM( m_cornerRadius );
    SWAPITEM( m_fill );
    SWAPITEM( m_fillColor );
    SWAPITEM( m_editState );
    SWAPITEM( m_endsSwapped );
    SWAPITEM( m_startEnding );
    SWAPITEM( m_endEnding );
#undef SWAPITEM

    m_hatchingDirty = true;
}


int EDA_SHAPE::Compare( const EDA_SHAPE* aOther ) const
{
#define EPSILON 2 // Should be enough for rounding errors on calculated items

#define TEST( a, b )                                                                                                   \
    {                                                                                                                  \
        if( a != b )                                                                                                   \
            return a - b;                                                                                              \
    }
#define TEST_E( a, b )                                                                                                 \
    {                                                                                                                  \
        if( abs( a - b ) > EPSILON )                                                                                   \
            return a - b;                                                                                              \
    }
#define TEST_PT( a, b )                                                                                                \
    {                                                                                                                  \
        TEST_E( a.x, b.x );                                                                                            \
        TEST_E( a.y, b.y );                                                                                            \
    }

    TEST_PT( m_start, aOther->m_start );
    TEST_PT( m_end, aOther->m_end );

    TEST( (int) m_shape, (int) aOther->m_shape );

    if( m_shape == SHAPE_T::RECTANGLE )
    {
        TEST( m_cornerRadius, aOther->m_cornerRadius );
    }
    else if( m_shape == SHAPE_T::ARC )
    {
        TEST_PT( GetArcMid(), aOther->GetArcMid() );
    }
    else if( m_shape == SHAPE_T::BEZIER )
    {
        TEST_PT( m_bezierC1, aOther->m_bezierC1 );
        TEST_PT( m_bezierC2, aOther->m_bezierC2 );
    }
    else if( m_shape == SHAPE_T::ELLIPSE || m_shape == SHAPE_T::ELLIPSE_ARC )
    {
        TEST_PT( m_ellipse.Center, aOther->m_ellipse.Center );
        TEST_E( m_ellipse.MajorRadius, aOther->m_ellipse.MajorRadius );
        TEST_E( m_ellipse.MinorRadius, aOther->m_ellipse.MinorRadius );
        TEST_E( m_ellipse.Rotation.AsTenthsOfADegree(), aOther->m_ellipse.Rotation.AsTenthsOfADegree() );

        if( m_shape == SHAPE_T::ELLIPSE_ARC )
        {
            TEST_E( m_ellipse.StartAngle.AsTenthsOfADegree(), aOther->m_ellipse.StartAngle.AsTenthsOfADegree() );
            TEST_E( m_ellipse.EndAngle.AsTenthsOfADegree(), aOther->m_ellipse.EndAngle.AsTenthsOfADegree() );
        }
    }
    else if( m_shape == SHAPE_T::POLY )
    {
        TEST( GetPolyShape().TotalVertices(), aOther->GetPolyShape().TotalVertices() );
    }

    if( m_bezierPoints.size() != aOther->m_bezierPoints.size() )
        return m_bezierPoints.size() < aOther->m_bezierPoints.size() ? -1 : 1;

    for( size_t ii = 0; ii < m_bezierPoints.size(); ++ii )
        TEST_PT( m_bezierPoints[ii], aOther->m_bezierPoints[ii] );

    for( int ii = 0; ii < GetPolyShape().TotalVertices(); ++ii )
        TEST_PT( GetPolyShape().CVertex( ii ), aOther->GetPolyShape().CVertex( ii ) );

    TEST_E( m_stroke.GetWidth(), aOther->m_stroke.GetWidth() );
    TEST( (int) m_stroke.GetLineStyle(), (int) aOther->m_stroke.GetLineStyle() );
    TEST( (int) m_fill, (int) aOther->m_fill );

    return 0;
}


void EDA_SHAPE::TransformShapeToPolygon( SHAPE_POLY_SET& aBuffer, int aClearance, int aError, ERROR_LOC aErrorLoc,
                                         bool ignoreLineWidth, bool includeFill ) const
{
    bool solidFill = IsSolidFill() || ( IsHatchedFill() && !includeFill ) || IsProxyItem();
    int  width = ignoreLineWidth ? 0 : GetWidth();

    width += 2 * aClearance;

    switch( m_shape )
    {
    case SHAPE_T::CIRCLE:
    {
        int r = GetRadius();

        if( solidFill )
            TransformCircleToPolygon( aBuffer, getCenter(), r + width / 2, aError, aErrorLoc );
        else
            TransformRingToPolygon( aBuffer, getCenter(), r, width, aError, aErrorLoc );

        break;
    }

    case SHAPE_T::RECTANGLE:
    {
        if( GetCornerRadius() > 0 )
        {
            VECTOR2I size( std::abs( GetRectangleWidth() ), std::abs( GetRectangleHeight() ) );
            BOX2I    bbox = getBoundingBox();
            VECTOR2I position = bbox.GetCenter();

            if( solidFill )
            {
                TransformRoundChamferedRectToPolygon( aBuffer, position, size, ANGLE_0, GetCornerRadius(), 0.0, 0,
                                                      width / 2, aError, aErrorLoc );
            }
            else
            {
                ROUNDRECT rr( SHAPE_RECT( GetStart(), GetRectangleWidth(), GetRectangleHeight() ), GetCornerRadius() );
                SHAPE_POLY_SET poly;
                rr.TransformToPolygon( poly, aError );
                SHAPE_LINE_CHAIN& outline = poly.Outline( 0 );
                outline.SetClosed( true );

                std::set<size_t> arcsHandled;

                for( int ii = 0; ii < outline.SegmentCount(); ++ii )
                {
                    if( outline.IsArcSegment( ii ) )
                    {
                        size_t arcIndex = outline.ArcIndex( ii );

                        if( arcsHandled.contains( arcIndex ) )
                            continue;

                        arcsHandled.insert( arcIndex );

                        const SHAPE_ARC& arc = outline.Arc( arcIndex );
                        TransformArcToPolygon( aBuffer, arc.GetP0(), arc.GetArcMid(), arc.GetP1(), width, aError,
                                               aErrorLoc );
                    }
                    else
                    {
                        const SEG& seg = outline.GetSegment( ii );
                        TransformOvalToPolygon( aBuffer, seg.A, seg.B, width, aError, aErrorLoc );
                    }
                }
            }
        }
        else
        {
            std::vector<VECTOR2I> pts = GetRectCorners();

            if( solidFill )
            {
                aBuffer.NewOutline();

                for( const VECTOR2I& pt : pts )
                    aBuffer.Append( pt );
            }

            if( width > 0 || !solidFill )
            {
                // Add in segments
                TransformOvalToPolygon( aBuffer, pts[0], pts[1], width, aError, aErrorLoc );
                TransformOvalToPolygon( aBuffer, pts[1], pts[2], width, aError, aErrorLoc );
                TransformOvalToPolygon( aBuffer, pts[2], pts[3], width, aError, aErrorLoc );
                TransformOvalToPolygon( aBuffer, pts[3], pts[0], width, aError, aErrorLoc );
            }
        }

        break;
    }

    case SHAPE_T::ARC:
        TransformArcToPolygon( aBuffer, GetStart(), GetArcMid(), GetEnd(), width, aError, aErrorLoc );
        break;

    case SHAPE_T::SEGMENT:
        TransformOvalToPolygon( aBuffer, GetStart(), GetEnd(), width, aError, aErrorLoc );
        break;

    case SHAPE_T::POLY:
    {
        if( !IsPolyShapeValid() )
            break;

        if( solidFill )
        {
            for( int ii = 0; ii < GetPolyShape().OutlineCount(); ++ii )
            {
                const SHAPE_LINE_CHAIN& poly = GetPolyShape().Outline( ii );
                SHAPE_POLY_SET          tmp;
                tmp.NewOutline();

                for( int jj = 0; jj < (int) poly.GetPointCount(); ++jj )
                    tmp.Append( poly.GetPoint( jj ) );

                if( width > 0 )
                {
                    int inflate = width / 2;

                    if( aErrorLoc == ERROR_OUTSIDE )
                        inflate += aError;

                    tmp.Inflate( inflate, CORNER_STRATEGY::ROUND_ALL_CORNERS, aError );
                }

                aBuffer.Append( tmp );
            }
        }
        else
        {
            for( int ii = 0; ii < GetPolyShape().OutlineCount(); ++ii )
            {
                const SHAPE_LINE_CHAIN& poly = GetPolyShape().Outline( ii );

                for( int jj = 0; jj < (int) poly.SegmentCount(); ++jj )
                {
                    const SEG& seg = poly.GetSegment( jj );
                    TransformOvalToPolygon( aBuffer, seg.A, seg.B, width, aError, aErrorLoc );
                }
            }
        }

        break;
    }

    case SHAPE_T::BEZIER:
    {
        std::vector<VECTOR2I> ctrlPts = { GetStart(), GetBezierC1(), GetBezierC2(), GetEnd() };
        BEZIER_POLY           converter( ctrlPts );
        std::vector<VECTOR2I> poly;
        converter.GetPoly( poly, aError );

        for( unsigned ii = 1; ii < poly.size(); ii++ )
            TransformOvalToPolygon( aBuffer, poly[ii - 1], poly[ii], width, aError, aErrorLoc );

        break;
    }

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
    {
        SHAPE_ELLIPSE e = buildShapeEllipse();

        SHAPE_LINE_CHAIN chain = e.ConvertToPolyline( aError );

        if( solidFill && m_shape == SHAPE_T::ELLIPSE )
        {
            // Filled closed ellipse, build the outline, inflate for stroke width.
            SHAPE_POLY_SET tmp;
            tmp.NewOutline();

            for( int ii = 0; ii < chain.PointCount(); ++ii )
                tmp.Append( chain.CPoint( ii ) );

            if( width > 0 )
            {
                int inflate = width / 2;

                if( aErrorLoc == ERROR_OUTSIDE )
                    inflate += aError;

                tmp.Inflate( inflate, CORNER_STRATEGY::ROUND_ALL_CORNERS, aError );
            }

            aBuffer.Append( tmp );
        }
        else
        {
            // stroke each tessellated segment as an oval.
            for( int ii = 0; ii < chain.SegmentCount(); ++ii )
            {
                const SEG& seg = chain.CSegment( ii );
                TransformOvalToPolygon( aBuffer, seg.A, seg.B, width, aError, aErrorLoc );
            }
        }

        break;
    }

    default:
        UNIMPLEMENTED_FOR( SHAPE_T_asString() );
        break;
    }

    if( IsHatchedFill() && includeFill )
    {
        for( int ii = 0; ii < GetHatching().OutlineCount(); ++ii )
            aBuffer.AddOutline( GetHatching().COutline( ii ) );
    }
}


void EDA_SHAPE::SetWidth( int aWidth )
{
    m_stroke.SetWidth( aWidth );
    m_hatchingDirty = true;
}


void EDA_SHAPE::SetLineStyle( const LINE_STYLE aStyle )
{
    m_stroke.SetLineStyle( aStyle );
}


LINE_STYLE EDA_SHAPE::GetLineStyle() const
{
    if( m_stroke.GetLineStyle() != LINE_STYLE::DEFAULT )
        return m_stroke.GetLineStyle();

    return LINE_STYLE::SOLID;
}


bool EDA_SHAPE::operator==( const EDA_SHAPE& aOther ) const
{
    if( GetShape() != aOther.GetShape() )
        return false;

    if( m_fill != aOther.m_fill )
        return false;

    // Effective width, so pcbnew's clamped -1 sentinel equals 0
    if( GetWidth() != aOther.GetWidth() )
        return false;

    if( m_stroke.GetLineStyle() != aOther.m_stroke.GetLineStyle() )
        return false;

    if( m_fillColor != aOther.m_fillColor )
        return false;

    switch( GetShape() )
    {
    case SHAPE_T::SEGMENT:
    case SHAPE_T::RECTANGLE:
    case SHAPE_T::CIRCLE:
        if( m_start != aOther.m_start )
            return false;

        if( m_end != aOther.m_end )
            return false;

        break;

    case SHAPE_T::ARC:
        if( m_start != aOther.m_start )
            return false;

        if( m_end != aOther.m_end )
            return false;

        if( m_arcCenter != aOther.m_arcCenter )
            return false;

        break;

    case SHAPE_T::POLY:
        if( GetPolyShape().TotalVertices() != aOther.GetPolyShape().TotalVertices() )
            return false;

        for( int ii = 0; ii < GetPolyShape().TotalVertices(); ++ii )
        {
            if( GetPolyShape().CVertex( ii ) != aOther.GetPolyShape().CVertex( ii ) )
                return false;
        }

        break;

    case SHAPE_T::BEZIER:
        if( m_start != aOther.m_start )
            return false;

        if( m_end != aOther.m_end )
            return false;

        if( m_bezierC1 != aOther.m_bezierC1 )
            return false;

        if( m_bezierC2 != aOther.m_bezierC2 )
            return false;

        if( m_bezierPoints != aOther.m_bezierPoints )
            return false;

        break;

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
        if( m_ellipse.Center != aOther.m_ellipse.Center )
            return false;

        if( m_ellipse.MajorRadius != aOther.m_ellipse.MajorRadius )
            return false;
        if( m_ellipse.MinorRadius != aOther.m_ellipse.MinorRadius )
            return false;

        if( m_ellipse.Rotation != aOther.m_ellipse.Rotation )
            return false;

        if( m_shape == SHAPE_T::ELLIPSE_ARC )
        {
            if( m_ellipse.StartAngle != aOther.m_ellipse.StartAngle )
                return false;

            if( m_ellipse.EndAngle != aOther.m_ellipse.EndAngle )
                return false;
        }

        break;

    default: return false;
    }

    if( m_startEnding != aOther.m_startEnding )
        return false;

    if( m_endEnding != aOther.m_endEnding )
        return false;

    return true;
}


double EDA_SHAPE::Similarity( const EDA_SHAPE& aOther ) const
{
    if( GetShape() != aOther.GetShape() )
        return 0.0;

    double similarity = 1.0;

    if( m_fill != aOther.m_fill )
        similarity *= 0.9;

    if( m_stroke.GetWidth() != aOther.m_stroke.GetWidth() )
        similarity *= 0.9;

    if( m_stroke.GetLineStyle() != aOther.m_stroke.GetLineStyle() )
        similarity *= 0.9;

    if( m_fillColor != aOther.m_fillColor )
        similarity *= 0.9;

    if( m_start != aOther.m_start )
        similarity *= 0.9;

    if( m_end != aOther.m_end )
        similarity *= 0.9;

    if( m_arcCenter != aOther.m_arcCenter )
        similarity *= 0.9;

    if( m_bezierC1 != aOther.m_bezierC1 )
        similarity *= 0.9;

    if( m_bezierC2 != aOther.m_bezierC2 )
        similarity *= 0.9;

    {
        int m = m_bezierPoints.size();
        int n = aOther.m_bezierPoints.size();

        size_t longest = alg::longest_common_subset( m_bezierPoints, aOther.m_bezierPoints );

        similarity *= std::pow( 0.9, m + n - 2 * longest );
    }

    {
        int                   m = GetPolyShape().TotalVertices();
        int                   n = aOther.GetPolyShape().TotalVertices();
        std::vector<VECTOR2I> poly;
        std::vector<VECTOR2I> otherPoly;
        VECTOR2I              lastPt( 0, 0 );

        // We look for the longest common subset of the two polygons, but we need to
        // offset each point because we're actually looking for overall similarity, not just
        // exact matches.  So if the zone is moved by 1IU, we only want one point to be
        // considered "moved" rather than the entire polygon.  In this case, the first point
        // will not be a match but the rest of the sequence will.
        for( int ii = 0; ii < m; ++ii )
        {
            poly.emplace_back( lastPt - GetPolyShape().CVertex( ii ) );
            lastPt = GetPolyShape().CVertex( ii );
        }

        lastPt = VECTOR2I( 0, 0 );

        for( int ii = 0; ii < n; ++ii )
        {
            otherPoly.emplace_back( lastPt - aOther.GetPolyShape().CVertex( ii ) );
            lastPt = aOther.GetPolyShape().CVertex( ii );
        }

        size_t longest = alg::longest_common_subset( poly, otherPoly );

        similarity *= std::pow( 0.9, m + n - 2 * longest );
    }

    if( m_startEnding != aOther.m_startEnding )
        similarity *= 0.9;

    if( m_endEnding != aOther.m_endEnding )
        similarity *= 0.9;

    return similarity;
}


static double bezierLength( const BEZIER<double>& aBezier, double aT0, double aT1 );

static double findBezierTAtLength( const BEZIER<double>& aBezier, double aTargetLength, double aTotalLength );


void EDA_SHAPE::GetEndingTangents( EDA_ANGLE& aStartTangent, EDA_ANGLE& aEndTangent, int aLineWidth ) const
{
    aStartTangent = ANGLE_0;
    aEndTangent = ANGLE_0;

    switch( m_shape )
    {
    case SHAPE_T::SEGMENT:
    {
        EDA_ANGLE lineAngle( GetEnd() - GetStart() );
        aStartTangent = lineAngle + ANGLE_180;
        aEndTangent = lineAngle;
        break;
    }

    case SHAPE_T::ELLIPSE_ARC:
    {
        // The shortening is deliberately left out of the angle, as it is for a circular arc.

        // An ellipse tangent is not its radius turned by a quarter turn, so differentiate the
        // parameterisation the body is drawn from. That body always runs the increasing way.
        const double cosRot = std::cos( m_ellipse.Rotation.AsRadians() );
        const double sinRot = std::sin( m_ellipse.Rotation.AsRadians() );

        auto outwardTangent = [&]( const EDA_ANGLE& aTheta, double aSign )
        {
            const double dx = -m_ellipse.MajorRadius * std::sin( aTheta.AsRadians() ) * aSign;
            const double dy = m_ellipse.MinorRadius * std::cos( aTheta.AsRadians() ) * aSign;

            return EDA_ANGLE( VECTOR2D( dx * cosRot - dy * sinRot, dx * sinRot + dy * cosRot ) );
        };

        aStartTangent = outwardTangent( m_ellipse.StartAngle, -1.0 );
        aEndTangent = outwardTangent( m_ellipse.EndAngle, 1.0 );

        break;
    }

    case SHAPE_T::ARC:
    {
        // Don't factor in the shortening.  If I have a cardinal-section arc, then I expect my arrowhead
        // to be cardinally rotated.  Having the arrow be on the tangent of the arc at the back of the
        // arrowhead looks prettier, but can be misleading as to intent.

        SHAPE_ARC arc( GetStart(), GetArcMid(), GetEnd(), 0 );

        if( arc.GetCentralAngle() < ANGLE_0 )
        {
            aStartTangent = arc.GetStartAngle() + ANGLE_90;
            aEndTangent = arc.GetEndAngle() - ANGLE_90;
        }
        else
        {
            aStartTangent = arc.GetStartAngle() - ANGLE_90;
            aEndTangent = arc.GetEndAngle() + ANGLE_90;
        }

        break;
    }

    case SHAPE_T::BEZIER:
    {
        // Tangent = (original endpoint - shortened endpoint) so that the end shape aligns with the visible
        // curve endpoint.
        //
        // Does this make more sense here then in the arc case?  Possibly.

        const BEZIER<double>          sourceCurve{ VECTOR2D( m_start ), VECTOR2D( m_bezierC1 ), VECTOR2D( m_bezierC2 ),
                                                   VECTOR2D( m_end ) };
        std::optional<double>         totalLength;
        std::optional<BEZIER<double>> shortened = ShortenedBezierCurve( aLineWidth );
        const std::vector<VECTOR2I>&  bpts = GetBezierPoints();

        auto fallbackStartTangent =
                [&]() -> EDA_ANGLE
                {
                    if( GetStart() != GetBezierC1() )
                        return EDA_ANGLE( GetStart() - GetBezierC1() );

                    if( bpts.size() >= 2 )
                        return EDA_ANGLE( bpts.front() - bpts[1] );

                    return ANGLE_0;
                };

        auto fallbackEndTangent =
                [&]() -> EDA_ANGLE
                {
                    if( GetEnd() != GetBezierC2() )
                        return EDA_ANGLE( GetEnd() - GetBezierC2() );

                    if( bpts.size() >= 2 )
                        return EDA_ANGLE( bpts.back() - bpts[bpts.size() - 2] );

                    return ANGLE_0;
                };

        auto openArrowFlexTangent =
                [&]( const LINE_ENDING& aEnding, bool aStart ) -> std::optional<EDA_ANGLE>
                {
                    if( aEnding.GetStyle() != LINE_ENDING_STYLE::ARROW_OPEN )
                        return std::nullopt;

                    int depth = aEnding.GetCurveOrientationDepth( aLineWidth );

                    if( depth <= 0 )
                        return std::nullopt;

                    if( !totalLength )
                        totalLength = bezierLength( sourceCurve, 0.0, 1.0 );

                    if( *totalLength <= 0.0 )
                        return std::nullopt;

                    double distanceFromStart = std::min<double>( depth, *totalLength );

                    if( !aStart )
                        distanceFromStart = *totalLength - distanceFromStart;

                    double   t = findBezierTAtLength( sourceCurve, distanceFromStart, *totalLength );
                    VECTOR2D sample = sourceCurve.PointAt( t );
                    VECTOR2D endpoint = aStart ? VECTOR2D( GetStart() ) : VECTOR2D( GetEnd() );
                    VECTOR2D delta = endpoint - sample;

                    if( delta.EuclideanNorm() <= 0.0 )
                        return std::nullopt;

                    return EDA_ANGLE( delta );
                };

        if( shortened )
        {
            VECTOR2D startDelta = VECTOR2D( GetStart() ) - shortened->Start;

            if( startDelta.EuclideanNorm() > 0 )
                aStartTangent = EDA_ANGLE( startDelta );
            else
                aStartTangent = fallbackStartTangent();

            VECTOR2D endDelta = VECTOR2D( GetEnd() ) - shortened->End;

            if( endDelta.EuclideanNorm() > 0 )
                aEndTangent = EDA_ANGLE( endDelta );
            else
                aEndTangent = fallbackEndTangent();
        }
        else
        {
            aStartTangent = fallbackStartTangent();
            aEndTangent = fallbackEndTangent();
        }

        if( std::optional<EDA_ANGLE> startFlex = openArrowFlexTangent( m_startEnding, true ) )
            aStartTangent = *startFlex;

        if( std::optional<EDA_ANGLE> endFlex = openArrowFlexTangent( m_endEnding, false ) )
            aEndTangent = *endFlex;

        break;
    }

    case SHAPE_T::POLY:
    {
        const SHAPE_POLY_SET& poly = GetPolyShape();

        if( poly.OutlineCount() > 0 )
        {
            const SHAPE_LINE_CHAIN& outline = poly.Outline( 0 );
            int                     ptCount = outline.PointCount();

            if( ptCount >= 2 )
            {
                aStartTangent = EDA_ANGLE( outline.CPoint( 0 ) - outline.CPoint( 1 ) );
                aEndTangent = EDA_ANGLE( outline.CPoint( ptCount - 1 ) - outline.CPoint( ptCount - 2 ) );
            }
        }

        break;
    }

    default:
        aStartTangent = ANGLE_0;
        aEndTangent = ANGLE_0;
        break;
    }
}


bool EDA_SHAPE::GetLineEndingEndpoints( VECTOR2I& aStartPoint, VECTOR2I& aEndPoint ) const
{
    switch( m_shape )
    {
    case SHAPE_T::SEGMENT:
    case SHAPE_T::ARC:
    case SHAPE_T::ELLIPSE_ARC:
        aStartPoint = GetStart();
        aEndPoint = GetEnd();
        return true;

    case SHAPE_T::POLY:
    {
        const SHAPE_POLY_SET& poly = GetPolyShape();

        if( poly.OutlineCount() == 0 )
            return false;

        const SHAPE_LINE_CHAIN& outline = poly.COutline( 0 );

        if( outline.PointCount() < 2 )
            return false;

        aStartPoint = outline.CPoint( 0 );
        aEndPoint = outline.CPoint( outline.PointCount() - 1 );
        return true;
    }

    case SHAPE_T::BEZIER:
    {
        const std::vector<VECTOR2I>& bpts = GetBezierPoints();

        if( bpts.size() < 2 )
            return false;

        aStartPoint = bpts.front();
        aEndPoint = bpts.back();
        return true;
    }

    default:
        return false;
    }
}


bool EDA_SHAPE::ShortenSegmentForEndings( VECTOR2I& aStart, VECTOR2I& aEnd, const LINE_ENDING& aStartEnding,
                                          const LINE_ENDING& aEndEnding, int aLineWidth )
{
    VECTOR2I delta = aEnd - aStart;
    double   len = delta.EuclideanNorm();

    if( len == 0 )
        return true;

    int startDepth = aStartEnding.GetShortenDepth( aLineWidth );
    int endDepth = aEndEnding.GetShortenDepth( aLineWidth );
    int totalDepth = std::max( 0, startDepth ) + std::max( 0, endDepth );

    if( totalDepth <= 0 )
        return true;

    if( totalDepth >= len )
    {
        aEnd = aStart;
        return false;
    }

    VECTOR2D dir( delta.x / len, delta.y / len );

    if( startDepth > 0 )
    {
        aStart.x += KiROUND( dir.x * startDepth );
        aStart.y += KiROUND( dir.y * startDepth );
    }

    if( endDepth > 0 )
    {
        aEnd.x -= KiROUND( dir.x * endDepth );
        aEnd.y -= KiROUND( dir.y * endDepth );
    }

    return true;
}


bool EDA_SHAPE::ShortenArcForEndings( EDA_ANGLE& aStartAngle, EDA_ANGLE& aArcAngle, double aRadius,
                                      int aLineWidth ) const
{
    if( aRadius <= 0 )
        return true;

    int startDepth = m_startEnding.GetShortenDepth( aLineWidth );
    int endDepth = m_endEnding.GetShortenDepth( aLineWidth );
    int totalDepth = std::max( 0, startDepth ) + std::max( 0, endDepth );

    if( totalDepth <= 0 )
        return true;

    double arcLength = std::abs( aRadius * aArcAngle.AsRadians() );

    if( totalDepth >= arcLength )
    {
        aArcAngle = ANGLE_0;
        return false;
    }

    EDA_ANGLE startOffset = EDA_ANGLE( RAD2DEG( std::max( 0, startDepth ) / aRadius ), DEGREES_T );
    EDA_ANGLE totalOffset = EDA_ANGLE( RAD2DEG( totalDepth / aRadius ), DEGREES_T );

    if( aArcAngle > ANGLE_0 )
    {
        aStartAngle += startOffset;
        aArcAngle -= totalOffset;
    }
    else
    {
        aStartAngle -= startOffset;
        aArcAngle += totalOffset;
    }

    return true;
}


static double bezierSpeedAt( const BEZIER<double>& aBezier, double aT )
{
    double tInv = 1.0 - aT;

    VECTOR2D derivative = 3.0 * tInv * tInv * ( aBezier.C1 - aBezier.Start )
                          + 6.0 * tInv * aT * ( aBezier.C2 - aBezier.C1 )
                          + 3.0 * aT * aT * ( aBezier.End - aBezier.C2 );

    return derivative.EuclideanNorm();
}


static double bezierLength( const BEZIER<double>& aBezier, double aT0, double aT1 )
{
    if( aT1 <= aT0 )
        return 0.0;

    // 16-point Gauss-Legendre integration.  This avoids allocating and
    // flattening a sub-curve on every binary-search step during redraw.
    static constexpr double nodes[] = {
        0.0950125098376374, 0.2816035507792590, 0.4580167776572274, 0.6178762444026438,
        0.7554044083550030, 0.8656312023878318, 0.9445750230732326, 0.9894009349916499
    };

    static constexpr double weights[] = { 0.1894506104550685, 0.1826034150449236, 0.1691565193950025,
                                          0.1495959888165767, 0.1246289712555339, 0.0951585116824928,
                                          0.0622535239386479, 0.0271524594117541 };

    static_assert( std::size( nodes ) == std::size( weights ) );

    double halfWidth = ( aT1 - aT0 ) / 2.0;
    double center = ( aT0 + aT1 ) / 2.0;
    double length = 0.0;

    for( size_t ii = 0; ii < std::size( nodes ); ++ii )
    {
        double offset = halfWidth * nodes[ii];
        length +=
                weights[ii] * ( bezierSpeedAt( aBezier, center - offset ) + bezierSpeedAt( aBezier, center + offset ) );
    }

    return halfWidth * length;
}


static double findBezierTAtLength( const BEZIER<double>& aBezier, double aTargetLength, double aTotalLength )
{
    if( aTargetLength <= 0.0 )
        return 0.0;

    if( aTargetLength >= aTotalLength )
        return 1.0;

    double low = 0.0;
    double high = 1.0;

    // Keep the parameter search tighter than the flattened-length tolerance.
    static constexpr int paramSearchIterations = 24;

    for( int ii = 0; ii < paramSearchIterations; ++ii )
    {
        double mid = ( low + high ) / 2.0;
        double len = bezierLength( aBezier, 0.0, mid );

        if( len < aTargetLength )
            low = mid;
        else
            high = mid;
    }

    return ( low + high ) / 2.0;
}


std::optional<BEZIER<double>> EDA_SHAPE::ShortenedBezierCurve( int aLineWidth ) const
{
    if( m_shape != SHAPE_T::BEZIER )
        return std::nullopt;

    BEZIER<double> curve{ VECTOR2D( m_start ), VECTOR2D( m_bezierC1 ), VECTOR2D( m_bezierC2 ), VECTOR2D( m_end ) };

    if( IsClosed() )
        return curve;

    int startDepth = GetStartEnding().GetShortenDepth( aLineWidth );
    int endDepth = GetEndEnding().GetShortenDepth( aLineWidth );

    if( startDepth <= 0 && endDepth <= 0 )
        return curve;

    double totalLength = bezierLength( curve, 0.0, 1.0 );

    if( totalLength <= 0.0 || startDepth + endDepth >= totalLength )
        return std::nullopt;

    double t0 = findBezierTAtLength( curve, startDepth, totalLength );
    double t1 = findBezierTAtLength( curve, totalLength - endDepth, totalLength );

    if( t1 <= t0 )
        return std::nullopt;

    return curve.SubCurve( t0, t1 );
}


std::vector<VECTOR2D> EDA_SHAPE::ShortenedBezierPolyline( int aLineWidth ) const
{
    std::vector<VECTOR2D>         pts;
    std::optional<BEZIER<double>> curve = ShortenedBezierCurve( aLineWidth );

    if( !curve )
    {
        return pts;
    }

    std::vector<VECTOR2D> ctrlPts = { curve->Start, curve->C1, curve->C2, curve->End };
    BEZIER_POLY           converter( ctrlPts );

    converter.GetPoly( pts, std::max( 1, getMaxError() ) );

    return pts;
}


bool EDA_SHAPE::ShortenPolyForEndings( VECTOR2D& aFirst, VECTOR2D& aLast, const VECTOR2D& aSecond,
                                       const VECTOR2D& aPenultimate, int aLineWidth ) const
{
    int startDepth = m_startEnding.GetShortenDepth( aLineWidth );
    int endDepth = m_endEnding.GetShortenDepth( aLineWidth );
    int totalDepth = std::max( 0, startDepth ) + std::max( 0, endDepth );

    if( totalDepth <= 0 )
        return true;

    double startSegLen = ( aSecond - aFirst ).EuclideanNorm();
    double endSegLen = ( aLast - aPenultimate ).EuclideanNorm();
    bool   twoPointPoly = aSecond == aLast && aPenultimate == aFirst;

    if( twoPointPoly && startSegLen <= totalDepth )
    {
        aLast = aFirst;
        return false;
    }

    if( startDepth > 0 )
    {
        VECTOR2D dir = aSecond - aFirst;

        if( startSegLen > startDepth )
            aFirst = aFirst + dir * ( startDepth / startSegLen );
        else
            aFirst = aSecond;
    }

    if( endDepth > 0 )
    {
        VECTOR2D dir = aLast - aPenultimate;

        if( endSegLen > endDepth )
            aLast = aLast - dir * ( endDepth / endSegLen );
        else
            aLast = aPenultimate;
    }

    return true;
}


bool EDA_SHAPE::ShortenBodyPolyPoints( std::vector<VECTOR2I>& aPoints, int aOutlineIdx, int aLineWidth ) const
{
    if( aPoints.size() < 2 )
        return false;

    if( IsClosed() || aOutlineIdx != 0 )
        return true;

    VECTOR2D first = aPoints.front();
    VECTOR2D last = aPoints.back();

    if( !ShortenPolyForEndings( first, last, VECTOR2D( aPoints[1] ), VECTOR2D( aPoints[aPoints.size() - 2] ),
                                aLineWidth ) )
    {
        aPoints.clear();
        return false;
    }

    aPoints.front() = VECTOR2I( first );
    aPoints.back() = VECTOR2I( last );

    return true;
}


bool EDA_SHAPE::GetShortenedBodyPolyPoints( const SHAPE_LINE_CHAIN& aOutline, int aOutlineIdx,
                                            std::vector<VECTOR2I>& aPoints, int aLineWidth ) const
{
    aPoints.clear();

    if( aOutline.PointCount() < 2 )
        return false;

    aPoints.reserve( aOutline.PointCount() );

    for( const VECTOR2I& pt : aOutline.CPoints() )
        aPoints.emplace_back( pt );

    return ShortenBodyPolyPoints( aPoints, aOutlineIdx, aLineWidth );
}


IMPLEMENT_ENUM_TO_WXANY( SHAPE_T )
IMPLEMENT_ENUM_TO_WXANY( LINE_STYLE )
IMPLEMENT_ENUM_TO_WXANY( LINE_ENDING_STYLE )
IMPLEMENT_ENUM_TO_WXANY( UI_FILL_MODE )


static struct EDA_SHAPE_DESC
{
    EDA_SHAPE_DESC()
    {
        ENUM_MAP<SHAPE_T>::Instance()
                .Map( SHAPE_T::SEGMENT, _HKI( "Segment" ) )
                .Map( SHAPE_T::RECTANGLE, _HKI( "Rectangle" ) )
                .Map( SHAPE_T::ARC, _HKI( "Arc" ) )
                .Map( SHAPE_T::CIRCLE, _HKI( "Circle" ) )
                .Map( SHAPE_T::POLY, _HKI( "Polygon" ) )
                .Map( SHAPE_T::BEZIER, _HKI( "Bezier" ) )
                .Map( SHAPE_T::ELLIPSE, _HKI( "Ellipse" ) )
                .Map( SHAPE_T::ELLIPSE_ARC, _HKI( "Elliptical Arc" ) );

        ENUM_MAP<LINE_STYLE>& lineStyleEnum = ENUM_MAP<LINE_STYLE>::Instance();

        if( lineStyleEnum.Choices().GetCount() == 0 )
        {
            lineStyleEnum.Map( LINE_STYLE::SOLID,      _HKI( "Solid" ) )
                         .Map( LINE_STYLE::DASH,       _HKI( "Dashed" ) )
                         .Map( LINE_STYLE::DOT,        _HKI( "Dotted" ) )
                         .Map( LINE_STYLE::DASHDOT,    _HKI( "Dash-Dot" ) )
                         .Map( LINE_STYLE::DASHDOTDOT, _HKI( "Dash-Dot-Dot" ) );
        }

        ENUM_MAP<UI_FILL_MODE>& hatchModeEnum = ENUM_MAP<UI_FILL_MODE>::Instance();

        if( hatchModeEnum.Choices().GetCount() == 0 )
        {
            hatchModeEnum.Map( UI_FILL_MODE::NONE,          _HKI( "None" ) );
            hatchModeEnum.Map( UI_FILL_MODE::SOLID,         _HKI( "Solid" ) );
            hatchModeEnum.Map( UI_FILL_MODE::HATCH,         _HKI( "Hatch" ) );
            hatchModeEnum.Map( UI_FILL_MODE::REVERSE_HATCH, _HKI( "Reverse Hatch" ) );
            hatchModeEnum.Map( UI_FILL_MODE::CROSS_HATCH,   _HKI( "Cross-hatch" ) );
        }

        PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
        REGISTER_TYPE( EDA_SHAPE );

        auto isNotPolygonOrCircle =
                []( INSPECTABLE* aItem ) -> bool
                {
                    // Polygons, unlike other shapes, have no meaningful start or end coordinates
                    if( EDA_SHAPE* shape = dynamic_cast<EDA_SHAPE*>( aItem ) )
                        return shape->GetShape() != SHAPE_T::POLY && shape->GetShape() != SHAPE_T::CIRCLE;

                    return false;
                };

        auto isCircle =
                []( INSPECTABLE* aItem ) -> bool
                {
                    // Polygons, unlike other shapes, have no meaningful start or end coordinates
                    if( EDA_SHAPE* shape = dynamic_cast<EDA_SHAPE*>( aItem ) )
                        return shape->GetShape() == SHAPE_T::CIRCLE;

                    return false;
                };

        auto isRectangle =
                []( INSPECTABLE* aItem ) -> bool
                {
                    // Polygons, unlike other shapes, have no meaningful start or end coordinates
                    if( EDA_SHAPE* shape = dynamic_cast<EDA_SHAPE*>( aItem ) )
                        return shape->GetShape() == SHAPE_T::RECTANGLE;

                    return false;
                };

        auto isEllipseOrEllipseArc =
                []( INSPECTABLE* aItem ) -> bool
                {
                    if( EDA_SHAPE* shape = dynamic_cast<EDA_SHAPE*>( aItem ) )
                    {
                        return shape->GetShape() == SHAPE_T::ELLIPSE || shape->GetShape() == SHAPE_T::ELLIPSE_ARC;
                    }

                    return false;
                };

        auto isEllipseArc =
                []( INSPECTABLE* aItem ) -> bool
                {
                    if( EDA_SHAPE* shape = dynamic_cast<EDA_SHAPE*>( aItem ) )
                        return shape->GetShape() == SHAPE_T::ELLIPSE_ARC;

                    return false;
                };

        const wxString shapeProps = _HKI( "Shape Properties" );

        propMgr.AddProperty( new PROPERTY_ENUM<EDA_SHAPE, SHAPE_T>( _HKI( "Shape" ),
                    NO_SETTER( EDA_SHAPE, SHAPE_T ), &EDA_SHAPE::GetShape ),
                    shapeProps );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Start X" ),
                    &EDA_SHAPE::SetStartX, &EDA_SHAPE::GetStartX, PROPERTY_DISPLAY::PT_COORD,
                    ORIGIN_TRANSFORMS::ABS_X_COORD ),
                    shapeProps )
                .SetAvailableFunc( isNotPolygonOrCircle );
        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Start Y" ),
                    &EDA_SHAPE::SetStartY, &EDA_SHAPE::GetStartY, PROPERTY_DISPLAY::PT_COORD,
                    ORIGIN_TRANSFORMS::ABS_Y_COORD ),
                    shapeProps )
                .SetAvailableFunc( isNotPolygonOrCircle );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Center X" ),
                    &EDA_SHAPE::SetCenterX, &EDA_SHAPE::GetStartX, PROPERTY_DISPLAY::PT_COORD,
                    ORIGIN_TRANSFORMS::ABS_X_COORD ),
                    shapeProps )
                .SetAvailableFunc( isCircle );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Center Y" ),
                    &EDA_SHAPE::SetCenterY, &EDA_SHAPE::GetStartY, PROPERTY_DISPLAY::PT_COORD,
                    ORIGIN_TRANSFORMS::ABS_Y_COORD ),
                    shapeProps )
                .SetAvailableFunc( isCircle );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Radius" ),
                    &EDA_SHAPE::SetRadius, &EDA_SHAPE::GetRadius, PROPERTY_DISPLAY::PT_SIZE,
                    ORIGIN_TRANSFORMS::NOT_A_COORD ),
                    shapeProps )
                .SetAvailableFunc( isCircle );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "End X" ),
                    &EDA_SHAPE::SetEndX, &EDA_SHAPE::GetEndX, PROPERTY_DISPLAY::PT_COORD,
                    ORIGIN_TRANSFORMS::ABS_X_COORD ),
                    shapeProps )
                .SetAvailableFunc( isNotPolygonOrCircle );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "End Y" ),
                    &EDA_SHAPE::SetEndY, &EDA_SHAPE::GetEndY, PROPERTY_DISPLAY::PT_COORD,
                    ORIGIN_TRANSFORMS::ABS_Y_COORD ),
                    shapeProps )
                .SetAvailableFunc( isNotPolygonOrCircle );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Width" ),
                    &EDA_SHAPE::SetRectangleWidth, &EDA_SHAPE::GetRectangleWidth,
                    PROPERTY_DISPLAY::PT_SIZE, ORIGIN_TRANSFORMS::NOT_A_COORD ),
                    shapeProps )
                .SetAvailableFunc( isRectangle );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Height" ),
                    &EDA_SHAPE::SetRectangleHeight, &EDA_SHAPE::GetRectangleHeight,
                    PROPERTY_DISPLAY::PT_SIZE, ORIGIN_TRANSFORMS::NOT_A_COORD ),
                    shapeProps )
                .SetAvailableFunc( isRectangle );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Corner Radius" ),
                    &EDA_SHAPE::SetCornerRadius, &EDA_SHAPE::GetCornerRadius,
                    PROPERTY_DISPLAY::PT_SIZE, ORIGIN_TRANSFORMS::NOT_A_COORD ),
                    shapeProps )
                .SetAvailableFunc( isRectangle )
                .SetValidator( []( const wxAny&& aValue, EDA_ITEM* aItem ) -> VALIDATOR_RESULT
                               {
                                   wxASSERT_MSG( aValue.CheckType<int>(),
                                                 "Expecting int-containing value" );

                                   int radius = aValue.As<int>();

                                   EDA_SHAPE* prop_shape = dynamic_cast<EDA_SHAPE*>( aItem );

                                   if( !prop_shape )
                                       return std::nullopt;

                                   int maxRadius = std::min( prop_shape->GetRectangleWidth(),
                                                             prop_shape->GetRectangleHeight() ) / 2;

                                   if( radius > maxRadius )
                                       return std::make_unique<VALIDATION_ERROR_TOO_LARGE<int>>( radius, maxRadius );
                                   else if( radius < 0 )
                                       return std::make_unique<VALIDATION_ERROR_TOO_SMALL<int>>( radius, 0 );

                                   return std::nullopt;
                               } );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Major Radius" ),
                    &EDA_SHAPE::SetEllipseMajorRadius, &EDA_SHAPE::GetEllipseMajorRadius, PROPERTY_DISPLAY::PT_SIZE,
                    ORIGIN_TRANSFORMS::NOT_A_COORD ),
                    shapeProps )
                .SetAvailableFunc( isEllipseOrEllipseArc );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Minor Radius" ),
                    &EDA_SHAPE::SetEllipseMinorRadius, &EDA_SHAPE::GetEllipseMinorRadius, PROPERTY_DISPLAY::PT_SIZE,
                    ORIGIN_TRANSFORMS::NOT_A_COORD ),
                    shapeProps )
                .SetAvailableFunc( isEllipseOrEllipseArc );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, EDA_ANGLE>( _HKI( "Ellipse Rotation" ),
                    &EDA_SHAPE::SetEllipseRotation, &EDA_SHAPE::GetEllipseRotation, PROPERTY_DISPLAY::PT_DECIDEGREE ),
                    shapeProps )
                .SetAvailableFunc( isEllipseOrEllipseArc );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, EDA_ANGLE>( _HKI( "Arc Start Angle" ),
                    &EDA_SHAPE::SetEllipseStartAngle, &EDA_SHAPE::GetEllipseStartAngle,
                    PROPERTY_DISPLAY::PT_DECIDEGREE ),
                    shapeProps )
                .SetAvailableFunc( isEllipseArc );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, EDA_ANGLE>( _HKI( "Arc End Angle" ),
                    &EDA_SHAPE::SetEllipseEndAngle, &EDA_SHAPE::GetEllipseEndAngle, PROPERTY_DISPLAY::PT_DECIDEGREE ),
                    shapeProps )
                .SetAvailableFunc( isEllipseArc );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Line Width" ),
                    &EDA_SHAPE::SetWidth, &EDA_SHAPE::GetWidth, PROPERTY_DISPLAY::PT_SIZE ),
                    shapeProps )
                .SetIsCopyable();

        propMgr.AddProperty( new PROPERTY_ENUM<EDA_SHAPE, LINE_STYLE>( _HKI( "Line Style" ),
                    &EDA_SHAPE::SetLineStyle, &EDA_SHAPE::GetLineStyle ),
                    shapeProps )
                .SetIsCopyable();

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, COLOR4D>( _HKI( "Line Color" ),
                    &EDA_SHAPE::SetLineColor, &EDA_SHAPE::GetLineColor ),
                    shapeProps )
                .SetIsHiddenFromRulesEditor();

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, EDA_ANGLE>( _HKI( "Angle" ), &EDA_SHAPE::SetArcAngle,
                                                                 &EDA_SHAPE::GetArcAngle,
                                                                 PROPERTY_DISPLAY::PT_DECIDEGREE ),
                             shapeProps )
                .SetAvailableFunc(
                        [=]( INSPECTABLE* aItem ) -> bool
                        {
                            if( EDA_SHAPE* curr_shape = dynamic_cast<EDA_SHAPE*>( aItem ) )
                                return curr_shape->GetShape() == SHAPE_T::ARC;

                            return false;
                        } )
                .SetValidator(
                        []( const wxAny&& aValue, EDA_ITEM* aItem ) -> VALIDATOR_RESULT
                        {
                            double degrees = 0.0;

                            if( aValue.GetAs( &degrees ) && degrees == 0.0 )
                            {
                                return std::make_unique<VALIDATION_ERROR_MSG>( _( "Arc angle must not be zero." ) );
                            }

                            return std::nullopt;
                        } );

        auto fillAvailable =
                [=]( INSPECTABLE* aItem ) -> bool
                {
                    if( EDA_ITEM* edaItem = dynamic_cast<EDA_ITEM*>( aItem ) )
                    {
                        // For some reason masking "Filled" and "Fill Color" at the
                        // PCB_TABLECELL level doesn't work.
                        if( edaItem->Type() == PCB_TABLECELL_T || edaItem->Type() == PCB_TEXTBOX_T )
                            return false;
                    }

                    if( EDA_SHAPE* edaShape = dynamic_cast<EDA_SHAPE*>( aItem ) )
                    {
                        switch( edaShape->GetShape() )
                        {
                        case SHAPE_T::POLY:
                        case SHAPE_T::RECTANGLE:
                        case SHAPE_T::CIRCLE:
                        case SHAPE_T::BEZIER:
                        case SHAPE_T::ELLIPSE: return true;

                        default:
                            return false;
                        }
                    }

                    return false;
                };

        propMgr.AddProperty( new PROPERTY_ENUM<EDA_SHAPE, UI_FILL_MODE>( _HKI( "Fill" ),
                    &EDA_SHAPE::SetFillModeProp, &EDA_SHAPE::GetFillModeProp ),
                    shapeProps )
                .SetAvailableFunc( fillAvailable )
                .SetIsCopyable();

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, COLOR4D>( _HKI( "Fill Color" ),
                    &EDA_SHAPE::SetFillColor, &EDA_SHAPE::GetFillColor ),
                    shapeProps )
                .SetAvailableFunc( fillAvailable )
                .SetIsHiddenFromRulesEditor();

        auto isOpenShape =
                []( INSPECTABLE* aItem ) -> bool
                {
                    if( EDA_SHAPE* shape = dynamic_cast<EDA_SHAPE*>( aItem ) )
                        return !shape->IsClosed();

                    return false;
                };

        ENUM_MAP<LINE_ENDING_STYLE>& endingStyleEnum = ENUM_MAP<LINE_ENDING_STYLE>::Instance();

        if( endingStyleEnum.Choices().GetCount() == 0 )
        {
            endingStyleEnum.Map( LINE_ENDING_STYLE::NONE, _HKI( "None" ) )
                    .Map( LINE_ENDING_STYLE::ARROW, _HKI( "Arrow" ) )
                    .Map( LINE_ENDING_STYLE::CIRCLE, _HKI( "Circle" ) )
                    .Map( LINE_ENDING_STYLE::SQUARE, _HKI( "Square" ) )
                    .Map( LINE_ENDING_STYLE::ARROW_OPEN, _HKI( "Open Arrow" ) );
        }

        propMgr.AddProperty( new PROPERTY_ENUM<EDA_SHAPE, LINE_ENDING_STYLE>( _HKI( "Start Shape" ),
                    &EDA_SHAPE::SetStartEndingStyle, &EDA_SHAPE::GetStartEndingStyle ),
                    shapeProps )
                .SetAvailableFunc( isOpenShape );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Start Length" ),
                    &EDA_SHAPE::SetStartEndingLength, &EDA_SHAPE::GetStartEndingLength, PROPERTY_DISPLAY::PT_SIZE ),
                    shapeProps )
                .SetAvailableFunc( isOpenShape );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Start Width" ),
                    &EDA_SHAPE::SetStartEndingWidth, &EDA_SHAPE::GetStartEndingWidth, PROPERTY_DISPLAY::PT_SIZE ),
                    shapeProps )
                .SetAvailableFunc( isOpenShape );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "Start Stroke Width" ),
                    &EDA_SHAPE::SetStartEndingStrokeWidth, &EDA_SHAPE::GetStartEndingStrokeWidth,
                    PROPERTY_DISPLAY::PT_SIZE ),
                    shapeProps )
                .SetAvailableFunc( isOpenShape );

        propMgr.AddProperty( new PROPERTY_ENUM<EDA_SHAPE, LINE_ENDING_STYLE>( _HKI( "End Shape" ),
                    &EDA_SHAPE::SetEndEndingStyle, &EDA_SHAPE::GetEndEndingStyle ),
                    shapeProps )
                .SetAvailableFunc( isOpenShape );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "End Length" ),
                    &EDA_SHAPE::SetEndEndingLength, &EDA_SHAPE::GetEndEndingLength, PROPERTY_DISPLAY::PT_SIZE ),
                    shapeProps )
                .SetAvailableFunc( isOpenShape );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "End Width" ),
                    &EDA_SHAPE::SetEndEndingWidth, &EDA_SHAPE::GetEndEndingWidth, PROPERTY_DISPLAY::PT_SIZE ),
                    shapeProps )
                .SetAvailableFunc( isOpenShape );

        propMgr.AddProperty( new PROPERTY<EDA_SHAPE, int>( _HKI( "End Stroke Width" ),
                    &EDA_SHAPE::SetEndEndingStrokeWidth, &EDA_SHAPE::GetEndEndingStrokeWidth,
                    PROPERTY_DISPLAY::PT_SIZE ),
                    shapeProps )
                .SetAvailableFunc( isOpenShape );
    }
} _EDA_SHAPE_DESC;
