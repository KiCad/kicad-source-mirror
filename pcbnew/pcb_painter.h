/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2013 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * @author Tomasz Wlostowski <tomasz.wlostowski@cern.ch>
 * @author Maciej Suminski <maciej.suminski@cern.ch>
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

#ifndef PCB_PAINTER_H
#define PCB_PAINTER_H

#include <frame_type.h>
#include <gal/definitions.h>
#include <gal/painter.h>
#include <kiid.h>
#include <padstack.h>   // PAD_DRILL_SHAPE
#include <pcb_display_options.h>
#include <math/vector2d.h>
#include <bitset>
#include <memory>
#include <set>
#include <unordered_set>
#include <geometry/shape_segment.h>


class EDA_ITEM;
class PCB_DISPLAY_OPTIONS;
class PCBNEW_SETTINGS;
class PCB_VIEWERS_SETTINGS_BASE;
class BOARD_ITEM;
class BOARD_CONNECTED_ITEM;
class PCB_ARC;
class BOARD;
class PCB_VIA;
class PCB_TRACK;
class PAD;
class PCB_SHAPE;
class PCB_GROUP;
class FOOTPRINT;
class ZONE;
class PCB_REFERENCE_IMAGE;
class PCB_TEXT;
class PCB_FIELD;
class PCB_TEXTBOX;
class PCB_DRILL_CHART;
class PCB_DRILL_MAP;
class PCB_TABLE;
class PCB_DIMENSION_BASE;
class PCB_BARCODE;
class PCB_TARGET;
class PCB_POINT;
class PCB_MARKER;
class NET_SETTINGS;
class NETINFO_LIST;
class TEXT_ATTRIBUTES;
class PCB_BOARD_OUTLINE;
class PCB_GRID_ITEM;
struct DRILL_SYMBOL_ENTRY;

/**
 * @return the Pcbnew settings the painter reads its display options from, or nullptr without them.
 */
PCBNEW_SETTINGS* pcbconfig();


namespace KIFONT
{
class FONT;
class METRICS;
}

namespace KIGFX
{
class GAL;

/**
 * PCB specific render settings.
 */
class PCB_RENDER_SETTINGS : public RENDER_SETTINGS
{
public:
    friend class PCB_PAINTER;

    PCB_RENDER_SETTINGS();

    /**
     * Load settings related to display options (high-contrast mode, full or outline modes
     * for vias/pads/tracks and so on).
     *
     * @param aOptions are settings that you want to use for displaying items.
     */
    void LoadDisplayOptions( const PCB_DISPLAY_OPTIONS& aOptions );

    void LoadColors( const COLOR_SETTINGS* aSettings ) override;

    /// @copydoc RENDER_SETTINGS::GetColor()
    COLOR4D GetColor( const VIEW_ITEM* aItem, int aLayer ) const override;

    /// Board-specific version
    COLOR4D GetColor( const BOARD_ITEM* aItem, int aLayer ) const;

    /// nullptr version
    COLOR4D GetColor( std::nullptr_t, int aLayer ) const
    {
        return GetColor( static_cast<const BOARD_ITEM*>( nullptr ), aLayer );
    }

    /**
     * Let the canvas fade these VIEW layers as a whole for high contrast, see GAL::SetSceneLayerDim().
     * Only layers whose dim does not depend on the item qualify.
     */
    void SetCanvasFadedLayers( const std::bitset<MAX_LAYERS_FOR_VIEW>& aLayers ) { m_canvasFadedLayers = aLayers; }

    bool IsCanvasFadedLayer( int aLayer ) const;

    bool HasCanvasFadedLayers() const { return m_canvasFadedLayers.any(); }

    /**
     * Let the canvas apply only the net highlight fade to these VIEW layers. High contrast still
     * recolors their items, as it depends on the item there.
     */
    void SetHighlightFadedLayers( const std::bitset<MAX_LAYERS_FOR_VIEW>& aLayers )
    {
        m_highlightFadedLayers = aLayers;
    }

    /**
     * @return true if the canvas applies the net highlight fade to \a aLayer, either alone or with
     *         the high contrast fade.
     */
    bool IsHighlightFadedLayer( int aLayer ) const;

    /**
     * @return the color of a mark drawn in the color of \a aCopperLayer inside a group on hole layer
     *         \a aHoleLayer, such as a blind via layer pair half or a backdrill dash.
     */
    COLOR4D GetHoleMarkColor( const BOARD_ITEM* aItem, int aCopperLayer, int aHoleLayer ) const;

    /**
     * @copydoc RENDER_SETTINGS::GetLayerDim()
     */
    bool GetLayerDim( int aLayer, COLOR4D& aToward, double& aKeep ) const override;

    /**
     * @copydoc RENDER_SETTINGS::IsDimExempt()
     */
    bool IsDimExempt( const VIEW_ITEM* aItem ) const override;

    /**
     * @return true if items on \a aLayer keep their color whatever nets are highlighted.
     */
    bool IgnoresNetHighlight( int aLayer ) const;

    bool GetShowPageLimits() const override;

    inline bool IsBackgroundDark() const override
    {
        auto it = m_layerColors.find( LAYER_PCB_BACKGROUND );

        if( it == m_layerColors.end() )
            return false;

        return it->second.GetBrightness() < 0.5;
    }

    const COLOR4D& GetBackgroundColor() const override
    {
        auto it = m_layerColors.find( LAYER_PCB_BACKGROUND );
        return it == m_layerColors.end() ? COLOR4D::BLACK : it->second;
    }

    void SetBackgroundColor( const COLOR4D& aColor ) override
    {
        m_layerColors[ LAYER_PCB_BACKGROUND ] = aColor;
    }

    const COLOR4D& GetGridColor() override { return m_layerColors[ LAYER_GRID ]; }

    const COLOR4D& GetCursorColor() override { return m_layerColors[ LAYER_CURSOR ]; }

    NET_COLOR_MODE GetNetColorMode() const { return m_netColorMode; }
    void SetNetColorMode( NET_COLOR_MODE aMode ) { m_netColorMode = aMode; }

    bool IsGroupEditModeActive() const { return m_groupEditModeActive; }
    void SetGroupEditModeActive( bool aActive ) { m_groupEditModeActive = aActive; }

    double GetOutsideGroupOpacity() const { return m_outsideGroupOpacity; }

    std::map<int, KIGFX::COLOR4D>& GetNetColorMap() { return m_netColors; }

    std::set<int>& GetHiddenNets() { return m_hiddenNets; }
    const std::set<int>& GetHiddenNets() const { return m_hiddenNets; }

    // Net chain highlight support (grouped nets).  Empty unless exactly the chain's nets are highlighted.
    wxString GetHighlightedNetChain() const;

    /**
     * @param aChainNets the net codes of \a aNetChain. The chain shows only while exactly these
     *                   nets are highlighted.
     */
    void SetHighlightedNetChain( const wxString& aNetChain, const std::set<int>& aChainNets = {} )
    {
        m_highlightedNetChain = aNetChain;
        m_highlightedNetChainNets = aNetChain.IsEmpty() ? std::set<int>() : aChainNets;
    }

    const std::set<int>& GetHighlightedNetChainNets() const { return m_highlightedNetChainNets; }

    /**
     * @return true if \a aItem draws in the chain color, i.e. exactly the highlighted chain's nets
     *         are highlighted and the item is on one of them.
     */
    bool IsInHighlightedNetChain( const BOARD_CONNECTED_ITEM* aItem ) const;

    // Items referenced by geometric constraint shadow layer draws only for these
    // refreshed each board-wide diagnosis
    const std::unordered_set<KIID>& GetConstrainedItems() const { return m_constrainedItems; }
    void SetConstrainedItems( std::unordered_set<KIID> aItems ) { m_constrainedItems = std::move( aItems ); }

    // Members of badge-selected constraint shadows drawn brighter and thicker
    const std::unordered_set<KIID>& GetHighlightedConstraintMembers() const
    {
        return m_highlightedConstraintMembers;
    }

    void SetHighlightedConstraintMembers( std::unordered_set<KIID> aItems )
    {
        m_highlightedConstraintMembers = std::move( aItems );
    }

public:
    bool               m_ForcePadSketchModeOn;
    bool               m_ForceShowFieldsWhenFPSelected;
    bool               m_PadClearance;
    bool               m_UseViaColorForNormalTHPadstacks;

    ZONE_DISPLAY_MODE  m_ZoneDisplayMode;
    HIGH_CONTRAST_MODE m_ContrastModeDisplay;

    PAD*               m_PadEditModePad;       // Pad currently in Pad Edit Mode (if any)

protected:
    /// Maximum font size for netnames (and other dynamically shown strings)
    static const double MAX_FONT_SIZE;

    /// How to display nets and netclasses with color overrides
    NET_COLOR_MODE     m_netColorMode;

    /// Overrides for specific netclass colors
    std::map<wxString, KIGFX::COLOR4D> m_netclassColors;

    /// Overrides for specific net colors, stored as netcodes for the ratsnest to access easily
    std::map<int, KIGFX::COLOR4D> m_netColors;

    /// Set of net codes that should not have their ratsnest displayed
    std::set<int> m_hiddenNets;

    // These opacity overrides multiply with any opacity in the base layer color
    double m_trackOpacity;           ///< Opacity override for all tracks
    double m_viaOpacity;             ///< Opacity override for all types of via
    double m_padOpacity;             ///< Opacity override for SMD pads and PTHs
    double m_zoneOpacity;            ///< Opacity override for filled zones
    double m_imageOpacity;           ///< Opacity override for user images
    double m_filledShapeOpacity;     ///< Opacity override for graphic shapes

    bool   m_groupEditModeActive; ///< True when inside an entered group
    double m_outsideGroupOpacity; ///< Opacity override for items outside the entered group

    bool isInEnteredGroup( const BOARD_ITEM* aItem ) const;

    /// True if the canvas fades \a aLayer towards the background share dimmed high contrast mixes into holes
    bool holeFadesTowardsBackground( int aLayer ) const;

    wxString m_highlightedNetChain;  ///< Active highlighted chain name (if any)
    std::set<int> m_highlightedNetChainNets;

    /// Gates the constraint-shadow draw
    std::unordered_set<KIID> m_constrainedItems;

    /// Selected constraint members shadow highlighted
    std::unordered_set<KIID> m_highlightedConstraintMembers;

    /** Layers the canvas fades for high contrast, see SetCanvasFadedLayers() */
    std::bitset<MAX_LAYERS_FOR_VIEW> m_canvasFadedLayers;

    /** Layers the canvas fades for net highlight only, see SetHighlightFadedLayers() */
    std::bitset<MAX_LAYERS_FOR_VIEW> m_highlightFadedLayers;
};


/**
 * Contains methods for drawing PCB-specific items.
 */
class PCB_PAINTER : public PAINTER
{
public:
    PCB_PAINTER( GAL* aGal, FRAME_T aFrameType );

    virtual PCB_RENDER_SETTINGS* GetSettings() override
    {
        return &m_pcbSettings;
    }

    virtual bool Draw( const VIEW_ITEM* aItem, int aLayer ) override;

    virtual bool HasUniformColor( const VIEW_ITEM* aItem, int aLayer ) const override;

    /**
     * True when changing the board's visible layers from \p aBefore to \p aAfter changes what
     * Draw() produces for \p aItem.
     *
     * The view hides and shows whole layers by itself, so this only covers drawing that reads the
     * board's visible layers. Keep it in step with those reads.
     */
    static bool VisibleLayersChangeDrawing( const BOARD_ITEM* aItem, const LSET& aBefore, const LSET& aAfter );

protected:
    PCB_VIEWERS_SETTINGS_BASE* viewer_settings();

    /**
     * True when a zone's only visual is its outline, as for a rule area or outline-only display.
     */
    bool zoneOutlineOnly( const ZONE* aZone ) const;

    // Drawing functions for various types of PCB-specific items
    void draw( const PCB_TRACK* aTrack, int aLayer );
    void draw( const PCB_ARC* aArc, int aLayer );
    void draw( const PCB_VIA* aVia, int aLayer );
    void draw( const PAD* aPad, int aLayer );

    void drawDrillSymbol( const BOARD_ITEM* aItem, int aLayer );

    /**
     * One hole's marks for one map. Shared so that the map can draw them itself while it is
     * being dragged, when the holes' own view bounds still describe where the marks were.
     */
    void drawDrillMarks( const PCB_DRILL_MAP* aMap, const std::vector<DRILL_SYMBOL_ENTRY>& aEntries,
                         const COLOR4D& aColor, const KIFONT::METRICS& aFontMetrics );

    void draw( const PCB_DRILL_MAP* aMap, int aLayer );

    void drawChartSymbols( const PCB_DRILL_CHART* aChart, int aLayer );
    void draw( const PCB_SHAPE* aSegment, int aLayer );
    void draw( const PCB_REFERENCE_IMAGE* aBitmap, int aLayer );
    void draw( const PCB_FIELD* aField, int aLayer );
    void draw( const PCB_TEXT* aText, int aLayer );
    void draw( const PCB_TEXTBOX* aText, int aLayer );
    void draw( const PCB_TABLE* aTable, int aLayer );
    void draw( const FOOTPRINT* aFootprint, int aLayer );
    void draw( const PCB_GROUP* aGroup, int aLayer );
    void draw( const ZONE* aZone, int aLayer );
    void draw( const PCB_BARCODE* aBarcode, int aLayer );
    void draw( const PCB_DIMENSION_BASE* aDimension, int aLayer );
    void draw( const PCB_POINT* aPoint, int aLayer );
    void draw( const PCB_TARGET* aTarget, int aLayer );
    void draw( const PCB_MARKER* aMarker, int aLayer );
    void draw( const PCB_BOARD_OUTLINE* aBoardOutline, int aLayer );
    void draw( const PCB_GRID_ITEM* aGridItem, int aLayer );

    /**
     * Get the thickness to draw for a line (e.g. 0 thickness lines get a minimum value).
     *
     * @param aActualThickness line own thickness
     * @return the thickness to draw
     */
    int getLineThickness( int aActualThickness ) const;

    /**
     * Return drill shape of a pad.
     */
    virtual PAD_DRILL_SHAPE getDrillShape( const PAD* aPad ) const;

    /**
     * Return hole shape for a pad (internal units).
     */
    virtual SHAPE_SEGMENT getPadHoleShape( const PAD* aPad ) const;

    /**
     * Return drill diameter for a via (internal units).
     */
    virtual int getViaDrillSize( const PCB_VIA* aVia ) const;

    void strokeText( const wxString& aText, const VECTOR2I& aPosition,
                     const TEXT_ATTRIBUTES& aAttrs, const KIFONT::METRICS& aFontMetrics );

    void renderNetNameForSegment( const SHAPE_SEGMENT& aSeg, const COLOR4D& aColor, const wxString& aNetName ) const;

    /**
     * Draw backdrill indicator (two semi-circles) at the given center point.
     *
     * @param aItem the board item (for color lookup)
     * @param aCenter center point of the indicator
     * @param aBackdrillSize diameter of the backdrill
     * @param aMustCutLayer layer the backdrill must cut
     * @param aOffset dash offset (so that top and bottom backdrills at the same radius will alternate colors)
     * @param aHoleLayer hole layer the indicator is drawn on
     */
    void drawBackdrillIndicator( const BOARD_ITEM* aItem, const VECTOR2D& aCenter, int aBackdrillSize,
                                 PCB_LAYER_ID aMustCutLayer, int aOffset, int aHoleLayer );

    /**
     * Draw post-machining indicator (dashed circle) at the given center point.
     *
     * @param aItem the board item (for color lookup)
     * @param aCenter center point of the indicator
     * @param aLayer layer to use for color
     */
    void drawPostMachiningIndicator( const BOARD_ITEM* aItem, const VECTOR2D& aCenter, PCB_LAYER_ID aLayer );

protected:
    PCB_RENDER_SETTINGS m_pcbSettings;
    FRAME_T             m_frameType;

    int                 m_maxError;
    int                 m_holePlatingThickness;
    int                 m_lockedShadowMargin;
};


/**
 * Decide which GAL draw pass paints a zone's outline.
 *
 * When the outline is the zone's only visual (rule area, or outline-only display) it is drawn on
 * the zone layer, which sorts above copper, so tracks and pads can't paint over it. A zone shown
 * filled draws its outline on the copper layer, beneath its own fill on the zone layer.
 */
bool ZoneOutlineDrawnOnLayer( bool aOutlineOnly, int aLayer );

} // namespace KIGFX

#endif /* PCB_PAINTER_H */
