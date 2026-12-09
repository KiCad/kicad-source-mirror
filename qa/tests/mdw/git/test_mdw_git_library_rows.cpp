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

#include <libraries/library_table.h>
#include <mdw/client/mdw_library_sources.h>
#include <mdw_runtime/mdw_strings.h>

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <json_common.h>

#include <filesystem>
#include <fstream>
#include <set>

namespace fs = std::filesystem;


namespace
{

fs::path acmeSeed()
{
    return fs::path( KI_TEST::GetTestDataRootDir() ) / "common/git/acme-library";
}


/// The libraries of the acme-library fixture, named as its folder lists them
std::vector<wxString> acmeLibraryNames()
{
    std::vector<wxString> names;

    for( const fs::directory_entry& entry : fs::directory_iterator( acmeSeed() ) )
    {
        const fs::path path = entry.path();

        if( path.extension() == ".kicad_sym" || path.extension() == ".kicad_symdir" )
            names.push_back( wxString::FromUTF8( path.stem().string() ) );
    }

    return names;
}


void writeText( const fs::path& aFile, const std::string& aText )
{
    std::ofstream out( aFile, std::ios::binary );
    out << aText;
}


nlohmann::json readJson( const fs::path& aFile )
{
    std::ifstream in( aFile, std::ios::binary );
    return nlohmann::json::parse( in, nullptr, false );
}


/// An unpinned copy of acme-library, indexed as a sync leaves it
struct ACME_COPY
{
    explicit ACME_COPY( const wxString& aName = wxS( "acme-library" ), const MDW_SNAPSHOT& aPin = {} ) :
            temp( wxS( "mdw-library-rows" ) ),
            sources( temp.ChildPathStr( wxS( "sources.json" ) ), temp.ChildPathStr( wxS( "site.json" ) ),
                     temp.CreateChildDirStr( wxS( "copies" ) ) )
    {
        config.backend_id = wxS( "org.kicad.mdw.git" );
        config.locator = wxS( "https://git.example.com/acme-library.git" );
        config.name = aName;
        config.prefix = wxS( "acme-" );
        BOOST_REQUIRE( sources.Add( config ).IsOk() );

        copy.source_id = config.id;
        copy.backend_id = config.backend_id;
        copy.locator = config.locator;
        copy.local_root = sources.LocalRoot( config, aPin );
        copy.pinned = !aPin.token.IsEmpty();
        copy.snapshot = aPin;

        for( const wxString& name : acmeLibraryNames() )
        {
            const bool directory = fs::exists( acmeSeed() / ( name.utf8_string() + ".kicad_symdir" ) );

            copy.libraries.push_back( { config.id + wxS( ":" ) + name, config.prefix + name, MDW_LIBRARY_TYPE::SYMBOL,
                                        name + ( directory ? wxS( ".kicad_symdir" ) : wxS( ".kicad_sym" ) ) } );
        }

        BOOST_REQUIRE( sources.WriteCopy( copy ).IsOk() );
    }

    KI_TEST::SCOPED_TEMP_DIR  temp;
    MDW_LIBRARY_SOURCES       sources;
    MDW_LIBRARY_SOURCE_CONFIG config;
    MDW_LIBRARY_COPY          copy;
};

} // namespace


BOOST_AUTO_TEST_SUITE( MdwGitLibraryRows )


BOOST_AUTO_TEST_CASE( DefaultNameIsLocatorTail )
{
    BOOST_CHECK_EQUAL(
            MDW_LIBRARY_SOURCES::DefaultName( wxS( "https://user:secret@git.example.com/acme-library.git" ) ),
            wxS( "acme-library" ) );
    BOOST_CHECK_EQUAL( MDW_LIBRARY_SOURCES::DefaultName( wxS( "git@git.example.com:acme/acme-legacy.git/" ) ),
                       wxS( "acme-legacy" ) );
    BOOST_CHECK_EQUAL( MDW_LIBRARY_SOURCES::DefaultName( wxS( "acme-library" ) ), wxS( "acme-library" ) );
    BOOST_CHECK_EQUAL( MDW_LIBRARY_SOURCES::DefaultName( wxS( "https://git.example.com/" ) ),
                       wxS( "git.example.com" ) );
}


// A locator goes into design release tags, so a token typed into it must never be kept
BOOST_AUTO_TEST_CASE( LocatorDropsEmbeddedCredentials )
{
    BOOST_CHECK_EQUAL( MDW_LIBRARY_SOURCES::StripCredentials( wxS( "https://user:tok@git.example.com/acme.git" ) ),
                       wxS( "https://git.example.com/acme.git" ) );
    BOOST_CHECK_EQUAL( MDW_LIBRARY_SOURCES::StripCredentials( wxS( "https://tok@git.example.com/acme.git" ) ),
                       wxS( "https://git.example.com/acme.git" ) );
    BOOST_CHECK_EQUAL( MDW_LIBRARY_SOURCES::StripCredentials( wxS( "ssh://git:pw@git.example.com/acme.git" ) ),
                       wxS( "ssh://git@git.example.com/acme.git" ) );
    BOOST_CHECK_EQUAL( MDW_LIBRARY_SOURCES::StripCredentials( wxS( "C:\\libs\\acme.git" ) ),
                       wxS( "C:\\libs\\acme.git" ) );
}


// A setup that matched a saved source on another server would send its login there
BOOST_AUTO_TEST_CASE( LocatorsOnOtherServersDiffer )
{
    BOOST_CHECK( !MDW_LIBRARY_SOURCES::SameLocator( wxS( "git@a:team@archive/board.git" ),
                                                    wxS( "git@b:team@archive/board.git" ) ) );
}


// kicad-mdw-git stores the address a copy was cloned from, which a caller bypassing the client may hand it raw
BOOST_AUTO_TEST_CASE( StoredUrlDropsUserAndSecretQuery )
{
    BOOST_CHECK_EQUAL( MdwUrlWithoutSecrets( "https://user:tok@h/a.git" ), "https://h/a.git" );
    BOOST_CHECK_EQUAL( MdwUrlWithoutSecrets( " https://tok@h/a.git" ), " https://h/a.git" );
    BOOST_CHECK_EQUAL( MdwUrlWithoutSecrets( "https://h/acme.git?private_token=abc&ref=main" ),
                       "https://h/acme.git?ref=main" );
    BOOST_CHECK_EQUAL( MdwUrlWithoutSecrets( "https://h/acme.git?access%5Ftoken=abc&ref=a%2Fb" ),
                       "https://h/acme.git?ref=a%2Fb" );

    // A locator names a copy by its exact text
    BOOST_CHECK_EQUAL( MdwUrlWithoutSecrets( "https://h/acme.git?ref=main&" ), "https://h/acme.git?ref=main&" );
    BOOST_CHECK_EQUAL( MdwUrlWithoutSecrets( "file:///srv/git/parts?key=lab" ), "file:///srv/git/parts?key=lab" );
}


// Set Up from a project's record names the copy as the project did, so every teammate's descriptions match
BOOST_AUTO_TEST_CASE( SetUpNamesTheCopyAsRecorded )
{
    MDW_LIBRARY_REQUIREMENT requirement;
    requirement.locator = wxS( "https://git.example.com/acme-library.git" );
    requirement.name = wxS( "acme" );

    BOOST_CHECK_EQUAL( MDW_LIBRARY_SOURCES::NameFor( requirement ), wxS( "acme" ) );

    // Anyone can write the project file, so a name that leaves team-libraries is not taken
    requirement.name = wxS( "../acme" );
    BOOST_CHECK_EQUAL( MDW_LIBRARY_SOURCES::NameFor( requirement ), wxS( "acme-library" ) );
}


BOOST_AUTO_TEST_CASE( UnpinnedRowsUseTeamLibrariesVariable )
{
    ACME_COPY acme;

    LIBRARY_TABLE         table( false, wxS( "(sym_lib_table (version 7))" ), LIBRARY_TABLE_SCOPE::GLOBAL );
    std::vector<wxString> conflicts;

    BOOST_REQUIRE( MDW_SETUP::SyncLibraryRows( table, MDW_LIBRARY_TYPE::SYMBOL, { acme.config }, conflicts, {},
                                               acme.sources ) );
    BOOST_REQUIRE_EQUAL( table.Rows().size(), acme.copy.libraries.size() );

    for( const LIBRARY_TABLE_ROW& row : table.Rows() )
    {
        BOOST_CHECK_MESSAGE( row.URI().StartsWith( wxS( "${KICAD_TEAM_LIBRARIES}/acme-library/" ) ), row.URI() );
        BOOST_CHECK_EQUAL( row.Description(), wxS( "acme-library (team library)" ) );
    }
}


// An index that cannot be read says nothing about its copy, so the copy's rows stay
BOOST_AUTO_TEST_CASE( UnreadableIndexKeepsItsRows )
{
    ACME_COPY acme;

    LIBRARY_TABLE         table( false, wxS( "(sym_lib_table (version 7))" ), LIBRARY_TABLE_SCOPE::GLOBAL );
    std::vector<wxString> conflicts;

    BOOST_REQUIRE( MDW_SETUP::SyncLibraryRows( table, MDW_LIBRARY_TYPE::SYMBOL, { acme.config }, conflicts, {},
                                               acme.sources ) );

    const size_t   rows = table.Rows().size();
    const fs::path index = acme.temp.Path() / "copies" / ".kicad" / ( acme.config.name.utf8_string() + ".json" );

    BOOST_REQUIRE( rows > 0 );
    BOOST_REQUIRE( fs::exists( index ) );

    // Cut short, as a read that fails partway leaves it
    const std::uintmax_t half = fs::file_size( index ) / 2;

    fs::resize_file( index, half );
    BOOST_REQUIRE_EQUAL( fs::file_size( index ), half );

    BOOST_CHECK( !MDW_SETUP::SyncLibraryRows( table, MDW_LIBRARY_TYPE::SYMBOL, { acme.config }, conflicts, {},
                                              acme.sources ) );
    BOOST_CHECK_EQUAL( table.Rows().size(), rows );
}


// A pinned row sits in a committed project table, so users naming the source differently must agree on it
BOOST_AUTO_TEST_CASE( PinnedRowDescriptionIgnoresLocalSourceName )
{
    MDW_SNAPSHOT pin;
    pin.token = wxS( "0123abc" );

    std::vector<wxString> descriptions;

    for( const wxString& name : { wxS( "acme-library" ), wxS( "my-acme" ) } )
    {
        ACME_COPY acme( name, pin );

        LIBRARY_TABLE         table( false, wxS( "(sym_lib_table (version 7))" ), LIBRARY_TABLE_SCOPE::PROJECT );
        std::vector<wxString> conflicts;

        BOOST_REQUIRE( MDW_SETUP::SyncPinnedRows( table, MDW_LIBRARY_TYPE::SYMBOL,
                                                  { MDW_LIBRARY_SOURCES::RequirementFor( acme.config, pin ) }, {},
                                                  conflicts, {}, acme.sources ) );
        BOOST_REQUIRE( !table.Rows().empty() );
        descriptions.push_back( table.Rows().front().Description() );
    }

    BOOST_CHECK_EQUAL( descriptions[0], wxS( "acme-library (team library)" ) );
    BOOST_CHECK_EQUAL( descriptions[0], descriptions[1] );
}


// A row an earlier version wrote is brought to the variable form once, and a row the user added is left alone
BOOST_AUTO_TEST_CASE( MarkedRowMigratesOnceAndUserRowStays )
{
    ACME_COPY acme;

    const wxString user = wxS( "(lib (name \"local\")(type \"KiCad\")(uri \"/home/u/local.kicad_sym\")"
                               "(options \"\")(descr \"mine\"))" );
    const wxString old = wxString::Format( wxS( "(lib (name \"acme-passives\")(type \"KiCad\")"
                                                "(uri \"/home/u/team-libraries/acme-library/passives.kicad_sym\")"
                                                "(options \"mdw=%s\")(descr \"\"))" ),
                                           acme.config.id );

    LIBRARY_TABLE         table( false, wxS( "(sym_lib_table (version 7)" ) + user + old + wxS( ")" ),
                                 LIBRARY_TABLE_SCOPE::GLOBAL );
    std::vector<wxString> conflicts;

    BOOST_REQUIRE_EQUAL( table.Rows().size(), 2u );

    const LIBRARY_TABLE_ROW userBefore = *table.Row( wxS( "local" ) ).value();

    BOOST_CHECK( MDW_SETUP::SyncLibraryRows( table, MDW_LIBRARY_TYPE::SYMBOL, { acme.config }, conflicts, {},
                                             acme.sources ) );
    BOOST_CHECK( *table.Row( wxS( "local" ) ).value() == userBefore );
    BOOST_CHECK_EQUAL( table.Row( wxS( "acme-passives" ) ).value()->URI(),
                       wxS( "${KICAD_TEAM_LIBRARIES}/acme-library/passives.kicad_sym" ) );
    BOOST_CHECK_EQUAL( table.Row( wxS( "acme-passives" ) ).value()->Description(),
                       wxS( "acme-library (team library)" ) );

    BOOST_CHECK( !MDW_SETUP::SyncLibraryRows( table, MDW_LIBRARY_TYPE::SYMBOL, { acme.config }, conflicts, {},
                                              acme.sources ) );
}


BOOST_AUTO_TEST_CASE( BackupRootIsBesideCopy )
{
    ACME_COPY acme;

    const fs::path root = fs::path( acme.temp.Path() ) / "copies";
    const fs::path backups = fs::path( acme.sources.BackupRoot( acme.copy ).utf8_string() );

    BOOST_CHECK( backups.lexically_relative( root ).begin()->string() != ".." );
    BOOST_CHECK_EQUAL( backups.parent_path().parent_path().filename().string(), ".kicad" );
    BOOST_CHECK_EQUAL( backups.filename().string(), "acme-library" );
}


// A later build's keys and the entries this one skips belong to someone, so an edit writes them back
BOOST_AUTO_TEST_CASE( EditKeepsUnknownKeysAndEntries )
{
    KI_TEST::SCOPED_TEMP_DIR temp( wxS( "mdw-library-rows" ) );
    const fs::path           userFile = temp.Path() / "sources.json";

    writeText( userFile, R"({ "version": 7, "site_hint": "x", "sources": [
                 { "id": "good", "backend": "org.kicad.mdw.git", "locator": "https://git.example.com/acme-library.git",
                   "name": "acme-library", "future": 1 },
                 { "id": "../bad", "backend_id": "org.kicad.mdw.git", "locator": "https://git.example.com/bad.git",
                   "name": "../bad" } ] })" );

    MDW_LIBRARY_SOURCES sources( temp.ChildPathStr( wxS( "sources.json" ) ), temp.ChildPathStr( wxS( "site.json" ) ),
                                 temp.CreateChildDirStr( wxS( "copies" ) ) );

    BOOST_REQUIRE( sources.SetAccount( wxS( "good" ), wxS( "alice" ) ).IsOk() );

    nlohmann::json after = readJson( userFile );
    BOOST_CHECK_EQUAL( after["site_hint"], "x" );
    BOOST_REQUIRE_EQUAL( after["sources"].size(), 2u );
    BOOST_CHECK_EQUAL( after["sources"][0]["future"], 1 );
    BOOST_CHECK_EQUAL( after["sources"][0]["backend_id"], "org.kicad.mdw.git" );
    BOOST_CHECK_EQUAL( after["sources"][0]["backend"], "org.kicad.mdw.git" );
    BOOST_CHECK_EQUAL( after["sources"][1]["id"], "../bad" );
}


// A copy synced by an earlier build keeps the revisions its check-ins made
BOOST_AUTO_TEST_CASE( LegacyCheckedInKeyStillReads )
{
    ACME_COPY acme;

    acme.copy.members.push_back( { wxS( "m1" ), acme.copy.libraries.front().library_id, wxS( "R" ),
                                   wxS( "passives.kicad_sym#R" ), wxS( "rev-1" ) } );
    BOOST_REQUIRE( acme.sources.WriteCopy( acme.copy ).IsOk() );

    const fs::path index = acme.temp.Path() / "copies" / ".kicad" / "acme-library.json";
    nlohmann::json json = readJson( index );

    // An older build reads only the legacy keys
    BOOST_REQUIRE_EQUAL( json["members"][0]["checkedIn"], "rev-1" );

    json.erase( "backend_id" );
    json["members"][0].erase( "checked_in" );
    writeText( index, json.dump() );

    MDW_LIBRARY_SOURCES reread( acme.temp.ChildPathStr( wxS( "sources.json" ) ),
                                acme.temp.ChildPathStr( wxS( "site.json" ) ),
                                acme.temp.ChildPathStr( wxS( "copies" ) ) );

    std::optional<MDW_LIBRARY_COPY> copy = reread.Copy( acme.config.id );

    BOOST_REQUIRE( copy );
    BOOST_REQUIRE_EQUAL( copy->members.size(), 1u );
    BOOST_CHECK_EQUAL( copy->members[0].checked_in, wxS( "rev-1" ) );
}


BOOST_AUTO_TEST_SUITE_END()
