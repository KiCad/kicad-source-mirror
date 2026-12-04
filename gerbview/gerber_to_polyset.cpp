/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2025 KiCad Developers, see AUTHORS.txt for contributors.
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

#include "gerber_to_polyset.h"
#include "gerber_file_image.h"
#include "gerber_draw_item.h"
#include "dcode.h"
#include <convert_basic_shapes_to_polygon.h>


SHAPE_POLY_SET ConvertGerberToPolySet( GERBER_FILE_IMAGE* aImage, int aTolerance )
{
    SHAPE_POLY_SET mergedPolygons;

    if( !aImage )
        return mergedPolygons;

    // Accumulate positive and negative items separately, then perform a single boolean
    // pass for each negative object: a negative object erase only previously drawn items.
    SHAPE_POLY_SET positivePolygons;
    SHAPE_POLY_SET negativePolygons;

    int maxError = static_cast<int>( gerbIUScale.IU_PER_MM * ARC_LOW_DEF_MM );

    GERBER_DRAW_ITEMS& items_list = aImage->GetItems();

    for( int ii = 0; ii < aImage->GetItemsCount(); ii++  )
    {
        GERBER_DRAW_ITEM* item = items_list[ii];
        SHAPE_POLY_SET itemPoly;
        bool           needsFlashOffset = false;

        if( item->m_ShapeAsPolygon.OutlineCount() > 0 )
        {
            itemPoly = item->m_ShapeAsPolygon;
        }
        else if( item->m_ShapeType == GBR_SEGMENT )
        {
            D_CODE* dcode = item->GetDcodeDescr();

            if( dcode && dcode->m_ApertType != APT_RECT )
                TransformOvalToPolygon( itemPoly, item->m_Start, item->m_End, item->m_Size.x, maxError, ERROR_INSIDE );
            else
                item->ConvertSegmentToPolygon( &itemPoly );
        }
        else if( item->m_ShapeType == GBR_ARC )
        {
            VECTOR2I centre = item->m_ArcCentre;

            if( item->m_Start == item->m_End )
            {
                TransformRingToPolygon( itemPoly, centre, KiROUND( item->m_Start.Distance( centre ) ), item->m_Size.x,
                                        maxError, ERROR_INSIDE );
            }
            else
            {
                double a = atan2( (double) ( item->m_Start - centre ).y, (double) ( item->m_Start - centre ).x );
                double b = atan2( (double) ( item->m_End - centre ).y, (double) ( item->m_End - centre ).x );

                if( a > b )
                    b += 2 * M_PI;

                VECTOR2I mid = GetRotated( item->m_Start, centre, -EDA_ANGLE( ( b - a ) / 2, RADIANS_T ) );

                TransformArcToPolygon( itemPoly, item->m_Start, mid, item->m_End, item->m_Size.x, maxError,
                                       ERROR_INSIDE );
            }
        }
        else if( item->m_Flashed )
        {
            D_CODE* dcode = item->GetDcodeDescr();

            if( dcode )
            {
                dcode->ConvertShapeToPolygon( item );
                itemPoly = dcode->m_Polygon;
                needsFlashOffset = true;
            }
        }

        if( itemPoly.OutlineCount() == 0 )
            continue;

        // Flashed shapes from ConvertShapeToPolygon are centered at (0,0).
        // Offset by the item's position before applying the AB transform.
        VECTOR2I offset = needsFlashOffset ? VECTOR2I( item->m_Start ) : VECTOR2I( 0, 0 );

        SHAPE_POLY_SET& dest = item->GetLayerPolarity() ? negativePolygons : positivePolygons;

        for( int i = 0; i < itemPoly.OutlineCount(); i++ )
        {
            const SHAPE_LINE_CHAIN& outline = itemPoly.COutline( i );
            dest.NewOutline();

            for( int j = 0; j < outline.PointCount(); j++ )
                dest.Append( item->GetABPosition( outline.CPoint( j ) + offset ) );

            for( int h = 0; h < itemPoly.HoleCount( i ); h++ )
            {
                const SHAPE_LINE_CHAIN& hole = itemPoly.CHole( i, h );
                dest.NewHole();

                for( int j = 0; j < hole.PointCount(); j++ )
                    dest.Append( item->GetABPosition( hole.CPoint( j ) + offset ) );
            }
        }

        // Handle negative polygons: they are subtracted to previous polygons
        // subtracting to previous polygons can be time consumming, so subtracting only if
        // - the current item is the last item
        // or
        // - the next item is a positive item
        // So consecutive negative items are grouped before substracting
        if( negativePolygons.OutlineCount() > 0 )
        {
            bool subtract_neg = ii >= aImage->GetItemsCount() - 1;

            if( !subtract_neg )
            {
                GERBER_DRAW_ITEM* next_item = items_list[ii +1];

                // If next item is a positive item, negative items must be handled **now**
                if( !next_item->GetLayerPolarity() )
                    subtract_neg = true;
            }

            if( subtract_neg )
            {
                positivePolygons.BooleanSubtract( negativePolygons );
                negativePolygons.RemoveAllContours();
            }
        }
    }

    // Single-pass union of all positive items
    positivePolygons.Simplify();

    mergedPolygons = std::move( positivePolygons );

    if( aTolerance > 0 )
        mergedPolygons.Inflate( aTolerance, CORNER_STRATEGY::ROUND_ALL_CORNERS, 16 );

    return mergedPolygons;
}
