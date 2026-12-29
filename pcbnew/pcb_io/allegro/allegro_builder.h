/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright Quilter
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

#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>
#include <unordered_set>

#include <convert/allegro_pcb_structs.h>
#include <convert/allegro_db.h>

#include <board.h>
#include <geometry/shape_line_chain.h>
#include <geometry/transform_trs.h>
#include <reporter.h>
#include <progress_reporter.h>
#include <pcb_io/common/plugin_common_layer_mapping.h>


class BOARD;
class FOOTPRINT;
class NETINFO_ITEM;
class PCB_TEXT;

namespace ALLEGRO
{

class LAYER_MAPPER;

/**
 * Class that builds a KiCad board from a BRD_DB
 * (= FILE_HEADER + STRINGS + OBJECTS + bookkeeping)
 */
class BOARD_BUILDER
{
public:
    BOARD_BUILDER( const BRD_DB& aBrdDb, BOARD& aBoard, REPORTER& aReporter,
                   PROGRESS_REPORTER* aProgressReporter,
                   const LAYER_MAPPING_HANDLER& aLayerMappingHandler );
    ~BOARD_BUILDER();

    bool BuildBoard();

    /**
     * Build a single footprint from a .dra package symbol drawing.
     *
     * The footprint will be built onto the KiCad board managed by this builder,
     * and the board may be modified as a result.
     *
     * @return the footprint, or nullptr if the drawing has no usable content.
     */
    std::unique_ptr<FOOTPRINT> BuildFootprint();

private:
    VECTOR2I scale( const VECTOR2I& aVector ) const;
    VECTOR2I scaleSize( const VECTOR2I& aSize ) const;
    int scale( int aVal ) const;

    /**
     * Convert the line width a segment block carries into KiCad units.
     *
     * Allegro stores the width on each 0x01 arc and 0x15/0x16/0x17 segment.
     * A block with no width of its own gets the layer's default.
     */
    int shapeWidth( uint32_t aAllegroWidth, PCB_LAYER_ID aLayer ) const;

    /**
     * Get a block by its key, and check that it is of the expected type.
     *
     * @tparam T must be a BLOCK_DATA struct with a BLOCK_TYPE_CODE member
     */
    template <ALLEGRO_BLOCK_DATA T>
    const T* expectBlockByKey( uint32_t aKey ) const
    {
        // The type code trait
        constexpr uint8_t kType = T::BLOCK_TYPE_CODE;

        if( aKey == 0 )
            return nullptr;

        const BLOCK_BASE* block = m_brdDb.GetObjectByKey( aKey );

        if( !block )
        {
            reportMissingBlock( aKey, kType );
            return nullptr;
        }

        if( block->GetBlockType() != kType )
        {
            reportUnexpectedBlockType( block->GetBlockType(), kType, aKey, block->GetOffset() );
            return nullptr;
        }

        return &static_cast<const BLOCK<T>&>( *block ).GetData();
    }

    void reportMissingBlock( uint32_t aKey, uint8_t aType ) const;
    void reportUnexpectedBlockType( uint8_t aGot, uint8_t aExpected, uint32_t aKey = 0, size_t aOffset = 0,
                                    const wxString& aName = wxEmptyString ) const;

    PCB_LAYER_ID getLayer( const LAYER_INFO& aLayerInfo ) const;

    struct GRAPHIC_KEY_HASH
    {
        size_t operator()( const BOARD_ITEM* aItem ) const;
    };

    struct GRAPHIC_KEY_EQ
    {
        bool operator()( const BOARD_ITEM* aFirst, const BOARD_ITEM* aSecond ) const;
    };

    /**
     * Rejects graphics that repeat one already accepted into the same container.
     *
     * Allegro stacks coincident graphics on documentation layers, up to a third of the items on
     * some designs.  They are indistinguishable once drawn, so keeping them only inflates the
     * board.  Scope one of these per container: footprint graphics are in footprint-relative
     * coordinates, so identical shapes in different instances are not duplicates.
     */
    class GRAPHIC_DEDUP
    {
    public:
        /// True when this graphic has not been seen before, and records it
        bool IsFirst( const BOARD_ITEM* aItem );

    private:
        std::unordered_set<const BOARD_ITEM*, GRAPHIC_KEY_HASH, GRAPHIC_KEY_EQ> m_seen;
    };

    /// Coincidence filter for everything added straight to the board, which is one container
    GRAPHIC_DEDUP m_boardGraphics;


    /**
     * Give @a aItem and its children ids derived from the Allegro block they came from.
     *
     * @param aItem
     * @param aKey
     * @param aSeq is advanced once per item stamped, so several items sharing one source block
     *             still get distinct ids.
     */
    static void stampIds( BOARD_ITEM& aItem, uint32_t aKey, uint32_t& aSeq );

    static void stampIds( BOARD_ITEM& aItem, uint32_t aKey )
    {
        uint32_t seq = 0;
        stampIds( aItem, aKey, seq );
    }

    /**
     * Get just the string value from a 0x31 STRING WRAPPER -> 0x30 STRING GRAPHIC pair
     *
     * Throws away all the other string data like pos/size/etc.
     */
    wxString get0x30StringValue( uint32_t a0x30Key ) const;

    /**
     * Get the pin number held by the 0x30 text referenced from an 0x29 PIN block.
     *
     * This differs from pads in .brd files, when a pad number in a footprint
     * comes from an 0x0D PAD block (from m_NameStrId).
     *
     * @return the pin number, or an empty string if the text is missing.
     */
    wxString getPinNumber( uint32_t a0x30Key ) const;

    /**
     * Build a single line segment
     */
    std::unique_ptr<PCB_SHAPE> buildLineSegment( const BLK_0x15_16_17_SEGMENT& aSegment, const LAYER_INFO& aLayerInfo,
                                                 PCB_LAYER_ID aLayer, BOARD_ITEM_CONTAINER& aParent );

    std::unique_ptr<PCB_SHAPE> buildArc( const BLK_0x01_ARC& aArc, const LAYER_INFO& aLayerInfo, PCB_LAYER_ID aLayer,
                                         BOARD_ITEM_CONTAINER& aParent );

    /**
     * Build the shapes from an 0x14 shape list
     */
    std::vector<std::unique_ptr<PCB_SHAPE>> buildShapes( const BLK_0x14_GRAPHIC& aGraphicList,
                                                         BOARD_ITEM_CONTAINER& aParent );
    std::unique_ptr<PCB_TEXT>  buildPcbText( const BLK_0x30_STR_WRAPPER& aStrWrapper, BOARD_ITEM_CONTAINER& aParent );

    /**
     * Add a 0x30 text object to a footprint, either as one of the built-in fields or as a
     * graphic, depending on the Allegro class it is on.
     *
     * The text whose key matches @a aRefDesFieldKey becomes the REFERENCE field, and the one
     * matching @a aValueFieldKey becomes the VALUE field.
     * Every other text becomes text items.
     */
    void addFootprintText( FOOTPRINT& aFp, GRAPHIC_DEDUP& aGraphics, const BLK_0x30_STR_WRAPPER& aStrWrapper,
                           uint32_t aRefDesFieldKey, uint32_t aValueFieldKey );

    /**
     * Build the pads of a .dra package symbol.
     *
     * @return a list of the 0x30 keys that hold pin numbers, so the text pass
     *         can leave them out of the footprint graphics.
     */
    std::unordered_set<uint32_t> buildPadsFromPins( FOOTPRINT& aFp );

    /**
     * Keep an anti-etch area on a copper layer as a void in the planes.
     *
     * @return true if the shape was such an area, and so is not to be added as copper.
     */
    bool addAntiEtchVoid( const LAYER_INFO& aLayerInfo, const PCB_SHAPE& aShape );

    /**
     * Build a rectangular shape from a 0x24 RECT block.
     *
     * @return nullptr if the rectangle is a void, see addAntiEtchVoid().
     */
    std::unique_ptr<PCB_SHAPE> buildRect( const BLK_0x24_RECT& aRect, BOARD_ITEM_CONTAINER& aParent );

    /**
     * Build a graphic polygon from a 0x0E RECT block.
     *
     * @return nullptr if the rectangle is a void, see addAntiEtchVoid().
     */
    std::unique_ptr<PCB_SHAPE> buildRect( const BLK_0x0E_RECT& aShape, BOARD_ITEM_CONTAINER& aParent );


    /**
     * Build a graphic polygon from a 0x28 SHAPE block.
     *
     * A shape that encloses an area becomes one polygon, with holes from its 0x34 keepout
     * chain, so that it can be filled.
     */
    std::vector<std::unique_ptr<PCB_SHAPE>> buildShape( const BLK_0x28_SHAPE& aShape, BOARD_ITEM_CONTAINER& aParent );

    /**
     * Build the segments of a 0x28 SHAPE as individual items, for edge contours.
     */
    std::vector<std::unique_ptr<PCB_SHAPE>> buildShapeSegments( const BLK_0x28_SHAPE& aShape, PCB_LAYER_ID aLayer,
                                                                BOARD_ITEM_CONTAINER& aParent );

    /**
     * Build a drill marker from a 0x0C PIN_DEF block
     */
    std::vector<std::unique_ptr<BOARD_ITEM>> buildDrillMarker( const BLK_0x0C_PIN_DEF& aPinDef,
                                                               BOARD_ITEM_CONTAINER&   aParent );

    /**
     * Build a list of graphic items, e.g. from a table's pointer list.
     */
    std::vector<std::unique_ptr<BOARD_ITEM>> buildGraphicItems( const BLOCK_BASE&     aBlock,
                                                                BOARD_ITEM_CONTAINER& aParent );

    /**
     * Get the KiCad shape properties from a 0x1C padstack component.
     *
     * @param aComp the component to convert
     * @param aContext names the padstack and the component within it, for trace output
     * @return the properties, or null when the component carries no shape KiCad can draw
     */
    std::unique_ptr<PADSTACK::COPPER_LAYER_PROPS> propsFromComponent( const PADSTACK_COMPONENT& aComp,
                                                                      const wxString&           aContext );

    /**
     * Construct "pad" items for a given 0x1C PADSTACK block.
     *
     * @param aBackSide is true when the footprint is flipped to the bottom after its pads are built.
     */
    std::vector<std::unique_ptr<BOARD_ITEM>> buildPadItems( const BLK_0x1C_PADSTACK& aPadstack, FOOTPRINT& aFp,
                                                            const wxString& aPadName, int aNetcode, bool aBackSide );

    /**
     * Place everything a padstack describes into a footprint.
     *
     * A padstack can yield more than one item, so the number added is returned rather than a
     * single item. The position and orientation are footprint-relative, leaving KiCad to apply
     * the instance transform once the footprint is placed.
     *
     * @param aDedup, when given, drops items coincident with one already in the footprint.
     * @return the number of items added to @a aFp.
     */
    int addPadsFromPadstack( FOOTPRINT& aFp, const BLK_0x1C_PADSTACK& aPadstack, const wxString& aPadName, int aNetCode,
                             bool aBackSide, const VECTOR2I& aLocalPos, const EDA_ANGLE& aLocalRot,
                             GRAPHIC_DEDUP* aDedup = nullptr );

    std::unique_ptr<FOOTPRINT>               buildFootprint( const BLK_0x2D_FOOTPRINT_INST& aFpInstance );
    std::vector<std::unique_ptr<BOARD_ITEM>> buildTrack( const BLK_0x05_TRACK& aBlock, int aNetcode );
    std::unique_ptr<BOARD_ITEM>              buildVia( const BLK_0x33_VIA& aBlock, int aNetcode );

    class ZONE_FILL_HANDLER;

    /**
     * Build a ZONE from an 0x0E, 0x24 or 0x28 block.
     *
     * @param aBoundaryBlock
     * @param aRelatedBlocks are blocks to get net (0x1B) and fill (0x28) info from
     * @param aZoneFillHandler is a management object for efficiently dealing with filled zones
     * @param aParent
     */
    std::unique_ptr<ZONE> buildZone( const BLOCK_BASE&                     aBoundaryBlock,
                                     const std::vector<const BLOCK_BASE*>& aRelatedBlocks,
                                     ZONE_FILL_HANDLER& aZoneFillHandler, BOARD_ITEM_CONTAINER& aParent );

    SHAPE_LINE_CHAIN buildOutline( const BLK_0x0E_RECT& aRect, const TRANSFORM_TRS& aXform = TRANSFORM_TRS() ) const;
    SHAPE_LINE_CHAIN buildOutline( const BLK_0x24_RECT& aRect, const TRANSFORM_TRS& aXform = TRANSFORM_TRS() ) const;
    SHAPE_LINE_CHAIN buildOutline( const BLK_0x28_SHAPE& aShape, const TRANSFORM_TRS& aXform = TRANSFORM_TRS() ) const;

    SHAPE_POLY_SET shapeToPolySet( const BLK_0x28_SHAPE& aShape, const TRANSFORM_TRS& aXform = TRANSFORM_TRS() ) const;

    /**
     * Try to build a zone shape for the given block, with holes.
     */
    SHAPE_POLY_SET tryBuildZoneShape( const BLOCK_BASE& aBlock,
                                      const TRANSFORM_TRS& aXform = TRANSFORM_TRS() ) const;

    /**
     * Walk a geometry chain (0x01 arcs and 0x15-17 segments) starting from the given key,
     * following m_Next links. Used for building hole outlines from 0x34 KEEPOUT blocks.
     * Identity transforms are cached by start key; non-identity transforms are built fresh.
     */
    SHAPE_LINE_CHAIN buildSegmentChain( uint32_t aStartKey,
                                        const TRANSFORM_TRS& aXform = TRANSFORM_TRS() ) const;

    /**
     * Follow a BOUNDARY shape's table pointer (including 0x26 group indirection) to its 0x2C TABLE.
     */
    const BLK_0x2C_TABLE* resolveBoundaryTable( const BLK_0x28_SHAPE& aShape ) const;

    /**
     * Get blocks that are related to a BOUNDARY shape's 0x2C TABLE, i.e. NET and SHAPE (fill) info.
     */
    std::vector<const BLOCK_BASE*> getShapeRelatedBlocks( const BLK_0x2C_TABLE* aTable ) const;

    /**
     * Follow m_MatchGroupPtr through the 0x26/0x2C pointer chain to get
     * the match group name for a NET.
     *
     * V172+: NET.m_MatchGroupPtr -> 0x26 -> m_GroupPtr -> 0x2C TABLE -> string
     * Pre-V172: NET.m_MatchGroupPtr -> 0x2C TABLE -> string
     *
     * @return the group name, or empty string if none
     */
    wxString resolveMatchGroupName( const BLK_0x1B_NET& aNet ) const;

    /**
     * Follow a net's match group pointer to its 0x2C TABLE.
     *
     * @return the table, or nullptr if the net is in no match group
     */
    const BLK_0x2C_TABLE* resolveMatchGroupTable( const BLK_0x1B_NET& aNet ) const;

    /**
     * Extract constraint set name from a 0x03 FIELD block pointer.
     *
     * Some boards store the constraint set name in a FIELD block referenced by m_FieldPtr in
     * the 0x1D block instead of the main string table. The FIELD string is a schematic
     * cross-reference like "@lib.xxx(view):\CONSTRAINT_SET_NAME\".
     */
    wxString resolveConstraintSetNameFromField( uint32_t aFieldKey ) const;

    /**
     * Process a net assignment block, creating the corresponding board items
     * and adding them to the board and the newItems container.
     *
     * @param aAssign The net assignment block to process.
     * @param aNetCode The KiCad net code corresponding to the Allegro net.
     * @param newItems a container for the newly created board items.
     */
    void processNetAssignment( const BLK_0x04_NET_ASSIGNMENT& aAssign, int aNetCode,
                               std::vector<BOARD_ITEM*>& newItems );

    void cacheFontDefs();
    void setupLayers();
    void createNets();
    void createTracks();
    void createBoardShapes();
    void createBoardText();
    void createZones();
    void createTables();
    void createPlaneVoidAreas( BOARD_ITEM_CONTAINER& aParent );
    void applyZoneFills();

    /**
     * Drop the pad copper of a placed pin from the negative planes it crosses and keep its antipads clear.
     */
    void applyPinAntipads( PAD& aPad, const BLK_0x1C_PADSTACK& aPadstack, bool aBackSide );

    /**
     * @return the smallest distance from the edge of a hole to the edge of its antipad, not positive if there is none.
     */
    int antipadGap( const PADSTACK_COMPONENT& aAntipad, const VECTOR2I& aDrill ) const;

    /**
     * Keep track of the smallest annulus among the pads that are removed.
     */
    void noteRemovedAnnulus( int aAnnulus );

    /**
     * Remove the copper of an unplated pad from one layer.
     */
    void removeUnplatedCopper( PAD& aPad, PCB_LAYER_ID aLayer );

    /**
     * Set the clearance of the negative planes from the antipads of the holes that cross them, and the hole
     * clearance from the pads removed with them.
     */
    void applyAntipads();

    void enablePadTeardrops();
    void applyConstraintSets();
    void applyNetConstraints();
    void applyMatchGroups();

    /**
     * Get the font definition for a given index in a 0x30, etc.
     *
     * @return the definition if it exists, else nullptr (which is probably an error in the
     * importer logic)
     */
    const BLK_0x36_DEF_TABLE::FontDef_X08* getFontDef( unsigned aIndex ) const;

    /**
     * Look up 0x07 FP instance data (0x07) for a given 0x2D FP instance
     */
    const BLK_0x07_COMPONENT_INST* getFpInstRef( const BLK_0x2D_FOOTPRINT_INST& aFpInstance ) const;

    const BRD_DB&         m_brdDb;
    BOARD&                m_board;
    REPORTER&             m_reporter;
    PROGRESS_REPORTER*    m_progressReporter;
    LAYER_MAPPING_HANDLER m_layerMappingHandler;

    // What the board held before the import, which keeps its own rules
    bool                  m_appending;
    std::set<const ZONE*> m_existingZones;

    // Cached list of font defs in the 0x36 node
    std::vector<const BLK_0x36_DEF_TABLE::FontDef_X08*> m_fontDefList;

    // Cached list of KiCad nets corresponding to Allegro 0x1B NET keys
    std::unordered_map<uint32_t, NETINFO_ITEM*> m_netCache;

    struct ZoneFillEntry
    {
        const BLK_0x28_SHAPE* shape;
        int                   netCode;
        PCB_LAYER_ID          layer;
    };

    std::unordered_map<uint32_t, ZoneFillEntry> m_zoneFillShapes;

    // Keys that have been used as zone fills already
    std::unordered_set<uint32_t> m_usedZoneFillShapes;

    // Void geometry drawn on negative plane layers, which the plane fill must keep clear
    std::map<PCB_LAYER_ID, SHAPE_POLY_SET> m_planeVoids;

    struct ANTIPAD
    {
        VECTOR2I     position;
        int          netCode;
        PCB_LAYER_ID layer;
        int          holeRadius;
        int          gap; ///< From the edge of the hole to the plane
    };

    // Antipads of the netted vias and pins on negative plane layers
    std::vector<ANTIPAD> m_antipads;

    // Smallest annulus among the holes whose unconnected pads are removed
    int m_smallestAnnulus = std::numeric_limits<int>::max();

    // Allegro padstacks of the pads in the footprint being built
    std::unordered_map<const PAD*, const BLK_0x1C_PADSTACK*> m_padSources;

    std::unique_ptr<LAYER_MAPPER> m_layerMapper;

    // Cache of computed outlines keyed by shape block key, avoiding redundant geometry rebuilds
    mutable std::unordered_map<uint32_t, SHAPE_LINE_CHAIN> m_outlineCache;

    // Cache of segment chains keyed by start key, avoiding redundant hole geometry rebuilds
    mutable std::unordered_map<uint32_t, SHAPE_LINE_CHAIN> m_segChainCache;

    // Conversion factor from internal units to nanometers.
    double m_scale;
};

} // namespace ALLEGRO
