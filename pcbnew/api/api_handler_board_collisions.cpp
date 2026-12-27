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
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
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
#include <drc/drc_provider.h>
#include <drc/drc_rtree.h>
#include <footprint.h>
#include <geometry/shape.h>
#include <layer_ids.h>
#include <pad.h>
#include <pcb_field.h>
#include <pcb_table.h>
#include <pcb_track.h>
#include <zone.h>

using namespace kiapi::common::commands;


static void setQueryError( ItemCollisionResult& aResult, ItemStatusCode aCode, const std::string& aMessage )
{
    aResult.mutable_status()->set_code( aCode );
    aResult.mutable_status()->set_error_message( aMessage );
}


static bool unpackCollisionLayers( const google::protobuf::RepeatedField<int>& aLayers, std::vector<PCB_LAYER_ID>& aOut,
                                   std::string* aError = nullptr )
{
    std::set<PCB_LAYER_ID> seen;

    for( int rawLayer : aLayers )
    {
        if( !board::types::BoardLayer_IsValid( rawLayer ) )
        {
            if( aError )
                *aError = fmt::format( "Unknown board layer {}", rawLayer );

            return false;
        }

        PCB_LAYER_ID layer = FromProtoEnum<PCB_LAYER_ID, board::types::BoardLayer>(
                static_cast<board::types::BoardLayer>( rawLayer ) );

        if( layer < 0 || layer >= PCB_LAYER_ID_COUNT )
        {
            if( aError )
                *aError = fmt::format( "Invalid board layer {}", rawLayer );

            return false;
        }

        if( seen.insert( layer ).second )
            aOut.push_back( layer );
    }

    if( aOut.empty() )
    {
        if( aError )
            *aError = "Collision query must specify at least one board layer";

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


static bool isCollisionTestableItem( const BOARD_ITEM* aItem )
{
    if( !aItem )
        return false;

    // Footprints are containers, so whole-board traversal indexes their children,
    // but a footprint can still be tested as an explicit source or target.
    return DRC_PROVIDER::IsGeometryItem( aItem ) || aItem->Type() == PCB_FOOTPRINT_T;
}


static bool isVisibleField( const BOARD_ITEM* aItem )
{
    if( aItem->Type() != PCB_FIELD_T )
        return true;

    return static_cast<const PCB_FIELD*>( aItem )->IsVisible();
}


static LSET itemCopperLayers( const BOARD_ITEM* aItem )
{
    LSET layers = aItem->GetLayerSet();

    if( const FOOTPRINT* footprint = dynamic_cast<const FOOTPRINT*>( aItem ) )
    {
        for( PAD* pad : footprint->Pads() )
            layers |= pad->GetLayerSet();

        for( ZONE* zone : footprint->Zones() )
            layers |= zone->GetLayerSet();

        for( BOARD_ITEM* item : footprint->GraphicalItems() )
            layers |= item->GetLayerSet();

        for( PCB_FIELD* field : footprint->GetFields() )
            layers |= field->GetLayerSet();
    }

    return layers & LSET::AllCuMask();
}


static bool itemsShareLayer( const BOARD_ITEM* aSource, const BOARD_ITEM* aTarget, PCB_LAYER_ID aLayer )
{
    if( !aSource->IsOnLayer( aLayer ) && !aTarget->IsOnLayer( aLayer ) )
        return false;

    LSET sourceCu = itemCopperLayers( aSource );
    LSET targetCu = itemCopperLayers( aTarget );

    return sourceCu.none() || targetCu.none() || ( sourceCu & targetCu ).any();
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

            if( !isCollisionTestableItem( *optSource ) )
            {
                aStatus.set_code( ItemStatusCode::ISC_INVALID_TYPE );
                aStatus.set_error_message(
                        fmt::format( "Source item {} is not a geometric item", aItem.existing().value() ) );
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

            if( !DeserializeApiItem( *aStorage, anyItem, aCtx.ActiveCapabilities, false ) )
            {
                aStorage.reset();
                aStatus.set_code( ItemStatusCode::ISC_INVALID_DATA );
                aStatus.set_error_message(
                        fmt::format( "Could not deserialize proposed item of type {}", anyItem.type_url() ) );
                return nullptr;
            }

            if( !isCollisionTestableItem( aStorage.get() ) )
            {
                aStorage.reset();
                aStatus.set_code( ItemStatusCode::ISC_INVALID_TYPE );
                aStatus.set_error_message(
                        fmt::format( "Proposed item of type {} cannot be tested for collisions", anyItem.type_url() ) );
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

    std::set<PCB_LAYER_ID> treeLayers;
    LSET                   treeLayerSet;

    for( const ItemCollisionQuery& query : aCtx.Request.queries() )
    {
        if( !query.against().empty() )
            continue;

        std::vector<PCB_LAYER_ID> layers;

        if( !unpackCollisionLayers( query.layers(), layers ) )
            continue;

        for( PCB_LAYER_ID layer : layers )
        {
            treeLayers.insert( layer );
            treeLayerSet.set( layer );
        }
    }

    DRC_RTREE rtree;

    if( !treeLayers.empty() )
    {
        std::vector<BOARD_ITEM*>        targets;
        std::unordered_set<BOARD_ITEM*> visited;

        DRC_PROVIDER::ForEachGeometryItem( board(), {}, treeLayerSet,
                                           [&]( BOARD_ITEM* aItem ) -> bool
                                           {
                                               // Containers are indexed by child; their children are visited individually.
                                               if( aItem->Type() == PCB_FOOTPRINT_T
                                                   || BaseType( aItem->Type() ) == PCB_TABLE_T )
                                               {
                                                   return true;
                                               }

                                               if( visited.insert( aItem ).second )
                                                   targets.push_back( aItem );

                                               return true;
                                           } );

        for( BOARD_ITEM* item : targets )
        {
            for( PCB_LAYER_ID layer : treeLayers )
            {
                if( item->GetLayerSet().Contains( layer ) )
                    rtree.Insert( item, layer, NULL_CONSTRAINT, 0, false, FLASHING::DEFAULT, false );
            }
        }

        rtree.Build();
    }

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

        if( !unpackCollisionLayers( query.layers(), layers, &layerError ) )
        {
            setQueryError( *result, ItemStatusCode::ISC_INVALID_DATA, layerError );
            continue;
        }

        std::unique_ptr<BOARD_ITEM> proposedStorage;
        bool                        sourceIsExisting = false;
        BOARD_ITEM* source = resolveItem( query.item(), proposedStorage, sourceIsExisting, *result->mutable_status() );

        if( !source )
            continue;

        const int effectiveClearance = std::max( 0, UnpackDistance( query.clearance() ) - drcEpsilon );

        if( query.against().empty() )
        {
            struct WHOLE_HIT
            {
                size_t       layerOrder;
                std::string  targetUuid;
                PCB_LAYER_ID layer;
                BOARD_ITEM*  target;
                int          actualDistance;
                VECTOR2I     position;
            };

            std::vector<WHOLE_HIT> hits;

            for( size_t layerOrder = 0; layerOrder < layers.size(); ++layerOrder )
            {
                PCB_LAYER_ID layer = layers[layerOrder];

                std::shared_ptr<SHAPE> sourceShape =
                        source->GetEffectiveShape( layer, FLASHING::DEFAULT, NULL_CONSTRAINT );

                if( !sourceShape || sourceShape->IsNull() )
                    continue;

                auto filter = [&]( const BOARD_ITEM* aTarget ) -> bool
                {
                    return !( sourceIsExisting && isSelfOrDescendant( aTarget, source ) )
                           && itemsShareLayer( source, aTarget, layer );
                };

                auto visitor = [&]( BOARD_ITEM* aTarget, int aActual, const VECTOR2I& aPos ) -> bool
                {
                    hits.push_back( WHOLE_HIT{ .layerOrder = layerOrder,
                                               .targetUuid = aTarget->m_Uuid.AsStdString(),
                                               .layer = layer,
                                               .target = aTarget,
                                               .actualDistance = aActual,
                                               .position = aPos } );
                    return true;
                };

                std::ignore = rtree.QueryCollidingWithDetails( sourceShape->BBox(), sourceShape.get(), layer,
                                                               effectiveClearance, filter, visitor );
            }

            std::ranges::sort( hits,
                               []( const WHOLE_HIT& aLhs, const WHOLE_HIT& aRhs )
                               {
                                   if( aLhs.layerOrder != aRhs.layerOrder )
                                       return aLhs.layerOrder < aRhs.layerOrder;

                                   return aLhs.targetUuid < aRhs.targetUuid;
                               } );

            for( const WHOLE_HIT& hit : hits )
            {
                ItemCollision* collision = result->add_collisions();
                collision->mutable_other_item()->set_value( hit.targetUuid );

                FOOTPRINT* parent = hit.target->GetParentFootprint();

                if( parent && parent != hit.target )
                    collision->mutable_other_parent()->set_value( parent->m_Uuid.AsStdString() );

                collision->set_layer( ToProtoEnum<PCB_LAYER_ID, board::types::BoardLayer>( hit.layer ) );
                PackDistance( *collision->mutable_actual_distance(), hit.actualDistance );
                PackVector2( *collision->mutable_position(), hit.position );
            }

            result->mutable_status()->set_code( ItemStatusCode::ISC_OK );
            continue;
        }

        std::vector<BOARD_ITEM*> targets;
        std::optional<std::string> missingTarget;
        std::optional<std::string> invalidTarget;

        for( const types::KIID& targetId : query.against() )
        {
            std::optional<BOARD_ITEM*> optTarget = getItemById( KIID( targetId.value() ) );

            if( !optTarget )
            {
                missingTarget = targetId.value();
                break;
            }

            if( !isCollisionTestableItem( *optTarget ) )
            {
                invalidTarget = targetId.value();
                break;
            }

            targets.push_back( *optTarget );
        }

        if( missingTarget )
        {
            setQueryError( *result, ItemStatusCode::ISC_NONEXISTENT,
                           fmt::format( "target item {} does not exist", *missingTarget ) );
            continue;
        }

        if( invalidTarget )
        {
            setQueryError( *result, ItemStatusCode::ISC_INVALID_TYPE,
                           fmt::format( "target item {} is not a geometric item", *invalidTarget ) );
            continue;
        }

        for( PCB_LAYER_ID layer : layers )
        {
            std::shared_ptr<SHAPE> sourceShape = source->GetEffectiveShape( layer, FLASHING::DEFAULT, NULL_CONSTRAINT );

            if( !sourceShape || sourceShape->IsNull() )
                continue;

            for( BOARD_ITEM* target : targets )
            {
                if( sourceIsExisting && isSelfOrDescendant( target, source ) )
                    continue;

                if( !isVisibleField( target ) )
                    continue;

                if( !itemsShareLayer( source, target, layer ) )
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
