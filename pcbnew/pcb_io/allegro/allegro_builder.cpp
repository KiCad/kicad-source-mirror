/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright Quilter
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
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

#include "allegro_builder.h"
#include "allegro_db_utils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <regex>
#include <set>
#include <string>
#include <tuple>
#include <unordered_set>

#include <convert/allegro_pcb_structs.h>

#include <wx/arrstr.h>
#include <wx/log.h>

#include <core/profile.h>
#include <core/throttle.h>

#include <base_units.h>
#include <board_design_settings.h>
#include <convert_basic_shapes_to_polygon.h>
#include <geometry/shape_utils.h>
#include <trigo.h>
#include <hash.h>
#include <project/net_settings.h>
#include <footprint.h>
#include <layer_ids.h>
#include <lib_id.h>
#include <netclass.h>
#include <pad.h>
#include <pad_utils.h>
#include <pcb_group.h>
#include <pcb_text.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <priority_thread_pool_task.h>
#include <widgets/report_severity.h>
#include <zone.h>
#include <zone_utils.h>
#include <zones.h>


using namespace ALLEGRO;


/**
 * Flag to enable debug output of Allegro board construction.
 *
 * Use "KICAD_ALLEGRO_BUILDER" to enable debug output.
 *
 * @ingroup trace_env_vars
 */
static const wxChar* const traceAllegroBuilder = wxT( "KICAD_ALLEGRO_BUILDER" );
static const wxChar* const traceAllegroPerf = wxT( "KICAD_ALLEGRO_PERF" );


#define BLK_FIELD( BLK_T, FIELD ) BlockDataAs<BLK_T>( aBlock ).FIELD


/**
 * "Get Next" function for the pad list in a footprint's 0x32 list.
 */
static uint32_t PadGetNextInFootprint( const BLOCK_BASE& aBlock )
{
    const uint8_t type = aBlock.GetBlockType();

    if( type != 0x32 )
    {
        THROW_IO_ERRORF( wxT( "Unexpected next item in 0x32 pad list: block type %#04x, offset %#lx, key %#010x" ),
                         type,
                         aBlock.GetOffset(),
                         aBlock.GetKey() );
    }

    // When iterating in a footprint use this field, not m_Next.
    return BLK_FIELD( BLK_0x32_PLACED_PAD, m_NextInFp );
}


template <>
struct std::hash<LAYER_INFO>
{
    size_t operator()( const LAYER_INFO& aLayerInfo ) const noexcept
    {
        return ( aLayerInfo.m_Class << 8 ) + aLayerInfo.m_Subclass;
    }
};


/**
 * Map of the pre-set class:subclass pairs to standard layers.
 *
 * Allegro doesn't really have a neat mapping onto KiCad layers. In theory, we could use the Films to
 * map things that actually end up on the silkscreen layer (films can pick things out by class:subclass),
 * but that would be quite fiddly and would fail if the films weren't configured right.
 */
// clang-format off
static const std::unordered_map<LAYER_INFO, PCB_LAYER_ID> s_LayerKiMap = {

    { { LAYER_INFO::CLASS::BOARD_GEOMETRY,   LAYER_INFO::SUBCLASS::BGEOM_OUTLINE},              Edge_Cuts},
    { { LAYER_INFO::CLASS::BOARD_GEOMETRY,   LAYER_INFO::SUBCLASS::BGEOM_DESIGN_OUTLINE},       Edge_Cuts},
    { { LAYER_INFO::CLASS::BOARD_GEOMETRY,   LAYER_INFO::SUBCLASS::BGEOM_SILKSCREEN_TOP},       F_SilkS},
    { { LAYER_INFO::CLASS::BOARD_GEOMETRY,   LAYER_INFO::SUBCLASS::BGEOM_SILKSCREEN_BOTTOM},    B_SilkS},
    { { LAYER_INFO::CLASS::BOARD_GEOMETRY,   LAYER_INFO::SUBCLASS::BGEOM_SOLDERMASK_TOP},       F_Mask},
    { { LAYER_INFO::CLASS::BOARD_GEOMETRY,   LAYER_INFO::SUBCLASS::BGEOM_SOLDERMASK_BOTTOM},    B_Mask},

    { { LAYER_INFO::CLASS::COMPONENT_VALUE,  LAYER_INFO::SUBCLASS::ASSEMBLY_BOTTOM},            B_Fab},
    { { LAYER_INFO::CLASS::COMPONENT_VALUE,  LAYER_INFO::SUBCLASS::ASSEMBLY_TOP},               F_Fab},

    { { LAYER_INFO::CLASS::DEVICE_TYPE,      LAYER_INFO::SUBCLASS::ASSEMBLY_BOTTOM},            B_Fab},
    { { LAYER_INFO::CLASS::DEVICE_TYPE,      LAYER_INFO::SUBCLASS::ASSEMBLY_TOP},               F_Fab},

    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_SILKSCREEN_BOTTOM},    B_SilkS},
    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_SILKSCREEN_TOP},       F_SilkS},
    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_ASSEMBLY_BOTTOM},      B_Fab},
    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_ASSEMBLY_TOP},         F_Fab},
    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_PLACE_BOUND_BOTTOM},   B_CrtYd},
    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_PLACE_BOUND_TOP},      F_CrtYd},
    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_PASTEMASK_BOTTOM},     B_Paste},
    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_PASTEMASK_TOP},        F_Paste},

    { { LAYER_INFO::CLASS::REF_DES,          LAYER_INFO::SUBCLASS::SILKSCREEN_BOTTOM},          B_SilkS},
    { { LAYER_INFO::CLASS::REF_DES,          LAYER_INFO::SUBCLASS::SILKSCREEN_TOP},             F_SilkS},
    { { LAYER_INFO::CLASS::REF_DES,          LAYER_INFO::SUBCLASS::ASSEMBLY_BOTTOM},            B_Fab},
    { { LAYER_INFO::CLASS::REF_DES,          LAYER_INFO::SUBCLASS::ASSEMBLY_TOP},               F_Fab},

    { { LAYER_INFO::CLASS::MANUFACTURING,    LAYER_INFO::SUBCLASS::MFR_AUTOSILK_BOTTOM},        B_SilkS},
    { { LAYER_INFO::CLASS::MANUFACTURING,    LAYER_INFO::SUBCLASS::MFR_AUTOSILK_TOP},           F_SilkS},
};

/**
 * Names for custom KiCad layers that correspond to pre-defined Allegro layers.
 *
 * Multiple class:subclasses can share a layer name, in which case, they will share a layer.
 *
 * This is a balance between running out of layers and dumping too much unrelated stuff on the same layer.
 */
static const std::unordered_map<LAYER_INFO, wxString> s_OptionalFixedMappings = {
    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_DISPLAY_TOP},          "DISPLAY_TOP" },
    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_DISPLAY_BOTTOM},       "DISPLAY_BOTTOM" },
    { { LAYER_INFO::CLASS::PACKAGE_GEOMETRY, LAYER_INFO::SUBCLASS::PGEOM_BODY_CENTER},          "BODY_CENTER" },

    { { LAYER_INFO::CLASS::BOARD_GEOMETRY,   LAYER_INFO::SUBCLASS::BGEOM_DIMENSION},            "DIMENSION" },

    { { LAYER_INFO::CLASS::DRAWING_FORMAT,   LAYER_INFO::SUBCLASS::DFMT_OUTLINE},               "PAGE_OUTLINE" },

    { { LAYER_INFO::CLASS::COMPONENT_VALUE,  LAYER_INFO::SUBCLASS::DISPLAY_BOTTOM},             "DISPLAY_BOTTOM" },
    { { LAYER_INFO::CLASS::COMPONENT_VALUE,  LAYER_INFO::SUBCLASS::DISPLAY_TOP},                "DISPLAY_TOP" },
    { { LAYER_INFO::CLASS::COMPONENT_VALUE,  LAYER_INFO::SUBCLASS::SILKSCREEN_BOTTOM},          "COMPVAL_TYPE_BOTTOM"},
    { { LAYER_INFO::CLASS::COMPONENT_VALUE,  LAYER_INFO::SUBCLASS::SILKSCREEN_TOP},             "COMPVAL_TYPE_TOP"},

    { { LAYER_INFO::CLASS::DEVICE_TYPE,      LAYER_INFO::SUBCLASS::DISPLAY_BOTTOM},             "DISPLAY_BOTTOM" },
    { { LAYER_INFO::CLASS::DEVICE_TYPE,      LAYER_INFO::SUBCLASS::DISPLAY_TOP},                "DISPLAY_TOP" },
    { { LAYER_INFO::CLASS::DEVICE_TYPE,      LAYER_INFO::SUBCLASS::SILKSCREEN_BOTTOM},          "DEVICE_TYPE_BOTTOM"},
    { { LAYER_INFO::CLASS::DEVICE_TYPE,      LAYER_INFO::SUBCLASS::SILKSCREEN_TOP},             "DEVICE_TYPE_TOP"},

    { { LAYER_INFO::CLASS::TOLERANCE,        LAYER_INFO::SUBCLASS::DISPLAY_BOTTOM},             "DISPLAY_BOTTOM" },
    { { LAYER_INFO::CLASS::TOLERANCE,        LAYER_INFO::SUBCLASS::DISPLAY_TOP},                "DISPLAY_TOP" },
    { { LAYER_INFO::CLASS::TOLERANCE,        LAYER_INFO::SUBCLASS::SILKSCREEN_BOTTOM},          "TOLERANCE_BOTTOM"},
    { { LAYER_INFO::CLASS::TOLERANCE,        LAYER_INFO::SUBCLASS::SILKSCREEN_TOP},             "TOLERANCE_TOP"},

    { { LAYER_INFO::CLASS::USER_PART_NUMBER, LAYER_INFO::SUBCLASS::DISPLAY_BOTTOM},             "DISPLAY_BOTTOM" },
    { { LAYER_INFO::CLASS::USER_PART_NUMBER, LAYER_INFO::SUBCLASS::DISPLAY_TOP},                "DISPLAY_TOP" },
    { { LAYER_INFO::CLASS::USER_PART_NUMBER, LAYER_INFO::SUBCLASS::SILKSCREEN_BOTTOM},          "USER_PART_NUM_BOTTOM"},
    { { LAYER_INFO::CLASS::USER_PART_NUMBER, LAYER_INFO::SUBCLASS::SILKSCREEN_TOP},             "USER_PART_NUM_TOP"},

    { { LAYER_INFO::CLASS::MANUFACTURING,    LAYER_INFO::SUBCLASS::MFR_XSECTION_CHART},         "XSECTION_CHART" },
};

// clang-format on


static wxString layerClassDisplayName( uint8_t aClass )
{
    // clang-format off
    static const std::unordered_map<uint8_t, wxString> s_ClassNames = {
        { LAYER_INFO::CLASS::BOARD_GEOMETRY,        wxS( "Board Geometry" ) },
        { LAYER_INFO::CLASS::COMPONENT_VALUE,       wxS( "Component Value" ) },
        { LAYER_INFO::CLASS::DEVICE_TYPE,           wxS( "Device Type" ) },
        { LAYER_INFO::CLASS::DRAWING_FORMAT,        wxS( "Drawing Format" ) },
        { LAYER_INFO::CLASS::ETCH,                  wxS( "Etch" ) },
        { LAYER_INFO::CLASS::MANUFACTURING,         wxS( "Manufacturing" ) },
        { LAYER_INFO::CLASS::PACKAGE_GEOMETRY,      wxS( "Package Geometry" ) },
        { LAYER_INFO::CLASS::PACKAGE_KEEPIN,        wxS( "Package Keepin" ) },
        { LAYER_INFO::CLASS::PACKAGE_KEEPOUT,       wxS( "Package Keepout" ) },
        { LAYER_INFO::CLASS::PIN,                   wxS( "Pin" ) },
        { LAYER_INFO::CLASS::REF_DES,               wxS( "Ref Des" ) },
        { LAYER_INFO::CLASS::ROUTE_KEEPIN,          wxS( "Route Keepin" ) },
        { LAYER_INFO::CLASS::ROUTE_KEEPOUT,         wxS( "Route Keepout" ) },
        { LAYER_INFO::CLASS::TOLERANCE,             wxS( "Tolerance" ) },
        { LAYER_INFO::CLASS::USER_PART_NUMBER,      wxS( "User Part Number" ) },
        { LAYER_INFO::CLASS::VIA_CLASS,             wxS( "Via Class" ) },
        { LAYER_INFO::CLASS::VIA_KEEPOUT,           wxS( "Via Keepout" ) },
        { LAYER_INFO::CLASS::ANTI_ETCH,             wxS( "Anti Etch" ) },
        { LAYER_INFO::CLASS::BOUNDARY,              wxS( "Boundary" ) },
        { LAYER_INFO::CLASS::CONSTRAINTS_REGION,    wxS( "Constraints Region" ) },
    };
    // clang-format on

    const auto classIt = s_ClassNames.find( aClass );

    if( classIt != s_ClassNames.end() )
        return classIt->second;

    return wxString::Format( wxS( "Class_%02X" ), aClass );
}


/**
 * Build a unique display name for a LAYER_INFO entry from the static maps above,
 * suitable for presentation in the layer mapping dialog.
 *
 * Refer to https://www.artwork.com/all2dxf/alleggeo.htm for layer orders.
 */
static wxString layerInfoDisplayName( const LAYER_INFO& aLayerInfo )
{
    // clang-format off
    static const std::unordered_map<uint8_t, wxString> s_BoardGeomSubclassNames = {
        { LAYER_INFO::SUBCLASS::BGEOM_OUTLINE,              wxS( "Outline" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_CONSTRAINT_AREA,      wxS( "Constraint Area" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_OFF_GRID_AREA,        wxS( "Off Grid Area" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_SOLDERMASK_BOTTOM,    wxS( "Soldermask Bottom" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_SOLDERMASK_TOP,       wxS( "Soldermask Top" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_ASSEMBLY_DETAIL,      wxS( "Assembly Detail" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_SILKSCREEN_BOTTOM,    wxS( "Silkscreen Bottom" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_SILKSCREEN_TOP,       wxS( "Silkscreen Top" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_SWITCH_AREA_BOTTOM,   wxS( "Switch Area Bottom" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_SWITCH_AREA_TOP,      wxS( "Switch Area Top" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_BOTH_ROOMS,           wxS( "Both Rooms" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_BOTTOM_ROOM,          wxS( "Bottom Room" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_TOP_ROOM,             wxS( "Top Room" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_PLACE_GRID_BOTTOM,    wxS( "Place Grid Bottom" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_PLACE_GRID_TOP,       wxS( "Place Grid Top" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_DIMENSION,            wxS( "Dimension" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_TOOLING_CORNERS,      wxS( "Tooling Corners" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_ASSEMBLY_NOTES,       wxS( "Assembly Notes" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_PLATING_BAR,          wxS( "Plating Bar" ) },
        { LAYER_INFO::SUBCLASS::BGEOM_DESIGN_OUTLINE,       wxS( "Design Outline" ) },

    };

    static const std::unordered_map<uint8_t, wxString> s_ComponentValueSubclassNames = {
        { LAYER_INFO::SUBCLASS::DISPLAY_BOTTOM,             wxS( "Display Bottom" ) },
        { LAYER_INFO::SUBCLASS::DISPLAY_TOP,                wxS( "Display Top" ) },
        { LAYER_INFO::SUBCLASS::SILKSCREEN_BOTTOM,          wxS( "Silkscreen Bottom" ) },
        { LAYER_INFO::SUBCLASS::SILKSCREEN_TOP,             wxS( "Silkscreen Top" ) },
        { LAYER_INFO::SUBCLASS::ASSEMBLY_BOTTOM,            wxS( "Assembly Bottom" ) },
        { LAYER_INFO::SUBCLASS::ASSEMBLY_TOP,               wxS( "Assembly Top" ) },
    };

    static const std::unordered_map<uint8_t, wxString> s_DrawingFormatSubclassNames = {
        { LAYER_INFO::SUBCLASS::DFMT_REVISION_DATA,         wxS( "Revision Data" ) },
        { LAYER_INFO::SUBCLASS::DFMT_REVISION_BLOCK,        wxS( "Revision Block" ) },
        { LAYER_INFO::SUBCLASS::DFMT_TITLE_DATA,            wxS( "Title Data" ) },
        { LAYER_INFO::SUBCLASS::DFMT_TITLE_BLOCK,           wxS( "Title Block" ) },
        { LAYER_INFO::SUBCLASS::DFMT_OUTLINE,               wxS( "Outline" ) },
    };

    static const std::unordered_map<uint8_t, wxString> s_PackageGeometrySubclassNames = {
        { LAYER_INFO::SUBCLASS::PGEOM_PASTEMASK_BOTTOM,     wxS( "Pastemask Bottom" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_PASTEMASK_TOP,        wxS( "Pastemask Top" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_DFA_BOUND_BOTTOM,     wxS( "DFA Bound Bottom" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_DFA_BOUND_TOP,        wxS( "DFA Bound Top" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_DISPLAY_BOTTOM,       wxS( "Display Bottom" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_DISPLAY_TOP,          wxS( "Display Top" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_SOLDERMASK_BOTTOM,    wxS( "Soldermask Bottom" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_SOLDERMASK_TOP,       wxS( "Soldermask Top" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_BODY_CENTER,          wxS( "Body Center" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_SILKSCREEN_BOTTOM,    wxS( "Silkscreen Bottom" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_SILKSCREEN_TOP,       wxS( "Silkscreen Top" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_PAD_STACK_NAME,       wxS( "Pad Stack Name" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_PIN_NUMBER,           wxS( "Pin Number" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_PLACE_BOUND_BOTTOM,   wxS( "Place Bound Bottom" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_PLACE_BOUND_TOP,      wxS( "Place Bound Top" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_ASSEMBLY_BOTTOM,      wxS( "Assembly Bottom" ) },
        { LAYER_INFO::SUBCLASS::PGEOM_ASSEMBLY_TOP,         wxS( "Assembly Top" ) },
    };

    static const std::unordered_map<uint8_t, wxString> s_ManufacturingSubclassNames = {
        { LAYER_INFO::SUBCLASS::MFR_XSECTION_CHART,           wxS( "X-Section Chart" ) },
        { LAYER_INFO::SUBCLASS::MFR_NO_PROBE_BOTTOM,          wxS( "No Probe Bottom" ) },
        { LAYER_INFO::SUBCLASS::MFR_NO_PROBE_TOP,             wxS( "No Probe Top" ) },
        { LAYER_INFO::SUBCLASS::MFR_AUTOSILK_BOTTOM,          wxS( "AutoSilk Bottom" ) },
        { LAYER_INFO::SUBCLASS::MFR_AUTOSILK_TOP,             wxS( "AutoSilk Top" ) },
        { LAYER_INFO::SUBCLASS::MFR_PROBE_BOTTOM,             wxS( "Probe Bottom" ) },
        { LAYER_INFO::SUBCLASS::MFR_PROBE_TOP,                wxS( "Probe Top" ) },
        { LAYER_INFO::SUBCLASS::MFR_NCDRILL_FIGURE,           wxS( "NC Drill Figure" ) },
        { LAYER_INFO::SUBCLASS::MFR_NCDRILL_LEGEND,           wxS( "NC Drill Legend" ) },
        { LAYER_INFO::SUBCLASS::MFR_NO_GLOSS_INTERNAL,        wxS( "No Gloss Internal" ) },
        { LAYER_INFO::SUBCLASS::MFR_NO_GLOSS_BOTTOM,          wxS( "No Gloss Bottom" ) },
        { LAYER_INFO::SUBCLASS::MFR_NO_GLOSS_TOP,             wxS( "No Gloss Top" ) },
        { LAYER_INFO::SUBCLASS::MFR_NO_GLOSS_ALL,             wxS( "No Gloss All" ) },
        { LAYER_INFO::SUBCLASS::MFR_PHOTOPLOT_OUTLINE,        wxS( "Photoplot Outline" ) },
    };

    static const std::unordered_map<uint8_t, wxString> s_AnalysisSubclassNames = {
        { LAYER_INFO::SUBCLASS::ANALYSIS_PCB_TEMPERATURE,     wxS( "PCB Temperature" ) },
        { LAYER_INFO::SUBCLASS::ANALYSIS_HIGH_ISOCONTOUR,     wxS( "High IsoContour" ) },
        { LAYER_INFO::SUBCLASS::ANALYSIS_MEDIUM3_ISOCONTOUR,  wxS( "Medium3 IsoContour" ) },
        { LAYER_INFO::SUBCLASS::ANALYSIS_MEDIUM2_ISOCONTOUR,  wxS( "Medium2 IsoContour" ) },
        { LAYER_INFO::SUBCLASS::ANALYSIS_MEDIUM1_ISOCONTOUR,  wxS( "Medium1 IsoContour" ) },
        { LAYER_INFO::SUBCLASS::ANALYSIS_LOW_ISOCONTOUR,      wxS( "Low IsoContour" ) },
    };

    static const std::unordered_map<uint8_t, wxString> s_ConstraintSubclassNames = {
        { LAYER_INFO::SUBCLASS::CREG_ALL,                     wxS( "All" ) },
    };

    static const std::unordered_map<uint8_t, wxString> s_KeepinSubclassNames = {
        { LAYER_INFO::SUBCLASS::KEEPIN_ALL,                   wxS( "All" ) },
    };

    static const std::unordered_map<uint8_t, wxString> s_KeepoutSubclassNames = {
        { LAYER_INFO::SUBCLASS::KEEPOUT_ALL,                  wxS( "All" ) },
        { LAYER_INFO::SUBCLASS::KEEPOUT_TOP,                  wxS( "Top" ) },
        { LAYER_INFO::SUBCLASS::KEEPOUT_BOTTOM,               wxS( "Bottom" ) },
    };

    static const std::unordered_map<uint8_t, const std::unordered_map<uint8_t, wxString>&> s_SubclassNameMaps = {
        { LAYER_INFO::CLASS::BOARD_GEOMETRY,        s_BoardGeomSubclassNames },

        // These classes all share the same subclass names
        { LAYER_INFO::CLASS::COMPONENT_VALUE,       s_ComponentValueSubclassNames },
        { LAYER_INFO::CLASS::DEVICE_TYPE,           s_ComponentValueSubclassNames },
        { LAYER_INFO::CLASS::REF_DES,               s_ComponentValueSubclassNames },
        { LAYER_INFO::CLASS::TOLERANCE,             s_ComponentValueSubclassNames },
        { LAYER_INFO::CLASS::USER_PART_NUMBER,      s_ComponentValueSubclassNames },

        { LAYER_INFO::CLASS::DRAWING_FORMAT,        s_DrawingFormatSubclassNames },
        { LAYER_INFO::CLASS::PACKAGE_GEOMETRY,      s_PackageGeometrySubclassNames },
        { LAYER_INFO::CLASS::MANUFACTURING,         s_ManufacturingSubclassNames },
        { LAYER_INFO::CLASS::ANALYSIS,              s_AnalysisSubclassNames },
        { LAYER_INFO::CLASS::CONSTRAINTS_REGION,    s_ConstraintSubclassNames },
        { LAYER_INFO::CLASS::PACKAGE_KEEPIN,        s_KeepinSubclassNames },
        { LAYER_INFO::CLASS::PACKAGE_KEEPOUT,       s_KeepoutSubclassNames },
        { LAYER_INFO::CLASS::ROUTE_KEEPIN,          s_KeepinSubclassNames },
        { LAYER_INFO::CLASS::ROUTE_KEEPOUT,         s_KeepoutSubclassNames },
        { LAYER_INFO::CLASS::VIA_KEEPOUT,           s_KeepoutSubclassNames },
    };
    // clang-format on

    const wxString className = layerClassDisplayName( aLayerInfo.m_Class );

    wxString subclassName;

    // Find the right subclass name map for this class
    auto classMapIt = s_SubclassNameMaps.find( aLayerInfo.m_Class );

    if( classMapIt != s_SubclassNameMaps.end() )
    {
        const std::unordered_map<uint8_t, wxString>& subclassMap = classMapIt->second;

        const auto subIt = subclassMap.find( aLayerInfo.m_Subclass );

        if( subIt != subclassMap.end() )
            subclassName = subIt->second;
        else
        {
            // This subclass seems not to have a known name
            subclassName = wxString::Format( wxS( "Subclass_%02X" ), aLayerInfo.m_Subclass );
        }
    }
    else
    {
        // Don't have a specific map for this class, just do a generic one.
        subclassName = wxString::Format( wxS( "Subclass_%02X" ), aLayerInfo.m_Subclass );
    }

    return className + wxS( "." ) + subclassName;
}


/**
 * Some layers map to KiCad rule areas (zones) - for example a package keepout
 * on ALL maps to a rule area in KiCad.
 *
 * Keepins are bit trickier, but they're still rule areas and might need
 * custom DRC rules.
 *
 * In Allegro, zone-y/shape-y is distinguished by class/subclass rather than object type.
 */
static bool layerIsZone( const LAYER_INFO& aLayerInfo )
{
    if ( aLayerInfo.m_Class == LAYER_INFO::CLASS::CONSTRAINTS_REGION ||
         aLayerInfo.m_Class == LAYER_INFO::CLASS::BOUNDARY ||
         aLayerInfo.m_Class == LAYER_INFO::CLASS::PACKAGE_KEEPIN ||
         aLayerInfo.m_Class == LAYER_INFO::CLASS::ROUTE_KEEPIN ||
         aLayerInfo.m_Class == LAYER_INFO::CLASS::PACKAGE_KEEPOUT ||
         aLayerInfo.m_Class == LAYER_INFO::CLASS::ROUTE_KEEPOUT ||
         aLayerInfo.m_Class == LAYER_INFO::CLASS::VIA_KEEPOUT )
        return true;

    // Some manufacturing subclasses work better as rule areas (zones) rather than
    // shapes.
    if( aLayerInfo.m_Class == LAYER_INFO::CLASS::MANUFACTURING
        && ( aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::MFR_NO_GLOSS_ALL
             || aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::MFR_NO_GLOSS_TOP
             || aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::MFR_NO_GLOSS_BOTTOM
             || aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::MFR_NO_GLOSS_INTERNAL
             || aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::MFR_NO_PROBE_BOTTOM
             || aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::MFR_NO_PROBE_TOP
             || aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::MFR_PROBE_BOTTOM
             || aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::MFR_PROBE_TOP ) )
        return true;

    if( aLayerInfo.m_Class == LAYER_INFO::CLASS::PACKAGE_GEOMETRY
        && ( aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::PGEOM_DFA_BOUND_BOTTOM
             || aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::PGEOM_DFA_BOUND_TOP ) )
        return true;

    return false;
}


/**
 * Some layers are treated as outlines rather than filled regions, even if they were filled in
 * Allegro. Primarily this is to do with KiCad's renderer, as opaque filled regions would obscure
 * other objects, whereas in Allegro a solid fill is a fine dot pattern that does not obscure
 * underlying layers.
 */
static bool layerForcesOutline( const LAYER_INFO& aLayerInfo, PCB_LAYER_ID aLayer )
{
    if( aLayer == Edge_Cuts || aLayer == F_CrtYd || aLayer == B_CrtYd )
        return true;

    // The manufacturing cross-section chart is also an outline. It is made up of overlapping shapes
    // that would merge into a blob if filled.
    if( aLayerInfo.m_Class == LAYER_INFO::CLASS::MANUFACTURING
        && aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::MFR_XSECTION_CHART )
        return true;

    return false;
}


/**
 * Some blocks report layer info - if they do, return it else std::nullopt
 */
static std::optional<LAYER_INFO> tryLayerFromBlock( const BLOCK_BASE& aBlock )
{
    switch( aBlock.GetBlockType() )
    {
    case 0x0e:
    {
        const auto& net = BlockDataAs<BLK_0x0E_RECT>( aBlock );
        return net.m_Layer;
    }
    case 0x14:
    {
        const auto& trace = BlockDataAs<BLK_0x14_GRAPHIC>( aBlock );
        return trace.m_Layer;
    }
    case 0x24:
    {
        const auto& rect = BlockDataAs<BLK_0x24_RECT>( aBlock );
        return rect.m_Layer;
    }
    case 0x28:
    {
        const auto& shape = BlockDataAs<BLK_0x28_SHAPE>( aBlock );
        return shape.m_Layer;
    }
    }

    return std::nullopt;
}


/**
 * Get a layer from a block that has layer info.

 * It's an error to request this from a block that doesn't support it.
 */
LAYER_INFO expectLayerFromBlock( const BLOCK_BASE& aBlock )
{
    std::optional<LAYER_INFO> layerInfo = tryLayerFromBlock( aBlock );

    // Programming error - should only call this function if we're sure the block has layer info
    wxCHECK( layerInfo.has_value(), LAYER_INFO() );

    return layerInfo.value();
}


/// Map a 0-based copper index (0 = F_Cu, aTotal-1 = B_Cu) to a KiCad copper layer.
static PCB_LAYER_ID nthCopperLayerId( int aIndex, int aTotal )
{
    if( aIndex <= 0 )
        return F_Cu;

    if( aIndex >= aTotal - 1 )
        return B_Cu;

    return ToLAYER_ID( In1_Cu + ( aIndex - 1 ) * 2 );
}


/// Layer list property bit of a plane layer, whose artwork can be positive or negative
static constexpr uint32_t LAYER_PROP_PLANE = 0x100;

/// Layer list property bit of a layer with negative artwork
static constexpr uint32_t LAYER_PROP_NEGATIVE = 0x800;

/**
 * Class to handle the mapping for Allegro CLASS/SUBCLASS idiom to KiCad layers.
 */
class ALLEGRO::LAYER_MAPPER
{
    /**
     * Represents the information found in a single entry of a layer list.
     *
     * Will eventually become a KiCad layer.
     */
    struct CUSTOM_LAYER
    {
        wxString m_Name;
        uint32_t m_Properties = 0;
        // LAYER_ARTWORK: POSITIVE/NEGATIVE
        // LAYER_USE: empty, EMBEDDED_PLANE, ...?
        // bool m_IsConductor;
    };

public:
    LAYER_MAPPER( const BRD_DB& aRawBoard, BOARD& aBoard, const LAYER_MAPPING_HANDLER& aLayerMappingHandler,
                  REPORTER& aReporter ) :
            m_layerMappingHandler( aLayerMappingHandler ),
            m_brdDb( aRawBoard ),
            m_board( aBoard ),
            m_reporter( aReporter )
    {}

    void ProcessLayerList( uint8_t aClass, const BLK_0x2A_LAYER_LIST& aList )
    {
        // If we haven't seen this list yet, create and store the CUSTOM_LAYER list
        if( m_Lists.count( &aList ) == 0 )
        {
            std::vector<CUSTOM_LAYER>& classLayers = m_Lists[&aList];

            if( aList.m_RefEntries.has_value() )
            {
                for( const BLK_0x2A_LAYER_LIST::REF_ENTRY& entry : aList.m_RefEntries.value() )
                {
                    const wxString& layerName = m_brdDb.GetString( entry.mLayerNameId );

                    CUSTOM_LAYER layer( layerName );
                    layer.m_Properties = entry.m_Properties;

                    classLayers.emplace_back( std::move( layer ) );
                }
            }
            else if( aList.m_NonRefEntries.has_value() )
            {
                for( const BLK_0x2A_LAYER_LIST::NONREF_ENTRY& entry : aList.m_NonRefEntries.value() )
                {
                    CUSTOM_LAYER layer( entry.m_Name );
                    layer.m_Properties = entry.m_Properties;

                    classLayers.emplace_back( std::move( layer ) );
                }
            }
            else
            {
                // Presumably a parsing error.
                THROW_IO_ERROR( "No ETCH layer list found." );
            }

            wxLogTrace( traceAllegroBuilder, "Added %zu layers for class %#04x, from 0x2A key %#010x",
                        classLayers.size(), aClass, aList.m_Key );
        }

        // Store the class ID -> 0x2A mapping
        m_ClassCustomLayerLists[aClass] = &m_Lists[&aList];
    }

    /**
     * Called after all the custom layers are loaded.
     *
     * Finalises things like layer counts and stores into the board
     */
    void FinalizeLayers()
    {
        auto customLayerIt = m_ClassCustomLayerLists.find( LAYER_INFO::CLASS::ETCH );

        if( customLayerIt == m_ClassCustomLayerLists.end() || !customLayerIt->second )
        {
            wxLogTrace( traceAllegroBuilder, "No ETCH layer class found; cannot finalize layers" );

            // Nothing will be mapped, so a layer added from here on can be named right away.
            m_layersFinalized = true;
            return;
        }

        const std::vector<CUSTOM_LAYER>& etchLayers = *customLayerIt->second;
        const size_t                     numCuLayers = etchLayers.size();

        m_etchLayerCount = static_cast<int>( numCuLayers );

        // KiCad boards need an even copper layer count, so an odd stackup gets an empty inner layer
        m_board.GetDesignSettings().SetCopperLayerCount( static_cast<int>( numCuLayers + numCuLayers % 2 ) );

        // Reserve built-in KiCad layer names, copper names, and static mapping names so
        // non-ETCH custom layers (e.g. DRAWING_FORMAT.TOP or DRAWING_FORMAT.BOTTOM
        // artwork callout layers) do not collide in the name-keyed mapping table or
        // produce duplicate layer names on the board.
        m_reservedLayerNames.clear();
        m_namedUserLayers.clear();

        for( PCB_LAYER_ID id : LSET::AllNonCuMask().Seq() )
        {
            if( !IsUserLayer( id ) )
            {
                m_reservedLayerNames.insert( m_board.GetStandardLayerName( id ) );
            }
            else if( m_board.IsLayerEnabled( id ) && hasOwnName( id ) )
            {
                // A board we are appending to already named this layer. It is not ours to take.
                m_reservedLayerNames.insert( m_board.GetLayerName( id ) );
                m_namedUserLayers.insert( id );
            }
        }

        for( const auto& [layerInfo, kiLayer] : s_LayerKiMap )
            m_reservedLayerNames.insert( layerInfoDisplayName( layerInfo ) );

        std::vector<wxString>         etchNames;
        std::vector<INPUT_LAYER_DESC> inputLayers;
        std::set<wxString>            describedLayers;
        etchNames.reserve( numCuLayers );

        // The handler answers by name, so a repeated name is a row the user cannot map on its
        // own. Keep the first descriptor for a name and drop the later ones.
        auto addInputLayer =
                [&]( const wxString& aName, PCB_LAYER_ID aAutoMapLayer, const LSET& aPermittedLayers, bool aRequired )
        {
            if( !describedLayers.insert( aName ).second )
                return;

            INPUT_LAYER_DESC desc;
            desc.Name = aName;
            desc.AutoMapLayer = aAutoMapLayer;
            desc.PermittedLayers = aPermittedLayers;
            desc.Required = aRequired;
            inputLayers.push_back( desc );
        };

        for( size_t li = 0; li < numCuLayers; ++li )
        {
            const PCB_LAYER_ID defaultCu = getNthCopperLayer( li, numCuLayers );
            wxString           cuName = SanitizeLayerName( etchLayers[li].m_Name );

            if( cuName.IsEmpty() )
                cuName = m_board.GetStandardLayerName( defaultCu );

            cuName = unusedLayerName( cuName );
            m_reservedLayerNames.insert( cuName );
            etchNames.push_back( cuName );

            addInputLayer( cuName, defaultCu, LSET::AllCuMask(), true );
        }

        // Add non-ETCH custom layers in deterministic class/subclass order so they
        // appear consistently in the layer mapping dialog.
        const std::vector<CUSTOM_LAYER>*           etchList = customLayerIt->second;
        int                                        nextAutoUser = m_numUserLayersUsed;
        std::vector<uint8_t>                       sortedClasses;
        sortedClasses.reserve( m_ClassCustomLayerLists.size() );

        for( const auto& [classId, layerList] : m_ClassCustomLayerLists )
            sortedClasses.push_back( classId );

        std::sort( sortedClasses.begin(), sortedClasses.end() );
        m_customLayerDialogNames.clear();

        for( uint8_t classId : sortedClasses )
        {
            const std::vector<CUSTOM_LAYER>* layerList = m_ClassCustomLayerLists.at( classId );

            if( classId == LAYER_INFO::CLASS::ETCH || layerList == etchList )
                continue;

            for( size_t si = 0; si < layerList->size(); ++si )
            {
                const LAYER_INFO li{ classId, static_cast<uint8_t>( si ) };

                // Skip entries already covered by s_LayerKiMap
                if( s_LayerKiMap.count( li ) )
                    continue;

                wxString dialogName = SanitizeLayerName( layerList->at( si ).m_Name );

                if( dialogName.IsEmpty() )
                    dialogName = layerInfoDisplayName( li );
                else if( m_reservedLayerNames.count( dialogName ) )
                    dialogName = layerClassDisplayName( classId ) + wxS( "." ) + dialogName;

                // Subclasses that share a name share a layer, so this name is not claimed here.
                dialogName = unusedLayerName( dialogName );

                m_customLayerDialogNames.emplace_back( li, dialogName );

                if( !describedLayers.count( dialogName ) && !m_MappedOptionalLayers.count( dialogName ) )
                {
                    if( nextAutoUser >= MAX_USER_DEFINED_LAYERS )
                        reportUserLayerLimit();

                    addInputLayer( dialogName, getNthUserLayer( nextAutoUser++ ), LSET::AllLayersMask(), false );
                }
            }
        }

        // The layers that maybe lump together multiple Allegro class:subclasses
        // into a single, named, KiCad layer. Sorted, so the dialog rows and the names that win
        // a shared layer do not depend on how the maps happen to be laid out.
        std::vector<wxString> optionalNames;
        optionalNames.reserve( m_MappedOptionalLayers.size() );

        for( const auto& [layerName, kiLayer] : m_MappedOptionalLayers )
            optionalNames.push_back( layerName );

        std::sort( optionalNames.begin(), optionalNames.end() );

        for( const wxString& layerName : optionalNames )
            addInputLayer( layerName, m_MappedOptionalLayers.at( layerName ), LSET::AllLayersMask(), false );

        std::vector<LAYER_INFO> staticLayers;
        staticLayers.reserve( s_LayerKiMap.size() );

        for( const auto& [layerInfo, kiLayer] : s_LayerKiMap )
            staticLayers.push_back( layerInfo );

        std::sort( staticLayers.begin(), staticLayers.end(),
                   []( const LAYER_INFO& aLhs, const LAYER_INFO& aRhs )
                   {
                       return std::tie( aLhs.m_Class, aLhs.m_Subclass ) < std::tie( aRhs.m_Class, aRhs.m_Subclass );
                   } );

        for( const LAYER_INFO& layerInfo : staticLayers )
        {
            addInputLayer( layerInfoDisplayName( layerInfo ), s_LayerKiMap.at( layerInfo ), LSET::AllLayersMask(),
                           false );
        }

        std::map<wxString, PCB_LAYER_ID> resolvedMapping = m_layerMappingHandler( inputLayers );

        // A handler is free to leave a copper layer out, so each one keeps its default in that
        // case. Resolve them once, both the enabled set and the mapping below need them.
        std::vector<PCB_LAYER_ID> etchLayerIds;
        etchLayerIds.reserve( numCuLayers );

        for( size_t li = 0; li < numCuLayers; ++li )
        {
            auto it = resolvedMapping.find( etchNames[li] );

            etchLayerIds.push_back( ( it != resolvedMapping.end() && it->second != PCB_LAYER_ID::UNDEFINED_LAYER )
                                            ? it->second
                                            : getNthCopperLayer( li, numCuLayers ) );
        }

        // Enable all mapped layers first so BOARD::SetLayerName() accepts their names. A new
        // board comes with unnamed user layers enabled, and those are not ours to keep.
        LSET enabledLayersMask = m_board.GetEnabledLayers();

        for( PCB_LAYER_ID id : LSET::UserDefinedLayersMask().Seq() )
        {
            if( !hasOwnName( id ) )
                enabledLayersMask.reset( id );
        }

        for( PCB_LAYER_ID lId : etchLayerIds )
            enabledLayersMask |= LSET{ lId };

        for( const auto& [name, layerId] : resolvedMapping )
        {
            if( layerId != PCB_LAYER_ID::UNDEFINED_LAYER )
                enabledLayersMask |= LSET{ layerId };
        }

        m_board.SetEnabledLayers( enabledLayersMask );

        int userLayers = 0;

        for( int u = 0; u < MAX_USER_DEFINED_LAYERS; ++u )
        {
            if( enabledLayersMask.Contains( getNthUserLayer( u ) ) )
            {
                userLayers++;
                m_numUserLayersUsed = std::max( m_numUserLayersUsed, u + 1 );
            }
        }

        wxLogTrace( traceAllegroBuilder, "After mapping, there are %d user layers", userLayers );

        // Apply copper layer mapping
        for( size_t li = 0; li < numCuLayers; ++li )
        {
            const LAYER_INFO layerInfo{ LAYER_INFO::CLASS::ETCH, static_cast<uint8_t>( li ) };

            m_customLayerToKiMap[layerInfo] = etchLayerIds[li];
            m_board.SetLayerName( etchLayerIds[li], etchNames[li] );
        }

        auto assignUserLayerName = [this]( PCB_LAYER_ID aLayerId, const wxString& aName )
        {
            if( !IsUserLayer( aLayerId ) || !m_namedUserLayers.insert( aLayerId ).second )
                return;

            m_reservedLayerNames.insert( aName );
            m_board.SetLayerName( aLayerId, aName );
        };

        // Apply non-copper static layer mapping from the handler result
        for( const LAYER_INFO& layerInfo : staticLayers )
        {
            const wxString displayName = layerInfoDisplayName( layerInfo );

            auto rmIt = resolvedMapping.find( displayName );

            if( rmIt != resolvedMapping.end() && rmIt->second != PCB_LAYER_ID::UNDEFINED_LAYER )
            {
                m_staticLayerOverrides[layerInfo] = rmIt->second;
                assignUserLayerName( rmIt->second, displayName );
            }
        }

        // Apply pre-mapped optional layers from the handler result
        for( const wxString& layerName : optionalNames )
        {
            PCB_LAYER_ID& kiLayer = m_MappedOptionalLayers.at( layerName );
            auto          rmIt = resolvedMapping.find( layerName );

            if( rmIt != resolvedMapping.end() && rmIt->second != PCB_LAYER_ID::UNDEFINED_LAYER )
                kiLayer = rmIt->second;

            assignUserLayerName( kiLayer, layerName );
        }

        // Apply custom layer mapping from the handler result
        for( const auto& [layerInfo, dialogName] : m_customLayerDialogNames )
        {
            auto rmIt = resolvedMapping.find( dialogName );

            if( rmIt != resolvedMapping.end() && rmIt->second != PCB_LAYER_ID::UNDEFINED_LAYER )
            {
                m_customLayerToKiMap[layerInfo] = rmIt->second;
                m_MappedOptionalLayers.try_emplace( dialogName, rmIt->second );
                assignUserLayerName( rmIt->second, dialogName );
            }
        }

        for( const auto& [name, layerId] : resolvedMapping )
        {
            wxLogTrace( traceAllegroBuilder, "Mapping Allegro layer '%s' to KiCad layer '%s' (%d)", name,
                        m_board.GetLayerName( layerId ), layerId );
        }

        m_layersFinalized = true;
    }

    PCB_LAYER_ID GetLayer( const LAYER_INFO& aLayerInfo )
    {
        // We already mapped and created the layer
        if( m_customLayerToKiMap.count( aLayerInfo ) )
            return m_customLayerToKiMap.at( aLayerInfo );

        // Check for user-remapped static layers first
        if( m_staticLayerOverrides.count( aLayerInfo ) )
            return m_staticLayerOverrides.at( aLayerInfo );

        // Next, have a look and see if the class:subclass was recorded as a custom layer
        if( m_ClassCustomLayerLists.count( aLayerInfo.m_Class ) )
        {
            const std::vector<CUSTOM_LAYER>* cLayerList = m_ClassCustomLayerLists.at( aLayerInfo.m_Class );

            // If it is using the copper layer list and the subclass is within the
            // copper layer range, return the mapped copper layer. Non-ETCH classes
            // can share the same layer list pointer, but their subclass values may
            // exceed the copper layer count and must fall through to the custom
            // layer mapping below.
            const auto etchIt = m_ClassCustomLayerLists.find( LAYER_INFO::CLASS::ETCH );

            if( etchIt != m_ClassCustomLayerLists.end() && cLayerList == etchIt->second
                && IsEtchSubclass( aLayerInfo.m_Subclass ) )
            {
                PCB_LAYER_ID cuLayer = getNthCopperLayer( aLayerInfo.m_Subclass, cLayerList->size() );

                // Follow the copper layer if the user mapped it elsewhere
                const auto mappedIt = m_customLayerToKiMap.find( { LAYER_INFO::CLASS::ETCH, aLayerInfo.m_Subclass } );

                if( mappedIt != m_customLayerToKiMap.end() )
                    cuLayer = mappedIt->second;

                // Remember this mapping
                m_customLayerToKiMap[aLayerInfo] = cuLayer;
                return cuLayer;
            }

            if( aLayerInfo.m_Subclass < cLayerList->size() )
            {
                // This subclass maps to a custom layer in this class
                const CUSTOM_LAYER& cLayer = cLayerList->at( aLayerInfo.m_Subclass );
                return MapCustomLayer( aLayerInfo, cLayer.m_Name );
            }
        }

        // Now, there may be layers that map to custom layers in KiCad, but are fixed in Allegro
        // (perhaps, DFA_BOUND_TOP), which means we won't find them in the layer lists.
        // We add them if we encounter them, with the names defined.
        if( s_OptionalFixedMappings.count( aLayerInfo ) )
        {
            const wxString& layerName = s_OptionalFixedMappings.at( aLayerInfo );
            return MapCustomLayer( aLayerInfo, layerName );
        }

        // Finally, fallback to the static mapping for any layers we haven't got a custom map for
        // We do this last so that it can be overridden for example if we want to remap
        // OUTLINE and DESIGN_OUTLINE to different layers.
        if( s_LayerKiMap.count( aLayerInfo ) )
            return s_LayerKiMap.at( aLayerInfo );

        // Keep a record of what we failed to map
        if( m_unknownLayers.count( aLayerInfo ) == 0 )
        {
            wxLogTrace( traceAllegroBuilder, "Failed to map class:subclass to layer: %#04x:%#04x", aLayerInfo.m_Class,
                        aLayerInfo.m_Subclass );
            m_unknownLayers[aLayerInfo] = 1;
        }
        m_unknownLayers[aLayerInfo]++;

        // Dump everything else here
        return m_unmappedLayer;
    }

    /**
     * A line on a plane layer is a void and not copper. This is a property of the source layer, as several
     * source layers can share one KiCad layer.
     */
    bool IsPlaneLayer( const LAYER_INFO& aLayerInfo ) const
    {
        return ( etchLayerProperties( aLayerInfo ) & LAYER_PROP_PLANE ) != 0;
    }

    /**
     * Return whether this is a plane with negative artwork. Its shapes are stored without antipads or thermals,
     * while the shapes of a positive plane have them cut out already.
     */
    bool IsNegativePlaneLayer( const LAYER_INFO& aLayerInfo ) const
    {
        return IsPlaneLayer( aLayerInfo ) && ( etchLayerProperties( aLayerInfo ) & LAYER_PROP_NEGATIVE ) != 0;
    }

    /**
     * Return whether this subclass indexes the ETCH layer list, i.e. names a copper layer.
     *
     * BOUNDARY and other classes share the ETCH list, but their subclass values can run past the
     * end of it (0xFD Team Design partitions, for example). Those do not name a copper layer.
     */
    bool IsEtchSubclass( uint8_t aSubclass ) const
    {
        const auto etchIt = m_ClassCustomLayerLists.find( LAYER_INFO::CLASS::ETCH );

        return etchIt != m_ClassCustomLayerLists.end() && etchIt->second && aSubclass < etchIt->second->size();
    }


    /**
     * Return whether this layer ID is something we mapped to, or the catch-all unmapped layer.
     */
    int GetEtchLayerCount() const { return m_etchLayerCount; }

    bool IsLayerMapped( PCB_LAYER_ID aLayerId ) const
    {
        return aLayerId != m_unmappedLayer;
    }

    /**
     * Allegro puts more graphics than just the polygon on PBT/B, but we don't want to always make a static
     * mapping, because some things on PBT/B _do_ belong to the courtyard layer in KiCad (polygons).
     *
     * Use this function to create/choose a user layer instead.
     */

    PCB_LAYER_ID GetPlaceBounds( bool aTop )
    {
        const wxString name = aTop ? "PLACE_BOUND_TOP" : "PLACE_BOUND_BOTTOM";
        return mapCustomLayerByName( name );
    }

    /**
     * Resolve the subclass name for a given class:subclass pair using the
     * per-class custom layer list. Returns empty string if not found.
     */
    bool IsOutlineLayer( const LAYER_INFO& aLayerInfo ) const
    {
        if( aLayerInfo.m_Class != LAYER_INFO::CLASS::BOARD_GEOMETRY
            && aLayerInfo.m_Class != LAYER_INFO::CLASS::DRAWING_FORMAT )
        {
            return false;
        }

        return aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::DFMT_OUTLINE
               || aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::BGEOM_OUTLINE;
    }

    /**
     * Record a specific class:subclass layer as mapping to some KiCad user layer, with a given name
     *
     * Usually, you don't need this as they are registered as needed based on layers found in the board,
     * but sometimes you need to override the default mapping, say when you detect that the
     * "lumped" layers need to be split.
     */
    PCB_LAYER_ID MapCustomLayer( const LAYER_INFO& aLayerInfo, const wxString& aLayerName )
    {
        // See if we have mapped this layer name under a different class:subclass
        if( m_MappedOptionalLayers.count( aLayerName ) )
        {
            const PCB_LAYER_ID existingLId = m_MappedOptionalLayers.at( aLayerName );
            // Record the reuse
            m_customLayerToKiMap[aLayerInfo] = existingLId;
            return existingLId;
        }

        // First time we needed this name:
        // Add as a user layer and store for next time
        const PCB_LAYER_ID lId = addUserLayer( aLayerName );
        m_customLayerToKiMap[aLayerInfo] = lId;
        m_MappedOptionalLayers[aLayerName] = lId;

        wxLogTrace( traceAllegroBuilder, "Adding mapping for %#04x:%#04x to %s", aLayerInfo.m_Class,
                    aLayerInfo.m_Subclass, aLayerName );
        return lId;
    }


    LSET GetRuleAreaLayers( const LAYER_INFO& aLayerInfo )
    {
        LSET layerSet{};

        switch( aLayerInfo.m_Class )
        {
        case LAYER_INFO::CLASS::ROUTE_KEEPOUT:
        case LAYER_INFO::CLASS::VIA_KEEPOUT:
        case LAYER_INFO::CLASS::PACKAGE_KEEPOUT:
        {
            switch( aLayerInfo.m_Subclass )
            {
            case LAYER_INFO::SUBCLASS::KEEPOUT_ALL:
                layerSet = LSET::AllCuMask();
                break;
            case LAYER_INFO::SUBCLASS::KEEPOUT_TOP:
                layerSet = LSET{ F_Cu };
                break;
            case LAYER_INFO::SUBCLASS::KEEPOUT_BOTTOM:
                layerSet = LSET{ B_Cu };
                break;
            default:
                layerSet = LSET{ GetLayer( aLayerInfo ) };
                break;
            }
            break;
        }
        case LAYER_INFO::CLASS::ROUTE_KEEPIN:
        case LAYER_INFO::CLASS::PACKAGE_KEEPIN:
        {
            // This can be ALL, but can it be anything else?
            if( aLayerInfo.m_Subclass == LAYER_INFO::SUBCLASS::KEEPOUT_ALL )
                layerSet = LSET::AllCuMask();
            else
                layerSet = LSET{ GetLayer( aLayerInfo ) };
            break;
        }
        default:
            wxLogTrace( traceAllegroBuilder, "  Unhandled non-copper zone layer class %#02x, using default layers",
                        aLayerInfo.m_Class );
            layerSet = LSET{ GetLayer( aLayerInfo ) };
            break;
        }

        return layerSet;
    }

private:
    /**
     * Return the property word of the ETCH list entry a layer draws on, or 0 when it is not on that list.
     */
    uint32_t etchLayerProperties( const LAYER_INFO& aLayerInfo ) const
    {
        const auto etchIt = m_ClassCustomLayerLists.find( LAYER_INFO::CLASS::ETCH );
        const auto classIt = m_ClassCustomLayerLists.find( aLayerInfo.m_Class );

        // Other classes can draw on the copper layers through the same list
        if( etchIt == m_ClassCustomLayerLists.end() || classIt == m_ClassCustomLayerLists.end()
            || classIt->second != etchIt->second || !etchIt->second
            || aLayerInfo.m_Subclass >= etchIt->second->size() )
        {
            return 0;
        }

        return etchIt->second->at( aLayerInfo.m_Subclass ).m_Properties;
    }

    static PCB_LAYER_ID getNthCopperLayer( int aNum, int aTotal )
    {
        return nthCopperLayerId( aNum, aTotal );
    }

    /**
     * Return whether a layer carries a name of its own rather than its standard KiCad name.
     */
    bool hasOwnName( PCB_LAYER_ID aLayerId ) const
    {
        return m_board.GetLayerName( aLayerId ) != m_board.GetStandardLayerName( aLayerId );
    }

    /**
     * Return a name close to aName that no layer has taken yet. The name is not claimed, so a
     * caller that means to keep it has to add it to the reserved names itself.
     */
    wxString unusedLayerName( const wxString& aName ) const
    {
        wxString name = aName;

        for( int suffix = 2; m_reservedLayerNames.count( name ); ++suffix )
            name = wxString::Format( wxS( "%s_%d" ), aName, suffix );

        return name;
    }

    static PCB_LAYER_ID getNthUserLayer( int aNum )
    {
        aNum = std::min( aNum, MAX_USER_DEFINED_LAYERS - 1 );
        return ToLAYER_ID( static_cast<int>( User_1 ) + 2 * aNum );
    }

    /**
     * Past the last user layer there is nowhere left to put a layer, so everything else lands
     * on the last one. Say so once, because the merge is not otherwise visible.
     */
    void reportUserLayerLimit()
    {
        if( m_reportedUserLayerLimit )
            return;

        m_reportedUserLayerLimit = true;

        m_reporter.Report(
                wxString::Format( _( "The board uses more layers than the %d KiCad user layers. "
                                     "The layers that did not fit share '%s'." ),
                                  MAX_USER_DEFINED_LAYERS,
                                  m_board.GetStandardLayerName( getNthUserLayer( MAX_USER_DEFINED_LAYERS - 1 ) ) ),
                RPT_SEVERITY_WARNING );
    }

    /**
     * Create or find a mapped layer with a given name, but not specifically bound to a specific class:subclass.
     *
     * This is useful when some items on a class:subclass need to be placed on a KiCad layer other than the usual
     * mapping (non-polygon PLACE_BOUND_TOP items, for example)
     */
    PCB_LAYER_ID mapCustomLayerByName( const wxString& aLayerName )
    {
        // If it's been added already, use it
        if( m_MappedOptionalLayers.count( aLayerName ) )
        {
            return m_MappedOptionalLayers.at( aLayerName );
        }

        const PCB_LAYER_ID newLId = addUserLayer( aLayerName );
        m_MappedOptionalLayers[aLayerName] = newLId;
        return newLId;
    }

    PCB_LAYER_ID addUserLayer( const wxString& aName )
    {
        if( m_numUserLayersUsed >= MAX_USER_DEFINED_LAYERS )
            reportUserLayerLimit();

        const PCB_LAYER_ID lId = getNthUserLayer( m_numUserLayersUsed++ );

        if( !m_board.IsLayerEnabled( lId ) )
            m_board.SetEnabledLayers( m_board.GetEnabledLayers() | LSET{ lId } );

        // Until the handler has had its say a user layer is only a reservation, and the name
        // may yet land somewhere else. FinalizeLayers() names it.
        if( m_layersFinalized && m_namedUserLayers.insert( lId ).second )
        {
            wxString safeName = SanitizeLayerName( aName );

            if( safeName.IsEmpty() )
                safeName = m_board.GetStandardLayerName( lId );

            safeName = unusedLayerName( safeName );
            m_reservedLayerNames.insert( safeName );
            m_board.SetLayerName( lId, safeName );
        }

        wxLogTrace( traceAllegroBuilder, "Adding user layer %s: %s", LayerName( lId ), aName );
        return lId;
    }

    // Map of original layer list - we use this to store the CUSTOM_LAYERs, as well
    // as check that we only handle each one once
    std::unordered_map<const BLK_0x2A_LAYER_LIST*, std::vector<CUSTOM_LAYER>> m_Lists;

    // Which classes point to which layer lists (more than one class can point to one list.
    std::unordered_map<uint8_t, std::vector<CUSTOM_LAYER>*> m_ClassCustomLayerLists;

    /**
     * The main map from CLASS:SUBCLASS custom mappings to KiCadLayers
     *
     * This doesn't cover all the fixed layers, just created custom ones,
     * including the copper layers.
     */
    std::unordered_map<LAYER_INFO, PCB_LAYER_ID> m_customLayerToKiMap;
    int m_etchLayerCount = 0;

    /**
     * This is a map of optional, Allegro layers that we have mapped to KiCad layers with given names.
     *
     * This is done by name, because multiple class:subclass pairs may share the same name.
     */
    std::unordered_map<wxString, PCB_LAYER_ID> m_MappedOptionalLayers;

    /**
     * Overrides for the static s_LayerKiMap entries, populated by the layer mapping handler.
     */
    std::unordered_map<LAYER_INFO, PCB_LAYER_ID> m_staticLayerOverrides;

    /**
     * Names used in the layer mapping dialog for custom (non-ETCH, non-static) layers.
     * Populated during FinalizeLayers(), consumed when applying the handler result.
     */
    std::vector<std::pair<LAYER_INFO, wxString>> m_customLayerDialogNames;

    /**
     * Every layer name already spoken for, so a new one can be made unique against them.
     */
    std::unordered_set<wxString> m_reservedLayerNames;

    /**
     * The user layers that already carry a name. The first name to reach a layer keeps it.
     */
    std::unordered_set<PCB_LAYER_ID> m_namedUserLayers;

    /**
     * A record of what we _failed_ to map.
     */
    std::unordered_map<LAYER_INFO, int> m_unknownLayers;

    int m_numUserLayersUsed = 0;

    // The layer to use for mapping failures;
    PCB_LAYER_ID m_unmappedLayer = Cmts_User;

    const LAYER_MAPPING_HANDLER& m_layerMappingHandler;

    const BRD_DB& m_brdDb;
    BOARD&        m_board;
    REPORTER&     m_reporter;

    bool m_reportedUserLayerLimit = false;
    bool m_layersFinalized = false;
};


BOARD_BUILDER::BOARD_BUILDER( const BRD_DB& aRawBoard, BOARD& aBoard, REPORTER& aReporter,
                              PROGRESS_REPORTER* aProgressReporter,
                              const LAYER_MAPPING_HANDLER& aLayerMappingHandler ) :
        m_brdDb( aRawBoard ), m_board( aBoard ), m_reporter( aReporter ), m_progressReporter( aProgressReporter ),
        m_layerMappingHandler( aLayerMappingHandler ), m_appending( !aBoard.IsEmpty() ),
        m_existingZones( aBoard.Zones().begin(), aBoard.Zones().end() ),
        m_layerMapper( std::make_unique<LAYER_MAPPER>( m_brdDb, m_board, m_layerMappingHandler, m_reporter ) )
{
    // Internal coordinates are stored in <base> / <divisor> units.

    const std::map<BOARD_UNITS, int> c_baseScales = { { BOARD_UNITS::MILS, pcbIUScale.MilsToIU( 1 ) },
                                                      { BOARD_UNITS::INCHES, pcbIUScale.MilsToIU( 1000 ) },
                                                      { BOARD_UNITS::MILLIMETERS, pcbIUScale.mmToIU( 1 ) },
                                                      { BOARD_UNITS::CENTIMETERS, pcbIUScale.mmToIU( 10 ) },
                                                      { BOARD_UNITS::MICROMETERS, pcbIUScale.mmToIU( 0.001 ) } };

    if( m_brdDb.m_Header->m_UnitsDivisor == 0 )
        THROW_IO_ERROR( "Board units divisor is 0" );

    if( !c_baseScales.contains( m_brdDb.m_Header->m_BoardUnits ) )
        THROW_IO_ERROR( "Unknown board units" );

    double baseScale( c_baseScales.at( m_brdDb.m_Header->m_BoardUnits ) );

    m_scale = baseScale / m_brdDb.m_Header->m_UnitsDivisor;
}


/**
 * Filled zones have their own outline and the fill itself comes from
 * a bunch of "related" spaces. To convert this to a KiCad-ish ZONE,
 * we need to chop out only the bit of the wider filled zone that applies
 * to the outline (i.e. intersection).
 *
 * Then that fill has to be fractured.
 *
 * This is all repeated for each layer's separated filled areas.
 *
 * This takes ages, so this class handles the information you need to collect to do that
 * later on in a thread pool, and does that.
 */
class BOARD_BUILDER::ZONE_FILL_HANDLER
{
public:
    /**
     * This is all the info needed to do the fill of one layer of one zone.
     */
    struct FILL_INFO
    {
        ZONE*        m_Zone;
        PCB_LAYER_ID m_Layer;
        /// The wider filled area we will chop a piece out of for this layer of this zone
        SHAPE_POLY_SET m_CombinedFill;
    };

    /**
     * Priority task dispatcher for zone fills - we want to do the biggest ones first.
     *
     * On average, sorting the largest zones first is slightly faster (5-10%) on large boards.
     *
     * However, if you allow the large zones to be assigned at random, as they basically will be
     * if they are handled later in the process, there's a chance the very biggest zones will end up
     * consecutive in the same thread which could be a substantial penalty.
     */
    class COMPLEX_FIRST_FILL_TASK : public PRIORITY_THREAD_POOL_TASK<std::vector<FILL_INFO>>
    {
    public:
        COMPLEX_FIRST_FILL_TASK( bool aSimplify ) : m_simplify( aSimplify ) {}

    private:
        int computePriorityKey( const FILL_INFO& a ) const override
        {
            return static_cast<int>( a.m_CombinedFill.TotalVertices() );
        }

        size_t task( FILL_INFO& fillInfo ) override
        {
            SHAPE_POLY_SET finalFillPolys = fillInfo.m_Zone->GetBoardOutline();

            finalFillPolys.ClearArcs();
            fillInfo.m_CombinedFill.ClearArcs();

            // Intersect the zone outline with the combined fill that was assembled
            // from all the related objects.
            finalFillPolys.BooleanIntersection( fillInfo.m_CombinedFill );
            finalFillPolys.Fracture( m_simplify );

            // This is already mutex-ed, so this is safe
            fillInfo.m_Zone->SetFilledPolysList( fillInfo.m_Layer, finalFillPolys );
            return 1;
        }

        bool m_simplify;
    };

    /**
     * Process the polygons in a thread pool for more fans, more faster
     */
    void ProcessPolygons( bool aSimplify )
    {
        PROF_TIMER timer( "Zone fill processing" );

        COMPLEX_FIRST_FILL_TASK fillTask( aSimplify );
        fillTask.Execute( m_FillInfos );

        wxLogTrace( traceAllegroPerf, wxT( "   Intersected and fractured zone fills in %.3f ms" ), // format:allow
                    timer.msecs() );
    }

    void QueuePolygonForZone( ZONE& aZone, SHAPE_POLY_SET aFilledArea, PCB_LAYER_ID aLayer )
    {
        // Rule areas don't need filling
        if( aZone.GetIsRuleArea() )
            return;

        m_FillInfos.emplace_back( &aZone, aLayer, std::move( aFilledArea ) );
    }

    void AppendPolygonForZone( ZONE& aZone, SHAPE_POLY_SET aFilledArea, PCB_LAYER_ID aLayer )
    {
        for( FILL_INFO& fillInfo : m_FillInfos )
        {
            if( fillInfo.m_Zone == &aZone && fillInfo.m_Layer == aLayer )
            {
                fillInfo.m_CombinedFill.Append( aFilledArea );
                return;
            }
        }

        QueuePolygonForZone( aZone, std::move( aFilledArea ), aLayer );
    }

private:
    std::vector<FILL_INFO> m_FillInfos;
};


BOARD_BUILDER::~BOARD_BUILDER()
{
}


static int clampForScale( double aValue )
{
    double result = std::round( aValue );

    if( result > std::numeric_limits<int>::max() )
        return std::numeric_limits<int>::max();

    if( result < std::numeric_limits<int>::min() )
        return std::numeric_limits<int>::min();

    return static_cast<int>( result );
}


VECTOR2I BOARD_BUILDER::scale( const VECTOR2I& aVector ) const
{
    return VECTOR2I{
        clampForScale( aVector.x * m_scale ),
        clampForScale( -aVector.y * m_scale ),
    };
}

int BOARD_BUILDER::scale( int aValue ) const
{
    return clampForScale( aValue * m_scale );
}


VECTOR2I BOARD_BUILDER::scaleSize( const VECTOR2I& aSize ) const
{
    return VECTOR2I{
        clampForScale( std::abs( static_cast<double>( aSize.x ) ) * m_scale ),
        clampForScale( std::abs( static_cast<double>( aSize.y ) ) * m_scale ),
    };
}


int BOARD_BUILDER::shapeWidth( uint32_t aAllegroWidth, PCB_LAYER_ID aLayer ) const
{
    const int width = scale( static_cast<int>( aAllegroWidth ) );

    if( width <= 0 )
        return m_board.GetDesignSettings().GetLineThickness( aLayer );

    return width;
}


static EDA_ANGLE fromMillidegrees( uint32_t aMilliDegrees )
{
    return EDA_ANGLE{ static_cast<double>( aMilliDegrees ) / 1000.0, DEGREES_T };
}


void BOARD_BUILDER::reportMissingBlock( uint32_t aKey, uint8_t aType ) const
{
    m_reporter.Report( wxString::Format( "Could not find expected block with key %#010x and type %#04x", aKey, aType ),
                       RPT_SEVERITY_WARNING );
}


void BOARD_BUILDER::reportUnexpectedBlockType( uint8_t aGot, uint8_t aExpected, uint32_t aKey, size_t aOffset,
                                               const wxString& aName ) const
{
    wxString name = aName.IsEmpty() ? wxString( "Object" ) : aName;
    wxString withKey = ( aKey == 0 ) ? wxString( "" ) : wxString::Format( ", with key %#010x ", aKey );
    wxString withOffset = ( aOffset == 0 ) ? wxString( "" ) : wxString::Format( ", at offset %#zx ", aOffset );

    wxString s = wxString::Format( "%s has unexpected type %#04x (expected %#04x)%s%s", name, aGot, aExpected, withKey,
                                   withOffset );

    m_reporter.Report( s, RPT_SEVERITY_WARNING );
}


wxString BOARD_BUILDER::get0x30StringValue( uint32_t a0x30Key ) const
{
    const BLK_0x30_STR_WRAPPER* blk0x30 = expectBlockByKey<BLK_0x30_STR_WRAPPER>( a0x30Key );

    if( blk0x30 == nullptr )
        THROW_IO_ERROR( "Failed to get 0x30 for string lookup" );

    const BLK_0x31_SGRAPHIC* blk0x31 = expectBlockByKey<BLK_0x31_SGRAPHIC>( blk0x30->m_StrGraphicPtr );

    if( blk0x31 == nullptr )
        THROW_IO_ERROR( "Failed to get 0x31 for string lookup" );

    return blk0x31->m_Value;
}


void BOARD_BUILDER::cacheFontDefs()
{
    TYPED_LL_WALKER<BLK_0x36_DEF_TABLE> x36Walker{ m_brdDb.m_Header->m_LL_0x36.m_Head,
                                                   m_brdDb.m_Header->m_LL_0x36.m_Tail, m_brdDb };

    bool encountered = false;

    for( const BLK_0x36_DEF_TABLE& blk0x36 : x36Walker )
    {
        if( blk0x36.m_Code != 0x08 )
            continue;

        if( encountered )
        {
            // This would be bad, because we won't get the indexes into the list right if there
            // it's made up of entries from more than one list of entries.
            m_reporter.Report( "Found more than one font definition lists in the 0x36 list.", RPT_SEVERITY_WARNING );
            break;
        }

        for( const auto& item : blk0x36.m_Items )
        {
            const auto& fontDef = std::get<BLK_0x36_DEF_TABLE::FontDef_X08>( item );
            m_fontDefList.push_back( &fontDef );
        }

        encountered = true;
    }
}


void BOARD_BUILDER::createNets()
{
    wxLogTrace( traceAllegroBuilder, "Creating nets from Allegro data" );

    // Incrementing netcode. We could also choose to, say, use the 0x1B key if we wanted
    int netCode = 1;

    std::vector<BOARD_ITEM*> bulkAdded;

    TYPED_LL_WALKER<BLK_0x1B_NET> netWalker{
        m_brdDb.m_Header->m_LL_0x1B_Nets,
        m_brdDb,
        MISMATCH_POLICY::LOG_TRACE,
    };

    for( const BLK_0x1B_NET& netBlk : netWalker )
    {
        wxString netName = m_brdDb.GetString( netBlk.m_NetName );

        // Allegro allows unnamed nets. KiCad's NETINFO_LIST matches nets by name, and all
        // empty-named nets would collapse to the unconnected net (code 0). Generate a unique
        // name so each Allegro net gets its own KiCad net code.
        if( netName.IsEmpty() )
            netName = wxString::Format( wxS( "Net_%d" ), netCode );

        const bool    isNew = m_board.FindNet( netName ) == nullptr;
        NETINFO_ITEM* kiNetInfo = m_board.FindOrAddNet( netName, netCode, ADD_MODE::BULK_APPEND );
        netCode++;

        m_netCache[netBlk.m_Key] = kiNetInfo;

        if( isNew )
            bulkAdded.push_back( kiNetInfo );
    }

    m_board.FinalizeBulkAdd( bulkAdded );

    wxLogTrace( traceAllegroBuilder, "Added %zu nets", m_netCache.size() );
}


wxString BOARD_BUILDER::resolveConstraintSetNameFromField( uint32_t aFieldKey ) const
{
    const BLOCK_BASE* fieldBlock = m_brdDb.GetObjectByKey( aFieldKey );

    if( !fieldBlock || fieldBlock->GetBlockType() != 0x03 )
        return wxEmptyString;

    const BLK_0x03_FIELD& field = BlockDataAs<BLK_0x03_FIELD>( *fieldBlock );
    const std::string* str = std::get_if<std::string>( &field.m_Substruct );

    if( !str )
        return wxEmptyString;

    // Extract name from schematic cross-reference format: @lib.xxx(view):\NAME\.
    // Find the last colon-backslash separator in the raw std::string and extract from there.
    size_t sep = str->find( ":\\" );

    if( sep == std::string::npos )
        return wxEmptyString;

    std::string extracted = str->substr( sep + 2 );

    if( !extracted.empty() && extracted.back() == '\\' )
        extracted.pop_back();

    return wxString( extracted );
}


void BOARD_BUILDER::applyConstraintSets()
{
    wxLogTrace( traceAllegroBuilder, "Importing physical constraint sets from 0x1D blocks" );

    BOARD_DESIGN_SETTINGS& bds = m_board.GetDesignSettings();
    std::shared_ptr<NET_SETTINGS> netSettings = bds.m_NetSettings;

    bool isV172Plus = ( m_brdDb.m_FmtVer >= FMT_VER::V_172 );

    struct CS_DEF
    {
        wxString name;
        int      lineWidth = 0;
        int      clearance = 0;
        int      diffPairGap = 0;
    };

    // Map from constraint set name to its definition
    std::map<wxString, CS_DEF> constraintSets;

    // Also map string table keys to set names for net lookup
    std::map<uint32_t, wxString> keyToSetName;

    int                                      csIndex = 0;
    TYPED_LL_WALKER<BLK_0x1D_CONSTRAINT_SET> csWalker( m_brdDb.m_Header->m_LL_0x1D_0x1E_0x1F, m_brdDb );

    for( const BLK_0x1D_CONSTRAINT_SET& csBlock : csWalker )
    {
        wxString        setName;
        const wxString& resolved = m_brdDb.GetString( csBlock.m_NameStrKey );

        if( !resolved.IsEmpty() )
        {
            setName = resolved;
        }
        else if( csBlock.m_FieldPtr != 0 )
        {
            // Some boards store the name in a 0x03 FIELD block as a schematic cross-reference
            setName = resolveConstraintSetNameFromField( csBlock.m_FieldPtr );
        }

        // Pre-V172 boards store the name as an index into the 0x36 name table
        if( setName.IsEmpty() && !isV172Plus && ( csBlock.m_NameStrKey >> 24 ) == 0x03 )
        {
            const uint32_t index = csBlock.m_NameStrKey & 0x00FFFFFF;

            TYPED_LL_WALKER<BLK_0x36_DEF_TABLE> nameTables( m_brdDb.m_Header->m_LL_0x36.m_Head,
                                                            m_brdDb.m_Header->m_LL_0x36.m_Tail, m_brdDb );

            for( const BLK_0x36_DEF_TABLE& table : nameTables )
            {
                if( table.m_Code != 0x03 || index >= table.m_Items.size() )
                    continue;

                const auto& item = std::get<BLK_0x36_DEF_TABLE::X03>( table.m_Items[index] );

                if( item.m_Str16x.has_value() )
                    setName = wxString( item.m_Str16x.value() );

                break;
            }
        }

        if( setName.IsEmpty() )
            setName = wxString::Format( wxS( "CS_%d" ), csIndex );

        csIndex++;

        if( csBlock.m_DataB.empty() )
        {
            wxLogTrace( traceAllegroBuilder, "Constraint set '%s' has no DataB records, skipping", setName );
            continue;
        }

        // Parse first DataB record (first copper layer) as 14 x int32
        const auto& record = csBlock.m_DataB[0];
        int32_t fields[14];
        static_assert( sizeof( fields ) == std::tuple_size_v<std::decay_t<decltype( record )>> );
        memcpy( fields, record.data(), sizeof( fields ) );

        CS_DEF def;
        def.name = setName;

        if( isV172Plus )
        {
            def.lineWidth = scale( fields[1] );
            def.clearance = scale( fields[4] );
        }
        else
        {
            // Pre-V172: f[0] is preferred line width, f[1] is line spacing (used as clearance).
            // f[4] is sometimes also clearance when non-zero, but f[1] is the primary source.
            def.lineWidth = scale( fields[0] );
            def.clearance = scale( fields[1] );
        }

        def.diffPairGap = scale( fields[7] );

        constraintSets[setName] = def;
        keyToSetName[csBlock.m_NameStrKey] = setName;

        wxLogTrace( traceAllegroBuilder,
                    "Constraint set '%s': line_width=%d nm, clearance=%d nm, dp_gap=%d nm",
                    setName, def.lineWidth, def.clearance, def.diffPairGap );
    }

    if( constraintSets.empty() )
    {
        wxLogTrace( traceAllegroBuilder, "No physical constraint sets found" );
        return;
    }

    // Create a netclass for each constraint set that has nonzero values
    for( const auto& [name, def] : constraintSets )
    {
        wxString ncName = name;

        if( ncName.CmpNoCase( NETCLASS::Default ) == 0 )
            ncName = wxS( "Allegro_Default" );

        if( netSettings->HasNetclass( ncName ) )
            continue;

        std::shared_ptr<NETCLASS> nc = std::make_shared<NETCLASS>( ncName );

        if( def.lineWidth > 0 )
            nc->SetTrackWidth( def.lineWidth );

        if( def.clearance > 0 )
            nc->SetClearance( def.clearance );

        if( def.diffPairGap > 0 )
        {
            nc->SetDiffPairGap( def.diffPairGap );

            // Diff pair width is the same as track width for the pair's netclass
            if( def.lineWidth > 0 )
                nc->SetDiffPairWidth( def.lineWidth );
        }

        netSettings->SetNetclass( ncName, nc );

        wxLogTrace( traceAllegroBuilder, "Created netclass '%s' from constraint set '%s'", ncName, name );
    }

    // Walk all NETs and assign them to constraint set netclasses via field 0x1a0
    wxString defaultSetName;

    for( const auto& [name, def] : constraintSets )
    {
        if( name.CmpNoCase( wxS( "DEFAULT" ) ) == 0 )
        {
            defaultSetName = name;
            break;
        }
    }

    TYPED_LL_WALKER<BLK_0x1B_NET> csNetWalker{ m_brdDb.m_Header->m_LL_0x1B_Nets, m_brdDb };

    for( const BLK_0x1B_NET& netBlk : csNetWalker )
    {
        // Field 0x1a0 references the constraint set. It can be an integer (string table key
        // that matches 0x1D.m_NameStrKey) or a direct string (the constraint set name).
        auto resolveSetName = [&]( const std::optional<FIELD_VALUE>& aField ) -> wxString
        {
            if( !aField.has_value() )
                return wxEmptyString;

            if( auto* intVal = std::get_if<uint32_t>( &aField.value() ) )
            {
                auto it = keyToSetName.find( *intVal );
                return it != keyToSetName.end() ? it->second : wxString();
            }

            if( auto* strVal = std::get_if<wxString>( &aField.value() ) )
                return constraintSets.count( *strVal ) ? *strVal : wxString();

            return wxEmptyString;
        };

        wxString assignedSetName = resolveSetName(
                GetFirstFieldOfType( m_brdDb, netBlk.m_FieldPtr, netBlk.m_Key, FIELD_KEYS::PHYS_CONSTRAINT_SET ) );

        // Differential pairs carry the set on their match group table instead of on the net
        if( assignedSetName.IsEmpty() )
        {
            if( const BLK_0x2C_TABLE* table = resolveMatchGroupTable( netBlk ) )
            {
                assignedSetName = resolveSetName( GetFirstFieldOfType( m_brdDb, table->m_FieldPtr, table->m_Key,
                                                                       FIELD_KEYS::PHYS_CONSTRAINT_SET ) );
            }
        }

        // Nets without field 0x1a0 use the DEFAULT constraint set
        if( assignedSetName.IsEmpty() && !defaultSetName.IsEmpty() )
            assignedSetName = defaultSetName;

        if( assignedSetName.IsEmpty() )
            continue;

        wxString ncName = assignedSetName;

        if( ncName.CmpNoCase( NETCLASS::Default ) == 0 )
            ncName = wxS( "Allegro_Default" );

        if( !netSettings->HasNetclass( ncName ) )
            continue;

        auto netIt = m_netCache.find( netBlk.m_Key );

        if( netIt == m_netCache.end() )
            continue;

        NETINFO_ITEM* kiNet = netIt->second;
        netSettings->SetNetclassPatternAssignment( kiNet->GetNetname(), ncName );
        kiNet->SetNetClass( netSettings->GetNetClassByName( ncName ) );
    }

    wxLogTrace( traceAllegroBuilder, "Applied %zu physical constraint sets", constraintSets.size() );
}


void BOARD_BUILDER::applyNetConstraints()
{
    wxLogTrace( traceAllegroBuilder, "Applying per-net trace width constraints" );

    BOARD_DESIGN_SETTINGS& bds = m_board.GetDesignSettings();
    std::shared_ptr<NET_SETTINGS> netSettings = bds.m_NetSettings;

    // Group nets by their minimum trace width to create netclasses.
    // Allegro stores per-net min/max trace width in FIELD blocks attached to each NET.
    std::map<int, std::vector<uint32_t>> widthToNetKeys;

    TYPED_LL_WALKER<BLK_0x1B_NET> widthNetWalker{ m_brdDb.m_Header->m_LL_0x1B_Nets, m_brdDb };

    for( const BLK_0x1B_NET& netBlk : widthNetWalker )
    {
        std::optional<int> minWidth =
                GetFirstFieldOfTypeInt( m_brdDb, netBlk.m_FieldPtr, netBlk.m_Key, FIELD_KEYS::MIN_LINE_WIDTH );

        if( !minWidth.has_value() || minWidth.value() <= 0 )
            continue;

        int widthNm = scale( minWidth.value() );
        widthToNetKeys[widthNm].push_back( netBlk.m_Key );
    }

    if( widthToNetKeys.empty() )
    {
        wxLogTrace( traceAllegroBuilder, "No per-net trace width constraints found" );
        return;
    }

    for( const auto& [widthNm, netKeys] : widthToNetKeys )
    {
        int widthMils = ( widthNm + 12700 ) / 25400;
        wxString ncName = wxString::Format( wxS( "W%dmil" ), widthMils );

        if( netSettings->HasNetclass( ncName ) )
            continue;

        std::shared_ptr<NETCLASS> nc = std::make_shared<NETCLASS>( ncName );
        nc->SetTrackWidth( widthNm );
        netSettings->SetNetclass( ncName, nc );

        for( uint32_t netKey : netKeys )
        {
            auto it = m_netCache.find( netKey );

            if( it == m_netCache.end() )
                continue;

            NETINFO_ITEM* kiNet = it->second;
            netSettings->SetNetclassPatternAssignment( kiNet->GetNetname(), ncName );
            kiNet->SetNetClass( nc );
        }

        wxLogTrace( traceAllegroBuilder, "Created netclass '%s' (track width %d nm) with %zu nets",
                    ncName, widthNm, netKeys.size() );
    }

    wxLogTrace( traceAllegroBuilder, "Applied trace width constraints from %zu unique width groups",
                widthToNetKeys.size() );
}


const BLK_0x2C_TABLE* BOARD_BUILDER::resolveMatchGroupTable( const BLK_0x1B_NET& aNet ) const
{
    if( aNet.m_MatchGroupPtr == 0 )
        return nullptr;

    const BLOCK_BASE* block = m_brdDb.GetObjectByKey( aNet.m_MatchGroupPtr );

    if( !block )
        return nullptr;

    uint32_t tableKey = 0;

    if( block->GetBlockType() == 0x26 )
    {
        // V172+ path: NET -> 0x26 -> m_GroupPtr -> 0x2C TABLE
        const auto& x26 = BlockDataAs<BLK_0x26_MATCH_GROUP>( *block );
        tableKey = x26.m_GroupPtr;

        // Some boards have chained 0x26 blocks (m_GroupPtr -> another 0x26 -> 0x2C)
        if( tableKey != 0 )
        {
            const BLOCK_BASE* next = m_brdDb.GetObjectByKey( tableKey );

            if( next && next->GetBlockType() == 0x26 )
            {
                const auto& x26b = BlockDataAs<BLK_0x26_MATCH_GROUP>( *next );
                tableKey = x26b.m_GroupPtr;
            }
        }
    }
    else if( block->GetBlockType() == 0x2C )
    {
        // Pre-V172 path: NET -> 0x2C TABLE directly
        tableKey = aNet.m_MatchGroupPtr;
    }
    else
    {
        return nullptr;
    }

    if( tableKey == 0 )
        return nullptr;

    // Verify the target is actually a 0x2C TABLE before calling expectBlockByKey to
    // avoid noisy warnings on boards with unexpected pointer chain configurations.
    const BLOCK_BASE* tableBlock = m_brdDb.GetObjectByKey( tableKey );

    if( !tableBlock || tableBlock->GetBlockType() != 0x2C )
        return nullptr;

    return expectBlockByKey<BLK_0x2C_TABLE>( tableKey );
}


wxString BOARD_BUILDER::resolveMatchGroupName( const BLK_0x1B_NET& aNet ) const
{
    const BLK_0x2C_TABLE* tbl = resolveMatchGroupTable( aNet );

    if( !tbl || tbl->m_StringPtr == 0 )
        return wxEmptyString;

    const wxString& name = m_brdDb.GetString( tbl->m_StringPtr );

    wxLogTrace( traceAllegroBuilder, "Resolving match group name for NET '%s': found table at key %#010x, subtype %#x, name '%s'",
                m_brdDb.GetString( aNet.m_NetName ), tbl->m_Key, tbl->m_SubType, name );

    // A group made from a schematic path keeps Cadence's \name\ wrapper, which is not part of the name
    return DecodeEscapedIdentifiers( name );
}


void BOARD_BUILDER::applyMatchGroups()
{
    wxLogTrace( traceAllegroBuilder, "Applying match group / differential pair assignments" );

    BOARD_DESIGN_SETTINGS& bds = m_board.GetDesignSettings();
    std::shared_ptr<NET_SETTINGS> netSettings = bds.m_NetSettings;

    // Group NET keys by their match group name
    std::map<wxString, std::vector<uint32_t>> groupToNetKeys;

    TYPED_LL_WALKER<BLK_0x1B_NET> netWalker{ m_brdDb.m_Header->m_LL_0x1B_Nets, m_brdDb };

    for( const BLK_0x1B_NET& netBlk : netWalker )
    {
        wxString groupName = resolveMatchGroupName( netBlk );

        if( groupName.empty() )
            continue;

        groupToNetKeys[groupName].push_back( netBlk.m_Key );
    }

    if( groupToNetKeys.empty() )
    {
        wxLogTrace( traceAllegroBuilder, "No match groups found" );
        return;
    }

    int dpCount = 0;
    int mgCount = 0;

    for( const auto& [groupName, netKeys] : groupToNetKeys )
    {
        // A diff pair has exactly 2 nets. We don't check P/N naming because Allegro doesn't
        // require any naming convention for paired nets.
        bool isDiffPair = ( netKeys.size() == 2 );
        wxString ncPrefix = isDiffPair ? wxS( "DP_" ) : wxS( "MG_" );
        wxString ncName = ncPrefix + groupName;

        if( netSettings->HasNetclass( ncName ) )
            continue;

        std::shared_ptr<NETCLASS> nc = std::make_shared<NETCLASS>( ncName );

        // Inherit constraint set values from the first net's current netclass so that
        // clearance and track width from the underlying constraint set are not lost.
        for( uint32_t netKey : netKeys )
        {
            auto it = m_netCache.find( netKey );

            if( it == m_netCache.end() )
                continue;

            NETCLASS* existing = it->second->GetNetClass();

            if( existing && existing->GetName() != NETCLASS::Default )
            {
                if( existing->HasClearance() )
                    nc->SetClearance( existing->GetClearance() );

                if( existing->HasTrackWidth() )
                    nc->SetTrackWidth( existing->GetTrackWidth() );

                if( existing->HasDiffPairGap() )
                    nc->SetDiffPairGap( existing->GetDiffPairGap() );

                if( existing->HasDiffPairWidth() )
                    nc->SetDiffPairWidth( existing->GetDiffPairWidth() );

                break;
            }
        }

        netSettings->SetNetclass( ncName, nc );

        for( uint32_t netKey : netKeys )
        {
            auto it = m_netCache.find( netKey );

            if( it == m_netCache.end() )
                continue;

            NETINFO_ITEM* kiNet = it->second;
            netSettings->SetNetclassPatternAssignment( kiNet->GetNetname(), ncName );
            kiNet->SetNetClass( nc );
        }

        if( isDiffPair )
            dpCount++;
        else
            mgCount++;

        wxLogTrace( traceAllegroBuilder, "%s group '%s' -> netclass '%s' with %zu nets",
                    isDiffPair ? wxS( "Diff pair" ) : wxS( "Match" ),
                    groupName, ncName, netKeys.size() );
    }

    wxLogTrace( traceAllegroBuilder,
                "Applied match groups: %d diff pairs, %d match groups (%zu total groups)",
                dpCount, mgCount, groupToNetKeys.size() );
}


/**
 * Look through some lists for a list of layers used.
 *
 * This isn't yet exhaustive, not sure if it needs to be. We could scan every single
 * block if we wanted, but that would be a lot of blocks without layers. So walking
 * lists seems more efficient.
 *
 * The primary goal is to look for colliding layers like OUTLINE/DESIGN_OUTLINE
 * so that we can remap one of them to something else.
 *
 * We could also use this to find all the used layers and present them in the
 * mapping dialog rather than auto-creating them layer during buildout.
 */
static std::unordered_set<LAYER_INFO> ScanForLayers( const BRD_DB& aDb )
{
    std::unordered_set<LAYER_INFO> layersFound;

    const auto& addLayer =
            [&]( std::optional<LAYER_INFO>& info )
            {
                if( info.has_value() )
                    layersFound.insert( std::move( info.value() ) );
            };

    const auto& simpleWalker =
            [&]( const FILE_HEADER::LINKED_LIST& aLL )
            {
                LL_WALKER walker{ aLL, aDb };

                for( const BLOCK_BASE* block : walker )
                {
                    std::optional<LAYER_INFO> info = tryLayerFromBlock( *block );
                    addLayer( info );
                }
            };

    simpleWalker( aDb.m_Header->m_LL_Shapes );
    simpleWalker( aDb.m_Header->m_LL_0x24_0x28 );
    simpleWalker( aDb.m_Header->m_LL_0x14 );

    return layersFound;
}


void BOARD_BUILDER::setupLayers()
{
    wxLogTrace( traceAllegroBuilder, "Setting up layer mapping from Allegro to KiCad" );

    for( size_t i = 0; i < m_brdDb.m_Header->m_LayerMap.size(); ++i )
    {
        FILE_HEADER::LAYER_MAP_ENTRY& layerMapEntry = m_brdDb.m_Header->m_LayerMap[i];

        const uint8_t  classNum = static_cast<uint8_t>( i );
        const uint32_t x2aKey = layerMapEntry.m_LayerList0x2A;

        // Skip empty layer map entries
        if( x2aKey == 0 )
            continue;

        const BLK_0x2A_LAYER_LIST* layerList = expectBlockByKey<BLK_0x2A_LAYER_LIST>( x2aKey );

        // Probably an error
        if( !layerList )
            continue;

        m_layerMapper->ProcessLayerList( classNum, *layerList );
    }

    std::unordered_set<LAYER_INFO> layersFound = ScanForLayers( m_brdDb );

    wxLogTrace( traceAllegroBuilder, "Scanned %zu layers", layersFound.size() );

    for( const LAYER_INFO& info : layersFound )
    {
        wxLogTrace( traceAllegroBuilder, " - %#02x:%#02x (%s)", info.m_Class, info.m_Subclass,
                    layerInfoDisplayName( info ) );
    }

    // The outline is sometimes on OUTLINE and sometimes on DESIGN_OUTLINE, and sometimes
    // on both. In the first two cases, whichever it is goes to Edge.Cuts, but in the both case,
    // we send one to a User layer
    const LAYER_INFO outlineInfo{ LAYER_INFO::CLASS::BOARD_GEOMETRY, LAYER_INFO::SUBCLASS::BGEOM_OUTLINE };
    const LAYER_INFO designOutlineInfo{ LAYER_INFO::CLASS::BOARD_GEOMETRY, LAYER_INFO::SUBCLASS::BGEOM_DESIGN_OUTLINE };

    if( layersFound.count( outlineInfo ) && layersFound.count( designOutlineInfo ) )
    {
        // Both layers found, remap DESIGN_OUTLINE to a user layer
        wxLogTrace( traceAllegroBuilder,
                    "Both OUTLINE and DESIGN_OUTLINE layers found, remapping DESIGN_OUTLINE to a user layer" );
        m_layerMapper->MapCustomLayer( designOutlineInfo, layerInfoDisplayName( designOutlineInfo ) );
    }

    m_layerMapper->FinalizeLayers();
}


const BLK_0x36_DEF_TABLE::FontDef_X08* BOARD_BUILDER::getFontDef( unsigned aIndex ) const
{
    if( aIndex == 0 || aIndex > m_fontDefList.size() )
    {
        m_reporter.Report( wxString::Format( "Font def index %u requested, have %zu entries",
                                             aIndex,
                                             m_fontDefList.size() ),
                           RPT_SEVERITY_WARNING );
        return nullptr;
    }

    // The index appears to be 1-indexed (maybe 0 means something special?)
    aIndex -= 1;

    return m_fontDefList[aIndex];
}


std::unique_ptr<PCB_SHAPE> BOARD_BUILDER::buildLineSegment( const BLK_0x15_16_17_SEGMENT& aSegment,
                                                            const LAYER_INFO& aLayerInfo, PCB_LAYER_ID aLayer,
                                                            BOARD_ITEM_CONTAINER& aParent )
{
    VECTOR2I  start = scale( { aSegment.m_StartX, aSegment.m_StartY } );
    VECTOR2I  end = scale( { aSegment.m_EndX, aSegment.m_EndY } );

    if( !m_layerMapper->IsLayerMapped( aLayer ) )
    {
        wxLogTrace( traceAllegroBuilder, "Unmapped Seg: %#04x %#04x %s, %s", aLayerInfo.m_Class, aLayerInfo.m_Subclass,
                    start.Format(), end.Format() );
    }

    std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent, SHAPE_T::SEGMENT );
    shape->SetLayer( aLayer );
    shape->SetStart( start );
    shape->SetEnd( end );
    shape->SetWidth( shapeWidth( aSegment.m_Width, aLayer ) );

    return shape;
}


std::unique_ptr<PCB_SHAPE> BOARD_BUILDER::buildArc( const BLK_0x01_ARC& aArc, const LAYER_INFO& aLayerInfo,
                                                    PCB_LAYER_ID aLayer, BOARD_ITEM_CONTAINER& aParent )
{
    VECTOR2I start{ aArc.m_StartX, aArc.m_StartY };
    VECTOR2I end{ aArc.m_EndX, aArc.m_EndY };

    std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent, SHAPE_T::ARC );

    shape->SetLayer( aLayer );

    if( !m_layerMapper->IsLayerMapped( aLayer ) )
    {
        wxLogTrace( traceAllegroBuilder, "Unmapped Arc: %#04x %#04x %s, %s", aLayerInfo.m_Class, aLayerInfo.m_Subclass,
                    start.Format(), end.Format() );
    }

    start = scale( start );
    end = scale( end );

    VECTOR2I c = scale( KiROUND( VECTOR2D{ aArc.m_CenterX, aArc.m_CenterY } ) );

    int radius = scale( KiROUND( aArc.m_Radius ) );

    bool clockwise = ( aArc.m_SubType & 0x40 ) != 0;

    shape->SetWidth( shapeWidth( aArc.m_Width, aLayer ) );

    if( start == end )
    {
        shape->SetShape( SHAPE_T::CIRCLE );
        shape->SetCenter( c );
        shape->SetRadius( radius );
    }
    else
    {
        shape->SetShape( SHAPE_T::ARC );
        EDA_ANGLE startangle( start - c );
        EDA_ANGLE endangle( end - c );

        startangle.Normalize();
        endangle.Normalize();

        EDA_ANGLE angle = endangle - startangle;

        if( clockwise && angle < ANGLE_0 )
            angle += ANGLE_360;
        if( !clockwise && angle > ANGLE_0 )
            angle -= ANGLE_360;

        if( start == end )
            angle = -ANGLE_360;

        VECTOR2I mid = start;
        RotatePoint( mid, c, -angle / 2.0 );

        // A near-straight arc has a centre outside the coordinate range, so it cannot be transformed.
        // The centre is measured before the arc is built since building it already rotates by it.
        const double centreDistance =
                ( CalcArcCenter( VECTOR2D( start ), VECTOR2D( mid ), VECTOR2D( end ) ) - VECTOR2D( start ) )
                        .EuclideanNorm();

        if( !std::isfinite( centreDistance ) || centreDistance > std::numeric_limits<int>::max() / 4 )
        {
            shape->SetShape( SHAPE_T::SEGMENT );
            shape->SetStart( start );
            shape->SetEnd( end );
        }
        else
        {
            shape->SetArcGeometry( start, mid, end );
        }
    }

    return shape;
}


std::unique_ptr<PCB_TEXT> BOARD_BUILDER::buildPcbText( const BLK_0x30_STR_WRAPPER& aStrWrapper,
                                                       BOARD_ITEM_CONTAINER&       aParent )
{
    std::unique_ptr<PCB_TEXT> text = std::make_unique<PCB_TEXT>( &aParent );

    PCB_LAYER_ID layer = getLayer( aStrWrapper.m_Layer );
    text->SetLayer( layer );

    const BLK_0x31_SGRAPHIC* strGraphic = expectBlockByKey<BLK_0x31_SGRAPHIC>( aStrWrapper.m_StrGraphicPtr );

    if( !strGraphic )
    {
        m_reporter.Report( wxString::Format( "Failed to find string graphic (0x31) with key %#010x "
                                             "in string wrapper (0x30) with key %#010x",
                                             aStrWrapper.m_StrGraphicPtr, aStrWrapper.m_Key ),
                           RPT_SEVERITY_WARNING );
        return nullptr;
    }

    const BLK_0x30_STR_WRAPPER::TEXT_PROPERTIES* props = nullptr;

    if( aStrWrapper.m_Font.has_value() )
        props = &aStrWrapper.m_Font.value();

    if( !props && aStrWrapper.m_Font16x.has_value() )
        props = &aStrWrapper.m_Font16x.value();

    if( !props )
    {
        m_reporter.Report( wxString::Format( "Expected one of the font properties fields in 0x30 object (key %#010x) "
                                             "to be set.",
                                             aStrWrapper.m_Key ),
                           RPT_SEVERITY_WARNING );
        return nullptr;
    }

    const BLK_0x36_DEF_TABLE::FontDef_X08* fontDef = getFontDef( props->m_Key );

    if( !fontDef )
        return nullptr;

    text->SetText( strGraphic->m_Value );
    text->SetTextWidth( scale( fontDef->m_CharWidth ) );
    text->SetTextHeight( scale( fontDef->m_CharHeight ) );

    if( fontDef->m_StrokeWidth > 0 )
        text->SetTextThickness( scale( fontDef->m_StrokeWidth ) );
    else
        text->SetTextThickness( GetPenSizeForNormal( scale( fontDef->m_CharHeight ) ) );

    const EDA_ANGLE textAngle = fromMillidegrees( aStrWrapper.m_Rotation );
    text->SetTextAngle( textAngle );

    VECTOR2I textPos = scale( VECTOR2I{ aStrWrapper.m_CoordsX, aStrWrapper.m_CoordsY } );

    // KiCad's stroke font has a different baseline than Allegro's, so apply a vertical offset to compensate.
    // The exact offset is a bit of guesswork based on visually matching Allegro and KiCad text, but the
    // stoke font itself isn't the same anyway, so we can't be 100% here.
    VECTOR2I textFontOffset = VECTOR2I{ 0, -( scale( fontDef->m_CharHeight ) * 45 ) / 100 };
    RotatePoint( textFontOffset, textAngle );
    text->SetPosition( textPos + textFontOffset );

    if( props->m_Reversal == BLK_0x30_STR_WRAPPER::TEXT_REVERSAL::REVERSED
        || props->m_Reversal == BLK_0x30_STR_WRAPPER::TEXT_REVERSAL::REVERSED_3 )
    {
        text->SetMirrored( true );
    }

    switch( props->m_Alignment )
    {
    case BLK_0x30_STR_WRAPPER::TEXT_ALIGNMENT::LEFT:
        text->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        break;
    case BLK_0x30_STR_WRAPPER::TEXT_ALIGNMENT::CENTER:
        text->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
        break;
    case BLK_0x30_STR_WRAPPER::TEXT_ALIGNMENT::RIGHT:
        text->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
        break;
    default:
        break;
    }

    return text;
}


std::vector<std::unique_ptr<BOARD_ITEM>> BOARD_BUILDER::buildDrillMarker( const BLK_0x0C_PIN_DEF& aPinDef,
                                                                          BOARD_ITEM_CONTAINER&   aParent )
{
    using MS = BLK_0x0C_PIN_DEF::MARKER_SHAPE;
    std::vector<std::unique_ptr<PCB_SHAPE>> shapes;

    const uint8_t markerShape = aPinDef.m_Shape;

    PCB_LAYER_ID   layer = getLayer( aPinDef.m_Layer );
    const VECTOR2I center = scale( VECTOR2I{ aPinDef.m_Coords[0], aPinDef.m_Coords[1] } );
    const VECTOR2I size = scaleSize( VECTOR2I{ aPinDef.m_Size[0], aPinDef.m_Size[1] } );

    const auto addLine =
            [&]( const SEG& aSeg )
            {
                std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent, SHAPE_T::SEGMENT );
                shape->SetStart( aSeg.A );
                shape->SetEnd( aSeg.B );
                shapes.push_back( std::move( shape ) );
            };

    const auto addPolyPts =
            [&]( const std::vector<VECTOR2I>& aPts )
            {
                std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent, SHAPE_T::POLY );
                shape->SetPolyPoints( aPts );
                shapes.push_back( std::move( shape ) );
            };

    switch( markerShape )
    {
    case MS::CIRCLE:
    {
        std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent, SHAPE_T::CIRCLE );
        shape->SetCenter( center );
        shape->SetRadius( size.x / 2 );
        shapes.push_back( std::move( shape ) );
        break;
    }
    case MS::SQUARE:
    case MS::RECTANGLE:
    {
        std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent, SHAPE_T::RECTANGLE );
        shape->SetStart( center - size / 2 );
        shape->SetEnd( center + size / 2 );
        shapes.push_back( std::move( shape ) );
        break;
    }
    case MS::CROSS:
    {
        std::unique_ptr<PCB_SHAPE> shape;

        std::vector<SEG> segs = KIGEOM::MakeCrossSegments( center, size, ANGLE_0 );

        for( const SEG& seg : segs )
            addLine( seg );

        break;
    }
    case MS::OBLONG_X:
    case MS::OBLONG_Y:
    {
        std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent, SHAPE_T::RECTANGLE );
        shape->SetStart( center - size / 2 );
        shape->SetEnd( center + size / 2 );

        int minSize = std::min( size.x, size.y );
        shape->SetCornerRadius( minSize / 2 );
        shapes.push_back( std::move( shape ) );
        break;
    }
    case MS::TRIANGLE:
    {
        // This triangle is point-up
        // Size follows fabmaster - the circumscribed circle of the triangle
        std::vector<VECTOR2I> pts = KIGEOM::MakeRegularPolygonPoints( center, 3, size.x / 2, true, ANGLE_90 );
        addPolyPts( pts );
        break;
    }
    case MS::DIAMOND:
    {
        std::vector<VECTOR2I> pts = KIGEOM::MakeRegularPolygonPoints( center, 4, size.x / 2, true, ANGLE_90 );
        addPolyPts( pts );
        break;
    }
    case MS::PENTAGON:
    {
        // Not 100% sure which way this should point
        std::vector<VECTOR2I> pts = KIGEOM::MakeRegularPolygonPoints( center, 5, size.x / 2, true, ANGLE_90 );
        addPolyPts( pts );
        break;
    }
    case MS::HEXAGON_X:
    case MS::HEXAGON_Y:
    {
        EDA_ANGLE             startAngle = ( markerShape == MS::HEXAGON_X ) ? ANGLE_0 : ANGLE_90;
        std::vector<VECTOR2I> pts = KIGEOM::MakeRegularPolygonPoints( center, 6, size.x / 2, true, startAngle );
        addPolyPts( pts );
        break;
    }
    case MS::OCTAGON:
    {
        EDA_ANGLE startAngle = FULL_CIRCLE / 16; // Start at 22.5 degrees to align flat sides with axes
        // Octagons are measured across flats
        std::vector<VECTOR2I> pts = KIGEOM::MakeRegularPolygonPoints( center, 8, size.x / 2, false, startAngle );
        addPolyPts( pts );
        break;
    }
    default:
        wxLogTrace( traceAllegroBuilder, "Unsupported drill marker shape type %#04x for pin definition with key %#010x",
                    markerShape, aPinDef.m_Key );
        break;
    }

    std::vector<std::unique_ptr<BOARD_ITEM>> items;

    for( std::unique_ptr<PCB_SHAPE>& shape : shapes )
    {
        shape->SetLayer( layer );
        shape->SetWidth( 0 );

        items.push_back( std::move( shape ) );
    }

    return items;
}


std::vector<std::unique_ptr<BOARD_ITEM>> BOARD_BUILDER::buildGraphicItems( const BLOCK_BASE&     aBlock,
                                                                           BOARD_ITEM_CONTAINER& aParent )
{
    std::vector<std::unique_ptr<BOARD_ITEM>> newItems;

    switch( aBlock.GetBlockType() )
    {
    case 0x0c:
    {
        const auto& pinDef = BlockDataAs<BLK_0x0C_PIN_DEF>( aBlock );
        newItems = buildDrillMarker( pinDef, aParent );
        break;
    }
    case 0x0e:
    {
        const auto& rect = BlockDataAs<BLK_0x0E_RECT>( aBlock );

        std::unique_ptr<PCB_SHAPE> shape = buildRect( rect, aParent );
        if( shape )
            newItems.push_back( std::move( shape ) );
        break;
    }
    case 0x14:
    {
        const auto& graphicContainer = BlockDataAs<BLK_0x14_GRAPHIC>( aBlock );

        std::vector<std::unique_ptr<PCB_SHAPE>> shapes = buildShapes( graphicContainer, aParent );

        for( std::unique_ptr<PCB_SHAPE>& shape : shapes )
            newItems.push_back( std::move( shape ) );

        break;
    }
    case 0x24:
    {
        const auto& rect = BlockDataAs<BLK_0x24_RECT>( aBlock );

        std::unique_ptr<PCB_SHAPE> shape = buildRect( rect, aParent );

        if( shape )
            newItems.push_back( std::move( shape ) );

        break;
    }
    case 0x28:
    {
        const auto&                             shapeData = BlockDataAs<BLK_0x28_SHAPE>( aBlock );
        std::vector<std::unique_ptr<PCB_SHAPE>> shapes = buildShape( shapeData, aParent );

        for( std::unique_ptr<PCB_SHAPE>& shape : shapes )
            newItems.push_back( std::move( shape ) );

        break;
    }
    case 0x30:
    {
        const auto& strWrapper = BlockDataAs<BLK_0x30_STR_WRAPPER>( aBlock );

        std::unique_ptr<BOARD_ITEM> newItem = buildPcbText( strWrapper, aParent );

        if( newItem )
            newItems.push_back( std::move( newItem ) );

        break;
    }
    default:
        wxLogTrace( traceAllegroBuilder, "    Unhandled block type for buildItems: %#04x", aBlock.GetBlockType() );
        break;
    }

    return newItems;
};


PCB_LAYER_ID BOARD_BUILDER::getLayer( const LAYER_INFO& aLayerInfo ) const
{
    return m_layerMapper->GetLayer( aLayerInfo );
}


// Only PCB_SHAPE carries a net among the types the filter handles, so no dynamic_cast on a path
// that runs once per graphic
static int graphicNetCode( const BOARD_ITEM& aItem )
{
    if( aItem.Type() == PCB_SHAPE_T )
        return static_cast<const PCB_SHAPE&>( aItem ).GetNetCode();

    return NETINFO_LIST::UNCONNECTED;
}


size_t BOARD_BUILDER::GRAPHIC_KEY_HASH::operator()( const BOARD_ITEM* aItem ) const
{
    size_t seed = 0;
    hash_combine( seed, (int) aItem->Type(), (int) aItem->GetLayer(), graphicNetCode( *aItem ) );

    if( aItem->Type() == PCB_SHAPE_T )
    {
        const PCB_SHAPE* shape = static_cast<const PCB_SHAPE*>( aItem );

        hash_combine( seed, (int) shape->GetShape(), shape->GetStart().x, shape->GetStart().y,
                      shape->GetEnd().x, shape->GetEnd().y, shape->GetWidth() );
    }
    else if( aItem->Type() == PCB_TEXT_T )
    {
        const PCB_TEXT* text = static_cast<const PCB_TEXT*>( aItem );

        hash_combine( seed, text->GetPosition().x, text->GetPosition().y, text->GetText().ToStdString() );
    }

    return seed;
}


bool BOARD_BUILDER::GRAPHIC_KEY_EQ::operator()( const BOARD_ITEM* aFirst, const BOARD_ITEM* aSecond ) const
{
    if( aFirst->Type() != aSecond->Type()
        || aFirst->GetLayer() != aSecond->GetLayer()
        || graphicNetCode( *aFirst ) != graphicNetCode( *aSecond ) )
    {
        return false;
    }

    if( aFirst->Type() == PCB_SHAPE_T )
        return static_cast<const PCB_SHAPE*>( aFirst )->Compare( static_cast<const PCB_SHAPE*>( aSecond ) ) == 0;

    if( aFirst->Type() == PCB_TEXT_T )
        return static_cast<const PCB_TEXT*>( aFirst )->Compare( static_cast<const PCB_TEXT*>( aSecond ) ) == 0;

    return false;
}


bool BOARD_BUILDER::GRAPHIC_DEDUP::IsFirst( const BOARD_ITEM* aItem )
{
    if( aItem->Type() != PCB_SHAPE_T && aItem->Type() != PCB_TEXT_T )
        return true;

    return m_seen.insert( aItem ).second;
}


void BOARD_BUILDER::stampIds( BOARD_ITEM& aItem, uint32_t aKey, uint32_t& aSeq )
{
    // RFC 4122 name-based UUID, naming the item by the block it came from and its position
    // within that block
    aItem.SetUuidDirect( KIID::FromName( "allegro:" + std::to_string( aKey ) + ":" + std::to_string( aSeq++ ) ) );

    // A group's children are board items in their own right, stamped where they are built.
    // Descending into them here would also re-stamp them in the order of the group's
    // pointer-keyed member set, which varies between runs
    if( aItem.Type() == PCB_GROUP_T )
        return;

    aItem.RunOnChildren(
            [&]( BOARD_ITEM* aChild )
            {
                stampIds( *aChild, aKey, aSeq );
            },
            RECURSE_MODE::NO_RECURSE );
}


std::vector<std::unique_ptr<PCB_SHAPE>> BOARD_BUILDER::buildShapes( const BLK_0x14_GRAPHIC&       aGraphic,
                                                                    BOARD_ITEM_CONTAINER& aParent )
{
    std::vector<std::unique_ptr<PCB_SHAPE>> shapes;

    PCB_LAYER_ID layer = getLayer( aGraphic.m_Layer );

    // Within the graphics list, we can get various lines and arcs on PLACE_BOUND_TOP, which
    // aren't actually the courtyard, which is a polygon in the 0x28 list. So, if we see such items,
    // remap them now to a specific other layer
    if( layer == F_CrtYd )
        layer = m_layerMapper->GetPlaceBounds( true );
    else if( layer == B_CrtYd )
        layer = m_layerMapper->GetPlaceBounds( false );

    // Lines of the anti-etch class remove copper on any layer, as lines on a plane layer do. The lines of a
    // footprint are in board coordinates too, so they join the same voids
    const bool isVoidLine = m_layerMapper->IsPlaneLayer( aGraphic.m_Layer )
                            || ( aGraphic.m_Layer.m_Class == LAYER_INFO::CLASS::ANTI_ETCH && IsCopperLayer( layer ) );

    const LL_WALKER segWalker{ aGraphic.m_SegmentPtr, aGraphic.m_Key, m_brdDb };

    for( const BLOCK_BASE* segBlock : segWalker )
    {
        std::unique_ptr<PCB_SHAPE> shape;

        switch( segBlock->GetBlockType() )
        {
        case 0x01:
        {
            const auto& arc = BlockDataAs<BLK_0x01_ARC>( *segBlock );
            shape = buildArc( arc, aGraphic.m_Layer, layer, aParent );
            break;
        }
        case 0x15:
        case 0x16:
        case 0x17:
        {
            const auto& seg = BlockDataAs<BLK_0x15_16_17_SEGMENT>( *segBlock );
            shape = buildLineSegment( seg, aGraphic.m_Layer, layer, aParent );
            break;
        }
        default:
            wxLogTrace( traceAllegroBuilder, "    Unhandled block type in BLK_0x14_GRAPHIC: %#04x",
                        segBlock->GetBlockType() );
            break;
        }

        if( !shape )
            continue;

        // Void lines on a copper layer are kept as clearance and not as copper
        if( isVoidLine )
        {
            shape->TransformShapeToPolygon( m_planeVoids[layer], layer, 0, ARC_HIGH_DEF, ERROR_INSIDE );
            continue;
        }

        shapes.push_back( std::move( shape ) );
    }

    return shapes;
}


bool BOARD_BUILDER::addAntiEtchVoid( const LAYER_INFO& aLayerInfo, const PCB_SHAPE& aShape )
{
    const PCB_LAYER_ID layer = aShape.GetLayer();

    if( aLayerInfo.m_Class != LAYER_INFO::CLASS::ANTI_ETCH || !IsCopperLayer( layer ) )
        return false;

    aShape.TransformShapeToPolygon( m_planeVoids[layer], layer, 0, ARC_HIGH_DEF, ERROR_INSIDE );
    return true;
}


std::unique_ptr<PCB_SHAPE> BOARD_BUILDER::buildRect( const BLK_0x24_RECT& aRect, BOARD_ITEM_CONTAINER& aParent )
{
    std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent );

    PCB_LAYER_ID layer = getLayer( aRect.m_Layer );
    shape->SetLayer( layer );

    shape->SetShape( SHAPE_T::RECTANGLE );

    const VECTOR2I cornerA = scale( VECTOR2I{ aRect.m_Coords[0], aRect.m_Coords[1] } );
    const VECTOR2I cornerB = scale( VECTOR2I{ aRect.m_Coords[2], aRect.m_Coords[3] } );

    shape->SetStart( cornerA );
    shape->SetEnd( cornerB );

    const EDA_ANGLE angle = fromMillidegrees( aRect.m_Rotation );
    shape->Rotate( cornerA, angle );

    shape->SetWidth( shapeWidth( 0, layer ) );

    if( addAntiEtchVoid( aRect.m_Layer, *shape ) )
        return nullptr;

    return shape;
}


std::unique_ptr<PCB_SHAPE> BOARD_BUILDER::buildRect( const BLK_0x0E_RECT& aRect, BOARD_ITEM_CONTAINER& aParent )
{
    std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent );

    PCB_LAYER_ID layer = getLayer( aRect.m_Layer );
    shape->SetLayer( layer );

    shape->SetShape( SHAPE_T::RECTANGLE );

    const VECTOR2I cornerA = scale( VECTOR2I{ aRect.m_Coords[0], aRect.m_Coords[1] } );
    const VECTOR2I cornerB = scale( VECTOR2I{ aRect.m_Coords[2], aRect.m_Coords[3] } );

    shape->SetStart( cornerA );
    shape->SetEnd( cornerB );

    const EDA_ANGLE angle = fromMillidegrees( aRect.m_Rotation );
    shape->Rotate( cornerA, angle );

    // 0x0E is the filled rectangle variant, unless the layer forces an outline.
    const bool isFilled = !layerForcesOutline( aRect.m_Layer, layer );
    shape->SetFilled( isFilled );

    shape->SetWidth( isFilled ? 0 : shapeWidth( 0, layer ) );

    if( addAntiEtchVoid( aRect.m_Layer, *shape ) )
        return nullptr;

    return shape;
}


std::vector<std::unique_ptr<PCB_SHAPE>> BOARD_BUILDER::buildShapeSegments( const BLK_0x28_SHAPE& aShapeData,
                                                                           PCB_LAYER_ID          aLayer,
                                                                           BOARD_ITEM_CONTAINER& aParent )
{
    std::vector<std::unique_ptr<PCB_SHAPE>> shapes;

    const LL_WALKER segWalker{ aShapeData.m_FirstSegmentPtr, aShapeData.m_Key, m_brdDb };

    for( const BLOCK_BASE* segBlock : segWalker )
    {
        std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent );
        shape->SetLayer( aLayer );

        switch( segBlock->GetBlockType() )
        {
        case 0x01:
        {
            const auto& arc = BlockDataAs<BLK_0x01_ARC>( *segBlock );

            shape->SetWidth( shapeWidth( arc.m_Width, aLayer ) );

            VECTOR2I start = scale( { arc.m_StartX, arc.m_StartY } );
            VECTOR2I end = scale( { arc.m_EndX, arc.m_EndY } );
            VECTOR2I c = scale( KiROUND( VECTOR2D{ arc.m_CenterX, arc.m_CenterY } ) );

            int radius = scale( arc.m_Radius );

            if( start == end )
            {
                shape->SetShape( SHAPE_T::CIRCLE );
                shape->SetCenter( c );
                shape->SetRadius( radius );
            }
            else
            {
                shape->SetShape( SHAPE_T::ARC );

                bool clockwise = ( arc.m_SubType & 0x40 ) != 0;

                EDA_ANGLE startangle( start - c );
                EDA_ANGLE endangle( end - c );

                startangle.Normalize();
                endangle.Normalize();

                EDA_ANGLE angle = endangle - startangle;

                if( clockwise && angle < ANGLE_0 )
                    angle += ANGLE_360;

                if( !clockwise && angle > ANGLE_0 )
                    angle -= ANGLE_360;

                VECTOR2I mid = start;
                RotatePoint( mid, c, -angle / 2.0 );

                shape->SetArcGeometry( start, mid, end );
            }
            break;
        }
        case 0x15:
        case 0x16:
        case 0x17:
        {
            const auto& seg = BlockDataAs<BLK_0x15_16_17_SEGMENT>( *segBlock );
            VECTOR2I    start = scale( { seg.m_StartX, seg.m_StartY } );
            VECTOR2I    end = scale( { seg.m_EndX, seg.m_EndY } );

            shape->SetShape( SHAPE_T::SEGMENT );
            shape->SetStart( start );
            shape->SetEnd( end );
            shape->SetWidth( shapeWidth( seg.m_Width, aLayer ) );
            break;
        }
        default:
            wxLogTrace( traceAllegroBuilder, "  Unhandled segment type in outline: %#04x", segBlock->GetBlockType() );
            continue;
        }

        shapes.push_back( std::move( shape ) );
    }

    return shapes;
}


/**
 * Get the outline width of a 0x28 shape.
 *
 * The width is stored on the outline primitives, not on the shape itself. Every chain seen
 * so far is uniform, so the first block is enough.
 */
static uint32_t getShapeOutlineWidth( const BLK_0x28_SHAPE& aShape, const BRD_DB& aBoard )
{
    LL_WALKER segWalker( aShape.m_FirstSegmentPtr, aShape.m_Key, aBoard );

    for( const auto& segBlock : segWalker )
    {
        switch( segBlock->GetBlockType() )
        {
        case 0x01:
            return BlockDataAs<BLK_0x01_ARC>( *segBlock ).m_Width;

        case 0x15:
        case 0x16:
        case 0x17:
            return BlockDataAs<BLK_0x15_16_17_SEGMENT>( *segBlock ).m_Width;

        default:
            return 0;
        }
    }

    return 0;
}


std::vector<std::unique_ptr<PCB_SHAPE>> BOARD_BUILDER::buildShape( const BLK_0x28_SHAPE& aShape,
                                                                   BOARD_ITEM_CONTAINER& aParent )
{
    std::vector<std::unique_ptr<PCB_SHAPE>> shapes;

    const PCB_LAYER_ID layer = getLayer( aShape.m_Layer );

    SHAPE_POLY_SET polySet = shapeToPolySet( aShape );

    if( polySet.OutlineCount() == 0 || polySet.Outline( 0 ).PointCount() < 3 )
    {
        wxLogTrace( traceAllegroBuilder, "Polygon (0x28) with key %#010x does not enclose an area, skipping",
                    aShape.m_Key );
        return shapes;
    }

    const bool filledInAllegro = ( aShape.GetFlags() & BLK_0x28_SHAPE::FLAGS::FILLED ) != 0;

    const bool isFilled = filledInAllegro && !layerForcesOutline( aShape.m_Layer, layer );

    // The width comes from the outline primitives. It is 0 on filled shapes and on some
    // unfilled ones, which then fall back to the layer's default width in KiCad.
    const uint32_t width_unscaled = getShapeOutlineWidth( aShape, m_brdDb );
    int            width_iu = 0;

    if( width_unscaled > 0 || !isFilled )
        width_iu = shapeWidth( width_unscaled, layer );

    std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &aParent );
    shape->SetLayer( layer );
    shape->SetShape( SHAPE_T::POLY );
    shape->SetWidth( width_iu );
    shape->SetPolyShape( polySet );
    shape->SetFilled( isFilled );

    if( !addAntiEtchVoid( aShape.m_Layer, *shape ) )
        shapes.push_back( std::move( shape ) );

    return shapes;
}


const BLK_0x07_COMPONENT_INST* BOARD_BUILDER::getFpInstRef( const BLK_0x2D_FOOTPRINT_INST& aFpInstance ) const
{
    uint32_t refKey = 0x00;

    if( aFpInstance.m_InstRef.has_value() )
        refKey = aFpInstance.m_InstRef.value();

    if( !refKey && aFpInstance.m_InstRef16x.has_value() )
        refKey = aFpInstance.m_InstRef16x.value();

    // This can happen, for example for dimension "symbols".
    if( refKey == 0 )
        return nullptr;

    const BLK_0x07_COMPONENT_INST* blk07 = expectBlockByKey<BLK_0x07_COMPONENT_INST>( refKey );
    return blk07;
}


std::unique_ptr<PADSTACK::COPPER_LAYER_PROPS> BOARD_BUILDER::propsFromComponent( const PADSTACK_COMPONENT& aComp,
                                                                                 const wxString&           aContext )
{
    std::unique_ptr<PADSTACK::COPPER_LAYER_PROPS> props = std::make_unique<PADSTACK::COPPER_LAYER_PROPS>();

    switch( aComp.m_Type )
    {
    case PADSTACK_COMPONENT::TYPE_RECTANGLE:
        props->shape.shape = PAD_SHAPE::RECTANGLE;
        props->shape.size = scaleSize( VECTOR2I{ aComp.m_W, aComp.m_H } );
        props->shape.offset = scale( VECTOR2I{ aComp.m_OffsetX, aComp.m_OffsetY } );
        break;
    case PADSTACK_COMPONENT::TYPE_SQUARE:
        props->shape.shape = PAD_SHAPE::RECTANGLE;
        props->shape.size = scaleSize( VECTOR2I{ aComp.m_W, aComp.m_W } );
        props->shape.offset = scale( VECTOR2I{ aComp.m_OffsetX, aComp.m_OffsetY } );
        break;
    case PADSTACK_COMPONENT::TYPE_CIRCLE:
        props->shape.shape = PAD_SHAPE::CIRCLE;
        props->shape.size = scaleSize( VECTOR2I{ aComp.m_W, aComp.m_H } );
        props->shape.offset = scale( VECTOR2I{ aComp.m_OffsetX, aComp.m_OffsetY } );
        break;
    case PADSTACK_COMPONENT::TYPE_OBLONG_X:
    case PADSTACK_COMPONENT::TYPE_OBLONG_Y:
        props->shape.shape = PAD_SHAPE::OVAL;
        props->shape.size = scaleSize( VECTOR2I{ aComp.m_W, aComp.m_H } );
        props->shape.offset = scale( VECTOR2I{ aComp.m_OffsetX, aComp.m_OffsetY } );
        break;
    case PADSTACK_COMPONENT::TYPE_ROUNDED_RECTANGLE:
    {
        props->shape.shape = PAD_SHAPE::ROUNDRECT;
        props->shape.size = scaleSize( VECTOR2I{ aComp.m_W, aComp.m_H } );
        props->shape.offset = scale( VECTOR2I{ aComp.m_OffsetX, aComp.m_OffsetY } );

        int minDim = std::min( std::abs( aComp.m_W ), std::abs( aComp.m_H ) );

        if( aComp.m_Z1.has_value() && aComp.m_Z1.value() > 0 && minDim > 0 )
            props->shape.round_rect_radius_ratio = aComp.m_Z1.value() / (double) minDim;
        else
            props->shape.round_rect_radius_ratio = 0.25;

        break;
    }
    case PADSTACK_COMPONENT::TYPE_CHAMFERED_RECTANGLE:
    {
        props->shape.shape = PAD_SHAPE::CHAMFERED_RECT;
        props->shape.size = scaleSize( VECTOR2I{ aComp.m_W, aComp.m_H } );
        props->shape.offset = scale( VECTOR2I{ aComp.m_OffsetX, aComp.m_OffsetY } );

        int minDim = std::min( std::abs( aComp.m_W ), std::abs( aComp.m_H ) );

        if( aComp.m_Z1.has_value() && aComp.m_Z1.value() > 0 && minDim > 0 )
            props->shape.chamfered_rect_ratio = aComp.m_Z1.value() / (double) minDim;
        else
            props->shape.chamfered_rect_ratio = 0.25;

        props->shape.chamfered_rect_positions = RECT_CHAMFER_ALL;
        break;
    }
    case PADSTACK_COMPONENT::TYPE_OCTAGON:
    {
        // Approximate octagon as a round rectangle with ~29.3% corner radius
        // (tan(22.5°) ≈ 0.414, half of that as ratio ≈ 0.207, but visually 0.293 is closer)
        props->shape.shape = PAD_SHAPE::CHAMFERED_RECT;
        props->shape.size = scaleSize( VECTOR2I{ aComp.m_W, aComp.m_H } );
        props->shape.offset = scale( VECTOR2I{ aComp.m_OffsetX, aComp.m_OffsetY } );
        props->shape.chamfered_rect_ratio = 1.0 - 1.0 / sqrt( 2.0 );
        props->shape.chamfered_rect_positions = RECT_CHAMFER_ALL;
        break;
    }
    case PADSTACK_COMPONENT::TYPE_SHAPE_SYMBOL:
    {
        // Custom shape defined by a 0x28 polygon. Walk the shape's segments and build
        // a polygon primitive for this pad.
        const BLK_0x28_SHAPE* shapeData = expectBlockByKey<BLK_0x28_SHAPE>( aComp.m_ShapePtr );

        if( !shapeData )
        {
            wxLogTrace( traceAllegroBuilder, wxT( "SHAPE_SYMBOL in %s has no 0x28 shape at %#010x" ), aContext,
                        aComp.m_ShapePtr );
            break;
        }

        SHAPE_LINE_CHAIN outline = buildSegmentChain( shapeData->m_FirstSegmentPtr );

        if( outline.PointCount() >= 3 )
        {
            outline.SetClosed( true );

            // A custom pad ignores the shape offset, so it moves the outline instead
            outline.Move( scale( VECTOR2I{ aComp.m_OffsetX, aComp.m_OffsetY } ) );

            props->shape.shape = PAD_SHAPE::CUSTOM;
            props->shape.anchor_shape = PAD_SHAPE::CIRCLE;

            // Anchor size based on the shape's bounding box center
            BOX2I bbox = outline.BBox();
            int   anchorSize = static_cast<int>( std::min( bbox.GetWidth(), bbox.GetHeight() ) / 4 );

            if( anchorSize < 1 )
                anchorSize = 1;

            props->shape.size = VECTOR2I( anchorSize, anchorSize );

            std::shared_ptr<PCB_SHAPE> poly = std::make_shared<PCB_SHAPE>( nullptr, SHAPE_T::POLY );
            poly->SetPolyShape( SHAPE_POLY_SET( outline ) );
            poly->SetFilled( true );
            poly->SetWidth( 0 );
            props->custom_shapes.push_back( poly );
        }
        else
        {
            wxLogTrace( traceAllegroBuilder, wxT( "SHAPE_SYMBOL in %s produced only %d points" ), aContext,
                        outline.PointCount() );
        }

        break;
    }
    case PADSTACK_COMPONENT::TYPE_PENTAGON:
    {
        props->shape.shape = PAD_SHAPE::CUSTOM;
        props->shape.anchor_shape = PAD_SHAPE::CIRCLE;

        const int w = std::max( aComp.m_W, 300 );
        const int h = std::max( aComp.m_H, 220 );

        SHAPE_LINE_CHAIN outline;
        auto             S = [&]( int x, int y )
        {
            return scale( VECTOR2I{ x, y } );
        };

        // Regular pentagon with flat bottom edge
        outline.Append( S( 0, -h / 2 ) );
        outline.Append( S( w / 2, -h / 6 ) );
        outline.Append( S( w / 3, h / 2 ) );
        outline.Append( S( -w / 3, h / 2 ) );
        outline.Append( S( -w / 2, -h / 6 ) );
        outline.SetClosed( true );
        outline.Move( S( aComp.m_OffsetX, aComp.m_OffsetY ) );

        BOX2I bbox = outline.BBox();
        int   anchorSize = static_cast<int>( std::min( bbox.GetWidth(), bbox.GetHeight() ) / 7 );

        if( anchorSize < 1 )
            anchorSize = 1;

        props->shape.size = VECTOR2I( anchorSize, anchorSize );

        std::shared_ptr<PCB_SHAPE> poly = std::make_shared<PCB_SHAPE>( nullptr, SHAPE_T::POLY );
        poly->SetPolyShape( SHAPE_POLY_SET( outline ) );
        poly->SetFilled( true );
        poly->SetWidth( 0 );
        props->custom_shapes.push_back( poly );
        break;
    }
    default: return nullptr;
    }

    return props;
}


std::vector<std::unique_ptr<BOARD_ITEM>> BOARD_BUILDER::buildPadItems( const BLK_0x1C_PADSTACK& aPadstack,
                                                                       FOOTPRINT& aFp, const wxString& aPadName,
                                                                       int aNetcode, bool aBackSide )
{
    // Not all Allegro PADSTACKS can be represented by a single KiCad pad. For example, the
    // paste and mask layers can have completely independent shapes in Allegro, but in KiCad that
    // would require a separate aperture pad.
    // Also if there are multiple drills, we will need to make a pad for each
    std::vector<std::unique_ptr<BOARD_ITEM>> padItems;

    std::vector<std::unique_ptr<PADSTACK::COPPER_LAYER_PROPS>> copperLayers( aPadstack.GetLayerCount() );

    // Thermal relief gap from antipad/pad size difference on the first layer that has both.
    std::optional<int> thermalGap;

    const wxString& padStackName = m_brdDb.GetString( aPadstack.m_PadStr );

    wxLogTrace( traceAllegroBuilder, wxT( "Building pad '%s' with %u layers" ), padStackName,
                aPadstack.GetLayerCount() );

    // First, gather all the copper layers into a set of shape props, which we can then use to decide on the padstack mode
    for( size_t i = 0; i < aPadstack.GetLayerCount(); ++i )
    {
        const ALLEGRO::PADSTACK_COMPONENT& padComp =
                aPadstack.GetLayerComponent( i, BLK_0x1C_PADSTACK::LAYER_COMP_SLOT::PAD );
        const ALLEGRO::PADSTACK_COMPONENT& antiPadComp =
                aPadstack.GetLayerComponent( i, BLK_0x1C_PADSTACK::LAYER_COMP_SLOT::ANTIPAD );
        const ALLEGRO::PADSTACK_COMPONENT& thermalComp =
                aPadstack.GetLayerComponent( i, BLK_0x1C_PADSTACK::LAYER_COMP_SLOT::THERMAL_RELIEF );

        // If this is zero just skip entirely - I don't think we can usefully make pads with just thermal relief
        // Flag up if that happens.
        if( padComp.m_Type == PADSTACK_COMPONENT::TYPE_NULL)
        {
            if( antiPadComp.m_Type != PADSTACK_COMPONENT::TYPE_NULL )
            {
                m_reporter.Report( wxString::Format( wxT( "Padstack %s: Copper layer %zu has no pad component, but "
                                                          "has antipad" ),
                                                     padStackName,
                                                     i ),
                                   RPT_SEVERITY_WARNING );
            }

            if( thermalComp.m_Type != PADSTACK_COMPONENT::TYPE_NULL )
            {
                m_reporter.Report( wxString::Format( wxT( "Copper layer %zu has no pad component, but has thermal "
                                                          "relief" ),
                                                     i ),
                                   RPT_SEVERITY_WARNING );
            }

            continue;
        }

        std::unique_ptr<PADSTACK::COPPER_LAYER_PROPS>& layerCuProps = copperLayers[i];
        wxLogTrace( traceAllegroBuilder, wxT( "  Adding copper layer %zu with pad type %d" ), i, (int) padComp.m_Type );
        layerCuProps =
                propsFromComponent( padComp, wxString::Format( wxT( "padstack %s layer %zu" ), padStackName, i ) );

        if( !layerCuProps )
        {
            m_reporter.Report( wxString::Format( wxT( "Padstack %s: unhandled copper pad shape type %d on layer %zu" ),
                                                 padStackName, static_cast<int>( padComp.m_Type ), i ),
                               RPT_SEVERITY_WARNING );

            layerCuProps = std::make_unique<PADSTACK::COPPER_LAYER_PROPS>();
        }

        if( thermalComp.m_Type != PADSTACK_COMPONENT::TYPE_NULL && !thermalGap.has_value() )
        {
            // The thermal gap is the clearance between the pad copper and the surrounding zone.
            // We derive it from the antipad-to-pad size difference.
            if( antiPadComp.m_Type != PADSTACK_COMPONENT::TYPE_NULL && padComp.m_W > 0 )
            {
                int gap = scale( ( antiPadComp.m_W - padComp.m_W ) / 2 );

                if( gap > 0 )
                    thermalGap = gap;
            }

            wxLogTrace( traceAllegroBuilder, wxT( "Padstack %s: thermal relief type=%d, gap=%snm" ),
                        padStackName,
                        thermalComp.m_Type,
                        thermalGap.has_value() ? wxString::Format( wxT( "%d" ), thermalGap.value() )
                                               : wxString( wxT( "N/A" ) ) );
        }

        // Antipads size plane voids and are not a routing clearance, so they must not become a pad
        // clearance override. Board-level keepouts use BLK_0x34.
    }

    // We have now constructed a list of copper props. We can determine the PADSTACK mode now and assign the shapes
    PADSTACK padStack( &aFp );

    if( copperLayers.size() == 0 )
    {
        // SMD aperture PAD or something?
    }
    else
    {
        const auto layersEqual =
                [&](size_t aFrom, size_t aTo) -> bool
                {
                    bool eq = true;

                    for( size_t i = aFrom + 1; i < aTo; ++i )
                    {
                        if( !copperLayers[i - 1] || !copperLayers[i] || *copperLayers[i - 1] != *copperLayers[i] )
                        {
                            eq = false;
                            break;
                        }
                    }
                    return eq;
                };

        for(size_t i = 0; i < copperLayers.size(); ++i )
            wxLogTrace( traceAllegroBuilder, wxT( "  Layer %zu: %s" ), i, copperLayers[i] ? "present" : "null" );

        padStack.SetLayerSet( PAD::PTHMask() );

        if( copperLayers.front() && copperLayers.back() && layersEqual( 0, copperLayers.size() ) )
        {
            wxLogTrace( traceAllegroBuilder, wxT( "  Using NORMAL padstack mode (all layers identical)" ) );
            padStack.SetMode( PADSTACK::MODE::NORMAL );
            PADSTACK::COPPER_LAYER_PROPS& layerProps = padStack.CopperLayer( F_Cu );
            layerProps = *copperLayers.front();
        }
        else if( copperLayers.front() && copperLayers.back() && layersEqual( 1, copperLayers.size() - 1 ) )
        {
            wxLogTrace( traceAllegroBuilder, wxT( "  Using FRONT_INNER_BACK padstack mode (inner layers identical)" ) );
            padStack.SetMode( PADSTACK::MODE::FRONT_INNER_BACK );
            padStack.CopperLayer( F_Cu ) = *copperLayers.front();
            padStack.CopperLayer( B_Cu ) = *copperLayers.back();

            // May be B_Cu if layers = 2, but that's OK
            if( copperLayers.size() > 2 && copperLayers[1] )
                padStack.CopperLayer( In1_Cu ) = *copperLayers[1];
        }
        else
        {
            wxLogTrace( traceAllegroBuilder, wxT( "  Using CUSTOM padstack mode (layers differ)" ) );
            padStack.SetMode( PADSTACK::MODE::CUSTOM );

            for( size_t i = 0; i < copperLayers.size(); ++i )
            {
                if( !copperLayers[i] )
                    continue;

                const int    count = static_cast<int>( copperLayers.size() );
                PCB_LAYER_ID layer = nthCopperLayerId( static_cast<int>( i ), count );

                // The flip mirrors around the rounded-up stackup, so start from where it lands on the right layer
                if( aBackSide && count % 2 != 0 )
                    layer = m_board.FlipLayer( nthCopperLayerId( count - 1 - static_cast<int>( i ), count ) );

                padStack.CopperLayer( layer ) = *copperLayers[i];
            }
        }
    }

    // The raw hole dimensions in the padstack W/H frame.
    const auto [holeW, holeH] = aPadstack.GetHoleSize();

    const int drillW = scale( static_cast<int>( holeW ) );
    const int drillH = scale( static_cast<int>( holeH ) );

    const bool isSmd = ( drillW == 0 ) || ( aPadstack.GetLayerCount() == 1 );

    if( isSmd )
    {
        padStack.Drill().size = VECTOR2I( 0, 0 );
    }
    else
    {
        padStack.Drill().size = VECTOR2I( drillW, drillH );

        if( drillW != drillH )
            padStack.Drill().shape = PAD_DRILL_SHAPE::OBLONG;
        else
            padStack.Drill().shape = PAD_DRILL_SHAPE::CIRCLE;
    }

    // A hole with no copper still needs a pad size, and KiCad takes the drill as that size
    if( !isSmd && !aPadstack.IsPlated() )
    {
        for( PCB_LAYER_ID layer : padStack.UniqueLayers() )
        {
            PADSTACK::COPPER_LAYER_PROPS& props = padStack.CopperLayer( layer );

            if( props.shape.size.x <= 0 || props.shape.size.y <= 0 )
            {
                props.shape.shape = drillW == drillH ? PAD_SHAPE::CIRCLE : PAD_SHAPE::OVAL;
                props.shape.size = VECTOR2I( drillW, drillH );
            }
        }
    }

    // A pad with no copper and no hole has no size, which KiCad cannot save
    if( isSmd && std::none_of( copperLayers.begin(), copperLayers.end(),
                               []( const auto& aProps )
                               {
                                   return aProps != nullptr;
                               } ) )
    {
        wxLogTrace( traceAllegroBuilder, wxT( "Padstack %s has no copper and no drill, skipping pad '%s'" ),
                    padStackName, aPadName );
        return padItems;
    }

    std::unique_ptr<PAD> pad = std::make_unique<PAD>( &aFp );
    pad->SetPadstack( padStack );
    pad->SetNumber( aPadName );
    pad->SetNetCode( aNetcode );

    if( isSmd )
    {
        pad->SetAttribute( PAD_ATTRIB::SMD );

        // A one-layer padstack starts on the layer of its pad, the bottom for the far fingers of an edge connector
        const int    etchCount = m_layerMapper->GetEtchLayerCount();
        PCB_LAYER_ID padLayer = F_Cu;

        if( aPadstack.GetLayerCount() == 1 && aPadstack.m_StartLayer < etchCount )
        {
            // The start layer is in board order, and the footprint flip still to come mirrors it
            const int    boardIndex = aBackSide ? etchCount - 1 - aPadstack.m_StartLayer : aPadstack.m_StartLayer;
            PCB_LAYER_ID boardLayer = getLayer( LAYER_INFO{ LAYER_INFO::CLASS::ETCH,
                                                            static_cast<uint8_t>( boardIndex ) } );

            if( IsCopperLayer( boardLayer ) )
                padLayer = aBackSide ? m_board.FlipLayer( boardLayer ) : boardLayer;
        }

        if( padLayer == F_Cu )
            pad->SetLayerSet( PAD::SMDMask() );
        else if( padLayer == B_Cu )
            pad->SetLayerSet( LSET( { B_Cu, B_Paste, B_Mask } ) );
        else
            pad->SetLayerSet( LSET( { padLayer } ) );
    }
    else if( aPadstack.IsPlated() )
    {
        pad->SetAttribute( PAD_ATTRIB::PTH );
        pad->SetLayerSet( PAD::PTHMask() );
    }
    else
    {
        pad->SetAttribute( PAD_ATTRIB::NPTH );
        pad->SetLayerSet( PAD::UnplatedHoleMask() );
    }

    if( thermalGap.has_value() )
    {
        pad->Padstack().ForEachUniqueLayer(
                [&]( PCB_LAYER_ID layer )
                {
                    pad->SetThermalGap( layer, thermalGap.value() );
                } );
    }

    const auto techLayerForSlot =
            [&]( size_t aSlot ) -> PCB_LAYER_ID
            {
                using SLOTS = BLK_0x1C_PADSTACK::SLOTS;

                if( m_brdDb.m_FmtVer < FMT_VER::V_172 )
                {
                    switch( aSlot )
                    {
                    case SLOTS::SOLDERMASK_TOP_V16X: return F_Mask;
                    case SLOTS::SOLDERMASK_BOT_V16X: return B_Mask;
                    case SLOTS::PASTEMASK_TOP_V16X: return F_Paste;
                    case SLOTS::PASTEMASK_BOT_V16X: return B_Paste;
                    default: return UNDEFINED_LAYER;
                    }
                }

                switch( aSlot )
                {
                case SLOTS::SOLDERMASK_TOP_V17X: return F_Mask;
                case SLOTS::SOLDERMASK_BOT_V17X: return B_Mask;
                case SLOTS::PASTEMASK_TOP_V17X: return F_Paste;
                case SLOTS::PASTEMASK_BOT_V17X: return B_Paste;
                default: return UNDEFINED_LAYER;
                }
            };

    std::vector<PAD_UTILS::APERTURE_DEF> apertureDefs;

    // Now, for each technical layer, we collect the aperture Allegro gives. The pad
    // utilities fold in the ones a margin can describe and give back a pad for each of the rest.
    for( size_t i = 0; i < aPadstack.m_NumFixedCompEntries; ++i )
    {
        const ALLEGRO::PADSTACK_COMPONENT& psComp = aPadstack.m_Components[i];
        const PCB_LAYER_ID                 techLayer = techLayerForSlot( i );

        if( techLayer == UNDEFINED_LAYER )
            continue;

        // Knock off known layers that are clearly null
        if( psComp.m_Type == PADSTACK_COMPONENT::TYPE_NULL )
        {
            pad->SetLayerSet( pad->GetLayerSet().reset( techLayer ) );
            continue;
        }

        wxLogTrace( traceAllegroBuilder, wxT( "Fixed padstack slot %zu: type=%d, W=%d, H=%d" ),
                    i, static_cast<int>( psComp.m_Type ), psComp.m_W, psComp.m_H );

        if( !pad->GetLayerSet().Contains( techLayer ) )
            continue;

        std::unique_ptr<PADSTACK::COPPER_LAYER_PROPS> props =
                propsFromComponent( psComp, wxString::Format( wxT( "padstack %s slot %zu" ), padStackName, i ) );

        if( !props )
        {
            // Not really sure how to handle this? Keep the copper shape for now.
            wxLogTrace( traceAllegroBuilder, wxT( "Padstack %s: aperture on %s is not a shape KiCad can draw" ),
                        padStackName, LSET::Name( techLayer ) );
            continue;
        }

        apertureDefs.push_back( { techLayer, std::move( *props ) } );
    }

    // If any standalone apertures were made, add them to the pad items here
    for( std::unique_ptr<PAD>& aperturePad : PAD_UTILS::CombineAperturesIntoPad( *pad, apertureDefs ) )
        padItems.push_back( std::move( aperturePad ) );

    padItems.push_back( std::move( pad ) );

    return padItems;
}


static std::optional<double> modelUnitToMm( const wxString& aUnits )
{
    if( aUnits == wxS( "MM" ) )
        return 1.0;
    else if( aUnits == wxS( "CM" ) )
        return 10.0;
    else if( aUnits == wxS( "MICRONS" ) )
        return 0.001;
    else if( aUnits == wxS( "MILS" ) )
        return 0.0254;
    else if( aUnits == wxS( "INCH" ) )
        return 25.4;

    return std::nullopt;
}


/**
 * Build a KiCad 3D model from the two 3D model property values.
 *
 * @param aFileValue the MODEL_3D_FILE value
 * @param aPlacementValue the MODEL_3D_PLACEMENT value, or nullptr when it is missing
 */
static std::optional<FP_3DMODEL> parse3DModel( const wxString& aFileValue, const wxString* aPlacementValue )
{
    wxString fileName = aFileValue.BeforeFirst( ',' ).Trim( true ).Trim( false );

    if( fileName.IsEmpty() )
        return std::nullopt;

    FP_3DMODEL model;
    model.m_Filename = fileName;

    // A symbol that names a file with no placement puts the model at its origin, unrotated
    if( !aPlacementValue )
        return model;

    wxArrayString tokens = wxSplit( *aPlacementValue, ',', '\0' );

    if( tokens.size() < 7 )
    {
        wxLogTrace( traceAllegroBuilder, "  Ignoring malformed 3D placement '%s'", *aPlacementValue );
        return model;
    }

    const std::optional<double> toMm = modelUnitToMm( tokens[0].Trim( true ).Trim( false ).Upper() );

    if( !toMm.has_value() )
    {
        wxLogTrace( traceAllegroBuilder, "  Unknown 3D placement units '%s'", tokens[0] );
        return model;
    }

    std::array<double, 6> placement{};

    for( size_t i = 0; i < placement.size(); ++i )
    {
        if( !tokens[i + 1].Trim( true ).Trim( false ).ToCDouble( &placement[i] ) )
        {
            wxLogTrace( traceAllegroBuilder, "  Ignoring malformed 3D placement '%s'", *aPlacementValue );
            return model;
        }
    }

    // Allegro and the KiCad 3D scene share a Z-up, Y-up frame local to the symbol, but KiCad
    // stores the negation of the rotation its renderers apply
    model.m_Offset = VECTOR3D( placement[0] * *toMm, placement[1] * *toMm, placement[2] * *toMm );
    model.m_Rotation = VECTOR3D( -placement[3], -placement[4], -placement[5] );

    return model;
}


/**
 * Look up the 3D model properties in a field chain and build the model from them.
 *
 * Both properties are comma separated, the file name plus cache metadata and the placement
 * in the symbol frame. They are both optional and a symbol can have only the 3D model file.
 *
 * @param aFields the field list to search, which ends at its tail key
 */
static std::optional<FP_3DMODEL> build3DModel( const BRD_DB& aDb, const FILE_HEADER::LINKED_LIST& aFields )
{
    std::optional<FIELD_VALUE> fileField =
            GetFirstFieldOfType( aDb, aFields.m_Head, aFields.m_Tail, FIELD_KEYS::MODEL_3D_FILE );

    const wxString* fileValue = fileField.has_value() ? std::get_if<wxString>( &fileField.value() ) : nullptr;

    if( !fileValue )
        return std::nullopt;

    std::optional<FIELD_VALUE> placementField =
            GetFirstFieldOfType( aDb, aFields.m_Head, aFields.m_Tail, FIELD_KEYS::MODEL_3D_PLACEMENT );

    const wxString* placementValue =
            placementField.has_value() ? std::get_if<wxString>( &placementField.value() ) : nullptr;

    return parse3DModel( *fileValue, placementValue );
}


/**
 * Tracks which Allegro text should own one of KiCad's built-in footprint fields.
 *
 * KiCad has a single REFERENCE and a single VALUE field, but Allegro can carry several texts of
 * either class. Ranking them makes the choice independent of the order the texts appear in, which
 * matters because that order is not meaningful in the file.
 */
struct FIELD_OWNER
{
    uint32_t m_Key = 0;
    int      m_Rank = -1;

    void Consider( uint32_t aKey, int aRank )
    {
        if( aRank > m_Rank )
        {
            m_Key = aKey;
            m_Rank = aRank;
        }
    }
};


/**
 * Offer one 0x30 text as the owner of the REFERENCE or VALUE field.
 *
 * A text on the side the part is presented on beats one on the other side, and either beats any
 * other text of the right class. That last case still wins when it is the only candidate, so a
 * footprint with nothing but an assembly refdes keeps it in the REFERENCE field rather than
 * demoting it to a graphic.
 *
 * @param aBackSide is true when the part is presented on the bottom.
 */
static void considerFieldCandidate( const BLK_0x30_STR_WRAPPER& aStrWrapper, bool aBackSide, FIELD_OWNER& aRefDes,
                                    FIELD_OWNER& aValue )
{
    const uint8_t textClass = aStrWrapper.m_Layer.m_Class;
    const uint8_t subclass = aStrWrapper.m_Layer.m_Subclass;

    if( textClass == LAYER_INFO::CLASS::COMPONENT_VALUE )
    {
        const bool isAssembly =
                ( subclass == LAYER_INFO::SUBCLASS::ASSEMBLY_TOP || subclass == LAYER_INFO::SUBCLASS::ASSEMBLY_BOTTOM );

        const int rank =
                isAssembly ? ( ( subclass == LAYER_INFO::SUBCLASS::ASSEMBLY_BOTTOM ) == aBackSide ? 2 : 1 ) : 0;

        aValue.Consider( aStrWrapper.m_Key, rank );
    }
    else if( textClass == LAYER_INFO::CLASS::REF_DES )
    {
        const bool isSilk = ( subclass == LAYER_INFO::SUBCLASS::SILKSCREEN_TOP
                              || subclass == LAYER_INFO::SUBCLASS::SILKSCREEN_BOTTOM );

        const int rank = isSilk ? ( ( subclass == LAYER_INFO::SUBCLASS::SILKSCREEN_BOTTOM ) == aBackSide ? 2 : 1 ) : 0;

        aRefDes.Consider( aStrWrapper.m_Key, rank );
    }
}


void BOARD_BUILDER::addFootprintText( FOOTPRINT& aFp, GRAPHIC_DEDUP& aGraphics, const BLK_0x30_STR_WRAPPER& aStrWrapper,
                                      uint32_t aRefDesFieldKey, uint32_t aValueFieldKey )
{
    std::unique_ptr<PCB_TEXT> text = buildPcbText( aStrWrapper, aFp );

    if( !text )
        return;

    const uint8_t textClass = aStrWrapper.m_Layer.m_Class;
    const uint8_t textSubclass = aStrWrapper.m_Layer.m_Subclass;

    bool isSilk = ( textSubclass == LAYER_INFO::SUBCLASS::SILKSCREEN_TOP
                    || textSubclass == LAYER_INFO::SUBCLASS::SILKSCREEN_BOTTOM );
    bool isAssembly = ( textSubclass == LAYER_INFO::SUBCLASS::ASSEMBLY_TOP
                        || textSubclass == LAYER_INFO::SUBCLASS::ASSEMBLY_BOTTOM );

    // The caller has already chosen which texts own the built-in fields.
    if( aStrWrapper.m_Key == aRefDesFieldKey )
    {
        // Visible silkscreen refdes updates the built-in REFERENCE field.
        // Unreferenced board-only footprints and '*' template placeholders keep their existing reference.
        PCB_FIELD* const refDes = aFp.GetField( FIELD_T::REFERENCE );
        const wxString   existingRef = aFp.GetReference();

        if( ( aFp.GetAttributes() & FP_BOARD_ONLY ) || text->GetText().Contains( wxS( "*" ) ) )
        {
            *refDes = PCB_FIELD( *text, FIELD_T::REFERENCE );
            refDes->SetText( existingRef );
            refDes->SetTextAngle( text->GetTextAngle() );
            refDes->SetVisible( !existingRef.IsEmpty() );
        }
        else
        {
            // KiCad netlisting requires non-digit + digit annotation.
            if( !text->GetText().IsEmpty() && !wxIsalpha( text->GetText()[0] ) )
                text->SetText( wxString( "UNK" ) + text->GetText() );

            *refDes = PCB_FIELD( *text, FIELD_T::REFERENCE );
            refDes->SetTextAngle( text->GetTextAngle() ); // Set to absolute orientation
        }

        return;
    }

    if( aStrWrapper.m_Key == aValueFieldKey )
    {
        PCB_FIELD* const valField = aFp.GetField( FIELD_T::VALUE );
        *valField = PCB_FIELD( *text, FIELD_T::VALUE );
        return;
    }

    // Everything else becomes derived content: user fields or plain graphics.
    if( textClass == LAYER_INFO::CLASS::REF_DES && ( isSilk || isAssembly ) )
    {
        // Assembly refdes becomes a text item with the magic ${REFERENCE}
        // if it's an un-referenced refdes (e.g. in an unplaced footprint)
        if( text->GetText().Contains( wxS( "*" ) ) )
            text->SetText( wxS( "${REFERENCE}" ) );

        aFp.Add( text.release() );
    }
    else if( textClass == LAYER_INFO::CLASS::COMPONENT_VALUE )
    {
        PCB_FIELD* field = new PCB_FIELD( *text, FIELD_T::USER, wxS( "Component Value" ) );

        // By default, hide the component value field unless it's on the silkscreen
        field->SetVisible( isSilk );

        aFp.Add( field, ADD_MODE::APPEND );
    }
    else if( textClass == LAYER_INFO::CLASS::DEVICE_TYPE )
    {
        PCB_FIELD* field = new PCB_FIELD( *text, FIELD_T::USER, wxS( "Device Type" ) );
        field->SetVisible( !isAssembly );
        aFp.Add( field, ADD_MODE::APPEND );
    }
    else if( textClass == LAYER_INFO::CLASS::TOLERANCE )
    {
        PCB_FIELD* field = new PCB_FIELD( *text, FIELD_T::USER, wxS( "Tolerance" ) );
        field->SetVisible( isSilk );
        aFp.Add( field, ADD_MODE::APPEND );
    }
    else if( textClass == LAYER_INFO::CLASS::USER_PART_NUMBER )
    {
        PCB_FIELD* field = new PCB_FIELD( *text, FIELD_T::USER, wxS( "User Part Number" ) );
        field->SetVisible( isSilk );
        aFp.Add( field, ADD_MODE::APPEND );
    }
    else if( aGraphics.IsFirst( text.get() ) )
    {
        aFp.Add( text.release() );
    }
}


std::unique_ptr<FOOTPRINT> BOARD_BUILDER::buildFootprint( const BLK_0x2D_FOOTPRINT_INST& aFpInstance )
{
    std::unique_ptr<FOOTPRINT> fp = std::make_unique<FOOTPRINT>( &m_board );

    const BLK_0x07_COMPONENT_INST* fpInstData = getFpInstRef( aFpInstance );

    const bool backSide = ( aFpInstance.m_Layer != 0 );

    wxLogTrace( traceAllegroBuilder, "Building footprint from 0x2D block key %#010x", aFpInstance.m_Key );

    wxString refDesStr;
    if( fpInstData )
    {
        refDesStr = m_brdDb.GetString( fpInstData->m_RefDesStrPtr );

        if( refDesStr.IsEmpty() )
        {
            // Does this happen even when there's an 0x07 block?
            m_reporter.Report( wxString::Format( "Empty ref des for 0x2D key %#010x", aFpInstance.m_Key ),
                               RPT_SEVERITY_WARNING );
        }
    }

    // We may update the PCB_FIELD layer if it's specified explicitly (e.g. with font size and so on),
    // but if not, set the refdes at least, but make it invisible
    fp->SetReference( refDesStr );
    fp->GetField( FIELD_T::REFERENCE )->SetVisible( false );

    // Symbols without a reference (dimensions, marks) have no schematic counterpart
    if( refDesStr.IsEmpty() )
        fp->SetAttributes( FP_BOARD_ONLY | FP_EXCLUDE_FROM_BOM | FP_EXCLUDE_FROM_POS_FILES );

    wxLogTrace( traceAllegroBuilder, "  Footprint reference: '%s'", refDesStr );

    const VECTOR2I fpPos = scale( VECTOR2I{ aFpInstance.m_CoordX, aFpInstance.m_CoordY } );
    fp->SetPosition( fpPos );

    // Coincidence filters. Pad geometry is placed before the footprint is flipped and rotated
    // and everything else after, so it is filtered in its own space first and folded into the
    // shared filter once the transform has been applied
    GRAPHIC_DEDUP padDedup;
    GRAPHIC_DEDUP fpGraphics;

    // Find the pads.
    // Pads are in non-flipped local footprint's coordinate system
    TYPED_LL_WALKER<BLK_0x32_PLACED_PAD> padWalker{ aFpInstance.m_FirstPadPtr, aFpInstance.m_Key, m_brdDb,
                                                    MISMATCH_POLICY::THROW, PadGetNextInFootprint };
    for( const BLK_0x32_PLACED_PAD& placedPadInfo : padWalker )
    {
        const BLK_0x04_NET_ASSIGNMENT* netAssignment =
                expectBlockByKey<BLK_0x04_NET_ASSIGNMENT>( placedPadInfo.m_NetPtr );
        const BLK_0x0D_PAD* padInfo = expectBlockByKey<BLK_0x0D_PAD>( placedPadInfo.m_PadPtr );

        if( !padInfo )
            continue;

        const BLK_0x1C_PADSTACK* padStack = expectBlockByKey<BLK_0x1C_PADSTACK>( padInfo->m_PadStack );

        if( !padStack )
            continue;

        int netCode = NETINFO_LIST::UNCONNECTED;

        if( netAssignment )
        {
            auto netIt = m_netCache.find( netAssignment->m_Net );

            if( netIt != m_netCache.end() )
                netCode = netIt->second->GetNetCode();
        }

        // 0x0D coordinates and rotation are in the footprint's local space, so they are set
        // as footprint-relative and KiCad applies the instance transform later
        addPadsFromPadstack( *fp, *padStack, m_brdDb.GetString( padInfo->m_NameStrId ), netCode, backSide,
                             scale( VECTOR2I{ padInfo->m_CoordsX, padInfo->m_CoordsY } ),
                             fromMillidegrees( padInfo->m_Rotation ), &padDedup );
    }

    {
        EDA_ANGLE rotation = fromMillidegrees( aFpInstance.m_Rotation );

        if( backSide )
            fp->Flip( fpPos, FLIP_DIRECTION::LEFT_RIGHT );

        fp->Rotate( fpPos, rotation );
    }

    for( PAD* pad : fp->Pads() )
    {
        if( auto it = m_padSources.find( pad ); it != m_padSources.end() )
            applyPinAntipads( *pad, *it->second, backSide );
    }

    m_padSources.clear();

    // Pad geometry has landed in the same space as everything that follows, so record it and
    // let the graphics coming next be filtered against it too
    for( BOARD_ITEM* placed : fp->GraphicalItems() )
        fpGraphics.IsFirst( placed );

    // Graphics, text, and areas are stored in Allegro as board-absolute geometry
    // on their final layers. Pads were already placed in local footprint space and
    // the footprint Flip/Rotate above put them into board space, so these items
    // can be added as-is.
    TYPED_LL_WALKER<BLK_0x14_GRAPHIC> graphicsWalker{ aFpInstance.m_GraphicPtr, aFpInstance.m_Key, m_brdDb,
                                                      MISMATCH_POLICY::REPORT };
    graphicsWalker.SetMismatchReporter(
            [this]( uint8_t aType, const BLOCK_BASE& )
            {
                m_reporter.Report( wxString::Format( "Unexpected type in graphics list: %#04x", aType ),
                                   RPT_SEVERITY_WARNING );
            } );

    for( const BLK_0x14_GRAPHIC& graphics : graphicsWalker )
    {
        std::vector<std::unique_ptr<PCB_SHAPE>> shapes = buildShapes( graphics, *fp );

        for( std::unique_ptr<PCB_SHAPE>& shape : shapes )
        {
            if( fpGraphics.IsFirst( shape.get() ) )
                fp->Add( shape.release() );
        }
    }

    // KiCad has one "real" REFERENCE and VALUE field per footprint, but Allegro can have
    // several candidates for each. We choose the "best" once to be the "real" field and
    // any remaining candidates are treated as plain graphics.
    FIELD_OWNER refDesOwner;
    FIELD_OWNER valueOwner;

    // Walk the text fields to determine the best REFERENCE and VALUE fields for this footprint
    {
        TYPED_LL_WALKER<BLK_0x30_STR_WRAPPER> fieldWalker{ aFpInstance.m_TextPtr, aFpInstance.m_Key, m_brdDb,
                                                           MISMATCH_POLICY::LOG_TRACE };

        for( const BLK_0x30_STR_WRAPPER& strWrapper : fieldWalker )
            considerFieldCandidate( strWrapper, backSide, refDesOwner, valueOwner );
    }

    TYPED_LL_WALKER<BLK_0x30_STR_WRAPPER> textWalker{ aFpInstance.m_TextPtr, aFpInstance.m_Key, m_brdDb,
                                                      MISMATCH_POLICY::LOG_TRACE };

    for( const BLK_0x30_STR_WRAPPER& strWrapper : textWalker )
        addFootprintText( *fp, fpGraphics, strWrapper, refDesOwner.m_Key, valueOwner.m_Key );

    // Assembly drawing
    LL_WALKER assemblyWalker{ aFpInstance.m_AssemblyPtr, aFpInstance.m_Key, m_brdDb };

    for( const BLOCK_BASE* assemblyBlock : assemblyWalker )
    {
        std::vector<std::unique_ptr<BOARD_ITEM>> shapes = buildGraphicItems( *assemblyBlock, *fp );

        for( std::unique_ptr<BOARD_ITEM>& item : shapes )
        {
            if( fpGraphics.IsFirst( item.get() ) )
                fp->Add( item.release() );
        }
    }

    // Areas (courtyards, etc)
    LL_WALKER areaWalker{ aFpInstance.m_AreasPtr, aFpInstance.m_Key, m_brdDb };

    // Probably don't need this as we can't have filled zone, but it's cheap
    ZONE_FILL_HANDLER zoneFillHandler;

    for( const BLOCK_BASE* areaBlock : areaWalker )
    {
        std::optional<LAYER_INFO> layerInfo = tryLayerFromBlock( *areaBlock );

        if( layerInfo.has_value() && layerIsZone( *layerInfo ) )
        {
            // Zone within a footprint - we can handle keepouts at least
            std::unique_ptr<ZONE> zone = buildZone( *areaBlock, {}, zoneFillHandler, *fp );

            if( zone )
                fp->Add( zone.release() );
        }
        else
        {
            std::vector<std::unique_ptr<BOARD_ITEM>> shapes = buildGraphicItems( *areaBlock, *fp );

            for( std::unique_ptr<BOARD_ITEM>& item : shapes )
            {
                if( fpGraphics.IsFirst( item.get() ) )
                    fp->Add( item.release() );
            }
        }
    }

    // Allegro seems to have no footprint-level mounting style, so derive it from the pads
    // like the Altium importer does
    fp->SetAttributes( fp->GetAttributes() | fp->GetLikelyAttribute() );

    // A net tie part has exactly two pads. Anything larger that stacks nets is more likely a source error
    if( fp->Pads().size() != 2 )
        return fp;

    // Pads of different nets stacked on one point are a net tie, which KiCad only accepts when declared
    std::vector<std::set<wxString>> tieGroups;

    for( PAD* padA : fp->Pads() )
    {
        for( PAD* padB : fp->Pads() )
        {
            if( padA->GetNetCode() <= 0 || padB->GetNetCode() <= 0 || padA->GetNetCode() == padB->GetNetCode()
                || padA->GetPosition() != padB->GetPosition() )
            {
                continue;
            }

            bool overlaps = false;

            for( PCB_LAYER_ID layer : LSET( padA->GetLayerSet() & padB->GetLayerSet() & LSET::AllCuMask() ).Seq() )
            {
                if( padA->GetEffectiveShape( layer )->Collide( padB->GetEffectiveShape( layer ).get() ) )
                {
                    overlaps = true;
                    break;
                }
            }

            if( !overlaps )
                continue;

            std::set<wxString> merged{ padA->GetNumber(), padB->GetNumber() };

            for( auto it = tieGroups.begin(); it != tieGroups.end(); )
            {
                if( it->count( padA->GetNumber() ) || it->count( padB->GetNumber() ) )
                {
                    merged.insert( it->begin(), it->end() );
                    it = tieGroups.erase( it );
                }
                else
                {
                    ++it;
                }
            }

            tieGroups.push_back( std::move( merged ) );
        }
    }

    for( const std::set<wxString>& group : tieGroups )
    {
        wxString numbers;

        for( const wxString& number : group )
        {
            wxString escaped = number;

            escaped.Replace( wxS( "\\" ), wxS( "\\\\" ) );
            escaped.Replace( wxS( "," ), wxS( "\\," ) );

            if( !numbers.IsEmpty() )
                numbers += wxS( "," );

            numbers += escaped;
        }

        fp->AddNetTiePadGroup( numbers );

        m_reporter.Report( wxString::Format( _( "Footprint %s has stacked pads on different nets and is imported as a "
                                                "net tie" ),
                                             refDesStr ),
                           RPT_SEVERITY_WARNING );
    }

    return fp;
}

std::vector<std::unique_ptr<BOARD_ITEM>> BOARD_BUILDER::buildTrack( const BLK_0x05_TRACK& aTrackBlock, int aNetCode )
{
    std::vector<std::unique_ptr<BOARD_ITEM>> items;

    // Anti-etch tracks are thermal relief patterns generated by Allegro.
    // These are handled by pad-level thermal relief properties instead.
    if( aTrackBlock.m_Layer.m_Class == LAYER_INFO::CLASS::ANTI_ETCH )
    {
        wxLogTrace( traceAllegroBuilder, "Skipping ANTI_ETCH track (class=%#04x, subclass=%#04x)",
                    aTrackBlock.m_Layer.m_Class, aTrackBlock.m_Layer.m_Subclass );
        return items;
    }

    const PCB_LAYER_ID layer = getLayer( aTrackBlock.m_Layer );

    LL_WALKER segWalker{ aTrackBlock.m_FirstSegPtr, aTrackBlock.m_Key, m_brdDb };

    for( const BLOCK_BASE* block : segWalker )
    {
        const uint8_t segType = block->GetBlockType();

        switch( segType )
        {
        case 0x15:
        case 0x16:
        case 0x17:
        {
            const BLK_0x15_16_17_SEGMENT& segInfo = BlockDataAs<BLK_0x15_16_17_SEGMENT>( *block );

            VECTOR2I start{ segInfo.m_StartX, segInfo.m_StartY };
            VECTOR2I end{ segInfo.m_EndX, segInfo.m_EndY };
            int      width = static_cast<int>( segInfo.m_Width );

            std::unique_ptr<PCB_TRACK> seg = std::make_unique<PCB_TRACK>( &m_board );

            seg->SetNetCode( aNetCode );
            seg->SetLayer( layer );

            seg->SetStart( scale( start ) );
            seg->SetEnd( scale( end ) );
            seg->SetWidth( scale( width ) );

            items.push_back( std::move( seg ) );
            break;
        }
        case 0x01:
        {
            const BLK_0x01_ARC& arcInfo = BlockDataAs<BLK_0x01_ARC>( *block );

            VECTOR2I start = scale( { arcInfo.m_StartX, arcInfo.m_StartY } );
            VECTOR2I end = scale( { arcInfo.m_EndX, arcInfo.m_EndY } );
            VECTOR2I c = scale( KiROUND( VECTOR2D{ arcInfo.m_CenterX, arcInfo.m_CenterY } ) );
            int      width = scale( static_cast<int>( arcInfo.m_Width ) );

            bool clockwise = ( arcInfo.m_SubType & 0x40 ) != 0;

            EDA_ANGLE startAngle( start - c );
            EDA_ANGLE endAngle( end - c );
            startAngle.Normalize();
            endAngle.Normalize();

            EDA_ANGLE angle = endAngle - startAngle;

            if( clockwise && angle < ANGLE_0 )
                angle += ANGLE_360;

            if( !clockwise && angle > ANGLE_0 )
                angle -= ANGLE_360;

            VECTOR2I mid = start;
            RotatePoint( mid, c, -angle / 2.0 );

            std::unique_ptr<PCB_ARC> arc = std::make_unique<PCB_ARC>( &m_board );

            arc->SetNetCode( aNetCode );
            arc->SetLayer( layer );

            arc->SetStart( start );
            arc->SetMid( mid );
            arc->SetEnd( end );
            arc->SetWidth( width );

            items.push_back( std::move( arc ) );
            break;
        }
        default:
            wxLogTrace( traceAllegroBuilder, "Unhandled segment type in track: %#04x", segType );
            break;
        }
    }
    return items;
}


std::unique_ptr<BOARD_ITEM> BOARD_BUILDER::buildVia( const BLK_0x33_VIA& aViaData, int aNetCode )
{
    VECTOR2I viaPos{ aViaData.m_CoordsX, aViaData.m_CoordsY };

    const BLK_0x1C_PADSTACK* viaPadstack = expectBlockByKey<BLK_0x1C_PADSTACK>( aViaData.m_Padstack );

    if( !viaPadstack )
        return nullptr;

    std::unique_ptr<PCB_VIA> via = std::make_unique<PCB_VIA>( &m_board );
    via->SetPosition( scale( viaPos ) );
    via->SetNetCode( aNetCode );

    // The via size comes from the first copper layer's pad component.
    int viaWidth = 0;

    if( viaPadstack->GetLayerCount() > 0 )
    {
        const ALLEGRO::PADSTACK_COMPONENT& padComp =
                viaPadstack->GetLayerComponent( 0, BLK_0x1C_PADSTACK::LAYER_COMP_SLOT::PAD );

        if( padComp.m_Type != PADSTACK_COMPONENT::TYPE_NULL )
            viaWidth = scale( padComp.m_W );
    }

    const int totalCu = m_layerMapper->GetEtchLayerCount();

    int startLayer = viaPadstack->m_StartLayer;
    int layerCount = viaPadstack->GetLayerCount();
    int endLayer = startLayer + layerCount - 1;

    if( layerCount > 1 && layerCount < totalCu )
    {
        // Set the type before the layer pair: SanitizeLayers() snaps a THROUGH via back to
        // F_Cu/B_Cu and would discard the span. Reaching an outer layer makes it BLIND, else BURIED.
        const bool touchesOuter = ( startLayer == 0 ) || ( endLayer == totalCu - 1 );

        via->SetViaType( touchesOuter ? VIATYPE::BLIND : VIATYPE::BURIED );
        via->SetLayerPair( nthCopperLayerId( startLayer, totalCu ), nthCopperLayerId( endLayer, totalCu ) );
    }
    else
    {
        via->SetViaType( VIATYPE::THROUGH );
        via->SetTopLayer( F_Cu );
        via->SetBottomLayer( B_Cu );
    }

    int viaDrill = scale( static_cast<int>( viaPadstack->GetDrillSize() ) );

    if( viaDrill == 0 )
    {
        viaDrill = viaWidth / 2;
        const wxString& padstackName = m_brdDb.GetString( viaPadstack->m_PadStr );
        wxLogTrace( traceAllegroBuilder, "Via at (%d, %d): no drill in padstack '%s' key %#010x, using fallback %d",
                    aViaData.m_CoordsX, aViaData.m_CoordsY, padstackName, viaPadstack->m_Key, viaDrill );
    }

    if( viaWidth <= 0 )
    {
        const wxString& padstackName = m_brdDb.GetString( viaPadstack->m_PadStr );
        wxLogTrace( traceAllegroBuilder, "Via at (%d, %d) in padstack '%s' key %#010x has no valid pad component, "
                                         "using drill-based fallback (%d * 2)",
                    aViaData.m_CoordsX, aViaData.m_CoordsY, padstackName, viaPadstack->m_Key, viaDrill );
        viaWidth = viaDrill * 2;
    }

    via->SetWidth( F_Cu, viaWidth );
    via->SetDrill( viaDrill );

    for( int i = 1; i < layerCount - 1; ++i )
    {
        const LAYER_INFO layerInfo{ LAYER_INFO::CLASS::ETCH, static_cast<uint8_t>( startLayer + i ) };

        if( !m_layerMapper->IsNegativePlaneLayer( layerInfo ) )
            continue;

        const PADSTACK_COMPONENT& antipad =
                viaPadstack->GetLayerComponent( i, BLK_0x1C_PADSTACK::LAYER_COMP_SLOT::ANTIPAD );
        const int gap = antipadGap( antipad, VECTOR2I( viaDrill, viaDrill ) );

        if( gap <= 0 )
            continue;

        // A negative plane has only the antipad around the hole, with no pad inside it
        via->Padstack().SetUnconnectedLayerMode( UNCONNECTED_LAYER_MODE::REMOVE_EXCEPT_START_AND_END );

        if( const PCB_LAYER_ID layer = getLayer( layerInfo ); via->IsOnLayer( layer ) )
            m_antipads.push_back( { via->GetPosition(), aNetCode, layer, viaDrill / 2, gap } );

        noteRemovedAnnulus( ( viaWidth - viaDrill ) / 2 );
    }

    return via;
}


void BOARD_BUILDER::processNetAssignment( const BLK_0x04_NET_ASSIGNMENT& aAssign, int aNetCode,
                                          std::vector<BOARD_ITEM*>& newItems )
{
    // Walk the 0x05/0x32/... list
    LL_WALKER connWalker{ aAssign.m_ConnItem, aAssign.m_Key, m_brdDb };

    for( const BLOCK_BASE* connItemBlock : connWalker )
    {
        const uint8_t connType = connItemBlock->GetBlockType();

        // One connected item can be multiple KiCad objects, e.g.
        // 0x05 track -> list of segments/arcs
        std::vector<std::unique_ptr<BOARD_ITEM>> newItemList;

        switch( connType )
        {
        // Track
        case 0x05:
        {
            const BLK_0x05_TRACK& trackData = BlockDataAs<BLK_0x05_TRACK>( *connItemBlock );
            newItemList = buildTrack( trackData, aNetCode );
            break;
        }
        case 0x33:
        {
            const BLK_0x33_VIA& viaData = BlockDataAs<BLK_0x33_VIA>( *connItemBlock );

            // A via whose padstack is missing has nothing to place
            if( std::unique_ptr<BOARD_ITEM> via = buildVia( viaData, aNetCode ) )
                newItemList.push_back( std::move( via ) );

            break;
        }
        case 0x32:
        {
            // This is a pad in a footprint - we don't need to handle this here, as we do all the
            // footprint pads, connected or not, in the footprint step.
            break;
        }
        case 0x28:
        {
            // 0x28 shapes on the net chain are computed copper fills.
            // Collect them for teardrop and polygon import.
            const BLK_0x28_SHAPE& fillShape = BlockDataAs<BLK_0x28_SHAPE>( *connItemBlock );

            PCB_LAYER_ID fillLayer = getLayer( fillShape.m_Layer );

            if( fillLayer != UNDEFINED_LAYER )
                m_zoneFillShapes[fillShape.m_Key] = { &fillShape, aNetCode, fillLayer };

            break;
        }
        case 0x2E:
        default: wxLogTrace( traceAllegroBuilder, "  Unhandled connected item code: %#04x", (int) connType );
        }

        uint32_t idSeq = 0;

        for( std::unique_ptr<BOARD_ITEM>& newItem : newItemList )
        {
            stampIds( *newItem, connItemBlock->GetKey(), idSeq );
            newItems.push_back( newItem.get() );
            m_board.Add( newItem.release(), ADD_MODE::BULK_APPEND, true );
        }
    }
};


void BOARD_BUILDER::createTracks()
{
    wxLogTrace( traceAllegroBuilder, "Creating tracks, vias, and other routed items" );

    std::vector<BOARD_ITEM*> newItems;

    const auto netMismatchReporter =
            [this]( uint8_t aType, const BLOCK_BASE& aBlock )
            {
                reportUnexpectedBlockType( aType, BLK_0x1B_NET::BLOCK_TYPE_CODE, 0, aBlock.GetOffset(), "Net" );
            };

    const auto assignmentMismatchReporter =
            [this]( uint8_t aType, const BLOCK_BASE& aBlock )
            {
                reportUnexpectedBlockType( aType, BLK_0x04_NET_ASSIGNMENT::BLOCK_TYPE_CODE, 0, aBlock.GetOffset(),
                                        "Net assignment" );
            };

    // We need to walk this list again - we could do this all in createNets, but this seems tidier.
    TYPED_LL_WALKER<BLK_0x1B_NET> netWalker{ m_brdDb.m_Header->m_LL_0x1B_Nets, m_brdDb, MISMATCH_POLICY::REPORT };
    netWalker.SetMismatchReporter( netMismatchReporter );

    for( const BLK_0x1B_NET& net : netWalker )
    {
        auto netIt = m_netCache.find( net.m_Key );

        if( netIt == m_netCache.end() )
            continue;

        const int netCode = netIt->second->GetNetCode();

        TYPED_LL_WALKER<BLK_0x04_NET_ASSIGNMENT> assignmentWalker{ net.m_Assignment, net.m_Key, m_brdDb,
                                                                   MISMATCH_POLICY::REPORT };
        assignmentWalker.SetMismatchReporter( assignmentMismatchReporter );

        for( const BLK_0x04_NET_ASSIGNMENT& assign : assignmentWalker )
            processNetAssignment( assign, netCode, newItems );
    }

    // Assignments whose items are on no net are not reachable from any 0x1B net. They hang off
    // the header's 0x04 list instead.
    TYPED_LL_WALKER<BLK_0x04_NET_ASSIGNMENT> unassignedWalker{ m_brdDb.m_Header->m_LL_0x04_Unassigned, m_brdDb,
                                                               MISMATCH_POLICY::REPORT };
    unassignedWalker.SetMismatchReporter( assignmentMismatchReporter );

    for( const BLK_0x04_NET_ASSIGNMENT& assign : unassignedWalker )
        processNetAssignment( assign, NETINFO_LIST::UNCONNECTED, newItems );

    m_board.FinalizeBulkAdd( newItems );

    wxLogTrace( traceAllegroBuilder, "Finished creating %zu track/via items", newItems.size() );
}


void BOARD_BUILDER::createBoardShapes()
{
    wxLogTrace( traceAllegroBuilder, "Creating shapes" );

    // Walk through LL_0x24_0x28 which contains rectangles (0x24) and shapes (0x28)
    const LL_WALKER shapeWalker( m_brdDb.m_Header->m_LL_0x24_0x28, m_brdDb );
    int             blockCount = 0;

    std::vector<std::unique_ptr<BOARD_ITEM>> newItems;

    for( const BLOCK_BASE* block : shapeWalker )
    {
        blockCount++;

        switch( block->GetBlockType() )
        {
        case 0x24:
        {
            const BLK_0x24_RECT& rectData = BlockDataAs<BLK_0x24_RECT>( *block );

            // These are zones, we don't handle them here
            if( layerIsZone( rectData.m_Layer ) )
                continue;

            std::unique_ptr<PCB_SHAPE> rectShape = buildRect( rectData, m_board );

            if( rectShape )
            {
                stampIds( *rectShape, rectData.m_Key );
                newItems.push_back( std::move( rectShape ) );
            }

            break;
        }
        case 0x28:
        {
            const BLK_0x28_SHAPE& shapeData = BlockDataAs<BLK_0x28_SHAPE>( *block );

            // These are zones, we don't handle them here
            if( layerIsZone( shapeData.m_Layer ) )
                continue;

            std::vector<std::unique_ptr<PCB_SHAPE>> shapeItems = buildShape( shapeData, m_board );
            uint32_t                                idSeq = 0;

            for( std::unique_ptr<PCB_SHAPE>& shapeItem : shapeItems )
            {
                stampIds( *shapeItem, shapeData.m_Key, idSeq );
                newItems.push_back( std::move( shapeItem ) );
            }

            break;
        }
        default:
            wxLogTrace( traceAllegroBuilder, "  Unhandled block type in outline walker: %#04x", block->GetBlockType() );
            break;
        }
    }

    wxLogTrace( traceAllegroBuilder, "  Found %d shape blocks", blockCount, newItems.size() );
    blockCount = 0;

    LL_WALKER outline2Walker( m_brdDb.m_Header->m_LL_Shapes, m_brdDb );

    for( const BLOCK_BASE* block : outline2Walker )
    {
        blockCount++;

        switch( block->GetBlockType() )
        {
        case 0x0E:
        {
            const BLK_0x0E_RECT& rectData = BlockDataAs<BLK_0x0E_RECT>( *block );

            if( layerIsZone( rectData.m_Layer ) )
                continue;

            std::unique_ptr<PCB_SHAPE> rectShape = buildRect( rectData, m_board );

            if( rectShape )
            {
                stampIds( *rectShape, rectData.m_Key );
                newItems.push_back( std::move( rectShape ) );
            }

            break;
        }
        case 0x24:
        {
            const BLK_0x24_RECT& rectData = BlockDataAs<BLK_0x24_RECT>( *block );

            if( layerIsZone( rectData.m_Layer ) )
                continue;

            std::unique_ptr<PCB_SHAPE> rectShape = buildRect( rectData, m_board );

            if( rectShape )
            {
                stampIds( *rectShape, rectData.m_Key );
                newItems.push_back( std::move( rectShape ) );
            }

            break;
        }
        case 0x28:
        {
            const BLK_0x28_SHAPE& shapeData = BlockDataAs<BLK_0x28_SHAPE>( *block );

            if( layerIsZone( shapeData.m_Layer ) )
                continue;

            std::vector<std::unique_ptr<PCB_SHAPE>> shapeItems = buildShape( shapeData, m_board );
            uint32_t                                idSeq = 0;

            for( std::unique_ptr<PCB_SHAPE>& shapeItem : shapeItems )
            {
                stampIds( *shapeItem, shapeData.m_Key, idSeq );
                newItems.push_back( std::move( shapeItem ) );
            }
            break;
        }
        default:
            wxLogTrace( traceAllegroBuilder, "  Unhandled block type in outline walker: %#04x", block->GetBlockType() );
            break;
        }
    }

    wxLogTrace( traceAllegroBuilder, "  Found %d outline items in m_LL_Shapes", blockCount );
    blockCount = 0;

    TYPED_LL_WALKER<BLK_0x14_GRAPHIC> graphicContainerWalker( m_brdDb.m_Header->m_LL_0x14, m_brdDb,
                                                              MISMATCH_POLICY::LOG_TRACE );

    for( const BLK_0x14_GRAPHIC& graphicContainer : graphicContainerWalker )
    {
        blockCount++;

        if( layerIsZone( graphicContainer.m_Layer ) )
            continue;

        std::vector<std::unique_ptr<PCB_SHAPE>> graphicItems = buildShapes( graphicContainer, m_board );
        uint32_t                                idSeq = 0;

        for( std::unique_ptr<PCB_SHAPE>& item : graphicItems )
        {
            stampIds( *item, graphicContainer.m_Key, idSeq );
            newItems.push_back( std::move( item ) );
        }
    }

    wxLogTrace( traceAllegroBuilder, "  Found %d graphic container items", blockCount );

    std::vector<BOARD_ITEM*> addedItems;
    int                      dropped = 0;

    for( std::unique_ptr<BOARD_ITEM>& item : newItems )
    {
        if( !m_boardGraphics.IsFirst( item.get() ) )
        {
            dropped++;
            continue;
        }

        addedItems.push_back( item.get() );
        m_board.Add( item.release(), ADD_MODE::BULK_APPEND, true );
    }

    m_board.FinalizeBulkAdd( addedItems );

    if( dropped > 0 )
        wxLogTrace( traceAllegroBuilder, "Dropped %d coincident board graphics", dropped );

    wxLogTrace( traceAllegroBuilder, "Created %zu board shapes", addedItems.size() );
}


SHAPE_LINE_CHAIN BOARD_BUILDER::buildSegmentChain( uint32_t aStartKey, const TRANSFORM_TRS& aXform ) const
{
    const bool cacheable = aXform.IsIdentity();

    if( cacheable )
    {
        auto cacheIt = m_segChainCache.find( aStartKey );

        if( cacheIt != m_segChainCache.end() )
            return cacheIt->second;
    }

    SHAPE_LINE_CHAIN  localOutline;
    SHAPE_LINE_CHAIN& outline = cacheable ? m_segChainCache[aStartKey] : localOutline;
    uint32_t          currentKey = aStartKey;

    // Safety limit to prevent infinite loops on corrupt data
    static constexpr int MAX_CHAIN_LENGTH = 50000;
    int visited = 0;

    while( currentKey != 0 && visited < MAX_CHAIN_LENGTH )
    {
        const BLOCK_BASE* block = m_brdDb.GetObjectByKey( currentKey );

        if( !block )
            break;

        visited++;

        switch( block->GetBlockType() )
        {
        case 0x01:
        {
            const auto& arc = BlockDataAs<BLK_0x01_ARC>( *block );
            VECTOR2I    start = scale( { arc.m_StartX, arc.m_StartY } );
            VECTOR2I    end = scale( { arc.m_EndX, arc.m_EndY } );
            VECTOR2I    center = scale( KiROUND( VECTOR2D{ arc.m_CenterX, arc.m_CenterY } ) );

            if( start == end )
            {
                center = aXform.InverseApply( center );
                start = aXform.InverseApply( start );

                SHAPE_ARC shapeArc( center, start, ANGLE_360 );
                outline.Append( shapeArc );
            }
            else
            {
                bool clockwise = ( arc.m_SubType & 0x40 ) != 0;

                EDA_ANGLE startAngle( start - center );
                EDA_ANGLE endAngle( end - center );
                startAngle.Normalize();
                endAngle.Normalize();

                EDA_ANGLE arcAngle = endAngle - startAngle;

                if( clockwise && arcAngle < ANGLE_0 )
                    arcAngle += ANGLE_360;

                if( !clockwise && arcAngle > ANGLE_0 )
                    arcAngle -= ANGLE_360;

                VECTOR2I mid = start;
                RotatePoint( mid, center, -arcAngle / 2.0 );

                start = aXform.InverseApply( start );
                mid = aXform.InverseApply( mid );
                end = aXform.InverseApply( end );

                SHAPE_ARC shapeArc( start, mid, end, 0 );
                outline.Append( shapeArc );
            }

            currentKey = arc.m_Next;
            break;
        }
        case 0x15:
        case 0x16:
        case 0x17:
        {
            const auto& seg = BlockDataAs<BLK_0x15_16_17_SEGMENT>( *block );
            VECTOR2I    start = aXform.InverseApply( scale( { seg.m_StartX, seg.m_StartY } ) );

            if( outline.PointCount() == 0 || outline.CLastPoint() != start )
                outline.Append( start );

            VECTOR2I end = aXform.InverseApply( scale( { seg.m_EndX, seg.m_EndY } ) );
            outline.Append( end );
            currentKey = seg.m_Next;
            break;
        }
        default:
            currentKey = 0;
            break;
        }
    }

    return outline;
}


SHAPE_LINE_CHAIN BOARD_BUILDER::buildOutline( const BLK_0x0E_RECT& aRect, const TRANSFORM_TRS& aXform ) const
{
    SHAPE_LINE_CHAIN outline;

    VECTOR2I topLeft = scale( VECTOR2I{ aRect.m_Coords[0], aRect.m_Coords[1] } );
    VECTOR2I botRight = scale( VECTOR2I{ aRect.m_Coords[2], aRect.m_Coords[3] } );
    VECTOR2I topRight{ botRight.x, topLeft.y };
    VECTOR2I botLeft{ topLeft.x, botRight.y };

    outline.Append( topLeft );
    outline.Append( topRight );
    outline.Append( botRight );
    outline.Append( botLeft );

    const EDA_ANGLE angle = fromMillidegrees( aRect.m_Rotation );
    outline.Rotate( angle, topLeft );

    for( int i = 0; i < outline.PointCount(); i++ )
        outline.SetPoint( i, aXform.InverseApply( outline.CPoint( i ) ) );

    return outline;
}


SHAPE_LINE_CHAIN BOARD_BUILDER::buildOutline( const BLK_0x24_RECT& aRect, const TRANSFORM_TRS& aXform ) const
{
    SHAPE_LINE_CHAIN outline;

    VECTOR2I topLeft = scale( VECTOR2I{ aRect.m_Coords[0], aRect.m_Coords[1] } );
    VECTOR2I botRight = scale( VECTOR2I{ aRect.m_Coords[2], aRect.m_Coords[3] } );
    VECTOR2I topRight{ botRight.x, topLeft.y };
    VECTOR2I botLeft{ topLeft.x, botRight.y };

    outline.Append( topLeft );
    outline.Append( topRight );
    outline.Append( botRight );
    outline.Append( botLeft );

    const EDA_ANGLE angle = fromMillidegrees( aRect.m_Rotation );
    outline.Rotate( angle, topLeft );

    for( int i = 0; i < outline.PointCount(); i++ )
        outline.SetPoint( i, aXform.InverseApply( outline.CPoint( i ) ) );

    return outline;
}


SHAPE_LINE_CHAIN BOARD_BUILDER::buildOutline( const BLK_0x28_SHAPE& aShape, const TRANSFORM_TRS& aXform ) const
{
    return buildSegmentChain( aShape.m_FirstSegmentPtr, aXform );
}


SHAPE_POLY_SET BOARD_BUILDER::shapeToPolySet( const BLK_0x28_SHAPE& aShape, const TRANSFORM_TRS& aXform ) const
{
    SHAPE_POLY_SET   polySet;
    SHAPE_LINE_CHAIN outline = buildSegmentChain( aShape.m_FirstSegmentPtr, aXform );

    if( outline.PointCount() < 3 )
    {
        wxLogTrace( traceAllegroBuilder, "  Not enough points for polygon (%d)", outline.PointCount() );
        return polySet;
    }

    outline.SetClosed( true );
    polySet.AddOutline( outline );

    // Walk 0x34 KEEPOUT chain from m_Ptr4 for holes
    uint32_t holeKey = aShape.m_FirstKeepoutPtr;

    while( holeKey != 0 )
    {
        const BLOCK_BASE* holeBlock = m_brdDb.GetObjectByKey( holeKey );

        if( !holeBlock || holeBlock->GetBlockType() != 0x34 )
            break;

        const auto& keepout = BlockDataAs<BLK_0x34_KEEPOUT>( *holeBlock );

        SHAPE_LINE_CHAIN holeOutline = buildSegmentChain( keepout.m_FirstSegmentPtr, aXform );

        if( holeOutline.PointCount() >= 3 )
        {
            holeOutline.SetClosed( true );
            polySet.AddHole( holeOutline );
        }

        holeKey = keepout.m_Next;
    }

    return polySet;
}


SHAPE_POLY_SET ALLEGRO::BOARD_BUILDER::tryBuildZoneShape( const BLOCK_BASE& aBlock,
                                                          const TRANSFORM_TRS& aXform ) const
{
    SHAPE_POLY_SET polySet;

    switch( aBlock.GetBlockType() )
    {
    case 0x0E:
    {
        const auto& rectData = BlockDataAs<BLK_0x0E_RECT>( aBlock );

        SHAPE_LINE_CHAIN chain( buildOutline( rectData, aXform ) );
        chain.SetClosed( true );

        polySet = SHAPE_POLY_SET( chain );
        break;
    }
    case 0x14:
    {
        const auto& graphicContainer = BlockDataAs<BLK_0x14_GRAPHIC>( aBlock );

        SHAPE_LINE_CHAIN chain = buildSegmentChain( graphicContainer.m_SegmentPtr, aXform );
        chain.SetClosed( true );

        polySet = SHAPE_POLY_SET( chain );
        break;
    }
    case 0x24:
    {
        const auto& rectData = BlockDataAs<BLK_0x24_RECT>( aBlock );

        SHAPE_LINE_CHAIN chain( buildOutline( rectData, aXform ) );
        chain.SetClosed( true );

        polySet = SHAPE_POLY_SET( chain );
        break;
    }
    case 0x28:
    {
        const auto& shapeData = BlockDataAs<BLK_0x28_SHAPE>( aBlock );
        polySet = shapeToPolySet( shapeData, aXform );
        break;
    }
    default:
        wxLogTrace( traceAllegroBuilder, "  Unhandled block type in tryBuildZoneShape: %#04x", aBlock.GetBlockType() );
    }

    return polySet;
}


// Negative planes store no antipads or thermals, so they are refilled. The zone dialog rejects zero width
static void markNegativePlane( ZONE& aZone )
{
    aZone.SetMinThickness( pcbIUScale.mmToIU( ZONE_THICKNESS_MIN_VALUE_MM ) );
    aZone.SetNeedRefill( true );
}


std::unique_ptr<ZONE> BOARD_BUILDER::buildZone( const BLOCK_BASE&                     aBoundaryBlock,
                                                const std::vector<const BLOCK_BASE*>& aRelatedBlocks,
                                                ZONE_FILL_HANDLER& aZoneFillHandler, BOARD_ITEM_CONTAINER& aParent )
{
    int              netCode = NETINFO_LIST::UNCONNECTED;
    const LAYER_INFO layerInfo = expectLayerFromBlock( aBoundaryBlock );

    bool isCopperZone = ( layerInfo.m_Class == LAYER_INFO::CLASS::ETCH
                          || layerInfo.m_Class == LAYER_INFO::CLASS::BOUNDARY );

    PCB_LAYER_ID layer = UNDEFINED_LAYER;

    if( isCopperZone )
    {
        // BOUNDARY shares the ETCH layer list, so resolve subclass via ETCH class.
        // Non-copper BOUNDARY subclasses (such as 0xFD Team Design partitions) exceed the ETCH list.
        if( layerInfo.m_Class == LAYER_INFO::CLASS::BOUNDARY )
        {
            if( m_layerMapper->IsEtchSubclass( layerInfo.m_Subclass ) )
                layer = getLayer( LAYER_INFO{ LAYER_INFO::CLASS::ETCH, layerInfo.m_Subclass } );
        }
        else
        {
            layer = getLayer( layerInfo );
        }
    }
    else
    {
        layer = F_Cu;
    }

    if( isCopperZone && !IsCopperLayer( layer ) )
    {
        wxLogTrace( traceAllegroBuilder, "  Skipping shape on layer %#02x:%#02x - not a copper layer",
                    layerInfo.m_Class, layerInfo.m_Subclass );
        return nullptr;
    }

    // Allegro area geometry is board-absolute. Footprint zones store local outlines,
    // so undo the parent footprint transform when one is present.
    TRANSFORM_TRS xform;

    if( FOOTPRINT* fp = dynamic_cast<FOOTPRINT*>( &aParent ) )
        xform = fp->GetTransform();

    SHAPE_POLY_SET zoneShape = tryBuildZoneShape( aBoundaryBlock, xform );

    if( zoneShape.OutlineCount() != 1 )
    {
        wxLogTrace( traceAllegroBuilder, "  Skipping zone with type %#04x, key %#010x - failed to build outline",
                    aBoundaryBlock.GetBlockType(), aBoundaryBlock.GetKey() );
        return nullptr;
    }

    std::unique_ptr<ZONE> zone = std::make_unique<ZONE>( &aParent );
    zone->SetHatchStyle( ZONE_BORDER_DISPLAY_STYLE::NO_HATCH );

    if( isCopperZone )
    {
        zone->SetLayer( layer );
        zone->SetFillMode( ZONE_FILL_MODE::POLYGONS );
        // Allegro clearance constraints are imported as net classes. Do not impose
        // KiCad's default local zone clearance as another minimum.
        zone->SetLocalClearance( 0 );
    }
    else
    {
        LSET layerSet = m_layerMapper->GetRuleAreaLayers( layerInfo );

        bool isRouteKeepout = ( layerInfo.m_Class == LAYER_INFO::CLASS::ROUTE_KEEPOUT );
        bool isViaKeepout = ( layerInfo.m_Class == LAYER_INFO::CLASS::VIA_KEEPOUT );
        bool isPackageKeepout = ( layerInfo.m_Class == LAYER_INFO::CLASS::PACKAGE_KEEPOUT );
        bool isRouteKeepin = ( layerInfo.m_Class == LAYER_INFO::CLASS::ROUTE_KEEPIN );
        bool isPackageKeepin = ( layerInfo.m_Class == LAYER_INFO::CLASS::PACKAGE_KEEPIN );

        zone->SetIsRuleArea( true );
        zone->SetLayerSet( layerSet );
        zone->SetDoNotAllowTracks( isRouteKeepout );
        zone->SetDoNotAllowVias( isViaKeepout );
        zone->SetDoNotAllowZoneFills( isRouteKeepout || isViaKeepout );
        zone->SetDoNotAllowPads( false );
        zone->SetDoNotAllowFootprints( isPackageKeepout );

        // Zones don't have native keepin functions, so we leave a note for the user here
        // Later, we could consider adding a custom DRC rule for this (or KiCad could add native keepin
        // zone support)
        if( isRouteKeepin )
            zone->SetZoneName( "Route Keepin" );
        else if( isPackageKeepin )
            zone->SetZoneName( "Package Keepin" );
    }

    SHAPE_POLY_SET combinedFill;
    int            linkedFillNet = NETINFO_LIST::UNCONNECTED;
    bool           conflictingFillNets = false;
    bool           isNegativePlane = false;

    for( const BLOCK_BASE* block : aRelatedBlocks )
    {
        if( !block )
            continue;

        switch( block->GetBlockType() )
        {
        case 0x1B:
        {
            const auto it = m_netCache.find( block->GetKey() );

            if( it != m_netCache.end() )
            {
                wxLogTrace( traceAllegroBuilder, "  Resolved BOUNDARY %#010x -> net '%s' (code %d)",
                            aBoundaryBlock.GetKey(), it->second->GetNetname(), it->second->GetNetCode() );

                netCode = it->second->GetNetCode();
            }
            else
            {
                m_reporter.Report( wxString::Format( "Could not find net key %#010x in cache for BOUNDARY %#010x",
                                                     block->GetKey(), aBoundaryBlock.GetKey() ),
                                   RPT_SEVERITY_WARNING );
            }
            break;
        }
        case 0x28:
        {
            const BLK_0x28_SHAPE& shapeData = BlockDataAs<BLK_0x28_SHAPE>( *block );

            if( auto it = m_zoneFillShapes.find( block->GetKey() ); it != m_zoneFillShapes.end() )
            {
                int fillNet = it->second.netCode;

                if( fillNet != NETINFO_LIST::UNCONNECTED )
                {
                    if( linkedFillNet == NETINFO_LIST::UNCONNECTED )
                        linkedFillNet = fillNet;
                    else if( fillNet != linkedFillNet )
                        conflictingFillNets = true;
                }
            }

            m_usedZoneFillShapes.emplace( block->GetKey() );

            // Negative planes are refilled, see markNegativePlane
            if( m_layerMapper->IsNegativePlaneLayer( shapeData.m_Layer ) )
            {
                isNegativePlane = true;
                break;
            }

            SHAPE_POLY_SET fillPolySet = shapeToPolySet( shapeData, xform );
            combinedFill.Append( fillPolySet );
            break;
        }
        default: break;
        }
    }

    // If the boundary has no NET record, use its directly listed fills' net when they agree.
    if( isCopperZone && netCode == NETINFO_LIST::UNCONNECTED && !conflictingFillNets )
        netCode = linkedFillNet;

    // Set net code AFTER layer assignment. SetNetCode checks IsOnCopperLayer() and
    // forces net=0 if the zone isn't on a copper layer yet.
    zone->SetNetCode( netCode );

    for( const SHAPE_LINE_CHAIN& chain : zoneShape.CPolygon( 0 ) )
        zone->AddPolygon( chain );

    if( isCopperZone && isNegativePlane )
    {
        markNegativePlane( *zone );
    }
    else if( isCopperZone && !combinedFill.IsEmpty() )
    {
        // We don't do this here, though it feels like we should. We collect the
        // information for batch processing later on (which is conceptually
        // easier to parallelise compared to this function).  But there is room
        // for improvement by threading more of this work: shapeToPolySet
        // accounts for about 40% of the remaining single-threaded time in the
        // building process.

        // combinedFill.ClearArcs();
        // zoneOutline.ClearArcs();
        // combinedFill.BooleanIntersection( zoneOutline );
        // zone->SetFilledPolysList( layer, combinedFill );

        zone->SetIsFilled( true );
        zone->SetNeedRefill( false );

        // Poke these relevant context in here for batch processing later on
        aZoneFillHandler.QueuePolygonForZone( *zone, std::move( combinedFill ), layer );
    }

    return zone;
}


const BLK_0x2C_TABLE* BOARD_BUILDER::resolveBoundaryTable( const BLK_0x28_SHAPE& aShape ) const
{
    uint32_t key = aShape.m_TablePtr;

    // Group nesting is one hop on tested boards. Safety limit to prevent infinite loops on corrupt data.
    static constexpr int MAX_GROUP_DEPTH = 8;

    // A BOUNDARY that also belongs to a module/replicate group points to a 0x26 block whose
    // m_GroupPtr references the parent group and whose m_MemberPtr references the shape's 0x2C table.
    for( int depth = 0; depth < MAX_GROUP_DEPTH && key != 0; ++depth )
    {
        const BLOCK_BASE* block = m_brdDb.GetObjectByKey( key );

        if( !block )
        {
            reportMissingBlock( key, BLK_0x2C_TABLE::BLOCK_TYPE_CODE );
            return nullptr;
        }

        if( block->GetBlockType() == BLK_0x26_MATCH_GROUP::BLOCK_TYPE_CODE )
        {
            const auto& group = BlockDataAs<BLK_0x26_MATCH_GROUP>( *block );
            key = group.m_MemberPtr;
            continue;
        }

        if( block->GetBlockType() == BLK_0x2C_TABLE::BLOCK_TYPE_CODE )
            return &BlockDataAs<BLK_0x2C_TABLE>( *block );

        // Non-zone partition boundaries use a 0x26 whose m_MemberPtr points back to the 0x28 shape.
        if( depth == 0 )
            reportUnexpectedBlockType( block->GetBlockType(), BLK_0x2C_TABLE::BLOCK_TYPE_CODE, key,
                                       block->GetOffset() );

        return nullptr;
    }

    if( key != 0 )
    {
        wxLogTrace( traceAllegroBuilder, "  Gave up resolving the 0x2C table of BOUNDARY %#010x after %d hops",
                    aShape.m_Key, MAX_GROUP_DEPTH );
    }

    return nullptr;
}


std::vector<const BLOCK_BASE*> BOARD_BUILDER::getShapeRelatedBlocks( const BLK_0x2C_TABLE* aTable ) const
{
    // Follow pointer chain: 0x2C TABLE -> Ptr1 -> 0x37 -> m_Ptrs
    std::vector<const BLOCK_BASE*> ret;

    if( !aTable )
        return ret;

    const BLK_0x37_PTR_ARRAY* ptrArray = expectBlockByKey<BLK_0x37_PTR_ARRAY>( aTable->m_Ptr1 );

    if( !ptrArray || ptrArray->m_Count == 0 )
        return ret;

    const size_t count = std::min<size_t>( ptrArray->m_Count, ptrArray->m_Ptrs.size() );
    ret.resize( count );

    for( size_t i = 0; i < count; i++ )
        ret[i] = m_brdDb.GetObjectByKey( ptrArray->m_Ptrs[i] );

    return ret;
}


void BOARD_BUILDER::createBoardText()
{
    TYPED_LL_WALKER<BLK_0x30_STR_WRAPPER> textWalker( m_brdDb.m_Header->m_LL_0x03_0x30, m_brdDb );
    int textCount = 0;

    for( const BLK_0x30_STR_WRAPPER& strWrapper : textWalker )
    {
        std::unique_ptr<PCB_TEXT> text = buildPcbText( strWrapper, m_board );

        if( !text )
            continue;

        // If the text is referenced from a group, it's not board-level text,
        // and we'll pick up up while iterating the group elsewhere.
        if( strWrapper.GetGroupPtr() != 0 )
        {
            // In a group
            continue;
        }

        wxLogTrace( traceAllegroBuilder, "  Board text '%s' on layer %s at (%d, %d)", text->GetText(),
                    m_board.GetLayerName( text->GetLayer() ), text->GetPosition().x, text->GetPosition().y );

        if( !m_boardGraphics.IsFirst( text.get() ) )
            continue;

        stampIds( *text, strWrapper.m_Key );
        m_board.Add( text.release(), ADD_MODE::APPEND );
        textCount++;
    }

    wxLogTrace( traceAllegroBuilder, "Created %d board-level text objects", textCount );
}


template <std::derived_from<BOARD_ITEM> T>
void BulkAddToBoard( BOARD& aBoard, std::vector<std::unique_ptr<T>>&& aItems )
{
    std::vector<BOARD_ITEM*> rawPointers;
    rawPointers.reserve( aItems.size() );

    for( std::unique_ptr<T>& item : aItems )
    {
        rawPointers.push_back( item.get() );
        aBoard.Add( item.release(), ADD_MODE::BULK_APPEND, true );
    }

    aBoard.FinalizeBulkAdd( rawPointers );
}


void BOARD_BUILDER::createZones()
{
    wxLogTrace( traceAllegroBuilder, "Creating zones from m_LL_Shapes and m_LL_0x24_0x28" );

    std::vector<std::unique_ptr<ZONE>> newZones;
    std::vector<std::unique_ptr<ZONE>> keepoutZones;
    std::unordered_map<uint32_t, ZONE*> zoneByTable;

    ZONE_FILL_HANDLER zoneFillHandler;

    // Walk m_LL_Shapes to find BOUNDARY shapes (zone outlines).
    // BOUNDARY shapes use class 0x15 with copper layer subclass indices.
    const LL_WALKER shapeWalker( m_brdDb.m_Header->m_LL_Shapes, m_brdDb );

    for( const BLOCK_BASE* block : shapeWalker )
    {
        std::unique_ptr<ZONE> zone;
        LAYER_INFO            layerInfo{};
        uint32_t              tableKey = 0;

        switch( block->GetBlockType() )
        {
        case 0x0e:
        {
            const BLK_0x0E_RECT& rectData = BlockDataAs<BLK_0x0E_RECT>( *block );

            if( !layerIsZone( rectData.m_Layer ) )
                continue;

            zone = buildZone( *block, {}, zoneFillHandler, m_board );
            layerInfo = rectData.m_Layer;
            break;
        }
        case 0x24:
        {
            const BLK_0x24_RECT& rectData = BlockDataAs<BLK_0x24_RECT>( *block );

            if( !layerIsZone( rectData.m_Layer ) )
                continue;

            zone = buildZone( *block, {}, zoneFillHandler, m_board );
            layerInfo = rectData.m_Layer;
            break;
        }
        case 0x28:
        {
            const BLK_0x28_SHAPE& shapeData = BlockDataAs<BLK_0x28_SHAPE>( *block );

            if( !layerIsZone( shapeData.m_Layer ) )
                continue;

            const BLK_0x2C_TABLE* boundaryTable = resolveBoundaryTable( shapeData );

            zone = buildZone( *block, getShapeRelatedBlocks( boundaryTable ), zoneFillHandler, m_board );
            layerInfo = shapeData.m_Layer;

            if( shapeData.m_Layer.m_Class == LAYER_INFO::CLASS::BOUNDARY && boundaryTable )
                tableKey = boundaryTable->m_Key;

            break;
        }
        default:
        {
            wxLogTrace( traceAllegroBuilder, "Unhandled block type in zone shape walker: %#04x, key: %#010x",
                        block->GetBlockType(), block->GetKey() );
            break;
        }
        }

        if( zone )
        {
            wxLogTrace( traceAllegroBuilder, "  Zone %#010x net=%d layer=%s class=%#04x:%#04x", block->GetKey(),
                        zone->GetNetCode(), m_board.GetLayerName( zone->GetFirstLayer() ), layerInfo.m_Class,
                        layerInfo.m_Subclass );

            stampIds( *zone, block->GetKey() );

            if( tableKey != 0 )
            {
                auto [it, inserted] = zoneByTable.emplace( tableKey, zone.get() );

                // If multiple boundaries use this table, do not guess which one owns a fill.
                if( !inserted )
                    it->second = nullptr;
            }

            newZones.push_back( std::move( zone ) );
        }
    }

    // Walk m_LL_0x24_0x28 for keepout/in shapes
    const LL_WALKER keepoutWalker( m_brdDb.m_Header->m_LL_0x24_0x28, m_brdDb );

    for( const BLOCK_BASE* block : keepoutWalker )
    {
        std::unique_ptr<ZONE> zone;

        switch( block->GetBlockType() )
        {
        case 0x24:
        {
            const BLK_0x24_RECT& rectData = BlockDataAs<BLK_0x24_RECT>( *block );

            if( !layerIsZone( rectData.m_Layer ) )
                continue;

            wxLogTrace( traceAllegroBuilder, "  Processing %s rect %#010x", layerInfoDisplayName( rectData.m_Layer ),
                        rectData.m_Key );

            zone = buildZone( *block, {}, zoneFillHandler, m_board );
            break;
        }
        case 0x28:
        {
            const BLK_0x28_SHAPE& shapeData = BlockDataAs<BLK_0x28_SHAPE>( *block );

            if( !layerIsZone( shapeData.m_Layer ) )
                continue;

            wxLogTrace( traceAllegroBuilder, "  Processing %s shape %#010x", layerInfoDisplayName( shapeData.m_Layer ),
                        shapeData.m_Key );

            zone = buildZone( *block, {}, zoneFillHandler, m_board );
            break;
        }
        default:
            break;
        }

        if( zone )
        {
            stampIds( *zone, block->GetKey() );
            newZones.push_back( std::move( zone ) );
        }
    }

    // A boundary's pointer array can omit calculated copper pieces. Those pieces
    // can still point through a 0x26 block to the boundary's 0x2C table.
    for( const auto& [fillKey, fill] : m_zoneFillShapes )
    {
        if( m_usedZoneFillShapes.contains( fillKey ) || fill.netCode == NETINFO_LIST::UNCONNECTED )
            continue;

        const BLOCK_BASE* groupBlock = m_brdDb.GetObjectByKey( fill.shape->m_TablePtr );

        if( !groupBlock || groupBlock->GetBlockType() != BLK_0x26_MATCH_GROUP::BLOCK_TYPE_CODE )
            continue;

        const auto& group = BlockDataAs<BLK_0x26_MATCH_GROUP>( *groupBlock );
        auto        zoneIt = zoneByTable.find( group.m_GroupPtr );

        if( zoneIt == zoneByTable.end() || !zoneIt->second )
            continue;

        ZONE* zone = zoneIt->second;

        if( zone->GetIsRuleArea() || zone->GetNetCode() != fill.netCode || !zone->IsOnLayer( fill.layer ) )
            continue;

        m_usedZoneFillShapes.insert( fillKey );

        if( m_layerMapper->IsNegativePlaneLayer( fill.shape->m_Layer ) )
        {
            markNegativePlane( *zone );
            continue;
        }

        SHAPE_POLY_SET fillPolys = shapeToPolySet( *fill.shape );
        fillPolys.Simplify();

        zoneFillHandler.AppendPolygonForZone( *zone, std::move( fillPolys ), fill.layer );
        zone->SetIsFilled( true );
        zone->SetNeedRefill( false );
    }

    // Deal with all the collected zone fill polygons now, all at once
    zoneFillHandler.ProcessPolygons( true );

    int originalCount = newZones.size();

    // Merge zones with identical polygons and same net into multi-layer zones.
    // Allegro often defines the same zone outline on multiple copper layers (e.g.
    // a ground pour spanning all layers). KiCad represents this as a single zone
    // with multiple fill layers.
    //
    // Rule areas (keepouts) can also merge.
    std::vector<std::unique_ptr<ZONE>> mergedZones = MergeZonesWithSameOutline( std::move( newZones ) );
    int                                mergedCount = mergedZones.size();

    int keepoutCount = 0;
    int boundaryCount = 0;

    for( const std::unique_ptr<ZONE>& zone : mergedZones )
    {
        if( zone->GetIsRuleArea() )
            keepoutCount++;
        else
            boundaryCount++;
    }

    BulkAddToBoard( m_board, std::move( mergedZones ) );

    wxLogTrace( traceAllegroBuilder, "Created %d zone outlines and %d keepout areas (%d merged away), ", boundaryCount,
                keepoutCount, originalCount - mergedCount );
}


void BOARD_BUILDER::createPlaneVoidAreas( BOARD_ITEM_CONTAINER& aParent )
{
    for( auto& [layer, voids] : m_planeVoids )
    {
        voids.Simplify();

        if( voids.IsEmpty() )
            continue;

        // A zone saves only its first polygon, so every separate void gets an area of its own
        for( const SHAPE_POLY_SET::POLYGON& polygon : voids.CPolygons() )
        {
            std::unique_ptr<ZONE> area = std::make_unique<ZONE>( &aParent );

            area->SetIsRuleArea( true );
            area->SetLayerSet( LSET( { layer } ) );
            area->SetDoNotAllowZoneFills( true );
            area->SetDoNotAllowTracks( false );
            area->SetDoNotAllowVias( false );
            area->SetDoNotAllowPads( false );
            area->SetDoNotAllowFootprints( false );
            area->SetZoneName( wxS( "Plane void" ) );
            area->SetHatchStyle( ZONE_BORDER_DISPLAY_STYLE::NO_HATCH );
            *area->Outline() = SHAPE_POLY_SET( polygon );

            aParent.Add( area.release() );
        }
    }

    m_planeVoids.clear();
}


void BOARD_BUILDER::createTables()
{
    wxLogTrace( traceAllegroBuilder, "Creating tables from m_LL_0x2C" );

    TYPED_LL_WALKER<BLK_0x2C_TABLE> tableWalker( m_brdDb.m_Header->m_LL_0x2C, m_brdDb );
    for( const BLK_0x2C_TABLE& tableData : tableWalker )
    {
        if( tableData.m_SubType != BLK_0x2C_TABLE::SUBTYPE::SUBTYPE_GRAPHICAL_GROUP )
        {
            // 0x2c tables can have lots of subtypes. Only 0x110 seems useful to iterate in this way for now.
            continue;
        }

        const wxString& tableName = m_brdDb.GetString( tableData.m_StringPtr );

        std::vector<std::unique_ptr<BOARD_ITEM>> newItems;

        LL_WALKER keyTableWalker{ tableData.m_Ptr1, tableData.m_Key, m_brdDb };

        for( const BLOCK_BASE* keyTable : keyTableWalker )
        {
            wxLogTrace( traceAllegroBuilder, "  Table '%s' (key %#010x, table block key %#010x)", tableName,
                        tableData.m_Key, tableData.m_Ptr1 );

            if( !keyTable )
            {
                wxLogTrace( traceAllegroBuilder, "    Key table pointer %#010x is invalid", tableData.m_Ptr1 );
                continue;
            }

            switch( keyTable->GetBlockType() )
            {
            case 0x37:
            {
                const BLK_0x37_PTR_ARRAY& ptrArray = BlockDataAs<BLK_0x37_PTR_ARRAY>( *keyTable );

                uint32_t count = std::min( ptrArray.m_Count, static_cast<uint32_t>( ptrArray.m_Ptrs.size() ) );

                wxLogTrace( traceAllegroBuilder, "    Pointer array with %zu entries", static_cast<size_t>( count ) );

                for( uint32_t ptrIndex = 0; ptrIndex < count; ptrIndex++ )
                {
                    uint32_t ptrKey = ptrArray.m_Ptrs[ptrIndex];

                    if( ptrKey == 0 )
                        continue;

                    const BLOCK_BASE* entryBlock = m_brdDb.GetObjectByKey( ptrKey );

                    if( !entryBlock )
                    {
                        wxLogTrace( traceAllegroBuilder, "      Entry pointer %#010x is invalid", ptrKey );
                        continue;
                    }

                    for( std::unique_ptr<BOARD_ITEM>& newItem : buildGraphicItems( *entryBlock, m_board ) )
                    {
                        if( m_boardGraphics.IsFirst( newItem.get() ) )
                            newItems.push_back( std::move( newItem ) );
                    }
                }

                break;
            }
            case 0x3c:
            {
                const BLK_0x3C_KEY_LIST& keyList = BlockDataAs<BLK_0x3C_KEY_LIST>( *keyTable );

                wxLogTrace( traceAllegroBuilder, "    Key list with %zu entries",
                            static_cast<size_t>( keyList.m_NumEntries ) );
                break;
            }
            default:
            {
                wxLogTrace( traceAllegroBuilder, "    Table has unhandled key table type %#04x",
                            keyTable->GetBlockType() );
                break;
            }
            }
        }

        if( newItems.size() > 0 )
        {
            wxLogTrace( traceAllegroBuilder, "  Creating group '%s' with %zu items", tableName, newItems.size() );

            std::unique_ptr<PCB_GROUP> group = std::make_unique<PCB_GROUP>( &m_board );
            group->SetName( tableName );

            uint32_t idSeq = 0;

            for( const std::unique_ptr<BOARD_ITEM>& item : newItems )
            {
                stampIds( *item, tableData.m_Key, idSeq );
                group->AddItem( item.get() );
            }

            stampIds( *group, tableData.m_Key, idSeq );
            newItems.push_back( std::move( group ) );

            BulkAddToBoard( m_board, std::move( newItems ) );
        }
    }
}


void BOARD_BUILDER::applyZoneFills()
{
    if( m_zoneFillShapes.empty() )
        return;

    PROF_TIMER fillTimer;

    wxLogTrace( traceAllegroBuilder, "Applying zone fill polygons from %zu collected fills",
                m_zoneFillShapes.size() );


    // Unmatched ETCH shapes are either standalone copper polygons or dynamic copper
    // (teardrops/fillets). On V172+ boards, m_Unknown2 bit 12 (0x1000) marks auto-generated
    // dynamic copper that maps to KiCad teardrop zones. Shapes without this flag are genuine
    // standalone copper imported as filled PCB_SHAPE.
    int copperShapeCount = 0;
    int teardropCount = 0;

    for( const auto& [fillKey, fill] : m_zoneFillShapes )
    {
        if( m_usedZoneFillShapes.contains( fillKey ) )
            continue;

        SHAPE_POLY_SET polySet = shapeToPolySet( *fill.shape );
        polySet.Simplify();

        uint32_t idSeq = 0;

        for( const SHAPE_POLY_SET::POLYGON& poly : polySet.CPolygons() )
        {
            SHAPE_POLY_SET fractured( poly );
            fractured.ClearArcs();
            fractured.Fracture( /* aSimplify */ false );

            const bool isDynCopperShape = ( fill.shape->GetFlags() & BLK_0x28_SHAPE::FLAGS::DYNAMIC_SHAPE ) != 0;

            if( isDynCopperShape )
            {
                std::unique_ptr<ZONE> zone = std::make_unique<ZONE>( &m_board );

                zone->SetTeardropAreaType( TEARDROP_TYPE::TD_VIAPAD );
                zone->SetLayer( fill.layer );
                zone->SetNetCode( fill.netCode );
                zone->SetLocalClearance( 0 );
                zone->SetPadConnection( ZONE_CONNECTION::FULL );
                zone->SetIslandRemovalMode( ISLAND_REMOVAL_MODE::NEVER );
                zone->SetHatchStyle( ZONE_BORDER_DISPLAY_STYLE::INVISIBLE_BORDER );

                for( const SHAPE_LINE_CHAIN& chain : poly )
                    zone->AddPolygon( chain );

                zone->SetFilledPolysList( fill.layer, fractured );
                zone->SetIsFilled( true );
                zone->SetNeedRefill( false );
                zone->CalculateFilledArea();

                stampIds( *zone, fillKey, idSeq );
                m_board.Add( zone.release(), ADD_MODE::APPEND );
                teardropCount++;
            }
            else if( m_layerMapper->IsPlaneLayer( fill.shape->m_Layer ) )
            {
                std::unique_ptr<ZONE> zone = std::make_unique<ZONE>( &m_board );

                zone->SetLayer( fill.layer );
                zone->SetNetCode( fill.netCode );
                zone->SetHatchStyle( ZONE_BORDER_DISPLAY_STYLE::NO_HATCH );
                zone->SetFillMode( ZONE_FILL_MODE::POLYGONS );
                zone->SetLocalClearance( 0 );
                zone->Outline()->AddPolygon( poly );

                if( m_layerMapper->IsNegativePlaneLayer( fill.shape->m_Layer ) )
                {
                    markNegativePlane( *zone );
                }
                else
                {
                    // A positive plane has its clearances cut out already
                    zone->SetMinThickness( pcbIUScale.mmToIU( ZONE_THICKNESS_MIN_VALUE_MM ) );
                    zone->SetFilledPolysList( fill.layer, fractured );
                    zone->SetIsFilled( true );
                    zone->SetNeedRefill( false );
                    zone->CalculateFilledArea();
                }

                stampIds( *zone, fillKey, idSeq );
                m_board.Add( zone.release(), ADD_MODE::APPEND );
                copperShapeCount++;
            }
            else
            {
                std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( &m_board, SHAPE_T::POLY );
                shape->SetPolyShape( fractured );
                shape->SetFilled( true );
                shape->SetLayer( fill.layer );
                shape->SetNetCode( fill.netCode );
                shape->SetStroke( STROKE_PARAMS( 0, LINE_STYLE::SOLID ) );

                if( !m_boardGraphics.IsFirst( shape.get() ) )
                    continue;

                stampIds( *shape, fillKey, idSeq );
                m_board.Add( shape.release(), ADD_MODE::APPEND );
                copperShapeCount++;
            }
        }
    }

    wxLogTrace( traceAllegroPerf, wxT( "    applyZoneFills unmatched loop: %.3f ms (%d shapes, %d teardrops)" ), //format:allow
                fillTimer.msecs( true ), copperShapeCount, teardropCount );
}


int BOARD_BUILDER::antipadGap( const PADSTACK_COMPONENT& aAntipad, const VECTOR2I& aDrill ) const
{
    if( aAntipad.m_Type == PADSTACK_COMPONENT::TYPE_NULL )
        return 0;

    const VECTOR2I size = scaleSize( VECTOR2I{ aAntipad.m_W, aAntipad.m_H } );
    const VECTOR2I offset = scale( VECTOR2I{ aAntipad.m_OffsetX, aAntipad.m_OffsetY } );

    return std::min( size.x - aDrill.x, size.y - aDrill.y ) / 2 - KiROUND( offset.EuclideanNorm() );
}


void BOARD_BUILDER::noteRemovedAnnulus( int aAnnulus )
{
    if( aAnnulus > 0 )
        m_smallestAnnulus = std::min( m_smallestAnnulus, aAnnulus );
}


void BOARD_BUILDER::applyPinAntipads( PAD& aPad, const BLK_0x1C_PADSTACK& aPadstack, bool aBackSide )
{
    const int layerCount = m_layerMapper->GetEtchLayerCount();

    if( !aPad.HasHole() || static_cast<int>( aPadstack.GetLayerCount() ) != layerCount )
        return;

    const VECTOR2I drill = aPad.GetDrillSize();

    for( int i = 1; i < layerCount - 1; ++i )
    {
        // The padstack of a flipped footprint is stored from the bottom up
        const LAYER_INFO layerInfo{ LAYER_INFO::CLASS::ETCH,
                                    static_cast<uint8_t>( aBackSide ? layerCount - 1 - i : i ) };

        const PADSTACK_COMPONENT& antipad =
                aPadstack.GetLayerComponent( i, BLK_0x1C_PADSTACK::LAYER_COMP_SLOT::ANTIPAD );

        if( !m_layerMapper->IsNegativePlaneLayer( layerInfo ) )
            continue;

        const PCB_LAYER_ID layer = getLayer( layerInfo );
        const int          gap = antipadGap( antipad, drill );

        if( gap <= 0 )
            continue;

        if( aPad.GetAttribute() == PAD_ATTRIB::PTH )
        {
            aPad.SetUnconnectedLayerMode( UNCONNECTED_LAYER_MODE::REMOVE_EXCEPT_START_AND_END );

            for( PCB_LAYER_ID inner : LSET( LSET::InternalCuMask() & LSET::AllCuMask( layerCount ) ) )
            {
                // The size of a custom shape is only that of its anchor
                if( aPad.GetShape( inner ) == PAD_SHAPE::CUSTOM )
                    continue;

                const VECTOR2I size = aPad.GetSize( inner );
                const VECTOR2I offset = aPad.GetOffset( inner );

                noteRemovedAnnulus( std::min( ( size.x - drill.x ) / 2 - std::abs( offset.x ),
                                              ( size.y - drill.y ) / 2 - std::abs( offset.y ) ) );
            }
        }
        else
        {
            removeUnplatedCopper( aPad, layer );
        }

        if( aPad.GetNetCode() > NETINFO_LIST::UNCONNECTED )
        {
            m_antipads.push_back( { aPad.GetPosition(), aPad.GetNetCode(), layer, std::max( drill.x, drill.y ) / 2,
                                    gap } );
            continue;
        }

        // Without a net the pin never joins a plane, so its antipad can be cut out exactly
        if( std::unique_ptr<PADSTACK::COPPER_LAYER_PROPS> props = propsFromComponent( antipad, wxT( "antipad" ) ) )
        {
            if( aBackSide )
                MIRROR( props->shape.offset, VECTOR2I( 0, 0 ), FLIP_DIRECTION::LEFT_RIGHT );

            PAD cutout( aPad );
            cutout.Padstack().SetMode( PADSTACK::MODE::NORMAL );
            cutout.Padstack().CopperLayer( F_Cu ) = *props;
            cutout.TransformShapeToPolygon( m_planeVoids[layer], layer, 0, ARC_HIGH_DEF, ERROR_OUTSIDE );
        }
    }
}


void BOARD_BUILDER::removeUnplatedCopper( PAD& aPad, PCB_LAYER_ID aLayer )
{
    PADSTACK& padStack = aPad.Padstack();

    if( padStack.Mode() != PADSTACK::MODE::CUSTOM )
    {
        std::map<PCB_LAYER_ID, PADSTACK::COPPER_LAYER_PROPS> layerProps;

        for( PCB_LAYER_ID layer : LSET::AllCuMask( m_layerMapper->GetEtchLayerCount() ) )
            layerProps[layer] = padStack.CopperLayer( layer );

        padStack.SetMode( PADSTACK::MODE::CUSTOM );

        for( const auto& [layer, props] : layerProps )
        {
            padStack.CopperLayer( layer ) = props;

            // The copied props share their primitives, and each layer is transformed on its own
            padStack.ReplacePrimitives( props.custom_shapes, layer );
        }
    }

    // An unplated hole has no copper on the layers where its pad is the size of the drill
    PADSTACK::COPPER_LAYER_PROPS& props = padStack.CopperLayer( aLayer );
    props.shape = PADSTACK::SHAPE_PROPS();
    props.shape.shape = aPad.GetDrillShape() == PAD_DRILL_SHAPE::CIRCLE ? PAD_SHAPE::CIRCLE : PAD_SHAPE::OVAL;
    props.shape.size = aPad.GetDrillSize();
    props.custom_shapes.clear();
}


void BOARD_BUILDER::applyAntipads()
{
    for( ZONE* zone : m_board.Zones() )
    {
        if( zone->GetIsRuleArea() || !zone->NeedRefill() || m_existingZones.contains( zone ) )
            continue;

        const BOX2I        bbox = zone->GetBoundingBox();
        std::optional<int> clearance;

        // Zones have a single clearance, and the smallest antipad does not cut into the copper between larger ones
        for( const ANTIPAD& antipad : m_antipads )
        {
            if( antipad.netCode == zone->GetNetCode() || ( clearance && antipad.gap >= *clearance )
                || !zone->IsOnLayer( antipad.layer )
                || !bbox.GetInflated( antipad.holeRadius ).Contains( antipad.position )
                || !zone->Outline()->Collide( antipad.position, antipad.holeRadius ) )
            {
                continue;
            }

            clearance = antipad.gap;
        }

        if( clearance )
            zone->SetLocalClearance( clearance );
    }

    m_antipads.clear();

    // Tracks were spaced from the pads, which now leaves only the hole on the signal layers
    if( !m_appending && m_smallestAnnulus < std::numeric_limits<int>::max() )
    {
        BOARD_DESIGN_SETTINGS& bds = m_board.GetDesignSettings();
        int                    spacing = bds.m_NetSettings->GetDefaultNetclass()->GetClearance();

        for( const auto& [name, netclass] : bds.m_NetSettings->GetNetclasses() )
        {
            if( netclass->HasClearance() && netclass->GetClearance() > 0 )
                spacing = std::min( spacing, netclass->GetClearance() );
        }

        bds.m_HoleClearance = std::min( bds.m_HoleClearance, m_smallestAnnulus + spacing );
        wxLogTrace( traceAllegroBuilder, wxT( "Hole clearance %d from annulus %d and spacing %d" ),
                    bds.m_HoleClearance, m_smallestAnnulus, spacing );
    }
}


void BOARD_BUILDER::enablePadTeardrops()
{
    std::unordered_map<int, std::vector<ZONE*>> teardropsByNet;

    for( ZONE* zone : m_board.Zones() )
    {
        if( zone->IsTeardropArea() )
            teardropsByNet[zone->GetNetCode()].push_back( zone );
    }

    if( teardropsByNet.empty() )
        return;

    int padCount = 0;
    int viaCount = 0;

    for( FOOTPRINT* fp : m_board.Footprints() )
    {
        for( PAD* pad : fp->Pads() )
        {
            auto it = teardropsByNet.find( pad->GetNetCode() );

            if( it == teardropsByNet.end() )
                continue;

            for( ZONE* tdZone : it->second )
            {
                if( !pad->IsOnLayer( tdZone->GetLayer() ) )
                    continue;

                if( tdZone->Outline()->Contains( pad->GetPosition() ) )
                {
                    pad->SetTeardropsEnabled( true );
                    padCount++;
                    break;
                }
            }
        }
    }

    for( PCB_TRACK* track : m_board.Tracks() )
    {
        if( track->Type() != PCB_VIA_T )
            continue;

        PCB_VIA* via = static_cast<PCB_VIA*>( track );
        auto it = teardropsByNet.find( via->GetNetCode() );

        if( it == teardropsByNet.end() )
            continue;

        for( ZONE* tdZone : it->second )
        {
            if( !via->IsOnLayer( tdZone->GetLayer() ) )
                continue;

            if( tdZone->Outline()->Contains( via->GetPosition() ) )
            {
                via->SetTeardropsEnabled( true );
                viaCount++;
                break;
            }
        }
    }

    wxLogTrace( traceAllegroBuilder, "Enabled teardrops on %d pads and %d vias", padCount, viaCount );
}


bool BOARD_BUILDER::BuildBoard()
{
    wxLogTrace( traceAllegroBuilder, "Starting BuildBoard() - Phase 2 of Allegro import" );
    wxLogTrace( traceAllegroBuilder, "  Format version: %d (V172+ = %s)", static_cast<int>( m_brdDb.m_FmtVer ),
                ( m_brdDb.m_FmtVer >= FMT_VER::V_172 ) ? "yes" : "no" );
    wxLogTrace( traceAllegroBuilder, "  Allegro version string: %.60s", m_brdDb.m_Header->m_AllegroVersion.data() );

    if( m_progressReporter )
    {
        m_progressReporter->AddPhases( 4 );
        m_progressReporter->AdvancePhase( _( "Constructing caches" ) );
        m_progressReporter->KeepRefreshing();
    }

    PROF_TIMER buildTimer;

    wxLogTrace( traceAllegroBuilder, "Caching font definitions and setting up layers" );
    cacheFontDefs();
    wxLogTrace( traceAllegroPerf, wxT( "  cacheFontDefs: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    setupLayers();
    wxLogTrace( traceAllegroPerf, wxT( "  setupLayers: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    if( m_progressReporter )
    {
        m_progressReporter->AdvancePhase( _( "Creating nets" ) );
        m_progressReporter->KeepRefreshing();
    }

    createNets();
    wxLogTrace( traceAllegroPerf, wxT( "  createNets: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    if( m_progressReporter )
    {
        m_progressReporter->AdvancePhase( _( "Creating tracks" ) );
        m_progressReporter->KeepRefreshing();
    }

    createTracks();
    wxLogTrace( traceAllegroPerf, wxT( "  createTracks: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    if( m_progressReporter )
        m_progressReporter->KeepRefreshing();

    createBoardShapes();
    wxLogTrace( traceAllegroPerf, wxT( "  createBoardShapes: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    createBoardText();
    wxLogTrace( traceAllegroPerf, wxT( "  createBoardText: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    createZones();
    wxLogTrace( traceAllegroPerf, wxT( "  createZones: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    createTables();
    wxLogTrace( traceAllegroPerf, wxT( "  createTables: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    if( m_progressReporter )
        m_progressReporter->KeepRefreshing();

    applyZoneFills();
    wxLogTrace( traceAllegroPerf, wxT( "  applyZoneFills: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    applyConstraintSets();
    wxLogTrace( traceAllegroPerf, wxT( "  applyConstraintSets: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    applyNetConstraints();
    wxLogTrace( traceAllegroPerf, wxT( "  applyNetConstraints: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    applyMatchGroups();
    wxLogTrace( traceAllegroPerf, wxT( "  applyMatchGroups: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    if( m_progressReporter )
    {
        m_progressReporter->AdvancePhase( _( "Converting footprints" ) );
        m_progressReporter->KeepRefreshing();
    }

    TYPED_LL_WALKER<BLK_0x2B_FOOTPRINT_DEF> fpWalker( m_brdDb.m_Header->m_LL_0x2B, m_brdDb );
    std::vector<BOARD_ITEM*>                bulkAddedItems;

    THROTTLE refreshThrottle( std::chrono::milliseconds( 100 ) );

    for( const BLK_0x2B_FOOTPRINT_DEF& fpBlock : fpWalker )
    {
        TYPED_LL_WALKER<BLK_0x2D_FOOTPRINT_INST> instWalker( fpBlock.m_FirstInstPtr, fpBlock.m_Key, m_brdDb,
                                                             MISMATCH_POLICY::REPORT );
        instWalker.SetMismatchReporter(
                [this, &fpBlock]( uint8_t aType, const BLOCK_BASE& )
                {
                    m_reporter.Report( wxString::Format( "Unexpected object of type %#04x found in footprint %#010x",
                                                         aType,
                                                         fpBlock.m_Key ),
                                       RPT_SEVERITY_ERROR );
                } );

        // A definition's own field chain ends at the definition itself
        const FILE_HEADER::LINKED_LIST modelFields{ .m_Tail = fpBlock.m_Key, .m_Head = fpBlock.m_FieldPtr };

        const std::optional<FP_3DMODEL> model3D = build3DModel( m_brdDb, modelFields );

        LIB_ID fpId;
        fpId.SetLibItemName( LIB_ID::FixIllegalLibItemChars( m_brdDb.GetString( fpBlock.m_FpStrRef ).utf8_string() ) );

        for( const BLK_0x2D_FOOTPRINT_INST& inst : instWalker )
        {
            std::unique_ptr<FOOTPRINT> fp = buildFootprint( inst );

            if( fp )
            {
                fp->SetFPID( fpId );

                if( model3D.has_value() )
                    fp->Models().push_back( *model3D );

                stampIds( *fp, inst.m_Key );
                bulkAddedItems.push_back( fp.get() );
                m_board.Add( fp.release(), ADD_MODE::BULK_APPEND, true );
            }
            else
            {
                m_reporter.Report( wxString::Format( "Failed to construct footprint for 0x2D key %#010x", inst.m_Key ),
                                   RPT_SEVERITY_ERROR );
            }

            if( m_progressReporter && refreshThrottle.Ready() )
                m_progressReporter->KeepRefreshing();
        }
    }

    wxLogTrace( traceAllegroPerf, wxT( "  convertFootprints (%zu footprints): %.3f ms" ), //format:allow
                bulkAddedItems.size(), buildTimer.msecs( true ) );

    if( !bulkAddedItems.empty() )
        m_board.FinalizeBulkAdd( bulkAddedItems );

    wxLogTrace( traceAllegroPerf, wxT( "  FinalizeBulkAdd: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow
    wxLogTrace( traceAllegroBuilder, "Converted %zu footprints", bulkAddedItems.size() );

    // the footprints have added their voids by now
    applyAntipads();
    createPlaneVoidAreas( m_board );

    enablePadTeardrops();
    wxLogTrace( traceAllegroPerf, wxT( "  enablePadTeardrops: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow
    wxLogTrace( traceAllegroPerf, wxT( "  Phase 2 total: %.3f ms" ), buildTimer.msecs() ); //format:allow

    wxLogTrace( traceAllegroBuilder, "Board construction completed successfully" );
    return true;
}


/**
 * A package symbol drawing carries a frame and a title block on the board-level classes.
 * Neither is part of the footprint, so they are left out.
 */
static bool isDrawingDecoration( const LAYER_INFO& aLayerInfo )
{
    return aLayerInfo.m_Class == LAYER_INFO::CLASS::BOARD_GEOMETRY
           || aLayerInfo.m_Class == LAYER_INFO::CLASS::DRAWING_FORMAT;
}


wxString BOARD_BUILDER::getPinNumber( uint32_t a0x30Key ) const
{
    if( a0x30Key == 0 )
        return wxEmptyString;

    const BLOCK_BASE* textBlock = m_brdDb.GetObjectByKey( a0x30Key );

    // m_PtrX30 heads the chain of the pin's text objects and properties. A pin with no
    // number text has only whatever other properties it has.
    if( !textBlock || textBlock->GetBlockType() != BLK_0x30_STR_WRAPPER::BLOCK_TYPE_CODE )
        return wxEmptyString;

    const BLK_0x30_STR_WRAPPER& wrapper = BlockDataAs<BLK_0x30_STR_WRAPPER>( *textBlock );

    const BLOCK_BASE* strBlock = m_brdDb.GetObjectByKey( wrapper.m_StrGraphicPtr );

    if( !strBlock || strBlock->GetBlockType() != BLK_0x31_SGRAPHIC::BLOCK_TYPE_CODE )
        return wxEmptyString;

    return BlockDataAs<BLK_0x31_SGRAPHIC>( *strBlock ).m_Value;
}


int BOARD_BUILDER::addPadsFromPadstack( FOOTPRINT& aFp, const BLK_0x1C_PADSTACK& aPadstack, const wxString& aPadName,
                                        int aNetCode, bool aBackSide, const VECTOR2I& aLocalPos,
                                        const EDA_ANGLE& aLocalRot, GRAPHIC_DEDUP* aDedup )
{
    std::vector<std::unique_ptr<BOARD_ITEM>> padItems = buildPadItems( aPadstack, aFp, aPadName, aNetCode, aBackSide );

    int added = 0;

    for( std::unique_ptr<BOARD_ITEM>& item : padItems )
    {
        if( item->Type() == PCB_PAD_T )
        {
            PAD* pad = static_cast<PAD*>( item.get() );
            pad->SetFPRelativeOrientation( aLocalRot );
        }

        // Use SetFPRelativePosition/Orientation to let KiCad handle the transform to
        // board-absolute coordinates (rotating by FP orientation and adding FP position).
        item->SetFPRelativePosition( aLocalPos );

        if( aDedup && !aDedup->IsFirst( item.get() ) )
            continue;

        if( item->Type() == PCB_PAD_T )
            m_padSources[static_cast<PAD*>( item.get() )] = &aPadstack;

        aFp.Add( item.release() );
        added++;
    }

    return added;
}


std::unordered_set<uint32_t> BOARD_BUILDER::buildPadsFromPins( FOOTPRINT& aFp )
{
    /*
     * A package symbol places its pads as 0x29 PIN objects, each with its own padstack and
     * footprint-local position, rather than as 0x32 placed pads.
    */

    std::unordered_set<uint32_t> pinNumberTextKeys;

    int padCount = 0;
    int pinCount = 0;

    for( const std::unique_ptr<BLOCK_BASE>& block : m_brdDb.m_Blocks )
    {
        if( block->GetBlockType() != BLK_0x29_PIN::BLOCK_TYPE_CODE )
            continue;

        const BLK_0x29_PIN& pin = BlockDataAs<BLK_0x29_PIN>( *block );

        pinCount++;

        const BLK_0x1C_PADSTACK* padstack = expectBlockByKey<BLK_0x1C_PADSTACK>( pin.m_PtrPadstack );

        if( !padstack )
        {
            m_reporter.Report( wxString::Format( "Skipping pin with missing padstack: key=%u", pin.m_PtrPadstack ),
                               RPT_SEVERITY_WARNING );
            continue;
        }

        // This pin has a number text if m_PtrX30 is non-zero
        // Keep it so we can skip adding actual text items for this pin later when we
        // encounter the same text via the text list walker.
        if( pin.m_PtrX30 != 0 )
            pinNumberTextKeys.insert( pin.m_PtrX30 );

        padCount += addPadsFromPadstack( aFp, *padstack, getPinNumber( pin.m_PtrX30 ), NETINFO_LIST::UNCONNECTED, false,
                                         scale( VECTOR2I{ pin.m_Coord1, pin.m_Coord2 } ),
                                         fromMillidegrees( pin.m_Rotation ) );
    }

    wxLogTrace( traceAllegroBuilder, "Built %d pads from %d pins", padCount, pinCount );
    return pinNumberTextKeys;
}


std::unique_ptr<FOOTPRINT> BOARD_BUILDER::BuildFootprint()
{
    wxLogTrace( traceAllegroBuilder, "Building footprint from package symbol drawing" );
    wxLogTrace( traceAllegroBuilder, "  Format version: %d", static_cast<int>( m_brdDb.m_FmtVer ) );

    PROF_TIMER buildTimer;

    wxLogTrace( traceAllegroBuilder, "Caching font definitions and setting up layers" );
    cacheFontDefs();
    wxLogTrace( traceAllegroPerf, wxT( "  cacheFontDefs: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    setupLayers();
    wxLogTrace( traceAllegroPerf, wxT( "  setupLayers: %.3f ms" ), buildTimer.msecs( true ) ); //format:allow

    std::unique_ptr<FOOTPRINT> fp = std::make_unique<FOOTPRINT>( &m_board );

    // Build the footprint's pads from its pins
    std::unordered_set<uint32_t> pinNumberTexts = buildPadsFromPins( *fp );

    // Drop duplicate graphics on different layers within the footprint.
    GRAPHIC_DEDUP fpGraphics;

    TYPED_LL_WALKER<BLK_0x14_GRAPHIC> graphicsWalker{ m_brdDb.m_Header->m_LL_0x14, m_brdDb,
                                                      MISMATCH_POLICY::LOG_TRACE };

    for( const BLK_0x14_GRAPHIC& graphics : graphicsWalker )
    {
        // Skip graphics that we don't have place for
        // We could put these on a private layer, but drop for now.
        if( isDrawingDecoration( graphics.m_Layer ) )
            continue;

        std::vector<std::unique_ptr<PCB_SHAPE>> shapes = buildShapes( graphics, *fp );

        for( std::unique_ptr<PCB_SHAPE>& shape : shapes )
        {
            if( fpGraphics.IsFirst( shape.get() ) )
                fp->Add( shape.release() );
        }
    }

    ZONE_FILL_HANDLER zoneFillHandler;

    const auto handleShapeList = [&]( const FILE_HEADER::LINKED_LIST& aList )
    {
        LL_WALKER shapeWalker{ aList, m_brdDb };

        for( const BLOCK_BASE* block : shapeWalker )
        {
            std::optional<LAYER_INFO> layerInfo = tryLayerFromBlock( *block );

            if( !layerInfo.has_value() || isDrawingDecoration( *layerInfo ) )
                continue;

            // Keepouts and constraint regions are rule areas in a KiCad footprint
            if( layerIsZone( *layerInfo ) )
            {
                std::unique_ptr<ZONE> zone = buildZone( *block, {}, zoneFillHandler, *fp );

                if( zone )
                    fp->Add( zone.release() );

                continue;
            }

            std::vector<std::unique_ptr<BOARD_ITEM>> items = buildGraphicItems( *block, *fp );

            for( std::unique_ptr<BOARD_ITEM>& item : items )
            {
                if( fpGraphics.IsFirst( item.get() ) )
                    fp->Add( item.release() );
            }
        }
    };

    handleShapeList( m_brdDb.m_Header->m_LL_Shapes );
    handleShapeList( m_brdDb.m_Header->m_LL_0x24_0x28 );

    // Deal with any collected zone fills (assuming footprints can even have filled zones)
    zoneFillHandler.ProcessPolygons( true );

    // Collect the texts we will import, skipping the ones that are not footprint content.
    std::vector<const BLK_0x30_STR_WRAPPER*> texts;

    TYPED_LL_WALKER<BLK_0x30_STR_WRAPPER> textWalker{ m_brdDb.m_Header->m_LL_0x03_0x30, m_brdDb,
                                                      MISMATCH_POLICY::LOG_TRACE };

    for( const BLK_0x30_STR_WRAPPER& strWrapper : textWalker )
    {
        // Pin numbers are text in .dra files but included as pad numbers in KiCad
        if( pinNumberTexts.count( strWrapper.m_Key ) )
            continue;

        if( isDrawingDecoration( strWrapper.m_Layer ) )
            continue;

        texts.push_back( &strWrapper );
    }

    // Pick which text owns the REFERENCE and VALUE fields, as the placed-footprint path does.
    // A package symbol drawing has no placed instance, so it is never flipped and everything in
    // it counts as being on the top side.
    FIELD_OWNER refDesOwner;
    FIELD_OWNER valueOwner;

    for( const BLK_0x30_STR_WRAPPER* strWrapper : texts )
        considerFieldCandidate( *strWrapper, false, refDesOwner, valueOwner );

    // Allegro drawings carry refdes patterns like "P*", but KiCad uses REF** (and the
    // prefix lives in the symbol)
    fp->SetReference( wxS( "REF**" ) );

    for( const BLK_0x30_STR_WRAPPER* strWrapper : texts )
        addFootprintText( *fp, fpGraphics, *strWrapper, refDesOwner.m_Key, valueOwner.m_Key );

    // A package symbol has 3D model data as top-level fields in the drawing
    const FILE_HEADER::LINKED_LIST& topLevelFields = m_brdDb.m_Header->m_LL_0x03_0x30;

    if( std::optional<FP_3DMODEL> model3D = build3DModel( m_brdDb, topLevelFields ) )
    {
        fp->Models().push_back( *model3D );
    }

    // Allegro seems to have no footprint-level mounting style, so derive it from the pads
    // like the Altium importer does.
    fp->SetAttributes( fp->GetAttributes() | fp->GetLikelyAttribute() );

    if( fp->Pads().empty() && fp->GraphicalItems().empty() && fp->Zones().empty() )
    {
        m_reporter.Report( _( "The drawing file contains no footprint items" ), RPT_SEVERITY_ERROR );
        return nullptr;
    }

    createPlaneVoidAreas( *fp );

    wxLogTrace( traceAllegroBuilder, "Footprint built with %zu pads and %zu graphical items", fp->Pads().size(),
                fp->GraphicalItems().size() );

    return fp;
}
