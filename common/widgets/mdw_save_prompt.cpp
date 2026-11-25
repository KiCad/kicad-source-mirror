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

#include <widgets/mdw_save_prompt.h>

#include <kidialog.h>
#include <mdw/client/mdw_client.h>
#include <mdw/client/mdw_lifecycle.h>
#include <mdw/client/mdw_project_file.h>
#include <mdw/mdw_claim_text.h>
#include <trace_helpers.h>
#include <widgets/wx_infobar.h>

#include <wx/filename.h>
#include <wx/log.h>
#include <wx/intl.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>


namespace
{

/// Past this a save goes ahead unchecked
constexpr std::chrono::milliseconds SAVE_CHECK_TIMEOUT( 3000 );


bool askSave( wxWindow* aParent, const wxString& aMessage, const wxString& aSaveLabel )
{
    KIDIALOG dialog( aParent, aMessage, _( "Design Workspace" ), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING );
    dialog.SetYesNoLabels( aSaveLabel, _( "Cancel" ) );

    // The generic dialog ignores Escape when Yes/No carry custom labels
    dialog.SetEscapeId( wxID_NO );

    return dialog.ShowModal() == wxID_YES;
}

} // namespace


bool MdwConfirmSave( wxWindow* aParent, WX_INFOBAR* aInfoBar, const PROJECT& aProject, const wxString& aLocalPath )
{
    return MdwConfirmSaves( aParent, aInfoBar, aProject, { aLocalPath } );
}


bool MdwConfirmSaves( wxWindow* aParent, WX_INFOBAR* aInfoBar, const PROJECT& aProject,
                      const std::vector<wxString>& aLocalPaths )
{
    using namespace MDW_SAVE_GUARD;

    // Without a workspace there is nothing to ask, so skip the blocking round trip to the client worker
    if( !MDW_CLIENT::Get().ProjectSource() )
        return true;

    struct CHECKS
    {
        std::mutex                  mutex;
        std::vector<MDW_SAVE_CHECK> results;
    };

    struct FILE_CHECK
    {
        std::shared_ptr<MDW_SAVE_PROGRESS> progress = std::make_shared<MDW_SAVE_PROGRESS>();
        MDW_OP                             op;
        MDW_LOCK_INFO                      lock;
        bool                               foreignLock = false;
        SAVE_ACTION                        action = SAVE_ACTION::SAVE;
    };

    auto                    checks = std::make_shared<CHECKS>();
    std::vector<FILE_CHECK> files( aLocalPaths.size() );

    checks->results.resize( files.size() );

    {
        // Delivered on the client worker, so this thread may block on them
        MDW_SYNC_SCOPE scope;

        for( size_t i = 0; i < files.size(); ++i )
        {
            files[i].op = MDW_CLIENT::Get().CheckSave( aProject, aLocalPaths[i], files[i].progress,
                                                       [checks, i]( const MDW_RESULT&, const MDW_SAVE_CHECK& aCheck )
                                                       {
                                                           std::lock_guard<std::mutex> guard( checks->mutex );
                                                           checks->results[i] = aCheck;
                                                       } );
        }
    }

    // One deadline for all, so a hung backend costs one timeout however many files the save writes
    const auto deadline = std::chrono::steady_clock::now() + SAVE_CHECK_TIMEOUT;

    for( FILE_CHECK& file : files )
        file.op.WaitFor(
                std::chrono::duration_cast<std::chrono::milliseconds>( deadline - std::chrono::steady_clock::now() ) );

    // Waits out a delivery already running, so what is read below no longer moves
    for( FILE_CHECK& file : files )
        file.op.Cancel();

    std::vector<MDW_SAVE_CHECK> results;

    {
        std::lock_guard<std::mutex> guard( checks->mutex );
        results = checks->results;
    }

    for( size_t i = 0; i < files.size(); ++i )
    {
        FILE_CHECK&      file = files[i];
        const SAVE_PHASE phase = file.progress->phase.load();

        file.lock = phase == SAVE_PHASE::SETTLED ? results[i].lock : file.progress->Lock();
        file.foreignLock = file.lock.is_locked && !file.lock.locked_by_me;
        file.action = SaveAction( file.foreignLock, phase, results[i] );

        wxLogTrace( traceMdw, wxS( "Save of %s: phase %d, action %d" ), aLocalPaths[i], static_cast<int>( phase ),
                    static_cast<int>( file.action ) );
    }

    auto unchecked = []( const FILE_CHECK& aFile )
    {
        return aFile.action == SAVE_ACTION::SAVE_UNCHECKED;
    };

    if( aInfoBar && std::ranges::any_of( files, unchecked ) )
    {
        // An earlier message's close button would let the save's own cleanup dismiss this at once
        aInfoBar->RemoveAllButtons();
        aInfoBar->ShowMessageFor( _( "The workspace didn't answer, so this save wasn't checked against the "
                                     "file's release state." ),
                                  10000, wxICON_INFORMATION );
    }

    for( size_t i = 0; i < files.size(); ++i )
    {
        const FILE_CHECK& file = files[i];
        MDW_SAVE_CHECK&   check = results[i];

        if( file.action != SAVE_ACTION::PROMPT )
            continue;

        if( check.item_name.IsEmpty() )
            check.item_name = wxFileName( aLocalPaths[i] ).GetFullName();

        wxString message = wxString::Format( _( "\"%s\" is %s in the Design Workspace and may not accept edits.\n\n"
                                                "Save the local changes anyway?" ),
                                             check.item_name, MdwCategoryName( check.category ) );
        wxString saveLabel = _( "Save Anyway" );

        if( file.foreignLock )
        {
            message = MdwClaimSavePrompt( file.lock, check.item_name );
            saveLabel = file.lock.advisory ? _( "Save" ) : _( "Save Locally" );
        }

        if( !askSave( aParent, message, saveLabel ) )
            return false;
    }

    return true;
}
