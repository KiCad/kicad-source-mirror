/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2020-2021 Roberto Fernandez Bautista <roberto.fer.bau@gmail.com>
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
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

/**
 * @file cadstar_pcb_archive_parser.cpp
 * @brief Reads in a CADSTAR Schematic Archive (*.csa) file
 */

#ifndef CADSTAR_SCH_ARCHIVE_PARSER_H_
#define CADSTAR_SCH_ARCHIVE_PARSER_H_

#include <io/cadstar/cadstar_archive_parser.h>


/**
 * @brief Represents a CADSTAR Schematic Archive (*.csa) file
 */
class CADSTAR_SCH_ARCHIVE_PARSER : public CADSTAR_ARCHIVE_PARSER
{
public:
    explicit CADSTAR_SCH_ARCHIVE_PARSER( const wxString& aFilename ) :
            CADSTAR_ARCHIVE_PARSER(),
            m_Filename( aFilename ),
            m_Header(),
            m_Assignments(),
            m_KiCadUnitDivider( 10 ),
            m_rootNode( nullptr )
    {
    }

    virtual ~CADSTAR_SCH_ARCHIVE_PARSER()
    {
        delete m_rootNode;
    }

    /**
     * @brief Parses the file
     * @throw IO_ERROR if file could not be opened or there was
     * an error while parsing
     */
    void Parse();


    typedef wxString TERMINALCODE_ID;
    typedef wxString SYMBOL_ID;
    typedef wxString BUS_ID;
    typedef wxString BLOCK_ID;
    typedef wxString SHEET_NAME;


    enum class TERMINAL_SHAPE_TYPE
    {
        ANNULUS,
        BOX,
        BULLET,
        CIRCLE, ///< Keyword "ROUND"
        CROSS,
        DIAMOND,
        FINGER,
        OCTAGON,
        PLUS,
        POINTER,
        RECTANGLE,
        ROUNDED_RECT, ///< Keyword "ROUNDED"
        SQUARE,
        STAR,
        TRIANGLE,
        UNDEFINED ///< Only used for error checking (not a real shape)
    };


    static TERMINAL_SHAPE_TYPE ParseTermShapeType( const wxString& aShapeStr );


    struct TERMINAL_SHAPE : PARSER
    {
        TERMINAL_SHAPE_TYPE ShapeType;
        long                Size            = UNDEFINED_VALUE;
        // Note in the CADSTAR GUI, it only talks about "length", but the file seems to
        // split it in "left length" and "right length" (similar to PADCODE in the PCB)
        // for some terminal shapes such as RECTANGLE but not for others, such as TRIANGLE
        long                LeftLength      = UNDEFINED_VALUE; ///< Might also be total length
        long                RightLength     = UNDEFINED_VALUE; ///< Could be blank
        long                InternalFeature = UNDEFINED_VALUE;
        long                OrientAngle     = 0; ///< 1/1000 of a Degree

        static bool IsTermShape( XNODE* aNode );
        void        Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct TERMINALCODE : PARSER
    {
        TERMINALCODE_ID ID;
        wxString        Name;
        TERMINAL_SHAPE  Shape;
        bool            Filled = false;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct CODEDEFS_SCM : CADSTAR_ARCHIVE_PARSER::CODEDEFS
    {
        std::map<TERMINALCODE_ID, TERMINALCODE> TerminalCodes;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct ASSIGNMENTS_SCM : PARSER
    {
        CODEDEFS_SCM m_Codedefs;
        GRIDS        m_Grids;
        SETTINGS     m_Settings;
        bool         m_NetclassEditAttributeSettings     = false; //< Unclear what this does
        bool         m_SpacingclassEditAttributeSettings = false; //< Unclear what this does

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct TERMINAL : PARSER
    {
        TERMINAL_ID     m_ID;
        TERMINALCODE_ID m_TerminalCodeID;
        POINT           m_Position; ///< Pad position within the component's coordinate frame.
        long            m_OrientAngle = 0;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct PIN_NUM_LABEL_LOC : CADSTAR_ARCHIVE_PARSER::ATTRIBUTE_LOCATION
    {
        TERMINAL_ID m_TerminalID;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct SYMDEF_SCM : CADSTAR_ARCHIVE_PARSER::SYMDEF
    {
        std::map<TERMINAL_ID, TERMINAL>          m_Terminals;
        std::map<TERMINAL_ID, PIN_NUM_LABEL_LOC> m_PinLabelLocations;
        std::map<TERMINAL_ID, PIN_NUM_LABEL_LOC> m_PinNumberLocations;


        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct LIBRARY_SCM : PARSER
    {
        std::map<SYMDEF_ID, SYMDEF_SCM> m_SymbolDefinitions;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct SHEETS : PARSER
    {
        std::map<LAYER_ID, SHEET_NAME> m_SheetNames;
        std::vector<LAYER_ID>          m_SheetOrder; ///< A vector to also store the order in which
                                                   ///< sheets are to be displayed

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct COMP : PARSER
    {
        wxString           m_Designator  = wxEmptyString;
        bool               m_ReadOnly    = false;
        bool               m_HasLocation = false;
        ATTRIBUTE_LOCATION m_AttrLoc;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct PARTREF : PARSER
    {
        PART_ID            m_RefID       = wxEmptyString;
        bool               m_ReadOnly    = false;
        bool               m_HasLocation = false;
        ATTRIBUTE_LOCATION m_AttrLoc;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct TERMATTR : PARSER
    {
        TERMINAL_ID                  m_TerminalID;
        std::vector<ATTRIBUTE_VALUE> m_Attributes;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct SYMPINNAME_LABEL : PARSER
    {
        TERMINAL_ID        m_TerminalID;
        wxString           m_NameOrLabel;
        bool               m_HasLocation = false;
        ATTRIBUTE_LOCATION m_AttrLoc;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct SYMBOLVARIANT : PARSER
    {
        enum class TYPE
        {
            GLOBALSIGNAL,
            SIGNALREF,
            TESTPOINT
            //TODO: there might be others
        };

        TYPE     m_Type;
        wxString m_Reference = wxEmptyString;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct SIGNALREFERENCELINK : CADSTAR_ARCHIVE_PARSER::ATTRIBUTE_LOCATION
    {
        wxString m_Text;   ///< This contains the numbers of the other sheets where the
                           ///< signal reference is present separated by commas

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct SYMBOL : PARSER
    {
        struct PIN_NUM : PARSER
        {
            TERMINAL_ID        m_TerminalID;
            long               m_PinNum;
            bool               m_HasLocation = false;
            ATTRIBUTE_LOCATION m_AttrLoc;

            void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
        };

        SYMBOL_ID     m_ID;
        SYMDEF_ID     m_SymdefID;
        LAYER_ID      m_LayerID; ///< Sheet on which symbol is located
        POINT         m_Origin;
        GROUP_ID      m_GroupID = wxEmptyString; ///< If not empty, this symbol is part of a group
        REUSEBLOCKREF m_ReuseBlockRef;
        long          m_OrientAngle = 0;
        bool          m_Mirror      = false;
        bool          m_Fixed       = false;
        long          m_ScaleRatioNumerator = 1; ///< Symbols can be arbitrarily scaled in CADSTAR
        long          m_ScaleRatioDenominator = 1;
        READABILITY   m_Readability = READABILITY::BOTTOM_TO_TOP;

        bool          m_IsComponent = false;
        COMP          m_ComponentRef;
        bool          m_HasPartRef = false;
        PARTREF       m_PartRef;
        bool          m_PartNameVisible = true;
        GATE_ID       m_GateID; ///< The gate this symbol represents within the associated Part

        bool                m_IsSymbolVariant = false;
        SYMBOLVARIANT       m_SymbolVariant;
        SIGNALREFERENCELINK m_SigRefLink;     ///< Signal References (a special form of global signal)
                                              ///< have annotations showing the location of all the
                                              ///< other sheets where the signal is present

        SYMBOL_ID  m_VariantParentSymbolID = wxEmptyString;
        VARIANT_ID m_VariantID             = wxEmptyString;

        std::map<TERMINAL_ID, TERMATTR>         m_TerminalAttributes;
        std::map<TERMINAL_ID, SYMPINNAME_LABEL> m_PinLabels;    ///< Equivalent to KiCad's Pin Name
        std::map<TERMINAL_ID, SYMPINNAME_LABEL> m_PinNames;     ///< Identifier of the pin in the PCB
                                                                ///< Equivalent to KiCad's Pin Number
        std::map<TERMINAL_ID, PIN_NUM>          m_PinNumbers;   ///< This seems to only appear in older
                                                                ///< designs and is similar to PinNames
                                                                ///< but only allowing numerical values
        std::map<ATTRIBUTE_ID, ATTRIBUTE_VALUE> m_AttributeValues;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    /**
     * @brief Net name or bus name label
     */
    struct SIGLOC : CADSTAR_ARCHIVE_PARSER::ATTRIBUTE_LOCATION
    {
        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct BUS : PARSER
    {
        BUS_ID      m_ID;
        LINECODE_ID m_LineCodeID;
        LAYER_ID    m_LayerID; ///< Sheet on which bus is located
        SHAPE       m_Shape;
        wxString    m_Name        = wxEmptyString;
        bool        m_HasBusLabel = false;
        SIGLOC      m_BusLabel;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct BLOCK : PARSER
    {
        enum class TYPE
        {
            CLONE, ///< the block is referring to the sheet it is on.
            PARENT,
            CHILD
        };

        BLOCK_ID           m_ID;
        TYPE               m_Type; ///< Determines what the associated layer is, whether parent, child or clone
        LAYER_ID           m_LayerID = wxEmptyString; ///< The sheet block is on (TODO: verify this is true)
        LAYER_ID           m_AssocLayerID  = wxEmptyString; ///< Parent or Child linked sheet
        wxString           m_Name          = wxEmptyString;
        bool               m_HasBlockLabel = false;
        ATTRIBUTE_LOCATION m_BlockLabel;

        std::map<TERMINAL_ID, TERMINAL> m_Terminals;
        std::map<FIGURE_ID, FIGURE>     Figures;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct NET_SCH : CADSTAR_ARCHIVE_PARSER::NET
    {
        struct JUNCTION_SCH : CADSTAR_ARCHIVE_PARSER::NET::JUNCTION ///< "JPT" nodename.
        {
            TERMINALCODE_ID m_TerminalCodeID; ///< Usually a circle, but size can be varied
            bool            m_HasNetLabel = false;
            SIGLOC          m_NetLabel;

            void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
        };

        struct SYM_TERM : PARSER ///< "TERM" nodename (represents a pin in a SCH symbol)
        {
            NETELEMENT_ID m_ID; ///< First character is "P"
            SYMBOL_ID     m_SymbolID;
            TERMINAL_ID   m_TerminalID;
            bool          m_HasNetLabel = false;
            SIGLOC        m_NetLabel;

            void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
        };

        struct BUS_TERM : PARSER ///< "BUSTERM" nodename (represents a connection to a bus)
        {
            NETELEMENT_ID m_ID; ///< First two characters "BT"
            BUS_ID        m_BusID;
            POINT         m_FirstPoint;  ///< Point on the bus itself
            POINT         m_SecondPoint; ///< Start point for any wires
            bool          m_HasNetLabel = false;
            SIGLOC        m_NetLabel;

            void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
        };

        struct BLOCK_TERM : PARSER ///< "BLOCKTERM" nodename (represents a connection to a block)
        {
            NETELEMENT_ID m_ID; ///< First four characters "BLKT"
            BLOCK_ID      m_BlockID;
            TERMINAL_ID   m_TerminalID;
            bool          m_HasNetLabel = false;
            SIGLOC        m_NetLabel;

            void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
        };


        struct DANGLER : PARSER ///< "DANGLER" nodename (represents a dangling wire)
        {
            NETELEMENT_ID   m_ID; ///< First character "D"
            TERMINALCODE_ID m_TerminalCodeID;
            LAYER_ID        m_LayerID;
            POINT           m_Position;
            bool            m_HasNetLabel = false;
            SIGLOC          m_NetLabel;

            void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
        };

        struct CONNECTION_SCH : CADSTAR_ARCHIVE_PARSER::NET::CONNECTION ///< "CONN" nodename
        {
            LAYER_ID            m_LayerID; ///< Sheet on which the connection is drawn
            std::vector<VERTEX> m_Path;
            GROUP_ID            m_GroupID = wxEmptyString;
            REUSEBLOCKREF       m_ReuseBlockRef;
            LINECODE_ID         m_ConnectionLineCode;

            void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
        };

        std::map<NETELEMENT_ID, JUNCTION_SCH> m_Junctions;
        std::map<NETELEMENT_ID, SYM_TERM>     m_Terminals;
        std::map<NETELEMENT_ID, BUS_TERM>     m_BusTerminals;
        std::map<NETELEMENT_ID, BLOCK_TERM>   m_BlockTerminals;
        std::map<NETELEMENT_ID, DANGLER>      m_Danglers;
        std::vector<CONNECTION_SCH>           m_Connections;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };


    struct CADSTAR_SCHEMATIC : PARSER
    {
        std::map<GROUP_ID, GROUP>                               m_Groups;
        std::map<REUSEBLOCK_ID, REUSEBLOCK>                     m_ReuseBlocks;
        std::map<FIGURE_ID, FIGURE>                             m_Figures;
        std::map<SYMBOL_ID, SYMBOL>                             m_Symbols;
        std::map<BUS_ID, BUS>                                   m_Buses;
        std::map<BLOCK_ID, BLOCK>                               m_Blocks;
        std::map<NET_ID, NET_SCH>                               m_Nets;
        std::map<TEXT_ID, TEXT>                                 m_Texts;
        std::map<DOCUMENTATION_SYMBOL_ID, DOCUMENTATION_SYMBOL> m_DocumentationSymbols;
        VARIANT_HIERARCHY                                       m_VariantHierarchy;
        std::map<ATTRIBUTE_ID, ATTRIBUTE_VALUE>                 m_AttributeValues;

        void Parse( XNODE* aNode, PARSER_CONTEXT* aContext ) override;
    };

    wxString          m_Filename;
    HEADER            m_Header;
    ASSIGNMENTS_SCM   m_Assignments;
    LIBRARY_SCM       m_Library;
    PARTS             m_Parts;
    SHEETS            m_Sheets;
    CADSTAR_SCHEMATIC m_Schematic;
    ATTRCOLORS        m_AttrColors;
    PARTNAMECOL       m_SymbolPartNameColor;

    int               m_KiCadUnitDivider; ///<Use this value to convert units in this CSA file to KiCad units

private:
    XNODE*            m_rootNode; // Currently parsed root node

}; //CADSTAR_SCH_ARCHIVE_PARSER

#endif // CADSTAR_SCH_ARCHIVE_PARSER_H_
