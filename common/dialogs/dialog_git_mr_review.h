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

#ifndef DIALOG_GIT_MR_REVIEW_H
#define DIALOG_GIT_MR_REVIEW_H

#include "dialog_git_mr_review_base.h"

#include <dialogs/git/git_transfer.h>
#include <git/git_compare_handler.h>
#include <widgets/wx_debounced_action.h>

#include <memory>
#include <vector>


struct git_repository;
class KIGIT_COMMON;


/**
 * Git PR-style branch comparison dialog (Phase 10).
 *
 * Each side picks a branch or tag, which fills the commit box beside it. The commit box names
 * the commit that side compares, and also takes one typed or pasted in by hand. The dialog runs
 * KIGIT::CompareRefs() over the two refs to produce a changed-file list. Double-clicking a
 * file opens DIALOG_KICAD_DIFF preloaded with both blobs.
 *
 * The git session is borrowed from the caller (project manager) and must
 * outlive the dialog. Its action lock serializes every repository access, since
 * libgit2 is not safe for concurrent use of one repository.
 */
class DIALOG_GIT_MR_REVIEW : public DIALOG_GIT_MR_REVIEW_BASE
{
public:
    DIALOG_GIT_MR_REVIEW( wxWindow* aParent, std::shared_ptr<KIGIT_COMMON> aCommon,
                          const std::vector<wxString>& aRefList );
    ~DIALOG_GIT_MR_REVIEW() override;

protected:
    void OnClose( wxCloseEvent& aEvent ) override;
    void OnFileActivated( wxListEvent& aEvent ) override;

private:
    void showChanges();
    void openFileDiff( long aListIndex );

    /// One side of the comparison: the branch or tag picked, and the commit list it fills.
    /// Each side owns its read, so one side never supersedes the other's.
    struct REF_SIDE
    {
        wxComboBox* refCombo = nullptr;
        wxComboBox* commitCombo = nullptr;
        wxStaticText* subject = nullptr;
        wxStaticText* meta = nullptr;

        KIGIT_QUERY query;

        /// Coalesces the reload while a ref is being typed into refCombo.
        std::unique_ptr<WX_DEBOUNCED_ACTION> reload;

        /// The ref the commit list was built from.
        wxString commitsFrom;

        /// The commits the list offers. The commit box's selection indexes this.
        std::vector<KIGIT_COMMIT_INFO> commits;

        /// What the commit box holds, and the commit it stands for.
        wxString commitText;
        wxString commitHash;

        /// Whether the user picked that commit, or this dialog filled it in for commitsFrom.
        bool commitPicked = false;
    };

    /// Wire both sides' boxes to the reads and the comparison they drive.
    void bindRefSides();

    /// Start the reads that fill both commit lists from the refs their boxes hold.
    void seedCommits();

    /// Compare the two refs the boxes name and show what differs, on a worker.
    void startCompare();

    /// Show one line in place of the file list.
    void showMessageRow( const wxString& aMessage );

    /// Empty the changed-file list and forget the refs it was built from.
    void clearChanges();

    /**
     * Start the read that fills aSide's commit list from its ref, newest first.
     *
     * The repository is read on a worker, and the result lands in the box only while the ref
     * it was read for is still the one shown. Each row shows the commit's refs and summary,
     * and carries its short hash as client data.
     */
    void populateCommits( REF_SIDE& aSide );

    /// Show the hash of the row just picked from aSide's list, and remember the commit it names.
    void notePickedRow( REF_SIDE& aSide );

    /// Describe aCommit beside aSide's boxes, or clear that description when it is null.
    void showCommit( REF_SIDE& aSide, const KIGIT_COMMIT_INFO* aCommit );

    /**
     * The ref aSide compares: the commit its box names, or the branch or tag beside it
     * when that box is empty.
     */
    wxString refFor( const REF_SIDE& aSide ) const;

    std::shared_ptr<KIGIT_COMMON>    m_common;
    git_repository*                  m_repo;
    std::vector<KIGIT::CHANGED_FILE> m_changedFiles;

    /// The comparison itself, superseded whenever the refs change again.
    KIGIT_QUERY m_compareQuery;

    /// Coalesces the comparison, so holding a key down does not start one per character.
    WX_DEBOUNCED_ACTION m_recompare;

    REF_SIDE m_base;
    REF_SIDE m_head;

    /// The refs m_changedFiles was built from.
    wxString m_baseRef;
    wxString m_headRef;
};

#endif // DIALOG_GIT_MR_REVIEW_H
