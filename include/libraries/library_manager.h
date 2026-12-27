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

#ifndef LIBRARY_MANAGER_H
#define LIBRARY_MANAGER_H

#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include <kicommon.h>
#include <ki_error.h>
#include <libraries/library_table.h>
#include <io/io_base.h>


class LIBRARY_MANAGER;
class LIBRARY_MANAGER_ADAPTER;
class PROGRESS_REPORTER;
class PROJECT;


/// Status of a library load managed by a library adapter
enum class LOAD_STATUS
{
    INVALID,
    LOADING,
    LOADED,
    LOAD_ERROR
};

/// The overall status of a loaded or loading library
struct KICOMMON_API LIB_STATUS
{
    LOAD_STATUS                  load_status = LOAD_STATUS::INVALID;
    std::optional<LIBRARY_ERROR> error = std::nullopt;
};


/// The table row fields a library's plugin was created from
struct LIB_SOURCE
{
    wxString uri;
    wxString type;
    wxString options;
    bool     disabled = false;

    bool operator==( const LIB_SOURCE& aOther ) const = default;
};


/// Storage for an actual loaded library (including library content owned by the plugin)
struct KICOMMON_API LIB_DATA
{
    /// Never destroyed while holding the map's mutex; a plugin's worker thread may be blocked on it
    std::unique_ptr<IO_BASE> plugin;
    const LIBRARY_TABLE_ROW* row = nullptr;
    LIB_STATUS               status;

    // For an entry in the process-wide globalLibs() cache, the adapter that loaded it and so owns
    // the lifetime of row. Its destructor evicts the entry; identity is by adapter, not by the
    // reusable row pointer.
    const LIBRARY_MANAGER_ADAPTER* global_owner = nullptr;

    /// The row's URI as expanded for the content this entry last loaded, against the project of that time
    wxString uri;

    /// Copied when the plugin is created, since a table edit can assign over the row in place
    LIB_SOURCE loaded_from;

    /// The size and exact modification time of the library's files when the plugin was created
    size_t file_stamp = 0;

    int                   modify_hash = -1;
    std::vector<wxString> available_fields_cache;
};


/**
 * The interface used by the classes that actually can load IO plugins for the
 * different parts of KiCad and return concrete types (symbols, footprints, etc)
 */
class KICOMMON_API LIBRARY_MANAGER_ADAPTER
{
public:
    /**
     * Constructs a type-specific adapter into the library manager.  The code for these
     * generally resides in app-specific libraries (eeschema/pcbnew for example) rather than
     * being in kicommon.
     *
     * @param aManager should usually be Pgm().GetLibraryManager() except in QA tests
     */
    LIBRARY_MANAGER_ADAPTER( LIBRARY_MANAGER& aManager );

    virtual ~LIBRARY_MANAGER_ADAPTER();

    LIBRARY_MANAGER& Manager() const;

    /// The type of library table this adapter works with
    virtual LIBRARY_TABLE_TYPE Type() const = 0;

    /// Retrieves the global library table for this adapter type
    LIBRARY_TABLE* GlobalTable() const;

    /// Retrieves the project library table for this adapter type, or nullopt if one doesn't exist
    std::optional<LIBRARY_TABLE*> ProjectTable() const;

    std::optional<wxString> FindLibraryByURI( const wxString& aURI ) const;

    /// Returns a list of library nicknames that are available (skips any that failed to load)
    std::vector<wxString> GetLibraryNames() const;

    /**
     * Test for the existence of \a aNickname in the library tables.
     *
     * @param aNickname is the library nickname.
     * @param aCheckEnabled if true will only return true for enabled libraries
     * @return true if a library \a aNickname exists in the loaded tables.
     */
    bool HasLibrary( const wxString& aNickname, bool aCheckEnabled = false ) const;

    /// Deletes the given library from disk if it exists; returns true if deleted
    bool DeleteLibrary( const wxString& aNickname );

    std::optional<wxString> GetLibraryDescription( const wxString& aNickname ) const;

    /// Like LIBRARY_MANAGER::Rows but filtered to the LIBRARY_TABLE_TYPE of this adapter
    std::vector<LIBRARY_TABLE_ROW*> Rows( LIBRARY_TABLE_SCOPE aScope = LIBRARY_TABLE_SCOPE::BOTH,
                                          bool                aIncludeInvalid = false ) const;

    /// Like LIBRARY_MANAGER::GetRow but filtered to the LIBRARY_TABLE_TYPE of this adapter
    std::optional<LIBRARY_TABLE_ROW*> GetRow( const wxString&     aNickname,
                                              LIBRARY_TABLE_SCOPE aScope = LIBRARY_TABLE_SCOPE::BOTH ) const;

    /// Like LIBRARY_MANAGER::FindRowByURI but filtered to the LIBRARY_TABLE_TYPE of this adapter
    std::optional<LIBRARY_TABLE_ROW*> FindRowByURI( const wxString&     aUri,
                                                    LIBRARY_TABLE_SCOPE aScope = LIBRARY_TABLE_SCOPE::BOTH ) const;

    /// Notify the adapter that the active project has changed
    virtual void ProjectChanged();

    /// Notify the adapter that the global library tables are about to be rebuilt. Aborts any in-progress loads and
    /// takes every entry out of globalLibs(), since their raw LIBRARY_TABLE_ROW pointers die with the old tables.
    /// The loaded libraries this adapter owns are held for GlobalTablesReloaded() rather than destroyed.
    void GlobalTablesChanged( std::initializer_list<LIBRARY_TABLE_TYPE> aChangedTables = {} );

    /// Complements GlobalTablesChanged once the rebuilt global tables are final. A held library whose new row
    /// matches the one it loaded from, in raw and expanded URI, type, options and disabled state, and whose files
    /// are unchanged since, returns to globalLibs() on that row, so a table edit reloads only the libraries it
    /// touched. The rest are destroyed and load again on demand.
    void GlobalTablesReloaded( std::initializer_list<LIBRARY_TABLE_TYPE> aChangedTables = {} );

    /// Notify the adapter that the project library tables are about to be rebuilt.
    /// Mirrors GlobalTablesChanged: aborts any in-progress loads and invalidates
    /// cached LIB_DATA entries so raw LIBRARY_TABLE_ROW pointers do not dangle when
    /// the backing LIBRARY_TABLE objects are destroyed and rebuilt. Entries are
    /// reset in place (rather than erased) so their nicknames continue to mask
    /// same-named global libraries until the project scope is repopulated.
    void ProjectTablesChanged( std::initializer_list<LIBRARY_TABLE_TYPE> aChangedTables = {} );

    /// Complements ProjectTablesChanged by erasing project-scope cache entries
    /// whose nicknames no longer appear in the rebuilt project table. Must be
    /// called AFTER the new project table is loaded; otherwise removed libraries
    /// would be permanently masked by stale sentinels installed during the reset.
    void ProjectTablesReloaded( std::initializer_list<LIBRARY_TABLE_TYPE> aChangedTables = {} );

    void CheckTableRow( LIBRARY_TABLE_ROW& aRow );

    /// Loads all available libraries for this adapter type in the background
    void AsyncLoad();

    virtual std::optional<LIB_STATUS> LoadOne( LIB_DATA* aLib ) = 0;

    /// Validates that a library is loadable.  May not necessarily load the library!
    virtual std::optional<LIB_STATUS> CheckLibrary( LIB_DATA* aLib ) { return LoadOne( aLib ); }

    /// Returns the fraction of the libraries queued by AsyncLoad() that have been
    /// processed, or nullopt when there is nothing to report (no load has been requested
    /// since the last reset, or every library was already loaded).
    ///
    /// This is the non-blocking view of the load: anything other than 1.0 means a load
    /// may still be running.  It reaches 1.0 once the last library has been counted,
    /// which can be a moment before the workers retire, so a path that must not stall
    /// still waits with BlockUntilLoaded().
    std::optional<float> AsyncLoadProgress() const;

    void BlockUntilLoaded();

    /**
     * Starts a load like AsyncLoad(), but waits for a load lock held elsewhere instead of dropping the load, then
     * waits for it on the calling thread, reporting progress to @a aReporter.
     * Setting @a aAbort asks the plugins to cancel, but the call still waits for the workers, so one blocked in
     * I/O that cannot be cancelled delays the return.
     *
     * @return false when @a aAbort cut the load short, in which case the flag has been cleared
     */
    bool RunPreload( PROGRESS_REPORTER& aReporter, std::atomic_bool& aAbort );

    /// Aborts any async load in progress; blocks until fully done aborting.
    /// This is the public interface to allow LIBRARY_MANAGER to abort loads before project changes.
    /// Only a caller that discards the libraries, or leaves them to RestartAsyncLoad(), passes true to end the
    /// in-flight loads early.
    void AbortAsyncLoad( bool aCancelPlugins = false );

    /// Queues again the libraries a cancelling abort left INVALID, when one has cut a load short since the last
    /// AsyncLoad() that started. Unlike AsyncLoad() it waits for a load lock held elsewhere, so it is never dropped.
    void RestartAsyncLoad();

    /// Ends every load, then marks the cache of each library this adapter owns to be left unfreed when its plugin is
    /// destroyed.
    /// Only for use as the process exits.
    void LeakCachesAtExit();

    bool IsLibraryLoaded( const wxString& aNickname );

    /// Returns the status of a loaded library, or nullopt if the library hasn't been loaded (yet)
    std::optional<LIB_STATUS> GetLibraryStatus( const wxString& aNickname ) const;

    /// The LIBRARY_MANAGER::FileStamp() taken before the loaded plugin of aNickname read the library, or 0 when it
    /// has none, as for a library that is not loaded or not global
    size_t LoadedFileStamp( const wxString& aNickname ) const;

    /// Returns a list of all library nicknames and their status (even if they failed to load)
    std::vector<std::pair<wxString, LIB_STATUS>> GetLibraryStatuses() const;

    /// Returns all library load errors as newline-separated strings for display
    std::vector<KI_ERROR> GetLibraryLoadErrors() const;

    /// Synchronously recreates the plugin for and reloads the given library
    void ReloadLibraryEntry( const wxString& aNickname,
                             LIBRARY_TABLE_SCOPE aScope = LIBRARY_TABLE_SCOPE::BOTH );

    /// Synchronously loads the named library to LOADED state. Returns the resulting status,
    /// or nullopt if the library is not found in any table.
    std::optional<LIB_STATUS> LoadLibraryEntry( const wxString& aNickname );

    /// Synchronously loads aNickname for an editor asked to open it before a background load reached it.
    /// A library already loaded under a row that aNickname's effective row shadows does not count.
    /// @return false, without contacting the library, when the effective row is missing or disabled, and false when
    ///         the load fails.
    bool LoadEnabledLibrary( const wxString& aNickname );

    /// Return true if the given nickname exists and is not a read-only library
    virtual bool IsWritable( const wxString& aNickname ) const;

    /// Creates the library (i.e. saves to disk) for the given row if it exists
    bool CreateLibrary( const wxString& aNickname,
                        LIBRARY_TABLE_SCOPE aScope = LIBRARY_TABLE_SCOPE::BOTH );

    /**
     * Configuration works from the row itself, so libraries that failed to load or are not yet
     * committed to a table can still be configured.
     */
    virtual bool SupportsConfigurationDialog( const LIBRARY_TABLE_ROW& aRow ) const { return false; }

    /**
     * Shows the plugin's configuration dialog for a library table row.  On OK, the committed library
     * with the same nickname, type and URI in aScope is reloaded.
     */
    virtual int ShowConfigurationDialog( const LIBRARY_TABLE_ROW& aRow, LIBRARY_TABLE_SCOPE aScope,
                                         wxWindow* aParent )
    {
        return wxID_CANCEL;
    }

    virtual std::optional<LIBRARY_ERROR> LibraryError( const wxString& aNickname ) const;

protected:
    virtual std::map<wxString, LIB_DATA>& globalLibs() = 0;
    virtual std::map<wxString, LIB_DATA>& globalLibs() const = 0;
    virtual std::shared_mutex&            globalLibsMutex() = 0;
    virtual std::shared_mutex&            globalLibsMutex() const = 0;

    /**
     * Override in derived class to perform library-specific enumeration.
     * @param aLib
     * @param aUri is the pre-resolved library URI (must be resolved on the main thread
     *             since URI expansion accesses PROJECT data that is not thread-safe).
     */
    virtual void enumerateLibrary( LIB_DATA* aLib, const wxString& aUri ) = 0;

    wxString getUri( const LIBRARY_TABLE_ROW* aRow ) const;

    /// Set the status of aLib under the lock a queued load of it checks the status under
    LIB_STATUS setStatus( LIB_DATA* aLib, const LIB_STATUS& aStatus );

    std::optional<const LIB_DATA*> fetchIfLoaded( const wxString& aNickname ) const;

    std::optional<LIB_DATA*> fetchIfLoaded( const wxString& aNickname );

    /// Fetches a loaded library, triggering a load of that library if it isn't loaded yet
    /// @param aUri is the row's URI already expanded, for callers off the main thread; else it is expanded here
    LIBRARY_RESULT<LIB_DATA*> loadIfNeeded( const wxString& aNickname, const wxString* aUri = nullptr );

    LIBRARY_RESULT<LIB_DATA*> loadFromScope( const wxString& aNickname, LIBRARY_TABLE_SCOPE aScope,
                                             std::map<wxString, LIB_DATA>& aTarget, std::shared_mutex& aMutex,
                                             const wxString* aUri = nullptr );

    using GLOBAL_ENTRY = std::map<wxString, LIB_DATA>::node_type;

    /// Takes the globalLibs() entries matching aPredicate out of the map. The caller destroys them once the lock is
    /// released, since a plugin's worker thread may be blocked on it.
    std::vector<GLOBAL_ENTRY> extractGlobalEntries( const std::function<bool( const LIB_DATA& )>& aPredicate );

    /// Erases this adapter's own entries (LIB_DATA::global_owner == this) from the process-wide
    /// globalLibs() cache. The cached LIB_DATA::row pointers reference this manager's tables, so
    /// they must be dropped before the manager is destroyed or a later manager's fetchIfLoaded()
    /// would dereference freed rows.
    void evictOwnedGlobalEntries();

    /// For derived destructors, while globalLibs() is still resolvable and plugin worker threads
    /// can still call back into the derived adapter. Stops the refresh threads of both scopes
    /// before either is retired, since a thread of one scope may read libraries of the other, then
    /// resets the project cache and evicts this adapter's global entries.
    void retireAllLibraries();

    /// Stops the refresh threads of the plugins in @a aLibs that @a aRetiring selects, or of all
    /// of them when it is empty. Called before those entries change, since the threads read other
    /// entries through this adapter without holding its locks.
    void stopRefreshThreads( std::map<wxString, LIB_DATA>& aLibs, std::shared_mutex& aMutex,
                             const std::function<bool( const wxString& aNickname, const LIB_DATA& aLib )>&
                                     aRetiring = {} );

    /// Aborts any async load in progress; blocks until fully done aborting.
    /// A cancelled library is left INVALID and recorded for RestartAsyncLoad(), so a caller that cancels and keeps
    /// its tables calls that once they are in place.
    void abortLoad( bool aCancelPlugins = false );

    /// Aborts pending loads and resets every project-scope cache entry in place
    /// (plugin and row cleared, status returned to INVALID) while preserving the
    /// nickname keys. Keeping the keys acts as a sentinel: fetchIfLoaded() finds
    /// the entry, sees it is no longer LOADED, and returns nullopt instead of
    /// falling through to globalLibs(), which is what preserves project-over-
    /// global shadowing across a project table reload. Shared between
    /// ProjectChanged() and ProjectTablesChanged() so both hooks stay in sync.
    /// Derived destructors pass true, since nothing is left to load the cancelled libraries for.
    void resetProjectCache( bool aCancelPlugins = false );

    /// Creates a concrete plugin for the given row
    virtual LIBRARY_RESULT<IO_BASE*> createPlugin( const LIBRARY_TABLE_ROW* row ) = 0;

    virtual IO_BASE* plugin( const LIB_DATA* aRow ) = 0;

    /// Serializes access to a library's shared plugin instance so its single mutable cache is not
    /// raced by concurrent enumerate/load/save/delete calls from the loader pool, preview panels
    /// and tree refreshes. Keyed by nickname, a safe over-approximation of the real resource (the
    /// plugin instance): sharing one mutex across two distinct resources can only over-serialize,
    /// never under-protect. Static because global-library plugins are shared process-wide.
    /// Recursive because database/http libraries resolve references back through the adapter into
    /// other plugins' LoadSymbol paths while already holding their own mutex.
    static std::recursive_mutex& pluginMutex( const wxString& aNickname );

    using LOADING_KEY = std::pair<wxString, LIBRARY_TABLE_SCOPE>;

    /// The libraries an async worker is enumerating right now
    std::vector<LOADING_KEY> loadingSnapshot();

    /// Asks the plugins in aSnapshot to end their load early, so abortLoad() does not wait out their waits
    void cancelLoadingPlugins( const std::vector<LOADING_KEY>& aSnapshot );

    /// Tells the plugins cancelLoadingPlugins() reached that the loads they were asked to end have ended
    void resumeLoadingPlugins( const std::vector<LOADING_KEY>& aCancelled );

    /// Runs aAction on the plugin of a library when it is still in the map
    void withPlugin( const LOADING_KEY& aKey, const std::function<void( IO_BASE& )>& aAction );

    LIBRARY_MANAGER& m_manager;

    // The actual library content is held in an associated IO plugin
    std::map<wxString, LIB_DATA> m_libraries;

    /// Loaded global libraries held between GlobalTablesChanged() and GlobalTablesReloaded()
    std::vector<GLOBAL_ENTRY> m_heldGlobalLibs;

    mutable std::shared_mutex m_librariesMutex;

    /// Libraries an async worker is enumerating, so a cancel reaches exactly those plugins
    std::mutex            m_loadingMutex;
    std::set<LOADING_KEY> m_loading;

    std::atomic_bool m_abort;

    /// Set with m_abort by an abort that cancels, so only such an abort turns a failed load into INVALID
    std::atomic_bool m_cancelling{ false };

    /// Counts cancelling aborts, so a load can tell one that began after it started from one that already ended
    std::atomic<unsigned> m_abortGeneration{ 0 };

    std::vector<std::future<void>> m_futures;

    /// Set when a cancelling abort cut a worker short, and cleared only by an AsyncLoad() that starts. It outlives
    /// later aborts, so whichever caller restarts the loads finds what an earlier one cancelled. Guarded by
    /// m_loadMutex.
    bool m_rearmPending = false;

    std::atomic<size_t> m_loadCount{ 0 };
    std::atomic<size_t> m_loadTotal{ 0 };
    std::mutex          m_loadMutex;

private:
    /// True when aTables is empty, meaning every table, or names this adapter's type
    bool handles( std::initializer_list<LIBRARY_TABLE_TYPE> aTables ) const;

    /// A library queued by AsyncLoad(), with its URI resolved on the calling thread
    struct LOAD_WORK
    {
        wxString            nickname;
        LIBRARY_TABLE_SCOPE scope;
        wxString            uri;
    };

    /// The body of AsyncLoad(), run with m_loadMutex already held by the caller
    void asyncLoadLocked();

    /// Loads one queued library on a worker thread.
    /// @return false when a cancel cut the load short, so the row is not counted
    bool loadQueuedRow( const LOAD_WORK& aWork );

    /// The cache entry of a queued library, created and owned by this adapter when it is missing, so a global
    /// failure entry is still evicted with the adapter. The caller holds the lock of the library's scope.
    LIB_DATA& queuedRowEntry( const LOAD_WORK& aWork );

    std::shared_mutex& scopeMutex( LIBRARY_TABLE_SCOPE aScope );
};


class KICOMMON_API LIBRARY_MANAGER
{
public:
    /// An explicit project is borrowed until this manager and its adapters are destroyed.
    explicit LIBRARY_MANAGER( const PROJECT* aProject = nullptr );

    const PROJECT& Project() const;
    bool IsProjectScoped() const { return m_project != nullptr; }

    ~LIBRARY_MANAGER();

    LIBRARY_MANAGER( const LIBRARY_MANAGER& ) = delete;
    LIBRARY_MANAGER& operator=( const LIBRARY_MANAGER& ) = delete;

    static wxString DefaultGlobalTablePath( LIBRARY_TABLE_TYPE aType );

    static wxString StockTablePath( LIBRARY_TABLE_TYPE aType );

    /**
     * @return the stock library-table path for @p aType against the versioned template-dir env
     *         var, e.g. ${KICAD10_TEMPLATE_DIR}/sym-lib-table.
     *
     * Unlike StockTablePath() this URI stays unresolved, so it survives the per-launch prefix
     * change of relocatable installs (AppImage, Nix).
     */
    static wxString StockTableTokenizedURI( LIBRARY_TABLE_TYPE aType );

    /**
     * @return the URI to use when referencing the stock table from a freshly created global
     *         table.
     *
     * When the versioned template-dir env var is defined externally to the process -- as
     * relocatable installs (AppImage, Nix) do at launch -- this returns the unresolved
     * StockTableTokenizedURI() so the reference re-resolves on every launch. Otherwise the
     * variable is at its built-in default and this returns the resolved StockTablePath(),
     * preserving the historical absolute-path behavior of standard installs.
     */
    static wxString StockTableReferenceURI( LIBRARY_TABLE_TYPE aType );

    static bool IsTableValid( const wxString& aPath );

    /// @return true if all required global tables are present on disk and valid
    static bool GlobalTablesValid();

    /// @return a list of global tables that are not valid (or an empty list if GlobalTablesValid() returns true)
    static std::vector<LIBRARY_TABLE_TYPE> InvalidGlobalTables();

    static bool CreateGlobalTable( LIBRARY_TABLE_TYPE aType, bool aPopulateDefaultLibraries );

    /// (Re)loads the global library tables in the given list, or all tables if no list is given
    void LoadGlobalTables( std::initializer_list<LIBRARY_TABLE_TYPE> aTablesToLoad = {} );

    /// Held by LoadGlobalTables() from cancelling the loads until the new rows are in place, so a load started
    /// meanwhile cannot queue rows about to be freed. Recursive, so the reloading thread can restart its own loads.
    std::unique_lock<std::recursive_mutex> LockGlobalTables() const
    {
        return std::unique_lock( m_globalTablesMutex );
    }

    /// Counts the global table reloads that have started
    uint64_t GlobalTablesGeneration() const { return m_globalTablesGeneration.load(); }

    /// (Re)loads the project library tables in the given list, or all tables if no list is given
    void LoadProjectTables( std::initializer_list<LIBRARY_TABLE_TYPE> aTablesToLoad = {} );

    void ReloadTables( LIBRARY_TABLE_SCOPE aScope, std::initializer_list<LIBRARY_TABLE_TYPE> aTablesToLoad = {} );

    /// Reload the global or project table of a type if its file appeared, changed or vanished since it was loaded
    void ReloadChangedTables( LIBRARY_TABLE_TYPE aType );

    /// Notify all adapters that the project has changed
    void ProjectChanged();

    /// Abort any async library loading operations in progress. This should be called before
    /// modifying the project list to prevent race conditions with background threads that
    /// access Prj().
    /// Only a caller that discards the libraries, or calls RestartAsyncLoads() once every table and cache has been
    /// replaced, passes true to end the in-flight loads early.
    void AbortAsyncLoads( bool aCancelPlugins = false );

    /// Aborts and cancels the async load of the aType adapter alone. A caller assigning over a table of that type
    /// calls this first, since the loads read its rows. LoadGlobalTables() or the next AsyncLoad() queues the
    /// cancelled libraries again.
    void AbortAsyncLoads( LIBRARY_TABLE_TYPE aType );

    /// Queues again the libraries that any cancelling abort left INVALID, for every registered adapter
    void RestartAsyncLoads();

    /// Marks the library caches of every adapter to be left unfreed when their plugins are destroyed. Only for use
    /// as the process exits, just before the manager is destroyed.
    void LeakCachesAtExit();

    void RegisterAdapter( LIBRARY_TABLE_TYPE aType,
                          std::unique_ptr<LIBRARY_MANAGER_ADAPTER>&& aAdapter );

    bool RemoveAdapter( LIBRARY_TABLE_TYPE aType, LIBRARY_MANAGER_ADAPTER* aAdapter );

    std::optional<LIBRARY_MANAGER_ADAPTER*> Adapter( LIBRARY_TABLE_TYPE aType ) const;

    /**
     * Retrieves a given table; creating a new empty project table if a valid project is
     * loaded and the given table type doesn't exist in the project.
     * @param aType determines which type of table to return
     * @param aScope determines whether to return a global or project table
     * @return the given table if it exists (which should be the case unless a project table is
     *         requested and there is no valid project loaded)
     */
    std::optional<LIBRARY_TABLE*> Table( LIBRARY_TABLE_TYPE aType,
                                         LIBRARY_TABLE_SCOPE aScope );

    /**
     * Returns a flattened list of libraries of the given type.
     *
     * @param aType determines which type of libraries to return (symbol, footprint, ...)
     * @param aScope
     * @param aIncludeInvalid will include the nicknames of libraries even if they could not be
     *                        loaded for some reason (file not found, etc)
     * @return a list of library nicknames (the first part of a LIB_ID)
     */
    std::vector<LIBRARY_TABLE_ROW*> Rows( LIBRARY_TABLE_TYPE aType,
                                          LIBRARY_TABLE_SCOPE aScope = LIBRARY_TABLE_SCOPE::BOTH,
                                          bool aIncludeInvalid = false ) const;

    /**
     *
     * @param aType determines which type of libraries to return (symbol, footprint, ...)
     * @param aScope determines whether to search project, global, or both library tables
     * @param aNickname is the library nickname to retrieve
     * @return the row, or a nullopt if it does not exist
     */
    std::optional<LIBRARY_TABLE_ROW*> GetRow( LIBRARY_TABLE_TYPE aType, const wxString &aNickname,
                                              LIBRARY_TABLE_SCOPE aScope = LIBRARY_TABLE_SCOPE::BOTH );

    std::optional<LIBRARY_TABLE_ROW*> FindRowByURI( LIBRARY_TABLE_TYPE aType, const wxString &aUri,
                                                    LIBRARY_TABLE_SCOPE aScope = LIBRARY_TABLE_SCOPE::BOTH ) const;

    /// Synchronously recreates the plugin for and reloads the given library
    void ReloadLibraryEntry( LIBRARY_TABLE_TYPE aType, const wxString& aNickname,
                             LIBRARY_TABLE_SCOPE aScope = LIBRARY_TABLE_SCOPE::BOTH );

    /// Synchronously loads the named library to LOADED state for the given type.
    /// Returns the resulting status, or nullopt if the library is not found.
    std::optional<LIB_STATUS> LoadLibraryEntry( LIBRARY_TABLE_TYPE aType,
                                                const wxString& aNickname );

    void LoadProjectTables( const wxString& aProjectPath,
                            std::initializer_list<LIBRARY_TABLE_TYPE> aTablesToLoad = {} );

    /**
     * Return the full location specifying URI for the LIB, either in original UI form or
     * in environment variable expanded form.
     *
     * @param aType determines which tables will be searched for the library
     * @param aNickname is the library to look up
     * @param aSubstituted Tells if caller wanted the substituted form, else not.
     * @return the URI for the given library, or nullopt if the nickname is not a valid library
     */
    std::optional<wxString> GetFullURI( LIBRARY_TABLE_TYPE aType, const wxString& aNickname,
                                        bool aSubstituted = false );

    static wxString GetFullURI( const LIBRARY_TABLE_ROW* aRow, bool aSubstituted = false,
                               const PROJECT* aProject = nullptr );

    static wxString ExpandURI( const wxString& aShortURI, const PROJECT& aProject );

    /// A value that changes whenever the library file at aUri, or a file in the library folder at aUri, is
    /// rewritten, even within the second a plugin's own timestamp check resolves
    static size_t FileStamp( const wxString& aUri );

    static bool UrisAreEquivalent( const wxString& aURI1, const wxString& aURI2 );

    /**
     * Return true if a library table row was added by the Plugin and Content Manager.
     *
     * PCM-managed rows are identified by the full unexpanded URI template emitted by
     * PCM_LIB_TRAVERSER, namely \${KICADn_3RD_PARTY}/\<category\>/\<pkgid\>/\<library\> where
     * \<category\> is one of the PCM content folders and \<library\> carries the matching
     * library extension. Matching the full template, rather than the expanded absolute
     * path or the env-var prefix alone, prevents false positives both when a user library
     * uses a different env var whose expanded path is a descendant of the 3RD_PARTY
     * directory and when a user repurposes KICADn_3RD_PARTY for their own libraries.
     */
    static bool IsPcmManagedRow( const LIBRARY_TABLE_ROW& aRow );

    /// Applies stored user overrides (disabled/hidden) to rows of a read-only table.
    /// Call this after constructing a LIBRARY_TABLE from a read-only file before
    /// displaying it in the UI.
    void ApplyLibOverrides( LIBRARY_TABLE& aTable );

    /**
     * Set a user override for a library in a read-only nested table.
     * The override is saved to user settings so it persists across sessions.
     * @param aTablePath normalized path of the read-only library table file
     * @param aNickname the library nickname to override
     * @param aDisabled true to mark the library as disabled
     * @param aHidden true to mark the library as hidden
     */
    void SetLibOverride( const wxString& aTablePath, const wxString& aNickname,
                         bool aDisabled, bool aHidden );

    /// Removes any override for a library that no longer needs one
    void ClearLibOverride( const wxString& aTablePath, const wxString& aNickname );

private:
    void loadTables( const wxString& aTablePath, LIBRARY_TABLE_SCOPE aScope,
                     std::vector<LIBRARY_TABLE_TYPE> aTablesToLoad = {} );

    /// Loads the tables aTable nests, by URI, into aChildren
    void loadNestedTables( LIBRARY_TABLE& aTable, std::map<wxString, std::unique_ptr<LIBRARY_TABLE>>& aChildren );

    /// Reloads the global tables, with the PCM maintenance that can save them only when aMaintainPcm is set
    void loadGlobalTables( std::initializer_list<LIBRARY_TABLE_TYPE> aTablesToLoad, bool aMaintainPcm );

    void maintainPcmLibraries();

    /// Applies user overrides (disabled/hidden) to rows of a read-only nested table
    void applyLibOverrides( LIBRARY_TABLE& aTable );

    static wxString tableFileName( LIBRARY_TABLE_TYPE aType );

    /// Caller holds m_tablesMutex exclusively
    void createEmptyTable( LIBRARY_TABLE_TYPE aType, LIBRARY_TABLE_SCOPE aScope );

    /// Rows() for a caller that already holds m_tablesMutex
    std::vector<LIBRARY_TABLE_ROW*> listRows( LIBRARY_TABLE_TYPE aType, LIBRARY_TABLE_SCOPE aScope,
                                              bool aIncludeInvalid ) const;

    const PROJECT* const m_project;
    std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_TABLE>> m_tables;

    /// Map of full URI to table object for tables that are referenced by global or project tables
    std::map<wxString, std::unique_ptr<LIBRARY_TABLE>> m_childTables;

    // TODO: support multiple projects
    std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_TABLE>> m_projectTables;

    /**
     * Guards the three table maps and the life of the tables in them. Reloading one type stops only that type's
     * workers, so another type's readers still walk these maps. Taken before m_rowCacheMutex.
     */
    mutable std::shared_mutex m_tablesMutex;

    std::map<LIBRARY_TABLE_TYPE, std::unique_ptr<LIBRARY_MANAGER_ADAPTER>> m_adapters;

    mutable std::mutex m_adaptersMutex;

    /**
     * Changes when the aType table that Rows() reads for aScope is replaced, or gains or loses rows in place.
     * Reads no other type's table, since reloading another type does not stop this type's workers.
     * Caller holds m_tablesMutex.
     */
    size_t tableShape( LIBRARY_TABLE_TYPE aType, LIBRARY_TABLE_SCOPE aScope ) const;

    mutable std::recursive_mutex m_globalTablesMutex;
    std::atomic<uint64_t>        m_globalTablesGeneration = 0;

    /// Every row of one type and scope by nickname, as Rows() resolves them for that table shape
    struct ROW_INDEX
    {
        size_t                                           shape = 0;
        std::unordered_map<wxString, LIBRARY_TABLE_ROW*> rows;
    };

    std::map<std::pair<LIBRARY_TABLE_TYPE, LIBRARY_TABLE_SCOPE>, ROW_INDEX> m_rowCache;
    mutable std::mutex                                                      m_rowCacheMutex;
};

#endif //LIBRARY_MANAGER_H
