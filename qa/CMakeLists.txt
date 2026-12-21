# This program source code file is part of KiCad, a free EDA CAD application.
#
# Copyright (C) 2014-2019 KiCad Developers, see AUTHORS.txt for contributors.
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

include( KiCadQABuildUtils )

# Boost.Numeric before 1.81 uses enum conversions rejected by newer Clang versions.
if( CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 16
    AND Boost_VERSION_STRING VERSION_LESS 1.81.0 )
    add_compile_options( $<$<COMPILE_LANGUAGE:CXX>:-Wno-enum-constexpr-conversion> )
endif()

macro(setup_qa_env target_name)
    set( MACOS_BIN "" )
    if( APPLE AND ${target_name} STREQUAL "qa_cli" )
        set( MACOS_BIN "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/kicad/KiCad.app/Contents/MacOS" )
    endif()

    set( VCPKG_BIN "" )
    if( MSVC )
        if( CMAKE_BUILD_TYPE STREQUAL "Debug" )
            set( VCPKG_BIN "PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/debug/bin" )
        else()
            set( VCPKG_BIN "PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin" )
        endif()
    endif()

    # Once we move the cmake minimum to 3.22, we can use this for all platforms and not just MSVC
    # the old method only worked on MSVC due to a bug in cmake which was later fixed after ENVIRONMENT_MODIFICATION was added
    set( PATH_MODIFICATION
      "${VCPKG_BIN}"
      "${MACOS_BIN}"
      "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/kicad/"
      "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/common/"
      "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/api/"
      "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/common/gal/"
      "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/pcbnew/"
      "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/eeschema/"
      "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/cvpcb/"
      # Last, so the original wins over the copy beside pcbnew
      "PATH=path_list_prepend:$<TARGET_FILE_DIR:kimdwproto>" )

    set_tests_properties( ${target_name}
        PROPERTIES
            ENVIRONMENT_MODIFICATION "${PATH_MODIFICATION}"
    )

    get_test_property( ${target_name} ENVIRONMENT current_env )

    # We now add another variable that holds the same paths as above but explicitly so that python tests
    # can configure python using its os.add_dll_directory() function. because python wont read from PATH anymore.
    set( KICAD_BUILD_PATHS
    "KICAD_BUILD_PATHS=${CMAKE_BINARY_DIR}/kicad:${CMAKE_BINARY_DIR}/common:${CMAKE_BINARY_DIR}/api:$<TARGET_FILE_DIR:kimdwproto>:${CMAKE_BINARY_DIR}/common/gal:${CMAKE_BINARY_DIR}/pcbnew:${CMAKE_BINARY_DIR}/eeschema:${CMAKE_BINARY_DIR}/cvpcb"
    )

    # We also set KICAD_RUN_FROM_BUILD_DIR as its the only way all unit tests will run from the build directory
    set( new_env "KICAD_RUN_FROM_BUILD_DIR=1;${current_env};${KICAD_BUILD_PATHS}" )
    set_tests_properties( ${target_name}
        PROPERTIES
            ENVIRONMENT "${new_env}"
    )
endmacro()

# Shared QA helper libraries
add_subdirectory( qa_utils )
add_subdirectory( pcbnew_utils )
add_subdirectory( schematic_utils )

# Unit tests
add_subdirectory( tests )

# Utility/debugging/profiling programs
add_subdirectory( tools )
add_subdirectory( fuzz )

if( KICAD_SIGNAL_INTEGRITY )
    #add_subdirectory( ibis )
endif()
