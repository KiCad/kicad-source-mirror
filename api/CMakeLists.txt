# This program source code file is part of KiCad, a free EDA CAD application.
#
# Copyright (C) 2023 KiCad Developers, see AUTHORS.TXT for contributors.
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the
# Free Software Foundation, either version 3 of the License, or (at your
# option) any later version.
#
# This program is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

set( KIAPI_PROTO_SRCS
    common/capabilities.proto
    common/envelope.proto
    common/tasks.proto

    common/types/base_types.proto
    common/types/embedded_files.proto
    common/types/enums.proto
    common/types/jobs.proto
    common/types/project_settings.proto
    common/types/variants.proto
    common/types/library_types.proto

    common/commands/annotation_commands.proto
    common/commands/base_commands.proto
    common/commands/editor_commands.proto
    common/commands/library_commands.proto
    common/commands/project_commands.proto
    common/commands/variant_commands.proto
    common/types/wizards.proto

    internal/annotation.proto
    internal/cross_probe_commands.proto

    board/board.proto
    board/board_commands.proto
    board/board_jobs.proto
    board/board_types.proto
    board/board_rules.proto
    board/board_tasks.proto

    schematic/schematic_types.proto
    schematic/schematic_commands.proto
    schematic/schematic_jobs.proto
    schematic/schematic_rules.proto
    schematic/schematic_tasks.proto
    )

include( KiCadProtobuf )

# kiapi must be a shared DLL because the protobuf messages can only be initialized once
kicad_protobuf_library( kiapi SHARED
    BASE ${CMAKE_CURRENT_SOURCE_DIR}/proto
    PREFIX api
    PROTOS ${KIAPI_PROTO_SRCS}
    )

if( NOT (${CMAKE_CURRENT_SOURCE_DIR} STREQUAL ${CMAKE_CURRENT_BINARY_DIR} ) )
    file( GLOB SCHEMA_FILES ${CMAKE_CURRENT_SOURCE_DIR}/schemas/*.json )

    add_custom_target( api_schema_build_copy ALL
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/schemas ${CMAKE_BINARY_DIR}/schemas
        DEPENDS ${SCHEMA_FILES}
        COMMENT "Copying API schema files into build directory"
        )
endif()

INSTALL( DIRECTORY
    schemas
    DESTINATION ${KICAD_DATA}
    COMPONENT Runtime
)
