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

#include "mdw_git_test_utils.h"

#include <gestfich.h>
#include <mdw/mdw_backend_registry.h>
#include <mdw/mdw_backend_supervisor.h>
#include <mdw_runtime/mdw_paths.h>

#include <qa_utils/file_utils.h>

#include <json_common.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>


namespace
{
void writeManifest( const std::filesystem::path& aDir, const std::string& aName, const std::string& aText )
{
    std::filesystem::create_directories( aDir );
    std::ofstream( aDir / ( aName + ".kicad-mdw.json" ) ) << aText;
}


/// A runnable copy of the QA backend at aPath, with the extension the platform gives a program named without one
std::filesystem::path placeProgram( std::filesystem::path aPath )
{
#ifdef _WIN32
    aPath += ".exe";
#endif

    std::filesystem::create_directories( aPath.parent_path() );
    std::filesystem::copy_file( MDW_REALM_EXECUTABLE, aPath );
    return aPath;
}


/// Runs a test from aDir and returns to the previous folder after
struct SCOPED_CWD
{
    explicit SCOPED_CWD( const std::filesystem::path& aDir ) :
            m_previous( std::filesystem::current_path() )
    {
        std::filesystem::current_path( aDir );
    }

    ~SCOPED_CWD() { std::filesystem::current_path( m_previous ); }

    std::filesystem::path m_previous;
};
} // namespace


BOOST_AUTO_TEST_SUITE( MdwBackendRegistry )


// A backend folder left with its manifest but no executable is not offered
BOOST_AUTO_TEST_CASE( OffersOnlyBackendsWithTheirExecutable )
{
    KI_TEST::SCOPED_TEMP_DIR    temp( wxS( "mdw-qa-registry" ) );
    const std::filesystem::path dir = temp.Path();
    const std::string           stale = "org.kicad.mdw.qa.stale";

    writeManifest( dir, "realm", backendManifest( "org.kicad.mdw.qa.realm", { MDW_REALM_EXECUTABLE } ).dump() );
    writeManifest( dir / stale, stale, backendManifest( stale, { "./kicad-mdw-qa-stale" } ).dump() );

    MDW_BACKEND_REGISTRY registry;
    registry.Discover( { temp.PathStr() } );

    BOOST_REQUIRE_EQUAL( registry.Manifests().size(), 1u );
    BOOST_CHECK( registry.Manifests().front().backend_id == wxS( "org.kicad.mdw.qa.realm" ) );
}


BOOST_AUTO_TEST_CASE( NewerManifestVersionIsNotOffered )
{
    KI_TEST::SCOPED_TEMP_DIR temp( wxS( "mdw-qa-registry" ) );
    nlohmann::json           manifest = backendManifest( "org.kicad.mdw.qa.realm", { MDW_REALM_EXECUTABLE } );

    manifest["manifest_version"] = 2;
    writeManifest( temp.Path(), "realm", manifest.dump() );

    MDW_BACKEND_REGISTRY registry;
    registry.Discover( { temp.PathStr() } );

    BOOST_CHECK( registry.Manifests().empty() );
}


// A sign-in field of a kind this version does not know is left out, not fatal
BOOST_AUTO_TEST_CASE( AuthFormDeclaresItsFields )
{
    KI_TEST::SCOPED_TEMP_DIR temp( wxS( "mdw-qa-registry" ) );
    nlohmann::json           manifest = backendManifest( "org.kicad.mdw.qa.realm", { MDW_REALM_EXECUTABLE } );

    manifest["auth"]["fields"] = nlohmann::json::parse( R"([ { "id": "user", "kind": "TEXT" },
                                                             { "id": "token", "kind": "BIOMETRIC" } ])" );
    writeManifest( temp.Path(), "realm", manifest.dump() );

    MDW_BACKEND_REGISTRY registry;
    registry.Discover( { temp.PathStr() } );

    BOOST_REQUIRE_EQUAL( registry.Manifests().size(), 1u );

    const std::vector<MDW_AUTH_FIELD>& fields = registry.Manifests().front().auth_fields;

    BOOST_REQUIRE_EQUAL( fields.size(), 1u );
    BOOST_CHECK( fields[0].field_id == wxS( "user" ) && fields[0].kind == MDW_AUTH_FIELD_KIND::TEXT );
}


// A server_scheme replaces a locator's scheme, so one that is no scheme would garble the login's realm
BOOST_AUTO_TEST_CASE( ServerSchemeThatIsNoSchemeIsRefused )
{
    KI_TEST::SCOPED_TEMP_DIR temp( wxS( "mdw-qa-registry" ) );
    nlohmann::json           manifest = backendManifest( "org.kicad.mdw.qa.realm", { MDW_REALM_EXECUTABLE } );

    manifest["binding"] = { { "kind", "fields" }, { "server_scheme", "https://" } };
    writeManifest( temp.Path(), "realm", manifest.dump() );

    MDW_BACKEND_REGISTRY registry;
    registry.Discover( { temp.PathStr() } );

    BOOST_CHECK( registry.Manifests().empty() );
}


// A bare name is found beside the manifest, then beside KiCad, then in an absolute PATH entry, never from the
// current folder
BOOST_AUTO_TEST_CASE( ProgramResolvesByItsForm )
{
    KI_TEST::SCOPED_TEMP_DIR    temp( wxS( "mdw-qa-registry" ) );
    const std::filesystem::path manifest = temp.Path() / "manifest";
    const std::filesystem::path kicad = temp.Path() / "kicad";
    const std::filesystem::path path = temp.Path() / "path";
    const std::filesystem::path sibling = placeProgram( kicad / "sibling" );
    const std::filesystem::path onPath = placeProgram( path / "onpath" );
    const std::filesystem::path both = placeProgram( manifest / "both" );

    placeProgram( kicad / "both" );
    placeProgram( path / "sibling" );

    // A relative and an empty entry hold a match first, and only the current folder would find it
    placeProgram( temp.Path() / "relative" / "onpath" );
    placeProgram( temp.Path() / "onpath" );

    // A relative program is never looked for beside KiCad
    const std::filesystem::path elsewhere = placeProgram( kicad / "sub" / "elsewhere" );

    wxString entries = wxString( wxS( "relative" ) ) + wxPATH_SEP + wxPATH_SEP + FromFsPath( path );

#ifdef _WIN32
    const std::string drive = MdwUtf8Path( temp.Path().root_name() );

    entries = wxString::FromUTF8( drive ) + wxPATH_SEP + entries;
#endif

    SCOPED_CWD                      cwd( temp.Path() );
    KI_TEST::SCOPED_PROCESS_ENV_VAR pathVar( wxS( "PATH" ), entries );

    std::vector<std::pair<std::string, std::optional<std::filesystem::path>>> cases = {
        { "both", both },
        { "sibling", sibling },
        { "onpath", onPath },
        { "sub/elsewhere", manifest / "sub" / elsewhere.filename() },
#ifdef _WIN32
        { drive + "run.exe", std::nullopt },
        { "\\run.exe", std::nullopt },
#endif
    };

    for( const auto& [program, expected] : cases )
    {
        BOOST_TEST_CONTEXT( program )
        {
            wxString       reason;
            const wxString resolved = MdwResolveProgram( wxString::FromUTF8( program ), FromFsPath( manifest ),
                                                         FromFsPath( kicad ), reason );

            // Compared as paths, since a join keeps the separator the manifest wrote
            if( expected )
                BOOST_CHECK( ToFsPath( resolved ) == *expected );
            else
                BOOST_CHECK( resolved.IsEmpty() );
        }
    }
}


// The supervisor never starts a program found from the child's folder
BOOST_AUTO_TEST_CASE( SupervisorRefusesARelativeProgram )
{
    SCOPED_DATA_DIR             temp;
    const std::filesystem::path program = placeProgram( temp.Path() / "run" );

    // Windows searches the parent's folder for a relative program, so both folders hold it
    SCOPED_CWD cwd( temp.Path() );

    MDW_BACKEND_MANIFEST manifest;
    manifest.backend_id = wxS( "org.kicad.mdw.qa.relative" );
    manifest.command = { FromFsPath( program.filename() ) };
    manifest.working_dir = temp.PathStr();

    MDW_BACKEND_SUPERVISOR relative( manifest );
    BOOST_CHECK( !relative.Launch( 8000 ).IsOk() );
}


// The supervisor hands on the manifest's arguments as written and starts the backend in the manifest's folder
BOOST_AUTO_TEST_CASE( ManifestCommandReachesTheBackend )
{
    SCOPED_DATA_DIR                 temp;
    const std::filesystem::path     argsFile = temp.Path() / "args";
    const std::filesystem::path     folder = temp.Path() / "realm";
    KI_TEST::SCOPED_PROCESS_ENV_VAR args( wxS( "QA_MDW_ARGS_FILE" ), FromFsPath( argsFile ) );

    writeManifest( folder, "realm",
                   backendManifest( "org.kicad.mdw.qa.realm",
                                    { MDW_REALM_EXECUTABLE, "a dir\\", "say \"hi\"", R"(say \"hi\")" } )
                           .dump() );

    MDW_BACKEND_REGISTRY registry;
    registry.Discover( { temp.PathStr() } );

    BOOST_REQUIRE_EQUAL( registry.Manifests().size(), 1u );

    MDW_BACKEND_SUPERVISOR supervisor( registry.Manifests().front() );
    BOOST_REQUIRE( supervisor.Launch( 8000 ).IsOk() );

    std::ifstream            stream( argsFile );
    std::vector<std::string> lines;

    for( std::string line; std::getline( stream, line ); )
        lines.push_back( line );

    BOOST_REQUIRE_EQUAL( lines.size(), 4u );
    BOOST_CHECK( std::filesystem::equivalent( MdwFsPath( lines[0] ), folder ) );
    BOOST_CHECK_EQUAL( lines[1], "a dir\\" );
    BOOST_CHECK_EQUAL( lines[2], "say \"hi\"" );
    BOOST_CHECK_EQUAL( lines[3], R"(say \"hi\")" );
}


BOOST_AUTO_TEST_SUITE_END()
