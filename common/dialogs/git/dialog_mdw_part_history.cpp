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
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <dialogs/git/dialog_mdw_part_history.h>

#include <dialogs/git/dialog_mdw_part_history_base.h>
#include <dialogs/git/panel_mdw_versions.h>
#include <eda_base_frame.h>
#include <mdw/client/mdw_library_sources.h>
#include <widgets/mdw_part_controller.h>

#include <wx/intl.h>


namespace
{

class DIALOG_MDW_PART_HISTORY : public DIALOG_MDW_PART_HISTORY_BASE
{
public:
    DIALOG_MDW_PART_HISTORY( EDA_BASE_FRAME* aFrame, const wxString& aName ) :
            DIALOG_MDW_PART_HISTORY_BASE( aFrame )
    {
        SetTitle( wxString::Format( _( "History of %s" ), aName ) );
        SetupStandardButtons( { { wxID_CANCEL, _( "Close" ) } } );
        GetSizer()->SetMinSize( FromDIP( wxSize( 560, 360 ) ) );
        finishDialogSettings();
        Centre();

        Bind( wxEVT_CLOSE_WINDOW,
              [this]( wxCloseEvent& )
              {
                  Destroy();
              } );

        Bind( wxEVT_BUTTON,
              [this]( wxCommandEvent& )
              {
                  Close();
              },
              wxID_CANCEL );
    }

    PANEL_MDW_VERSIONS* Versions() { return m_versions; }
};

} // namespace


void ShowMdwPartHistory( EDA_BASE_FRAME* aFrame, const MDW_PART_TARGET& aTarget, const wxString& aName )
{
    // Modeless, so the diff viewer Compare opens takes input beside it
    DIALOG_MDW_PART_HISTORY* dlg = new DIALOG_MDW_PART_HISTORY( aFrame, aName );

    std::shared_ptr<const MDW_LIBRARY_COPY> copy = MDW_LIBRARY_SOURCES::Get().SharedCopy( aTarget.marker );

    dlg->Versions()->SetItem( aTarget.source, aTarget.item, copy ? copy->local_root : wxString(),
                              WORKSPACE_WORKING_FILES( aTarget.localPath ), aFrame, aName );

    dlg->Show( true );
}
