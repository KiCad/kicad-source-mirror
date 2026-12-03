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

#include "dialog_create_bus_alias.h"

#include <confirm.h>
#include <sch_edit_frame.h>
#include <schematic.h>
#include <widgets/ui_common.h>


DIALOG_CREATE_BUS_ALIAS::DIALOG_CREATE_BUS_ALIAS( SCH_EDIT_FRAME* aParent, const std::vector<wxString>& aMemberNets ) :
        DIALOG_CREATE_BUS_ALIAS_BASE( aParent ),
        m_frame( aParent )
{
    m_membersList->SetFont( KIUI::GetInfoFont( this ) );

    for( const wxString& member : aMemberNets )
        m_membersList->Append( member );

    SetupStandardButtons();
    finishDialogSettings();

    m_nameCtrl->SetFocus();
}


wxString DIALOG_CREATE_BUS_ALIAS::GetAliasName() const
{
    return m_nameCtrl->GetValue().Strip( wxString::both );
}


bool DIALOG_CREATE_BUS_ALIAS::GetPlaceLabel() const
{
    return m_placeLabelCtrl->IsChecked();
}


bool DIALOG_CREATE_BUS_ALIAS::TransferDataFromWindow()
{
    wxString name = GetAliasName();

    if( name.IsEmpty() )
    {
        DisplayErrorMessage( this, _( "Alias name cannot be empty." ) );
        m_nameCtrl->SetFocus();
        return false;
    }

    if( m_frame->Schematic().GetBusAlias( name ) )
    {
        DisplayErrorMessage( this,
                             wxString::Format( _( "Alias name '%s' already in use." ), name ) );
        m_nameCtrl->SetFocus();
        m_nameCtrl->SelectAll();
        return false;
    }

    return true;
}
