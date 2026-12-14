/*
 * This program source code file is part of KICAD, a free EDA CAD application.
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


#pragma once

#include <wx/debug.h>

#include <base_units.h>
#include <settings/app_settings.h>
#include <eda_shape.h>
#include <tool/edit_points.h>
#include <view/view_controls.h>

class COMMIT;
class REFERENCE_IMAGE;
class SHAPE_POLY_SET;

/**
 * A helper class interface to manage the edit points for a single item.
 * Create one ofthese, and it will provide a way to keep a list of points updated.
 *
 * For the moment this is implemented such that it mutates an external #EDIT_POINTS object,
 * but it might be able to also own the points.
 */
class POINT_EDIT_BEHAVIOR
{
public:
    virtual ~POINT_EDIT_BEHAVIOR() = default;

    /**
     * Construct the initial set of edit points for the item
     * and append to the given list.
     *
     * @param aPoints The list of edit points to fill.
     */
    virtual void MakePoints( EDIT_POINTS& aPoints ) = 0;

    /**
     * Update the list of the edit points for the item.
     *
     * Be very careful not to overrun the list of points - this class knows how big they are
     * because it made them in the first place.
     *
     * If item has changed such that that number of points needs to change, this method has to
     * handle that (probably by clearing the list and refilling it).
     *
     * If the behavior itself must change (for instance, a rectangle is non-cardinallly rotated
     * to a polygon), the method should return false.
     *
     * @param aPoints The list of edit points to update.
     */
    virtual bool UpdatePoints( EDIT_POINTS& aPoints ) = 0;

    /**
     * Finalize the edit operation. (optional)
     *
     * This is called once, after the user has finished editing a point (e.g. released the
     * mouse button).
     *
     * @param aPoints The final positions of the edit points.
     * @param aCommit The commit object to use to modify the item.
     */
    virtual void FinalizeItem( EDIT_POINTS& aPoints, COMMIT& aCommit ) {};

    /**
     * Update the item with the new positions of the edit points.
     *
     * This method should all commit and add to the update list anything that is NOT the
     * parent item of the EDIT_POINTs. For example, connected lines, parent tables, etc. The
     * item itself is already handled (most behaviors don't need more than that).
     *
     * @param aEditedPoint The point that was dragged.
     *                     You can use this to check by address which point to update.
     * @param aPoints The new positions of the edit points.
     * @param aCommit The commit object to use to modify the item.
     * @param aUpdatedItems The list of items that were updated by the edit (not only the
     *                      item that was being edited, but also any other items that were
     *                      affected, e.g. by being conneted to the edited item).
     */
    virtual void UpdateItem( const EDIT_POINT& aEditedPoint, EDIT_POINTS& aPoints, COMMIT& aCommit,
                             std::vector<EDA_ITEM*>& aUpdatedItems ) = 0;

    /**
     * Whether UpdateItem() writes every point back, so one call applies all of them.
     *
     * ApplyBlockDisplacement() below then calls it once instead of once per moved point.
     * A behavior whose branches each handle one point must leave this false.
     */
    virtual bool UpdateItemAppliesAllPoints() const { return false; }

    /**
     * Write back several handles that a block drag moved at once.
     *
     * UpdateItem() is told about one handle at a time. Calling it once per handle works for
     * most items, but not where its branches read values an earlier branch already changed.
     * A dimension is the example. Writing its start and then its end repositions the text
     * twice, each time from a different baseline, and the text drifts.
     *
     * Override this to write every handle in one pass. The default calls UpdateItem() per
     * handle, which suits any behavior whose branches are independent.
     *
     * Read each handle's new position from the handle. Do not offset the item. A frame passes
     * the total displacement since the drag began, not the step since the last frame, so an
     * item offset once per frame runs away.
     *
     * @param aMoved The handles the block drag moved, already at their new positions.
     */
    virtual void ApplyBlockDisplacement( const std::vector<EDIT_POINT*>& aMoved, EDIT_POINTS& aPoints, COMMIT& aCommit,
                                         std::vector<EDA_ITEM*>& aUpdatedItems )
    {
        for( EDIT_POINT* moved : aMoved )
        {
            UpdateItem( *moved, aPoints, aCommit, aUpdatedItems );

            if( UpdateItemAppliesAllPoints() )
                break;
        }
    }

    /**
     * Get the 45-degree constrainer for the item, when the given point is moved.
     * Return std::nullopt if not, and the caller can decide.
     *
     * If you want to actively disable constraining, return the aEditedPoint
     * position.
     */
    virtual OPT_VECTOR2I Get45DegreeConstrainer( const EDIT_POINT& aEditedPoint,
                                                 EDIT_POINTS&      aPoints ) const
    {
        // By default, no constrainer is defined and the caller must decide
        return std::nullopt;
    }

protected:
    /**
     * Checks if two points are the same instance - which means the point is being edited.
     */
    static bool isModified( const EDIT_POINT& aEditedPoint, const EDIT_POINT& aPoint )
    {
        return &aEditedPoint == &aPoint;
    }
};

// Helper macros to check the number of points in the edit points object
// Still a bug, but at least it won't segfault if the number of points is wrong
#define CHECK_POINT_COUNT( aPoints, aExpected ) \
    wxCHECK( aPoints.PointsSize() == aExpected, /* void */ )
#define CHECK_POINT_COUNT_GE( aPoints, aExpected ) \
    wxCHECK( aPoints.PointsSize() >= aExpected, /* void */ )


/**
 * Class that implements "standard" polygon editing behavior.
 *
 * You still need to implement the POINT_EDIT_BEHAVIOR interface (in particular, you may
 * need to construct a poly set from or apply the poly set to an actual object) but you can
 * use the helper methods in this class to do the actual work.
 */
class POLYGON_POINT_EDIT_BEHAVIOR : public POINT_EDIT_BEHAVIOR
{
public:
    POLYGON_POINT_EDIT_BEHAVIOR( SHAPE_POLY_SET& aPolygon ) :
            m_polygon( aPolygon )
    {}

    /**
     * Build the edit points for the given polygon outline.
     */
    static void BuildForPolyOutline( EDIT_POINTS& aPoints, const SHAPE_POLY_SET& aOutline );

    /**
     * Update the edit points with the current polygon outline.
     *
     * If the point sizes differ, the points are rebuilt entirely (in-place)
     */
    static void UpdatePointsFromOutline( const SHAPE_POLY_SET& aOutline, EDIT_POINTS& aPoints );

    /**
     * Update the polygon outline with the new positions of the edit points.
     */
    static void UpdateOutlineFromPoints( SHAPE_POLY_SET& aOutline, const EDIT_POINT& aEditedPoint,
                                         EDIT_POINTS& aPoints );

    /**
     * Remove the zero length segments left by an edit, unless that would strip the outline
     * down to something that is no longer a polygon.
     */
    static void RemoveNullSegmentsIfPolygonSurvives( SHAPE_POLY_SET& aOutline );

    void MakePoints( EDIT_POINTS& aPoints ) override
    {
        BuildForPolyOutline( aPoints, m_polygon );
    }

    bool UpdatePoints( EDIT_POINTS& aPoints ) override
    {
        UpdatePointsFromOutline( m_polygon, aPoints );
        return true;
    }

    void UpdateItem( const EDIT_POINT& aEditedPoint, EDIT_POINTS& aPoints, COMMIT& aCommit,
                     std::vector<EDA_ITEM*>& aUpdatedItems ) override
    {
        UpdateOutlineFromPoints( m_polygon, aEditedPoint, aPoints );
    }

    bool UpdateItemAppliesAllPoints() const override { return true; }

    void FinalizeItem( EDIT_POINTS& aPoints, COMMIT& aCommit ) override;

private:
    SHAPE_POLY_SET& m_polygon;
};


/**
 * "Standard" polygon editing behavior for EDA_SHAPE polygons.
 *
 * This class resolves the SHAPE_POLY_SET from the EDA_SHAPE on each call rather than
 * caching a reference, because the EDA_SHAPE's internal SHAPE_POLY_SET can be
 * reallocated (e.g. by operator=) while the behavior is still alive.
 */
class EDA_POLYGON_POINT_EDIT_BEHAVIOR : public POINT_EDIT_BEHAVIOR
{
public:
    EDA_POLYGON_POINT_EDIT_BEHAVIOR( EDA_SHAPE& aPolygon ) :
            m_shape( aPolygon )
    {
        wxASSERT( aPolygon.GetShape() == SHAPE_T::POLY );
    }

    void MakePoints( EDIT_POINTS& aPoints ) override
    {
        POLYGON_POINT_EDIT_BEHAVIOR::BuildForPolyOutline( aPoints, m_shape.GetPolyShape() );
    }

    bool UpdatePoints( EDIT_POINTS& aPoints ) override
    {
        // Normalize can fold the polygon into a rectangle, which needs a different editor
        if( m_shape.GetShape() != SHAPE_T::POLY )
            return false;

        POLYGON_POINT_EDIT_BEHAVIOR::UpdatePointsFromOutline( m_shape.GetPolyShape(), aPoints );
        return true;
    }

    void UpdateItem( const EDIT_POINT& aEditedPoint, EDIT_POINTS& aPoints, COMMIT& aCommit,
                     std::vector<EDA_ITEM*>& aUpdatedItems ) override
    {
        POLYGON_POINT_EDIT_BEHAVIOR::UpdateOutlineFromPoints(
                m_shape.GetPolyShape(), aEditedPoint, aPoints );
    }

    bool UpdateItemAppliesAllPoints() const override { return true; }

    void FinalizeItem( EDIT_POINTS& aPoints, COMMIT& aCommit ) override
    {
        POLYGON_POINT_EDIT_BEHAVIOR::RemoveNullSegmentsIfPolygonSurvives( m_shape.GetPolyShape() );
    }

private:
    EDA_SHAPE& m_shape;
};


/**
 * "Standard" segment editing behavior for EDA_SHAPE segments.
 */
class EDA_SEGMENT_POINT_EDIT_BEHAVIOR : public POINT_EDIT_BEHAVIOR
{
public:
    EDA_SEGMENT_POINT_EDIT_BEHAVIOR( EDA_SHAPE& aSegment ) :
            m_segment( aSegment )
    {
        wxASSERT( aSegment.GetShape() == SHAPE_T::SEGMENT );
    }

    void MakePoints( EDIT_POINTS& aPoints ) override;

    bool UpdatePoints( EDIT_POINTS& aPoints ) override;

    void UpdateItem( const EDIT_POINT& aEditedPoint, EDIT_POINTS& aPoints, COMMIT& aCommit,
                     std::vector<EDA_ITEM*>& aUpdatedItems ) override;

    OPT_VECTOR2I Get45DegreeConstrainer( const EDIT_POINT& aEditedPoint,
                                         EDIT_POINTS&      aPoints ) const override;

protected:
    enum SEGMENT_POINTS
    {
        SEGMENT_START,
        SEGMENT_END,

        SEGMENT_MAX_POINTS,
    };

private:
    EDA_SHAPE& m_segment;
};


/**
 * "Standard" circle editing behavior for EDA_SHAPE circles.
 */
class EDA_CIRCLE_POINT_EDIT_BEHAVIOR : public POINT_EDIT_BEHAVIOR
{
public:
    EDA_CIRCLE_POINT_EDIT_BEHAVIOR( EDA_SHAPE& aCircle ) :
            m_circle( aCircle )
    {
        wxASSERT( aCircle.GetShape() == SHAPE_T::CIRCLE );
    }

    void MakePoints( EDIT_POINTS& aPoints ) override;

    bool UpdatePoints( EDIT_POINTS& aPoints ) override;

    void UpdateItem( const EDIT_POINT& aEditedPoint, EDIT_POINTS& aPoints, COMMIT& aCommit,
                     std::vector<EDA_ITEM*>& aUpdatedItems ) override;

    OPT_VECTOR2I Get45DegreeConstrainer( const EDIT_POINT& aEditedPoint,
                                         EDIT_POINTS&      aPoints ) const override;

protected:
    enum CIRCLE_POINTS
    {
        CIRC_CENTER,
        CIRC_END,

        CIRC_MAX_POINTS,
    };

private:
    EDA_SHAPE& m_circle;
};


/**
 * "Standard" bezier editing behavior for EDA_SHAPE beziers.
 */
class EDA_BEZIER_POINT_EDIT_BEHAVIOR : public POINT_EDIT_BEHAVIOR
{
public:
    EDA_BEZIER_POINT_EDIT_BEHAVIOR( EDA_SHAPE& aBezier, int aMaxError ) :
            m_bezier( aBezier ),
            m_maxError( aMaxError )
    {
        wxASSERT( aBezier.GetShape() == SHAPE_T::BEZIER );
    }

    void MakePoints( EDIT_POINTS& aPoints ) override;

    bool UpdatePoints( EDIT_POINTS& aPoints ) override;

    void UpdateItem( const EDIT_POINT& aEditedPoint, EDIT_POINTS& aPoints, COMMIT& aCommit,
                     std::vector<EDA_ITEM*>& aUpdatedItems ) override;

protected:
    enum BEZIER_POINTS
    {
        BEZIER_START,
        BEZIER_CTRL_PT1,
        BEZIER_CTRL_PT2,
        BEZIER_END,

        BEZIER_MAX_POINTS
    };

private:
    EDA_SHAPE& m_bezier;
    int        m_maxError;
};


/**
 * Edit behavior for ELLIPSE and ELLIPSE_ARC shapes.
 *
 * Closed ellipse: 3 handles (center, major-axis endpoint, minor-axis endpoint).
 * Elliptical arc: 5 handles (the above + arc start + arc end).
 *
 * Drag semantics:
 *  - Center: translate the whole ellipse.
 *  - Major-end: set major radius + rotation (rotation follows the drag vector's world angle).
 *  - Minor-end: set minor radius only (rotation preserved; drag is projected onto the minor axis).
 *  - Arc start/end: set the respective parametric angles.
 */
class EDA_ELLIPSE_POINT_EDIT_BEHAVIOR : public POINT_EDIT_BEHAVIOR
{
public:
    EDA_ELLIPSE_POINT_EDIT_BEHAVIOR( EDA_SHAPE& aEllipse ) :
            m_ellipse( aEllipse )
    {
        wxASSERT( aEllipse.GetShape() == SHAPE_T::ELLIPSE || aEllipse.GetShape() == SHAPE_T::ELLIPSE_ARC );
    }

    void MakePoints( EDIT_POINTS& aPoints ) override;

    bool UpdatePoints( EDIT_POINTS& aPoints ) override;

    void UpdateItem( const EDIT_POINT& aEditedPoint, EDIT_POINTS& aPoints, COMMIT& aCommit,
                     std::vector<EDA_ITEM*>& aUpdatedItems ) override;

protected:
    enum ELLIPSE_POINTS
    {
        ELLIPSE_CENTER = 0,
        ELLIPSE_MAJOR_END,
        ELLIPSE_MINOR_END,
        ELLIPSE_ARC_START, // only for ELLIPSE_ARC
        ELLIPSE_ARC_END,   // only for ELLIPSE_ARC

        ELLIPSE_CLOSED_POINTS = 3,
        ELLIPSE_ARC_POINTS = 5,
    };

private:
    EDA_SHAPE& m_ellipse;

    /// World-space point on the ellipse at the given parametric angle.
    VECTOR2I evaluateAt( const EDA_ANGLE& aTheta ) const;

    /// Inverse: the parametric angle of a world-space point relative to this ellipse.
    EDA_ANGLE parametricAngleOf( const VECTOR2I& aWorldPt ) const;
};


/**
 * "Standard" reference image editing behavior.
 *
 * Works over the #REFERENCE_IMAGE basis of #PCB_REFERENCE_IMAGE and #SCH_BITMAP.
 *
 * The corner handles sit on the image's bounding box, because the raster is stored upright and
 * only turned when it is drawn.  A cardinal rotation puts the box corners on the image corners;
 * any other angle leaves them on the drawn extent.
 *
 * Drag semantics:
 *  - Corner handles: resize the image.
 *  - Origin handle: move the transform origin.
 */
class REFERENCE_IMAGE_POINT_EDIT_BEHAVIOR : public POINT_EDIT_BEHAVIOR
{
    enum REFIMG_POINTS
    {
        REFIMG_TOP_LEFT,
        REFIMG_TOP_RIGHT,
        REFIMG_BOT_RIGHT,
        REFIMG_BOT_LEFT,
        REFIMG_ORIGIN,
        REFIMG_ROTATION,

        REFIMG_MAX_POINTS,
    };

public:
    /**
     * @param aImage the image to edit.
     * @param aMinSize the smallest width and height the image may be scaled to, in IU.
     */
    REFERENCE_IMAGE_POINT_EDIT_BEHAVIOR( REFERENCE_IMAGE& aImage, int aMinSize ) :
            m_image( aImage ),
            m_minSize( aMinSize )
    {
    }

    void MakePoints( EDIT_POINTS& aPoints ) override;

    bool UpdatePoints( EDIT_POINTS& aPoints ) override;

    void UpdateItem( const EDIT_POINT& aEditedPoint, EDIT_POINTS& aPoints, COMMIT& aCommit,
                     std::vector<EDA_ITEM*>& aUpdatedItems ) override;

private:
    REFERENCE_IMAGE& m_image;
    int              m_minSize;
};


/**
 * "Standard" table-cell editing behavior.
 *
 * This works over the #EDA_SHAPE basis of a SCH/PCB_TABLECELL.
 * The cells and tables themselves aren't (yet) polymorphic, so the implmentation
 * has to provide UpdateItem() to handle the actual update.
 */
class EDA_TABLECELL_POINT_EDIT_BEHAVIOR : public POINT_EDIT_BEHAVIOR
{
public:
    EDA_TABLECELL_POINT_EDIT_BEHAVIOR( EDA_SHAPE& aCell ) :
            m_cell( aCell )
    {
        // Point editor only supports cardinally-rotated table cells.
        wxASSERT( aCell.GetShape() == SHAPE_T::RECTANGLE );
    }

    void MakePoints( EDIT_POINTS& aPoints ) override;

    bool UpdatePoints( EDIT_POINTS& aPoints ) override;

protected:
    enum TABLECELL_POINTS
    {
        COL_WIDTH,
        ROW_HEIGHT,

        TABLECELL_MAX_POINTS,
    };

private:
    EDA_SHAPE& m_cell;
};


/**
 * "Standard" arc editing behavior.
 */
class EDA_ARC_POINT_EDIT_BEHAVIOR : public POINT_EDIT_BEHAVIOR
{
public:
    EDA_ARC_POINT_EDIT_BEHAVIOR( EDA_SHAPE& aArc, const ARC_EDIT_MODE& aArcEditMode,
                                 KIGFX::VIEW_CONTROLS& aViewContols,
                                 const EDA_IU_SCALE& aIuScale );

    void MakePoints( EDIT_POINTS& aPoints ) override;

    bool UpdatePoints( EDIT_POINTS& aPoints ) override;

    void UpdateItem( const EDIT_POINT& aEditedPoint, EDIT_POINTS& aPoints, COMMIT& aCommit,
                     std::vector<EDA_ITEM*>& aUpdatedItems ) override;

    OPT_VECTOR2I Get45DegreeConstrainer( const EDIT_POINT& aEditedPoint, EDIT_POINTS& aPoints ) const override;

private:
    enum ARC_POINTS
    {
        ARC_START,
        ARC_MID,
        ARC_END,
        ARC_CENTER,
    };

    EDA_SHAPE& m_arc;
    // The arc edit mode, which is injected from the editor
    const ARC_EDIT_MODE&  m_arcEditMode;
    KIGFX::VIEW_CONTROLS& m_viewControls;
    // IU scale of the owning editor, used to derive the minimum arc radius
    const EDA_IU_SCALE&   m_iuScale;
};


ARC_EDIT_MODE IncrementArcEditMode( ARC_EDIT_MODE aMode );


namespace KI_ARC_EDIT
{
/**
 * Move an arc endpoint around the existing center, pulling the opposite
 * endpoint along to keep the radius.  The radius floor is 1 mil in
 * @p aIuScale's units, so callers pass their own scale to avoid snapping
 * small arcs up to the PCB minimum.  Exposed for unit testing.
 */
void EditArcEndpointKeepCenter( EDA_SHAPE& aArc, const VECTOR2I& aCenter, const VECTOR2I& aStart,
                                const VECTOR2I& aMid, const VECTOR2I& aEnd, const VECTOR2I& aCursor,
                                const EDA_IU_SCALE& aIuScale );

/**
 * Move the mid point of an arc while keeping the center, rotating the
 * endpoints onto the new radius.  See EditArcEndpointKeepCenter for @p aIuScale.
 */
void EditArcMidKeepCenter( EDA_SHAPE& aArc, const VECTOR2I& aCenter, const VECTOR2I& aStart,
                           const VECTOR2I& aMid, const VECTOR2I& aEnd, const VECTOR2I& aCursor,
                           const EDA_IU_SCALE& aIuScale );
} // namespace KI_ARC_EDIT
