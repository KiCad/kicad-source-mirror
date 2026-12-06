# This program source code file is part of KiCad, a free EDA CAD application.
#
# Copyright (C) 2026 KiCad Developers, see AUTHORS.txt for contributors.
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

# The workspace protocol, package kicad.mdw, apart from kiapi so a backend links only what it speaks

set( KIMDWPROTO_PROTOS
    kicad/mdw/types.proto
    kicad/mdw/mdw_envelope.proto
    kicad/mdw/backend_base.proto
    kicad/mdw/backend_locking.proto
    kicad/mdw/backend_revisions.proto
    kicad/mdw/backend_lifecycle.proto
    kicad/mdw/backend_search.proto
    kicad/mdw/backend_shared_libs.proto
    kicad/mdw/backend_bom.proto
    kicad/mdw/backend_eco.proto
    kicad/mdw/backend_review.proto
    kicad/mdw/backend_parts.proto
    kicad/mdw/backend_permissions.proto
    )

include( KiCadProtobuf )

# The kicad-mdw-git backend and kicommon both link it, so it must be shared
kicad_protobuf_library( kimdwproto SHARED
    BASE ${CMAKE_CURRENT_SOURCE_DIR}
    PROTOS ${KIMDWPROTO_PROTOS}
    )

# Windows loads a DLL from the executable's own directory, which in a build tree is kicad.exe's for KiCad and its
# installed backends, so no copy has to be kept fresh there
if( WIN32 )
    set_target_properties( kimdwproto PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/kicad )
endif()

# Out-of-tree backends build against the same protocol
install( DIRECTORY kicad
    DESTINATION ${KICAD_DATA}/mdw/proto
    COMPONENT resources
    FILES_MATCHING PATTERN "*.proto"
    )

# The installed mdw_runtime archive was compiled against these, so a backend linking it must not regenerate them.
# Such a backend defines KIMDWPROTO_IMPORTEXPORT=APIIMPORT and force-includes kicad/import_export.h, as kimdwproto's
# own consumers do here.
if( KICAD_INSTALL_DEV )
    list( TRANSFORM KIMDWPROTO_PROTOS REPLACE "\\.proto$" ".pb.h" OUTPUT_VARIABLE headers )
    list( TRANSFORM headers PREPEND ${CMAKE_CURRENT_BINARY_DIR}/${KICMAKE_CFG_INTDIR}/cpp/ )

    install( FILES ${headers}
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/kicad/mdw
        COMPONENT dev
        )

    install( FILES ${CMAKE_SOURCE_DIR}/include/import_export.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/kicad
        COMPONENT dev
        )
endif()
