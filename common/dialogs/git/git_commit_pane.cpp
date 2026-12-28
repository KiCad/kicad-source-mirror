/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include <widgets/git_commit_pane.h>
#include <widgets/mdw_workspace_strip.h>
#include <cli/exit_codes.h>
#include <dialogs/git/dialog_design_workspace.h>
#include <dialogs/git/git_advanced_dialog.h>
#include <dialogs/git/git_status_entries.h>
#include <frame_type.h>
#include <kiface_services.h>
#include <kiway.h>
#include <kiway_player.h>
#include <mail_type.h>

#include <algorithm>
#include <memory>
#include <optional>

#include <wx/app.h>
#include <wx/aui/floatpane.h>
#include <wx/aui/framemanager.h>
#include <wx/button.h>
#include <wx/dataview.h>
#include <wx/file.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/hyperlink.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/richmsgdlg.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/statbox.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/utils.h>
#include <wx/weakref.h>

#include <wx/choicdlg.h>

#include <bitmap_store.h>
#include <bitmaps.h>
#include <clipboard.h>
#include <confirm.h>
#include <kidialog.h>
#include <dialogs/git/git_credentials_prompt.h>
#include <dialogs/git/git_transfer.h>
#include <dialogs/git/git_ui_utils.h>
#include <dialogs/git/merge_conflict_prompt.h>
#include <git/git_library_members.h>
#include <diff_merge/kicad_diff_types.h>
#include <diff_merge/merge_dispatch.h>
#include <kiplatform/ui.h>
#include <diff_merge/diff_scene.h>
#include <reporter.h>
#include <git/kicad_git_common.h>
#include <git/kicad_git_compat.h>
#include <git/kigit_ignore.h>
#include <git/project_git_utils.h>
#include <git/git_branch_handler.h>
#include <git/git_commit_handler.h>
#include <git/git_config_handler.h>
#include <git/git_pull_handler.h>
#include <git/git_push_handler.h>
#include <eda_base_frame.h>
#include <kiplatform/environment.h>
#include <mdw/client/mdw_client.h>
#include <mdw/client/mdw_events.h>
#include <mdw/client/mdw_item.h>
#include <mdw/client/mdw_library_sources.h>
#include <mdw/mdw_claim_text.h>
#include <mdw/mdw_framework.h>
#include <mdw/mdw_backend_registry.h>
#include <mdw/mdw_lock_tracker.h>
#include <mdw/mdw_session.h>
#include <mdw/mdw_workspace_service.h>
#include <mdw_runtime/mdw_paths.h>
#include <pgm_base.h>
#include <project.h>
#include <project/project_file.h>
#include <project/project_local_settings.h>
#include <settings/common_settings.h>
#include <settings/settings_manager.h>
#include <set>
#include <thread>
#include <widgets/mdw_library_notice.h>
#include <wildcards_and_files_ext.h>
#include <widgets/file_checklist_ctrl.h>
#include <widgets/std_bitmap_button.h>
#include <widgets/ui_common.h>


namespace
{
enum
{
    ID_OPEN_ADVANCED = wxID_HIGHEST + 1,
    ID_OPEN_WORKSPACE,
    ID_SET_AUTHOR
};
}


// A pull may pin libraries not fetched here. Only Get Library Updates fetches, since its dialogs would nag every pull
static void noticeTeamLibraries( EDA_BASE_FRAME* aFrame )
{
    PROJECT&                 project = aFrame->Prj();
    const MDW_LIBRARY_NOTICE notice = MDW_SETUP::LibraryStatus( project.GetProjectFile().m_WorkspaceLibrarySources,
                                                                MDW_LIBRARY_SOURCES::TeamLibrariesEnabled() )
                                              .notice;

    // A notice with nothing new to say would dismiss a standing "Library updates available"
    if( notice == MDW_LIBRARY_NOTICE::NOT_SET_UP || notice == MDW_LIBRARY_NOTICE::NOT_FETCHED )
        ShowTeamLibraryNotice( aFrame, project );
}


// Pin both the branch (including an unborn one) and its tip while a commit's status reads run.
// The caller holds the action lock, just as it does when validating this before the write.
static std::pair<wxString, wxString> commitHead( git_repository* aRepo )
{
    std::pair<wxString, wxString> state;
    git_reference*                head = nullptr;

    if( git_reference_lookup( &head, aRepo, "HEAD" ) == GIT_OK )
    {
        if( const char* target = git_reference_symbolic_target( head ) )
            state.first = wxString::FromUTF8( target );

        git_reference_free( head );
    }

    git_oid oid;

    if( git_reference_name_to_id( &oid, aRepo, "HEAD" ) == GIT_OK )
        state.second = wxString::FromUTF8( git_oid_tostr_s( &oid ) );

    return state;
}


// Check again under the action lock before amending. A push can change eligibility without moving HEAD.
static wxString amendRefusal( KIGIT_COMMON& aCommon, const std::pair<wxString, wxString>& aExpectedHead )
{
    if( aExpectedHead.second.IsEmpty() || aExpectedHead != commitHead( aCommon.GetRepo() ) )
        return _( "The branch or its last commit changed. Select the commit to amend again." );

    if( aCommon.IsHeadDetached() || aCommon.IsHeadUnborn() )
        return _( "Switch to a branch before amending its last commit." );

    if( aCommon.IsOperationInProgress() )
        return _( "Finish or abandon the current Git operation before amending a commit." );

    if( !aCommon.HasLocalCommits() )
        return _( "Only an unpushed commit can be amended." );

    return wxEmptyString;
}


// Make aName at HEAD and move onto it, so the next commit lands there. The caller holds the git
// action lock. A failure leaves nothing behind and says why in aError and aDetail.
static bool moveToNewBranch( KIGIT_COMMON& aCommon, const wxString& aName, wxString& aError, wxString& aDetail )
{
    GIT_BRANCH_HANDLER branchHandler( &aCommon );

    // With no commits there is nothing to branch from, so the first commit makes the branch.
    if( aCommon.IsHeadUnborn() )
    {
        if( !aCommon.StartUnbornBranch( aName ) )
        {
            aError = wxString::Format( _( "Could not start branch '%s'." ), aName );
            aDetail = KIGIT_COMMON::GetLastGitError();
            return false;
        }

        return true;
    }

    if( !aCommon.CreateBranch( aName ) )
    {
        aError = wxString::Format( _( "Could not create branch '%s'." ), aName );
        aDetail = KIGIT_COMMON::GetLastGitError();
        return false;
    }

    if( branchHandler.SwitchToBranch( aName ) != BranchResult::Success )
    {
        KIGIT_ERROR_MESSAGE switchError = branchHandler.PopError();

        aError = switchError.summary.IsEmpty()
                         ? wxString::Format( _( "Could not switch to the new branch '%s'." ), aName )
                         : switchError.summary;
        aDetail = switchError.details;
        aCommon.DeleteBranch( aName );
        return false;
    }

    return true;
}


// Go back to aPrevious and drop aName, after the commit meant for it failed. The caller holds
// the git action lock.
static void dropNewBranch( KIGIT_COMMON& aCommon, const wxString& aName, const wxString& aPrevious )
{
    // Before the first commit there was no branch to come back to, and the name is only where
    // HEAD points.
    if( aPrevious.IsEmpty() )
        return;

    GIT_BRANCH_HANDLER branchHandler( &aCommon );
    branchHandler.SwitchToBranch( aPrevious );
    aCommon.DeleteBranch( aName );
}


GIT_COMMIT_PANE::GIT_COMMIT_PANE( EDA_BASE_FRAME* aParent ) :
        GIT_COMMIT_PANE( aParent, aParent )
{
}


GIT_COMMIT_PANE::GIT_COMMIT_PANE( wxWindow* aParent, EDA_BASE_FRAME* aFrame ) :
        GIT_COMMIT_PANE_BASE( aParent ),
        m_frame( aFrame ),
        m_hasUnpushedCommits( false ),
        m_hasRemote( false ),
        m_headDetached( false ),
        m_upstreamAhead( 0 ),
        m_operationInProgress( false ),
        m_operation( GitOperation::None ),
        m_editorsDirty( false )
{
    m_summary->SetHint( _( "Summarize your changes..." ) );
    m_newBranchName->SetHint( _( "Branch name" ) );

    // Sized by hand, or the longest message would set the width of the whole row. It shrinks in a
    // narrow dock so the settings button stays reachable.
    m_recentMessages->SetMinSize( FromDIP( wxSize( 60, -1 ) ) );
    m_recentMessages->SetMaxSize( FromDIP( wxSize( 170, -1 ) ) );
    KIPLATFORM::UI::EllipsizeChoiceBox( m_recentMessages );

    m_summaryCount->SetToolTip( _( "Git tools show up to 72 characters of the summary on one line." ) );
    updateSummaryCount();

    // No platform hints a multi line box natively, and wx's stand-in text is wiped by ChangeValue
    m_descriptionHint = new wxStaticText( this, wxID_ANY, _( "Extended Description (optional)" ) );
    m_descriptionHint->Bind( wxEVT_LEFT_DOWN,
                             [this]( wxMouseEvent& )
                             {
                                 m_description->SetFocus();
                             } );

    m_settingsButton->Bind( wxEVT_BUTTON, &GIT_COMMIT_PANE::onSettings, this );
    m_commitButton->Bind( wxEVT_BUTTON, &GIT_COMMIT_PANE::onCommit, this );

    // Commit from the keyboard, since the description box takes a plain Return as a new line.
    // Adding Shift does what the button's menu calls Commit and Push.
    auto commitOnEnter = [this]( wxKeyEvent& aEvent )
    {
        bool enter = aEvent.GetKeyCode() == WXK_RETURN || aEvent.GetKeyCode() == WXK_NUMPAD_ENTER;

        if( enter && ( aEvent.CmdDown() || aEvent.ControlDown() ) )
        {
            if( aEvent.ShiftDown() )
            {
                if( m_commitAndPushItem->IsEnabled() )
                {
                    doCommit( true );
                    return;
                }
            }
            else if( m_commitButton->IsEnabled() )
            {
                doCommit( m_commitButtonPushes );
                return;
            }
        }

        aEvent.Skip();
    };

    m_summary->Bind( wxEVT_CHAR_HOOK, commitOnEnter );
    m_description->Bind( wxEVT_CHAR_HOOK, commitOnEnter );
    m_commitAndPushItem = m_commitButton->GetSplitButtonMenu()->Append( wxID_ANY, _( "Commit and Push" ) );
    m_commitButton->GetSplitButtonMenu()->Bind( wxEVT_MENU, &GIT_COMMIT_PANE::onCommitAndPush, this,
                                                m_commitAndPushItem->GetId() );
    m_pullButton->Bind( wxEVT_BUTTON, &GIT_COMMIT_PANE::onPull, this );
    m_amendCheckbox->Bind( wxEVT_CHECKBOX, &GIT_COMMIT_PANE::onAmendToggled, this );
    m_undoCommitButton->Bind( wxEVT_BUTTON, &GIT_COMMIT_PANE::onUndoCommit, this );
    m_summary->Bind( wxEVT_TEXT, &GIT_COMMIT_PANE::onMessageChanged, this );
    m_newBranchName->Bind( wxEVT_TEXT,
                           [this]( wxCommandEvent& )
                           {
                               updateCommitButton();
                           } );
    m_newBranchCheckbox->Bind( wxEVT_CHECKBOX, &GIT_COMMIT_PANE::onNewBranchToggled, this );
    m_recentMessages->Bind( wxEVT_CHOICE, &GIT_COMMIT_PANE::onRecentMessage, this );
    m_showDiffButton->Bind( wxEVT_BUTTON, &GIT_COMMIT_PANE::onShowDiff, this );
    Bind( wxEVT_SYS_COLOUR_CHANGED, &GIT_COMMIT_PANE::onThemeChanged, this );
    m_copyTrustCommand->Bind( wxEVT_BUTTON,
                              [this]( wxCommandEvent& )
                              {
                                  SaveClipboard( m_trustCommand->GetValue().utf8_string() );
                              } );
    m_showDiffButton->SetToolTip( _( "Show what changed in the selected file. Pick a file in the list first." ) );
    m_description->Bind( wxEVT_TEXT,
                         [this]( wxCommandEvent& )
                         {
                             updateDescriptionHint();

                             if( m_messageChangedHandler )
                                 m_messageChangedHandler();
                         } );
    m_checklist->Bind( wxEVT_DATAVIEW_ITEM_VALUE_CHANGED, &GIT_COMMIT_PANE::onChecklistChanged, this );
    m_checklist->SetToolTip( _( "Double click a file to see what changed in it. Right click for more." ) );
    m_checklist->Bind( wxEVT_DATAVIEW_ITEM_ACTIVATED, &GIT_COMMIT_PANE::onFileActivated, this );
    m_checklist->Bind( wxEVT_DATAVIEW_ITEM_CONTEXT_MENU, &GIT_COMMIT_PANE::onChecklistContextMenu, this );
    m_checklist->Bind( wxEVT_DATAVIEW_SELECTION_CHANGED,
                       [this]( wxDataViewEvent& )
                       {
                           m_showDiffButton->Enable( m_checklist->GetSelection().IsOk() );

                           if( m_fileSelectedHandler )
                               m_fileSelectedHandler( m_checklist->GetItemPath( m_checklist->GetSelection() ) );
                       } );
    Bind( wxEVT_IDLE, &GIT_COMMIT_PANE::onIdle, this );

    // Inside the advanced window the page is wide enough for the list and the message side
    // by side.
    m_inAdvancedWindow = aParent != aFrame;

    m_finishEditing = new wxCheckBox( m_signOffCheckbox->GetParent(), wxID_ANY, _( "Stop editing after push" ) );
    m_finishEditing->SetToolTip( _( "Once the commit is pushed, let teammates know you are no longer editing "
                                    "its files. Files changed again since the commit stay marked." ) );
    m_finishEditing->Hide();

    for( size_t ii = 0; ii < m_optionsSizer->GetItemCount(); ++ii )
    {
        if( m_optionsSizer->GetItem( ii )->GetWindow() == m_signOffCheckbox )
        {
            m_optionsSizer->Insert( ii + 1, m_finishEditing, 0, wxLEFT | wxRIGHT | wxTOP, 4 );
            break;
        }
    }

    // Otherwise the history is only reachable through the gear menu, where users did not find it
    m_historyLink = new wxHyperlinkCtrl( this, wxID_ANY, _( "History..." ), wxEmptyString, wxDefaultPosition,
                                         wxDefaultSize, wxHL_ALIGN_RIGHT | wxNO_BORDER );
    m_historyLink->SetToolTip( _( "Show the commits made to this project" ) );
    m_historyLink->Hide();
    KIUI::FollowSystemLinkColour( m_historyLink );
    KIUI::FollowSystemLinkColour( m_workspaceLink );
    m_historyLink->Bind( wxEVT_HYPERLINK,
                         [this]( wxHyperlinkEvent& )
                         {
                             ShowHistory();
                         } );

    if( m_inAdvancedWindow )
    {
        GetSizer()->Add( m_historyLink, 0, wxALIGN_RIGHT | wxLEFT | wxRIGHT | wxBOTTOM, 4 );
    }
    else
    {
        wxBoxSizer* footerRow = new wxBoxSizer( wxHORIZONTAL );
        footerRow->AddStretchSpacer();
        footerRow->Add( m_historyLink, 0, wxALIGN_CENTER_VERTICAL );
        GetSizer()->Add( footerRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 4 );
    }

    // A short dock scrolls, and the list must still show a few files when it does
    m_checklist->SetMinSize( FromDIP( wxSize( -1, 100 ) ) );

    if( m_inAdvancedWindow )
    {
        layoutWide();
    }
    else
    {
        // The docked pane is where the project's workspace connection is shown
        m_workspaceStrip = new MDW_WORKSPACE_STRIP( this, aFrame );
        GetSizer()->Insert( 0, m_workspaceStrip, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 6 );
    }

    applyTheme();

    // Sized by hand, or a long branch name would set the width of the whole row. Wide enough
    // for an ordinary name, with the tooltip carrying the rest when one is longer.

    // A GTK static box measures its children as last laid out, so squeeze them or the pane never gets narrower
    m_optionsSizer->SetDimension( 0, 0, 1, 1 );
    m_optionsSizer->GetStaticBox()->InvalidateBestSize();

    // Measured while every control is still shown, leaving room for the scrollbar a short dock adds
    m_minDockWidth = GetSizer()->CalcMin().x + wxSystemSettings::GetMetric( wxSYS_VSCROLL_X, this );

    // The advanced window takes its minimum from this, and the branch row stays hidden until the status arrives
    if( m_inAdvancedWindow )
        SetMinSize( wxSize( m_minDockWidth, -1 ) );

    // A dock shorter than the controls scrolls them rather than drawing them over each other
    SetScrollRate( 0, FromDIP( 10 ) );

    OnGitTransfersChanged();

    // A session bound or reconnected after the last refresh brings claims the pane has not read
    m_mdwEvents = MDW_CLIENT::Get().Subscribe( this,
                                               [this]( const MDW_EVENT& aEvent )
                                               {
                                                   // The tracker already holds what these say
                                                   if( aEvent.type == MDW_EVENT_TYPE::ITEM_LOCKED
                                                       || aEvent.type == MDW_EVENT_TYPE::ITEM_UNLOCKED
                                                       || aEvent.type == MDW_EVENT_TYPE::LOCKS_CHANGED )
                                                   {
                                                       refreshOwners();
                                                   }
                                                   else if( aEvent.type == MDW_EVENT_TYPE::WORKSPACE_BOUND
                                                            || aEvent.type == MDW_EVENT_TYPE::WORKSPACE_UNBOUND
                                                            || aEvent.type == MDW_EVENT_TYPE::WORKSPACE_RECONNECTED
                                                            || aEvent.type == MDW_EVENT_TYPE::REVISION_CHECKED_OUT
                                                            || aEvent.type == MDW_EVENT_TYPE::REVISION_CHECKED_IN )
                                                   {
                                                       // An unbound project must drop the workspace text
                                                       if( aEvent.type == MDW_EVENT_TYPE::WORKSPACE_UNBOUND )
                                                           RefreshFileList();
                                                       else
                                                           loadLocks();
                                                   }
                                               } );

    RefreshFileList();
}


void GIT_COMMIT_PANE::layoutWide()
{
    wxSizer* column = GetSizer();
    column->Detach( m_changesRow );
    column->Detach( m_emptyLabel );
    column->Detach( m_workspaceLink );
    column->Detach( m_trustRow );
    column->Detach( m_undoCommitButton );
    column->Detach( m_checklist );
    column->GetItem( m_description )->SetProportion( 1 );
    column->SetMinSize( FromDIP( wxSize( 280, -1 ) ) );

    // The docked pane's cap is for a narrow dock; here the caption and most of a message fit
    m_recentMessages->SetMaxSize( wxDefaultSize );
    m_recentMessages->SetMinSize( FromDIP( wxSize( 170, -1 ) ) );

    wxStaticText* heading = new wxStaticText( this, wxID_ANY, _( "Commit Message" ) );
    heading->SetFont( heading->GetFont().Bold() );
    column->Insert( 0, heading, 0, wxLEFT | wxRIGHT | wxTOP, 8 );

    wxStaticBoxSizer* summary = new wxStaticBoxSizer( wxVERTICAL, this, _( "Summary" ) );
    wxWindow*         box = summary->GetStaticBox();

    m_summaryFiles = new wxStaticText( box, wxID_ANY, wxEmptyString );
    m_summaryAdded = new wxStaticText( box, wxID_ANY, wxEmptyString );
    m_summaryRemoved = new wxStaticText( box, wxID_ANY, wxEmptyString );

    wxBoxSizer* lines = new wxBoxSizer( wxHORIZONTAL );
    lines->Add( m_summaryAdded, 0, wxRIGHT, 8 );
    lines->Add( m_summaryRemoved, 0 );
    summary->Add( m_summaryFiles, 0, wxLEFT | wxRIGHT | wxTOP, 4 );
    summary->Add( lines, 0, wxALL, 4 );

    // Under the commit options box.
    size_t afterOptions = column->GetItemCount();

    for( size_t ii = 0; ii < column->GetItemCount(); ++ii )
    {
        if( column->GetItem( ii )->GetSizer() == m_optionsSizer )
            afterOptions = ii + 1;
    }

    column->Insert( afterOptions, summary, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8 );

    wxBoxSizer* files = new wxBoxSizer( wxVERTICAL );
    files->Add( m_changesRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8 );
    files->Add( m_emptyLabel, 0, wxALL, 8 );
    files->Add( m_workspaceLink, 0, wxBOTTOM | wxLEFT | wxRIGHT, 8 );
    files->Add( m_trustRow, 0, wxEXPAND | wxBOTTOM | wxLEFT | wxRIGHT, 8 );
    files->Add( m_undoCommitButton, 0, wxBOTTOM | wxLEFT | wxRIGHT, 8 );
    files->Add( m_checklist, 1, wxALL | wxEXPAND, 4 );

    // The list is the only part that stretches, so without a floor the docked split leaves it one row tall
    m_checklist->SetMinSize( FromDIP( wxSize( -1, 120 ) ) );

    wxBoxSizer* row = new wxBoxSizer( wxHORIZONTAL );
    row->Add( files, 1, wxEXPAND );
    row->Add( column, 0, wxEXPAND );

    // The old sizer lives on as the right column.
    SetSizer( row, false );
    Layout();
}


void GIT_COMMIT_PANE::SetFileSelectedHandler( std::function<void( const wxString& )> aHandler )
{
    m_fileSelectedHandler = std::move( aHandler );
}


GIT_COMMIT_PANE::~GIT_COMMIT_PANE()
{
    // Before the members go, so neither a handler nor another pane's Cancel reaches this pane
    m_transferLink.reset();
    m_ownHold.Release();

    m_refresh.Cancel();
    m_actionQuery.Cancel();

    // The window's Pull and Push run through this pane, so it goes when the pane goes.
    GIT_ADVANCED_DIALOG::CloseForPane( this );

    // The transfer outlives this pane, and its completion refreshes the other windows, so
    // nothing has to be reported here. Asking it to stop is the destructor's own job.
    if( std::shared_ptr<KIGIT_COMMON> common = m_listenerSession.lock() )
        common->RemoveRefreshListener( this );
}


void GIT_COMMIT_PANE::syncListener()
{
    std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();

    if( m_listenerSession.lock() == common )
        return;

    // Loading a project replaces the git session, so move the listener to the new one.
    if( std::shared_ptr<KIGIT_COMMON> previous = m_listenerSession.lock() )
        previous->RemoveRefreshListener( this );

    // The window still lists the previous project, so it closes with the project that filled it.
    // A first attach replaced nothing, and must not take the window from whoever opened it.
    if( m_listenerAttached )
        GIT_ADVANCED_DIALOG::CloseActive();

    // Claims to release after a push name the previous project's files
    m_finishPending.clear();
    m_finishOnRefresh = false;
    m_finishEditing->SetValue( false );

    m_refresh.Cancel();
    m_actionQuery.Cancel();
    dropKeyringWait();

    if( m_actionPending )
    {
        m_actionPending = false;
        setBusy( false, wxEmptyString );
    }

    m_hasRepo = false;

    m_amendCheckbox->SetValue( false );
    m_amendHead = {};
    m_undoHead = {};
    m_listenerAttached = true;

    // The remembered paths describe the previous project's file list, so a path that repeats in
    // the new project would inherit the old project's tick state.
    m_shownPaths.clear();

    common->AddRefreshListener( this,
                                [this]()
                                {
                                    RefreshFileList();
                                } );
    m_listenerSession = common;
    updateCommitButton();

    // Another window's transfer on this repository shows here and this pane's Cancel can stop it
    m_transferLink = common->Transfers().Subscribe( this );
    OnGitTransfersChanged();
}


struct GIT_COMMIT_PANE::STATUS
{
    bool                              hasRepo = false;
    bool                              hasLocalCommits = false;
    bool                              hasRemote = false;
    bool                              headDetached = false;
    bool                              operationInProgress = false;
    size_t                            upstreamAhead = 0;
    size_t                            unpushed = 0;
    GitOperation                      operation = GitOperation::None;
    std::pair<wxString, wxString>     head;
    wxString                          attachError;
    wxString                          attachTrustCommand;
    wxString                          currentBranch;
    std::vector<FILE_CHECKLIST_ENTRY> entries;
    std::vector<KIGIT_BRANCH_INFO>    branches;
    std::vector<wxString>             recentMessages;
    std::pair<int, int>               lineStats{ 0, 0 };
};


void GIT_COMMIT_PANE::RefreshFileList()
{
    syncListener();

    if( m_workspaceStrip )
        m_workspaceStrip->Sync();

    // A session attached before the preference was turned off is still bound.
    if( !Pgm().GetCommonSettings()->m_Git.enableGit )
    {
        m_refresh.Cancel();
        showDisabledState();
        return;
    }

    loadLocks();

    std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();
    wxString                      projectPath = m_frame->Prj().GetProjectPath();
    bool                          dark = KIPLATFORM::UI::IsDarkTheme();
    bool                          countLines = m_summaryFiles != nullptr;
    auto                          status = std::make_shared<STATUS>();
    status->attachError = common->GetAttachError();
    status->attachTrustCommand = common->GetAttachTrustCommand();

    m_refresh.Run(
            common,
            [status, projectPath, dark, countLines]( KIGIT_COMMON& aCommon )
            {
                status->hasRepo = true;
                status->entries = BuildGitChangeEntries( aCommon, projectPath, dark );
                status->hasRemote = aCommon.HasPushAndPullRemote();
                status->headDetached = aCommon.IsHeadDetached();
                status->operationInProgress = aCommon.IsOperationInProgress();
                status->operation = aCommon.OperationInProgress();

                if( std::optional<KIGIT_UPSTREAM_STATUS> upstream = aCommon.UpstreamStatus() )
                {
                    status->hasLocalCommits = upstream->HasLocalCommits();
                    status->upstreamAhead = upstream->divergence.behind;
                    status->unpushed = upstream->divergence.ahead;
                }

                status->branches = aCommon.GetBranches();
                KIGIT::SortBranchesForDisplay( status->branches );
                status->currentBranch = aCommon.GetCurrentBranchName();
                status->head = commitHead( aCommon.GetRepo() );
                status->recentMessages = aCommon.GetRecentCommitMessages( 10 );

                if( countLines )
                {
                    std::set<wxString> changed;

                    for( const FILE_CHECKLIST_ENTRY& entry : status->entries )
                        changed.insert( entry.path );

                    status->lineStats = aCommon.GetWorkingTreeLineStats( changed );
                }
            },
            [this, common, status]()
            {
                if( m_frame->Prj().GetGitCommon() == common && !common->IsShuttingDown()
                    && Pgm().GetCommonSettings()->m_Git.enableGit )
                {
                    applyStatus( *status );
                }
            } );
}


// A design workspace without git still works from this panel's strip
static wxString gitOffStatus()
{
    if( Pgm().MdwFrameworkOrNull() )
        return _( "Git is turned off in Preferences. The design workspace is still available." );

    return _( "Version control is turned off in Preferences." );
}


bool GIT_COMMIT_PANE::hasWorkspaceSession() const
{
    MDW_FRAMEWORK* framework = Pgm().MdwFrameworkOrNull();

    return framework && framework->Session( m_frame->Prj().GetProjectFullName() );
}


wxString GIT_COMMIT_PANE::workspaceStatus() const
{
    constexpr size_t MAX_LISTED = 8;

    wxString text = _( "This project is managed in a Design Workspace." );

    std::shared_ptr<MDW_SESSION> session = ownershipSession();

    if( !session )
        return text;

    // The local settings record every file ever bound, and only the ones the user holds are checked out
    std::vector<wxString> held;

    for( const auto& [path, itemId] : m_frame->Prj().GetLocalSettings().WorkspaceItems() )
    {
        if( session->LockTracker().Get( itemId ).locked_by_me )
            held.push_back( path );
    }

    if( held.empty() )
        return text;

    text << wxS( "\n\n" ) << _( "Checked out files" );

    for( size_t i = 0; i < held.size() && i < MAX_LISTED; ++i )
        text << wxS( "\n" ) << held[i];

    if( held.size() > MAX_LISTED )
        text << wxS( "\n" ) << wxString::Format( _( "and %zu more" ), held.size() - MAX_LISTED );

    return text;
}


void GIT_COMMIT_PANE::updateWorkspaceLink()
{
    m_workspaceLink->Show( m_workspaceStatus && m_emptyLabel->IsShown() && !m_inAdvancedWindow );
}


void GIT_COMMIT_PANE::OnOpenWorkspace( wxHyperlinkEvent& aEvent )
{
    ShowWorkspaceItem( wxEmptyString );
}


void GIT_COMMIT_PANE::loadLocks()
{
    if( std::shared_ptr<MDW_SESSION> session = ownershipSession() )
    {
        session->RunAsync<MDW_RESULT>(
                this,
                [weak = std::weak_ptr<MDW_SESSION>( session )]()
                {
                    // Held strongly, the session could end on its own worker
                    std::shared_ptr<MDW_SESSION> live = weak.lock();

                    return live ? live->ListLocks() : MDW_RESULT::Fail( MDW_ERROR_CODE::BACKEND_LOST );
                },
                [this]( const MDW_RESULT& )
                {
                    refreshOwners();
                } );
    }
    else
    {
        refreshOwners();
    }
}


std::shared_ptr<MDW_SESSION> GIT_COMMIT_PANE::ownershipSession() const
{
    MDW_FRAMEWORK* framework = Pgm().MdwFrameworkOrNull();

    if( !framework )
        return nullptr;

    std::shared_ptr<MDW_SESSION> session = framework->Session( m_frame->Prj().GetProjectFullName() );

    if( !session || !session->Service() || !session->Service()->Supports( MDW_CAPABILITY_GROUP::LOCKING ) )
        return nullptr;

    return session;
}


void GIT_COMMIT_PANE::refreshOwners()
{
    if( m_workspaceStatus )
        setStatusText( workspaceStatus() );

    std::shared_ptr<MDW_SESSION> session = ownershipSession();

    m_editedByOthers.clear();
    m_editedByMe.clear();
    m_claimsUnread.clear();
    m_checklist->ShowOwners( session != nullptr );

    if( !session )
    {
        updateFinishEditing();
        return;
    }

    std::map<wxString, std::pair<wxString, wxString>> owners;
    const wxDateTime                                  now = wxDateTime::Now();

    for( const wxString& path : m_shownPaths )
    {
        wxString      itemId = itemIdFor( path );
        MDW_LOCK_INFO info = itemId.IsEmpty() ? MDW_LOCK_INFO() : session->LockTracker().Get( itemId );

        if( !info.is_locked && !info.known )
        {
            m_claimsUnread.insert( path );
            owners[path] = { _( "Unknown" ), MdwClaimLabel( info, now ) };
            continue;
        }

        if( !info.is_locked )
            continue;

        wxString owner = info.locked_by_me                   ? _( "You" )
                         : info.owner_display_name.IsEmpty() ? _( "Someone" )
                                                             : info.owner_display_name;
        if( info.locked_by_me )
            m_editedByMe.insert( path );
        else
            m_editedByOthers[path] = info;

        owners[path] = { owner, MdwClaimLabel( info, now ) };
    }

    m_checklist->SetOwners( owners );
    updateFinishEditing();
}


wxString GIT_COMMIT_PANE::itemIdFor( const wxString& aPath ) const
{
    PROJECT&            project = m_frame->Prj();
    const PROJECT_FILE& projectFile = project.GetProjectFile();
    const wxString      localPath = MdwLocalPath( project.GetGitCommon()->GetProjectDir(), aPath );

    // A project left on this computer has no items here, whatever its file records
    if( project.GetLocalSettings().m_WorkspaceDisabledHere )
        return wxString();

    MDW_FRAMEWORK*              framework = Pgm().MdwFrameworkOrNull();
    const MDW_BACKEND_MANIFEST* manifest =
            framework ? framework->Registry().Find( projectFile.m_WorkspaceBackend ) : nullptr;

    // A backend naming items by path takes the path under its bound folder
    if( !manifest || !manifest->items_are_relative_paths )
        return project.GetLocalSettings().GetWorkspaceItemId( localPath );

    // A fields-bound backend's Hello names the project's folder as its root
    const wxString root = manifest->binds_project_repository ? project.GetGitCommon()->GetGitRootDirectory()
                                                             : project.GetProjectPath();
    wxString       relative = MdwRootRelative( root, localPath );

    return MdwIsSafeRelativePath( relative.ToStdString( wxConvUTF8 ) ) ? relative : wxString();
}


void GIT_COMMIT_PANE::updateFinishEditing()
{
    bool offered = false;

    if( m_checklist->IsShown() )
    {
        for( const wxString& path : m_checklist->GetCheckedPaths() )
            offered |= m_editedByMe.count( path ) > 0;
    }

    if( offered != m_finishEditing->IsShown() )
    {
        m_finishEditing->Show( offered );
        Layout();
    }
}


void GIT_COMMIT_PANE::finishEditing( const std::set<wxString>& aChanged )
{
    std::shared_ptr<MDW_SESSION> session = ownershipSession();
    std::vector<wxString>        items;
    bool                         continuing = false;

    // Unsaved edits are in no file yet, so a dirty editor keeps every pending claim
    bool unsaved = DocumentEditorsDirty( m_frame->Kiway() );

    // Unpublished edits made since the commit keep their file in editing until a later push
    for( auto it = m_finishPending.begin(); it != m_finishPending.end(); )
    {
        if( aChanged.count( *it ) || !session || unsaved )
        {
            continuing = true;
            ++it;
            continue;
        }

        items.push_back( itemIdFor( *it ) );
        it = m_finishPending.erase( it );
    }

    if( items.empty() )
    {
        if( continuing )
            setBusy( false, _( "Pushed. Editing continues on files changed since the commit." ) );

        return;
    }

    session->RunAsync<bool>(
            this,
            [items, source = MDW_CLIENT::Get().ProjectSource()]()
            {
                if( !source )
                    return false;

                bool ended = true;

                for( const wxString& item : items )
                {
                    if( item.IsEmpty() )
                        continue;

                    auto [result, lock] = MdwSync<MDW_LOCK_INFO>(
                            [&]( MDW_DONE<MDW_LOCK_INFO> aDone )
                            {
                                return source->Unlock( MDW_ITEM_REF{ item, wxEmptyString, wxEmptyString }, false,
                                                       std::move( aDone ) );
                            } );

                    ended &= result.IsOk();
                }

                return ended;
            },
            [this, continuing]( bool aEnded )
            {
                if( !aEnded )
                    setBusy( false, _( "Pushed, but the editing claim could not be ended." ) );
                else if( continuing )
                    setBusy( false, _( "Pushed. Editing continues on files changed since the commit." ) );
                else
                    setBusy( false, _( "Pushed. Editing finished." ) );

                refreshOwners();
            } );
}


void GIT_COMMIT_PANE::applyStatus( const STATUS& aStatus )
{
    std::vector<FILE_CHECKLIST_ENTRY> entries = aStatus.entries;
    m_hasRepo = aStatus.hasRepo;
    m_workspaceStatus = false;
    m_hasRemote = aStatus.hasRemote;
    m_headDetached = aStatus.headDetached;
    m_operationInProgress = aStatus.operationInProgress;
    m_operation = aStatus.operation;
    m_upstreamAhead = aStatus.upstreamAhead;

    // Without a remote there is nowhere to push to, so local commits are not waiting for it.
    m_hasUnpushedCommits = aStatus.hasLocalCommits && m_hasRemote;
    m_unpushedCount = m_hasUnpushedCommits ? aStatus.unpushed : 0;
    m_lineStats = aStatus.lineStats;
    populateBranches( aStatus );
    populateRecentMessages( aStatus.recentMessages );

    // Allow saving unsaved editor changes for review even when no files are listed yet.
    m_editorsDirty = aStatus.hasRepo && DocumentEditorsDirty( m_frame->Kiway() );

    // Amending is offered only while the last commit has not been pushed, so an already
    // published commit can never be rewritten from here.
    m_canAmend = aStatus.hasLocalCommits && !m_headDetached && !m_operationInProgress;
    m_undoHead = aStatus.head;

    // Preserve unticked files across refreshes. New files start unchecked while amending.
    std::set<wxString> stillChecked;

    for( const wxString& path : m_checklist->GetCheckedPaths() )
        stillChecked.insert( path );

    for( FILE_CHECKLIST_ENTRY& entry : entries )
    {
        if( ( m_shownPaths.count( entry.path ) && !stillChecked.count( entry.path ) )
            || ( m_amendCheckbox->IsChecked() && !m_shownPaths.count( entry.path ) ) )
            entry.checked = false;
    }

    m_shownPaths.clear();

    for( const FILE_CHECKLIST_ENTRY& entry : entries )
        m_shownPaths.insert( entry.path );

    m_checklist->SetEntries( entries );
    refreshOwners();
    updateSummary();

    if( m_finishOnRefresh )
    {
        m_finishOnRefresh = false;
        finishEditing( m_shownPaths );
    }

    bool     hasChanges = !entries.empty();
    wxString trustCommand;

    m_checklist->Show( hasChanges );
    m_changesRow->ShowItems( hasChanges );

    // The message field also has to be there for a message-only amend and for committing
    // unsaved editor changes, when the list itself is empty.
    updateMessageVisibility( hasChanges );

    if( m_operationInProgress )
    {
        setStatusText( wxString::Format( _( "This project is in the middle of a %s that was started outside "
                                            "KiCad or interrupted. Abandon it to go back to the last commit, "
                                            "or finish it with the program that started it." ),
                                         operationNoun() ) );
        m_emptyLabel->Show( true );
    }
    else if( m_headDetached )
    {
        setStatusText( _( "This project is showing an old snapshot rather than a branch, so it cannot be "
                          "committed or pushed from here. In the Advanced Git window, choose Branches "
                          "and double click a branch to go back to it." ) );
        m_emptyLabel->Show( true );
    }
    else if( hasChanges )
    {
        m_emptyLabel->Show( false );
    }
    else
    {
        if( !Pgm().GetCommonSettings()->m_Git.enableGit )
            setStatusText( gitOffStatus() );
        else if( !aStatus.hasRepo && !aStatus.attachError.IsEmpty() )
        {
            setStatusText( aStatus.attachError );
            trustCommand = aStatus.attachTrustCommand;
        }
        else if( !aStatus.hasRepo && hasWorkspaceSession() )
        {
            m_workspaceStatus = true;
            setStatusText( workspaceStatus() );
        }
        else if( !aStatus.hasRepo )
            setStatusText( _( "This project is not under version control. To set it up, right click "
                              "the project in the project manager and choose Version Control." ) );
        else if( m_upstreamAhead )
            setStatusText( wxString::Format( wxPLURAL( "The tracked branch has %zu commit this project does not. "
                                                       "Get Changes brings it in.",
                                                       "The tracked branch has %zu commits this project does not. "
                                                       "Get Changes brings them in.",
                                                       m_upstreamAhead ),
                                             m_upstreamAhead ) );
        else if( m_unpushedCount )
            setStatusText( wxString::Format( wxPLURAL( "%zu commit is waiting to be pushed.",
                                                       "%zu commits are waiting to be pushed.", m_unpushedCount ),
                                             m_unpushedCount ) );
        else if( m_hasUnpushedCommits )
            setStatusText( _( "Committed changes are waiting to be pushed." ) );
        else
            setStatusText( _( "No changes" ) );

        m_emptyLabel->Show( true );
    }

    showTrustCommand( trustCommand );
    updateWorkspaceLink();
    m_historyLink->Show( m_hasRepo && !m_inAdvancedWindow );
    m_undoCommitButton->Show( m_canAmend );
    m_undoCommitButton->Enable( m_canAmend && !m_actionPending && !m_transfer.IsBusy() );
    updateCommitButton();
    Layout();
    updateDescriptionHint();
}


void GIT_COMMIT_PANE::ReloadAdvancedWindow()
{
    if( GIT_ADVANCED_DIALOG* dialog = GIT_ADVANCED_DIALOG::Active() )
        dialog->ReloadPages();
}


void GIT_COMMIT_PANE::ShowHistory()
{
    GIT_ADVANCED_DIALOG::ShowForFrame( m_frame, this, GIT_ADVANCED_PAGE::HISTORY );
}


void GIT_COMMIT_PANE::ShowWorkspaceItem( const wxString& aItemId )
{
    if( GIT_ADVANCED_DIALOG::CanOpenFor( m_frame ) )
        GIT_ADVANCED_DIALOG::ShowWorkspaceItem( m_frame, this, aItemId );
    else
        DIALOG_DESIGN_WORKSPACE::ShowForFrame( m_frame, aItemId );
}


void GIT_COMMIT_PANE::showDisabledState()
{
    m_actionQuery.Cancel();
    dropKeyringWait();

    if( m_actionPending )
    {
        m_actionPending = false;
        setBusy( false, wxEmptyString );
    }
    m_hasRepo = false;
    m_workspaceStatus = false;
    m_hasUnpushedCommits = false;
    m_unpushedCount = 0;
    m_hasRemote = false;
    m_headDetached = false;
    m_operationInProgress = false;
    m_operation = GitOperation::None;
    m_upstreamAhead = 0;
    m_editorsDirty = false;

    m_shownPaths.clear();
    m_checklist->SetEntries( {} );
    m_checklist->Show( false );
    m_changesRow->ShowItems( false );
    m_branchName->SetLabel( wxEmptyString );
    m_branchRow->ShowItems( false );
    m_settingsButton->Show();

    m_canAmend = false;
    m_amendCheckbox->SetValue( false );
    m_amendHead = {};
    m_undoHead = {};
    m_undoCommitButton->Hide();
    m_historyLink->Hide();
    m_workspaceLink->Hide();
    updateMessageVisibility( false );

    setStatusText( gitOffStatus() );
    m_emptyLabel->Show( true );
    showTrustCommand( wxEmptyString );

    updateCommitButton();
    Layout();
}


void GIT_COMMIT_PANE::showTrustCommand( const wxString& aCommand )
{
    m_trustCommand->ChangeValue( aCommand );
    m_trustRow->ShowItems( !aCommand.IsEmpty() );
}


void GIT_COMMIT_PANE::setStatusText( const wxString& aText )
{
    m_statusText = aText;
    m_statusWrapWidth = -1;
    Layout();
}


bool GIT_COMMIT_PANE::Layout()
{
    // Rows shown or hidden change the content height without the size event wx refits the scroll area on
    if( GetBestVirtualSize() != GetVirtualSize() )
        FitInside();

    bool done = layoutAndWrapStatus();

    // AUI sizes a pane from its pane info alone and squeezes the controls past their minimum
    const int height = GetSizer()->CalcMin().y;

    // Floating or docking the pane reparents it into a frame laid out from a copy of the pane info
    if( height != m_dockMinHeight || GetParent() != m_dockParent )
    {
        m_dockMinHeight = height;
        m_dockParent = GetParent();
        m_dockUpdatePending = true;
    }

    return done;
}


bool GIT_COMMIT_PANE::layoutAndWrapStatus()
{
    bool     done = GIT_COMMIT_PANE_BASE::Layout();
    wxSizer* column = m_emptyLabel ? m_emptyLabel->GetContainingSizer() : nullptr;

    if( !column || m_statusText.IsEmpty() )
        return done;

    // Every resize ends here, and so does a change in the wide layout's other column, which moves the
    // label's column without resizing the pane
    const int available = column == GetSizer() ? GetClientSize().GetWidth() : column->GetSize().GetWidth();

    // The floor keeps a collapsed column from breaking at every character
    const int width = std::max( 40, available - 2 * column->GetItem( m_emptyLabel )->GetBorder() );

    if( width == m_statusWrapWidth )
        return done;

    m_statusWrapWidth = width;

    // A line that fills the label exactly can be broken again by the native Windows control
    m_emptyLabel->SetLabelText( KIUI::WrapText( m_emptyLabel, m_statusText, width - 1 ) );

    // The label's height follows its line count only once the sizer runs again
    return GIT_COMMIT_PANE_BASE::Layout();
}


void GIT_COMMIT_PANE::updateDockMinHeight()
{
    wxAuiManager* manager = wxAuiManager::GetManager( this );

    if( !manager )
        return;

    wxAuiPaneInfo& pane = manager->GetPane( this );

    if( !pane.IsOk() )
        return;

    wxAuiFloatingFrame* floating = wxDynamicCast( pane.frame, wxAuiFloatingFrame );
    int                 minHeight = m_dockMinHeight;

    if( manager->GetManagedWindow() )
        m_dockFrameHeight = manager->GetManagedWindow()->GetClientSize().y;

    // A minimum taller than the frame makes AUI place the pane past the bottom, so let the pane scroll instead
    if( !floating && m_dockFrameHeight >= 0 )
        minHeight = std::min( minHeight, m_dockFrameHeight );

    // A refresh passes through shorter states, so compare with what the manager already has
    const bool changed = pane.min_size.y != minHeight;

    pane.MinSize( pane.min_size.x, minHeight );

    // A floating pane is laid out by a copy of its info in the floating frame's own manager
    if( floating )
    {
        wxAuiManager&  inner = floating->GetAuiManager();
        wxAuiPaneInfo& innerPane = inner.GetPane( this );

        if( innerPane.min_size != pane.min_size )
        {
            innerPane.MinSize( pane.min_size );
            inner.Update();
        }

        // wx opens a floating pane at its FloatingSize even when that is below the pane's minimum
        const wxSize minimum = floating->GetSizer()->GetMinSize();
        const wxSize size = floating->GetClientSize();

        floating->SetMinClientSize( minimum );

        if( size.x < minimum.x || size.y < minimum.y )
            floating->SetClientSize( wxSize( std::max( size.x, minimum.x ), std::max( size.y, minimum.y ) ) );
    }
    else if( changed && pane.IsShown() )
    {
        manager->Update();
    }
}


void GIT_COMMIT_PANE::applyTheme()
{
    m_settingsButton->SetBitmap( KiBitmapBundle( BITMAPS::config ) );
    m_descriptionHint->SetForegroundColour( wxSystemSettings::GetColour( wxSYS_COLOUR_GRAYTEXT ) );

    // The summary's line counts use the diff colours
    if( m_summaryAdded )
    {
        const KICAD_DIFF::DIFF_COLOR_THEME theme =
                KICAD_DIFF::DIFF_COLOR_THEME::ForText( KIPLATFORM::UI::IsDarkTheme() );

        m_summaryAdded->SetForegroundColour( theme.added.ToColour() );
        m_summaryRemoved->SetForegroundColour( theme.removed.ToColour() );
    }
}


void GIT_COMMIT_PANE::onThemeChanged( wxSysColourChangedEvent& aEvent )
{
    // Icons and colours picked at construction belong to the theme that was active then
    applyTheme();

    // The list's row colours are chosen when its status is read
    RefreshFileList();

    aEvent.Skip();
}


void GIT_COMMIT_PANE::onIdle( wxIdleEvent& aEvent )
{
    aEvent.Skip();

    // The clamp follows the frame, which resizes without the pane's layout changing
    wxAuiManager* manager = wxAuiManager::GetManager( this );

    if( manager && manager->GetManagedWindow()
        && manager->GetManagedWindow()->GetClientSize().y != m_dockFrameHeight )
    {
        m_dockUpdatePending = true;
    }

    // Update() from inside Layout() would recurse, and during a sash drag it would drop the drag
    if( m_dockUpdatePending && !wxWindow::GetCapture() )
    {
        m_dockUpdatePending = false;
        updateDockMinHeight();
    }

    // Every layout path moves the box, so the hint follows it from here.
    updateDescriptionHint();

    // Editing does not announce itself to the pane, so watch for the unsaved editor state
    // changing while the pane is visible. The refresh runs only on the transition.
    if( !Pgm().GetCommonSettings()->m_Git.enableGit || m_transfer.IsBusy() || m_actionPending || m_refresh.IsBusy()
        || !IsShownOnScreen() )
        return;

    bool dirty = m_hasRepo && DocumentEditorsDirty( m_frame->Kiway() );

    if( dirty != m_editorsDirty )
        RefreshFileList();
}


void GIT_COMMIT_PANE::onSettings( wxCommandEvent& aEvent )
{
    wxMenu menu;

    // Without a repository the advanced window would close as it opened
    if( !m_inAdvancedWindow && !GIT_ADVANCED_DIALOG::CanOpenFor( m_frame ) && hasWorkspaceSession() )
    {
        menu.Append( ID_OPEN_WORKSPACE, _( "Open Design Workspace..." ) );
        menu.Bind( wxEVT_MENU,
                   [this]( wxCommandEvent& )
                   {
                       ShowWorkspaceItem( wxEmptyString );
                   },
                   ID_OPEN_WORKSPACE );
    }

    // Inside the advanced window the entry would only raise the window it is in.
    if( !m_inAdvancedWindow && GIT_ADVANCED_DIALOG::CanOpenFor( m_frame ) )
    {
        menu.Append( ID_OPEN_ADVANCED, _( "Open Advanced Git Window..." ) );
        menu.Bind( wxEVT_MENU,
                   [this]( wxCommandEvent& )
                   {
                       // The window belongs to the session, not to this panel, so all three
                       // frames raise the same one.
                       GIT_ADVANCED_DIALOG::ShowForFrame( m_frame, this );
                   },
                   ID_OPEN_ADVANCED );
    }

    // The author is saved in the repository's config
    menu.Append( ID_SET_AUTHOR, _( "Set Author..." ) );
    menu.Enable( ID_SET_AUTHOR, GIT_ADVANCED_DIALOG::CanOpenFor( m_frame ) );
    menu.Bind( wxEVT_MENU,
               [this]( wxCommandEvent& )
               {
                   setAuthor();
               },
               ID_SET_AUTHOR );

    PopupMenu( &menu );
}


void GIT_COMMIT_PANE::setAuthor()
{
    std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();
    auto                          identity = std::make_shared<KIGIT::GIT_IDENTITY>();

    runActionQuery(
            common,
            [identity]( KIGIT_COMMON& aSession )
            {
                *identity = KIGIT::ReadGitIdentity( aSession );
            },
            [this, common, identity]()
            {
                KIGIT::EditGitIdentity( this, m_frame, common, *identity );
            },
            _( "Reading author..." ) );
}

void GIT_COMMIT_PANE::updateMessageVisibility( bool aHasChanges )
{
    // A commit is possible with listed changes, unsaved editor changes, or an amend. Both callers
    // share this, so the fields cannot disappear while the buttons still ask for a message.
    bool show = aHasChanges || m_editorsDirty || m_amendCheckbox->IsChecked();

    m_summary->Show( show );
    updateSummaryCount();
    m_description->Show( show );

    // A pick only fills the message fields, so the list goes with them
    m_recentMessages->Show( show && !m_recentMessageTexts.empty() );

    // The options box stays for a message only amend, with just the amend tick in it.
    m_optionsSizer->ShowItems( show || m_canAmend );
    m_amendCheckbox->Show( m_canAmend || m_amendCheckbox->IsChecked() );
    m_signOffCheckbox->Show( show );
    m_newBranchCheckbox->Show( show );
    m_newBranchName->Show( show );
    updateFinishEditing();
}


wxString GIT_COMMIT_PANE::operationNoun() const
{
    switch( m_operation )
    {
    case GitOperation::Merge:      return _( "merge" );
    case GitOperation::Rebase:     return _( "rebase" );
    case GitOperation::CherryPick: return _( "cherry-pick" );
    case GitOperation::Revert:     return _( "revert" );
    default: return _( "git operation" );
    }
}


wxString GIT_COMMIT_PANE::abandonLabel() const
{
    switch( m_operation )
    {
    case GitOperation::Merge:      return _( "Abandon Merge" );
    case GitOperation::Rebase:     return _( "Abandon Rebase" );
    case GitOperation::CherryPick: return _( "Abandon Cherry-pick" );
    case GitOperation::Revert:     return _( "Abandon Revert" );
    default: return _( "Abandon Operation" );
    }
}


void GIT_COMMIT_PANE::updateCommitButton()
{
    // While a transfer runs the busy state owns the controls. Checklist or message edits
    // must not re-enable the buttons under it.
    if( m_transfer.IsBusy() || othersBusy() || m_actionPending )
        return;

    // Until the repository's status arrives the ticked rows may still be another repository's
    if( !m_hasRepo )
    {
        m_commitButton->Enable( false );
        m_commitAndPushItem->Enable( false );
        m_pullButton->SetLabel( _( "Get Changes" ) );
        m_pullButton->UnsetToolTip();
        m_pullButton->Enable( false );
        return;
    }

    if( m_operationInProgress )
    {
        m_commitButton->Enable( false );
        m_pullButton->SetLabel( abandonLabel() );
        m_pullButton->Enable( true );
        return;
    }

    if( m_headDetached )
    {
        m_commitButton->Enable( false );
        m_pullButton->Enable( false );
        return;
    }

    // The empty state label only shows when there is nothing to commit, so the button carries
    // the notice the rest of the time.
    if( m_upstreamAhead )
    {
        m_pullButton->SetLabel( wxString::Format( _( "Get Changes (%zu)" ), m_upstreamAhead ) );
        m_pullButton->SetToolTip( _( "The tracked branch has commits this project does not have." ) );
    }
    else
    {
        m_pullButton->SetLabel( _( "Get Changes" ) );
        m_pullButton->UnsetToolTip();
    }

    bool hasCheckedChanges = !m_checklist->GetCheckedPaths().empty();
    bool amend = m_amendCheckbox->IsChecked();
    bool newBranch = !amend && m_newBranchCheckbox->IsChecked();
    bool hasMessage = !m_summary->GetValue().Trim().IsEmpty();
    bool hasBranchName = !newBranch || !m_newBranchName->GetValue().Trim().IsEmpty();

    // An amend stays on the branch its commit is on.
    m_newBranchCheckbox->Enable( !amend );
    m_newBranchName->Enable( newBranch );

    wxString mainLabel = _( "Commit" );
    wxString menuLabel = _( "Commit and Push" );
    bool     mainEnabled = false;
    bool     menuEnabled = false;
    m_commitButtonPushes = false;

    // A disabled button with nothing said about it reads as broken, so each state the user can
    // act on names what it is waiting for.
    wxString blocked;

    if( amend )
    {
        // A message-only amend needs no checked files, just a message.
        mainLabel = _( "Amend" );
        menuLabel = _( "Amend and Push" );
        mainEnabled = hasMessage && m_canAmend;
        menuEnabled = hasMessage && m_canAmend;

        if( !m_canAmend )
            blocked = _( "This commit can no longer be amended. Untick Amend to start a new commit." );
        else if( !hasMessage )
            blocked = _( "Write a summary to amend the last commit." );
    }
    else if( hasCheckedChanges || m_editorsDirty )
    {
        // The commit button also starts saving unsaved editor changes for review.
        mainEnabled = hasMessage && hasBranchName;
        menuEnabled = hasMessage && hasBranchName;

        if( !hasMessage )
            blocked = _( "Write a summary to commit." );
        else if( !hasBranchName )
            blocked = _( "Name the new branch, or untick Create a new branch." );
    }
    else if( m_hasUnpushedCommits )
    {
        if( m_unpushedCount )
            mainLabel = wxString::Format( _( "Push (%zu)" ), m_unpushedCount );
        else
            mainLabel = _( "Push" );

        mainEnabled = true;
        m_commitButtonPushes = true;
    }
    else if( !m_shownPaths.empty() )
    {
        blocked = _( "Tick a file to commit it." );
    }

    m_commitButton->SetLabel( mainLabel );
    m_commitButton->Enable( mainEnabled );
    m_commitAndPushItem->SetItemLabel( menuLabel );
    m_commitAndPushItem->Enable( menuEnabled );

    // Unsaved editor changes are a fact about the commit the user is about to make, so this
    // goes beside the file list rather than only where there is nothing else to say.
    wxString reason;

    if( m_editorsDirty )
        reason = _( "The open editors have unsaved changes. Committing offers to save them first." );

    // A disabled control shows no tooltip, so the one line the panel has says why Get Changes
    // is off.
    if( m_hasRepo && !m_hasRemote && !m_headDetached && !m_operationInProgress )
    {
        if( !reason.IsEmpty() )
            reason += wxS( "\n" );

        reason += _( "This project has no remote, so there is nothing to get changes from or push to. "
                     "Add one from the Remotes page of the Advanced Git window." );
    }

    if( !blocked.IsEmpty() )
    {
        if( !reason.IsEmpty() )
            reason += wxS( "\n" );

        reason += blocked;
    }

    if( !reason.IsEmpty() )
        setStatusText( reason );

    // With nothing listed the empty state owns the line and has already set its own text.
    bool showReason = !reason.IsEmpty() || m_shownPaths.empty();

    if( m_emptyLabel->IsShown() != showReason )
    {
        m_emptyLabel->Show( showReason );
        updateWorkspaceLink();
        Layout();
    }

    // Pushing and pulling need a remote. Committing does not.
    m_pullButton->Enable( m_hasRemote );
}


void GIT_COMMIT_PANE::updateSummaryCount()
{
    // Git tools show the first line whole up to 72 columns.
    int left = 72 - static_cast<int>( m_summary->GetValue().length() );
    m_summaryCount->SetLabel( wxString::Format( wxS( "%d" ), left ) );

    // A count shown from the first character reads as a limit the user must work to
    bool show = m_summary->IsShown() && left <= 10;

    if( m_summaryCount->IsShown() != show )
    {
        m_summaryCount->Show( show );
        Layout();
    }
}


void GIT_COMMIT_PANE::onMessageChanged( wxCommandEvent& aEvent )
{
    updateSummaryCount();
    updateCommitButton();

    if( m_messageChangedHandler )
        m_messageChangedHandler();
}


wxString GIT_COMMIT_PANE::GetCommitMessage() const
{
    return KIGIT::ComposeCommitMessage( m_summary->GetValue(), m_description->GetValue(), wxEmptyString );
}


void GIT_COMMIT_PANE::SetCommitMessage( const wxString& aMessage )
{
    wxString summary;
    wxString description;

    KIGIT::SplitCommitMessage( aMessage, summary, description );

    // ChangeValue rather than SetValue, so filling one form does not echo back into the other.
    m_summary->ChangeValue( summary );
    setDescription( description );
    updateSummaryCount();
    updateCommitButton();
}


void GIT_COMMIT_PANE::onNewBranchToggled( wxCommandEvent& aEvent )
{
    updateCommitButton();

    if( m_newBranchCheckbox->IsChecked() )
        m_newBranchName->SetFocus();
}


void GIT_COMMIT_PANE::onShowDiff( wxCommandEvent& aEvent )
{
    wxString path = m_checklist->GetItemPath( m_checklist->GetSelection() );

    if( !path.IsEmpty() )
        ShowGitFileDiff( m_frame, path );
}


void GIT_COMMIT_PANE::populateBranches( const STATUS& aStatus )
{
    m_branchName->SetLabel( wxEmptyString );
    m_branchRow->ShowItems( aStatus.hasRepo );

    // The advanced window is reachable without a repository, as the old button was.
    m_settingsButton->Show();

    if( !aStatus.hasRepo )
        return;

    // This says where a commit will land. Switching branch is a different act, and it belongs
    // to the project tree and the advanced window, which is where the surfaces for it are.
    m_currentBranch = aStatus.currentBranch;

    wxString shown = m_currentBranch;

    // Detached, or no commits yet, leaves no branch to name. Say which rather than show
    // nothing at all.
    if( shown.IsEmpty() )
        shown = m_headDetached ? _( "Not on a branch" ) : _( "No commits yet" );

    m_branchName->SetLabel( shown );
    m_branchRow->Layout();
}


void GIT_COMMIT_PANE::populateRecentMessages( const std::vector<wxString>& aMessages )
{
    m_recentMessageTexts = aMessages;

    // A dropdown always shows its selection, so the first entry is the caption.
    m_recentMessages->Clear();
    m_recentMessages->Append( _( "Recent messages" ) );

    for( const wxString& message : m_recentMessageTexts )
    {
        wxString line = message.BeforeFirst( '\n' );

        if( line.length() > 40 )
            line = line.Left( 37 ) + wxS( "..." );

        m_recentMessages->Append( line );
    }

    m_recentMessages->SetSelection( 0 );
}


void GIT_COMMIT_PANE::onRecentMessage( wxCommandEvent& aEvent )
{
    int      picked = m_recentMessages->GetSelection() - 1;
    wxString summary, description;

    // The caption entry starts the message over.
    if( picked >= 0 && picked < static_cast<int>( m_recentMessageTexts.size() ) )
        KIGIT::SplitCommitMessage( m_recentMessageTexts[picked], summary, description );

    m_summary->SetValue( summary );
    setDescription( description );
    m_recentMessages->SetSelection( 0 );
}


void GIT_COMMIT_PANE::updateDescriptionHint()
{
    // Over the box's top left corner, where typed text would start.
    bool    show = m_description->IsShown() && m_description->IsEmpty();
    wxPoint at = m_description->GetPosition() + wxPoint( FromDIP( 6 ), FromDIP( 4 ) );

    if( m_descriptionHint->IsShown() != show )
        m_descriptionHint->Show( show );

    if( m_descriptionHint->GetPosition() != at )
        m_descriptionHint->SetPosition( at );
}


void GIT_COMMIT_PANE::setDescription( const wxString& aText )
{
    m_description->ChangeValue( aText );
    updateDescriptionHint();
}


void GIT_COMMIT_PANE::onChecklistChanged( wxDataViewEvent& aEvent )
{
    updateCommitButton();
    updateFinishEditing();
    updateSummary();
}


void GIT_COMMIT_PANE::updateSummary()
{
    // A ticked file is staged for the commit, an unticked one is left out.
    int staged = static_cast<int>( m_checklist->GetCheckedPaths().size() );
    int unstaged = static_cast<int>( m_shownPaths.size() ) - staged;

    m_changesLabel->SetLabel( wxString::Format( _( "Changes to Commit (%d of %d)" ), staged,
                                                static_cast<int>( m_shownPaths.size() ) ) );
    m_showDiffButton->Enable( m_checklist->GetSelection().IsOk() );

    if( m_summaryFiles )
    {
        wxString stagedText = wxString::Format(
                wxPLURAL( "%d file will be committed", "%d files will be committed", staged ), staged );
        wxString unstagedText = wxString::Format( wxPLURAL( "%d left out", "%d left out", unstaged ), unstaged );

        m_summaryFiles->SetLabel( wxString::Format( wxS( "%s, %s" ), stagedText, unstagedText ) );
        m_summaryAdded->SetLabel( wxString::Format( wxS( "+%d" ), m_lineStats.first ) );
        m_summaryRemoved->SetLabel( wxString::Format( wxS( "-%d" ), m_lineStats.second ) );
    }

    Layout();
}


void GIT_COMMIT_PANE::onChecklistContextMenu( wxDataViewEvent& aEvent )
{
    if( m_transfer.IsBusy() || m_actionPending )
        return;

    wxString path = m_checklist->GetItemPath( aEvent.GetItem() );

    if( path.IsEmpty() )
        return;

    // The list holds only files, so the target is never a directory.
    GIT_IGNORE_TARGET target;

    // Git keeps tracking a file it already knows, so ignoring is only offered for one it does not.
    bool canIgnore = false;

    {
        std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();
        KIGIT::ACTION_LOCK            lock = common->TryLockActionLocal();

        if( lock.owns_lock() )
        {
            const std::optional<wxString> prefix = common->GetProjectPrefix();

            if( prefix && path.StartsWith( *prefix ) )
                target.path = path.Mid( prefix->length() );

            canIgnore = !target.path.IsEmpty() && !KIGIT::IgnoreState( *common, target.path, false ).tracked;
        }
    }

    const wxString extensionRule = KIGIT::ExtensionIgnoreRule( target.path );

    wxMenu menu;
    menu.Append( 1, _( "Show History for This File" ) );
    menu.AppendSeparator();
    menu.Append( 2, _( "Discard Changes" ) );

    if( canIgnore )
    {
        menu.AppendSeparator();
        menu.Append( 3, _( "Ignore This File" ) );

        if( !extensionRule.IsEmpty() )
            menu.Append( 4, wxString::Format( _( "Ignore All '%s' Files" ), extensionRule ) );
    }

    switch( GetPopupMenuSelectionFromUser( menu ) )
    {
    case 1:
        // From the Changes page the window is already open, so it only turns to History.
        if( GIT_ADVANCED_DIALOG* dialog = m_inAdvancedWindow ? GIT_ADVANCED_DIALOG::Active() : nullptr )
            dialog->ShowHistoryForFile( path );
        else
            GIT_ADVANCED_DIALOG::ShowHistoryForFile( m_frame, this, path );

        break;

    case 2:
        discardFile( m_frame->Prj().GetGitCommon(), path );
        break;

    case 3: ChangeGitIgnore( m_frame, this, GIT_IGNORE_CHANGE::IGNORE_PATH, { target } ); break;

    case 4: ChangeGitIgnore( m_frame, this, GIT_IGNORE_CHANGE::IGNORE_EXTENSION, { target } ); break;

    default:
        break;
    }
}


void GIT_COMMIT_PANE::discardFile( std::shared_ptr<KIGIT_COMMON> aCommon, const wxString& aPath )
{
    struct FILE_STATE
    {
        bool     tracked = false;
        bool     conflicted = false;
        wxString root;
    };

    auto state = std::make_shared<FILE_STATE>();

    runActionQuery(
            aCommon,
            [state, aPath]( KIGIT_COMMON& aSession )
            {
                state->tracked = aSession.IsPathInHead( aPath );
                state->conflicted = aSession.IsPathConflicted( aPath );
                state->root = aSession.GetGitRootDirectory();
            },
            [this, aCommon, aPath, state]()
            {
                confirmDiscardFile( aCommon, aPath, state->tracked, state->conflicted, state->root );
            },
            _( "Checking changes..." ) );
}


void GIT_COMMIT_PANE::confirmDiscardFile( std::shared_ptr<KIGIT_COMMON> aCommon, const wxString& aPath, bool aTracked,
                                          bool aConflicted, wxString aRoot )
{
    // An unsaved editor's next save would undo the discard, so settle that first.
    if( EditorsDirty( m_frame->Kiway() ) )
    {
        DisplayInfoMessage( this, _( "An editor has unsaved changes. Save or revert them before discarding "
                                     "files, so the discard is not undone by the next save." ) );
        return;
    }

    wxString name = wxFileName( aPath ).GetFullName();
    wxString question;

    if( aConflicted )
    {
        // Putting back what HEAD holds also clears the conflict, so the file is settled rather
        // than only reverted.
        question = wxString::Format( _( "Resolve the conflict in '%s' by going back to the version this "
                                        "project was on?\n\n"
                                        "The version that arrived is dropped, and the file no longer needs "
                                        "resolving." ),
                                     name );
    }
    else if( aTracked )
    {
        question = wxString::Format( _( "Throw away the changes to '%s'?\n\n"
                                        "The file goes back to the last committed version." ),
                                     name );
    }
    else
    {
        question = wxString::Format( _( "Move '%s' to the trash?\n\n"
                                        "It has never been committed, so there is no version to bring back." ),
                                     name );
    }

    wxMessageDialog dlg( this, question, _( "Discard Changes" ), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING );
    dlg.SetYesNoLabels( aConflicted ? _( "Resolve" )
                        : aTracked  ? _( "Discard" )
                                    : _( "Move to Trash" ),
                        _( "Cancel" ) );

    if( dlg.ShowModal() != wxID_YES )
        return;

    if( aCommon != m_frame->Prj().GetGitCommon() || aCommon->IsShuttingDown() )
        return;

    if( EditorsDirty( m_frame->Kiway() ) )
        return;

    // Snapshot first, so an editor showing the file reloads the committed version afterwards.
    EDITOR_SNAPSHOT docsBefore = CaptureOpenEditorDocs( m_frame->Kiway() );

    // Dropping the staged entry before touching the file means a contended lock or an index
    // failure leaves everything unchanged.
    KIGIT::ACTION_LOCK lock = KIGIT::TryLockAction( *aCommon, this );

    if( !lock.owns_lock() )
        return;

    // The question above ran without the lock, so the project may have closed meanwhile.
    if( !aCommon->GetRepo() )
        return;

    wxString error;

    if( !aCommon->DiscardChanges( { aPath }, error ) )
    {
        lock.unlock();
        DisplayErrorMessage( this, wxString::Format( _( "Could not discard the changes to '%s'." ), name ),
                             error );
        return;
    }

    lock.unlock();

    if( !aTracked )
    {
        if( !aRoot.EndsWith( wxS( "/" ) ) )
            aRoot += wxS( "/" );

        wxFileName fullPath( aRoot + aPath );

        // A previous discard can have removed the file already, so a missing file is done,
        // not an error.
        if( fullPath.FileExists() && !KIPLATFORM::ENV::MoveToTrash( fullPath.GetFullPath(), error ) )
        {
            // The staged entry is already gone, so the panels still refresh.
            aCommon->NotifyRefreshListeners();
            DisplayErrorMessage( this,
                                 wxString::Format( _( "Could not move '%s' to the trash. The file is "
                                                      "still on disk, so discard it again to retry." ),
                                                   name ),
                                 error );
            return;
        }
    }

    ReloadOpenEditors( m_frame->Kiway(), docsBefore );
    aCommon->NotifyRefreshListeners();
}


void GIT_COMMIT_PANE::onFileActivated( wxDataViewEvent& aEvent )
{
    wxString path = m_checklist->GetItemPath( aEvent.GetItem() );

    if( !path.IsEmpty() )
        ShowGitFileDiff( m_frame, path );
}


void GIT_COMMIT_PANE::onCommit( wxCommandEvent& aEvent )
{
    doCommit( m_commitButtonPushes );
}


void GIT_COMMIT_PANE::onCommitAndPush( wxCommandEvent& aEvent )
{
    doCommit( true );
}


void GIT_COMMIT_PANE::onPull( wxCommandEvent& aEvent )
{
    syncListener();

    // The button reads Cancel for another window's transfer, which only its owner can stop
    if( othersBusy() && !m_transfer.IsBusy() )
    {
        if( othersCanCancel() )
        {
            // Before the calls, which may end the transfers and restore the button
            m_pullButton->Enable( false );
            transfers().CancelAll();
        }

        return;
    }

    std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();

    if( !common->GetRepo() )
        return;

    if( m_actionPending )
    {
        abandonKeyringWait();
        m_actionQuery.Cancel();
        m_actionPending = false;
        setBusy( false, _( "Cancelled." ) );
        return;
    }

    // While a transfer runs this button reads Cancel. The transfer callbacks poll the flag and
    // abort on their next tick, and the completion then reports the cancellation. A stalled
    // connection runs no callbacks until it times out, so the cancel cannot be prompt.
    if( m_transfer.IsBusy() )
    {
        m_transfer.Cancel();

        m_pullButton->Enable( false );

        // The one Cancel button stops the other windows' transfers as well
        transfers().CancelAll();

        m_frame->SetStatusText( _( "Cancelling. A stalled connection stops only when it times out." ) );
        return;
    }

    if( m_operationInProgress )
    {
        abandonOperation( common );
        return;
    }

    Pull();
}


bool GIT_COMMIT_PANE::transferCanStart()
{
    // The Advanced window also calls this, with the panel's status out of sight.
    if( m_transfer.IsBusy() || othersBusy() || m_actionPending )
    {
        KIGIT::ShowBusyMessage( this );
        return false;
    }

    if( m_operationInProgress )
    {
        DisplayInfoMessage( this, wxString::Format( _( "Finish or abandon the %s in progress first." ),
                                                    operationNoun() ) );
        return false;
    }

    // The panel disables its own buttons for this, but the advanced window's reach here too.
    if( m_headDetached )
    {
        DisplayInfoMessage( this, _( "This project is showing an old snapshot rather than a branch, so it cannot be "
                                     "committed or pushed from here. In the Advanced Git window, choose Branches "
                                     "and double click a branch to go back to it." ) );
        return false;
    }

    return true;
}


void GIT_COMMIT_PANE::Pull()
{
    syncListener();

    std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();

    if( !common->GetRepo() || !transferCanStart() )
        return;

    if( !m_hasRemote )
    {
        DisplayInfoMessage( this, _( "No remote is configured to get changes from." ) );
        return;
    }

    m_credentialPrompts = 0;
    submitPull( common, false );
}


void GIT_COMMIT_PANE::Push()
{
    syncListener();

    std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();

    if( !common->GetRepo() || !transferCanStart() )
        return;

    if( !m_hasRemote )
    {
        DisplayInfoMessage( this, _( "No remote is configured to push to." ) );
        return;
    }

    if( !m_hasUnpushedCommits )
    {
        DisplayInfoMessage( this, _( "There are no commits to push." ) );
        return;
    }

    m_credentialPrompts = 0;
    submitPush( common );
}


void GIT_COMMIT_PANE::abandonOperation( std::shared_ptr<KIGIT_COMMON> aCommon )
{
    struct PREPARATION
    {
        std::vector<wxString> outside;
        bool                  ready = false;
    };

    auto           preparation = std::make_shared<PREPARATION>();
    const wxString projectPath = m_frame->Prj().GetProjectPath();

    runActionQuery(
            aCommon,
            [preparation, projectPath]( KIGIT_COMMON& aSession )
            {
                // Going back to the last commit covers the whole repository, so work in a
                // sibling project has to be named before the user agrees.
                preparation->outside = ChangedTrackedFilesOutsideProject( aSession, projectPath );
                preparation->ready = true;
            },
            [this, aCommon, preparation]()
            {
                if( preparation->ready )
                    finishAbandonOperation( aCommon, preparation->outside );
            },
            _( "Checking working files..." ) );
}


void GIT_COMMIT_PANE::finishAbandonOperation( std::shared_ptr<KIGIT_COMMON> aCommon,
                                              const std::vector<wxString>&  aOutside )
{
    // Saving would only turn unsaved edits into changes that are then thrown away, so ask for
    // a decision in the editors first rather than offer a save.
    auto canAbandon = [this, aCommon]()
    {
        if( aCommon != m_frame->Prj().GetGitCommon() || aCommon->IsShuttingDown()
            || !Pgm().GetCommonSettings()->m_Git.enableGit )
        {
            return false;
        }

        if( EditorsDirty( m_frame->Kiway() ) )
        {
            DisplayInfoMessage( this, _( "The open editors have unsaved changes. Save or revert them first, so it "
                                         "is clear what is being abandoned." ) );
            return false;
        }

        return true;
    };

    if( !canAbandon() )
        return;

    wxString question = wxString::Format( _( "Abandon the %s and go back to the last commit?\n\n"
                                             "Changes made to the files since that commit are discarded." ),
                                          operationNoun() );

    if( !aOutside.empty() )
    {
        wxString listed;

        for( const wxString& path : aOutside )
            listed += wxS( "\n    " ) + path;

        question += wxString::Format( _( "\n\nThis also discards uncommitted changes elsewhere in this "
                                         "repository:%s" ),
                                      listed );
    }

    if( !IsOK( this, question ) || !canAbandon() )
        return;

    EDITOR_SNAPSHOT docsBefore = CaptureOpenEditorDocs( m_frame->Kiway() );
    wxString        error;
    bool            ok = false;

    {
        KIGIT::ACTION_LOCK lock = KIGIT::TryLockAction( *aCommon, this );

        if( !lock.owns_lock() )
            return;

        ok = aCommon->AbandonOperation( error );
    }

    if( !ok )
    {
        DisplayErrorMessage( this, wxString::Format( _( "Could not abandon the %s." ), operationNoun() ), error );
        return;
    }

    ReloadOpenEditors( m_frame->Kiway(), docsBefore );
    aCommon->NotifyRefreshListeners();
    setBusy( false, _( "Back at the last commit." ) );
}


void GIT_COMMIT_PANE::onAmendToggled( wxCommandEvent& aEvent )
{
    if( m_amendCheckbox->IsChecked() )
    {
        BeginAmend();
        return;
    }

    m_amendHead = {};
    updateMessageVisibility( m_checklist->IsShown() );
    Layout();
    updateCommitButton();
}


void GIT_COMMIT_PANE::onUndoCommit( wxCommandEvent& aEvent )
{
    syncListener();

    if( m_actionPending || m_transfer.IsBusy() || othersBusy() )
    {
        KIGIT::ShowBusyMessage( this );
        return;
    }

    std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();
    git_oid                       expectedHead;

    if( !common->GetRepo()
        || KIGIT_ParseOid( &expectedHead, common->GetRepo(), m_undoHead.second.utf8_string() ) != GIT_OK )
    {
        return;
    }

    UndoCommitResult    result = UndoCommitResult::Error;
    KIGIT_ERROR_MESSAGE error;
    wxString            message;

    {
        KIGIT::ACTION_LOCK lock = KIGIT::TryLockAction( *common, this );

        if( !lock.owns_lock() )
            return;

        GIT_COMMIT_HANDLER commitHandler( common->GetRepo() );
        result = commitHandler.PerformUndoLastCommit( m_undoHead.first, expectedHead, message );
        error = commitHandler.PopError();
    }

    common->NotifyRefreshListeners();

    switch( result )
    {
    case UndoCommitResult::Success:
    {
        m_amendCheckbox->SetValue( false );
        m_amendHead = {};
        m_newBranchCheckbox->SetValue( false );
        m_newBranchName->Clear();

        wxString summary, description;
        KIGIT::SplitCommitMessage( message, summary, description );

        wxString                   restored = KIGIT::ComposeCommitMessage( summary, description, wxEmptyString );
        wxString                   draft = GetCommitMessage();
        wxWeakRef<GIT_COMMIT_PANE> pane( this );

        if( !draft.IsEmpty() && draft != restored
            && !IsOK( this, _( "Replace the current commit message with the undone commit's message?" ) ) )
        {
            if( pane && !pane->IsBeingDeleted() )
            {
                setBusy( false, _( "Undid the last commit. Its changes are back in the list, and your message was "
                                   "kept." ) );
            }

            break;
        }

        if( !pane || pane->IsBeingDeleted() )
            break;

        SetCommitMessage( restored );

        if( m_messageChangedHandler )
            m_messageChangedHandler();

        setBusy( false, _( "Undid the last commit. Its changes are back in the list, ready to commit again." ) );
        break;
    }

    case UndoCommitResult::Published:
        DisplayInfoMessage( this, wxString::Format( _( "This commit is already on the remote branch %s, so undoing "
                                                       "it here would rewrite history others may have. Make a new "
                                                       "commit that fixes it instead." ),
                                                    message ) );
        break;

    case UndoCommitResult::TargetChanged:
        DisplayInfoMessage( this, _( "The branch or its last commit changed. Review the latest commit and try "
                                     "again." ) );
        break;

    case UndoCommitResult::NoCommit: DisplayInfoMessage( this, _( "This branch has no commit to undo." ) ); break;

    case UndoCommitResult::Error:
        DisplayErrorMessage( this, error.summary.IsEmpty() ? _( "Could not undo the commit." ) : error.summary,
                             error.details );
        break;
    }
}


void GIT_COMMIT_PANE::BeginAmend( const wxString& aExpectedCommit )
{
    struct AMEND_INFO
    {
        std::pair<wxString, wxString> head;
        wxString                      message;
        wxString                      refusal;
    };

    std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();
    auto                          info = std::make_shared<AMEND_INFO>();

    runActionQuery(
            common,
            [info, aExpectedCommit]( KIGIT_COMMON& aSession )
            {
                info->head = commitHead( aSession.GetRepo() );
                info->refusal = amendRefusal( aSession, info->head );

                if( !aExpectedCommit.IsEmpty() && aExpectedCommit != info->head.second )
                    info->refusal = _( "The selected commit is no longer the last commit on this branch." );

                if( info->refusal.IsEmpty() )
                {
                    wxString summary, description;
                    KIGIT::SplitCommitMessage( aSession.GetLastCommitMessage(), summary, description );
                    info->message = KIGIT::ComposeCommitMessage( summary, description, wxEmptyString );
                }
            },
            [this, common, info, aExpectedCommit]()
            {
                if( !info->refusal.IsEmpty() )
                {
                    if( m_amendHead.second.IsEmpty() )
                        m_amendCheckbox->SetValue( false );

                    RefreshFileList();
                    DisplayInfoMessage( this, info->refusal );
                    return;
                }

                bool                       fromHistory = !aExpectedCommit.IsEmpty();
                wxString                   draft = GetCommitMessage();
                wxWeakRef<GIT_COMMIT_PANE> pane( this );
                wxWeakRef<EDA_BASE_FRAME>  frame( m_frame );

                if( fromHistory && !draft.IsEmpty() && draft != info->message
                    && !IsOK( this, _( "Replace the current commit message with the selected commit's message?" ) ) )
                {
                    return;
                }

                if( !pane || pane->IsBeingDeleted() || !frame || frame->IsBeingDeleted()
                    || common != frame->Prj().GetGitCommon() || common->IsShuttingDown()
                    || !Pgm().GetCommonSettings()->m_Git.enableGit
                    || frame->Prj().GetLocalSettings().m_GitIntegrationDisabled )
                {
                    return;
                }

                if( GetCommitMessage() != draft )
                    return;

                m_canAmend = true;
                m_amendHead = info->head;
                m_amendCheckbox->SetValue( true );
                m_newBranchCheckbox->SetValue( false );

                // History starts with a message-only amend. Files can be selected on this form.
                if( fromHistory )
                    m_checklist->SetAllChecked( false );

                // Keep a draft when the user ticks Amend while composing a message.
                if( fromHistory || draft.IsEmpty() )
                {
                    SetCommitMessage( info->message );

                    if( m_messageChangedHandler )
                        m_messageChangedHandler();
                }

                updateMessageVisibility( m_checklist->IsShown() );
                Layout();
                updateCommitButton();
                m_summary->SetFocus();
            },
            _( "Reading last commit..." ) );
}


struct GIT_COMMIT_PANE::COMMIT_REQUEST
{
    KIGIT::GIT_IDENTITY           identity;
    bool                          amend = false;
    bool                          newBranch = false;
    bool                          andPush = false;
    bool                          signOff = false;
    bool                          finishEditing = false;
    wxString                      displayedBranch;
    wxString                      branchName;
    wxString                      summary;
    wxString                      description;
    wxString                      lfsMessage;
    wxString                      amendRefusal;
    std::vector<wxString>         files;
    std::pair<wxString, wxString> head;

    /// Symbol libraries in the commit whose changes span more than one symbol, with those symbols
    std::vector<std::pair<wxString, std::vector<KICAD_DIFF::ITEM_CHANGE>>> sharedLibraries;

    /// Eeschema's library diff, when it can be loaded
    KIGIT::LIBRARY_DIFF diffSymbols;

    std::shared_ptr<DONE_NOTICE> notice;
};


// Every step holding the notice may be where a commit and push ends, so the last one to let go reports it
struct GIT_COMMIT_PANE::DONE_NOTICE
{
    explicit DONE_NOTICE( std::function<void()> aNotice ) :
            notice( std::move( aNotice ) )
    {
    }

    DONE_NOTICE( const DONE_NOTICE& ) = delete;
    DONE_NOTICE& operator=( const DONE_NOTICE& ) = delete;

    ~DONE_NOTICE()
    {
        if( notice )
            notice();
    }

    std::function<void()> notice;
};


void GIT_COMMIT_PANE::readCommitFacts( KIGIT_COMMON& aCommon, COMMIT_REQUEST& aRequest )
{
    if( aRequest.amend )
        aRequest.amendRefusal = amendRefusal( aCommon, aRequest.head );
    else
        aRequest.head = commitHead( aCommon.GetRepo() );

    aRequest.identity = KIGIT::ReadGitIdentity( aCommon );
    aRequest.lfsMessage = KIGIT::PROJECT_GIT_UTILS::LfsRefusal( &aCommon );

    for( const wxString& path : aRequest.files )
    {
        if( !path.EndsWith( wxS( "." ) + wxString( FILEEXT::KiCadSymbolLibFileExtension ) ) )
            continue;

        std::vector<KICAD_DIFF::ITEM_CHANGE> changes =
                KIGIT::ChangedSymbolsInWorkdir( aCommon.GetRepo(), path.utf8_string(), aRequest.diffSymbols );

        if( changes.size() > 1 )
            aRequest.sharedLibraries.emplace_back( path, std::move( changes ) );
    }
}


void GIT_COMMIT_PANE::doCommit( bool aAndPush )
{
    syncListener();

    if( !m_hasRepo )
        return;

    if( m_actionPending || m_transfer.IsBusy() || othersBusy() )
    {
        KIGIT::ShowBusyMessage( this );
        return;
    }

    std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();

    if( !common->GetRepo() )
        return;

    const bool amend = m_amendCheckbox->IsChecked();
    const bool newBranch = !amend && m_newBranchCheckbox->IsChecked();
    wxString   branchName = m_newBranchName->GetValue();
    branchName.Trim( true ).Trim( false );

    if( newBranch )
    {
        if( wxString nameError = KIGIT::BranchNameError( branchName ); !nameError.IsEmpty() )
        {
            DisplayErrorMessage( this, nameError );
            m_newBranchName->SetFocus();
            return;
        }
    }

    std::vector<wxString> files = m_checklist->GetCheckedPaths();
    const bool            anyChecked = !files.empty();

    if( !confirmSharedEditing( files ) )
        return;

    if( anyChecked && files.empty() && !amend )
        return;

    // Unsaved editor changes can be saved for review. With only local commits waiting,
    // the button reads "Push".
    if( files.empty() && !amend && !DocumentEditorsDirty( m_frame->Kiway() ) )
    {
        if( !aAndPush || !m_hasUnpushedCommits )
            return;

        m_credentialPrompts = 0;
        submitPush( common );
        return;
    }

    auto request = std::make_shared<COMMIT_REQUEST>();
    request->amend = amend;
    request->head = m_amendHead;
    request->newBranch = newBranch;
    request->andPush = aAndPush;
    request->signOff = m_signOffCheckbox->IsChecked();
    request->finishEditing = m_finishEditing->IsShown() && m_finishEditing->IsChecked();
    request->branchName = branchName;
    request->displayedBranch = m_currentBranch;
    request->summary = m_summary->GetValue();
    request->description = m_description->GetValue();
    request->files = std::move( files );

    // A file format upgrade rewrites every symbol, which only a parse can tell from an edit
    request->diffSymbols =
            GetKifaceService<KIFACE_DIFF_SYMBOL_LIBRARY_TEXT_SERVICE>( m_frame->Kiway().KiFACE( KIWAY::FACE_SCH ) );

    runActionQuery(
            common,
            [request]( KIGIT_COMMON& aCommon )
            {
                readCommitFacts( aCommon, *request );
            },
            [this, common, request]()
            {
                saveForCommit( common, request );
            },
            _( "Checking changes..." ) );
}


bool GIT_COMMIT_PANE::confirmSharedEditing( std::vector<wxString>& aFiles )
{
    std::vector<wxString> contested;
    std::vector<wxString> unread;
    bool                  iHoldOne = false;

    for( const wxString& path : aFiles )
    {
        if( m_editedByOthers.count( path ) )
            contested.push_back( path );
        else if( m_claimsUnread.count( path ) )
            unread.push_back( path );

        iHoldOne |= m_editedByMe.count( path ) > 0;
    }

    // Editing marks are advisory, so a teammate's mark only warns, once per commit
    if( contested.empty() && unread.empty() )
        return true;

    MDW_LOCK_INFO unknown;
    unknown.known = false;

    wxString message;

    if( !contested.empty() )
    {
        message = MdwClaimCommitWarning( m_editedByOthers[contested.front()],
                                         wxFileName( contested.front() ).GetFullName(), iHoldOne, contested.size() );
    }

    if( !unread.empty() )
    {
        message << ( message.IsEmpty() ? wxString() : wxString( wxS( "\n\n" ) ) )
                << MdwClaimCommitWarning( unknown, wxFileName( unread.front() ).GetFullName(), iHoldOne,
                                          unread.size() );
    }

    std::vector<wxString> warned = contested;
    warned.insert( warned.end(), unread.begin(), unread.end() );

    wxRichMessageDialog dlg( this, message, _( "Shared Editing" ), wxYES_NO | wxCANCEL | wxICON_WARNING );
    dlg.SetYesNoCancelLabels( _( "Commit &Anyway" ), _( "&Remove from Commit" ), _( "Cancel" ) );

    int answer = dlg.ShowModal();

    if( answer == wxID_CANCEL )
        return false;

    if( answer == wxID_NO )
    {
        std::erase_if( aFiles,
                       [&warned]( const wxString& aPath )
                       {
                           return std::find( warned.begin(), warned.end(), aPath ) != warned.end();
                       } );
    }

    return true;
}


void GIT_COMMIT_PANE::CommitAllAndPush( const wxString& aMessage, std::function<void()> aOnDone )
{
    auto notice = std::make_shared<DONE_NOTICE>( std::move( aOnDone ) );

    syncListener();

    std::shared_ptr<KIGIT_COMMON> common = m_frame->Prj().GetGitCommon();

    if( !m_hasRepo || !common || !common->GetRepo() )
        return;

    if( m_actionPending || m_transfer.IsBusy() || othersBusy() )
    {
        KIGIT::ShowBusyMessage( this );
        return;
    }

    auto request = std::make_shared<COMMIT_REQUEST>();
    request->andPush = true;
    request->displayedBranch = m_currentBranch;
    request->summary = aMessage;
    request->diffSymbols =
            GetKifaceService<KIFACE_DIFF_SYMBOL_LIBRARY_TEXT_SERVICE>( m_frame->Kiway().KiFACE( KIWAY::FACE_SCH ) );

    const wxString projectPath = m_frame->Prj().GetProjectPath();

    runActionQuery(
            common,
            [request, projectPath]( KIGIT_COMMON& aCommon )
            {
                for( const FILE_CHECKLIST_ENTRY& entry : BuildGitChangeEntries( aCommon, projectPath, false ) )
                    request->files.push_back( entry.path );

                readCommitFacts( aCommon, *request );
            },
            [this, common, request, notice]()
            {
                // The worker may still hold the request it filled, and must never be the one to report
                auto noticed = std::make_shared<COMMIT_REQUEST>( *request );
                noticed->notice = notice;

                if( !confirmSharedEditing( noticed->files ) )
                    return;

                if( noticed->files.empty() )
                {
                    m_credentialPrompts = 0;
                    m_pushNotice = notice;
                    submitPush( common );
                    return;
                }

                saveForCommit( common, noticed );
            },
            _( "Checking changes..." ) );
}


void GIT_COMMIT_PANE::saveForCommit( std::shared_ptr<KIGIT_COMMON> aCommon, std::shared_ptr<COMMIT_REQUEST> aRequest )
{
    if( !aRequest->amendRefusal.IsEmpty() )
    {
        DisplayInfoMessage( this, aRequest->amendRefusal );
        aCommon->NotifyRefreshListeners();
        return;
    }

    if( !aRequest->displayedBranch.IsEmpty()
        && aRequest->head.first != wxS( "refs/heads/" ) + aRequest->displayedBranch )
    {
        DisplayInfoMessage( this, _( "The branch changed while preparing the commit. "
                                     "Review the changes and commit again." ) );
        aCommon->NotifyRefreshListeners();
        return;
    }

    if( !aRequest->lfsMessage.IsEmpty() )
    {
        DisplayErrorMessage( this, aRequest->lfsMessage );
        return;
    }

    bool saved = false;

    if( !PrepareEditorsForGitOperation( m_frame, GIT_EDITOR_PREP::COMMIT, &saved ) )
        return;

    if( aCommon != m_frame->Prj().GetGitCommon() || aCommon->IsShuttingDown() )
        return;

    if( saved )
    {
        // Saving can change which files belong in the commit. Show them before committing.
        aCommon->NotifyRefreshListeners();
        return;
    }

    // A symbol library is committed whole, so a file carrying several symbols' changes names them first
    if( !aRequest->sharedLibraries.empty() )
    {
        wxArrayString lines;

        for( const auto& [path, changes] : aRequest->sharedLibraries )
        {
            lines.Add( wxString::Format( _( "Committing %s includes %s." ), wxFileName( path ).GetFullName(),
                                         KIGIT::MemberList( changes ) ) );
        }

        KIDIALOG dlg( this, wxJoin( lines, '\n', '\0' ), _( "Library Symbols" ),
                      wxOK | wxCANCEL | wxICON_INFORMATION );
        dlg.SetOKCancelLabels( _( "Commit Whole File" ), _( "Cancel" ) );

        if( dlg.ShowModal() != wxID_OK )
            return;
    }

    finishCommit( aCommon, *aRequest );
}


void GIT_COMMIT_PANE::finishCommit( std::shared_ptr<KIGIT_COMMON> common, const COMMIT_REQUEST& aRequest )
{
    const std::vector<wxString>& files = aRequest.files;
    const bool                   amend = aRequest.amend;
    const bool                   newBranch = aRequest.newBranch;
    const wxString&              branchName = aRequest.branchName;

    // Entered on the strength of unsaved editor changes alone, but the user declined the save,
    // so nothing reached the working tree and there is nothing to commit.
    if( files.empty() && !amend )
    {
        setBusy( false, _( "Nothing was saved, so there is nothing to commit." ) );
        return;
    }

    // A fresh machine has no git identity yet, and the commit cannot be recorded without one.
    if( !KIGIT::EnsureGitIdentity( this, m_frame, common, aRequest.identity ) )
        return;

    if( common != m_frame->Prj().GetGitCommon() || common->IsShuttingDown() )
        return;

    CommitResult        result = CommitResult::Error;
    KIGIT_ERROR_MESSAGE error;
    wxString            branchError;
    wxString            branchDetail;
    wxString            previousBranch;

    {
        // Keep the lock through branch creation and the commit. Closing the identity prompt wakes a
        // status read, so a bare try loses to it
        KIGIT::ACTION_LOCK lock = KIGIT::WaitForActionLock( *common, this );

        if( !lock.owns_lock() )
            return;

        if( aRequest.head != commitHead( common->GetRepo() ) )
        {
            lock.unlock();
            DisplayInfoMessage( this, _( "The branch or its last commit changed while preparing the commit. "
                                         "Review the changes and commit again." ) );
            common->NotifyRefreshListeners();
            return;
        }

        if( amend )
        {
            wxString refusal = amendRefusal( *common, aRequest.head );

            if( !refusal.IsEmpty() )
            {
                lock.unlock();
                DisplayInfoMessage( this, refusal );
                common->NotifyRefreshListeners();
                return;
            }
        }

        GIT_CONFIG_HANDLER configHandler( common.get() );
        GitUserConfig      userConfig = configHandler.GetUserConfig();
        wxString           signOff;

        if( aRequest.signOff )
            signOff = wxString::Format( wxS( "%s <%s>" ), userConfig.authorName, userConfig.authorEmail );

        wxString message = KIGIT::ComposeCommitMessage( aRequest.summary, aRequest.description, signOff );

        // The new branch starts at HEAD, so switching to it leaves the working tree as it is.
        if( newBranch )
            previousBranch = common->GetCurrentBranchName();

        if( !newBranch || moveToNewBranch( *common, branchName, branchError, branchDetail ) )
        {
            GIT_COMMIT_HANDLER commitHandler( common->GetRepo() );
            commitHandler.SetSkipUnchanged( true );

            if( amend )
                result = commitHandler.PerformAmend( files, message, userConfig.authorName, userConfig.authorEmail );
            else
                result = commitHandler.PerformCommit( files, message, userConfig.authorName, userConfig.authorEmail );

            error = commitHandler.PopError();

            bool committed = result == CommitResult::Success || result == CommitResult::SuccessIndexStale;

            // A failed commit must not leave the project on an empty new branch.
            if( newBranch && !committed )
                dropNewBranch( *common, branchName, previousBranch );
        }
    }

    if( !branchError.IsEmpty() )
    {
        DisplayErrorMessage( this, branchError, branchDetail );
        return;
    }

    // The commit exists on this path, so saying it failed would invite a second one.
    if( result == CommitResult::SuccessIndexStale )
    {
        DisplayInfoMessage( this, error.summary, error.details );
    }
    else if( result == CommitResult::Unchanged )
    {
        common->NotifyRefreshListeners();

        // Earlier unpushed commits still go out
        if( aRequest.andPush )
        {
            m_credentialPrompts = 0;
            m_pushNotice = aRequest.notice;
            submitPush( common );
        }
        else
        {
            setBusy( false, _( "Nothing to commit." ) );
        }

        return;
    }
    else if( result != CommitResult::Success )
    {
        DisplayErrorMessage( this, error.summary.IsEmpty() ? _( "Could not create the commit." ) : error.summary,
                             error.details );
        return;
    }

    // The other commit pane can still edit the shared message while this one is preparing.
    if( m_summary->GetValue() == aRequest.summary && m_description->GetValue() == aRequest.description )
    {
        m_summary->Clear();
        setDescription( wxEmptyString );
    }

    // A release's commit used none of the form, so the user's pending choices stay
    if( !aRequest.notice )
    {
        m_amendCheckbox->SetValue( false );
        m_amendHead = {};
        m_newBranchCheckbox->SetValue( false );
        m_newBranchName->Clear();
        m_finishEditing->SetValue( false );
    }

    // Kept until a push publishes them, which may be a separate Push later
    if( aRequest.finishEditing )
    {
        for( const wxString& path : files )
        {
            if( m_editedByMe.count( path ) )
                m_finishPending.insert( path );
        }
    }

    common->NotifyRefreshListeners();

    if( aRequest.andPush )
    {
        m_credentialPrompts = 0;
        m_pushNotice = aRequest.notice;
        submitPush( common );
    }
    else
        setBusy( false, m_finishPending.empty() ? _( "Committed." ) : _( "Committed locally." ) );
}


void GIT_COMMIT_PANE::runActionQuery( std::shared_ptr<KIGIT_COMMON> aCommon, std::function<void( KIGIT_COMMON& )> aWork,
                                      std::function<void()> aDone, const wxString& aStatus )
{
    if( m_actionPending || m_transfer.IsBusy() || othersBusy() )
    {
        // A finished transfer's follow-up must still end its hold and hand the controls over
        if( !m_actionPending && !m_transfer.IsBusy() )
            setBusy( false, wxEmptyString );

        KIGIT::ShowBusyMessage( this );
        return;
    }

    m_actionPending = true;
    setBusy( true, aStatus );
    auto read = std::make_shared<bool>( false );

    m_actionQuery.Run(
            aCommon,
            [read, work = std::move( aWork )]( KIGIT_COMMON& aSession )
            {
                work( aSession );
                *read = true;
            },
            [this, aCommon, read, done = std::move( aDone )]()
            {
                m_actionPending = false;

                // Hands the controls to another window's transfer that started meanwhile
                setBusy( false, wxEmptyString );

                if( othersBusy() )
                {
                    KIGIT::ShowBusyMessage( this );
                    return;
                }

                if( *read && aCommon == m_frame->Prj().GetGitCommon() && !aCommon->IsShuttingDown()
                    && aCommon->GetRepo() && Pgm().GetCommonSettings()->m_Git.enableGit )
                {
                    done();
                }
            } );
}


GIT_TRANSFER_BUSY& GIT_COMMIT_PANE::transfers() const
{
    // The project keeps its sessions alive, so the reference outlives the temporary
    return m_frame->Prj().GetGitCommon()->Transfers();
}


bool GIT_COMMIT_PANE::othersBusy() const
{
    return transfers().IsBusy( m_ownHold );
}


wxString GIT_COMMIT_PANE::othersStatus() const
{
    return transfers().Status( m_ownHold );
}


bool GIT_COMMIT_PANE::othersCanCancel() const
{
    return transfers().CanCancel( m_ownHold );
}


void GIT_COMMIT_PANE::OnGitTransfersChanged()
{
    // This pane's own transfer keeps the controls, and only the status line follows the others
    if( m_transfer.IsBusy() )
    {
        m_frame->SetStatusText( othersBusy() ? othersStatus() : m_transferStatus );
        return;
    }

    if( othersBusy() )
    {
        m_showingOthers = true;
        setBusy( true, othersStatus() );
        m_pullButton->Enable( othersCanCancel() );
        return;
    }

    // A pending action of this pane's own keeps the controls and its Cancel
    if( std::exchange( m_showingOthers, false ) )
        setBusy( m_actionPending, wxEmptyString );
}


void GIT_COMMIT_PANE::ShowTransferProgress( const wxString& aText )
{
    m_frame->SetStatusText( aText );
}


void GIT_COMMIT_PANE::setBusy( bool aBusy, const wxString& aStatus )
{
    if( !aBusy )
        m_ownHold.Release();

    // Another window's transfer keeps the pane busy until its owner ends it, and its status replaces
    // whatever this pane's own work showed
    if( !aBusy && othersBusy() )
    {
        m_showingOthers = true;
        setBusy( true, othersStatus() );
        m_pullButton->Enable( othersCanCancel() );
        return;
    }

    m_checklist->Enable( !aBusy );
    m_commitButton->Enable( !aBusy );
    m_amendCheckbox->Enable( !aBusy );
    m_undoCommitButton->Enable( !aBusy && m_canAmend );
    m_signOffCheckbox->Enable( !aBusy );
    m_finishEditing->Enable( !aBusy );
    m_newBranchCheckbox->Enable( !aBusy );
    m_newBranchName->Enable( !aBusy && m_newBranchCheckbox->IsChecked() );
    m_recentMessages->Enable( !aBusy );
    m_summary->Enable( !aBusy );
    m_description->Enable( !aBusy );
    m_frame->SetStatusText( aStatus );

    // The frame status bar is overwritten within seconds by the editors, so an outcome shown
    // with the empty label also goes to the panel's own label, where it stays.
    if( !aBusy && !aStatus.IsEmpty() && m_emptyLabel->IsShown() && !m_headDetached && !m_operationInProgress )
        setStatusText( aStatus );

    if( m_busyChangedHandler )
        m_busyChangedHandler( aBusy );

    // While a transfer runs, the network button turns into its cancel control.
    if( aBusy )
    {
        m_pullButton->SetLabel( _( "Cancel" ) );
        m_pullButton->Enable( true );
    }
    else
    {
        m_pullButton->SetLabel( _( "Get Changes" ) );
        updateCommitButton();
    }
}


bool GIT_COMMIT_PANE::deferForSecret( const std::shared_ptr<KIGIT_COMMON>& aCommon, const wxString& aStatus,
                                      std::function<void()> aStart )
{
    if( aCommon->SecretRead() )
        return false;

    // Busy and cancellable through the read, as the transfer it stands for would be
    unsigned request = ++m_keyringRequest;
    m_keyringWait = true;
    m_actionPending = true;
    setBusy( true, aStatus );
    m_ownHold.Begin( aCommon, aStatus,
                     [this]()
                     {
                         abandonKeyringWait();
                     } );

    bool deferred = KIGIT_COMMON::DeferForSecret( aCommon, m_transfer.Alive(),
                                                  [this, aCommon, request, start = std::move( aStart )]()
                                                  {
                                                      if( request != m_keyringRequest || !m_keyringWait )
                                                          return;

                                                      m_keyringWait = false;
                                                      m_actionPending = false;

                                                      if( aCommon != m_frame->Prj().GetGitCommon()
                                                          || aCommon->IsShuttingDown() )
                                                      {
                                                          setBusy( false, wxEmptyString );
                                                          return;
                                                      }

                                                      start();
                                                  } );

    if( !deferred && request == m_keyringRequest )
    {
        m_keyringWait = false;
        m_actionPending = false;
    }

    return deferred;
}


bool GIT_COMMIT_PANE::dropKeyringWait()
{
    if( !std::exchange( m_keyringWait, false ) )
        return false;

    // The read still finishes, and its answer is kept, but nothing starts from it
    ++m_keyringRequest;
    return true;
}


void GIT_COMMIT_PANE::abandonKeyringWait()
{
    if( !dropKeyringWait() )
        return;

    m_actionPending = false;
    setBusy( false, _( "Cancelled." ) );
}


void GIT_COMMIT_PANE::submitPush( std::shared_ptr<KIGIT_COMMON> aCommon, bool aRetriedAfterTrust )
{
    struct TARGET
    {
        bool     hasRemote = false;
        wxString branch;
        wxString head;
    };

    auto                         target = std::make_shared<TARGET>();
    std::shared_ptr<DONE_NOTICE> notice = std::exchange( m_pushNotice, nullptr );

    runActionQuery(
            aCommon,
            [target]( KIGIT_COMMON& aSession )
            {
                target->hasRemote = aSession.HasPushAndPullRemote();
                target->branch = aSession.GetCurrentBranchName();
                target->head = aSession.GetHeadCommitId();
            },
            [this, aCommon, target, aRetriedAfterTrust, notice]()
            {
                if( !target->hasRemote )
                {
                    setBusy( false, _( "Committed. No remote is configured to push to." ) );
                    aCommon->NotifyRefreshListeners();
                    return;
                }

                m_pushNotice = notice;
                startPush( aCommon, target->branch, target->head, aRetriedAfterTrust );
            },
            _( "Checking remote..." ) );
}


void GIT_COMMIT_PANE::startPush( std::shared_ptr<KIGIT_COMMON> aCommon, const wxString& aBranch, const wxString& aHead,
                                 bool aRetriedAfterTrust )
{
    std::shared_ptr<DONE_NOTICE> notice = std::exchange( m_pushNotice, nullptr );

    // Read the keyring here, where an unlock prompt can show, then come back
    if( deferForSecret( aCommon, _( "Pushing..." ),
                        [this, aCommon, aBranch, aHead, aRetriedAfterTrust, notice]()
                        {
                            m_pushNotice = notice;
                            startPush( aCommon, aBranch, aHead, aRetriedAfterTrust );
                        } ) )
    {
        return;
    }

    m_transferStatus = _( "Pushing..." );
    setBusy( true, m_transferStatus );
    m_ownHold.Begin( aCommon, m_transferStatus,
                     [this]()
                     {
                         m_transfer.Cancel();
                     } );

    // Carried rather than captured by reference, because Start returns before the work runs.
    struct OUTCOME
    {
        PushResult result = PushResult::Error;
        wxString   error;
        wxString   details;
        bool       authFailure = false;
        bool       cancelled = false;

        std::optional<KIGIT::HOST_KEY_FAILURE> hostKey;
    };

    auto outcome = std::make_shared<OUTCOME>();

    bool started = m_transfer.Start(
            "git push",
            [aCommon, outcome, aBranch, aHead, alive = m_transfer.Alive(),
             pane = this]( const KIGIT_COMMON::CANCEL_TOKEN& aToken )
            {
                GIT_PUSH_HANDLER handler( aCommon.get() );
                handler.SetProgressReporter( std::make_unique<KIGIT_STATUS_REPORTER>(
                        alive,
                        [pane]( const wxString& aText )
                        {
                            pane->ShowTransferProgress( aText );
                        } ) );
                handler.SetWaitForActionLock( true );
                handler.SetExpectedTarget( aBranch, aHead );
                handler.SetCancelToken( aToken );
                outcome->result = handler.PerformPush();
                KIGIT_ERROR_MESSAGE error = handler.PopError();
                outcome->error = error.summary;
                outcome->details = error.details;
                outcome->authFailure = handler.WasAuthFailure();
                outcome->hostKey = handler.GetHostKeyFailure();

                // This operation's own token, so a cancel aimed at something else is not
                // reported here and this one's is not left behind for the next operation.
                outcome->cancelled = handler.IsThisOperationCancelled();

                // The other surfaces need this even when the pane that started it has gone.
                if( outcome->result == PushResult::Success )
                {
                    KIGIT::CallOnUi(
                            [aCommon]()
                            {
                                aCommon->NotifyRefreshListeners();
                            } );
                }
            },
            [this, aCommon, outcome, aRetriedAfterTrust, notice]()
            {
                m_pushNotice = notice;
                onPushDone( aCommon, static_cast<int>( outcome->result ), outcome->error, outcome->details,
                            outcome->authFailure, outcome->hostKey, aRetriedAfterTrust, outcome->cancelled );
            } );

    if( !started )
        setBusy( false, _( "Could not start the push." ) );
}


void GIT_COMMIT_PANE::onPushDone( std::shared_ptr<KIGIT_COMMON> aCommon, int aResult, const wxString& aError,
                                  const wxString& aDetails, bool aAuthFailure,
                                  const std::optional<KIGIT::HOST_KEY_FAILURE>& aHostKey, bool aRetriedAfterTrust,
                                  bool aCancelled )
{
    PushResult                   result = static_cast<PushResult>( aResult );
    std::shared_ptr<DONE_NOTICE> notice = std::exchange( m_pushNotice, nullptr );

    if( result == PushResult::Success )
    {
        m_credentialPrompts = 0;

        setBusy( false, _( "Pushed to remote." ) );
        KIGIT::ClearSyncWarnings( aCommon.get() );

        // The completion's refresh may already have read the tree, so this one is the one that counts
        if( !m_finishPending.empty() )
        {
            m_finishOnRefresh = true;
            RefreshFileList();
        }

        return;
    }

    if( result == PushResult::Busy )
    {
        setBusy( false, wxEmptyString );
        KIGIT::ShowBusyMessage( this );
        return;
    }

    KIGIT::TRANSFER_FAILURE failure;
    failure.cancelled = aCancelled;
    failure.authFailure = aAuthFailure;
    failure.hostKey = aHostKey;
    failure.error = aError;

    switch( KIGIT::AnswerTransferFailure( this, m_transfer.Alive(), aCommon.get(), &m_frame->Prj(), failure,
                                          aRetriedAfterTrust, m_credentialPrompts ) )
    {
    case KIGIT::TRANSFER_RETRY::RETRY:
        m_pushNotice = notice;
        submitPush( aCommon, aRetriedAfterTrust );
        return;

    case KIGIT::TRANSFER_RETRY::RETRY_TRUSTED:
        m_pushNotice = notice;
        submitPush( aCommon, true );
        return;

    case KIGIT::TRANSFER_RETRY::CANCELLED: setBusy( false, _( "Cancelled." ) ); return;

    case KIGIT::TRANSFER_RETRY::HOST_DECLINED: setBusy( false, wxEmptyString ); return;

    case KIGIT::TRANSFER_RETRY::GONE: return;

    case KIGIT::TRANSFER_RETRY::REPORT: break;
    }

    // The remote moved on since the last sync. Offer to bring those changes in and push
    // again, rather than force over them.
    if( result == PushResult::NonFastForward )
    {
        // Edits still in an editor block getting their changes, and offering the click anyway would only fail
        // later. Uncommitted files are left to the pull, as a merge keeps unrelated ones and a rebase refuses
        auto     worktree = std::make_shared<GIT_WORKTREE_STATUS>();
        wxString projectPath = m_frame->Prj().GetProjectPath();

        runActionQuery(
                aCommon,
                [worktree, projectPath]( KIGIT_COMMON& aSession )
                {
                    *worktree = ReadGitWorktreeStatus( aSession, projectPath );
                },
                [this, aCommon, worktree, notice]()
                {
                    if( !ProjectSafeToRewrite( m_frame, this, *worktree, true ) )
                        return;

                    if( IsOK( this, _( "Someone else pushed changes first.\n\n"
                                       "Get their changes and push again?" ) )
                        && aCommon == m_frame->Prj().GetGitCommon() && !aCommon->IsShuttingDown()
                        && Pgm().GetCommonSettings()->m_Git.enableGit )
                    {
                        m_pushNotice = notice;
                        submitPull( aCommon, true );
                    }
                },
                _( "Checking working files..." ) );

        return;
    }

    setBusy( false, _( "Push failed." ) );
    DisplayErrorMessage( this,
                         aError.IsEmpty() ? KIGIT::UnexplainedFailure( KIGIT_OPERATION::PUSH, aCommon->GetRemote() )
                                          : aError,
                         aDetails );
}


// The worker owns the materialized conflict files until the UI finishes resolving them. A
// cancelled query drops the same object, so scratch files cannot outlive an abandoned flow.
struct GIT_COMMIT_PANE::MERGE_PREPARATION
{
    std::unique_ptr<GIT_DIFF_WORKSPACE> workspace;
    wxString                            headOid;
    wxString                            theirsOid;
    wxString                            error;
    std::vector<KIGIT_CONFLICT_SIDES>   conflicts;
    KIGIT::GIT_IDENTITY                 identity;
    bool                                rebaseConfigured = false;
    bool                                prepared = false;
};


void GIT_COMMIT_PANE::resolvePullConflicts( std::shared_ptr<KIGIT_COMMON> aCommon, bool aThenPush )
{
    auto                         preparation = std::make_shared<MERGE_PREPARATION>();
    std::shared_ptr<DONE_NOTICE> notice = std::exchange( m_pushNotice, nullptr );

    runActionQuery(
            aCommon,
            [preparation]( KIGIT_COMMON& aSession )
            {
                preparation->workspace = std::make_unique<GIT_DIFF_WORKSPACE>();

                if( !preparation->workspace->IsOk() )
                    return;

                preparation->rebaseConfigured = aSession.IsPullRebaseConfigured();
                preparation->identity = KIGIT::ReadGitIdentity( aSession );
                preparation->prepared = aSession.GetMergeConflicts(
                        preparation->workspace->Root() + wxFileName::GetPathSeparator() + wxS( "stages" ),
                        preparation->headOid, preparation->theirsOid, preparation->conflicts, preparation->error );
            },
            [this, aCommon, aThenPush, preparation, notice]()
            {
                m_pushNotice = notice;
                finishPullConflictPreparation( aCommon, aThenPush, preparation );
            },
            _( "Preparing the merge..." ) );
}


void GIT_COMMIT_PANE::finishPullConflictPreparation( std::shared_ptr<KIGIT_COMMON> aCommon, bool aThenPush,
                                                     std::shared_ptr<MERGE_PREPARATION> aPreparation )
{
    std::shared_ptr<DONE_NOTICE> notice = std::exchange( m_pushNotice, nullptr );

    if( !aPreparation->workspace || !aPreparation->workspace->IsOk() )
    {
        DisplayErrorMessage( this, _( "Could not create a temporary directory for the merge." ) );
        return;
    }

    if( !aPreparation->prepared )
    {
        DisplayErrorMessage( this, _( "Could not prepare the merge." ), aPreparation->error );
        return;
    }

    // Editors remain usable while the repository is read and while another editor's merge
    // tool is open. Refuse to reload over anything typed during either interval.
    auto canResolve = [this, aCommon]()
    {
        if( aCommon != m_frame->Prj().GetGitCommon() || aCommon->IsShuttingDown()
            || !Pgm().GetCommonSettings()->m_Git.enableGit )
        {
            return false;
        }

        if( EditorsDirty( m_frame->Kiway() ) )
        {
            DisplayInfoMessage( this, _( "The open editors have unsaved changes. Save or revert them before "
                                         "resolving the merge." ) );
            return false;
        }

        return true;
    };

    if( !canResolve() )
        return;

    // A conflicted rebase was already abandoned by the time it got here, and settling it from
    // this window can only produce a merge commit. Someone who asked for rebases is told that
    // before one is made.
    if( aPreparation->rebaseConfigured )
    {
        if( OKOrCancelDialog( this, _( "Get Changes" ),
                              _( "This project is set to rebase when getting changes, but a conflict can only be "
                                 "settled here by merging. Make a merge commit, or cancel and rebase from a git "
                                 "command line." ),
                              wxEmptyString, _( "Make Merge Commit" ) )
            != wxID_OK )
        {
            setBusy( false, _( "Getting changes was cancelled. Your files are unchanged." ) );
            return;
        }
    }

    if( !canResolve() )
        return;

    // The merge commit needs an identity whatever the user decides about the files, so it is
    // asked for before any merging. Cancelling it then costs no work.
    if( !KIGIT::EnsureGitIdentity( this, m_frame, aCommon, aPreparation->identity ) )
    {
        setBusy( false, _( "Getting changes was cancelled. Your files are unchanged." ) );
        return;
    }

    if( !canResolve() )
        return;

    GIT_DIFF_WORKSPACE&                      workspace = *aPreparation->workspace;
    const wxString&                          headOid = aPreparation->headOid;
    const wxString&                          theirsOid = aPreparation->theirsOid;
    const std::vector<KIGIT_CONFLICT_SIDES>& conflicts = aPreparation->conflicts;
    KIGIT_ERROR_MESSAGE                      error;

    std::vector<MERGE_CONFLICT> sides;

    for( const KIGIT_CONFLICT_SIDES& conflict : conflicts )
    {
        sides.push_back( { conflict.path, conflict.path, conflict.ancestorFile, conflict.oursFile, conflict.theirsFile,
                           conflict.hasAncestor, conflict.hasOurs, conflict.hasTheirs } );
    }

    MERGE_CONFLICT_TEXT text;
    text.onlyTheirs = _( "'%s' exists only on the remote (%zu of %zu).\n\n"
                         "How should it be resolved?" );
    text.deletedHere = _( "'%s' was deleted here but changed on the remote (%zu of %zu).\n\n"
                          "How should it be resolved?" );
    text.onlyOurs = _( "'%s' exists only here (%zu of %zu).\n\n"
                       "How should it be resolved?" );
    text.deletedThere = _( "'%s' was changed here but deleted on the remote (%zu of %zu).\n\n"
                           "How should it be resolved?" );
    text.changedBoth = _( "'%s' was changed both here and on the remote (%zu of %zu).\n\n"
                          "How should it be resolved?" );
    text.useTheirs = _( "Use the remote version" );
    text.deleteAsTheirs = _( "Delete it, as on the remote" );
    text.leaveOutAsTheirs = _( "Leave it out, as on the remote" );

    // The discarded version is still somebody's work, so it goes to the project's backups, and only once every
    // conflict is answered so a cancel changes nothing
    std::vector<MERGE_ANSWER>      answers;
    std::vector<MERGE_LOSING_COPY> losingCopies;

    switch( PromptMergeConflicts( this, m_frame->Kiway(), sides, text, workspace.Root(), answers, losingCopies,
                                  canResolve ) )
    {
    case MERGE_PROMPT_RESULT::RESOLVED: break;
    case MERGE_PROMPT_RESULT::STOPPED: return;
    case MERGE_PROMPT_RESULT::CANCELLED:
        setBusy( false, _( "Getting changes was cancelled. Your files are unchanged." ) );
        return;
    }

    std::vector<std::pair<wxString, wxString>> resolved;

    for( size_t ii = 0; ii < answers.size(); ++ii )
        resolved.emplace_back( conflicts[ii].path, answers[ii].file );

    if( !canResolve() )
        return;

    // Written before the merge is published, so a copy that cannot be made stops the merge
    // rather than losing the version it was meant to protect
    wxString backupDir;
    wxString failedCopy;

    // Undoing the copies keeps every later abort honest when it says the files are unchanged.
    auto discardSavedCopies = [&backupDir]()
    {
        if( !backupDir.IsEmpty() )
            wxFileName::Rmdir( backupDir, wxPATH_RMDIR_RECURSIVE );
    };

    if( !SaveLosingCopies( Pgm().GetSettingsManager().GetBackupRootForProject( &m_frame->Prj() ), losingCopies,
                           backupDir, failedCopy ) )
    {
        setBusy( false, _( "Getting changes was cancelled. Your files are unchanged." ) );
        DisplayErrorMessage( this, wxString::Format( _( "Could not save the version you are replacing "
                                                        "as '%s', so the merge was stopped." ),
                                                     failedCopy ) );
        return;
    }

    MergeCommitResult result = MergeCommitResult::FailedCleanly;

    // The lock was released while the user resolved, and the background fetch may hold it now.
    // Throwing the resolutions away would mean doing every file again, so let the user retry.
    while( true )
    {
        if( !canResolve() )
        {
            discardSavedCopies();
            return;
        }

        KIGIT::ACTION_LOCK lock;

        // Saving the copies into the project wakes a status read, so give it time to let go
        {
            wxBusyCursor busy;
            lock = aCommon->TryLockActionFor( KIGIT_COMMON::ACTION_LOCK_WAIT );
        }

        if( lock.owns_lock() )
        {
            result = aCommon->CreateMergedCommit( headOid, theirsOid, resolved, error );
            break;
        }

        if( !IsOK( this, _( "Another git operation is in progress. Try again?" ) ) )
        {
            discardSavedCopies();
            setBusy( false, _( "Getting changes was cancelled. Your files are unchanged." ) );
            return;
        }
    }

    if( result == MergeCommitResult::FailedCleanly )
    {
        // Nothing reached the files, so the copies that would have explained it go too.
        discardSavedCopies();
    }
    else
    {
        // Whatever was written has to reach the editors and panels, and a partial write leaves
        // the saved copies as the only way back to the old version.
        ReloadOpenEditors( m_frame->Kiway(), m_docsBeforePull );
        aCommon->NotifyRefreshListeners();
    }

    if( result != MergeCommitResult::Success )
    {
        DisplayErrorMessage( this, error.summary.IsEmpty() ? _( "Could not finish the merge." ) : error.summary,
                             error.details );
        return;
    }

    if( aThenPush )
    {
        m_pushNotice = notice;
        submitPush( aCommon );
    }
    else
    {
        setBusy( false, backupDir.IsEmpty() ? _( "Changes merged." )
                                            : wxString::Format( _( "Changes merged. The versions you did not "
                                                                   "keep are saved in '%s'." ),
                                                                backupDir ) );

        noticeTeamLibraries( m_frame );
    }
}


void GIT_COMMIT_PANE::submitPull( std::shared_ptr<KIGIT_COMMON> aCommon, bool aThenPush, bool aRetriedAfterTrust )
{
    std::shared_ptr<DONE_NOTICE> notice = std::exchange( m_pushNotice, nullptr );

    // Version control can be removed while a transfer runs, and leaving the busy state behind
    // would disable the panel for good.
    if( !aCommon->GetRepo() )
    {
        setBusy( false, wxEmptyString );
        return;
    }

    struct CHECK
    {
        KIGIT::GIT_IDENTITY identity;
        GIT_WORKTREE_STATUS worktree;
    };

    auto     result = std::make_shared<CHECK>();
    wxString projectPath = m_frame->Prj().GetProjectPath();

    runActionQuery(
            aCommon,
            [result, projectPath]( KIGIT_COMMON& aSession )
            {
                result->identity = KIGIT::ReadGitIdentity( aSession );
                result->worktree = ReadGitWorktreeStatus( aSession, projectPath );
            },
            [this, aCommon, aThenPush, aRetriedAfterTrust, result, notice]()
            {
                // The backend decides, refusing a fast-forward only over files it changes
                if( !ProjectSafeToRewrite( m_frame, this, result->worktree, true ) )
                    return;

                // A non-fast-forward pull creates a commit, so obtain its identity before
                // the worker can change files. The repository check was in the query above.
                if( !KIGIT::EnsureGitIdentity( this, m_frame, aCommon, result->identity ) )
                    return;

                if( aCommon != m_frame->Prj().GetGitCommon() || aCommon->IsShuttingDown() )
                    return;

                // The identity prompt can allow new editor changes while it is open.
                if( !ProjectSafeToRewrite( m_frame, this, result->worktree, true ) )
                    return;

                m_pushNotice = notice;
                startPull( aCommon, aThenPush, aRetriedAfterTrust );
            },
            _( "Checking changes..." ) );
}


void GIT_COMMIT_PANE::startPull( std::shared_ptr<KIGIT_COMMON> aCommon, bool aThenPush, bool aRetriedAfterTrust )
{
    std::shared_ptr<DONE_NOTICE> notice = std::exchange( m_pushNotice, nullptr );

    // Read the keyring here, where an unlock prompt can show, then come back
    if( deferForSecret( aCommon, _( "Getting changes..." ),
                        [this, aCommon, aThenPush, aRetriedAfterTrust, notice]()
                        {
                            m_pushNotice = notice;
                            startPull( aCommon, aThenPush, aRetriedAfterTrust );
                        } ) )
    {
        return;
    }

    m_transferStatus = _( "Getting changes..." );
    setBusy( true, m_transferStatus );
    m_ownHold.Begin( aCommon, m_transferStatus,
                     [this]()
                     {
                         m_transfer.Cancel();
                     } );

    // Record what the open documents look like on disk now, so only the ones the merge actually
    // rewrites are reloaded afterwards.
    m_docsBeforePull = CaptureOpenEditorDocs( m_frame->Kiway() );

    EDITOR_SNAPSHOT docsBefore = m_docsBeforePull;

    // The KIWAY outlives this pane, so the editors are still reached when the pane has gone.
    KIWAY* kiway = &m_frame->Kiway();

    // Carried rather than captured by reference, because Start returns before the work runs.
    struct OUTCOME
    {
        PullResult result = PullResult::Error;
        wxString   error;
        wxString   details;
        bool       authFailure = false;
        bool       cancelled = false;

        std::optional<KIGIT::HOST_KEY_FAILURE> hostKey;
    };

    auto outcome = std::make_shared<OUTCOME>();

    bool started = m_transfer.Start(
            "git pull",
            [aCommon, docsBefore, kiway, outcome, alive = m_transfer.Alive(),
             pane = this]( const KIGIT_COMMON::CANCEL_TOKEN& aToken )
            {
                GIT_PULL_HANDLER handler( aCommon.get() );
                handler.SetProgressReporter( std::make_unique<KIGIT_STATUS_REPORTER>(
                        alive,
                        [pane]( const wxString& aText )
                        {
                            pane->ShowTransferProgress( aText );
                        } ) );
                handler.SetWaitForActionLock( true );
                handler.SetCancelToken( aToken );
                outcome->result = handler.PerformPull();
                KIGIT_ERROR_MESSAGE error = handler.PopError();
                outcome->error = error.summary;
                outcome->details = error.details;
                outcome->authFailure = handler.WasAuthFailure();
                outcome->hostKey = handler.GetHostKeyFailure();

                // This operation's own token, so a cancel aimed at something else is not
                // reported here and this one's is not left behind for the next operation.
                outcome->cancelled = handler.IsThisOperationCancelled();

                PullResult result = outcome->result;

                KIGIT::CallOnUi(
                        [aCommon, docsBefore, result, kiway]()
                        {
                            // A merge that failed partway can still have written files, so the
                            // editors are brought up to date whatever the outcome. Nothing
                            // reloads when nothing changed on disk.
                            ReloadOpenEditors( *kiway, docsBefore );

                            if( result == PullResult::Success || result == PullResult::FastForward )
                                aCommon->NotifyRefreshListeners();
                        } );
            },
            [this, aCommon, aThenPush, aRetriedAfterTrust, outcome, notice]()
            {
                m_pushNotice = notice;
                onPullDone( aCommon, static_cast<int>( outcome->result ), outcome->error, outcome->details,
                            outcome->authFailure, outcome->hostKey, aRetriedAfterTrust, aThenPush, outcome->cancelled );
            } );

    if( !started )
        setBusy( false, _( "Could not start getting changes." ) );
}


void GIT_COMMIT_PANE::onPullDone( std::shared_ptr<KIGIT_COMMON> aCommon, int aResult, const wxString& aError,
                                  const wxString& aDetails, bool aAuthFailure,
                                  const std::optional<KIGIT::HOST_KEY_FAILURE>& aHostKey, bool aRetriedAfterTrust,
                                  bool aThenPush, bool aCancelled )
{
    PullResult                   result = static_cast<PullResult>( aResult );
    std::shared_ptr<DONE_NOTICE> notice = std::exchange( m_pushNotice, nullptr );

    if( result == PullResult::Success || result == PullResult::FastForward || result == PullResult::UpToDate )
    {
        m_credentialPrompts = 0;
        KIGIT::ClearSyncWarnings( aCommon.get() );

        // The editor reloads and the panel refresh already ran in the completion, before the
        // window check, so they happen even when the initiating window is gone.
        if( result == PullResult::UpToDate )
            aCommon->NotifyRefreshListeners();

        // Pushing afterwards belongs only to the push-was-rejected recovery. A plain Get
        // Changes must not publish local commits the user chose to keep local.
        if( aThenPush )
        {
            m_pushNotice = notice;
            submitPush( aCommon );
        }
        else
        {
            setBusy( false, result == PullResult::UpToDate ? _( "Already up to date." ) : _( "Changes received." ) );
            noticeTeamLibraries( m_frame );
        }

        return;
    }

    KIGIT::TRANSFER_FAILURE failure;
    failure.cancelled = aCancelled;
    failure.authFailure = aAuthFailure;
    failure.hostKey = aHostKey;
    failure.error = aError;

    // A rejected login is not a merge problem, so offer the credentials prompt and retry,
    // matching the push path.
    switch( KIGIT::AnswerTransferFailure( this, m_transfer.Alive(), aCommon.get(), &m_frame->Prj(), failure,
                                          aRetriedAfterTrust, m_credentialPrompts ) )
    {
    case KIGIT::TRANSFER_RETRY::RETRY:
        m_pushNotice = notice;
        submitPull( aCommon, aThenPush, aRetriedAfterTrust );
        return;

    case KIGIT::TRANSFER_RETRY::RETRY_TRUSTED:
        m_pushNotice = notice;
        submitPull( aCommon, aThenPush, true );
        return;

    case KIGIT::TRANSFER_RETRY::CANCELLED: setBusy( false, _( "Cancelled." ) ); return;

    case KIGIT::TRANSFER_RETRY::HOST_DECLINED: setBusy( false, wxEmptyString ); return;

    case KIGIT::TRANSFER_RETRY::GONE: return;

    case KIGIT::TRANSFER_RETRY::REPORT: break;
    }

    // Conflicting changes are resolved file by file, with the visual merge for design files.
    // The failed merge already restored the pre-pull state, so cancelling costs nothing.
    if( result == PullResult::Conflict )
    {
        m_pushNotice = notice;
        resolvePullConflicts( aCommon, aThenPush );
        return;
    }

    // An uncommitted change is in the way of the incoming files, or an untracked file collides
    // with an incoming one. This is the panel's own job to fix, not the command line's
    if( result == PullResult::DirtyWorkdir )
    {
        setBusy( false, _( "Commit your changes first." ) );
        aCommon->NotifyRefreshListeners();

        // The backend names the files when it can, which the generic text cannot.
        if( !aError.IsEmpty() )
        {
            DisplayInfoMessage( this, aError );
        }
        else
        {
            DisplayInfoMessage( this, _( "There are changes that are not committed yet, and getting changes "
                                         "would run over them. Commit them first, then get changes again. To "
                                         "set them aside instead, use Stash Changes in the Advanced Git "
                                         "window." ) );
        }

        return;
    }

    // The failure may or may not have touched the working tree, so refresh the panels and
    // report the backend's actual error rather than guessing at a cause.
    setBusy( false, _( "Could not get changes." ) );
    aCommon->NotifyRefreshListeners();
    DisplayErrorMessage( this,
                         aError.IsEmpty() ? KIGIT::UnexplainedFailure( KIGIT_OPERATION::FETCH, aCommon->GetRemote() )
                                          : aError,
                         aDetails );
}
