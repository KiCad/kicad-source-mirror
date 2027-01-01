/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2015 Jean-Pierre Charras, jp.charras at wanadoo.fr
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

#include <map>
#include <core/utf8.h>
#include <sch_draw_panel.h>
#include <common.h>
#include <confirm.h>
#include <kiface_base.h>
#include <project.h>
#include <math/vector2wx.h>
#include <string_utils.h>
#include <trace_helpers.h>
#include <wildcards_and_files_ext.h>
#include <wx_filename.h>
#include <tool/tool_manager.h>
#include <project_sch.h>
#include <sch_edit_frame.h>
#include <sch_io/sch_io.h>
#include <sch_io/sch_io_mgr.h>
#include <sch_io/kicad_legacy/sch_io_kicad_legacy.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_view.h>
#include <sch_painter.h>
#include <schematic.h>
#include <dialogs/dialog_sheet_properties.h>
#include <tool/actions.h>

#include <wx/clipbrd.h>
#include <wx/dcmemory.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/richmsgdlg.h>

#include <advanced_config.h>
#include <pgm_base.h>
#include <libraries/symbol_library_adapter.h>
#include <eeschema_settings.h>
#include <settings/settings_manager.h>

#include "printing/sch_printout.h"


namespace
{

bool confirmIfGUI( SCH_EDIT_FRAME* aFrame, const wxString& aMessage )
{
    return !aFrame || IsOK( aFrame, aMessage );
}


bool confirmLoad( SCH_EDIT_FRAME* aFrame, const wxString& aTitle, const wxString& aMessage, const wxString& aDetail,
                  const wxString& aOkLabel, const wxString& aCancelLabel )
{
    if( !aFrame )
        return true;

    KICAD_MESSAGE_DIALOG dlg( aFrame, aMessage, aTitle,
                              wxOK | wxCANCEL | wxCANCEL_DEFAULT | wxCENTER | wxICON_QUESTION );

    if( !aDetail.IsEmpty() )
        dlg.SetExtendedMessage( aDetail );

    if( !aOkLabel.IsEmpty() || !aCancelLabel.IsEmpty() )
    {
        dlg.SetOKCancelLabels(
                KICAD_MESSAGE_DIALOG::ButtonLabel( aOkLabel.IsEmpty() ? _( "OK" ) : aOkLabel ),
                KICAD_MESSAGE_DIALOG::ButtonLabel( aCancelLabel.IsEmpty() ? _( "Cancel" ) : aCancelLabel ) );
    }

    return dlg.ShowModal() != wxID_CANCEL;
}


bool confirmCaseSensitiveIfGUI( SCH_EDIT_FRAME* aFrame, const wxString& aName )
{
    if( !aFrame )
        return true;

    wxString msg = wxString::Format( _( "The file name '%s' can cause issues with an existing file name\n"
                                        "already defined in the schematic on systems that support case\n"
                                        "insensitive file names.  This will cause issues if you copy this\n"
                                        "project to an operating system that supports case insensitive file\n"
                                        "names.\n\nDo you wish to continue?" ),
                                     aName );

    wxRichMessageDialog dlg( aFrame, msg, _( "Warning" ), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION );
    dlg.ShowCheckBox( _( "Do not show this message again." ) );
    dlg.SetYesNoLabels( wxMessageDialog::ButtonLabel( _( "Create New Sheet" ) ),
                        wxMessageDialog::ButtonLabel( _( "Cancel" ) ) );

    // The generic dialog ignores Escape when Yes/No carry custom labels
    dlg.SetEscapeId( wxID_NO );

    if( dlg.ShowModal() != wxID_YES )
        return false;

    if( EESCHEMA_SETTINGS* cfg = aFrame->eeconfig() )
        cfg->m_Appearance.show_sheet_filename_case_sensitivity_dialog = !dlg.IsCheckBoxChecked();

    return true;
}


void reportError( SCH_EDIT_FRAME* aFrame, wxString* aError, const wxString& aMessage,
                  const wxString& aDetail = wxEmptyString )
{
    if( aError )
        *aError = aMessage;

    if( !aFrame )
        return;

    if( aDetail.IsEmpty() )
        DisplayError( aFrame, aMessage );
    else
        DisplayErrorMessage( aFrame, aMessage, aDetail );
}

} // namespace


static void initSheet( SCHEMATIC& aSchematic, SCH_SHEET* aSheet,
                       const wxString& aNewFilename, SCH_SCREEN* aParentScreen,
                       EESCHEMA_SETTINGS* aSettings );

static bool loadSheetFromFile( SCHEMATIC& aSchematic, SCH_SHEET* aSheet,
                               const SCH_SHEET_PATH& aParentPath,
                               const wxString& aFileName, bool aSkipRecursionCheck,
                               bool aSkipLibCheck, SCH_EDIT_FRAME* aFrame, wxString* aError,
                               const wxString& aCopiedFrom );

static bool allowCaseSensitiveFileNameClashes( SCHEMATIC& aSchematic, const wxString& aOldName,
                                               const wxString& aSchematicFileName,
                                               SCH_EDIT_FRAME* aFrame );


static bool checkSheetForRecursion( SCHEMATIC& aSchematic, SCH_SHEET* aSheet,
                                    const SCH_SHEET_PATH& aParentPath, wxString* aError )
{
    wxASSERT( aSheet );

    SCH_SHEET_LIST schematicSheets = aSchematic.Hierarchy();
    SCH_SHEET_LIST loadedSheets( aSheet );  // This is the schematicSheets of the loaded file.

    wxString destFilePath = aParentPath.LastScreen()->GetFileName();

    if( destFilePath.IsEmpty() )
    {
        // If file is unsaved then there can't (yet) be any recursion.
        return false;
    }

    // A new root's default name is relative, which TestForRecursion resolves, and asserting here would open a
    // debug message box inside the paste tool's coroutine
    if( schematicSheets.TestForRecursion( loadedSheets, destFilePath ) )
    {
        if( aError )
        {
            aError->Printf( _( "The sheet changes cannot be made because the destination sheet already "
                               "has the sheet '%s' or one of its subsheets as a parent somewhere in the "
                               "schematic hierarchy." ),
                            destFilePath );
        }

        return true;
    }

    return false;
}


bool SCH_EDIT_FRAME::CheckSheetForRecursion( SCH_SHEET* aSheet, SCH_SHEET_PATH* aCurrentSheet )
{
    wxASSERT( aSheet && aCurrentSheet );

    wxString error;

    if( checkSheetForRecursion( Schematic(), aSheet, *aCurrentSheet, &error ) )
    {
        DisplayError( this, error );
        return true;
    }

    return false;
}


static wxString projectNameForInstances( SCHEMATIC& aSchematic )
{
    wxString name = aSchematic.Project().GetProjectName();

    if( name.IsEmpty() )
    {
        if( SCH_SCREEN* rootScreen = aSchematic.RootScreen() )
            name = wxFileName( rootScreen->GetFileName() ).GetName();
    }

    if( name.IsEmpty() )
        name = wxS( "noname" );

    return name;
}


static bool checkForNoFullyDefinedLibIds( SCH_SHEET* aSheet, wxString* aMessage )
{
    wxASSERT( aSheet && aSheet->GetScreen() );

    SCH_SCREENS newScreens( aSheet );

    if( newScreens.HasNoFullyDefinedLibIds() )
    {
        if( aMessage )
        {
            aMessage->Printf( _( "The schematic '%s' has not had its symbol library links remapped "
                                 "to the symbol library table.  The project this schematic belongs to "
                                 "must first be remapped before it can be imported into the current "
                                 "project." ),
                              aSheet->GetScreen()->GetFileName() );
        }

        return true;
    }

    return false;
}


bool SCH_EDIT_FRAME::checkForNoFullyDefinedLibIds( SCH_SHEET* aSheet )
{
    wxString msg;

    if( ::checkForNoFullyDefinedLibIds( aSheet, &msg ) )
    {
        DisplayInfoMessage( this, msg );
        return true;
    }

    return false;
}


void SCH_EDIT_FRAME::InitSheet( SCH_SHEET* aSheet, const wxString& aNewFilename )
{
    initSheet( Schematic(), aSheet, aNewFilename, GetScreen(), eeconfig() );
}


static void initSheet( SCHEMATIC& aSchematic, SCH_SHEET* aSheet,
                       const wxString& aNewFilename, SCH_SCREEN* aParentScreen,
                       EESCHEMA_SETTINGS* aSettings )
{
    SCH_SCREEN* newScreen = new SCH_SCREEN( &aSchematic );
    aSheet->SetScreen( newScreen );
    newScreen->SetContentModified();
    newScreen->SetFileName( aNewFilename );

    if( !aSettings || !aParentScreen )
        return;

    if( aSettings->m_PageSettings.export_paper )
        newScreen->SetPageSettings( aParentScreen->GetPageSettings() );

    const TITLE_BLOCK& tb1 = aParentScreen->GetTitleBlock();
    TITLE_BLOCK        tb2 = newScreen->GetTitleBlock();

    if( aSettings->m_PageSettings.export_revision )
        tb2.SetRevision( tb1.GetRevision() );

    if( aSettings->m_PageSettings.export_date )
        tb2.SetDate( tb1.GetDate() );

    if( aSettings->m_PageSettings.export_title )
        tb2.SetTitle( tb1.GetTitle() );

    if( aSettings->m_PageSettings.export_company )
        tb2.SetCompany( tb1.GetCompany() );

    if( aSettings->m_PageSettings.export_comment1 )
        tb2.SetComment( 0, tb1.GetComment( 0 ) );

    if( aSettings->m_PageSettings.export_comment2 )
        tb2.SetComment( 1, tb1.GetComment( 1 ) );

    if( aSettings->m_PageSettings.export_comment3 )
        tb2.SetComment( 2, tb1.GetComment( 2 ) );

    if( aSettings->m_PageSettings.export_comment4 )
        tb2.SetComment( 3, tb1.GetComment( 3 ) );

    if( aSettings->m_PageSettings.export_comment5 )
        tb2.SetComment( 4, tb1.GetComment( 4 ) );

    if( aSettings->m_PageSettings.export_comment6 )
        tb2.SetComment( 5, tb1.GetComment( 5 ) );

    if( aSettings->m_PageSettings.export_comment7 )
        tb2.SetComment( 6, tb1.GetComment( 6 ) );

    if( aSettings->m_PageSettings.export_comment8 )
        tb2.SetComment( 7, tb1.GetComment( 7 ) );

    if( aSettings->m_PageSettings.export_comment9 )
        tb2.SetComment( 8, tb1.GetComment( 8 ) );

    newScreen->SetTitleBlock( tb2 );
}


bool ChangeSheetFile( SCHEMATIC& aSchematic, const SCH_SHEET_PATH& aParentPath, SCH_SHEET* aSheet,
                      const wxString& aNewFilename, bool* aClearAnnotationNewItems, bool* aIsUndoable,
                      const wxString* aSourceSheetFilename, SCH_EDIT_FRAME* aFrame, TOOL_MANAGER* aToolManager,
                      wxString* aError )
{
    const bool wasFileless = !aSheet->HasSchematicFile();

    bool clearAnnotation = false;
    bool undoable = true;

    auto finish = [&]( bool aOk ) -> bool
    {
        if( aClearAnnotationNewItems )
            *aClearAnnotationNewItems = aOk ? clearAnnotation : false;

        if( aIsUndoable )
            *aIsUndoable = aOk ? undoable : true;

        return aOk;
    };

    auto fail = [&]( const wxString& aMessage, const wxString& aDetail = wxEmptyString ) -> bool
    {
        reportError( aFrame, aError, aMessage, aDetail );
        return finish( false );
    };

    auto cancel = [&]() -> bool
    {
        if( aError )
            *aError = _( "The sheet file change was cancelled." );

        return finish( false );
    };

    if( aNewFilename.IsEmpty() )
    {
        if( aError )
            *aError = _( "A sheet with a file cannot have its file removed." );

        return finish( false );
    }

    wxString   msg;
    PROJECT&   project = aSchematic.Project();

    // Resolve text variables before touching disk. The field keeps the raw text for portability.
    wxFileName  sheetFileName( ExpandTextVars( aNewFilename, &project, INTERNAL ) );
    SCH_SCREEN* currentScreen = aParentPath.LastScreen();

    if( !currentScreen )
        return fail( _( "The parent sheet has no schematic file." ) );

    // SCH_SCREEN file names are always absolute.
    wxFileName currentScreenFileName = currentScreen->GetFileName();
    wxFileName screenFileName( sheetFileName );

    if( !screenFileName.Normalize( FN_NORMALIZE_FLAGS | wxPATH_NORM_ENV_VARS,
                                   currentScreenFileName.GetPath() ) )
    {
        msg = wxString::Format( _( "Cannot normalize new sheet schematic file path:\n"
                                   "'%s'\n"
                                   "against parent sheet schematic file path:\n"
                                   "'%s'." ),
                                sheetFileName.GetPath(),
                                currentScreenFileName.GetPath() );
        return fail( msg );
    }

    wxString newAbsoluteFilename = screenFileName.GetFullPath();
    newAbsoluteFilename.Replace( wxT( "\\" ), wxT( "/" ) );

    if( !allowCaseSensitiveFileNameClashes( aSchematic, aSheet->GetFileName(), newAbsoluteFilename,
                                            aFrame ) )
    {
        return cancel();
    }

    SCH_SHEET_LIST fullHierarchy = aSchematic.Hierarchy();

    bool        renameFile = false;
    bool        loadFromFile = false;
    bool        isExistingSheet = false;
    bool        oldScreenHeld = false;
    wxString    copiedFrom;
    SCH_SCREEN* useScreen = nullptr;
    SCH_SCREEN* oldScreen = nullptr;

    // Search for a schematic file already in use in the hierarchy or on disk
    if( !aSchematic.Root().SearchHierarchy( newAbsoluteFilename, &useScreen ) )
    {
        loadFromFile = wxFileExists( newAbsoluteFilename );

        wxLogTrace( tracePathsAndFiles, "\n    Sheet requested file '%s', %s",
                                        newAbsoluteFilename,
                                        loadFromFile ? "found" : "not found" );
    }

    if( aSheet->GetScreen() == nullptr )
    {
        // New sheet with no screen yet
        if( useScreen || loadFromFile )
        {
            clearAnnotation = true;

            if( !confirmIfGUI( aFrame,
                               wxString::Format( _( "'%s' already exists." ), sheetFileName.GetFullName() )
                                       + wxT( "\n\n" )
                                       + wxString::Format( _( "Link '%s' to this file?" ), newAbsoluteFilename ) ) )
            {
                return cancel();
            }
        }
        else if( aSourceSheetFilename && !aSourceSheetFilename->IsEmpty() )
        {
            // Design block / sheet import -- copy source file to destination
            loadFromFile = true;

            if( !wxCopyFile( *aSourceSheetFilename, newAbsoluteFilename, false ) )
            {
                msg.Printf( _( "Failed to copy schematic file '%s' to destination '%s'." ),
                            *aSourceSheetFilename,
                            newAbsoluteFilename );
                return fail( msg );
            }

            copiedFrom = *aSourceSheetFilename;
        }
        else
        {
            initSheet( aSchematic, aSheet, newAbsoluteFilename, currentScreen,
                       GetAppSettings<EESCHEMA_SETTINGS>( "eeschema" ) );

            // This would have been skipped during initial creation if the sheet
            // was created with an empty filename
            SCH_SHEET_PATH newPath = aParentPath;
            newPath.push_back( aSheet );

            if( newPath.GetPageNumber().IsEmpty() )
                newPath.SetPageNumber( aSchematic.Hierarchy().GetNextPageNumber() );
        }
    }
    else
    {
        // Existing sheet
        isExistingSheet = true;

        wxString oldAbsoluteFilename = aSheet->GetScreen()->GetFileName();
        oldAbsoluteFilename.Replace( wxT( "\\" ), wxT( "/" ) );

        if( newAbsoluteFilename.Cmp( oldAbsoluteFilename ) != 0 )
        {
            // Sheet file name changes cannot be undone
            undoable = false;

            if( useScreen || loadFromFile )
            {
                clearAnnotation = true;
                oldScreen = aSheet->GetScreen();

                if( !confirmIfGUI( aFrame, wxString::Format( _( "Change '%s' link from '%s' to '%s'?" ),
                                                             newAbsoluteFilename,
                                                             aSheet->GetFileName(),
                                                             sheetFileName.GetFullName() )
                                      + wxT( "\n\n" )
                                      + _( "This action cannot be undone." ) ) )
                {
                    return cancel();
                }

                if( loadFromFile )
                {
                    if( oldScreen )
                    {
                        oldScreen->IncRefCount();
                        oldScreenHeld = true;
                    }

                    aSheet->SetScreen( nullptr );
                }
            }
            else
            {
                // Save current content to new file name
                if( aSheet->GetScreenCount() > 1 )
                {
                    if( !confirmIfGUI( aFrame, wxString::Format( _( "Create new file '%s' with contents of '%s'?" ),
                                                                 sheetFileName.GetFullName(),
                                                                 aSheet->GetFileName() )
                                          + wxT( "\n\n" )
                                          + _( "This action cannot be undone." ) ) )
                    {
                        return cancel();
                    }
                }

                renameFile = true;
            }
        }

        if( renameFile )
        {
            IO_RELEASER<SCH_IO> pi( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );

            // Only update the screen filename when this is the sole user
            if( aSheet->GetScreenCount() <= 1 )
                aSheet->GetScreen()->SetFileName( newAbsoluteFilename );

            try
            {
                pi->SaveSchematicFile( newAbsoluteFilename, aSheet, &aSchematic );
            }
            catch( const IO_ERROR& ioe )
            {
                msg = wxString::Format( _( "Error occurred saving schematic file '%s'." ), newAbsoluteFilename );

                if( aFrame )
                {
                    aFrame->SetMsgPanel( wxEmptyString, wxString::Format( _( "Failed to save schematic '%s'" ),
                                                                          newAbsoluteFilename ) );
                }

                return fail( msg, ioe.What() );
            }

            // Shared screen needs reload to maintain correct reference counting
            if( aSheet->GetScreenCount() > 1 )
            {
                oldScreen = aSheet->GetScreen();
                aSheet->SetScreen( nullptr );
                loadFromFile = true;
            }
        }
    }

    SCH_SHEET_PATH currentSheet = aParentPath;

    if( useScreen )
    {
        // Recursion test with a temporary sheet
        std::unique_ptr<SCH_SHEET> tmpSheet = std::make_unique<SCH_SHEET>( &aSchematic );
        tmpSheet->GetField( FIELD_T::SHEET_FILENAME )->SetText( sheetFileName.GetFullPath() );
        tmpSheet->SetScreen( useScreen );

        wxString recursionError;

        if( checkSheetForRecursion( aSchematic, tmpSheet.get(), currentSheet, &recursionError ) )
        {
            if( !recursionError.IsEmpty() )
                return fail( recursionError );

            return finish( false );
        }

        aSheet->SetScreen( useScreen );

        SCH_SHEET_LIST sheetHierarchy( aSheet );
        sheetHierarchy.AddNewSymbolInstances( currentSheet, projectNameForInstances( aSchematic ) );
        sheetHierarchy.AddNewSheetInstances( currentSheet,
                                             fullHierarchy.GetLastVirtualPageNumber() );
    }
    else if( loadFromFile )
    {
        bool restoreSheet = false;

        if( isExistingSheet )
        {
            restoreSheet = true;
            currentSheet.LastScreen()->Remove( aSheet );
        }

        wxString loadError;
        bool     loaded = loadSheetFromFile( aSchematic, aSheet, currentSheet, newAbsoluteFilename,
                                             false, true, aFrame, &loadError, copiedFrom );
        bool     recursion = loaded
                             && checkSheetForRecursion( aSchematic, aSheet, currentSheet, &loadError );

        if( !loaded || recursion )
        {
            if( recursion && !loadError.IsEmpty() )
            {
                if( aFrame )
                    DisplayError( aFrame, loadError );

                if( aError )
                    *aError = loadError;
            }

            if( restoreSheet )
            {
                if( oldScreen )
                    aSheet->SetScreen( oldScreen );

                if( oldScreenHeld )
                {
                    oldScreen->DecRefCount();

                    if( oldScreen->GetRefCount() == 0 )
                        delete oldScreen;

                    oldScreenHeld = false;
                }

                currentSheet.LastScreen()->Append( aSheet );
            }

            return finish( false );
        }

        if( restoreSheet )
            currentSheet.LastScreen()->Append( aSheet );

        if( oldScreenHeld )
        {
            oldScreen->DecRefCount();

            if( oldScreen->GetRefCount() == 0 )
                delete oldScreen;

            oldScreenHeld = false;
        }
    }

    if( wasFileless && !aSheet->IsNew() )
        undoable = false;

    if( aFrame )
        aFrame->RecalculateConnections( nullptr, GLOBAL_CLEANUP );
    else
        aSchematic.RecalculateConnections( nullptr, GLOBAL_CLEANUP, aToolManager );

    SCH_SHEET_LIST repairedList;
    repairedList.BuildSheetList( &aSchematic.Root(), true );

    return finish( true );
}


bool SCH_EDIT_FRAME::ChangeSheetFile( SCH_SHEET* aSheet, const wxString& aNewFilename,
                                      bool* aClearAnnotationNewItems, bool* aIsUndoable,
                                      const wxString* aSourceSheetFilename )
{
    wxString error;

    return ::ChangeSheetFile( Schematic(), GetCurrentSheet(), aSheet, aNewFilename,
                              aClearAnnotationNewItems, aIsUndoable, aSourceSheetFilename,
                              this, nullptr, &error );
}


static bool loadSheetFromFile( SCHEMATIC& aSchematic, SCH_SHEET* aSheet,
                               const SCH_SHEET_PATH& aParentPath,
                               const wxString& aFileName, bool aSkipRecursionCheck,
                               bool aSkipLibCheck, SCH_EDIT_FRAME* aFrame, wxString* aError,
                               const wxString& aCopiedFrom )
{
    wxASSERT( aSheet );

    wxString    msg;
    bool        libTableChanged = false;

    auto fail = [&]( const wxString& aMessage, const wxString& aDetail = wxEmptyString ) -> bool
    {
        reportError( aFrame, aError, aMessage, aDetail );
        return false;
    };

    PROJECT& project = aSchematic.Project();

    SCH_IO_MGR::SCH_FILE_T schFileType = SCH_IO_MGR::GuessPluginTypeFromSchPath( aFileName );

    if( schFileType == SCH_IO_MGR::SCH_FILE_UNKNOWN )
        schFileType = SCH_IO_MGR::SCH_KICAD;

    IO_RELEASER<SCH_IO> pi( SCH_IO_MGR::FindPlugin( schFileType ) );
    std::unique_ptr< SCH_SHEET> tmpSheet = std::make_unique<SCH_SHEET>( &aSchematic );

    // This will cause the sheet UUID to be set to the UUID of the aSheet argument.  This is
    // required to ensure all of the sheet paths in any sub-sheets are correctly generated when
    // using the temporary SCH_SHEET object that the file is loaded into..
    const_cast<KIID&>( tmpSheet->m_Uuid ) = aSheet->m_Uuid;

    wxFileName fileName( aFileName );

    if( !fileName.IsAbsolute() && !fileName.MakeAbsolute() )
    {
        return fail( wxString::Format( "Cannot make file name '%s' path absolute.", aFileName ) );
    }

    wxString fullFilename = fileName.GetFullPath();

    // The caller owns the sheet a plugin returns here, so name the context. An importer that can
    // only adopt a whole document into the schematic cannot satisfy that and refuses instead.
    std::map<std::string, UTF8> loadProps;
    loadProps["hierarchical_sheet_load"] = "1";

    try
    {
        if( aSheet->GetScreen() != nullptr )
        {
            tmpSheet.reset( pi->LoadSchematicFile( fullFilename, &aSchematic, nullptr, &loadProps ) );
        }
        else
        {
            tmpSheet->SetFileName( fullFilename );
            pi->LoadSchematicFile( fullFilename, &aSchematic, tmpSheet.get(), &loadProps );
        }

        if( !pi->GetError().IsEmpty() )
        {
            msg = _( "The entire schematic could not be loaded.  Errors occurred attempting "
                     "to load hierarchical sheet schematics." );

            if( !confirmLoad( aFrame, _( "Schematic Load Error" ), msg, pi->GetError(),
                              _( "Use partial schematic" ), wxEmptyString ) )
            {
                if( aError )
                    *aError = msg;

                return false;
            }
        }
    }
    catch( const IO_ERROR& ioe )
    {
        msg.Printf( _( "Error loading schematic '%s'." ), fullFilename );

        if( aFrame )
            aFrame->SetMsgPanel( wxEmptyString, wxString::Format( _( "Failed to load '%s'." ), fullFilename ) );

        return fail( msg, ioe.What() );
    }

    // If the loaded schematic is in a different folder from the current project and
    // it contains hierarchical sheets, the hierarchical sheet paths need to be updated.
    //
    // Additionally, we need to make all backing screens absolute paths be in the current project
    // path not the source path.
    if( fileName.GetPathWithSep() != project.GetProjectPath() )
    {
        SCH_SHEET_LIST loadedSheets( tmpSheet.get() );

        for( const SCH_SHEET_PATH& sheetPath : loadedSheets )
        {
            // Skip the loaded sheet since the user already determined if the file path should
            // be relative or absolute.
            if( sheetPath.size() == 1 )
                continue;

            wxString lastSheetPath = project.GetProjectPath();

            for( unsigned i = 1; i < sheetPath.size(); i++ )
            {
                SCH_SHEET* sheet = sheetPath.at( i );
                wxCHECK2( sheet, continue );

                SCH_SCREEN* screen = sheet->GetScreen();
                wxCHECK2( screen, continue );

                // Use the screen file name which should always be absolute.
                wxFileName loadedSheetFileName = screen->GetFileName();
                wxCHECK2( loadedSheetFileName.IsAbsolute(), continue );

                wxFileName tmp = loadedSheetFileName;
                wxString sheetFileName;

                if( tmp.MakeRelativeTo( lastSheetPath ) )
                    sheetFileName = tmp.GetFullPath();
                else
                    sheetFileName = loadedSheetFileName.GetFullPath();

                sheetFileName.Replace( wxT( "\\" ), wxT( "/" ) );
                sheet->SetFileName( sheetFileName );
                lastSheetPath = loadedSheetFileName.GetPath();
            }
        }
    }

    SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &project );
    LIBRARY_TABLE* projectTable = adapter->ProjectTable().value_or( nullptr );

    SCH_SHEET_LIST loadedSheets( tmpSheet.get() );
    aSchematic.RefreshHierarchy();
    SCH_SHEET_LIST schematicSheets = aSchematic.Hierarchy();

    // Make sure any new sheet changes do not cause any recursion issues.
    if( !aSkipRecursionCheck )
    {
        wxString recursionError;

        if( checkSheetForRecursion( aSchematic, tmpSheet.get(), aParentPath, &recursionError ) )
        {
            if( !recursionError.IsEmpty() )
                return fail( recursionError );

            return false;
        }
    }

    {
        wxString libIdError;

        if( checkForNoFullyDefinedLibIds( tmpSheet.get(), &libIdError ) )
        {
            if( !libIdError.IsEmpty() && aFrame )
                DisplayInfoMessage( aFrame, libIdError );

            if( aError )
                *aError = libIdError;

            return false;
        }
    }

    // Make a valiant attempt to warn the user of all possible scenarios where there could
    // be broken symbol library links.
    wxArrayString    names;
    wxArrayString    newLibNames;
    SCH_SCREENS      newScreens( tmpSheet.get() );   // All screens associated with the import.
    SCH_SCREENS      prjScreens( &aSchematic.Root() );

    newScreens.GetLibNicknames( names );

    const wxString okLabel = _( "Continue Load" );
    const wxString cancelLabel = _( "Cancel Load" );

    // Prior to schematic file format 20221002, all symbol instance data was saved in the root
    // sheet so loading a hierarchical sheet that is not the root sheet will have no symbol
    // instance data.  Give the user a chance to go back and save the project that contains this
    // hierarchical sheet so the symbol instance data will be correct on load.
    if( ( tmpSheet->GetScreen()->GetFileFormatVersionAtLoad() < 20221002 )
        && tmpSheet->GetScreen()->GetSymbolInstances().empty() )
    {
        msg = _( "There are hierarchical sheets in the loaded schematic file from an older "
                 "file version resulting in  missing symbol instance data.  This will "
                 "result in all of the symbols in the loaded schematic to use either the "
                 "default instance setting or fall back to the library symbol settings.  "
                 "Loading the project that uses this schematic file and saving to the "
                 "latest file version will resolve this issue.\n\n"
                 "Do you wish to continue?" );

        if( !confirmLoad( aFrame, _( "Continue Load Schematic" ), msg, wxEmptyString, okLabel, cancelLabel ) )
        {
            if( aError )
                *aError = msg;

            return false;
        }
    }

    if( !aSkipLibCheck && !prjScreens.HasSchematic( fullFilename ) )
    {
        if( fileName.GetPathWithSep() == project.GetProjectPath() )
        {
            // A schematic in the current project path that isn't part of the current project.
            // It's possible the user copied this schematic from another project so the library
            // links may not be available.  Even this is check is no guarantee that all symbol
            // library links are valid but it's better than nothing.
            for( const wxString& name : names )
            {
                if( !PROJECT_SCH::SymbolLibAdapter( &project )->HasLibrary( name ) )
                    newLibNames.Add( name );
            }

            if( !newLibNames.IsEmpty() )
            {
                msg = _( "There are library names in the selected schematic that are missing "
                         "from the current project library table.  This may result in broken "
                         "symbol library references for the loaded schematic.\n\n"
                         "Do you wish to continue?" );

                if( !confirmLoad( aFrame, _( "Continue Load Schematic" ), msg, wxEmptyString,
                                  okLabel, cancelLabel ) )
                {
                    if( aError )
                        *aError = msg;

                    return false;
                }
            }
        }
        else if( fileName.GetPathWithSep() != project.GetProjectPath() && projectTable )
        {
            // A schematic loaded from a path other than the current project path.

            // If there are symbol libraries in the imported schematic that are not in the
            // symbol library table of this project, there could be a lot of broken symbol
            // library links.  Attempt to add the missing libraries to the project symbol
            // library table.
            wxArrayString    duplicateLibNames;

            for( const wxString& name : names )
            {
                if( !PROJECT_SCH::SymbolLibAdapter( &project )->HasLibrary( name ) )
                    newLibNames.Add( name );
                else
                    duplicateLibNames.Add( name );
            }

            wxFileName symLibTableFn( fileName.GetPath(), FILEEXT::SymbolLibraryTableFileName );
            LIBRARY_TABLE table( symLibTableFn, LIBRARY_TABLE_SCOPE::PROJECT );

            // If there are any new or duplicate libraries, check to see if it's possible that
            // there could be any missing libraries that would cause broken symbol library links.
            if( !newLibNames.IsEmpty() || !duplicateLibNames.IsEmpty() )
            {
                if( !symLibTableFn.Exists() || !symLibTableFn.IsFileReadable() )
                {
                    msg = _( "The selected file was created as part of a different project.  "
                             "Linking the file to this project may result in missing or "
                             "incorrect symbol library references.\n\n"
                             "Do you wish to continue?" );

                    if( !confirmLoad( aFrame, _( "Continue Load Schematic" ), msg, wxEmptyString,
                                      okLabel, cancelLabel ) )
                    {
                        if( aError )
                            *aError = msg;

                        return false;
                    }
                }
                else
                {
                    if( !table.IsOk() )
                    {
                        msg.Printf( _( "Error loading the symbol library table '%s'." ),
                                    symLibTableFn.GetFullPath() );
                        return fail( msg, table.ErrorDescription() );
                    }
                }
            }

            // Check to see if any of the symbol libraries found in the appended schematic do
            // not exist in the current project are missing from the appended project symbol
            // library table.
            if( !newLibNames.IsEmpty() )
            {
                bool missingLibNames = table.Rows().empty();

                if( !missingLibNames )
                {
                    for( const wxString& newLibName : newLibNames )
                    {
                        if( !table.HasRow( newLibName ) )
                        {
                            missingLibNames = true;
                            break;
                        }
                    }
                }

                if( missingLibNames )
                {
                    msg = _( "There are symbol library names in the selected schematic that "
                             "are missing from the selected schematic project library table.  "
                             "This may result in broken symbol library references.\n\n"
                             "Do you wish to continue?" );

                    if( !confirmLoad( aFrame, _( "Continue Load Schematic" ), msg, wxEmptyString,
                                      okLabel, cancelLabel ) )
                    {
                        if( aError )
                            *aError = msg;

                        return false;
                    }
                }
            }

            // The library name already exists in the current project.  Check to see if the
            // duplicate name is the same library in the current project.  If it's not, it's
            // most likely that the symbol library links will be broken.
            if( !duplicateLibNames.IsEmpty() && !table.Rows().empty() )
            {
                bool libNameConflict = false;

                for( const wxString& duplicateLibName : duplicateLibNames )
                {
                    const LIBRARY_TABLE_ROW* thisRow = nullptr;
                    const LIBRARY_TABLE_ROW* otherRow = nullptr;

                    if( adapter->HasLibrary( duplicateLibName ) )
                        thisRow = *adapter->GetRow( duplicateLibName );

                    if( table.HasRow( duplicateLibName ) )
                        otherRow = *table.Row( duplicateLibName );

                    // It's in the global library table so there is no conflict.
                    if( thisRow && !otherRow )
                        continue;

                    if( !thisRow || !otherRow )
                        continue;

                    wxString thisURI = LIBRARY_MANAGER::GetFullURI( thisRow, true );
                    wxString otherURI = LIBRARY_MANAGER::GetFullURI( otherRow, false );

                    if( otherURI.Contains( "${KIPRJMOD}" ) || otherURI.Contains( "$(KIPRJMOD)" ) )
                    {
                        // Resolve KIPRJMOD against the imported schematic's directory.
                        otherURI.Replace( wxS( "${KIPRJMOD}" ), fileName.GetPath() );
                        otherURI.Replace( wxS( "$(KIPRJMOD)" ), fileName.GetPath() );
                        wxFileName otherUriFileName( otherURI );
                        otherURI = otherUriFileName.GetFullPath();
                    }

                    if( !LIBRARY_MANAGER::UrisAreEquivalent( thisURI, otherURI ) )
                    {
                        libNameConflict = true;
                        break;
                    }
                }

                if( libNameConflict )
                {
                    msg = _( "A duplicate library name that references a different library exists "
                             "in the current library table.  This conflict cannot be resolved and "
                             "may result in broken symbol library references.\n\n"
                             "Do you wish to continue?" );

                    if( !confirmLoad( aFrame, _( "Continue Load Schematic" ), msg, wxEmptyString,
                                      okLabel, cancelLabel ) )
                    {
                        if( aError )
                            *aError = msg;

                        return false;
                    }
                }
            }

            // All (most?) of the possible broken symbol library link cases are covered.  Map the
            // new appended schematic project symbol library table entries to the current project
            // symbol library table.
            if( !newLibNames.IsEmpty() && !table.Rows().empty() )
            {
                for( const wxString& libName : newLibNames )
                {
                    if( !table.HasRow( libName ) || adapter->HasLibrary( libName ) )
                    {
                        continue;
                    }

                    LIBRARY_TABLE_ROW* row = *table.Row( libName );

                    // Don't expand environment variable because KIPRJMOD will not be correct
                    // for a different project.
                    wxString uri = LIBRARY_MANAGER::GetFullURI( row, false );

                    if( uri.Contains( "${KIPRJMOD}" ) || uri.Contains( "$(KIPRJMOD)" ) )
                    {
                        uri.Replace( wxS( "${KIPRJMOD}" ), fileName.GetPath() );
                        uri.Replace( wxS( "$(KIPRJMOD)" ), fileName.GetPath() );
                        wxFileName newLib( uri );
                        uri = newLib.GetFullPath();
                    }
                    else
                    {
                        uri = LIBRARY_MANAGER::GetFullURI( row, true );
                    }

                    // Add the library from the imported project to the current project
                    // symbol library table.

                    LIBRARY_TABLE_ROW& newRow = projectTable->InsertRow();

                    newRow.SetNickname( libName );
                    newRow.SetURI( uri );
                    newRow.SetType( row->Type() );
                    newRow.SetDescription( row->Description() );
                    newRow.SetOptions( row->Options() );

                    libTableChanged = true;
                }
            }
        }
    }

    SCH_SCREEN* newScreen = tmpSheet->GetScreen();

    if( !newScreen )
        return fail( _( "No screen defined for sheet." ) );

    if( libTableChanged && projectTable )
    {
        projectTable->Save().map_error(
                [&]( const LIBRARY_ERROR& libError )
                {
                    reportError( aFrame, nullptr, _( "Error saving library table." ),
                                 libError.message );
                } );
    }

    // Make the best attempt to set the symbol instance data for the loaded schematic.
    if( newScreen->GetFileFormatVersionAtLoad() < 20221002 )
    {
        if( !newScreen->GetSymbolInstances().empty() )
        {
            // If the loaded schematic is a root sheet for another project, update the symbol
            // instances.
            loadedSheets.UpdateSymbolInstanceData( newScreen->GetSymbolInstances());
        }
    }

    newScreen->MigrateSimModels();

    if( aSheet->GetScreen() )
    {
        // Project screens come first so that only the loaded items get new UUIDs.
        prjScreens.AddScreens( tmpSheet.get() );
        prjScreens.ReplaceDuplicateTimeStamps();
    }

    // A design block is shared between projects, so the variants of its source project stay behind
    if( wxFileName( aCopiedFrom ).GetPath().EndsWith( wxString( "." ) + FILEEXT::KiCadDesignBlockPathExtension ) )
    {
        for( const wxString& variant : newScreen->GetVariantNames() )
            newScreen->DeleteVariant( variant );
    }

    // Attempt to create new symbol instances using the instance data loaded above.
    loadedSheets.AddNewSymbolInstances( aParentPath, projectNameForInstances( aSchematic ), true );

    // Add new sheet instance data.
    loadedSheets.AddNewSheetInstances( aParentPath, schematicSheets.GetLastVirtualPageNumber() );

    // It is finally safe to add or append the imported schematic.
    bool adoptedScreen = false;

    if( aSheet->GetScreen() == nullptr )
    {
        aSheet->SetScreen( newScreen );
        adoptedScreen = true;
    }
    else
    {
        aSheet->GetScreen()->Append( newScreen );
    }

    if( adoptedScreen )
    {
        // Sheet instances were created against the temporary sheet, so the placement record for
        // this sheet in the destination hierarchy is still missing.
        SCH_SHEET_PATH newPath = aParentPath;
        newPath.push_back( aSheet );

        if( newPath.GetPageNumber().IsEmpty() )
        {
            aSchematic.RefreshHierarchy();
            newPath.SetPageNumber( aSchematic.Hierarchy().GetNextPageNumber() );
        }
    }

    SCH_SCREENS allProjectScreens( &aSchematic.Root() );
    allProjectScreens.ReplaceDuplicateTimeStamps();

    return true;
}


bool SCH_EDIT_FRAME::LoadSheetFromFile( SCH_SHEET* aSheet, SCH_SHEET_PATH* aCurrentSheet,
                                        const wxString& aFileName, bool aSkipRecursionCheck,
                                        bool aSkipLibCheck )
{
    wxASSERT( aSheet && aCurrentSheet );

    wxString error;

    return loadSheetFromFile( Schematic(), aSheet, *aCurrentSheet, aFileName, aSkipRecursionCheck,
                              aSkipLibCheck, this, &error, aSheet->GetScreen() ? aFileName : wxString() );
}


bool SCH_EDIT_FRAME::EditSheetProperties( SCH_SHEET* aSheet, SCH_SHEET_PATH* aHierarchy,
                                          bool* aIsUndoable, bool* aClearAnnotationNewItems,
                                          bool* aUpdateHierarchyNavigator,
                                          wxString* aSourceSheetFilename )
{
    if( aSheet == nullptr || aHierarchy == nullptr )
        return false;

    // Get the new texts
    DIALOG_SHEET_PROPERTIES dlg( this, aSheet, aIsUndoable, aClearAnnotationNewItems,
                                 aUpdateHierarchyNavigator, aSourceSheetFilename );

    if( dlg.ShowModal() == wxID_CANCEL )
        return false;

    m_toolManager->ProcessEvent( EVENTS::SelectedItemsModified );

    return true;
}


class PRINT_TITLEBLOCK_CONTEXT
{
public:
    PRINT_TITLEBLOCK_CONTEXT( SCH_EDIT_FRAME* aFrame, bool aPrintTitleBlock ) :
            m_frame( aFrame )
    {
        m_originalValue = m_frame->eeconfig()->m_Printing.title_block;
        m_frame->eeconfig()->m_Printing.title_block = aPrintTitleBlock;
    }

    ~PRINT_TITLEBLOCK_CONTEXT()
    {
        m_frame->eeconfig()->m_Printing.title_block = m_originalValue;
    }

private:
    SCH_EDIT_FRAME*  m_frame;
    bool             m_originalValue;
};


void SCH_EDIT_FRAME::DrawCurrentSheetToClipboard()
{
    wxRect       drawArea;
    BASE_SCREEN* screen = GetScreen();

    drawArea.SetSize( ToWxSize( GetPageSizeIU() ) );

    // Calculate a reasonable dc size, in pixels, and the dc scale to fit
    // the drawings into the dc size
    // scale is the ratio resolution (in PPI) / internal units
    double ppi = 300;   // Use 300 pixels per inch to create bitmap images on start
    double inch2Iu = 1000.0 * schIUScale.IU_PER_MILS;
    double scale = ppi / inch2Iu;

    wxSize dcsize = drawArea.GetSize();

    int maxdim = std::max( dcsize.x, dcsize.y );

    // the max size in pixels of the bitmap used to build the sheet copy
    const int maxbitmapsize = 5600;

    while( int( maxdim * scale ) > maxbitmapsize )
    {
        ppi = ppi / 1.5;
        scale = ppi / inch2Iu;
    }

    dcsize.x *= scale;
    dcsize.y *= scale;

    // Set draw offset, zoom... to values needed to draw in the memory DC
    // after saving initial values:
    VECTOR2I tmp_startvisu = screen->m_StartVisu;
    VECTOR2I old_org = screen->m_DrawOrg;
    screen->m_DrawOrg.x = screen->m_DrawOrg.y = 0;
    screen->m_StartVisu.x = screen->m_StartVisu.y = 0;

    wxMemoryDC dc;
    wxBitmap image( dcsize );
    dc.SelectObject( image );
    dc.Clear();

    GRResetPenAndBrush( &dc );
    GRForceBlackPen( false );
    dc.SetUserScale( scale, scale );

    SCH_RENDER_SETTINGS* cfg = GetRenderSettings();

    cfg->SetPrintDC( &dc );

    // Init the color of the layer actually used to print the drawing sheet:
    cfg->SetLayerColor( LAYER_DRAWINGSHEET, cfg->GetLayerColor( LAYER_SCHEMATIC_DRAWINGSHEET ) );

    cfg->SetDefaultFont( eeconfig()->m_Appearance.default_font );

    try
    {
        dc.SetUserScale( 1.0, 1.0 );
        SCH_PRINTOUT printout( this, wxEmptyString );

        // Ensure title block will be when printed on clipboard, regardless of the current Cairo print option
        PRINT_TITLEBLOCK_CONTEXT raii( this, true );

        if( !printout.PrintPage( GetScreen(), cfg->GetPrintDC(), false ) )
            wxLogMessage( _( "Cannot create the schematic image") );
    }
    catch( ... )
    {
        wxLogMessage( "printout internal error" );
    }

    // Deselect Bitmap from DC before using the bitmap
    dc.SelectObject( wxNullBitmap );

    {
        wxLogNull doNotLog; // disable logging of failed clipboard actions

        if( wxTheClipboard->Open() )
        {
            // This data objects are held by the clipboard, so do not delete them in the app.
            wxBitmapDataObject* clipbrd_data = new wxBitmapDataObject( image );
            wxTheClipboard->SetData( clipbrd_data );
            wxTheClipboard->Flush(); // Allow data to be available after closing KiCad
            wxTheClipboard->Close();
        }
    }

    GRForceBlackPen( false );

    screen->m_StartVisu = tmp_startvisu;
    screen->m_DrawOrg   = old_org;
}


static bool allowCaseSensitiveFileNameClashes( SCHEMATIC& aSchematic, const wxString& aOldName,
                                               const wxString& aSchematicFileName,
                                               SCH_EDIT_FRAME* aFrame )
{
    if( !aFrame )
        return true;

    SCH_SHEET_LIST sheets = aSchematic.Hierarchy();
    wxFileName     fn = aSchematicFileName;

    wxCHECK( fn.IsAbsolute(), false );

    auto can_cause_issues = [&]() -> bool
    {
        wxFileName lhs;
        wxFileName rhs = aSchematicFileName;
        wxFileName old = aOldName;
        wxString   oldLower = old.GetFullName().Lower();
        wxString   rhsLower = rhs.GetFullName().Lower();
        wxString   lhsLower;

        size_t     count = 0;

        wxCHECK( rhs.IsAbsolute(), false );

        for( SCH_SHEET_PATH& sheet : sheets )
        {
            lhs = sheet.LastScreen()->GetFileName();

            if( lhs.GetPath() != rhs.GetPath() )
                continue;

            lhsLower = lhs.GetFullName().Lower();

            if( lhsLower == rhsLower && lhs.GetFullName() != rhs.GetFullName() )
                count++;
        }

        // If we are renaming a sheet that is only used once, then we are not going to cause
        // a case sensitivity issue.
        if( oldLower == rhsLower )
            return count > 1;

        return count > 0;
    };

    EESCHEMA_SETTINGS* settings = aFrame->eeconfig();

    if( settings && settings->m_Appearance.show_sheet_filename_case_sensitivity_dialog
        && can_cause_issues() )
    {
        return confirmCaseSensitiveIfGUI( aFrame, fn.GetName() );
    }

    return true;
}


bool SCH_EDIT_FRAME::AllowCaseSensitiveFileNameClashes( const wxString& aOldName,
                                                        const wxString& aSchematicFileName )
{
    return allowCaseSensitiveFileNameClashes( Schematic(), aOldName, aSchematicFileName, this );
}
