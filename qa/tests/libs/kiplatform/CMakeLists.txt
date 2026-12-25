# This program source code file is part of KiCad, a free EDA CAD application.
#
# Copyright The KiCad Developers, see AUTHORS.txt for contributors.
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

# Use the same UTF-8 manifest as KiCad for filesystem tests on Windows.
if( WIN32 )
    if( MINGW )
        mingw_resource_compiler( qa_kiplatform )
    else()
        set( QA_KIPLATFORM_RESOURCES ${CMAKE_SOURCE_DIR}/resources/msw/qa_kiplatform.rc )
    endif()
endif()

add_executable( qa_kiplatform
    kiplatform_test_module.cpp
    test_io.cpp
    ${QA_KIPLATFORM_RESOURCES}
)

target_link_libraries( qa_kiplatform
    kiplatform
    qa_utils
    Boost::headers
    Boost::unit_test_framework
    ${wxWidgets_LIBRARIES}
)

kicad_add_boost_test( qa_kiplatform qa_kiplatform )
setup_qa_env( qa_kiplatform )
