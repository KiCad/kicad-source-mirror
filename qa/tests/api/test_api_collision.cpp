/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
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
 * along with this program; if not, you may find one here:
 * https://www.gnu.org/licenses/old-licenses/gpl-2.0.html
 * or you may search the http://www.gnu.org website for the version 3
 * license, or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include <memory>
#include <string>
#include <vector>

#include <boost/test/unit_test.hpp>

#include <api/api_handler_pcb.h>
#include <api/api_pcb_utils.h>
#include <api/board/board_commands.pb.h>
#include <api/board/board_types.pb.h>
#include <api/common/commands/editor_commands.pb.h>
#include <api/common/envelope.pb.h>
#include <api/common/types/base_types.pb.h>
#include <api/headless_pcb_context.h>

#include <board.h>
#include <footprint.h>
#include <geometry/shape_poly_set.h>
#include <netinfo.h>
#include <pad.h>
#include <pcb_field.h>
#include <pcb_group.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <settings/settings_manager.h>


static const std::string TRACK_A_UUID = "10000000-0000-0000-0000-000000000001";
static const std::string TRACK_B_UUID = "10000000-0000-0000-0000-000000000002";
static const std::string TRACK_C_UUID = "10000000-0000-0000-0000-000000000003";
static const std::string FOOTPRINT_UUID = "20000000-0000-0000-0000-000000000001";
static const std::string PAD_1_UUID = "30000000-0000-0000-0000-000000000001";
static const std::string PAD_2_UUID = "30000000-0000-0000-0000-000000000002";
static const std::string GROUP_UUID = "40000000-0000-0000-0000-000000000001";
static const std::string MISSING_UUID = "deadbeef-0000-0000-0000-000000000000";


static int mm( double aValue )
{
    return pcbIUScale.mmToIU( aValue );
}


struct API_COLLISION_FIXTURE
{
    SETTINGS_MANAGER                      m_settingsManager;
    std::unique_ptr<BOARD>                m_board;
    std::shared_ptr<HEADLESS_PCB_CONTEXT> m_context;

    BOARD* createBoard()
    {
        m_settingsManager.LoadProject( wxEmptyString );
        m_board = std::make_unique<BOARD>();
        m_board->SetCopperLayerCount( 2 );
        BOARD* board = m_board.get();
        m_context = std::make_shared<HEADLESS_PCB_CONTEXT>( std::move( m_board ), &m_settingsManager.Prj(), nullptr );
        return board;
    }
};


static kiapi::board::commands::CheckItemCollisions makeCollisionCommand()
{
    kiapi::board::commands::CheckItemCollisions command;
    command.mutable_board()->set_type( kiapi::common::types::DOCTYPE_PCB );
    return command;
}


static kiapi::board::commands::ItemCollisionQuery*
addExistingQuery( kiapi::board::commands::CheckItemCollisions& aCommand, const std::string& aSourceUuid,
                  int64_t aClearanceNm, std::initializer_list<kiapi::board::types::BoardLayer> aLayers,
                  const std::vector<std::string>& aAgainst = {} )
{
    kiapi::board::commands::ItemCollisionQuery* query = aCommand.add_queries();
    query->mutable_item()->mutable_existing()->set_value( aSourceUuid );
    query->mutable_clearance()->set_value_nm( aClearanceNm );

    for( kiapi::board::types::BoardLayer layer : aLayers )
        query->add_layers( layer );

    for( const std::string& target : aAgainst )
        query->add_against()->set_value( target );

    return query;
}


static kiapi::board::commands::ItemCollisionsResponse
runCollisions( API_HANDLER_PCB& aHandler, const kiapi::board::commands::CheckItemCollisions& aCommand )
{
    kiapi::common::ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( aCommand ) );

    API_RESULT result = aHandler.Handle( request );
    BOOST_REQUIRE( result.has_value() );
    BOOST_REQUIRE_EQUAL( result->status().status(), kiapi::common::ApiStatusCode::AS_OK );

    kiapi::board::commands::ItemCollisionsResponse response;
    BOOST_REQUIRE( result->message().UnpackTo( &response ) );
    return response;
}


static PCB_TRACK* addTrack( BOARD* aBoard, const std::string& aUuid, const VECTOR2I& aStart, const VECTOR2I& aEnd,
                            int aWidth, PCB_LAYER_ID aLayer )
{
    PCB_TRACK* track = new PCB_TRACK( aBoard );
    track->SetUuidDirect( KIID( aUuid ) );
    track->SetStart( aStart );
    track->SetEnd( aEnd );
    track->SetWidth( aWidth );
    track->SetLayer( aLayer );
    aBoard->Add( track );
    return track;
}


static kiapi::board::types::Track makeTrackProto( const VECTOR2I& aStart, const VECTOR2I& aEnd, int aWidth,
                                                  kiapi::board::types::BoardLayer aLayer )
{
    kiapi::board::types::Track track;
    track.mutable_start()->set_x_nm( aStart.x );
    track.mutable_start()->set_y_nm( aStart.y );
    track.mutable_end()->set_x_nm( aEnd.x );
    track.mutable_end()->set_y_nm( aEnd.y );
    track.mutable_width()->set_value_nm( aWidth );
    track.set_layer( aLayer );
    return track;
}


static kiapi::board::commands::ItemCollisionQuery*
addProposedQuery( kiapi::board::commands::CheckItemCollisions& aCommand, const kiapi::board::types::Track& aTrack,
                  int64_t aClearanceNm, std::initializer_list<kiapi::board::types::BoardLayer> aLayers,
                  const std::vector<std::string>& aAgainst = {} )
{
    kiapi::board::commands::ItemCollisionQuery* query = aCommand.add_queries();
    BOOST_REQUIRE( query->mutable_item()->mutable_proposed()->PackFrom( aTrack ) );
    query->mutable_clearance()->set_value_nm( aClearanceNm );

    for( kiapi::board::types::BoardLayer layer : aLayers )
        query->add_layers( layer );

    for( const std::string& target : aAgainst )
        query->add_against()->set_value( target );

    return query;
}


static kiapi::board::commands::ItemCollisionQuery*
addProposedQuery( kiapi::board::commands::CheckItemCollisions& aCommand, const google::protobuf::Any& aProposed,
                  int64_t aClearanceNm, std::initializer_list<kiapi::board::types::BoardLayer> aLayers,
                  const std::vector<std::string>& aAgainst = {}, const std::string& aContainer = {} )
{
    kiapi::board::commands::ItemCollisionQuery* query = aCommand.add_queries();
    query->mutable_item()->mutable_proposed()->CopyFrom( aProposed );

    if( !aContainer.empty() )
        query->mutable_item()->mutable_container()->set_value( aContainer );

    query->mutable_clearance()->set_value_nm( aClearanceNm );

    for( kiapi::board::types::BoardLayer layer : aLayers )
        query->add_layers( layer );

    for( const std::string& target : aAgainst )
        query->add_against()->set_value( target );

    return query;
}


static FOOTPRINT* addFootprint( BOARD* aBoard, const std::string& aUuid )
{
    FOOTPRINT* footprint = new FOOTPRINT( aBoard );
    footprint->SetUuidDirect( KIID( aUuid ) );
    footprint->SetPosition( VECTOR2I( 0, 0 ) );
    aBoard->Add( footprint );
    return footprint;
}


static FOOTPRINT* addFootprintWithCourtyard( BOARD* aBoard, const std::string& aUuid,
                                             const VECTOR2I& aStart, const VECTOR2I& aEnd )
{
    FOOTPRINT* footprint = addFootprint( aBoard, aUuid );

    PCB_SHAPE* courtyard = new PCB_SHAPE( footprint, SHAPE_T::RECTANGLE );
    courtyard->SetLayer( F_CrtYd );
    courtyard->SetStart( aStart );
    courtyard->SetEnd( aEnd );
    footprint->Add( courtyard );

    return footprint;
}


static PAD* addPad( FOOTPRINT* aFootprint, const std::string& aUuid, const VECTOR2I& aPos,
                    const VECTOR2I& aSize, PAD_ATTRIB aAttribute, const LSET& aLayers,
                    const VECTOR2I& aDrill = VECTOR2I( 0, 0 ) )
{
    PAD* pad = new PAD( aFootprint );
    pad->SetUuidDirect( KIID( aUuid ) );
    pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
    pad->SetAttribute( aAttribute );
    pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
    pad->SetSize( PADSTACK::ALL_LAYERS, aSize );
    pad->SetDrillSize( aDrill );
    pad->SetLayerSet( aLayers );
    pad->SetPosition( aPos );
    aFootprint->Add( pad );
    return pad;
}


static PAD* addCustomPad( FOOTPRINT* aFootprint, const std::string& aUuid, const VECTOR2I& aPos )
{
    PAD* pad = new PAD( aFootprint );
    pad->SetUuidDirect( KIID( aUuid ) );
    pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
    pad->SetAttribute( PAD_ATTRIB::SMD );
    pad->SetLayerSet( LSET( { F_Cu } ) );
    pad->SetAnchorPadShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
    pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CUSTOM );
    pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( mm( 0.4 ), mm( 0.4 ) ) );
    pad->SetPosition( aPos );

    SHAPE_POLY_SET primitive;
    primitive.NewOutline();
    primitive.Append( -mm( 0.2 ), -mm( 0.6 ) );
    primitive.Append(  mm( 0.2 ), -mm( 0.6 ) );
    primitive.Append(  mm( 0.2 ), -mm( 0.4 ) );
    primitive.Append( -mm( 0.2 ), -mm( 0.4 ) );
    pad->AddPrimitivePoly( PADSTACK::ALL_LAYERS, primitive, 0, true );

    aFootprint->Add( pad );
    return pad;
}


BOOST_AUTO_TEST_SUITE( ApiCollision )


BOOST_AUTO_TEST_CASE( CollisionProtoRoundTrip )
{
    kiapi::board::commands::CheckItemCollisions request;
    request.mutable_board()->set_type( kiapi::common::types::DOCTYPE_PCB );

    kiapi::board::commands::ItemCollisionQuery* query0 = request.add_queries();
    query0->mutable_item()->mutable_existing()->set_value( "11111111-1111-1111-1111-111111111111" );
    query0->mutable_clearance()->set_value_nm( 250000 );
    query0->add_layers( kiapi::board::types::BL_F_Cu );
    query0->add_layers( kiapi::board::types::BL_F_CrtYd );

    kiapi::board::commands::ItemCollisionQuery* query1 = request.add_queries();
    kiapi::board::types::Track                  track;
    track.mutable_start()->set_x_nm( 0 );
    track.mutable_start()->set_y_nm( 0 );
    track.mutable_end()->set_x_nm( 10000000 );
    track.mutable_end()->set_y_nm( 0 );
    track.mutable_width()->set_value_nm( 200000 );
    track.set_layer( kiapi::board::types::BL_F_Cu );
    BOOST_REQUIRE( query1->mutable_item()->mutable_proposed()->PackFrom( track ) );
    query1->add_against()->set_value( "22222222-2222-2222-2222-222222222222" );
    query1->mutable_clearance()->set_value_nm( 0 );
    query1->add_layers( kiapi::board::types::BL_F_Cu );

    std::string serializedRequest;
    BOOST_REQUIRE( request.SerializeToString( &serializedRequest ) );

    kiapi::board::commands::CheckItemCollisions parsedRequest;
    BOOST_REQUIRE( parsedRequest.ParseFromString( serializedRequest ) );
    BOOST_REQUIRE_EQUAL( parsedRequest.queries_size(), 2 );

    const kiapi::board::commands::ItemCollisionQuery& parsed0 = parsedRequest.queries( 0 );
    BOOST_CHECK( parsed0.item().source_case() == kiapi::board::commands::CollisionItem::kExisting );
    BOOST_CHECK_EQUAL( parsed0.item().existing().value(), "11111111-1111-1111-1111-111111111111" );
    BOOST_CHECK_EQUAL( parsed0.clearance().value_nm(), 250000 );
    BOOST_REQUIRE_EQUAL( parsed0.layers_size(), 2 );
    BOOST_CHECK_EQUAL( parsed0.layers( 0 ), kiapi::board::types::BL_F_Cu );
    BOOST_CHECK_EQUAL( parsed0.layers( 1 ), kiapi::board::types::BL_F_CrtYd );
    BOOST_CHECK_EQUAL( parsed0.against_size(), 0 );

    const kiapi::board::commands::ItemCollisionQuery& parsed1 = parsedRequest.queries( 1 );
    BOOST_CHECK( parsed1.item().source_case() == kiapi::board::commands::CollisionItem::kProposed );
    BOOST_CHECK( !parsed1.item().has_existing() );

    kiapi::board::types::Track parsedTrack;
    BOOST_REQUIRE( parsed1.item().proposed().UnpackTo( &parsedTrack ) );
    BOOST_CHECK( !parsedTrack.has_id() );
    BOOST_CHECK_EQUAL( parsedTrack.id().value(), "" );
    BOOST_CHECK_EQUAL( parsed1.against_size(), 1 );
    BOOST_CHECK_EQUAL( parsed1.against( 0 ).value(), "22222222-2222-2222-2222-222222222222" );
    BOOST_CHECK_EQUAL( parsed1.clearance().value_nm(), 0 );
    BOOST_REQUIRE_EQUAL( parsed1.layers_size(), 1 );
    BOOST_CHECK_EQUAL( parsed1.layers( 0 ), kiapi::board::types::BL_F_Cu );

    kiapi::board::commands::ItemCollisionsResponse response;
    kiapi::board::commands::ItemCollisionResult*   result0 = response.add_results();
    result0->mutable_status()->set_code( kiapi::common::commands::ISC_OK );
    kiapi::board::commands::ItemCollision* collision = result0->add_collisions();
    collision->mutable_other_item()->set_value( "22222222-2222-2222-2222-222222222222" );
    collision->set_layer( kiapi::board::types::BL_F_Cu );
    collision->mutable_actual_distance()->set_value_nm( 800000 );
    collision->mutable_position()->set_x_nm( 1000000 );
    collision->mutable_position()->set_y_nm( 500000 );

    kiapi::board::commands::ItemCollisionResult* result1 = response.add_results();
    result1->mutable_status()->set_code( kiapi::common::commands::ISC_NONEXISTENT );

    std::string serializedResponse;
    BOOST_REQUIRE( response.SerializeToString( &serializedResponse ) );

    kiapi::board::commands::ItemCollisionsResponse parsedResponse;
    BOOST_REQUIRE( parsedResponse.ParseFromString( serializedResponse ) );
    BOOST_REQUIRE_EQUAL( parsedResponse.results_size(), 2 );
    BOOST_CHECK_EQUAL( parsedResponse.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( parsedResponse.results( 0 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( parsedResponse.results( 0 ).collisions( 0 ).other_item().value(),
                       "22222222-2222-2222-2222-222222222222" );
    BOOST_CHECK_EQUAL( parsedResponse.results( 1 ).status().code(), kiapi::common::commands::ISC_NONEXISTENT );
    BOOST_CHECK_EQUAL( parsedResponse.results( 1 ).collisions_size(), 0 );
}


BOOST_FIXTURE_TEST_CASE( ExistingPairReportsClearanceAndActualDistance, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addTrack( board, TRACK_A_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), F_Cu );
    addTrack( board, TRACK_B_UUID, VECTOR2I( 0, mm( 1 ) ), VECTOR2I( mm( 10 ), mm( 1 ) ), mm( 0.2 ), F_Cu );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addExistingQuery( command, TRACK_A_UUID, 0, { kiapi::board::types::BL_F_Cu }, { TRACK_B_UUID } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions_size(), 0 );

    command = makeCollisionCommand();
    addExistingQuery( command, TRACK_A_UUID, mm( 1 ), { kiapi::board::types::BL_F_Cu }, { TRACK_B_UUID } );

    response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );

    const kiapi::board::commands::ItemCollision& collision = response.results( 0 ).collisions( 0 );
    BOOST_CHECK_EQUAL( collision.other_item().value(), TRACK_B_UUID );
    BOOST_CHECK_EQUAL( collision.layer(), kiapi::board::types::BL_F_Cu );
    BOOST_CHECK_EQUAL( collision.actual_distance().value_nm(), mm( 0.8 ) );
    BOOST_CHECK( collision.has_position() );
}


BOOST_FIXTURE_TEST_CASE( ProposedTrackWithoutUuidIsDetached, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addTrack( board, TRACK_A_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), F_Cu );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::types::Track proposed = makeTrackProto( VECTOR2I( mm( 5 ), -mm( 5 ) ), VECTOR2I( mm( 5 ), mm( 5 ) ),
                                                          mm( 0.2 ), kiapi::board::types::BL_F_Cu );
    BOOST_REQUIRE( !proposed.has_id() );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    kiapi::board::commands::ItemCollisionQuery* query = command.add_queries();
    BOOST_REQUIRE( query->mutable_item()->mutable_proposed()->PackFrom( proposed ) );
    query->add_against()->set_value( TRACK_A_UUID );
    query->mutable_clearance()->set_value_nm( 0 );
    query->add_layers( kiapi::board::types::BL_F_Cu );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).other_item().value(), TRACK_A_UUID );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).layer(), kiapi::board::types::BL_F_Cu );

    BOOST_REQUIRE_EQUAL( board->Tracks().size(), 1 );
    BOOST_CHECK_EQUAL( board->Tracks()[0]->m_Uuid.AsStdString(), TRACK_A_UUID );
    BOOST_CHECK( board->ResolveItem( NilUuid(), true ) == nullptr );
}


BOOST_FIXTURE_TEST_CASE( ExplicitTrackVersusFootprintCourtyard, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addFootprintWithCourtyard( board, FOOTPRINT_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 4 ), mm( 4 ) ) );
    addTrack( board, TRACK_A_UUID, VECTOR2I( mm( 2 ), -mm( 1 ) ), VECTOR2I( mm( 2 ), mm( 5 ) ), mm( 0.2 ), F_Cu );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addExistingQuery( command, TRACK_A_UUID, 0, { kiapi::board::types::BL_F_CrtYd }, { FOOTPRINT_UUID } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).other_item().value(), FOOTPRINT_UUID );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).layer(), kiapi::board::types::BL_F_CrtYd );
    BOOST_CHECK( !response.results( 0 ).collisions( 0 ).has_other_parent() );
}


BOOST_FIXTURE_TEST_CASE( BatchPreservesOrderAndContinuesAfterError, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addTrack( board, TRACK_A_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), F_Cu );
    addTrack( board, TRACK_B_UUID, VECTOR2I( 0, mm( 1 ) ), VECTOR2I( mm( 10 ), mm( 1 ) ), mm( 0.2 ), F_Cu );
    addTrack( board, TRACK_C_UUID, VECTOR2I( 0, mm( 2 ) ), VECTOR2I( mm( 10 ), mm( 2 ) ), mm( 0.2 ), F_Cu );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addExistingQuery( command, TRACK_A_UUID, mm( 5 ), { kiapi::board::types::BL_F_Cu }, { TRACK_B_UUID } );
    addExistingQuery( command, TRACK_A_UUID, 0, { kiapi::board::types::BL_F_Cu }, { MISSING_UUID } );
    addExistingQuery( command, TRACK_A_UUID, mm( 5 ), { kiapi::board::types::BL_F_Cu }, { TRACK_C_UUID } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 3 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_CHECK_EQUAL( response.results( 1 ).status().code(), kiapi::common::commands::ISC_NONEXISTENT );
    BOOST_CHECK_EQUAL( response.results( 1 ).collisions_size(), 0 );
    BOOST_CHECK_EQUAL( response.results( 2 ).status().code(), kiapi::common::commands::ISC_OK );

    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).other_item().value(), TRACK_B_UUID );
    BOOST_REQUIRE_EQUAL( response.results( 2 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 2 ).collisions( 0 ).other_item().value(), TRACK_C_UUID );
}


BOOST_FIXTURE_TEST_CASE( RejectsInvalidQueryInputsIndependently, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addTrack( board, TRACK_A_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), F_Cu );
    addTrack( board, TRACK_B_UUID, VECTOR2I( 0, mm( 1 ) ), VECTOR2I( mm( 10 ), mm( 1 ) ), mm( 0.2 ), F_Cu );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();

    // Negative clearance
    addExistingQuery( command, TRACK_A_UUID, -1, { kiapi::board::types::BL_F_Cu }, { TRACK_B_UUID } );

    // Empty layers
    addExistingQuery( command, TRACK_A_UUID, 0, {}, { TRACK_B_UUID } );

    // Unknown layer
    addExistingQuery( command, TRACK_A_UUID, 0, { kiapi::board::types::BL_UNKNOWN }, { TRACK_B_UUID } );

    // Missing existing source
    addExistingQuery( command, MISSING_UUID, 0, { kiapi::board::types::BL_F_Cu }, { TRACK_B_UUID } );

    // Malformed proposed track payload
    kiapi::board::commands::ItemCollisionQuery* malformedQuery = command.add_queries();
    google::protobuf::Any*                      malformedItem = malformedQuery->mutable_item()->mutable_proposed();
    malformedItem->set_type_url( "type.googleapis.com/kiapi.board.types.Track" );
    malformedItem->set_value( "not a serialized track" );
    malformedQuery->mutable_clearance()->set_value_nm( 0 );
    malformedQuery->add_layers( kiapi::board::types::BL_F_Cu );
    malformedQuery->add_against()->set_value( TRACK_B_UUID );

    // Valid final query
    addExistingQuery( command, TRACK_A_UUID, mm( 5 ), { kiapi::board::types::BL_F_Cu }, { TRACK_B_UUID } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 6 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_INVALID_DATA );
    BOOST_CHECK_EQUAL( response.results( 1 ).status().code(), kiapi::common::commands::ISC_INVALID_DATA );
    BOOST_CHECK_EQUAL( response.results( 2 ).status().code(), kiapi::common::commands::ISC_INVALID_DATA );
    BOOST_CHECK_EQUAL( response.results( 3 ).status().code(), kiapi::common::commands::ISC_NONEXISTENT );
    BOOST_CHECK_EQUAL( response.results( 4 ).status().code(), kiapi::common::commands::ISC_INVALID_DATA );
    BOOST_CHECK_EQUAL( response.results( 5 ).status().code(), kiapi::common::commands::ISC_OK );

    for( int i = 0; i < 5; ++i )
        BOOST_CHECK_EQUAL( response.results( i ).collisions_size(), 0 );

    BOOST_REQUIRE_EQUAL( response.results( 5 ).collisions_size(), 1 );
}


BOOST_FIXTURE_TEST_CASE( EmptyBatchReturnsEmptyResponse, API_COLLISION_FIXTURE )
{
    createBoard();

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_CHECK_EQUAL( response.results_size(), 0 );
}


BOOST_FIXTURE_TEST_CASE( WholeBoardReportsLeafItemAndFootprintParent, API_COLLISION_FIXTURE )
{
    BOARD*     board = createBoard();
    FOOTPRINT* footprint = addFootprint( board, FOOTPRINT_UUID );
    addPad( footprint, PAD_1_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 2 ), mm( 2 ) ), PAD_ATTRIB::SMD, LSET( { F_Cu } ) );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::types::Track proposed =
            makeTrackProto( VECTOR2I( -mm( 2 ), 0 ), VECTOR2I( mm( 2 ), 0 ), mm( 0.2 ), kiapi::board::types::BL_F_Cu );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addProposedQuery( command, proposed, 0, { kiapi::board::types::BL_F_Cu } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );

    const kiapi::board::commands::ItemCollision& collision = response.results( 0 ).collisions( 0 );
    BOOST_CHECK_EQUAL( collision.other_item().value(), PAD_1_UUID );
    BOOST_CHECK_EQUAL( collision.other_parent().value(), FOOTPRINT_UUID );
    BOOST_CHECK_EQUAL( collision.layer(), kiapi::board::types::BL_F_Cu );
}


BOOST_FIXTURE_TEST_CASE( WholeBoardSkipsSourceAndDescendants, API_COLLISION_FIXTURE )
{
    BOARD*     board = createBoard();
    FOOTPRINT* footprint =
            addFootprintWithCourtyard( board, FOOTPRINT_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 4 ), mm( 4 ) ) );
    addPad( footprint, PAD_1_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 2 ), mm( 2 ) ), PAD_ATTRIB::SMD, LSET( { F_Cu } ) );
    addTrack( board, TRACK_B_UUID, VECTOR2I( -mm( 1 ), 0 ), VECTOR2I( mm( 5 ), 0 ), mm( 0.2 ), F_Cu );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addExistingQuery(
            command, FOOTPRINT_UUID, 0,
            { kiapi::board::types::BL_F_Cu, kiapi::board::types::BL_F_CrtYd, kiapi::board::types::BL_F_SilkS } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).other_item().value(), TRACK_B_UUID );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).layer(), kiapi::board::types::BL_F_Cu );
}


BOOST_FIXTURE_TEST_CASE( WholeBoardFiltersTargetsByLayer, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addFootprintWithCourtyard( board, FOOTPRINT_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 4 ), mm( 4 ) ) );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::types::Track proposed = makeTrackProto( VECTOR2I( mm( 2 ), -mm( 1 ) ), VECTOR2I( mm( 2 ), mm( 5 ) ),
                                                          mm( 0.2 ), kiapi::board::types::BL_F_Cu );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addProposedQuery( command, proposed, 0, { kiapi::board::types::BL_F_Cu } );
    addProposedQuery( command, proposed, 0, { kiapi::board::types::BL_F_CrtYd }, { FOOTPRINT_UUID } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 2 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions_size(), 0 );
    BOOST_CHECK_EQUAL( response.results( 1 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 1 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 1 ).collisions( 0 ).other_item().value(), FOOTPRINT_UUID );
    BOOST_CHECK_EQUAL( response.results( 1 ).collisions( 0 ).layer(), kiapi::board::types::BL_F_CrtYd );
}


BOOST_FIXTURE_TEST_CASE( ProposedCandidatesAreIndependent, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();

    API_HANDLER_PCB handler( m_context );

    kiapi::board::types::Track proposed =
            makeTrackProto( VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), kiapi::board::types::BL_F_Cu );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addProposedQuery( command, proposed, 0, { kiapi::board::types::BL_F_Cu } );
    addProposedQuery( command, proposed, 0, { kiapi::board::types::BL_F_Cu } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 2 );

    for( int i = 0; i < 2; ++i )
    {
        BOOST_CHECK_EQUAL( response.results( i ).status().code(), kiapi::common::commands::ISC_OK );
        BOOST_CHECK_EQUAL( response.results( i ).collisions_size(), 0 );
    }

    BOOST_CHECK( board->Tracks().empty() );
    BOOST_CHECK( board->Footprints().empty() );
    BOOST_CHECK( board->Drawings().empty() );
    BOOST_CHECK( board->Zones().empty() );
}


BOOST_FIXTURE_TEST_CASE( MultiLayerResultsAreUniqueAndSorted, API_COLLISION_FIXTURE )
{
    BOARD*     board = createBoard();
    FOOTPRINT* footprint = addFootprint( board, FOOTPRINT_UUID );
    addPad( footprint, PAD_1_UUID, VECTOR2I( mm( 2 ), 0 ), VECTOR2I( mm( 2 ), mm( 2 ) ), PAD_ATTRIB::PTH,
            LSET( { F_Cu, B_Cu } ), VECTOR2I( mm( 0.5 ), mm( 0.5 ) ) );
    addPad( footprint, PAD_2_UUID, VECTOR2I( mm( 6 ), 0 ), VECTOR2I( mm( 2 ), mm( 2 ) ), PAD_ATTRIB::PTH,
            LSET( { F_Cu, B_Cu } ), VECTOR2I( mm( 0.5 ), mm( 0.5 ) ) );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::types::Track proposed =
            makeTrackProto( VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), kiapi::board::types::BL_F_Cu );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addProposedQuery( command, proposed, 0,
                      { kiapi::board::types::BL_B_Cu, kiapi::board::types::BL_F_Cu, kiapi::board::types::BL_B_Cu } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 4 );

    const auto& collisions = response.results( 0 ).collisions();
    BOOST_CHECK_EQUAL( collisions.Get( 0 ).layer(), kiapi::board::types::BL_B_Cu );
    BOOST_CHECK_EQUAL( collisions.Get( 0 ).other_item().value(), PAD_1_UUID );
    BOOST_CHECK_EQUAL( collisions.Get( 1 ).layer(), kiapi::board::types::BL_B_Cu );
    BOOST_CHECK_EQUAL( collisions.Get( 1 ).other_item().value(), PAD_2_UUID );
    BOOST_CHECK_EQUAL( collisions.Get( 2 ).layer(), kiapi::board::types::BL_F_Cu );
    BOOST_CHECK_EQUAL( collisions.Get( 2 ).other_item().value(), PAD_1_UUID );
    BOOST_CHECK_EQUAL( collisions.Get( 3 ).layer(), kiapi::board::types::BL_F_Cu );
    BOOST_CHECK_EQUAL( collisions.Get( 3 ).other_item().value(), PAD_2_UUID );
}


BOOST_FIXTURE_TEST_CASE( CompoundTargetReportsMinimumActualDistance, API_COLLISION_FIXTURE )
{
    BOARD*     board = createBoard();
    FOOTPRINT* footprint = addFootprint( board, FOOTPRINT_UUID );
    addCustomPad( footprint, PAD_1_UUID, VECTOR2I( mm( 2 ), mm( 1 ) ) );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::types::Track proposed =
            makeTrackProto( VECTOR2I( 0, 0 ), VECTOR2I( mm( 4 ), 0 ), mm( 0.2 ), kiapi::board::types::BL_F_Cu );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addProposedQuery( command, proposed, mm( 1 ), { kiapi::board::types::BL_F_Cu } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );

    const kiapi::board::commands::ItemCollision& collision = response.results( 0 ).collisions( 0 );
    BOOST_CHECK_EQUAL( collision.other_item().value(), PAD_1_UUID );
    BOOST_CHECK_EQUAL( collision.actual_distance().value_nm(), mm( 0.3 ) );
    BOOST_CHECK( collision.has_position() );
    BOOST_CHECK_GE( collision.position().x_nm(), mm( 1.8 ) );
    BOOST_CHECK_LE( collision.position().x_nm(), mm( 2.2 ) );
    BOOST_CHECK( collision.position().y_nm() == mm( 0.1 ) || collision.position().y_nm() == mm( 0.4 ) );
}


BOOST_FIXTURE_TEST_CASE( HundredCandidateBatch, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addTrack( board, TRACK_A_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), F_Cu );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();

    for( int i = 0; i < 100; ++i )
    {
        const int64_t x = mm( 1.0 + ( i / 2 ) * 0.1 );

        kiapi::board::types::Track proposed;

        if( i % 2 == 0 )
        {
            proposed = makeTrackProto( VECTOR2I( x, -mm( 1 ) ), VECTOR2I( x, mm( 1 ) ), mm( 0.2 ),
                                       kiapi::board::types::BL_F_Cu );
        }
        else
        {
            proposed = makeTrackProto( VECTOR2I( x, mm( 5 ) ), VECTOR2I( x, mm( 7 ) ), mm( 0.2 ),
                                       kiapi::board::types::BL_F_Cu );
        }

        addProposedQuery( command, proposed, 0, { kiapi::board::types::BL_F_Cu } );
    }

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 100 );

    for( int i = 0; i < 100; ++i )
    {
        BOOST_CHECK_EQUAL( response.results( i ).status().code(), kiapi::common::commands::ISC_OK );

        if( i % 2 == 0 )
        {
            BOOST_REQUIRE_EQUAL( response.results( i ).collisions_size(), 1 );
            BOOST_CHECK_EQUAL( response.results( i ).collisions( 0 ).other_item().value(), TRACK_A_UUID );
        }
        else
        {
            BOOST_CHECK_EQUAL( response.results( i ).collisions_size(), 0 );
        }
    }

    BOOST_CHECK_EQUAL( board->Tracks().size(), 1 );
}


BOOST_FIXTURE_TEST_CASE( ProposedItemWithNewNetDoesNotMutateBoard, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addTrack( board, TRACK_A_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), F_Cu );
    const unsigned netCount = board->GetNetInfo().GetNetCount();

    API_HANDLER_PCB handler( m_context );

    kiapi::board::types::Track proposed =
            makeTrackProto( VECTOR2I( mm( 5 ), -mm( 1 ) ), VECTOR2I( mm( 5 ), mm( 1 ) ), mm( 0.2 ),
                            kiapi::board::types::BL_F_Cu );
    proposed.mutable_net()->set_name( "PROPOSED_NET" );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addProposedQuery( command, proposed, 0, { kiapi::board::types::BL_F_Cu },
                      { TRACK_A_UUID } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).other_item().value(), TRACK_A_UUID );

    BOOST_CHECK_EQUAL( board->GetNetInfo().GetNetCount(), netCount );
    BOOST_CHECK( board->FindNet( wxS( "PROPOSED_NET" ) ) == nullptr );
}


BOOST_FIXTURE_TEST_CASE( EmptyExplicitTargetUuidReturnsNonexistent, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addTrack( board, TRACK_A_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), F_Cu );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addExistingQuery( command, TRACK_A_UUID, 0, { kiapi::board::types::BL_F_Cu }, std::vector<std::string>{ "" } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_NONEXISTENT );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions_size(), 0 );
}


BOOST_FIXTURE_TEST_CASE( RejectsNonGeometricSourcesAndTargets, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addTrack( board, TRACK_A_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), F_Cu );

    PCB_GROUP* group = new PCB_GROUP( board );
    group->SetUuidDirect( KIID( GROUP_UUID ) );
    board->Add( group );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addExistingQuery( command, GROUP_UUID, 0, { kiapi::board::types::BL_F_Cu }, { TRACK_A_UUID } );
    addExistingQuery( command, TRACK_A_UUID, 0, { kiapi::board::types::BL_F_Cu }, { GROUP_UUID } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 2 );

    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_INVALID_TYPE );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions_size(), 0 );
    BOOST_CHECK_EQUAL( response.results( 1 ).status().code(), kiapi::common::commands::ISC_INVALID_TYPE );
    BOOST_CHECK_EQUAL( response.results( 1 ).collisions_size(), 0 );
}


BOOST_FIXTURE_TEST_CASE( InvisibleFieldIsNotExplicitTarget, API_COLLISION_FIXTURE )
{
    BOARD*     board = createBoard();
    FOOTPRINT* footprint = addFootprint( board, FOOTPRINT_UUID );
    footprint->SetReference( "REF" );
    footprint->Reference().SetPosition( VECTOR2I( 0, 0 ) );
    footprint->Reference().SetVisible( true );
    const std::string fieldUuid = footprint->Reference().m_Uuid.AsStdString();

    API_HANDLER_PCB handler( m_context );

    kiapi::board::types::Track proposed =
            makeTrackProto( VECTOR2I( -mm( 1 ), 0 ), VECTOR2I( mm( 1 ), 0 ), mm( 0.2 ), kiapi::board::types::BL_F_Cu );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addProposedQuery( command, proposed, mm( 20 ), { kiapi::board::types::BL_F_Cu }, { fieldUuid } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );

    footprint->Reference().SetVisible( false );

    command = makeCollisionCommand();
    addProposedQuery( command, proposed, mm( 20 ), { kiapi::board::types::BL_F_Cu }, { fieldUuid } );

    response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions_size(), 0 );
}


BOOST_FIXTURE_TEST_CASE( ProposedFootprintIsTestedWithoutMutation, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addTrack( board, TRACK_A_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), F_Cu );
    const unsigned netCount = board->GetNetInfo().GetNetCount();

    std::unique_ptr<FOOTPRINT> proposal( new FOOTPRINT( board ) );
    proposal->SetUuidDirect( KIID( FOOTPRINT_UUID ) );
    proposal->SetPosition( VECTOR2I( 0, 0 ) );
    addPad( proposal.get(), PAD_1_UUID, VECTOR2I( mm( 5 ), 0 ), VECTOR2I( mm( 2 ), mm( 2 ) ), PAD_ATTRIB::SMD,
            LSET( { F_Cu } ) );

    google::protobuf::Any anyFootprint;
    SerializeApiItem( *proposal, anyFootprint, {} );
    proposal.reset();

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addProposedQuery( command, anyFootprint, 0, { kiapi::board::types::BL_F_Cu } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).other_item().value(), TRACK_A_UUID );

    BOOST_CHECK( board->Footprints().empty() );
    BOOST_CHECK_EQUAL( board->Tracks().size(), 1 );
    BOOST_CHECK_EQUAL( board->GetNetInfo().GetNetCount(), netCount );
}


BOOST_FIXTURE_TEST_CASE( ProposedPadUsesExistingFootprintContainer, API_COLLISION_FIXTURE )
{
    BOARD*     board = createBoard();
    FOOTPRINT* footprint = addFootprint( board, FOOTPRINT_UUID );
    footprint->SetPosition( VECTOR2I( mm( 2 ), 0 ) );
    addPad( footprint, PAD_1_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 0.4 ), mm( 0.4 ) ), PAD_ATTRIB::SMD,
            LSET( { F_Cu } ) );
    addTrack( board, TRACK_A_UUID, VECTOR2I( mm( 7 ), -mm( 1 ) ), VECTOR2I( mm( 7 ), mm( 1 ) ), mm( 0.2 ), F_Cu );
    const unsigned netCount = board->GetNetInfo().GetNetCount();

    std::unique_ptr<PAD> proposal( new PAD( footprint ) );
    proposal->SetUuidDirect( KIID( PAD_2_UUID ) );
    proposal->SetPadstackMode( PADSTACK::MODE::NORMAL );
    proposal->SetAttribute( PAD_ATTRIB::SMD );
    proposal->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
    proposal->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( mm( 2 ), mm( 2 ) ) );
    proposal->SetLayerSet( LSET( { F_Cu } ) );
    proposal->SetPosition( VECTOR2I( mm( 7 ), 0 ) );

    google::protobuf::Any anyPad;
    SerializeApiItem( *proposal, anyPad, {} );
    proposal.reset();

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();
    addProposedQuery( command, anyPad, 0, { kiapi::board::types::BL_F_Cu }, { TRACK_A_UUID }, FOOTPRINT_UUID );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).other_item().value(), TRACK_A_UUID );

    BOOST_CHECK_EQUAL( footprint->Pads().size(), 1 );
    BOOST_CHECK_EQUAL( board->Tracks().size(), 1 );
    BOOST_CHECK_EQUAL( board->GetNetInfo().GetNetCount(), netCount );
}


BOOST_FIXTURE_TEST_CASE( ZeroClearanceWholeBoardIntersection, API_COLLISION_FIXTURE )
{
    BOARD* board = createBoard();
    addTrack( board, TRACK_A_UUID, VECTOR2I( 0, 0 ), VECTOR2I( mm( 10 ), 0 ), mm( 0.2 ), F_Cu );

    API_HANDLER_PCB handler( m_context );

    kiapi::board::commands::CheckItemCollisions command = makeCollisionCommand();

    kiapi::board::types::Track crossing = makeTrackProto( VECTOR2I( mm( 5 ), -mm( 1 ) ), VECTOR2I( mm( 5 ), mm( 1 ) ),
                                                          mm( 0.2 ), kiapi::board::types::BL_F_Cu );
    addProposedQuery( command, crossing, 0, { kiapi::board::types::BL_F_Cu } );

    kiapi::board::types::Track disjoint = makeTrackProto( VECTOR2I( 0, mm( 1 ) ), VECTOR2I( mm( 10 ), mm( 1 ) ),
                                                          mm( 0.2 ), kiapi::board::types::BL_F_Cu );
    addProposedQuery( command, disjoint, 0, { kiapi::board::types::BL_F_Cu } );

    kiapi::board::commands::ItemCollisionsResponse response = runCollisions( handler, command );
    BOOST_REQUIRE_EQUAL( response.results_size(), 2 );
    BOOST_CHECK_EQUAL( response.results( 0 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_REQUIRE_EQUAL( response.results( 0 ).collisions_size(), 1 );
    BOOST_CHECK_EQUAL( response.results( 0 ).collisions( 0 ).other_item().value(), TRACK_A_UUID );
    BOOST_CHECK_EQUAL( response.results( 1 ).status().code(), kiapi::common::commands::ISC_OK );
    BOOST_CHECK_EQUAL( response.results( 1 ).collisions_size(), 0 );
}


BOOST_AUTO_TEST_SUITE_END()
