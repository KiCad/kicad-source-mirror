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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <mdw/client/mdw_overwritten_parts.h>
#include <mdw/client/mdw_pending_changes.h>
#include <qa_utils/file_utils.h>

#include <wx/ffile.h>


namespace
{

struct STORE_FOLDER
{
    MDW_PENDING_ENTRY Entry() const
    {
        MDW_PENDING_ENTRY entry;
        entry.locator = wxS( "loc" );
        entry.change.change_id = wxS( "chg-1" );
        return entry;
    }

    KI_TEST::SCOPED_TEMP_DIR folder{ wxS( "mdw-stores" ) };
    const wxString           file = folder.ChildPathStr( wxS( "store.json" ) );
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( MdwStateStores, STORE_FOLDER )


// Read as empty and written back, a damaged file or row would forget every pending release and overwrite guard
BOOST_AUTO_TEST_CASE( DamagedStoreIsNotReplaced )
{
    for( const wxString& text : { wxS( "{ \"changes\": [ tru" ), wxS( "{ \"changes\": [ 7 ], \"parts\": [ 7 ] }" ) } )
    {
        wxFFile( file, wxS( "wb" ) ).Write( text );

        MDW_PENDING_CHANGES( file ).Remember( Entry() );
        BOOST_CHECK( !MDW_OVERWRITTEN_PARTS( file ).Mark( wxS( "copy" ), { wxS( "x" ) } ) );
        BOOST_CHECK( MDW_OVERWRITTEN_PARTS( file ).Has( wxS( "copy" ), wxS( "y" ) ) );

        wxString kept;
        wxFFile( file, wxS( "rb" ) ).ReadAll( &kept );
        BOOST_CHECK_EQUAL( kept, text );
    }
}


// A binding that is only its target leaves no locator, and a row without one would lock out every other change
BOOST_AUTO_TEST_CASE( RehomeToNoLocatorKeepsTheStore )
{
    MDW_PENDING_CHANGES store( file );

    store.Remember( Entry() );
    store.Rehome( wxS( "loc" ), wxString() );
    BOOST_REQUIRE_EQUAL( store.All().size(), 1u );
    BOOST_CHECK_EQUAL( store.All().front().locator, wxS( "loc" ) );
}


BOOST_AUTO_TEST_SUITE_END()
