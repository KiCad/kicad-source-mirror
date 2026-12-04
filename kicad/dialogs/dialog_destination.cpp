/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 Mark Roszko <mark.roszko@gmail.com>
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

#include "dialog_destination.h"
#include "dialog_copyfiles_job_settings.h"
#include <wx/aui/auibook.h>
#include <wx/filedlg.h>
#include <wx/menu.h>
#include <jobs/jobset.h>
#include <jobs/job_registry.h>
#include <bitmaps.h>
#include <jobs/jobs_output_archive.h>
#include <kicad_manager_frame.h>
#include <vector>
#include <kiplatform/ui.h>
#include <wildcards_and_files_ext.h>
#include <widgets/std_bitmap_button.h>
#include <widgets/wx_grid.h>
#include <widgets/grid_text_button_helpers.h>
#include <widgets/filedlg_hook_relative_path.h>
#include <widgets/wx_dirpickerctrl.h>
#include <confirm.h>
#include <env_paths.h>
#include <common.h>
#include <pgm_base.h>


DIALOG_DESTINATION::DIALOG_DESTINATION( wxWindow* aParent, JOBSET* aJobsFile, JOBSET_DESTINATION* aDestination ) :
        DIALOG_DESTINATION_BASE( aParent ),
        m_jobsFile( aJobsFile ),
        m_destination( aDestination )
{
    // prevent someone from failing to add the type info in the future
    wxASSERT( JobsetDestinationTypeInfos.contains( m_destination->m_type ) );

    SetTitle( wxString::Format( _( "%s Destination" ), m_destination->m_outputHandler->GetDefaultDescription() ) );

    if( m_destination->m_type != JOBSET_DESTINATION_T::ARCHIVE )
    {
        m_textArchiveFormat->Hide();
        m_choiceArchiveformat->Hide();
    }

    if( JobsetDestinationTypeInfos[m_destination->m_type].outputPathIsFolder )
    {
        m_outputPath->SetupPathHandlers(
                [&]( const wxString& aRawPath )
                {
                    wxString current = ExpandTextVars( m_textCtrlOutputPath->GetValue(), &Prj(), INTERNAL );
                    current = ExpandEnvVarSubstitutions( current, &Prj() );

                    wxFileName fn;
                    fn.AssignDir( current );
                    fn.Normalize( FN_NORMALIZE_FLAGS, Prj().GetProjectPath() );
                    return fn.GetFullPath();
                },
                [&]( const wxString& aRawPath )
                {
                    wxString projectPath = Prj().GetProjectPath();
                    wxString absPath = wxFileName::DirName( aRawPath ).GetFullPath();
                    wxString shortPath = NormalizePathForProject( absPath, &Pgm().GetLocalEnvVariables(), projectPath,
                                                                  false );
                    wxString parentPath = MakeRelativePath( absPath, projectPath );

                    // Ask before leaving the project with ".."
                    if( shortPath == absPath && parentPath != absPath
                        && IsOK( this, wxString::Format( _( "Do you want to use a path relative to\n'%s'?" ),
                                                         projectPath ) ) )
                    {
                        return parentPath;
                    }

                    return shortPath;
                } );

        m_textCtrlOutputPath->Hide();
        m_buttonOutputPath->Hide();
    }
    else
    {
        m_buttonOutputPath->SetBitmap( KiBitmapBundle( BITMAPS::small_folder ) );
        m_outputPath->Hide();
    }

    m_buttonDeselectAll->Connect( wxEVT_COMMAND_BUTTON_CLICKED,
                                  wxCommandEventHandler( DIALOG_DESTINATION::onDeselectAllClicked ), nullptr, this );

    m_includeJobs->Connect( wxEVT_CHECKLISTBOX,
                           wxCommandEventHandler( DIALOG_DESTINATION::onIncludeJobsCheck ), nullptr, this );

    SetupStandardButtons();
}


void DIALOG_DESTINATION::onOutputPathBrowseClicked( wxCommandEvent& event )
{
    // The GUI runs jobs from the project directory, so that is where relative paths resolve
    wxString projectPath = Prj().GetProjectPath();

    // Expand the same way JOBS_OUTPUT_FOLDER and JOBS_OUTPUT_ARCHIVE do so the picker opens where output lands
    wxString current = ExpandTextVars( m_textCtrlOutputPath->GetValue(), &Prj(), INTERNAL );
    current = ExpandEnvVarSubstitutions( current, &Prj() );

    wxFileName fname( current );
    fname.MakeAbsolute( projectPath );

    FILEDLG_HOOK_RELATIVE_PATH customize( RELATIVE_PATH_CONTEXT::JOBSET_DESTINATION );
    wxFileDialog dlg( this, _( "Select output path" ), fname.GetPath(), fname.GetFullName(),
                      JobsetDestinationTypeInfos[m_destination->m_type].fileWildcard,
                      wxFD_OVERWRITE_PROMPT | wxFD_SAVE );

    if( !projectPath.IsEmpty() )
        dlg.SetCustomizeHook( customize );

    KIPLATFORM::UI::AllowNetworkFileSystems( &dlg );

    if( dlg.ShowModal() != wxID_OK )
        return;

    wxString path = dlg.GetPath();

    if( m_destination->m_type == JOBSET_DESTINATION_T::ARCHIVE )
    {
        wxFileName fn( path );

        if( fn.GetExt().IsEmpty() )
            fn.SetExt( FILEEXT::ArchiveFileExtension );

        path = fn.GetFullPath();
    }

    path = NormalizePathForProject( path, &Pgm().GetLocalEnvVariables(), projectPath,
                                    !projectPath.IsEmpty() && customize.GetUseRelativePath() );

    m_textCtrlOutputPath->SetValue( path );
}


void DIALOG_DESTINATION::onDeselectAllClicked(wxCommandEvent& event)
{
    for( size_t idx = 0; idx < m_includeJobs->GetCount(); ++idx )
        m_includeJobs->Check( idx, false );

    event.Skip();
}


void DIALOG_DESTINATION::onIncludeJobsCheck(wxCommandEvent& event)
{
    int clickedIndex = event.GetInt();

    bool newCheckedState = m_includeJobs->IsChecked( clickedIndex );

    wxArrayInt currentSelections;
    m_includeJobs->GetSelections( currentSelections );

    for( size_t i = 0; i < currentSelections.GetCount(); i++ )
        m_includeJobs->Check( currentSelections[i], newCheckedState );

    event.Skip();
}


bool DIALOG_DESTINATION::TransferDataFromWindow()
{
    wxString outputPath = m_textCtrlOutputPath->IsShown() ? m_textCtrlOutputPath->GetValue()
                                                          : m_outputPath->GetPath();

    outputPath.Trim().Trim( false );

    if( outputPath.IsEmpty() )
    {
        DisplayErrorMessage( this, _( "Output path cannot be empty" ) );
        return false;
    }

    wxArrayInt selectedItems;
    m_includeJobs->GetCheckedItems( selectedItems );

    // Update the only job map
    m_destination->m_only.clear();

    if( selectedItems.size() < m_includeJobs->GetCount() )
    {
        for( int i : selectedItems )
        {
            if( m_onlyMap.contains( i ) )
                m_destination->m_only.emplace_back( m_onlyMap[i] );
        }
    }

    m_destination->m_outputHandler->SetOutputPath( outputPath );

    if( m_destination->m_type == JOBSET_DESTINATION_T::ARCHIVE )
    {
        JOBS_OUTPUT_ARCHIVE* archive = static_cast<JOBS_OUTPUT_ARCHIVE*>( m_destination->m_outputHandler.get() );

        archive->SetFormat( JOBS_OUTPUT_ARCHIVE::FORMAT::ZIP );
    }

    m_destination->SetDescription( m_textCtrlDescription->GetValue() );

    return true;
}


bool DIALOG_DESTINATION::TransferDataToWindow()
{
    m_textCtrlDescription->SetValue( m_destination->GetDescription() );

    if( m_textCtrlOutputPath->IsShown() )
        m_textCtrlOutputPath->SetValue( m_destination->m_outputHandler->GetOutputPath() );
    else
        m_outputPath->SetPath( m_destination->m_outputHandler->GetOutputPath() );

    wxArrayString    arrayStr;
    std::vector<int> selectedList;

    for( JOBSET_JOB& job : m_jobsFile->GetJobs() )
    {
        arrayStr.Add( wxString::Format( wxT( "%d.  %s" ),
                                        (int) arrayStr.size() + 1,
                                        job.GetDescription() ) );

        auto it = std::find_if( m_destination->m_only.begin(), m_destination->m_only.end(),
                                [&]( const wxString& only )
                                {
                                    if( only == job.m_id )
                                        return true;

                                    return false;
                                } );

        if( it != m_destination->m_only.end() )
            selectedList.emplace_back( arrayStr.size() - 1 );

        m_onlyMap.emplace( arrayStr.size() - 1, job.m_id );
    }

    if( arrayStr.size() != 0 )
    {
        m_includeJobs->InsertItems( arrayStr, 0 );

        if( selectedList.size() )
        {
            for( int idx : selectedList )
                m_includeJobs->Check( idx );
        }
        else
        {
            for( size_t idx = 0; idx < m_includeJobs->GetCount(); ++idx )
                m_includeJobs->Check( idx );
        }
    }

    m_choiceArchiveformat->AppendString( _( "Zip" ) );
    m_choiceArchiveformat->SetSelection( 0 );

    return true;
}
