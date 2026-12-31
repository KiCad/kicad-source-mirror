/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2015 Jean-Pierre Charras, jp.charras wanadoo.fr
 * Copyright (C) 2008 Wayne Stambaugh <stambaughw@gmail.com>
 * Copyright (C) 2023 CERN (www.cern.ch)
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

#ifndef  SCH_EDIT_FRAME_H
#define  SCH_EDIT_FRAME_H

#include <stddef.h>
#include <vector>
#include <wx/cmndata.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/string.h>
#include <wx/treectrl.h>
#include <wx/utils.h>
#include <wx/filename.h>

#include <core/typeinfo.h>
#include <eda_base_frame.h>
#include <eeschema_settings.h>
#include <math/box2.h>
#include <sch_base_frame.h>
#include <template_fieldnames.h>
#include <widgets/net_navigator_tree.h>
#include <map>
#include <connectivity/conn_subscription.h>
#include <mdw/client/mdw_subscription.h>

class SCH_ITEM;
class EDA_ITEM;
class SCH_LINE;
class SCH_TEXT;
class SCH_BITMAP;
class SCH_SHEET;
class SCH_SHEET_PATH;
class SCH_SHEET_PIN;
class SCH_SYMBOL;
class SCH_FIELD;
class SCH_JUNCTION;
class SCHEMATIC;
class SCH_COMMIT;
class SCH_DESIGN_BLOCK_PANE;
class PANEL_REMOTE_SYMBOL;
class DIALOG_BOOK_REPORTER;
class DIALOG_ERC;
class DIALOG_SYMBOL_FIELDS_TABLE;
class RESCUER;
class HIERARCHY_PANE;
class API_HANDLER_COMMON;
class API_HANDLER_LIBRARIES;
class API_HANDLER_SCH;
class DIALOG_SCHEMATIC_SETUP;
class PROGRESS_REPORTER;
class wxSearchCtrl;
class wxGenericTreeCtrl;
class BITMAP_BUTTON;
class MDW_STATUS_PILL;
class TOOL_MANAGER;


namespace SCH_CONNECTIVITY
{
class NAVIGATION_QUERY;
}

/// Schematic search type used by the socket link with Pcbnew
enum SCH_SEARCH_T
{
    HIGHLIGHT_PIN,
    HIGHLIGHT_SYMBOL
};


wxDECLARE_EVENT( EDA_EVT_SCHEMATIC_CHANGING, wxCommandEvent );
wxDECLARE_EVENT( EDA_EVT_SCHEMATIC_CHANGED, wxCommandEvent );


/**
 * Tree view item data for the net navigator.
 */
class NET_NAVIGATOR_ITEM_DATA : public wxTreeItemData
{
public:
    NET_NAVIGATOR_ITEM_DATA( const SCH_SHEET_PATH& aSheetPath, const SCH_ITEM* aItem ) :
        m_sheetPath( aSheetPath ),
        m_item( aItem )
    {
    }

    NET_NAVIGATOR_ITEM_DATA() :
        m_item( nullptr )
    {
    }

    SCH_SHEET_PATH& GetSheetPath() { return m_sheetPath; }
    const SCH_ITEM* GetItem() const { return m_item; }

    bool operator==( const NET_NAVIGATOR_ITEM_DATA& aRhs ) const
    {
        return ( m_sheetPath == aRhs.m_sheetPath ) && ( m_item == aRhs.m_item );
    }

    NET_NAVIGATOR_ITEM_DATA& operator=( const NET_NAVIGATOR_ITEM_DATA& aItemData )
    {
        if( this == &aItemData )
            return *this;

        m_sheetPath = aItemData.m_sheetPath;
        m_item = aItemData.m_item;

        return *this;
    }

private:
    SCH_SHEET_PATH m_sheetPath;
    const SCH_ITEM* m_item;
};


/**
 * Schematic editor (Eeschema) main window.
 */
class SCH_EDIT_FRAME : public SCH_BASE_FRAME
{
public:
    SCH_EDIT_FRAME( KIWAY* aKiway, wxWindow* aParent );
    ~SCH_EDIT_FRAME() override;

    SCH_SCREEN* GetScreen() const override;

    SELECTION& GetCurrentSelection() override;

    SCHEMATIC& Schematic() const;

    std::unique_ptr<GRID_HELPER> MakeGridHelper() override;

    /**
     * Allow edit frame to show/hide hidden pins.
     */
    bool GetShowAllPins() const override;

    /**
     * Save changes to the project settings to the project (.pro) file.
     */
    void SaveProjectLocalSettings() override;

    /**
     * Load the KiCad project file (*.pro) settings specific to Eeschema.
     *
     * @return True if the project file was loaded correctly.
     */
    bool LoadProjectSettings();

    /// Apply the project file's render settings.  The drawing sheet name is left alone because
    /// Page Settings holds an unsaved choice in BASE_SCREEN until the schematic is saved.
    void ApplyProjectFileSettings();

    /**
     * Bring the frame in line with a project file that was reread from disk.
     *
     * Every value this frame copies out of the project file and writes back on save must be
     * refreshed here; a copy left stale silently undoes the new file on the next save.
     */
    void ReloadProjectFileSettings();

    /**
     * Update what depends on the schematic's project settings after they changed in memory.
     * @param aAliasesChanged rebuilds connectivity for the new bus alias members.
     */
    void RefreshProjectSettings( bool aAliasesChanged );

    /**
     * Load the drawing sheet file.
     */
    void LoadDrawingSheet();

    void ShowSchematicSetupDialog( const wxString& aInitialPage = wxEmptyString );

    void LoadSettings( APP_SETTINGS_BASE* aCfg ) override;
    void SaveSettings( APP_SETTINGS_BASE* aCfg ) override;

    void CreateDefaultScreens();

    void setupUIConditions() override;

    /**
     * Get if the current schematic has been modified but not saved.
     *
     * @return true if the any changes have not been saved
     */
    bool IsContentModified() const override;

    /**
     * Must be called after a schematic change in order to set the "modify" flag and update other
     * data structures and GUI elements.
     */
    void OnModify() override;

    /**
     * Set whether the schematic has unsaved changes.
     *
     * @param aModified is true when the schematic has unsaved changes.
     */
    void SetContentModified( bool aModified );

    /// Recompute the Design Workspace status pill from the active project's session and
    /// re-observe its event bus. Safe to call with no binding or in standalone mode.
    void UpdateWorkspacePill();

    SEVERITY GetSeverity( int aErrorCode ) const override;

    /**
     * Return a human-readable description of the current screen.
     */
    wxString GetScreenDesc() const override;
    wxString GetFullScreenDesc() const override;

    /**
     * Execute a remote command sent via a socket on port KICAD_SCH_PORT_SERVICE_NUMBER (which
     * defaults to 4243).
     *
     * When user selects a footprint or pin in Pcbnew, Eeschema shows that same symbol or pin
     * and moves cursor on the item.
     *
     * Valid commands are:
     * \li \c \$PART: \c "reference" Put cursor on symbol.
     * \li \c \$PART: \c "reference" \c \$REF: \c "ref" Put cursor on symbol reference.
     * \li \c \$PART: \c "reference" \c \$VAL: \c "value" Put cursor on symbol value.
     * \li \c \$PART: \c "reference" \c \$PAD: \c "pin name" Put cursor on the symbol pin.
     * \li \c \$NET: \c "netname" Highlight a specified net
     * \li \c \$CLEAR: \c "HIGHLIGHTED" Clear symbols highlight
     * <p>
     *
     * They are a keyword followed by a quoted string.
     *
     * @param cmdline is the command received from Pcbnew.
     */
    void ExecuteRemoteCommand( const char* cmdline ) override;

    void HandleRemoteNetHighlight( const wxString& aNetName );

    void KiwayMailIn( KIWAY_MAIL_EVENT& aEvent ) override;

    /**
     * Refresh the display of any operating points.  Called after a .op simulation completes.
     */
    void RefreshOperatingPointDisplay();

    /**
     * Redraw the displayed symbols after a sheet suffix change made on another screen.
     */
    void RefreshComposedReferences();

    /**
     * Automatically set the rotation of an item (if the item supports it).
     */
    void AutoRotateItem( SCH_SCREEN* aScreen, SCH_ITEM* aItem );

    /**
     * Update the hierarchy navigation tree and history
     */
    void UpdateHierarchyNavigator( bool aRefreshNetNavigator = true, bool aClear = false );

    /**
     * Update the hierarchy navigation tree labels.
     *
     * No change for the tree, only the labels are updated, after editing a sheet
     * name or a sheet number.
     */
    void UpdateLabelsHierarchyNavigator();

    /**
     * Update the hierarchy navigation tree selection (cross-probe from schematic to hierarchy
     * pane).
     */
    void UpdateHierarchySelection();

    /**
     * Design block panel options have changed and the panel needs to be refreshed.
     */
    void UpdateDesignBlockOptions();

    void AddVariant();

    void RemoveVariant();

    void EditVariantDescription();

    void RenameVariant();

    void CopyVariant();

    /**
     * Refill the toolbar variant control and any open symbol fields table from the schematic.
     *
     * The control selects the schematic's current variant.
     */
    void SyncVariantUI();

    void SetCurrentVariant( const wxString& aVariantName );

    /**
     * Show a dialog to create a new variant with name and description.
     *
     * @return true if a variant was created, false if cancelled or invalid input
     */
    bool ShowAddVariantDialog( wxWindow* aParent = nullptr );

    void onVariantSelected( wxCommandEvent& aEvent );

    /**
     * Test all of the connectable objects in the schematic for unused connection points.
     */
    void TestDanglingEnds();

    /**
     * Send items to board editor for selection.
     *
     * This is used for when the Eeschema user is using the cross-probe tool.
     *
     * @param aItems are the items to select
     * @param aForce select the element in Pcbnew whether or not the user has the select option
     *        chosen
     */
    void SendSelectItemsToPcb( const std::vector<EDA_ITEM*>& aItems, bool aForce );

    /**
     * Send a net name to Pcbnew for highlighting.
     *
     * @param aNetName is the name of a net, or empty string to clear highlight
     */
    void SendCrossProbeNetName( const wxString& aNetName );

    /**
     * Send a connection (net or bus) to Pcbnew for highlighting.
     *
     * @param aName is the net or bus name to highlight, or empty to clear.
     */
    void SetCrossProbeConnection( const wxString& aName );

    /**
     * Tell Pcbnew to clear the existing highlighted net, if one exists
     */
    void SendCrossProbeClearHighlight();

    bool HandleApiRequest( const std::string& aRequest, std::string& aResponse );

    const wxString& GetHighlightedConnection() const
    {
        return m_highlightedConn;
    }

    const wxString& GetHighlightedNetChain() const
    {
        return m_highlightedNetChain;
    }

    void SetHighlightedConnection( const wxString& aConnection, const NET_NAVIGATOR_ITEM_DATA* aSelection = nullptr,
                                   bool aForceNetNavigatorRefresh = false );

    void DirtyHighlightedConnection() { m_highlightedConnChanged = true; }

    void SetHighlightedNetChain( const wxString& aNetChain )
    {
        m_highlightedNetChain = aNetChain;
        if( m_schematic )
            m_schematic->SetHighlightedNetChain( aNetChain );
    }

    /**
     * Check if we are ready to write a netlist file for the current schematic.
     *
     * Test for some issues (missing or duplicate references and sheet names).
     *
     * @param aAnnotateMessage a message to put up in case annotation needs to be performed.
     * @param aUserCancelled if non-null, set to true when the failure is a deliberate user
     *                       cancel (answering No to the duplicate-sheet-names prompt) rather
     *                       than an unresolved annotation problem.
     * @return true if all is well (i.e. you can call WriteNetListFile next).
     */
    bool ReadyToNetlist( const wxString& aAnnotateMessage, bool* aUserCancelled = nullptr );

    /**
     * Create a netlist file.
     *
     * @param aFormat is the netlist format (NET_TYPE_PCBNEW ...).
     * @param aFullFileName is the full netlist file name.
     * @param aNetlistOptions is the netlist options using OR'ed bits.
     * <p>
     * For SPICE netlist only:
     *      if NET_USE_NETNAMES is set, use net names from labels in schematic
     *                             else use net numbers (net codes)
     *      if NET_USE_X_PREFIX is set : change "U" and "IC" reference prefix to "X"
     * </p>
     * @param aReporter is a #REPORTER to report error messages, can be a nullptr.
     * @return true if success.
     */
    bool WriteNetListFile( int aFormat, const wxString& aFullFileName, unsigned aNetlistOptions,
                           REPORTER* aReporter = nullptr );

    /**
     * Clear the current symbol annotation.
     *
     * @param aAnnotateScope See #ANNOTATE_SCOPE_T
     * @param aRecursive  Annotation should descend into and annotate subsheets
     * @param aReporter A sink for error messages.  Use NULL_REPORTER if you don't need errors.
     */
    void DeleteAnnotation( ANNOTATE_SCOPE_T aAnnotateScope, bool aRecursive, REPORTER& aReporter );

    /**
     * Annotate the symbols in the schematic that are not currently annotated.
     *
     * Multi-unit symbols are annotated together. E.g. if two symbols were R8A and R8B, they may
     * become R3A and R3B, but not R3A and R3C or R3C and R4D.
     *
     * @param aCommit Transaction container used to record changes for undo/redo
     * @param aAnnotateScope See #ANNOTATE_SCOPE_T
     * @param aSortOption Define the annotation order.  See #ANNOTATE_ORDER_T.
     * @param aAlgoOption Define the annotation style.  See #ANNOTATE_ALGO_T.
     * @param aRecursive  Annotation should descend into and annotate subsheets
     * @param aStartNumber The start number for non-sheet-based annotation styles.
     * @param aResetAnnotation Clear any previous annotation if true.  Otherwise, keep the
     *                         existing symbol annotation.
     * @param aRegroupUnits regroups symbol units when true.
     * @param aRepairTimestamps Test for and repair any duplicate time stamps if true.
     *                          Otherwise, keep the existing time stamps.  This option
     *                          could change previous annotation because time stamps are
     *                          used to handle annotation in complex hierarchies.
     * @param aReporter A sink for error messages.  Use NULL_REPORTER if you don't need errors.
     *
     * When the sheet number is used in annotation, each sheet annotation starts from sheet
     * number * 100.  In other words the first sheet uses 100 to 199, the second sheet uses
     * 200 to 299, and so on.
     */
    void AnnotateSymbols( SCH_COMMIT* aCommit, ANNOTATE_SCOPE_T aAnnotateScope, ANNOTATE_ORDER_T aSortOption,
                          ANNOTATE_ALGO_T aAlgoOption, bool aRecursive, int aStartNumber, bool aResetAnnotation,
                          bool aRegroupUnits, bool aRepairTimestamps, REPORTER& aReporter );

    /**
     * Check for annotation errors.
     *
     * The following list of items are checked:
     * - Symbols that are not annotated.
     * - Duplicate symbol references.
     * - Multiple part per package symbols where the part number is greater number of parts in
     *   the package.
     * - Multiple part per package symbols where the reference designator is different between
     *   parts.
     *
     * @param aErrorHandler
     * @param aAnnotateScope See #ANNOTATE_SCOPE_T Check the current sheet only if true.
     *                       Otherwise check the entire schematic.
     * @param aRecursive
     * @return Number of annotation errors found.
     */
    int CheckAnnotate( ANNOTATION_ERROR_HANDLER aErrorHandler, ANNOTATE_SCOPE_T aAnnotateScope,
                       bool aRecursive );

    /**
     * Run a modal version of the annotate dialog for a specific purpose.
     *
     * @param aMessage A user message indicating the purpose.
     * @return the result of ShowModal()
     */
    int ModalAnnotate( const wxString& aMessage );

    // Functions used for hierarchy handling
    SCH_SHEET_PATH& GetCurrentSheet() const;

    void SetCurrentSheet( const SCH_SHEET_PATH& aSheet );

    void UpdateItem( EDA_ITEM* aItem, bool isAddOrDelete = false, bool aUpdateRtree = false ) override;

    /**
     * Rebuild the GAL and redraw the screen.
     *
     * Call when something went wrong.
     */
    void HardRedraw() override;

    /**
     * Draw the current sheet on the display.
     */
    void DisplayCurrentSheet();

    /**
     * Use the wxWidgets print code to draw an image of the current sheet onto the clipboard.
     */
    void DrawCurrentSheetToClipboard();

    /**
     * Called when modifying the page settings.
     *
     * In derived classes it can be used to modify parameters like draw area size, and any other
     * local parameter related to the page settings.
     */
    void OnPageSettingsChange() override;

    /**
     * Set the m_ScreenNumber and m_NumberOfScreens members for screens.
     *
     * @note This must be called after deleting or adding a sheet and when entering a sheet.
     */
    void SetSheetNumberAndCount();

    wxPageSetupDialogData& GetPageSetupData() { return m_pageSetupData; }

    void NewProject();
    void LoadProject();
    void ProjectChanged() override;

    /**
     * Save the currently-open schematic (including its hierarchy) and associated project.
     *
     * @param aSaveAs is true to perform a Save As operation (rename the schematic and project).
     *                This may only be done in standalone mode.
     * @return true if the schematic was saved
     */
    bool SaveProject( bool aSaveAs = false );

    bool OpenProjectFiles( const std::vector<wxString>& aFileSet, int aCtl = 0 ) override;

    /**
     * Reload the schematic and all its sheets from disk.
     * The caller handles confirmation before unsaved edits are discarded.
     *
     * @return false when there is no filename or the reload fails.
     */
    bool ReloadFromDisk();

    /**
     * Ask whether to reload when that would discard unsaved edits.
     *
     * @return true when there are no unsaved edits or the user chose to reload.
     */
    bool ConfirmReloadFromDisk( const wxString& aMessage, const wxString& aTitle );

    /**
     * Check whether the last read of the project file brought a top-level sheet list that the
     * open schematic does not have.  An unsaved change made here is not one.  A reread list that
     * matches the open sheets is settled.
     */
    bool TopLevelSheetsChangedOnDisk();

    void SetSchematic( SCHEMATIC* aSchematic );

    wxString GetCurrentFileName() const override;

    bool CanAcceptApiCommands() override;

    /**
     * Check if any of the screens has unsaved changes and asks the user whether to save or
     * drop them.
     *
     * @return True if user decided to save or drop changes, false if the operation should be
     *         canceled.
     */
    bool AskToSaveChanges();

    SCH_JUNCTION* AddJunction( SCH_COMMIT* aCommit, SCH_SCREEN* aScreen, const VECTOR2I& aPos );

    /**
     * If any single wire passes through _both points_, remove the portion between the two points,
     * potentially splitting the wire into two.
     *
     * @param aCommit Transaction container used to record changes for undo/redo
     * @param aStart The starting point for trimming
     * @param aEnd The ending point for trimming
     * @return True if any wires were changed by this operation
     */
    bool TrimWire( SCH_COMMIT* aCommit, const VECTOR2I& aStart, const VECTOR2I& aEnd );

    void OnOpenPcbnew();
    void OnOpenCvpcb();
    void OnUpdatePCB();
    void OnAnnotate();

    /**
     * Verify that \a aSheet will not cause a recursion error in \a aCurrentSheet.
     *
     * @param aSheet is the #SCH_SHEET object to test.
     * @param aCurrentSheet is the #SCH_SHEET_PATH where \a aSheet is going to reside.
     * @return true if \a aSheet will cause a recursion error in \a aCurrentSheet.
     */
    bool CheckSheetForRecursion( SCH_SHEET* aSheet, SCH_SHEET_PATH* aCurrentSheet );

    /**
     * Check \a aSchematicFileName for a potential file name case sensitivity clashes.
     *
     * On platforms where file names are case sensitive, it is possible to schematic sheet
     * file names that would cause issues on platforms where file name are case insensitive.
     * File names foo.sch and Foo.sch are unique files on Linux and MacOS but on Windows
     * this would result in a broken schematic.
     *
     * @param aOldName
     * @param aSchematicFileName is the absolute path and file name of the file to test.
     * @return true if the user accepts the potential file name clash risk.
     */
    bool AllowCaseSensitiveFileNameClashes( const wxString& aOldName,
                                            const wxString& aSchematicFileName );

    /**
     * Edit an existing sheet or add a new sheet to the schematic.
     *
     * When \a aSheet is a new sheet:
     * - and the file name already exists in the schematic hierarchy, the screen associated
     *   with the sheet found in the hierarchy is associated with \a aSheet.
     * - and the file name already exists on the system, then \a aSheet is loaded with the
     *   existing file.
     * - and the file name does not exist in the schematic hierarchy or on the file system,
     *   then a new screen is created and associated with \a aSheet.
     *
     * When \a aSheet is an existing sheet:
     * - and the file name already exists in the schematic hierarchy, the current associated
     *   screen is replace by the one found in the hierarchy.
     * - and the file name already exists on the system, the current associated screen file
     *   name is changed and the file is loaded.
     * - and the file name does not exist in the schematic hierarchy or on the file system,
     *   the current associated screen file name is changed and saved to disk.
     *
     * Note: the screen is not refresh. The caller is responsible to do that
     *
     * @param aSheet is the sheet to edit
     * @param aHierarchy is the current hierarchy containing aSheet
     * @param aIsUndoable is a reference to a bool to know if this operation must clear
     * the undo-redo list, since the operation is not reversible.
     * @param aClearAnnotationNewItems is a reference to a bool to know if the items managed by
     * this sheet need to have their annotation cleared i.e. when an existing item list is used.
     * it can happens when the edited sheet used an existing file, or becomes a new instance
     * of a already existing sheet.
     * @param aUpdateHierarchyNavigator is an optional flag to indicate the sheet changes require
     *                                  the hierarchy navigator panel to be updated.
     * @param aSourceSheetFilename is an optional filename to copy the new sheet from
     */
    bool EditSheetProperties( SCH_SHEET* aSheet, SCH_SHEET_PATH* aHierarchy,
                              bool* aIsUndoable = nullptr, bool* aClearAnnotationNewItems = nullptr,
                              bool* aUpdateHierarchyNavigator = nullptr,
                              wxString* aSourceSheetFilename = nullptr );

    void InitSheet( SCH_SHEET* aSheet, const wxString& aNewFilename );

    /**
     * Change the file backing a schematic sheet.
     *
     * Handles path normalization, case-clash checks, hierarchy search for existing screens,
     * file-exists checks, user confirmation prompts, file saving/copying, recursion checks,
     * screen linking, instance creation, LoadSheetFromFile with error recovery, and
     * RecalculateConnections + BuildSheetList repair.
     *
     * @param aSheet the sheet whose backing file is being changed
     * @param aNewFilename new relative filename (unix separators, extension already ensured)
     * @param aClearAnnotationNewItems if non-null, set true when loaded content needs
     *                                 annotation clearing
     * @param aIsUndoable if non-null, set false when the operation is not reversible
     * @param aSourceSheetFilename if non-null and non-empty, source file to copy from
     *                             (design-block import)
     * @return true on success
     */
    bool ChangeSheetFile( SCH_SHEET* aSheet, const wxString& aNewFilename,
                          bool* aClearAnnotationNewItems = nullptr,
                          bool* aIsUndoable = nullptr,
                          const wxString* aSourceSheetFilename = nullptr );

    /**
     * Load a the KiCad schematic file \a aFileName into the sheet \a aSheet.
     *
     * If \a aSheet does not have a valid #SCH_SCREEN object, the schematic is loaded into
     * \a Sheet.  Otherwise, it is appended to the current #SCH_SCREEN object.
     *
     * In order to import a schematic a lot of things have to happen to before the contents
     * of the imported schematic can be appended to the current page.  The following list
     * describes this process:
     *
     * - Load the schematic into a temporary #SCH_SHEET object.
     * - Make sure the imported schematic does not cause any hierarchy recursion issues.
     * - Verify the imported schematic uses fully qualified #LIB_ID objects (symbol library table).
     * - Check all of the possible combinations that could cause broken symbol library links
     *   and give the user the option to cancel the append process.  The following conditions
     *   are check but they still do not guarantee that there will not be any broken symbol
     *   library links:
     *   - The source schematic is in the current project path and contains symbol library
     *     nicknames not found in the project symbol library table.  This can happen if the
     *     schematic is copied to the current project path from another project.
     *   - The source schematic is in a different path and there are symbol library link nicknames
     *     that do not exist in either the current symbol library table or the source project
     *     symbol library table if it exists in the source path.
     *   - The source schematic is in a different path and contains duplicate symbol library
     *     nicknames that point to different libraries.
     * - Check to see if any symbol libraries need to be added to the current project's symbol
     *   library table.  This includes:
     *   - Check if the symbol library already exists in the project or global symbol library
     *     table.
     *   - Convert symbol library URLS that use the ${KIPRJMOD} environment variable to absolute
     *     paths.  ${KIPRJMOD} will not be the same for this project.
     * - Clear all of the annotation in the imported schematic to prevent clashes.
     * - Append the objects from the temporary sheet to the current page.
     * - Replace any duplicate time stamps.
     * - Refresh the symbol library links.
     *
     * @param aSheet is the sheet to either append or load the schematic.
     * @param aCurrentSheet is the current position in the schematic hierarchy used to test for
     *                      possible file recursion issues.
     * @param aFileName is the file name to load.  The file name is expected to have an absolute
     *                  path.
     * @param aSkipRecursionCheck is true to skip the recursion check. This is used when loading
     *                  a schematic sheet that is not part of the current project. If we are placing
     *                  sheet contents instead of a sheet, then we do not need to check for
     *                  recursion.
     * @param aSkipLibCheck is true to skip the new/duplicate lib check. This is always triggered
     *                      when placing design blocks so it is not necessary to check for
     *                      new/duplicate libs.
     * @return True if the schematic was imported properly.
     */
    bool LoadSheetFromFile( SCH_SHEET* aSheet, SCH_SHEET_PATH* aCurrentSheet, const wxString& aFileName,
                            bool aSkipRecursionCheck = false, bool aSkipLibCheck = false );

    /**
     * Remove a given junction and heals any wire segments under the junction.
     *
     * @param aCommit is the commit to undo the junction delete.
     * @param aItem The junction to delete
     */
    void DeleteJunction( SCH_COMMIT* aCommit, SCH_ITEM* aItem );

    void UpdateHopOveredWires( SCH_ITEM* aItem );

    /**
     * Change the unit of \a aSymbol, swapping with another placed unit if the user asks.
     *
     * @param aSymbol
     * @param aUnit
     * @param aCommit is the commit of an edit in progress, such as a move.  The changes are staged
     *                there and not pushed.  Without it, a local commit is pushed.
     */
    void SelectUnit( SCH_SYMBOL* aSymbol, int aUnit, SCH_COMMIT* aCommit = nullptr );

    /**
     * Change the body style of \a aSymbol.
     *
     * @param aSymbol
     * @param aBodyStyle
     * @param aCommit is the commit of an edit in progress, such as a move.  The change is staged
     *                there and not pushed.  Without it, a local commit is pushed.
     */
    void SelectBodyStyle( SCH_SYMBOL* aSymbol, int aBodyStyle, SCH_COMMIT* aCommit = nullptr );

    void SetAltPinFunction( SCH_PIN* aPin, const wxString& aFunction );

    /* Undo - redo */

    /**
     * Create a copy of the current schematic item, and put it in the undo list.
     *
     *  aTypeCommand =
     *      CHANGED
     *      NEWITEM
     *      DELETED
     *
     * If it is a delete command, items are put on list with the .Flags member
     * set to DELETED.
     *
     * @param aScreen is the undo/redo screen.
     * @param aItemToCopy is the schematic item modified by the command to undo.
     * @param aTypeCommand is the command type (see enum UNDO_REDO).
     * @param aAppend set to true to add the item to the previous undo list.
     */
    void SaveCopyInUndoList( SCH_SCREEN* aScreen, SCH_ITEM* aItemToCopy, UNDO_REDO aTypeCommand,
                             bool aAppend );

    /**
     * Create a new entry in undo list of commands.
     *
     * @param aItemsList is the list of items modified by the command to undo/
     * @param aTypeCommand is the command type (see enum UNDO_REDO).
     * @param aAppend set to true to add the item to the previous undo list.
     */
    void SaveCopyInUndoList( const PICKED_ITEMS_LIST& aItemsList, UNDO_REDO aTypeCommand,
                             bool aAppend );

    /**
     * Restore an undo or redo command to put data pointed by \a aList in the previous state.
     *
     * @param aList a PICKED_ITEMS_LIST pointer to the list of items to undo/redo
     */
    void PutDataInPreviousState( PICKED_ITEMS_LIST* aList );

    /**
     * Free the undo or redo list from \a aList element.
     *
     * - Wrappers are deleted.
     * - data pointed by wrappers are deleted if not in use in schematic
     *   i.e. when they are copy of a schematic item or they are no more in use (DELETED)
     *
     * @param whichList is the UNDO_REDO_CONTAINER to clear
     * @param aItemCount is the count of items to remove. Use < 0 to remove all items from
     *                   the beginning of the list.
     */
    void ClearUndoORRedoList( UNDO_REDO_LIST whichList, int aItemCount = -1 ) override;

    /**
     * Drop the undo and redo entries of a top-level sheet that was removed from the schematic.
     */
    void ForgetRemovedSheet( const SCH_SHEET* aSheet );

    /**
     * Clone \a aItem and owns that clone in this container.
     */
    void SaveCopyForRepeatItem( const SCH_ITEM* aItem );
    void AddCopyForRepeatItem( const SCH_ITEM* aItem );

    /**
     * Return the items which are to be repeated with the insert key.
     *
     * Such objects are owned by this container and must be cloned.
     */
    const std::vector<std::unique_ptr<SCH_ITEM>>& GetRepeatItems() const
    {
        return m_items_to_repeat;
    }

    /**
     * Clear the list of items which are to be repeated with the insert key.
     *
     * These objects are owned by this container.
     */
    void ClearRepeatItemsList()
    {
        m_items_to_repeat.clear();
    }

    EDA_ITEM* ResolveItem( const KIID& aId, bool aAllowNullptrReturn = false ) const override;

    /**
     * Perform an undo of the last edit **without** logging a corresponding redo.
     *
     * Used to cancel an in-progress operation.
     */
    void RollbackSchematicFromUndo();

    /**
     * Create a library \a aFileName that contains all symbols used in the current schematic.
     *
     * @param aFileName The full path and file name of the archive library.
     * @return True if \a aFileName was written successfully.
     */
    bool CreateArchiveLibrary( const wxString& aFileName );

    bool SaveSheetAsDesignBlock( const wxString& aLibraryName, SCH_SHEET_PATH& aSheetPath );

    bool SaveSelectionAsDesignBlock( const wxString& aLibraryName );

    bool UpdateDesignBlockFromSheet( const LIB_ID& aLibId, SCH_SHEET_PATH& aSheetPath );

    bool UpdateDesignBlockFromSelection( const LIB_ID& aLibId );

    SCH_DESIGN_BLOCK_PANE* GetDesignBlockPane() const { return m_designBlocksPane; }

    void SetNetListerCommand( const wxString& aCommand ) { m_netListerCommand = aCommand; }

    /**
     * Reset the execution flags to defaults for external netlist and bom generators.
     */
    void DefaultExecFlags() { m_exec_flags = wxEXEC_SYNC; }

    /**
     * Set (adds) specified flags for next execution of external generator of the netlist or bom.
     *
     * @param aFlags is the wxEXEC_* flags, see wxExecute documentation.
     */
    void SetExecFlags( const int aFlags ) { m_exec_flags |= aFlags; }

    /**
     * Clear (removes) specified flags that not needed for next execution of external generator
     * of the netlist or bom.
     *
     * @param aFlags is the wxEXEC_* flags, see wxExecute documentation.
     */
    void ClearExecFlags( const int aFlags ) { m_exec_flags &= ~( aFlags ); }

    wxString GetNetListerCommand() const { return m_netListerCommand; }

    /**
     * Generate the connection data for the entire schematic hierarchy.
     *
     * @param aCommit
     * @param aCleanupFlags
     * @param aProgressReporter
     * @param aCleanupDone the commit already applied cleanup; flags still select the rebuild scope.
     * @return false if recalculation failed; the frame has already reported the failure.
     */
    bool RecalculateConnections( SCH_COMMIT* aCommit, SCH_CLEANUP_FLAGS aCleanupFlags,
                                 PROGRESS_REPORTER* aProgressReporter = nullptr, bool aCleanupDone = false );

    // Commit source cleanup before the exporter's full connectivity rebuild.
    void PrepareForNetlist();

    // Refresh connectivity-dependent display state after a model rebuild.
    void RefreshConnectivity( bool aForce = false, const SCH_CONNECTIVITY::CHANGE_SET* aChanges = nullptr );

    /**
     * Called after the preferences dialog is run.
     */
    void CommonSettingsChanged( int aFlags ) override;

    void UpdateNetHighlightStatus();

    void ShowChangedLanguage() override;

    void SetScreen( BASE_SCREEN* aScreen ) override;

    const BOX2I GetDocumentExtents( bool aIncludeAllVisible = true ) const override;

    void FocusOnItem( EDA_ITEM* aItem, bool aAllowScroll = true ) override;

    void SetSyncingSelection( bool aSet ) { m_syncingPcbToSchSelection = aSet; }
    bool IsSyncingSelection() { return m_syncingPcbToSchSelection; }

    /**
     * Update a schematic symbol from a LIB_SYMBOL.
     *
     * This is typically called from the symbol editor when editing symbols in place.
     *
     * @param aSymbol is the new symbol data.
     * @param aSchematicSymbolUUID refers to the schematic symbol to update.
     */
    bool SaveSymbolToSchematic( const LIB_SYMBOL& aSymbol, const KIID& aSchematicSymbolUUID );

    /**
     * Update the schematic's page reference map for all global labels, and refresh the labels
     * so that they are redrawn with up-to-date references.
     */
    void RecomputeIntersheetRefs();

    /**
     * Callback from schematic ref update
     */
    void IntersheetRefUpdate( SCH_GLOBALLABEL* aItem ) override;

    void ShowAllIntersheetRefs( bool aShow );

    /**
     * Toggle the show/hide state of the left side schematic navigation panel
     */
    void ToggleSchematicHierarchy();

    /**
     * Toggle the show/hide state of Search pane
     */
    void ToggleSearch();

    void ToggleProperties() override;

    void ToggleLibraryTree() override;

    void ToggleRemoteSymbolPanel();


    DIALOG_BOOK_REPORTER* GetSymbolDiffDialog();

    DIALOG_ERC* GetErcDialog();
    void ClearErcMarkers();
    void RefreshErcMarkers();

    DIALOG_SYMBOL_FIELDS_TABLE* GetSymbolFieldsTableDialog();

    wxGenericTreeCtrl* GetNetNavigator();

    const SCH_ITEM* GetSelectedNetNavigatorItem() const;

    /**
     * @return the name of the wxAuiPaneInfo managing the Hierarchy Navigator panel.
     */
    static const wxString SchematicHierarchyPaneName()
    {
        return wxT( "SchematicHierarchy" );
    }

    /**
     * @return the name of the wxAuiPaneInfo managing the Search panel.
     */
    static const wxString SearchPaneName() { return wxT( "Search" ); }

    bool IsSearchPaneShown() { return m_auimgr.GetPane( SearchPaneName() ).IsShown(); }

    void FocusSearch();

    /**
     * Add \a aListener to post EDA_EVT_SCHEMATIC_CHANGED command events to.
     *
     * @warning The caller is responsible for removing any listeners that are no long valid.
     *
     * @note This only gets called when the schematic editor is in stand alone mode.  Changing
     *       projects in the project manager closes the schematic editor when a new project is
     *       loaded.
     */
    void AddSchematicChangeListener( wxEvtHandler* aListener );

    /**
     * Remove \a aListener to from the schematic changed listener list.
     */
    void RemoveSchematicChangeListener( wxEvtHandler* aListener );

    static const wxString NetNavigatorPaneName()
    {
        return wxS( "NetNavigator" );
    }

    void RefreshNetNavigator( const NET_NAVIGATOR_ITEM_DATA* aSelection = nullptr,
                              const std::vector<wxString>* aChangedNets = nullptr );

    void MakeNetNavigatorNode( const wxString& aNetName, wxTreeItemId aParentId,
                               const NET_NAVIGATOR_ITEM_DATA* aSelection,
                               const SCH_CONNECTIVITY::NAVIGATION_QUERY& aQuery );

    void SelectNetNavigatorItem( const NET_NAVIGATOR_ITEM_DATA* aSelection = nullptr );

    const SCH_ITEM* SelectNextPrevNetNavigatorItem( bool aNext );

    void ToggleNetNavigator();
    void FindNetInInspector( const wxString& aNetName );

    PLUGIN_ACTION_SCOPE PluginActionScope() const override
    {
        return PLUGIN_ACTION_SCOPE::SCHEMATIC;
    }

    void ClearToolbarControl( int aId ) override;

    void StartCrossProbeFlash( const std::vector<SCH_ITEM*>& aItems );

    /**
     * Validate a user-entered variant name for the rename/copy dialogs.
     *
     * Shows an info-bar error and returns false when the name is empty, matches the reserved
     * default name, or collides (case-insensitively) with an existing variant.  @p aExcludeName
     * lets a rename keep its own slot (e.g. a case-only rename of the same variant).
     */
    bool ValidateNewVariantName( const wxString& aName, const wxString& aExcludeName );

    DECLARE_EVENT_TABLE()

protected:
    /**
     * Save the schematic files that have been modified and not yet saved.
     *
     * @return true if the auto save was successful otherwise false.
     */
    bool doAutoSave() override;

    bool canRunAutoSave() const override;

    /**
     * Return true when a tool other than passive selection or an idle point editor is active.
     * Used to gate both API command acceptance and autosave so neither stomps on a live edit.
     */
    bool interactiveOperationInProgress() const;

    void configureToolbars() override;

    void doReCreateMenuBar() override;

    /**
     * Send the KiCad netlist over to CVPCB.
     */
    void sendNetlistToCvpcb();

    void saveProjectSettings() override;

    void onCloseSymbolDiffDialog( wxCommandEvent& aEvent );

    void onCloseErcDialog( wxCommandEvent& aEvent );

    void onCloseSymbolFieldsTableDialog( wxCommandEvent& aEvent );

    void unitsChangeRefresh() override;

    void updateSelectionFilterVisbility() override;

    void onPluginAvailabilityChanged( wxCommandEvent& aEvt );

private:
    void sendCurrentSheetPath();

    /// Register the loaded schematic and its project for autosave history. A no-op when they already are.
    void registerHistorySaver();

    /// Select the schematic's current variant in the toolbar control, which must exist.
    void selectCurrentVariant();

    // Called when resizing the Hierarchy Navigator panel
    void OnResizeHierarchyNavigator( wxSizeEvent& aEvent );

    void onResizeNetNavigator( wxSizeEvent& aEvent );

    // Sets up the tool framework
    void setupTools();

    void OnExit( wxCommandEvent& event );

    void OnLoadFile( wxCommandEvent& event );
    void OnImportProject();

    void OnClearFileHistory( wxCommandEvent& aEvent );

    bool canCloseWindow( wxCloseEvent& aCloseEvent ) override;
    void doCloseWindow() override;

    /**
     * Set the main window title bar text.
     *
     * If file name defined by SCH_SCREEN::m_FileName is not set, the title is set to the
     * application name appended with no file.
     * Otherwise, the title is set to the hierarchical sheet path and the full file name, and
     * read only is appended to the title if the user does not have write access to the file.
     */
    void updateTitle();

    /**
     * Initialize the zoom value of the current screen and mark the screen as zoom-initialized.
     */
    void initScreenZoom();

    /**
     * Leave the frame on an empty schematic after a load that failed or was cancelled.
     *
     * SetSchematic() has already freed the old sheets, so every view that holds a sheet path,
     * such as the hierarchy navigator and the navigation history, is rebuilt.
     */
    void showEmptySchematic();

    /**
     * Send #EDA_EVT_SCHEMATIC_CHANGED to this frame and to every schematic change listener.
     */
    void broadcastSchematicChanged();

    /**
     * Destroy the modeless dialogs that hold pointers into the schematic, before it is freed or loses its project.
     *
     * The symbol fields table is destroyed with any unsaved edits, as on a project change.
     */
    void releaseSchematic();

    /// Destroy the symbol fields table, which holds pointers into the schematic, discarding unsaved edits.
    void destroySymbolFieldsTable();

    /// Destroy the ERC dialog, whose rows point at markers owned by the schematic.
    void destroyErcDialog();

    /**
     * Verify that the symbol library links \a aSheet and all of its child sheets have
     * been remapped to the symbol library table.
     *
     * @param aSheet is the #SCH_SHEET object to test.
     *
     * @return true if \a aSheet and its child sheets have not been remapped.
     */
    bool checkForNoFullyDefinedLibIds( SCH_SHEET* aSheet );

    /**
     *  Load the given filename but sets the path to the current project path.
     *
     * @param aFileName full filepath of file to be imported.
     * @param aFileType SCH_FILE_T value for file type.
     * @param aProperties
     */
    bool importFile( const wxString& aFileName, int aFileType,
                     const std::map<std::string, UTF8>* aProperties = nullptr );

    /**
     * Save \a aSheet to a schematic file.
     *
     * @param aSheet is the #SCH_SHEET object to save.
     * @param aSavePath is the full path of the destination file
     * @param isSaveAs indicates this is a save-as or save-copy-as operation, and that the dirty
     *                 bit should NOT be cleared on the sheet
     * @param aProperties are passed to the schematic writer.
     * @return True if the file has been saved.
     */
    bool saveSchematicFile( SCH_SHEET* aSheet, const wxString& aSavePath, bool isSaveAs,
                            const std::map<std::string, UTF8>* aProperties = nullptr );

    /**
     * Show the older-format infobar.
     *
     * @param aOfferUpgrade adds an "Upgrade Format Now" link in a Git-tracked project, which saves every
     *                      sheet unchanged in the current format so the upgrade can be committed apart
     *                      from any edit.
     */
    void showOutdatedFormatInfo( bool aOfferUpgrade );

    /**
     * Fill a map of uuid -> reference from the currently loaded schematic.
     *
     * @param aMap is a map to fill
     */
    void mapExistingAnnotation( std::map<wxString, wxString>& aMap );

    wxWindow* createHighlightedNetNavigator();

    void onNetNavigatorDPIChanged( wxDPIChangedEvent& aEvent );
    void onNetNavigatorFilterChanged( wxCommandEvent& aEvent );
    void onNetNavigatorKey( wxKeyEvent& aEvent );
    void onNetNavigatorItemMenu( wxTreeEvent& aEvent );
    void onNetNavigatorContextMenu( wxContextMenuEvent& aEvent );
    void onNetNavigatorMenuCommand( wxCommandEvent& aEvent );
    void showNetNavigatorMenu( const wxTreeItemId& aItem );

    void onNetNavigatorSelection( wxTreeEvent& aEvent );

    void onNetNavigatorSelChanging( wxTreeEvent& aEvent );

    void CaptureHierarchyPaneSize();

    void OnCrossProbeFlashTimer( wxTimerEvent& aEvent );

private:
    // The schematic editor control class should be able to access some internal
    // functions of the editor frame.
    friend class SCH_EDITOR_CONTROL;

    enum
    {
        ID_NET_NAVIGATOR_EXPAND_ALL = wxID_HIGHEST + 400,
        ID_NET_NAVIGATOR_COLLAPSE_ALL,
        ID_NET_NAVIGATOR_FIND_IN_INSPECTOR,
        ID_NET_NAVIGATOR_SEARCH_WILDCARD,
        ID_NET_NAVIGATOR_SEARCH_REGEX
    };

    void subscribeConnectivity();
    SCH_CONNECTIVITY::SUBSCRIPTION m_connectivitySubscription;
    SCHEMATIC*                  m_schematic;          ///< The currently loaded schematic
    wxString                    m_highlightedConn;    ///< The highlighted net or bus or empty string.
    wxString                    m_highlightedNetChain;

    wxPageSetupDialogData       m_pageSetupData;
    std::vector<std::unique_ptr<SCH_ITEM>> m_items_to_repeat;  ///< For the repeat-last-item cmd

    wxString                    m_netListerCommand;   ///< Command line to call a custom net list
                                                      ///< generator.
    int                         m_exec_flags;         ///< Flags of the wxExecute() function
                                                      ///< to call a custom net list generator.

    DIALOG_ERC*                 m_ercDialog;
    DIALOG_BOOK_REPORTER*       m_diffSymbolDialog;
    HIERARCHY_PANE*             m_hierarchy;
    MDW_STATUS_PILL*            m_workspacePill = nullptr;
    MDW_SUBSCRIPTION            m_libraryUpdates;
    DIALOG_SYMBOL_FIELDS_TABLE* m_symbolFieldsTableDialog;
    DIALOG_SCHEMATIC_SETUP*     m_schematicSetupDialog;


    NET_NAVIGATOR_TREE*         m_netNavigator;
    wxSearchCtrl*               m_netNavigatorFilter;
    BITMAP_BUTTON*              m_netNavigatorMenuButton;
    wxString                    m_netNavigatorFilterValue;
    wxString                    m_netNavigatorMenuNetName;
    std::map<wxString, wxTreeItemId> m_netNavigatorNodes;
    wxString                    m_netNavigatorConnection;
    bool                        m_netNavigatorStale = true;

	bool                        m_syncingPcbToSchSelection; // Recursion guard when synchronizing selection from PCB
    // Cross-probe flashing support
    wxTimer                     m_crossProbeFlashTimer;   ///< Timer to toggle selection visibility
    int                         m_crossProbeFlashPhase = 0;
    std::vector<KIID>           m_crossProbeFlashItems;   ///< Items to flash
    bool                        m_crossProbeFlashing = false;
    bool                        m_show_search;
    bool                        m_highlightedConnChanged;

    std::vector<wxEvtHandler*>  m_schematicChangeListeners;

    std::vector<LIB_ID>         m_designBlockHistoryList;
    SCH_DESIGN_BLOCK_PANE*      m_designBlocksPane;
    PANEL_REMOTE_SYMBOL*        m_remoteSymbolPane;

    wxChoice*                   m_currentVariantCtrl;

    std::unique_ptr<API_HANDLER_SCH> m_apiHandler;
    std::unique_ptr<API_HANDLER_COMMON> m_apiHandlerCommon;
    std::unique_ptr<API_HANDLER_LIBRARIES> m_apiLibrariesHandler;
};


/**
 * Change the file backing a schematic sheet, without requiring an editor frame.
 *
 * Same behavior as SCH_EDIT_FRAME::ChangeSheetFile but takes the schematic and parent sheet
 * path explicitly. When \a aFrame is null the operation runs headless: confirmation prompts
 * are accepted, no dialogs are shown, and failures are reported only through \a aError.
 *
 * @param aSchematic is the schematic containing \a aSheet.
 * @param aParentPath is the path of the parent sheet used for relative filename resolution.
 * @param aSheet is the sheet whose backing file is being changed.
 * @param aNewFilename new relative filename (unix separators, extension already ensured)
 * @param aClearAnnotationNewItems if non-null, set true when loaded content needs
 *                                 annotation clearing
 * @param aIsUndoable if non-null, set false when the operation is not reversible
 * @param aSourceSheetFilename if non-null and non-empty, source file to copy from
 *                             (design-block import)
 * @param aFrame optional editor frame; null for headless operation
 * @param aToolManager tool manager used for headless connectivity recalculation
 * @param aError if non-null, receives a description of the failure
 * @return true on success
 */
bool ChangeSheetFile( SCHEMATIC& aSchematic, const SCH_SHEET_PATH& aParentPath,
                      SCH_SHEET* aSheet, const wxString& aNewFilename,
                      bool* aClearAnnotationNewItems = nullptr, bool* aIsUndoable = nullptr,
                      const wxString* aSourceSheetFilename = nullptr,
                      SCH_EDIT_FRAME* aFrame = nullptr, TOOL_MANAGER* aToolManager = nullptr,
                      wxString* aError = nullptr );


#endif  // SCH_EDIT_FRAME_H
