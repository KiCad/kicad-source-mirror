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

/**
 * @file
 * Tests for FILENAME_RESOLVER and SEARCH_STACK.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <qa_utils/env_var_utils.h>
#include <qa_utils/file_utils.h>

// Code under test
#include <filename_resolver.h>
#include <gestfich.h>
#include <search_stack.h>

#include <wx/filename.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

BOOST_AUTO_TEST_SUITE( FilenameResolver )

BOOST_AUTO_TEST_CASE( ResolveAbsoluteAndWorkingPath )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( "fnres_test" );
    fs::path work = tempDir.CreateChildDir( "work" );

    fs::path file = work / "model.txt";
    std::ofstream( file.string() ) << "dummy";

    FILENAME_RESOLVER resolver;

    wxString   absFile = FromFsPath( file );
    wxString   resolved = resolver.ResolvePath( absFile, wxEmptyString, {} );
    wxFileName fn( absFile );
    fn.Normalize( wxPATH_NORM_ABSOLUTE | wxPATH_NORM_DOTS );
    BOOST_CHECK_EQUAL( resolved, fn.GetFullPath() );

    wxString working = FromFsPath( work );
    wxString relResolved = resolver.ResolvePath( wxS( "model.txt" ), working, {} );
    BOOST_CHECK_EQUAL( relResolved, fn.GetFullPath() );
}

BOOST_AUTO_TEST_CASE( ResolveAliasAndErrors )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( "fnres_alias" );

    fs::path file = tempDir.Path() / "a.txt";
    std::ofstream( file.string() ) << "dummy";

    FILENAME_RESOLVER resolver;

    SEARCH_PATH sp;
    sp.m_Alias = wxS( "ALIAS" );
    sp.m_Pathvar = tempDir.PathStr();
    std::vector<SEARCH_PATH> paths = { sp };
    resolver.UpdatePathList( paths );

    // canonical ALIAS:path format (no leading colon)
    wxString resolved = resolver.ResolvePath( wxS( "ALIAS:a.txt" ), wxEmptyString, {} );
    BOOST_CHECK_EQUAL( resolved, FromFsPath( file ) );

    // legacy :ALIAS:path format (leading colon)
    wxString resolvedLeadingColon = resolver.ResolvePath( wxS( ":ALIAS:a.txt" ), wxEmptyString, {} );
    BOOST_CHECK_EQUAL( resolvedLeadingColon, FromFsPath( file ) );

    // unknown alias returns empty
    wxString missing = resolver.ResolvePath( wxS( "MISSING:a.txt" ), wxEmptyString, {} );
    BOOST_CHECK( missing.IsEmpty() );
}

// Verify that ShortenPath outputs ${ALIAS}/path and that the result round-trips through ResolvePath.
BOOST_AUTO_TEST_CASE( ShortenPathRoundTrip )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( "fnres_shorten" );

    fs::path file = tempDir.Path() / "sub" / "model.wrl";
    fs::create_directories( file.parent_path() );
    std::ofstream( file.string() ) << "dummy";

    FILENAME_RESOLVER resolver;

    SEARCH_PATH sp;
    sp.m_Alias = wxS( "MYLIB" );
    sp.m_Pathvar = tempDir.PathStr();
    resolver.UpdatePathList( { sp } );

    wxString full = FromFsPath( file );
    wxString shortened = resolver.ShortenPath( full );

    // ShortenPath produces ${ALIAS}/path for user-defined aliases
    BOOST_CHECK( shortened.StartsWith( wxS( "${MYLIB}/" ) ) );

    // The shortened path must resolve back to the original file
    wxString resolvedBack = resolver.ResolvePath( shortened, wxEmptyString, {} );
    wxFileName fn( full );
    fn.Normalize( wxPATH_NORM_ABSOLUTE | wxPATH_NORM_DOTS );
    BOOST_CHECK_EQUAL( resolvedBack, fn.GetFullPath() );
}

// A path that names a search path's folder in another letter case on a case-insensitive volume is shortened too,
// unless another search path matches it exactly
BOOST_AUTO_TEST_CASE( ShortenPathIgnoresVolumeCase )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( "fnres_shorten_case" );

    const fs::path  models = tempDir.CreateChildDir( "Models" );
    const fs::path  other = tempDir.Path() / "models";
    std::error_code ec;

    // A link stands in for the folder where the volume is case-sensitive
    if( !fs::exists( other ) )
    {
        fs::create_directory_symlink( models, other, ec );

        if( ec )
        {
            BOOST_TEST_MESSAGE( "Cannot create a link here: " << ec.message() );
            return;
        }
    }

    FILENAME_RESOLVER resolver;

    SEARCH_PATH library;
    library.m_Alias = wxS( "MYLIB" );
    library.m_Pathvar = FromFsPath( models );
    resolver.UpdatePathList( { library } );

    KI_TEST::SCOPED_PROCESS_ENV_VAR libraryEnv( library.m_Alias, std::nullopt );

    BOOST_CHECK_EQUAL( resolver.ShortenPath( FromFsPath( other / "part.step" ) ), wxString( "${MYLIB}/part.step" ) );

    SEARCH_PATH root;
    root.m_Alias = wxS( "ROOT" );
    root.m_Pathvar = tempDir.PathStr();
    resolver.UpdatePathList( { library, root } );

    BOOST_CHECK_EQUAL( resolver.ShortenPath( FromFsPath( other / "part.step" ) ),
                       wxString( "${ROOT}/models/part.step" ) );

    // An alias whose variable now names another folder cannot vouch for a differently spelled path
    SEARCH_PATH moved;
    moved.m_Alias = wxS( "KICAD_QA_MOVED_MODELS" );
    moved.m_Pathvar = FromFsPath( models );
    resolver.UpdatePathList( { moved } );

    KI_TEST::SCOPED_PROCESS_ENV_VAR movedEnv( moved.m_Alias, tempDir.CreateChildDirStr( "Vendor" ) );
    const wxString                  shortened = resolver.ShortenPath( FromFsPath( other / "part.step" ) );

    wxString unshortened = FromFsPath( other / "part.step" );
    unshortened.Replace( wxS( "\\" ), wxS( "/" ) );

    BOOST_CHECK_EQUAL( shortened, unshortened );

    movedEnv.SetValue( FromFsPath( models ) );
    BOOST_CHECK_EQUAL( resolver.ShortenPath( FromFsPath( other / "part.step" ) ),
                       wxString( "${KICAD_QA_MOVED_MODELS}/part.step" ) );

    // A relative override names the folder only from wherever the board happens to be opened
    std::error_code relEc;
    const fs::path  relative = fs::relative( models, fs::current_path(), relEc );

    if( !relEc && !relative.empty() )
    {
        movedEnv.SetValue( FromFsPath( relative ) );
        BOOST_CHECK_EQUAL( resolver.ShortenPath( FromFsPath( other / "part.step" ) ), unshortened );
    }

    // On a case-sensitive volume a folder spelled only in other letter case is another folder
    const fs::path upper = tempDir.Path() / "MODELS";
    fs::create_directory( upper, relEc );

    if( !fs::equivalent( upper, models, relEc ) && !relEc )
    {
        movedEnv.SetValue( FromFsPath( upper ) );
        BOOST_CHECK_EQUAL( resolver.ShortenPath( FromFsPath( other / "part.step" ) ), unshortened );
    }
}


// Backward compatibility: files saved by older KiCad versions with :ALIAS:path format
// for user-defined aliases must still resolve correctly.
BOOST_AUTO_TEST_CASE( ResolveBackCompatColonAlias )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( "fnres_colon_alias" );

    fs::path file = tempDir.Path() / "model.wrl";
    std::ofstream( file.string() ) << "dummy";

    FILENAME_RESOLVER resolver;

    SEARCH_PATH sp;
    sp.m_Alias = wxS( "MYLIB" );
    sp.m_Pathvar = tempDir.PathStr();
    resolver.UpdatePathList( { sp } );

    // :MYLIB:model.wrl is the legacy format produced by KiCad before e7d6c84aef
    wxString resolved = resolver.ResolvePath( wxS( ":MYLIB:model.wrl" ), wxEmptyString, {} );
    wxFileName fn( FromFsPath( file ) );
    fn.Normalize( wxPATH_NORM_ABSOLUTE | wxPATH_NORM_DOTS );
    BOOST_CHECK_EQUAL( resolved, fn.GetFullPath() );
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE( SearchStack )

BOOST_AUTO_TEST_CASE( RelativePathResolution )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( "ss_root" );
    fs::path sub = tempDir.CreateChildDir( "sub" );

    fs::path file = sub / "f.txt";
    std::ofstream( file.string() ) << "dummy";

    SEARCH_STACK stack;
    stack.AddPaths( tempDir.PathStr() );

    wxString rel = stack.FilenameWithRelativePathInSearchList( FromFsPath( file ),
                                                               tempDir.PathStr() );
    BOOST_CHECK_EQUAL( rel, FromFsPath( fs::path( "sub" ) / "f.txt" ) );

    KI_TEST::SCOPED_TEMP_DIR outsideDir( "ss_outside" );
    fs::path                 outside = outsideDir.Path() / "outside.txt";
    std::ofstream( outside.string() ) << "dummy";

    wxString full = stack.FilenameWithRelativePathInSearchList( FromFsPath( outside ),
                                                                tempDir.PathStr() );
    BOOST_CHECK_EQUAL( full, FromFsPath( outside ) );
}

BOOST_AUTO_TEST_SUITE_END()
