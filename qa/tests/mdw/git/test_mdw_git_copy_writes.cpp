/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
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

#include <mdw_git_copy_writes.h>
#include <mdw_runtime/mdw_file_io.h>
#include <qa_utils/file_utils.h>

#include <fstream>


BOOST_AUTO_TEST_SUITE( MdwGitCopyWrites )


// A symbol saved while the update merged must survive, and the update's other writes are put back
BOOST_AUTO_TEST_CASE( SaveSinceReadIsKept )
{
    KI_TEST::SCOPED_TEMP_DIR     temp( wxS( "mdw-copy-writes" ) );
    const std::filesystem::path& root = temp.Path();

    std::ofstream( root / "a.kicad_sym", std::ios::binary ) << "read";
    std::ofstream( root / "b.kicad_sym", std::ios::binary ) << "saved since";

    MDW_GIT_COPY_WRITES writes( root, { { "a.kicad_sym", "merged" }, { "b.kicad_sym", "merged" } },
                                { { "a.kicad_sym", "read" }, { "b.kicad_sym", "read" } } );

    BOOST_CHECK( writes.Apply().code() == kiapi::workspace::WE_VERSION_CONFLICT );
    BOOST_CHECK( writes.Undo().empty() );
    BOOST_CHECK( MDW_ReadFile( root / "a.kicad_sym" ) == std::string( "read" ) );
    BOOST_CHECK( MDW_ReadFile( root / "b.kicad_sym" ) == std::string( "saved since" ) );
}


BOOST_AUTO_TEST_SUITE_END()
