/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 1992-2012 Lorenzo Marcantonio, l.marcantonio@logossrl.com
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
#include <optional>
#include <cstdio> // snprintf
#include <stack>
#include <ranges>
#include <vector>

#include <wx/filename.h>
#include <wx/mstream.h>
#include <wx/zstream.h>
#include <wx/wfstream.h>
#include <wx/datstrm.h>
#include <wx/tokenzr.h>

#include <advanced_config.h>
#include <common.h>               // ResolveUriByEnvVars
#include <eda_text.h>             // for IsGotoPageHref
#include <font/font.h>
#include <gr_text.h>
#include <core/ignore.h>
#include <macros.h>
#include <trace_helpers.h>
#include <trigo.h>
#include <string_utils.h>
#include <core/utf8.h>
#include <markup_parser.h>
#include <fmt/format.h>
#include <fmt/chrono.h>
#include <fmt/ranges.h>

#include <plotters/pdf_stroke_font.h>
#include <plotters/pdf_outline_font.h>
#include <plotters/pdf_unicode.h>
#include <plotters/plotters_pslike.h>
#include <geometry/geometry_predicates.h>
#include <geometry/seg.h>
#include <geometry/shape_rect.h>
#include <text_eval/text_eval_wrapper.h>

#include "callback_gal.h"


PDF_PLOTTER::~PDF_PLOTTER() = default;

#define GLM_ENABLE_EXPERIMENTAL //for older glm to enable euler angles
#include <glm/glm.hpp>
#include <glm/gtx/euler_angles.hpp>


namespace
{

// The segment covered by @a aCorners when they all lie on one line, else nothing
std::optional<SEG> collinearExtent( const std::vector<VECTOR2I>& aCorners )
{
    const VECTOR2I& origin = aCorners.front();
    auto other = std::find_if( aCorners.begin(), aCorners.end(),
                               [&]( const VECTOR2I& aPt )
                               {
                                   return aPt != origin;
                               } );

    if( other == aCorners.end() )
        return std::nullopt;

    // On a line that is not vertical, x alone orders the points
    bool     alongX = other->x != origin.x;
    VECTOR2I lo = origin;
    VECTOR2I hi = origin;
    int64_t  loT = 0;
    int64_t  hiT = 0;

    for( const VECTOR2I& pt : aCorners )
    {
        if( KIGEOM::OrientationSign( origin, *other, pt ) != 0 )
            return std::nullopt;

        int64_t t = alongX ? int64_t( pt.x ) - origin.x : int64_t( pt.y ) - origin.y;

        if( t < loT )
        {
            loT = t;
            lo = pt;
        }
        else if( t > hiT )
        {
            hiT = t;
            hi = pt;
        }
    }

    return SEG( lo, hi );
}

} // namespace


std::string PDF_PLOTTER::encodeStringForPlotter( const wxString& aText )
{
    // returns a string compatible with PDF string convention from a unicode string.
    // if the initial text is only ASCII7, return the text between ( and ) for a good readability
    // if the initial text contains non ASCII7, return the text between < and > encoded using
    // UTF-16 BE (big-endian).
    std::string result;

    // Is aText only ASCII7 ?
    bool is_ascii7 = true;

    for( size_t ii = 0; ii < aText.Len(); ii++ )
    {
        if( aText[ii] >= 0x7F )
        {
            is_ascii7 = false;
            break;
        }
    }

    if( is_ascii7 )
    {
        result = '(';

        for( size_t ii = 0; ii < aText.Len(); ii++ )
        {
            unsigned int code = aText[ii];

            if( code == '(' || code == ')' || code == '\\' )
            {
                // These characters must be escaped.
                result += '\\';
                result += static_cast<char>( code );
            }
            else if( code < 0x20 )
            {
                // Control characters (inc. null) are not illegal in principle,
                // but we use octal escapes for them to avoid confusing parsers.
                result += fmt::format( "\\{:03o}", code );
            }
            else
            {
                result += static_cast<char>( code );
            }
        }

        result += ')';
    }
    else
    {
        // UTF-16BE text string with BOM.
        result = "<FEFF";

        for( size_t ii = 0; ii < aText.Len(); ii++ )
        {
            unsigned int code = aText[ii];
            result += FormatPdfUtf16Hex( static_cast<uint32_t>( code ) );
        }

        result += '>';
    }

    return result;
}


std::string PDF_PLOTTER::encodeDoubleForPlotter( double aValue ) const
{
    std::string buf = fmt::format( "{:g}", aValue );

    // PDF syntax does not allow exponent notation (PostScript does). fmt's {:g} can emit it and
    // can't be configured to force non-exponent output, so fall back to fixed when needed.
    if( buf.find( 'e' ) != std::string::npos || buf.find( 'E' ) != std::string::npos )
        buf = fmt::format( "{:.10f}", aValue );

    if( buf.find( '.' ) != std::string::npos )
    {
        // Trim trailing zeros from fixed output while keeping at least one digit.
        while( buf.size() > 1 && buf.back() == '0' )
            buf.pop_back();

        // Remove a dangling decimal point if we stripped all fractional digits.
        if( !buf.empty() && buf.back() == '.' )
            buf.pop_back();
    }

    // Avoid emitting "-0" for tiny negative values that round to zero.
    if( buf == "-0" )
        buf = "0";

    return buf;
}


std::string PDF_PLOTTER::encodeByteString( const std::string& aBytes )
{
    std::string result;
    result.reserve( aBytes.size() * 4 + 2 );
    result.push_back( '(' );

    for( unsigned char byte : aBytes )
    {
        if( byte == '(' || byte == ')' || byte == '\\' )
        {
            result.push_back( '\\' );
            result.push_back( static_cast<char>( byte ) );
        }
        else if( byte < 32 || byte > 126 )
        {
            fmt::format_to( std::back_inserter( result ), "\\{:03o}", byte );
        }
        else
        {
            result.push_back( static_cast<char>( byte ) );
        }
    }

    result.push_back( ')' );
    return result;
}


bool PDF_PLOTTER::OpenFile( const wxString& aFullFilename )
{
    m_filename = aFullFilename;

    wxASSERT( !m_outputFile );

    // Open the PDF file in binary mode
    m_outputFile = wxFopen( m_filename, wxT( "wb" ) );

    if( m_outputFile == nullptr )
        return false ;

    return true;
}


void PDF_PLOTTER::SetViewport( const VECTOR2I& aOffset, double aIusPerDecimil, double aScale, bool aMirror )
{
    m_plotMirror    = aMirror;
    m_plotOffset    = aOffset;
    m_plotScale     = aScale;
    m_IUsPerDecimil = aIusPerDecimil;

    // The CTM is set to 1 user unit per decimal
    m_iuPerDeviceUnit = 1.0 / aIusPerDecimil;

    /* The paper size in this engine is handled page by page
       Look in the StartPage function */
}


void PDF_PLOTTER::SetCurrentLineWidth( int aWidth, void* aData )
{
    wxCHECK2( m_workFile, return );

    if( aWidth == DO_NOT_SET_LINE_WIDTH )
        return;
    else if( aWidth == USE_DEFAULT_LINE_WIDTH )
        aWidth = m_renderSettings->GetDefaultPenWidth();

    if( aWidth == 0 )
        aWidth = 1;

    wxASSERT_MSG( aWidth > 0, "Plotter called to set negative pen width" );

    if( aWidth != m_currentPenWidth )
        fmt::println( m_workFile, "{} w", encodeDoubleForPlotter( userToDeviceSize( aWidth ) ) );

    m_currentPenWidth = aWidth;
}


int PDF_PLOTTER::getExtGStateHandleForAlpha( double aAlpha )
{
    auto [it, inserted] = m_alphaToExtGStateHandles.try_emplace( aAlpha );

    if( inserted )
        it->second = allocPdfObject();

    return it->second;
}


void PDF_PLOTTER::emitSetRGBColor( double r, double g, double b, double a )
{
    wxCHECK2( m_workFile, return );

    fmt::println( m_workFile, "{} {} {} rg {} {} {} RG",
                  encodeDoubleForPlotter( r ), encodeDoubleForPlotter( g ), encodeDoubleForPlotter( b ),
                  encodeDoubleForPlotter( r ), encodeDoubleForPlotter( g ), encodeDoubleForPlotter( b ) );

    // PDF sets opacity through the graphics state
    // It is 'sticky' and remains in effect until changed by another graphics state operator
    // So change it if it differs from the current alpha value
    if( a != m_currentAlpha )
    {
        const int extGStateHandle = getExtGStateHandleForAlpha( a );

        // Apply that ExtGState to this context.
        fmt::println( m_workFile, "/GS{} gs", extGStateHandle );

        m_currentAlpha = a;
    }
}


void PDF_PLOTTER::SetDash( int aLineWidth, LINE_STYLE aLineStyle )
{
    wxCHECK2( m_workFile, return );

    std::vector<int> pattern;

    switch( aLineStyle )
    {
    case LINE_STYLE::DASH:
        pattern = { (int) GetDashMarkLenIU( aLineWidth ), (int) GetDashGapLenIU( aLineWidth ) };
        break;

    case LINE_STYLE::DOT:
        pattern = { (int) GetDotMarkLenIU( aLineWidth ), (int) GetDashGapLenIU( aLineWidth ) };
        break;

    case LINE_STYLE::DASHDOT:
        pattern = { (int) GetDashMarkLenIU( aLineWidth ), (int) GetDashGapLenIU( aLineWidth ),
                    (int) GetDotMarkLenIU( aLineWidth ), (int) GetDashGapLenIU( aLineWidth ) };
        break;

    case LINE_STYLE::DASHDOTDOT:
        pattern = { (int) GetDashMarkLenIU( aLineWidth ), (int) GetDashGapLenIU( aLineWidth ),
                    (int) GetDotMarkLenIU( aLineWidth ), (int) GetDashGapLenIU( aLineWidth ),
                    (int) GetDotMarkLenIU( aLineWidth ), (int) GetDashGapLenIU( aLineWidth ) };
        break;

    default:
        break;
    }

    // A PDF dash array whose elements sum to zero is illegal and makes strict viewers
    // (Adobe Acrobat, Evince) abort rendering of the remaining page content. This happens
    // when a dashed item is plotted with a zero pen width, e.g. a border-less filled shape
    // whose stroke is dotted. Fall back to a solid line in that case.
    bool allZero = std::all_of( pattern.begin(), pattern.end(), []( int v ) { return v == 0; } );

    m_solidStroke = pattern.empty() || allZero;

    if( m_solidStroke )
    {
        fmt::println( m_workFile, "[] 0 d" );
        return;
    }

    fmt::println( m_workFile, "[{}] 0 d", fmt::join( pattern, " " ) );
}


void PDF_PLOTTER::Rect( const VECTOR2I& p1, const VECTOR2I& p2, FILL_T fill, int width, int aCornerRadius )
{
    wxCHECK2( m_workFile, return );

    if( fill == FILL_T::NO_FILL && width == 0 )
        return;

    SetCurrentLineWidth( width );

    if( aCornerRadius > 0 )
    {
        BOX2I box( p1, VECTOR2I( p2.x - p1.x, p2.y - p1.y ) );
        box.Normalize();
        SHAPE_RECT rect( box );
        rect.SetRadius( aCornerRadius );
        PlotPoly( rect.Outline(), fill, width, nullptr );
        return;
    }

    VECTOR2I size = p2 - p1;

    if( size.x == 0 && size.y == 0 )
    {
        // Can't draw zero-sized rectangles
        MoveTo( VECTOR2I( p1.x, p1.y ) );
        FinishTo( VECTOR2I( p1.x, p1.y ) );

        return;
    }

    if( std::min( std::abs( size.x ), std::abs( size.y ) ) < width )
    {
        // Too thick stroked rectangles are buggy, draw as polygon
        std::vector<VECTOR2I> cornerList;

        cornerList.emplace_back( p1.x, p1.y );
        cornerList.emplace_back( p2.x, p1.y );
        cornerList.emplace_back( p2.x, p2.y );
        cornerList.emplace_back( p1.x, p2.y );
        cornerList.emplace_back( p1.x, p1.y );

        PlotPoly( cornerList, fill, width, nullptr );

        return;
    }

    VECTOR2D p1_dev = userToDeviceCoordinates( p1 );
    VECTOR2D p2_dev = userToDeviceCoordinates( p2 );

    char paintOp;

    if( fill == FILL_T::NO_FILL )
        paintOp = 'S';
    else
        paintOp = width > 0 ? 'B' : 'f';

    fmt::println( m_workFile, "{} {} {} {} re {}",
                  encodeDoubleForPlotter( p1_dev.x ),
                  encodeDoubleForPlotter( p1_dev.y ),
                  encodeDoubleForPlotter( p2_dev.x - p1_dev.x ),
                  encodeDoubleForPlotter( p2_dev.y - p1_dev.y ),
                  paintOp );
}


void PDF_PLOTTER::Circle( const VECTOR2I& pos, int diametre, FILL_T aFill, int width )
{
    wxCHECK2( m_workFile, return );

    if( aFill == FILL_T::NO_FILL && width == 0 )
        return;

    SetCurrentLineWidth( width );

    VECTOR2D  pos_dev = userToDeviceCoordinates( pos );
    const int effectiveWidth = GetCurrentLineWidth();
    double    radius = userToDeviceSize( diametre / 2.0 );

    char paintOp = aFill == FILL_T::NO_FILL ? 's' : ( width == 0 ? 'f' : 'b' );

    // If diameter is less than width, switch to filled mode
    if( aFill == FILL_T::NO_FILL && diametre < effectiveWidth )
    {
        radius = userToDeviceSize( ( diametre / 2.0 ) + ( effectiveWidth / 2.0 ) );
        paintOp = 'f';
    }

    /* OK. Here's a trick. PDF doesn't support circles or circular angles, that's
       a fact. You'll have to do with cubic beziers. These *can't* represent
       circular arcs (NURBS can, beziers don't). But there is a widely known
       approximation which is really good
    */

    double magic = radius * 0.551784; // You don't want to know where this come from

    // This is the convex hull for the bezier approximated circle
    fmt::println( m_workFile,
                  "{} {} m "
                  "{} {} {} {} {} {} c "
                  "{} {} {} {} {} {} c "
                  "{} {} {} {} {} {} c "
                  "{} {} {} {} {} {} c {}",
                  encodeDoubleForPlotter( pos_dev.x - radius ), encodeDoubleForPlotter( pos_dev.y ),

                  encodeDoubleForPlotter( pos_dev.x - radius ), encodeDoubleForPlotter( pos_dev.y + magic ),
                  encodeDoubleForPlotter( pos_dev.x - magic ), encodeDoubleForPlotter( pos_dev.y + radius ),
                  encodeDoubleForPlotter( pos_dev.x ), encodeDoubleForPlotter( pos_dev.y + radius ),

                  encodeDoubleForPlotter( pos_dev.x + magic ), encodeDoubleForPlotter( pos_dev.y + radius ),
                  encodeDoubleForPlotter( pos_dev.x + radius ), encodeDoubleForPlotter( pos_dev.y + magic ),
                  encodeDoubleForPlotter( pos_dev.x + radius ), encodeDoubleForPlotter( pos_dev.y ),

                  encodeDoubleForPlotter( pos_dev.x + radius ), encodeDoubleForPlotter( pos_dev.y - magic ),
                  encodeDoubleForPlotter( pos_dev.x + magic ), encodeDoubleForPlotter( pos_dev.y - radius ),
                  encodeDoubleForPlotter( pos_dev.x ), encodeDoubleForPlotter( pos_dev.y - radius ),

                  encodeDoubleForPlotter( pos_dev.x - magic ), encodeDoubleForPlotter( pos_dev.y - radius ),
                  encodeDoubleForPlotter( pos_dev.x - radius ), encodeDoubleForPlotter( pos_dev.y - magic ),
                  encodeDoubleForPlotter( pos_dev.x - radius ), encodeDoubleForPlotter( pos_dev.y ),

                  paintOp );
}


std::vector<VECTOR2D> PDF_PLOTTER::arcPath( const VECTOR2D& aCenter, const EDA_ANGLE& aStartAngle,
                                            const EDA_ANGLE& aAngle, double aRadius )
{
    std::vector<VECTOR2D> path;

    /*
     * Arcs are not so easily approximated by beziers (in the general case), so we approximate
     * them in the old way
     */
    EDA_ANGLE       startAngle = -aStartAngle;
    EDA_ANGLE       endAngle = startAngle - aAngle;
    VECTOR2I        start;
    VECTOR2I        end;
    const EDA_ANGLE delta( 5, DEGREES_T );   // increment to draw circles

    if( startAngle > endAngle )
        std::swap( startAngle, endAngle );

    // Usual trig arc plotting routine...
    start.x = KiROUND( aCenter.x + aRadius * ( -startAngle ).Cos() );
    start.y = KiROUND( aCenter.y + aRadius * ( -startAngle ).Sin() );
    path.emplace_back( userToDeviceCoordinates( start ) );

    for( EDA_ANGLE ii = startAngle + delta; ii < endAngle; ii += delta )
    {
        end.x = KiROUND( aCenter.x + aRadius * ( -ii ).Cos() );
        end.y = KiROUND( aCenter.y + aRadius * ( -ii ).Sin() );
        path.emplace_back( userToDeviceCoordinates( end ) );
    }

    end.x = KiROUND( aCenter.x + aRadius * ( -endAngle ).Cos() );
    end.y = KiROUND( aCenter.y + aRadius * ( -endAngle ).Sin() );
    path.emplace_back( userToDeviceCoordinates( end ) );

    return path;
}


void PDF_PLOTTER::Arc( const VECTOR2D& aCenter, const EDA_ANGLE& aStartAngle,
                       const EDA_ANGLE& aAngle, double aRadius, FILL_T aFill, int aWidth )
{
    wxCHECK2( m_workFile, return );

    SetCurrentLineWidth( aWidth );

    if( aRadius <= 0 )
    {
        Circle( aCenter, GetCurrentLineWidth(), FILL_T::FILLED_SHAPE, 0 );
        return;
    }

    std::vector<VECTOR2D> path = arcPath( aCenter, aStartAngle, aAngle, aRadius );

    if( path.size() >= 2 )
    {
        fmt::print( m_workFile, "{} {} m ",
                    encodeDoubleForPlotter( path[0].x ), encodeDoubleForPlotter( path[0].y ) );

        for( int ii = 1; ii < (int) path.size(); ++ii )
        {
            fmt::print( m_workFile, "{} {} l ",
                        encodeDoubleForPlotter( path[ii].x ), encodeDoubleForPlotter( path[ii].y ) );
        }
    }

    // The arc is drawn... if not filled we stroke it, otherwise we finish
    // closing the pie at the center
    if( aFill == FILL_T::NO_FILL )
    {
        fmt::println( m_workFile, "S" );
    }
    else
    {
        VECTOR2D pos_dev = userToDeviceCoordinates( aCenter );
        fmt::println( m_workFile, "{} {} l b",
                      encodeDoubleForPlotter( pos_dev.x ), encodeDoubleForPlotter( pos_dev.y ) );
    }
}


void PDF_PLOTTER::PlotPoly( const std::vector<VECTOR2I>& aCornerList, FILL_T aFill, int aWidth,
                            void* aData )
{
    wxCHECK2( m_workFile, return );

    if( aCornerList.size() <= 1 )
        return;

    if( aFill == FILL_T::NO_FILL && aWidth == 0 )
        return;

    SetCurrentLineWidth( aWidth );

    // A stroke that doubles back on itself reaches Windows printers as a bitmap, and a polygon with no
    // area fills nothing, so collinear corners are drawn as the segment they cover, which looks the same
    std::optional<SEG> extent = m_solidStroke ? collinearExtent( aCornerList ) : std::nullopt;

    if( extent )
    {
        if( aWidth != 0 )
        {
            VECTOR2D start = userToDeviceCoordinates( extent->A );
            VECTOR2D end = userToDeviceCoordinates( extent->B );
            fmt::println( m_workFile, "{:f} {:f} m {:f} {:f} l S", start.x, start.y, end.x, end.y );
        }

        return;
    }

    VECTOR2D pos = userToDeviceCoordinates( aCornerList[0] );
    fmt::print( m_workFile, "{:f} {:f} m ", pos.x, pos.y );

    for( unsigned ii = 1; ii < aCornerList.size(); ii++ )
    {
        pos = userToDeviceCoordinates( aCornerList[ii] );
        fmt::print( m_workFile, "{:f} {:f} l ", pos.x, pos.y );
    }

    // Close path and stroke and/or fill
    if( aFill == FILL_T::NO_FILL )
        fmt::println( m_workFile, "S" );
    else if( aWidth == 0 )
        fmt::println( m_workFile, "h f" );
    else
        fmt::println( m_workFile, "b" );
}


void PDF_PLOTTER::PlotPoly( const SHAPE_LINE_CHAIN& aLineChain, FILL_T aFill, int aWidth, void* aData )
{
    if( aFill == FILL_T::NO_FILL && aWidth == 0 )
        return;

    SetCurrentLineWidth( aWidth );

    std::set<size_t>      handledArcs;
    std::vector<VECTOR2D> path;

    for( int ii = 0; ii < aLineChain.SegmentCount(); ++ii )
    {
        if( aLineChain.IsArcSegment( ii ) )
        {
            size_t arcIndex = aLineChain.ArcIndex( ii );

            if( !handledArcs.contains( arcIndex ) )
            {
                handledArcs.insert( arcIndex );
                const SHAPE_ARC& arc( aLineChain.Arc( arcIndex ) );
                std::vector<VECTOR2D> arc_path = arcPath( arc.GetCenter(), arc.GetStartAngle(),
                                                          arc.GetCentralAngle(), arc.GetRadius() );

                for( const VECTOR2D& pt : std::ranges::reverse_view( arc_path ) )
                    path.emplace_back( pt );
            }
        }
        else
        {
            const SEG& seg( aLineChain.Segment( ii ) );
            path.emplace_back( userToDeviceCoordinates( seg.A ) );
            path.emplace_back( userToDeviceCoordinates( seg.B ) );
        }
    }

    if( path.size() <= 1 )
        return;

    fmt::print( m_workFile, "{} {} m ",
                encodeDoubleForPlotter( path[0].x ), encodeDoubleForPlotter( path[0].y ) );

    for( int ii = 1; ii < (int) path.size(); ++ii )
    {
        fmt::print( m_workFile, "{} {} l ",
                    encodeDoubleForPlotter( path[ii].x ), encodeDoubleForPlotter( path[ii].y ) );
    }

    // Close path and stroke and/or fill
    if( aFill == FILL_T::NO_FILL )
        fmt::println( m_workFile, "S" );
    else if( aWidth == 0 )
        fmt::println( m_workFile, "h f" );
    else
        fmt::println( m_workFile, "b" );
}


void PDF_PLOTTER::PenTo( const VECTOR2I& pos, char plume )
{
    wxCHECK2( m_workFile, return );

    if( plume == 'Z' )
    {
        if( m_penState != 'Z' )
        {
            fmt::println( m_workFile, "S" );
            m_penState     = 'Z';
            m_penLastpos.x = -1;
            m_penLastpos.y = -1;
        }

        return;
    }

    if( m_penState != plume || pos != m_penLastpos )
    {
        VECTOR2D pos_dev = userToDeviceCoordinates( pos );
        fmt::println( m_workFile, "{:f} {:f} {}",
                      pos_dev.x,
                      pos_dev.y,
                      plume == 'D' ? 'l' : 'm' );
    }

    m_penState   = plume;
    m_penLastpos = pos;
}


void PDF_PLOTTER::PlotImage( const wxImage& aImage, const VECTOR2I& aPos, double aScaleFactor, double aAlpha )
{
    wxCHECK2( m_workFile, return );
    VECTOR2I pix_size( aImage.GetWidth(), aImage.GetHeight() );

    // Requested size (in IUs)
    VECTOR2D drawsize( aScaleFactor * pix_size.x, aScaleFactor * pix_size.y );

    // calculate the bitmap start position
    VECTOR2I start( aPos.x - drawsize.x / 2, aPos.y + drawsize.y / 2 );
    VECTOR2D dev_start = userToDeviceCoordinates( start );

    // Deduplicate images
    auto findHandleForImage =
            [&]( const wxImage& aCurrImage ) -> int
            {
                for( const auto& [imgHandle, image] : m_imageHandles )
                {
                    if( image.IsSameAs( aCurrImage ) )
                        return imgHandle;

                    if( image.GetWidth() != aCurrImage.GetWidth() )
                        continue;

                    if( image.GetHeight() != aCurrImage.GetHeight() )
                        continue;

                    if( image.GetType() != aCurrImage.GetType() )
                        continue;

                    if( image.HasAlpha() != aCurrImage.HasAlpha() )
                        continue;

                    if( image.HasMask() != aCurrImage.HasMask()
                      || image.GetMaskRed() != aCurrImage.GetMaskRed()
                      || image.GetMaskGreen() != aCurrImage.GetMaskGreen()
                      || image.GetMaskBlue() != aCurrImage.GetMaskBlue() )
                    {
                        continue;
                    }

                    int pixCount = image.GetWidth() * image.GetHeight();

                    if( memcmp( image.GetData(), aCurrImage.GetData(), pixCount * 3 ) != 0 )
                        continue;

                    if( image.HasAlpha() && memcmp( image.GetAlpha(), aCurrImage.GetAlpha(), pixCount ) != 0 )
                        continue;

                    return imgHandle;
                }

                return -1;
            };

    int imgHandle = findHandleForImage( aImage );

    if( imgHandle == -1 )
    {
        imgHandle = allocPdfObject();
        m_imageHandles.emplace( imgHandle, aImage );
    }

    /* PDF has an uhm... simplified coordinate system handling. There is
       *one* operator to do everything (the PS concat equivalent). At least
       they kept the matrix stack to save restore environments. Also images
       are always emitted at the origin with a size of 1x1 user units.
       What we need to do is:
       1) save the CTM end establish the new one
       2) plot the image
       3) restore the CTM
       4) profit
     */
    fmt::println( m_workFile, "q {} 0 0 {} {} {} cm", // Step 1
                  encodeDoubleForPlotter( userToDeviceSize( drawsize.x ) ),
                  encodeDoubleForPlotter( userToDeviceSize( drawsize.y ) ),
                  encodeDoubleForPlotter( dev_start.x ),
                  encodeDoubleForPlotter( dev_start.y ) );

    // Apply any global alpha setting for this image (on top of the image's own alpha)
    if( m_currentAlpha != aAlpha )
        fmt::println( m_workFile, "/GS{} gs", getExtGStateHandleForAlpha( aAlpha ) );

    fmt::println( m_workFile, "/Im{} Do", imgHandle );
    fmt::println( m_workFile, "Q" );
}


int PDF_PLOTTER::allocPdfObject()
{
    return m_xrefTable.Allocate();
}


int PDF_PLOTTER::startPdfObject( int aHandle )
{
    wxCHECK( m_outputFile, 0 );
    wxASSERT( !m_workFile );

    if( !m_xrefTable.IsValid( aHandle ) )
    {
        wxASSERT_MSG( aHandle < 0, "PDF object handle given was not previously allocated" );
        aHandle = allocPdfObject();
    }

    m_xrefTable.SetOffset( aHandle, ftell( m_outputFile ) );
    fmt::println( m_outputFile, "{} 0 obj", aHandle );
    return aHandle;
}


void PDF_PLOTTER::closePdfObject()
{
    wxCHECK2( m_outputFile, return );
    wxASSERT( !m_workFile );
    fmt::println( m_outputFile, "endobj" );
}


int PDF_PLOTTER::startPdfStream( int aHandle )
{
    wxCHECK( m_outputFile, 0 );
    wxASSERT( !m_workFile );
    int handle = startPdfObject( aHandle );

    // This is guaranteed to be handle+1 but needs to be allocated since
    // you could allocate more object during stream preparation
    m_streamLengthHandle = allocPdfObject();

    if( ADVANCED_CFG::GetCfg().m_DebugPDFWriter )
    {
        fmt::print( m_outputFile, "<< /Length {} 0 R >>\nstream\n",
                     m_streamLengthHandle );
    }
    else
    {
        fmt::print( m_outputFile, "<< /Length {} 0 R /Filter /FlateDecode >>\nstream\n",
                     m_streamLengthHandle );
    }

    // Open a temporary file to accumulate the stream
    m_workFilename = wxFileName::CreateTempFileName( "" );
    m_workFile = wxFopen( m_workFilename, wxT( "w+b" ) );
    wxASSERT( m_workFile );
    return handle;
}


void PDF_PLOTTER::closePdfStream()
{
    wxASSERT( m_workFile );

    long stream_len = ftell( m_workFile );

    if( stream_len < 0 )
    {
        wxASSERT( false );
        return;
    }

    // Rewind the file, read in the page stream and DEFLATE it
    fseek( m_workFile, 0, SEEK_SET );
    unsigned char *inbuf = new unsigned char[stream_len];

    int rc = fread( inbuf, 1, stream_len, m_workFile );
    wxASSERT( rc == stream_len );
    ignore_unused( rc );

    // We are done with the temporary file, junk it
    fclose( m_workFile );
    m_workFile = nullptr;
    ::wxRemoveFile( m_workFilename );

    unsigned out_count;

    if( ADVANCED_CFG::GetCfg().m_DebugPDFWriter )
    {
        out_count = stream_len;
        fwrite( inbuf, out_count, 1, m_outputFile );
    }
    else
    {
        // NULL means memos owns the memory, but provide a hint on optimum size needed.
        wxMemoryOutputStream memos( nullptr, std::max( 2000l, stream_len ) ) ;

        {
            /* Somewhat standard parameters to compress in DEFLATE. The PDF spec is
             * misleading, it says it wants a DEFLATE stream but it really want a ZLIB
             * stream! (a DEFLATE stream would be generated with -15 instead of 15)
             * rc = deflateInit2( &zstrm, Z_BEST_COMPRESSION, Z_DEFLATED, 15,
             *                    8, Z_DEFAULT_STRATEGY );
             */

            wxZlibOutputStream zos( memos, wxZ_BEST_COMPRESSION, wxZLIB_ZLIB );

            zos.Write( inbuf, stream_len );
        }   // flush the zip stream using zos destructor

        wxStreamBuffer* sb = memos.GetOutputStreamBuffer();

        out_count = sb->Tell();
        fwrite( sb->GetBufferStart(), 1, out_count, m_outputFile );
    }

    delete[] inbuf;
    fmt::print( m_outputFile, "\nendstream\n" );
    closePdfObject();

    // Writing the deferred length as an indirect object
    startPdfObject( m_streamLengthHandle );
    fmt::println( m_outputFile, "{}", out_count );
    closePdfObject();
}


void PDF_PLOTTER::StartPage( const wxString& aPageNumber, const wxString& aPageName,
                             const wxString& aParentPageNumber, const wxString& aParentPageName )
{
    wxCHECK2( m_outputFile, return );
    wxASSERT( !m_workFile );

    m_pageNumbers.push_back( aPageNumber );
    m_pageName = aPageName.IsEmpty() ? wxString::Format( _( "Page %s" ),
                                                         aPageNumber )
                                     : wxString::Format( _( "%s (Page %s)" ),
                                                         aPageName,
                                                         aPageNumber );
    m_parentPageName = aParentPageName.IsEmpty() ? wxString::Format( _( "Page %s" ),
                                                                     aParentPageNumber )
                                                 : wxString::Format( _( "%s (Page %s)" ),
                                                                     aParentPageName,
                                                                     aParentPageNumber );

    // Compute the paper size in IUs
    m_paperSize = m_pageInfo.GetSizeMils();
    m_paperSize.x *= 10.0 / m_iuPerDeviceUnit;
    m_paperSize.y *= 10.0 / m_iuPerDeviceUnit;

    // Set m_currentPenWidth to a unused value to ensure the pen width
    // will be initialized to a the right value in pdf file by the first item to plot
    m_currentPenWidth = 0;

    // Each page content stream starts with a default graphics state
    m_currentAlpha = 1.0;
    m_solidStroke = true;

    if( !m_3dExportMode )
    {
        // Open the content stream; the page object will go later
        m_pageStreamHandle = startPdfStream();

        /* Now, until ClosePage *everything* must be wrote in workFile, to be
           compressed later in closePdfStream */

        // Default graphic settings (coordinate system, default color and line style)
        fmt::println( m_workFile,
                      "{} 0 0 {} 0 0 cm 1 J 1 j 0 0 0 rg 0 0 0 RG {} w",
                      encodeDoubleForPlotter( 0.0072 * plotScaleAdjX ),
                      encodeDoubleForPlotter( 0.0072 * plotScaleAdjY ),
                      encodeDoubleForPlotter( userToDeviceSize( m_renderSettings->GetDefaultPenWidth() ) ) );
    }
}


void WriteImageStream( const wxImage& aImage, wxDataOutputStream& aOut, const wxColor& bg, bool colorMode )
{
    int w = aImage.GetWidth();
    int h = aImage.GetHeight();

    for( int y = 0; y < h; y++ )
    {
        for( int x = 0; x < w; x++ )
        {
            unsigned char r = aImage.GetRed( x, y ) & 0xFF;
            unsigned char g = aImage.GetGreen( x, y ) & 0xFF;
            unsigned char b = aImage.GetBlue( x, y ) & 0xFF;

            if( aImage.HasMask() )
            {
                if( r == aImage.GetMaskRed() && g == aImage.GetMaskGreen() && b == aImage.GetMaskBlue() )
                {
                    r = bg.Red();
                    g = bg.Green();
                    b = bg.Blue();
                }
            }

            if( colorMode )
            {
                aOut.Write8( r );
                aOut.Write8( g );
                aOut.Write8( b );
            }
            else
            {
                // Greyscale conversion (CIE 1931)
                unsigned char grey = KiROUND( r * 0.2126 + g * 0.7152 + b * 0.0722 );

                aOut.Write8( grey );
            }
        }
    }
}


void WriteImageSMaskStream( const wxImage& aImage, wxDataOutputStream& aOut )
{
    int w = aImage.GetWidth();
    int h = aImage.GetHeight();

    if( aImage.HasMask() )
    {
        for( int y = 0; y < h; y++ )
        {
            for( int x = 0; x < w; x++ )
            {
                unsigned char a = 255;
                unsigned char r = aImage.GetRed( x, y );
                unsigned char g = aImage.GetGreen( x, y );
                unsigned char b = aImage.GetBlue( x, y );

                if( r == aImage.GetMaskRed() && g == aImage.GetMaskGreen() && b == aImage.GetMaskBlue() )
                    a = 0;

                aOut.Write8( a );
            }
        }
    }
    else if( aImage.HasAlpha() )
    {
        int size = w * h;
        aOut.Write8( aImage.GetAlpha(), size );
    }
}


void PDF_PLOTTER::ClosePage()
{
    // non 3d exports need this
    if( m_pageStreamHandle != -1 )
    {
        wxCHECK2( m_workFile, return );

        // Close the page stream (and compress it)
        closePdfStream();
    }

    // Page size is in 1/72 of inch (default user space units).  Works like the bbox in postscript
    // but there is no need for swapping the sizes, since PDF doesn't require a portrait page.
    // We use the MediaBox but PDF has lots of other less-used boxes that could be used.
    const double PTsPERMIL = 0.072;
    VECTOR2D     psPaperSize = VECTOR2D( m_pageInfo.GetSizeMils() ) * PTsPERMIL;

    auto iuToPdfUserSpace =
            [&]( const VECTOR2I& aCoord ) -> VECTOR2D
            {
                VECTOR2D pos = ( aCoord - m_plotOffset ) * m_plotScale;
                pos *= PTsPERMIL / ( m_IUsPerDecimil * 10 );

                // PDF y=0 is at bottom of page, invert coordinate
                VECTOR2D retval( pos.x, psPaperSize.y - pos.y );

                // The pdf plot can be mirrored (from left to right). So mirror the
                // x coordinate if m_plotMirror is set
                if( m_plotMirror )
                {
                    if( m_mirrorIsHorizontal )
                        retval.x = ( psPaperSize.x - pos.x );
                    else
                        retval.y = pos.y;
                }

                return retval;
            };

    // Handle annotations (at the moment only "link" type objects)
    std::vector<int> annotHandles;

    // Allocate all hyperlink objects for the page and calculate their position in user space
    // coordinates
    for( const std::pair<BOX2I, wxString>& linkPair : m_hyperlinksInPage )
    {
        const BOX2I&    box = linkPair.first;
        const wxString& url = linkPair.second;

        VECTOR2D bottomLeft = iuToPdfUserSpace( box.GetPosition() );
        VECTOR2D topRight = iuToPdfUserSpace( box.GetEnd() );

        BOX2D userSpaceBox;
        userSpaceBox.SetOrigin( bottomLeft );
        userSpaceBox.SetEnd( topRight );

        annotHandles.push_back( allocPdfObject() );

        m_hyperlinkHandles.insert( { annotHandles.back(), { userSpaceBox, url } } );
    }

    for( const std::pair<BOX2I, std::vector<wxString>>& menuPair : m_hyperlinkMenusInPage )
    {
        const BOX2I&                 box = menuPair.first;
        const std::vector<wxString>& urls = menuPair.second;

        VECTOR2D bottomLeft = iuToPdfUserSpace( box.GetPosition() );
        VECTOR2D topRight = iuToPdfUserSpace( box.GetEnd() );

        BOX2D userSpaceBox;
        userSpaceBox.SetOrigin( bottomLeft );
        userSpaceBox.SetEnd( topRight );

        annotHandles.push_back( allocPdfObject() );

        m_hyperlinkMenuHandles.insert( { annotHandles.back(), { userSpaceBox, urls } } );
    }

    int annot3DHandle = -1;

    if( m_3dExportMode )
    {
        annot3DHandle = allocPdfObject();
        annotHandles.push_back( annot3DHandle );
    }


    int annotArrayHandle = -1;

    // If we have added any annotation links, create an array containing all the objects
    if( annotHandles.size() > 0 )
    {
        annotArrayHandle = startPdfObject();
        bool isFirst = true;

        fmt::print( m_outputFile, "[" );

        for( int handle : annotHandles )
        {
            if( isFirst )
                isFirst = false;
            else
                fmt::print( m_outputFile, " " );

            fmt::print( m_outputFile, "{} 0 R", handle );
        }

        fmt::println( m_outputFile, "]" );
        closePdfObject();
    }

    // Emit the page object and put it in the page list for later
    int pageHandle = startPdfObject();
    m_pageHandles.push_back( pageHandle );

    fmt::print( m_outputFile,
                "<<\n"
                "/Type /Page\n"
                "/Parent {} 0 R\n"
                "/Resources <<\n"
                "    /ProcSet [/PDF /Text /ImageC /ImageB]\n"
                "    /Font {} 0 R\n"
                "    /XObject {} 0 R\n"
                "    /ExtGState {} 0 R >>\n"
                "/MediaBox [0 0 {} {}]\n",
                m_pageTreeHandle,
                m_fontResDictHandle,
                m_imgResDictHandle,
                m_extGStateResDictHandle,
                encodeDoubleForPlotter( psPaperSize.x ),
                encodeDoubleForPlotter( psPaperSize.y ) );

    if( m_pageStreamHandle != -1 )
        fmt::print( m_outputFile, "/Contents {} 0 R\n", m_pageStreamHandle );

    if( annotHandles.size() > 0 )
        fmt::print( m_outputFile, "/Annots {} 0 R", annotArrayHandle );

    fmt::print( m_outputFile, ">>\n" );

    closePdfObject();

    if( m_3dExportMode )
    {
        startPdfObject( annot3DHandle );
        fmt::print( m_outputFile,
                    "<<\n"
                    "/Type /Annot\n"
                    "/Subtype /3D\n"
                    "/Rect [0 0 {} {}]\n"
                    "/NM (3D Annotation)\n"
                    "/3DD {} 0 R\n"
                    "/3DV 0\n"
                    "/3DA<</A/PO/D/PC/TB true/NP true>>\n"
                    "/3DI true\n"
                    "/P {} 0 R\n"
                    ">>\n",
                    encodeDoubleForPlotter( psPaperSize.x ),
                    encodeDoubleForPlotter( psPaperSize.y ),
                    m_3dModelHandle,
                    pageHandle );

        closePdfObject();
    }

    // Mark the page stream as idle
    m_pageStreamHandle = -1;

    int                        actionHandle = emitGoToAction( pageHandle );
    PDF_PLOTTER::OUTLINE_NODE* parent_node = m_outlineRoot.get();

    if( !m_parentPageName.IsEmpty() )
    {
        // Search for the parent node iteratively through the entire tree
        std::stack<OUTLINE_NODE*> nodes;
        nodes.push( m_outlineRoot.get() );

        while( !nodes.empty() )
        {
            OUTLINE_NODE* node = nodes.top();
            nodes.pop();

            // Check if this node matches
            if( node->title == m_parentPageName )
            {
                parent_node = node;
                break;
            }

            // Add all children to the stack
            for( OUTLINE_NODE* child : node->children )
                nodes.push( child );
        }
    }

    OUTLINE_NODE* pageOutlineNode = addOutlineNode( parent_node, actionHandle, m_pageName );

    // let's reorg the symbol bookmarks under a page handle
    // let's reorg the symbol bookmarks under a page handle
    for( const auto& [groupName, groupVector] : m_bookmarksInPage )
    {
        OUTLINE_NODE* groupOutlineNode = addOutlineNode( pageOutlineNode, actionHandle, groupName );

        for( const std::pair<BOX2I, wxString>& bookmarkPair : groupVector )
        {
            const BOX2I&    box = bookmarkPair.first;
            const wxString& ref = bookmarkPair.second;

            VECTOR2I bottomLeft = iuToPdfUserSpace( box.GetPosition() );
            VECTOR2I topRight = iuToPdfUserSpace( box.GetEnd() );

            actionHandle = emitGoToAction( pageHandle, bottomLeft, topRight );

            addOutlineNode( groupOutlineNode, actionHandle, ref );
        }

        std::sort( groupOutlineNode->children.begin(), groupOutlineNode->children.end(),
                   []( const OUTLINE_NODE* a, const OUTLINE_NODE* b ) -> bool
                   {
                       return a->title < b->title;
                   } );
    }

    // Clean up
    m_hyperlinksInPage.clear();
    m_hyperlinkMenusInPage.clear();
    m_bookmarksInPage.clear();
}


bool PDF_PLOTTER::StartPlot( const wxString& aPageNumber )
{
    return StartPlot( aPageNumber, wxEmptyString );
}


bool PDF_PLOTTER::StartPlot( const wxString& aPageNumber, const wxString& aPageName )
{
    wxCHECK( m_outputFile, false );

    // First things first: the customary null object
    m_pageHandles.clear();
    m_xrefTable.Reset();
    m_pageNumbers.clear();
    m_hyperlinksInPage.clear();
    m_hyperlinkMenusInPage.clear();
    m_hyperlinkHandles.clear();
    m_hyperlinkMenuHandles.clear();
    m_bookmarksInPage.clear();
    m_imageHandles.clear();
    m_alphaToExtGStateHandles.clear();
    m_totalOutlineNodes = 0;
    m_usedBase14Fonts = false;

    m_outlineRoot = std::make_unique<OUTLINE_NODE>();

    if( !m_strokeFontManager )
        m_strokeFontManager = std::make_unique<PDF_STROKE_FONT_MANAGER>();
    else
        m_strokeFontManager->Reset();

    if( !m_outlineFontManager )
        m_outlineFontManager = std::make_unique<PDF_OUTLINE_FONT_MANAGER>();
    else
        m_outlineFontManager->Reset();

    /* The header (that's easy!). The second line is binary junk required
       to make the file binary from the beginning (the important thing is
       that they must have the bit 7 set) */
    fmt::print( m_outputFile, "%PDF-1.5\n%\200\201\202\203\n" );

    /* Allocate an entry for the page tree root, it will go in every page parent entry */
    m_pageTreeHandle = allocPdfObject();

    /* In the same way, the font resource dictionary is used by every page
       (it *could* be inherited via the Pages tree */
    m_fontResDictHandle = allocPdfObject();

    m_imgResDictHandle = allocPdfObject();

    m_extGStateResDictHandle = allocPdfObject();

    m_jsNamesHandle = allocPdfObject();

    /* Now, the PDF is read from the end, (more or less)... so we start
       with the page stream for page 1. Other more important stuff is written
       at the end */
    StartPage( aPageNumber, aPageName );
    return true;
}


int PDF_PLOTTER::emitGoToAction( int aPageHandle, const VECTOR2I& aBottomLeft, const VECTOR2I& aTopRight )
{
    int actionHandle = allocPdfObject();
    startPdfObject( actionHandle );

    fmt::print( m_outputFile,
                "<</S /GoTo /D [{} 0 R /FitR {} {} {} {}]\n"
                ">>\n",
                aPageHandle,
                aBottomLeft.x,
                aBottomLeft.y,
                aTopRight.x,
                aTopRight.y );

    closePdfObject();

    return actionHandle;
}


int PDF_PLOTTER::emitGoToAction( int aPageHandle )
{
    int actionHandle = allocPdfObject();
    startPdfObject( actionHandle );

    fmt::println( m_outputFile,
                  "<</S /GoTo /D [{} 0 R /Fit]\n"
                  ">>",
                  aPageHandle );

    closePdfObject();

    return actionHandle;
}


void PDF_PLOTTER::emitOutlineNode( OUTLINE_NODE* node, int parentHandle, int nextNode, int prevNode )
{
    int nodeHandle = node->entryHandle;
    int prevHandle = -1;
    int nextHandle = -1;

    for( std::vector<OUTLINE_NODE*>::iterator it = node->children.begin(); it != node->children.end(); it++ )
    {
        if( it >= node->children.end() - 1 )
            nextHandle = -1;
        else
            nextHandle = ( *( it + 1 ) )->entryHandle;

        emitOutlineNode( *it, nodeHandle, nextHandle, prevHandle );

        prevHandle = ( *it )->entryHandle;
    }

    // -1 for parentHandle is the outline root itself which is handed elsewhere.
    if( parentHandle != -1 )
    {
        startPdfObject( nodeHandle );

        fmt::print( m_outputFile,
                    "<<\n"
                    "/Title {}\n"
                    "/Parent {} 0 R\n",
                    encodeStringForPlotter( node->title ),
                    parentHandle);

        if( nextNode > 0 )
            fmt::println( m_outputFile, "/Next {} 0 R", nextNode );

        if( prevNode > 0 )
            fmt::println( m_outputFile, "/Prev {} 0 R", prevNode );

        if( node->children.size() > 0 )
        {
            int32_t count = -1 * static_cast<int32_t>( node->children.size() );
            fmt::println( m_outputFile, "/Count {}", count );
            fmt::println( m_outputFile, "/First {} 0 R", node->children.front()->entryHandle );
            fmt::println( m_outputFile, "/Last {} 0 R", node->children.back()->entryHandle );
        }

        if( node->actionHandle != -1 )
            fmt::println( m_outputFile, "/A {} 0 R", node->actionHandle );

        fmt::println( m_outputFile, ">>" );
        closePdfObject();
    }
}


PDF_PLOTTER::OUTLINE_NODE* PDF_PLOTTER::addOutlineNode( OUTLINE_NODE* aParent, int aActionHandle,
                                                        const wxString& aTitle )
{
    OUTLINE_NODE *node = aParent->AddChild( aActionHandle, aTitle, allocPdfObject() );
    m_totalOutlineNodes++;

    return node;
}


int PDF_PLOTTER::emitOutline()
{
    if( m_outlineRoot->children.size() > 0 )
    {
        // declare the outline object
        m_outlineRoot->entryHandle = allocPdfObject();

        emitOutlineNode( m_outlineRoot.get(), -1, -1, -1 );

        startPdfObject( m_outlineRoot->entryHandle );

        fmt::print( m_outputFile,
                    "<< /Type /Outlines\n"
                    "   /Count {}\n"
                    "   /First {} 0 R\n"
                    "   /Last {} 0 R\n"
                    ">>\n",
                    m_totalOutlineNodes,
                    m_outlineRoot->children.front()->entryHandle,
                    m_outlineRoot->children.back()->entryHandle
            );

        closePdfObject();

        return m_outlineRoot->entryHandle;
    }

    return -1;
}


void PDF_PLOTTER::emitStrokeFonts()
{
    if( !m_strokeFontManager )
        return;

    for( PDF_STROKE_FONT_SUBSET* subsetPtr : m_strokeFontManager->AllSubsets() )
    {
        PDF_STROKE_FONT_SUBSET& subset = *subsetPtr;

        if( subset.GlyphCount() <= 1 )
        {
            subset.SetCharProcsHandle( -1 );
            subset.SetFontHandle( -1 );
            subset.SetToUnicodeHandle( -1 );
            continue;
        }

        for( PDF_STROKE_FONT_SUBSET::GLYPH& glyph : subset.Glyphs() )
        {
            int charProcHandle = startPdfStream();

            if( !glyph.m_stream.empty() )
                fmt::print( m_workFile, "{}\n", glyph.m_stream );

            closePdfStream();
            glyph.m_charProcHandle = charProcHandle;
        }

        int charProcDictHandle = startPdfObject();
        fmt::println( m_outputFile, "<<" );

        for( const PDF_STROKE_FONT_SUBSET::GLYPH& glyph : subset.Glyphs() )
            fmt::println( m_outputFile, "    /{} {} 0 R", glyph.m_name, glyph.m_charProcHandle );

        fmt::println( m_outputFile, ">>" );
        closePdfObject();
        subset.SetCharProcsHandle( charProcDictHandle );

        int toUnicodeHandle = startPdfStream();
        std::string cmap = subset.BuildToUnicodeCMap();

        if( !cmap.empty() )
            fmt::print( m_workFile, "{}", cmap );

        closePdfStream();
        subset.SetToUnicodeHandle( toUnicodeHandle );

        double fontMatrixScale = 1.0 / subset.UnitsPerEm();
        double minX = subset.FontBBoxMinX();
        double minY = subset.FontBBoxMinY();
        double maxX = subset.FontBBoxMaxX();
        double maxY = subset.FontBBoxMaxY();

        int fontHandle = startPdfObject();
        fmt::print( m_outputFile,
                    "<<\n/Type /Font\n/Subtype /Type3\n/Name {}\n/FontBBox [ {} {} {} {} ]\n",
                    subset.ResourceName(),
                    encodeDoubleForPlotter( minX ),
                    encodeDoubleForPlotter( minY ),
                    encodeDoubleForPlotter( maxX ),
                    encodeDoubleForPlotter( maxY ) );
        fmt::print( m_outputFile,
                    "/FontMatrix [ {} 0 0 {} 0 0 ]\n/CharProcs {} 0 R\n",
                    encodeDoubleForPlotter( fontMatrixScale ),
                    encodeDoubleForPlotter( fontMatrixScale ),
                    subset.CharProcsHandle() );
        fmt::print( m_outputFile,
                    "/Encoding << /Type /Encoding /Differences {} >>\n",
                    subset.BuildDifferencesArray() );
        fmt::print( m_outputFile,
                    "/FirstChar {}\n/LastChar {}\n/Widths {}\n",
                    subset.FirstChar(),
                    subset.LastChar(),
                    subset.BuildWidthsArray() );
        fmt::print( m_outputFile,
                    "/ToUnicode {} 0 R\n/Resources << /ProcSet [/PDF /Text] >>\n>>\n",
                    subset.ToUnicodeHandle() );
        closePdfObject();
        subset.SetFontHandle( fontHandle );
    }
}


void PDF_PLOTTER::emitOutlineFonts()
{
    if( !m_outlineFontManager )
        return;

    for( PDF_OUTLINE_FONT_SUBSET* subsetPtr : m_outlineFontManager->AllSubsets() )
    {
        if( !subsetPtr || !subsetPtr->HasGlyphs() )
            continue;

        const std::vector<uint8_t>& fontData = subsetPtr->FontFileData();

        if( fontData.empty() )
            continue;

        int fontFileHandle = startPdfStream();
        subsetPtr->SetFontFileHandle( fontFileHandle );

        if( !fontData.empty() )
            fwrite( fontData.data(), fontData.size(), 1, m_workFile );

        closePdfStream();

        std::string cidMap = subsetPtr->BuildCIDToGIDStream();
        int cidMapHandle = startPdfStream();
        subsetPtr->SetCIDMapHandle( cidMapHandle );

        if( !cidMap.empty() )
            fwrite( cidMap.data(), cidMap.size(), 1, m_workFile );

        closePdfStream();

        std::string toUnicode = subsetPtr->BuildToUnicodeCMap();
        int toUnicodeHandle = startPdfStream();
        subsetPtr->SetToUnicodeHandle( toUnicodeHandle );

        if( !toUnicode.empty() )
            fmt::print( m_workFile, "{}", toUnicode );

        closePdfStream();

        int descriptorHandle = startPdfObject();
        subsetPtr->SetFontDescriptorHandle( descriptorHandle );

        fmt::print( m_outputFile,
                    "<<\n/Type /FontDescriptor\n/FontName /{}\n/Flags {}\n/ItalicAngle {}\n/Ascent {}\n/Descent {}\n"
                    "/CapHeight {}\n/StemV {}\n/FontBBox [ {} {} {} {} ]\n/FontFile2 {} 0 R\n>>\n",
                    subsetPtr->BaseFontName(),
                    subsetPtr->Flags(),
                    encodeDoubleForPlotter( subsetPtr->ItalicAngle() ),
                    encodeDoubleForPlotter( subsetPtr->Ascent() ),
                    encodeDoubleForPlotter( subsetPtr->Descent() ),
                    encodeDoubleForPlotter( subsetPtr->CapHeight() ),
                    encodeDoubleForPlotter( subsetPtr->StemV() ),
                    encodeDoubleForPlotter( subsetPtr->BBoxMinX() ),
                    encodeDoubleForPlotter( subsetPtr->BBoxMinY() ),
                    encodeDoubleForPlotter( subsetPtr->BBoxMaxX() ),
                    encodeDoubleForPlotter( subsetPtr->BBoxMaxY() ),
                    subsetPtr->FontFileHandle() );
        closePdfObject();

        int cidFontHandle = startPdfObject();
        subsetPtr->SetCIDFontHandle( cidFontHandle );

        std::string widths = subsetPtr->BuildWidthsArray();

        fmt::print( m_outputFile,
                    "<<\n/Type /Font\n/Subtype /CIDFontType2\n/BaseFont /{}\n"
                    "/CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >>\n"
                    "/FontDescriptor {} 0 R\n/W {}\n/CIDToGIDMap {} 0 R\n>>\n",
                    subsetPtr->BaseFontName(),
                    subsetPtr->FontDescriptorHandle(),
                    widths,
                    subsetPtr->CIDMapHandle() );
        closePdfObject();

        int fontHandle = startPdfObject();
        subsetPtr->SetFontHandle( fontHandle );

        fmt::print( m_outputFile,
                    "<<\n/Type /Font\n/Subtype /Type0\n/BaseFont /{}\n/Encoding /Identity-H\n"
                    "/DescendantFonts [ {} 0 R ]\n/ToUnicode {} 0 R\n>>\n",
                    subsetPtr->BaseFontName(),
                    subsetPtr->CIDFontHandle(),
                    subsetPtr->ToUnicodeHandle() );
        closePdfObject();
    }
}


void PDF_PLOTTER::endPlotEmitResources()
{
    emitOutlineFonts();
    emitStrokeFonts();

    // The non-embeddable font fallback writes Tf against these names, so they must be declared
    // or the invisible searchable layer is an undefined resource
    struct
    {
        const char* psname;
        const char* rsname;
        int         handle;
    } base14[4] = {
        { "/Helvetica",             "/KicadFont",   0 },
        { "/Helvetica-Oblique",     "/KicadFontI",  0 },
        { "/Helvetica-Bold",        "/KicadFontB",  0 },
        { "/Helvetica-BoldOblique", "/KicadFontBI", 0 }
    };

    if( m_usedBase14Fonts )
    {
        for( auto& font : base14 )
        {
            font.handle = startPdfObject();
            fmt::println( m_outputFile,
                          "<< /BaseFont {}\n"
                          "   /Type /Font\n"
                          "   /Subtype /Type1\n"
                          "   /Encoding /WinAnsiEncoding\n"
                          ">>",
                          font.psname );
            closePdfObject();
        }
    }

    startPdfObject( m_fontResDictHandle );
    fmt::println( m_outputFile, "<<" );

    if( m_usedBase14Fonts )
    {
        for( const auto& font : base14 )
            fmt::println( m_outputFile, "    {} {} 0 R", font.rsname, font.handle );
    }

    if( m_outlineFontManager )
    {
        for( PDF_OUTLINE_FONT_SUBSET* subsetPtr : m_outlineFontManager->AllSubsets() )
        {
            if( subsetPtr && subsetPtr->FontHandle() >= 0 )
                fmt::println( m_outputFile, "    {} {} 0 R", subsetPtr->ResourceName(), subsetPtr->FontHandle() );
        }
    }

    if( m_strokeFontManager )
    {
        for( PDF_STROKE_FONT_SUBSET* subsetPtr : m_strokeFontManager->AllSubsets() )
        {
            const PDF_STROKE_FONT_SUBSET& subset = *subsetPtr;

            if( subset.FontHandle() >= 0 )
                fmt::println( m_outputFile, "    {} {} 0 R", subset.ResourceName(), subset.FontHandle() );
        }
    }

    fmt::println( m_outputFile, ">>" );
    closePdfObject();

    // Named image dictionary (was allocated, now we emit it)
    startPdfObject( m_imgResDictHandle );
    fmt::println( m_outputFile, "<<\n" );

    for( const auto& [imgHandle, image] : m_imageHandles )
        fmt::print( m_outputFile, "    /Im{} {} 0 R\n", imgHandle, imgHandle );

    fmt::println( m_outputFile, ">>" );
    closePdfObject();

    // Graphics state objects.
    // For now, we have only alpha-setting graphics state objects.
    // If we we had other types of graphics state objects, we would handle them here as well.
    // We re-use the handle as the resource name: handle 42 -> '/GS42'
    {
        // First, write out all the external graphics state objects one at a time
        for( const auto& [alpha, handle] : m_alphaToExtGStateHandles )
        {
            startPdfObject( handle );
            fmt::println( m_outputFile, "<< /Type /ExtGState /ca {} /CA {} >>", encodeDoubleForPlotter( alpha ),
                          encodeDoubleForPlotter( alpha ) );
            closePdfObject();
        }

        // Now write out the external graphics state resource dictionary
        startPdfObject( m_extGStateResDictHandle );
        fmt::println( m_outputFile, "<<" );

        for( const auto& [alpha, handle] : m_alphaToExtGStateHandles )
            fmt::println( m_outputFile, "    /GS{} {} 0 R", handle, handle );

        fmt::println( m_outputFile, ">>" );
        closePdfObject();
    }

    // Emit images with optional SMask for transparency
    for( const auto& [imgHandle, image] : m_imageHandles )
    {
        // Init wxFFile so wxFFileOutputStream won't close file in dtor.
        wxFFile outputFFile( m_outputFile );

        // Image
        startPdfObject( imgHandle );
        int imgLenHandle = allocPdfObject();
        int smaskHandle = ( image.HasAlpha() || image.HasMask() ) ? allocPdfObject() : -1;

        fmt::print( m_outputFile,
                    "<<\n"
                    "/Type /XObject\n"
                    "/Subtype /Image\n"
                    "/BitsPerComponent 8\n"
                    "/ColorSpace {}\n"
                    "/Width {}\n"
                    "/Height {}\n"
                    "/Filter /FlateDecode\n"
                    "/Length {} 0 R\n", // Length is deferred
                    m_colorMode ? "/DeviceRGB" : "/DeviceGray",
                    image.GetWidth(),
                    image.GetHeight(),
                    imgLenHandle );

        if( smaskHandle != -1 )
            fmt::println( m_outputFile, "/SMask {} 0 R", smaskHandle );

        fmt::println( m_outputFile, ">>" );
        fmt::println( m_outputFile, "stream" );

        long imgStreamStart = ftell( m_outputFile );

        {
            wxFFileOutputStream ffos( outputFFile );
            wxZlibOutputStream  zos( ffos, wxZ_BEST_COMPRESSION, wxZLIB_ZLIB );
            wxDataOutputStream  dos( zos );

            WriteImageStream( image, dos, m_renderSettings->GetBackgroundColor().ToColour(),
                              m_colorMode );
        }

        long imgStreamSize = ftell( m_outputFile ) - imgStreamStart;

        fmt::print( m_outputFile, "\nendstream\n" );
        closePdfObject();

        startPdfObject( imgLenHandle );
        fmt::println( m_outputFile, "{}", imgStreamSize );
        closePdfObject();

        if( smaskHandle != -1 )
        {
            // SMask
            startPdfObject( smaskHandle );
            int smaskLenHandle = allocPdfObject();

            fmt::print( m_outputFile,
                        "<<\n"
                        "/Type /XObject\n"
                        "/Subtype /Image\n"
                        "/BitsPerComponent 8\n"
                        "/ColorSpace /DeviceGray\n"
                        "/Width {}\n"
                        "/Height {}\n"
                        "/Length {} 0 R\n"
                        "/Filter /FlateDecode\n"
                        ">>\n", // Length is deferred
                        image.GetWidth(),
                        image.GetHeight(),
                        smaskLenHandle );

            fmt::println( m_outputFile, "stream" );

            long smaskStreamStart = ftell( m_outputFile );

            {
                wxFFileOutputStream ffos( outputFFile );
                wxZlibOutputStream  zos( ffos, wxZ_BEST_COMPRESSION, wxZLIB_ZLIB );
                wxDataOutputStream  dos( zos );

                WriteImageSMaskStream( image, dos );
            }

            long smaskStreamSize = ftell( m_outputFile ) - smaskStreamStart;

            fmt::print( m_outputFile, "\nendstream\n" );
            closePdfObject();

            startPdfObject( smaskLenHandle );
            fmt::println( m_outputFile, "{}", (unsigned) smaskStreamSize );
            closePdfObject();
        }

        outputFFile.Detach(); // Don't close it
    }

    for( const auto& [ linkHandle, linkPair ] : m_hyperlinkHandles )
    {
        BOX2D    box = linkPair.first;
        wxString url = linkPair.second;

        startPdfObject( linkHandle );

        fmt::print( m_outputFile,
                    "<<\n"
                    "/Type /Annot\n"
                    "/Subtype /Link\n"
                    "/Rect [{} {} {} {}]\n"
                    "/Border [16 16 0]\n",
                    encodeDoubleForPlotter( box.GetLeft() ),
                    encodeDoubleForPlotter( box.GetBottom() ),
                    encodeDoubleForPlotter( box.GetRight() ),
                    encodeDoubleForPlotter( box.GetTop() ) );

        wxString pageNumber;
        bool     pageFound = false;

        if( EDA_TEXT::IsGotoPageHref( url, &pageNumber ) )
        {
            for( size_t ii = 0; ii < m_pageNumbers.size(); ++ii )
            {
                if( m_pageNumbers[ii] == pageNumber )
                {
                    fmt::print( m_outputFile,
                                "/Dest [{} 0 R /FitB]\n"
                                ">>\n",
                                m_pageHandles[ii] );

                    pageFound = true;
                    break;
                }
            }

            if( !pageFound )
            {
                // destination page is not being plotted, assign the NOP action to the link
                fmt::print( m_outputFile,
                            "/A << /Type /Action /S /NOP >>\n"
                            ">>\n" );
            }
        }
        else
        {
            if( m_project )
                url = ResolveUriByEnvVars( url, m_project );

            fmt::print( m_outputFile,
                        "/A << /Type /Action /S /URI /URI {} >>\n"
                        ">>\n",
                        encodeStringForPlotter( url ) );
        }

        closePdfObject();
    }

    for( const auto& [ menuHandle, menuPair ] : m_hyperlinkMenuHandles )
    {
        const BOX2D&                 box = menuPair.first;
        const std::vector<wxString>& urls = menuPair.second;
        wxString                     js = wxT( "ShM([\n" );

        for( const wxString& url : urls )
        {
            if( url.StartsWith( "!" ) )
            {
                wxString property = url.AfterFirst( '!' );

                if( property.Find( "http:" ) >= 0 )
                {
                    wxString href = property.substr( property.Find( "http:" ) );

                    if( m_project )
                        href = ResolveUriByEnvVars( href, m_project );

                    js += wxString::Format( wxT( "[\"%s\", \"%s\"],\n" ), EscapeString( property, CTX_JS_STR ),
                                            EscapeString( href, CTX_JS_STR ) );
                }
                else if( property.Find( "https:" ) >= 0 )
                {
                    wxString href = property.substr( property.Find( "https:" ) );

                    if( m_project )
                        href = ResolveUriByEnvVars( href, m_project );

                    js += wxString::Format( wxT( "[\"%s\", \"%s\"],\n" ), EscapeString( property, CTX_JS_STR ),
                                            EscapeString( href, CTX_JS_STR ) );
                }
                else if( property.Find( "file:" ) >= 0 )
                {
                    wxString href = property.substr( property.Find( "file:" ) );

                    if( m_project )
                        href = ResolveUriByEnvVars( href, m_project );

                    href = NormalizeFileUri( href );
                    wxString displayText = property.substr( 0, property.Find( "file:" ) ) + href;

                    js += wxString::Format( wxT( "[\"%s\", \"%s\"],\n" ), EscapeString( displayText, CTX_JS_STR ),
                                            EscapeString( href, CTX_JS_STR ) );
                }
                else
                {
                    // Legacy fallback
                    int      eqPos = property.Find( wxS( " = " ) );
                    wxString href;
                    bool     converted = false;

                    if( eqPos != wxNOT_FOUND )
                    {
                        href = property.Mid( eqPos + 3 );

                        if( m_project )
                            href = ResolveUriByEnvVars( href, m_project );

                        if( href.StartsWith( wxS( "/" ) ) || href.StartsWith( wxS( "${" ) )
                            || ( href.Length() >= 2 && wxIsalpha( href[0] ) && href[1] == ':' )
                            || href.StartsWith( wxS( "\\\\" ) ) )
                        {
                            if( !href.StartsWith( wxS( "/" ) ) )
                            {
                                href.Replace( wxS( "\\" ), wxS( "/" ) );

                                if( href.StartsWith( wxS( "//" ) ) )
                                    href = wxS( "file:" ) + href;
                                else
                                    href = wxS( "file:///" ) + href;
                            }
                            else
                            {
                                href = wxS( "file://" ) + href;
                            }

                            href = NormalizeFileUri( href );
                            converted = true;
                        }
                    }

                    if( converted )
                    {
                        js += wxString::Format( wxT( "[\"%s\", \"%s\"],\n" ),
                                                EscapeString( property, CTX_JS_STR ),
                                                EscapeString( href, CTX_JS_STR ) );
                    }
                    else
                    {
                        js += wxString::Format( wxT( "[\"%s\"],\n" ), EscapeString( property, CTX_JS_STR ) );
                    }
                }
            }
            else if( url.StartsWith( "#" ) )
            {
                wxString pageNumber = url.AfterFirst( '#' );

                for( size_t ii = 0; ii < m_pageNumbers.size(); ++ii )
                {
                    if( m_pageNumbers[ii] == pageNumber )
                    {
                        wxString menuText = wxString::Format( _( "Show Page %s" ), pageNumber );

                        js += wxString::Format( wxT( "[\"%s\", \"#%d\"],\n" ),
                                                EscapeString( menuText, CTX_JS_STR ),
                                                static_cast<int>( ii ) );
                        break;
                    }
                }
            }
            else
            {
                wxString href = url;

                if( m_project )
                    href = ResolveUriByEnvVars( href, m_project );

                // Convert bare file paths to file:// URIs (legacy support)
                if( !href.StartsWith( wxS( "http:" ) )
                        && !href.StartsWith( wxS( "https:" ) )
                        && !href.StartsWith( wxS( "file:" ) ) )
                {
                    if( href.StartsWith( wxS( "/" ) ) || href.StartsWith( wxS( "${" ) ) )
                    {
                        href = wxS( "file://" ) + href;
                    }
                    else if( href.Length() >= 2 && wxIsalpha( href[0] ) && href[1] == ':' )
                    {
                        href.Replace( wxS( "\\" ), wxS( "/" ) );
                        href = wxS( "file:///" ) + href;
                    }
                    else if( href.StartsWith( wxS( "\\\\" ) ) )
                    {
                        href.Replace( wxS( "\\" ), wxS( "/" ) );
                        href = wxS( "file:" ) + href;
                    }
                }

                if( href.StartsWith( wxS( "file:" ) ) )
                    href = NormalizeFileUri( href );

                if( href.StartsWith( wxS( "http:" ) )
                        || href.StartsWith( wxS( "https:" ) )
                        || href.StartsWith( wxS( "file:" ) ) )
                {
                    wxString menuText = wxString::Format( _( "Open %s" ), href );

                    js += wxString::Format( wxT( "[\"%s\", \"%s\"],\n" ),
                                            EscapeString( menuText, CTX_JS_STR ),
                                            EscapeString( href, CTX_JS_STR ) );
                }
            }
        }

        js += wxT( "]);" );

        startPdfObject( menuHandle );

        fmt::print( m_outputFile,
                    "<<\n"
                    "/Type /Annot\n"
                    "/Subtype /Link\n"
                    "/Rect [{} {} {} {}]\n"
                    "/Border [16 16 0]\n",
                    encodeDoubleForPlotter( box.GetLeft() ),
                    encodeDoubleForPlotter( box.GetBottom() ),
                    encodeDoubleForPlotter( box.GetRight() ),
                    encodeDoubleForPlotter( box.GetTop() ) );

        fmt::print( m_outputFile,
                 "/A << /Type /Action /S /JavaScript /JS {} >>\n"
                 ">>\n",
                 encodeStringForPlotter( js ) );

        closePdfObject();
    }

    {
        startPdfObject( m_jsNamesHandle );

        wxString js = R"JS(
function ShM(aEntries) {
    var aParams = [];
    for (var i = 0; i < aEntries.length; ++i) {
        aParams.push({
            cName: aEntries[i][0],
            cReturn: aEntries[i].length > 1 ? aEntries[i][1] : ''
        })
    }

    var cChoice = app.popUpMenuEx.apply(app, aParams);
    if (cChoice == null || cChoice == '') return;

    if (cChoice.substring(0, 1) == '#') {
        this.pageNum = parseInt(cChoice.slice(1));
        return;
    }

    // Fallback: some viewers return cName instead of cReturn
    var url = cChoice;
    if (url.substring(0, 4) != 'http' && url.substring(0, 4) != 'file') {
        var idx = url.indexOf('http');
        if (idx < 0) idx = url.indexOf('file:');
        if (idx >= 0) url = url.substring(idx);
        else return;
    }

    if (url.substring(0, 8) == 'file:///') app.openDoc(url.substring(7));
    else if (url.substring(0, 7) == 'file://') app.openDoc('//' + url.substring(7));
    else app.launchURL(url);
}
)JS";

        fmt::print( m_outputFile,
                    "<< /JavaScript\n"
                    " << /Names\n"
                    "    [ (JSInit) << /Type /Action /S /JavaScript /JS {} >> ]\n"
                    " >>\n"
                    ">>\n",
                    encodeStringForPlotter( js ) );

        closePdfObject();
    }
}


bool PDF_PLOTTER::EndPlot()
{
    // We can end up here if there was nothing to plot
    if( !m_outputFile )
        return false;

    // Close the current page (often the only one)
    ClosePage();

    if( !m_3dExportMode )
        endPlotEmitResources();

    /* The page tree: it's a B-tree but luckily we only have few pages!
       So we use just an array... The handle was allocated at the beginning,
       now we instantiate the corresponding object */
    startPdfObject( m_pageTreeHandle );
    fmt::print( m_outputFile,
                "<<\n"
                "/Type /Pages\n"
                "/Kids [\n" );

    for( unsigned i = 0; i < m_pageHandles.size(); i++ )
        fmt::println( m_outputFile, "{} 0 R", m_pageHandles[i] );

    fmt::print( m_outputFile,
                "]\n"
                "/Count {}\n"
                ">>\n", m_pageHandles.size() );
    closePdfObject();

    int         infoDictHandle = startPdfObject();

    std::time_t time = std::time( nullptr );
    std::tm tm{};
#if defined( _WIN32 ) || defined( _MSC_VER )
    localtime_s( &tm, &time );
#else
    localtime_r( &time, &tm );
#endif
    std::string dt = fmt::format( "D:{:%Y:%m:%d:%H:%M:%S}", tm );

    if( m_title.IsEmpty() )
    {
        // Windows uses '\' and other platforms use '/' as separator
        m_title = m_filename.AfterLast( '\\' );
        m_title = m_title.AfterLast( '/' );
    }

    fmt::print( m_outputFile,
                "<<\n"
                "/Producer (KiCad PDF)\n"
                "/CreationDate ({})\n"
                "/Creator {}\n"
                "/Title {}\n"
                "/Author {}\n"
                "/Subject {}\n",
                dt,
                encodeStringForPlotter( m_creator ),
                encodeStringForPlotter( m_title ),
                encodeStringForPlotter( m_author ),
                encodeStringForPlotter( m_subject ) );

    fmt::println( m_outputFile, ">>" );
    closePdfObject();

    // Let's dump in the outline
    int outlineHandle = -1;

    if( !m_3dExportMode )
        outlineHandle = emitOutline();

    // The catalog, at last
    int catalogHandle = startPdfObject();

    if( outlineHandle > 0 )
    {
        fmt::println( m_outputFile,
                      "<<\n"
                      "/Type /Catalog\n"
                      "/Pages {} 0 R\n"
                      "/Version /1.5\n"
                      "/PageMode /UseOutlines\n"
                      "/Outlines {} 0 R\n"
                      "/Names {} 0 R\n"
                      "/PageLayout /SinglePage\n"
                      ">>",
                      m_pageTreeHandle,
                      outlineHandle,
                      m_jsNamesHandle );
    }
    else
    {
        fmt::println( m_outputFile,
                      "<<\n"
                      "/Type /Catalog\n"
                      "/Pages {} 0 R\n"
                      "/Version /1.5\n"
                      "/PageMode /UseNone\n"
                      "/PageLayout /SinglePage\n"
                      ">>",
                      m_pageTreeHandle );
    }

    closePdfObject();

    /* Emit the xref table (format is crucial to the byte, each entry must
       be 20 bytes long, and object zero must be done in that way). Also
       the offset must be kept along for the trailer */
    long xref_start = ftell( m_outputFile );
    const std::vector<long>& xrefEntries = m_xrefTable.Entries();

    fmt::print( m_outputFile,
                "xref\n"
                "0 {}\n"
                "0000000000 65535 f \n",
                xrefEntries.size() );

    for( unsigned i = 1; i < xrefEntries.size(); i++ )
        fmt::print( m_outputFile, "{:010d} 00000 n \n", xrefEntries[i] );

    // Done the xref, go for the trailer
    fmt::print( m_outputFile,
                "trailer\n"
                "<< /Size {} /Root {} 0 R /Info {} 0 R >>\n"
                "startxref\n"
                "{}\n" // The offset we saved before
                "%%EOF\n",
                xrefEntries.size(),
                catalogHandle,
                infoDictHandle,
                xref_start );

    fclose( m_outputFile );
    m_outputFile = nullptr;

    return true;
}


void PDF_PLOTTER::Text( const VECTOR2I& aPos, const COLOR4D& aColor, const wxString& aText, const EDA_ANGLE& aOrient,
                        const VECTOR2I& aSize, enum GR_TEXT_H_ALIGN_T aH_justify, enum GR_TEXT_V_ALIGN_T aV_justify,
                        int aWidth, bool aItalic, bool aBold, bool aMultilineAllowed, KIFONT::FONT* aFont,
                        const KIFONT::METRICS& aFontMetrics, void* aData )
{
    // PDF files do not like 0 sized texts which create broken files.
    if( aSize.x == 0 || aSize.y == 0 )
        return;

    if( m_textAsPaths )
    {
        PLOTTER::Text( aPos, aColor, aText, aOrient, aSize, aH_justify, aV_justify, aWidth, aItalic, aBold,
                       aMultilineAllowed, aFont, aFontMetrics, aData );
        return;
    }

    wxString text( aText );

    if( text.Contains( wxS( "@{" ) ) )
    {
        EXPRESSION_EVALUATOR evaluator;
        text = evaluator.Evaluate( text );
    }

    if( !aFont )
        aFont = KIFONT::FONT::GetFont( m_renderSettings->GetDefaultFont() );

    if( aFont->IsOutline() )
    {
        KIFONT::OUTLINE_FONT*                      outlineFont = static_cast<KIFONT::OUTLINE_FONT*>( aFont );
        KIFONT::OUTLINE_FONT::EMBEDDING_PERMISSION permission = outlineFont->GetEmbeddingPermission();

        if( permission != KIFONT::OUTLINE_FONT::EMBEDDING_PERMISSION::INSTALLABLE
                    && permission != KIFONT::OUTLINE_FONT::EMBEDDING_PERMISSION::EDITABLE )
        {
            // If we're not allowed to embed the fonts, then the PDF text plotting code won't work.  In that
            // case we have to fall back to the standard text plotting (using a CALLBACK_GAL), and render
            // phantom text (which will be searchable) behind the stroke font.  This is a long way from ideal,
            // but it is what it is.
            int render_mode = 3;    // invisible

            VECTOR2I pos( aPos );
            const char *fontname = aItalic ? ( aBold ? "/KicadFontBI" : "/KicadFontI" )
                                           : ( aBold ? "/KicadFontB"  : "/KicadFont"  );

            m_usedBase14Fonts = true;

            // Compute the copious transformation parameters of the Current Transform Matrix
            double ctm_a, ctm_b, ctm_c, ctm_d, ctm_e, ctm_f;
            double wideningFactor, heightFactor;

            VECTOR2I t_size( std::abs( aSize.x ), std::abs( aSize.y ) );
            bool     textMirrored = aSize.x < 0;

            computeTextParameters( aPos, text, aOrient, t_size, textMirrored, aH_justify, aV_justify, aWidth,
                                   aItalic, aBold, &wideningFactor, &ctm_a, &ctm_b, &ctm_c, &ctm_d, &ctm_e, &ctm_f,
                                   &heightFactor );

            SetColor( aColor );
            SetCurrentLineWidth( aWidth, aData );

            wxStringTokenizer str_tok( text, " ", wxTOKEN_RET_DELIMS );

            VECTOR2I full_box( aFont->StringBoundaryLimits( text, t_size, aWidth, aBold, aItalic, aFontMetrics ) );

            if( textMirrored )
                full_box.x *= -1;

            VECTOR2I box_x( full_box.x, 0 );
            VECTOR2I box_y( 0, full_box.y );

            RotatePoint( box_x, aOrient );
            RotatePoint( box_y, aOrient );

            if( aH_justify == GR_TEXT_H_ALIGN_CENTER )
                pos -= box_x / 2;
            else if( aH_justify == GR_TEXT_H_ALIGN_RIGHT )
                pos -= box_x;

            if( aV_justify == GR_TEXT_V_ALIGN_CENTER )
                pos += box_y / 2;
            else if( aV_justify == GR_TEXT_V_ALIGN_TOP )
                pos += box_y;

            while( str_tok.HasMoreTokens() )
            {
                wxString word = str_tok.GetNextToken();

                computeTextParameters( pos, word, aOrient, t_size, textMirrored, GR_TEXT_H_ALIGN_LEFT,
                                       GR_TEXT_V_ALIGN_BOTTOM, aWidth, aItalic, aBold, &wideningFactor,
                                       &ctm_a, &ctm_b, &ctm_c, &ctm_d, &ctm_e, &ctm_f, &heightFactor );

                // Extract the changed width and rotate by the orientation to get the offset for the
                // next word
                VECTOR2I bbox( aFont->StringBoundaryLimits( word, t_size, aWidth, aBold, aItalic, aFontMetrics ).x, 0 );

                if( textMirrored )
                    bbox.x *= -1;

                RotatePoint( bbox, aOrient );
                pos += bbox;

                // Don't try to output a blank string
                if( word.Trim( false ).Trim( true ).empty() )
                    continue;

                /* We use the full CTM instead of the text matrix because the same
                   coordinate system will be used for the overlining. Also the %f
                   for the trig part of the matrix to avoid %g going in exponential
                   format (which is not supported) */
                fmt::print( m_workFile, "q {:f} {:f} {:f} {:f} {:f} {:f} cm BT {} {:g} Tf {} Tr {:g} Tz ",
                            ctm_a, ctm_b, ctm_c, ctm_d, ctm_e, ctm_f,
                            fontname,
                            heightFactor,
                            render_mode,
                            wideningFactor * 100 );

                std::string txt_pdf = encodeStringForPlotter( word );
                fmt::println( m_workFile, "{} Tj ET", txt_pdf );
                // Restore the CTM
                fmt::println( m_workFile, "Q" );
            }

            // Plot the text
            PLOTTER::Text( aPos, aColor, text, aOrient, aSize, aH_justify, aV_justify, aWidth, aItalic,
                           aBold, aMultilineAllowed, aFont, aFontMetrics, aData );

            return;
        }
    }

    SetColor( aColor );
    SetCurrentLineWidth( aWidth, aData );

    VECTOR2I t_size( std::abs( aSize.x ), std::abs( aSize.y ) );
    bool     textMirrored = aSize.x < 0;

    if( aWidth == 0 && aBold )
        aWidth = GetPenSizeForBold( std::min( t_size.x, t_size.y ) );

    if( aWidth < 0 )
        aWidth = -aWidth;

    if( !aFont )
        aFont = KIFONT::FONT::GetFont( m_renderSettings->GetDefaultFont() );

    auto computeAlignedStartPos =
            [&]()
            {
                VECTOR2I startPos( aPos );

                if( aFont->IsStroke() )
                {
                    TEXT_ATTRIBUTES alignAttrs;
                    alignAttrs.m_Size = t_size;
                    alignAttrs.m_StrokeWidth = aWidth;
                    alignAttrs.m_Halign = aH_justify;
                    alignAttrs.m_Valign = aV_justify;
                    alignAttrs.m_Bold = aBold;
                    alignAttrs.m_Italic = aItalic;

                    // getLinePositions returns anchor + offset; use (0,0) to get the offset alone.
                    VECTOR2I drawOffset = aFont->GetAlignedDrawPosition( text, VECTOR2I( 0, 0 ), alignAttrs,
                                                                         aFontMetrics );

                    // GAL mirrors about the text anchor (GetDrawPos), after placing the unmirrored
                    // cursor.  Negating the X offset before rotation makes the Type3 Tz=-100 origin
                    // land on the mirrored start so ink sits on the correct side of the anchor.
                    if( textMirrored )
                        drawOffset.x = -drawOffset.x;

                    RotatePoint( drawOffset, aOrient );
                    startPos = aPos + drawOffset;
                }
                else
                {
                    VECTOR2I full_box( aFont->StringBoundaryLimits( text, t_size, aWidth, aBold, aItalic,
                                                                    aFontMetrics ) );

                    if( textMirrored )
                        full_box.x *= -1;

                    VECTOR2I box_x( full_box.x, 0 );
                    VECTOR2I box_y( 0, full_box.y );

                    RotatePoint( box_x, aOrient );
                    RotatePoint( box_y, aOrient );

                    if( aH_justify == GR_TEXT_H_ALIGN_CENTER )
                        startPos -= box_x / 2;
                    else if( aH_justify == GR_TEXT_H_ALIGN_RIGHT )
                        startPos -= box_x;

                    if( aV_justify == GR_TEXT_V_ALIGN_CENTER )
                        startPos += box_y / 2;
                    else if( aV_justify == GR_TEXT_V_ALIGN_TOP )
                        startPos += box_y;
                }

                return startPos;
            };

    // Parse the text for markup
    // IMPORTANT: Use explicit UTF-8 encoding. wxString::ToStdString() is locale-dependent
    // and under C/POSIX locale can drop or mangle non-ASCII, leading to missing CMaps.
    // The markup parser expects UTF-8 bytes.
    UTF8 utf8Text( text );
    MARKUP::MARKUP_PARSER markupParser( utf8Text.substr() );
    std::unique_ptr<MARKUP::NODE> markupTree( markupParser.Parse() );

    if( !markupTree )
    {
        wxLogTrace( tracePdfPlotter, "PDF_PLOTTER::Text: Markup parsing failed, falling back to plain text." );
        // Fallback to simple text rendering if parsing fails
        wxStringTokenizer str_tok( text, " ", wxTOKEN_RET_DELIMS );
        VECTOR2I pos = computeAlignedStartPos();

        while( str_tok.HasMoreTokens() )
        {
            wxString word = str_tok.GetNextToken();
            pos = renderWord( word, pos, t_size, aOrient, textMirrored, aWidth, aBold, aItalic, aFont,
                              aFontMetrics, aV_justify, 0 );
        }
        return;
    }

    VECTOR2I pos = computeAlignedStartPos();

    // Render markup tree
    std::vector<OVERBAR_INFO> overbars;
    renderMarkupNode( markupTree.get(), pos, t_size, aOrient, textMirrored, aWidth, aBold, aItalic, aFont,
                      aFontMetrics, aV_justify, 0, overbars );

    // Draw any overbars that were accumulated
    drawOverbars( overbars, aOrient, aFontMetrics );
}


VECTOR2I PDF_PLOTTER::renderWord( const wxString& aWord, const VECTOR2I& aPosition, const VECTOR2I& aSize,
                                  const EDA_ANGLE& aOrient, bool aTextMirrored, int aWidth, bool aBold, bool aItalic,
                                  KIFONT::FONT* aFont, const KIFONT::METRICS& aFontMetrics,
                                  enum GR_TEXT_V_ALIGN_T aV_justify, TEXT_STYLE_FLAGS aTextStyle )
{
    if( wxGetEnv( "KICAD_DEBUG_SYN_STYLE", nullptr ) )
    {
        int styleFlags = 0;

        if( aFont->IsOutline() )
        {
            if( const FT_Face& face = static_cast<KIFONT::OUTLINE_FONT*>( aFont )->GetFace() )
                styleFlags = (int) face->style_flags;
        }

        wxLogTrace( tracePdfPlotter, "renderWord enter word='%s' bold=%d italic=%d textStyle=%u styleFlags=%d",
                    TO_UTF8( aWord ), (int) aBold, (int) aItalic, (unsigned) aTextStyle, styleFlags );
    }

    // Don't try to output a blank string, but handle space characters for word separation
    if( aWord.empty() )
        return aPosition;

    // Compute the per-word cursor advance via the font's own glyph metrics so the gap between
    // words matches what the PDF Tj operator further down will produce.  StringBoundaryLimits
    // would inflate the stroke-font bbox by 3*thickness, opening spurious whitespace between
    // words (issue #24419).
    //
    // Only BOLD/ITALIC from the caller are forwarded; SUPERSCRIPT/SUBSCRIPT in aTextStyle have
    // already been baked into aSize by renderMarkupNode, and Tj renders with that reduced Tf
    // size, so GetTextAsGlyphs must not apply the SUPER_SUB_SIZE_MULTIPLIER a second time.
    TEXT_STYLE_FLAGS metricsStyle = 0;

    if( aBold )
        metricsStyle |= TEXT_STYLE::BOLD;

    if( aItalic )
        metricsStyle |= TEXT_STYLE::ITALIC;

    auto cursorAdvanceX =
            [&]( const wxString& aText )
            {
                return aFont->GetTextAsGlyphs( nullptr, nullptr, aText, aSize, VECTOR2I(), ANGLE_0,
                                               false, VECTOR2I(), metricsStyle ).x;
            };

    // If the word is just a space character, advance position by space width and continue
    if( aWord == wxT( " " ) )
    {
        VECTOR2I spaceBox( cursorAdvanceX( wxT( " " ) ), 0 );

        if( aTextMirrored )
            spaceBox.x *= -1;

        VECTOR2I rotatedSpaceBox = spaceBox;
        RotatePoint( rotatedSpaceBox, aOrient );
        return aPosition + rotatedSpaceBox;
    }

    // Tabs are layout only.  Plot visible runs at font layout positions.
    if( aWord.Contains( wxT( '\t' ) ) )
    {
        auto positionedAdvance =
                [&]( const wxString& aText )
                {
                    VECTOR2I advance( cursorAdvanceX( aText ), 0 );

                    if( aTextMirrored )
                        advance.x *= -1;

                    RotatePoint( advance, aOrient );
                    return advance;
                };

        wxString prefix;
        wxString segment;

        auto flushSegment =
                [&]()
                {
                    if( !segment.IsEmpty() )
                    {
                        renderWord( segment, aPosition + positionedAdvance( prefix ), aSize, aOrient, aTextMirrored,
                                    aWidth, aBold, aItalic, aFont, aFontMetrics, aV_justify, aTextStyle );
                        prefix += segment;
                        segment.clear();
                    }
                };

        for( wxUniChar c : aWord )
        {
            if( c == '\t' )
            {
                flushSegment();
                prefix += c;
            }
            else
            {
                segment += c;
            }
        }

        flushSegment();

        return aPosition + positionedAdvance( aWord );
    }

    VECTOR2I inkPos( aPosition );

    if( aTextStyle & ( TEXT_STYLE::SUPERSCRIPT | TEXT_STYLE::SUBSCRIPT ) )
    {
        VECTOR2I offset( 0, KiROUND( aSize.y * aFont->GetSuperSubBaselineOffset( aTextStyle ) ) );

        RotatePoint( offset, aOrient );
        inkPos += offset;
    }

    // Compute transformation parameters for this word
    double ctm_a, ctm_b, ctm_c, ctm_d, ctm_e, ctm_f;
    double wideningFactor, heightFactor;

    computeTextParameters( inkPos, aWord, aOrient, aSize, aTextMirrored, GR_TEXT_H_ALIGN_LEFT, GR_TEXT_V_ALIGN_BOTTOM,
                           aWidth, aItalic, aBold, &wideningFactor, &ctm_a, &ctm_b, &ctm_c, &ctm_d, &ctm_e, &ctm_f,
                           &heightFactor );

    VECTOR2I bbox( cursorAdvanceX( aWord ), 0 );

    if( aTextMirrored )
        bbox.x *= -1;

    RotatePoint( bbox, aOrient );
    VECTOR2I nextPos = aPosition + bbox;

    // Render the word using existing outline font logic
    if( aFont->IsOutline() )
    {
        std::vector<PDF_OUTLINE_FONT_RUN> outlineRuns;

        if( m_outlineFontManager )
        {
            m_outlineFontManager->EncodeString( aWord, static_cast<KIFONT::OUTLINE_FONT*>( aFont ),
                                                ( aItalic || ( aTextStyle & TEXT_STYLE::ITALIC ) ),
                                                ( aBold || ( aTextStyle & TEXT_STYLE::BOLD ) ),
                                                &outlineRuns );
        }

        if( !outlineRuns.empty() )
        {
            // Apply baseline adjustment (keeping existing logic)
            double baseline_factor = 0.17;
            double alignment_multiplier = 1.0;

            if( aV_justify == GR_TEXT_V_ALIGN_CENTER )
                alignment_multiplier = 2.0;
            else if( aV_justify == GR_TEXT_V_ALIGN_TOP )
                alignment_multiplier = 4.0;

            VECTOR2D font_size_dev = userToDeviceSize( aSize );
            double   lineHeight = font_size_dev.y;

            if( aTextStyle & ( TEXT_STYLE::SUPERSCRIPT | TEXT_STYLE::SUBSCRIPT ) )
                lineHeight /= aFont->GetSuperSubSizeMultiplier();

            double baseline_adjustment = lineHeight * baseline_factor * alignment_multiplier;

            double adjusted_ctm_e = ctm_e;
            double adjusted_ctm_f = ctm_f;

            double angle_rad = aOrient.AsRadians();
            double cos_angle = cos( angle_rad );
            double sin_angle = sin( angle_rad );

            adjusted_ctm_e = ctm_e - baseline_adjustment * sin_angle;
            adjusted_ctm_f = ctm_f + baseline_adjustment * cos_angle;

            double adj_c = ctm_c;
            double adj_d = ctm_d;

            // Synthetic italic (shear) for outline font if requested but font not intrinsically italic
            bool syntheticItalicApplied = false;
            double appliedTilt = 0.0;
            double syn_c = adj_c;
            double syn_d = adj_d;
            double syn_a = ctm_a;
            double syn_b = ctm_b;
            bool wantItalic = ( aItalic || ( aTextStyle & TEXT_STYLE::ITALIC ) );

            if( std::getenv( "KICAD_FORCE_SYN_ITALIC" ) )
                wantItalic = true; // debug: ensure path triggers when forcing synthetic italic

            bool wantBold   = ( aBold || ( aTextStyle & TEXT_STYLE::BOLD ) );
            bool fontIsItalic = aFont->IsItalic();
            bool fontIsBold   = aFont->IsBold();
            bool fontIsFakeItalic = static_cast<KIFONT::OUTLINE_FONT*>( aFont )->IsFakeItalic();
            bool fontIsFakeBold   = static_cast<KIFONT::OUTLINE_FONT*>( aFont )->IsFakeBold();

            // Environment overrides for testing synthetic italics:
            //   KICAD_FORCE_SYN_ITALIC=1 forces synthetic shear even if font has italic face
            //   KICAD_SYN_ITALIC_TILT=<float degrees or tangent?>: if value contains 'deg' treat as degrees,
            //   otherwise treat as raw tilt factor (x += tilt*y)
            bool forceSynItalic = false;
            double overrideTilt = 0.0;

            if( const char* envForce = std::getenv( "KICAD_FORCE_SYN_ITALIC" ) )
            {
                if( *envForce != '\0' && *envForce != '0' )
                    forceSynItalic = true;
            }

            if( const char* envTilt = std::getenv( "KICAD_SYN_ITALIC_TILT" ) )
            {
                std::string tiltStr( envTilt );

                try
                {
                    if( tiltStr.find( "deg" ) != std::string::npos )
                    {
                        double deg = std::stod( tiltStr );
                        overrideTilt = tan( deg * M_PI / 180.0 );
                    }
                    else
                    {
                        overrideTilt = std::stod( tiltStr );
                    }
                }
                catch( ... )
                {
                    overrideTilt = 0.0; // ignore malformed
                }
            }

            // Trace after we know style flags
            wxLogTrace( tracePdfPlotter, "Outline path word='%s' runs=%zu wantItalic=%d fontIsItalic=%d "
                                         "fontIsFakeItalic=%d wantBold=%d fontIsBold=%d fontIsFakeBold=%d forceSyn=%d",
                        TO_UTF8( aWord ), outlineRuns.size(), (int) wantItalic, (int) fontIsItalic,
                        (int) fontIsFakeItalic, (int) wantBold, (int) fontIsBold, (int) fontIsFakeBold,
                        (int) forceSynItalic );

            // Apply synthetic italic if:
            //  - Italic requested AND outline font
            //  - And either forceSynItalic env var set OR there is no REAL italic face.
            //    (A fake italic flag from fontconfig substitution should NOT block synthetic shear.)
            bool realItalicFace = fontIsItalic && !fontIsFakeItalic;

            if( wantItalic && ( forceSynItalic || !realItalicFace ) )
            {
                // We want to apply a horizontal shear so that x' = x + tilt * y in the glyph's
                // local coordinate system BEFORE rotation.  The existing text matrix columns are:
                //   first column  = (a, b)^T  -> x-axis direction & scale
                //   second column = (c, d)^T  -> y-axis direction & scale
                // Prepending a shear matrix S = [[1 tilt][0 1]] (i.e. T' = T * S is WRONG here).
                // We need to LEFT-multiply: T' = R * S where R is the original rotation/scale.
                // Left multiplication keeps first column unchanged and adds (tilt * firstColumn)
                // to the second column: (c', d') = (c + tilt * a, d + tilt * b).
                // This produces a right-leaning italic for positive tilt.
                double tilt = ( overrideTilt != 0.0 ) ? overrideTilt : ITALIC_TILT;

                if( wideningFactor < 0 )       // mirrored text should mirror the shear
                    tilt = -tilt;

                syn_c = adj_c + tilt * syn_a;
                syn_d = adj_d + tilt * syn_b;
                appliedTilt = tilt;
                syntheticItalicApplied = true;

                wxLogTrace( tracePdfPlotter, "Synthetic italic shear applied: tilt=%f a=%f b=%f c->%f d->%f",
                            tilt, syn_a, syn_b, syn_c, syn_d );
            }

            if( wantBold && !fontIsBold )
            {
                // Slight horizontal widening to simulate bold (~3%)
                syn_a *= 1.03;
                syn_b *= 1.03;
            }

            if( syntheticItalicApplied )
            {
                // PDF comment to allow manual inspection in the output stream
                fmt::print( m_workFile, "% syn-italic tilt={} a={} b={} c={} d={}\n",
                            appliedTilt, syn_a, syn_b, syn_c, syn_d );
            }

            fmt::print( m_workFile, "q {:f} {:f} {:f} {:f} {:f} {:f} cm BT {} Tr {} Tz ",
                        syn_a, syn_b, syn_c, syn_d, adjusted_ctm_e, adjusted_ctm_f,
                        0, // render_mode
                        encodeDoubleForPlotter( wideningFactor * 100 ) );

            for( const PDF_OUTLINE_FONT_RUN& run : outlineRuns )
            {
                fmt::print( m_workFile, "{} {} Tf <",
                            run.m_subset->ResourceName(),
                            encodeDoubleForPlotter( heightFactor ) );

                for( const PDF_OUTLINE_FONT_GLYPH& glyph : run.m_glyphs )
                {
                    fmt::print( m_workFile, "{:02X}{:02X}",
                                static_cast<unsigned char>( ( glyph.cid >> 8 ) & 0xFF ),
                                static_cast<unsigned char>( glyph.cid & 0xFF ) );
                }

                fmt::print( m_workFile, "> Tj " );
            }

            fmt::println( m_workFile, "ET" );
            fmt::println( m_workFile, "Q" );
        }
    }
    else
    {
        // Handle stroke fonts
        if( !m_strokeFontManager )
            return nextPos;

        wxLogTrace( tracePdfPlotter, "Stroke path word='%s' wantItalic=%d aItalic=%d aBold=%d",
                    TO_UTF8( aWord ), (int) ( aItalic || ( aTextStyle & TEXT_STYLE::ITALIC ) ),
                    (int) aItalic, (int) aBold );

        std::vector<PDF_STROKE_FONT_RUN> runs;
        m_strokeFontManager->EncodeString( aWord, &runs, aWidth, aSize.x, aSize.y, aBold, aItalic );

        if( !runs.empty() )
        {
            VECTOR2D dev_size = userToDeviceSize( aSize );
            double fontSize = dev_size.y;

            double adj_c = ctm_c;
            double adj_d = ctm_d;

            if( aItalic )
            {
                double tilt = -ITALIC_TILT;

                if( wideningFactor < 0 )
                    tilt = -tilt;

                adj_c -= ctm_a * tilt;
                adj_d -= ctm_b * tilt;
            }

            // Cancel m_PDFStrokeFontXOffset / m_PDFStrokeFontYOffset baked into Type3 charprocs.
            // Horizontal/vertical anchors are already GAL-aligned in PDF_PLOTTER::Text().
            // X offset is stored in aspect-scaled glyph X units, so cancel with device width.
            // When Tz mirrors (wideningFactor < 0), glyph X is flipped, so cancel the other way.
            const double xOffsetEm = ADVANCED_CFG::GetCfg().m_PDFStrokeFontXOffset;
            const double yOffsetEm = ADVANCED_CFG::GetCfg().m_PDFStrokeFontYOffset;
            const double xCancelDev = xOffsetEm * dev_size.x;
            const double yCancelDev = yOffsetEm * dev_size.y;
            const double xSign = ( wideningFactor < 0 ) ? -1.0 : 1.0;

            const double adj_ctm_e = ctm_e - yCancelDev * adj_c - xSign * xCancelDev * ctm_a;
            const double adj_ctm_f = ctm_f - yCancelDev * adj_d - xSign * xCancelDev * ctm_b;

            // Aspect ratio is baked into the Type3 glyph charprocs; Tz only mirrors when needed.
            const double tzFactor = wideningFactor < 0 ? -100.0 : 100.0;

            fmt::print( m_workFile, "q {:f} {:f} {:f} {:f} {:f} {:f} cm BT {} Tr {} Tz ",
                        ctm_a, ctm_b, adj_c, adj_d, adj_ctm_e, adj_ctm_f,
                        0, // render_mode
                        encodeDoubleForPlotter( tzFactor ) );

            for( const PDF_STROKE_FONT_RUN& run : runs )
            {
                fmt::print( m_workFile, "{} {} Tf {} Tj ",
                            run.m_subset->ResourceName(),
                            encodeDoubleForPlotter( fontSize ),
                            encodeByteString( run.m_bytes ) );
            }

            fmt::println( m_workFile, "ET" );
            fmt::println( m_workFile, "Q" );
        }
    }

    return nextPos;
}


VECTOR2I PDF_PLOTTER::renderMarkupNode( const MARKUP::NODE* aNode, const VECTOR2I& aPosition,
                                         const VECTOR2I& aBaseSize, const EDA_ANGLE& aOrient,
                                         bool aTextMirrored, int aWidth, bool aBaseBold, bool aBaseItalic,
                                         KIFONT::FONT* aFont, const KIFONT::METRICS& aFontMetrics,
                                         enum GR_TEXT_V_ALIGN_T aV_justify, TEXT_STYLE_FLAGS aTextStyle,
                                         std::vector<OVERBAR_INFO>& aOverbars )
{
    VECTOR2I nextPosition = aPosition;

    if( !aNode )
        return nextPosition;

    TEXT_STYLE_FLAGS currentStyle = aTextStyle;
    VECTOR2I currentSize = aBaseSize;
    bool drawOverbar = false;

    // Handle markup node types
    if( !aNode->is_root() )
    {
        if( aNode->isSubscript() || aNode->isSuperscript() )
        {
            currentStyle |= aNode->isSubscript() ? TEXT_STYLE::SUBSCRIPT : TEXT_STYLE::SUPERSCRIPT;

            double scale = aFont->GetSuperSubSizeMultiplier();

            currentSize = VECTOR2I( KiROUND( aBaseSize.x * scale ), KiROUND( aBaseSize.y * scale ) );
        }

        if( aNode->isOverbar() )
        {
            drawOverbar = true;
            // Overbar doesn't change font size, just adds decoration
        }

        // Render content of this node if it has text
        if( aNode->has_content() )
        {
            wxString nodeText = aNode->asWxString();

            // Process text content (simplified version of the main text processing)
            wxStringTokenizer str_tok( nodeText, " ", wxTOKEN_RET_DELIMS );

            while( str_tok.HasMoreTokens() )
            {
                wxString word = str_tok.GetNextToken();
                nextPosition = renderWord( word, nextPosition, currentSize, aOrient, aTextMirrored, aWidth,
                                           aBaseBold || (currentStyle & TEXT_STYLE::BOLD),
                                           aBaseItalic || (currentStyle & TEXT_STYLE::ITALIC),
                                           aFont, aFontMetrics, aV_justify, currentStyle );
            }
        }
    }

    // Process child nodes recursively
    for( const std::unique_ptr<MARKUP::NODE>& child : aNode->children )
    {
        VECTOR2I startPos = nextPosition;

        nextPosition = renderMarkupNode( child.get(), nextPosition, currentSize, aOrient, aTextMirrored, aWidth,
                                         aBaseBold, aBaseItalic, aFont, aFontMetrics, aV_justify, currentStyle,
                                         aOverbars );

        // Store overbar info for later rendering
        if( drawOverbar )
        {
            VECTOR2I endPos = nextPosition;
            aOverbars.push_back( { startPos, endPos, currentSize, aFont->IsOutline(), aV_justify } );
        }
    }

    return nextPosition;
}


void PDF_PLOTTER::drawOverbars( const std::vector<OVERBAR_INFO>& aOverbars, const EDA_ANGLE& aOrient,
                                const KIFONT::METRICS& aFontMetrics )
{
    for( const OVERBAR_INFO& overbar : aOverbars )
    {
        // Baseline direction (vector from start to end). If zero length, derive from orientation.
        VECTOR2D dir( overbar.endPos.x - overbar.startPos.x, overbar.endPos.y - overbar.startPos.y );

        double len = hypot( dir.x, dir.y );

        if( len <= 1e-6 )
        {
            // Fallback: derive direction from orientation angle
            double ang = aOrient.AsRadians();
            dir.x = cos( ang );
            dir.y = sin( ang );
            len = 1.0;
        }

        dir.x /= len;
        dir.y /= len;

        // Perpendicular (rotate dir 90° CCW). Upward in text space so overbar sits above baseline.
        VECTOR2D nrm( -dir.y, dir.x );

        // Base vertical offset distance in device units (baseline -> default overbar position)
        double barOffset = aFontMetrics.GetOverbarVerticalPosition( overbar.fontSize.y );

        // Adjust further for outline fonts
        if( overbar.isOutline )
            barOffset += overbar.fontSize.y * 0.25; // extra raise for outline font

        // Mirror the text vertical alignment adjustments used for baseline shifting.
        // Earlier logic scales baseline adjustment: CENTER ~2x, TOP ~4x. We apply proportional
        // extra raise so that overbars track visually with perceived baseline shift.
        double alignMult = 1.0;

        switch( overbar.vAlign )
        {
        case GR_TEXT_V_ALIGN_CENTER: alignMult = overbar.isOutline ? 2.0 : 1.0; break;
        case GR_TEXT_V_ALIGN_TOP:    alignMult = overbar.isOutline ? 4.0 : 1.0; break;
        default:                     alignMult = 1.0;                           break; // bottom
        }

        if( alignMult > 1.0 )
        {
            // Scale only the baseline component (approx 17% of height, matching earlier baseline_factor)
            double baseline_factor = 0.17;
            barOffset += ( alignMult - 1.0 ) * ( baseline_factor * overbar.fontSize.y );
        }

        // Trim to avoid rounded cap extension (assumes stroke caps); proportion of font width.
        double barTrim = overbar.fontSize.x * 0.1;

        // Apply trim along baseline direction and offset along normal
        VECTOR2D startPt( overbar.startPos.x, overbar.startPos.y );
        VECTOR2D endPt( overbar.endPos.x, overbar.endPos.y );

        // Both endpoints should share identical vertical (normal) offset above baseline.
        // Use a single offset vector offVec = -barOffset * nrm (negative because nrm points 'up').
        VECTOR2D offVec( -barOffset * nrm.x, -barOffset * nrm.y );

        startPt.x += dir.x * barTrim + offVec.x;
        startPt.y += dir.y * barTrim + offVec.y;
        endPt.x -= dir.x * barTrim - offVec.x; // subtract trim, then apply same vertical offset
        endPt.y -= dir.y * barTrim - offVec.y;

        VECTOR2I iStart = KiROUND( startPt.x, startPt.y );
        VECTOR2I iEnd = KiROUND( endPt.x, endPt.y );

        MoveTo( iStart );
        LineTo( iEnd );
        PenFinish();
    }
}


void PDF_PLOTTER::PlotText( const VECTOR2I&        aPos,
                            const COLOR4D&         aColor,
                            const wxString&        aText,
                            const TEXT_ATTRIBUTES& aAttributes,
                            KIFONT::FONT*          aFont,
                            const KIFONT::METRICS& aFontMetrics,
                            void*                  aData )
{
    VECTOR2I size = aAttributes.m_Size;

    // PDF files do not like 0 sized texts which create broken files.
    if( size.x == 0 || size.y == 0 )
        return;

    if( aAttributes.m_Mirrored )
        size.x = -size.x;

    PDF_PLOTTER::Text( aPos, aColor, aText, aAttributes.m_Angle.GetAngle(), size, aAttributes.m_Halign, aAttributes.m_Valign,
                       aAttributes.m_StrokeWidth, aAttributes.m_Italic, aAttributes.m_Bold, aAttributes.m_Multiline,
                       aFont, aFontMetrics, aData );
}


void PDF_PLOTTER::HyperlinkBox( const BOX2I& aBox, const wxString& aDestinationURL )
{
    m_hyperlinksInPage.push_back( std::make_pair( aBox, aDestinationURL ) );
}


void PDF_PLOTTER::HyperlinkMenu( const BOX2I& aBox, const std::vector<wxString>& aDestURLs )
{
    m_hyperlinkMenusInPage.push_back( std::make_pair( aBox, aDestURLs ) );
}


void PDF_PLOTTER::Bookmark( const BOX2I& aLocation, const wxString& aSymbolReference, const wxString &aGroupName )
{

    m_bookmarksInPage[aGroupName].push_back( std::make_pair( aLocation, aSymbolReference ) );
}


void PDF_PLOTTER::Plot3DModel( const wxString& aSourcePath, const std::vector<PDF_3D_VIEW>& a3DViews )
{
    std::map<float, int> m_fovMap;
    std::vector<int>     m_viewHandles;

    for( const PDF_3D_VIEW& view : a3DViews )
    {
        // this is a strict need
        wxASSERT( view.m_cameraMatrix.size() == 12 );

        int fovHandle = -1;
        if( !m_fovMap.contains( view.m_fov ) )
        {
            fovHandle = allocPdfObject();
            m_fovMap[view.m_fov] = fovHandle;

            startPdfObject( fovHandle );
            fmt::print( m_outputFile,
                        "<<\n"
                        "/FOV {}\n"
                        "/PS /Min\n"
                        "/Subtype /P\n"
                        ">>\n",
                        encodeDoubleForPlotter( view.m_fov ) );
            closePdfObject();
        }
        else
        {
            fovHandle = m_fovMap[view.m_fov];
        }

        int viewHandle = allocPdfObject();
        startPdfObject( viewHandle );

        const std::string encodedName = encodeStringForPlotter( wxString::FromUTF8( view.m_name ) );

        fmt::print( m_outputFile,
                    "<<\n"
                    "/Type /3DView\n"
                    "/XN {}\n"
                    "/IN {}\n"
                    "/MS /M\n"
                    "/C2W [{:f} {:f} {:f} {:f} {:f} {:f} {:f} {:f} {:f} {:f} {:f} {:f}]\n"
                    "/CO {:f}\n"
                    "/NR false\n"
                    "/BG<<\n"
                    "/Type /3DBG\n"
                    "/Subtype /SC\n"
                    "/CS /DeviceRGB\n"
                    "/C [1.000000 1.000000 1.000000]>>\n"
                    "/P {} 0 R\n"
                    "/LS<<\n"
                    "/Type /3DLightingScheme\n"
                    "/Subtype /CAD>>\n"
                    ">>\n",
                    encodedName, encodedName,
                    view.m_cameraMatrix[0],
                    view.m_cameraMatrix[1],
                    view.m_cameraMatrix[2], view.m_cameraMatrix[3], view.m_cameraMatrix[4],
                    view.m_cameraMatrix[5], view.m_cameraMatrix[6], view.m_cameraMatrix[7],
                    view.m_cameraMatrix[8], view.m_cameraMatrix[9], view.m_cameraMatrix[10],
                    view.m_cameraMatrix[11],
                    view.m_cameraCenter,
                    fovHandle );

        closePdfObject();

        m_viewHandles.push_back( viewHandle );
    }

    m_3dModelHandle = startPdfObject();

    // so we can get remotely stuff the length afterwards
    int modelLenHandle = allocPdfObject();

    fmt::print( m_outputFile,
                "<<\n"
                "/Type /3D\n"
                "/Subtype /U3D\n"
                "/DV 0\n" );

    fmt::print( m_outputFile, "/VA [" );

    for( int viewHandle : m_viewHandles )
        fmt::print( m_outputFile, "{} 0 R ", viewHandle );

    fmt::print( m_outputFile, "]\n" );

    fmt::print( m_outputFile,
                "/Length {} 0 R\n"
                "/Filter /FlateDecode\n"
                ">>\n", // Length is deferred
                modelLenHandle );

    fmt::println( m_outputFile, "stream" );

    wxFFile outputFFile( m_outputFile );

    fflush( m_outputFile );
    long imgStreamStart = ftell( m_outputFile );

    size_t model_stored_size = 0;

    {
        wxFFileOutputStream ffos( outputFFile );
        wxZlibOutputStream  zos( ffos, wxZ_BEST_COMPRESSION, wxZLIB_ZLIB );

        wxFFileInputStream fileStream( aSourcePath );

        if( !fileStream.IsOk() )
            wxLogError( _( "Failed to open 3D model file: %s" ), aSourcePath );

        zos.Write( fileStream );
    }

    fflush( m_outputFile );
    model_stored_size = ftell( m_outputFile );
    model_stored_size -= imgStreamStart; // Get the size of the compressed stream

    fmt::print( m_outputFile, "\nendstream\n" );
    closePdfObject();

    startPdfObject( modelLenHandle );
    fmt::println( m_outputFile, "{}", (unsigned) model_stored_size );
    closePdfObject();

    outputFFile.Detach(); // Don't close it
}


std::vector<float> PDF_PLOTTER::CreateC2WMatrixFromAngles( const VECTOR3D& aTargetPosition,
                                                            float aCameraDistance,
                                                            float aYawDegrees,
                                                            float aPitchDegrees,
                                                            float aRollDegrees )
{
    float yRadians = glm::radians( aYawDegrees );
    float xRadians = glm::radians( aPitchDegrees );
    float zRadians = glm::radians( aRollDegrees );

    // Create rotation matrix from Euler angles
    glm::mat4 rotationMatrix = glm::eulerAngleYXZ( yRadians, xRadians, zRadians );

    // Calculate camera position based on target, distance, and rotation
    // Start with a vector pointing backward along the z-axis
    glm::vec4 cameraOffset = glm::vec4( 0.0f, 0.0f, aCameraDistance, 1.0f );

    // Apply rotation to this offset
    cameraOffset = rotationMatrix * cameraOffset;

    // Camera position is target position minus the rotated offset
    glm::vec3 cameraPosition = glm::vec3(aTargetPosition.x, aTargetPosition.y, aTargetPosition.z)
        - glm::vec3( cameraOffset );

    std::vector<float> result( 12 );

    // Handle rotation part in column-major order (first 9 elements)
    int index = 0;
    for( int col = 0; col < 3; ++col )
    {
        for( int row = 0; row < 3; ++row )
            result[index++] = static_cast<float>( rotationMatrix[col][row] );
    }

    // Handle translation part (last 3 elements)
    result[9] = static_cast<float>( cameraPosition.x );
    result[10] = static_cast<float>( cameraPosition.y );
    result[11] = static_cast<float>( cameraPosition.z );

    return result;
}
