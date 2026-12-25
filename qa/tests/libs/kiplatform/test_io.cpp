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

#include <kiplatform/io.h>
#include <qa_utils/file_utils.h>
#include <wx/ffile.h>
#include <wx/string.h>

#if defined( _WIN32 )
#include <windows.h>
#else
#include <sys/stat.h>
#endif


BOOST_AUTO_TEST_SUITE( IO )


BOOST_AUTO_TEST_CASE( DisableFileExecutionRejectsMissingFilesAndDirectories )
{
    KI_TEST::SCOPED_TEMP_DIR dir( "kicad-no-execute" );
    const wxString           path = dir.ChildPathStr( "cached.txt" );

    BOOST_CHECK( !KIPLATFORM::IO::DisableFileExecution( path ) );
    BOOST_CHECK( !KIPLATFORM::IO::DisableFileExecution( dir.PathStr() ) );
}


BOOST_AUTO_TEST_CASE( DisableFileExecution )
{
    KI_TEST::SCOPED_TEMP_DIR dir( "kicad-no-execute" );
    const wxString           path = dir.ChildPathStr( "cached.txt" );
    wxString                 tempPath;
    wxFFile                  out( KIPLATFORM::IO::OpenUniqueSiblingTempFile( path, wxS( "wb" ), &tempPath ) );

    BOOST_REQUIRE( out.IsOpened() );
    BOOST_REQUIRE( KIPLATFORM::IO::DisableFileExecution( tempPath ) );
    BOOST_REQUIRE_EQUAL( out.Write( "test", 4 ), 4U );
    BOOST_REQUIRE( out.Close() );
    BOOST_REQUIRE( KIPLATFORM::IO::RenameNoReplace( tempPath, path ) );

#if !defined( _WIN32 )
    // Simulate a cache entry written before execution was disabled.
    BOOST_REQUIRE_EQUAL( chmod( path.fn_str(), 0755 ), 0 );
#endif

    BOOST_REQUIRE( KIPLATFORM::IO::DisableFileExecution( path ) );
    BOOST_REQUIRE( KIPLATFORM::IO::DisableFileExecution( path ) );

#if defined( _WIN32 )
    HANDLE file = CreateFileW( path.wc_str(), FILE_EXECUTE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr );
    DWORD  error = GetLastError();

    if( file != INVALID_HANDLE_VALUE )
        CloseHandle( file );

    BOOST_CHECK( file == INVALID_HANDLE_VALUE );
    BOOST_CHECK_EQUAL( error, ERROR_ACCESS_DENIED );
#else
    struct stat info;
    BOOST_REQUIRE_EQUAL( stat( path.fn_str(), &info ), 0 );
    BOOST_CHECK_EQUAL( info.st_mode & 0777, 0644 );
#endif

    wxFFile  in( path, wxS( "r+b" ) );
    wxString contents;

    BOOST_REQUIRE( in.IsOpened() );
    BOOST_REQUIRE( in.ReadAll( &contents ) );
    BOOST_CHECK( contents == "test" );
}


BOOST_AUTO_TEST_SUITE_END()
