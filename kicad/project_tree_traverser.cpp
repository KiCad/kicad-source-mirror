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

#include "project_tree_traverser.h"
#include "kicad_manager_frame.h"
#include "project_template.h"
#include <kiway.h>
#include <kiway_mail.h>
#include <pgm_base.h>
#include <project/project_file.h>
#include <project/project_local_settings.h>
#include <settings/common_settings.h>
#include <settings/settings_manager.h>
#include <gestfich.h>
#include <confirm.h>
#include <string_utils.h>
#include <richio.h>
#include <wildcards_and_files_ext.h>

#include <filesystem>


PROJECT_TREE_TRAVERSER::PROJECT_TREE_TRAVERSER( KICAD_MANAGER_FRAME* aFrame,
                                                const wxString& aSrcProjectDirPath,
                                                const wxString& aSrcProjectName,
                                                const wxString& aNewProjectDirPath,
                                                const wxString& aNewProjectName ) :
        m_frame( aFrame ),
        m_projectDirPath( aSrcProjectDirPath ),
        m_projectName( aSrcProjectName ),
        m_newProjectDirPath( aNewProjectDirPath ),
        m_newProjectName( aNewProjectName ),
        m_newProjectDirPrefix( wxFileName::DirName( aNewProjectDirPath ).GetPathWithSep() )
{
}


wxDirTraverseResult PROJECT_TREE_TRAVERSER::OnFile( const wxString& aSrcFilePath )
{
    // Recursion guard for a Save As to a location inside the source project.
    if( aSrcFilePath.StartsWith( m_newProjectDirPrefix ) )
        return wxDIR_CONTINUE;

    wxFileName destFile( aSrcFilePath );
    wxString   ext = destFile.GetExt();
    bool       atRoot = destFile.GetPath() == m_projectDirPath;

    auto saveAs =
            [&]( KIWAY::FACE_T aFace )
            {
                if( KIFACE* kiface = m_frame->Kiway().KiFACE( aFace ) )
                {
                    kiface->SaveFileAs( m_projectDirPath, m_projectName, m_newProjectDirPath, m_newProjectName,
                                        aSrcFilePath, m_errors );
                    return;
                }

                if( !m_errors.empty() )
                    m_errors += "\n";

                m_errors += wxString::Format( _( "Cannot copy file '%s'." ), aSrcFilePath );
            };

    auto copyFile =
            [&]( const wxString& aDestFilePath )
            {
                if( !KiCopyFile( aSrcFilePath, aDestFilePath, m_errors ) || m_frame )
                    return;

                // wxCopyFile keeps the source mode, which leaves a read-only template's duplicate read-only
                std::error_code ec;
                std::filesystem::permissions( ToFsPath( aDestFilePath ), std::filesystem::perms::owner_write,
                                              std::filesystem::perm_options::add, ec );

                if( ec )
                {
                    if( !m_errors.empty() )
                        m_errors += "\n";

                    m_errors += wxString::Format( _( "Cannot make file '%s' writable." ), aDestFilePath );
                }
            };

    if( ext == FILEEXT::LegacyProjectFileExtension
      || ext == FILEEXT::ProjectFileExtension
      || ext == FILEEXT::ProjectLocalSettingsFileExtension )
    {
        wxString destPath = destFile.GetPath();

        if( destPath.StartsWith( m_projectDirPath ) )
        {
            destPath.Replace( m_projectDirPath, m_newProjectDirPath, false );
            destFile.SetPath( destPath );
        }

        if( destFile.GetName() == m_projectName )
        {
            destFile.SetName( m_newProjectName );

            if( atRoot && ext != FILEEXT::ProjectLocalSettingsFileExtension )
                m_newProjectFile = destFile;
        }

        if( ext == FILEEXT::LegacyProjectFileExtension )
        {
            // All paths in the settings file are relative so we can just do a straight copy
            copyFile( destFile.GetFullPath() );
        }
        else if( ext == FILEEXT::ProjectFileExtension )
        {
            PROJECT_FILE projectFile( aSrcFilePath );
            projectFile.LoadFromFile();
            projectFile.SaveAs( destFile.GetPath(), destFile.GetName() );
        }
        else if( ext == FILEEXT::ProjectLocalSettingsFileExtension )
        {
            PROJECT_LOCAL_SETTINGS projectLocalSettings( nullptr, aSrcFilePath,
                                                         Pgm().GetCommonSettings()->m_BoardOpacityDefaults );
            projectLocalSettings.LoadFromFile();
            projectLocalSettings.SaveAs( destFile.GetPath(), destFile.GetName() );
        }
    }
    else if( m_frame && ( ext == FILEEXT::KiCadSchematicFileExtension
             || ext == FILEEXT::KiCadSchematicFileExtension + FILEEXT::BackupFileSuffix
             || ext == FILEEXT::LegacySchematicFileExtension
             || ext == FILEEXT::LegacySchematicFileExtension + FILEEXT::BackupFileSuffix
             || ext == FILEEXT::SchematicSymbolFileExtension
             || ext == FILEEXT::LegacySymbolLibFileExtension
             || ext == FILEEXT::LegacySymbolDocumentFileExtension
             || ext == FILEEXT::KiCadSymbolLibFileExtension
             || ext == FILEEXT::NetlistFileExtension
             || destFile.GetName() == FILEEXT::SymbolLibraryTableFileName ) )
    {
        saveAs( KIWAY::FACE_SCH );
    }
    else if( m_frame && ( ext == FILEEXT::KiCadPcbFileExtension
             || ext == FILEEXT::KiCadPcbFileExtension + FILEEXT::BackupFileSuffix
             || ext == FILEEXT::LegacyPcbFileExtension
             || ext == FILEEXT::KiCadFootprintFileExtension
             || ext == FILEEXT::LegacyFootprintLibPathExtension
             || ext == FILEEXT::FootprintAssignmentFileExtension
             || destFile.GetName() == FILEEXT::FootprintLibraryTableFileName ) )
    {
        saveAs( KIWAY::FACE_PCB );
    }
    else if( m_frame && ext == FILEEXT::DrawingSheetFileExtension )
    {
        saveAs( KIWAY::FACE_PL_EDITOR );
    }
    else if( m_frame && ( ext == FILEEXT::GerberJobFileExtension
           || ext == FILEEXT::DrillFileExtension
             || FILEEXT::IsGerberFileExtension( ext ) ) )
    {
        saveAs( KIWAY::FACE_GERBVIEW );
    }
    else if( destFile.GetName().StartsWith( FILEEXT::LockFilePrefix )
             && ext == FILEEXT::LockFileExtension )
    {
        // Ignore lock files
    }
    else
    {
        // Everything we don't recognize just gets a straight copy.
        wxString  destPath = destFile.GetPathWithSep();
        wxString  destName = destFile.GetName();
        wxUniChar pathSep = wxFileName::GetPathSeparator();

        wxString srcProjectFootprintLib = pathSep + m_projectName + ".pretty" + pathSep;
        wxString newProjectFootprintLib = pathSep + m_newProjectName + ".pretty" + pathSep;

        if( destPath.StartsWith( m_projectDirPath ) )
            destPath.Replace( m_projectDirPath, m_newProjectDirPath, false );

        destPath.Replace( srcProjectFootprintLib, newProjectFootprintLib, true );

        if( destName == m_projectName && ext != wxT( "zip" ) /* don't rename archives */ )
        {
            // Template duplication has no frame and must keep the fixed names of its meta files
            wxFileName metaDir = wxFileName::DirName( m_newProjectDirPath );
            metaDir.AppendDir( METADIR );

            wxString        metaPath = metaDir.GetPathWithSep();
            std::error_code ec;
            bool            templateMeta = !m_frame
                                && ( destPath == metaPath
                                     || std::filesystem::equivalent( ToFsPath( destPath ), ToFsPath( metaPath ), ec ) );

            if( !templateMeta )
                destFile.SetName( m_newProjectName );
        }

        destFile.SetPath( destPath );

        copyFile( destFile.GetFullPath() );
    }

    return wxDIR_CONTINUE;
}


wxDirTraverseResult PROJECT_TREE_TRAVERSER::OnDir( const wxString& aSrcDirPath )
{
    wxUniChar pathSep = wxFileName::GetPathSeparator();

    // Skip the local-history git repository.
    wxFileName    srcDir = wxFileName::DirName( aSrcDirPath );
    wxArrayString dirs = srcDir.GetDirs();

    if( !dirs.IsEmpty() && dirs.Last() == wxS( ".history" ) )
        return wxDIR_IGNORE;

    // Recursion guard for a Save As to a location inside the source project.
    if( ( aSrcDirPath + pathSep ).StartsWith( m_newProjectDirPrefix ) )
        return wxDIR_IGNORE;

    wxFileName destDir( aSrcDirPath );
    wxString   destDirPath = destDir.GetPathWithSep();

    if( destDirPath.StartsWith( m_projectDirPath + pathSep )
      || destDirPath.StartsWith( m_projectDirPath + PROJECT_BACKUPS_DIR_SUFFIX ) )
    {
        destDirPath.Replace( m_projectDirPath, m_newProjectDirPath, false );
        destDir.SetPath( destDirPath );
    }

    if( destDir.GetName() == m_projectName )
    {
        if( destDir.GetExt() == "pretty" )
            destDir.SetName( m_newProjectName );
#if 0
        // WAYNE STAMBAUGH TODO:
        // If we end up with a symbol equivalent to ".pretty" we'll want to handle it here....
        else if( destDir.GetExt() == "sym_lib_dir_extension" )
            destDir.SetName( m_newProjectName );
#endif
    }

    if( !wxMkdir( destDir.GetFullPath() ) )
    {
        wxString msg;

        if( !m_errors.empty() )
            m_errors += "\n";

        msg.Printf( _( "Cannot copy folder '%s'." ), destDir.GetFullPath() );
        m_errors += msg;
    }

    return wxDIR_CONTINUE;
}
