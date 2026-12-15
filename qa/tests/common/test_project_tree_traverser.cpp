/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <project_tree_traverser.h>

#include <wx/dir.h>

#include <filesystem>

namespace fs = std::filesystem;


BOOST_AUTO_TEST_SUITE( ProjectTreeTraverser )


BOOST_AUTO_TEST_CASE( DuplicateToSiblingNamedByPrefix )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad-qa-tree-traverser" ) );
    fs::path                 srcDir = tempDir.Path() / "Board_copy";
    fs::path                 destDir = tempDir.Path() / "Board";

    fs::copy( fs::path( KI_TEST::GetEeschemaTestDataDir() ) / "netlists" / "complex_hierarchy_shared", srcDir,
              fs::copy_options::recursive );
    fs::create_directory( destDir );

    PROJECT_TREE_TRAVERSER traverser( nullptr, FromFsPath( srcDir ), wxS( "Board_copy" ), FromFsPath( destDir ),
                                      wxS( "Board" ) );
    wxDir( FromFsPath( srcDir ) ).Traverse( traverser );

    BOOST_CHECK( traverser.GetErrors().IsEmpty() );
    BOOST_CHECK( fs::exists( destDir / "complex_hierarchy.kicad_sch" ) );
    BOOST_CHECK( fs::exists( destDir / "ampli_ht" / "filter.kicad_sch" ) );
}


BOOST_AUTO_TEST_SUITE_END()
