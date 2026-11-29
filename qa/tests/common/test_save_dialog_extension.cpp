/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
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

#include <common.h>

#include <wx/ffile.h>


BOOST_AUTO_TEST_SUITE( SaveDialogExtension )


BOOST_AUTO_TEST_CASE( AddedExtensionOverwritesExistingFile )
{
    KI_TEST::SCOPED_TEMP_DIR dir( wxS( "qa_saveas" ) );
    const wxString           bare = dir.ChildPathStr( wxS( "board" ) );
    const wxString           board = EnsureFileExtension( bare, wxS( "kicad_pcb" ) );

    BOOST_REQUIRE( wxFFile( board, wxS( "w" ) ).IsOpened() );

    // GTK confirmed only the bare name typed by the user
    BOOST_CHECK( AddedExtensionOverwritesFile( bare, board ) );
}


BOOST_AUTO_TEST_SUITE_END()
