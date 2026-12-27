/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * @author Jon Evans <jon@craftyjon.com>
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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <common.h>
#include <core/profile.h>
#include <env_vars.h>
#include <filesystem>
#include <future>
#include <gestfich.h>
#include <hash.h>
#include <list>
#include <magic_enum.hpp>
#include <thread_pool.h>
#include <ranges>
#include <set>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>

#include <paths.h>
#include <pgm_base.h>
#include <progress_reporter.h>
#include <richio.h>
#include <string_utils.h>
#include <trace_helpers.h>
#include <wildcards_and_files_ext.h>

#include <libraries/library_manager.h>

#include <wx/thread.h>

using namespace std::chrono_literals;
#include <settings/common_settings.h>
#include <settings/kicad_settings.h>
#include <settings/settings_manager.h>
#include <wx/dir.h>
#include <wx/log.h>

struct LIBRARY_MANAGER_INTERNALS
{
    std::vector<LIBRARY_TABLE> tables;
};


static LIB_SOURCE sourceOf( const LIBRARY_TABLE_ROW& aRow )
{
    return { aRow.URI(), aRow.Type(), aRow.Options(), aRow.Disabled() };
}


size_t LIBRARY_MANAGER::FileStamp( const wxString& aUri )
{
    namespace fs = std::filesystem;

    // On Windows a listed entry already holds the size and time, which a path would reopen the file for
    auto stampOf = []( const fs::directory_entry& aFile )
    {
        std::error_code ec;
        size_t          stamp = 0;

        // libc++ counts file time in a 128-bit integer, and nanoseconds fit 64 bits until 2262
        hash_combine( stamp, fs::hash_value( aFile.path().filename() ), aFile.file_size( ec ),
                      static_cast<int64_t>( aFile.last_write_time( ec ).time_since_epoch().count() ) );

        return stamp;
    };

    std::error_code           ec;
    const fs::directory_entry entry( ToFsPath( aUri ), ec );
    size_t                    stamp = 0;

    if( entry.is_regular_file( ec ) )
        return stampOf( entry );

    // Summed so the order the folder lists its files in does not matter
    for( fs::directory_iterator it( entry.path(), ec ), end; !ec && it != end; it.increment( ec ) )
    {
        if( it->is_regular_file( ec ) )
            stamp += stampOf( *it );
    }

    return stamp;
}


std::recursive_mutex& LIBRARY_MANAGER_ADAPTER::pluginMutex( const wxString& aNickname )
{
    // Leaked and never erased: must outlive every caller including static teardown, and stable node
    // addresses keep the returned reference valid.
    static std::mutex&                                                registryLock = *new std::mutex;
    static std::map<wxString, std::unique_ptr<std::recursive_mutex>>& registry =
            *new std::map<wxString, std::unique_ptr<std::recursive_mutex>>;

    std::lock_guard                        guard( registryLock );
    std::unique_ptr<std::recursive_mutex>& slot = registry[aNickname];

    if( !slot )
        slot = std::make_unique<std::recursive_mutex>();

    return *slot;
}


LIBRARY_MANAGER::LIBRARY_MANAGER( const PROJECT* aProject ) : m_project( aProject )
{
}


LIBRARY_MANAGER::~LIBRARY_MANAGER()
{
    // Adapters join plugin worker threads that still query the row cache, so they must die before it
    std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_MANAGER_ADAPTER>> adapters;

    {
        std::scoped_lock lock( m_adaptersMutex );
        adapters.swap( m_adapters );
    }
}


const PROJECT& LIBRARY_MANAGER::Project() const
{
    return m_project ? *m_project : Pgm().GetSettingsManager().Prj();
}


void LIBRARY_MANAGER::loadTables( const wxString& aTablePath, LIBRARY_TABLE_SCOPE aScope,
                                  std::vector<LIBRARY_TABLE_TYPE> aTablesToLoad )
{
    auto getTarget =
            [&]() -> std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_TABLE>>&
            {
                switch( aScope )
                {
                case LIBRARY_TABLE_SCOPE::GLOBAL:
                    return m_tables;

                case LIBRARY_TABLE_SCOPE::PROJECT:
                    return m_projectTables;

                default:
                    wxCHECK_MSG( false, m_tables, "Invalid scope passed to loadTables" );
                }
            };

    std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_TABLE>>& aTarget = getTarget();

    if( aTablesToLoad.size() == 0 )
        aTablesToLoad = { LIBRARY_TABLE_TYPE::SYMBOL, LIBRARY_TABLE_TYPE::FOOTPRINT, LIBRARY_TABLE_TYPE::DESIGN_BLOCK };

    // A repeated type would extract the table its first pass just installed
    const std::set<LIBRARY_TABLE_TYPE> types( aTablesToLoad.begin(), aTablesToLoad.end() );

    std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_TABLE>> loaded;
    std::map<wxString, std::unique_ptr<LIBRARY_TABLE>>           children;

    for( LIBRARY_TABLE_TYPE type : types )
    {
        wxFileName fn( aTablePath, tableFileName( type ) );

        if( fn.IsFileReadable() )
        {
            std::unique_ptr<LIBRARY_TABLE> table = std::make_unique<LIBRARY_TABLE>( fn, aScope );

            if( table->Type() != type )
            {
                auto actualName = magic_enum::enum_name( table->Type() );
                auto expectedName = magic_enum::enum_name( type );
                wxLogWarning( wxS( "Library table '%s' has type %s but expected %s; skipping" ),
                              fn.GetFullPath(),
                              wxString( actualName.data(), actualName.size() ),
                              wxString( expectedName.data(), expectedName.size() ) );
                continue;
            }

            loadNestedTables( *table, children );
            loaded[type] = std::move( table );
        }
        else
        {
            wxLogTrace( traceLibraries, "No library table found at %s", fn.GetFullPath() );
        }
    }

    // Declared before the lock so the replaced tables are destroyed after it is released
    std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_TABLE>> retired;
    std::unique_lock                                             lock( m_tablesMutex );

    {
        std::lock_guard cacheLock( m_rowCacheMutex );
        m_rowCache.clear();
    }

    for( LIBRARY_TABLE_TYPE type : types )
    {
        if( auto old = aTarget.extract( type ) )
            retired.insert( std::move( old ) );

        if( auto table = loaded.find( type ); table != loaded.end() )
            aTarget[type] = std::move( table->second );
    }

    for( auto& [uri, child] : children )
        std::swap( m_childTables[uri], child );
}


void LIBRARY_MANAGER::loadNestedTables( LIBRARY_TABLE&                                       aRootTable,
                                         std::map<wxString, std::unique_ptr<LIBRARY_TABLE>>& aChildren )
{
    std::unordered_set<wxString> seenTables;

    std::function<void( LIBRARY_TABLE& )> processOneTable =
            [&]( LIBRARY_TABLE& aTable )
            {
                seenTables.insert( aTable.Path() );

                if( !aTable.IsOk() )
                    return;

                for( LIBRARY_TABLE_ROW& row : aTable.Rows() )
                {
                    if( row.Type() == LIBRARY_TABLE_ROW::TABLE_TYPE_NAME )
                    {
                        wxFileName file( ExpandEnvVarSubstitutions( row.URI(), &Project() ) );

                        // URI may be relative to parent
                        file.MakeAbsolute( wxFileName( aTable.Path() ).GetPath() );

                        WX_FILENAME::ResolvePossibleSymlinks( file );
                        wxString src = file.GetFullPath();

                        if( seenTables.contains( src ) )
                        {
                            wxLogTrace( traceLibraries, "Library table %s has already been loaded!", src );
                            row.SetOk( false );
                            row.SetErrorDescription( _( "A reference to this library table already exists" ) );
                            continue;
                        }

                        auto child = std::make_unique<LIBRARY_TABLE>( file, aRootTable.Scope() );

                        processOneTable( *child );

                        if( !child->IsOk() )
                        {
                            row.SetOk( false );
                            row.SetErrorDescription( child->ErrorDescription() );
                        }

                        applyLibOverrides( *child );

                        aChildren.insert_or_assign( row.URI(), std::move( child ) );
                    }
                }
            };

    processOneTable( aRootTable );
}


void LIBRARY_MANAGER::ApplyLibOverrides( LIBRARY_TABLE& aTable )
{
    if( !aTable.IsReadOnly() )
        return;

    SETTINGS_MANAGER& mgr = Pgm().GetSettingsManager();
    KICAD_SETTINGS*   settings = mgr.GetAppSettings<KICAD_SETTINGS>( "kicad" );

    if( !settings )
        return;

    wxString tablePath = aTable.Path();

    auto it = settings->m_LibOverrides.find( tablePath );

    if( it == settings->m_LibOverrides.end() )
        return;

    const std::map<wxString, LIB_OVERRIDE>& overrides = it->second;

    for( LIBRARY_TABLE_ROW& row : aTable.Rows() )
    {
        auto overIt = overrides.find( row.Nickname() );

        if( overIt != overrides.end() )
        {
            row.SetDisabled( overIt->second.disabled );
            row.SetHidden( overIt->second.hidden );
        }
    }
}


void LIBRARY_MANAGER::applyLibOverrides( LIBRARY_TABLE& aTable )
{
    ApplyLibOverrides( aTable );
}


void LIBRARY_MANAGER::SetLibOverride( const wxString& aTablePath, const wxString& aNickname,
                                      bool aDisabled, bool aHidden )
{
    SETTINGS_MANAGER& mgr = Pgm().GetSettingsManager();
    KICAD_SETTINGS*   settings = mgr.GetAppSettings<KICAD_SETTINGS>( "kicad" );

    wxCHECK( settings, /* void */ );

    if( !aDisabled && !aHidden )
    {
        ClearLibOverride( aTablePath, aNickname );
        return;
    }

    settings->m_LibOverrides[aTablePath][aNickname] = { aDisabled, aHidden };
}


void LIBRARY_MANAGER::ClearLibOverride( const wxString& aTablePath, const wxString& aNickname )
{
    SETTINGS_MANAGER& mgr = Pgm().GetSettingsManager();
    KICAD_SETTINGS*   settings = mgr.GetAppSettings<KICAD_SETTINGS>( "kicad" );

    wxCHECK( settings, /* void */ );

    auto tableIt = settings->m_LibOverrides.find( aTablePath );

    if( tableIt == settings->m_LibOverrides.end() )
        return;

    tableIt->second.erase( aNickname );

    if( tableIt->second.empty() )
        settings->m_LibOverrides.erase( tableIt );
}


wxString LIBRARY_MANAGER::tableFileName( LIBRARY_TABLE_TYPE aType )
{
    switch( aType )
    {
    case LIBRARY_TABLE_TYPE::SYMBOL:        return FILEEXT::SymbolLibraryTableFileName;
    case LIBRARY_TABLE_TYPE::FOOTPRINT:     return FILEEXT::FootprintLibraryTableFileName;
    case LIBRARY_TABLE_TYPE::DESIGN_BLOCK:  return FILEEXT::DesignBlockLibraryTableFileName;
    default:                                wxCHECK( false, wxEmptyString );
    }
}


void LIBRARY_MANAGER::createEmptyTable( LIBRARY_TABLE_TYPE aType, LIBRARY_TABLE_SCOPE aScope )
{
    if( aScope == LIBRARY_TABLE_SCOPE::GLOBAL )
    {
        wxCHECK( !m_tables.contains( aType ), /* void */ );
        wxFileName fn( PATHS::GetUserSettingsPath(), tableFileName( aType ) );

        m_tables[aType] = std::make_unique<LIBRARY_TABLE>( fn, LIBRARY_TABLE_SCOPE::GLOBAL );
        m_tables[aType]->SetType( aType );

        // A file that exists but could not be read must stay not ok, so it is never saved over
        if( !fn.FileExists() )
            m_tables[aType]->SetOk();
    }
    else if( aScope == LIBRARY_TABLE_SCOPE::PROJECT )
    {
        wxCHECK( !m_projectTables.contains( aType ), /* void */ );
        wxFileName fn( Project().GetProjectDirectory(), tableFileName( aType ) );

        m_projectTables[aType] = std::make_unique<LIBRARY_TABLE>( fn, LIBRARY_TABLE_SCOPE::PROJECT );
        m_projectTables[aType]->SetType( aType );
        m_projectTables[aType]->SetOk();
    }
}


class PCM_LIB_TRAVERSER final : public wxDirTraverser
{
public:
    explicit PCM_LIB_TRAVERSER( const wxString& aBasePath, LIBRARY_MANAGER& aManager,
                                const wxString& aPrefix ) :
            m_manager( aManager ),
            m_project( Pgm().GetSettingsManager().Prj() ),
            m_path_prefix( aBasePath ),
            m_lib_prefix( aPrefix )
    {
        wxFileName f( aBasePath, "" );
        m_prefix_dir_count = f.GetDirCount();

        m_symbolTable = m_manager.Table( LIBRARY_TABLE_TYPE::SYMBOL, LIBRARY_TABLE_SCOPE::GLOBAL ).value_or( nullptr );
        m_fpTable = m_manager.Table( LIBRARY_TABLE_TYPE::FOOTPRINT, LIBRARY_TABLE_SCOPE::GLOBAL ).value_or( nullptr );
        m_designBlockTable = m_manager.Table( LIBRARY_TABLE_TYPE::DESIGN_BLOCK, LIBRARY_TABLE_SCOPE::GLOBAL )
                                      .value_or( nullptr );
    }

    /// Handles symbol library files, minimum nest level 2
    wxDirTraverseResult OnFile( const wxString& aFilePath ) override
    {
        wxFileName file = wxFileName::FileName( aFilePath );

        // consider a file to be a lib if it's name ends with .kicad_sym and
        // it is under $KICADn_3RD_PARTY/symbols/<pkgid>/ i.e. has nested level of at least +2
        if( file.GetExt() == wxT( "kicad_sym" )
                && file.GetDirCount() >= m_prefix_dir_count + 2
                && file.GetDirs()[m_prefix_dir_count] == wxT( "symbols" ) )
        {
            addRowIfNecessary( m_symbolTable, file, ADD_MODE::AM_FILE, 10 );
        }

        return wxDIR_CONTINUE;
    }

    /// Handles footprint library and design block library directories, minimum nest level 3
    wxDirTraverseResult OnDir( const wxString& dirPath ) override
    {
        static wxString designBlockExt = wxString::Format( wxS( ".%s" ), FILEEXT::KiCadDesignBlockLibPathExtension );
        wxFileName dir = wxFileName::DirName( dirPath );

        // consider a directory to be a lib if it's name ends with .pretty and
        // it is under $KICADn_3RD_PARTY/footprints/<pkgid>/ i.e. has nested level of at least +3
        if( dirPath.EndsWith( wxS( ".pretty" ) )
                && dir.GetDirCount() >= m_prefix_dir_count + 3
                && dir.GetDirs()[m_prefix_dir_count] == wxT( "footprints" ) )
        {
            addRowIfNecessary( m_fpTable, dir, ADD_MODE::AM_DIRECTORY, 7 );
        }
        else if( dirPath.EndsWith( designBlockExt )
                 && dir.GetDirCount() >= m_prefix_dir_count + 3
                 && dir.GetDirs()[m_prefix_dir_count] == wxT( "design_blocks" ) )
        {
            addRowIfNecessary( m_designBlockTable, dir, ADD_MODE::AM_DIRECTORY, designBlockExt.Len() );
        }

        return wxDIR_CONTINUE;
    }

    std::set<LIBRARY_TABLE*> Modified() const { return m_modified; }

private:
    void ensureUnique( LIBRARY_TABLE* aTable, const wxString& aBaseName, wxString& aNickname ) const
    {
        if( aTable->HasRow( aNickname ) )
        {
            int increment = 1;

            do
            {
                aNickname = wxString::Format( "%s%s_%d", m_lib_prefix, aBaseName, increment );
                increment++;
            } while( aTable->HasRow( aNickname ) );
        }
    }

    enum class ADD_MODE
    {
        AM_FILE,
        AM_DIRECTORY
    };

    void addRowIfNecessary( LIBRARY_TABLE* aTable, const wxFileName& aSource, ADD_MODE aMode,
                            int aExtensionLength )
    {
        // No global table file yet (first run): nothing to auto-add.
        if( !aTable )
            return;

        wxString versionedPath = wxString::Format( wxS( "${%s}" ),
        ENV_VAR::GetVersionedEnvVarName( wxS( "3RD_PARTY" ) ) );

        wxArrayString parts = aSource.GetDirs();
        parts.RemoveAt( 0, m_prefix_dir_count );
        parts.Insert( versionedPath, 0 );

        if( aMode == ADD_MODE::AM_FILE )
            parts.Add( aSource.GetFullName() );

        wxString libPath = wxJoin( parts, '/' );

        if( !aTable->HasRowWithURI( libPath, m_project ) )
        {
            wxString name = parts.Last().substr( 0, parts.Last().length() - aExtensionLength );
            wxString nickname = wxString::Format( "%s%s", m_lib_prefix, name );

            ensureUnique( aTable, name, nickname );

            wxLogTrace( traceLibraries, "Manager: Adding PCM lib '%s' as '%s'", libPath, nickname );

            LIBRARY_TABLE_ROW& row = aTable->InsertRow();

            row.SetNickname( nickname );
            row.SetURI( libPath );
            row.SetType( wxT( "KiCad" ) );
            row.SetDescription( _( "Added by Plugin and Content Manager" ) );
            m_modified.insert( aTable );
        }
        else
        {
            wxLogTrace( traceLibraries, "Manager: Not adding existing PCM lib '%s'", libPath );
        }
    }

private:
    LIBRARY_MANAGER& m_manager;
    const PROJECT&   m_project;
    wxString         m_path_prefix;
    wxString         m_lib_prefix;
    size_t           m_prefix_dir_count;
    std::set<LIBRARY_TABLE*> m_modified;

    LIBRARY_TABLE*   m_symbolTable;
    LIBRARY_TABLE*   m_fpTable;
    LIBRARY_TABLE*   m_designBlockTable;
};


wxString LIBRARY_MANAGER::DefaultGlobalTablePath( LIBRARY_TABLE_TYPE aType )
{
    wxString basePath = PATHS::GetUserSettingsPath();

    wxFileName fn( basePath, tableFileName( aType ) );
    fn.Normalize( FN_NORMALIZE_FLAGS | wxPATH_NORM_ENV_VARS );

    return fn.GetFullPath();
}


wxString LIBRARY_MANAGER::StockTablePath( LIBRARY_TABLE_TYPE aType )
{
    wxString basePath = PATHS::GetStockTemplatesPath();

    wxFileName fn( basePath, tableFileName( aType ) );
    fn.Normalize( FN_NORMALIZE_FLAGS | wxPATH_NORM_ENV_VARS );

    return fn.GetFullPath();
}


wxString LIBRARY_MANAGER::StockTableTokenizedURI( LIBRARY_TABLE_TYPE aType )
{
    wxString templateDirVar = ENV_VAR::GetVersionedEnvVarName( wxS( "TEMPLATE_DIR" ) );

    return wxString::Format( wxS( "${%s}/%s" ), templateDirVar, tableFileName( aType ) );
}


wxString LIBRARY_MANAGER::StockTableReferenceURI( LIBRARY_TABLE_TYPE aType )
{
    const wxString templateDirVar = ENV_VAR::GetVersionedEnvVarName( wxS( "TEMPLATE_DIR" ) );

    // Only relocatable installs (AppImage, Nix) export the template-dir variable so the stock
    // path follows the remounted prefix. There we store the unresolved token, which re-resolves
    // each launch instead of dangling. A standard install leaves the variable at its built-in
    // default, so we keep the historical resolved absolute path.
    if( COMMON_SETTINGS* common = Pgm().GetCommonSettings() )
    {
        auto it = common->m_Env.vars.find( templateDirVar );

        if( it != common->m_Env.vars.end() && it->second.GetDefinedExternally() )
            return StockTableTokenizedURI( aType );
    }

    return StockTablePath( aType );
}


bool LIBRARY_MANAGER::IsTableValid( const wxString& aPath )
{
    if( wxFileName fn( aPath ); fn.IsFileReadable() )
    {
        LIBRARY_TABLE temp( fn, LIBRARY_TABLE_SCOPE::GLOBAL );

        if( temp.IsOk() )
            return true;
    }

    return false;
}


bool LIBRARY_MANAGER::GlobalTablesValid()
{
    return InvalidGlobalTables().empty();
}


std::vector<LIBRARY_TABLE_TYPE> LIBRARY_MANAGER::InvalidGlobalTables()
{
    std::vector<LIBRARY_TABLE_TYPE> invalidTables;
    wxString basePath = PATHS::GetUserSettingsPath();

    for( LIBRARY_TABLE_TYPE tableType : { LIBRARY_TABLE_TYPE::SYMBOL,
                                          LIBRARY_TABLE_TYPE::FOOTPRINT,
                                          LIBRARY_TABLE_TYPE::DESIGN_BLOCK } )
    {
        wxFileName fn( basePath, tableFileName( tableType ) );

        if( !IsTableValid( fn.GetFullPath() ) )
            invalidTables.emplace_back( tableType );
    }

    return invalidTables;
}


bool LIBRARY_MANAGER::CreateGlobalTable( LIBRARY_TABLE_TYPE aType, bool aPopulateDefaultLibraries )
{
    wxFileName fn( DefaultGlobalTablePath( aType ) );

    LIBRARY_TABLE table( fn, LIBRARY_TABLE_SCOPE::GLOBAL );
    table.SetType( aType );
    table.Rows().clear();

    wxFileName defaultLib( StockTablePath( aType ) );

    if( aPopulateDefaultLibraries && defaultLib.IsFileReadable() )
    {
        LIBRARY_TABLE_ROW& chained = table.InsertRow();
        chained.SetType( LIBRARY_TABLE_ROW::TABLE_TYPE_NAME );
        chained.SetNickname( wxT( "KiCad" ) );
        chained.SetDescription( _( "KiCad Default Libraries" ) );
        chained.SetURI( StockTableReferenceURI( aType ) );
    }
    else if( aPopulateDefaultLibraries )
    {
        auto typeName = magic_enum::enum_name( aType );
        wxLogTrace( traceLibraries, "No stock library table for %s at '%s'; creating empty global table",
                    wxString( typeName.data(), typeName.size() ), defaultLib.GetFullPath() );
    }

    try
    {
        PRETTIFIED_FILE_OUTPUTFORMATTER formatter( fn.GetFullPath(), KICAD_FORMAT::FORMAT_MODE::LIBRARY_TABLE );
        table.Format( &formatter );
        formatter.Finish();
    }
    catch( IO_ERROR& e )
    {
        wxLogTrace( traceLibraries, "Exception while saving: %s", e.What() );
        return false;
    }

    return true;
}


void LIBRARY_MANAGER::LoadGlobalTables( std::initializer_list<LIBRARY_TABLE_TYPE> aTablesToLoad )
{
    // A passive load must not maintain or save the active user's library tables.
    loadGlobalTables( aTablesToLoad, !IsProjectScoped() );
}


void LIBRARY_MANAGER::loadGlobalTables( std::initializer_list<LIBRARY_TABLE_TYPE> aTablesToLoad, bool aMaintainPcm )
{
    PROF_TIMER timer;

    std::unique_lock globalTablesLock = LockGlobalTables();
    m_globalTablesGeneration.fetch_add( 1 );

    // Cancel any in-progress load
    {
        std::scoped_lock lock( m_adaptersMutex );

        for( const std::unique_ptr<LIBRARY_MANAGER_ADAPTER>& adapter : m_adapters | std::views::values )
            adapter->GlobalTablesChanged( aTablesToLoad );
    }

    const double cancelMs = timer.msecs( true );

    loadTables( PATHS::GetUserSettingsPath(), LIBRARY_TABLE_SCOPE::GLOBAL, aTablesToLoad );

    if( aMaintainPcm )
        maintainPcmLibraries();

    const double parseMs = timer.msecs( true );

    std::scoped_lock lock( m_adaptersMutex );

    for( const std::unique_ptr<LIBRARY_MANAGER_ADAPTER>& adapter : m_adapters | std::views::values )
        adapter->GlobalTablesReloaded( aTablesToLoad );

    wxLogTrace( traceLibraries, "LoadGlobalTables: cancel %.0f ms, parse %.0f ms, keep %.0f ms", cancelMs, parseMs,
                timer.msecs( true ) );
}


void LIBRARY_MANAGER::maintainPcmLibraries()
{
    SETTINGS_MANAGER& mgr = Pgm().GetSettingsManager();
    KICAD_SETTINGS*   settings = mgr.GetAppSettings<KICAD_SETTINGS>( "kicad" );

    wxCHECK( settings, /* void */ );

    const ENV_VAR_MAP& vars = Pgm().GetLocalEnvVariables();
    std::optional<wxString> packagesPath = ENV_VAR::GetVersionedEnvVarValue( vars, wxT( "3RD_PARTY" ) );

    if( packagesPath )
        packagesPath = ExpandEnvVarSubstitutions( *packagesPath, nullptr );

    if( packagesPath && settings->m_PcmLibAutoAdd )
    {
        // Scan for libraries in PCM packages directory
        wxFileName d( *packagesPath, "" );

        if( d.DirExists() )
        {
            PCM_LIB_TRAVERSER traverser( *packagesPath, *this, settings->m_PcmLibPrefix );
            wxDir             dir( d.GetPath() );

            dir.Traverse( traverser );

            for( LIBRARY_TABLE* table : traverser.Modified() )
            {
                table->Save().map_error(
                        []( const LIBRARY_ERROR& aError )
                        {
                            wxLogTrace( traceLibraries, wxT( "Warning: save failed after PCM auto-add: %s" ),
                                        aError.message );
                        } );
            }
        }
    }

    auto cleanupRemovedPCMLibraries =
            [&]( LIBRARY_TABLE_TYPE aType )
            {
                LIBRARY_TABLE* table = Table( aType, LIBRARY_TABLE_SCOPE::GLOBAL ).value_or( nullptr );
                // No global table file yet (first run): nothing to scan for PCM removals.
                if( !table )
                    return;

                auto toErase = std::ranges::remove_if( table->Rows(),
                        [&]( const LIBRARY_TABLE_ROW& aRow )
                        {
                            if( !IsPcmManagedRow( aRow ) )
                                return false;

                            wxString path = GetFullURI( &aRow, true );
                            return !wxFileName::Exists( path );
                        } );

                bool hadRemovals = !toErase.empty();
                table->Rows().erase( toErase.begin(), toErase.end() );

                if( hadRemovals )
                {
                    table->Save().map_error(
                            []( const LIBRARY_ERROR& aError )
                            {
                                wxLogTrace( traceLibraries, wxT( "Warning: save failed after PCM auto-remove: %s" ),
                                            aError.message );
                            } );
                }
            };

    if( packagesPath && settings->m_PcmLibAutoRemove )
    {
        cleanupRemovedPCMLibraries( LIBRARY_TABLE_TYPE::SYMBOL );
        cleanupRemovedPCMLibraries( LIBRARY_TABLE_TYPE::FOOTPRINT );
        cleanupRemovedPCMLibraries( LIBRARY_TABLE_TYPE::DESIGN_BLOCK );
    }
}


void LIBRARY_MANAGER::LoadProjectTables( std::initializer_list<LIBRARY_TABLE_TYPE> aTablesToLoad )
{
    LoadProjectTables( Project().GetProjectDirectory(), aTablesToLoad );
}


void LIBRARY_MANAGER::ProjectChanged()
{
    // Abort any running async library loads before reloading project tables.
    // Background workers hold raw LIBRARY_TABLE_ROW pointers that become dangling
    // when loadTables() destroys and replaces the table objects.
    AbortAsyncLoads();

    LoadProjectTables( Project().GetProjectDirectory() );

    std::scoped_lock lock( m_adaptersMutex );

    for( const std::unique_ptr<LIBRARY_MANAGER_ADAPTER>& adapter : m_adapters | std::views::values )
        adapter->ProjectChanged();
}


void LIBRARY_MANAGER::AbortAsyncLoads( bool aCancelPlugins )
{
    std::scoped_lock lock( m_adaptersMutex );

    // An adapter's queued workers can wait for pool threads that another adapter's workers hold until that one
    // stops too, so every adapter aborts at once. The pool may be full, so these are not pool threads
    std::vector<std::future<void>> aborts;

    for( const std::unique_ptr<LIBRARY_MANAGER_ADAPTER>& adapter : m_adapters | std::views::values )
    {
        aborts.push_back( std::async( std::launch::async,
                                      [&adapter, aCancelPlugins]()
                                      {
                                          adapter->AbortAsyncLoad( aCancelPlugins );
                                      } ) );
    }

    for( std::future<void>& abort : aborts )
        abort.get();
}


void LIBRARY_MANAGER::AbortAsyncLoads( LIBRARY_TABLE_TYPE aType )
{
    std::scoped_lock lock( m_adaptersMutex );

    if( auto it = m_adapters.find( aType ); it != m_adapters.end() )
        it->second->AbortAsyncLoad( true );
}


void LIBRARY_MANAGER::RestartAsyncLoads()
{
    std::scoped_lock lock( m_adaptersMutex );

    for( const std::unique_ptr<LIBRARY_MANAGER_ADAPTER>& adapter : m_adapters | std::views::values )
        adapter->RestartAsyncLoad();
}


void LIBRARY_MANAGER::LeakCachesAtExit()
{
    std::scoped_lock lock( m_adaptersMutex );

    for( const std::unique_ptr<LIBRARY_MANAGER_ADAPTER>& adapter : m_adapters | std::views::values )
        adapter->LeakCachesAtExit();
}


void LIBRARY_MANAGER::RegisterAdapter( LIBRARY_TABLE_TYPE aType,
                                       std::unique_ptr<LIBRARY_MANAGER_ADAPTER>&& aAdapter )
{
    std::scoped_lock lock( m_adaptersMutex );

    wxCHECK_MSG( !m_adapters.contains( aType ), /**/, "You should only register an adapter once!" );

    m_adapters[aType] = std::move( aAdapter );
}


bool LIBRARY_MANAGER::RemoveAdapter( LIBRARY_TABLE_TYPE aType, LIBRARY_MANAGER_ADAPTER* aAdapter )
{
    std::unique_ptr<LIBRARY_MANAGER_ADAPTER> retired;
    std::scoped_lock                         lock( m_adaptersMutex );
    if( !m_adapters.contains( aType ) )
        return false;

    if( m_adapters[aType].get() != aAdapter )
        return false;

    // The adapter joins plugin worker threads, so it must not be destroyed under the adapters mutex
    retired = std::move( m_adapters[aType] );
    m_adapters.erase( aType );
    return true;
}


std::optional<LIBRARY_MANAGER_ADAPTER*> LIBRARY_MANAGER::Adapter( LIBRARY_TABLE_TYPE aType ) const
{
    std::scoped_lock lock( m_adaptersMutex );

    if( m_adapters.contains( aType ) )
        return m_adapters.at( aType ).get();

    return std::nullopt;
}


std::optional<LIBRARY_TABLE*> LIBRARY_MANAGER::Table( LIBRARY_TABLE_TYPE aType,
                                                      LIBRARY_TABLE_SCOPE aScope )
{
    switch( aScope )
    {
    case LIBRARY_TABLE_SCOPE::BOTH:
    case LIBRARY_TABLE_SCOPE::UNINITIALIZED:
        wxCHECK_MSG( false, std::nullopt, "Table() requires a single scope" );

    case LIBRARY_TABLE_SCOPE::GLOBAL:
    {
        std::shared_lock lock( m_tablesMutex );

        if( !m_tables.contains( aType ) )
        {
            wxLogTrace( traceLibraries, "WARNING: missing global table (%s)",
                        magic_enum::enum_name( aType ) );
            return std::nullopt;
        }

        return m_tables.at( aType ).get();
    }

    case LIBRARY_TABLE_SCOPE::PROJECT:
    {
        {
            std::shared_lock lock( m_tablesMutex );

            if( m_projectTables.contains( aType ) )
                return m_projectTables.at( aType ).get();
        }

        if( Project().IsNullProject() )
            return std::nullopt;

        std::unique_lock lock( m_tablesMutex );

        // Another thread may have created it between the locks
        if( !m_projectTables.contains( aType ) )
            createEmptyTable( aType, LIBRARY_TABLE_SCOPE::PROJECT );

        return m_projectTables.at( aType ).get();
    }
    }

    return std::nullopt;
}


std::vector<LIBRARY_TABLE_ROW*> LIBRARY_MANAGER::Rows( LIBRARY_TABLE_TYPE aType, LIBRARY_TABLE_SCOPE aScope,
                                                       bool aIncludeInvalid ) const
{
    std::shared_lock lock( m_tablesMutex );
    return listRows( aType, aScope, aIncludeInvalid );
}


std::vector<LIBRARY_TABLE_ROW*> LIBRARY_MANAGER::listRows( LIBRARY_TABLE_TYPE aType, LIBRARY_TABLE_SCOPE aScope,
                                                           bool aIncludeInvalid ) const
{
    std::map<wxString, LIBRARY_TABLE_ROW*> rows;
    std::vector<wxString> rowOrder;

    std::list<std::ranges::ref_view<const std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_TABLE>>>> tables;

    switch( aScope )
    {
    case LIBRARY_TABLE_SCOPE::GLOBAL:
        tables = { std::views::all( m_tables ) };
        break;

    case LIBRARY_TABLE_SCOPE::PROJECT:
        tables = { std::views::all( m_projectTables ) };
        break;

    case LIBRARY_TABLE_SCOPE::BOTH:
        tables = { std::views::all( m_tables ), std::views::all( m_projectTables ) };
        break;

    case LIBRARY_TABLE_SCOPE::UNINITIALIZED:
        wxFAIL;
    }

    std::function<void(const std::unique_ptr<LIBRARY_TABLE>&, bool parentHidden)> processTable =
            [&]( const std::unique_ptr<LIBRARY_TABLE>& aTable, const bool parentHidden )
            {
                if( aTable->Type() != aType )
                    return;

                if( aTable->IsOk() || aIncludeInvalid )
                {
                    for( LIBRARY_TABLE_ROW& row : aTable->Rows() )
                    {
                        if( row.IsOk() || aIncludeInvalid )
                        {
                            // Hide child row if parent is hidden
                            if( parentHidden )
                                row.SetHidden( true );

                            if( row.Type() == LIBRARY_TABLE_ROW::TABLE_TYPE_NAME )
                            {
                                if( !m_childTables.contains( row.URI() ) )
                                    continue;

                                // Don't include libraries from disabled nested tables
                                if( row.Disabled() )
                                    continue;

                                processTable( m_childTables.at( row.URI() ), row.Hidden() );
                            }
                            else
                            {
                                if( !rows.contains( row.Nickname() ) )
                                    rowOrder.emplace_back( row.Nickname() );

                                rows[ row.Nickname() ] = &row;
                            }
                        }
                    }
                }
            };

    for( const std::unique_ptr<LIBRARY_TABLE>& table :
         std::views::join( tables ) | std::views::values )
    {
        processTable( table, false );
    }

    std::vector<LIBRARY_TABLE_ROW*> ret;

    for( const wxString& row : rowOrder )
        ret.emplace_back( rows[row] );

    return ret;
}


size_t LIBRARY_MANAGER::tableShape( LIBRARY_TABLE_TYPE aType, LIBRARY_TABLE_SCOPE aScope ) const
{
    size_t shape = 0;

    // Nested tables are left out because only loadTables() changes them, and it replaces their root too
    auto addTable =
            [&]( const std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_TABLE>>& aTables )
            {
                if( auto it = aTables.find( aType ); it != aTables.end() )
                    hash_combine( shape, it->second.get(), it->second->Rows().size() );
            };

    if( aScope != LIBRARY_TABLE_SCOPE::PROJECT )
        addTable( m_tables );

    if( aScope != LIBRARY_TABLE_SCOPE::GLOBAL )
        addTable( m_projectTables );

    return shape;
}


std::optional<LIBRARY_TABLE_ROW*> LIBRARY_MANAGER::GetRow( LIBRARY_TABLE_TYPE  aType, const wxString& aNickname,
                                                           LIBRARY_TABLE_SCOPE aScope )
{
    std::shared_lock tablesLock( m_tablesMutex );
    const size_t     shape = tableShape( aType, aScope );
    std::lock_guard  lock( m_rowCacheMutex );
    ROW_INDEX&       index = m_rowCache[{ aType, aScope }];

    // Index all rows at once so a caller walking every library does not rebuild the list per lookup or miss
    if( index.rows.empty() || index.shape != shape )
    {
        index.shape = shape;
        index.rows.clear();

        for( LIBRARY_TABLE_ROW* row : listRows( aType, aScope, true ) )
            index.rows[row->Nickname()] = row;
    }

    if( auto it = index.rows.find( aNickname ); it != index.rows.end() )
        return it->second;

    return std::nullopt;
}


std::optional<LIBRARY_TABLE_ROW*> LIBRARY_MANAGER::FindRowByURI( LIBRARY_TABLE_TYPE aType, const wxString& aUri,
                                                                 LIBRARY_TABLE_SCOPE aScope ) const
{
    for( LIBRARY_TABLE_ROW* row : Rows( aType, aScope, true ) )
    {
        if( UrisAreEquivalent( GetFullURI( row, true, &Project() ), aUri ) )
            return row;
    }

    return std::nullopt;
}


void LIBRARY_MANAGER::ReloadLibraryEntry( LIBRARY_TABLE_TYPE aType, const wxString& aNickname,
                                          LIBRARY_TABLE_SCOPE aScope )
{
    if( std::optional<LIBRARY_MANAGER_ADAPTER*> adapter = Adapter( aType ); adapter )
        ( *adapter )->ReloadLibraryEntry( aNickname, aScope );
}


std::optional<LIB_STATUS> LIBRARY_MANAGER::LoadLibraryEntry( LIBRARY_TABLE_TYPE aType,
                                                              const wxString& aNickname )
{
    if( std::optional<LIBRARY_MANAGER_ADAPTER*> adapter = Adapter( aType ); adapter )
        return ( *adapter )->LoadLibraryEntry( aNickname );

    return std::nullopt;
}


void LIBRARY_MANAGER::LoadProjectTables( const wxString& aProjectPath,
                                         std::initializer_list<LIBRARY_TABLE_TYPE> aTablesToLoad )
{
    // Cancel any in-progress loads and clear adapter caches before destroying project
    // tables. Cached LIB_DATA entries hold raw LIBRARY_TABLE_ROW pointers into the old
    // tables, which would dangle once loadTables() replaces them. Mirrors the safety
    // ordering in LoadGlobalTables().
    {
        std::scoped_lock lock( m_adaptersMutex );

        for( const std::unique_ptr<LIBRARY_MANAGER_ADAPTER>& adapter : m_adapters | std::views::values )
            adapter->ProjectTablesChanged( aTablesToLoad );
    }

    if( wxFileName::IsDirReadable( aProjectPath ) )
    {
        loadTables( aProjectPath, LIBRARY_TABLE_SCOPE::PROJECT, aTablesToLoad );
    }
    else
    {
        // Declared before the lock so the dropped tables are destroyed after it is released
        std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_TABLE>> retired;
        std::unique_lock                                             lock( m_tablesMutex );

        // loadTables() would have cleared m_rowCache before rebuilding the new
        // table; do the same here so cached entries don't point into the
        // project tables we are about to destroy.
        {
            std::lock_guard cacheLock( m_rowCacheMutex );
            m_rowCache.clear();
        }

        if( aTablesToLoad.size() == 0 )
        {
            retired.swap( m_projectTables );
        }
        else
        {
            for( LIBRARY_TABLE_TYPE type : aTablesToLoad )
            {
                if( auto old = m_projectTables.extract( type ) )
                    retired.insert( std::move( old ) );
            }
        }

        wxLogTrace( traceLibraries, "New project path %s is not readable, not loading project tables", aProjectPath );
    }

    // Phase 2: let adapters reconcile their cache against the rebuilt project
    // table. This erases sentinels installed by ProjectTablesChanged() for any
    // nickname that no longer has a project row, so a library removed from the
    // project table stops masking a same-named global library.
    {
        std::scoped_lock lock( m_adaptersMutex );

        for( const std::unique_ptr<LIBRARY_MANAGER_ADAPTER>& adapter : m_adapters | std::views::values )
            adapter->ProjectTablesReloaded( aTablesToLoad );
    }
}


void LIBRARY_MANAGER::ReloadChangedTables( LIBRARY_TABLE_TYPE aType )
{
    auto changed = [aType]( const auto& aTables )
    {
        auto it = aTables.find( aType );

        if( it == aTables.end() || !it->second->DiskChanged() )
            return false;

        wxLogTrace( traceLibraries, "Reloading %s, its file changed after it was loaded", it->second->Path() );
        return true;
    };

    // Opening a dialog must never save, so this skips the PCM maintenance that can
    if( changed( m_tables ) )
        loadGlobalTables( { aType }, false );

    // The dialogs always need a global table to edit, even when its file is missing. Locked in the order
    // loadGlobalTables takes, since a pool thread's Rows() may be walking the map
    {
        std::unique_lock globalTablesLock = LockGlobalTables();
        std::unique_lock tablesLock( m_tablesMutex );

        if( !m_tables.contains( aType ) )
            createEmptyTable( aType, LIBRARY_TABLE_SCOPE::GLOBAL );
    }

    if( changed( m_projectTables ) )
        ReloadTables( LIBRARY_TABLE_SCOPE::PROJECT, { aType } );
}


void LIBRARY_MANAGER::ReloadTables( LIBRARY_TABLE_SCOPE aScope,
                                    std::initializer_list<LIBRARY_TABLE_TYPE> aTablesToLoad )
{
    if( aScope == LIBRARY_TABLE_SCOPE::PROJECT )
    {
        AbortAsyncLoads();
        LoadProjectTables( aTablesToLoad );
    }
    else
    {
        LoadGlobalTables( aTablesToLoad );
    }
}


std::optional<wxString> LIBRARY_MANAGER::GetFullURI( LIBRARY_TABLE_TYPE aType, const wxString& aNickname,
                                                     bool aSubstituted )
{
    if( std::optional<const LIBRARY_TABLE_ROW*> result = GetRow( aType, aNickname ) )
        return GetFullURI( *result, aSubstituted, &Project() );

    return std::nullopt;
}


wxString LIBRARY_MANAGER::GetFullURI( const LIBRARY_TABLE_ROW* aRow, bool aSubstituted,
                                    const PROJECT* aProject )
{
    if( aSubstituted )
        return ExpandEnvVarSubstitutions( aRow->URI(), aProject ? aProject : &Pgm().GetSettingsManager().Prj() );

    return aRow->URI();
}


wxString LIBRARY_MANAGER::ExpandURI( const wxString& aShortURI, const PROJECT& aProject )
{
    wxLogNull doNotLog; // We do our own error reporting; we don't want to hear about missing envvars

    wxFileName path( ExpandEnvVarSubstitutions( aShortURI, &aProject ) );
    path.MakeAbsolute();
    return path.GetFullPath();
}


bool LIBRARY_MANAGER::IsPcmManagedRow( const LIBRARY_TABLE_ROW& aRow )
{
    // PCM_LIB_TRAVERSER stores URIs of the form
    //     ${KICADn_3RD_PARTY}/<category>/<pkgid>/<name>.<ext>
    // where <category> is one of the fixed PCM content folders. Matching this full
    // template is what uniquely identifies a PCM-added row. Matching only the leading
    // ${KICADn_3RD_PARTY} token is not sufficient because users routinely repurpose
    // that env var to point at their own library collection (as they did with
    // KICAD8_3RD_PARTY in earlier versions). A row the user added by hand under their
    // repurposed 3RD_PARTY directory must never be treated as PCM-managed, or the
    // auto-remove pass would silently delete it.
    const wxString& uri = aRow.URI();

    if( !uri.StartsWith( wxS( "${" ) ) )
        return false;

    size_t end = uri.find( wxS( '}' ) );

    if( end == wxString::npos || end <= 2 )
        return false;

    wxString varName = uri.SubString( 2, end - 1 );

    if( !ENV_VAR::IsVersionedEnvVar( varName, wxS( "3RD_PARTY" ) ) )
        return false;

    // PCM_LIB_TRAVERSER always joins the URI with '/', so the token must be followed by a
    // forward slash; a backslash or missing separator (e.g. "${KICAD10_3RD_PARTY}symbols/...")
    // was never emitted by PCM.
    if( end + 1 >= uri.length() || uri[end + 1] != wxS( '/' ) )
        return false;

    // PCM_LIB_TRAVERSER nests libraries at least as <category>/<pkgid>/<library>, so there
    // must be a category folder, at least one package-id folder, and a library leaf, with no
    // empty components. A user library placed directly under the repurposed 3RD_PARTY root
    // (or in a same-named folder with no package level) does not match.
    wxArrayString parts = wxSplit( uri.Mid( end + 2 ), '/', '\0' );

    if( parts.size() < 3 )
        return false;

    for( const wxString& part : parts )
    {
        if( part.IsEmpty() )
            return false;
    }

    wxString category = parts[0];
    wxString leaf = parts.Last();

    // The leaf must carry the category-appropriate library extension over a non-empty stem;
    // a bare extension (e.g. a hidden ".kicad_sym") is never a PCM library and matching it
    // would let the auto-remove pass delete an unrelated file in a same-named folder.
    auto hasLibExtension = [&leaf]( const wxString& aExt )
    {
        return leaf.length() > aExt.length() && leaf.EndsWith( aExt );
    };

    if( category == wxS( "symbols" ) )
        return hasLibExtension( wxS( ".kicad_sym" ) );

    if( category == wxS( "footprints" ) )
        return hasLibExtension( wxS( ".pretty" ) );

    if( category == wxS( "design_blocks" ) )
    {
        static const wxString designBlockExt =
                wxString::Format( wxS( ".%s" ), FILEEXT::KiCadDesignBlockLibPathExtension );

        return hasLibExtension( designBlockExt );
    }

    return false;
}


bool LIBRARY_MANAGER::UrisAreEquivalent( const wxString& aURI1, const wxString& aURI2 )
{
    // Avoid comparing filenames as wxURIs
    if( aURI1.Find( "://" ) != wxNOT_FOUND )
    {
        // found as full path
        return aURI1 == aURI2;
    }
    else
    {
        const wxFileName fn1( aURI1 );
        const wxFileName fn2( aURI2 );

        // This will also test if the file is a symlink so if we are comparing
        // a symlink to the same real file, the comparison will be true.  See
        // wxFileName::SameAs() in the wxWidgets source.

        // found as full path and file name
        return fn1 == fn2;
    }
}


//////  LIBRARY_MANAGER_ADAPTER
///
///


LIBRARY_MANAGER_ADAPTER::LIBRARY_MANAGER_ADAPTER( LIBRARY_MANAGER& aManager ) :
        m_manager( aManager )
{
}


LIBRARY_MANAGER_ADAPTER::~LIBRARY_MANAGER_ADAPTER()
{
}


LIBRARY_MANAGER& LIBRARY_MANAGER_ADAPTER::Manager() const
{
    return m_manager;
}


void LIBRARY_MANAGER_ADAPTER::ProjectChanged()
{
    resetProjectCache();

    // A global row may resolve per project, through ${KIPRJMOD} or a text variable, so load it again where it moved
    extractGlobalEntries(
            [this]( const LIB_DATA& aLib )
            {
                return aLib.global_owner == this && aLib.row && aLib.uri != getUri( aLib.row );
            } );
}


void LIBRARY_MANAGER_ADAPTER::resetProjectCache( bool aCancelPlugins )
{
    abortLoad( aCancelPlugins );

    stopRefreshThreads( m_libraries, m_librariesMutex );

    // Declared before the lock so plugins die after it is released; their worker threads may need it
    std::vector<std::unique_ptr<IO_BASE>> retired;
    std::unique_lock                      lock( m_librariesMutex );

    // Reset entries in place rather than erasing them. Erasing would let
    // fetchIfLoaded() fall through to globalLibs() for any nickname that is
    // shadowed by a project library, defeating the project-over-global
    // precedence enforced by LIBRARY_MANAGER::Rows(). ProjectTablesReloaded()
    // later prunes any sentinels whose nicknames are no longer in the rebuilt
    // project table, so stale shadowing cannot persist.
    for( auto& entry : m_libraries )
    {
        retired.push_back( std::move( entry.second.plugin ) );
        entry.second = LIB_DATA{};
    }
}


void LIBRARY_MANAGER_ADAPTER::AbortAsyncLoad( bool aCancelPlugins )
{
    abortLoad( aCancelPlugins );
}


void LIBRARY_MANAGER_ADAPTER::RestartAsyncLoad()
{
    // Blocking, since a lost try-lock would leave the cancelled libraries with nothing to restart them
    std::lock_guard lock( m_loadMutex );

    if( m_rearmPending )
        asyncLoadLocked();
}


void LIBRARY_MANAGER_ADAPTER::LeakCachesAtExit()
{
    // Else a load still running could publish a plugin after the marking below
    abortLoad( true );

    {
        std::shared_lock lock( m_librariesMutex );

        for( LIB_DATA& lib : m_libraries | std::views::values )
        {
            if( lib.plugin )
                lib.plugin->LeakCacheAtExit();
        }
    }

    // Still held only when a global table reload threw part way
    for( GLOBAL_ENTRY& entry : m_heldGlobalLibs )
    {
        if( entry.mapped().plugin )
            entry.mapped().plugin->LeakCacheAtExit();
    }

    std::shared_lock lock( globalLibsMutex() );

    for( LIB_DATA& lib : globalLibs() | std::views::values )
    {
        if( lib.global_owner == this && lib.plugin )
            lib.plugin->LeakCacheAtExit();
    }
}


bool LIBRARY_MANAGER_ADAPTER::handles( std::initializer_list<LIBRARY_TABLE_TYPE> aTables ) const
{
    return aTables.size() == 0 || std::ranges::find( aTables, Type() ) != aTables.end();
}


void LIBRARY_MANAGER_ADAPTER::GlobalTablesChanged( std::initializer_list<LIBRARY_TABLE_TYPE> aChangedTables )
{
    if( !handles( aChangedTables ) )
        return;

    // A cancelled load is queued again by GlobalTablesReloaded()
    abortLoad( true );

    stopRefreshThreads( globalLibs(), globalLibsMutex() );

    std::vector<GLOBAL_ENTRY> retired = extractGlobalEntries(
            []( const LIB_DATA& )
            {
                return true;
            } );

    for( GLOBAL_ENTRY& entry : retired )
    {
        const LIB_DATA& lib = entry.mapped();

        // A table dialog may have assigned over lib.row already, so it is not read. A library built from other
        // libraries is never held, since they may change under it
        if( lib.global_owner == this && lib.status.load_status == LOAD_STATUS::LOADED && lib.plugin
            && !lib.plugin->UsesOtherLibraries() )
        {
            m_heldGlobalLibs.push_back( std::move( entry ) );
        }
    }
}


void LIBRARY_MANAGER_ADAPTER::GlobalTablesReloaded( std::initializer_list<LIBRARY_TABLE_TYPE> aChangedTables )
{
    // URI expansion below reads project data that only the main thread may touch
    wxASSERT( wxIsMainThread() );

    if( !handles( aChangedTables ) )
        return;

    PROF_TIMER timer;

    std::map<wxString, LIBRARY_TABLE_ROW*> rows;

    for( LIBRARY_TABLE_ROW* row : Rows( LIBRARY_TABLE_SCOPE::GLOBAL, true ) )
        rows[row->Nickname()] = row;

    // Declared before the lock so the entries left in it die after it is released
    std::vector<GLOBAL_ENTRY> held = std::exchange( m_heldGlobalLibs, {} );
    std::vector<GLOBAL_ENTRY> kept;

    std::vector<std::pair<size_t, LIBRARY_TABLE_ROW*>> candidates;

    for( size_t ii = 0; ii < held.size(); ++ii )
    {
        const LIB_DATA& lib = held[ii].mapped();
        auto            it = rows.find( held[ii].key() );

        // A changed path variable moves a library without touching its row
        if( it != rows.end() && sourceOf( *it->second ) == lib.loaded_from && getUri( it->second ) == lib.uri )
            candidates.emplace_back( ii, it->second );
    }

    // Stamping reads every file of every held library, which takes many seconds one library at a time. Not the
    // pool, whose loading workers free up only once the whole preload is done
    std::vector<char>   unchanged( candidates.size(), 0 );
    std::atomic<size_t> next = 0;

    auto stamp = [&]()
    {
        for( size_t ii = next++; ii < candidates.size(); ii = next++ )
        {
            const LIB_DATA& lib = held[candidates[ii].first].mapped();
            unchanged[ii] = LIBRARY_MANAGER::FileStamp( lib.uri ) == lib.file_stamp;
        }
    };

    {
        std::vector<std::future<void>> stampers;
        size_t count = std::min<size_t>( std::max( 1u, std::thread::hardware_concurrency() ), candidates.size() );

        try
        {
            for( size_t ii = 0; ii < count; ++ii )
                stampers.push_back( std::async( std::launch::async, stamp ) );
        }
        catch( const std::system_error& )
        {
            // Out of threads, so this one takes whatever the started workers leave
            stamp();
        }

        for( std::future<void>& stamper : stampers )
            stamper.get();
    }

    for( size_t ii = 0; ii < candidates.size(); ++ii )
    {
        if( !unchanged[ii] )
            continue;

        GLOBAL_ENTRY& entry = held[candidates[ii].first];
        entry.mapped().row = candidates[ii].second;
        kept.push_back( std::move( entry ) );
    }

    wxLogTrace( traceLibraries, "GlobalTablesReloaded: kept %zu of %zu held libraries, stamped in %.0f ms", kept.size(),
                held.size(), timer.msecs() );

    {
        std::unique_lock lock( globalLibsMutex() );

        for( GLOBAL_ENTRY& entry : kept )
        {
            // Another manager's adapter may have loaded the library again in the meantime
            if( auto result = globalLibs().insert( std::move( entry ) ); !result.inserted )
                held.push_back( std::move( result.node ) );
        }
    }

    RestartAsyncLoad();
}


std::vector<LIBRARY_MANAGER_ADAPTER::GLOBAL_ENTRY>
LIBRARY_MANAGER_ADAPTER::extractGlobalEntries( const std::function<bool( const LIB_DATA& )>& aPredicate )
{
    std::vector<GLOBAL_ENTRY> extracted;
    std::unique_lock          lock( globalLibsMutex() );

    for( auto it = globalLibs().begin(); it != globalLibs().end(); )
    {
        if( aPredicate( it->second ) )
            extracted.push_back( globalLibs().extract( it++ ) );
        else
            ++it;
    }

    return extracted;
}


void LIBRARY_MANAGER_ADAPTER::evictOwnedGlobalEntries()
{
    abortLoad( true );

    stopRefreshThreads( globalLibs(), globalLibsMutex(),
                        [this]( const wxString&, const LIB_DATA& aLib )
                        {
                            return aLib.global_owner == this;
                        } );

    // Drop entries this adapter owns, identified by global_owner rather than the row pointer,
    // which another manager could reuse at the same address after this manager frees its tables.
    extractGlobalEntries(
            [this]( const LIB_DATA& aLib )
            {
                return aLib.global_owner == this;
            } );
}


void LIBRARY_MANAGER_ADAPTER::retireAllLibraries()
{
    abortLoad( true );

    stopRefreshThreads( m_libraries, m_librariesMutex );

    stopRefreshThreads( globalLibs(), globalLibsMutex(),
                        [this]( const wxString&, const LIB_DATA& aLib )
                        {
                            return aLib.global_owner == this;
                        } );

    resetProjectCache( true );
    evictOwnedGlobalEntries();
}


void LIBRARY_MANAGER_ADAPTER::stopRefreshThreads(
        std::map<wxString, LIB_DATA>& aLibs, std::shared_mutex& aMutex,
        const std::function<bool( const wxString& aNickname, const LIB_DATA& aLib )>& aRetiring )
{
    std::vector<IO_BASE*> plugins;

    {
        std::shared_lock lock( aMutex );

        for( const auto& [nickname, lib] : aLibs )
        {
            if( lib.plugin && ( !aRetiring || aRetiring( nickname, lib ) ) )
                plugins.push_back( lib.plugin.get() );
        }
    }

    // Unlocked as a refresh thread may wait on aMutex; the pointers stay valid since only this thread retires plugins
    for( IO_BASE* plugin : plugins )
        plugin->StopBackgroundRefresh();
}


void LIBRARY_MANAGER_ADAPTER::ProjectTablesChanged( std::initializer_list<LIBRARY_TABLE_TYPE> aChangedTables )
{
    if( !handles( aChangedTables ) )
        return;

    resetProjectCache();
}


void LIBRARY_MANAGER_ADAPTER::ProjectTablesReloaded(
        std::initializer_list<LIBRARY_TABLE_TYPE> aChangedTables )
{
    if( !handles( aChangedTables ) )
        return;

    // Erase sentinels installed by resetProjectCache() for nicknames that no
    // longer appear in the rebuilt project table. Without this, a library
    // removed from the project would remain masked in m_libraries and hide a
    // same-named global library from HasLibrary() / fetchIfLoaded() / etc.
    // GetRow() is safe to call here: loadTables() reset m_rowCache before
    // building the new table, and async loads were aborted in phase 1.
    auto pruned =
            [this]( const wxString& aNickname )
            {
                return !m_manager.GetRow( Type(), aNickname, LIBRARY_TABLE_SCOPE::PROJECT ).has_value();
            };

    stopRefreshThreads( m_libraries, m_librariesMutex,
                        [&]( const wxString& aNickname, const LIB_DATA& )
                        {
                            return pruned( aNickname );
                        } );

    // Declared before the lock so any plugin loaded since the reset dies after it is released
    std::vector<std::map<wxString, LIB_DATA>::node_type> retired;
    std::unique_lock                                     lock( m_librariesMutex );

    for( auto it = m_libraries.begin(); it != m_libraries.end(); )
    {
        if( pruned( it->first ) )
            retired.push_back( m_libraries.extract( it++ ) );
        else
            ++it;
    }
}


void LIBRARY_MANAGER_ADAPTER::CheckTableRow( LIBRARY_TABLE_ROW& aRow )
{
    // A disabled row is never used; skip validation so a disabled unreachable HTTP backend
    // can't stall the library table dialog, and clear any stale error from an earlier check
    if( aRow.Disabled() )
    {
        aRow.SetOk( true );
        aRow.SetErrorDescription( wxEmptyString );
        return;
    }

    // Testing is expensive; skip it if we already have a library with the same
    // nickname and URI as the row under test
    if( std::optional<LIB_DATA*> libData = fetchIfLoaded( aRow.Nickname() ) )
    {
        const LIBRARY_TABLE_ROW* loadedRow = ( *libData )->row;

        if( loadedRow->URI() == aRow.URI() && loadedRow->Type() == aRow.Type() )
        {
            aRow.SetOk( loadedRow->IsOk() );
            return;
        }
    }

    abortLoad();

    LIBRARY_RESULT<IO_BASE*> plugin = createPlugin( &aRow );

    if( plugin.has_value() )
    {
        LIB_DATA lib;
        lib.row = &aRow;
        lib.plugin.reset( *plugin );

        std::optional<LIB_STATUS> status = CheckLibrary( &lib );

        if( status.has_value() )
        {
            aRow.SetOk( status.value().load_status == LOAD_STATUS::LOADED );

            if( status.value().error.has_value() )
                aRow.SetErrorDescription( status.value().error.value().message );
        }
    }
    else if( plugin.error().message == LIBRARY_TABLE_OK().message )
    {
        aRow.SetOk( true );
        aRow.SetErrorDescription( wxEmptyString );
    }
    else
    {
        aRow.SetOk( false );
        aRow.SetErrorDescription( plugin.error().message );
    }
}



LIBRARY_TABLE* LIBRARY_MANAGER_ADAPTER::GlobalTable() const
{
    wxCHECK( m_manager.Table( Type(), LIBRARY_TABLE_SCOPE::GLOBAL ), nullptr );
    return *m_manager.Table( Type(), LIBRARY_TABLE_SCOPE::GLOBAL );
}


std::optional<LIBRARY_TABLE*> LIBRARY_MANAGER_ADAPTER::ProjectTable() const
{
    return m_manager.Table( Type(), LIBRARY_TABLE_SCOPE::PROJECT );
}


std::optional<wxString> LIBRARY_MANAGER_ADAPTER::FindLibraryByURI( const wxString& aURI ) const
{
    for( const LIBRARY_TABLE_ROW* row : m_manager.Rows( Type() ) )
    {
        if( LIBRARY_MANAGER::UrisAreEquivalent( LIBRARY_MANAGER::GetFullURI( row, true, &m_manager.Project() ), aURI ) )
            return row->Nickname();
    }

    return std::nullopt;
}


std::vector<wxString> LIBRARY_MANAGER_ADAPTER::GetLibraryNames() const
{
    std::vector<wxString> ret;
    std::vector<LIBRARY_TABLE_ROW*> rows = m_manager.Rows( Type() );

    wxLogTrace( traceLibraries, "GetLibraryNames: checking %zu rows from table", rows.size() );

    for( const LIBRARY_TABLE_ROW* row : rows )
    {
        wxString nickname = row->Nickname();
        std::optional<const LIB_DATA*> loaded = fetchIfLoaded( nickname );

        if( loaded )
            ret.emplace_back( nickname );
    }

    StrNumSort( ret, CMP_T::IGNORE_CASE );

    wxLogTrace( traceLibraries, "GetLibraryNames: returning %zu of %zu libraries", ret.size(), rows.size() );
    return ret;
}


bool LIBRARY_MANAGER_ADAPTER::HasLibrary( const wxString& aNickname, bool aCheckEnabled ) const
{
    std::optional<const LIB_DATA*> r = fetchIfLoaded( aNickname );

    if( r.has_value() )
        return !aCheckEnabled || !r.value()->row->Disabled();

    return false;
}


bool LIBRARY_MANAGER_ADAPTER::DeleteLibrary( const wxString& aNickname )
{
    if( LIBRARY_RESULT<LIB_DATA*> result = loadIfNeeded( aNickname ); result.has_value() )
    {
        LIB_DATA* data = *result;
        std::map<std::string, UTF8> options = data->row->GetOptionsMap();

        // Serialize cache teardown against readers. loadIfNeeded() already dropped the manager lock
        // (manager > pluginMutex).
        std::lock_guard pluginGuard( pluginMutex( aNickname ) );

        try
        {
            return data->plugin->DeleteLibrary( getUri( data->row ), &options );
        }
        catch( ... )
        {
            return false;
        }
    }

    return false;
}


std::optional<wxString> LIBRARY_MANAGER_ADAPTER::GetLibraryDescription( const wxString& aNickname ) const
{
    if( std::optional<const LIB_DATA*> optRow = fetchIfLoaded( aNickname ); optRow )
        return ( *optRow )->row->Description();

    return std::nullopt;
}


std::vector<LIBRARY_TABLE_ROW*> LIBRARY_MANAGER_ADAPTER::Rows( LIBRARY_TABLE_SCOPE aScope,
                                                               bool aIncludeInvalid ) const
{
    return m_manager.Rows( Type(), aScope, aIncludeInvalid );
}


std::optional<LIBRARY_TABLE_ROW*> LIBRARY_MANAGER_ADAPTER::GetRow( const wxString &aNickname,
                                                                   LIBRARY_TABLE_SCOPE aScope ) const
{
    return m_manager.GetRow( Type(), aNickname, aScope );
}


std::optional<LIBRARY_TABLE_ROW*> LIBRARY_MANAGER_ADAPTER::FindRowByURI(
        const wxString& aUri,
        LIBRARY_TABLE_SCOPE aScope ) const
{
    return m_manager.FindRowByURI( Type(), aUri, aScope );
}


void LIBRARY_MANAGER_ADAPTER::withPlugin( const LOADING_KEY& aKey, const std::function<void( IO_BASE& )>& aAction )
{
    const bool global = aKey.second == LIBRARY_TABLE_SCOPE::GLOBAL;

    std::map<wxString, LIB_DATA>& libs = global ? globalLibs() : m_libraries;

    // A plugin leaves the map only under the exclusive lock, so it stays alive for the call
    std::shared_lock lock( global ? globalLibsMutex() : m_librariesMutex );

    if( auto it = libs.find( aKey.first ); it != libs.end() && it->second.plugin )
        aAction( *it->second.plugin );
}


std::vector<LIBRARY_MANAGER_ADAPTER::LOADING_KEY> LIBRARY_MANAGER_ADAPTER::loadingSnapshot()
{
    std::lock_guard lock( m_loadingMutex );
    return std::vector<LOADING_KEY>( m_loading.begin(), m_loading.end() );
}


void LIBRARY_MANAGER_ADAPTER::cancelLoadingPlugins( const std::vector<LOADING_KEY>& aSnapshot )
{
    for( const LOADING_KEY& key : aSnapshot )
    {
        withPlugin( key,
                    []( IO_BASE& aPlugin )
                    {
                        aPlugin.CancelLoad();
                    } );
    }
}


void LIBRARY_MANAGER_ADAPTER::resumeLoadingPlugins( const std::vector<LOADING_KEY>& aCancelled )
{
    for( const LOADING_KEY& key : aCancelled )
    {
        withPlugin( key,
                    []( IO_BASE& aPlugin )
                    {
                        aPlugin.ResumeLoad();
                    } );
    }
}


void LIBRARY_MANAGER_ADAPTER::abortLoad( bool aCancelPlugins )
{
    {
        std::lock_guard lock( m_loadMutex );

        // Only abortLoad sets m_abort, so a ready future has worked through its whole queue
        std::erase_if( m_futures,
                       []( std::future<void>& aFuture )
                       {
                           return aFuture.valid() && aFuture.wait_for( 0s ) == std::future_status::ready;
                       } );

        if( m_futures.empty() )
            return;

        wxLogTrace( traceLibraries, "Aborting library load..." );
        m_abort.store( true );

        if( aCancelPlugins )
        {
            m_cancelling.store( true );
            m_rearmPending = true;

            // Bumped after the flags, so a load that reads the new generation also reads the cancel
            m_abortGeneration.fetch_add( 1 );
        }
    }

    // The snapshot follows m_cancelling, so a worker that lists itself later sees the flag instead
    struct ABORT_SCOPE
    {
        LIBRARY_MANAGER_ADAPTER& adapter;
        std::vector<LOADING_KEY> cancelled;

        // Joins and resets on every exit, so a throwing cancel cannot leave m_abort set or a plugin cancelled
        ~ABORT_SCOPE()
        {
            adapter.BlockUntilLoaded();
            adapter.resumeLoadingPlugins( cancelled );
            wxLogTrace( traceLibraries, "Aborted" );

            std::lock_guard lock( adapter.m_loadMutex );
            adapter.m_abort.store( false );
            adapter.m_cancelling.store( false );
            adapter.m_futures.clear();
            adapter.m_loadTotal.store( 0 );
            adapter.m_loadCount.store( 0 );
        }
    } scope{ *this, {} };

    if( aCancelPlugins )
        scope.cancelled = loadingSnapshot();

    cancelLoadingPlugins( scope.cancelled );
}


std::optional<float> LIBRARY_MANAGER_ADAPTER::AsyncLoadProgress() const
{
    size_t total = m_loadTotal.load();

    if( total == 0 )
        return std::nullopt;

    size_t loaded = m_loadCount.load();
    return loaded / static_cast<float>( total );
}


bool LIBRARY_MANAGER_ADAPTER::RunPreload( PROGRESS_REPORTER& aReporter, std::atomic_bool& aAbort )
{
    constexpr std::chrono::milliseconds interval( 150 );

    uint64_t generation = 0;

    // Waits for the load lock, since a dropped try-lock would read as a finished load
    auto queue =
            [&]()
            {
                std::unique_lock globalTablesLock = m_manager.LockGlobalTables();
                std::lock_guard  loadLock( m_loadMutex );

                generation = m_manager.GlobalTablesGeneration();
                asyncLoadLocked();
            };

    queue();

    while( !aAbort.load() )
    {
        std::this_thread::sleep_for( interval );

        std::optional<float> progress = AsyncLoadProgress();
        aReporter.SetCurrentProgress( progress.value_or( 1 ) );

        if( progress.value_or( 1 ) < 1 )
            continue;

        // A global reload resets the count when it cancels the load, so queue the new rows instead of finishing
        if( m_manager.GlobalTablesGeneration() != generation )
        {
            queue();
            continue;
        }

        // Workers can still be retiring once the count reaches the total
        BlockUntilLoaded();
        return true;
    }

    aAbort.store( false );

    // Plugins that can end a load early do so instead of being waited out
    AbortAsyncLoad( true );
    return false;
}


void LIBRARY_MANAGER_ADAPTER::BlockUntilLoaded()
{
    wxLogTrace( traceLibraries, "BlockUntilLoaded: entry, acquiring m_loadMutex" );
    std::unique_lock<std::mutex> asyncLock( m_loadMutex );

    wxLogTrace( traceLibraries, "BlockUntilLoaded: waiting on %zu futures", m_futures.size() );

    for( const std::future<void>& future : m_futures )
        future.wait();

    wxLogTrace( traceLibraries, "BlockUntilLoaded: all futures complete, loadCount=%zu, loadTotal=%zu",
                m_loadCount.load(), m_loadTotal.load() );
}


bool LIBRARY_MANAGER_ADAPTER::IsLibraryLoaded( const wxString& aNickname )
{
    {
        std::shared_lock lock( m_librariesMutex );

        if( auto it = m_libraries.find( aNickname ); it != m_libraries.end() )
            return it->second.status.load_status == LOAD_STATUS::LOADED;
    }

    {
        std::shared_lock lock( globalLibsMutex() );

        if( auto it = globalLibs().find( aNickname ); it != globalLibs().end() )
            return it->second.status.load_status == LOAD_STATUS::LOADED;
    }

    return false;
}


std::optional<LIBRARY_ERROR> LIBRARY_MANAGER_ADAPTER::LibraryError( const wxString& aNickname ) const
{
    {
        std::shared_lock lock( m_librariesMutex );

        if( auto it = m_libraries.find( aNickname ); it != m_libraries.end() )
            return it->second.status.error;
    }

    {
        std::shared_lock lock( globalLibsMutex() );

        if( auto it = globalLibs().find( aNickname ); it != globalLibs().end() )
            return it->second.status.error;
    }

    return std::nullopt;
}


std::vector<std::pair<wxString, LIB_STATUS>> LIBRARY_MANAGER_ADAPTER::GetLibraryStatuses() const
{
    std::vector<std::pair<wxString, LIB_STATUS>> ret;

    for( const LIBRARY_TABLE_ROW* row : m_manager.Rows( Type() ) )
    {
        if( row->Disabled() )
            continue;

        if( std::optional<LIB_STATUS> result = GetLibraryStatus( row->Nickname() ) )
        {
            ret.emplace_back( std::make_pair( row->Nickname(), *result ) );
        }
        else
        {
            // The row came from the library table, so the missing entry means the async
            // preload has not reached it yet (or was pre-empted by a project change), not
            // that the library is absent. Reporting a load error here surfaces a spurious
            // error indicator while background loading races schematic auto-open. Genuine
            // failures carry their own LOAD_ERROR entry, and the library still loads on
            // demand, so report it as not-yet-loaded instead.
            ret.emplace_back( std::make_pair( row->Nickname(),
                                              LIB_STATUS( { .load_status = LOAD_STATUS::INVALID } ) ) );
        }
    }

    return ret;
}


std::vector<KI_ERROR> LIBRARY_MANAGER_ADAPTER::GetLibraryLoadErrors() const
{
    std::vector<KI_ERROR> errors;

    for( const auto& [nickname, status] : GetLibraryStatuses() )
    {
        if( status.load_status == LOAD_STATUS::LOAD_ERROR && status.error )
        {
            wxString title = status.error->message.BeforeFirst( '\n' );
            title.StartsWith( wxS( "IO_ERROR: " ), &title );
            errors.emplace_back(
                    KI_ERROR( RPT_SEVERITY_ERROR, wxString::Format( _( "Error loading library '%s'" ), nickname ) )
                            .SetDescription( title )
#ifdef DEBUG
                            .SetDebugText( status.error->details )
#endif
                            );
        }
    }

    return errors;
}


std::optional<LIB_STATUS> LIBRARY_MANAGER_ADAPTER::LoadLibraryEntry( const wxString& aNickname )
{
    LIBRARY_RESULT<LIB_DATA*> result = loadIfNeeded( aNickname );

    if( result.has_value() )
        return LoadOne( *result );

    return std::nullopt;
}


bool LIBRARY_MANAGER_ADAPTER::LoadEnabledLibrary( const wxString& aNickname )
{
    std::optional<LIBRARY_TABLE_ROW*> row = GetRow( aNickname );

    if( !row || ( *row )->Disabled() )
        return false;

    // HasLibrary follows the project row's precedence, where IsLibraryLoaded can answer for a shadowed global
    if( !HasLibrary( aNickname ) )
        LoadLibraryEntry( aNickname );

    return HasLibrary( aNickname );
}


void LIBRARY_MANAGER_ADAPTER::ReloadLibraryEntry( const wxString& aNickname, LIBRARY_TABLE_SCOPE aScope )
{
    // Drain the async load before erasing, else a worker mid-enumerate writes status through the
    // freed LIB_DATA (every other invalidator already does this).
    abortLoad( true );

    auto reloadScope =
            [&]( LIBRARY_TABLE_SCOPE aScopeToReload, std::map<wxString, LIB_DATA>& aTarget,
                 std::shared_mutex& aMutex )
            {
                bool                                    wasLoaded = false;
                std::map<wxString, LIB_DATA>::node_type retired;

                {
                    std::unique_lock lock( aMutex );
                    auto it = aTarget.find( aNickname );

                    if( it != aTarget.end() && it->second.plugin )
                    {
                        wasLoaded = true;
                        retired = aTarget.extract( it );
                    }
                }

                // Destroyed unlocked since the plugin's worker thread may be blocked on aMutex
                retired = {};

                if( wasLoaded )
                {
                    LIBRARY_RESULT<LIB_DATA*> result = loadFromScope( aNickname, aScopeToReload, aTarget, aMutex );

                    if( result.has_value() && *result )
                    {
                        LoadOne( *result );
                    }
                    else if( !result.has_value() )
                    {
                        wxLogTrace( traceLibraries, "ReloadLibraryEntry: failed to reload %s (%s): %s",
                                    aNickname, magic_enum::enum_name( aScopeToReload ),
                                    result.error().message );
                    }
                }
            };

    switch( aScope )
    {
    case LIBRARY_TABLE_SCOPE::GLOBAL:
        reloadScope( LIBRARY_TABLE_SCOPE::GLOBAL, globalLibs(), globalLibsMutex() );
        break;

    case LIBRARY_TABLE_SCOPE::PROJECT:
        reloadScope( LIBRARY_TABLE_SCOPE::PROJECT, m_libraries, m_librariesMutex );
        break;

    case LIBRARY_TABLE_SCOPE::BOTH:
    case LIBRARY_TABLE_SCOPE::UNINITIALIZED:
        reloadScope( LIBRARY_TABLE_SCOPE::PROJECT, m_libraries, m_librariesMutex );
        reloadScope( LIBRARY_TABLE_SCOPE::GLOBAL, globalLibs(), globalLibsMutex() );
        break;
    }

    // Both scopes are swapped by now, so the cancelled libraries can be queued again
    RestartAsyncLoad();
}


bool LIBRARY_MANAGER_ADAPTER::IsWritable( const wxString& aNickname ) const
{
    if( std::optional<const LIB_DATA*> result = fetchIfLoaded( aNickname ) )
    {
        const LIB_DATA* rowData = *result;

        // IsLibraryWritable() may rebuild the cache via validateCache(); serialize against readers.
        // fetchIfLoaded() already dropped the manager lock.
        std::lock_guard pluginGuard( pluginMutex( aNickname ) );

        return rowData->plugin->IsLibraryWritable( getUri( rowData->row ) );
    }

    return false;
}


bool LIBRARY_MANAGER_ADAPTER::CreateLibrary( const wxString& aNickname, LIBRARY_TABLE_SCOPE aScope )
{
    LIBRARY_RESULT<LIB_DATA*> result;

    switch( aScope )
    {
    case LIBRARY_TABLE_SCOPE::PROJECT:
        result = loadFromScope( aNickname, LIBRARY_TABLE_SCOPE::PROJECT, m_libraries, m_librariesMutex );
        break;

    case LIBRARY_TABLE_SCOPE::GLOBAL:
        result = loadFromScope( aNickname, LIBRARY_TABLE_SCOPE::GLOBAL, globalLibs(), globalLibsMutex() );
        break;

    case LIBRARY_TABLE_SCOPE::BOTH:
    case LIBRARY_TABLE_SCOPE::UNINITIALIZED:
    default:
        result = loadIfNeeded( aNickname );
        break;
    }

    if( result.has_value() && *result )
    {
        LIB_DATA* data = *result;
        std::map<std::string, UTF8> options = data->row->GetOptionsMap();

        // Serialize cache replacement against readers; loadIfNeeded() already dropped the manager lock.
        std::lock_guard pluginGuard( pluginMutex( aNickname ) );

        try
        {
            data->plugin->CreateLibrary( getUri( data->row ), &options );
            return true;
        }
        catch( const IO_ERROR& ioe )
        {
            wxLogTrace( traceLibraries, "CreateLibrary: IO_ERROR for %s: %s",
                        aNickname, ioe.What() );
            return false;
        }
        catch( const std::exception& e )
        {
            wxLogTrace( traceLibraries, "CreateLibrary: std::exception for %s: %s",
                        aNickname, e.what() );
            return false;
        }
    }

    wxLogTrace( traceLibraries, "CreateLibrary: library row '%s' not found", aNickname );
    return false;
}


wxString LIBRARY_MANAGER_ADAPTER::getUri( const LIBRARY_TABLE_ROW* aRow ) const
{
    return LIBRARY_MANAGER::ExpandURI( aRow->URI(), m_manager.Project() );
}


std::optional<const LIB_DATA*> LIBRARY_MANAGER_ADAPTER::fetchIfLoaded( const wxString& aNickname ) const
{
    {
        std::shared_lock lock( m_librariesMutex );

        if( auto it = m_libraries.find( aNickname ); it != m_libraries.end() )
        {
            if( it->second.status.load_status == LOAD_STATUS::LOADED )
                return &it->second;

            return std::nullopt;
        }
    }

    if( m_manager.GetRow( Type(), aNickname, LIBRARY_TABLE_SCOPE::PROJECT ) )
        return std::nullopt; // project row exists but is not loaded

    {
        std::shared_lock lock( globalLibsMutex() );

        if( auto it = globalLibs().find( aNickname ); it != globalLibs().end() )
        {
            if( it->second.status.load_status == LOAD_STATUS::LOADED )
                return &it->second;

            return std::nullopt;
        }
    }

    return std::nullopt;
}


std::optional<LIB_DATA*> LIBRARY_MANAGER_ADAPTER::fetchIfLoaded( const wxString& aNickname )
{
    {
        std::shared_lock lock( m_librariesMutex );

        if( auto it = m_libraries.find( aNickname ); it != m_libraries.end() )
        {
            if( it->second.status.load_status == LOAD_STATUS::LOADED )
                return &it->second;

            return std::nullopt;
        }
    }

    if( m_manager.GetRow( Type(), aNickname, LIBRARY_TABLE_SCOPE::PROJECT ) )
        return std::nullopt; // project row exists but is not loaded

    {
        std::shared_lock lock( globalLibsMutex() );

        if( auto it = globalLibs().find( aNickname ); it != globalLibs().end() )
        {
            if( it->second.status.load_status == LOAD_STATUS::LOADED )
                return &it->second;

            return std::nullopt;
        }
    }

    return std::nullopt;
}


LIBRARY_RESULT<LIB_DATA*> LIBRARY_MANAGER_ADAPTER::loadFromScope( const wxString& aNickname, LIBRARY_TABLE_SCOPE aScope,
                                                                  std::map<wxString, LIB_DATA>& aTarget,
                                                                  std::shared_mutex& aMutex, const wxString* aUri )
{
    bool present = false;

    {
        std::shared_lock lock( aMutex );
        present = aTarget.contains( aNickname ) && aTarget.at( aNickname ).plugin;
    }

    if( !present )
    {
        if( auto result = m_manager.GetRow( Type(), aNickname, aScope ) )
        {
            const LIBRARY_TABLE_ROW* row = *result;
            wxLogTrace( traceLibraries, "Library %s (%s) not yet loaded, will attempt...",
                        aNickname, magic_enum::enum_name( aScope ) );

            if( LIBRARY_RESULT<IO_BASE*> plugin = createPlugin( row ); plugin.has_value() )
            {
                wxString uri = aUri ? *aUri : getUri( row );

                // Taken before the plugin reads anything, so a rewrite in between only costs a reload. Only a global
                // library is held across reloads
                size_t stamp = aScope == LIBRARY_TABLE_SCOPE::GLOBAL ? LIBRARY_MANAGER::FileStamp( uri ) : 0;

                // Declared before the lock so a losing candidate dies unlocked; its worker may need the mutex
                std::unique_ptr<IO_BASE> candidate( *plugin );
                std::unique_lock         lock( aMutex );
                LIB_DATA&                slot = aTarget[row->Nickname()];

                // Another creator may have installed a plugin while the lock was released
                if( !slot.plugin )
                {
                    slot.status.load_status = LOAD_STATUS::LOADING;
                    slot.row = row;
                    slot.uri = uri;
                    slot.loaded_from = sourceOf( *row );
                    slot.file_stamp = stamp;
                    slot.plugin = std::move( candidate );

                    if( aScope == LIBRARY_TABLE_SCOPE::GLOBAL )
                        slot.global_owner = this;
                }

                return &slot;
            }
            else
            {
                return tl::unexpected( plugin.error() );
            }
        }

        return nullptr;
    }

    std::shared_lock lock( aMutex );
    return &aTarget.at( aNickname );
}


LIBRARY_RESULT<LIB_DATA*> LIBRARY_MANAGER_ADAPTER::loadIfNeeded( const wxString& aNickname, const wxString* aUri )
{
    LIBRARY_RESULT<LIB_DATA*> result =
            loadFromScope( aNickname, LIBRARY_TABLE_SCOPE::PROJECT, m_libraries, m_librariesMutex, aUri );

    if( !result.has_value() || *result )
        return result;

    result = loadFromScope( aNickname, LIBRARY_TABLE_SCOPE::GLOBAL, globalLibs(), globalLibsMutex(), aUri );

    if( !result.has_value() || *result )
        return result;

    wxString msg = wxString::Format( _( "Library %s not found" ), aNickname );
    return tl::unexpected( LIBRARY_ERROR( msg ) );
}


size_t LIBRARY_MANAGER_ADAPTER::LoadedFileStamp( const wxString& aNickname ) const
{
    {
        std::shared_lock lock( m_librariesMutex );

        if( auto it = m_libraries.find( aNickname ); it != m_libraries.end() )
            return it->second.file_stamp;
    }

    std::shared_lock lock( globalLibsMutex() );

    if( auto it = globalLibs().find( aNickname ); it != globalLibs().end() )
        return it->second.file_stamp;

    return 0;
}


std::optional<LIB_STATUS> LIBRARY_MANAGER_ADAPTER::GetLibraryStatus( const wxString& aNickname ) const
{
    {
        std::shared_lock lock( m_librariesMutex );

        if( auto it = m_libraries.find( aNickname ); it != m_libraries.end() )
            return it->second.status;
    }

    {
        std::shared_lock lock( globalLibsMutex() );

        if( auto it = globalLibs().find( aNickname ); it != globalLibs().end() )
            return it->second.status;
    }

    return std::nullopt;
}


void LIBRARY_MANAGER_ADAPTER::AsyncLoad()
{
    // Waits out a global reload on another thread, which frees the rows this would queue
    std::unique_lock globalTablesLock = m_manager.LockGlobalTables();
    std::unique_lock<std::mutex> asyncLock( m_loadMutex, std::try_to_lock );

    if( !asyncLock )
        return;

    asyncLoadLocked();
}


void LIBRARY_MANAGER_ADAPTER::asyncLoadLocked()
{
    std::erase_if( m_futures,
                   []( std::future<void>& aFuture )
                   {
                       return aFuture.valid()
                              && aFuture.wait_for( 0s ) == std::future_status::ready;
                   } );

    if( !m_futures.empty() )
    {
        wxLogTrace( traceLibraries, "Cannot AsyncLoad, futures from a previous call remain!" );
        return;
    }

    std::vector<LIBRARY_TABLE_ROW*> rows = m_manager.Rows( Type() );

    m_loadTotal.store( rows.size() );
    m_loadCount.store( 0 );

    if( rows.empty() )
    {
        wxLogTrace( traceLibraries, "AsyncLoad: no libraries left to load; exiting" );
        m_rearmPending = false;
        return;
    }

    thread_pool& tp = GetKiCadThreadPool();

    auto check =
            [&]( const wxString& aLib, std::map<wxString, LIB_DATA>& aMap, std::shared_mutex& aMutex )
            {
                std::shared_lock lock( aMutex );

                if( auto it = aMap.find( aLib ); it != aMap.end() )
                {
                    LOAD_STATUS status = it->second.status.load_status;

                    if( status == LOAD_STATUS::LOADED || status == LOAD_STATUS::LOADING )
                        return true;
                }

                return false;
            };

    // Collect work items with pre-resolved URIs. URI expansion accesses PROJECT data
    // (text variables, env vars) that is not thread-safe, so resolve on the calling thread.
    auto workQueue = std::make_shared<std::vector<LOAD_WORK>>();
    workQueue->reserve( rows.size() );

    for( const LIBRARY_TABLE_ROW* row : rows )
    {
        wxString nickname = row->Nickname();
        LIBRARY_TABLE_SCOPE scope = row->Scope();

        // Disabled libraries must never be contacted; skipping here keeps a broken or slow
        // backend (e.g. an unreachable HTTP library) from blocking startup loads
        if( row->Disabled() )
        {
            m_loadTotal.fetch_sub( 1 );
            continue;
        }

        if( check( nickname, m_libraries, m_librariesMutex ) )
        {
            m_loadTotal.fetch_sub( 1 );
            continue;
        }

        if( check( nickname, globalLibs(), globalLibsMutex() ) && scope != LIBRARY_TABLE_SCOPE::PROJECT )
        {
            m_loadTotal.fetch_sub( 1 );
            continue;
        }

        workQueue->emplace_back( LOAD_WORK{ nickname, scope, getUri( row ) } );
    }

    if( workQueue->empty() )
    {
        wxLogTrace( traceLibraries, "AsyncLoad: all libraries already loaded; exiting" );
        m_rearmPending = false;
        return;
    }

    // Cap loading threads to leave headroom for the GUI and other thread pool work.
    // Each worker pulls libraries from a shared queue, so we submit fewer tasks than
    // libraries and avoid flooding the pool.
    size_t poolSize = tp.get_thread_count();
    size_t maxLoadThreads = std::max<size_t>( 1, poolSize > 2 ? poolSize - 2 : 1 );
    size_t numWorkers = std::min( maxLoadThreads, workQueue->size() );

    auto workIndex = std::make_shared<std::atomic<size_t>>( 0 );

    wxLogTrace( traceLibraries, "AsyncLoad: %zu libraries to load, using %zu worker threads (pool has %zu)",
                workQueue->size(), numWorkers, poolSize );

    for( size_t w = 0; w < numWorkers; ++w )
    {
        m_futures.emplace_back( tp.submit_task(
                [this, workQueue, workIndex]()
                {
                    while( true )
                    {
                        if( m_abort.load() )
                            return;

                        size_t idx = workIndex->fetch_add( 1 );

                        if( idx >= workQueue->size() )
                            return;

                        const LOAD_WORK& work = ( *workQueue )[idx];

                        // Any other exception, from the factory or the enumerate, is still counted, else the progress
                        // never reaches 1
                        try
                        {
                            if( !loadQueuedRow( work ) )
                                continue;
                        }
                        catch( std::exception& e )
                        {
                            std::unique_lock lock( scopeMutex( work.scope ) );

                            LIB_STATUS& status = queuedRowEntry( work ).status;

                            // Counted even when cancelled, since the abort resets the count anyway
                            if( m_cancelling.load() )
                            {
                                status.load_status = LOAD_STATUS::INVALID;
                                status.error.reset();
                            }
                            else
                            {
                                status.load_status = LOAD_STATUS::LOAD_ERROR;
                                status.error = LIBRARY_ERROR( wxString::FromUTF8( e.what() ) );
                            }
                        }

                        ++m_loadCount;
                    }
                },
                BS::pr::lowest ) );
    }

    m_rearmPending = false;
    wxLogTrace( traceLibraries, "Started async load of %zu libraries", workQueue->size() );
}


bool LIBRARY_MANAGER_ADAPTER::loadQueuedRow( const LOAD_WORK& aWork )
{
    // URI expansion reads project data that is not thread-safe, so the queue resolved it already
    LIBRARY_RESULT<LIB_DATA*> result = loadIfNeeded( aWork.nickname, &aWork.uri );

    if( result.has_value() )
    {
        LIB_DATA* lib = *result;

        // Listed while enumerating so a cancel can reach the plugin; the cancel flag is read
        // after listing, so either the abort sees the entry or the worker sees the flag
        struct LOADING_ENTRY
        {
            LIBRARY_MANAGER_ADAPTER& adapter;
            LOADING_KEY              key;

            ~LOADING_ENTRY()
            {
                std::lock_guard lock( adapter.m_loadingMutex );
                adapter.m_loading.erase( key );
            }
        } loadingEntry{ *this, { aWork.nickname, aWork.scope } };

        {
            std::lock_guard lock( m_loadingMutex );
            m_loading.insert( loadingEntry.key );
        }

        try
        {
            {
                std::unique_lock lock( scopeMutex( aWork.scope ) );

                // A cancelled load is picked up again by the next AsyncLoad
                if( m_cancelling.load() )
                {
                    lib->status.load_status = LOAD_STATUS::INVALID;
                    return false;
                }

                // A caller that needed the library at once loaded it already, and reading it again would hide it
                if( lib->status.load_status == LOAD_STATUS::LOADED )
                    return true;

                lib->status.load_status = LOAD_STATUS::LOADING;
            }

            enumerateLibrary( lib, aWork.uri );

            {
                std::unique_lock lock( scopeMutex( aWork.scope ) );
                lib->status.load_status = LOAD_STATUS::LOADED;
            }
        }
        catch( IO_ERROR& e )
        {
            std::unique_lock lock( scopeMutex( aWork.scope ) );

            // A load the abort cut short is not a failure of the library
            if( m_cancelling.load() )
            {
                lib->status.load_status = LOAD_STATUS::INVALID;
                lib->status.error.reset();
                return false;
            }

            lib->status.load_status = LOAD_STATUS::LOAD_ERROR;
            lib->status.error = LIBRARY_ERROR( e.Problem(), e.Where() );
            wxLogTrace( traceLibraries, "%s: plugin threw exception: %s", aWork.nickname, e.What() );
        }
    }
    else
    {
        std::unique_lock lock( scopeMutex( aWork.scope ) );

        queuedRowEntry( aWork ).status =
                LIB_STATUS( { .load_status = LOAD_STATUS::LOAD_ERROR, .error = result.error() } );
    }

    return true;
}


LIB_STATUS LIBRARY_MANAGER_ADAPTER::setStatus( LIB_DATA* aLib, const LIB_STATUS& aStatus )
{
    std::unique_lock lock( scopeMutex( aLib->row->Scope() ) );

    aLib->status = aStatus;
    return aStatus;
}


std::shared_mutex& LIBRARY_MANAGER_ADAPTER::scopeMutex( LIBRARY_TABLE_SCOPE aScope )
{
    return aScope == LIBRARY_TABLE_SCOPE::GLOBAL ? globalLibsMutex() : m_librariesMutex;
}


LIB_DATA& LIBRARY_MANAGER_ADAPTER::queuedRowEntry( const LOAD_WORK& aWork )
{
    if( aWork.scope != LIBRARY_TABLE_SCOPE::GLOBAL )
        return m_libraries[aWork.nickname];

    LIB_DATA& entry = globalLibs()[aWork.nickname];

    // An entry nobody owns would outlive the rows it names, since only its owner evicts it
    if( !entry.global_owner )
        entry.global_owner = this;

    return entry;
}
