/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 Jon Evans <jon@craftyjon.com>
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

#include <boost/test/unit_test.hpp>
#include <memory>
#include <limits>
#include <import_export.h>
#include <qa_utils/api_test_utils.h>
#include <qa_utils/wx_utils/wx_assert.h>
#include <pcbnew_utils/board_test_utils.h>
#include <settings/settings_manager.h>

#include <api/api_capabilities.h>
#include <api/board/board_types.pb.h>
#include <api/common/capabilities.pb.h>
#include <api/common/types/embedded_files.pb.h>

#include <board.h>
#include <embedded_files.h>
#include <footprint.h>
#include <pcb_barcode.h>
#include <pcb_3d_body.h>
#include <pcb_dimension.h>
#include <pcb_drill_chart.h>
#include <pcb_drill_map.h>
#include <pcb_grid_item.h>
#include <pad.h>
#include <pcb_reference_image.h>
#include <pcb_shape.h>
#include <pcb_table.h>
#include <pcb_text.h>
#include <pcb_textbox.h>
#include <pcb_track.h>
#include <zone.h>


BOOST_AUTO_TEST_SUITE( ApiProto )

struct PROTO_TEST_FIXTURE
{
    PROTO_TEST_FIXTURE()
    { }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};


BOOST_FIXTURE_TEST_CASE( BoardTypes, PROTO_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "api_kitchen_sink", m_board );

    int barcodeCount = 0;
    int drillChartCount = 0;
    int drillMapCount = 0;
    int referenceImageCount = 0;
    int tableCount = 0;
    int textCount = 0;
    int textBoxCount = 0;
    int shapeCount = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        switch( track->Type() )
        {
        case PCB_TRACE_T:
            testProtoFromKiCadObject<kiapi::board::types::Track>( track, m_board.get() );
            break;

        case PCB_ARC_T:
            testProtoFromKiCadObject<kiapi::board::types::Arc>( static_cast<PCB_ARC*>( track ),
                                                                m_board.get() );
            break;

        case PCB_VIA_T:
            testProtoFromKiCadObject<kiapi::board::types::Via>( static_cast<PCB_VIA*>( track ),
                                                                m_board.get() );
            break;

        default:
            wxFAIL;
        }
    }

    for( FOOTPRINT* footprint : m_board->Footprints() )
        testProtoFromKiCadObject<kiapi::board::types::FootprintInstance>( footprint, m_board.get() );

    for( ZONE* zone : m_board->Zones() )
        testProtoFromKiCadObject<kiapi::board::types::Zone>( zone, m_board.get() );

    for( BOARD_ITEM* item : m_board->Drawings() )
    {
        switch( item->Type() )
        {
        case PCB_DIM_ALIGNED_T:
            testProtoFromKiCadObject<kiapi::board::types::Dimension>(
                    static_cast<PCB_DIM_ALIGNED*>( item ), m_board.get() );
            break;

        case PCB_DIM_ORTHOGONAL_T:
            testProtoFromKiCadObject<kiapi::board::types::Dimension>(
                    static_cast<PCB_DIM_ORTHOGONAL*>( item ), m_board.get() );
            break;

        case PCB_DIM_CENTER_T:
            testProtoFromKiCadObject<kiapi::board::types::Dimension>(
                    static_cast<PCB_DIM_CENTER*>( item ), m_board.get() );
            break;

        case PCB_DIM_LEADER_T:
            testProtoFromKiCadObject<kiapi::board::types::Dimension>(
                    static_cast<PCB_DIM_LEADER*>( item ), m_board.get() );
            break;

        case PCB_DIM_RADIAL_T:
            testProtoFromKiCadObject<kiapi::board::types::Dimension>(
                    static_cast<PCB_DIM_RADIAL*>( item ), m_board.get() );
            break;

        case PCB_BARCODE_T:
            testProtoFromKiCadObject<kiapi::board::types::Barcode>(
                    static_cast<PCB_BARCODE*>( item ), m_board.get() );
            ++barcodeCount;
            break;

        case PCB_REFERENCE_IMAGE_T:
            testProtoFromKiCadObject<kiapi::board::types::ReferenceImage>(
                    static_cast<PCB_REFERENCE_IMAGE*>( item ), m_board.get() );
            ++referenceImageCount;
            break;

        case PCB_DRILL_CHART_T:
            testProtoFromKiCadObject<kiapi::board::types::DrillChart>(
                    static_cast<PCB_DRILL_CHART*>( item ), m_board.get() );
            ++drillChartCount;
            break;

        case PCB_DRILL_MAP_T:
            testProtoFromKiCadObject<kiapi::board::types::DrillMap>(
                    static_cast<PCB_DRILL_MAP*>( item ), m_board.get() );
            ++drillMapCount;
            break;

        case PCB_TABLE_T:
            testProtoFromKiCadObject<kiapi::board::types::Table>( static_cast<PCB_TABLE*>( item ), m_board.get() );
            ++tableCount;
            break;

        case PCB_TEXT_T:
            testProtoFromKiCadObject<kiapi::board::types::BoardText>(
                    static_cast<PCB_TEXT*>( item ), m_board.get() );
            ++textCount;
            break;

        case PCB_TEXTBOX_T:
            testProtoFromKiCadObject<kiapi::board::types::BoardTextBox>(
                    static_cast<PCB_TEXTBOX*>( item ), m_board.get() );
            ++textBoxCount;
            break;

        case PCB_SHAPE_T:
            testProtoFromKiCadObject<kiapi::board::types::BoardGraphicShape>(
                    static_cast<PCB_SHAPE*>( item ), m_board.get() );
            ++shapeCount;
            break;

        default: break;
        }
    }

    BOOST_CHECK_GT( barcodeCount, 0 );
    BOOST_CHECK_GT( drillChartCount, 0 );
    BOOST_CHECK_GT( drillMapCount, 0 );
    BOOST_CHECK_GT( referenceImageCount, 0 );
    BOOST_CHECK_GT( tableCount, 0 );
    BOOST_CHECK_GT( textCount, 0 );
    BOOST_CHECK_GT( textBoxCount, 0 );
    BOOST_CHECK_GT( shapeCount, 0 );
}


BOOST_AUTO_TEST_CASE( FootprintExcludeFromSimulationRoundTrip )
{
    BOARD     board;
    FOOTPRINT footprint( &board );

    footprint.SetExcludedFromSim( true );

    testProtoFromKiCadObject<kiapi::board::types::FootprintInstance>( &footprint, &board );
}


BOOST_AUTO_TEST_CASE( FootprintFieldAngleRoundTrip )
{
    BOARD     board;
    FOOTPRINT footprint( &board );

    footprint.SetOrientation( EDA_ANGLE( 30, DEGREES_T ) );
    footprint.Reference().SetTextAngle( EDA_ANGLE( 120, DEGREES_T ) );

    google::protobuf::Any proto;
    footprint.Serialize( proto );

    FOOTPRINT restored( &board );
    BOOST_REQUIRE( restored.Deserialize( proto ) );

    // Proto comparison misses this since the stale angle is not serialized
    BOOST_CHECK_EQUAL( restored.Reference().GetTextAngle().AsDegrees(), 120.0 );
}


BOOST_AUTO_TEST_CASE( FootprintDimensionRoundTrip )
{
    BOARD     board;
    FOOTPRINT footprint( &board );

    PCB_DIM_ALIGNED* dimension = new PCB_DIM_ALIGNED( &footprint );
    dimension->SetStart( VECTOR2I( 0, 0 ) );
    dimension->SetEnd( VECTOR2I( 1000000, 0 ) );
    footprint.Add( dimension );

    google::protobuf::Any proto;
    footprint.Serialize( proto );

    FOOTPRINT restored( &board );
    BOOST_REQUIRE( restored.Deserialize( proto ) );

    BOOST_CHECK_EQUAL( restored.GraphicalItems().size(), 1 );
}


BOOST_AUTO_TEST_CASE( DimensionTextAngleRoundTrip )
{
    BOARD           board;
    PCB_DIM_ALIGNED dimension( &board );

    dimension.SetStart( VECTOR2I( 0, 0 ) );
    dimension.SetEnd( VECTOR2I( 1000000, 0 ) );
    dimension.SetKeepTextAligned( false );
    dimension.SetTextAngle( EDA_ANGLE( 45, DEGREES_T ) );

    google::protobuf::Any proto;
    dimension.Serialize( proto );

    PCB_DIM_ALIGNED restored( &board );
    BOOST_REQUIRE( restored.Deserialize( proto ) );

    BOOST_CHECK_EQUAL( restored.GetTextAngle().AsDegrees(), 45.0 );
}


BOOST_AUTO_TEST_CASE( FootprintNetTieEscapedPadRoundTrip )
{
    BOARD     board;
    FOOTPRINT footprint( &board );

    // The file format escapes a comma inside a pad number with a backslash
    footprint.AddNetTiePadGroup( wxS( "A\\,B, C" ) );

    kiapi::board::types::Footprint proto;
    footprint.SerializeDefinition( &proto );

    BOOST_REQUIRE_EQUAL( proto.net_ties_size(), 1 );
    BOOST_REQUIRE_EQUAL( proto.net_ties( 0 ).pad_number_size(), 2 );
    BOOST_CHECK_EQUAL( proto.net_ties( 0 ).pad_number( 0 ), "A,B" );
    BOOST_CHECK_EQUAL( proto.net_ties( 0 ).pad_number( 1 ), "C" );

    FOOTPRINT restored( &board );
    BOOST_REQUIRE( restored.DeserializeDefinition( proto ) );

    std::map<wxString, int> groups = restored.MapPadNumbersToNetTieGroups();

    BOOST_CHECK( groups.contains( wxS( "A,B" ) ) && groups[wxS( "A,B" )] == 0 );
    BOOST_CHECK( groups.contains( wxS( "C" ) ) && groups[wxS( "C" )] == 0 );
}


BOOST_FIXTURE_TEST_CASE( DrillChartColumnWidths, PROTO_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "api_kitchen_sink", m_board );

    PCB_DRILL_CHART* chart = nullptr;

    for( BOARD_ITEM* item : m_board->Drawings() )
    {
        if( item->Type() == PCB_DRILL_CHART_T )
        {
            chart = static_cast<PCB_DRILL_CHART*>( item );
            break;
        }
    }

    BOOST_REQUIRE( chart );

    google::protobuf::Any any;
    chart->Serialize( any );
    kiapi::board::types::DrillChart proto;
    BOOST_REQUIRE( any.UnpackTo( &proto ) );
    BOOST_REQUIRE_GT( proto.columns_size(), 0 );
    BOOST_CHECK_EQUAL( proto.columns( 0 ).width().value_nm(), 16000000 );

    for( int64_t width : { int64_t( 0 ), int64_t( GENERATED_TABLE_MAX_COLUMN_WIDTH ) } )
    {
        proto.mutable_columns( 0 )->mutable_width()->set_value_nm( width );
        (void) any.PackFrom( proto );
        PCB_DRILL_CHART restored( m_board.get() );
        BOOST_REQUIRE( restored.Deserialize( any ) );
        BOOST_CHECK_EQUAL( restored.Columns().front().m_Width, width );
    }

    for( int64_t width : { int64_t( -1 ), int64_t( GENERATED_TABLE_MAX_COLUMN_WIDTH ) + 1,
                          std::numeric_limits<int64_t>::max() } )
    {
        proto.mutable_columns( 0 )->mutable_width()->set_value_nm( width );
        (void) any.PackFrom( proto );
        PCB_DRILL_CHART restored( m_board.get() );
        BOOST_REQUIRE( restored.Deserialize( any ) );
        BOOST_CHECK_EQUAL( restored.Columns().front().m_Width,
                           width < 0 ? 0 : GENERATED_TABLE_MAX_COLUMN_WIDTH );
    }
}


BOOST_FIXTURE_TEST_CASE( Padstacks, PROTO_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "padstacks", m_board );

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        switch( track->Type() )
        {
        case PCB_VIA_T:
            testProtoFromKiCadObject<kiapi::board::types::Via>( static_cast<PCB_VIA*>( track ), m_board.get() );
            break;

        default:
            wxFAIL;
        }
    }

    for( FOOTPRINT* footprint : m_board->Footprints() )
        testProtoFromKiCadObject<kiapi::board::types::FootprintInstance>( footprint, m_board.get() );
}


BOOST_FIXTURE_TEST_CASE( EmbeddedFiles, PROTO_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "api_kitchen_sink", m_board );

    for( const FOOTPRINT* fp : m_board->Footprints() )
    {
        if( fp->EmbeddedFileMap().empty() )
            continue;

        BOOST_TEST_CONTEXT( wxString::Format( wxS( "Footprint %s embedded files" ), fp->m_Uuid.AsStdString() ) )
        {
            google::protobuf::Any any;
            fp->Serialize( any );

            kiapi::board::types::FootprintInstance proto;
            BOOST_CHECK( any.UnpackTo( &proto ) );

            BOOST_CHECK_GT( proto.embedded_files().files_size(), 0 );

            const kiapi::common::types::EmbeddedFile& file = proto.embedded_files().files( 0 );
            BOOST_CHECK( !file.data().empty() );

            std::unique_ptr<FOOTPRINT> roundTripped = std::make_unique<FOOTPRINT>( m_board.get() );
            BOOST_CHECK( roundTripped->Deserialize( any ) );

            for( const auto& [name, expected] : fp->EmbeddedFileMap() )
            {
                const EMBEDDED_FILES::EMBEDDED_FILE* actual = roundTripped->GetEmbeddedFile( name );
                BOOST_CHECK_MESSAGE( actual, wxString::Format( wxS( "Embedded file '%s' missing after round-trip" ), name ).c_str() );
                BOOST_CHECK_EQUAL( magic_enum::enum_name( expected->type ), magic_enum::enum_name( actual->type ) );
                BOOST_CHECK_EQUAL( expected->data_hash, actual->data_hash );
                BOOST_CHECK_EQUAL( expected->compressedEncodedData, actual->compressedEncodedData );
            }
        }
    }
}


/**
 * Round-trip a copper-thieving zone through the protobuf API.  The shared
 * testProtoFromKiCadObject helper relies on ZONE::operator==, which by
 * existing precedent does not compare fill-mode or hatch/thieving fields,
 * so we hand-check every thieving field plus the netless invariant.
 */
BOOST_FIXTURE_TEST_CASE( CopperThievingZoneRoundTrip, PROTO_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();

    ZONE* zone = new ZONE( m_board.get() );
    zone->SetLayer( F_Cu );
    zone->AppendCorner( VECTOR2I( 0, 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 5 ), 0 ), -1 );
    zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 5 ), pcbIUScale.mmToIU( 5 ) ), -1 );
    zone->AppendCorner( VECTOR2I( 0, pcbIUScale.mmToIU( 5 ) ), -1 );
    zone->SetFillMode( ZONE_FILL_MODE::COPPER_THIEVING );

    THIEVING_SETTINGS thieving;
    thieving.pattern      = THIEVING_PATTERN::SQUARES;
    thieving.element_size = pcbIUScale.mmToIU( 0.75 );
    thieving.gap        = pcbIUScale.mmToIU( 2.0 );
    thieving.line_width   = pcbIUScale.mmToIU( 0.4 );
    thieving.stagger      = true;
    thieving.orientation     = EDA_ANGLE( 15.0, DEGREES_T );
    zone->SetThievingSettings( thieving );

    m_board->Add( zone );

    google::protobuf::Any any;
    BOOST_REQUIRE_NO_THROW( zone->Serialize( any ) );

    kiapi::board::types::Zone proto;
    BOOST_REQUIRE( any.UnpackTo( &proto ) );
    BOOST_REQUIRE( proto.has_copper_settings() );
    BOOST_REQUIRE( proto.copper_settings().has_thieving_settings() );

    std::unique_ptr<ZONE> roundTripped = std::make_unique<ZONE>( m_board.get() );
    BOOST_REQUIRE( roundTripped->Deserialize( any ) );

    BOOST_CHECK( roundTripped->GetFillMode() == ZONE_FILL_MODE::COPPER_THIEVING );
    // A board with no netinfo list returns GetNetCode() == -1 for an unbound zone.
    // The invariant we want is "no real net assigned"; netcode > 0 would mean a leak.
    BOOST_CHECK_LE( roundTripped->GetNetCode(), 0 );

    const THIEVING_SETTINGS& loaded = roundTripped->GetThievingSettings();
    BOOST_CHECK( loaded.pattern == THIEVING_PATTERN::SQUARES );
    BOOST_CHECK_EQUAL( loaded.element_size, thieving.element_size );
    BOOST_CHECK_EQUAL( loaded.gap, thieving.gap );
    BOOST_CHECK_EQUAL( loaded.line_width, thieving.line_width );
    BOOST_CHECK_EQUAL( loaded.stagger, true );
    BOOST_CHECK( loaded.orientation.GetAngle() == EDA_ANGLE( 15.0, DEGREES_T ) );
}


BOOST_AUTO_TEST_CASE( GridItems )
{
    const auto makeGridItem =
            []()
            {
                return std::make_unique<PCB_GRID_ITEM>( nullptr );
            };

    PCB_GRID_ITEM cartesian( nullptr );
    cartesian.SetGridItemType( PCB_GRID_TYPE::CARTESIAN );
    cartesian.SetPosition( VECTOR2I( 1000000, -2000000 ) );
    cartesian.SetOrientationDegrees( 30.0 );
    cartesian.SetExtent( VECTOR2I( 5000000, 4000000 ) );
    cartesian.SetSpacing( VECTOR2I( 250000, 500000 ) );
    cartesian.SetAssignedPriority( 3 );
    cartesian.SetTickInterval( 5 );
    cartesian.SetAffectsRouting( false );
    cartesian.SetLocked( true );

    testProtoFromKiCadObject<kiapi::board::types::GridItem>( &cartesian, makeGridItem );

    PCB_GRID_ITEM polar( nullptr );
    polar.SetGridItemType( PCB_GRID_TYPE::POLAR );
    polar.SetPosition( VECTOR2I( -750000, 125000 ) );
    polar.SetRadiusExtent( 8000000 );
    polar.SetRadiusSpacing( 1000000 );
    polar.SetPhiExtentDegrees( 270.0 );
    polar.SetPhiSpacingDegrees( 7.5 );
    polar.SetAssignedPriority( 1 );
    polar.SetAffectsCursor( false );
    polar.SetAffectsPlacement( false );

    testProtoFromKiCadObject<kiapi::board::types::GridItem>( &polar, makeGridItem );

    // The polar half of the grid must survive, not just the shared linear fields.
    google::protobuf::Any any;
    polar.Serialize( any );

    std::unique_ptr<PCB_GRID_ITEM> roundTripped = makeGridItem();
    BOOST_REQUIRE( roundTripped->Deserialize( any ) );

    BOOST_CHECK( roundTripped->GetGridItemType() == PCB_GRID_TYPE::POLAR );
    BOOST_CHECK_EQUAL( roundTripped->GetRadiusExtent(), 8000000 );
    BOOST_CHECK_EQUAL( roundTripped->GetRadiusSpacing(), 1000000 );
    BOOST_CHECK( roundTripped->GetPhiExtent() == EDA_ANGLE( 270.0, DEGREES_T ) );
    BOOST_CHECK( roundTripped->GetPhiSpacing() == EDA_ANGLE( 7.5, DEGREES_T ) );
    BOOST_CHECK_EQUAL( roundTripped->GetAffectsCursor(), false );
    BOOST_CHECK_EQUAL( roundTripped->GetAffectsRouting(), true );
    BOOST_CHECK_EQUAL( roundTripped->GetAffectsPlacement(), false );
    BOOST_CHECK_EQUAL( roundTripped->IsLocked(), false );
}


BOOST_AUTO_TEST_CASE( Body3D )
{
    const auto makeBody =
            []()
            {
                return std::make_unique<PCB_3D_BODY>();
            };

    // Populated body, including both layer sentinels
    PCB_3D_BODY populated;
    EXTRUDED_3D_BODY& extruded = *populated.MutableExtruded();
    extruded.m_height = pcbIUScale.mmToIU( 2.5 );
    extruded.m_standoff = pcbIUScale.mmToIU( 0.1 );
    extruded.m_layer = F_CrtYd;
    extruded.m_material = EXTRUSION_MATERIAL::METAL;
    extruded.m_color = KIGFX::COLOR4D( 0.8, 0.4, 0.0, 0.9 );
    extruded.m_offset = VECTOR3D( 1.0, -0.5, 0.2 );
    extruded.m_scale = VECTOR3D( 1.5, 0.8, 2.0 );
    extruded.m_rotation = VECTOR3D( 10.0, 20.0, 45.0 );
    extruded.m_show = false;

    testProtoFromKiCadObject<kiapi::board::types::Body3D>( &populated, makeBody );

    PCB_3D_BODY autoLayer;
    autoLayer.MutableExtruded()->m_layer = UNDEFINED_LAYER;

    testProtoFromKiCadObject<kiapi::board::types::Body3D>( &autoLayer, makeBody );

    PCB_3D_BODY padBBox;
    padBBox.MutableExtruded()->m_layer = UNSELECTED_LAYER;

    testProtoFromKiCadObject<kiapi::board::types::Body3D>( &padBBox, makeBody );

    // No color set: the optional must stay absent across the round trip
    google::protobuf::Any any;
    autoLayer.Serialize( any );

    kiapi::board::types::Body3D msg;
    BOOST_REQUIRE( any.UnpackTo( &msg ) );
    BOOST_CHECK( !msg.extruded().has_color() );

    // A model-kind body is reserved and must be rejected on deserialize
    msg.set_kind( kiapi::board::types::BDK_MODEL );
    BOOST_REQUIRE( any.PackFrom( msg ) );

    std::unique_ptr<PCB_3D_BODY> modelBody = makeBody();
    BOOST_CHECK( !modelBody->Deserialize( any ) );

    // A body whose parent names a different footprint is still imported as a child
    BOARD    board;
    FOOTPRINT target( &board );

    kiapi::board::types::Footprint definition;

    msg.Clear();
    msg.set_kind( kiapi::board::types::BDK_EXTRUDED );
    msg.mutable_id()->set_value( KIID().AsStdString() );
    msg.mutable_parent()->set_value( "00000000-0000-0000-0000-000000000001" );
    msg.mutable_extruded()->mutable_height()->set_value_nm( pcbIUScale.mmToIU( 2 ) );
    BOOST_REQUIRE( any.PackFrom( msg ) );
    *definition.add_items() = any;

    BOOST_CHECK( target.DeserializeDefinition( definition ) );
    BOOST_CHECK( target.HasBody() );
    BOOST_CHECK_EQUAL( target.GetBody()->GetParentFootprint(), &target );

}

BOOST_AUTO_TEST_CASE( PadCustomShapeProxyItems )
{
    BOARD     board;
    FOOTPRINT footprint( &board );
    PAD       pad( &footprint );

    auto numberBox = std::make_shared<PCB_SHAPE>( &pad, SHAPE_T::RECTANGLE );
    numberBox->SetIsProxyItem();

    auto spokeTemplate = std::make_shared<PCB_SHAPE>( &pad, SHAPE_T::SEGMENT );
    spokeTemplate->SetIsProxyItem();

    auto plainShape = std::make_shared<PCB_SHAPE>( &pad, SHAPE_T::SEGMENT );

    google::protobuf::Any numberBoxAny;
    numberBox->Serialize( numberBoxAny );

    kiapi::board::types::BoardGraphicShape numberBoxProto;
    BOOST_REQUIRE( numberBoxAny.UnpackTo( &numberBoxProto ) );
    BOOST_REQUIRE( numberBoxProto.has_pad_custom_shape_options() );
    BOOST_CHECK( numberBoxProto.pad_custom_shape_options().is_number_box() );

    google::protobuf::Any spokeAny;
    spokeTemplate->Serialize( spokeAny );

    kiapi::board::types::BoardGraphicShape spokeProto;
    BOOST_REQUIRE( spokeAny.UnpackTo( &spokeProto ) );
    BOOST_REQUIRE( spokeProto.has_pad_custom_shape_options() );
    BOOST_CHECK( spokeProto.pad_custom_shape_options().is_thermal_spoke_template() );

    google::protobuf::Any plainAny;
    plainShape->Serialize( plainAny );

    kiapi::board::types::BoardGraphicShape plainProto;
    BOOST_REQUIRE( plainAny.UnpackTo( &plainProto ) );
    BOOST_CHECK( !plainProto.has_pad_custom_shape_options() );

    // A role arriving on a mismatched shape type is ignored
    google::protobuf::Any mismatchedAny;
    spokeTemplate->Serialize( mismatchedAny );

    kiapi::board::types::BoardGraphicShape mismatchedProto;
    BOOST_REQUIRE( mismatchedAny.UnpackTo( &mismatchedProto ) );
    mismatchedProto.clear_shape();
    mismatchedProto.mutable_shape()->mutable_rectangle()->mutable_top_left()->set_x_nm( 0 );
    mismatchedProto.mutable_shape()->mutable_rectangle()->mutable_top_left()->set_y_nm( 0 );
    mismatchedProto.mutable_shape()->mutable_rectangle()->mutable_bottom_right()->set_x_nm( 1 );
    mismatchedProto.mutable_shape()->mutable_rectangle()->mutable_bottom_right()->set_y_nm( 1 );
    BOOST_REQUIRE( mismatchedAny.PackFrom( mismatchedProto ) );

    PCB_SHAPE mismatched( &pad, SHAPE_T::RECTANGLE );
    BOOST_REQUIRE( mismatched.Deserialize( mismatchedAny ) );
    BOOST_CHECK( !mismatched.IsProxyItem() );
}


BOOST_AUTO_TEST_CASE( ResolveApiCapabilities )
{
    using kiapi::common::API_CAPABILITY_SET;
    using kiapi::common::ApiRequestHeader;
    using kiapi::common::ResolveApiCapabilities;
    using kiapi::common::capabilities::ApiCapability;

    const ApiCapability footprintCapability = ApiCapability::AC_FOOTPRINT_DEFINITION_LOCAL_COORDINATES;

    ApiRequestHeader   request;
    API_CAPABILITY_SET supported{ footprintCapability };

    BOOST_CHECK( ResolveApiCapabilities( request, supported ).empty() );

    request.add_client_capabilities( ApiCapability::AC_UNSPECIFIED );
    request.add_client_capabilities( static_cast<ApiCapability>( 12345 ) );
    BOOST_CHECK( ResolveApiCapabilities( request, supported ).empty() );

    request.add_client_capabilities( footprintCapability );
    request.add_client_capabilities( footprintCapability );

    API_CAPABILITY_SET active = ResolveApiCapabilities( request, supported );
    BOOST_REQUIRE_EQUAL( active.size(), 1u );
    BOOST_CHECK( active.contains( footprintCapability ) );

    BOOST_CHECK( ResolveApiCapabilities( request, {} ).empty() );
}


BOOST_AUTO_TEST_CASE( FootprintLocalCoordinatesRoundTrip )
{
    using namespace kiapi::board::types;

    const int mm = pcbIUScale.mmToIU( 1 );

    BOARD     board;
    FOOTPRINT footprint( &board );

    PAD* pad = new PAD( &footprint );
    pad->SetNumber( wxS( "1" ) );
    pad->SetPosition( VECTOR2I( mm, 2 * mm ) );
    pad->SetOrientation( EDA_ANGLE( 30, DEGREES_T ) );
    footprint.Add( pad );

    PCB_SHAPE* rect = new PCB_SHAPE( &footprint, SHAPE_T::RECTANGLE );
    rect->SetStart( VECTOR2I( -2 * mm, -3 * mm ) );
    rect->SetEnd( VECTOR2I( 4 * mm, 5 * mm ) );
    footprint.Add( rect );

    PCB_TEXT* text = new PCB_TEXT( &footprint );
    text->SetText( wxS( "local" ) );
    text->SetPosition( VECTOR2I( 3 * mm, -4 * mm ) );
    footprint.Add( text );

    PCB_TEXTBOX* textBox = new PCB_TEXTBOX( &footprint );
    textBox->SetText( wxS( "box" ) );
    textBox->SetPosition( VECTOR2I( -7 * mm, 2 * mm ) );
    textBox->SetEnd( VECTOR2I( -4 * mm, 5 * mm ) );
    textBox->SetTextAngle( EDA_ANGLE( 30, DEGREES_T ) );
    footprint.Add( textBox );

    PCB_DIM_ALIGNED* dimension = new PCB_DIM_ALIGNED( &footprint );
    dimension->SetStart( VECTOR2I( 1 * mm, 5 * mm ) );
    dimension->SetEnd( VECTOR2I( 6 * mm, 5 * mm ) );
    footprint.Add( dimension );

    PCB_BARCODE* barcode = new PCB_BARCODE( &footprint );
    barcode->SetText( wxS( "12345" ) );
    barcode->SetLayer( F_SilkS );
    barcode->SetPosition( VECTOR2I( -2 * mm, -6 * mm ) );
    barcode->SetWidth( 3 * mm );
    barcode->SetHeight( 3 * mm );
    barcode->SetKind( BARCODE_T::QR_CODE );
    barcode->AssembleBarcode();
    footprint.Add( barcode );

    ZONE* zone = new ZONE( &footprint );
    zone->SetLayer( F_Cu );
    zone->Outline()->NewOutline();
    zone->Outline()->Append( VECTOR2I( -1 * mm, -1 * mm ) );
    zone->Outline()->Append( VECTOR2I( 1 * mm, -1 * mm ) );
    zone->Outline()->Append( VECTOR2I( 1 * mm, 1 * mm ) );
    zone->Outline()->Append( VECTOR2I( -1 * mm, 1 * mm ) );
    zone->Outline()->Outline( 0 ).SetClosed( true );
    footprint.Add( zone );

    footprint.Reference().SetPosition( VECTOR2I( -5 * mm, 6 * mm ) );
    footprint.Reference().SetTextAngle( EDA_ANGLE( 15, DEGREES_T ) );

    footprint.SetPosition( VECTOR2I( 100 * mm, 50 * mm ) );
    footprint.SetOrientation( EDA_ANGLE( 45, DEGREES_T ) );

    BOOST_REQUIRE( pad->GetPosition() != VECTOR2I( mm, 2 * mm ) );
    BOOST_REQUIRE( rect->GetStart() != VECTOR2I( -2 * mm, -3 * mm ) );

    google::protobuf::Any any;
    footprint.Serialize( any, true );

    FootprintInstance proto;
    BOOST_REQUIRE( any.UnpackTo( &proto ) );
    BOOST_CHECK_EQUAL( proto.reference_field().text().text().position().x_nm(), -5 * mm );
    BOOST_CHECK_EQUAL( proto.reference_field().text().text().position().y_nm(), 6 * mm );

    bool sawPad = false;
    bool sawRect = false;
    bool sawText = false;

    for( const google::protobuf::Any& itemAny : proto.definition().items() )
    {
        std::string typeName;

        if( !google::protobuf::Any::ParseAnyTypeUrl( itemAny.type_url(), &typeName ) )
            continue;

        if( typeName == "kiapi.board.types.Pad" )
        {
            Pad padProto;
            BOOST_REQUIRE( itemAny.UnpackTo( &padProto ) );
            BOOST_CHECK_EQUAL( padProto.position().x_nm(), mm );
            BOOST_CHECK_EQUAL( padProto.position().y_nm(), 2 * mm );
            BOOST_CHECK_EQUAL( padProto.pad_stack().angle().value_degrees(), 30.0 );
            sawPad = true;
        }
        else if( typeName == "kiapi.board.types.BoardGraphicShape" )
        {
            BoardGraphicShape shapeProto;
            BOOST_REQUIRE( itemAny.UnpackTo( &shapeProto ) );
            BOOST_REQUIRE( shapeProto.has_shape() && shapeProto.shape().has_rectangle() );
            BOOST_CHECK_EQUAL( shapeProto.shape().rectangle().top_left().x_nm(), -2 * mm );
            BOOST_CHECK_EQUAL( shapeProto.shape().rectangle().top_left().y_nm(), -3 * mm );
            BOOST_CHECK_EQUAL( shapeProto.shape().rectangle().bottom_right().x_nm(), 4 * mm );
            BOOST_CHECK_EQUAL( shapeProto.shape().rectangle().bottom_right().y_nm(), 5 * mm );
            sawRect = true;
        }
        else if( typeName == "kiapi.board.types.BoardText" )
        {
            BoardText textProto;
            BOOST_REQUIRE( itemAny.UnpackTo( &textProto ) );
            BOOST_CHECK_EQUAL( textProto.text().position().x_nm(), 3 * mm );
            BOOST_CHECK_EQUAL( textProto.text().position().y_nm(), -4 * mm );
            sawText = true;
        }
    }

    BOOST_CHECK( sawPad );
    BOOST_CHECK( sawRect );
    BOOST_CHECK( sawText );

    FOOTPRINT restored( &board );
    BOOST_REQUIRE( restored.Deserialize( any, true ) );

    BOOST_CHECK_EQUAL( restored.GetPosition(), footprint.GetPosition() );
    BOOST_CHECK_EQUAL( restored.GetOrientationDegrees(), footprint.GetOrientationDegrees() );
    BOOST_REQUIRE_EQUAL( restored.Pads().size(), 1 );
    BOOST_CHECK_EQUAL( restored.Pads().front()->GetPosition(), pad->GetPosition() );
    BOOST_CHECK_EQUAL( restored.Pads().front()->GetLibraryPosition(), pad->GetLibraryPosition() );
    BOOST_CHECK_EQUAL( restored.Reference().GetPosition(), footprint.Reference().GetPosition() );
    BOOST_CHECK_EQUAL( restored.Reference().GetTextAngle().AsDegrees(),
                       footprint.Reference().GetTextAngle().AsDegrees() );
    BOOST_REQUIRE_EQUAL( restored.GraphicalItems().size(), footprint.GraphicalItems().size() );
    BOOST_REQUIRE_EQUAL( restored.Zones().size(), 1 );

    for( const BOARD_ITEM* item : restored.GraphicalItems() )
    {
        if( item->Type() == PCB_TEXTBOX_T )
        {
            const PCB_TEXTBOX* restoredBox = static_cast<const PCB_TEXTBOX*>( item );
            BOOST_CHECK_EQUAL( restoredBox->GetLibraryStart(), textBox->GetLibraryStart() );
            BOOST_CHECK_EQUAL( restoredBox->GetLibraryEnd(), textBox->GetLibraryEnd() );
        }
        else if( item->Type() == PCB_DIM_ALIGNED_T )
        {
            const PCB_DIM_ALIGNED* restoredDim = static_cast<const PCB_DIM_ALIGNED*>( item );
            BOOST_CHECK_EQUAL( restoredDim->GetLibraryStart(), dimension->GetLibraryStart() );
            BOOST_CHECK_EQUAL( restoredDim->GetLibraryEnd(), dimension->GetLibraryEnd() );
        }
        else if( item->Type() == PCB_BARCODE_T )
        {
            const PCB_BARCODE* restoredBarcode = static_cast<const PCB_BARCODE*>( item );
            BOOST_CHECK_EQUAL( restoredBarcode->GetPosition(), barcode->GetPosition() );
            BOOST_CHECK_EQUAL( restoredBarcode->GetAngle().AsDegrees(), barcode->GetAngle().AsDegrees() );
        }
    }

    BOOST_CHECK_EQUAL( restored.Zones().front()->GetLibraryOutline().OutlineCount(), 1 );
    BOOST_CHECK_EQUAL( restored.Zones().front()->GetLibraryOutline().Outline( 0 ).CPoint( 0 ),
                       zone->GetLibraryOutline().Outline( 0 ).CPoint( 0 ) );

    // Changing the placement must not accumulate coordinate rounding in the children.
    restored.SetOrientation( EDA_ANGLE( 90, DEGREES_T ) );
    footprint.SetOrientation( EDA_ANGLE( 90, DEGREES_T ) );
    BOOST_CHECK_EQUAL( restored.Pads().front()->GetPosition(), pad->GetPosition() );
    BOOST_CHECK_EQUAL( restored.Pads().front()->GetLibraryPosition(), pad->GetLibraryPosition() );

    for( const BOARD_ITEM* item : restored.GraphicalItems() )
    {
        if( item->Type() == PCB_SHAPE_T )
        {
            const PCB_SHAPE* shape = static_cast<const PCB_SHAPE*>( item );
            BOOST_CHECK_EQUAL( shape->GetLibraryStart(), rect->GetLibraryStart() );
            BOOST_CHECK_EQUAL( shape->GetLibraryEnd(), rect->GetLibraryEnd() );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
