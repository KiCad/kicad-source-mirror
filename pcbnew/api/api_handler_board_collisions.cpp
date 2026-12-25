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

#include <algorithm>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <api/api_enums.h>
#include <api/api_handler_board.h>
#include <api/api_pcb_utils.h>
#include <api/api_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <board_item.h>
#include <board_item_container.h>
#include <footprint.h>
#include <geometry/shape.h>
#include <layer_ids.h>

using namespace kiapi::common::commands;


static void setQueryError( ItemCollisionResult& aResult, ItemStatusCode aCode, const std::string& aMessage )
{
    aResult.mutable_status()->set_code( aCode );
    aResult.mutable_status()->set_error_message( aMessage );
}


static bool unpackCollisionLayers( const google::protobuf::RepeatedField<int>& aLayers, std::vector<PCB_LAYER_ID>& aOut,
                                   std::string& aError )
{
    std::set<PCB_LAYER_ID> seen;

    for( int rawLayer : aLayers )
    {
        if( !board::types::BoardLayer_IsValid( rawLayer ) )
        {
            aError = fmt::format( "Unknown board layer {}", rawLayer );
            return false;
        }

        PCB_LAYER_ID layer = FromProtoEnum<PCB_LAYER_ID, board::types::BoardLayer>(
                static_cast<board::types::BoardLayer>( rawLayer ) );

        if( layer < 0 || layer >= PCB_LAYER_ID_COUNT )
        {
            aError = fmt::format( "Invalid board layer {}", rawLayer );
            return false;
        }

        if( seen.insert( layer ).second )
            aOut.push_back( layer );
    }

    if( aOut.empty() )
    {
        aError = "Collision query must specify at least one board layer";
        return false;
    }

    return true;
}


static bool isSelfOrDescendant( const BOARD_ITEM* aTarget, const BOARD_ITEM* aSource )
{
    for( const BOARD_ITEM* item = aTarget; item; item = item->GetParent() )
    {
        if( item == aSource )
            return true;
    }

    return false;
}


HANDLER_RESULT<ItemCollisionsResponse>
API_HANDLER_BOARD::handleCheckItemCollisions( const HANDLER_CONTEXT<CheckItemCollisions>& aCtx )
{
    if( HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() ); !documentValidation )
        return tl::unexpected( documentValidation.error() );

    ItemCollisionsResponse response;
    const int              drcEpsilon = board()->GetDesignSettings().GetDRCEpsilon();

    auto resolveItem = [this, &aCtx]( const CollisionItem& aItem, std::unique_ptr<BOARD_ITEM>& aStorage,
                                      bool& aIsExisting, ItemStatus& aStatus ) -> BOARD_ITEM*
    {
        aIsExisting = false;

        switch( aItem.source_case() )
        {
        case CollisionItem::kExisting:
        {
            std::optional<BOARD_ITEM*> optSource = getItemById( KIID( aItem.existing().value() ) );

            if( !optSource )
            {
                aStatus.set_code( ItemStatusCode::ISC_NONEXISTENT );
                aStatus.set_error_message( fmt::format( "Source item {} does not exist", aItem.existing().value() ) );
                return nullptr;
            }

            aIsExisting = true;
            return *optSource;
        }

        case CollisionItem::kProposed:
        {
            BOARD_ITEM_CONTAINER* container = getDefaultContainer();

            if( aItem.has_container() && !aItem.container().value().empty() )
            {
                std::optional<BOARD_ITEM*> optContainer = getItemById( KIID( aItem.container().value() ) );

                if( !optContainer )
                {
                    aStatus.set_code( ItemStatusCode::ISC_NONEXISTENT );
                    aStatus.set_error_message(
                            fmt::format( "container {} does not exist", aItem.container().value() ) );
                    return nullptr;
                }

                container = dynamic_cast<BOARD_ITEM_CONTAINER*>( *optContainer );

                if( !container )
                {
                    aStatus.set_code( ItemStatusCode::ISC_INVALID_TYPE );
                    aStatus.set_error_message(
                            fmt::format( "item {} is not a valid container", aItem.container().value() ) );
                    return nullptr;
                }
            }

            const google::protobuf::Any& anyItem = aItem.proposed();
            std::optional<KICAD_T>       type = TypeNameFromAny( anyItem );

            if( !type )
            {
                aStatus.set_code( ItemStatusCode::ISC_INVALID_TYPE );
                aStatus.set_error_message(
                        fmt::format( "could not decode a valid item type from {}", anyItem.type_url() ) );
                return nullptr;
            }

            if( *type == PCB_DIMENSION_T )
            {
                board::types::Dimension dimension;

                if( !anyItem.UnpackTo( &dimension ) )
                {
                    aStatus.set_code( ItemStatusCode::ISC_INVALID_DATA );
                    aStatus.set_error_message( "could not unpack dimension item" );
                    return nullptr;
                }

                type = DimensionTypeFromProto( dimension );
            }

            HANDLER_RESULT<std::unique_ptr<BOARD_ITEM>> created = createItemForType( *type, container );

            if( !created )
            {
                aStatus.set_code( ItemStatusCode::ISC_INVALID_TYPE );
                aStatus.set_error_message( created.error().error_message() );
                return nullptr;
            }

            aStorage = std::move( *created );

            if( !DeserializeApiItem( *aStorage, anyItem, aCtx.ActiveCapabilities ) )
            {
                aStorage.reset();
                aStatus.set_code( ItemStatusCode::ISC_INVALID_DATA );
                aStatus.set_error_message(
                        fmt::format( "Could not deserialize proposed item of type {}", anyItem.type_url() ) );
                return nullptr;
            }

            return aStorage.get();
        }

        default:
            aStatus.set_code( ItemStatusCode::ISC_INVALID_DATA );
            aStatus.set_error_message( "Collision item has no source" );
            return nullptr;
        }
    };

    for( const ItemCollisionQuery& query : aCtx.Request.queries() )
    {
        ItemCollisionResult* result = response.add_results();

        const int64_t requestedClearanceNm = query.clearance().value_nm();

        if( requestedClearanceNm < 0 || requestedClearanceNm > std::numeric_limits<int>::max() )
        {
            setQueryError( *result, ItemStatusCode::ISC_INVALID_DATA,
                           fmt::format( "Invalid collision clearance {} nm", requestedClearanceNm ) );
            continue;
        }

        std::vector<PCB_LAYER_ID> layers;
        std::string               layerError;

        if( !unpackCollisionLayers( query.layers(), layers, layerError ) )
        {
            setQueryError( *result, ItemStatusCode::ISC_INVALID_DATA, layerError );
            continue;
        }

        std::unique_ptr<BOARD_ITEM> proposedStorage;
        bool                        sourceIsExisting = false;
        BOARD_ITEM* source = resolveItem( query.item(), proposedStorage, sourceIsExisting, *result->mutable_status() );

        if( !source )
            continue;

        if( query.against().empty() )
        {
            // TODO handle whole-board queries
            setQueryError( *result, ItemStatusCode::ISC_INVALID_DATA, "todo" );
            continue;
        }

        std::vector<BOARD_ITEM*> targets;
        std::string              missingTarget;

        for( const types::KIID& targetId : query.against() )
        {
            std::optional<BOARD_ITEM*> optTarget = getItemById( KIID( targetId.value() ) );

            if( !optTarget )
            {
                missingTarget = targetId.value();
                break;
            }

            targets.push_back( *optTarget );
        }

        if( !missingTarget.empty() )
        {
            setQueryError( *result, ItemStatusCode::ISC_NONEXISTENT,
                           fmt::format( "target item {} does not exist", missingTarget ) );
            continue;
        }

        const int effectiveClearance = std::max( 0, UnpackDistance( query.clearance() ) - drcEpsilon );

        for( PCB_LAYER_ID layer : layers )
        {
            std::shared_ptr<SHAPE> sourceShape = source->GetEffectiveShape( layer, FLASHING::DEFAULT, NULL_CONSTRAINT );

            if( !sourceShape || sourceShape->IsNull() )
                continue;

            for( BOARD_ITEM* target : targets )
            {
                if( sourceIsExisting && isSelfOrDescendant( target, source ) )
                    continue;

                std::shared_ptr<SHAPE> targetShape =
                        target->GetEffectiveShape( layer, FLASHING::DEFAULT, NULL_CONSTRAINT );

                if( !targetShape || targetShape->IsNull() )
                    continue;

                int      actualDistance = 0;
                VECTOR2I position;

                if( !sourceShape->Collide( targetShape.get(), effectiveClearance, &actualDistance, &position ) )
                {
                    continue;
                }

                ItemCollision* collision = result->add_collisions();
                collision->mutable_other_item()->set_value( target->m_Uuid.AsStdString() );

                FOOTPRINT* parent = target->GetParentFootprint();

                if( parent && parent != target )
                    collision->mutable_other_parent()->set_value( parent->m_Uuid.AsStdString() );

                collision->set_layer( ToProtoEnum<PCB_LAYER_ID, board::types::BoardLayer>( layer ) );
                PackDistance( *collision->mutable_actual_distance(), actualDistance );
                PackVector2( *collision->mutable_position(), position );
            }
        }

        result->mutable_status()->set_code( ItemStatusCode::ISC_OK );
    }

    return response;
}
