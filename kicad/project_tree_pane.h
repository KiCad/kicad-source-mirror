/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 1992-2012 Jean-Pierre Charras, jp.charras at wanadoo.fr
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

/**
 * @file project_tree_pane.h
 */


#ifndef TREEPRJ_FRAME_H
#define TREEPRJ_FRAME_H

#include <atomic>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>
#include <future>
#include <wx/datetime.h>
#include <wx/fswatcher.h>
#include <wx/laywin.h>
#include <wx/timer.h>
#include <wx/treebase.h>

#include <dialogs/git/git_status_entries.h>
#include <git/kicad_git_common.h>
#include <git/kigit_failure.h>
#include <mdw/client/mdw_client_types.h>
#include <mdw/client/mdw_op.h>
#include <mdw/mdw_claim_text.h>
#include "tree_file_type.h"


class MDW_SOURCE;
class KICAD_MANAGER_FRAME;
class KIGIT_QUERY;
class KIGIT_TRANSFER;
class PROJECT_TREE_ITEM;
class PROJECT_TREE;

/**
 * Window to display the tree files
 */
class PROJECT_TREE_PANE : public wxSashLayoutWindow
{
    friend class PROJECT_TREE_ITEM;

public:
    PROJECT_TREE_PANE( KICAD_MANAGER_FRAME* parent );
    ~PROJECT_TREE_PANE();

    /**
     * Create or modify the tree showing project file names
     */
    void ReCreateTreePrj();

    /**
     * Reinit the watched paths
     * Should be called after opening a new project to
     * rebuild the list of watched paths.
     * Should be called *after* the main loop event handler is started
     */
    void FileWatcherReset();

    /**
     * Delete all @ref m_TreeProject entries
     */
    void EmptyTreePrj();

    /**
     * Give a running background git operation a chance to finish, asking the user
     * to keep waiting or abandon. Call before the owning project is unloaded.
     */
    void WaitForGitOperations();

    /// The type the tree gives aPath by its extension, UNKNOWN for one it does not list
    static TREE_FILE_TYPE FileType( const wxString& aPath );

protected:
    static wxString GetFileExt( TREE_FILE_TYPE type );

    /**
     * Return the item data from item currently selected (highlighted)
     *
     * @note This is not necessary the "clicked" item. When expanding and collapsing an item this item
     *       is not selected.
     */
    std::vector<PROJECT_TREE_ITEM*> GetSelectedData();

    /**
     * Return the item data corresponding to a wxTreeItemId identifier.
     * @param  aId = the wxTreeItemId identifier.
     * @return a PROJECT_TREE_ITEM pointer corresponding to item id aId
     */
    PROJECT_TREE_ITEM* GetItemIdData( wxTreeItemId aId );

private:
    /**
     * Called on a double click on an item
     */
    void onSelect( wxTreeEvent& Event );

    /**
     * Called on a click on the + or - button of an item with children
     */
    void onExpand( wxTreeEvent& Event );

    /**
     * Called on a right click on an item
     */
    void onRight( wxTreeEvent& Event );

    /// Resolve the selected file's workspace item, then show the context menu, waiting at most a moment
    void resolveContextMenu();
    void onMenuLocateTimeout( wxTimerEvent& aEvent );

    void openResolvedMenu();

    void showContextMenu();

    /**
     * Call the text editor to open the selected file in the tree project
     */
    void onOpenSelectedFileWithTextEditor( wxCommandEvent& event );

    /**
     * Delete the selected file or directory in the tree project
     */
    void onDeleteFile( wxCommandEvent& event );

    /**
     * Rename the selected file or directory in the tree project
     */
    void onRenameFile( wxCommandEvent& event );

    /**
     * Handles the right-click menu for opening a directory in the current system file browser
     */
    void onOpenDirectory( wxCommandEvent& event );

    /**
     * Creates a new subdirectory inside the current kicad project directory the user is
     * prompted to enter a directory name
     */
    void onCreateNewDirectory( wxCommandEvent& event );

    /**
     * Switch to a other project selected from the tree project (by selecting an other .pro
     * file inside the current project folder)
     */
    void onSwitchToSelectedProject( wxCommandEvent& event );

    /**
     * Idle event handler, used process the selected items at a point in time
     * when all other events have been consumed
     */
    void onIdle( wxIdleEvent& aEvent );

    /**
     * We don't have uniform borders so we have to draw them ourselves.
     */
    void onPaint( wxPaintEvent& aEvent );

    /**
     * Initialize a new git repository in the current project directory
     */
    void onGitInitializeProject( wxCommandEvent& event );

    /**
     * Configure (or change) the default remote on an already-initialized repository
     */
    void onGitRemoteSettings( wxCommandEvent& event );
    void showGitRemoteSettings( const wxString& aExistingURL, const wxString& aUsername, const wxString& aPassword );

    /**
     * Open the advanced Git window on its History page
     */
    void onGitHistory( wxCommandEvent& event );

    /**
     * Switch to a different branch in the git repository
     */
    void onGitSwitchBranch( wxCommandEvent& event );
    void switchGitBranch( std::shared_ptr<KIGIT_COMMON> aCommon, const wxString& aBranchName, bool aCreate );

    void onShowInWorkspace( wxCommandEvent& aEvent );
    void onWorkspaceEditing( wxCommandEvent& aEvent );

    /// The source that owns m_menuItem, or null
    std::shared_ptr<MDW_SOURCE> menuItemSource() const;

    /**
     * Add the selected files to, or take them out of, the project's ignored files
     */
    void onGitIgnore( wxCommandEvent& event );

    /**
     * Open the project's ignore file, for rules the menu items cannot reach
     */
    void onGitEditIgnoreFile( wxCommandEvent& event );

    /**
     * Build the Ignore submenu for a selection, and remember what its items apply to.
     *
     * @param aUsable Receives false when nothing in the submenu would take effect.
     */
    wxMenu* buildIgnoreSubmenu( const std::vector<PROJECT_TREE_ITEM*>& aSelection, bool& aUsable );

    /**
     * Open files in the user's text editor, or explain that none is chosen
     */
    void openInTextEditor( const std::vector<wxString>& aFileNames );

    /**
     * Remove the git repository from the current project directory
     */
    void onGitRemoveVCS( wxCommandEvent& event );

    /**
     * Run a selected jobs file
     */
    void onRunSelectedJobsFile( wxCommandEvent& event );

    /**
     * Updates the icons shown in the tree project to reflect the current git status
     */
    void updateGitStatusIcons();

    /**
     * This is a threaded call that will change the map of git status icons for use in
     *  the main thread
     */
    void updateGitStatusIconMap( std::shared_ptr<KIGIT_COMMON> aGitCommon, const wxString& aProjectFullName );

    /**
     * Updates the map of the wxtreeitemid to the name of each file for use in the thread
     */
    void updateTreeCache();

    /**
     * Releases the git repository handle, deferring the free to the orphan registry while a
     * background git operation still holds the action mutex
     */
    void releaseGitRepo();

    /// The current project's git session, created empty on first use.
    std::shared_ptr<KIGIT_COMMON> gitCommon() const;

    /**
     * Follow the project's git session with a refresh listener, so operations started from the
     * version control panel or the advanced window update the tree's icons and branch label.
     */
    void syncGitListener();

    git_repository* gitRepo() const;

    /**
     * Returns true if the current project has local commits that have not been pushed to the
     * remote repository
     */
    bool hasLocalCommits();

    /**
     * Shutdown the file watcher.  Used when closing to prevent post-free access into the project
     * tree.  (Using the destructor doesn't work as wxWidgets defers destruction in some cases.)
     */
    void shutdownFileWatcher();

    /// The schematics the project reaches, built on demand
    const std::set<wxString>& projectSchematics();

    bool listsSchematic( const wxString& aPath, const std::vector<wxString>& aProjects );

    void pruneSchematicRows( const wxTreeItemId& aParent, const wxString& aDir );

    /**
     * @brief  Add the file or directory aName to the project tree
     * @param aName = the filename or the directory name to add in tree
     * @param aParent = the wxTreeItemId item where to add sub tree items
     * @param aProjectNames
     * @param aRecurse = true to add file or subdir names to the current tree item
     *                   false to stop file add.
     * @return the Id for the new tree item
     */
    wxTreeItemId addItemToProjectTree( const wxString& aName, const wxTreeItemId& aParent,
                                       std::vector<wxString>* aProjectNames, bool aRecurse );

    /**
     * Search for the item in tree project which is the node of the subdirectory \a aSubDir.
     * @param aSubDir = the directory to find in tree
     * @return the opaque reference to the tree item; if not found, return an invalid tree item
     *         so that wxTreeItemId::IsOk() can be used to test the returned value
     */
    wxTreeItemId findSubdirTreeItem( const wxString& aSubDir );

    /**
     * called when a file or directory is modified/created/deleted
     * The tree project is modified when a file or directory is created/deleted/renamed to
     * reflect the file change
     */
    void onFileSystemEvent( wxFileSystemWatcherEvent& event );

    void onThemeChanged( wxSysColourChangedEvent &aEvent );

    void onGitSyncTimer( wxTimerEvent& event );

    /// Fetch aCommon's remote on a thread this pane never waits for
    void startGitSync( const std::shared_ptr<KIGIT_COMMON>& aCommon );

    void onGitStatusTimer( wxTimerEvent& event );

    void gitStatusTimerHandler();

    /// Background fetches have no window to answer, so each failure goes to the status bar's warnings once,
    /// and a transfer that succeeds clears them.
    void reportGitSyncResult( bool aFetched, std::optional<KIGIT_FAILURE> aKind, const wxString& aSummary );

public:
    KICAD_MANAGER_FRAME*    m_Parent;
    PROJECT_TREE*           m_TreeProject;

private:
    bool                    m_isRenaming;       // Are we in the process of renaming a file
    wxTreeItemId            m_root;
    std::vector<wxString>   m_filters;

    /// Built by projectSchematics(), keyed by SCH_HIERARCHY::PathKey()
    std::optional<std::set<wxString>> m_projectSchematics;

    /// One schematic's sheet references, so a rebuild re-reads only what changed
    std::map<wxString, std::vector<wxString>> m_sheetRefs;

    wxFileSystemWatcher*    m_watcher;          // file system watcher
    PROJECT_TREE_ITEM*      m_selectedItem;
    bool                    m_watcherNeedReset; // true if FileWatcherReset() must be called
                                                // (during an idle time for instance) after
                                                // the main loop event handler is started
    wxString                m_gitCurrentBranchName;
    wxTimer                 m_gitSyncTimer;
    wxTimer                 m_gitStatusTimer;
    std::future<void>       m_gitStatusIconTask;

    /// The background fetch. Closing never waits for it, since a silent server can hold it forever.
    std::unique_ptr<KIGIT_TRANSFER> m_gitSync;
    std::weak_ptr<KIGIT_COMMON>     m_gitSyncSession;

    std::weak_ptr<KIGIT_COMMON> m_gitListenerSession;

    /// Preserve the shortcut targets while the context menu runs its event loop.
    std::vector<wxString>          m_gitMenuBranches;
    std::vector<GIT_IGNORE_TARGET> m_gitMenuIgnoreTargets;
    std::weak_ptr<KIGIT_COMMON>    m_gitMenuSession;

    /// The workspace item of m_menuItemPath, resolved before the context menu opens; empty when not
    /// managed or not resolved in time.
    MDW_OP       m_menuItemOp;
    wxTimer      m_menuLocateWait;
    wxString     m_menuItemPath;
    MDW_ITEM_REF m_menuItem;

    /// The claim actions the open context menu offers on m_menuItem, read from the session's lock tracker
    std::vector<MDW_CLAIM_ACTION> m_menuClaimActions;

    /// Counts right-clicks, so a menu queued for an earlier one does not open
    unsigned m_menuGeneration = 0;

    /// Owns the branch-switch preflight and suppresses callbacks when the project closes.
    std::unique_ptr<KIGIT_QUERY> m_branchQuery;

    std::mutex                                       m_gitTreeCacheMutex;
    std::unordered_map<wxString, wxTreeItemId>       m_gitTreeCache;
    std::mutex                                       m_gitStatusMutex;
    std::map<wxTreeItemId, KIGIT_COMMON::GIT_STATUS> m_gitStatusIcons;

    std::atomic<bool>                                m_gitIconsInitialized;

    /// Raw status of every file in the last pass, so a change with no tree item still reaches the panels
    std::map<wxString, unsigned int> m_gitLastStatus;

    DECLARE_EVENT_TABLE()
};

#endif    // TREEPRJ_FRAME_H
