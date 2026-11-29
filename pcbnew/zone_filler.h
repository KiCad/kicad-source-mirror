/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2014-2017 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * @author Tomasz Włostowski <tomasz.wlostowski@cern.ch>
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

#ifndef ZONE_FILLER_H
#define ZONE_FILLER_H

#include <map>
#include <set>
#include <mutex>
#include <set>
#include <vector>
#include <zone.h>
#include <geometry/rtree/packed_rtree.h>
#include <geometry/shape_poly_set.h>
#include <hash_128.h>

class PROGRESS_REPORTER;
class BOARD;
class COMMIT;
class FOOTPRINT;
class SHAPE_LINE_CHAIN;


class ZONE_FILLER
{
public:
    ZONE_FILLER( BOARD* aBoard, COMMIT* aCommit );
    ~ZONE_FILLER();

    void SetProgressReporter( PROGRESS_REPORTER* aReporter );
    PROGRESS_REPORTER* GetProgressReporter() const { return m_progressReporter; }

    /**
     * Fills the given list of zones.
     *
     * NB: Invalidates connectivity - it is up to the caller to obtain a lock on the connectivity
     * data before calling Fill to prevent access to stale data by other coroutines (for example,
     * ratsnest redraw).  This will generally be required if a UI-based progress reporter has been
     * installed.
     *
     * Caller is also responsible for re-building connectivity afterwards.
     */
    bool Fill( const std::vector<ZONE*>& aZones, bool aCheck = false, wxWindow* aParent = nullptr );

    bool IsDebug() const { return m_debugZoneFiller; }

    typedef std::set<std::pair<ZONE*, PCB_LAYER_ID>> ZONE_LAYERS;

    /**
     * Apply each zone's island removal mode to the isolated outlines of @a aIslandsMap.  A zone
     * that is an island on every layer is an unconnected pour and keeps all of them.  Debug fills
     * keep their islands on the inner layers.
     *
     * @param aRemovedLayers collects the zone layers that lost an outline, if not null.
     * @param aFullyIsolatedLayers collects the zone layers that are all island, if not null.
     * @return false if @a aReporter was cancelled.
     */
    static bool RemoveIslands( const std::map<ZONE*, std::map<PCB_LAYER_ID, ISOLATED_ISLANDS>>& aIslandsMap,
                               bool aDebug, PROGRESS_REPORTER* aReporter = nullptr,
                               ZONE_LAYERS* aRemovedLayers = nullptr, ZONE_LAYERS* aFullyIsolatedLayers = nullptr );

    /**
     * Stop flashing the via and pad annuli forced flashed by a zone outline that no same-net fill
     * actually reaches.
     *
     * @param aNets limits the pass to these nets, if not null.
     */
    static void UnflashUnreachedItems( BOARD* aBoard, const std::set<int>* aNets = nullptr );

private:

    /**
     * Delete the isolated outlines of a zone layer or flag them as islands, as the zone's island
     * removal mode asks.
     *
     * @return true if any outline was deleted.
     */
    static bool RemoveIsolatedIslands( ZONE* aZone, PCB_LAYER_ID aLayer, const ISOLATED_ISLANDS& aIslands );

    void addKnockout( BOARD_ITEM* aItem, PCB_LAYER_ID aLayer, int aGap, SHAPE_POLY_SET& aHoles );

    void addKnockout( BOARD_ITEM* aItem, PCB_LAYER_ID aLayer, int aGap, bool aIgnoreLineWidth,
                      SHAPE_POLY_SET& aHoles );

    void addHoleKnockout( PAD* aPad, int aGap, SHAPE_POLY_SET& aHoles );

    /**
     * @param aDedupSkipped if non-null, receives the bounding box of each coincident pad or via
     *                      skipped as a duplicate.
     */
    void knockoutThermalReliefs( const ZONE* aZone, PCB_LAYER_ID aLayer, SHAPE_POLY_SET& aFill,
                                 std::vector<BOARD_ITEM*>& aThermalConnectionPads, std::vector<PAD*>& aNoConnectionPads,
                                 std::vector<BOARD_ITEM*>& aSolidConnectionItems,
                                 std::vector<BOX2I>* aDedupSkipped = nullptr );

    /**
     * @param aDedupSkipped if non-null, receives the bounding box of each coincident pad, via or
     *                      track skipped as a duplicate.
     */
    void buildCopperItemClearances( const ZONE* aZone, PCB_LAYER_ID aLayer,
                                    const std::vector<PAD*>& aNoConnectionPads,
                                    SHAPE_POLY_SET& aHoles,
                                    bool aIncludeZoneClearances = true,
                                    std::vector<BOX2I>* aDedupSkipped = nullptr );

    /**
     * Build clearance knockout holes for higher-priority zones on different nets.
     * Separated from buildCopperItemClearances to allow caching before zone knockouts.
     */
    void buildDifferentNetZoneClearances( const ZONE* aZone, PCB_LAYER_ID aLayer,
                                          SHAPE_POLY_SET& aHoles );

    /**
     * Test whether aKnockout's fill can knock out any part of aZone's fill.  Every reader of
     * another zone's fill must gate on this same predicate; see the implementation for why and
     * for the reach rationale.
     */
    bool zoneKnockoutMayInteract( const ZONE* aZone, const ZONE* aKnockout ) const;

    /**
     * A window that holds every zone zoneKnockoutMayInteract() can accept for aZone.
     */
    BOX2I zoneKnockoutQueryBox( const ZONE* aZone ) const;

    /**
     * True if the fill of aZone can reach outside the board outline.
     */
    bool mayHoldOutOfBoardCopper( const ZONE* aZone ) const;

    void subtractHigherPriorityZones( const ZONE* aZone, PCB_LAYER_ID aLayer,
                                      SHAPE_POLY_SET& aRawFill );

    /**
     * Add non copper areas polygons (pads and tracks with clearance)
     * to a filled copper area
     * used in BuildFilledSolidAreasPolygons when calculating filled areas in a zone
     * Non copper areas are pads and track and their clearance area
     * The filled copper area must be computed before
     * BuildFilledSolidAreasPolygons() call this function just after creating the
     *  filled copper area polygon (without clearance areas
     */
    bool fillCopperZone( const ZONE* aZone, PCB_LAYER_ID aLayer, PCB_LAYER_ID aDebugLayer,
                         const SHAPE_POLY_SET& aSmoothedOutline,
                         const SHAPE_POLY_SET& aMaxExtents, SHAPE_POLY_SET& aFillPolys );

    bool fillNonCopperZone( const ZONE* candidate, PCB_LAYER_ID aLayer,
                            const SHAPE_POLY_SET& aSmoothedOutline, SHAPE_POLY_SET& aFillPolys );
    /**
     * Constructs a list of all thermal spokes for the given zone.
     *
     * @param aSpokeOwners receives, for each spoke, the pad or via it leaves.
     */
    void buildThermalSpokes( const ZONE* box, PCB_LAYER_ID aLayer,
                             const std::vector<BOARD_ITEM*>& aSpokedPadsList,
                             std::deque<SHAPE_LINE_CHAIN>& aSpokes,
                             std::vector<BOARD_ITEM*>& aSpokeOwners );

    /**
     * Build thermal rings for pads in hatch zones.
     * For circular pads, creates an arc ring; for other shapes, creates an inflated ring.
     * Rings are clipped to the zone boundary.
     *
     * @param aZone is the zone to hatch.
     * @param aLayer is the zone layer ID.
     * @param aSmoothedOutline
     * @param aThermalConnectionPads
     * @param aFillPolys
     * @param aThermalRings Output parameter to collect the thermal ring geometry. Used later
     *                      to drop hatch holes that would isolate the thermal relief.
     */
    void buildHatchZoneThermalRings( const ZONE* aZone, PCB_LAYER_ID aLayer,
                                     const SHAPE_POLY_SET& aSmoothedOutline,
                                     const std::vector<BOARD_ITEM*>& aThermalConnectionPads,
                                     SHAPE_POLY_SET& aFillPolys,
                                     SHAPE_POLY_SET& aThermalRings );

    /**
     * Create strands of zero-width between elements of SHAPE_POLY_SET that are within
     * aDistance of each other.  When we inflate these strands, they will create minimum
     * width bands
     */
    void connect_nearby_polys( SHAPE_POLY_SET& aPolys, double aDistance );

    /**
     * Build the filled solid areas polygons from zone outlines (stored in m_Poly)
     * The solid areas can be more than one on copper layers, and do not have holes
     *  ( holes are linked by overlapping segments to the main outline)
     * in order to have drawable (and plottable) filled polygons.
     * @param aZone is the zone to fill
     * @param aLayer is the zone layer ID.
     * @param aFillPolys: A reference to a SHAPE_POLY_SET buffer to store polygons with no holes
     * (holes are linked to main outline by overlapping segments, and these polygons are shrunk
     * by aZone->GetMinThickness() / 2 to be drawn with a outline thickness = aZone->GetMinThickness()
     * aFillPolys are polygons that will be drawn on screen and plotted
     * @return true if OK, false if the solid polygons cannot be built
     */
    bool fillSingleZone( ZONE* aZone, PCB_LAYER_ID aLayer, SHAPE_POLY_SET& aFillPolys );

    /**
     * for zones having the ZONE_FILL_MODE::ZONE_FILL_MODE::HATCH_PATTERN, create a grid pattern
     * in filled areas of aZone, giving to the filled polygons a fill style like a grid
     * @param aZone is the zone to modify
     * @param aLayer is the zone layer ID
     * @param aDebugLayer
     * @param aFillPolys: A reference to a SHAPE_POLY_SET buffer containing the initial
     * filled areas, and after adding the grid pattern, the modified filled areas with holes
     * @param aThermalRings: Thermal ring geometry used to drop hatch holes that would isolate
     *                       thermal reliefs from the zone fill.
     */
    bool addHatchFillTypeOnZone( const ZONE* aZone, PCB_LAYER_ID aLayer, PCB_LAYER_ID aDebugLayer,
                                 SHAPE_POLY_SET& aFillPolys,
                                 const SHAPE_POLY_SET& aThermalRings );

    /**
     * Stamp a regular grid of pattern shapes onto a zone's filled area for
     * copper thieving.  Replaces aFillPolys with the clipped pattern.
     *
     * Thieving zones are netless dummy copper used to balance plating current
     * density on outer layers (and copper distribution on inner layers).  Runs
     * after electrical clearances have already been subtracted into aFillPolys,
     * so the stamps inherit those keepouts automatically.
     *
     * v1 supports the dots pattern only.  Squares + crosshatch land in a follow-up.
     *
     * @param aZone the zone, fill mode must be COPPER_THIEVING.
     * @param aLayer the copper layer.
     * @param[in] aFillPolys pre-cleared valid fill region.  OUT: stamped pattern.
     */
    bool addCopperThievingPattern( const ZONE* aZone, PCB_LAYER_ID aLayer,
                                   SHAPE_POLY_SET& aFillPolys );

    /**
     * Remove minimum-width violations introduced by zone-to-zone knockouts.
     * Runs a deflate/reconnect/inflate cycle and intersects with the pre-deflate boundary
     * to avoid re-inflating into cleared areas.
     *
     * @param aZone the zone to post process.
     * @param[in, out] aFillPolys pre-cleared valid fill region replaced with the stamped pattern.
     * @param aSameNetApron copper an abutting same-net zone will supply just outside this
     * zone's boundary.  It is unioned in for the deflate/inflate cycle and clipped back off
     * afterwards, so a shared border is not treated as a convex corner and rounded away.
     */
    void postKnockoutMinWidthPrune( const ZONE* aZone, SHAPE_POLY_SET& aFillPolys,
                                    const SHAPE_POLY_SET& aSameNetApron );

    /**
     * Snapshot of zone fill polygons captured before an iterative refill wave.
     */
    using FillSnapshot = std::map<std::pair<const ZONE*, PCB_LAYER_ID>, SHAPE_POLY_SET>;

    /**
     * Refill a zone from cached pre-knockout fill.
     * Used during iterative refill to avoid recomputing thermal reliefs and copper clearances.
     * Only re-applies the higher-priority zone knockout with updated fills.
     *
     * @param aZone is the zone to modify
     * @param aLayer is the zone layer ID
     * @param[in, out] aFillPolys pre-cleared valid fill region replaced with the stamped pattern.
     * @param aSnapshot: If non-null, fills of other zones are read from the snapshot instead
     * of from the live zone objects, ensuring all tasks in a parallel wave see the same
     * pre-wave state.
     */
    bool refillZoneFromCache( ZONE* aZone, PCB_LAYER_ID aLayer, SHAPE_POLY_SET& aFillPolys,
                              const FillSnapshot* aSnapshot = nullptr );

    /**
     * Add the spokes the first pass dropped against a higher-priority zone's first-pass fill
     * when they now land in the final fill (issue 24175).  Runs once all fills are final.
     * A spoke is only added when the result is the old fill plus clean spoke copper that
     * touches nothing new; otherwise the fill is left exactly as it is.
     *
     * @param aUntrustedLayers are zone layers whose island flags may miss an unconnected outline.
     */
    void recoverRejectedSpokes( const std::vector<ZONE*>&                      aZones,
                                const std::set<std::pair<ZONE*, PCB_LAYER_ID>>& aUntrustedLayers );

    /**
     * Test copper a recovered spoke adds to aZone on aLayer against other-net items, holes,
     * fills, keepouts and board edges at their live clearances, and against same-net items
     * other than aPad it would newly touch.
     *
     * @param aPad is the pad the spoke leaves.
     * @param aAdded is the new copper; it is tested in full.
     * @param aChangedEdges are edges of the stored polygon the old fill did not have.
     * @return true if nothing is within clearance.
     */
    bool recoveredCopperIsClear( const ZONE* aZone, PCB_LAYER_ID aLayer, const PAD* aPad,
                                 const SHAPE_POLY_SET& aAdded, const std::vector<SEG>& aChangedEdges ) const;

    /**
     * An item in one of the fill indexes.  m_seq is the item position in board order; query
     * results are sorted back into it because the boolean engine depends on contour order.
     */
    struct INDEXED_ITEM
    {
        BOARD_ITEM* m_item;
        FOOTPRINT*  m_owner;    // the footprint that owns a graphic item, else nullptr
        int         m_seq;
    };

    using ITEM_RTREE = KIRTREE::PACKED_RTREE<INDEXED_ITEM, int, 2>;

    /// Collect the items whose bounding box overlaps aBBox, in board order.
    static void queryIndex( const ITEM_RTREE& aIndex, const BOX2I& aBBox,
                            std::vector<INDEXED_ITEM>& aResult );

    /// Index the static board items once per fill.
    void buildItemIndexes();

    BOARD*                m_board;
    SHAPE_POLY_SET        m_boardOutline;       // the board outlines, if exists
    bool                  m_brdOutlinesValid;   // true if m_boardOutline is well-formed
    COMMIT*               m_commit;
    PROGRESS_REPORTER*    m_progressReporter;

    // Rebuilt per fill, then read-only, so the fill workers can share them.
    ITEM_RTREE                         m_graphicIndex;    // fp reference/value/graphics + drawings
    ITEM_RTREE                         m_footprintIndex;  // footprints, for the courtyard knockout
    ITEM_RTREE                         m_padIndex;
    std::map<PCB_LAYER_ID, ITEM_RTREE> m_trackIndex;
    std::map<PCB_LAYER_ID, ITEM_RTREE> m_zoneIndex;

    int                   m_maxError;
    int                   m_worstClearance;

    // ExtraClearance plus max approximation error, part of the knockout reach
    int                   m_zoneKnockoutSlack;

    // Largest corner radius on the board. Widens the knockout query window.
    int                   m_maxZoneCornerRadius;

    bool                  m_debugZoneFiller;

    // Cache of pre-knockout fills for iterative refill optimization (issue 21746)
    // Key: (zone pointer, layer), Value: fill polygon before higher-priority zone knockout
    std::map<std::pair<const ZONE*, PCB_LAYER_ID>, SHAPE_POLY_SET> m_preKnockoutFillCache;

    // Un-hatched extent per (zone, layer); lets the refiller re-border carved hatch zones (#24758).
    std::map<std::pair<const ZONE*, PCB_LAYER_ID>, SHAPE_POLY_SET> m_preHatchSolidFillCache;

    // Band just outside each (zone, layer) that an abutting same-net zone pours into.  Buffers the
    // refiller's min-width cycle the way the smoothed outline buffers the initial one (#23790).
    std::map<std::pair<const ZONE*, PCB_LAYER_ID>, SHAPE_POLY_SET> m_sameNetApronCache;

    // Refill result keyed by (zone, layer); value is the knockout-geometry hash + cached fill.
    // Hit lets an unchanged-knockout zone skip the refill subtract + prune.  Cleared each Fill().
    std::map<std::pair<const ZONE*, PCB_LAYER_ID>, std::pair<HASH_128, SHAPE_POLY_SET>>
                                                                   m_refillResultCache;
    /**
     * A thermal spoke the first pass rejected, kept as finished copper so it can be added once
     * all fills are final.
     */
    struct REJECTED_SPOKE
    {
        VECTOR2I       m_end;       // the endpoint the first pass tested
        SHAPE_POLY_SET m_copper;    // the spoke trimmed and pruned like the fill, one outline
        const PAD*     m_pad;       // the pad the spoke leaves
    };

    // Spokes rejected only for want of fill at their endpoint, per (zone, layer).  Cleared each
    // Fill() (issue 24175).
    std::map<std::pair<const ZONE*, PCB_LAYER_ID>, std::vector<REJECTED_SPOKE>>
                                                                   m_rejectedSpokeCache;
    mutable std::mutex                                             m_cacheMutex;
};

#endif
