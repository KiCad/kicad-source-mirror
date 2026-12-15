/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2020 Jon Evans <jon@craftyjon.com>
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

#include "settings/json_settings.h"
#include <regex>
#include <set>
#include <wx/debug.h>
#include <wx/dir.h>
#include <wx/filename.h>
#include <wx/stdpaths.h>
#include <wx/utils.h>

#include <build_version.h>
#include <confirm.h>
#include <gestfich.h>
#include <kiplatform/environment.h>
#include <kiplatform/io.h>
#include <kiway.h>
#include <mail_type.h>
#include <lockfile.h>
#include <macros.h>
#include <pgm_base.h>
#include <paths.h>
#include <picosha2.h>

#include <algorithm>
#include <project.h>
#include <project/project_archiver.h>
#include <project/project_file.h>
#include <project/project_local_settings.h>
#include <reporter.h>
#include <settings/color_settings.h>
#include <settings/common_settings.h>
#include <settings/json_settings_internals.h>
#include <settings/settings_manager.h>
#include <text_eval/text_eval_vcs.h>
#include <wildcards_and_files_ext.h>
#include <env_vars.h>
#include <common.h>
#include <libraries/library_manager.h>


SETTINGS_MANAGER::SETTINGS_MANAGER() :
        m_kiway( nullptr ),
        m_common_settings( nullptr ),
        m_migrateLibraryTables( true )
{
    wxFileName path( PATHS::GetUserSettingsPath(), wxS( "" ) );
    wxLogTrace( traceSettings, wxT( "Using settings path %s" ), path.GetFullPath() );

    if( !path.DirExists() )
    {
        wxLogTrace( traceSettings, wxT( "Path didn't exist; creating it" ) );
        path.Mkdir( wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );
    }

    if( !SettingsDirectoryValid() )
    {
        // This will be picked up by the first-run wizard later in application start,
        // but we allow it for now because many things rely on being able to access the
        // settings manager.  For now, default settings in memory will be used.
        wxLogTrace( traceSettings, wxT( "Note: no valid settings directory on disk" ) );
    }

    m_ok = true;

    // create the common settings shared by all applications.  Not loaded immediately
    m_common_settings = RegisterSettings( new COMMON_SETTINGS, false );

    // Create the built-in color settings
    // Here to allow the Python API to access the built-in colors
    registerBuiltinColorSettings();
}


SETTINGS_MANAGER::~SETTINGS_MANAGER()
{
    // The projects go away without passing through UnloadProject, which is what would drop this.
    TEXT_EVAL_VCS::SetContextPath( wxString() );

    for( std::unique_ptr<PROJECT>& project : m_projects_list )
        project.reset();

    m_projects.clear();

    for( std::unique_ptr<JSON_SETTINGS>& settings : m_settings )
        settings.reset();

    m_settings.clear();

    m_color_settings.clear();
}


void SETTINGS_MANAGER::ResetToDefaults()
{
    for( std::unique_ptr<JSON_SETTINGS>& settings : m_settings )
    {
        if( settings->GetLocation() == SETTINGS_LOC::USER || settings->GetLocation() == SETTINGS_LOC::COLORS )
        {
            std::map<std::string, nlohmann::json> fileHistories = settings->GetFileHistories();

            settings->Internals()->clear();
            settings->Load();   // load from nothing (ie: load defaults)

            for( const auto& [path, history] : fileHistories )
                settings->Set( path, history );

            settings->SaveToFile( GetPathForSettingsFile( settings.get() ) );
        }
    }
}


void SETTINGS_MANAGER::ClearFileHistory()
{
    for( std::unique_ptr<JSON_SETTINGS>& settings : m_settings )
    {
        if( settings->GetLocation() == SETTINGS_LOC::USER )
        {
            for( const auto& [path, history] : settings->GetFileHistories() )
                settings->Set( path, nlohmann::json::array() );

            settings->SaveToFile( GetPathForSettingsFile( settings.get() ) );
        }
    }
}


JSON_SETTINGS* SETTINGS_MANAGER::registerSettings( JSON_SETTINGS* aSettings, bool aLoadNow )
{
    std::unique_ptr<JSON_SETTINGS> ptr( aSettings );

    ptr->SetManager( this );

    wxLogTrace( traceSettings, wxT( "Registered new settings object <%s>" ),
                ptr->GetFullFilename() );

    if( aLoadNow )
        ptr->LoadFromFile( GetPathForSettingsFile( ptr.get() ) );

    m_settings.push_back( std::move( ptr ) );
    return m_settings.back().get();
}


// Color settings writes are owned by SaveColorSettings and project file writes by SaveProject or
// UnloadProject, so the manager must never write either on its own.  Project local settings stay
// eligible; they carry view state that should persist even when the project is not saved.
static bool managerMayAutoSave( JSON_SETTINGS* aSettings )
{
    return !dynamic_cast<COLOR_SETTINGS*>( aSettings ) && !dynamic_cast<PROJECT_FILE*>( aSettings );
}


// Load() can run late in the application lifecycle, so pending in-memory edits are flushed first
// or the stale on-disk copy would clobber them.  Objects that have never been synchronized with
// their file are never flushed; for those a store mismatch only means the object has not been
// populated yet, and writing it out would replace the file with construction state.
static void reloadFromFile( JSON_SETTINGS* aSettings, const wxString& aPath )
{
    if( aSettings->IsFileSynced() && managerMayAutoSave( aSettings ) )
        aSettings->SaveToFile( aPath );

    aSettings->LoadFromFile( aPath );
}


void SETTINGS_MANAGER::Load()
{
    std::vector<JSON_SETTINGS*> toLoad;

    // Cache a copy of raw pointers; m_settings may be modified during the load loop
    std::transform( m_settings.begin(), m_settings.end(), std::back_inserter( toLoad ),
                    []( std::unique_ptr<JSON_SETTINGS>& aSettings )
                    {
                        return aSettings.get();
                    } );

    for( JSON_SETTINGS* settings : toLoad )
        reloadFromFile( settings, GetPathForSettingsFile( settings ) );
}


void SETTINGS_MANAGER::Load( JSON_SETTINGS* aSettings )
{
    auto it = std::find_if( m_settings.begin(), m_settings.end(),
                            [&aSettings]( const std::unique_ptr<JSON_SETTINGS>& aPtr )
                            {
                                return aPtr.get() == aSettings;
                            } );

    if( it != m_settings.end() )
        reloadFromFile( it->get(), GetPathForSettingsFile( it->get() ) );
}


void SETTINGS_MANAGER::Save()
{
    for( auto&& settings : m_settings )
    {
        if( !managerMayAutoSave( settings.get() ) )
            continue;

        settings->SaveToFile( GetPathForSettingsFile( settings.get() ) );
    }
}


void SETTINGS_MANAGER::Save( JSON_SETTINGS* aSettings )
{
    auto it = std::find_if( m_settings.begin(), m_settings.end(),
                            [&aSettings]( const std::unique_ptr<JSON_SETTINGS>& aPtr )
                            {
                                return aPtr.get() == aSettings;
                            } );

    if( it != m_settings.end() )
    {
        wxLogTrace( traceSettings, wxT( "Saving %s" ), ( *it )->GetFullFilename() );
        ( *it )->SaveToFile( GetPathForSettingsFile( it->get() ) );
    }
}


void SETTINGS_MANAGER::FlushAndRelease( JSON_SETTINGS* aSettings, bool aSave )
{
    auto it = std::find_if( m_settings.begin(), m_settings.end(),
                            [&aSettings]( const std::unique_ptr<JSON_SETTINGS>& aPtr )
                            {
                                return aPtr.get() == aSettings;
                            } );

    if( it != m_settings.end() )
    {
        wxLogTrace( traceSettings, wxT( "Flush and release %s" ), ( *it )->GetFullFilename() );

        if( aSave )
            ( *it )->SaveToFile( GetPathForSettingsFile( it->get() ) );

        JSON_SETTINGS* tmp = it->get(); // We use a temporary to suppress a Clang warning
        size_t         typeHash = typeid( *tmp ).hash_code();

        // Releasing the common settings would otherwise leave the cached pointer dangling
        if( tmp == m_common_settings )
            m_common_settings = nullptr;

        if( m_app_settings_cache.count( typeHash ) )
            m_app_settings_cache.erase( typeHash );

        m_settings.erase( it );
    }
}


COLOR_SETTINGS* SETTINGS_MANAGER::GetColorSettings( const wxString& aName, bool* aFound )
{
    if( aFound )
        *aFound = true;

    // Find settings the fast way
    if( m_color_settings.count( aName ) )
        return m_color_settings.at( aName );

    // Maybe it's the display name (cli is one method of invoke)
    auto it = std::find_if( m_color_settings.begin(), m_color_settings.end(),
                            [&aName]( const std::pair<wxString, COLOR_SETTINGS*>& p )
                            {
                                return p.second->GetName().Lower() == aName.Lower();
                            } );

    if( it != m_color_settings.end() )
    {
        return it->second;
    }

    // Serve repeat misses from memory since redraws look the theme up per layer
    if( m_knownMissingColorThemes.count( aName ) )
    {
        if( aFound )
            *aFound = false;

        return m_missingColorSettings.at( aName ).get();
    }

    // No match? See if we can load it
    if( !aName.empty() )
    {
        COLOR_SETTINGS* ret = loadColorSettingsByName( aName );

        if( !ret )
        {
            if( aFound )
                *aFound = false;

            // Create only the user theme on demand so a missing name never joins the theme list
            // Others get a private copy so in-session color tweaks cannot reach the shared built-in
            if( aName != DEFAULT_THEME )
            {
                auto missing = m_missingColorSettings.find( aName );

                if( missing == m_missingColorSettings.end() )
                {
                    auto fallback = std::make_unique<COLOR_SETTINGS>(
                            *m_color_settings.at( COLOR_SETTINGS::COLOR_BUILTIN_DEFAULT ) );
                    fallback->SetReadOnly( true );
                    missing = m_missingColorSettings.emplace( aName, std::move( fallback ) ).first;
                }

                m_knownMissingColorThemes.insert( aName );
                return missing->second.get();
            }

            ret = registerColorSettings( aName );
            *ret = *m_color_settings.at( COLOR_SETTINGS::COLOR_BUILTIN_DEFAULT );
            ret->SetFilename( DEFAULT_THEME );
            ret->SetReadOnly( false );
        }

        return ret;
    }

    if( aFound )
        *aFound = false;

    // This had better work
    return m_color_settings.at( COLOR_SETTINGS::COLOR_BUILTIN_DEFAULT );
}


std::vector<COLOR_SETTINGS*> SETTINGS_MANAGER::GetColorSettingsList()
{
    std::vector<COLOR_SETTINGS*> ret;

    for( const std::pair<const wxString, COLOR_SETTINGS*>& entry : m_color_settings )
        ret.push_back( entry.second );

    std::sort( ret.begin(), ret.end(), []( COLOR_SETTINGS* a, COLOR_SETTINGS* b )
                                       { return a->GetName() < b->GetName(); } );

    return ret;
}


COLOR_SETTINGS* SETTINGS_MANAGER::loadColorSettingsByName( const wxString& aName )
{
    wxLogTrace( traceSettings, wxT( "Attempting to load color theme %s" ), aName );

    wxFileName fn( GetColorSettingsPath(), aName, wxS( "json" ) );

    if( !fn.IsOk() || !fn.Exists() )
    {
        wxLogTrace( traceSettings, wxT( "Theme file %s.json not found, falling back to user" ),
                    aName );
        return nullptr;
    }

    COLOR_SETTINGS* settings = RegisterSettings( new COLOR_SETTINGS( aName ) );

    if( settings->GetFilename() != aName.ToStdString() )
    {
        wxLogTrace( traceSettings, wxT( "Warning: stored filename is actually %s, " ),
                    settings->GetFilename() );
    }

    m_color_settings[aName] = settings;

    return settings;
}


class JSON_DIR_TRAVERSER : public wxDirTraverser
{
private:
    std::function<void( const wxFileName& )> m_action;

public:
    explicit JSON_DIR_TRAVERSER( std::function<void( const wxFileName& )> aAction )
            : m_action( std::move( aAction ) )
    {
    }

    wxDirTraverseResult OnFile( const wxString& aFilePath ) override
    {
        wxFileName file( aFilePath );

        if( file.GetExt() == wxS( "json" ) )
            m_action( file );

        return wxDIR_CONTINUE;
    }

    wxDirTraverseResult OnDir( const wxString& dirPath ) override
    {
        return wxDIR_CONTINUE;
    }
};


COLOR_SETTINGS* SETTINGS_MANAGER::registerColorSettings( const wxString& aName, bool aAbsolutePath, bool aReadOnly )
{
    if( !m_color_settings.count( aName ) )
    {
        COLOR_SETTINGS* colorSettings = new COLOR_SETTINGS( aName, aAbsolutePath );

        // Set before loading, or migration writes the upgraded theme over the read-only original
        colorSettings->SetReadOnly( aReadOnly );
        m_color_settings[aName] = RegisterSettings( colorSettings );
    }

    return m_color_settings.at( aName );
}


COLOR_SETTINGS* SETTINGS_MANAGER::AddNewColorSettings( const wxString& aName )
{
    if( aName.EndsWith( wxT( ".json" ) ) )
        return registerColorSettings( aName.BeforeLast( '.' ) );
    else
        return registerColorSettings( aName );
}


COLOR_SETTINGS* SETTINGS_MANAGER::GetMigratedColorSettings()
{
    if( !m_color_settings.count( "user" ) )
    {
        COLOR_SETTINGS* settings = registerColorSettings( wxT( "user" ) );
        settings->SetName( wxT( "User" ) );
        Save( settings );
    }

    return m_color_settings.at( "user" );
}


void SETTINGS_MANAGER::registerBuiltinColorSettings()
{
    for( COLOR_SETTINGS* settings : COLOR_SETTINGS::CreateBuiltinColorSettings() )
        m_color_settings[settings->GetFilename()] = RegisterSettings( settings, false );
}


void SETTINGS_MANAGER::loadAllColorSettings()
{
    // Create the built-in color settings
    registerBuiltinColorSettings();

    wxFileName third_party_path;
    const ENV_VAR_MAP& env = Pgm().GetLocalEnvVariables();
    auto               it = env.find( ENV_VAR::GetVersionedEnvVarName( wxS( "3RD_PARTY" ) ) );

    if( it != env.end() && !it->second.GetValue().IsEmpty() )
        third_party_path.SetPath( ExpandEnvVarSubstitutions( it->second.GetValue(), nullptr ) );
    else
        third_party_path.SetPath( PATHS::GetDefault3rdPartyPath() );

    third_party_path.AppendDir( wxS( "colors" ) );

    // PCM-managed themes
    wxDir third_party_colors_dir( third_party_path.GetFullPath() );

    // System-installed themes
    wxDir system_colors_dir( PATHS::GetStockDataPath( false ) + "/colors" );

    // User-created themes
    wxDir colors_dir( GetColorSettingsPath() );

    // Search for and load any other settings
    JSON_DIR_TRAVERSER loader( [&]( const wxFileName& aFilename )
                               {
                                   registerColorSettings( aFilename.GetName() );
                               } );

    JSON_DIR_TRAVERSER readOnlyLoader(
            [&]( const wxFileName& aFilename )
            {
                registerColorSettings( aFilename.GetFullPath(), true, true );
            } );

    if( system_colors_dir.IsOpened() )
        system_colors_dir.Traverse( readOnlyLoader );

    if( third_party_colors_dir.IsOpened() )
       third_party_colors_dir.Traverse( readOnlyLoader );

    if( colors_dir.IsOpened() )
        colors_dir.Traverse( loader );

    // A user theme file can carry the same display name as a built-in theme (for example a
    // user.json left over from an older version still named "KiCad Default"), which makes two
    // identically-named entries appear in every theme selector. Built-ins own their names, so
    // disambiguate any colliding user theme by appending its filename.
    std::set<wxString> builtinNames;

    for( const wxString& builtin : { COLOR_SETTINGS::COLOR_BUILTIN_DEFAULT,
                                     COLOR_SETTINGS::COLOR_BUILTIN_CLASSIC } )
    {
        if( m_color_settings.count( builtin ) )
            builtinNames.insert( m_color_settings.at( builtin )->GetName() );
    }

    for( const std::pair<const wxString, COLOR_SETTINGS*>& entry : m_color_settings )
    {
        COLOR_SETTINGS* settings = entry.second;

        if( entry.first != COLOR_SETTINGS::COLOR_BUILTIN_DEFAULT
            && entry.first != COLOR_SETTINGS::COLOR_BUILTIN_CLASSIC
            && builtinNames.count( settings->GetName() ) )
        {
            // Absolute-path themes store a full path as their filename, so reduce it to a basename.
            settings->SetName( wxString::Format( wxS( "%s (%s)" ), settings->GetName(),
                                                 wxFileName( settings->GetFilename() ).GetName() ) );
        }
    }
}


void SETTINGS_MANAGER::ReloadColorSettings()
{
    m_color_settings.clear();
    loadAllColorSettings();

    // Missing themes may exist now, so probe them again
    m_knownMissingColorThemes.clear();

    // Frames keep pointers to the copies, so refresh them in place
    for( auto& entry : m_missingColorSettings )
        *entry.second = *m_color_settings.at( COLOR_SETTINGS::COLOR_BUILTIN_DEFAULT );
}


void SETTINGS_MANAGER::SaveColorSettings( COLOR_SETTINGS* aSettings, const std::string& aNamespace )
{
    // The passed settings should already be managed
    wxASSERT( std::find_if( m_color_settings.begin(), m_color_settings.end(),
                            [aSettings] ( const std::pair<wxString, COLOR_SETTINGS*>& el )
                            {
                                return el.second->GetFilename() == aSettings->GetFilename();
                            }
                            ) != m_color_settings.end() );

    if( aSettings->IsReadOnly() )
        return;

    if( !aSettings->Store() )
    {
        wxLogTrace( traceSettings, wxT( "Color scheme %s not modified; skipping save" ),
                    aNamespace );
        return;
    }

    wxASSERT( aSettings->Contains( aNamespace ) );

    wxLogTrace( traceSettings, wxT( "Saving color scheme %s, preserving %s" ),
                aSettings->GetFilename(),
                aNamespace );

    std::optional<nlohmann::json> backup = aSettings->GetJson( aNamespace );
    wxString path = GetColorSettingsPath();

    aSettings->LoadFromFile( path );

    if( backup )
        ( *aSettings->Internals() )[aNamespace].update( *backup );

    aSettings->Load();

    aSettings->SaveToFile( path, true );
}


wxString SETTINGS_MANAGER::GetPathForSettingsFile( JSON_SETTINGS* aSettings )
{
    wxCHECK( aSettings, wxEmptyString );

    switch( aSettings->GetLocation() )
    {
    case SETTINGS_LOC::USER:
        return PATHS::GetUserSettingsPath();

    case SETTINGS_LOC::PROJECT:
        // Prj() is the active project, which during a switch may not own aSettings.
        if( const PROJECT* owner = aSettings->GetOwningProject() )
            return owner->GetProjectPath();

        // TODO: MDI support
        return Prj().GetProjectPath();

    case SETTINGS_LOC::COLORS:
        return GetColorSettingsPath();

    case SETTINGS_LOC::TOOLBARS:
        return GetToolbarSettingsPath();

    case SETTINGS_LOC::NONE:
        return "";

    default:
        wxASSERT_MSG( false, wxT( "Unknown settings location!" ) );
    }

    return "";
}


class MIGRATION_TRAVERSER : public wxDirTraverser
{
private:
    wxString m_src;
    wxString m_dest;
    wxString m_errors;
    bool     m_migrateTables;

public:
    MIGRATION_TRAVERSER( const wxString& aSrcDir, const wxString& aDestDir, bool aMigrateTables ) :
            m_src( aSrcDir ),
            m_dest( aDestDir ),
            m_migrateTables( aMigrateTables )
    {
    }

    wxString GetErrors() { return m_errors; }

    wxDirTraverseResult OnFile( const wxString& aSrcFilePath ) override
    {
        wxFileName file( aSrcFilePath );

        if( !m_migrateTables && ( file.GetName() == FILEEXT::SymbolLibraryTableFileName ||
                                  file.GetName() == FILEEXT::FootprintLibraryTableFileName ) )
        {
            return wxDIR_CONTINUE;
        }

        // Skip migrating PCM installed packages as packages themselves are not moved
        if( file.GetFullName() == wxT( "installed_packages.json" ) )
            return wxDIR_CONTINUE;

        // Don't migrate hotkeys config files; we don't have a reasonable migration handler for them
        // and so there is no way to resolve conflicts at the moment
        if( file.GetExt() == wxT( "hotkeys" ) )
            return wxDIR_CONTINUE;

        wxString path = file.GetPath();

        path.Replace( m_src, m_dest, false );
        file.SetPath( path );

        wxLogTrace( traceSettings, wxT( "Copying %s to %s" ), aSrcFilePath, file.GetFullPath() );

        // For now, just copy everything
        KiCopyFile( aSrcFilePath, file.GetFullPath(), m_errors );

        return wxDIR_CONTINUE;
    }

    wxDirTraverseResult OnDir( const wxString& dirPath ) override
    {
        wxFileName dir( dirPath );

        // Whitelist of directories to migrate
        if( dir.GetName() == wxS( "colors" ) ||
            dir.GetName() == wxS( "3d" ) )
        {

            wxString path = dir.GetPath();

            path.Replace( m_src, m_dest, false );
            dir.SetPath( path );

            if( !wxDirExists( dir.GetPath() ) )
                wxMkdir( dir.GetPath() );

            return wxDIR_CONTINUE;
        }
        else
        {
            return wxDIR_IGNORE;
        }
    }
};


bool SETTINGS_MANAGER::SettingsDirectoryValid() const
{
    wxFileName path( PATHS::GetUserSettingsPath(), wxS( "" ) );

    if( path.DirExists() )
    {
        wxFileName common = path;
        common.SetName( wxS( "kicad_common" ) );
        common.SetExt( wxS( "json" ) );

        if( common.Exists() )
        {
            wxLogTrace( traceSettings, wxT( "Path exists and has a kicad_common, continuing!" ) );
            return true;
        }
    }

    return false;
}


bool SETTINGS_MANAGER::MigrateFromPreviousVersion( const wxString& aSourcePath )
{
    wxFileName path( PATHS::GetUserSettingsPath(), wxS( "" ) );

    if( aSourcePath.IsEmpty() )
        return false;

    wxLogTrace( traceSettings, wxT( "Migrating from path %s" ), aSourcePath );

    // TODO(JE) library tables - move library table migration out of here probably
    MIGRATION_TRAVERSER traverser( aSourcePath, path.GetFullPath(), m_migrateLibraryTables );
    wxDir source_dir( aSourcePath );

    source_dir.Traverse( traverser );

    if( !traverser.GetErrors().empty() )
        DisplayErrorMessage( nullptr, traverser.GetErrors() );

    // Remove any library configuration if we didn't choose to import
    if( !m_migrateLibraryTables )
    {
        COMMON_SETTINGS common;
        wxString        commonPath = GetPathForSettingsFile( &common );
        common.LoadFromFile( commonPath );

        const std::vector<wxString> libKeys = {
            wxT( "KICAD6_SYMBOL_DIR" ),
            wxT( "KICAD6_3DMODEL_DIR" ),
            wxT( "KICAD6_FOOTPRINT_DIR" ),
            wxT( "KICAD6_TEMPLATE_DIR" ), // Stores the default library table to be copied
            wxT( "KICAD7_SYMBOL_DIR" ),
            wxT( "KICAD7_3DMODEL_DIR" ),
            wxT( "KICAD7_FOOTPRINT_DIR" ),
            wxT( "KICAD7_TEMPLATE_DIR" ),
            wxT( "KICAD8_SYMBOL_DIR" ),
            wxT( "KICAD8_3DMODEL_DIR" ),
            wxT( "KICAD8_FOOTPRINT_DIR" ),
            wxT( "KICAD8_TEMPLATE_DIR" ),

            // Deprecated keys
            wxT( "KICAD_PTEMPLATES" ),
            wxT( "KISYS3DMOD" ),
            wxT( "KISYSMOD" ),
            wxT( "KICAD_SYMBOL_DIR" ),
        };

        for( const wxString& key : libKeys )
            common.m_Env.vars.erase( key );

        common.SaveToFile( commonPath );
    }

    return true;
}


bool SETTINGS_MANAGER::GetPreviousVersionPaths( std::vector<wxString>* aPaths )
{
    wxCHECK( aPaths, false );

    aPaths->clear();

    wxDir dir;
    std::vector<wxFileName> base_paths;

    base_paths.emplace_back( wxFileName( PATHS::CalculateUserSettingsPath( false ), wxS( "" ) ) );

    // If the env override is set, also check the default paths
    if( wxGetEnv( wxT( "KICAD_CONFIG_HOME" ), nullptr ) )
        base_paths.emplace_back( wxFileName( PATHS::CalculateUserSettingsPath( false, false ),
                                             wxS( "" ) ) );

#ifdef __WXGTK__
    // When running inside FlatPak, KIPLATFORM::ENV::GetUserConfigPath() will return a sandboxed
    // path.  In case the user wants to move from non-FlatPak KiCad to FlatPak KiCad, let's add our
    // best guess as to the non-FlatPak config path.  Unfortunately FlatPak also hides the host
    // XDG_CONFIG_HOME, so if the user customizes their config path, they will have to browse
    // for it.
    {
        wxFileName wxGtkPath;
        wxGtkPath.AssignDir( wxS( "~/.config/kicad" ) );
        wxGtkPath.MakeAbsolute();
        base_paths.emplace_back( wxGtkPath );

        // We also want to pick up regular flatpak if we are nightly
        wxGtkPath.AssignDir( wxS( "~/.var/app/org.kicad.KiCad/config/kicad" ) );
        wxGtkPath.MakeAbsolute();
        base_paths.emplace_back( wxGtkPath );
    }
#endif

    wxString subdir;
    std::string mine = GetSettingsVersion();

    auto check_dir =
            [&] ( const wxString& aSubDir )
            {
                // Only older versions are valid for migration
                if( compareVersions( aSubDir.ToStdString(), mine ) <= 0 )
                {
                    wxString sub_path = dir.GetNameWithSep() + aSubDir;

                    if( IsSettingsPathValid( sub_path ) )
                    {
                        aPaths->push_back( sub_path );
                        wxLogTrace( traceSettings, wxT( "GetPreviousVersionName: %s is valid" ), sub_path );
                    }
                }
            };

    std::set<wxString> checkedPaths;

    for( const wxFileName& base_path : base_paths )
    {
        if( checkedPaths.count( base_path.GetFullPath() ) )
            continue;

        checkedPaths.insert( base_path.GetFullPath() );

        if( !dir.Open( base_path.GetFullPath() ) )
        {
            wxLogTrace( traceSettings, wxT( "GetPreviousVersionName: could not open base path %s" ),
                        base_path.GetFullPath() );
            continue;
        }

        wxLogTrace( traceSettings, wxT( "GetPreviousVersionName: checking base path %s" ),
                    base_path.GetFullPath() );

        if( dir.GetFirst( &subdir, wxEmptyString, wxDIR_DIRS ) )
        {
            if( subdir != mine )
                check_dir( subdir );

            while( dir.GetNext( &subdir ) )
            {
                if( subdir != mine )
                    check_dir( subdir );
            }
        }

        // If we didn't find one yet, check for legacy settings without a version directory
        if( IsSettingsPathValid( dir.GetNameWithSep() ) )
        {
            wxLogTrace( traceSettings,
                        wxT( "GetPreviousVersionName: root path %s is valid" ), dir.GetName() );
            aPaths->push_back( dir.GetName() );
        }
    }

    std::erase_if( *aPaths,
                   []( const wxString& aPath ) -> bool
                   {
                       wxFileName fulldir = wxFileName::DirName( aPath );
                       const wxArrayString& dirs = fulldir.GetDirs();

                       if( dirs.empty() || !fulldir.IsDirReadable() )
                           return true;

                       std::string ver = dirs.back().ToStdString();

                       if( !extractVersion( ver ) )
                           return true;

                       return false;
                    } );

    std::sort( aPaths->begin(), aPaths->end(),
               [&]( const wxString& a, const wxString& b ) -> bool
               {
                   wxFileName aPath = wxFileName::DirName( a );
                   wxFileName bPath = wxFileName::DirName( b );

                   const wxArrayString& aDirs = aPath.GetDirs();
                   const wxArrayString& bDirs = bPath.GetDirs();

                   if( aDirs.empty() )
                       return false;

                   if( bDirs.empty() )
                       return true;

                   std::string verA = aDirs.back().ToStdString();
                   std::string verB = bDirs.back().ToStdString();

                   if( !extractVersion( verA ) )
                       return false;

                   if( !extractVersion( verB ) )
                       return true;

                   return compareVersions( verA, verB ) > 0;
               } );

    return aPaths->size() > 0;
}


bool SETTINGS_MANAGER::IsSettingsPathValid( const wxString& aPath )
{
    wxFileName test( aPath, wxS( "kicad_common" ) );

    if( test.Exists() )
        return true;

    test.SetExt( "json" );

    return test.Exists();
}


wxString SETTINGS_MANAGER::GetColorSettingsPath()
{
    wxFileName path;

    path.AssignDir( PATHS::GetUserSettingsPath() );
    path.AppendDir( wxS( "colors" ) );

    if( !path.DirExists() )
    {
        if( !wxMkdir( path.GetPath() ) )
        {
            wxLogTrace( traceSettings,
                        wxT( "GetColorSettingsPath(): Path %s missing and could not be created!" ),
                        path.GetPath() );
        }
    }

    return path.GetPath();
}


wxString SETTINGS_MANAGER::GetToolbarSettingsPath()
{
    wxFileName path;

    path.AssignDir( PATHS::GetUserSettingsPath() );
    path.AppendDir( wxS( "toolbars" ) );

    if( !path.DirExists() )
    {
        if( !wxMkdir( path.GetPath() ) )
        {
            wxLogTrace( traceSettings,
                        wxT( "GetToolbarSettingsPath(): Path %s missing and could not be created!" ),
                        path.GetPath() );
        }
    }

    return path.GetPath();
}


std::string SETTINGS_MANAGER::GetSettingsVersion()
{
    // CMake computes the major.minor string for us.
    return GetMajorMinorVersion().ToStdString();
}


int SETTINGS_MANAGER::compareVersions( const std::string& aFirst, const std::string& aSecond )
{
    int a_maj = 0;
    int a_min = 0;
    int b_maj = 0;
    int b_min = 0;

    if( !extractVersion( aFirst, &a_maj, &a_min ) || !extractVersion( aSecond, &b_maj, &b_min ) )
    {
        wxLogTrace( traceSettings, wxT( "compareSettingsVersions: bad input (%s, %s)" ),
                    aFirst, aSecond );
        return -1;
    }

    if( a_maj < b_maj )
    {
        return -1;
    }
    else if( a_maj > b_maj )
    {
        return 1;
    }
    else
    {
        if( a_min < b_min )
        {
            return -1;
        }
        else if( a_min > b_min )
        {
            return 1;
        }
        else
        {
            return 0;
        }
    }
}


bool SETTINGS_MANAGER::extractVersion( const std::string& aVersionString, int* aMajor, int* aMinor )
{
    std::regex  re_version( "(\\d+)\\.(\\d+)" );
    std::smatch match;

    if( std::regex_match( aVersionString, match, re_version ) )
    {
        try
        {
            int major = std::stoi( match[1].str() );
            int minor = std::stoi( match[2].str() );

            if( aMajor )
                *aMajor = major;

            if( aMinor )
                *aMinor = minor;
        }
        catch( ... )
        {
            return false;
        }

        return true;
    }

    return false;
}


// Every m_projects read and write goes through this so separator or extension variants share one slot
static wxString projectKey( const wxString& aFullPath )
{
    // Normalize path to current project extension. Users may open legacy .pro files,
    // or the OS may hand us a .kicad_sch/.kicad_pcb via file association or drag-and-drop.
    wxFileName path( aFullPath );

    if( path.HasName() && path.GetExt() != FILEEXT::ProjectFileExtension )
        path.SetExt( FILEEXT::ProjectFileExtension );

    return path.GetFullPath();
}


bool SETTINGS_MANAGER::LoadProject( const wxString& aFullPath, bool aSetActive, bool aOverrideLock )
{
    wxString   fullPath = projectKey( aFullPath );
    wxFileName path( fullPath );

    // If already loaded, we are all set.  This might be called more than once over a project's
    // lifetime in case the project is first loaded by the KiCad manager and then Eeschema or
    // Pcbnew try to load it again when they are launched.
    if( m_projects.count( fullPath ) )
        return true;

    // A passive load only inspects the lock rather than taking it
    LOCKFILE lockFile = aSetActive ? LOCKFILE( fullPath ) : LOCKFILE::Inspect( fullPath );

    if( !lockFile.Valid() && aSetActive && aOverrideLock )
        lockFile.OverrideLock();

    if( !lockFile.Valid() )
        wxLogTrace( traceSettings, wxT( "Project %s is locked; opening read-only" ), fullPath );

    const bool switching = aSetActive && !m_projects_list.empty();

    // No MDI yet
    if( switching )
    {
        stopLibraryLoads();

        // The map is ordered by path, so its first entry may be a passive project
        PROJECT* oldProject = m_projects_list.front().get();
        unloadProjectFile( oldProject, false );

        std::erase_if( m_projects,
                       [&]( const std::pair<const wxString, PROJECT*>& aEntry )
                       {
                           return aEntry.second == oldProject;
                       } );

        m_projects_list.erase( m_projects_list.begin() );
    }

    wxLogTrace( traceSettings, wxT( "Load project %s" ), fullPath );

    std::unique_ptr<PROJECT> project = std::make_unique<PROJECT>();
    project->setProjectFullName( fullPath );

    if( aSetActive )
    {
        // until multiple projects are in play, set an environment variable for the
        // the project pointer.
        wxFileName projectPath( fullPath );
        wxSetEnv( PROJECT_VAR_NAME, projectPath.GetPath() );

        // set the cwd but don't impact kicad-cli
        if( wxTheApp && wxTheApp->IsGUI() )
        {
            // The null project has no directory, and the one being replaced may be deleted. At
            // startup there is none, and the launch directory resolves relative command-line paths
            if( !projectPath.GetPath().IsEmpty() )
                wxSetWorkingDirectory( projectPath.GetPath() );
            else if( switching )
                wxSetWorkingDirectory( PATHS::GetUserSettingsPath() );
        }

        // Anchor text_eval VCS lookups to the project directory. The GUI relies on cwd,
        // which is deliberately left untouched for kicad-cli; an explicit context is
        // required so repo-scoped queries resolve correctly from either entry point.
        // Force an absolute path because libgit2 resolves relative paths against the
        // process cwd, which is what we are working around. Clear the context for an
        // empty/null project load so VCS queries fall back to cwd rather than locking
        // onto whatever directory happens to be current.
        if( projectPath.GetPath().IsEmpty() )
        {
            TEXT_EVAL_VCS::SetContextPath( wxString() );
        }
        else
        {
            wxFileName vcsContext( projectPath );
            vcsContext.MakeAbsolute();
            TEXT_EVAL_VCS::SetContextPath( vcsContext.GetPath() );
        }
    }

    bool success = loadProjectFile( *project );

    project->SetReadOnly( !lockFile.Valid() || project->GetProjectFile().IsReadOnly() );

    if( lockFile.Valid() && aSetActive )
        project->SetProjectLock( new LOCKFILE( std::move( lockFile ) ) );

    m_projects[fullPath] = project.get();

    // Prj() is the list front, so passive projects must not take that slot
    if( aSetActive )
        m_projects_list.insert( m_projects_list.begin(), std::move( project ) );
    else
        m_projects_list.push_back( std::move( project ) );

    wxString fn( path.GetName() );

    BOARD_OPACITY_DEFAULTS opacityDefaults;

    if( m_common_settings )
        opacityDefaults = m_common_settings->m_BoardOpacityDefaults;

    PROJECT_LOCAL_SETTINGS* settings = new PROJECT_LOCAL_SETTINGS( m_projects[fullPath], fn, opacityDefaults );

    if( aSetActive )
        settings = RegisterSettings( settings );
    else
        settings->LoadFromFile( path.GetPath() );

    m_projects[fullPath]->setLocalSettings( settings );

    // If not running from SWIG; notify the library manager of the new project
    // TODO(JE) this maybe could be handled through kiway (below) in the future
    if( aSetActive && PgmOrNull() )
        Pgm().GetLibraryManager().ProjectChanged();

    if( aSetActive && m_kiway )
        m_kiway->ProjectChanged();

    // The global libraries survive the switch, and a new project open does not always preload them
    if( switching && PgmOrNull() )
        Pgm().GetLibraryManager().RestartAsyncLoads();

    return success;
}


bool SETTINGS_MANAGER::IsProjectLoaded( PROJECT* aProject ) const
{
    if( !aProject )
        return false;

    return std::any_of( m_projects_list.begin(), m_projects_list.end(),
                        [&]( const std::unique_ptr<PROJECT>& aPtr )
                        {
                            return aPtr.get() == aProject;
                        } );
}


void SETTINGS_MANAGER::stopLibraryLoads()
{
    // Cancel any in-progress library preloads and wait for them to finish before
    // modifying m_projects_list. Background preload threads access Prj() which becomes
    // invalid when the project list is modified.
    if( m_kiway )
    {
        // Joined too, so a stale symbol preload cannot cancel the restart that follows
        if( KIFACE* schFace = m_kiway->KiFACE( KIWAY::FACE_SCH, false ) )
            schFace->CancelPreload( true );

        if( KIFACE* pcbFace = m_kiway->KiFACE( KIWAY::FACE_PCB, false ) )
            pcbFace->CancelPreload( true );
    }

    if( !PgmOrNull() )
        return;

    // Wait after the abort frees the pool threads needed by a queued design block preload
    Pgm().CancelDesignBlockPreload();

    // Abort any async library loads before modifying m_projects_list to prevent race
    // conditions where background threads try to access Prj() while the list is empty.
    Pgm().GetLibraryManager().AbortAsyncLoads( true );
    Pgm().WaitForDesignBlockPreload();
}


bool SETTINGS_MANAGER::UnloadProject( PROJECT* aProject, bool aSave )
{
    if( !aProject || !m_projects.count( aProject->GetProjectFullName() ) )
        return false;

    wxString projectPath = aProject->GetProjectFullName();
    wxLogTrace( traceSettings, wxT( "Unload project %s" ), projectPath );

    PROJECT* toRemove = m_projects.at( projectPath );
    bool     wasActiveProject = m_projects_list.begin()->get() == toRemove;

    if( wasActiveProject )
        stopLibraryLoads();

    // The project stays loaded, so the loads this abort or the preloads cancelled are queued again
    if( !unloadProjectFile( aProject, aSave ) )
    {
        if( wasActiveProject && PgmOrNull() )
            Pgm().GetLibraryManager().RestartAsyncLoads();

        return false;
    }

    auto it = std::find_if( m_projects_list.begin(), m_projects_list.end(),
                            [&]( const std::unique_ptr<PROJECT>& ptr )
                            {
                                return ptr.get() == toRemove;
                            } );

    wxASSERT( it != m_projects_list.end() );
    m_projects_list.erase( it );

    m_projects.erase( projectPath );

    if( wasActiveProject )
    {
        // Immediately reload a null project; this is required until the rest of the application
        // is refactored to not assume that Prj() always works
        if( m_projects_list.empty() )
            LoadProject( "" );

        // Remove the reference in the environment to the previous project
        wxSetEnv( PROJECT_VAR_NAME, wxS( "" ) );

        // Drop the VCS context so lingering text_eval queries don't probe a stale project dir.
        TEXT_EVAL_VCS::SetContextPath( wxString() );

        // On Windows, processes hold a handle to their current working directory, preventing
        // it from being deleted. Reset to the user settings path to release the project
        // directory. This mirrors the wxSetWorkingDirectory call in LoadProject. Elsewhere a
        // deleted project directory would leave every later relative path unresolvable.
        if( wxTheApp && wxTheApp->IsGUI() )
            wxSetWorkingDirectory( PATHS::GetUserSettingsPath() );

        if( m_kiway )
            m_kiway->ProjectChanged();
    }

    return true;
}


PROJECT& SETTINGS_MANAGER::Prj() const
{
    // No MDI yet:  First project in the list is the active project
    if( m_projects_list.empty() )
    {
        wxLogTrace( traceSettings, wxT( "Prj() called with no project loaded" ) );

        static PROJECT s_emptyProject;
        return s_emptyProject;
    }

    return *m_projects_list.begin()->get();
}


void SETTINGS_MANAGER::ReleaseProjectLocks()
{
    for( const std::unique_ptr<PROJECT>& project : m_projects_list )
        project->SetProjectLock( nullptr );
}


bool SETTINGS_MANAGER::IsProjectOpen() const
{
    return !m_projects.empty();
}


bool SETTINGS_MANAGER::IsProjectOpenNotDummy() const
{
    return m_projects.size() > 1 || ( m_projects.size() == 1
                                          && !m_projects.begin()->second->GetProjectFullName().IsEmpty() );
}


void SETTINGS_MANAGER::SyncGlobalFieldNameTemplatesToProjects()
{
    // We don't technically support multiple projects, but hit them all for when we do
    for( const auto& projectFileEntry : m_project_files )
    {
        PROJECT_FILE* projectFile = projectFileEntry.second;

        projectFile->m_TemplateFieldNames.DeleteFieldNameTemplates( TEMPLATES::SCOPE::GLOBAL );

        for( const TEMPLATE_FIELDNAME& fieldName :
             m_common_settings->m_FieldNameTemplates.GetTemplateFieldNames(
                     TEMPLATES::SCOPE::GLOBAL ) )
        {
            projectFile->m_TemplateFieldNames.AddTemplateFieldName(
                    fieldName, TEMPLATES::SCOPE::GLOBAL );
        }
    }
}


PROJECT* SETTINGS_MANAGER::GetProject( const wxString& aFullPath ) const
{
    auto it = m_projects.find( projectKey( aFullPath ) );

    return it != m_projects.end() ? it->second : nullptr;
}


std::vector<wxString> SETTINGS_MANAGER::GetOpenProjects() const
{
    std::vector<wxString> ret;

    for( const std::pair<const wxString, PROJECT*>& pair : m_projects )
    {
        // Don't save empty projects (these are the default project settings)
        if( !pair.first.IsEmpty() )
            ret.emplace_back( pair.first );
    }

    return ret;
}


bool SETTINGS_MANAGER::ProjectFileReplaced( PROJECT& aProject )
{
    bool loaded = aProject.GetProjectFile().LoadFromFile( aProject.GetProjectPath() );

    if( !m_kiway || &aProject != &Prj() )
        return loaded;

    // Editors cache what they resolved from the settings, such as each net's netclass
    for( auto [frame, mail] : { std::pair( FRAME_SCH, MAIL_SCH_PROJECT_SETTINGS_CHANGED ),
                                std::pair( FRAME_PCB_EDITOR, MAIL_PCB_PROJECT_SETTINGS_CHANGED ) } )
    {
        if( m_kiway->Player( frame, false ) )
        {
            std::string payload;
            m_kiway->ExpressMail( frame, mail, payload );
        }
    }

    return loaded;
}


bool SETTINGS_MANAGER::SaveProject( const wxString& aFullPath, PROJECT* aProject )
{
    if( !aProject )
        aProject = &Prj();

    wxString path = aFullPath;

    if( path.empty() )
        path = aProject->GetProjectFullName();

    // TODO: refactor for MDI
    if( aProject->IsReadOnly() )
        return false;

    if( !m_project_files.count( path ) )
        return false;

    PROJECT_FILE* project     = m_project_files.at( path );
    wxString      projectPath = aProject->GetProjectPath();

    // Local settings are best efforts; don't report errors
    aProject->GetLocalSettings().SaveToFile( projectPath );

    // Project file is "real" data; report all save errors
    project->SaveToFile( projectPath );

    if( project->LastSaveFailed() )
        return false;

    aProject->NotifyGitRefresh();
    return true;
}


void SETTINGS_MANAGER::SaveProjectAs( const wxString& aFullPath, PROJECT* aProject )
{
    if( !aProject )
        aProject = &Prj();

    wxString oldName = aProject->GetProjectFullName();
    wxString newName = projectKey( aFullPath );

    if( newName.IsSameAs( oldName ) )
    {
        SaveProject( oldName, aProject );
        return;
    }

    // Changing this will cause UnloadProject to not save over the "old" project when loading below
    aProject->setProjectFullName( newName );

    wxFileName fn( newName );

    PROJECT_FILE* project = m_project_files.at( oldName );

    // Ensure read-only flags are copied; this allows doing a "Save As" on a standalone board/sch
    // without creating project files if the checkbox is turned off
    project->SetReadOnly( aProject->IsReadOnly() );
    aProject->GetLocalSettings().SetReadOnly( aProject->IsReadOnly() );

    project->SetFilename( fn.GetName() );
    project->SaveToFile( fn.GetPath(), true );

    aProject->GetLocalSettings().SetFilename( fn.GetName() );
    aProject->GetLocalSettings().SaveToFile( fn.GetPath() );

    m_project_files[fn.GetFullPath()] = project;
    m_project_files.erase( oldName );

    m_projects[fn.GetFullPath()] = m_projects[oldName];
    m_projects.erase( oldName );
}


bool SETTINGS_MANAGER::SaveProjectCopy( const wxString& aFullPath, PROJECT* aProject )
{
    if( !aProject )
        aProject = &Prj();

    PROJECT_FILE* project = m_project_files.at( aProject->GetProjectFullName() );
    wxString      oldName = project->GetFilename();
    wxFileName    fn( aFullPath );

    bool readOnly = project->IsReadOnly();
    project->SetReadOnly( false );

    project->SetFilename( fn.GetName() );
    const bool projectOk = project->SaveToFile( fn.GetPath(), true );
    project->SetFilename( oldName );

    // PROJECT_LOCAL_SETTINGS save is best-effort: SaveToFile returns false for
    // benign skips (unchanged content, default settings with m_createIfDefault
    // == false), so requiring success would false-positive an error.
    PROJECT_LOCAL_SETTINGS& localSettings = aProject->GetLocalSettings();

    localSettings.SetFilename( fn.GetName() );
    localSettings.SaveToFile( fn.GetPath() );
    localSettings.SetFilename( oldName );

    project->SetReadOnly( readOnly );

    return projectOk;
}


bool SETTINGS_MANAGER::loadProjectFile( PROJECT& aProject )
{
    wxFileName fullFn( aProject.GetProjectFullName() );
    wxString fn( fullFn.GetName() );

    PROJECT_FILE* file = RegisterSettings( new PROJECT_FILE( fn ), false );

    m_project_files[aProject.GetProjectFullName()] = file;

    aProject.setProjectFile( file );
    file->SetProject( &aProject );

    wxString path( fullFn.GetPath() );

    bool success = file->LoadFromFile( path );

    SyncGlobalFieldNameTemplatesToProjects();

    return success;
}


bool SETTINGS_MANAGER::unloadProjectFile( PROJECT* aProject, bool aSave )
{
    if( !aProject )
        return false;

    wxString name = aProject->GetProjectFullName();

    if( !m_project_files.count( name ) )
        return false;

    PROJECT_FILE* file = m_project_files[name];

    if( !file->ShouldAutoSave() )
        aSave = false;

    auto it = std::find_if( m_settings.begin(), m_settings.end(),
                            [&file]( const std::unique_ptr<JSON_SETTINGS>& aPtr )
                            {
                              return aPtr.get() == file;
                            } );

    if( it != m_settings.end() )
    {
        // Resolve from aProject directly; during a switch Prj() is no longer aProject.
        wxString projectPath = aProject->GetProjectPath();

        // The project stays loaded when its file cannot be saved, so this has to be settled before
        // the local settings it still points at are released
        if( aSave )
        {
            ( *it )->SaveToFile( projectPath );

            // An unmodified project file is skipped rather than saved and must still unload
            if( ( *it )->LastSaveFailed() )
                return false;
        }

        bool saveLocalSettings = aSave && aProject->GetLocalSettings().ShouldAutoSave();

        // Local settings are best-efforts.  No error is returned here.
        FlushAndRelease( &aProject->GetLocalSettings(), saveLocalSettings );

        m_settings.erase( it );
    }

    m_project_files.erase( name );

    return true;
}


wxString SETTINGS_MANAGER::projectKeySuffix( const PROJECT* aProject )
{
    if( !aProject )
        return wxEmptyString;

    wxString fullName = aProject->GetProjectFullName();

    if( fullName.IsEmpty() )
        return wxEmptyString;

    std::string hashHex;
    picosha2::hash256_hex_string( fullName.ToStdString( wxConvUTF8 ), hashHex );

    return wxString::Format( wxS( "%s-%s" ), aProject->GetProjectName(),
                             wxString::FromUTF8( hashHex.substr( 0, 12 ).c_str() ) );
}


const PROJECT& SETTINGS_MANAGER::resolveProject( const PROJECT* aProject ) const
{
    return aProject ? *aProject : Prj();
}


PROJECT* SETTINGS_MANAGER::GetProjectForPath( const wxString& aProjectPath ) const
{
    if( !IsProjectOpen() )
        return nullptr;

    wxString activePath = Prj().GetProjectPath();

    if( activePath.IsSameAs( aProjectPath ) || activePath.IsSameAs( aProjectPath + wxFILE_SEP_PATH ) )
        return &Prj();

    return nullptr;
}


wxString SETTINGS_MANAGER::GetProjectBackupsPath() const
{
    return GetBackupRootForProject( nullptr );
}


wxString SETTINGS_MANAGER::GetBackupRootForProject( const PROJECT* aProject ) const
{
    const PROJECT& project = resolveProject( aProject );
    BACKUP_LOCATION location = GetCommonSettings()->m_Backup.location;

    if( location == BACKUP_LOCATION::PROJECT_DIR )
        return project.GetProjectPath() + project.GetProjectName() + PROJECT_BACKUPS_DIR_SUFFIX;

    wxFileName root( PATHS::GetUserSettingsPath(), wxEmptyString );
    root.AppendDir( wxS( "backups" ) );

    wxString key = projectKeySuffix( &project );

    if( !key.IsEmpty() )
        root.AppendDir( key );

    return root.GetPathWithSep();
}


wxString SETTINGS_MANAGER::GetLocalHistoryDirForProject( const PROJECT* aProject ) const
{
    const PROJECT& project = resolveProject( aProject );
    BACKUP_LOCATION location = GetCommonSettings()->m_Backup.location;

    if( location == BACKUP_LOCATION::PROJECT_DIR )
    {
        wxFileName p( project.GetProjectPath(), wxEmptyString );
        p.AppendDir( wxS( ".history" ) );
        return p.GetPath();
    }

    wxFileName root( PATHS::GetUserSettingsPath(), wxEmptyString );
    root.AppendDir( wxS( "local_history" ) );

    wxString key = projectKeySuffix( &project );

    if( !key.IsEmpty() )
        root.AppendDir( key );

    return root.GetPath();
}


wxString SETTINGS_MANAGER::GetLocalHistoryDirForPath( const wxString& aProjectPath ) const
{
    if( GetCommonSettings()->m_Backup.location == BACKUP_LOCATION::PROJECT_DIR )
    {
        wxFileName p( aProjectPath, wxEmptyString );
        p.AppendDir( wxS( ".history" ) );
        return p.GetPath();
    }

    return GetLocalHistoryDirForProject( GetProjectForPath( aProjectPath ) );
}


wxString SETTINGS_MANAGER::GetAutosaveRootForProject( const PROJECT* aProject ) const
{
    const PROJECT& project = resolveProject( aProject );
    BACKUP_LOCATION location = GetCommonSettings()->m_Backup.location;

    if( location == BACKUP_LOCATION::PROJECT_DIR )
        return project.GetProjectPath();

    wxFileName root( PATHS::GetUserSettingsPath(), wxEmptyString );
    root.AppendDir( wxS( "autosave" ) );

    wxString key = projectKeySuffix( &project );

    if( !key.IsEmpty() )
        root.AppendDir( key );

    return root.GetPathWithSep();
}


wxString SETTINGS_MANAGER::backupDateTimeFormat = wxT( "%Y-%m-%d_%H%M%S" );


bool SETTINGS_MANAGER::BackupProject( REPORTER& aReporter, wxFileName& aTarget ) const
{
    wxDateTime timestamp = wxDateTime::Now();

    wxString fileName = wxString::Format( wxT( "%s-%s" ), Prj().GetProjectName(),
                                          timestamp.Format( backupDateTimeFormat ) );

    if( !aTarget.IsOk() )
    {
        aTarget.SetPath( GetProjectBackupsPath() );
        aTarget.SetName( fileName );
        aTarget.SetExt( FILEEXT::ArchiveFileExtension );
    }

    if( !aTarget.DirExists() && !PATHS::EnsurePathExists( aTarget.GetPath() ) )
    {
        wxLogTrace( traceSettings, wxT( "Could not create project backup path %s" ),
                    aTarget.GetPath() );
        return false;
    }

    if( !aTarget.IsDirWritable() )
    {
        wxLogTrace( traceSettings, wxT( "Backup directory %s is not writable" ),
                    aTarget.GetPath() );
        return false;
    }

    wxLogTrace( traceSettings, wxT( "Backing up project to %s" ), aTarget.GetPath() );

    return PROJECT_ARCHIVER::Archive( Prj().GetProjectPath(), aTarget.GetFullPath(), aReporter, false );
}


class VECTOR_INSERT_TRAVERSER : public wxDirTraverser
{
public:
    VECTOR_INSERT_TRAVERSER( std::vector<wxString>& aVec,
                             std::function<bool( const wxString& )> aCond ) :
            m_files( aVec ),
            m_condition( std::move( aCond ) )
    {
    }

    wxDirTraverseResult OnFile( const wxString& aFile ) override
    {
        if( m_condition( aFile ) )
            m_files.emplace_back( aFile );

        return wxDIR_CONTINUE;
    }

    wxDirTraverseResult OnDir( const wxString& aDirName ) override
    {
        return wxDIR_CONTINUE;
    }

private:
    std::vector<wxString>& m_files;

    std::function<bool( const wxString& )> m_condition;
};


bool SETTINGS_MANAGER::TriggerBackupIfNeeded( REPORTER& aReporter ) const
{
    COMMON_SETTINGS::AUTO_BACKUP settings = GetCommonSettings()->m_Backup;

    if( !settings.enabled )
        return true;

    // The Format radio is exclusive: in INCREMENTAL mode the user has opted out of
    // timestamped zip archives entirely.  Skip backup creation here so we do not
    // produce a zip on every eligible save in addition to the git history snapshot.
    if( settings.format != BACKUP_FORMAT::ZIP )
        return true;

    wxString prefix = Prj().GetProjectName() + '-';

    auto modTime =
            [&prefix]( const wxString& aFile )
            {
                wxDateTime dt;
                wxString fn( wxFileName( aFile ).GetName() );
                fn.Replace( prefix, wxS( "" ) );
                dt.ParseFormat( fn, backupDateTimeFormat );
                return dt;
            };

    if( Prj().GetProjectFullName().IsEmpty() )
        return true;

    wxString backupPath = GetProjectBackupsPath();

    // Ensure the backup root exists; this also covers user-dir mode where the parent
    // directories may not yet have been created.
    if( !PATHS::EnsurePathExists( backupPath ) )
    {
        wxLogTrace( traceSettings, wxT( "Could not create backups path %s!  Skipping backup" ),
                    backupPath );
        return false;
    }

    wxFileName backupRoot( backupPath, wxEmptyString, wxEmptyString );

    // Skip backup if the resolved backup root isn't writable.  In USER_DIR mode this gates
    // on the user data path; in PROJECT_DIR mode it gates on the project tree.
    if( !backupRoot.IsDirWritable() )
    {
        wxLogTrace( traceSettings, wxT( "Backup directory %s is not writable!  Skipping backup" ),
                    backupPath );
        return true;
    }

    wxDir dir( backupPath );

    if( !dir.IsOpened() )
    {
        wxLogTrace( traceSettings, wxT( "Could not open project backups path %s" ), dir.GetName() );
        return false;
    }

    std::vector<wxString> files;

    VECTOR_INSERT_TRAVERSER traverser( files,
            [&modTime]( const wxString& aFile )
            {
                return modTime( aFile ).IsValid();
            } );

    dir.Traverse( traverser, wxT( "*.zip" ) );

    // Sort newest-first
    std::sort( files.begin(), files.end(),
               [&]( const wxString& aFirst, const wxString& aSecond ) -> bool
               {
                   wxDateTime first  = modTime( aFirst );
                   wxDateTime second = modTime( aSecond );

                   return first.GetTicks() > second.GetTicks();
               } );

    // Do we even need to back up?
    if( !files.empty() )
    {
        wxDateTime lastTime = modTime( files[0] );

        if( lastTime.IsValid() )
        {
            wxTimeSpan delta = wxDateTime::Now() - modTime( files[0] );

            if( delta.IsShorterThan( wxTimeSpan::Seconds( settings.min_interval ) ) )
                return true;
        }
    }

    // Backup
    wxFileName target;
    bool backupSuccessful = BackupProject( aReporter, target );

    if( !backupSuccessful )
        return false;

    // Update the file list
    files.insert( files.begin(), target.GetFullPath() );

    // Are there any changes since the last backup?
    if( files.size() >= 2
        && PROJECT_ARCHIVER::AreZipArchivesIdentical( files[0], files[1], aReporter ) )
    {
        wxRemoveFile( files[0] );
        return true;
    }

    // Now that we know a backup is needed, apply the retention policy

    // Step 1: if we're over the total file limit, remove the oldest
    if( !files.empty() && settings.limit_total_files > 0 )
    {
        while( files.size() > static_cast<size_t>( settings.limit_total_files ) )
        {
            wxRemoveFile( files.back() );
            files.pop_back();
        }
    }

    // Step 2: Stay under the total size limit.  files[0] is the archive just written and is
    // never pruned; a retention limit trims history and must not leave the project with none
    if( settings.limit_total_size > 0 )
    {
        const wxULongLong limit( settings.limit_total_size );
        wxULongLong       totalSize = 0;

        for( const wxString& file : files )
            totalSize += wxFileName::GetSize( file );

        while( files.size() > 1 && totalSize > limit )
        {
            totalSize -= wxFileName::GetSize( files.back() );
            wxRemoveFile( files.back() );
            files.pop_back();
        }

        if( totalSize > limit )
        {
            aReporter.Report( _( "One backup of this project is larger than the total backup size "
                                 "limit.  KiCad kept the new backup; increase the limit in "
                                 "Preferences." ),
                              RPT_SEVERITY_WARNING );
        }
    }

    // Step 3: Stay under the daily limit
    if( settings.limit_daily_files > 0 && files.size() > 1 )
    {
        wxDateTime day = modTime( files[0] );
        int        num = 1;

        wxASSERT( day.IsValid() );

        std::vector<wxString> filesToDelete;

        for( size_t i = 1; i < files.size(); i++ )
        {
            wxDateTime dt = modTime( files[i] );

            if( dt.IsSameDate( day ) )
            {
                num++;

                if( num > settings.limit_daily_files )
                    filesToDelete.emplace_back( files[i] );
            }
            else
            {
                day = dt;
                num = 1;
            }
        }

        for( const wxString& file : filesToDelete )
            wxRemoveFile( file );
    }

    return true;
}


wxString SETTINGS_MANAGER::GetUserSettingsPath()
{
    return PATHS::GetUserSettingsPath();
}
