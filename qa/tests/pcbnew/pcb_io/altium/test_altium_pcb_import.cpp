/*
 * This program source code file is part of KiCad, a free EDA CAD application.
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

/**
 * @file test_altium_pcb_import.cpp
 * Test suite for import of Altium PCB files
 */

#include <pcbnew_utils/board_test_utils.h>
#include <pcbnew_utils/board_file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <pcbnew/pcb_io/altium/pcb_io_altium_designer.h>
#include <pcbnew/pcb_io/altium/pcb_io_altium_circuit_studio.h>
#include <pcbnew/pcb_io/altium/altium_pcb.h>
#include <pcbnew/pcb_io/altium/altium_pcb_compound_file.h>
#include <pcbnew/pcb_io/altium/altium_parser_pcb.h>

#include <base_units.h>
#include <compoundfilereader.h>

#include <board.h>
#include <convert_shape_list_to_polygon.h>
#include <board_design_settings.h>
#include <board_design_settings_defaults.h>
#include <footprint.h>
#include <board_stackup_manager/board_stackup.h>
#include <common.h>
#include <core/utf8.h>
#include <eda_text.h>
#include <embedded_files.h>
#include <ki_exception.h>
#include <netinfo.h>
#include <netclass.h>
#include <pad.h>
#include <pcb_track.h>
#include <pcb_shape.h>
#include <pcb_3d_body.h>
#include <3d_rendering/3d_placeholder_utils.h>
#include <pcb_generator.h>
#include <generators/pcb_tuning_pattern.h>
#include <geometry/shape_line_chain.h>
#include <project.h>
#include <pcb_text.h>
#include <pcb_textbox.h>
#include <project/net_settings.h>
#include <settings/settings_manager.h>
#include <zone.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>


/**
 * Build a ComponentBodies6 record carrying @p aProperties, for the body kinds no test file
 * holds.
 *
 * @param aWithOutlineBlock appends the trailing point count, which a record may also do without.
 * @param aTotalSize receives the buffer size, which runs past the record the way a stream of
 *                   several records does.
 */
static std::unique_ptr<char[]> makeComponentBodyRecord( const std::string& aProperties, bool aWithOutlineBlock,
                                                        size_t&                                       aTotalSize,
                                                        const std::vector<std::pair<double, double>>& aOutline = {} )
{
    const uint32_t propertiesSize = static_cast<uint32_t>( aProperties.size() + 1 );
    const uint32_t outlineSize =
            aWithOutlineBlock ? static_cast<uint32_t>( sizeof( uint32_t ) + aOutline.size() * 2 * sizeof( double ) )
                              : 0;
    const uint32_t subrecordSize = 7 + 2 + 9 + sizeof( propertiesSize ) + propertiesSize + outlineSize;
    const size_t   recordSize = 1 + sizeof( subrecordSize ) + subrecordSize;

    aTotalSize = recordSize + sizeof( uint64_t );

    std::unique_ptr<char[]> content = std::make_unique<char[]>( aTotalSize );
    size_t                  offset = 0;

    auto append = [&]( auto aValue )
    {
        std::memcpy( content.get() + offset, &aValue, sizeof( aValue ) );
        offset += sizeof( aValue );
    };

    append( static_cast<uint8_t>( ALTIUM_RECORD::MODEL ) );
    append( subrecordSize );
    offset += 7;
    append( uint16_t{ 0 } ); // component
    offset += 9;
    append( propertiesSize );
    std::memcpy( content.get() + offset, aProperties.c_str(), propertiesSize );
    offset += propertiesSize;

    if( aWithOutlineBlock )
    {
        append( static_cast<uint32_t>( aOutline.size() ) );

        for( const auto& [x, y] : aOutline )
        {
            append( x );
            append( y );
        }
    }

    BOOST_REQUIRE_EQUAL( offset, recordSize );

    return content;
}


struct ALTIUM_PCB_IMPORT_FIXTURE
{
    ALTIUM_PCB_IMPORT_FIXTURE() = default;

    static void parseExtendedPrimitiveInformation( ALTIUM_PCB& aImporter, const ALTIUM_PCB_COMPOUND_FILE& aFile,
                                                   const CFB::COMPOUND_FILE_ENTRY* aEntry )
    {
        aImporter.ParseExtendedPrimitiveInformationData( aFile, aEntry );
    }

    static std::vector<std::pair<PCB_LAYER_ID, int>> getMaskExpansions( ALTIUM_PCB& aImporter, ALTIUM_RECORD aType,
                                                                        int aPrimitiveIndex, ALTIUM_LAYER aLayer )
    {
        return aImporter.HelperGetSolderAndPasteMaskExpansions( aType, aPrimitiveIndex, aLayer );
    }

    static void convertConnectedArc( ALTIUM_PCB& aImporter, const AARC6& aArc, PCB_LAYER_ID aLayer )
    {
        aImporter.m_altiumToKicadNetcodes = { NETINFO_LIST::UNCONNECTED };
        aImporter.ConvertArcs6ToBoardItemOnLayer( aArc, aLayer );
    }

    static std::vector<const ZONE*> collectRuleAreas( const BOARD& aBoard )
    {
        std::vector<const ZONE*> ruleAreas;

        for( const ZONE* zone : aBoard.Zones() )
        {
            if( zone->GetIsRuleArea() )
                ruleAreas.push_back( zone );
        }

        for( const FOOTPRINT* footprint : aBoard.Footprints() )
        {
            for( const ZONE* zone : footprint->Zones() )
            {
                if( zone->GetIsRuleArea() )
                    ruleAreas.push_back( zone );
            }
        }

        return ruleAreas;
    }

    static int getNetCode( ALTIUM_PCB& aImporter, const std::vector<int>& aNetcodes, uint16_t aId )
    {
        aImporter.m_altiumToKicadNetcodes = aNetcodes;
        return aImporter.GetNetCode( aId );
    }

    static bool convertBodyToExtrusion( ALTIUM_PCB& aImporter, FOOTPRINT* aFootprint, const ACOMPONENTBODY6& aElem )
    {
        return aImporter.HelperConvertBody6ToExtrusion( aFootprint, aElem );
    }

    static void convertShapedBodies( ALTIUM_PCB& aImporter, FOOTPRINT* aFootprint,
                                     const std::vector<ACOMPONENTBODY6>& aBodies )
    {
        std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE> file;

        aImporter.HelperConvertShapedBodies( aFootprint, aBodies, VECTOR2I( 0, 0 ), DEFAULT_BOARD_THICKNESS_MM, file );
    }

    /// Return the contents of the model a conversion generated, which is not compressed yet.
    static std::vector<char> generatedModelData( FOOTPRINT& aFootprint )
    {
        for( const auto& [name, file] : aFootprint.GetEmbeddedFiles()->EmbeddedFileMap() )
        {
            if( name.StartsWith( wxT( "altium_body_" ) ) )
                return file->decompressedData;
        }

        return {};
    }

    static void fillMechanicalLayers( ALTIUM_PCB& aImporter, const std::vector<ABOARD6_LAYER_STACKUP>& aStackup )
    {
        aImporter.HelperFillMechanicalLayerAssignments( aStackup );
    }

    static PCB_LAYER_ID bodyOutlineLayer( ALTIUM_PCB& aImporter ) { return aImporter.HelperGetBodyOutlineLayer(); }

    PCB_IO_ALTIUM_DESIGNER m_altiumPlugin;
};


BOOST_FIXTURE_TEST_SUITE( AltiumPcbImport, ALTIUM_PCB_IMPORT_FIXTURE )


// An Altium net id equal to the number of known nets used to index one past the end
BOOST_AUTO_TEST_CASE( NetCodeRejectsIdPastEnd )
{
    BOARD                 board;
    LAYER_MAPPING_HANDLER layerMappingHandler;
    ALTIUM_PCB            importer( &board, nullptr, layerMappingHandler );

    const std::vector<int> netcodes = { 1, 2, 3 };

    BOOST_CHECK_EQUAL( getNetCode( importer, netcodes, 2 ), 3 );
    BOOST_CHECK_THROW( getNetCode( importer, netcodes, 3 ), IO_ERROR );
    BOOST_CHECK_EQUAL( getNetCode( importer, netcodes, ALTIUM_NET_UNCONNECTED ),
                       NETINFO_LIST::UNCONNECTED );
}


BOOST_AUTO_TEST_CASE( DimensionBoldPropertyParsing )
{
    std::string properties = "|BOLD=TRUE|TEXTLINEWIDTH=6mil";
    properties.push_back( '\0' );

    const uint16_t recordHeader = 1;
    const uint32_t propertySize = static_cast<uint32_t>( properties.size() );
    const size_t   recordSize = sizeof( recordHeader ) + sizeof( propertySize ) + properties.size();

    std::unique_ptr<char[]> content = std::make_unique<char[]>( recordSize );

    std::memcpy( content.get(), &recordHeader, sizeof( recordHeader ) );
    std::memcpy( content.get() + sizeof( recordHeader ), &propertySize, sizeof( propertySize ) );
    std::memcpy( content.get() + sizeof( recordHeader ) + sizeof( propertySize ), properties.data(),
                 properties.size() );

    ALTIUM_BINARY_PARSER reader( content, recordSize );
    ADIMENSION6          dimension( reader );

    BOOST_CHECK( dimension.textbold );
    BOOST_CHECK_EQUAL( dimension.textlinewidth, pcbIUScale.mmToIU( 0.1524 ) );
    BOOST_CHECK( !reader.HasParsingError() );
    BOOST_CHECK_EQUAL( reader.GetRemainingBytes(), 0 );
}


// Altium stores no per-component mounting style, so derive it from the pads.  Leaving it unset
// drops every footprint from SMD-only placement files and from ODB++/IPC-2581 mount type
BOOST_AUTO_TEST_CASE( FootprintMountingStyleDerivedFromPads )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/HiFive/HiFive1.B01.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );
    BOOST_REQUIRE( board );
    BOOST_REQUIRE( !board->Footprints().empty() );

    int smd = 0;
    int throughHole = 0;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        const int expected = footprint->GetLikelyAttribute();
        const int actual = footprint->GetAttributes() & ( FP_SMD | FP_THROUGH_HOLE );

        // Matching the footprint checker's own heuristic is what keeps DRC from reporting a type
        // mismatch on every footprint we just imported
        BOOST_CHECK_MESSAGE( actual == expected,
                             wxString::Format( wxT( "Footprint %s has mounting style %d, expected %d" ),
                                               footprint->GetReference(), actual, expected ) );

        if( expected == FP_SMD )
            smd++;
        else if( expected == FP_THROUGH_HOLE )
            throughHole++;
    }

    // Guard against the loop above passing because nothing was classified at all
    BOOST_CHECK_GT( smd, 0 );
    BOOST_CHECK_GT( throughHole, 0 );
}


/**
 * An Altium component body that is a plain extrusion or an upright cylinder carries its own
 * outline, which KiCad can extrude. Before this, every one of them was dropped: the body is
 * not an embedded model, so the import had nothing to attach to the footprint.
 *
 * HiFive1.B01.PcbDoc holds 112 extruded bodies, one per component.
 */
BOOST_AUTO_TEST_CASE( ExtrudedComponentBodiesBecomeExtrudedBodies )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/HiFive/HiFive1.B01.PcbDoc";

    WX_STRING_REPORTER reporter;

    m_altiumPlugin.SetReporter( &reporter );

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );
    BOOST_REQUIRE( board );

    int          bodies = 0;
    PCB_LAYER_ID outlineLayer = UNDEFINED_LAYER;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        if( !footprint->HasBody() )
            continue;

        bodies++;

        const EXTRUDED_3D_BODY* body = footprint->GetBody()->GetExtruded();

        // The outlines are drawn on a layer of the import's own choosing, and every body uses
        // the same one
        BOOST_REQUIRE( IsUserDefinedLayer( body->m_layer ) );

        if( outlineLayer == UNDEFINED_LAYER )
            outlineLayer = body->m_layer;

        BOOST_CHECK_EQUAL( body->m_layer, outlineLayer );
        BOOST_CHECK_GT( body->m_height, body->m_standoff );

        // A body naming a layer that holds no outline falls back to the placeholder, so the
        // import has to put the shape where the body says it is
        SHAPE_POLY_SET outline;
        BOOST_CHECK_MESSAGE(
                GetExtrusionOutline( footprint, outline ) && outline.OutlineCount() > 0,
                wxString::Format( wxT( "Footprint %s has a body with no outline" ), footprint->GetReference() ) );
    }

    BOOST_CHECK_EQUAL( bodies, 112 );
    BOOST_REQUIRE( outlineLayer != UNDEFINED_LAYER );

    // Items on a disabled layer are invisible and the layer cannot be renamed
    BOOST_CHECK( board->IsLayerEnabled( outlineLayer ) );
    BOOST_CHECK_EQUAL( board->GetLayerName( outlineLayer ), wxT( "3D Body Outlines" ) );

    // The outlines are drawing that was not in the Altium file, so the import says where it put
    // them
    BOOST_CHECK( reporter.GetMessages().Contains( board->GetLayerName( outlineLayer ) ) );

    // U3 is an LQFP-64 sitting on the board, 13.45 mm across and 1.6 mm tall
    FOOTPRINT* u3 = board->FindFootprintByReference( wxT( "U3" ) );

    BOOST_REQUIRE( u3 );
    BOOST_REQUIRE( u3->HasBody() );
    BOOST_CHECK_EQUAL( u3->GetBody()->GetExtruded()->m_height, pcbIUScale.mmToIU( 1.6 ) );
    BOOST_CHECK_EQUAL( u3->GetBody()->GetExtruded()->m_standoff, 0 );

    SHAPE_POLY_SET u3Outline;

    BOOST_REQUIRE( GetExtrusionOutline( u3, u3Outline ) );
    BOOST_CHECK_EQUAL( u3Outline.OutlineCount(), 1 );
    BOOST_CHECK_CLOSE( pcbIUScale.IUTomm( u3Outline.BBox().GetWidth() ), 13.45, 1.0 );
    BOOST_CHECK_CLOSE( pcbIUScale.IUTomm( u3Outline.BBox().GetHeight() ), 13.45, 1.0 );
}


/**
 * The outlines of extruded bodies are drawn on a user layer the import keeps for them, so it
 * has to pick one the file is not using. Loading a single footprint from a library has no
 * board to ask, and a mechanical layer whose kind the stackup does not name reaches its user
 * layer through GetKicadLayer() alone, with nothing in the layer map to show for it.
 */
BOOST_AUTO_TEST_CASE( BodyOutlineLayerAvoidsTheMechanicalLayers )
{
    // Mechanical 1 maps to User.1, and this stackup gives it no kind, which is what keeps it
    // out of the layer map
    const std::map<wxString, wxString> noProperties;
    std::vector<ABOARD6_LAYER_STACKUP> stackup;

    stackup.emplace_back( noProperties, wxT( "LAYER1" ), static_cast<uint32_t>( ALTIUM_LAYER::MECHANICAL_1 ) );

    BOOST_REQUIRE( stackup.front().mechenabled );
    BOOST_REQUIRE( stackup.front().mechkind == ALTIUM_MECHKIND::UNKNOWN );

    LAYER_MAPPING_HANDLER layerMappingHandler;
    ALTIUM_PCB            importer( nullptr, nullptr, layerMappingHandler, nullptr, wxT( "lib" ), wxT( "fp" ) );

    fillMechanicalLayers( importer, stackup );

    const PCB_LAYER_ID outlineLayer = bodyOutlineLayer( importer );

    BOOST_CHECK( IsUserDefinedLayer( outlineLayer ) );
    BOOST_CHECK( outlineLayer != User_1 );
}


BOOST_AUTO_TEST_CASE( GeneratedBodyModelSitsOnItsStandoff )
{
    BOARD                 board;
    LAYER_MAPPING_HANDLER layerMappingHandler;
    ALTIUM_PCB            importer( &board, nullptr, layerMappingHandler );

    auto sphereAt = [&]( const std::string& aStandoff )
    {
        size_t                  totalSize = 0;
        std::unique_ptr<char[]> content = makeComponentBodyRecord(
                "|MODEL.MODELTYPE=3|MODEL.SPHERE.RADIUS=19.685mil|STANDOFFHEIGHT=" + aStandoff, true, totalSize );

        ALTIUM_BINARY_PARSER reader( content, totalSize );
        ACOMPONENTBODY6      sphere( reader );

        BOOST_REQUIRE( !reader.HasParsingError() );

        FOOTPRINT footprint( &board );

        convertShapedBodies( importer, &footprint, { sphere } );

        std::vector<char> stepData = generatedModelData( footprint );

        BOOST_REQUIRE( !stepData.empty() );

        return stepData;
    };

    BOOST_CHECK( sphereAt( "0mil" ) != sphereAt( "39.37mil" ) );
}


/**
 * A body turned out of the board plane cannot become an extruded body, which stands upright, so it
 * is built as a model. The turn has to reach the geometry, because the placement of a generated
 * model carries no rotation of its own.
 */
BOOST_AUTO_TEST_CASE( TiltedBodyIsTurnedInTheGeneratedModel )
{
    BOARD                 board;
    LAYER_MAPPING_HANDLER layerMappingHandler;
    ALTIUM_PCB            importer( &board, nullptr, layerMappingHandler );

    size_t                  totalSize = 0;
    std::unique_ptr<char[]> content = makeComponentBodyRecord( "|MODEL.MODELTYPE=2|MODEL.CYLINDER.RADIUS=19.685mil"
                                                               "|MODEL.CYLINDER.HEIGHT=39.37mil|STANDOFFHEIGHT=0mil"
                                                               "|MODEL.3D.ROTX=30.000",
                                                               true, totalSize );

    ALTIUM_BINARY_PARSER reader( content, totalSize );
    ACOMPONENTBODY6      cylinder( reader );

    BOOST_REQUIRE( !reader.HasParsingError() );

    FOOTPRINT footprint( &board );

    convertShapedBodies( importer, &footprint, { cylinder } );

    const std::vector<char> stepData = generatedModelData( footprint );

    BOOST_REQUIRE( !stepData.empty() );

    // A cylinder's axis is the direction the model is built along, so the turn can be read off it.
    // The y axis points the other way in a model than it does on the board.
    const VECTOR3D    expected( 0.0, -std::sin( DEG2RAD( 30.0 ) ), std::cos( DEG2RAD( 30.0 ) ) );
    const std::string step( stepData.begin(), stepData.end() );

    bool turned = false;

    for( size_t at = step.find( "DIRECTION" ); at != std::string::npos; at = step.find( "DIRECTION", at + 1 ) )
    {
        VECTOR3D axis;

        if( std::sscanf( step.c_str() + at, "DIRECTION('',(%lf,%lf,%lf))", &axis.x, &axis.y, &axis.z ) != 3 )
            continue;

        if( std::abs( axis.x - expected.x ) < 1e-6 && std::abs( axis.y - expected.y ) < 1e-6
            && std::abs( axis.z - expected.z ) < 1e-6 )
        {
            turned = true;
            break;
        }
    }

    BOOST_CHECK( turned );

    // The geometry carries the turn, so the placement must not turn the model a second time
    BOOST_REQUIRE_EQUAL( footprint.Models().size(), 1 );
    BOOST_CHECK_EQUAL( footprint.Models().front().m_Rotation.x, 0.0 );
    BOOST_CHECK_EQUAL( footprint.Models().front().m_Rotation.y, 0.0 );
}


/**
 * A ComponentBodies6 record that ends at its properties, with no outline block behind them.
 * Reading the point count regardless walks past the end of the subrecord, which the parser
 * reports as a broken stream, and the whole board fails to load.
 */
BOOST_AUTO_TEST_CASE( BodyRecordWithoutOutlineBlockStillLoads )
{
    size_t                  totalSize = 0;
    std::unique_ptr<char[]> content =
            makeComponentBodyRecord( "|MODEL.MODELTYPE=2|MODEL.CYLINDER.RADIUS=19.685mil", false, totalSize );

    ALTIUM_BINARY_PARSER             reader( content, totalSize );
    std::unique_ptr<ACOMPONENTBODY6> body;

    BOOST_CHECK_NO_THROW( body = std::make_unique<ACOMPONENTBODY6>( reader ) );
    BOOST_REQUIRE( body );
    BOOST_CHECK( !reader.HasParsingError() );
    BOOST_CHECK( body->modelOutline.empty() );

    // The record parsed as a whole, not just as far as the missing block
    BOOST_CHECK( body->modelType == ALTIUM_MODEL_TYPE::CYLINDER );
    BOOST_CHECK_EQUAL( body->modelCylinderRadius, pcbIUScale.mmToIU( 0.5 ) );
}


/**
 * Two lengths that each fit a coordinate can still overflow one when added, and the import adds
 * a standoff to a height. A record carrying such a pair keeps no dimensions at all.
 */
BOOST_AUTO_TEST_CASE( BodyHeightsThatOverflowTogetherAreDropped )
{
    // 59055 mil is 1.5 m, which fits a coordinate on its own and not twice over
    size_t                  totalSize = 0;
    std::unique_ptr<char[]> content = makeComponentBodyRecord( "|MODEL.MODELTYPE=2|MODEL.CYLINDER.RADIUS=19.685mil"
                                                               "|MODEL.CYLINDER.HEIGHT=59055mil"
                                                               "|STANDOFFHEIGHT=59055mil",
                                                               true, totalSize );

    ALTIUM_BINARY_PARSER reader( content, totalSize );
    ACOMPONENTBODY6      body( reader );

    BOOST_REQUIRE( !reader.HasParsingError() );
    BOOST_CHECK_EQUAL( body.standoff_height, 0 );
    BOOST_CHECK_EQUAL( body.modelCylinderHeight, 0 );
    BOOST_CHECK_EQUAL( body.modelCylinderRadius, 0 );
}


/**
 * A footprint keeps an extruded body by its overall height and drops it on save when that is
 * not above the board, so a body sitting entirely below the board cannot be kept as one: it
 * would show in the 3D viewer and in both exporters and then be gone on reload.
 */
BOOST_AUTO_TEST_CASE( BodyBelowTheBoardBecomesAModel )
{
    // A square, half a millimetre under the board and a quarter of one thick
    const std::vector<std::pair<double, double>> outline = {
        { 0.0, 0.0 }, { 393700.0, 0.0 }, { 393700.0, 393700.0 }, { 0.0, 393700.0 }
    };

    size_t                  totalSize = 0;
    std::unique_ptr<char[]> content = makeComponentBodyRecord( "|MODEL.MODELTYPE=0|MODEL.EXTRUDED.MINZ=-19.685mil"
                                                               "|MODEL.EXTRUDED.MAXZ=-9.8425mil|BODYCOLOR3D=8421504",
                                                               true, totalSize, outline );

    ALTIUM_BINARY_PARSER reader( content, totalSize );
    ACOMPONENTBODY6      body( reader );

    BOOST_REQUIRE( !reader.HasParsingError() );
    BOOST_REQUIRE_EQUAL( body.modelOutline.size(), 4 );
    BOOST_REQUIRE_LT( body.modelExtrudedMaxZ, 0 );
    BOOST_REQUIRE_GT( body.modelExtrudedMaxZ, body.modelExtrudedMinZ );

    BOARD                 board;
    LAYER_MAPPING_HANDLER layerMappingHandler;
    ALTIUM_PCB            importer( &board, nullptr, layerMappingHandler );
    FOOTPRINT             footprint( &board );

    BOOST_CHECK( !convertBodyToExtrusion( importer, &footprint, body ) );
    BOOST_CHECK( !footprint.HasBody() );

    // It is not dropped either: the shape still reaches a model
    convertShapedBodies( importer, &footprint, { body } );

    BOOST_CHECK( !generatedModelData( footprint ).empty() );
}


/**
 * KiCad has no body shape that can hold a sphere, so a spherical body becomes a model of its
 * own and is embedded in the footprint. None of our test boards holds one, so the record is
 * built here.
 */
BOOST_AUTO_TEST_CASE( SphereBodyBecomesAnEmbeddedModel )
{
    size_t                  totalSize = 0;
    std::unique_ptr<char[]> content = makeComponentBodyRecord( "|MODEL.MODELTYPE=3|MODEL.SPHERE.RADIUS=19.685mil"
                                                               "|STANDOFFHEIGHT=0mil|OVERALLHEIGHT=39.37mil"
                                                               "|BODYCOLOR3D=255|BODYOPACITY3D=1.000",
                                                               true, totalSize );

    ALTIUM_BINARY_PARSER reader( content, totalSize );
    ACOMPONENTBODY6      sphere( reader );

    BOOST_REQUIRE( !reader.HasParsingError() );
    BOOST_CHECK( sphere.modelType == ALTIUM_MODEL_TYPE::SPHERE );
    BOOST_CHECK_EQUAL( sphere.modelSphereRadius, pcbIUScale.mmToIU( 0.5 ) );

    BOARD                 board;
    LAYER_MAPPING_HANDLER layerMappingHandler;
    ALTIUM_PCB            importer( &board, nullptr, layerMappingHandler );
    FOOTPRINT             footprint( &board );

    // Extruding a sphere would make it a cylinder, so the import must not try
    BOOST_CHECK( !convertBodyToExtrusion( importer, &footprint, sphere ) );
    BOOST_CHECK( !footprint.HasBody() );

    convertShapedBodies( importer, &footprint, { sphere } );

    std::vector<char> stepData = generatedModelData( footprint );

    BOOST_REQUIRE_GT( stepData.size(), 13 );
    BOOST_CHECK_EQUAL( std::string( stepData.begin(), stepData.begin() + 13 ), "ISO-10303-21;" );
}


BOOST_AUTO_TEST_CASE( CylinderBodyExtrudesAndSeveralBodiesBecomeOneModel )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );
    BOOST_REQUIRE( board );

    // TP200 is a 1 mm test point pad, imported from a cylinder of that diameter
    FOOTPRINT* tp200 = board->FindFootprintByReference( wxT( "TP200" ) );

    BOOST_REQUIRE( tp200 );
    BOOST_REQUIRE( tp200->HasBody() );

    SHAPE_POLY_SET tp200Outline;

    BOOST_REQUIRE( GetExtrusionOutline( tp200, tp200Outline ) );
    BOOST_REQUIRE_EQUAL( tp200Outline.OutlineCount(), 1 );

    // The circle is approximated from the inside, so it comes out a little under 1 mm
    BOOST_CHECK_CLOSE( pcbIUScale.IUTomm( tp200Outline.BBox().GetWidth() ), 1.0, 2.0 );
    BOOST_CHECK_GT( tp200Outline.COutline( 0 ).PointCount(), 8 );

    // Altium packs a colour with red in the low byte. TP200 is 0x0099FF, which is orange that
    // way round and a blue nobody chose the other way.
    BOOST_CHECK_CLOSE( tp200->GetBody()->GetExtruded()->m_color.r, 1.0, 1.0 );
    BOOST_CHECK_SMALL( tp200->GetBody()->GetExtruded()->m_color.b, 0.01 );

    // Fid200 carries two bodies, a cylinder inside an extruded outline. A component of several
    // bodies arrives as one model, so it gets no extruded body and no outline of its own.
    FOOTPRINT* fid200 = board->FindFootprintByReference( wxT( "Fid200" ) );

    BOOST_REQUIRE( fid200 );
    BOOST_CHECK( !fid200->HasBody() );

    int generatedModels = 0;

    for( const FP_3DMODEL& model : fid200->Models() )
    {
        if( model.m_Filename.Contains( wxT( "altium_body_" ) ) )
            generatedModels++;
    }

    BOOST_CHECK_EQUAL( generatedModels, 1 );
}


/**
 * A component often carries a marker standing on its package: a cathode band, a pin-1 dot. Such
 * a body adds nothing to the extrusion of the one below it, so the component is still extruded.
 */
BOOST_AUTO_TEST_CASE( MarkerBodiesDoNotCostAComponentItsExtrusion )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );
    BOOST_REQUIRE( board );

    // D100 is a diode 0.45 mm tall with a 1 um cathode band on top of it
    FOOTPRINT* d100 = board->FindFootprintByReference( wxT( "D100" ) );

    BOOST_REQUIRE( d100 );
    BOOST_REQUIRE( d100->HasBody() );
    BOOST_CHECK_EQUAL( d100->GetBody()->GetExtruded()->m_height, pcbIUScale.mmToIU( 0.45 ) );
    BOOST_CHECK_EQUAL( d100->GetBody()->GetExtruded()->m_standoff, 0 );

    // The package is what is extruded, not the band, and the band costs nothing
    SHAPE_POLY_SET outline;

    BOOST_REQUIRE( GetExtrusionOutline( d100, outline ) );
    BOOST_REQUIRE_EQUAL( outline.OutlineCount(), 1 );
    BOOST_CHECK_CLOSE( pcbIUScale.IUTomm( outline.BBox().GetWidth() ), 1.1, 2.0 );

    for( const FP_3DMODEL& model : d100->Models() )
        BOOST_CHECK( !model.m_Filename.Contains( wxT( "altium_body_" ) ) );
}


BOOST_AUTO_TEST_CASE( ArcMaskExpansionUsesArcMetadata )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    ALTIUM_PCB_COMPOUND_FILE        file( wxString::FromUTF8( dataPath.c_str() ) );
    const CFB::COMPOUND_FILE_ENTRY* data = file.FindStream( { "ExtendedPrimitiveInformation", "Data" } );

    BOOST_REQUIRE( data );

    BOARD                 board;
    LAYER_MAPPING_HANDLER layerMappingHandler;
    ALTIUM_PCB            importer( &board, nullptr, layerMappingHandler );

    parseExtendedPrimitiveInformation( importer, file, data );

    std::vector<std::pair<PCB_LAYER_ID, int>> front =
            getMaskExpansions( importer, ALTIUM_RECORD::ARC, 6, ALTIUM_LAYER::TOP_LAYER );

    BOOST_REQUIRE_EQUAL( front.size(), 1 );
    BOOST_CHECK_EQUAL( front[0].first, F_Paste );
    BOOST_CHECK_EQUAL( front[0].second, pcbIUScale.mmToIU( -1.0 ) );

    std::vector<std::pair<PCB_LAYER_ID, int>> back =
            getMaskExpansions( importer, ALTIUM_RECORD::ARC, 70, ALTIUM_LAYER::BOTTOM_LAYER );

    BOOST_REQUIRE_EQUAL( back.size(), 1 );
    BOOST_CHECK_EQUAL( back[0].first, B_Paste );
    BOOST_CHECK_EQUAL( back[0].second, pcbIUScale.mmToIU( -1.0 ) );
}


BOOST_AUTO_TEST_CASE( ConnectedFullCircleArcPreservesRingGeometry )
{
    constexpr uint32_t      subrecordSize = 57;
    constexpr size_t        recordSize = 1 + sizeof( subrecordSize ) + subrecordSize;
    std::unique_ptr<char[]> content = std::make_unique<char[]>( recordSize );
    size_t                  offset = 0;

    auto append = [&]( auto aValue )
    {
        std::memcpy( content.get() + offset, &aValue, sizeof( aValue ) );
        offset += sizeof( aValue );
    };

    append( static_cast<uint8_t>( ALTIUM_RECORD::ARC ) );
    append( subrecordSize );
    append( static_cast<uint8_t>( ALTIUM_LAYER::TOP_LAYER ) );
    append( uint8_t{ 0 } );
    append( uint8_t{ 0 } );
    append( uint16_t{ 0 } );
    append( static_cast<uint16_t>( ALTIUM_POLYGON_NONE ) );
    append( static_cast<uint16_t>( ALTIUM_COMPONENT_NONE ) );
    append( uint32_t{ 0 } );
    append( int32_t{ 0 } );
    append( int32_t{ 0 } );
    append( uint32_t{ 100000 } );
    append( double{ 0.0 } );
    append( double{ 360.0 } );
    append( uint32_t{ 10000 } );
    append( uint16_t{ 0 } );
    append( uint8_t{ 0 } );
    append( uint32_t{ 0 } );
    append( static_cast<uint32_t>( ALTIUM_LAYER::UNKNOWN ) );
    append( uint8_t{ 0 } );

    BOOST_REQUIRE_EQUAL( offset, recordSize );

    ALTIUM_BINARY_PARSER  reader( content, recordSize );
    AARC6                 sourceArc( reader );
    BOARD                 board;
    LAYER_MAPPING_HANDLER layerMappingHandler;
    ALTIUM_PCB            importer( &board, nullptr, layerMappingHandler );

    convertConnectedArc( importer, sourceArc, F_Cu );

    BOOST_REQUIRE_EQUAL( board.Tracks().size(), 2 );

    std::vector<const PCB_ARC*> arcs;

    for( const PCB_TRACK* track : board.Tracks() )
    {
        BOOST_REQUIRE_EQUAL( track->Type(), PCB_ARC_T );
        arcs.push_back( static_cast<const PCB_ARC*>( track ) );
    }

    for( const PCB_ARC* arc : arcs )
    {
        BOOST_CHECK_CLOSE( std::abs( arc->GetAngle().AsDegrees() ), 180.0, 1e-6 );
        BOOST_CHECK_CLOSE( arc->GetRadius(), pcbIUScale.mmToIU( 0.254 ), 1e-6 );
        BOOST_CHECK_EQUAL( arc->GetWidth(), pcbIUScale.mmToIU( 0.0254 ) );
        BOOST_CHECK_EQUAL( arc->GetLayer(), F_Cu );
    }

    BOOST_CHECK( arcs[0]->GetStart() == arcs[1]->GetEnd() );
    BOOST_CHECK( arcs[0]->GetEnd() == arcs[1]->GetStart() );
    BOOST_CHECK( board.Drawings().empty() );
}


/**
 * Test basic board loading - verifies that the Altium import doesn't trigger any assertions
 * during the load process. This catches regressions in layer mapping and other import issues.
 */
BOOST_AUTO_TEST_CASE( BoardLoadNoAssertions )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir()
                           + "plugins/altium/eDP_adapter_dvt1_source/eDP_adapter_dvt1.PcbDoc";

    // Load the board - should not trigger any assertions
    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );

    // Basic sanity checks
    BOOST_CHECK( board->GetNetCount() > 0 );
    BOOST_CHECK( board->Footprints().size() > 0 );
}


// A courtyard must be one closed outline, so stray open pieces cannot stay on the courtyard layer
BOOST_AUTO_TEST_CASE( CourtyardsAreClosed )
{
    int closed = 0;

    for( const char* name : { "HiFive/HiFive1.B01.PcbDoc", "eDP_adapter_dvt1_source/eDP_adapter_dvt1.PcbDoc",
                              "issue24456/Fastino_Ground_Isolator.PcbDoc", "issue25362/OpenRex_V1I1_PCB_reduced.PcbDoc" } )
    {
        std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/" + name,
                                                                  nullptr );

        BOOST_REQUIRE( board );

        int open = 0;

        for( FOOTPRINT* footprint : board->Footprints() )
        {
            OUTLINE_ERROR_HANDLER onError = [&]( const wxString&, BOARD_ITEM*, BOARD_ITEM*, const VECTOR2I& )
            {
                open++;
            };

            footprint->BuildCourtyardCaches( &onError );

            closed += footprint->GetCourtyard( F_CrtYd ).OutlineCount();
            closed += footprint->GetCourtyard( B_CrtYd ).OutlineCount();
        }

        BOOST_TEST_CONTEXT( name ) { BOOST_CHECK_EQUAL( open, 0 ); }
    }

    // An outline moved off the layer would also report no error, so closed outlines must remain
    BOOST_CHECK_GT( closed, 0 );
}


// A board outline with jogs from rounding in the file must still build into one closed shape
BOOST_AUTO_TEST_CASE( OutlineBuilds )
{
    for( const char* name : { "HiFive/HiFive1.B01.PcbDoc", "eDP_adapter_dvt1_source/eDP_adapter_dvt1.PcbDoc",
                              "issue13750/altium2kicad_region_soldermask_expansion.PcbDoc",
                              "issue24456/Fastino_Ground_Isolator.PcbDoc", "issue24654/PCB1.PcbDoc",
                              "issue24847/PCB1.PcbDoc", "issue25362/OpenRex_V1I1_PCB_reduced.PcbDoc" } )
    {
        std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/" + name,
                                                                  nullptr );

        BOOST_REQUIRE( board );

        int            errors = 0;
        SHAPE_POLY_SET outline;

        OUTLINE_ERROR_HANDLER onError = [&]( const wxString&, BOARD_ITEM*, BOARD_ITEM*, const VECTOR2I& )
        {
            errors++;
        };

        // An inferred outline would hide an import that lost the edge shapes
        const bool built = BuildBoardPolygonOutlines( board.get(), outline, pcbIUScale.mmToIU( 0.05 ),
                                                      board->GetOutlinesChainingEpsilon(), false, &onError );

        BOOST_TEST_CONTEXT( name )
        {
            BOOST_CHECK( built );
            BOOST_CHECK_GT( outline.OutlineCount(), 0 );
            BOOST_CHECK_EQUAL( errors, 0 );
        }
    }
}


// GetImportedCachedLibraryFootprints() is caller-owns, so Altium must clone rather than alias
// aliasing would let the reconciler (takes ownership) double-free the board
BOOST_AUTO_TEST_CASE( CachedLibraryFootprintsAreOwnedCopies )
{
    std::string dataPath =
            KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/HiFive/HiFive1.B01.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );
    BOOST_REQUIRE_GT( board->Footprints().size(), 0 );

    std::vector<FOOTPRINT*> cached = m_altiumPlugin.GetImportedCachedLibraryFootprints();

    // adopt ownership so the clones free with the test
    std::vector<std::unique_ptr<FOOTPRINT>> owned;

    for( FOOTPRINT* fp : cached )
        owned.emplace_back( fp );

    BOOST_CHECK_EQUAL( cached.size(), board->Footprints().size() );

    std::set<FOOTPRINT*> boardFootprints( board->Footprints().begin(), board->Footprints().end() );

    // no returned footprint may alias a board-owned one
    for( FOOTPRINT* fp : cached )
    {
        BOOST_CHECK_MESSAGE( boardFootprints.count( fp ) == 0,
                             "GetImportedCachedLibraryFootprints returned a board-owned footprint" );
    }
}


/**
 * Altium emits metadata for all 16 legacy internal-plane slots even when most are absent from the
 * physical stackup.  Only active planes should be offered to the layer mapper; otherwise every
 * unused slot produces a misleading warning during command-line imports.
 */
BOOST_AUTO_TEST_CASE( UnusedInternalPlanesNotMapped )
{
    std::string dataPath =
            KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/eDP_adapter_dvt1_source/eDP_adapter_dvt1.PcbDoc";

    std::set<wxString> mappedLayerNames;

    m_altiumPlugin.RegisterCallback(
            [&]( const std::vector<INPUT_LAYER_DESC>& aLayers )
            {
                for( const INPUT_LAYER_DESC& layer : aLayers )
                    mappedLayerNames.insert( layer.Name );

                return PCB_IO_ALTIUM_DESIGNER::DefaultLayerMappingCallback( aLayers );
            } );

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );
    BOOST_CHECK( mappedLayerNames.count( wxS( "Internal Plane 1" ) ) );
    BOOST_CHECK( mappedLayerNames.count( wxS( "Internal Plane 2" ) ) );

    for( int plane = 3; plane <= 16; ++plane )
    {
        wxString name = wxString::Format( wxS( "Internal Plane %d" ), plane );
        BOOST_CHECK_MESSAGE( !mappedLayerNames.count( name ),
                             wxString::Format( "Unused layer '%s' reached the mapper", name ) );
    }
}


/**
 * Altium leaves the keepout restriction mask empty when the layer already says what a primitive
 * does, so the mask has to be substituted from the layer.  An internal plane is negative and
 * anything drawn on it takes copper away; the Keep-Out layer keeps everything out.  eDP_adapter
 * carries both kinds and no explicit mask, so importing the raw zero produced rule areas which
 * restricted nothing.
 */
BOOST_AUTO_TEST_CASE( KeepoutRestrictionsImpliedByLayer )
{
    std::string dataPath =
            KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/eDP_adapter_dvt1_source/eDP_adapter_dvt1.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );

    int planeSplits = 0;
    int keepOutLayer = 0;
    int inert = 0;

    for( const ZONE* zone : collectRuleAreas( *board ) )
    {
        const bool tracks = zone->GetDoNotAllowTracks();
        const bool vias = zone->GetDoNotAllowVias();
        const bool pads = zone->GetDoNotAllowPads();
        const bool fills = zone->GetDoNotAllowZoneFills();
        const bool footprints = zone->GetDoNotAllowFootprints();

        if( fills && !tracks && !vias && !pads && !footprints )
            planeSplits++;
        else if( fills && tracks && vias && pads && !footprints )
            keepOutLayer++;
        else if( !fills && !tracks && !vias && !pads && !footprints )
            inert++;
    }

    BOOST_CHECK_EQUAL( inert, 0 );
    BOOST_CHECK_EQUAL( planeSplits, 87 );
    BOOST_CHECK_EQUAL( keepOutLayer, 8 );
}


/**
 * A shape-based region stores its restriction mask under the property key KEEPOUTRESTRICTIONS.
 * The importer used to read a truncated spelling which never matched, so every keepout region
 * fell back to the all-restrictions default.  Fastino's regions carry 17, which is vias plus
 * through-hole pads; KiCad only has a combined pad restriction, so the through-hole bit alone
 * cannot be represented and vias are the only restriction that survives.
 */
BOOST_AUTO_TEST_CASE( ExplicitKeepoutRestrictionMaskIsRead )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );

    int viasOnly = 0;
    int everything = 0;

    for( const ZONE* zone : collectRuleAreas( *board ) )
    {
        const bool tracks = zone->GetDoNotAllowTracks();
        const bool vias = zone->GetDoNotAllowVias();
        const bool pads = zone->GetDoNotAllowPads();
        const bool fills = zone->GetDoNotAllowZoneFills();

        if( vias && !tracks && !pads && !fills )
            viasOnly++;
        else if( vias && tracks && pads && fills )
            everything++;
    }

    BOOST_CHECK_EQUAL( everything, 0 );
    BOOST_CHECK_EQUAL( viasOnly, 2 );
}


/**
 * Test that netclass pattern assignments result in direct netclass assignments on nets.
 * This is a regression test for https://gitlab.com/kicad/code/kicad/-/issues/15584
 *
 * Validates that when an Altium board with netclasses is imported, the nets are directly
 * assigned to their netclasses (not just through pattern resolution).
 */
BOOST_AUTO_TEST_CASE( NetclassAssignment )
{
    // HiFive1.B01.PcbDoc has Altium netclass definitions
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/HiFive/HiFive1.B01.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );

    // Get the net settings which contains pattern assignments
    std::shared_ptr<NET_SETTINGS> netSettings = board->GetDesignSettings().m_NetSettings;

    BOOST_REQUIRE( netSettings );

    // Check if there are any pattern assignments in the board
    auto& patternAssignments = netSettings->GetNetclassPatternAssignments();

    // The HiFive board should have netclass definitions - require this for the test to be meaningful
    BOOST_REQUIRE_MESSAGE( patternAssignments.size() > 0,
                           "Test file must have netclass pattern assignments" );

    // For each net that has a pattern assignment, verify that the NETINFO_ITEM
    // has a netclass directly assigned (not just through pattern resolution)
    bool foundAssignedNet = false;

    for( NETINFO_ITEM* net : board->GetNetInfo() )
    {
        if( net->GetNetCode() <= 0 )
            continue;

        // Get the netclass directly from the NETINFO_ITEM
        NETCLASS* directNetclass = net->GetNetClass();

        // Get the effective netclass from pattern resolution
        std::shared_ptr<NETCLASS> effectiveNetclass =
                netSettings->GetEffectiveNetClass( net->GetNetname() );

        // If this net has a non-default effective netclass, the direct assignment
        // should also be non-default (this is what the fix ensures)
        if( effectiveNetclass && effectiveNetclass->GetName() != NETCLASS::Default )
        {
            BOOST_CHECK_MESSAGE(
                    directNetclass != nullptr,
                    wxString::Format( "Net '%s' should have a direct netclass assignment",
                                      net->GetNetname() ) );

            if( directNetclass )
            {
                foundAssignedNet = true;

                // The direct netclass should match what effective resolution returns
                // (or be part of the effective class for multi-netclass scenarios)
                BOOST_CHECK_MESSAGE(
                        directNetclass->GetName() != NETCLASS::Default,
                        wxString::Format( "Net '%s' should not have default netclass, "
                                          "expected effective class or component",
                                          net->GetNetname() ) );
            }
        }
    }

    // If there were pattern assignments, we should have found at least one assigned net
    BOOST_CHECK_MESSAGE( foundAssignedNet,
                         "At least one net should have a non-default netclass assigned" );
}


/**
 * Altium nets can be nameless.  NETINFO_LIST keys nets by name and the unconnected net owns the
 * empty string, so the importer substitutes a placeholder.  That placeholder must not land on a
 * name the board already uses, or the two nets are merged.
 */
BOOST_AUTO_TEST_CASE( UnnamedNetPlaceholderAvoidsCollisions )
{
    std::unique_ptr<BOARD> board = std::make_unique<BOARD>();
    int                    counter = 0;

    wxString first = AltiumUnnamedNetName( *board, counter );
    BOOST_CHECK_EQUAL( first, wxT( "__ALTIUM_UNNAMED_NET_1" ) );

    board->Add( new NETINFO_ITEM( board.get(), first, -1 ), ADD_MODE::APPEND );
    board->Add( new NETINFO_ITEM( board.get(), wxT( "__ALTIUM_UNNAMED_NET_2" ), -1 ),
                ADD_MODE::APPEND );

    wxString second = AltiumUnnamedNetName( *board, counter );
    BOOST_CHECK_EQUAL( second, wxT( "__ALTIUM_UNNAMED_NET_3" ) );

    board->Add( new NETINFO_ITEM( board.get(), second, -1 ), ADD_MODE::APPEND );

    // Three distinct nets plus the unconnected net; a collision would have aliased one away
    BOOST_CHECK_EQUAL( board->GetNetInfo().GetNetCount(), 4 );
}


/**
 * Altium keeps its preferred track width, via size and clearance in design rules rather than in
 * the design settings.  Fastino_Ground_Isolator.PcbDoc carries an All/All Width rule of 11.811mil
 * and RoutingVias of 23.622mil/11.811mil, plus a Width rule of 13.7795mil scoped to the '50R'
 * netclass.
 */
BOOST_AUTO_TEST_CASE( RulesPopulateNetclasses )
{
    std::string dataPath =
            KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    std::shared_ptr<NET_SETTINGS> netSettings = board->GetDesignSettings().m_NetSettings;
    std::shared_ptr<NETCLASS>     defaultNetclass = netSettings->GetDefaultNetclass();

    BOOST_CHECK_EQUAL( defaultNetclass->GetTrackWidth(), pcbIUScale.mmToIU( 0.3 ) );
    BOOST_CHECK_EQUAL( defaultNetclass->GetViaDiameter(), pcbIUScale.mmToIU( 0.6 ) );
    BOOST_CHECK_EQUAL( defaultNetclass->GetViaDrill(), pcbIUScale.mmToIU( 0.3 ) );

    auto it = netSettings->GetNetclasses().find( wxT( "50R" ) );

    BOOST_REQUIRE( it != netSettings->GetNetclasses().end() );
    BOOST_CHECK_EQUAL( it->second->GetTrackWidth(), pcbIUScale.mmToIU( 0.35 ) );

    BOOST_CHECK( board->m_LegacyDesignSettingsLoaded );
}


/**
 * An Altium design can keep a rule for a netclass it no longer defines, and the constraint is
 * then lost with nothing to show for it.  HiFive1.B01.PcbDoc carries a Width rule scoped to
 * InNetClass('PWR') but declares no such netclass, while Fastino_Ground_Isolator.PcbDoc resolves
 * every netclass its rules name and so must stay quiet.
 */
BOOST_AUTO_TEST_CASE( UnresolvedNetclassRulesAreReported )
{
    auto messagesFor =
            [this]( const std::string& aRelativePath )
            {
                KI_TEST::CAPTURING_REPORTER reporter;
                m_altiumPlugin.SetReporter( &reporter );

                std::unique_ptr<BOARD> board =
                        m_altiumPlugin.LoadBoard( KI_TEST::GetPcbnewTestDataDir() + aRelativePath, nullptr );
                m_altiumPlugin.SetReporter( nullptr );

                std::vector<wxString> hits;

                for( const KI_TEST::CAPTURING_REPORTER::MESSAGE& message : reporter.GetMessages() )
                {
                    if( message.text.Contains( wxS( "does not define" ) ) )
                        hits.push_back( message.text );
                }

                return hits;
            };

    std::vector<wxString> hiFive = messagesFor( "plugins/altium/HiFive/HiFive1.B01.PcbDoc" );

    BOOST_REQUIRE_EQUAL( hiFive.size(), 1 );
    BOOST_CHECK( hiFive[0].Contains( wxS( "'PWR'" ) ) );

    // A board whose rules all resolve must not be told anything
    BOOST_CHECK_EQUAL( messagesFor( "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc" ).size(), 0 );
}


/**
 * Altium allows several rules of one kind to target the same netclass and resolves them by
 * priority, where 1 is the most specific.  Disabled rules never apply, and a rule is only about
 * one netclass when its second scope is unrestricted.
 */
BOOST_AUTO_TEST_CASE( NetclassRulePriority )
{
    auto makeWidthRule = []( int aPriority, bool aEnabled, const wxString& aScope2, int aWidth )
    {
        ARULE6 rule;
        rule.kind = ALTIUM_RULE_KIND::WIDTH;
        rule.priority = aPriority;
        rule.enabled = aEnabled;
        rule.scope1expr = wxT( "InNetClass('SIG')" );
        rule.scope2expr = aScope2;
        rule.preferredWidth = aWidth;
        return rule;
    };

    BOARD                     board;
    NET_SETTINGS&             netSettings = *board.GetDesignSettings().m_NetSettings;
    std::shared_ptr<NETCLASS> sig = std::make_shared<NETCLASS>( wxT( "SIG" ), false );

    netSettings.SetNetclass( wxT( "SIG" ), sig );

    // Sorted by priority ascending, matching the order produced by ParseRules6Data
    std::map<ALTIUM_RULE_KIND, std::vector<ARULE6>> rules;
    rules[ALTIUM_RULE_KIND::WIDTH] = {
        makeWidthRule( 1, true, wxT( "All" ), 100 ),
        makeWidthRule( 2, true, wxT( "All" ), 200 ),
    };

    ApplyAltiumNetclassRules( rules, netSettings );
    BOOST_CHECK_EQUAL( sig->GetTrackWidth(), 100 );

    // A disabled priority 1 rule leaves the next one in charge
    sig->SetTrackWidth( std::optional<int>() );
    rules[ALTIUM_RULE_KIND::WIDTH][0].enabled = false;

    ApplyAltiumNetclassRules( rules, netSettings );
    BOOST_CHECK_EQUAL( sig->GetTrackWidth(), 200 );

    // A restricted second scope means the rule is not simply "this netclass"
    sig->SetTrackWidth( std::optional<int>() );
    rules[ALTIUM_RULE_KIND::WIDTH][1].scope2expr = wxT( "IsRegion" );

    ApplyAltiumNetclassRules( rules, netSettings );
    BOOST_CHECK( !sig->HasTrackWidth() );
}


/**
 * Verify that copper zones in imported Altium boards have non-zero local clearance values
 * derived from rules whose scope expressions match polygons.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/18408
 */
static void checkAllCopperFillZonesHaveClearance( PCB_IO_ALTIUM_DESIGNER& aPlugin,
                                                  const std::string& aRelativePath )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + aRelativePath;

    std::unique_ptr<BOARD> board = aPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );

    int fillZoneCount = 0;
    int fillZonesWithClearance = 0;

    for( ZONE* zone : board->Zones() )
    {
        if( !zone->IsOnCopperLayer() || zone->GetIsRuleArea() || zone->IsTeardropArea() )
            continue;

        fillZoneCount++;

        if( zone->GetLocalClearance().has_value() && zone->GetLocalClearance().value() > 0 )
            fillZonesWithClearance++;
    }

    BOOST_CHECK_GT( fillZoneCount, 0 );

    BOOST_CHECK_MESSAGE( fillZonesWithClearance == fillZoneCount,
                         wxString::Format( "%s: %d/%d copper fill zones have clearance set",
                                           aRelativePath, fillZonesWithClearance,
                                           fillZoneCount ) );
}


BOOST_AUTO_TEST_CASE( ZoneClearances_eDP )
{
    checkAllCopperFillZonesHaveClearance(
            m_altiumPlugin, "plugins/altium/eDP_adapter_dvt1_source/eDP_adapter_dvt1.PcbDoc" );
}


BOOST_AUTO_TEST_CASE( ZoneClearances_HiFive )
{
    checkAllCopperFillZonesHaveClearance( m_altiumPlugin,
                                          "plugins/altium/HiFive/HiFive1.B01.PcbDoc" );
}


/**
 * Test altiumScopeExprMatchesPolygon utility function.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/18408
 *
 * Validates that the scope expression matching correctly identifies polygon-related
 * Altium rule scope expressions used for zone clearance rules.
 */
BOOST_AUTO_TEST_CASE( ScopeExprMatchesPolygon )
{
    // Positive matches: expressions that reference polygons
    BOOST_CHECK( altiumScopeExprMatchesPolygon( wxT( "InPolygon" ) ) );
    BOOST_CHECK( altiumScopeExprMatchesPolygon( wxT( "InPoly" ) ) );
    BOOST_CHECK( altiumScopeExprMatchesPolygon( wxT( "IsPolygon" ) ) );
    BOOST_CHECK( altiumScopeExprMatchesPolygon( wxT( "IsPoly" ) ) );

    // Case insensitivity
    BOOST_CHECK( altiumScopeExprMatchesPolygon( wxT( "inpolygon" ) ) );
    BOOST_CHECK( altiumScopeExprMatchesPolygon( wxT( "INPOLYGON" ) ) );
    BOOST_CHECK( altiumScopeExprMatchesPolygon( wxT( "inPOLY" ) ) );

    // Contained within longer expressions
    BOOST_CHECK( altiumScopeExprMatchesPolygon( wxT( "InPolygon And InNet('GND')" ) ) );
    BOOST_CHECK( altiumScopeExprMatchesPolygon( wxT( "(InPoly) Or IsVia" ) ) );

    // Negative matches: expressions that don't reference polygons
    BOOST_CHECK( !altiumScopeExprMatchesPolygon( wxT( "All" ) ) );
    BOOST_CHECK( !altiumScopeExprMatchesPolygon( wxT( "IsVia" ) ) );
    BOOST_CHECK( !altiumScopeExprMatchesPolygon( wxT( "IsTrack" ) ) );
    BOOST_CHECK( !altiumScopeExprMatchesPolygon( wxT( "InNet('GND')" ) ) );
    BOOST_CHECK( !altiumScopeExprMatchesPolygon( wxT( "InComponent('U1')" ) ) );
    BOOST_CHECK( !altiumScopeExprMatchesPolygon( wxT( "" ) ) );
}


/**
 * Verify selectAltiumPolygonRule honours Altium priority order (1 = highest).
 * Regression guard for selecting a less-specific polygon rule when multiple
 * polygon-scoped rules exist alongside default (All/All) rules.
 */
BOOST_AUTO_TEST_CASE( SelectAltiumPolygonRule_PriorityOrder )
{
    auto makeRule = []( int aPriority, const wxString& aScope1, const wxString& aScope2,
                        int aClearance )
    {
        ARULE6 rule;
        rule.priority = aPriority;
        rule.scope1expr = aScope1;
        rule.scope2expr = aScope2;
        rule.clearanceGap = aClearance;
        return rule;
    };

    // Sorted by priority ascending, matching the order produced by ParseRules6Data.
    std::vector<ARULE6> rules = {
        makeRule( 1, wxT( "InPolygon And InNet('GND')" ), wxT( "All" ), 100 ),
        makeRule( 2, wxT( "InPolygon" ), wxT( "All" ), 200 ),
        makeRule( 3, wxT( "All" ), wxT( "All" ), 300 ),
        makeRule( 4, wxT( "All" ), wxT( "All" ), 400 ),
    };

    const ARULE6* selected = selectAltiumPolygonRule( rules );
    BOOST_REQUIRE( selected != nullptr );
    BOOST_CHECK_EQUAL( selected->priority, 1 );
    BOOST_CHECK_EQUAL( selected->clearanceGap, 100 );

    rules.erase( rules.begin() );
    selected = selectAltiumPolygonRule( rules );
    BOOST_REQUIRE( selected != nullptr );
    BOOST_CHECK_EQUAL( selected->priority, 2 );
    BOOST_CHECK_EQUAL( selected->clearanceGap, 200 );

    rules.erase( rules.begin() );
    BOOST_CHECK( selectAltiumPolygonRule( rules ) == nullptr );

    BOOST_CHECK( selectAltiumPolygonRule( {} ) == nullptr );

    // A rule Altium ignores must not beat the one it actually applies
    rules = {
        makeRule( 1, wxT( "InPolygon And InNet('GND')" ), wxT( "All" ), 100 ),
        makeRule( 2, wxT( "InPolygon" ), wxT( "All" ), 200 ),
    };
    rules[0].enabled = false;

    selected = selectAltiumPolygonRule( rules );
    BOOST_REQUIRE( selected != nullptr );
    BOOST_CHECK_EQUAL( selected->clearanceGap, 200 );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24458
 *
 * The Fastino board references every via's solder mask expansion from the hole edge.  KiCad vias
 * cannot represent a hole-referenced opening, so when the resulting opening does not clear the via
 * land the importer must tent the side instead of leaving the copper exposed.  Before the fix these
 * vias were imported untented, so verify the imported board tents both sides of every via.
 *
 * This is the same board used by the issue 24456 stackup test.
 */
BOOST_AUTO_TEST_CASE( Via_HoleReferencedMaskTenting )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir()
                           + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );

    int viaCount = 0;
    int frontExposed = 0;
    int backExposed = 0;

    for( PCB_TRACK* track : board->Tracks() )
    {
        if( track->Type() != PCB_VIA_T )
            continue;

        const PCB_VIA* via = static_cast<const PCB_VIA*>( track );
        viaCount++;

        if( via->GetFrontTentingMode() != TENTING_MODE::TENTED )
            frontExposed++;

        if( via->GetBackTentingMode() != TENTING_MODE::TENTED )
            backExposed++;
    }

    BOOST_REQUIRE_GT( viaCount, 0 );

    // Every via on this board carries a hole-referenced mask opening narrower than its land, so the
    // importer must tent both sides of all of them.
    BOOST_CHECK_MESSAGE( frontExposed == 0,
                         wxString::Format( "%d of %d vias left front-exposed despite a "
                                           "hole-referenced mask",
                                           frontExposed, viaCount ) );
    BOOST_CHECK_MESSAGE( backExposed == 0,
                         wxString::Format( "%d of %d vias left back-exposed despite a "
                                           "hole-referenced mask",
                                           backExposed, viaCount ) );

    // Guard the tenting heuristic's boundary cases directly.  A wide hole-referenced opening that
    // clears the land must NOT tent, a land-referenced via must NOT be silently tented, and an
    // explicit Altium tent flag must always tent regardless of expansion mode.
    const uint32_t holeSize = 300000;     // 0.3mm
    const int      landWidth = 600000;    // 0.6mm

    BOOST_CHECK( !altiumViaSideIsTented( /*tentFlag*/ false, /*manual*/ true, /*fromHole*/ true,
                                         holeSize, /*expansion*/ 500000, landWidth ) );
    BOOST_CHECK( !altiumViaSideIsTented( /*tentFlag*/ false, /*manual*/ true, /*fromHole*/ false,
                                         holeSize, /*expansion*/ 30000, landWidth ) );
    BOOST_CHECK( altiumViaSideIsTented( /*tentFlag*/ true, /*manual*/ false, /*fromHole*/ false,
                                        holeSize, /*expansion*/ 0, landWidth ) );

    // A narrow hole-referenced opening (hole + 2 * expansion <= land) tents the side.
    BOOST_CHECK( altiumViaSideIsTented( /*tentFlag*/ false, /*manual*/ true, /*fromHole*/ true,
                                        holeSize, /*expansion*/ 30000, landWidth ) );
}


BOOST_AUTO_TEST_CASE( SlotDrillDimensionsSurviveUnsupportedRotation )
{
    bool rotationSupported;

    BOOST_CHECK_EQUAL( altiumSlotDrillSize( 550000, 850000, 0.0, rotationSupported ), VECTOR2I( 850000, 550000 ) );
    BOOST_CHECK( rotationSupported );

    BOOST_CHECK_EQUAL( altiumSlotDrillSize( 550000, 850000, 90.0, rotationSupported ), VECTOR2I( 550000, 850000 ) );
    BOOST_CHECK( rotationSupported );

    BOOST_CHECK_EQUAL( altiumSlotDrillSize( 550000, 850000, 45.0, rotationSupported ), VECTOR2I( 850000, 550000 ) );
    BOOST_CHECK( !rotationSupported );
}


/**
 * Verify that the dielectric loss tangent is imported from the modern Altium physical stackup
 * (LAYER_V8_/V9_STACK_LAYER keys). The legacy LAYER<n> records used to build the stackup do not
 * carry the loss tangent, so it must be backfilled from the modern keys.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24456
 */
BOOST_AUTO_TEST_CASE( StackupDielectricLossTangent )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir()
                           + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );

    const BOARD_DESIGN_SETTINGS& designSettings = board->GetDesignSettings();
    const BOARD_STACKUP&         stackup = designSettings.GetStackupDescriptor();

    BOOST_REQUIRE( designSettings.m_HasStackup );
    BOOST_CHECK( board->GetStackupOrDefault() == stackup );

    int dielectricCount = 0;
    int dielectricWithTangent = 0;

    for( const BOARD_STACKUP_ITEM* item : stackup.GetList() )
    {
        if( item->GetType() != BS_ITEM_TYPE_DIELECTRIC )
            continue;

        for( int sub = 0; sub < item->GetSublayersCount(); sub++ )
        {
            // Only count dielectric sublayers that carry a real dielectric (non-zero thickness)
            if( item->GetThickness( sub ) <= 0 )
                continue;

            dielectricCount++;

            double tangent = item->GetLossTangent( sub );

            if( tangent > 0. )
            {
                dielectricWithTangent++;

                // Every prepreg/core dielectric in this board uses a 0.020 loss tangent.
                BOOST_CHECK_CLOSE( tangent, 0.020, 1e-6 );
            }
        }
    }

    BOOST_REQUIRE_GT( dielectricCount, 0 );

    // All of the board's substantive dielectrics carry a loss tangent in the Altium source, so
    // every imported dielectric sublayer must receive it.
    BOOST_CHECK_MESSAGE( dielectricWithTangent == dielectricCount,
                         wxString::Format( "Only %d of %d dielectric sublayers received a loss "
                                           "tangent from the Altium stackup",
                                           dielectricWithTangent, dielectricCount ) );
}


/**
 * Test that Altium project parameters (special strings) are imported as KiCad project text
 * variables so that board text such as ".PCB_Revision" resolves to its value.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24455
 */
BOOST_AUTO_TEST_CASE( ProjectParametersToTextVars )
{
    std::string dataDir = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24456/";
    std::string pcbDoc = dataDir + "Fastino_Ground_Isolator.PcbDoc";
    std::string prjPcb = dataDir + "Fastino_Ground_Isolator.PrjPcb";

    SETTINGS_MANAGER settingsManager;
    settingsManager.LoadProject( "" );
    PROJECT& project = settingsManager.Prj();

    std::map<std::string, UTF8> props;
    props["project_file"] = prjPcb;

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( pcbDoc, &props, &project );

    const std::map<wxString, wxString>& textVars = project.GetTextVars();

    // The parameter that the issue reports as broken must resolve to its value.
    BOOST_REQUIRE( textVars.count( wxS( "PCB_REVISION" ) ) );
    BOOST_CHECK_EQUAL( textVars.at( wxS( "PCB_REVISION" ) ), wxS( "A" ) );

    // A representative sample of the remaining project parameters must all be present.
    BOOST_CHECK_EQUAL( textVars.at( wxS( "COMPANY_NAME" ) ), wxS( "ETH Zurich" ) );
    BOOST_CHECK_EQUAL( textVars.at( wxS( "PROJECT_NAME" ) ), wxS( "Fastino Ground Isolator" ) );
    BOOST_CHECK_EQUAL( textVars.at( wxS( "REVISION_MAJOR" ) ), wxS( "1" ) );
    BOOST_CHECK_EQUAL( textVars.at( wxS( "YEAR" ) ), wxS( "2026" ) );

    // Board text referencing the special string now resolves through the project variable.
    wxString resolved = ExpandTextVars( wxS( "${PCB_REVISION}" ), &project, INTERNAL );
    BOOST_CHECK_EQUAL( resolved, wxS( "A" ) );

    // End-to-end: an actual imported board text that references ${PCB_REVISION} must render its
    // value once the board is linked to the project carrying the variable. This guards against a
    // regression in the Altium special-string conversion as well as the variable registration.
    board->SetProject( &project, true /* reference only */ );

    bool sawResolvedBoardText = false;

    for( BOARD_ITEM* item : board->Drawings() )
    {
        const EDA_TEXT* text = dynamic_cast<const EDA_TEXT*>( item );

        if( text && text->GetText().Contains( wxS( "${PCB_REVISION}" ) ) )
        {
            wxString shown = text->GetShownText( INTERNAL );
            BOOST_CHECK( !shown.Contains( wxS( "${PCB_REVISION}" ) ) );
            BOOST_CHECK( shown.Contains( wxS( "A" ) ) );
            sawResolvedBoardText = true;
        }
    }

    BOOST_CHECK( sawResolvedBoardText );
}


/**
 * Test that importing project parameters does not overwrite text variables that already exist
 * on the project, and that names reserved for KiCad's contextual resolution are not imported.
 */
BOOST_AUTO_TEST_CASE( ProjectParametersPreserveExisting )
{
    std::string dataDir = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24456/";
    std::string pcbDoc = dataDir + "Fastino_Ground_Isolator.PcbDoc";
    std::string prjPcb = dataDir + "Fastino_Ground_Isolator.PrjPcb";

    SETTINGS_MANAGER settingsManager;
    settingsManager.LoadProject( "" );
    PROJECT& project = settingsManager.Prj();
    project.GetTextVars()[wxS( "PCB_REVISION" )] = wxS( "user-set" );

    std::map<std::string, UTF8> props;
    props["project_file"] = prjPcb;

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( pcbDoc, &props, &project );

    // A pre-existing variable wins over the imported parameter.
    BOOST_CHECK_EQUAL( project.GetTextVars().at( wxS( "PCB_REVISION" ) ), wxS( "user-set" ) );

    // Other parameters are still imported.
    BOOST_CHECK_EQUAL( project.GetTextVars().at( wxS( "COMPANY_NAME" ) ), wxS( "ETH Zurich" ) );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25058
 *
 * Altium can only invert (knock out) TrueType strings, so the parser discards the inverted flag on
 * every other font type.  That guard was reversed, and so threw the flag away for exactly the
 * TrueType strings it exists to keep.  The HiFive board carries three inverted "GND" TrueType
 * strings on the top overlay.
 */
BOOST_AUTO_TEST_CASE( InvertedTrueTypeTextImportsAsKnockout )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/HiFive/HiFive1.B01.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );
    BOOST_REQUIRE( board );

    std::vector<PCB_TEXT*> knockouts;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        for( BOARD_ITEM* item : footprint->GraphicalItems() )
        {
            if( item->Type() == PCB_TEXT_T && item->IsKnockout() )
                knockouts.push_back( static_cast<PCB_TEXT*>( item ) );
        }
    }

    BOOST_REQUIRE_EQUAL( knockouts.size(), 3 );

    for( PCB_TEXT* text : knockouts )
        BOOST_CHECK_EQUAL( text->GetText(), wxString( wxT( "GND" ) ) );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24504
 *
 * The Fastino board places several labels as a coincident pair of free strings, one on a copper
 * layer and one on the matching soldermask layer.  Altium auto-sizes each string's bounding box
 * from its own rasterizer and may store a different box width (and stroke width) for the two
 * copies, so anchoring the imported KiCad text to that per-record box width pushed the copper and
 * mask copies apart.  Verify that every copper-layer free string that has a matching soldermask
 * free string (same text, mirroring and rotation) is imported to the same position.
 */
BOOST_AUTO_TEST_CASE( CopperAndMaskTextCoincide )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir()
                           + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );
    BOOST_REQUIRE( board );

    std::vector<PCB_TEXT*> copperTexts;
    std::vector<PCB_TEXT*> maskTexts;

    for( BOARD_ITEM* item : board->Drawings() )
    {
        if( item->Type() != PCB_TEXT_T )
            continue;

        PCB_TEXT*    text = static_cast<PCB_TEXT*>( item );
        PCB_LAYER_ID layer = text->GetLayer();

        if( IsCopperLayer( layer ) )
            copperTexts.push_back( text );
        else if( layer == F_Mask || layer == B_Mask )
            maskTexts.push_back( text );
    }

    BOOST_REQUIRE_MESSAGE( !copperTexts.empty(), "Board must contain copper-layer text" );
    BOOST_REQUIRE_MESSAGE( !maskTexts.empty(), "Board must contain soldermask-layer text" );

    // A copper string and a mask string are the same logical label when they share text, rotation
    // and mirroring.  KiCad's IU tolerance for "coincident" is tight; before the fix the gap was
    // 50000-75000 IU (0.05-0.075 mm).
    const int tolerance = 1000; // 1 micron

    int matchedPairs = 0;

    for( PCB_TEXT* copper : copperTexts )
    {
        for( PCB_TEXT* mask : maskTexts )
        {
            if( copper->GetText() != mask->GetText()
                || copper->GetTextAngle() != mask->GetTextAngle()
                || copper->IsMirrored() != mask->IsMirrored() )
            {
                continue;
            }

            // Only treat them as the same label when they are already near each other; distinct
            // labels that happen to share a glyph (e.g. several "+" pads) must not be cross-matched.
            VECTOR2I delta = copper->GetTextPos() - mask->GetTextPos();

            if( std::abs( delta.x ) > 500000 || std::abs( delta.y ) > 500000 )
                continue;

            matchedPairs++;

            BOOST_CHECK_MESSAGE(
                    std::abs( delta.x ) <= tolerance && std::abs( delta.y ) <= tolerance,
                    wxString::Format( "Copper/mask copies of '%s' diverge by (%d, %d) IU",
                                      copper->GetText(), delta.x, delta.y ) );
        }
    }

    BOOST_CHECK_MESSAGE( matchedPairs > 0,
                         "Expected at least one coincident copper/soldermask text pair" );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24654
 *
 * Altium stores interactive length-tuning meanders as committed tracks and arcs plus a parametric
 * definition in the SmartUnions stream, referenced from each primitive by a union index.  The
 * importer used to drop the SmartUnions stream, so a converted board kept the tuned copper but lost
 * the editable length-tuning tool.  Verify that the Coil sample rebuilds its eight tuning patterns
 * (four single-track, four differential-pair) as PCB_TUNING_PATTERN generators wrapping the
 * imported copper.
 */
BOOST_AUTO_TEST_CASE( LengthTuningPatterns )
{
    std::string dataPath =
            KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24654/PCB1.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );

    int tuningCount = 0;
    int singleCount = 0;
    int diffPairCount = 0;

    std::set<wxString> patternNames;

    for( PCB_GENERATOR* generator : board->Generators() )
    {
        PCB_TUNING_PATTERN* pattern = dynamic_cast<PCB_TUNING_PATTERN*>( generator );

        if( !pattern )
            continue;

        tuningCount++;
        patternNames.insert( pattern->GetName() );

        // Each pattern must wrap the real imported copper and carry Altium's meander parameters.
        BOOST_CHECK_MESSAGE( !pattern->GetBoardItems().empty(),
                             "Imported tuning pattern wraps no copper" );
        BOOST_CHECK_GT( pattern->GetMaxAmplitude(), 0 );
        BOOST_CHECK_GT( pattern->GetSpacing(), 0 );

        // The members must be copper tracks/arcs that the importer placed on the board.
        std::set<int> memberNets;

        for( BOARD_ITEM* item : pattern->GetBoardItems() )
        {
            BOOST_CHECK( item->Type() == PCB_TRACE_T || item->Type() == PCB_ARC_T );
            BOOST_CHECK( item->GetParentGroup() == pattern );

            if( BOARD_CONNECTED_ITEM* bci = dynamic_cast<BOARD_CONNECTED_ITEM*>( item ) )
                memberNets.insert( bci->GetNetCode() );
        }

        if( pattern->GetTuningMode() == DIFF_PAIR )
        {
            diffPairCount++;

            // A differential-pair meander must keep both nets; collapsing them to one would
            // corrupt half the routing.
            BOOST_CHECK_EQUAL( memberNets.size(), 2 );
        }
        else if( pattern->GetTuningMode() == SINGLE )
        {
            singleCount++;
            BOOST_CHECK_EQUAL( memberNets.size(), 1 );
        }
    }

    BOOST_CHECK_EQUAL( tuningCount, 8 );
    BOOST_CHECK_EQUAL( singleCount, 4 );
    BOOST_CHECK_EQUAL( diffPairCount, 4 );

    // Each meander keeps the interactive union name Altium assigned it (from the UnionNames stream).
    const std::set<wxString> expectedNames = {
        wxT( "Interactive Length Tunings" ),
        wxT( "Interactive Length Tunings 1" ),
        wxT( "Interactive Length Tunings 2" ),
        wxT( "Interactive Length Tunings 3" ),
        wxT( "Interactive Diffpair Length Tunings" ),
        wxT( "Interactive Diffpair Length Tunings 1" ),
        wxT( "Interactive Diffpair Length Tunings 2" ),
        wxT( "Interactive Diffpair Length Tunings 3" ),
    };

    BOOST_CHECK( patternNames == expectedNames );
}


/**
 * Follow-up to https://gitlab.com/kicad/code/kicad/-/issues/24654
 *
 * A generator's members are never selectable in their own right, so the tuning pattern itself has to
 * be hittable.  Its outline -- and with it the bounding box and the point hit test -- is derived
 * entirely from the baseline, which the importer left empty: the imported meanders became
 * unselectable and un-editable.  Altium keeps the un-meandered route in the SmartUnions LINE/
 * LINEOTHER properties, so verify every imported pattern carries it and can be picked on it.
 */
BOOST_AUTO_TEST_CASE( LengthTuningPatternsAreSelectable )
{
    std::string dataPath =
            KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24654/PCB1.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );

    int checked = 0;

    for( PCB_GENERATOR* generator : board->Generators() )
    {
        PCB_TUNING_PATTERN* pattern = dynamic_cast<PCB_TUNING_PATTERN*>( generator );

        if( !pattern )
            continue;

        checked++;

        BOOST_REQUIRE_MESSAGE( pattern->GetBaseLine().has_value(),
                               "Imported tuning pattern has no baseline" );
        BOOST_REQUIRE_GT( pattern->GetBaseLine()->PointCount(), 1 );

        const SHAPE_LINE_CHAIN& baseLine = *pattern->GetBaseLine();

        // Editing snaps the origin onto copper, so the endpoints have to be the baseline's own
        BOOST_CHECK( pattern->GetPosition() == baseLine.CPoint( 0 ) );
        BOOST_CHECK( pattern->GetEnd() == baseLine.CLastPoint() );

        if( pattern->GetTuningMode() == DIFF_PAIR )
        {
            BOOST_REQUIRE_MESSAGE( pattern->GetBaseLineCoupled().has_value(),
                                   "Imported diff-pair tuning pattern has no coupled baseline" );
            BOOST_CHECK_GT( pattern->GetBaseLineCoupled()->PointCount(), 1 );
            BOOST_CHECK_GT( pattern->GetDiffPairGap(), 0 );
        }

        BOOST_CHECK_MESSAGE( !pattern->GetLastNetName().IsEmpty(),
                             "Imported tuning pattern is not attributed to a net" );

        // Clicking anywhere along the meander has to land on the generator
        for( int i = 0; i < baseLine.PointCount(); ++i )
        {
            BOOST_CHECK_MESSAGE( pattern->HitTest( baseLine.CPoint( i ), 0 ),
                                 "Tuning pattern is not hittable on its own baseline" );
        }

        BOX2I bbox = pattern->GetBoundingBox();

        BOOST_CHECK_MESSAGE( bbox.Contains( baseLine.BBox() ),
                             "Tuning pattern bounding box does not cover its baseline" );

        for( BOARD_ITEM* item : pattern->GetBoardItems() )
        {
            BOOST_CHECK_MESSAGE( bbox.Contains( item->GetBoundingBox() ),
                                 "Tuning pattern bounding box does not cover its member copper" );
        }
    }

    BOOST_CHECK_EQUAL( checked, 8 );
}


// https://gitlab.com/kicad/code/kicad/-/issues/24847
// Keepout regions defined inside an Altium footprint must be imported at the footprint's board
// location. The importer keeps the Altium absolute coordinates instead of re-basing them to the
// footprint origin, so the keepout zone lands far from the footprint that owns it.
BOOST_AUTO_TEST_CASE( Issue24847_FootprintKeepoutPlacement )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir()
                           + "plugins/altium/issue24847/PCB1.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );
    BOOST_REQUIRE_GT( board->Footprints().size(), 0 );

    BOOST_CHECK_EQUAL( board->GetDesignSettings().m_CopperEdgeClearance, pcbIUScale.mmToIU( 0.4 ) );

    int keepoutZoneCount = 0;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        const VECTOR2I fpPos = footprint->GetPosition();

        for( ZONE* zone : footprint->Zones() )
        {
            keepoutZoneCount++;

            const VECTOR2I zoneCenter = zone->GetBoundingBox().GetCenter();
            const double   distMm = ( zoneCenter - fpPos ).EuclideanNorm() / 1e6;

            BOOST_TEST_MESSAGE( "footprint " << footprint->GetReference().ToStdString()
                                             << " at (" << fpPos.x << "," << fpPos.y
                                             << ") keepout center (" << zoneCenter.x << ","
                                             << zoneCenter.y << ") dist " << distMm << " mm" );

            // A footprint-local keepout sits on its footprint anchor; the pre-fix regression put
            // it over 100mm away, so anything past a couple of mm is a placement failure.
            BOOST_CHECK_MESSAGE( distMm < 2.0,
                                 "Keepout in footprint " << footprint->GetReference().ToStdString()
                                     << " is " << distMm << " mm from its footprint origin" );
        }
    }

    // PCB1.PcbDoc carries exactly three footprint-local keepouts (Z1, Z2, R1); dropping any is a
    // regression the placement check alone would not catch.
    BOOST_CHECK_EQUAL( keepoutZoneCount, 3 );
}


// https://gitlab.com/kicad/code/kicad/-/issues/13750
// Copper regions can carry a soldermask relief; the importer dropped it, losing the aperture
BOOST_AUTO_TEST_CASE( RegionSolderMaskExpansion )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir()
                           + "plugins/altium/issue13750/"
                             "altium2kicad_region_soldermask_expansion.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );
    BOOST_REQUIRE( board );

    std::vector<PCB_SHAPE*> copperPolys;
    std::vector<PCB_SHAPE*> maskPolys;

    for( BOARD_ITEM* item : board->Drawings() )
    {
        if( item->Type() != PCB_SHAPE_T )
            continue;

        PCB_SHAPE* shape = static_cast<PCB_SHAPE*>( item );

        if( shape->GetShape() != SHAPE_T::POLY )
            continue;

        if( shape->GetLayer() == F_Cu )
            copperPolys.push_back( shape );
        else if( shape->GetLayer() == F_Mask )
            maskPolys.push_back( shape );
    }

    // Two top-copper regions, exactly one of which carries the soldermask relief
    BOOST_REQUIRE_EQUAL( copperPolys.size(), 2 );
    BOOST_REQUIRE_EQUAL( maskPolys.size(), 1 );

    // Zero expansion here, so the mask aperture must exactly match its region, not just overlap it,
    // and must match exactly one region, else an off-by-one primitive association would still pass
    PCB_SHAPE* mask = maskPolys.front();
    int        exactMatches = 0;

    for( PCB_SHAPE* copper : copperPolys )
    {
        SHAPE_POLY_SET missing = copper->GetPolyShape().CloneDropTriangulation();
        missing.BooleanSubtract( mask->GetPolyShape() );

        SHAPE_POLY_SET extra = mask->GetPolyShape().CloneDropTriangulation();
        extra.BooleanSubtract( copper->GetPolyShape() );

        if( missing.IsEmpty() && extra.IsEmpty() )
            exactMatches++;
    }

    BOOST_CHECK_MESSAGE( exactMatches == 1, "F_Mask relief aperture must exactly match exactly one copper region" );
}


// A component copper region carries a net in Altium, but as a custom pad it used to import
// unconnected, breaking every connection the part makes through its own copper
BOOST_AUTO_TEST_CASE( ComponentCopperRegionNets )
{
    std::string dataPath =
            KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    int regionCount = 0;
    int connectedCount = 0;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            PCB_LAYER_ID copperLayer = pad->IsOnLayer( F_Cu ) ? F_Cu : B_Cu;

            // Region pads sit on a 1 IU anchor, and one that touches its pad takes that number
            if( pad->GetShape( copperLayer ) != PAD_SHAPE::CUSTOM || pad->GetSize( copperLayer ).x > 1 )
                continue;

            regionCount++;

            if( pad->GetNetCode() > 0 )
            {
                connectedCount++;
                BOOST_CHECK( !pad->GetNetname().IsEmpty() );
            }
        }
    }

    BOOST_REQUIRE_GT( regionCount, 0 );
    BOOST_CHECK_GT( connectedCount, 0 );
}


// Netted component copper must join the pad it touches, or it is left behind when the part moves
BOOST_AUTO_TEST_CASE( ComponentCopperJoinsItsPad )
{
    std::string dataPath =
            KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    int joined = 0;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            PCB_LAYER_ID copperLayer = pad->IsOnLayer( F_Cu ) ? F_Cu : B_Cu;

            if( pad->GetShape( copperLayer ) == PAD_SHAPE::CUSTOM && pad->GetSize( copperLayer ).x <= 1
                && pad->GetNetCode() > 0 && !pad->GetNumber().IsEmpty() )
            {
                joined++;
            }
        }
    }

    BOOST_TEST_MESSAGE( "joined " << joined );
    BOOST_CHECK_GT( joined, 0 );
}


/**
 * Component copper regions become custom pads whose primitives are built in board coordinates,
 * but a PAD defaults to its footprint's angle and serializes the footprint-relative one, so the
 * geometry is rotated twice unless the absolute orientation is forced to zero.
 */
BOOST_AUTO_TEST_CASE( ComponentCopperRegionOrientation )
{
    std::string dataPath =
            KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue24456/Fastino_Ground_Isolator.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    int regionCount = 0;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        if( footprint->GetOrientation().IsZero() )
            continue;

        for( PAD* pad : footprint->Pads() )
        {
            PCB_LAYER_ID copperLayer = pad->IsOnLayer( F_Cu ) ? F_Cu : B_Cu;

            // Region-derived pads are the custom-shaped ones Altium left without a number
            if( pad->GetShape( copperLayer ) != PAD_SHAPE::CUSTOM || !pad->GetNumber().IsEmpty() )
                continue;

            regionCount++;

            // PAD normalizes the library-frame angle, so cancelling the footprint rotation
            // leaves the absolute angle at a full turn rather than at zero
            EDA_ANGLE absolute = pad->GetOrientation();
            absolute.Normalize();

            BOOST_CHECK_MESSAGE( absolute.IsZero(),
                                 wxString::Format( wxT( "Region pad in %s is rotated %.1f degrees" ),
                                                   footprint->GetReference(), absolute.AsDegrees() ) );
            BOOST_CHECK( !pad->GetFPRelativeOrientation().IsZero() );
        }
    }

    BOOST_REQUIRE_GT( regionCount, 0 );
}


// The importer recentres the board on the page after parsing and shifts both origins by that same
// vector, so only the origin's offset from the board outline survives the move
static void checkImportedOriginOffset( PCB_IO_ALTIUM_DESIGNER& aPlugin,
                                       const std::string& aRelativePath,
                                       double aExpectedXmm, double aExpectedYmm )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + aRelativePath;

    std::unique_ptr<BOARD> board = aPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE( board );

    const BOARD_DESIGN_SETTINGS& bds = board->GetDesignSettings();

    // Altium carries a single relative origin, so both KiCad origins have to land on it
    BOOST_CHECK( bds.GetGridOrigin() == bds.GetAuxOrigin() );

    BOX2I outline = board->GetBoardEdgesBoundingBox();

    BOOST_REQUIRE_GT( outline.GetArea(), 0 );

    double offsetXmm = pcbIUScale.IUTomm( bds.GetGridOrigin().x - outline.GetLeft() );
    double offsetYmm = pcbIUScale.IUTomm( bds.GetGridOrigin().y - outline.GetTop() );

    // Absorbs the edge-cut stroke width the bounding box adds, far below the tens of millimetres
    // separating the relative origin from the sheet corner on these boards
    const double toleranceMm = 1.0;

    BOOST_CHECK_MESSAGE( std::abs( offsetXmm - aExpectedXmm ) < toleranceMm,
                         wxString::Format( "%s: origin sits %.3f mm right of the outline corner, "
                                           "expected %.3f",
                                           aRelativePath, offsetXmm, aExpectedXmm ) );

    BOOST_CHECK_MESSAGE( std::abs( offsetYmm - aExpectedYmm ) < toleranceMm,
                         wxString::Format( "%s: origin sits %.3f mm below the outline corner, "
                                           "expected %.3f",
                                           aRelativePath, offsetYmm, aExpectedYmm ) );
}


// https://gitlab.com/kicad/code/kicad/-/issues/25057
BOOST_AUTO_TEST_CASE( RelativeOriginNotSheetCorner )
{
    // The sheet corner would land 186.600/142.375 mm from these offsets
    checkImportedOriginOffset( m_altiumPlugin,
                               "plugins/altium/eDP_adapter_dvt1_source/eDP_adapter_dvt1.PcbDoc",
                               46.300, 7.400 );

    // Origin sits on the left edge; the sheet corner would land 51.308/50.165 mm away
    checkImportedOriginOffset( m_altiumPlugin, "plugins/altium/issue24847/PCB1.PcbDoc", 0.000,
                               15.000 );
}


// https://gitlab.com/kicad/code/kicad/-/issues/25362
// FB36 has two component bodies naming one model; the importer used to hash and link the
// freed duplicate that AddFile() had already dropped
BOOST_AUTO_TEST_CASE( SharedComponentBodyModelEmbeddedOnce )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir()
                           + "plugins/altium/issue25362/OpenRex_V1I1_PCB_reduced.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE_EQUAL( board->Footprints().size(), 1 );

    FOOTPRINT*            footprint = board->Footprints().front();
    const EMBEDDED_FILES* files = footprint->GetEmbeddedFiles();

    BOOST_REQUIRE_EQUAL( files->EmbeddedFileMap().size(), 1 );

    const std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>& file =
            files->EmbeddedFileMap().begin()->second;

    BOOST_CHECK_EQUAL( file->name, wxString( wxS( "C0603.step" ) ) );
    BOOST_CHECK( file->type == EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::MODEL );

    // A freed file yields garbage here rather than the STEP payload, and the exact length plus
    // the closing tag pin the inflate loop against silently truncating a model
    const std::string step( file->decompressedData.begin(), file->decompressedData.end() );

    BOOST_REQUIRE_EQUAL( step.size(), 126391u );
    BOOST_CHECK( step.starts_with( "ISO-10303-21;" ) );
    BOOST_CHECK( step.ends_with( "END-ISO-10303-21;\r\n" ) );

    // CompressAndEncode runs on a worker thread against the file AddFile() handed back, so an
    // empty payload means that thread wrote into freed memory instead
    BOOST_CHECK_GT( file->compressedEncodedData.size(), 0 );
    BOOST_CHECK( file->Validate() );

    // Both bodies keep their own placement but must resolve to the one embedded model
    BOOST_REQUIRE_EQUAL( footprint->Models().size(), 2 );

    for( const FP_3DMODEL& model : footprint->Models() )
        BOOST_CHECK_EQUAL( model.m_Filename, file->GetLink() );
}


// https://gitlab.com/kicad/code/kicad/-/issues/25993
// Frame of a footprint rotated 180 degrees swung 23 mm away from its anchor
BOOST_AUTO_TEST_CASE( FramedDesignatorStaysBesideRotatedFootprint )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue25993/400151_reduced.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );

    BOOST_REQUIRE_EQUAL( board->Footprints().size(), 1 );

    FOOTPRINT*   footprint = board->Footprints().front();
    PCB_TEXTBOX* frame = nullptr;

    for( BOARD_ITEM* item : footprint->GraphicalItems() )
    {
        if( item->Type() == PCB_TEXTBOX_T )
            frame = static_cast<PCB_TEXTBOX*>( item );
    }

    BOOST_REQUIRE( frame );
    BOOST_REQUIRE( frame->GetDrawRotation().IsZero() );

    // Unrotated text starts at the frame's left edge, anchored at the footprint X
    BOOST_CHECK_SMALL( frame->GetBoundingBox().GetLeft() - footprint->GetPosition().x, pcbIUScale.mmToIU( 1.0 ) );
}


// The MID6 copper polygon of TI's TIDA-00204_revE3_PCB.PcbDoc, whose third vertex reads
// -111339.9634mil.  That is 2.8 m, past the int range, so it used to clamp to INT_MIN + 8 and
// stretch the zone across the whole coordinate space
BOOST_AUTO_TEST_CASE( PolygonVertexOutsideCoordinateRangeIsDiscarded )
{
    std::map<wxString, wxString> props = {
        { wxT( "VX0" ), wxT( "3481.9999mil" ) },   { wxT( "VY0" ), wxT( "2818.9999mil" ) },
        { wxT( "VX1" ), wxT( "3506.9999mil" ) },   { wxT( "VY1" ), wxT( "2843.9999mil" ) },
        { wxT( "VX2" ), wxT( "-111339.9634mil" ) }, { wxT( "VY2" ), wxT( "2834mil" ) },
        { wxT( "VX3" ), wxT( "3756.9998mil" ) },   { wxT( "VY3" ), wxT( "2834mil" ) },
        { wxT( "VX4" ), wxT( "3771.9999mil" ) },   { wxT( "VY4" ), wxT( "2818.9999mil" ) },
        { wxT( "VX5" ), wxT( "3772mil" ) },        { wxT( "VY5" ), wxT( "2634mil" ) },
        { wxT( "VX6" ), wxT( "3757mil" ) },        { wxT( "VY6" ), wxT( "2619mil" ) },
        { wxT( "VX7" ), wxT( "3614.5mil" ) },      { wxT( "VY7" ), wxT( "2619.0001mil" ) },
        { wxT( "VX8" ), wxT( "3583.0001mil" ) },   { wxT( "VY8" ), wxT( "2587.5mil" ) },
        { wxT( "VX9" ), wxT( "3573.9998mil" ) },   { wxT( "VY9" ), wxT( "2587.4999mil" ) },
        { wxT( "VX10" ), wxT( "3542.5005mil" ) },  { wxT( "VY10" ), wxT( "2619.0001mil" ) },
        { wxT( "VX11" ), wxT( "3522mil" ) },       { wxT( "VY11" ), wxT( "2619mil" ) },
        { wxT( "VX12" ), wxT( "3497mil" ) },       { wxT( "VY12" ), wxT( "2619mil" ) },
        { wxT( "VX13" ), wxT( "3482mil" ) },       { wxT( "VY13" ), wxT( "2634mil" ) },
        { wxT( "VX14" ), wxT( "3481.9999mil" ) },  { wxT( "VY14" ), wxT( "2818.9999mil" ) },
    };

    std::vector<ALTIUM_VERTICE> vertices;
    int                         discarded = 0;

    altium_parse_polygons( props, vertices, &discarded );

    BOOST_CHECK_EQUAL( discarded, 1 );
    BOOST_REQUIRE_EQUAL( vertices.size(), 14 );

    BOX2I bbox;

    for( const ALTIUM_VERTICE& vertex : vertices )
        bbox.Merge( vertex.position );

    // The representable vertices span 7.366 x 6.5151 mm around x = 88.4 mm; keeping the clamped
    // one put the left edge at INT_MIN + 8 and overflowed the width itself
    BOOST_CHECK_EQUAL( bbox.GetLeft(), 88442800 );
    BOOST_CHECK_EQUAL( bbox.GetWidth(), 7366000 );
    BOOST_CHECK_EQUAL( bbox.GetHeight(), 6515100 );

    // Every survivor keeps its own coordinates, so nothing was renumbered or shifted
    BOOST_CHECK_EQUAL( vertices[1].position, VECTOR2I( 89077800, -72237600 ) );
    BOOST_CHECK_EQUAL( vertices[2].position, VECTOR2I( 95427800, -71983600 ) );
}


/**
 * Altium net names are not case sensitive, so board and schematic may spell the same net
 * differently. A project import must take the schematic casing. A board imported alone must
 * keep the names stored in the file.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25374
 */
BOOST_AUTO_TEST_CASE( NetNamesTakeSchematicCase )
{
    std::string dataDir = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/issue25374/";

    std::map<std::string, UTF8> props;
    props["sch0"] = dataDir + "altium_import_netname.SchDoc";

    PCB_IO_ALTIUM_CIRCUIT_STUDIO plugin;
    std::unique_ptr<BOARD>       board = plugin.LoadBoard( dataDir + "altium_import_netname.CSPcbDoc", &props );

    BOOST_CHECK( board->FindNet( wxT( "all_low_letter" ) ) );
    BOOST_CHECK( board->FindNet( wxT( "UperCamelCase" ) ) );
    BOOST_CHECK( board->FindNet( wxT( "lowerCamelCase" ) ) );
    BOOST_CHECK( board->FindNet( wxT( "ALL_BIG_LETTER" ) ) );
    BOOST_CHECK( board->FindNet( wxT( "GND" ) ) );
    BOOST_CHECK( !board->FindNet( wxT( "ALL_LOW_LETTER" ) ) );

    PCB_IO_ALTIUM_CIRCUIT_STUDIO standalonePlugin;
    std::unique_ptr<BOARD> standaloneBoard = standalonePlugin.LoadBoard( dataDir + "altium_import_netname.CSPcbDoc" );

    BOOST_CHECK( standaloneBoard->FindNet( wxT( "ALL_LOW_LETTER" ) ) );
    BOOST_CHECK( !standaloneBoard->FindNet( wxT( "all_low_letter" ) ) );
}


// C75 on top and C46 on the bottom both carry a STEP body at MODEL.2D.ROTATION 90 on a footprint
// turned 90 degrees. The top model used to land turned 180 degrees from the footprint
BOOST_AUTO_TEST_CASE( BodyTwoDRotationFollowsBoardSide )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir() + "plugins/altium/wrs_low_jitter/mini_backplane.PcbDoc";

    std::unique_ptr<BOARD> board = m_altiumPlugin.LoadBoard( dataPath, nullptr );
    BOOST_REQUIRE( board );

    for( const wxString& ref : { wxString( wxS( "C75" ) ), wxString( wxS( "C46" ) ) } )
    {
        BOOST_TEST_CONTEXT( ref )
        {
            FOOTPRINT* footprint = board->FindFootprintByReference( ref );

            BOOST_REQUIRE( footprint );
            BOOST_REQUIRE_EQUAL( footprint->Models().size(), 1 );
            BOOST_CHECK_SMALL( footprint->Models().front().m_Rotation.z, 1e-9 );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
