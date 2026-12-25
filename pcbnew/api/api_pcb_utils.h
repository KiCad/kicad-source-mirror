/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2023 Jon Evans <jon@craftyjon.com>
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

#ifndef KICAD_API_PCB_UTLIS_H
#define KICAD_API_PCB_UTLIS_H

#include <map>
#include <memory>
#include <vector>
#include <core/typeinfo.h>
#include <import_export.h>
#include <board_item.h>
#include <layer_ids.h>
#include <lset.h>
#include <api/api_capabilities.h>
#include <api/common/types/base_types.pb.h>
#include <api/common/types/embedded_files.pb.h>
#include <api/internal/cross_probe_commands.pb.h>
#include <api/board/board_types.pb.h>

class BOARD;
class BOARD_ITEM;
class BOARD_ITEM_CONTAINER;
class TEARDROP_PARAMETERS;

std::unique_ptr<BOARD_ITEM> CreateItemForType( KICAD_T aType, BOARD_ITEM_CONTAINER* aContainer );

std::unique_ptr<BOARD_ITEM> CreateGeneratorForType( const wxString& aGeneratorType, BOARD_ITEM_CONTAINER* aContainer );

/**
 * @return the concrete dimension type a Dimension message describes, or PCB_DIMENSION_T if it
 *         sets no style.
 */
KICAD_T DimensionTypeFromProto( const kiapi::board::types::Dimension& aDimension );

/**
 * Serializes an API item, accounting for active capabilities
 */
void SerializeApiItem( const EDA_ITEM& aItem, google::protobuf::Any& aOutput,
                       const kiapi::common::API_CAPABILITY_SET& aActiveCapabilities );

/**
 * Deserializes an API item, accounting for active capabilities
 *
 * @param aAllowNetCreation if false, existing nets are resolved but missing nets are not added
 *        to the board.
 */
bool DeserializeApiItem( EDA_ITEM& aItem, const google::protobuf::Any& aInput,
                         const kiapi::common::API_CAPABILITY_SET& aActiveCapabilities,
                         bool aAllowNetCreation = true );

namespace kiapi::board
{

class BoardStackup;

void PackLayerSet( google::protobuf::RepeatedField<int>& aOutput, const LSET& aLayerSet );

LSET UnpackLayerSet( const google::protobuf::RepeatedField<int>& aInput );

void PackBoardStackup( const BOARD& aBoard, BoardStackup& aOut );

void PackTeardropSettings( types::PadTeardropSettings& aOutput, const TEARDROP_PARAMETERS& aParams );

void UnpackTeardropSettings( TEARDROP_PARAMETERS& aOutput, const types::PadTeardropSettings& aProto );

void PackZoneLayerOverrides( google::protobuf::RepeatedPtrField<types::ZoneLayerOverrideEntry>* aOutput,
                             const std::map<PCB_LAYER_ID, ZONE_LAYER_OVERRIDE>& aInput );

void UnpackZoneLayerOverrides( std::map<PCB_LAYER_ID, ZONE_LAYER_OVERRIDE>& aOutput,
                               const google::protobuf::RepeatedPtrField<types::ZoneLayerOverrideEntry>& aInput );

void PackEmbeddedFiles( kiapi::common::types::EmbeddedFiles& aOutput, const EMBEDDED_FILES& aFiles );

bool UnpackEmbeddedFiles( EMBEDDED_FILES& aOutput, const kiapi::common::types::EmbeddedFiles& aProto );

/**
 * Resolve a cross-probe selection request against a board.
 *
 * @param aBoard is the board to search.
 * @param aItems are the specs to resolve, each naming a footprint, a pad or a schematic sheet.
 * @return the matching items, ordered to follow the order of \a aItems.
 */
std::vector<BOARD_ITEM*> FindItemsFromSyncSelection(
        const BOARD* aBoard,
        const google::protobuf::RepeatedPtrField<kiapi::internal::SelectionSpec>& aItems );

}   // namespace kiapi::board

#endif //KICAD_API_PCB_UTLIS_H
