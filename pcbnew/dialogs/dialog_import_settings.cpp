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
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <algorithm>

#include <pcb_edit_frame.h>
#include <board.h>
#include <wildcards_and_files_ext.h>
#include <confirm.h>
#include <widgets/wx_filepickerctrl.h>
#include <kiplatform/ui.h>

#include <dialog_import_settings.h>


DIALOG_IMPORT_SETTINGS::DIALOG_IMPORT_SETTINGS( wxWindow* aParent ) :
        DIALOG_IMPORT_SETTINGS_BASE( aParent )
{
    m_filePickerCtrl->SetupPathHandlers(
            [this]( const wxString& aRawPath )
            {
                wxString current = ExpandTextVars( aRawPath, &Prj(), INTERNAL );
                return ExpandEnvVarSubstitutions( current, &Prj() );
            },
            []( const wxString& aRawPath )
            {
                return aRawPath;
            } );

    m_filePickerCtrl->SetWildcard( FILEEXT::PcbFileWildcard() );

    // Make sure "Select All" button is big enough to hold "Deselect All"
    wxSize sizeNeeded;
    m_selectAllButton->SetLabel( _( "Deselect All" ) ); // Change the text temporarily
    sizeNeeded = m_selectAllButton->GetBestSize();      // Get control to tell us the width required
    m_selectAllButton->SetLabel( _( "Select All" ) );   // Restore "Select All" as default text
    sizeNeeded.y = m_selectAllButton->GetSize().y;      // Keep the height unchanged
    m_selectAllButton->SetMinSize( sizeNeeded );        // Set control to the required size

    SetupStandardButtons( { { wxID_OK, _( "Import Settings" ) } } );

    m_options = { m_LayersOpt,         m_MaskAndPasteOpt,   m_ZoneHatchingOffsetsOpt, m_TextAndGraphicsOpt,
                  m_FormattingOpt,     m_ConstraintsOpt,    m_TracksAndViasOpt,       m_ZonesOpt,
                  m_TeardropsOpt,      m_TuningPatternsOpt, m_NetclassesOpt,          m_ComponentClassesOpt,
                  m_TuningProfilesOpt, m_CustomRulesOpt,    m_SeveritiesOpt };

    m_buttonsSizer->Layout();
}


bool DIALOG_IMPORT_SETTINGS::anyOptionSelected() const
{
    return std::any_of( m_options.begin(), m_options.end(),
                        []( const wxCheckBox* aOpt )
                        {
                            return aOpt->IsChecked();
                        } );
}


void DIALOG_IMPORT_SETTINGS::OnCheckboxClicked( wxCommandEvent& event )
{
    updateSelectAllButton();
}


void DIALOG_IMPORT_SETTINGS::updateSelectAllButton()
{
    if( anyOptionSelected() )
        m_selectAllButton->SetLabel( _( "Deselect All" ) );
    else
        m_selectAllButton->SetLabel( _( "Select All" ) );
}


bool DIALOG_IMPORT_SETTINGS::TransferDataToWindow()
{
    // DIALOG_SHIM has restored the checkboxes by now and wxCheckBox::SetValue() emits no
    // event, so SelectAll button is stale until synced here
    updateSelectAllButton();

    return true;
}


bool DIALOG_IMPORT_SETTINGS::TransferDataFromWindow()
{
    if( !wxFileExists( m_filePickerCtrl->GetPath() ) )
    {
        DisplayError( this, wxString::Format( _( "File not found." )  ) );
        m_filePickerCtrl->SetFocus();
        return false;
    }

    return true;
}


void DIALOG_IMPORT_SETTINGS::OnSelectAll( wxCommandEvent& event )
{
    bool select = !anyOptionSelected();

    for( wxCheckBox* opt : m_options )
        opt->SetValue( select );

    updateSelectAllButton();
}
