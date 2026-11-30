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
 * along with this program; if not, you may find one here:
 * http://www.gnu.org/licenses/old-licenses/gpl-2.0.html
 * or you may search the http://www.gnu.org website for the version 2 license,
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include <mdw/mdw_backend_registry.h>
#include <mdw/mdw_proto_convert.h>

#include <env_vars.h>
#include <common.h>
#include <gestfich.h>
#include <paths.h>
#include <pgm_base.h>
#include <trace_helpers.h>

#include <wx/dir.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/utils.h>

#ifdef __WXMSW__
#include <wx/msw/wrapwin.h>
#endif

#include <nlohmann/json.hpp>

#include <api/workspace/workspace_types.pb.h>
#include <mdw_runtime/mdw_backend_server.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>

namespace
{
constexpr unsigned MANIFEST_VERSION = 1;


/// A whole number from 0 to UINT_MAX, written as JSON integer or float
std::optional<unsigned> versionPart( const nlohmann::json& aValue )
{
    if( !aValue.is_number() )
        return std::nullopt;

    const double value = aValue.get<double>();

    if( value < 0 || value > std::numeric_limits<unsigned>::max() || std::floor( value ) != value )
        return std::nullopt;

    return static_cast<unsigned>( value );
}


bool isProgram( const wxString& aPath )
{
    const wxFileName file( aPath );

#ifdef __WXMSW__
    DWORD type = 0;

    // CreateProcessW starts only a 32 or 64-bit image, never a file by its association
    return file.FileExists() && GetBinaryTypeW( aPath.wc_str(), &type )
           && ( type == SCS_32BIT_BINARY || type == SCS_64BIT_BINARY );
#else
    return file.FileExists() && file.IsFileExecutable();
#endif
}


/// The folders PATH lists, with a Windows entry's quotes removed and its quoted separators kept
std::vector<wxString> pathEntries()
{
    wxString path;
    wxGetEnv( wxS( "PATH" ), &path );

    std::vector<wxString> entries( 1 );
    bool                  quoted = false;

    for( wxUniChar c : path )
    {
#ifdef __WXMSW__
        if( c == '"' )
        {
            quoted = !quoted;
            continue;
        }
#endif

        if( c == wxPATH_SEP[0] && !quoted )
            entries.emplace_back();
        else
            entries.back() += c;
    }

    return entries;
}


/// True when aRoot holds a manifest this version reads; otherwise aReason says why not
bool parseManifest( const nlohmann::json& aRoot, const wxString& aDir, MDW_BACKEND_MANIFEST& aManifest,
                    wxString& aReason )
{
    auto fail = [&]( const wxString& aWhy )
    {
        aReason = aWhy;
        return false;
    };

    const nlohmann::json none;
    const nlohmann::json version = aRoot.value( "manifest_version", none );

    if( versionPart( version ) != MANIFEST_VERSION )
    {
        return fail( wxString::Format( wxS( "manifest_version %s, this version reads %u" ),
                                       wxString::FromUTF8( version.dump() ), MANIFEST_VERSION ) );
    }

    const nlohmann::json protocol = aRoot.value( "protocol", none );

    if( versionPart( protocol.value( "major", none ) ) != MDW_PROTOCOL_VERSION_MAJOR )
    {
        return fail( wxString::Format( wxS( "protocol %s, this version speaks %u.%u" ),
                                       wxString::FromUTF8( protocol.dump() ), MDW_PROTOCOL_VERSION_MAJOR,
                                       MDW_PROTOCOL_VERSION_MINOR ) );
    }

    const std::string    id = aRoot.value( "id", std::string() );
    const nlohmann::json command = aRoot.value( "command", none );

    if( id.empty() )
        return fail( wxS( "no id" ) );

    if( !command.is_array() || command.empty() || command.front().get<std::string>().empty() )
        return fail( wxS( "no command" ) );

    aManifest.backend_id = wxString::FromUTF8( id );
    aManifest.display_name = wxString::FromUTF8( aRoot.value( "name", std::string() ) );

    for( const nlohmann::json& arg : command )
        aManifest.command.push_back( wxString::FromUTF8( arg.get<std::string>() ) );

    const wxString program = MdwResolveProgram( aManifest.command.front(), aDir, PATHS::GetExecutableDir(), aReason );

    if( program.IsEmpty() )
        return false;

    aManifest.command.front() = program;
    aManifest.working_dir = aDir;

    for( const nlohmann::json& hint : aRoot.value( "capability_hints", nlohmann::json::array() ) )
    {
        kiapi::workspace::CapabilityGroup group = kiapi::workspace::CG_UNKNOWN;

        // A group a newer protocol added is skipped like an unknown key
        if( kiapi::workspace::CapabilityGroup_Parse( "CG_" + hint.get<std::string>(), &group )
            && group != kiapi::workspace::CG_UNKNOWN )
        {
            aManifest.capability_hints.insert( MdwFromProto( group ) );
        }
    }

    // value() throws on a key of the wrong type, which reports the manifest
    const nlohmann::json authFields =
            aRoot.value( "auth", nlohmann::json::object() ).value( "fields", nlohmann::json::array() );

    for( const nlohmann::json& entry : authFields )
    {
        const std::string fieldId = entry.value( "id", std::string() );
        const std::string kindName = entry.value( "kind", std::string() );

        if( fieldId.empty() || kindName.empty() )
            return fail( wxS( "auth field without an id and a kind" ) );

        kiapi::workspace::AuthFieldKind kind = kiapi::workspace::AFK_UNKNOWN;

        // A kind a newer protocol added stays UNKNOWN, and is skipped like an unknown key
        kiapi::workspace::AuthFieldKind_Parse( "AFK_" + kindName, &kind );

        if( kind != kiapi::workspace::AFK_UNKNOWN )
            aManifest.auth_fields.push_back( { wxString::FromUTF8( fieldId ), wxEmptyString, MdwFromProto( kind ) } );
    }

    if( !aRoot.contains( "binding" ) )
        return true;

    const nlohmann::json& binding = aRoot["binding"];
    const std::string     kind = binding.value( "kind", std::string() );

    if( kind == "local_repository" )
    {
        aManifest.binding_source = MDW_BINDING_SOURCE::LOCAL_REPOSITORY;
    }
    else if( kind != "fields" )
    {
        return fail( wxString::Format( wxS( "binding kind '%s'" ), wxString::FromUTF8( kind ) ) );
    }

    aManifest.binding_search = binding.value( "search", false );
    aManifest.binding_target_param = wxString::FromUTF8( binding.value( "target_param", std::string() ) );
    aManifest.per_project_login = binding.value( "per_project_login", false );
    aManifest.items_are_relative_paths = binding.value( "items_are_relative_paths", false );

    const std::string scheme = binding.value( "server_scheme", std::string() );
    const bool        isScheme = !scheme.empty() && scheme.front() >= 'a' && scheme.front() <= 'z'
                          && scheme.find_first_not_of( "abcdefghijklmnopqrstuvwxyz0123456789+.-" ) == std::string::npos;

    // It replaces a locator's scheme, so anything else would garble the server's address
    if( binding.contains( "server_scheme" ) && !isScheme )
        return fail( wxString::Format( wxS( "binding server_scheme '%s'" ), wxString::FromUTF8( scheme ) ) );

    aManifest.server_scheme = wxString::FromUTF8( scheme );

    std::vector<MDW_BINDING_FIELD> fields;

    for( const nlohmann::json& entry : binding.value( "fields", nlohmann::json::array() ) )
    {
        std::string fieldId = entry.is_object() ? entry.value( "id", std::string() ) : std::string();

        // A field with no binding member cannot be stored
        if( fieldId != "workspace_id" && fieldId != "binding" )
            return fail( wxString::Format( wxS( "binding field id '%s'" ), wxString::FromUTF8( fieldId ) ) );

        fields.push_back( { wxString::FromUTF8( fieldId ), wxString::FromUTF8( entry.value( "label", std::string() ) ),
                            wxString::FromUTF8( entry.value( "hint", std::string() ) ) } );
    }

    aManifest.binding_fields = std::move( fields );
    return true;
}


/// True when aFile names a backend this version can launch; otherwise aReason says why not
bool readManifest( const wxString& aFile, MDW_BACKEND_MANIFEST& aManifest, wxString& aReason )
{
    wxFileName file( aFile );

    // The backend starts in the manifest's folder, so a relative one would be read twice
    file.MakeAbsolute();

    std::ifstream stream( file.GetFullPath().fn_str() );

    // A stream that did not open fails to parse
    try
    {
        if( !parseManifest( nlohmann::json::parse( stream ), file.GetPath(), aManifest, aReason ) )
            return false;
    }
    catch( const nlohmann::json::exception& e )
    {
        aReason = wxString::FromUTF8( e.what() );
        return false;
    }

    // A backend offered without its executable would only fail at launch
    if( !isProgram( aManifest.command.front() ) )
    {
        aReason = wxString::Format( wxS( "names no runnable program at %s" ), aManifest.command.front() );
        return false;
    }

    return true;
}


/// The names in aDir matching aSpec and aFlags, sorted so an id clash has a stable winner
std::vector<wxString> sortedNames( wxDir& aDir, const wxString& aSpec, int aFlags )
{
    std::vector<wxString> names;
    wxString              name;

    for( bool more = aDir.GetFirst( &name, aSpec, aFlags ); more; more = aDir.GetNext( &name ) )
        names.push_back( name );

    std::sort( names.begin(), names.end() );
    return names;
}


/// The folder PCM extracts plugin packages into, one subfolder per package
wxString pcmPluginsPath()
{
    const ENV_VAR_MAP& env = Pgm().GetLocalEnvVariables();
    wxString           path = PATHS::GetDefault3rdPartyPath();

    if( std::optional<wxString> v = ENV_VAR::GetVersionedEnvVarValue( env, wxT( "3RD_PARTY" ) ) )
        path = ExpandEnvVarSubstitutions( *v, nullptr );

    return wxFileName( path, wxT( "plugins" ) ).GetFullPath();
}
} // namespace


bool MdwIsAbsolutePath( const wxString& aPath )
{
#ifdef _WIN32
    // A UNC or \\?\ path, which some standard libraries read without a root name
    auto separator = []( wxUniChar c )
    {
        return c == '\\' || c == '/';
    };

    if( aPath.length() >= 2 && separator( aPath[0] ) && separator( aPath[1] ) )
        return true;
#endif

    return ToFsPath( aPath ).is_absolute();
}


wxString MdwResolveProgram( const wxString& aProgram, const wxString& aManifestDir, const wxString& aKiCadDir,
                            wxString& aReason )
{
    std::filesystem::path program = ToFsPath( aProgram );

#ifdef _WIN32
    if( !program.has_extension() )
        program += ".exe";
#endif

    if( MdwIsAbsolutePath( aProgram ) )
        return FromFsPath( program );

    if( program.has_root_name() || program.has_root_directory() )
    {
        aReason = wxString::Format( wxS( "program %s needs the current folder to complete it" ), aProgram );
        return wxEmptyString;
    }

    const std::filesystem::path manifestDir = ToFsPath( aManifestDir );

    if( program.has_parent_path() )
        return FromFsPath( manifestDir / program );

    std::vector<wxString> dirs = pathEntries();
    dirs.insert( dirs.begin(), { aManifestDir, aKiCadDir } );

    // A folder not absolute as written would be read from the current folder
    for( const wxString& dir : dirs )
    {
        const std::filesystem::path candidate = ToFsPath( dir ) / program;

        if( MdwIsAbsolutePath( dir ) && isProgram( FromFsPath( candidate ) ) )
            return FromFsPath( candidate );
    }

    return FromFsPath( manifestDir / program );
}


MDW_BACKEND_REGISTRY::MDW_BACKEND_REGISTRY()
{
}


void MDW_BACKEND_REGISTRY::Discover()
{
    std::vector<wxString> dirs;

    // A build tree runs the backends it built, before any installed ones
    if( PATHS::RunningFromBuildDir() )
        dirs.push_back( PATHS::GetStockDataPath() + wxT( "/plugins/mdw" ) );

    dirs.push_back( PATHS::GetStockPluginsPath() + wxT( "/mdw" ) );

    // Backends ship in-tree or as PCM packages, and a stock backend wins an id clash with a package
    dirs.push_back( pcmPluginsPath() );

    Discover( dirs );
}


void MDW_BACKEND_REGISTRY::Discover( const std::vector<wxString>& aDirs )
{
    m_manifests.clear();

    for( const wxString& dir : aDirs )
        scanDirectory( dir, true );
}


const MDW_BACKEND_MANIFEST* MDW_BACKEND_REGISTRY::Find( const wxString& aBackendId ) const
{
    for( const MDW_BACKEND_MANIFEST& manifest : m_manifests )
    {
        if( manifest.backend_id == aBackendId )
            return &manifest;
    }

    return nullptr;
}


void MDW_BACKEND_REGISTRY::scanDirectory( const wxString& aDir, bool aWithFolders )
{
    if( !wxDir::Exists( aDir ) )
    {
        wxLogTrace( traceMdw, wxT( "MDW registry skipping missing directory %s" ), aDir );
        return;
    }

    wxDir dir( aDir );

    if( !dir.IsOpened() )
    {
        wxLogTrace( traceMdw, wxT( "MDW registry cannot open directory %s" ), aDir );
        return;
    }

    for( const wxString& filename : sortedNames( dir, wxT( "*.kicad-mdw.json" ), wxDIR_FILES ) )
    {
        wxFileName           manifestFile( aDir, filename );
        MDW_BACKEND_MANIFEST manifest;
        wxString             reason;

        if( !readManifest( manifestFile.GetFullPath(), manifest, reason ) )
        {
            wxLogTrace( traceMdw, wxT( "MDW manifest %s not offered: %s" ), manifestFile.GetFullPath(), reason );
            continue;
        }

        // Earlier directories win an id clash
        if( const MDW_BACKEND_MANIFEST* winner = Find( manifest.backend_id ) )
        {
            wxLogTrace( traceMdw, wxT( "MDW manifest %s shadowed by %s" ), manifestFile.GetFullPath(),
                        winner->working_dir );
            continue;
        }

        m_manifests.push_back( std::move( manifest ) );
    }

    if( !aWithFolders )
        return;

    // A backend dropped in as a folder keeps its manifest beside its executable
    for( const wxString& folder : sortedNames( dir, wxEmptyString, wxDIR_DIRS ) )
        scanDirectory( wxFileName( aDir, folder ).GetFullPath(), false );
}
