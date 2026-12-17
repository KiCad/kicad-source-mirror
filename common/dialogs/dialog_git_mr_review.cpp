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
 * along with this program; if not, you may find one here:
 * http://www.gnu.org/licenses/gpl-3.0.html
 * or you may search the http://www.gnu.org website for the version 3 license,
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include "dialog_git_mr_review.h"

#include <git/kicad_git_common.h>
#include <git/kicad_git_memory.h>
#include <git/project_git_utils.h>
#include <dialogs/git/git_status_entries.h>
#include <dialogs/git/git_ui_utils.h>
#include <diff_merge/merge_dispatch.h>
#include <kiway.h>
#include <reporter.h>

#include <git2.h>
#include <mutex>
#include <wx/file.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/stdpaths.h>
#include <wx/time.h>
#include <wx/utils.h>


namespace
{

/// Most commits offered per ref. Anything older is typed or pasted in by hand.
constexpr size_t COMMIT_LIST_LIMIT = 200;


wxString refNames( const KIGIT_COMMIT_INFO& aCommit )
{
    wxString names;

    for( const wxString& ref : aCommit.refs )
    {
        if( !names.IsEmpty() )
            names << wxS( ", " );

        names << ref;
    }

    return names;
}


/// Text of one row in a commit list.
wxString commitLabel( const KIGIT_COMMIT_INFO& aCommit )
{
    // No date: the list is already in git's order, newest first.
    wxString label = aCommit.hash;

    if( wxString names = refNames( aCommit ); !names.IsEmpty() )
        label << wxString::Format( wxS( "  [%s]" ), names );

    if( !aCommit.summary.IsEmpty() )
        label << wxS( "  " ) << aCommit.summary;

    return label;
}


wxString commitMeta( const KIGIT_COMMIT_INFO& aCommit )
{
    const wxString parts[] = { aCommit.author, KIGIT::RelativeDate( aCommit.when ), refNames( aCommit ) };
    wxString       meta;

    for( const wxString& part : parts )
    {
        if( part.IsEmpty() )
            continue;

        if( !meta.IsEmpty() )
            meta << wxS( " \u00b7 " );

        meta << part;
    }

    return meta;
}

} // namespace


DIALOG_GIT_MR_REVIEW::DIALOG_GIT_MR_REVIEW( wxWindow* aParent, std::shared_ptr<KIGIT_COMMON> aCommon,
                                            const std::vector<wxString>& aRefList ) :
        DIALOG_GIT_MR_REVIEW_BASE( aParent ),
        m_common( std::move( aCommon ) ),
        m_repo( m_common ? m_common->GetRepo() : nullptr ),
        m_recompare(
                [this]()
                {
                    startCompare();
                },
                WX_DEBOUNCED_ACTION::TEXT_INPUT_DEBOUNCE_MS )
{
    m_listFiles->AppendColumn( _( "Path" ),   wxLIST_FORMAT_LEFT, 400 );
    m_listFiles->AppendColumn( _( "Status" ), wxLIST_FORMAT_LEFT, 100 );
    m_listFiles->AppendColumn( _( "Old Path" ), wxLIST_FORMAT_LEFT, 200 );

    for( const wxString& ref : aRefList )
    {
        m_comboBase->Append( ref );
        m_comboHead->Append( ref );
    }

    if( !aRefList.empty() )
    {
        m_comboBase->SetSelection( 0 );
        m_comboHead->SetSelection( aRefList.size() > 1 ? 1 : 0 );
    }

    // A side owns a read, which cannot be copied.
    m_base.refCombo = m_comboBase;
    m_base.commitCombo = m_comboBaseCommit;
    m_base.subject = m_labelBaseCommitSubject;
    m_base.meta = m_labelBaseCommitMeta;
    m_head.refCombo = m_comboHead;
    m_head.commitCombo = m_comboHeadCommit;
    m_head.subject = m_labelHeadCommitSubject;
    m_head.meta = m_labelHeadCommitMeta;

    bindRefSides();

    // DIALOG_SHIM restores the ref boxes after this constructor returns.
    CallAfter(
            [this]()
            {
                seedCommits();
            } );

    SetupStandardButtons( { { wxID_CANCEL, _( "Close" ) } } );
    finishDialogSettings();
}


void DIALOG_GIT_MR_REVIEW::bindRefSides()
{
    auto retire = [this]( wxCommandEvent& aEvent )
    {
        // The file list belongs to the refs it was built from.
        clearChanges();
        m_recompare.Restart();
        aEvent.Skip();
    };

    for( REF_SIDE* side : { &m_base, &m_head } )
    {
        // A saved commit box would hold a row of text, not a ref.
        OptOut( side->commitCombo );

        // Typing a ref raises no selection event, so reload once the typing settles.
        // A selection raises a text event too, which the ref last loaded filters out.
        side->reload = std::make_unique<WX_DEBOUNCED_ACTION>(
                [this, side]()
                {
                    if( side->refCombo->GetValue().Strip( wxString::both ) != side->commitsFrom )
                        populateCommits( *side );
                },
                WX_DEBOUNCED_ACTION::TEXT_INPUT_DEBOUNCE_MS );

        side->refCombo->Bind( wxEVT_COMBOBOX,
                              [this, side]( wxCommandEvent& aEvent )
                              {
                                  populateCommits( *side );
                                  aEvent.Skip();
                              } );

        side->refCombo->Bind( wxEVT_TEXT,
                              [side]( wxCommandEvent& aEvent )
                              {
                                  side->reload->Restart();
                                  aEvent.Skip();
                              } );

        side->commitCombo->Bind( wxEVT_COMBOBOX,
                                 [this, side]( wxCommandEvent& aEvent )
                                 {
                                     notePickedRow( *side );
                                     aEvent.Skip();
                                 } );

        side->commitCombo->Bind( wxEVT_TEXT,
                                 [this, side]( wxCommandEvent& aEvent )
                                 {
                                     if( side->commitCombo->GetValue().Strip( wxString::both ) != side->commitText )
                                         showCommit( *side, nullptr );

                                     aEvent.Skip();
                                 } );

        // A selection and a keystroke each reach only one of these on some platforms.
        for( wxComboBox* combo : { side->refCombo, side->commitCombo } )
        {
            combo->Bind( wxEVT_COMBOBOX, retire );
            combo->Bind( wxEVT_TEXT, retire );
        }
    }
}


void DIALOG_GIT_MR_REVIEW::seedCommits()
{
    for( REF_SIDE* side : { &m_base, &m_head } )
        populateCommits( *side );
}


void DIALOG_GIT_MR_REVIEW::clearChanges()
{
    m_changedFiles.clear();
    m_baseRef.clear();
    m_headRef.clear();
    m_listFiles->DeleteAllItems();
}


void DIALOG_GIT_MR_REVIEW::populateCommits( REF_SIDE& aSide )
{
    const wxString ref = aSide.refCombo->GetValue().Strip( wxString::both );

    aSide.commitCombo->Clear();
    aSide.commitsFrom = ref;
    aSide.commits.clear();
    aSide.commitText.clear();
    aSide.commitHash.clear();
    aSide.commitPicked = false;
    showCommit( aSide, nullptr );

    if( !m_common || ref.IsEmpty() )
        return;

    auto commits = std::make_shared<std::vector<KIGIT_COMMIT_INFO>>();

    // The work runs whether or not this dialog is still here, so it captures no window.
    // The completion goes with the dialog. The same holds in startCompare().
    aSide.query.Run(
            m_common,
            [commits, ref]( KIGIT_COMMON& aCommon )
            {
                KIGIT_HISTORY_FILTER filter;
                filter.branch = ref;

                *commits = aCommon.GetRecentCommits( COMMIT_LIST_LIMIT, filter );
            },
            [this, &aSide, commits, ref]()
            {
                // The user may have moved on while this was reading.
                if( aSide.refCombo->GetValue().Strip( wxString::both ) != ref )
                    return;

                aSide.commits = std::move( *commits );

                for( const KIGIT_COMMIT_INFO& commit : aSide.commits )
                    aSide.commitCombo->Append( commitLabel( commit ) );

                if( !aSide.commits.empty() )
                {
                    aSide.commitHash = aSide.commits.front().hash;
                    aSide.commitText = aSide.commitHash;
                    aSide.commitCombo->SetValue( aSide.commitHash );
                    showCommit( aSide, &aSide.commits.front() );
                }

                // The box now names a commit.
                m_recompare.Restart();
            } );
}


void DIALOG_GIT_MR_REVIEW::notePickedRow( REF_SIDE& aSide )
{
    const int selection = aSide.commitCombo->GetSelection();

    if( selection == wxNOT_FOUND || selection >= static_cast<int>( aSide.commits.size() ) )
        return;

    const KIGIT_COMMIT_INFO& commit = aSide.commits[selection];

    aSide.commitText = aSide.commitCombo->GetString( selection ).Strip( wxString::both );
    aSide.commitHash = commit.hash;
    aSide.commitPicked = true;

    showCommit( aSide, &commit );

    // MSW puts the row's text back in the box once this returns, so show the hash after that.
    CallAfter(
            [side = &aSide]()
            {
                // Record the text before writing it, since the write reports itself.
                side->commitText = side->commitHash;
                side->commitCombo->ChangeValue( side->commitHash );
            } );
}


void DIALOG_GIT_MR_REVIEW::showCommit( REF_SIDE& aSide, const KIGIT_COMMIT_INFO* aCommit )
{
    aSide.subject->SetLabel( aCommit ? aCommit->summary : wxString() );
    aSide.meta->SetLabel( aCommit ? commitMeta( *aCommit ) : wxString() );
}


wxString DIALOG_GIT_MR_REVIEW::refFor( const REF_SIDE& aSide ) const
{
    const wxString ref = aSide.refCombo->GetValue().Strip( wxString::both );
    const wxString text = aSide.commitCombo->GetValue().Strip( wxString::both );

    if( text.IsEmpty() )
        return ref;

    if( text == aSide.commitText )
    {
        // A commit this dialog filled in belongs to the ref it was read for.
        if( !aSide.commitPicked && ref != aSide.commitsFrom )
            return ref;

        return aSide.commitHash;
    }

    return text;
}


DIALOG_GIT_MR_REVIEW::~DIALOG_GIT_MR_REVIEW()
{
    // A timer would otherwise fire into a half destroyed dialog.
    m_recompare.Cancel();

    for( REF_SIDE* side : { &m_base, &m_head } )
    {
        if( side->reload )
            side->reload->Cancel();
    }
}


void DIALOG_GIT_MR_REVIEW::OnClose( wxCloseEvent& aEvent )
{
    EndModal( wxID_CANCEL );
}


void DIALOG_GIT_MR_REVIEW::OnFileActivated( wxListEvent& aEvent )
{
    openFileDiff( aEvent.GetIndex() );
}


void DIALOG_GIT_MR_REVIEW::showMessageRow( const wxString& aMessage )
{
    m_listFiles->DeleteAllItems();
    m_listFiles->InsertItem( 0, aMessage );
}


void DIALOG_GIT_MR_REVIEW::startCompare()
{
    clearChanges();

    if( !m_common || !m_repo )
    {
        showMessageRow( _( "No git repository available." ) );
        return;
    }

    const wxString base = refFor( m_base );
    const wxString head = refFor( m_head );

    if( base.IsEmpty() || head.IsEmpty() )
    {
        showMessageRow( _( "Select base and head refs to compare." ) );
        return;
    }

    auto files = std::make_shared<std::vector<KIGIT::CHANGED_FILE>>();
    auto unresolved = std::make_shared<wxString>();

    m_compareQuery.Run(
            m_common,
            [files, unresolved, base, head]( KIGIT_COMMON& aCommon )
            {
                git_repository* repo = aCommon.GetRepo();

                // CompareRefs needs a tree on both sides.
                for( const wxString& ref : { base, head } )
                {
                    if( !KIGIT::GitTreePtr( KIGIT::ResolveRefToTree( repo, ref ) ) )
                    {
                        *unresolved = ref;
                        return;
                    }
                }

                *files = KIGIT::CompareRefs( repo, base, head );
            },
            [this, files, unresolved, base, head]()
            {
                // This runs while the user types, so errors go in the list, not a dialog.
                if( !unresolved->IsEmpty() )
                {
                    showMessageRow(
                            wxString::Format( _( "Could not resolve ref '%s' to a commit or tree." ), *unresolved ) );
                    return;
                }

                m_changedFiles = *files;
                m_baseRef = base;
                m_headRef = head;
                showChanges();
            } );
}


void DIALOG_GIT_MR_REVIEW::showChanges()
{
    m_listFiles->DeleteAllItems();

    if( m_changedFiles.empty() )
    {
        showMessageRow( _( "No changes between selected refs." ) );
        return;
    }

    long row = 0;

    for( const KIGIT::CHANGED_FILE& f : m_changedFiles )
    {
        long idx = m_listFiles->InsertItem( row++, f.path );
        m_listFiles->SetItem( idx, 1,
                              wxString::FromUTF8( KIGIT::FileChangeStatusToString( f.status ) ) );

        if( !f.oldPath.IsEmpty() )
            m_listFiles->SetItem( idx, 2, f.oldPath );
    }
}


namespace
{

/// Detect "foo.pretty/bar.kicad_mod" change paths so we can dispatch them as
/// a single-footprint FP_LIB diff (the FP differ is library-level; we build
/// minimal one-entry .pretty dirs on each side).
bool isPrettyFootprintChange( const wxString& aPath )
{
    if( KICAD_DIFF::DocKindFromExtension( aPath ) != KICAD_DIFF::DOC_KIND::FOOTPRINT )
        return false;

    wxFileName fn( aPath );
    const wxArrayString& dirs = fn.GetDirs();

    return !dirs.IsEmpty() && dirs.Last().EndsWith( wxS( ".pretty" ) );
}


} // namespace


void DIALOG_GIT_MR_REVIEW::openFileDiff( long aListIndex )
{
    if( aListIndex < 0 || aListIndex >= static_cast<long>( m_changedFiles.size() ) )
        return;

    const KIGIT::CHANGED_FILE& file = m_changedFiles[aListIndex];

    KICAD_DIFF::DOC_KIND kind            = KICAD_DIFF::DocKindFromExtension( file.path );
    bool                 prettyFootprint = isPrettyFootprintChange( file.path );

    if( prettyFootprint )
        kind = KICAD_DIFF::DOC_KIND::FP_LIB;

    if( kind == KICAD_DIFF::DOC_KIND::UNKNOWN || kind == KICAD_DIFF::DOC_KIND::FOOTPRINT )
    {
        wxMessageBox( wxString::Format( _( "No diff handler for '%s'." ), file.path ),
                      _( "Compare File" ), wxOK | wxICON_INFORMATION, this );
        return;
    }

    const wxString base = m_baseRef;
    const wxString head = m_headRef;

    // The shared workspace owns a private scratch directory and cleans it up on scope exit. It
    // checks out the whole tree for a schematic so its sub-sheets resolve, instead of a lone blob.
    GIT_DIFF_WORKSPACE workspace;

    if( !workspace.IsOk() )
    {
        wxMessageBox( _( "Could not create a temporary directory." ), _( "Compare File" ),
                      wxOK | wxICON_ERROR, this );
        return;
    }

    // Extract both versions under the lock, then release it before opening the diff. It
    // waits, because a background read may be holding the lock.
    KIGIT::ACTION_LOCK lock = KIGIT::WaitForActionLock( *m_common, this );

    if( !lock.owns_lock() )
        return;

    const bool     hasBase  = file.status != KIGIT::FILE_CHANGE_STATUS::ADDED;
    const bool     hasHead  = file.status != KIGIT::FILE_CHANGE_STATUS::REMOVED;
    const wxString basePath = !file.oldPath.IsEmpty() ? file.oldPath : file.path;

    wxString pathA;
    wxString pathB;

    if( prettyFootprint )
    {
        // FP_LIB_DIFFER needs a .pretty directory on each side. The footprint's name in the
        // library is the filename without extension.
        const wxString sep = wxFileName::GetPathSeparator();
        const wxString fpFile = wxFileName( file.path ).GetFullName();

        wxString dirA = workspace.Root() + sep + wxS( "base.pretty" );
        wxString dirB = workspace.Root() + sep + wxS( "head.pretty" );

        if( hasBase && !wxFileName::Mkdir( dirA, 0700, wxPATH_MKDIR_FULL ) )
            return;

        if( hasHead && !wxFileName::Mkdir( dirB, 0700, wxPATH_MKDIR_FULL ) )
            return;

        if( hasBase )
        {
            if( !KIGIT::PROJECT_GIT_UTILS::WriteBlobToFile( m_repo, base, basePath, dirA + sep + fpFile ) )
            {
                wxMessageBox( wxString::Format( _( "Could not extract %s from %s." ), basePath, base ),
                              _( "Compare File" ), wxOK | wxICON_ERROR, this );
                return;
            }

            pathA = dirA;
        }

        if( hasHead )
        {
            if( !KIGIT::PROJECT_GIT_UTILS::WriteBlobToFile( m_repo, head, file.path, dirB + sep + fpFile ) )
            {
                wxMessageBox( wxString::Format( _( "Could not extract %s from %s." ), file.path, head ),
                              _( "Compare File" ), wxOK | wxICON_ERROR, this );
                return;
            }

            pathB = dirB;
        }
    }
    else
    {
        if( hasBase )
        {
            pathA = workspace.Materialize( m_repo, base, basePath, kind );

            if( pathA.IsEmpty() )
            {
                wxMessageBox( wxString::Format( _( "Could not extract %s from %s." ), basePath, base ),
                              _( "Compare File" ), wxOK | wxICON_ERROR, this );
                return;
            }
        }

        if( hasHead )
        {
            pathB = workspace.Materialize( m_repo, head, file.path, kind );

            if( pathB.IsEmpty() )
            {
                wxMessageBox( wxString::Format( _( "Could not extract %s from %s." ), file.path, head ),
                              _( "Compare File" ), wxOK | wxICON_ERROR, this );
                return;
            }
        }
    }

    lock.unlock();

    // pathA empty for ADDED, pathB empty for REMOVED. The kiface synthesizes an empty
    // document for the missing side.
    const wxString labelA = wxString::Format( wxS( "%s:%s" ), base, basePath );
    const wxString labelB = wxString::Format( wxS( "%s:%s" ), head, file.path );

    WX_STRING_REPORTER reporter;
    KICAD_DIFF::DispatchOpenDiffDialog( Kiway(), kind, pathA, pathB, labelA, labelB, this,
                                        &reporter );

    if( reporter.HasMessage() )
        wxMessageBox( reporter.GetMessages(), _( "Compare File" ),
                      wxOK | wxICON_INFORMATION, this );
}
