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

#ifndef FOOTPRINT_EDIT_FRAME_H
#define FOOTPRINT_EDIT_FRAME_H

#include <functional>
#include <memory>
#include <vector>

#include <pcb_base_frame.h>
#include <pcb_base_edit_frame.h>
#include <libraries/library_table.h>
#include <widgets/mdw_part_controller.h>
#include <wx/timer.h>
#include <pcb_io/pcb_io_mgr.h>
#include <widgets/lib_tree.h>
#include <footprint_tree_pane.h>
#include <fp_tree_synchronizing_adapter.h>

class PCB_LAYER_BOX_SELECTOR;
class FP_LIB_TABLE;
class FOOTPRINT_TREE_PANE;
class SYMBOL_LIBRARY_MANAGER;
class FOOTPRINT_EDITOR_SETTINGS;
class EDA_LIST_DIALOG;
class EDITOR_TABS_PANEL;
class FOOTPRINT_EDITOR_TAB_CONTEXT;
class UNDO_REDO_CONTAINER;

class API_HANDLER_FOOTPRINT;
class API_HANDLER_COMMON;
class API_HANDLER_LIBRARIES;

namespace PCB { struct IFACE; }     // A KIFACE coded in pcbnew.cpp


class FOOTPRINT_EDIT_FRAME : public PCB_BASE_EDIT_FRAME, public MDW_PART_EDITOR
{
public:
    ~FOOTPRINT_EDIT_FRAME();

    /**
     * @return the frame name used when creating the frame used to get a reference to this
     *         frame, if exists
     */
    static const wxChar* GetFootprintEditorFrameName();

    /**
     * Replace the tab context at @p aSlot with @p aNew, running @p aInstallSuccessor before the
     * displaced context is destroyed.
     *
     * @p aInstallSuccessor repoints the canvas VIEW at the incoming board; the displaced context is
     * passed in so callers can keep the old board protected during install.
     *
     * Exposed for unit testing of the reuse ordering.
     *
     * @return the raw pointer to the newly installed context.
     */
    static FOOTPRINT_EDITOR_TAB_CONTEXT* placeReusedTabContext(
            std::vector<std::unique_ptr<FOOTPRINT_EDITOR_TAB_CONTEXT>>& aContexts, int aSlot,
            std::unique_ptr<FOOTPRINT_EDITOR_TAB_CONTEXT> aNew,
            const std::function<void( const FOOTPRINT_EDITOR_TAB_CONTEXT& )>& aInstallSuccessor );

    /**
     * Decide whether @p aFootprint opens in its own tab and, if so, detach it from the board it
     * arrived parented to.
     *
     * Only a library footprint with a resolvable identity gets a tab; board-sourced loads and
     * footprints with no nickname keep the legacy single-board behavior.  A footprint that does get
     * a tab must not hold a parent across the switch, which frees the outgoing board.
     *
     * Exposed for unit testing of the hand-off.
     *
     * @return true if the caller should open a tab for @p aFootprint.
     */
    static bool prepareFootprintTabHandoff( FOOTPRINT* aFootprint, bool aHasTabs );

    /**
     * The infobar notice that applies to the footprint being edited.
     */
    enum class EDIT_NOTICE
    {
        NONE,           ///< Nothing to report, so any existing notice is dismissed
        FROM_BOARD,     ///< Editing a footprint pulled off a board, so saving updates the board only
        READ_ONLY_LIB   ///< Editing a footprint whose library cannot be written
    };

    /**
     * Decide which infobar notice applies to @p aFootprint.
     *
     * @p aFootprint is null while the editor holds an empty board, which is the state between
     * Clear_Pcb() and the next load.
     *
     * Exposed for unit testing of the notice selection.
     *
     * @param aFootprint is the footprint to edit the notice for.
     * @param aIsFromBoard is true when the footprint is an instance pulled off a board.
     * @param aIsLibWritable answers whether a named library can be written to.
     */
    static EDIT_NOTICE editNoticeFor( const FOOTPRINT* aFootprint, bool aIsFromBoard,
                                      const std::function<bool( const wxString& )>& aIsLibWritable );

    /// @copydoc PCB_BASE_FRAME::GetModel()
    BOARD_ITEM_CONTAINER* GetModel() const override;
    SELECTION&            GetCurrentSelection() override;

    /**
     * Get if any footprints or libraries have been modified but not saved.
     *
     * @return true if the any changes have not been saved
     */
    bool IsContentModified() const override;

    bool IsCurrentFPFromBoard() const;

    bool IsContentReadOnly() const override;
    void ShowReadOnlyRefusal() override;

    /// Whether the library footprint aId of aProject is a released team part, which must be revised before
    /// it changes
    static bool IsReleasedTeamPart( PROJECT& aProject, const LIB_ID& aId );

    /// Tell the user and return true when the library footprint aId is a released team part
    bool RefuseReleasedChange( const LIB_ID& aId );

    /**
     * Prompt to save each dirty tab that meets the requirements.  Returns false if the user
     * cancels so the window close can be vetoed.
     */
    bool HandleUnsavedChanges( bool aFromBoardOnly );

    FOOTPRINT_EDITOR_SETTINGS* GetSettings();

    /**
     * Return the angle used for rotate operations.
     */
    EDA_ANGLE GetRotationAngle() const override;

    APP_SETTINGS_BASE* config() const override;

    BOARD_DESIGN_SETTINGS& GetDesignSettings() const override;

    const PCB_PLOT_PARAMS& GetPlotSettings() const override;
    void SetPlotSettings( const PCB_PLOT_PARAMS& aSettings ) override;

    MAGNETIC_SETTINGS* GetMagneticItemsSettings() override;

    void LoadSettings( APP_SETTINGS_BASE* aCfg ) override;
    void SaveSettings( APP_SETTINGS_BASE* aCfg ) override;

    COLOR_SETTINGS* GetColorSettings( bool aForceRefresh = false ) const override;

    std::unique_ptr<GRID_HELPER> MakeGridHelper() override;

    const BOX2I GetDocumentExtents( bool aIncludeAllVisible = true ) const override;

    bool canCloseWindow( wxCloseEvent& Event ) override;
    void doCloseWindow() override;
    void CloseFootprintEditor( wxCommandEvent& Event );
    void OnExitKiCad( wxCommandEvent& aEvent );

    /**
     * Switch the currently used canvas (Cairo / OpenGL).
     *
     * It also reinitializes the layer manager that slightly changes with canvases.
     */
    void SwitchCanvas( EDA_DRAW_PANEL_GAL::GAL_TYPE aCanvasType ) override;

    /**
     * Update the layer manager and other widgets from the board setup (layer and items
     * visibility, colors ...).
     */
    void UpdateUserInterface();

    /// @copydoc EDA_DRAW_FRAME::UpdateMsgPanel
    void UpdateMsgPanel() override;

    /**
     * Refresh the library tree and redraw the window
     */
    void HardRedraw() override;

    /**
     * Re create the layer Box by clearing the old list, and building a new one from the new
     * layers names and layer colors.
     *
     * @param aForceResizeToolbar true to resize the parent toolbar or false if not needed
     *                            (mainly in parent toolbar creation or when the layers names
     *                            are not modified).
     */
    void ReCreateLayerBox( bool aForceResizeToolbar = true );

    void configureToolbars() override;

    PLUGIN_ACTION_SCOPE PluginActionScope() const override
    {
        return PLUGIN_ACTION_SCOPE::FOOTPRINT;
    }

    // The Tool Framework initialization, for GAL mode
    void setupTools();

    void OnSaveFootprintAsPng( wxCommandEvent& event );

    bool IsLibraryTreeShown() const override;
    void ToggleLibraryTree() override;
    void FocusLibraryTreeInput() override;

    void ToggleLayersManager();

    /**
     * Save a library to a new name and/or library type.
     *
     * @see #PCB_IO::FootprintSave and #IO_BASE::CreateLibrary
     *
     * @note Saving as a new library type requires the plug-in to support saving libraries
     */
    bool SaveLibraryAs( const wxString& aLibraryPath );

    /// @copydoc PCB_BASE_EDIT_FRAME::OnEditItemRequest()
    void OnEditItemRequest( BOARD_ITEM* aItem ) override;

    void LoadFootprintFromLibrary( LIB_ID aFPID );

    /**
     * Prepare the editor for a new footprint, returning false if the user cancels.
     *
     * With a target library the new footprint opens in its own tab and the other tabs are left
     * intact. Otherwise it falls back to the legacy single-board clear.
     */
    bool BeginNewFootprint( const wxString& aLibrary );

    /**
     * Close the open tab for aFPID, if any, without prompting and leaving the other tabs open. The
     * panel selects a successor when the closed tab was active.
     */
    void CloseFootprintTab( const LIB_ID& aFPID );

    /**
     * Open a session-only tab over a fresh fp-holder board and make it the active tab.
     *
     * For footprints with no library identity yet, e.g. a wizard export or a file import: the tab
     * reads as unnamed and is never de-duplicated against another tab; RenameFootprintTab() promotes
     * it once a save-as names it.
     */
    FOOTPRINT_EDITOR_TAB_CONTEXT* CreateUnsavedFootprintTab();

    /// Drop the open footprint's load baseline, for one that did not come from a file and so has nothing on disk
    /// to have changed.
    void DiscardLoadBaseline();

    /**
     * Update the open tab for aOldId, if any, to the renamed footprint aNewId so its label and key
     * track the rename.
     */
    void RenameFootprintTab( const LIB_ID& aOldId, const LIB_ID& aNewId );

    /**
     * Return true if any footprint editor tab has unsaved changes, or with aLibraryOnly any tab holding a
     * library footprint. A non-empty aNickname counts only the library tabs of aNickname, never board
     * instances or unsaved imports.
     */
    bool HasModifiedFootprintTabs( bool aLibraryOnly = false, const wxString& aNickname = wxEmptyString ) const;

    /// True when the library footprint aId has edits not saved yet, in the canvas or another tab
    bool IsFootprintModified( const LIB_ID& aId ) const;

    /// The footprint aId as open in the canvas or edited in another tab, or nullptr to read it from the library
    FOOTPRINT* GetOpenFootprint( const LIB_ID& aId ) const;

    MDW_PART_CONTROLLER&           TeamPart() override { return m_teamPart; }
    EDA_BASE_FRAME*                PartFrame() override { return this; }
    std::optional<MDW_PART_TARGET> ResolvePart( const LIB_ID& aId ) override;
    LIBRARY_TABLE_TYPE             PartTableType() const override { return LIBRARY_TABLE_TYPE::FOOTPRINT; }
    bool                           OpenPart( const LIB_ID& aId ) override;
    void                           RefreshPart() override;
    void                           CheckInLibrary( const wxString& aNickname ) override;
    bool DescribeForRelease( MDW_RELEASE_ITEM& aItem, const std::vector<LIB_ID>& aReleasing ) override;

    /// Save every tab with unsaved edits to a library footprint, then return to the tab that was
    /// active. False when a save failed; the tabs after it are left unsaved. A non-empty aNickname
    /// limits this to the tabs HasModifiedFootprintTabs() counts for it, and a non-empty aOnly to those footprints.
    bool SaveModifiedLibraryTabs( const wxString& aNickname = wxEmptyString, const std::vector<LIB_ID>& aOnly = {} );

    /**
     * Replace the clean open editor tab matching aFootprint, if any, with the saved footprint.
     *
     * @return true when a tab was replaced.
     */
    bool RefreshLibraryFootprintTab( const FOOTPRINT& aFootprint );

    /**
     * Return the adapter object that provides the stored data.
     */
    wxObjectDataPtr<LIB_TREE_MODEL_ADAPTER>& GetLibTreeAdapter() { return m_adapter; }

    /**
     * Save in an existing library a given footprint.
     *
     * @param aFootprint = the given footprint
     * @return : true if OK, false if abort
     */
    bool SaveFootprint( FOOTPRINT* aFootprint );
    bool DuplicateFootprint( FOOTPRINT* aFootprint );
    bool SaveFootprintAs( FOOTPRINT* aFootprint );
    bool SaveFootprintToBoard( bool aAddNew );
    bool SaveFootprintInLibrary( FOOTPRINT* aFootprint, const wxString& aLibraryName );
    bool RevertFootprint( bool aSkipConfirmation = false );

    /**
     * Must be called after a footprint change in order to set the "modify" flag of the
     * current screen and prepare, if needed the refresh of the 3D frame showing the footprint.
     *
     * Do not forget to call the basic OnModify function to update auxiliary info.
     */
    void OnModify() override;

    /**
     * Delete all and reinitialize the current board.
     */
    void Clear_Pcb();

    /// Return the LIB_ID of the part being edited.
    LIB_ID GetLoadedFPID() const;

    /// Return the LIB_ID of the part selected in the footprint tree, or the loaded part if
    /// there is no selection in the tree.
    LIB_ID GetTargetFPID() const;

    void ClearModify();

    /**
     * Create a file containing only one footprint.
     */
    void ExportFootprint( FOOTPRINT* aFootprint );

    /**
     * Read a file containing only one footprint.
     *
     * The import function can also read gpcb footprint file, in Newlib format.
     * (One footprint per file, Newlib files have no special ext.)
     */
    FOOTPRINT* ImportFootprint( const wxString& aName = wxT( "" ) );

    /**
     * Load a footprint from the main board into the Footprint Editor.
     *
     * @param aFootprint = the footprint to load. If NULL, the user will be asked for a
     *                     footprint reference.
     * @return true if a footprint is loaded.
     */
    bool LoadFootprintFromBoard( FOOTPRINT* aFootprint );

    /**
     * Display the list of footprints currently existing on the BOARD.
     *
     * @return the selected footprint or nullptr
     */
    FOOTPRINT* SelectFootprintFromBoard( BOARD* aPcb );

    /**
     * Delete the given footprint from its library.
     */
    bool DeleteFootprintFromLibrary( const LIB_ID& aFPID, bool aConfirm );

    /**
     * @return the color of the grid
     */
    COLOR4D GetGridColor() override;

    /// @copydoc PCB_BASE_FRAME::SetActiveLayer()
    void SetActiveLayer( PCB_LAYER_ID aLayer ) override;

    void OnDisplayOptionsChanged() override;

    void ActivateGalCanvas() override;

    /**
     * Load a KiCad board (.kicad_pcb) from \a aFileName.
     *
     * @param aFileSet is the BOARD file to load, a vector of one element.
     * @param aCtl is the KICTL_ bits, one to indicate that an append of the board file
     *             \a  aFileName to the currently loaded file is desired.  @see #KIWAY_PLAYER
     *             for bit defines.
     * @return false if file load fails, otherwise true.
     */
    bool OpenProjectFiles( const std::vector<wxString>& aFileSet, int aCtl = 0 ) override;

    /**
     * Override from PCB_BASE_EDIT_FRAME which adds a footprint to the editor's dummy board,
     * NOT to the user's PCB.
     */
    void AddFootprintToBoard( FOOTPRINT* aFootprint ) override;

    /**
     * Override from PCB_BASE_FRAME which reloads the footprint from the library without
     * setting the footprint watcher
     */
    void ReloadFootprint( FOOTPRINT* aFootprint ) override;

    /**
     * Update visible items after a language change.
     */
    void ShowChangedLanguage() override;

    /**
     * Called after the preferences dialog is run.
     */
    void CommonSettingsChanged( int aFlags ) override;

    LIB_TREE* GetLibTree() const override
    {
        return m_treePane->GetLibTree();
    }

    /**
     * Synchronize the footprint library tree to the current state of the footprint library
     * table.
     */
    void SyncLibraryTree( [[maybe_unused]] bool aProgress );

    /**
     * Redisplay the library tree.  Used after changing modified states, descriptions, etc.
     */
    void RefreshLibraryTree();

    /**
     * Update a single node in the library tree.
     */
    void UpdateLibraryTree( const wxDataViewItem& treeItem, FOOTPRINT* aFootprint );

    /// Reload displayed items and sets view.
    void UpdateView();

    void UpdateTitle();

    void FocusOnLibID( const LIB_ID& aLibID );

    void KiwayMailIn( KIWAY_MAIL_EVENT& mail ) override;

    /**
     * Return the tabbed-document strip, or nullptr if the tabs UI is not mounted.
     */
    EDITOR_TABS_PANEL* GetTabsPanel() const { return m_tabsPanel; }

    /**
     * Advance the active tab forward or backward in MRU order.
     */
    void AdvanceFootprintTab( bool aForward );

    /**
     * Request closing the active tab, prompting to save if it is modified.
     */
    void CloseActiveFootprintTab();

    DECLARE_EVENT_TABLE()

protected:
    /// protected so only friend PCB::IFACE::CreateWindow() can act as sole factory.
    FOOTPRINT_EDIT_FRAME( KIWAY* aKiway, wxWindow* aParent );

    /**
     * Make sure the footprint info list is loaded (with a progress dialog) and then initialize
     * the footprint library tree.
     */
    void initLibraryTree();

    void restoreLastFootprint();
    void retainLastFootprint();

    void updateEnabledLayers();

    /**
     * Update the infobar for the currently-active tab.
     */
    void updateInfoBar();

    /// Follow the open footprint's team part; aReload reads its state from its source again, aKeepUnresolved
    /// keeps the current part when it no longer resolves, and aDigest digests the footprint as edited now.
    void refreshTeamPart( bool aReload, bool aKeepUnresolved = false, bool aDigest = true );

    /// Refresh the tree and the open part whenever a team library's listing lands
    void listenForTeamListings();

    static std::optional<MDW_PART_TARGET> resolveTeamPart( PROJECT& aProject, const LIB_ID& aId );

    bool SaveForRelease( std::vector<MDW_RELEASE_ITEM>& aItems ) override;
    void GetLatest() override;

    bool CanReloadPart( bool aDiscardEdits ) override;

    /// Read the open team footprint again from its file, which the editor did not write; false while edits it may
    /// not drop, a dialog or a tool hold it.
    bool ReloadPart( bool aDiscardEdits ) override;

    std::optional<std::string> CurrentFormat( const std::string& aDestination, const std::vector<std::string>& aFolder,
                                              const std::string& aPartFile, const wxString& aName ) override;

    /// Recheck the infobar's outcome once no tool runs, since an open tool may be what it describes
    void PopTool( const TOOL_EVENT& aEvent ) override;

    /// True when a tab other than the active one holds unsaved edits to aId
    bool hasModifiedTab( const LIB_ID& aId ) const;

    /// The library tab open on aId, or nullptr
    FOOTPRINT_EDITOR_TAB_CONTEXT* findLibraryTab( const LIB_ID& aId ) const;

    /**
     * @brief (Re)Create the menubar for the Footprint Editor frame
     */
    void doReCreateMenuBar() override;

    /**
     * Run the Footprint Properties dialog and handle changes made in it.
     */
    void editFootprintProperties( FOOTPRINT* aFootprint );

    void setupUIConditions() override;

    void onPluginAvailabilityChanged( wxCommandEvent& aEvt );

    void centerItemIdleHandler( wxIdleEvent& aEvent );

    /**
     * Cycle footprint tabs from the CHAR_HOOK stream, since GTK cannot register WXK_TAB as a menu
     * accelerator.
     *
     * Yields to the appearance panel's preset cycle when that panel holds focus.
     */
    void OnTabCharHook( wxKeyEvent& aEvent );

protected:
    FOOTPRINT_EDITOR_SETTINGS*  m_editorSettings;

private:
    friend struct PCB::IFACE;

    /**
     * Find or create the tab for aLibId over its own fp-holder board and make it the active tab.
     */
    FOOTPRINT_EDITOR_TAB_CONTEXT* findOrCreateFootprintTab( const LIB_ID& aLibId, bool aAsPreview );

    /**
     * Find or create the instance tab for a placed board footprint and make it the active tab.
     *
     * Re-editing the same board footprint focuses the existing tab; otherwise a session-only instance
     * tab is created over a fresh fp-holder board carrying @p aBoardFootprint cloned, and the
     * editor-to-board UUID remap is recorded on the new tab for save-back. The clone is created here;
     * the caller retains ownership of @p aBoardFootprint.
     */
    FOOTPRINT_EDITOR_TAB_CONTEXT* findOrCreateFootprintInstanceTab( FOOTPRINT* aBoardFootprint );

    /**
     * Replace the active board's footprint with aFootprint and re-point the file watcher at it.
     *
     * Takes ownership. Does no tab bookkeeping, so callers that need a tab for aFootprint must open
     * it first.
     */
    void installFootprintOnActiveBoard( FOOTPRINT* aFootprint );

    /**
     * Make aCtx the active tab, borrowing its board without deleting the outgoing one.
     */
    void activateFootprintTab( FOOTPRINT_EDITOR_TAB_CONTEXT* aCtx );

    /// Return an empty board set up to hold a footprint for editing.
    static std::unique_ptr<BOARD> makeFpHolderBoard( FOOTPRINT_EDITOR_SETTINGS* aCfg );

    /**
     * Install aBoard as the active document non-destructively, wiring the tool environment and
     * resetting the tools before the caller frees any outgoing context.
     *
     * aCtx is null for a frame-owned empty board. Never calls the base SetBoard or frees a board
     * m_pcb references.
     */
    void installFootprintTabBoard( FOOTPRINT_EDITOR_TAB_CONTEXT* aCtx, BOARD* aBoard );

    /// Fold a pad being edited back together, so its primitives are not left as loose copper.
    void recombineEditedPad();

    /// Make a copy of aFootprint the open footprint's baseline, which a revert restores and a save checks the
    /// library file against.
    void setLoadBaseline( const FOOTPRINT& aFootprint );

    /// Reload the unedited library tabs whose footprint files changed on disk, as after a git pull, and retry
    /// while a tool, a dialog or a library load holds the editor.
    void refreshStaleFootprintTabs();

    /// Ask before saving aFootprint into aLibrary replaces a change made to its file since the baseline was read,
    /// and refuse while that file cannot be read. aReplaces is set when the user agreed to replace such a change.
    bool confirmSaveOverChangedFootprint( const FOOTPRINT* aFootprint, const wxString& aLibrary, bool& aReplaces );

    /// True when aOnDisk, the footprint as its library file holds it now, is not what aLoaded was read as.
    static bool footprintChangedOnDisk( const FOOTPRINT& aLoaded, const FOOTPRINT* aOnDisk );

    /**
     * Snapshot the active tab's view/selection, fold the dirty state back into it, and clear
     * m_activeTab.
     *
     * The board borrow stays until the next borrowBoardNonDestructive swaps it.
     */
    void detachActiveFootprintTab();

    /**
     * Swap the frame's borrowed board pointer to aBoard without deleting the previous board, which
     * a tab context owns on a tab switch.
     */
    void borrowBoardNonDestructive( BOARD* aBoard );

    /**
     * Prompt to save if needed, then drop the tab context at aIdx. Returns false to veto.
     */
    bool promptAndCloseFootprintTab( int aIdx );

    /**
     * True if any non-active tab has unsaved edits.  Used to veto a session-end query early, since
     * those tabs are invisible to IsContentModified (which sees only the active tab).
     */
    bool hasDirtyInactiveTabs() const;

    /**
     * Free the transient board items a detached context's lists own before it is destroyed, which
     * the bare container destructor leaks.
     */
    void freeFootprintTabUndoRedo( FOOTPRINT_EDITOR_TAB_CONTEXT& aCtx );

    /**
     * Free both the transient board items and the command wrappers in the given lists.
     *
     * The frame's ClearUndoRedoList() frees only the wrappers, so use this to discard a tab's
     * history.
     */
    void freeUndoRedoCommandsWithItems( UNDO_REDO_CONTAINER& aUndo, UNDO_REDO_CONTAINER& aRedo );

    /**
     * Re-query and re-render the tab labels from the active context's modified state.
     */
    void refreshFootprintTabState();

    /**
     * Install aReplacement as the active document non-destructively, then drop every tab context
     * and free the boards they own.
     *
     * Installing the successor before freeing keeps tools off a freed board during a full clear.
     * The frame owns aReplacement afterwards like the bootstrap board.
     */
    void detachTabsForFullClear( BOARD* aReplacement );

    /**
     * True when a tab context owns the frame's borrowed board, so the frame must not delete it.
     */
    bool activeBoardOwnedByTab() const;

    void reportLibraryNotEnabled( const wxString& aNickname );

    /// Load a footprint another frame named, leaving no stale selection in the tree
    void openLibraryFootprint( const LIB_ID& aFPID );

    FOOTPRINT_TREE_PANE*        m_treePane;
    LIB_ID                      m_centerItemOnIdle;

    /// Tree target a sync could not find because its library was still loading, reselected once it has loaded
    /// while the canvas still shows m_pendingTreeCanvas.
    LIB_ID                      m_pendingTreeTarget;
    LIB_ID                      m_pendingTreeCanvas;

    wxObjectDataPtr<LIB_TREE_MODEL_ADAPTER> m_adapter;

    bool                        m_show_layer_manager_tools;

    std::unique_ptr<FOOTPRINT>  m_originalFootprintCopy;
    wxString                    m_footprintNameWhenLoaded;
    MDW_PART_CONTROLLER m_teamPart;   ///< Release state of the footprint when it lives in a team library
    wxTimer             m_teamDigest; ///< Digests the team part once a burst of edits settles
    wxTimer             m_staleTabsTimer; ///< Retries refreshStaleFootprintTabs() once the editor is free
    std::map<KIID, KIID>        m_boardFootprintUuids;

    EDITOR_TABS_PANEL*          m_tabsPanel;
    FOOTPRINT_EDITOR_TAB_CONTEXT* m_activeTab;
    std::vector<std::unique_ptr<FOOTPRINT_EDITOR_TAB_CONTEXT>> m_tabContexts;

    /// Set while a full clear tears the tab strip down so the panel's close-driven re-activation does
    /// not re-borrow a tab-owned board about to be freed.
    bool                        m_suppressTabActivation;

    /// Board still owned by a displaced preview context while AddTab() synchronously installs its successor.
    BOARD*                      m_protectedBorrowedBoard;

    /// While true, promptAndCloseFootprintTab() skips the unsaved-changes dialog.
    bool m_silentFootprintTabClose;

    std::unique_ptr<API_HANDLER_FOOTPRINT> m_apiHandler;
    std::unique_ptr<API_HANDLER_COMMON>    m_apiHandlerCommon;
    std::unique_ptr<API_HANDLER_LIBRARIES> m_apiHandlerFpLibs;
};

#endif      // FOOTPRINT_EDIT_FRAME_H
