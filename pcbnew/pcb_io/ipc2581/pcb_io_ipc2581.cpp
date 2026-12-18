/**
* This program source code file is part of KiCad, a free EDA CAD application.
*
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

#include "pcb_io_ipc2581.h"
#include "ipc2581_avl_order.h"
#include "ipc2581_types.h"

#include <base_units.h>
#include <bezier_curves.h>
#include <board.h>
#include <board_design_settings.h>
#include <board_stackup_manager/stackup_predefined_prms.h>
#include <build_version.h>
#include <callback_gal.h>
#include <connectivity/connectivity_data.h>
#include <connectivity/connectivity_algo.h>
#include <convert_basic_shapes_to_polygon.h>
#include <exporters/fab_model/fab_layer_index.h>
#include <exporters/fab_model/fab_net_names.h>
#include <exporters/fab_model/fab_test_points.h>
#include <exporters/fab_model/fab_component_row.h>
#include <exporters/fab_model/fab_drill.h>
#include <exporters/fab_model/fab_drill_model.h>
#include <exporters/fab_model/fab_pin.h>
#include <exporters/fab_model/fab_stackup.h>
#include <exporters/fab_model/fab_pad_geometry.h>
#include <font/font.h>
#include <footprint.h>
#include <hash.h>
#include <hash_eda.h>
#include <padstack.h>
#include <pad.h>
#include <drill/drill_enumerator.h>
#include <pcb_dimension.h>
#include <pcb_field.h>
#include <pcb_shape.h>
#include <pcb_textbox.h>
#include <pcb_track.h>
#include <pgm_base.h>
#include <progress_reporter.h>
#include <settings/settings_manager.h>
#include <scoped_set_reset.h>
#include <string_utils.h>
#include <wx_fstream_progress.h>

#include <geometry/shape_line_chain.h>
#include <geometry/shape_poly_set.h>
#include <geometry/shape_segment.h>
#include <geometry/shape_ellipse.h>

#include <wx/log.h>
#include <wx/numformatter.h>
#include <functional>

#include <ki_exception.h>
#include <wx/stream.h>
#include <wx/xml/xml.h>
#include <properties/property.h>
#include <properties/property_mgr.h>


/**
 * Flag to enable IPC-2581 debugging output.
 *
 * @ingroup trace_env_vars
 */
static const wxChar traceIpc2581[] = wxT( "KICAD_IPC_2581" );


// Extend the padstack identity with secondary/tertiary drill (backdrill) and
// post-machining data so pads/vias with identical geometry but different
// backdrill configuration do not collapse onto the same padstack entry.
static void mixBackdrillIntoPadstackHash( size_t& aHash, const PADSTACK& aPadstack )
{
    auto mixDrill =
            [&]( const PADSTACK::DRILL_PROPS& aDrill )
            {
                hash_combine( aHash, static_cast<int>( aDrill.start ),
                              static_cast<int>( aDrill.end ), aDrill.size.x, aDrill.size.y,
                              static_cast<int>( aDrill.shape ), aDrill.is_capped.has_value(),
                              aDrill.is_capped.value_or( false ), aDrill.is_filled.has_value(),
                              aDrill.is_filled.value_or( false ) );
            };

    auto mixPostMachining =
            [&]( const PADSTACK::POST_MACHINING_PROPS& aPost )
            {
                hash_combine( aHash, aPost.mode.has_value(),
                              static_cast<int>(
                                      aPost.mode.value_or( PAD_DRILL_POST_MACHINING_MODE::UNKNOWN ) ),
                              aPost.size, aPost.depth, aPost.angle );
            };

    mixDrill( aPadstack.SecondaryDrill() );
    mixDrill( aPadstack.TertiaryDrill() );
    mixPostMachining( aPadstack.FrontPostMachining() );
    mixPostMachining( aPadstack.BackPostMachining() );
}


static size_t ipcPadstackHash( const PCB_VIA* aVia, const DRILL_OPERATION* aOperation )
{
    size_t hash = hash_fp_item( aVia, 0 );
    mixBackdrillIntoPadstackHash( hash, aVia->Padstack() );

    if( aOperation )
    {
        hash_combine( hash, aOperation->m_Filled, aOperation->m_Capped,
                      aOperation->m_TopCovered, aOperation->m_BottomCovered,
                      aOperation->m_TopPlugged, aOperation->m_BottomPlugged,
                      aOperation->m_TopTented, aOperation->m_BottomTented );
    }

    return hash;
}


static size_t ipcPadstackHash( const PAD* aPad )
{
    size_t hash = hash_fp_item( aPad, 0 );
    mixBackdrillIntoPadstackHash( hash, aPad->Padstack() );

    // The padstack definition emits one entry per layer in the pad's layer set, and the mask
    // and paste entries include the per-side margins.  Neither is captured by hash_fp_item(),
    // so mix them in to keep distinct padstacks from collapsing onto a single definition.
    hash_combine( hash, std::hash<BASE_SET>{}( aPad->GetLayerSet() ) );
    hash_combine( hash, aPad->GetSolderMaskExpansion( F_Mask ), aPad->GetSolderMaskExpansion( B_Mask ) );

    VECTOR2I frontPaste = aPad->GetSolderPasteMargin( F_Paste );
    VECTOR2I backPaste = aPad->GetSolderPasteMargin( B_Paste );
    hash_combine( hash, frontPaste.x, frontPaste.y, backPaste.x, backPaste.y );

    return hash;
}


// XML 1.0 cannot carry C0 controls other than tab, LF and CR, even as character references
// Surrogates pass through because UTF-16 builds iterate them as separate units
static wxString stripInvalidXmlChars( const wxString& aText )
{
    wxString out;
    out.reserve( aText.length() );

    for( wxUniChar c : aText )
    {
        const wxUint32 v = c.GetValue();

        if( v == 0x9 || v == 0xA || v == 0xD || ( v >= 0x20 && v <= 0xFFFD )
            || ( v >= 0x10000 && v <= 0x10FFFF ) )
        {
            out += c;
        }
    }

    return out;
}


static void sanitizeXmlTree( wxXmlNode* aNode )
{
    for( ; aNode; aNode = aNode->GetNext() )
    {
        for( wxXmlAttribute* attr = aNode->GetAttributes(); attr; attr = attr->GetNext() )
            attr->SetValue( stripInvalidXmlChars( attr->GetValue() ) );

        if( aNode->GetType() == wxXML_TEXT_NODE || aNode->GetType() == wxXML_CDATA_SECTION_NODE )
            aNode->SetContent( stripInvalidXmlChars( aNode->GetContent() ) );

        sanitizeXmlTree( aNode->GetChildren() );
    }
}


/**
 * Map KiCad surface finish strings to IPC-6012 surfaceFinishType enum.
 */
static const std::map<wxString, surfaceFinishType> surfaceFinishMap =
{
    { wxEmptyString,             surfaceFinishType::NONE },
    { wxT( "ENIG" ),             surfaceFinishType::ENIG_N },
    { wxT( "ENEPIG" ),           surfaceFinishType::ENEPIG_N },
    { wxT( "HAL SNPB" ),         surfaceFinishType::S },
    { wxT( "HAL LEAD-FREE" ),    surfaceFinishType::S },
    { wxT( "HARD GOLD" ),        surfaceFinishType::G },
    { wxT( "IMMERSION TIN" ),    surfaceFinishType::ISN },
    { wxT( "IMMERSION NICKEL" ), surfaceFinishType::N },
    { wxT( "IMMERSION SILVER" ), surfaceFinishType::IAG },
    { wxT( "IMMERSION GOLD" ),   surfaceFinishType::DIG },
    { wxT( "HT_OSP" ),           surfaceFinishType::HT_OSP },
    { wxT( "OSP" ),              surfaceFinishType::OSP },
    { wxT( "NONE" ),             surfaceFinishType::NONE },
    { wxT( "NOT SPECIFIED" ),    surfaceFinishType::NONE },
    { wxT( "USER DEFINED" ),     surfaceFinishType::NONE },
};


/**
 * Map surfaceFinishType enum to IPC-2581 XML string values.
 */
static const std::map<surfaceFinishType, wxString> surfaceFinishTypeToString =
{
    { surfaceFinishType::ENIG_N,   wxT( "ENIG-N" ) },
    { surfaceFinishType::ENEPIG_N, wxT( "ENEPIG-N" ) },
    { surfaceFinishType::OSP,      wxT( "OSP" ) },
    { surfaceFinishType::HT_OSP,   wxT( "HT_OSP" ) },
    { surfaceFinishType::IAG,      wxT( "IAg" ) },
    { surfaceFinishType::ISN,      wxT( "ISn" ) },
    { surfaceFinishType::G,        wxT( "G" ) },
    { surfaceFinishType::N,        wxT( "N" ) },
    { surfaceFinishType::DIG,      wxT( "DIG" ) },
    { surfaceFinishType::S,        wxT( "S" ) },
    { surfaceFinishType::OTHER,    wxT( "OTHER" ) },
};


static surfaceFinishType getSurfaceFinishType( const wxString& aFinish )
{
    auto it = surfaceFinishMap.find( aFinish.Upper() );
    return ( it != surfaceFinishMap.end() ) ? it->second : surfaceFinishType::OTHER;
}


PCB_IO_IPC2581::~PCB_IO_IPC2581()
{
    clearLoadedFootprints();
    delete m_xml_doc;
}


void PCB_IO_IPC2581::clearLoadedFootprints()
{
    for( FOOTPRINT* fp : m_loaded_footprints )
        delete fp;

    m_loaded_footprints.clear();
}


std::vector<FOOTPRINT*> PCB_IO_IPC2581::GetImportedCachedLibraryFootprints()
{
    std::vector<FOOTPRINT*> retval;

    for( FOOTPRINT* fp : m_loaded_footprints )
        retval.push_back( static_cast<FOOTPRINT*>( fp->Clone() ) );

    return retval;
}


void PCB_IO_IPC2581::insertNode( wxXmlNode* aParent, wxXmlNode* aNode )
{
    // insertNode places the node at the start of the list of children

    if( aParent->GetChildren() )
        aNode->SetNext( aParent->GetChildren() );
    else
        aNode->SetNext( nullptr );

    aParent->SetChildren( aNode );
    aNode->SetParent( aParent );
    m_total_bytes += 2 * aNode->GetName().size() + 5;
}


void PCB_IO_IPC2581::insertNodeAfter( wxXmlNode* aPrev, wxXmlNode* aNode )
{
    // insertNode places the node directly after aPrev

    wxCHECK( aPrev, /* void */ );

    aNode->SetNext( aPrev->GetNext() );
    aPrev->SetNext( aNode );
    aNode->SetParent( aPrev->GetParent() );
    m_total_bytes += 2 * aNode->GetName().size() + 5;
}


void PCB_IO_IPC2581::deleteNode( wxXmlNode*& aNode )
{
    // When deleting a node, invalidate the appendNode optimization cache if it points
    // to the node being deleted or any of its descendants
    if( m_lastAppendedNode )
    {
        wxXmlNode* check = m_lastAppendedNode;

        while( check )
        {
            if( check == aNode )
            {
                m_lastAppendedNode = nullptr;
                break;
            }

            check = check->GetParent();
        }
    }

    if( aNode->GetParent() )
        aNode->GetParent()->RemoveChild( aNode );

    delete aNode;
    aNode = nullptr;
}


wxXmlNode* PCB_IO_IPC2581::insertNode( wxXmlNode* aParent, const wxString& aName )
{
    // Opening tag, closing tag, brackets and the closing slash
    m_total_bytes += 2 * aName.size() + 5;
    wxXmlNode* node = new wxXmlNode( wxXML_ELEMENT_NODE, aName );
    insertNode( aParent, node );
    return node;
}


void PCB_IO_IPC2581::appendNode( wxXmlNode* aParent, wxXmlNode* aNode )
{
    // AddChild iterates through the entire list of children, so we want to avoid
    // that if possible.  When we share a parent and our next sibling is null,
    // then we are the last child and can just append to the end of the list.

    if( m_lastAppendedNode && m_lastAppendedNode->GetParent() == aParent
        && m_lastAppendedNode->GetNext() == nullptr )
    {
        aNode->SetParent( aParent );
        m_lastAppendedNode->SetNext( aNode );
    }
    else
    {
        aParent->AddChild( aNode );
    }

    m_lastAppendedNode = aNode;

    // Opening tag, closing tag, brackets and the closing slash
    m_total_bytes += 2 * aNode->GetName().size() + 5;
}


wxXmlNode* PCB_IO_IPC2581::appendNode( wxXmlNode* aParent, const wxString& aName )
{
    wxXmlNode* node = new wxXmlNode( wxXML_ELEMENT_NODE, aName );

    appendNode( aParent, node );
    return node;
}


wxString PCB_IO_IPC2581::sanitizeId( const wxString& aStr ) const
{
    wxString str;

    if( m_revision == IPC2581::REVISION::C )
    {
        str = stripInvalidXmlChars( aStr );
        str.Replace( wxT( ":" ), wxT( "_" ) );
    }
    else
    {
        for( wxString::const_iterator iter = aStr.begin(); iter != aStr.end(); ++iter )
        {
            if( !m_acceptable_chars.count( *iter ) )
                str.Append( '_' );
            else
                str.Append( *iter );
        }
    }

    return str;
}


wxString PCB_IO_IPC2581::genString( const wxString& aStr, const char* aPrefix ) const
{
    // Build a key using the prefix and original string so that repeated calls for the same
    // element return the same generated name.
    wxString key = aPrefix ? wxString( aPrefix ) + wxT( ":" ) + aStr : aStr;

    auto it = m_generated_names.find( key );

    if( it != m_generated_names.end() )
        return it->second;

    wxString str = sanitizeId( aStr );

    wxString base = str;
    wxString name = base;
    int      suffix = 1;
    // Designators and OEM part numbers use separate schema keys; other names share one set
    wxString            prefix = aPrefix ? wxString( aPrefix ) : wxString();
    bool                ownSet = prefix == wxS( "CMP" ) || prefix == wxS( "REF" );
    std::set<wxString>& names = m_element_names[ownSet ? prefix : wxString()];

    while( names.count( name ) )
        name = wxString::Format( "%s_%d", base, suffix++ );

    names.insert( name );
    m_generated_names[key] = name;

    return name;
}


wxString PCB_IO_IPC2581::genLayerString( PCB_LAYER_ID aLayer, const char* aPrefix ) const
{
    return genString( m_board->GetLayerName( aLayer ), aPrefix );
}


wxString PCB_IO_IPC2581::stackupLayerName( const BOARD_STACKUP_ITEM* aItem, int aSublayerId, const char* aPrefix ) const
{
    wxString name;

    if( aItem->GetType() == BS_ITEM_TYPE_DIELECTRIC )
    {
        name = wxString::Format( "DIELECTRIC_%d", aItem->GetDielectricLayerId() );
    }
    else
    {
        name = aItem->GetLayerName();

        if( name.IsEmpty() && IsValidLayer( aItem->GetBrdLayerId() ) )
            name = m_board->GetLayerName( aItem->GetBrdLayerId() );
    }

    if( aSublayerId > 0 )
        name += wxString::Format( "_%d", aSublayerId );

    return genString( name, aPrefix );
}


wxString PCB_IO_IPC2581::genLayersString( PCB_LAYER_ID aTop, PCB_LAYER_ID aBottom, const char* aPrefix ) const
{
    return genString( wxString::Format( wxS( "%s_%s" ),
                                        m_board->GetLayerName( aTop ),
                                        m_board->GetLayerName( aBottom ) ), aPrefix );
}


wxString PCB_IO_IPC2581::pinName( const PAD* aPad ) const
{
    FOOTPRINT* footprint = aPad->GetParentFootprint();
    size_t index = 0;

    if( ( aPad->GetAttribute() == PAD_ATTRIB::NPTH || aPad->GetNumber().IsEmpty() ) && footprint )
    {
        for( ; index < footprint->Pads().size(); ++index )
        {
            if( footprint->Pads()[index] == aPad )
            {
                break;
            }
        }
    }

    // Pins are scoped per-package, so we only sanitize; uniqueness is handled by
    // the per-package pin_nodes map in addPackage().
    return sanitizeId( MakeFabPin( *aPad, index ).m_name );
}


wxString PCB_IO_IPC2581::componentName( FOOTPRINT* aFootprint )
{
    auto tryInsert =
            [&]( const wxString& aName )
            {
                if( m_footprint_refdes_dict.count( aName ) )
                {
                    if( m_footprint_refdes_dict.at( aName ) != aFootprint )
                        return false;
                }
                else
                {
                    m_footprint_refdes_dict.insert( { aName, aFootprint } );
                }

                return true;
            };

    if( m_footprint_refdes_reverse_dict.count( aFootprint ) )
        return m_footprint_refdes_reverse_dict.at( aFootprint );

    // Component@refDes and Bom/BomItem/RefDes@name are mandatory
    // Thus the export replaces the designator and does not remove it
    if( m_omitRefDes )
    {
        auto [it, inserted] = m_anon_refdes_dict.emplace( aFootprint, wxString() );

        if( inserted )
            it->second = wxString::Format( "CMP_%zu", m_anon_refdes_dict.size() );

        return it->second;
    }

    wxString ref = aFootprint->GetReference();

    if( ref.IsEmpty() )
        ref = wxT( "NOREF_" ) + aFootprint->m_Uuid.AsString().Left( 8 );

    wxString baseName = genString( ref, "CMP" );
    wxString name = baseName;
    int      suffix = 1;

    while( !tryInsert( name ) )
        name = wxString::Format( "%s_%d", baseName, suffix++ );

    m_footprint_refdes_reverse_dict[aFootprint] = name;

    return name;
}


wxString PCB_IO_IPC2581::floatVal( double aVal, int aSigFig ) const
{
    return FormatTrimmedDecimal( aVal, aSigFig == -1 ? m_sigfig : aSigFig );
}


void PCB_IO_IPC2581::addXY( wxXmlNode* aNode, const VECTOR2I& aVec, const char* aXName, const char* aYName )
{
    if( aXName )
        addAttribute( aNode,  aXName, floatVal( m_scale * aVec.x ) );
    else
        addAttribute( aNode,  "x", floatVal( m_scale * aVec.x ) );

    if( aYName )
        addAttribute( aNode,  aYName, floatVal( -m_scale * aVec.y ) );
    else
        addAttribute( aNode,  "y", floatVal( -m_scale * aVec.y ) );
}


void PCB_IO_IPC2581::addAttribute( wxXmlNode* aNode, const wxString& aName, const wxString& aValue )
{
    m_total_bytes += aName.size() + aValue.size() + 4;
    aNode->AddAttribute( aName, aValue );
}


wxXmlNode* PCB_IO_IPC2581::generateXmlHeader()
{
    wxXmlNode* xmlHeaderNode = new wxXmlNode(wxXML_ELEMENT_NODE, "IPC-2581");
    addAttribute( xmlHeaderNode, "revision", m_revision == IPC2581::REVISION::C ? wxT( "C" ) : wxT( "B" ) );
    addAttribute( xmlHeaderNode, "xmlns", "http://webstds.ipc.org/2581");
    addAttribute( xmlHeaderNode, "xmlns:xsi", "http://www.w3.org/2001/XMLSchema-instance");
    addAttribute( xmlHeaderNode, "xmlns:xsd", "http://www.w3.org/2001/XMLSchema");

    if( m_revision == IPC2581::REVISION::B )
    {
        addAttribute( xmlHeaderNode, "xsi:schemaLocation",
                      "http://webstds.ipc.org/2581 http://webstds.ipc.org/2581/IPC-2581B1.xsd" );
    }
    else
    {
        addAttribute( xmlHeaderNode, "xsi:schemaLocation",
                      "http://webstds.ipc.org/2581 http://webstds.ipc.org/2581/IPC-2581C.xsd" );
    }

    m_xml_doc->SetRoot( xmlHeaderNode );

    return xmlHeaderNode;
}


wxXmlNode* PCB_IO_IPC2581::generateContentSection()
{
    reportPhase( _( "Generating content section" ) );

    m_contentNode = appendNode( m_xml_root, "Content" );
    wxXmlNode* contentNode = m_contentNode;
    addAttribute( contentNode,  "roleRef", "Owner" );

    wxXmlNode* node = appendNode( contentNode, "FunctionMode" );
    addAttribute( node,  "mode", IPC2581::ModeToken( m_mode ) );

    // Revision B grades each function mode from 1 to 3 and sets USERDEF to 1
    // Revision C removed the attribute
    if( m_revision == IPC2581::REVISION::B )
        addAttribute( node, "level", m_mode == IPC2581::MODE::USERDEF ? "1" : "3" );

    // The sectionKey names the content of the file thus it comes after the generation
    m_functionModeNode = node;

    if( IPC2581::NeedsCadData( m_resolved.m_included ) )
    {
        node = appendNode( contentNode, "StepRef" );
        wxFileName fn( m_board->GetFileName() );
        addAttribute( node,  "name", genString( fn.GetName(), "BOARD" ) );
    }

    wxXmlNode* color_node = included( IPC2581::SECTION::STACKUP )
                                                       ? generateContentStackup( contentNode )
                                                       : new wxXmlNode( wxXML_ELEMENT_NODE, "DictionaryColor" );

    if( m_revision == IPC2581::REVISION::C )
    {
        contentNode->AddChild( color_node );
        m_line_node = appendNode( contentNode, "DictionaryLineDesc" );
        addAttribute( m_line_node, "units", m_units_str );

        wxXmlNode* fillNode = appendNode( contentNode, "DictionaryFillDesc" );
        addAttribute( fillNode, "units", m_units_str );

        m_shape_std_node = appendNode( contentNode, "DictionaryStandard" );
        addAttribute( m_shape_std_node, "units", m_units_str );

        m_shape_user_node = appendNode( contentNode, "DictionaryUser" );
        addAttribute( m_shape_user_node, "units", m_units_str );
    }
    else
    {
        m_shape_std_node = appendNode( contentNode, "DictionaryStandard" );
        addAttribute( m_shape_std_node, "units", m_units_str );

        m_shape_user_node = appendNode( contentNode, "DictionaryUser" );
        addAttribute( m_shape_user_node, "units", m_units_str );

        m_line_node = appendNode( contentNode, "DictionaryLineDesc" );
        addAttribute( m_line_node, "units", m_units_str );

        contentNode->AddChild( color_node );
    }

    return contentNode;
}


void PCB_IO_IPC2581::addLocationNode( wxXmlNode* aNode, double aX, double aY )
{
    wxXmlNode* location_node = appendNode( aNode, "Location" );
    addXY( location_node, VECTOR2I( aX, aY ) );
}


void PCB_IO_IPC2581::addLocationNode( wxXmlNode* aNode, const PAD& aPad, bool aRelative, PCB_LAYER_ID aLayer )
{
    VECTOR2D pos{};

    if( aRelative )
        pos = aPad.GetFPRelativePosition();
    else
        pos = aPad.GetPosition();

    const VECTOR2I& offset = aPad.GetOffset( aPad.Padstack().EffectiveLayerFor( aLayer ) );

    if( offset.x != 0 || offset.y != 0 )
        pos += offset;

    addLocationNode( aNode, pos.x, pos.y );
}


void PCB_IO_IPC2581::addLocationNode( wxXmlNode* aNode, const PCB_SHAPE& aShape )
{
    VECTOR2D pos{};

    switch( aShape.GetShape() )
    {
    // Rectangles in KiCad are mapped by their corner while IPC2581 uses the center
    case SHAPE_T::RECTANGLE:
        pos = aShape.GetPosition() + VECTOR2I( KiROUND( aShape.GetRectangleWidth() / 2.0 ),
                                               KiROUND( aShape.GetRectangleHeight() / 2.0 ) );
        break;
    // Both KiCad and IPC2581 use the center of the circle
    case SHAPE_T::CIRCLE:
    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC: pos = aShape.GetPosition(); break;

    // KiCad uses the exact points on the board, so we want the reference location to be 0,0
    case SHAPE_T::POLY:
    case SHAPE_T::BEZIER:
    case SHAPE_T::SEGMENT:
    case SHAPE_T::ARC:
        pos = VECTOR2D( 0, 0 );
        break;

    case SHAPE_T::UNDEFINED:
        wxFAIL;
    }

    addLocationNode( aNode, pos.x, pos.y );
}


size_t PCB_IO_IPC2581::lineHash( int aWidth, LINE_STYLE aDashType )
{
    size_t hash = hash_val( aWidth );
    hash_combine( hash, aDashType );

    return hash;
}


wxXmlNode* PCB_IO_IPC2581::generateContentStackup( wxXmlNode* aContentNode )
{
    const BOARD_STACKUP& stackup = m_fabStackup->Stackup();

    wxXmlNode* color_node = new wxXmlNode( wxXML_ELEMENT_NODE, "DictionaryColor" );

    for( BOARD_STACKUP_ITEM* item: stackup.GetList() )
    {
        for( int sub_idx = 0; sub_idx < item->GetSublayersCount(); sub_idx++ )
        {
            wxString sub_layer_name = stackupLayerName( item, sub_idx, "LAYER" );

            if( sub_idx == 0 && item->GetType() != BS_ITEM_TYPE_DIELECTRIC )
                m_layer_name_map.emplace( item->GetBrdLayerId(), sub_layer_name );

            if( !IsPrmSpecified( item->GetColor( sub_idx ) ) )
                continue;

            wxXmlNode* entry_color = appendNode( color_node, "EntryColor" );
            addAttribute( entry_color,  "id", genString( sub_layer_name, "COLOR" ) );
            wxXmlNode* color = appendNode( entry_color, "Color" );

            wxString colorName = item->GetColor( sub_idx );

            if( colorName.StartsWith( wxT( "#" ) ) )    // This is a user defined color, not in standard color list.
            {
                COLOR4D layer_color( colorName );
                addAttribute( color,  "r", wxString::Format( "%d", KiROUND( layer_color.r * 255 ) ) );
                addAttribute( color,  "g", wxString::Format( "%d", KiROUND( layer_color.g * 255 ) ) );
                addAttribute( color,  "b", wxString::Format( "%d", KiROUND( layer_color.b * 255 ) ) );
            }
            else
            {
                for( const FAB_LAYER_COLOR& fab_color : GetStandardColors( item->GetType() ) )
                {
                    if( fab_color.GetName() == colorName )
                    {
                        KIGFX::COLOR4D fab_color_for_type = fab_color.GetColor( item->GetType() );
                        addAttribute( color,  "r", wxString::Format( "%d", KiROUND( fab_color_for_type.r * 255 ) ) );
                        addAttribute( color,  "g", wxString::Format( "%d", KiROUND( fab_color_for_type.g * 255 ) ) );
                        addAttribute( color,  "b", wxString::Format( "%d", KiROUND( fab_color_for_type.b * 255 ) ) );
                        break;
                    }
                }
            }
        }
    }

    return color_node;
}


wxString PCB_IO_IPC2581::netName( const wxString& aNetname, const wxString& aSuffix )
{
    if( m_anonymizeNets )
    {
        auto it = m_net_name_dict.find( aNetname );

        if( it != m_net_name_dict.end() )
            return it->second + aSuffix;

        return wxS( "NET_0" ) + aSuffix;
    }

    // Add the suffix before genString so that the name stays unique
    return genString( aNetname + aSuffix, "NET" );
}


void PCB_IO_IPC2581::reportPhase( const wxString& aMessage )
{
    if( !m_progressReporter )
        return;

    m_progressReporter->AdvancePhase( aMessage );

    if( !m_progressReporter->KeepRefreshing() )
        THROW_IO_CANCELLED();
}


void PCB_IO_IPC2581::tickProgress( const wxString& aMessage )
{
    if( !m_progressReporter )
        return;

    if( !aMessage.IsEmpty() )
        m_progressReporter->Report( aMessage );

    m_progressReporter->AdvanceProgress();

    // A repaint for each item costs more than the reported work
    if( ++m_progress_tick % 32 != 0 )
        return;

    if( !m_progressReporter->KeepRefreshing() )
        THROW_IO_CANCELLED();
}


bool PCB_IO_IPC2581::stackupRowIncluded( bool aDielectric, PCB_LAYER_ID aLayer ) const
{
    return aDielectric ? included( IPC2581::SECTION::DIELECTRIC ) : layerIncluded( aLayer );
}


bool PCB_IO_IPC2581::layerIncluded( PCB_LAYER_ID aLayer ) const
{
    std::optional<IPC2581::SECTION> section = IPC2581::SectionForBoardLayer( aLayer );

    return section && included( *section );
}


IPC2581::SECTION_SET PCB_IO_IPC2581::emittedSections() const
{
    IPC2581::SECTION_SET sections;

    if( !m_xml_root )
        return sections;

    std::function<void( wxXmlNode* )> visit =
            [&]( wxXmlNode* aNode )
            {
                for( wxXmlNode* child = aNode->GetChildren(); child; child = child->GetNext() )
                {
                    const wxString& name = child->GetName();

                    if( name == "Layer" )
                    {
                        std::optional<IPC2581::SECTION> section = IPC2581::SectionForLayerFunction(
                                child->GetAttribute( "layerFunction" ),
                                child->GetAttribute( "side" ) );

                        if( section )
                            sections.Set( *section );
                    }
                    else if( name == "Bom" )
                        sections.Set( IPC2581::SECTION::BOM_AVL );
                    else if( name == "PadStackDef" )
                        sections.Set( IPC2581::SECTION::PADSTACKS );
                    else if( name == "Package" )
                        sections.Set( IPC2581::SECTION::PACKAGES );
                    else if( name == "Component" )
                        sections.Set( IPC2581::SECTION::COMPONENTS );
                    else if( name == "Stackup" )
                        sections.Set( IPC2581::SECTION::STACKUP );
                    else if( name == "Profile" )
                        sections.Set( IPC2581::SECTION::PROFILE );
                    else if( name == "LogicalNet" )
                        sections.Set( IPC2581::SECTION::LOGICAL_NET );
                    else if( name == "PhyNetGroup" )
                        sections.Set( IPC2581::SECTION::PHYSICAL_NET );
                    else if( name == "Dfx" )
                        sections.Set( IPC2581::SECTION::DFX );

                    visit( child );
                }
            };

    visit( m_xml_root );

    return sections;
}


void PCB_IO_IPC2581::dropContentStepRefs()
{
    if( !m_contentNode )
        return;

    wxXmlNode* child = m_contentNode->GetChildren();

    while( child )
    {
        wxXmlNode* next = child->GetNext();

        if( child->GetName() == "StepRef" )
            deleteNode( child );

        child = next;
    }
}


void PCB_IO_IPC2581::generateContentLayerRefs( wxXmlNode* aCadDataNode )
{
    if( !m_contentNode || !aCadDataNode )
        return;

    wxXmlNode* insertBefore = nullptr;

    for( wxXmlNode* child = m_contentNode->GetChildren(); child; child = child->GetNext() )
    {
        if( child->GetName().StartsWith( "Dictionary" ) )
        {
            insertBefore = child;
            break;
        }
    }

    for( wxXmlNode* layer = aCadDataNode->GetChildren(); layer; layer = layer->GetNext() )
    {
        if( layer->GetName() != "Layer" )
            continue;

        wxXmlNode* ref = new wxXmlNode( wxXML_ELEMENT_NODE, "LayerRef" );
        addAttribute( ref, "name", layer->GetAttribute( "name" ) );

        if( insertBefore )
            m_contentNode->InsertChild( ref, insertBefore );
        else
            m_contentNode->AddChild( ref );
    }
}


void PCB_IO_IPC2581::addFillDesc( wxXmlNode* aNode, FILL_T aFill, bool aForce )
{
    if( aFill == FILL_T::FILLED_SHAPE )
    {
        // By default, we do not fill shapes because FILL is the default value for most.
        // But for some outlines, we may need to force a fill.
        if( aForce )
        {
            wxXmlNode* fillDesc_node = appendNode( aNode, "FillDesc" );
            addAttribute( fillDesc_node,  "fillProperty", "FILL" );
        }
    }
    else
    {
        wxXmlNode* fillDesc_node = appendNode( aNode, "FillDesc" );
        addAttribute( fillDesc_node,  "fillProperty", "HOLLOW" );
    }
}


void PCB_IO_IPC2581::addLineDesc( wxXmlNode* aNode, int aWidth, LINE_STYLE aDashType, bool aForce )
{
    wxCHECK_RET( aNode, "aNode is null" );

    if( aWidth < 0 )
        return;

    wxXmlNode* entry_node = nullptr;

    if( !aForce )
    {
        size_t hash = lineHash( aWidth, aDashType );
        wxString name = wxString::Format( "LINE_%zu", m_line_dict.size() + 1 );
        auto[ iter, inserted ] = m_line_dict.emplace( hash, name );

        // Either add a new entry or reference an existing one
        wxXmlNode* lineDesc_node = appendNode( aNode, "LineDescRef" );
        addAttribute( lineDesc_node,  "id", iter->second );

        if( !inserted )
            return;

        entry_node = appendNode( m_line_node, "EntryLineDesc" );
        addAttribute( entry_node,  "id", name );
    }
    else
    {
        // Force the LineDesc to be added directly to the parent node
        entry_node = aNode;
    }

    wxXmlNode* line_node = appendNode( entry_node, "LineDesc" );
    addAttribute( line_node,  "lineWidth", floatVal( m_scale * aWidth ) );
    addAttribute( line_node,  "lineEnd", "ROUND" );

    switch( aDashType )
    {
    case LINE_STYLE::DOT:        addAttribute( line_node,  "lineProperty", "DOTTED" );  break;
    case LINE_STYLE::DASH:       addAttribute( line_node,  "lineProperty", "DASHED" );  break;
    case LINE_STYLE::DASHDOT:    addAttribute( line_node,  "lineProperty", "CENTER" );  break;
    case LINE_STYLE::DASHDOTDOT: addAttribute( line_node,  "lineProperty", "PHANTOM" ); break;
    default:                                                                            break;
    }
}


void PCB_IO_IPC2581::addKnockoutText( wxXmlNode* aContentNode, PCB_TEXT* aText )
{
    SHAPE_POLY_SET finalPoly;

    aText->TransformTextToPolySet( finalPoly, 0, ARC_HIGH_DEF, ERROR_INSIDE );
    finalPoly.Fracture();

    const int outlineCount = finalPoly.OutlineCount();

    if( outlineCount == 0 )
        return;

    // The IPC-2581 schema allows only one top-level Feature under Features/Marking,
    // so wrap multiple glyph contours in a UserSpecial (a UserPrimitive Feature that
    // may contain any number of child Features).

    if( outlineCount == 1 )
    {
        addContourNode( aContentNode, finalPoly, 0 );
        return;
    }

    wxXmlNode* special_node = appendNode( aContentNode, "UserSpecial" );

    for( int ii = 0; ii < outlineCount; ++ii )
        addContourNode( special_node, finalPoly, ii );
}


void PCB_IO_IPC2581::addText( wxXmlNode* aContentNode, EDA_TEXT* aText, const KIFONT::METRICS& aFontMetrics )
{
    KIGFX::GAL_DISPLAY_OPTIONS empty_opts;
    KIFONT::FONT*              font = aText->GetDrawFont( nullptr );
    TEXT_ATTRIBUTES            attrs = aText->GetAttributes();

    attrs.m_StrokeWidth = aText->GetEffectiveTextPenWidth();
    attrs.m_Angle = aText->GetDrawRotation();
    attrs.m_Multiline = false;

    wxXmlNode* text_node = appendNode( aContentNode, "UserSpecial" );

    std::list<VECTOR2I> pts;

    auto push_pts =
            [&]()
            {
                if( pts.size() < 2 )
                    return;

                wxXmlNode* line_node = nullptr;

                // Polylines are only allowed for more than 3 points (in version B).
                // Otherwise, we have to use a line
                if( pts.size() < 3 )
                {
                    line_node = appendNode( text_node, "Line" );
                    addXY( line_node, pts.front(), "startX", "startY" );
                    addXY( line_node, pts.back(), "endX", "endY" );
                }
                else
                {
                    line_node = appendNode( text_node, "Polyline" );
                    wxXmlNode* point_node = appendNode( line_node, "PolyBegin" );
                    addXY( point_node, pts.front() );

                    auto iter = pts.begin();

                    for( ++iter; iter != pts.end(); ++iter )
                    {
                        wxXmlNode* step_node = appendNode( line_node, "PolyStepSegment" );
                        addXY( step_node, *iter );
                    }
                }

                addLineDesc( line_node, attrs.m_StrokeWidth, LINE_STYLE::SOLID );
                pts.clear();
            };

    CALLBACK_GAL callback_gal( empty_opts,
            // Stroke callback
            [&]( const VECTOR2I& aPt1, const VECTOR2I& aPt2 )
            {
                if( !pts.empty() )
                {
                    if( aPt1 == pts.back() )
                        pts.push_back( aPt2 );
                    else if( aPt2 == pts.front() )
                        pts.push_front( aPt1 );
                    else if( aPt1 == pts.front() )
                        pts.push_front( aPt2 );
                    else if( aPt2 == pts.back() )
                        pts.push_back( aPt1 );
                    else
                    {
                        push_pts();
                        pts.push_back( aPt1 );
                        pts.push_back( aPt2 );
                    }
                }
                else
                {
                    pts.push_back( aPt1 );
                    pts.push_back( aPt2 );
                }
            },
            // Polygon callback
            [&]( const SHAPE_LINE_CHAIN& aPoly )
            {
                if( aPoly.PointCount() < 3 )
                    return;

                wxXmlNode* outline_node = appendNode( text_node, "Outline" );
                wxXmlNode* poly_node = appendNode( outline_node, "Polygon" );
                addLineDesc( outline_node, 0, LINE_STYLE::SOLID );

                const std::vector<VECTOR2I>& polyPts = aPoly.CPoints();
                wxXmlNode* point_node = appendNode( poly_node, "PolyBegin" );
                addXY( point_node, polyPts.front() );

                for( size_t ii = 1; ii < polyPts.size(); ++ii )
                {
                    wxXmlNode* poly_step_node = appendNode( poly_node, "PolyStepSegment" );
                    addXY( poly_step_node, polyPts[ii] );
                }

                point_node = appendNode( poly_node, "PolyStepSegment" );
                addXY( point_node, polyPts.front() );
            } );

    //TODO: handle multiline text

    font->Draw( &callback_gal, aText->GetShownText( FOR_CANVAS ), aText->GetDrawPos(), attrs, aFontMetrics );

    if( !pts.empty() )
        push_pts();

    if( text_node->GetChildren() == nullptr )
    {
        aContentNode->RemoveChild( text_node );
        delete text_node;
    }
}


void PCB_IO_IPC2581::addShape( wxXmlNode* aContentNode, const PAD& aPad, PCB_LAYER_ID aLayer )
{
    int      maxError = m_board->GetDesignSettings().m_MaxError;
    wxString name;
    VECTOR2I margin = ResolvePadMargin( aPad, aLayer );

    // The same pad yields different geometry per layer: complex padstacks differ between
    // copper layers and the mask/paste margins are layer-specific.  The primitive cache must
    // therefore be keyed on the effective shape layer and the margin as well as the pad
    // itself, otherwise the first layer processed (copper) is reused for the mask and paste
    // layers, silently dropping the margins.
    size_t hash = hash_fp_item( &aPad, 0 );
    hash_combine( hash, aPad.Padstack().EffectiveLayerFor( aLayer ), margin.x, margin.y );

    auto iter = m_std_shape_dict.find( hash );

    if( iter != m_std_shape_dict.end() )
    {
        wxXmlNode* shape_node = appendNode( aContentNode, "StandardPrimitiveRef" );
        addAttribute( shape_node,  "id", iter->second );
        return;
    }

    PAD_LAYER_GEOMETRY geometry = ResolvePadLayer( aPad, aLayer, maxError );
    const PAD&         resolved = geometry.Pad();

    switch( aPad.GetShape( aLayer ) )
    {
    case PAD_SHAPE::CIRCLE:
    {
        name = wxString::Format( "CIRCLE_%zu", m_std_shape_dict.size() + 1 );
        m_std_shape_dict.emplace( hash, name );

        wxXmlNode* entry_node = appendNode( m_shape_std_node, "EntryStandard" );
        addAttribute( entry_node,  "id", name );

        int diameter = resolved.GetSize( aLayer ).x;

        wxXmlNode* circle_node = appendNode( entry_node, "Circle" );
        addAttribute( circle_node, "diameter", floatVal( m_scale * diameter ) );
        break;
    }

    case PAD_SHAPE::RECTANGLE:
    {
        name = wxString::Format( "RECT_%zu", m_std_shape_dict.size() + 1 );
        m_std_shape_dict.emplace( hash, name );

        wxXmlNode* entry_node = appendNode( m_shape_std_node, "EntryStandard" );
        addAttribute( entry_node,  "id", name );

        VECTOR2I pad_size = resolved.GetSize( aLayer );

        // A positive margin inflates the rectangle into a rounded rectangle (the Minkowski
        // sum of the rectangle and a disc of radius margin); the board plotter promotes the
        // shape the same way.
        if( margin.x > 0 )
        {
            wxXmlNode* rect_node = appendNode( entry_node, "RectRound" );
            addAttribute( rect_node, "width", floatVal( m_scale * std::abs( pad_size.x ) ) );
            addAttribute( rect_node, "height", floatVal( m_scale * std::abs( pad_size.y ) ) );
            addAttribute( rect_node, "radius", floatVal( m_scale * geometry.CornerRadius() ) );
            addAttribute( rect_node, "upperRight", "true" );
            addAttribute( rect_node, "upperLeft", "true" );
            addAttribute( rect_node, "lowerRight", "true" );
            addAttribute( rect_node, "lowerLeft", "true" );
        }
        else
        {
            wxXmlNode* rect_node = appendNode( entry_node, "RectCenter" );
            addAttribute( rect_node, "width", floatVal( m_scale * std::abs( pad_size.x ) ) );
            addAttribute( rect_node, "height", floatVal( m_scale * std::abs( pad_size.y ) ) );
        }

        break;
    }

    case PAD_SHAPE::OVAL:
    {
        name = wxString::Format( "OVAL_%zu", m_std_shape_dict.size() + 1 );
        m_std_shape_dict.emplace( hash, name );

        wxXmlNode* entry_node = appendNode( m_shape_std_node, "EntryStandard" );
        addAttribute( entry_node,  "id", name );

        VECTOR2I pad_size = resolved.GetSize( aLayer );

        wxXmlNode* oval_node = appendNode( entry_node, "Oval" );
        addAttribute( oval_node,  "width", floatVal( m_scale * pad_size.x ) );
        addAttribute( oval_node,  "height", floatVal( m_scale * pad_size.y ) );

        break;
    }

    case PAD_SHAPE::ROUNDRECT:
    {
        name = wxString::Format( "ROUNDRECT_%zu", m_std_shape_dict.size() + 1 );
        m_std_shape_dict.emplace( hash, name );

        wxXmlNode* entry_node = appendNode( m_shape_std_node, "EntryStandard" );
        addAttribute( entry_node,  "id", name );

        VECTOR2I pad_size = resolved.GetSize( aLayer );
        int      radius = geometry.CornerRadius();

        wxXmlNode* roundrect_node = appendNode( entry_node, "RectRound" );
        addAttribute( roundrect_node,  "width", floatVal( m_scale * pad_size.x ) );
        addAttribute( roundrect_node,  "height", floatVal( m_scale * pad_size.y ) );
        addAttribute( roundrect_node, "radius", floatVal( m_scale * radius ) );
        addAttribute( roundrect_node,  "upperRight", "true" );
        addAttribute( roundrect_node,  "upperLeft", "true" );
        addAttribute( roundrect_node,  "lowerRight", "true" );
        addAttribute( roundrect_node,  "lowerLeft", "true" );

        break;
    }

    case PAD_SHAPE::CHAMFERED_RECT:
    {
        name = wxString::Format( "RECTCHAMFERED_%zu", m_std_shape_dict.size() + 1 );
        m_std_shape_dict.emplace( hash, name );

        wxXmlNode* entry_node = appendNode( m_shape_std_node, "EntryStandard" );
        addAttribute( entry_node,  "id", name );

        if( margin.x <= 0 || margin.x != margin.y )
        {
            // A deflated (or anisotropically inflated) chamfered rectangle keeps its
            // parametric shape, with the chamfer ratio applied to the adjusted size; this is
            // what PlotStandardLayer() plots.
            VECTOR2I pad_size = resolved.GetSize( aLayer );

            wxXmlNode* chamfered_node = appendNode( entry_node, "RectCham" );
            addAttribute( chamfered_node, "width", floatVal( m_scale * pad_size.x ) );
            addAttribute( chamfered_node, "height", floatVal( m_scale * pad_size.y ) );

            int shorterSide = std::min( pad_size.x, pad_size.y );
            int chamfer = std::max( 0, KiROUND( aPad.GetChamferRectRatio( aLayer ) * shorterSide ) );

            addAttribute( chamfered_node, "chamfer", floatVal( m_scale * chamfer ) );

            int positions = aPad.GetChamferPositions( aLayer );

            if( positions & RECT_CHAMFER_TOP_LEFT )
                addAttribute( chamfered_node, "upperLeft", "true" );
            if( positions & RECT_CHAMFER_TOP_RIGHT )
                addAttribute( chamfered_node, "upperRight", "true" );
            if( positions & RECT_CHAMFER_BOTTOM_LEFT )
                addAttribute( chamfered_node, "lowerLeft", "true" );
            if( positions & RECT_CHAMFER_BOTTOM_RIGHT )
                addAttribute( chamfered_node, "lowerRight", "true" );
        }
        else
        {
            // An isotropically inflated chamfered rectangle is no longer a chamfered
            // rectangle (the chamfer corners become rounded), so export the polygon the
            // board plotter produces: the original outline inflated with rounded corners.
            addContourNode( entry_node, geometry.Contour() );
        }

        break;
    }

    case PAD_SHAPE::TRAPEZOID:
    {
        name = wxString::Format( "TRAPEZOID_%zu", m_std_shape_dict.size() + 1 );
        m_std_shape_dict.emplace( hash, name );

        wxXmlNode* entry_node = appendNode( m_shape_std_node, "EntryStandard" );
        addAttribute( entry_node,  "id", name );

        addContourNode( entry_node, geometry.Contour() );

        break;
    }
    case PAD_SHAPE::CUSTOM:
    {
        name = wxString::Format( "CUSTOM_%zu", m_std_shape_dict.size() + 1 );
        m_std_shape_dict.emplace( hash, name );

        wxXmlNode* entry_node = appendNode( m_shape_std_node, "EntryStandard" );
        addAttribute( entry_node,  "id", name );

        addContourNode( entry_node, geometry.Contour() );
        break;
    }
    default:
        Report( _( "Pad has unsupported type; it was skipped." ), RPT_SEVERITY_WARNING );
        break;
    }

    if( !name.empty() )
    {
        wxXmlNode* shape_node = appendNode( aContentNode, "StandardPrimitiveRef" );
        addAttribute( shape_node,  "id", name );
    }
}


void PCB_IO_IPC2581::addShape( wxXmlNode* aContentNode, const PCB_SHAPE& aShape, bool aInline )
{
    size_t hash = hash_fp_item( &aShape, HASH_POS );
    auto iter = m_user_shape_dict.find( hash );
    wxString name;

    // When not inline, check for existing shape in dictionary and reference it
    if( !aInline && iter != m_user_shape_dict.end() )
    {
        wxXmlNode* shape_node = appendNode( aContentNode, "UserPrimitiveRef" );
        addAttribute( shape_node,  "id", iter->second );
        return;
    }

    switch( aShape.GetShape() )
    {
    case SHAPE_T::CIRCLE:
    {
        if( aInline )
        {
            // For inline shapes (e.g., in Marking elements), output geometry directly as a
            // Polyline with two arcs forming a circle
            int        radius = aShape.GetRadius();
            int        width = aShape.GetStroke().GetWidth();
            LINE_STYLE dash = aShape.GetStroke().GetLineStyle();

            wxXmlNode* polyline_node = appendNode( aContentNode, "Polyline" );

            // Create a circle using two semicircular arcs
            // Start at the rightmost point of the circle
            VECTOR2I center = aShape.GetCenter();
            VECTOR2I start( center.x + radius, center.y );
            VECTOR2I mid( center.x - radius, center.y );

            wxXmlNode* begin_node = appendNode( polyline_node, "PolyBegin" );
            addXY( begin_node, start );

            // First arc from start to mid (top semicircle)
            wxXmlNode* arc1_node = appendNode( polyline_node, "PolyStepCurve" );
            addXY( arc1_node, mid );
            addXY( arc1_node, center, "centerX", "centerY" );
            addAttribute( arc1_node, "clockwise", "true" );

            // Second arc from mid back to start (bottom semicircle)
            wxXmlNode* arc2_node = appendNode( polyline_node, "PolyStepCurve" );
            addXY( arc2_node, start );
            addXY( arc2_node, center, "centerX", "centerY" );
            addAttribute( arc2_node, "clockwise", "true" );

            addLineDesc( polyline_node, width, dash, true );

            break;
        }

        name = wxString::Format( "UCIRCLE_%zu", m_user_shape_dict.size() + 1 );
        m_user_shape_dict.emplace( hash, name );

        int        diameter = KiROUND( aShape.GetRadius() * 2.0 );
        int        width = aShape.GetStroke().GetWidth();
        LINE_STYLE dash = aShape.GetStroke().GetLineStyle();


        wxXmlNode* entry_node = appendNode( m_shape_user_node, "EntryUser" );
        addAttribute( entry_node,  "id", name );
        wxXmlNode* special_node = appendNode( entry_node, "UserSpecial" );

        wxXmlNode* circle_node = appendNode( special_node, "Circle" );

        if( aShape.GetFillMode() == FILL_T::NO_FILL )
        {
            addAttribute( circle_node,  "diameter", floatVal( m_scale * diameter ) );
            addLineDesc( circle_node, width, dash, true );
        }
        else
        {
            // IPC2581 does not allow strokes on filled elements
            addAttribute( circle_node,  "diameter", floatVal( m_scale * ( diameter + width ) ) );
        }

        addFillDesc( circle_node, aShape.GetFillMode() );

        break;
    }

    case SHAPE_T::RECTANGLE:
    {
        if( aInline )
        {
            // For inline shapes, output as a Polyline with the rectangle corners
            int        stroke_width = aShape.GetStroke().GetWidth();
            LINE_STYLE dash = aShape.GetStroke().GetLineStyle();

            wxXmlNode* polyline_node = appendNode( aContentNode, "Polyline" );

            // Get the rectangle corners. Use GetRectCorners for proper handling
            std::vector<VECTOR2I> corners = aShape.GetRectCorners();

            wxXmlNode* begin_node = appendNode( polyline_node, "PolyBegin" );
            addXY( begin_node, corners[0] );

            for( size_t i = 1; i < corners.size(); ++i )
            {
                wxXmlNode* step_node = appendNode( polyline_node, "PolyStepSegment" );
                addXY( step_node, corners[i] );
            }

            // Close the rectangle
            wxXmlNode* close_node = appendNode( polyline_node, "PolyStepSegment" );
            addXY( close_node, corners[0] );

            addLineDesc( polyline_node, stroke_width, dash, true );

            break;
        }

        name = wxString::Format( "URECT_%zu", m_user_shape_dict.size() + 1 );
        m_user_shape_dict.emplace( hash, name );

        wxXmlNode* entry_node = appendNode( m_shape_user_node, "EntryUser" );
        addAttribute( entry_node,  "id", name );
        wxXmlNode* special_node = appendNode( entry_node, "UserSpecial" );

        int width = std::abs( aShape.GetRectangleWidth() );
        int height = std::abs( aShape.GetRectangleHeight() );
        int stroke_width = aShape.GetStroke().GetWidth();
        int radius = aShape.GetCornerRadius();

        if( aShape.GetFillMode() != FILL_T::NO_FILL )
        {
            // IPC2581 does not allow strokes on filled elements, so fold the stroke into the
            // body; the round stroke joins also round the corners by half the stroke width.
            width += stroke_width;
            height += stroke_width;
            radius += stroke_width / 2;
        }

        // A rectangle with square corners must be a RectCenter: RectRound requires at least
        // one rounded corner (IPC-2581C 3.5.9.14).
        wxXmlNode* rect_node = appendNode( special_node, radius > 0 ? "RectRound" : "RectCenter" );

        if( aShape.GetFillMode() == FILL_T::NO_FILL )
            addLineDesc( rect_node, stroke_width, aShape.GetStroke().GetLineStyle(), true );

        addFillDesc( rect_node, aShape.GetFillMode() );

        addAttribute( rect_node, "width", floatVal( m_scale * width ) );
        addAttribute( rect_node, "height", floatVal( m_scale * height ) );

        if( radius > 0 )
        {
            addAttribute( rect_node, "radius", floatVal( m_scale * radius ) );
            addAttribute( rect_node, "upperRight", "true" );
            addAttribute( rect_node, "upperLeft", "true" );
            addAttribute( rect_node, "lowerRight", "true" );
            addAttribute( rect_node, "lowerLeft", "true" );
        }

        break;
    }

    case SHAPE_T::POLY:
    {
        if( aInline )
        {
            // For inline shapes, output as Polyline elements directly
            const SHAPE_POLY_SET& poly_set = aShape.GetPolyShape();
            int                   stroke_width = aShape.GetStroke().GetWidth();
            LINE_STYLE            dash = aShape.GetStroke().GetLineStyle();

            for( int ii = 0; ii < poly_set.OutlineCount(); ++ii )
            {
                const SHAPE_LINE_CHAIN& outline = poly_set.Outline( ii );

                if( outline.PointCount() < 2 )
                    continue;

                wxXmlNode* polyline_node = appendNode( aContentNode, "Polyline" );
                const std::vector<VECTOR2I>& pts = outline.CPoints();

                wxXmlNode* begin_node = appendNode( polyline_node, "PolyBegin" );
                addXY( begin_node, pts[0] );

                for( size_t jj = 1; jj < pts.size(); ++jj )
                {
                    wxXmlNode* step_node = appendNode( polyline_node, "PolyStepSegment" );
                    addXY( step_node, pts[jj] );
                }

                // Close the polygon if needed
                if( pts.size() > 2 && pts.front() != pts.back() )
                {
                    wxXmlNode* close_node = appendNode( polyline_node, "PolyStepSegment" );
                    addXY( close_node, pts[0] );
                }

                addLineDesc( polyline_node, stroke_width, dash, true );
            }

            break;
        }

        name = wxString::Format( "UPOLY_%zu", m_user_shape_dict.size() + 1 );
        m_user_shape_dict.emplace( hash, name );

        wxXmlNode* entry_node = appendNode( m_shape_user_node, "EntryUser" );
        addAttribute( entry_node,  "id", name );

        // If we are stroking a polygon, we need two contours.  This is only allowed
        // inside a "UserSpecial" shape
        wxXmlNode* special_node = appendNode( entry_node, "UserSpecial" );

        const SHAPE_POLY_SET& poly_set = aShape.GetPolyShape();

        for( int ii = 0; ii < poly_set.OutlineCount(); ++ii )
        {
            if( aShape.GetFillMode() != FILL_T::NO_FILL )
            {
                // IPC2581 does not allow strokes on filled elements
                addContourNode( special_node, poly_set, ii, FILL_T::FILLED_SHAPE, 0, LINE_STYLE::SOLID );
            }

            addContourNode( special_node, poly_set, ii, FILL_T::NO_FILL, aShape.GetStroke().GetWidth(),
                            aShape.GetStroke().GetLineStyle() );
        }

        break;
    }

    case SHAPE_T::ARC:
    {
        wxXmlNode* arc_node = appendNode( aContentNode, "Arc" );
        addXY( arc_node, aShape.GetStart(), "startX", "startY" );
        addXY( arc_node, aShape.GetEnd(), "endX", "endY" );
        addXY( arc_node, aShape.GetCenter(), "centerX", "centerY" );

        //N.B. because our coordinate system is flipped, we need to flip the arc direction
        addAttribute( arc_node,  "clockwise", !aShape.IsClockwiseArc() ? "true" : "false" );

        addLineDesc( arc_node, aShape.GetStroke().GetWidth(), aShape.GetStroke().GetLineStyle(), true );

        break;
    }

    case SHAPE_T::BEZIER:
    {
        wxXmlNode*            polyline_node = appendNode( aContentNode, "Polyline" );
        std::vector<VECTOR2I> ctrlPoints = { aShape.GetStart(), aShape.GetBezierC1(), aShape.GetBezierC2(),
                                             aShape.GetEnd() };
        BEZIER_POLY           converter( ctrlPoints );
        std::vector<VECTOR2I> points;

        converter.GetPoly( points, ARC_HIGH_DEF );

        wxXmlNode* point_node = appendNode( polyline_node, "PolyBegin" );
        addXY( point_node, points[0] );

        for( size_t i = 1; i < points.size(); i++ )
        {
            wxXmlNode* seg_node = appendNode( polyline_node, "PolyStepSegment" );
            addXY( seg_node, points[i] );
        }

        addLineDesc( polyline_node, aShape.GetStroke().GetWidth(), aShape.GetStroke().GetLineStyle(), true );

        break;
    }

    case SHAPE_T::SEGMENT:
    {
        wxXmlNode* line_node = appendNode( aContentNode, "Line" );
        addXY( line_node, aShape.GetStart(), "startX", "startY" );
        addXY( line_node, aShape.GetEnd(), "endX", "endY" );

        addLineDesc( line_node, aShape.GetStroke().GetWidth(), aShape.GetStroke().GetLineStyle(), true );

        break;
    }

    case SHAPE_T::ELLIPSE:
    case SHAPE_T::ELLIPSE_ARC:
    {
        // Tessellate to a polyline
        const bool isArc = ( aShape.GetShape() == SHAPE_T::ELLIPSE_ARC );

        SHAPE_ELLIPSE e = isArc ? SHAPE_ELLIPSE( aShape.GetEllipseCenter(), aShape.GetEllipseMajorRadius(),
                                                 aShape.GetEllipseMinorRadius(), aShape.GetEllipseRotation(),
                                                 aShape.GetEllipseStartAngle(), aShape.GetEllipseEndAngle() )
                                : SHAPE_ELLIPSE( aShape.GetEllipseCenter(), aShape.GetEllipseMajorRadius(),
                                                 aShape.GetEllipseMinorRadius(), aShape.GetEllipseRotation() );

        SHAPE_LINE_CHAIN chain = e.ConvertToPolyline( aShape.GetMaxError() );

        if( aInline )
        {
            int        stroke_width = aShape.GetStroke().GetWidth();
            LINE_STYLE dash = aShape.GetStroke().GetLineStyle();

            if( chain.PointCount() < 2 )
                break;

            wxXmlNode*                   polyline_node = appendNode( aContentNode, "Polyline" );
            const std::vector<VECTOR2I>& pts = chain.CPoints();

            wxXmlNode* begin_node = appendNode( polyline_node, "PolyBegin" );
            addXY( begin_node, pts[0] );

            for( size_t jj = 1; jj < pts.size(); ++jj )
            {
                wxXmlNode* step_node = appendNode( polyline_node, "PolyStepSegment" );
                addXY( step_node, pts[jj] );
            }

            // Close closed ellipses (not arcs).
            if( !isArc && pts.size() > 2 && pts.front() != pts.back() )
            {
                wxXmlNode* close_node = appendNode( polyline_node, "PolyStepSegment" );
                addXY( close_node, pts[0] );
            }

            addLineDesc( polyline_node, stroke_width, dash, true );

            break;
        }

        name = wxString::Format( "UPOLY_%zu", m_user_shape_dict.size() + 1 );
        m_user_shape_dict.emplace( hash, name );

        wxXmlNode* entry_node = appendNode( m_shape_user_node, "EntryUser" );
        addAttribute( entry_node, "id", name );
        wxXmlNode* special_node = appendNode( entry_node, "UserSpecial" );

        SHAPE_POLY_SET poly_set;
        poly_set.NewOutline();

        for( const VECTOR2I& pt : chain.CPoints() )
            poly_set.Append( pt );

        if( aShape.GetFillMode() != FILL_T::NO_FILL && !isArc )
        {
            // IPC2581 does not allow strokes on filled elements
            addContourNode( special_node, poly_set, 0, FILL_T::FILLED_SHAPE, 0, LINE_STYLE::SOLID );
        }

        addContourNode( special_node, poly_set, 0, FILL_T::NO_FILL, aShape.GetStroke().GetWidth(),
                        aShape.GetStroke().GetLineStyle() );

        break;
    }

    case SHAPE_T::UNDEFINED:
        wxFAIL;
    }

    // Only add UserPrimitiveRef when not in inline mode and a dictionary entry was created
    if( !aInline && !name.empty() )
    {
        wxXmlNode* shape_node = appendNode( aContentNode, "UserPrimitiveRef" );
        addAttribute( shape_node,  "id", name );
    }

}


void PCB_IO_IPC2581::addHoleTolerance( wxXmlNode* aHoleNode, const std::optional<DRILL_TOLERANCE>& aTolerance )
{
    const wxString plus = aTolerance ? floatVal( m_scale * aTolerance->m_Plus ) : wxString( "0.0" );
    const wxString minus = aTolerance ? floatVal( m_scale * aTolerance->m_Minus ) : wxString( "0.0" );

    addAttribute( aHoleNode, "plusTol", plus );
    addAttribute( aHoleNode, "minusTol", minus );
}


const DRILL_SYMBOL_PROFILE& PCB_IO_IPC2581::drillProfile() const
{
    return m_board->GetDesignSettings().GetDrillSymbolProfile();
}


void PCB_IO_IPC2581::addSlotCavity( wxXmlNode* aNode, const PAD& aPad, const wxString& aName )
{
    wxXmlNode* slotNode = appendNode( aNode, "SlotCavity" );
    addAttribute( slotNode, "name", aName );
    addAttribute( slotNode, "platingStatus", aPad.GetAttribute() == PAD_ATTRIB::PTH ? "PLATED"
                                                                                    : "NONPLATED" );
    addHoleTolerance( slotNode, drillProfile().ToleranceFor( aPad.GetAttribute() != PAD_ATTRIB::PTH,
                                                       std::min( aPad.GetDrillSize().x, aPad.GetDrillSize().y ) ) );

    if( m_revision == IPC2581::REVISION::C )
        addLocationNode( slotNode, aPad.GetPosition().x, aPad.GetPosition().y );

    // B1 SlotCavity accepts only Simple shapes, so revision B writes the hole outline
    if( m_revision == IPC2581::REVISION::C && aPad.GetDrillShape() == PAD_DRILL_SHAPE::OBLONG )
    {
        VECTOR2I  drill_size = aPad.GetDrillSize();
        EDA_ANGLE rotation = aPad.GetOrientation().Normalize();

        // IPC-2581C requires width >= height for Oval primitive
        // Swap dimensions if needed and adjust rotation accordingly
        if( drill_size.y > drill_size.x )
        {
            std::swap( drill_size.x, drill_size.y );
            rotation = ( rotation + ANGLE_90 ).Normalize();
        }

        // Add Xform if rotation is needed (must come before Feature per IPC-2581C schema)
        if( rotation != ANGLE_0 )
        {
            wxXmlNode* xformNode = appendNode( slotNode, "Xform" );
            addAttribute( xformNode, "rotation", floatVal( rotation.AsDegrees() ) );
        }

        // Use IPC-2581 Oval primitive for oblong slots
        wxXmlNode* ovalNode = appendNode( slotNode, "Oval" );
        addAttribute( ovalNode, "width", floatVal( m_scale * drill_size.x ) );
        addAttribute( ovalNode, "height", floatVal( m_scale * drill_size.y ) );
    }
    else
    {
        // Polygon outline for non-oblong drills and revision B
        SHAPE_POLY_SET poly_set;
        int            maxError = m_board->GetDesignSettings().m_MaxError;
        aPad.TransformHoleToPolygon( poly_set, 0, maxError, ERROR_INSIDE );

        addOutlineNode( slotNode, poly_set );
    }
}


wxXmlNode* PCB_IO_IPC2581::generateLogisticSection()
{
    wxXmlNode* logisticNode = appendNode( m_xml_root, "LogisticHeader" );

    wxXmlNode* roleNode = appendNode( logisticNode, "Role" );
    addAttribute( roleNode,  "id", "Owner" );
    addAttribute( roleNode,  "roleFunction", "SENDER" );

    m_enterpriseNode = appendNode( logisticNode, "Enterprise" );
    addAttribute( m_enterpriseNode,  "id", "UNKNOWN" );
    addAttribute( m_enterpriseNode,  "code", "NONE" );

    wxXmlNode* personNode = appendNode( logisticNode, "Person" );
    addAttribute( personNode,  "name", "UNKNOWN" );
    addAttribute( personNode,  "enterpriseRef", "UNKNOWN" );
    addAttribute( personNode,  "roleRef", "Owner" );

    return logisticNode;
}


wxXmlNode* PCB_IO_IPC2581::generateHistorySection()
{
    reportPhase( _( "Generating history section" ) );

    wxXmlNode* historyNode = appendNode( m_xml_root, "HistoryRecord" );
    addAttribute( historyNode,  "number", "1" );
    addAttribute( historyNode,  "origination", wxDateTime::Now().FormatISOCombined() );
    addAttribute( historyNode,  "software", "KiCad EDA" );
    addAttribute( historyNode,  "lastChange", wxDateTime::Now().FormatISOCombined() );

    wxXmlNode* fileRevisionNode = appendNode( historyNode, "FileRevision" );
    addAttribute( fileRevisionNode,  "fileRevisionId", "1" );
    addAttribute( fileRevisionNode,  "comment", "NO COMMENT" );
    addAttribute( fileRevisionNode,  "label", "NO LABEL" );

    wxXmlNode* softwarePackageNode = appendNode( fileRevisionNode, "SoftwarePackage" );
    addAttribute( softwarePackageNode,  "name", "KiCad" );
    addAttribute( softwarePackageNode,  "revision", GetMajorMinorPatchVersion() );
    addAttribute( softwarePackageNode,  "vendor", "KiCad EDA" );

    wxXmlNode* certificationNode = appendNode( softwarePackageNode, "Certification" );
    addAttribute( certificationNode,  "certificationStatus", "SELFTEST" );

    return historyNode;
}


wxXmlNode* PCB_IO_IPC2581::generateBOMSection( wxXmlNode* aEcadNode )
{
    if( !included( IPC2581::SECTION::BOM_AVL ) )
        return nullptr;

    reportPhase( _( "Generating BOM section" ) );

    struct REFDES
    {
        wxString m_name;
        wxString m_pkg;
        bool     m_populate;
        wxString m_layer;
    };

    struct BOM_ENTRY
    {
        BOM_ENTRY()
        {
            m_refdes = new std::vector<REFDES>();
            m_props = new std::map<wxString, wxString>();
            m_count = 0;
            m_pads = 0;
        }

        ~BOM_ENTRY()
        {
            delete m_refdes;
            delete m_props;
        }

        wxString m_OEMDesignRef; // String combining LIB+FP+VALUE
        int      m_count;
        int      m_pads;
        wxString m_type;
        wxString m_description;

        std::vector<REFDES>* m_refdes;
        std::map<wxString, wxString>* m_props;
    };

    std::set<std::unique_ptr<BOM_ENTRY>,
             std::function<bool( const std::unique_ptr<BOM_ENTRY>&, const std::unique_ptr<BOM_ENTRY>& )>> bom_entries(
             []( const std::unique_ptr<BOM_ENTRY>& a, const std::unique_ptr<BOM_ENTRY>& b )
             {
                 return a->m_OEMDesignRef < b->m_OEMDesignRef;
             } );

    for( FOOTPRINT* fp_it : m_board->Footprints() )
    {
        FAB_COMPONENT_ROW row = MakeFabComponentRow( *fp_it, m_variantName );
        std::unique_ptr<FOOTPRINT> fp( static_cast<FOOTPRINT*>( fp_it->Clone() ) );
        fp->SetParentGroup( nullptr );
        fp->SetPosition( {0, 0} );
        fp->SetOrientation( ANGLE_0 );

        // Normalize to unflipped state to match hash computed in addPackage
        if( fp->IsFlipped() )
            fp->Flip( fp->GetPosition(), FLIP_DIRECTION::TOP_BOTTOM );

        size_t hash = hash_fp_item( fp.get(), HASH_POS | RELATIVE_TO_PARENT_COORDS );
        auto iter = m_footprint_dict.find( hash );

        if( iter == m_footprint_dict.end() )
        {
            Report( wxString::Format( _( "Footprint %s not found in dictionary; BOM data may be incomplete." ),
                                      fp->GetFPID().GetLibItemName().wx_str() ),
                    RPT_SEVERITY_WARNING );
            continue;
        }

        auto entry = std::make_unique<struct BOM_ENTRY>();

        /// We assume that the m_OEMRef_dict is populated already by the generateComponents function
        /// This will either place a unique string in the dictionary or field reference.
        if( auto it = m_OEMRef_dict.find( fp_it ); it != m_OEMRef_dict.end() )
        {
            entry->m_OEMDesignRef = it->second;
        }
        else
        {
            Report( wxString::Format( _( "Component \"%s\" missing OEM reference; BOM entry will be skipped." ),
                                      fp->GetFPID().GetLibItemName().wx_str() ),
                    RPT_SEVERITY_WARNING );
        }

        entry->m_OEMDesignRef = genString( entry->m_OEMDesignRef, "REF" );
        entry->m_count = 1;
        entry->m_pads = fp->GetPadCount();

        // TODO: The options are "ELECTRICAL", "MECHANICAL", "PROGRAMMABLE", "DOCUMENT", "MATERIAL"
        //      We need to figure out how to determine this.
        if( entry->m_pads == 0 || row.m_excludedFromBom )
            entry->m_type = "DOCUMENT";
        else
            entry->m_type = "ELECTRICAL";

        // Use the footprint's Description field if it exists
        const PCB_FIELD* descField = fp_it->GetField( FIELD_T::DESCRIPTION );

        if( descField && !descField->GetShownText( FOR_GUI ).IsEmpty() )
            entry->m_description = descField->GetShownText( FOR_GUI );

        auto[ bom_iter, inserted ] = bom_entries.insert( std::move( entry ) );

        if( !inserted )
            ( *bom_iter )->m_count++;

        REFDES refdes;
        refdes.m_name = componentName( fp_it );
        refdes.m_pkg = iter->second;
        refdes.m_populate = !row.m_dnp && !row.m_excludedFromBom;
        refdes.m_layer = m_layer_name_map[fp_it->GetLayer()];

        ( *bom_iter )->m_refdes->push_back( refdes );

        // TODO: This amalgamates all the properties from all the footprints.  We need to decide
        // if we want to group footprints by their properties
        for( PCB_FIELD* prop : fp_it->GetFields() )
        {
            // We don't include Reference, Datasheet, or Description in BOM characteristics.
            // Value and any user-defined fields are included.  Reference is captured above,
            // and Description is used for the BomItem description attribute.
            if( prop->IsMandatory() && !prop->IsValue() )
                continue;

            ( *bom_iter )->m_props->emplace( prop->GetName(), row.Field( prop->GetName() ) );
        }
    }

    if( bom_entries.empty() )
        return nullptr;

    wxFileName fn( m_board->GetFileName() );

    wxXmlNode* bomNode = new wxXmlNode( wxXML_ELEMENT_NODE, "Bom" );
    m_xml_root->InsertChild( bomNode, aEcadNode );
    addAttribute( bomNode,  "name", genString( fn.GetName(), "BOM" ) );

    wxXmlNode* bomHeaderNode = appendNode( bomNode, "BomHeader" );
    wxString bomRevision = m_bomRev;

    if( bomRevision.IsEmpty() )
        bomRevision = m_board->GetTitleBlock().GetRevision();

    if( bomRevision.IsEmpty() )
        bomRevision = wxS( "1.0" );

    addAttribute( bomHeaderNode,  "revision", bomRevision );
    addAttribute( bomHeaderNode,  "assembly", genString( fn.GetName() ) );

    if( m_haveCadData )
    {
        wxXmlNode* stepRefNode = appendNode( bomHeaderNode, "StepRef" );
        addAttribute( stepRefNode,  "name", genString( fn.GetName(), "BOARD" ) );
    }

    for( const std::unique_ptr<BOM_ENTRY>& entry : bom_entries )
    {
        wxXmlNode* bomEntryNode = appendNode( bomNode, "BomItem" );
        addAttribute( bomEntryNode,  "OEMDesignNumberRef", entry->m_OEMDesignRef );
        addAttribute( bomEntryNode,  "quantity", wxString::Format( "%d", entry->m_count ) );
        addAttribute( bomEntryNode,  "pinCount", wxString::Format( "%d", entry->m_pads ) );
        addAttribute( bomEntryNode,  "category", entry->m_type );

        if( !entry->m_description.IsEmpty() )
            addAttribute( bomEntryNode, "description", entry->m_description );

        for( const REFDES& refdes : *( entry->m_refdes ) )
        {
            if( suppressed( IPC2581::SUPPRESS::BOM_REFDES ) )
                break;

            wxXmlNode* refdesNode = appendNode( bomEntryNode, "RefDes" );
            addAttribute( refdesNode,  "name", refdes.m_name );

            if( !suppressed( IPC2581::SUPPRESS::BOM_REFDES_PACKAGEREF ) && !refdes.m_pkg.IsEmpty() )
                addAttribute( refdesNode,  "packageRef", refdes.m_pkg );

            addAttribute( refdesNode,  "populate", refdes.m_populate ? "true" : "false" );

            if( !suppressed( IPC2581::SUPPRESS::BOM_REFDES_LAYERREF ) && !refdes.m_layer.IsEmpty() )
                addAttribute( refdesNode,  "layerRef", refdes.m_layer );
        }

        wxXmlNode* characteristicsNode = appendNode( bomEntryNode, "Characteristics" );
        addAttribute( characteristicsNode,  "category", entry->m_type );

        for( const auto& [propName, propValue] : *( entry->m_props ) )
        {
            wxXmlNode* textualDefNode = appendNode( characteristicsNode, "Textual" );
            addAttribute( textualDefNode,  "definitionSource", "KICAD" );
            addAttribute( textualDefNode,  "textualCharacteristicName", propName );
            addAttribute( textualDefNode,  "textualCharacteristicValue", propValue );
        }
    }

    return bomNode;
}


wxXmlNode* PCB_IO_IPC2581::generateEcadSection()
{
    reportPhase( _( "Generating CAD data" ) );

    wxXmlNode* ecadNode = appendNode( m_xml_root, "Ecad" );
    addAttribute( ecadNode,  "name", "Design" );

    addCadHeader( ecadNode );

    wxXmlNode* cadDataNode = appendNode( ecadNode, "CadData" );
    generateCadLayers( cadDataNode );

    if( included( IPC2581::SECTION::DRILL_ROUT ) )
        generateDrillLayers( cadDataNode );

    if( included( IPC2581::SECTION::MISC_FAB ) )
        generateAuxilliaryLayers( cadDataNode );

    if( included( IPC2581::SECTION::STACKUP ) )
        generateStackup( cadDataNode );

    generateStepSection( cadDataNode );

    pruneUnusedBackdrillSpecs();

    // CadData needs a minimum of one Layer
    // The loop above must run because the BOM reads the dictionaries that it fills
    bool haveLayer = false;

    for( wxXmlNode* child = cadDataNode->GetChildren(); child; child = child->GetNext() )
    {
        if( child->GetName() == "Layer" )
        {
            haveLayer = true;
            break;
        }
    }

    m_haveCadData = IPC2581::NeedsCadData( m_resolved.m_included ) && haveLayer;

    if( !m_haveCadData )
    {
        deleteNode( cadDataNode );
        dropContentStepRefs();
        return ecadNode;
    }

    generateContentLayerRefs( cadDataNode );

    return ecadNode;
}


void PCB_IO_IPC2581::generateCadSpecs( wxXmlNode* aCadLayerNode )
{
    const BOARD_STACKUP& stackup = m_fabStackup->Stackup();

    std::vector<BOARD_STACKUP_ITEM*> layers = stackup.GetList();
    std::set<PCB_LAYER_ID> added_layers;

    for( int i = 0; i < stackup.GetCount(); i++ )
    {
        BOARD_STACKUP_ITEM* stackup_item = layers.at( i );

        for( int sublayer_id = 0; sublayer_id < stackup_item->GetSublayersCount(); sublayer_id++ )
        {
            wxString ly_name = stackupLayerName( stackup_item, sublayer_id, "SPEC_LAYER" );

            wxXmlNode* specNode = appendNode( aCadLayerNode, "Spec" );
            addAttribute( specNode,  "name", ly_name );
            wxXmlNode* generalNode = appendNode( specNode, "General" );
            addAttribute( generalNode,  "type", "MATERIAL" );
            wxXmlNode* propertyNode = appendNode( generalNode, "Property" );

            switch ( stackup_item->GetType() )
            {
            case BS_ITEM_TYPE_COPPER:
            {
                addAttribute( propertyNode, "text", "COPPER" );
                wxXmlNode* conductorNode = appendNode( specNode, "Conductor" );
                addAttribute( conductorNode, "type", "CONDUCTIVITY" );
                propertyNode = appendNode( conductorNode, "Property" );
                addAttribute( propertyNode, "unit", wxT( "SIEMENS/M" ) );
                addAttribute( propertyNode, "value", wxT( "5.959E7" ) );
                break;
            }

            case BS_ITEM_TYPE_DIELECTRIC:
            {
                addAttribute( propertyNode, "text", stackup_item->GetMaterial() );
                propertyNode = appendNode( generalNode, "Property" );
                addAttribute( propertyNode,  "text", wxString::Format( "Type : %s",
                                                                    stackup_item->GetTypeName() ) );
                wxXmlNode* dielectricNode = appendNode( specNode, "Dielectric" );
                addAttribute( dielectricNode, "type", "DIELECTRIC_CONSTANT" );
                propertyNode = appendNode( dielectricNode, "Property" );
                addAttribute( propertyNode, "value", floatVal( stackup_item->GetEpsilonR( sublayer_id ) ) );
                dielectricNode = appendNode( specNode, "Dielectric" );
                addAttribute( dielectricNode, "type", "LOSS_TANGENT" );
                propertyNode = appendNode( dielectricNode, "Property" );
                addAttribute( propertyNode, "value", floatVal( stackup_item->GetLossTangent( sublayer_id ) ) );
                break;
            }

            case BS_ITEM_TYPE_SILKSCREEN:
                addAttribute( propertyNode,  "text", stackup_item->GetTypeName() );
                propertyNode = appendNode( generalNode, "Property" );
                addAttribute( propertyNode,  "text", wxString::Format( "Color : %s", stackup_item->GetColor() ) );
                propertyNode = appendNode( generalNode, "Property" );
                addAttribute( propertyNode,  "text", wxString::Format( "Type : %s", stackup_item->GetTypeName() ) );
                break;

            case BS_ITEM_TYPE_SOLDERMASK:
            {
                addAttribute( propertyNode,  "text", "SOLDERMASK" );
                propertyNode = appendNode( generalNode, "Property" );
                addAttribute( propertyNode,  "text", wxString::Format( "Color : %s", stackup_item->GetColor() ) );
                propertyNode = appendNode( generalNode, "Property" );
                addAttribute( propertyNode,  "text", wxString::Format( "Type : %s", stackup_item->GetTypeName() ) );

                // Generate Epsilon R if > 1.0 (value <= 1.0 means not specified)
                if( stackup_item->GetEpsilonR( sublayer_id ) > 1.0 )
                {
                    wxXmlNode* dielectricNode = appendNode( specNode, "Dielectric" );
                    addAttribute( dielectricNode, "type", "DIELECTRIC_CONSTANT" );
                    propertyNode = appendNode( dielectricNode, "Property" );
                    addAttribute( propertyNode, "value", floatVal( stackup_item->GetEpsilonR( sublayer_id ) ) );
                }

                // Generate LossTangent if > 0.0 (value <= 0.0 means not specified)
                if( stackup_item->GetLossTangent( sublayer_id ) > 0.0 )
                {
                    wxXmlNode* dielectricNode = appendNode( specNode, "Dielectric" );
                    addAttribute( dielectricNode, "type", "LOSS_TANGENT" );
                    propertyNode = appendNode( dielectricNode, "Property" );
                    addAttribute( propertyNode, "value", floatVal( stackup_item->GetLossTangent( sublayer_id ) ) );
                }

                break;
            }

            default:
                break;
            }
        }
    }

    // SurfaceFinish is only defined as a SpecificationType in IPC-2581C
    if( m_revision == IPC2581::REVISION::C )
    {
        surfaceFinishType finishType = getSurfaceFinishType( stackup.m_FinishType );

        if( finishType != surfaceFinishType::NONE )
        {
            wxXmlNode* specNode = appendNode( aCadLayerNode, "Spec" );
            addAttribute( specNode, "name", "SURFACE_FINISH" );

            wxXmlNode* surfaceFinishNode = appendNode( specNode, "SurfaceFinish" );
            addAttribute( surfaceFinishNode, "type", surfaceFinishTypeToString.at( finishType ) );

            if( finishType == surfaceFinishType::OTHER )
                addAttribute( surfaceFinishNode, "comment", stackup.m_FinishType );
        }
    }
}


void PCB_IO_IPC2581::addCadHeader( wxXmlNode* aEcadNode )
{
    wxXmlNode* cadHeaderNode = appendNode( aEcadNode, "CadHeader" );
    addAttribute( cadHeaderNode,  "units", m_units_str );

    m_cad_header_node = cadHeaderNode;

    if( included( IPC2581::SECTION::STACKUP ) || included( IPC2581::SECTION::DIELECTRIC ) )
        generateCadSpecs( cadHeaderNode );
}


void PCB_IO_IPC2581::addLayerAttributes( wxXmlNode* aNode, PCB_LAYER_ID aLayer )
{
    switch( aLayer )
    {
    case F_Adhes:
    case B_Adhes:
        addAttribute( aNode,  "layerFunction", "GLUE" );
        addAttribute( aNode,  "polarity", "POSITIVE" );
        addAttribute( aNode,  "side", aLayer == F_Adhes ? "TOP" : "BOTTOM" );
        break;

    case F_Paste:
    case B_Paste:
        addAttribute( aNode,  "layerFunction", "SOLDERPASTE" );
        addAttribute( aNode,  "polarity", "POSITIVE" );
        addAttribute( aNode,  "side", aLayer == F_Paste ? "TOP" : "BOTTOM" );
        break;

    case F_SilkS:
    case B_SilkS:
        addAttribute( aNode,  "layerFunction", "SILKSCREEN" );
        addAttribute( aNode,  "polarity", "POSITIVE" );
        addAttribute( aNode,  "side", aLayer == F_SilkS ? "TOP" : "BOTTOM" );
        break;

    case F_Mask:
    case B_Mask:
        addAttribute( aNode,  "layerFunction", "SOLDERMASK" );
        addAttribute( aNode,  "polarity", "POSITIVE" );
        addAttribute( aNode,  "side", aLayer == F_Mask ? "TOP" : "BOTTOM" );
        break;

    case Edge_Cuts:
        addAttribute( aNode,  "layerFunction", "BOARD_OUTLINE" );
        addAttribute( aNode,  "polarity", "POSITIVE" );
        addAttribute( aNode,  "side", "ALL" );
        break;

    case B_CrtYd:
    case F_CrtYd:
        addAttribute( aNode,  "layerFunction", "COURTYARD" );
        addAttribute( aNode,  "polarity", "POSITIVE" );
        addAttribute( aNode,  "side", aLayer == F_CrtYd ? "TOP" : "BOTTOM" );
        break;

    case B_Fab:
    case F_Fab:
        addAttribute( aNode,  "layerFunction", "ASSEMBLY" );
        addAttribute( aNode,  "polarity", "POSITIVE" );
        addAttribute( aNode,  "side", aLayer == F_Fab ? "TOP" : "BOTTOM" );
        break;

    case Dwgs_User:
    case Cmts_User:
    case Eco1_User:
    case Eco2_User:
    case Margin:
        addAttribute( aNode,  "layerFunction", "DOCUMENT" );
        addAttribute( aNode,  "polarity", "POSITIVE" );
        addAttribute( aNode,  "side", "NONE" );
        break;

    default:
        if( IsCopperLayer( aLayer ) )
        {
            addAttribute( aNode, "layerFunction", "CONDUCTOR" );
            addAttribute( aNode, "polarity", "POSITIVE" );
            addAttribute( aNode, "side", aLayer == F_Cu ? "TOP"
                                                        : aLayer == B_Cu ? "BOTTOM"
                                                                         : "INTERNAL" );
        }
        else if( IsUserLayer( aLayer ) )
        {
            addAttribute( aNode, "layerFunction", "DOCUMENT" );
            addAttribute( aNode, "polarity", "POSITIVE" );
            addAttribute( aNode, "side", "NONE" );
        }

        break; // Do not handle other layers
    }
}


void PCB_IO_IPC2581::generateStackup( wxXmlNode* aCadLayerNode )
{
    const BOARD_STACKUP& stackup = m_fabStackup->Stackup();

    // The coating goes with the miscellaneous fab layers and its Spec needs IPC-2581C
    surfaceFinishType finishType = getSurfaceFinishType( stackup.m_FinishType );
    bool hasCoating = ( m_revision == IPC2581::REVISION::C
                        && finishType != surfaceFinishType::NONE
                        && included( IPC2581::SECTION::MISC_FAB ) );

    wxXmlNode* stackupNode = appendNode( aCadLayerNode, "Stackup" );
    addAttribute( stackupNode, "name", "Primary_Stackup" );
    addAttribute( stackupNode, "overallThickness", floatVal( m_scale * stackup.BuildBoardThicknessFromStackup() ) );
    addAttribute( stackupNode, "tolPlus", "0.0" );
    addAttribute( stackupNode, "tolMinus", "0.0" );
    addAttribute( stackupNode, "whereMeasured", "MASK" );

    if( m_revision == IPC2581::REVISION::C )
        addAttribute( stackupNode, "stackupStatus", "PROPOSED" );

    wxXmlNode* stackupGroup = appendNode( stackupNode, "StackupGroup" );
    addAttribute( stackupGroup, "name", "Primary_Stackup_Group" );
    addAttribute( stackupGroup, "thickness", floatVal( m_scale * stackup.BuildBoardThicknessFromStackup() ) );
    addAttribute( stackupGroup, "tolPlus", "0.0" );
    addAttribute( stackupGroup, "tolMinus", "0.0" );

    std::vector<BOARD_STACKUP_ITEM*> layers = stackup.GetList();
    std::set<PCB_LAYER_ID> added_layers;
    int sequence = 0;

    for( int i = 0; i < stackup.GetCount(); i++ )
    {
        BOARD_STACKUP_ITEM* stackup_item = layers.at( i );

        for( int sublayer_id = 0; sublayer_id < stackup_item->GetSublayersCount(); sublayer_id++ )
        {
            PCB_LAYER_ID layer_id = stackup_item->GetBrdLayerId();

            // Insert top coating layer before F.Cu
            if( hasCoating && layer_id == F_Cu && sublayer_id == 0 )
            {
                wxXmlNode* coatingLayer = appendNode( stackupGroup, "StackupLayer" );
                addAttribute( coatingLayer, "layerOrGroupRef", "COATING_TOP" );
                addAttribute( coatingLayer, "thickness", "0.0" );
                addAttribute( coatingLayer, "tolPlus", "0.0" );
                addAttribute( coatingLayer, "tolMinus", "0.0" );
                addAttribute( coatingLayer, "sequence", wxString::Format( "%d", sequence++ ) );

                wxXmlNode* specRefNode = appendNode( coatingLayer, "SpecRef" );
                addAttribute( specRefNode, "id", "SURFACE_FINISH" );
            }

            // layerOrGroupKeyRef connects each row to a declared layer
            if( !stackupRowIncluded( stackup_item->GetType() == BS_ITEM_TYPE_DIELECTRIC, layer_id ) )
                continue;

            wxXmlNode* stackupLayer = appendNode( stackupGroup, "StackupLayer" );
            wxString   spec_name = stackupLayerName( stackup_item, sublayer_id, "SPEC_LAYER" );
            wxString   ly_name = stackupLayerName( stackup_item, sublayer_id, "LAYER" );

            addAttribute( stackupLayer,  "layerOrGroupRef", ly_name );
            addAttribute( stackupLayer,  "thickness", floatVal( m_scale * stackup_item->GetThickness() ) );
            addAttribute( stackupLayer,  "tolPlus", "0.0" );
            addAttribute( stackupLayer,  "tolMinus", "0.0" );
            addAttribute( stackupLayer,  "sequence", wxString::Format( "%d", sequence++ ) );

            wxXmlNode* specLayerNode = appendNode( stackupLayer, "SpecRef" );
            addAttribute( specLayerNode, "id", spec_name );

            // Insert bottom coating layer after B.Cu
            if( hasCoating && layer_id == B_Cu && sublayer_id == stackup_item->GetSublayersCount() - 1 )
            {
                wxXmlNode* coatingLayer = appendNode( stackupGroup, "StackupLayer" );
                addAttribute( coatingLayer, "layerOrGroupRef", "COATING_BOTTOM" );
                addAttribute( coatingLayer, "thickness", "0.0" );
                addAttribute( coatingLayer, "tolPlus", "0.0" );
                addAttribute( coatingLayer, "tolMinus", "0.0" );
                addAttribute( coatingLayer, "sequence", wxString::Format( "%d", sequence++ ) );

                wxXmlNode* specRefNode = appendNode( coatingLayer, "SpecRef" );
                addAttribute( specRefNode, "id", "SURFACE_FINISH" );
            }
        }
    }
}


void PCB_IO_IPC2581::generateCadLayers( wxXmlNode* aCadLayerNode )
{
    const BOARD_STACKUP& stackup = m_fabStackup->Stackup();

    std::vector<BOARD_STACKUP_ITEM*> layers = stackup.GetList();
    std::set<PCB_LAYER_ID> added_layers;

    for( int i = 0; i < stackup.GetCount(); i++ )
    {
        BOARD_STACKUP_ITEM* stackup_item = layers.at( i );

        for( int sublayer_id = 0; sublayer_id < stackup_item->GetSublayersCount(); sublayer_id++ )
        {
            wxString ly_name = stackupLayerName( stackup_item, sublayer_id, "LAYER" );
            bool     isDielectric = stackup_item->GetType() == BS_ITEM_TYPE_DIELECTRIC;

            if( !stackupRowIncluded( isDielectric, stackup_item->GetBrdLayerId() ) )
            {
                if( !isDielectric )
                    m_layer_name_map.emplace( stackup_item->GetBrdLayerId(), ly_name );

                continue;
            }

            wxXmlNode* cadLayerNode = appendNode( aCadLayerNode, "Layer" );
            addAttribute( cadLayerNode,  "name", ly_name );

            if( isDielectric )
            {

                if( stackup_item->GetTypeName() == KEY_CORE )
                    addAttribute( cadLayerNode,  "layerFunction", "DIELCORE" );
                else
                    addAttribute( cadLayerNode,  "layerFunction", "DIELPREG" );

                addAttribute( cadLayerNode,  "polarity", "POSITIVE" );
                addAttribute( cadLayerNode,  "side", "INTERNAL" );
                continue;
            }
            else
            {
                added_layers.insert( stackup_item->GetBrdLayerId() );
                addLayerAttributes( cadLayerNode, stackup_item->GetBrdLayerId() );
                m_layer_name_map.emplace( stackup_item->GetBrdLayerId(), ly_name );
            }
        }
    }

    LSEQ layer_seq = m_board->GetEnabledLayers().Seq();

    for( PCB_LAYER_ID layer : layer_seq )
    {
        if( added_layers.find( layer ) != added_layers.end() || !layerIncluded( layer ) )
            continue;

        wxString layerName = genLayerString( layer, "LAYER" );
        m_layer_name_map.emplace( layer, layerName );
        added_layers.insert( layer );
        wxXmlNode* cadLayerNode = appendNode( aCadLayerNode, "Layer" );
        addAttribute( cadLayerNode,  "name", layerName );

        addLayerAttributes( cadLayerNode, layer );
    }

    // COATINGCOND goes with the miscellaneous fab layers and its Spec needs IPC-2581C
    if( m_revision == IPC2581::REVISION::C && included( IPC2581::SECTION::MISC_FAB ) )
    {
        surfaceFinishType finishType = getSurfaceFinishType( stackup.m_FinishType );

        if( finishType != surfaceFinishType::NONE )
        {
            wxXmlNode* topCoatingNode = appendNode( aCadLayerNode, "Layer" );
            addAttribute( topCoatingNode, "name", "COATING_TOP" );
            addAttribute( topCoatingNode, "layerFunction", "COATINGCOND" );
            addAttribute( topCoatingNode, "side", "TOP" );
            addAttribute( topCoatingNode, "polarity", "POSITIVE" );

            wxXmlNode* botCoatingNode = appendNode( aCadLayerNode, "Layer" );
            addAttribute( botCoatingNode, "name", "COATING_BOTTOM" );
            addAttribute( botCoatingNode, "layerFunction", "COATINGCOND" );
            addAttribute( botCoatingNode, "side", "BOTTOM" );
            addAttribute( botCoatingNode, "polarity", "POSITIVE" );
        }
    }
}


void PCB_IO_IPC2581::generateDrillLayers( wxXmlNode* aCadLayerNode )
{
    for( const FAB_DRILL_LAYER& layer : m_fabDrillModel->Layers() )
    {
        if( layer.m_Span.m_IsBackdrill )
            continue;

        for( const DRILL_OPERATION& op : layer.m_Holes )
            m_drill_layers[layer.m_Span].push_back( op.m_SourceItem );

        for( const DRILL_OPERATION& op : layer.m_Slots )
        {
            if( op.m_SourceItem->Type() == PCB_PAD_T )
                m_slot_holes[layer.m_Span.Pair()].push_back( static_cast<PAD*>( op.m_SourceItem ) );
        }
    }

    for( const auto& [span, vec] : m_drill_layers )
    {
        wxXmlNode* drillNode = appendNode( aCadLayerNode, "Layer" );
        drillNode->AddAttribute( "name", genLayersString( span.TopLayer(), span.BottomLayer(), "DRILL" ) );
        addAttribute( drillNode,  "layerFunction", "DRILL" );
        addAttribute( drillNode,  "polarity", "POSITIVE" );
        addAttribute( drillNode,  "side", "ALL" );

        wxXmlNode* spanNode = appendNode( drillNode, "Span" );
        addAttribute( spanNode, "fromLayer", genLayerString( span.TopLayer(), "LAYER" ) );
        addAttribute( spanNode, "toLayer", genLayerString( span.BottomLayer(), "LAYER" ) );
    }

    for( const auto& [layers, vec] : m_slot_holes )
    {
        wxXmlNode* drillNode = appendNode( aCadLayerNode, "Layer" );
        drillNode->AddAttribute( "name", genLayersString( layers.first, layers.second, "SLOT" ) );

        addAttribute( drillNode,  "layerFunction", "ROUT" );
        addAttribute( drillNode,  "polarity", "POSITIVE" );
        addAttribute( drillNode,  "side", "ALL" );

        wxXmlNode* spanNode = appendNode( drillNode, "Span" );
        addAttribute( spanNode,  "fromLayer", genLayerString( layers.first, "LAYER" ) );
        addAttribute( spanNode,  "toLayer", genLayerString( layers.second, "LAYER" ) );
    }
}


void PCB_IO_IPC2581::generateAuxilliaryLayers( wxXmlNode* aCadLayerNode )
{
    for( BOARD_ITEM* item : m_board->Tracks() )
    {
        if( item->Type() != PCB_VIA_T )
            continue;

        PCB_VIA* via = static_cast<PCB_VIA*>( item );
        const DRILL_OPERATION* op = m_fabDrillModel->Find(
                DRILL_SPAN( via->TopLayer(), via->BottomLayer(), false, false ), via );

        if( !op )
            continue;

        std::vector<std::tuple<auxLayerType, PCB_LAYER_ID, PCB_LAYER_ID>> new_layers;

        if( op->m_Filled )
            new_layers.emplace_back( auxLayerType::FILLING, via->TopLayer(), via->BottomLayer() );

        if( op->m_Capped )
            new_layers.emplace_back( auxLayerType::CAPPING, via->TopLayer(), via->BottomLayer() );

        for( PCB_LAYER_ID layer : { via->TopLayer(), via->BottomLayer() } )
        {
            bool top = layer == op->m_TopLayer;

            if( top ? op->m_TopPlugged : op->m_BottomPlugged )
                new_layers.emplace_back( auxLayerType::PLUGGING, layer, UNDEFINED_LAYER );

            if( top ? op->m_TopCovered : op->m_BottomCovered )
                new_layers.emplace_back( auxLayerType::COVERING, layer, UNDEFINED_LAYER );

            if( top ? op->m_TopTented : op->m_BottomTented )
                new_layers.emplace_back( auxLayerType::TENTING, layer, UNDEFINED_LAYER );
        }

        for( std::tuple<auxLayerType, PCB_LAYER_ID, PCB_LAYER_ID>& tuple : new_layers )
            m_auxilliary_Layers[tuple].push_back( via );
    }

    for( const auto& [layers, vec] : m_auxilliary_Layers )
    {
        bool add_node = true;

        wxString name;
        wxString layerFunction;

        // clang-format off: suggestion is inconsitent
        switch( std::get<0>(layers) )
        {
        case auxLayerType::COVERING:
            name = "COVERING";
            layerFunction = "COATINGNONCOND";
            break;
        case auxLayerType::PLUGGING:
            name = "PLUGGING";
            layerFunction = "HOLEFILL";
            break;
        case auxLayerType::TENTING:
            name = "TENTING";
            layerFunction = "COATINGNONCOND";
            break;
        case auxLayerType::FILLING:
            name = "FILLING";
            layerFunction = "HOLEFILL";
            break;
        case auxLayerType::CAPPING:
            name = "CAPPING";
            layerFunction = "COATINGCOND";
            break;
        default:
            add_node = false;
            break;
        }
        // clang-format on: suggestion is inconsitent

        if( add_node && !vec.empty() )
        {
            wxXmlNode* node = appendNode( aCadLayerNode, "Layer" );
            addAttribute( node, "layerFunction", layerFunction );
            addAttribute( node, "polarity", "POSITIVE" );

            if( std::get<2>( layers ) == UNDEFINED_LAYER )
            {
                addAttribute( node, "name", genLayerString( std::get<1>( layers ), TO_UTF8( name ) ) );
                addAttribute( node, "side", IsFrontLayer( std::get<1>( layers ) ) ? "TOP" : "BOTTOM" );
            }
            else
            {
                addAttribute( node, "name", genLayersString( std::get<1>( layers ), std::get<2>( layers ),
                                                             TO_UTF8( name ) ) );

                const bool first_external = std::get<1>( layers ) == F_Cu || std::get<1>( layers ) == B_Cu;
                const bool second_external = std::get<2>( layers ) == F_Cu || std::get<2>( layers ) == B_Cu;

                if( first_external )
                {
                    if( second_external )
                        addAttribute( node, "side", "ALL" );
                    else
                        addAttribute( node, "side", "TOP" );
                }
                else
                {
                    if( second_external )
                        addAttribute( node, "side", "BOTTOM" );
                    else
                        addAttribute( node, "side", "INTERNAL" );
                }

                wxXmlNode* spanNode = appendNode( node, "Span" );
                addAttribute( spanNode, "fromLayer", genLayerString( std::get<1>( layers ), "LAYER" ) );
                addAttribute( spanNode, "toLayer", genLayerString( std::get<2>( layers ), "LAYER" ) );
            }
        }
    }
}


void PCB_IO_IPC2581::generateStepSection( wxXmlNode* aCadNode )
{
    wxXmlNode* stepNode = appendNode( aCadNode, "Step" );
    m_step_node = stepNode;
    wxFileName fn( m_board->GetFileName() );
    addAttribute( stepNode,  "name", genString( fn.GetName(), "BOARD" ) );

    if( m_revision == IPC2581::REVISION::C )
        addAttribute( stepNode,  "type", "BOARD" );

    wxXmlNode* datumNode = appendNode( stepNode, "Datum" );
    addAttribute( datumNode,  "x", "0.0" );
    addAttribute( datumNode,  "y", "0.0" );

    if( included( IPC2581::SECTION::PROFILE ) )
        generateProfile( stepNode );

    generateComponents( stepNode );

    // The count shows the assembly size thus it goes with the component data
    if( componentRefEmitted() )
    {
        m_last_padstack = insertNode( stepNode, "NonstandardAttribute" );
        addAttribute( m_last_padstack,  "name", "FOOTPRINT_COUNT" );
        addAttribute( m_last_padstack,  "type", "INTEGER" );
        addAttribute( m_last_padstack,  "value", wxString::Format( "%zu", m_board->Footprints().size() ) );
    }

    if( included( IPC2581::SECTION::LOGICAL_NET ) )
        generateLogicalNets( stepNode );

    if( included( IPC2581::SECTION::PHYSICAL_NET ) )
        generatePhyNetGroup( stepNode );

    generateLayerFeatures( stepNode );
    generateLayerSetDrill( stepNode );
    generateLayerSetAuxilliary( stepNode );
}


void PCB_IO_IPC2581::addPad( wxXmlNode* aContentNode, const PAD* aPad, PCB_LAYER_ID aLayer )
{
    wxXmlNode* padNode = appendNode( aContentNode, "Pad" );
    FOOTPRINT* fp = aPad->GetParentFootprint();

    addPadStack( padNode, aPad );

    if( aPad->GetOrientation() != ANGLE_0 )
    {
        wxXmlNode* xformNode = appendNode( padNode, "Xform" );
        EDA_ANGLE angle = aPad->GetOrientation().Normalize();

        xformNode->AddAttribute( "rotation", floatVal( angle.AsDegrees() ) );
    }

    addLocationNode( padNode, *aPad, false, aLayer );
    addShape( padNode, *aPad, aLayer );

    if( fp )
    {
        wxXmlNode* pinRefNode = appendNode( padNode, "PinRef" );

        if( !suppressed( IPC2581::SUPPRESS::PINREF_COMPONENTREF ) && refDesEmitted() )
            addAttribute( pinRefNode,  "componentRef", componentName( fp ) );

        addAttribute( pinRefNode,  "pin", pinName( aPad ) );
    }
}


void PCB_IO_IPC2581::addVia( wxXmlNode* aContentNode, const PCB_VIA* aVia, PCB_LAYER_ID aLayer )
{
    if( !aVia->FlashLayer( aLayer ) )
        return;

    wxXmlNode* padNode = appendNode( aContentNode, "Pad" );

    addPadStack( padNode, aVia );
    addLocationNode( padNode, aVia->GetPosition().x, aVia->GetPosition().y );

    int width = aVia->GetWidth( aLayer );

    // Mask openings of untented vias include the solder mask expansion, matching the plotted
    // artwork.
    if( IsSolderMaskLayer( aLayer ) )
        width += 2 * aVia->GetSolderMaskExpansion();

    PAD dummy( nullptr );
    int hole = aVia->GetDrillValue();
    dummy.SetDrillSize( VECTOR2I( hole, hole ) );
    dummy.SetPosition( aVia->GetStart() );
    dummy.SetSize( aLayer, VECTOR2I( width, width ) );

    addShape( padNode, dummy, aLayer );
}


void PCB_IO_IPC2581::addPadStack( wxXmlNode* aPadNode, const PAD* aPad )
{
    size_t hash = ipcPadstackHash( aPad );
    wxString name = wxString::Format( "PADSTACK_%zu", m_padstack_dict.size() + 1 );
    auto [ th_pair, success ] = m_padstack_dict.emplace( hash, name );

    if( !suppressed( IPC2581::SUPPRESS::PAD_PADSTACKDEFREF ) )
        addAttribute( aPadNode,  "padstackDefRef", th_pair->second );

    // If we did not insert a new padstack, then we have already added it to the XML
    // and we don't need to add it again.
    if( !success || !included( IPC2581::SECTION::PADSTACKS ) )
        return;

    wxXmlNode* padStackDefNode = new wxXmlNode( wxXML_ELEMENT_NODE, "PadStackDef" );
    addAttribute( padStackDefNode,  "name", name );
    ensureBackdrillSpecs( name, aPad->Padstack() );

    // Use the anchor that exists and queue the node only if there is no anchor
    // A queued node that is already in the tree goes into the Step two times
    if( m_last_padstack )
    {
        insertNodeAfter( m_last_padstack, padStackDefNode );
        m_last_padstack = padStackDefNode;
    }
    else if( m_step_node )
    {
        insertNode( m_step_node, padStackDefNode );
        m_last_padstack = padStackDefNode;
    }
    else
    {
        m_padstacks.push_back( padStackDefNode );
    }

    // Only handle round holes here because IPC2581 does not support non-round holes
    // These will be handled in a slot layer
    if( aPad->HasHole() && aPad->IsRoundDrill() )
    {
        wxXmlNode* padStackHoleNode = appendNode( padStackDefNode, "PadstackHoleDef" );
        padStackHoleNode->AddAttribute( "name", wxString::Format( "%s%d_%d",
                                                                  aPad->GetAttribute() == PAD_ATTRIB::PTH ? "PTH"
                                                                                                          : "NPTH",
                                                                  aPad->GetDrillSize().x, aPad->GetDrillSize().y ) );

        // A round drill with unequal axes is drilled at its smaller axis, like its layer hole
        int diameter = std::min( aPad->GetDrillSize().x, aPad->GetDrillSize().y );
        addAttribute( padStackHoleNode,  "diameter", floatVal( m_scale * diameter ) );
        addAttribute( padStackHoleNode,  "platingStatus", aPad->GetAttribute() == PAD_ATTRIB::PTH ? "PLATED"
                                                                                                  : "NONPLATED" );
        addHoleTolerance( padStackHoleNode,
                          drillProfile().ToleranceFor( aPad->GetAttribute() != PAD_ATTRIB::PTH, diameter ) );
        // A padstack has one hole, so it takes the front-side offset
        addXY( padStackHoleNode, aPad->GetOffset( aPad->Padstack().EffectiveLayerFor( F_Cu ) ) );
    }

    LSEQ layer_seq = aPad->GetLayerSet().Seq();

    for( PCB_LAYER_ID layer : layer_seq )
    {
        if( !m_board->IsLayerEnabled( layer ) || !layerIncluded( layer ) )
            continue;

        const VECTOR2I& offset = aPad->GetOffset( aPad->Padstack().EffectiveLayerFor( layer ) );

        wxXmlNode* padStackPadDefNode = appendNode( padStackDefNode, "PadstackPadDef" );
        addAttribute( padStackPadDefNode,  "layerRef", m_layer_name_map[layer] );
        addAttribute( padStackPadDefNode,  "padUse", "REGULAR" );
        addLocationNode( padStackPadDefNode, offset.x, offset.y );

        if( !aPad->FlashLayer( layer ) )
        {
            PCB_SHAPE shape( nullptr, SHAPE_T::CIRCLE );
            shape.SetStart( offset );
            shape.SetEnd( offset + VECTOR2I( std::min( aPad->GetDrillSize().x, aPad->GetDrillSize().y ) / 2, 0 ) );
            addShape( padStackPadDefNode, shape );
        }
        else
        {
            addShape( padStackPadDefNode, *aPad, layer );
        }
    }
}


void PCB_IO_IPC2581::addPadStack( wxXmlNode* aContentNode, const PCB_VIA* aVia )
{
    const DRILL_OPERATION* op = m_fabDrillModel->Find( DRILL_SPAN( aVia->TopLayer(), aVia->BottomLayer(), false, false ),
                                                       aVia );
    size_t hash = ipcPadstackHash( aVia, op );
    wxString name = wxString::Format( "PADSTACK_%zu", m_padstack_dict.size() + 1 );
    auto [ via_pair, success ] = m_padstack_dict.emplace( hash, name );

    if( !suppressed( IPC2581::SUPPRESS::PAD_PADSTACKDEFREF ) )
        addAttribute( aContentNode,  "padstackDefRef", via_pair->second );

    // If we did not insert a new padstack, then we have already added it to the XML
    // and we don't need to add it again.
    if( !success || !included( IPC2581::SECTION::PADSTACKS ) )
        return;

    wxXmlNode* padStackDefNode = new wxXmlNode( wxXML_ELEMENT_NODE, "PadStackDef" );

    if( m_last_padstack )
        insertNodeAfter( m_last_padstack, padStackDefNode );
    else
        insertNode( m_step_node, padStackDefNode );

    m_last_padstack = padStackDefNode;
    addAttribute( padStackDefNode,  "name", name );
    ensureBackdrillSpecs( name, aVia->Padstack() );

    wxXmlNode* padStackHoleNode = appendNode( padStackDefNode, "PadstackHoleDef" );
    addAttribute( padStackHoleNode, "name", wxString::Format( "PH%d", aVia->GetDrillValue() ) );
    padStackHoleNode->AddAttribute( "diameter", floatVal( m_scale * aVia->GetDrillValue() ) );
    addAttribute( padStackHoleNode, "platingStatus", "VIA" );
    addHoleTolerance( padStackHoleNode, drillProfile().ToleranceFor( false, aVia->GetDrillValue() ) );
    addAttribute( padStackHoleNode, "x", "0.0" );
    addAttribute( padStackHoleNode, "y", "0.0" );

    LSEQ layer_seq = aVia->GetLayerSet().Seq();

    auto addPadShape =
            [&]( PCB_LAYER_ID aLayer, const PCB_VIA* aViaShape, const wxString& aLayerRef, bool aDrill ) -> void
            {
                PCB_SHAPE shape( nullptr, SHAPE_T::CIRCLE );

                if( aDrill )
                {
                    shape.SetEnd( { KiROUND( aViaShape->GetDrillValue() / 2.0 ), 0 } );
                }
                else
                {
                    int width = aViaShape->GetWidth( aLayer );

                    // Mask entries of untented vias include the solder mask expansion,
                    // matching the plotted artwork. Clamp, or a negative expansion
                    // returns as an opening of that size.
                    if( IsSolderMaskLayer( aLayer ) )
                        width = std::max( 0, width + 2 * aViaShape->GetSolderMaskExpansion() );

                    shape.SetEnd( { KiROUND( width / 2.0 ), 0 } );
                }

                wxXmlNode* padStackPadDefNode = appendNode( padStackDefNode, "PadstackPadDef" );
                addAttribute( padStackPadDefNode, "layerRef", aLayerRef );
                addAttribute( padStackPadDefNode, "padUse", "REGULAR" );

                addLocationNode( padStackPadDefNode, 0.0, 0.0 );
                addShape( padStackPadDefNode, shape );
            };

    for( PCB_LAYER_ID layer : layer_seq )
    {
        if( !aVia->FlashLayer( layer ) || !m_board->IsLayerEnabled( layer ) || !layerIncluded( layer ) )
            continue;

        addPadShape( layer, aVia, m_layer_name_map[layer], false );
    }

    if( !op || !included( IPC2581::SECTION::MISC_FAB ) )
        return;

    if( op->m_Filled )
    {
        wxString fillingRef = genLayersString( aVia->TopLayer(), aVia->BottomLayer(), "FILLING" );
        addPadShape( UNDEFINED_LAYER, aVia, fillingRef, true );
    }

    if( op->m_Capped )
    {
        wxString cappingRef = genLayersString( aVia->TopLayer(), aVia->BottomLayer(), "CAPPING" );
        addPadShape( UNDEFINED_LAYER, aVia, cappingRef, true );
    }

    for( PCB_LAYER_ID layer : { aVia->TopLayer(), aVia->BottomLayer() } )
    {
        bool top = layer == op->m_TopLayer;

        if( top ? op->m_TopPlugged : op->m_BottomPlugged )
            addPadShape( layer, aVia, genLayerString( layer, "PLUGGING" ), true );

        if( top ? op->m_TopCovered : op->m_BottomCovered )
            addPadShape( layer, aVia, genLayerString( layer, "COVERING" ), false );

        if( top ? op->m_TopTented : op->m_BottomTented )
            addPadShape( layer, aVia, genLayerString( layer, "TENTING" ), false );
    }
}


// Map the top-level CadHeader/units value to the propertyUnitType enum used
// inside <Property unit="..."/>. The two enumerations differ (MILLIMETER vs MM).
static wxString propertyUnitForCadUnits( const wxString& aCadUnits )
{
    if( aCadUnits == wxT( "MILLIMETER" ) )
        return wxT( "MM" );

    if( aCadUnits == wxT( "MICRON" ) )
        return wxT( "MICRON" );

    if( aCadUnits == wxT( "INCH" ) )
        return wxT( "INCH" );

    return wxT( "MM" );
}


void PCB_IO_IPC2581::ensureBackdrillSpecs( const wxString& aPadstackName, const PADSTACK& aPadstack )
{
    if( m_padstack_backdrill_specs.find( aPadstackName ) != m_padstack_backdrill_specs.end() )
        return;

    const PADSTACK::DRILL_PROPS& secondary = aPadstack.SecondaryDrill();
    const PADSTACK::DRILL_PROPS& tertiary = aPadstack.TertiaryDrill();

    auto hasBackdrill =
            []( const PADSTACK::DRILL_PROPS& aDrill )
            {
                return aDrill.start != UNDEFINED_LAYER && aDrill.end != UNDEFINED_LAYER
                        && ( aDrill.size.x > 0 || aDrill.size.y > 0 );
            };

    if( !hasBackdrill( secondary ) && !hasBackdrill( tertiary ) )
        return;

    if( !m_cad_header_node )
        return;

    auto layerHasRef =
            [&]( PCB_LAYER_ID aLayer ) -> bool
            {
                return m_layer_name_map.find( aLayer ) != m_layer_name_map.end();
            };

    if( hasBackdrill( secondary )
            && ( !layerHasRef( secondary.start ) || !layerHasRef( secondary.end ) ) )
    {
        return;
    }

    if( hasBackdrill( tertiary )
            && ( !layerHasRef( tertiary.start ) || !layerHasRef( tertiary.end ) ) )
    {
        return;
    }

    const BOARD_STACKUP& stackup = m_fabStackup->Stackup();

    LSEQ cuStack = m_board->GetEnabledLayers().CuStack();

    auto createSpec =
            [&]( const PADSTACK::DRILL_PROPS& aDrill, const wxString& aSpecName ) -> wxString
            {
                if( !hasBackdrill( aDrill ) )
                    return wxString();

                auto startLayer = m_layer_name_map.find( aDrill.start );

                if( startLayer == m_layer_name_map.end() )
                    return wxString();

                PCB_LAYER_ID mustNotCut = FabBackdrillMustNotCut( cuStack, aDrill.start, aDrill.end );
                auto         mustNotCutEntry = m_layer_name_map.find( mustNotCut );

                wxXmlNode* specNode = appendNode( m_cad_header_node, "Spec" );
                addAttribute( specNode, "name", aSpecName );

                // START_LAYER
                {
                    wxXmlNode* bd = appendNode( specNode, "Backdrill" );
                    addAttribute( bd, "type", wxT( "START_LAYER" ) );

                    wxXmlNode* p = appendNode( bd, "Property" );
                    addAttribute( p, "layerOrGroupRef", startLayer->second );
                }

                // MUST_NOT_CUT_LAYER (only when a deeper signal layer exists)
                if( mustNotCut != UNDEFINED_LAYER && mustNotCutEntry != m_layer_name_map.end() )
                {
                    wxXmlNode* bd = appendNode( specNode, "Backdrill" );
                    addAttribute( bd, "type", wxT( "MUST_NOT_CUT_LAYER" ) );

                    wxXmlNode* p = appendNode( bd, "Property" );
                    addAttribute( p, "layerOrGroupRef", mustNotCutEntry->second );
                }

                // MAX_STUB_LENGTH: the maximum residual copper allowed above/below the signal layers (ie:
                // between the last signal layer and the must-cut layer).  KiCad has no explicit fabricator
                // tolerance, so use half the dielectric thickness between must-cut and must-not-cut as a
                // nominal midpoint. Falls back to zero if no inner signal exists.
                int stubLength = 0;

                if( mustNotCut != UNDEFINED_LAYER )
                {
                    int dielectric = stackup.GetLayerDistance( aDrill.end, mustNotCut );

                    if( dielectric > 0 )
                        stubLength = dielectric / 2;
                }

                {
                    wxXmlNode* bd = appendNode( specNode, "Backdrill" );
                    addAttribute( bd, "type", wxT( "MAX_STUB_LENGTH" ) );

                    wxXmlNode* p = appendNode( bd, "Property" );
                    addAttribute( p, "value", floatVal( m_scale * stubLength ) );
                    addAttribute( p, "unit", propertyUnitForCadUnits( m_units_str ) );
                }

                m_backdrill_spec_nodes[aSpecName] = specNode;

                return aSpecName;
            };

    int specIndex = m_backdrill_spec_index + 1;

    wxString secondarySpec = createSpec( secondary, wxString::Format( wxT( "BD_%dA" ), specIndex ) );
    wxString tertiarySpec = createSpec( tertiary, wxString::Format( wxT( "BD_%dB" ), specIndex ) );

    if( secondarySpec.IsEmpty() && tertiarySpec.IsEmpty() )
        return;

    m_backdrill_spec_index = specIndex;
    m_padstack_backdrill_specs.emplace( aPadstackName, std::array<wxString, 2>{ secondarySpec, tertiarySpec } );
}


void PCB_IO_IPC2581::addBackdrillSpecRefs( wxXmlNode* aHoleNode, const wxString& aPadstackName )
{
    auto it = m_padstack_backdrill_specs.find( aPadstackName );

    if( it == m_padstack_backdrill_specs.end() )
        return;

    auto addRef =
            [&]( const wxString& aSpecName )
            {
                if( aSpecName.IsEmpty() )
                    return;

                wxXmlNode* specRefNode = appendNode( aHoleNode, "SpecRef" );
                addAttribute( specRefNode,  "id", aSpecName );
                m_backdrill_spec_used.insert( aSpecName );
            };

    for( const wxString& specName : it->second )
        addRef( specName );
}


void PCB_IO_IPC2581::addPostMachiningSpecRefs( wxXmlNode* aHoleNode, const DRILL_OPERATION& aOperation )
{
    if( m_revision != IPC2581::REVISION::C || !m_cad_header_node || aOperation.IsBackdrill() )
        return;

    auto addSide =
            [&]( const DRILL_POST_MACHINING& aMachining, bool aFront )
            {
                bool countersink = aMachining.m_Mode == PAD_DRILL_POST_MACHINING_MODE::COUNTERSINK;
                bool counterbore = aMachining.m_Mode == PAD_DRILL_POST_MACHINING_MODE::COUNTERBORE;

                if( aMachining.m_Size <= 0 || ( !countersink && !counterbore ) )
                    return;

                auto key = std::make_tuple( aFront,
                                            static_cast<int>( aMachining.m_Mode ),
                                            aMachining.m_Size,
                                            counterbore ? aMachining.m_Depth : 0,
                                            countersink ? aMachining.m_Angle : 0 );
                auto [it, inserted] = m_post_machining_specs.try_emplace( key );

                if( inserted )
                {
                    it->second = wxString::Format( countersink ? wxT( "CSK_%zu" ) : wxT( "CBORE_%zu" ),
                                                   m_post_machining_specs.size() );
                    wxXmlNode* spec = appendNode( m_cad_header_node, "Spec" );
                    addAttribute( spec, "name", it->second );

                    auto addValue =
                            [&]( const wxString& aType, const wxString& aValue, const wxString& aUnit )
                            {
                                wxXmlNode* drill = appendNode( spec, "SecondaryDrill" );
                                addAttribute( drill, "type", aType );
                                wxXmlNode* property = appendNode( drill, "Property" );
                                addAttribute( property, "value", aValue );
                                addAttribute( property, "unit", aUnit );
                            };

                    wxString lengthUnit = propertyUnitForCadUnits( m_units_str );
                    addValue( wxT( "MAJOR_DIAMETER" ), floatVal( m_scale * aMachining.m_Size ), lengthUnit );

                    if( counterbore && aMachining.m_Depth > 0 )
                        addValue( wxT( "DEPTH" ), floatVal( m_scale * aMachining.m_Depth ), lengthUnit );

                    if( countersink && aMachining.m_Angle > 0 )
                        addValue( wxT( "ANGLE" ), floatVal( aMachining.m_Angle / 10.0 ), wxT( "DEGREES" ) );

                    wxXmlNode* side = appendNode( spec, "SecondaryDrill" );
                    addAttribute( side, "type", "SIDE" );
                    wxXmlNode* property = appendNode( side, "Property" );
                    addAttribute( property, "text", aFront ? wxT( "TOP" ) : wxT( "BOTTOM" ) );

                    if( ( counterbore && aMachining.m_Depth <= 0 ) || ( countersink && aMachining.m_Angle <= 0 ) )
                    {
                        wxXmlNode* other = appendNode( spec, "SecondaryDrill" );
                        addAttribute( other, "type", "OTHER" );
                        addAttribute( other, "comment", counterbore ? wxT( "COUNTERBORE" ) : wxT( "COUNTERSINK" ) );
                    }
                }

                wxXmlNode* ref = appendNode( aHoleNode, "SpecRef" );
                addAttribute( ref, "id", it->second );
            };

    addSide( aOperation.m_FrontPostMachining, true );
    addSide( aOperation.m_BackPostMachining, false );
}


void PCB_IO_IPC2581::pruneUnusedBackdrillSpecs()
{
    if( !m_cad_header_node )
        return;

    auto it = m_backdrill_spec_nodes.begin();

    while( it != m_backdrill_spec_nodes.end() )
    {
        if( m_backdrill_spec_used.find( it->first ) == m_backdrill_spec_used.end() )
        {
            wxXmlNode* specNode = it->second;

            if( specNode )
            {
                m_cad_header_node->RemoveChild( specNode );
                deleteNode( specNode );
            }

            it = m_backdrill_spec_nodes.erase( it );
        }
        else
        {
            ++it;
        }
    }
}


bool PCB_IO_IPC2581::addPolygonNode( wxXmlNode* aParentNode, const SHAPE_LINE_CHAIN& aPolygon, FILL_T aFillType,
                                     int aWidth, LINE_STYLE aDashType )
{
    wxXmlNode* polygonNode = nullptr;

    if( aPolygon.PointCount() < 3 )
        return false;

    auto make_node =
            [&]()
            {
                polygonNode = appendNode( aParentNode, "Polygon" );
                wxXmlNode* polybeginNode = appendNode( polygonNode, "PolyBegin" );

                const std::vector<VECTOR2I>& pts = aPolygon.CPoints();
                addXY( polybeginNode, pts[0] );

                for( size_t ii = 1; ii < pts.size(); ++ii )
                {
                    wxXmlNode* polyNode = appendNode( polygonNode, "PolyStepSegment" );
                    addXY( polyNode, pts[ii] );
                }

                wxXmlNode* polyendNode = appendNode( polygonNode, "PolyStepSegment" );
                addXY( polyendNode, pts[0] );
            };

    // Allow the case where we don't want line/fill information in the polygon
    if( aFillType == FILL_T::NO_FILL )
    {
        make_node();
        // If we specify a line width, we need to add a LineDescRef node and
        // since this is only valid for a non-filled polygon, we need to create
        // the fillNode as well
        if( aWidth > 0 )
            addLineDesc( polygonNode, aWidth, aDashType, true );
    }
    else
    {
        wxCHECK( aWidth == 0, false );
        make_node();
    }

    addFillDesc( polygonNode, aFillType );

    return true;
}


bool PCB_IO_IPC2581::addPolygonCutouts( wxXmlNode* aParentNode, const SHAPE_POLY_SET::POLYGON& aPolygon )
{
    for( size_t ii = 1; ii < aPolygon.size(); ++ii )
    {
        wxCHECK2( aPolygon[ii].PointCount() >= 3, continue );

        wxXmlNode* cutoutNode = appendNode( aParentNode, "Cutout" );
        wxXmlNode* polybeginNode = appendNode( cutoutNode, "PolyBegin" );

        const std::vector<VECTOR2I>& hole = aPolygon[ii].CPoints();
        addXY( polybeginNode, hole[0] );

        for( size_t jj = 1; jj < hole.size(); ++jj )
        {
            wxXmlNode* polyNode = appendNode( cutoutNode, "PolyStepSegment" );
            addXY( polyNode, hole[jj] );
        }

        wxXmlNode* polyendNode = appendNode( cutoutNode, "PolyStepSegment" );
        addXY( polyendNode, hole[0] );
    }

    return true;
}


bool PCB_IO_IPC2581::addOutlineNode( wxXmlNode* aParentNode, const SHAPE_POLY_SET& aPolySet, int aWidth,
                                     LINE_STYLE aDashType )
{
    if( aPolySet.OutlineCount() == 0 )
        return false;

    wxXmlNode* outlineNode = appendNode( aParentNode, "Outline" );

    const SHAPE_POLY_SET* source = &aPolySet;
    SHAPE_POLY_SET        merged;

    if( aPolySet.OutlineCount() > 1 )
    {
        merged = aPolySet;
        merged.Simplify();

        if( merged.OutlineCount() > 0 )
            source = &merged;
    }

    for( int ii = 0; ii < source->OutlineCount(); ++ii )
    {
        if( !addPolygonNode( outlineNode, source->Outline( ii ) ) )
            wxLogTrace( traceIpc2581, wxS( "Failed to add polygon to outline" ) );
    }

    if( !outlineNode->GetChildren() )
    {
        aParentNode->RemoveChild( outlineNode );
        deleteNode( outlineNode );
        return false;
    }

    addLineDesc( outlineNode, aWidth, aDashType );

    return true;
}


bool PCB_IO_IPC2581::addContourNode( wxXmlNode* aParentNode, const SHAPE_POLY_SET& aPolySet,
                                     int aOutline, FILL_T aFillType, int aWidth, LINE_STYLE aDashType )
{
    if( aPolySet.OutlineCount() < ( aOutline + 1 ) )
        return false;

    wxXmlNode* contourNode = appendNode( aParentNode, "Contour" );

    if( addPolygonNode( contourNode, aPolySet.Outline( aOutline ), aFillType, aWidth, aDashType ) )
    {
        // Do not attempt to add cutouts to shapes that are already hollow
        if( aFillType != FILL_T::NO_FILL )
            addPolygonCutouts( contourNode, aPolySet.Polygon( aOutline ) );
    }
    else
    {
        aParentNode->RemoveChild( contourNode );
        deleteNode( contourNode );
        return false;
    }

    return true;
}


void PCB_IO_IPC2581::generateProfile( wxXmlNode* aStepNode )
{
    SHAPE_POLY_SET board_outline;

    if( !m_board->GetBoardPolygonOutlines( board_outline, false ) || board_outline.OutlineCount() == 0 )
    {
        Report( _( "Board outline is invalid or missing.  Please run DRC." ), RPT_SEVERITY_ERROR );
        return;
    }

    wxXmlNode* profileNode = appendNode( aStepNode, "Profile" );

    if( !addPolygonNode( profileNode, board_outline.Outline( 0 ) ) )
    {
        wxLogTrace( traceIpc2581, wxS( "Failed to add polygon to profile" ) );
        aStepNode->RemoveChild( profileNode );
        deleteNode( profileNode );
        return;
    }

    addPolygonCutouts( profileNode, board_outline.Polygon( 0 ) );
}


static bool isOppositeSideSilk( const FOOTPRINT* aFootprint, PCB_LAYER_ID aLayer )
{
    if( !aFootprint )
        return false;

    if( aLayer != F_SilkS && aLayer != B_SilkS )
        return false;

    if( aFootprint->IsFlipped() )
        return aLayer == F_SilkS;

    return aLayer == B_SilkS;
}


wxXmlNode* PCB_IO_IPC2581::addPackage( wxXmlNode* aContentNode, FOOTPRINT* aFp )
{
    std::unique_ptr<FOOTPRINT> fp( static_cast<FOOTPRINT*>( aFp->Clone() ) );
    fp->SetParentGroup( nullptr );
    fp->SetPosition( { 0, 0 } );
    fp->SetOrientation( ANGLE_0 );

    // Track original flipped state before normalization. This is needed to correctly
    // determine OtherSideView content per IPC-2581C. After flipping, layer IDs swap,
    // so for bottom components, B_SilkS/B_Fab after flip is actually the primary view.
    bool wasFlipped = fp->IsFlipped();

    // Normalize package geometry to the unflipped footprint coordinate system.
    if( fp->IsFlipped() )
        fp->Flip( fp->GetPosition(), FLIP_DIRECTION::TOP_BOTTOM );

    size_t hash = hash_fp_item( fp.get(), HASH_POS | RELATIVE_TO_PARENT_COORDS );
    wxString name = genString( wxString::Format( "%s_%zu",
                                                 fp->GetFPID().GetLibItemName().wx_str(),
                                                 m_footprint_dict.size() + 1 ) );

    auto [ iter, success ] = m_footprint_dict.emplace( hash, name );

    if( !suppressed( IPC2581::SUPPRESS::COMPONENT_PACKAGEREF ) )
        addAttribute( aContentNode,  "packageRef", iter->second );

    // The BOM needs the name but the geometry below goes into the shape dictionaries
    // The export removes the Package thus it must not keep the geometry
    if( !success || !included( IPC2581::SECTION::PACKAGES ) )
        return nullptr;

    // Package and Component nodes are at the same level, so we need to find the parent
    // which should be the Step node
    wxXmlNode* packageNode = new wxXmlNode( wxXML_ELEMENT_NODE, "Package" );
    wxXmlNode* otherSideViewNode = nullptr; // Only set this if we have elements on the back side

    addAttribute( packageNode,  "name", name );
    addAttribute( packageNode,  "type", "OTHER" ); // TODO: Replace with actual package type once we encode this

    // We don't specially identify pin 1 in our footprints, so we need to guess
    if( fp->FindPadByNumber( "1" ) )
        addAttribute( packageNode,  "pinOne", "1" );
    else if ( fp->FindPadByNumber( "A1" ) )
        addAttribute( packageNode,  "pinOne", "A1" );
    else if ( fp->FindPadByNumber( "A" ) )
        addAttribute( packageNode,  "pinOne", "A" );
    else if ( fp->FindPadByNumber( "a" ) )
        addAttribute( packageNode,  "pinOne", "a" );
    else if ( fp->FindPadByNumber( "a1" ) )
        addAttribute( packageNode,  "pinOne", "a1" );
    else if ( fp->FindPadByNumber( "Anode" ) )
        addAttribute( packageNode,  "pinOne", "Anode" );
    else if ( fp->FindPadByNumber( "ANODE" ) )
        addAttribute( packageNode,  "pinOne", "ANODE" );
    else
        addAttribute( packageNode,  "pinOne", "UNKNOWN" );

    // Infer pinOneOrientation from pin 1 position relative to package centroid.
    // IPC-2581C 8.2.3.6 requires a comment attribute when OTHER is used.
    PAD* pinOnePad = fp->FindPadByNumber( "1" );

    if( !pinOnePad )
        pinOnePad = fp->FindPadByNumber( "A1" );

    if( pinOnePad && fp->Pads().size() >= 2 )
    {
        VECTOR2I pinPos = pinOnePad->GetFPRelativePosition();
        BOX2I    fpBBox = fp->GetBoundingBox();
        VECTOR2I center = fpBBox.GetCenter();

        // Use 5% of each dimension as the centerline tolerance band
        int tolX = fpBBox.GetWidth() / 20;
        int tolY = fpBBox.GetHeight() / 20;

        bool onCenterX = std::abs( pinPos.x - center.x ) <= tolX;
        bool onCenterY = std::abs( pinPos.y - center.y ) <= tolY;

        const char* orientation = "OTHER";

        if( onCenterX && onCenterY )
            orientation = "CENTER";
        else if( onCenterX && pinPos.y < center.y )
            orientation = "UPPER_CENTER";
        else if( onCenterX && pinPos.y > center.y )
            orientation = "LOWER_CENTER";
        else if( onCenterY && pinPos.x < center.x )
            orientation = "LEFT";
        else if( onCenterY && pinPos.x > center.x )
            orientation = "RIGHT";
        else if( pinPos.x < center.x && pinPos.y < center.y )
            orientation = "UPPER_LEFT";
        else if( pinPos.x > center.x && pinPos.y < center.y )
            orientation = "UPPER_RIGHT";
        else if( pinPos.x < center.x && pinPos.y > center.y )
            orientation = "LOWER_LEFT";
        else
            orientation = "LOWER_RIGHT";

        addAttribute( packageNode, "pinOneOrientation", orientation );
    }
    else
    {
        addAttribute( packageNode, "pinOneOrientation", "OTHER" );
        addAttribute( packageNode, "comment", "Pin 1 orientation could not be determined" );
    }

    // After normalization: F_CrtYd is top, B_CrtYd is bottom.
    // For bottom components (wasFlipped), these are swapped from original orientation.
    const SHAPE_POLY_SET& courtyard_primary = wasFlipped ? fp->GetCourtyard( B_CrtYd )
                                                         : fp->GetCourtyard( F_CrtYd );
    const SHAPE_POLY_SET& courtyard_other = wasFlipped ? fp->GetCourtyard( F_CrtYd )
                                                       : fp->GetCourtyard( B_CrtYd );

    if( courtyard_primary.OutlineCount() > 0 )
    {
        addOutlineNode( packageNode, courtyard_primary, courtyard_primary.Outline( 0 ).Width(), LINE_STYLE::SOLID );
    }
    else
    {
        SHAPE_POLY_SET bbox = fp->GetBoundingHull();
        addOutlineNode( packageNode, bbox );
    }

    if( courtyard_other.OutlineCount() > 0 )
    {
        if( m_revision == IPC2581::REVISION::C )
        {
            otherSideViewNode = new wxXmlNode( wxXML_ELEMENT_NODE, "OtherSideView" );
            addOutlineNode( otherSideViewNode, courtyard_other, courtyard_other.Outline( 0 ).Width(),
                            LINE_STYLE::SOLID );
        }
    }

    wxXmlNode* pickupPointNode = appendNode( packageNode, "PickupPoint" );
    addAttribute( pickupPointNode,  "x", "0.0" );
    addAttribute( pickupPointNode,  "y", "0.0" );

    std::map<PCB_LAYER_ID, std::map<bool, std::vector<BOARD_ITEM*>>> elements;

    for( BOARD_ITEM* item : fp->GraphicalItems() )
    {
        PCB_LAYER_ID layer = item->GetLayer();

        /// IPC2581 only supports the documentation layers for production and post-production
        /// All other layers are ignored
        /// TODO: Decide if we should place the other layers from footprints on the board
        if( layer != F_SilkS && layer != B_SilkS && layer != F_Fab && layer != B_Fab )
            continue;

        if( m_revision == IPC2581::REVISION::B && isOppositeSideSilk( fp.get(), layer ) )
            continue;

        bool is_abs = true;

        if( item->Type() == PCB_SHAPE_T )
        {
            PCB_SHAPE* shape = static_cast<PCB_SHAPE*>( item );

            // Circles and Rectanges only have size information so we need to place them in
            // a separate node that has a location
            if( shape->GetShape() == SHAPE_T::CIRCLE || shape->GetShape() == SHAPE_T::RECTANGLE )
                is_abs = false;
        }

        elements[item->GetLayer()][is_abs].push_back( item );
    }

    auto add_base_node =
            [&]( PCB_LAYER_ID aLayer ) -> wxXmlNode*
            {
                wxXmlNode* parent = packageNode;

                // Determine if this layer content should go in OtherSideView.
                // Per IPC-2581C, OtherSideView contains geometry visible from the opposite
                // side of the package body from the primary view.
                //
                // For non-flipped (top) components: B_SilkS/B_Fab → OtherSideView
                // For flipped (bottom) components after normalization: F_SilkS/F_Fab → OtherSideView
                //   (because after flip, B_SilkS/B_Fab contains the original primary graphics)
                bool is_other_side = wasFlipped ? ( aLayer == F_SilkS || aLayer == F_Fab )
                                                : ( aLayer == B_SilkS || aLayer == B_Fab );

                if( is_other_side && m_revision == IPC2581::REVISION::C )
                {
                    if( !otherSideViewNode )
                        otherSideViewNode = new wxXmlNode( wxXML_ELEMENT_NODE, "OtherSideView" );

                    parent = otherSideViewNode;
                }

                wxString nodeName;

                if( aLayer == F_SilkS || aLayer == B_SilkS )
                    nodeName = "SilkScreen";
                else if( aLayer == F_Fab || aLayer == B_Fab )
                    nodeName = "AssemblyDrawing";
                else
                    wxASSERT( false );

                wxXmlNode* new_node = appendNode( parent, nodeName );
                return new_node;
            };

    auto add_marking_node =
            [&]( wxXmlNode* aNode ) -> wxXmlNode*
            {
                wxXmlNode* marking_node = appendNode( aNode, "Marking" );
                addAttribute( marking_node,  "markingUsage", "NONE" );
                return marking_node;
            };

    std::map<PCB_LAYER_ID, wxXmlNode*> layer_nodes;
    std::map<PCB_LAYER_ID, BOX2I> layer_bbox;

    for( PCB_LAYER_ID layer : { F_Fab, B_Fab } )
    {
        if( elements.find( layer ) != elements.end() )
        {
            if( elements[layer][true].size() > 0 )
                layer_bbox[layer] = elements[layer][true][0]->GetBoundingBox();
            else if( elements[layer][false].size() > 0 )
                layer_bbox[layer] = elements[layer][false][0]->GetBoundingBox();
        }
    }

    for( auto& [layer, map] : elements )
    {
        wxXmlNode* layer_node = add_base_node( layer );
        wxXmlNode* marking_node = add_marking_node( layer_node );
        wxXmlNode* group_node = appendNode( marking_node, "UserSpecial" );
        bool update_bbox = false;

        if( layer == F_Fab || layer == B_Fab )
        {
            layer_nodes[layer] = layer_node;
            update_bbox = true;
        }

        for( auto& [is_abs, vec] : map )
        {
            for( BOARD_ITEM* item : vec )
            {
                wxXmlNode* output_node = nullptr;

                if( update_bbox )
                    layer_bbox[layer].Merge( item->GetBoundingBox() );

                if( !is_abs )
                    output_node = add_marking_node( layer_node );
                else
                    output_node = group_node;

                switch( item->Type() )
                {
                case PCB_TEXT_T:
                {
                    PCB_TEXT* text = static_cast<PCB_TEXT*>( item );

                    if( text->IsKnockout() )
                        addKnockoutText( output_node, text );
                    else
                        addText( output_node, text, text->GetFontMetrics() );

                    break;
                }

                case PCB_TEXTBOX_T:
                {
                    PCB_TEXTBOX* text = static_cast<PCB_TEXTBOX*>( item );
                    addText( output_node, text, text->GetFontMetrics() );

                    // We want to force this to be a polygon to get absolute coordinates
                    if( text->IsBorderEnabled() )
                    {
                        SHAPE_POLY_SET poly_set;
                        text->GetEffectiveShape()->TransformToPolygon( poly_set, 0, ERROR_INSIDE );
                        addContourNode( output_node, poly_set, 0, FILL_T::NO_FILL, text->GetBorderWidth() );
                    }

                    break;
                }

                case PCB_SHAPE_T:
                {
                    if( !is_abs )
                        addLocationNode( output_node, *static_cast<PCB_SHAPE*>( item ) );

                    // When in Marking context (!is_abs), use inline geometry to avoid
                    // unresolved UserPrimitiveRef errors in validators like Vu2581
                    addShape( output_node, *static_cast<PCB_SHAPE*>( item ), !is_abs );

                    break;
                }

                default: break;
                }
            }
        }

        if( group_node->GetChildren() == nullptr )
        {
            marking_node->RemoveChild( group_node );
            layer_node->RemoveChild( marking_node );
            delete group_node;
            delete marking_node;
        }
    }

    for( auto& [layer, bbox] : layer_bbox )
    {
        if( bbox.GetWidth() > 0 )
        {
            wxXmlNode* outlineNode = insertNode( layer_nodes[layer], "Outline" );

            SHAPE_LINE_CHAIN outline;
            std::vector<VECTOR2I> points( 4 );
            points[0] = bbox.GetPosition();
            points[2] = bbox.GetEnd();
            points[1].x = points[0].x;
            points[1].y = points[2].y;
            points[3].x = points[2].x;
            points[3].y = points[0].y;

            outline.Append( points );
            addPolygonNode( outlineNode, outline, FILL_T::NO_FILL, 0 );
            addLineDesc( outlineNode, 0, LINE_STYLE::SOLID );
        }
    }

    std::map<wxString, wxXmlNode*> pin_nodes;

    for( size_t ii = 0; ii < fp->Pads().size(); ++ii )
    {
        PAD* pad = fp->Pads()[ii];
        FAB_PIN fabPin = MakeFabPin( *pad, ii );
        wxString pin_name = sanitizeId( fabPin.m_name );
        wxXmlNode* pinNode = nullptr;

        auto [ it, inserted ] = pin_nodes.emplace( pin_name, nullptr );

        if( inserted )
        {
            pinNode = appendNode( packageNode, "Pin" );
            it->second = pinNode;

            addAttribute( pinNode,  "number", pin_name );

            switch( fabPin.m_electrical )
            {
            case FAB_ELECTRICAL::MECHANICAL: addAttribute( pinNode, "electricalType", "MECHANICAL" ); break;
            case FAB_ELECTRICAL::ELECTRICAL: addAttribute( pinNode, "electricalType", "ELECTRICAL" ); break;
            case FAB_ELECTRICAL::UNDEFINED:  addAttribute( pinNode, "electricalType", "UNDEFINED" );  break;
            }

            if( pad->HasHole() )
                addAttribute( pinNode,  "type", "THRU" );
            else
                addAttribute( pinNode,  "type", "SURFACE" );

            if( pad->GetFPRelativeOrientation() != ANGLE_0 )//|| fp->IsFlipped() )
            {
                wxXmlNode* xformNode = appendNode( pinNode, "Xform" );
                EDA_ANGLE pad_angle = pad->GetFPRelativeOrientation().Normalize();

                if( fp->IsFlipped() )
                    pad_angle = pad_angle.Invert().Normalize();

                if( pad_angle != ANGLE_0 )
                    xformNode->AddAttribute( "rotation", floatVal( pad_angle.AsDegrees() ) );
            }

            addLocationNode( pinNode, *pad, true, pad->GetLayer() );
            addShape( pinNode, *pad, pad->GetLayer() );
        }

        // We just need the padstack, we don't need the reference here.  The reference will be
        // created in the LayerFeature set
        wxXmlNode dummy;
        addPadStack( &dummy, pad );
    }

    if( otherSideViewNode )
        packageNode->AddChild( otherSideViewNode );

    return packageNode;
}


void PCB_IO_IPC2581::generateComponents( wxXmlNode* aStepNode )
{
    std::vector<wxXmlNode*> componentNodes;
    std::vector<wxXmlNode*> packageNodes;
    std::set<wxString> packageNames;

    bool generate_unique = m_OEMRef.empty();

    reportPhase( _( "Generating components" ) );

    if( m_progressReporter )
        m_progressReporter->SetMaxProgress( (int) m_board->Footprints().size() );

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        tickProgress();
        FAB_COMPONENT_ROW row = MakeFabComponentRow( *fp, m_variantName );

        wxXmlNode* componentNode = new wxXmlNode( wxXML_ELEMENT_NODE, "Component" );

        if( refDesEmitted() )
            addAttribute( componentNode,  "refDes", componentName( fp ) );

        // addPackage gets a copy without the duplicates
        // Thus it records only the first footprint of each Package
        for( PAD* pad : fp->Pads() )
        {
            if( pad->GetNetCode() > 0 )
                m_net_pin_dict[pad->GetNetCode()].emplace_back( componentName( fp ), pinName( pad ) );
        }

        wxXmlNode* pkg = addPackage( componentNode, fp );

        if( pkg )
            packageNodes.push_back( pkg );

        wxString name = generate_unique ? wxString() : row.Field( m_OEMRef );

        if( name.IsEmpty() )
        {
            name = wxString::Format( "%s_%s_%s",
                                     fp->GetFPID().GetFullLibraryName(),
                                     fp->GetFPID().GetLibItemName().wx_str(),
                                     row.Value() );
        }

        if( !m_OEMRef_dict.emplace( fp, name ).second )
        {
            Report( _( "Duplicate footprint pointers encountered; IPC-2581 output may be incorrect." ),
                    RPT_SEVERITY_ERROR );
        }

        addAttribute( componentNode,  "part", genString( name, "REF" ) );
        addAttribute( componentNode,  "layerRef", m_layer_name_map[fp->GetLayer()] );

        if( row.m_mount == FAB_MOUNT::THT )
            addAttribute( componentNode,  "mountType", "THMT" );
        else if( row.m_mount == FAB_MOUNT::SMT )
            addAttribute( componentNode,  "mountType", "SMT" );
        else
            addAttribute( componentNode,  "mountType", "OTHER" );

        if( fp->GetOrientation() != ANGLE_0 || fp->IsFlipped() )
        {
            wxXmlNode* xformNode = appendNode( componentNode, "Xform" );

            EDA_ANGLE fp_angle = fp->GetOrientation().Normalize();

            if( fp->IsFlipped() )
                fp_angle = ( fp_angle.Invert() - ANGLE_180 ).Normalize();

            if( fp_angle != ANGLE_0 )
                addAttribute( xformNode, "rotation", floatVal( fp_angle.AsDegrees(), 2 ) );

            if( fp->IsFlipped() )
                addAttribute( xformNode,  "mirror", "true" );
        }

        addLocationNode( componentNode, fp->GetPosition().x, fp->GetPosition().y );

        componentNodes.push_back( componentNode );
    }

    // The loop above fills the dictionaries that the BOM and the LogicalNet read
    // Thus it always runs and only the attachments below use the function mode
    auto attachOrDrop =
            [&]( std::vector<wxXmlNode*>& aNodes, IPC2581::SECTION aSection, bool aInsert )
            {
                bool keep = included( aSection );

                for( wxXmlNode*& node : aNodes )
                {
                    if( !keep )
                    {
                        deleteNode( node );
                    }
                    else if( aInsert )
                    {
                        insertNode( aStepNode, node );
                        m_last_padstack = node;
                    }
                    else
                    {
                        aStepNode->AddChild( node );
                    }
                }

                if( !keep )
                    aNodes.clear();
            };

    attachOrDrop( m_padstacks, IPC2581::SECTION::PADSTACKS, true );
    attachOrDrop( packageNodes, IPC2581::SECTION::PACKAGES, false );
    attachOrDrop( componentNodes, IPC2581::SECTION::COMPONENTS, false );
}


void PCB_IO_IPC2581::generateLogicalNets( wxXmlNode* aStepNode )
{
    reportPhase( _( "Generating logical netlist" ) );

    for( auto& [ net, pin_pair] : m_net_pin_dict )
    {
        wxXmlNode* netNode = appendNode( aStepNode, "LogicalNet" );
        addAttribute( netNode,  "name", netName( m_board->GetNetInfo().GetNetItem( net )->GetNetname() ) ) ;

        for( auto& [cmp, pin] : pin_pair )
        {
            wxXmlNode* netPinNode = appendNode( netNode, "PinRef" );

            if( !suppressed( IPC2581::SUPPRESS::PINREF_COMPONENTREF ) && refDesEmitted() )
                addAttribute( netPinNode,  "componentRef", cmp );

            addAttribute( netPinNode,  "pin", pin );
        }
        //TODO: Finish
    }
}


void PCB_IO_IPC2581::generatePhyNetGroup( wxXmlNode* aStepNode )
{
    struct NET_POINT
    {
        VECTOR2I     m_pos;
        PCB_LAYER_ID m_layer;
        PCB_LAYER_ID m_secondary;
        wxString     m_exposure;
        bool         m_end;
        bool         m_via;
        int          m_width;
        int          m_drill;
        const PAD*   m_pad;
    };

    std::map<int, std::vector<NET_POINT>> byNet;

    reportPhase( _( "Generating physical netlist" ) );
    std::vector<FAB_TEST_POINT> testPoints = FabTestPoints( *m_board );

    if( m_progressReporter )
        m_progressReporter->SetMaxProgress( static_cast<int>( testPoints.size() ) );

    // Section 8.2.3.9.1 makes a physical net point a location that you can probe
    // Thus only a feature on an outer layer applies
    auto exposure =
            []( const FAB_TEST_POINT& aPoint ) -> wxString
            {
                bool frontOpen = !aPoint.m_front || aPoint.m_frontMask;
                bool backOpen = !aPoint.m_back || aPoint.m_backMask;

                if( frontOpen && backOpen )
                    return wxT( "EXPOSED" );

                if( backOpen )
                    return wxT( "COVERED_PRIMARY" );

                if( frontOpen )
                    return wxT( "COVERED_SECONDARY" );

                return wxT( "COVERED" );
            };

    // Keep IPC-2581's pad-first order within each physical net
    for( bool wantPad : { true, false } )
    {
        for( const FAB_TEST_POINT& testPoint : testPoints )
        {
            // Buried vias and inner-only pads cannot be probed
            if( ( testPoint.m_pad != nullptr ) != wantPad
                || testPoint.m_netCode <= 0
                || ( !testPoint.m_front && !testPoint.m_back ) )
            {
                continue;
            }

            NET_POINT point;
            point.m_pos = testPoint.m_position;
            point.m_layer = testPoint.m_front ? F_Cu : B_Cu;
            point.m_secondary = ( testPoint.m_front && testPoint.m_back ) ? B_Cu : UNDEFINED_LAYER;
            point.m_exposure = exposure( testPoint );
            point.m_end = testPoint.m_netEnd;
            point.m_via = testPoint.m_via != nullptr;
            point.m_width = testPoint.m_pad ? testPoint.m_pad->GetSize( point.m_layer ).x
                                            : testPoint.m_via->GetWidth( point.m_layer );
            point.m_drill = testPoint.m_drill;
            point.m_pad = testPoint.m_pad;
            byNet[testPoint.m_netCode].push_back( point );
            tickProgress();
        }
    }

    if( byNet.empty() )
        return;

    wxXmlNode* groupNode = appendNode( aStepNode, "PhyNetGroup" );
    addAttribute( groupNode, "name", "NETS" );

    for( const auto& [netcode, points] : byNet )
    {
        NETINFO_ITEM* net = m_board->GetNetInfo().GetNetItem( netcode );

        if( !net )
            continue;

        // NetKey is one key for LogicalNet@name and PhyNet@name
        // Thus the two views of a net must not have the same name
        wxXmlNode* netNode = appendNode( groupNode, "PhyNet" );
        addAttribute( netNode, "name", netName( net->GetNetname(), wxT( "_PHY" ) ) );

        for( const NET_POINT& point : points )
        {
            wxXmlNode* pointNode = appendNode( netNode, "PhyNetPoint" );
            addXY( pointNode, point.m_pos );
            addAttribute( pointNode, "layerRef", m_layer_name_map[point.m_layer] );

            if( point.m_secondary != UNDEFINED_LAYER )
                addAttribute( pointNode, "secondaryLayerRef", m_layer_name_map[point.m_secondary] );

            addAttribute( pointNode, "netNode", point.m_end ? "END" : "MIDDLE" );
            addAttribute( pointNode, "exposure", point.m_exposure );

            if( point.m_via )
                addAttribute( pointNode, "via", "true" );

            if( point.m_pad )
            {
                addShape( pointNode, *point.m_pad, point.m_layer );
            }
            else
            {
                PAD dummy( nullptr );
                dummy.SetPosition( point.m_pos );
                dummy.SetSize( point.m_layer, VECTOR2I( point.m_width, point.m_width ) );

                if( point.m_drill > 0 )
                    dummy.SetDrillSize( VECTOR2I( point.m_drill, point.m_drill ) );

                addShape( pointNode, dummy, point.m_layer );
            }
        }
    }
}


void PCB_IO_IPC2581::generateLayerFeatures( wxXmlNode* aStepNode )
{
    LSEQ layers = m_board->GetEnabledLayers().Seq();
    const NETINFO_LIST& nets = m_board->GetNetInfo();
    FAB_LAYER_INDEX index( *m_board );

    for( PCB_LAYER_ID layer : layers )
    {
        if( !layerIncluded( layer ) )
            continue;

        if( m_progressReporter )
            m_progressReporter->SetMaxProgress( nets.GetNetCount() * layers.size() );


        wxXmlNode* layerNode = appendNode( aStepNode, "LayerFeature" );
        addAttribute( layerNode,  "layerRef", m_layer_name_map[layer] );

        const FAB_LAYER_INDEX::NET_ITEMS& netsOnLayer = index.Items( layer );

        auto process_net =
                [&]( int net )
                {
                    auto netItems = netsOnLayer.find( net );

                    if( netItems == netsOnLayer.end() || netItems->second.empty() )
                        return;

                    generateLayerSetNet( layerNode, layer, netItems->second );
                };

        for( const NETINFO_ITEM* net : nets )
        {
            tickProgress( wxString::Format( _( "Exporting layer %s, net %s" ),
                                            m_board->GetLayerName( layer ),
                                            net->GetNetname() ) );

            process_net( net->GetNetCode() );
        }

        if( layerNode->GetChildren() == nullptr )
        {
            aStepNode->RemoveChild( layerNode );
            deleteNode( layerNode );
        }
    }
}


void PCB_IO_IPC2581::generateLayerSetDrill( wxXmlNode* aLayerNode )
{
    if( !included( IPC2581::SECTION::DRILL_ROUT ) )
        return;

    int hole_count = 1;

    for( const auto& [span, vec] : m_drill_layers )
    {
        wxXmlNode* layerNode = appendNode( aLayerNode, "LayerFeature" );
        layerNode->AddAttribute( "layerRef", genLayersString( span.TopLayer(), span.BottomLayer(), "DRILL" ) );

        for( BOARD_ITEM* item : vec )
        {
            if( item->Type() == PCB_VIA_T )
            {
                PCB_VIA* via = static_cast<PCB_VIA*>( item );
                const DRILL_OPERATION* operation = m_fabDrillModel->Find( span, via );

                if( !operation )
                    continue;

                auto it = m_padstack_dict.find( ipcPadstackHash( via, operation ) );

                if( it == m_padstack_dict.end() )
                {
                    Report( _( "Via uses unsupported padstack; omitted from drill data." ), RPT_SEVERITY_WARNING );
                    continue;
                }

                wxXmlNode* padNode = appendNode( layerNode, "Set" );
                addAttribute( padNode,  "geometry", it->second );

                if( via->GetNetCode() > 0 )
                    addAttribute( padNode,  "net", netName( via->GetNetname() ) );

                wxXmlNode* holeNode = appendNode( padNode, "Hole" );
                addAttribute( holeNode,  "name", wxString::Format( "H%d", hole_count++ ) );
                addAttribute( holeNode,  "diameter", floatVal( m_scale * operation->m_Diameter ) );
                addAttribute( holeNode,  "platingStatus", "VIA" );
                addHoleTolerance( holeNode, drillProfile().ToleranceFor( *operation ) );
                addXY( holeNode, via->GetPosition() );
                addBackdrillSpecRefs( holeNode, it->second );
                addPostMachiningSpecRefs( holeNode, *operation );
            }
            else if( item->Type() == PCB_PAD_T )
            {
                PAD* pad = static_cast<PAD*>( item );
                const DRILL_OPERATION* operation = m_fabDrillModel->Find( span, pad, true );

                if( !operation )
                    continue;

                auto it = m_padstack_dict.find( ipcPadstackHash( pad ) );

                if( it == m_padstack_dict.end() )
                {
                    Report( _( "Pad uses unsupported padstack; hole was omitted from drill data." ),
                            RPT_SEVERITY_WARNING );
                    continue;
                }

                wxXmlNode* padNode = appendNode( layerNode, "Set" );
                addAttribute( padNode,  "geometry", it->second );

                if( pad->GetNetCode() > 0 )
                    addAttribute( padNode,  "net", netName( pad->GetNetname() ) );

                wxXmlNode* holeNode = appendNode( padNode, "Hole" );
                addAttribute( holeNode, "name", wxString::Format( "H%d", hole_count++ ) );
                addAttribute( holeNode, "diameter", floatVal( m_scale * operation->m_Diameter ) );
                addAttribute( holeNode, "platingStatus", pad->GetAttribute() == PAD_ATTRIB::PTH ? "PLATED"
                                                                                                : "NONPLATED" );
                addHoleTolerance( holeNode, drillProfile().ToleranceFor( *operation ) );
                addXY( holeNode, pad->GetPosition() );
                addBackdrillSpecRefs( holeNode, it->second );
                addPostMachiningSpecRefs( holeNode, *operation );
            }
        }
    }

    hole_count = 1;

    for( const auto& [layers, vec] : m_slot_holes )
    {
        wxXmlNode* layerNode = appendNode( aLayerNode, "LayerFeature" );
        layerNode->AddAttribute( "layerRef", genLayersString( layers.first, layers.second, "SLOT" ) );

        for( PAD* pad : vec )
        {
            wxXmlNode* padNode = appendNode( layerNode, "Set" );

            if( pad->GetNetCode() > 0 )
                addAttribute( padNode, "net", netName( pad->GetNetname() ) );

            addSlotCavity( padNode, *pad, wxString::Format( "SLOT%d", hole_count++ ) );

            // SlotCavity has no SpecRef, so the slot's own Set carries its post-machining
            DRILL_SPAN span( layers.first, layers.second, false, false );

            if( const DRILL_OPERATION* operation = m_fabDrillModel->Find( span, pad, true ) )
                addPostMachiningSpecRefs( padNode, *operation );
        }
    }
}


void PCB_IO_IPC2581::generateLayerSetNet( wxXmlNode* aLayerNode, PCB_LAYER_ID aLayer,
                                          const std::vector<BOARD_ITEM*>& aItems )
{
    auto it = aItems.begin();
    wxXmlNode* layerSetNode = appendNode( aLayerNode, "Set" );
    wxXmlNode* featureSetNode = appendNode( layerSetNode, "Features" );
    wxXmlNode* specialNode = appendNode( featureSetNode, "UserSpecial" );

    bool has_via = false;
    bool has_pad = false;

    wxXmlNode* padSetNode = nullptr;

    wxXmlNode* viaSetNode = nullptr;

    wxXmlNode* teardropLayerSetNode = nullptr;
    wxXmlNode* teardropFeatureSetNode = nullptr;

    bool teardrop_warning = false;

    if( BOARD_CONNECTED_ITEM* item = dynamic_cast<BOARD_CONNECTED_ITEM*>( *it );
        IsCopperLayer( aLayer ) && item )
    {
        if( item->GetNetCode() > 0 )
            addAttribute( layerSetNode, "net", netName( item->GetNetname() ) );
    }

    auto add_track =
            [&]( PCB_TRACK* track )
            {
                if( track->Type() == PCB_TRACE_T )
                {
                    PCB_SHAPE shape( nullptr, SHAPE_T::SEGMENT );
                    shape.SetStart( track->GetStart() );
                    shape.SetEnd( track->GetEnd() );
                    shape.SetWidth( FabTrackWidth( *track, aLayer ) );
                    addShape( specialNode, shape );
                }
                else if( track->Type() == PCB_ARC_T )
                {
                    const PCB_ARC* arc = static_cast<const PCB_ARC*>( track );

                    // Too small arcs cannot be really handled: arc center (and arc radius)
                    // cannot be safely computed
                    if( !arc->IsDegenerated( 10 /* in IU */ ) )
                    {
                        PCB_SHAPE shape( nullptr, SHAPE_T::ARC );
                        shape.SetArcGeometry( arc->GetStart(), arc->GetMid(), arc->GetEnd() );
                        shape.SetWidth( FabTrackWidth( *arc, aLayer ) );
                        addShape( specialNode, shape );
                    }
                    else
                    {
                        // Approximate this very small arc by a segment.
                        PCB_SHAPE shape( nullptr, SHAPE_T::SEGMENT );
                        shape.SetStart( track->GetStart() );
                        shape.SetEnd( track->GetEnd() );
                        shape.SetWidth( FabTrackWidth( *track, aLayer ) );
                        addShape( specialNode, shape );
                    }
                }
                else
                {
                    if( !viaSetNode )
                    {
                        if( !has_pad )
                        {
                            viaSetNode = layerSetNode;
                            has_via = true;
                        }
                        else
                        {
                            viaSetNode = appendNode( layerSetNode, "Set" );

                            if( track->GetNetCode() > 0 )
                                addAttribute( viaSetNode,  "net", netName( track->GetNetname() ) );
                        }

                        addAttribute( viaSetNode,  "padUsage", "VIA" );
                    }

                    addVia( viaSetNode, static_cast<PCB_VIA*>( track ), aLayer );
                }
            };

    auto add_zone =
            [&]( ZONE* zone )
            {
                wxXmlNode* zoneFeatureNode = specialNode;

                if( zone->IsTeardropArea() )
                {
                    if( m_revision == IPC2581::REVISION::C )
                    {
                        if( !teardropFeatureSetNode )
                        {
                            teardropLayerSetNode = appendNode( aLayerNode, "Set" );
                            addAttribute( teardropLayerSetNode,  "geometryUsage", "TEARDROP" );

                            if( zone->GetNetCode() > 0 )
                                addAttribute( teardropLayerSetNode,  "net", netName( zone->GetNetname() ) );

                            wxXmlNode* new_teardrops = appendNode( teardropLayerSetNode, "Features" );
                            addLocationNode( new_teardrops, 0.0, 0.0 );
                            teardropFeatureSetNode = appendNode( new_teardrops, "UserSpecial" );
                        }

                        zoneFeatureNode = teardropFeatureSetNode;
                    }
                    else if( !teardrop_warning )
                    {
                        Report( _( "Teardrops are not supported in IPC-2581 revision B; they were exported as zones." ),
                                RPT_SEVERITY_WARNING );
                        teardrop_warning = true;
                    }
                }
                else
                {
                    if( FOOTPRINT* fp = zone->GetParentFootprint() )
                    {
                        wxXmlNode* tempSetNode = appendNode( aLayerNode, "Set" );
                        wxString refDes = componentName( fp );

                        if( componentRefEmitted() )
                            addAttribute( tempSetNode,  "componentRef", refDes );

                        wxXmlNode* newFeatures = appendNode( tempSetNode, "Features" );
                        addLocationNode( newFeatures, 0.0, 0.0 );
                        zoneFeatureNode = appendNode( newFeatures, "UserSpecial" );
                    }
                }

                SHAPE_POLY_SET& zone_shape = *zone->GetFilledPolysList( aLayer );

                for( int ii = 0; ii < zone_shape.OutlineCount(); ++ii )
                    addContourNode( zoneFeatureNode, zone_shape, ii );
            };

    auto add_shape =
            [&] ( PCB_SHAPE* shape )
            {
                PCB_SHAPE adjusted( nullptr );

                if( FabMaskShape( *shape, aLayer, adjusted ) )
                    shape = &adjusted;

                FOOTPRINT* fp = shape->GetParentFootprint();

                if( fp )
                {
                    wxXmlNode* tempSetNode = appendNode( aLayerNode, "Set" );

                    if( m_revision == IPC2581::REVISION::C )
                        addAttribute( tempSetNode,  "geometryUsage", "GRAPHIC" );

                    bool link_to_component = true;

                    if( m_revision == IPC2581::REVISION::B && isOppositeSideSilk( fp, shape->GetLayer() ) )
                        link_to_component = false;

                    if( link_to_component )
                    {
                        if( componentRefEmitted() )
                            addAttribute( tempSetNode,  "componentRef", componentName( fp ) );
                    }

                    wxXmlNode* tempFeature = appendNode( tempSetNode, "Features" );

                    addLocationNode( tempFeature, *shape );
                    addShape( tempFeature, *shape );
                }
                else if( shape->GetShape() == SHAPE_T::CIRCLE
                        || shape->GetShape() == SHAPE_T::RECTANGLE
                        || shape->GetShape() == SHAPE_T::POLY )
                {
                    wxXmlNode* tempSetNode = appendNode( aLayerNode, "Set" );

                    // The net only belongs on the copper feature; the mask copy of a netted
                    // copper shape must not carry a net attribute.
                    if( shape->GetNetCode() > 0 && IsCopperLayer( aLayer ) )
                        addAttribute( tempSetNode,  "net", netName( shape->GetNetname() ) );

                    wxXmlNode* tempFeature = appendNode( tempSetNode, "Features" );
                    addLocationNode( tempFeature, *shape );
                    addShape( tempFeature, *shape );
                }
                else
                {
                    addShape( specialNode, *shape );
                }
            };

    auto add_text =
            [&] ( BOARD_ITEM* text )
            {
                EDA_TEXT*  text_item = nullptr;
                FOOTPRINT* fp = text->GetParentFootprint();

                if( PCB_TEXT* pcb_text = dynamic_cast<PCB_TEXT*>( text ) )
                    text_item = static_cast<EDA_TEXT*>( pcb_text );
                else if( PCB_TEXTBOX* pcb_textbox = dynamic_cast<PCB_TEXTBOX*>( text ) )
                    text_item = static_cast<EDA_TEXT*>( pcb_textbox );

                if( !text_item || !text_item->IsVisible() )
                    return;

                wxString content = text_item->GetShownText( RESOLVED );

                if( content.empty() )
                    return;

                bool isWhitespace = content.Strip( wxString::both ).empty();
                bool isKnockout = text->Type() == PCB_TEXT_T && static_cast<PCB_TEXT*>( text )->IsKnockout();
                bool hasBorder = text->Type() == PCB_TEXTBOX_T && static_cast<PCB_TEXTBOX*>( text )->IsBorderEnabled();

                if( isWhitespace && !isKnockout && !hasBorder )
                    return;

                wxXmlNode* tempSetNode = appendNode( aLayerNode, "Set" );

                if( m_revision == IPC2581::REVISION::C )
                    addAttribute( tempSetNode,  "geometryUsage", "TEXT" );

                bool link_to_component = fp != nullptr;

                if( m_revision == IPC2581::REVISION::B && fp && isOppositeSideSilk( fp, text->GetLayer() ) )
                    link_to_component = false;

                if( link_to_component )
                {
                    if( componentRefEmitted() )
                        addAttribute( tempSetNode, "componentRef", componentName( fp ) );
                }

                wxXmlNode* nonStandardAttributeNode = appendNode( tempSetNode, "NonstandardAttribute" );
                addAttribute( nonStandardAttributeNode,  "name", "TEXT" );
                addAttribute( nonStandardAttributeNode,  "value", content );
                addAttribute( nonStandardAttributeNode,  "type", "STRING" );

                if( !isWhitespace || isKnockout )
                {
                    wxXmlNode* glyphFeature = appendNode( tempSetNode, "Features" );
                    addLocationNode( glyphFeature, 0.0, 0.0 );

                    if( isKnockout )
                        addKnockoutText( glyphFeature, static_cast<PCB_TEXT*>( text ) );
                    else
                        addText( glyphFeature, text_item, text->GetFontMetrics() );
                }

                if( hasBorder )
                {
                    PCB_SHAPE* border = static_cast<PCB_TEXTBOX*>( text );
                    wxXmlNode* borderFeature = appendNode( tempSetNode, "Features" );

                    addLocationNode( borderFeature, *border );
                    addShape( borderFeature, *border );
                }
            };

    auto add_pad =
            [&]( PAD* pad )
            {
                if( !padSetNode )
                {
                    if( !has_via )
                    {
                        padSetNode = layerSetNode;
                        has_pad = true;
                    }
                    else
                    {
                        padSetNode = appendNode( aLayerNode, "Set" );

                        if( pad->GetNetCode() > 0 )
                            addAttribute( padSetNode,  "net", netName( pad->GetNetname() ) );
                    }
                }

                addPad( padSetNode, pad, aLayer );
            };

    for( BOARD_ITEM* item : aItems )
    {
        switch( item->Type() )
        {
        case PCB_TRACE_T:
        case PCB_ARC_T:
        case PCB_VIA_T:
            add_track( static_cast<PCB_TRACK*>( item ) );
            break;

        case PCB_ZONE_T:
            add_zone( static_cast<ZONE*>( item ) );
            break;

        case PCB_PAD_T:
            add_pad( static_cast<PAD*>( item ) );
            break;

        case PCB_SHAPE_T:
            add_shape( static_cast<PCB_SHAPE*>( item ) );
            break;

        case PCB_TEXT_T:
        case PCB_TEXTBOX_T:
        case PCB_FIELD_T:
            add_text( item );
            break;

        case PCB_DIMENSION_T:
        case PCB_TARGET_T:
        case PCB_DIM_ALIGNED_T:
        case PCB_DIM_LEADER_T:
        case PCB_DIM_CENTER_T:
        case PCB_DIM_RADIAL_T:
        case PCB_DIM_ORTHOGONAL_T:
            //TODO: Add support for dimensions
            break;

        default:
            wxLogTrace( traceIpc2581, wxS( "Unhandled type %s" ),
                        ENUM_MAP<KICAD_T>::Instance().ToString( item->Type() ) );
        }
    }

    if( specialNode->GetChildren() == nullptr )
    {
        featureSetNode->RemoveChild( specialNode );
        deleteNode( specialNode );
    }

    if( featureSetNode->GetChildren() == nullptr )
    {
        layerSetNode->RemoveChild( featureSetNode );
        deleteNode( featureSetNode );
    }

    if( layerSetNode->GetChildren() == nullptr )
    {
        aLayerNode->RemoveChild( layerSetNode );
        deleteNode( layerSetNode );
    }
}

void PCB_IO_IPC2581::generateLayerSetAuxilliary( wxXmlNode* aStepNode )
{
    if( !included( IPC2581::SECTION::MISC_FAB ) )
        return;

    for( const auto& [layers, vec] : m_auxilliary_Layers )
    {
        bool add_node = true;

        wxString name;
        bool     hole = false;

        // clang-format off: suggestion is inconsitent
        switch( std::get<0>(layers) )
        {
        case auxLayerType::COVERING:
            name = "COVERING";
            break;
        case auxLayerType::PLUGGING:
            name = "PLUGGING";
            hole = true;
            break;
        case auxLayerType::TENTING:
            name = "TENTING";
            break;
        case auxLayerType::FILLING:
            name = "FILLING";
            hole = true;
            break;
        case auxLayerType::CAPPING:
            name = "CAPPING";
            hole = true;
            break;
        default:
            add_node = false;
            break;
        }
        // clang-format on: suggestion is inconsitent

        if( !add_node )
            continue;

        wxXmlNode* layerNode = appendNode( aStepNode, "LayerFeature" );

        if( std::get<2>( layers ) == UNDEFINED_LAYER )
        {
            layerNode->AddAttribute( "layerRef", genLayerString( std::get<1>( layers ), TO_UTF8( name ) ) );
        }
        else
        {
            layerNode->AddAttribute( "layerRef", genLayersString( std::get<1>( layers ),
                                                                  std::get<2>( layers ), TO_UTF8( name ) ) );
        }

        wxXmlNode* setNode = appendNode( layerNode, "Set" );

        for( BOARD_ITEM* item : vec )
        {
            if( item->Type() != PCB_VIA_T )
                continue;

            PCB_VIA* via = static_cast<PCB_VIA*>( item );

            PCB_SHAPE shape( nullptr, SHAPE_T::CIRCLE );

            if( hole )
                shape.SetEnd( { KiROUND( via->GetDrillValue() / 2.0 ), 0 } );
            else
                shape.SetEnd( { KiROUND( via->GetWidth( std::get<1>( layers ) ) / 2.0 ), 0 } );

            wxXmlNode* padNode = appendNode( setNode, "Pad" );
            addPadStack( padNode, via );

            addLocationNode( padNode, via->GetPosition().x, via->GetPosition().y );
            addShape( padNode, shape );
        }
    }
}


wxXmlNode* PCB_IO_IPC2581::generateAvlSection()
{
    if( !included( IPC2581::SECTION::BOM_AVL ) )
        return nullptr;

    reportPhase( _( "Generating vendor list" ) );

    // Per IPC-2581 schema, Avl requires at least one AvlItem child element.
    // Don't emit Avl section if there are no items.
    if( m_OEMRef_dict.empty() )
        return nullptr;

    wxXmlNode* avl = appendNode( m_xml_root, "Avl" );
    addAttribute( avl,  "name", "Primary_Vendor_List" );

    wxXmlNode* header = appendNode( avl, "AvlHeader" );
    addAttribute( header,  "title", "BOM" );
    addAttribute( header,  "source", "KiCad" );
    addAttribute( header,  "author", "OWNER" );
    addAttribute( header,  "datetime", wxDateTime::Now().FormatISOCombined() );
    addAttribute( header,  "version", "1" );

    std::set<wxString> unique_parts;
    std::map<wxString,wxString> unique_vendors;
    std::vector<FOOTPRINT*>     footprints;
    std::vector<AVL_ROW>        rows;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        auto it = m_OEMRef_dict.find( fp );

        if( it == m_OEMRef_dict.end() )
            continue;

        footprints.push_back( fp );
        rows.push_back( { it->second, fp->GetReference() } );
    }

    for( size_t index : OrderAvlRows( rows ) )
    {
        FOOTPRINT*      fp = footprints[index];
        const wxString& name = rows[index].m_oemName;
        auto [ it, success ] = unique_parts.insert( name );

        if( !success )
            continue;

        wxXmlNode* part = appendNode( avl, "AvlItem" );
        addAttribute( part,  "OEMDesignNumber", genString( name, "REF" ) );

        PCB_FIELD* nums[2] = { fp->GetField( m_mpn ), fp->GetField( m_distpn ) };
        PCB_FIELD* company[2] = { fp->GetField( m_mfg ), nullptr };
        wxString company_name[2] = { m_mfg, m_dist };

        for ( int ii = 0; ii < 2; ++ii )
        {
            if( nums[ii] )
            {
                wxString mpn_name = nums[ii]->GetShownText( RESOLVED );

                if( mpn_name.empty() )
                    continue;

                wxXmlNode* vmpn = appendNode( part, "AvlVmpn" );
                addAttribute( vmpn,  "qualified", "false" );
                addAttribute( vmpn,  "chosen", "false" );

                wxXmlNode* mpn = appendNode( vmpn, "AvlMpn" );
                addAttribute( mpn,  "name", mpn_name );

                wxXmlNode* vendor = appendNode( vmpn, "AvlVendor" );

                wxString vendor_name = wxT( "UNKNOWN" );

                // If the field resolves, then use that field content unless it is empty
                if( !ii && company[ii] )
                {
                    wxString tmp = company[ii]->GetShownText( RESOLVED );

                    if( !tmp.empty() )
                        vendor_name = tmp;
                }
                // If it doesn't resolve but there is content from the dialog, use the static content
                else if( !ii && !company_name[ii].empty() )
                {
                    vendor_name = company_name[ii];
                }
                else if( ii && !m_dist.empty() )
                {
                    vendor_name = m_dist;
                }

                auto [vendor_id, inserted] = unique_vendors.emplace( vendor_name,
                                                                     wxString::Format( "VENDOR_%zu",
                                                                                       unique_vendors.size() ) );

                addAttribute( vendor,  "enterpriseRef", vendor_id->second );

                if( inserted )
                {
                    wxXmlNode* new_vendor = new wxXmlNode( wxXML_ELEMENT_NODE, "Enterprise" );
                    addAttribute( new_vendor,  "id", vendor_id->second );
                    addAttribute( new_vendor,  "name", vendor_name );
                    addAttribute( new_vendor,  "code", "NONE" );
                    insertNodeAfter( m_enterpriseNode, new_vendor );
                    m_enterpriseNode = new_vendor;
                }
            }
        }
    }

    return avl;
}


void PCB_IO_IPC2581::SaveBoard( const wxString& aFileName, BOARD& aBoard,
                                const std::map<std::string, UTF8>* aProperties )
{
    // Clean up any previous export state to allow multiple exports per plugin instance
    delete m_xml_doc;
    m_xml_doc = nullptr;
    m_xml_root = nullptr;
    m_contentNode = nullptr;
    m_lastAppendedNode = nullptr;

    m_board = &aBoard;

    FAB_STACKUP                              fabStackup( aBoard );
    SCOPED_SET_RESET<const FAB_STACKUP*>     fabStackupScope( m_fabStackup, &fabStackup );
    FAB_DRILL_MODEL                          fabDrillModel( aBoard );
    SCOPED_SET_RESET<const FAB_DRILL_MODEL*> fabDrillScope( m_fabDrillModel, &fabDrillModel );

    m_variantName = aBoard.GetCurrentVariant();
    m_padstack_backdrill_specs.clear();
    m_backdrill_spec_nodes.clear();
    m_backdrill_spec_used.clear();
    m_backdrill_spec_index = 0;
    m_post_machining_specs.clear();
    m_cad_header_node = nullptr;
    m_layer_name_map.clear();

    // Clear all internal dictionaries and caches
    m_user_shape_dict.clear();
    m_shape_user_node = nullptr;
    m_std_shape_dict.clear();
    m_shape_std_node = nullptr;
    m_line_dict.clear();
    m_line_node = nullptr;
    m_padstack_dict.clear();
    m_padstacks.clear();
    m_last_padstack = nullptr;
    m_footprint_dict.clear();
    m_footprint_refdes_dict.clear();
    m_footprint_refdes_reverse_dict.clear();
    m_OEMRef_dict.clear();
    m_net_pin_dict.clear();
    m_net_name_dict.clear();
    m_anon_refdes_dict.clear();
    m_drill_layers.clear();
    m_slot_holes.clear();
    m_auxilliary_Layers.clear();
    m_element_names.clear();
    m_generated_names.clear();
    m_acceptable_chars.clear();
    m_total_bytes = 0;

    m_anonymizeNets = false;
    m_omitRefDes = false;
    m_haveCadData = true;
    m_step_node = nullptr;
    m_functionModeNode = nullptr;

    m_units_str = "MILLIMETER";
    m_scale = 1.0 / PCB_IU_PER_MM;
    m_sigfig = 6;

    // The base PCB_IO interface permits a null property set; alias it to an empty
    // map so the optional lookups below remain valid.
    const std::map<std::string, UTF8> emptyProperties;

    if( !aProperties )
        aProperties = &emptyProperties;

    if( auto it = aProperties->find( "variant" ); it != aProperties->end() )
        m_variantName = it->second.wx_str();

    // Field and text resolution reads the board's current variant, so make it the exported one
    SCOPED_BOARD_VARIANT variantScope( aBoard, m_variantName );

    if( auto it = aProperties->find( "units" ); it != aProperties->end() )
    {
        if( it->second == "inch" )
        {
            m_units_str = "INCH";
            m_scale = ( 1.0 / 25.4 ) / PCB_IU_PER_MM;
        }
    }

    if( auto it = aProperties->find( "sigfig" ); it != aProperties->end() )
        m_sigfig = std::stoi( it->second );

    if( auto it = aProperties->find( "version" ); it != aProperties->end() )
        m_revision = it->second == "B" ? IPC2581::REVISION::B : IPC2581::REVISION::C;

    if( auto it = aProperties->find( "OEMRef" ); it != aProperties->end() )
        m_OEMRef = it->second.wx_str();

    if( auto it = aProperties->find( "mpn" ); it != aProperties->end() )
        m_mpn = it->second.wx_str();

    if( auto it = aProperties->find( "mfg" ); it != aProperties->end() )
        m_mfg = it->second.wx_str();

    if( auto it = aProperties->find( "dist" ); it != aProperties->end() )
        m_dist = it->second.wx_str();

    if( auto it = aProperties->find( "distpn" ); it != aProperties->end() )
        m_distpn = it->second.wx_str();

    if( auto it = aProperties->find( "bomrev" ); it != aProperties->end() )
        m_bomRev = it->second.wx_str();

    m_mode = IPC2581::MODE::USERDEF;
    m_requestedSections = IPC2581::RecommendedOptionalSections( m_mode );

    if( auto it = aProperties->find( "mode" ); it != aProperties->end() )
    {
        std::optional<IPC2581::MODE> mode = IPC2581::ModeFromToken( it->second.wx_str() );

        if( !mode )
            THROW_IO_ERROR( wxString::Format( _( "Unknown IPC-2581 data set '%s'." ), it->second.wx_str() ) );

        m_mode = *mode;
        m_requestedSections = IPC2581::RecommendedOptionalSections( m_mode );
    }

    if( auto it = aProperties->find( "sections" ); it != aProperties->end() )
    {
        if( !IPC2581::SectionSetFromKeyString( it->second.wx_str(), m_requestedSections ) )
            THROW_IO_ERROR( wxString::Format( _( "Invalid IPC-2581 section key '%s'." ), it->second.wx_str() ) );
    }

    if( auto it = aProperties->find( "netnames" ); it != aProperties->end() )
        m_anonymizeNets = it->second == "anonymize";

    if( m_anonymizeNets )
    {
        for( const auto& [code, name] : FabAnonymousNetNames( *m_board ) )
        {
            if( NETINFO_ITEM* net = m_board->GetNetInfo().GetNetItem( code ) )
                m_net_name_dict.emplace( net->GetNetname(), name );
        }
    }

    if( auto it = aProperties->find( "refdes" ); it != aProperties->end() )
        m_omitRefDes = it->second == "omit";

    m_resolved = IPC2581::ResolveSections( m_revision, m_mode, m_requestedSections );

    if( !m_resolved.Ok() )
        THROW_IO_ERROR( m_resolved.m_conflicts.front().m_message );

    if( m_revision == IPC2581::REVISION::B )
    {
        for( char c = 'a'; c <= 'z'; ++c )
            m_acceptable_chars.insert( c );

        for( char c = 'A'; c <= 'Z'; ++c )
            m_acceptable_chars.insert( c );

        for( char c = '0'; c <= '9'; ++c )
            m_acceptable_chars.insert( c );

        // Add special characters
        std::string specialChars = "_\\-.+><";

        for( char c : specialChars )
            m_acceptable_chars.insert( c );
    }

    m_xml_doc = new wxXmlDocument();
    m_xml_root = generateXmlHeader();

    if( m_progressReporter )
    {
        int phases = EXPORT_PHASES;

        if( !included( IPC2581::SECTION::LOGICAL_NET ) )
            --phases;

        if( !included( IPC2581::SECTION::PHYSICAL_NET ) )
            --phases;

        if( !included( IPC2581::SECTION::BOM_AVL ) )
            phases -= 2;

        m_progressReporter->SetNumPhases( phases );
        m_progressReporter->BeginPhase( 0 );
    }

    generateContentSection();

    reportPhase( _( "Generating logistic section" ) );
    generateLogisticSection();
    generateHistorySection();

    wxXmlNode* ecad_node = generateEcadSection();
    wxXmlNode* bom_node = generateBOMSection( ecad_node );
    wxXmlNode* avl_node = generateAvlSection();

    // Insert BomRef/AvlRef into Content section per IPC-2581C 4.1.1.2.
    // They go after LayerRef and before Dictionary* nodes.
    if( m_contentNode && ( bom_node || avl_node ) )
    {
        wxXmlNode* insertBefore = nullptr;

        for( wxXmlNode* child = m_contentNode->GetChildren(); child; child = child->GetNext() )
        {
            if( child->GetName().StartsWith( "Dictionary" ) )
            {
                insertBefore = child;
                break;
            }
        }

        auto insertRef =
                [&]( const wxString& aNodeName, wxXmlNode* aSection )
                {
                    if( !aSection )
                        return;

                    wxXmlNode* ref = new wxXmlNode( wxXML_ELEMENT_NODE, aNodeName );
                    ref->AddAttribute( "name", aSection->GetAttribute( "name" ) );

                    if( insertBefore )
                        m_contentNode->InsertChild( ref, insertBefore );
                    else
                        m_contentNode->AddChild( ref );
                };

        insertRef( "BomRef", bom_node );
        insertRef( "AvlRef", avl_node );
    }

    reportPhase( _( "Resolving references" ) );

    if( m_functionModeNode )
        addAttribute( m_functionModeNode, "sectionKey", IPC2581::SectionKeyString( emittedSections() ) );

    reportPhase( _( "Saving file" ) );

    wxFileOutputStreamWithProgress out_stream( aFileName );
    double written_bytes = 0.0;
    double last_yield = 0.0;

    // This is a rough estimation of the size of the spaces in the file
    // We just need to total to be slightly larger than the value of the
    // progress bar, so accurately counting spaces is not terribly important
    m_total_bytes += m_total_bytes / 10;

    auto update_progress =
            [&]( size_t aBytes )
            {
                written_bytes += aBytes;
                double percent = written_bytes / static_cast<double>( m_total_bytes );

                if( m_progressReporter )
                {
                    // Only update every percent
                    if( last_yield + 0.01 < percent )
                    {
                        last_yield = percent;
                        m_progressReporter->SetCurrentProgress( percent );
                        m_progressReporter->KeepRefreshing();
                    }
                }
            };

    out_stream.SetProgressCallback( update_progress );


    // wxXmlDocument writes a small number of bytes at a time
    // An unbuffered stream then makes millions of small writes
    wxBufferedOutputStream buffered_stream( out_stream, 1 << 20 );

    sanitizeXmlTree( m_xml_doc->GetRoot() );

    if( !m_xml_doc->Save( buffered_stream ) )
        THROW_IO_ERROR( _( "Failed to save IPC-2581 data to buffer." ) );

    buffered_stream.Sync();

    // A large document needs seconds to release
    // The destructor releases it after the progress reporter stops and the dialog stops
    reportPhase( _( "Finishing" ) );
    delete m_xml_doc;
    m_xml_doc = nullptr;
    m_xml_root = nullptr;
    m_contentNode = nullptr;
    m_lastAppendedNode = nullptr;
    m_functionModeNode = nullptr;
    m_step_node = nullptr;
    m_last_padstack = nullptr;
    m_padstacks.clear();
}
