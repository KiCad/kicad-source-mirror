/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2012 CERN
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

/**
 * @file pcb_io_kicad_sexpr_parser.h
 * @brief Pcbnew s-expression file format parser definition.
 */

#ifndef _PCBNEW_PARSER_H_
#define _PCBNEW_PARSER_H_

#include <eda_units.h>
#include <core/wx_stl_compat.h>
#include <line_ending.h>
#include <hashtables.h>
#include <lib_id.h>
#include <layer_ids.h>     // PCB_LAYER_ID
#include <lset.h>
#include <pcb_lexer.h>
#include <kiid.h>
#include <math/box2.h>
#include <optional>
#include <constraints/pcb_constraint.h>
#include <drill/drill_span.h>
#include <string_any_map.h>
#include <padstack.h>
#include <pcb_io/common/plugin_common_layer_mapping.h>

#include <chrono>
#include <memory>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/ptr_container/clone_allocator.hpp>


class PCB_ARC;
class BOARD;
class BOARD_ITEM;
class ZONE_SETTINGS;
class BOARD_CONNECTED_ITEM;
class BOARD_ITEM_CONTAINER;
class PAD;
class BOARD_DESIGN_SETTINGS;
class PCB_DIMENSION_BASE;
class PCB_SHAPE;
class PCB_REFERENCE_IMAGE;
class EDA_TEXT;
class PCB_TEXT;
class PCB_TEXTBOX;
class PCB_TRACK;
class PCB_TABLE;
class PCB_GENERATED_TABLE;
class PCB_DRILL_MAP;
class PCB_TABLECELL;
class FOOTPRINT;
class PCB_GROUP;
class PCB_POINT;
class PCB_TARGET;
class PCB_GRID_ITEM;
class PCB_VIA;
class ZONE;
struct ZONE_LAYER_PROPERTIES;
class PCB_BARCODE;
class FP_3DMODEL;
class SHAPE_LINE_CHAIN;
struct LAYER;
class PROGRESS_REPORTER;
class TEARDROP_PARAMETERS;
class FP_CACHE_ENTRY;


namespace boost { template<class Key, class T, class Compare, class CloneAllocator, class Allocator>
                  class ptr_map; }

/**
 * Read a Pcbnew s-expression formatted #LINE_READER object and returns the appropriate
 * #BOARD_ITEM object.
 */
class PCB_IO_KICAD_SEXPR_PARSER : public PCB_LEXER
{
public:

    typedef std::unordered_map< std::string, PCB_LAYER_ID > LAYER_ID_MAP;
    typedef std::unordered_map< std::string, LSET >         LSET_MAP;
    typedef std::unordered_map< wxString, KIID >            KIID_MAP;

    PCB_IO_KICAD_SEXPR_PARSER( LINE_READER* aReader, BOARD* aBoard,
                               std::function<bool( wxString, int, wxString, wxString )> aQueryUserCallback,
                               PROGRESS_REPORTER* aProgressReporter = nullptr, unsigned aLineCount = 0,
                               bool aPreserveDestinationStackup = false, bool aAppendToExisting = false ) :
            PCB_LEXER( aReader ),
            m_board( aBoard ),
            m_appendToExisting( aAppendToExisting ),
            m_preserveDestinationStackup( aPreserveDestinationStackup ),
            m_progressReporter( aProgressReporter ),
            m_lastProgressTime( std::chrono::steady_clock::now() ),
            m_lineCount( aLineCount ),
            m_queryUserCallback( std::move( aQueryUserCallback ) )
    {
        init();
    }

    // ~PCB_IO_KICAD_SEXPR_PARSER() {}

    BOARD_ITEM* Parse();

    /**
     * @param aInitialComments may be a pointer to a heap allocated initial comment block
     *                         or NULL.  If not NULL, then caller has given ownership of a
     *                         wxArrayString to this function and care must be taken to
     *                         delete it even on exception.
     */
    FOOTPRINT* parseFOOTPRINT( wxArrayString* aInitialComments = nullptr );

    /**
     * Parse a footprint library file.
     *
     * This parses a .kicad_mod file containing one or more footprints and populates \a aFootprints.
     *
     * @note This parses both packed and unpacked file formats.  Starting with file version 20261028, all
     *       *.kicad_mod files contain a header like all other KiCad s-expression file formats.
     *
     * @param[out] aFootprints Map to store parsed footprints (footprint name -> cache entry).
     */
    void ParseFootprintLib( boost::ptr_map<wxString, FP_CACHE_ENTRY,
                            std::less<wxString>,
                            boost::heap_clone_allocator,
                            std::allocator<std::pair<const wxString,void*>>>& aFootprints );

    /**
     * Return whether a version number, if any was parsed, was too recent
     */
    bool IsTooRecent()
    {
        return m_tooRecent;
    }

    /**
     * Return a string representing the version of KiCad required to open this
     * file. Not particularly meaningful if IsTooRecent() returns false.
     */
    wxString GetRequiredVersion();

    /**
     * Partially parse the input and check if it matches expected header
     * @return true if expected header matches
     */
    bool IsValidBoardHeader();

    /**
     * Return any non-fatal parse warnings that occurred during parsing.
     * These are errors that were handled gracefully but should be reported to the user.
     */
    const std::vector<wxString>& GetParseWarnings() const { return m_parseWarnings; }

    /// Handler to remap an appended board's layers onto the destination board, used on mismatch.
    void SetLayerMappingHandler( LAYER_MAPPING_HANDLER aHandler ) { m_layerMappingHandler = std::move( aHandler ); }

private:

    // Group membership info refers to other Uuids in the file.
    // We don't want to rely on group declarations being last in the file, so
    // we store info about the group declarations here during parsing and then resolve
    // them into BOARD_ITEM* after we've parsed the rest of the file.
    struct GROUP_INFO
    {
        virtual ~GROUP_INFO() = default; // Make polymorphic

        BOARD_ITEM*       parent;
        wxString          name;
        bool              locked;
        KIID              uuid;
        LIB_ID            libId;
        std::vector<KIID> memberUuids;
        std::map<wxString, wxString> customProperties;
    };

    struct GENERATOR_INFO : GROUP_INFO
    {
        PCB_LAYER_ID                            layer;
        wxString                                genType;
        STRING_ANY_MAP                          properties;

        /// Named template items parsed from the generator's (templates …) section.
        /// Each entry is a fully-parsed BOARD_ITEM that's NOT on the board — it's a
        /// settings carrier owned by the generator (e.g. via-stitch's via template).
        /// Handed over to the generator via PCB_GENERATOR::SetTemplateItem() after
        /// SetProperties() during the group-resolution pass.
        std::vector<std::pair<wxString, std::unique_ptr<BOARD_ITEM>>> templates;

        // The unique_ptr in `templates` makes this struct move-only.  std::vector resize
        // requires a noexcept move-ctor to move (rather than copy, which is deleted), so
        // declare the move/copy operations explicitly.
        GENERATOR_INFO()                                       = default;
        GENERATOR_INFO( GENERATOR_INFO&& ) noexcept            = default;
        GENERATOR_INFO& operator=( GENERATOR_INFO&& ) noexcept = default;
        GENERATOR_INFO( const GENERATOR_INFO& )                = delete;
        GENERATOR_INFO& operator=( const GENERATOR_INFO& )     = delete;
    };

    /// Deferred constraint, resolved against the parsed items once the whole file is read,
    /// mirroring GROUP_INFO (members reference items by KIID).
    struct CONSTRAINT_INFO
    {
        BOARD_ITEM*                    parent = nullptr;
        KIID                           uuid;
        PCB_CONSTRAINT_TYPE            type = PCB_CONSTRAINT_TYPE::UNDEFINED;
        std::vector<CONSTRAINT_MEMBER> members;
        std::optional<double>          value;
        bool                           driving = true;
        std::map<wxString, wxString>   customProperties;
    };

    /// Convert net code using the mapping table if available,
    /// otherwise returns unchanged net code if < 0 or if it's out of range
    inline int getNetCode( int aNetCode )
    {
        if( ( aNetCode >= 0 ) && ( aNetCode < (int) m_netCodes.size() ) )
            return m_netCodes[aNetCode];

        return aNetCode;
    }

    /**
     * Add aValue value in netcode mapping (m_netCodes) at \a aIndex.
     *
     * Ensure there is room in m_netCodes for that, and add room if needed.
     *
     * @param aIndex is the index ( expected >=0 )of the location to use in m_netCodes.
     * @param aValue is the netcode value to map.
     */
    void pushValueIntoMap( int aIndex, int aValue );

    /**
     * Clear and re-establish m_layerMap with the default layer names.
     *
     * m_layerMap will have some of its entries overwritten whenever a (new) board
     * is encountered.
     */
    void init();

    void checkpoint();

    /**
     * Create a mapping from the (short-lived) bug where layer names were translated.
     *
     * @todo Remove this once we support custom layer names.
     *
     * @param aMap string mapping from translated to English layer names.
     */
    void createOldLayerMapping( std::unordered_map< std::string, std::string >& aMap );

    /**
     * Skip the current token level, i.e search for the RIGHT parenthesis which closes the
     * current description.
     */
    void skipCurrent();

    void parseHeader();
    void parseGeneralSection();
    void parsePAGE_INFO();
    void parseTITLE_BLOCK();

    void parseLayers();

    /// Remap the appended layers onto the destination using m_layerMappingHandler, on mismatch.
    void remapAppendedLayers( const std::vector<LAYER>& aSourceLayers, const LSET& aDestInitialEnabled,
                              int aDestInitialCopperCount );
    void parseLayer( LAYER* aLayer );

    void parseBoardStackup();

    void parseSetup();

    void parseDrillSymbolProfile();
    void parseDefaults( BOARD_DESIGN_SETTINGS& aSettings );
    void parseDefaultTextDims( BOARD_DESIGN_SETTINGS& aSettings, int aLayer );
    void parseNETINFO_ITEM();
    void parseNETCLASS();
    void parseNET_CHAINS_SECTION();

    void parseTEARDROP_PARAMETERS( TEARDROP_PARAMETERS* tdParams );

    void parseTextBoxContent( PCB_TEXTBOX* aTextBox );

    void bakeTextBoxLib( PCB_TEXTBOX* aTextBox );

    /**
     * Parse a line ending definition from the token stream.
     *
     * @param aEnding A reference to the #LINE_ENDING structure to write to.
     */
    void parseLineEnding( LINE_ENDING& aEnding );

    PCB_SHAPE*           parsePCB_SHAPE( BOARD_ITEM* aParent );
    PCB_TEXT*            parsePCB_TEXT( BOARD_ITEM* aParent, PCB_TEXT* aBaseText = nullptr );
    bool                 parsePCB_TEXT_effects( PCB_TEXT* aText, PCB_TEXT* aBaseText = nullptr );
    PCB_REFERENCE_IMAGE* parsePCB_REFERENCE_IMAGE( BOARD_ITEM* aParent );
    PCB_TEXTBOX*         parsePCB_TEXTBOX( BOARD_ITEM* aParent );
    PCB_BARCODE*         parsePCB_BARCODE( BOARD_ITEM* aParent );
    PCB_TABLECELL*       parsePCB_TABLECELL( BOARD_ITEM* aParent );
    PCB_TABLE*           parsePCB_TABLE( BOARD_ITEM* aParent );
    /**
     * aAllowIdentity is false inside a drill chart's table_data, where the enclosing
     * form owns uuid, layer and lock state. A nested copy would silently win.
     * One token of a table's geometry and cells. False when the token is none of them, so a
     * drill chart can offer its own tokens first and share everything a table already reads.
     */
    bool                 parseTableBodyToken( PCB_TABLE* aTable, PCB_KEYS_T::T aToken,
                                              bool aAllowIdentity );
    void                 parseTableBody( PCB_TABLE* aTable, bool aAllowIdentity );

    /**
     * The body every generated table shares. Takes a new table of the kind being read and
     * leaves what only that kind carries to parseGeneratedTableExtra.
     */
    PCB_GENERATED_TABLE* parseGeneratedTable( std::unique_ptr<PCB_GENERATED_TABLE> aTable );

    /**
     * One token only aTable's kind carries. False when the token is not one of them.
     */
    bool                 parseGeneratedTableExtra( PCB_GENERATED_TABLE* aTable, PCB_KEYS_T::T aToken );

    DRILL_SPAN           parseDrillSpanBody();
    PCB_DRILL_MAP*       parsePCB_DRILL_MAP( BOARD_ITEM* aParent );
    PCB_DIMENSION_BASE*  parseDIMENSION( BOARD_ITEM* aParent );

    // Parse a footprint, but do not replace PARSE_ERROR with FUTURE_FORMAT_ERROR automatically.
    FOOTPRINT*  parseFOOTPRINT_unchecked( wxArrayString* aInitialComments = nullptr );
    void        parseFootprintStackup( FOOTPRINT& aFootprint );

    PAD*        parsePAD( FOOTPRINT* aParent = nullptr );
    void        parsePAD_primitives( PAD* aPad, PCB_LAYER_ID aLayer );
    void        parsePAD_option( PAD* aPad, PCB_LAYER_ID aLayer );
    void        parsePostMachining( PADSTACK::POST_MACHINING_PROPS& aProps );
    void        parsePadstack( PAD* aPad );

    PCB_TRACK*     parseARC();
    PCB_TRACK*     parsePCB_TRACK();
    PCB_VIA*       parsePCB_VIA();
    void           parseViastack( PCB_VIA* aVia );
    ZONE*          parseZONE( BOARD_ITEM_CONTAINER* aParent );
    PCB_TARGET*    parsePCB_TARGET();
    PCB_POINT*     parsePCB_POINT();
    PCB_GRID_ITEM* parsePCB_GRID_ITEM();
    BOARD*         parseBOARD();
    void           parseGROUP_members( GROUP_INFO& aGroupInfo );
    void           parseGROUP( BOARD_ITEM* aParent );
    void           parseCONSTRAINT( BOARD_ITEM* aParent );
    void           parseGENERATOR( BOARD_ITEM* aParent );
    void           parseGENERATOR_templates( GENERATOR_INFO& aGenInfo );

    // Parse a board, but do not replace PARSE_ERROR with FUTURE_FORMAT_ERROR automatically.
    BOARD*      parseBOARD_unchecked();

    /**
     * Parse the current token for the layer definition of a #BOARD_ITEM object.
     *
     * @param aMap is the LAYER_{NUM|MSK}_MAP to use for the lookup.
     * @return The result of the parsed #BOARD_ITEM layer or set designator.
     * @throw IO_ERROR if the layer is not valid.
     * @throw PARSE_ERROR if the layer syntax is incorrect.
     */
    PCB_LAYER_ID lookUpLayer( const LAYER_ID_MAP& aMap, bool aAllowUndefined = false );
    LSET lookUpLayerSet( const LSET_MAP& aMap );

    /**
     * Parse the layer definition of a #BOARD_ITEM object.
     *
     * @return The index the parsed #BOARD_ITEM layer.
     * @throw IO_ERROR if the layer is not valid.
     * @throw PARSE_ERROR if the layer syntax is incorrect.
     */
    PCB_LAYER_ID parseBoardItemLayer();

    /**
     * Parse the layers definition of a #BOARD_ITEM object.
     *
     * @return The mask of layers the parsed #BOARD_ITEM is on.
     * @throw IO_ERROR if any of the layers is not valid.
     * @throw PARSE_ERROR if the layers syntax is incorrect.
     */
    LSET parseBoardItemLayersAsMask();

     /**
     * Parse the layers definition of a #BOARD_ITEM object
     * that has a single copper layer and optional soldermask layer.
     *
     * @return The mask of layers the parsed #BOARD_ITEM is on.
     * @throw IO_ERROR if any of the layers is not valid.
     * @throw PARSE_ERROR if the layers syntax is incorrect.
     */
    LSET parseLayersForCuItemWithSoldermask();

    /**
     * Parse a coordinate pair (xy X Y) in board units (mm).
     *
     * The parser checks if the previous token was T_LEFT and parses the remainder of
     * the token syntax.  This is used when parsing a list of coordinate points.  This
     * way the parser can be used in either case.
     *
     * @return A wxPoint object containing the coordinate pair.
     * @throw PARSE_ERROR if the coordinate pair syntax is incorrect.
     */
    VECTOR2I parseXY();

    void parseXY( int* aX, int* aY );

    void parseMargins( int& aLeft, int& aTop, int& aRight, int& aBottom );

    void parseZoneDefaults( std::map<PCB_LAYER_ID, ZONE_LAYER_PROPERTIES>& aProperties );

    void parseZoneLayerProperty( std::map<PCB_LAYER_ID, ZONE_LAYER_PROPERTIES>& aProperties );

    std::pair<wxString, wxString> parseBoardProperty();

    void parseCustomProperty( EDA_ITEM* aItem );
    void parseCustomProperty( std::map<wxString, wxString>& aProps );

    void parseVariants();
    void parseFootprintVariant( FOOTPRINT* aFootprint );

    /**
     * Parses possible outline points and stores them into \p aPoly.  This accepts points
     * for DRAWSEGMENT polygons, EDGEMODULE polygons and ZONE_CONTAINER polygons.  Points
     * and arcs are added to the most recent outline
     *
     * @param aPoly polygon container to add points and arcs
     */
    void parseOutlinePoints( SHAPE_LINE_CHAIN& aPoly );

    /**
     * Parse the common settings for any object derived from #EDA_TEXT.
     *
     * @param aText A pointer to the #EDA_TEXT object to save the parsed settings into.
     * @throw PARSE_ERROR if the text syntax is not valid.
     */
    void parseEDA_TEXT( EDA_TEXT* aText );

    /**
     * Parse the render cache for any object derived from #EDA_TEXT.
     *
     * @param aText A pointer to the #EDA_TEXT object to save the parsed settings into.
     * @throw #PARSE_ERROR if the text syntax is not valid.
     */
    void parseRenderCache( EDA_TEXT* aText );

    FP_3DMODEL* parse3DModel( bool aFileNameAlreadyParsed = false );

    /**
     * Parse the current token as an ASCII numeric string with possible leading
     * whitespace into a double precision floating point number.
     *
     * @return The result of the parsed token.
     * @throw IO_ERROR if an error occurs attempting to convert the current token.
     */

    int parseBoardUnits();

    int parseBoardUnits( const char* aExpected, EDA_DATA_TYPE aDataType );

    inline int parseBoardUnits( const PCB_KEYS_T::T aToken, const EDA_DATA_TYPE aDataType = EDA_DATA_TYPE::DISTANCE )
    {
        return parseBoardUnits( GetTokenText( aToken ), aDataType );
    }

    inline int parseInt()
    {
        return (int)strtol( CurText(), nullptr, 10 );
    }

    inline int parseInt( const char* aExpected )
    {
        NeedNUMBER( aExpected );
        return parseInt();
    }

    inline long parseHex()
    {
        NextTok();
        return strtol( CurText(), nullptr, 16 );
    }

    bool parseBool();

    std::optional<bool> parseOptBool();

    /**
     * Parses a boolean flag inside a list that existed before boolean normalization.
     *
     * For example, this will handle both (legacy_teardrops) and (legacy_teardrops yes).
     * Call this after parsing the T_legacy_teardrops, and aDefaultValue will be returned for the
     * first case, or true will be returned for the second case.
     *
     * @param aDefaultValue will be returned if the end of the list is encountered as the next token
     * @return the parsed boolean
     */
    bool parseMaybeAbsentBool( bool aDefaultValue );

    std::pair<std::optional<bool>, std::optional<bool>> parseFrontBackOptBool( bool aAllowLegacyFormat = false );

    void parseNet( BOARD_CONNECTED_ITEM* aItem );

    /*
     * @return if m_appendToExisting, returns new KIID(), otherwise returns CurStr() as KIID.
     */
    KIID CurStrToKIID();

    /**
     * Called after parsing a footprint definition or board to build the group membership
     * lists.
     */
    void resolveGroups( BOARD_ITEM* aParent );
    void resolveConstraints( BOARD_ITEM* aParent );

    /// Resolve the fonts, groups and constraints of a fully parsed board or footprint
    void finishItem( BOARD_ITEM* aItem );

    /// The type of progress bar timeout
    using TIMEOUT = std::chrono::milliseconds;

    /// The clock used for the timestamp (guaranteed to be monotonic).
    using CLOCK = std::chrono::steady_clock;

    /// The type of the time stamps.
    using TIME_PT = std::chrono::time_point<CLOCK>;

    BOARD*              m_board;
    LAYER_ID_MAP        m_layerIndices;     ///< map layer name to it's index
    LSET_MAP            m_layerMasks;       ///< map layer names to their masks
    std::set<wxString>  m_undefinedLayers;  ///< set of layers not defined in layers section
    std::vector<int>    m_netCodes;         ///< net codes mapping for boards being loaded
    bool                m_tooRecent;        ///< true if version parses as later than supported
    int                 m_requiredVersion;  ///< set to the KiCad format version this board requires
    wxString            m_generatorVersion; ///< Set to the generator version this board requires
    bool                m_appendToExisting; ///< reading into an existing board; reset UUIDs
    bool                m_preserveDestinationStackup; ///< append keeps destination stackup
    LAYER_MAPPING_HANDLER m_layerMappingHandler;        ///< optional remap of appended layers onto dest

    /// if resetting UUIDs, record new ones to update groups with.
    KIID_MAP            m_resetKIIDMap;
    std::set<KIID>      m_linkedZones;       ///< Zones read with a link set or anchor
    std::set<KIID>      m_teardropUuids;     ///< UUIDs derived for teardrops, which the file omits

    bool                m_showLegacySegmentZoneWarning;
    bool                m_showLegacy5ZoneWarning;

    PROGRESS_REPORTER*  m_progressReporter;  ///< optional; may be nullptr
    TIME_PT             m_lastProgressTime;  ///< for progress reporting
    unsigned            m_lineCount;         ///< for progress reporting

    std::vector<GROUP_INFO>      m_groupInfos;
    std::vector<GENERATOR_INFO>  m_generatorInfos;
    std::vector<CONSTRAINT_INFO> m_constraintInfos;

    std::function<bool( wxString aTitle, int aIcon, wxString aMsg, wxString aAction )> m_queryUserCallback;

    std::vector<wxString>       m_parseWarnings;    ///< Non-fatal warnings collected during parsing
};


#endif    // _PCBNEW_PARSER_H_
