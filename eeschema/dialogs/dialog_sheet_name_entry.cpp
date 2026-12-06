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

#include "dialog_sheet_name_entry.h"

#include <wx/filename.h>

#include <common.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <schematic.h>
#include <string_utils.h>
#include <wildcards_and_files_ext.h>


/**
 * Replace the characters that cannot appear in a file name and strip
 * hidden file dots.
 */
static wxString getLegalFileName( const wxString& aFileName )
{
    wxString name = aFileName;

    ReplaceIllegalFileNameChars( name, '_' );

    while( name.StartsWith( wxT( "." ) ) )
        name.erase( 0, 1 );

    return name;
}


/**
 * Tidy up a file name for a sheet: trim it, replace the characters that cannot appear in a file
 * name and add the schematic extension.
 *
 * Empty when nothing usable is left.
 */
static wxString normalizeSheetFileName( const wxString& aFileName )
{
    wxString name = aFileName;

    name.Trim( true );
    name.Trim( false );

    name = getLegalFileName( name );

    if( name.IsEmpty() )
        return wxEmptyString;

    return EnsureFileExtension( name, FILEEXT::KiCadSchematicFileExtension );
}


/**
 * Return the file name a sheet called aSheetName gets by default.
 *
 * Spaces become underscores and the result is lower cased, because foo.kicad_sch and
 * FOO.kicad_sch would collide on a case-insensitive file system.
 */
static wxString deriveSheetFileName( const wxString& aSheetName )
{
    wxString name = aSheetName;

    name.Replace( wxT( " " ), wxT( "_" ) );
    name.MakeLower();

    return normalizeSheetFileName( name );
}


DIALOG_SHEET_NAME_ENTRY::SHEET_NAME_INDEX::SHEET_NAME_INDEX( const SCHEMATIC& aSchematic,
                                                             const wxString&  aProjectPath ) :
        m_projectPath( aProjectPath )
{
    for( const SCH_SHEET_PATH& path : aSchematic.Hierarchy() )
    {
        const SCH_SHEET* sheet = path.Last();

        if( !sheet )
            continue;

        m_sheetNames.insert( sheet->GetName().Lower() );

        if( !sheet->GetScreen() || sheet->GetScreen()->GetFileName().IsEmpty() )
            continue;

        wxFileName used( sheet->GetScreen()->GetFileName() );
        used.MakeAbsolute( aProjectPath );
        m_sheetNamesByFile[used.GetFullPath().Lower()] = sheet->GetName();
    }
}


DIALOG_SHEET_NAME_ENTRY::SHEET_NAME_INDEX::CHECK_RESULT
DIALOG_SHEET_NAME_ENTRY::SHEET_NAME_INDEX::Check( const wxString& aSheetName, const wxString& aFileName ) const
{
    CHECK_RESULT check;

    wxString name = aSheetName;
    name.Trim( true );
    name.Trim( false );

    if( name.IsEmpty() )
    {
        check.error = _( "Sheet name is empty." );
        return check;
    }

    check.filename = normalizeSheetFileName( aFileName );

    if( check.filename.IsEmpty() )
    {
        check.error = _( "File name is empty." );
        return check;
    }

    wxFileName resolved( check.filename );
    resolved.MakeAbsolute( m_projectPath );

    const wxString resolvedPath = resolved.GetFullPath().Lower();

    if( const auto usedBy = m_sheetNamesByFile.find( resolvedPath ); usedBy != m_sheetNamesByFile.end() )
    {
        check.error =
                wxString::Format( _( "File '%s' is already used by sheet '%s'." ), check.filename, usedBy->second );
        return check;
    }

    if( resolved.FileExists() )
    {
        check.error = wxString::Format( _( "File '%s' already exists." ), check.filename );
        return check;
    }

    if( m_sheetNames.contains( name.Lower() ) )
        check.warning = wxString::Format( _( "A sheet named '%s' already exists." ), name );

    return check;
}


DIALOG_SHEET_NAME_ENTRY::DIALOG_SHEET_NAME_ENTRY( wxWindow* aParent, const wxString& aTitle,
                                                  const SCHEMATIC& aSchematic, const wxString& aProjectPath,
                                                  const wxString& aInitialName, const wxString& aInitialFile ) :
        DIALOG_SHEET_NAME_ENTRY_BASE( aParent, wxID_ANY, aTitle ),
        m_index( aSchematic, aProjectPath )
{
    // It's not that useful to reuse the last sheet name
    OptOut( this );

    m_nameCtrl->SetValue( aInitialName );
    m_nameCtrl->SelectAll();

    const wxString derivedFileName = deriveSheetFileName( aInitialName );
    const wxString initialFile = aInitialFile.IsEmpty() ? derivedFileName : aInitialFile;

    m_filenameCtrl->ChangeValue( initialFile );

    m_fileNameIsUserSet = initialFile != derivedFileName;

    m_nameCtrl->Bind( wxEVT_TEXT, &DIALOG_SHEET_NAME_ENTRY::onNameChanged, this );
    m_filenameCtrl->Bind( wxEVT_TEXT, &DIALOG_SHEET_NAME_ENTRY::onFileNameChanged, this );
    m_resetButton->Bind( wxEVT_BUTTON, &DIALOG_SHEET_NAME_ENTRY::onResetFileName, this );

    SetupStandardButtons();

    updateState();

    finishDialogSettings();
    SetInitialFocus( m_nameCtrl );
}


bool DIALOG_SHEET_NAME_ENTRY::TransferDataFromWindow()
{
    // OK is already disabled for bad content, but check again, since the dialog can also be
    // accepted from the keyboard.
    const SHEET_NAME_INDEX::CHECK_RESULT check = m_index.Check( GetSheetName(), m_filenameCtrl->GetValue() );

    m_normalizedFileName = check.filename;

    return check.error.IsEmpty();
}


wxString DIALOG_SHEET_NAME_ENTRY::GetSheetName() const
{
    wxString name = m_nameCtrl->GetValue();

    name.Trim( true );
    name.Trim( false );

    return name;
}


wxString DIALOG_SHEET_NAME_ENTRY::GetSheetFileName() const
{
    // Already normalized by the check
    return m_normalizedFileName;
}


void DIALOG_SHEET_NAME_ENTRY::onNameChanged( wxCommandEvent& aEvent )
{
    aEvent.Skip();

    if( !m_fileNameIsUserSet )
        m_filenameCtrl->ChangeValue( deriveSheetFileName( GetSheetName() ) );

    updateState();
}


void DIALOG_SHEET_NAME_ENTRY::onFileNameChanged( wxCommandEvent& aEvent )
{
    aEvent.Skip();

    m_fileNameIsUserSet = true;

    updateState();
}


void DIALOG_SHEET_NAME_ENTRY::onResetFileName( wxCommandEvent& aEvent )
{
    aEvent.Skip();

    m_fileNameIsUserSet = false;

    m_filenameCtrl->ChangeValue( deriveSheetFileName( GetSheetName() ) );

    updateState();
}


void DIALOG_SHEET_NAME_ENTRY::updateState()
{
    const SHEET_NAME_INDEX::CHECK_RESULT check = m_index.Check( GetSheetName(), m_filenameCtrl->GetValue() );

    m_normalizedFileName = check.filename;

    // What to show: errors win
    const wxString message = check.error.IsEmpty() ? check.warning : check.error;

    m_messageLabel->SetLabel( message );
    m_messageLabel->Wrap( m_filenameCtrl->GetSize().GetWidth() );

    m_sdbSizerOK->Enable( check.error.IsEmpty() );

    GetSizer()->SetSizeHints( this );
}
