/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2014 Jean-Pierre Charras, jp.charras at wanadoo.fr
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

#include <pgm_base.h>
#include <common.h>
#include <confirm.h>
#include <kiplatform/io.h>
#include <eda_doc.h>
#include <embedded_files.h>
#include <gestfich.h>
#include <settings/common_settings.h>

#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/mimetype.h>
#include <wx/uri.h>


//  Mime type extensions (PDF files are not considered here)
static wxMimeTypesManager*  mimeDatabase;
static const wxFileTypeInfo EDAfallbacks[] =
{
    wxFileTypeInfo( wxT( "text/html" ),
                    wxT( "wxhtml %s" ),
                    wxT( "wxhtml %s" ),
                    wxT( "html document (from KiCad)" ),
                    wxT( "htm" ),
                    wxT( "html" ),wxNullPtr ),

    wxFileTypeInfo( wxT( "application/sch" ),
                    wxT( "eeschema %s" ),
                    wxT( "eeschema -p %s" ),
                    wxT( "sch document (from KiCad)" ),
                    wxT( "sch" ),
                    wxT( "SCH" ), wxNullPtr ),

    // must terminate the table with this!
    wxFileTypeInfo()
};


bool GetAssociatedDocument( wxWindow* aParent, const wxString& aDocName, PROJECT* aProject,
                            SEARCH_STACK* aPaths, std::vector<EMBEDDED_FILES*> aFilesStack )
{
    wxString      docname;
    wxString      fullfilename;
    wxString      msg;
    wxString      command;
    bool          embedded = false;
    bool          success = false;

    // Replace before resolving as we might have a URL in a variable
    docname = ResolveUriByEnvVars( aDocName, aProject );

    // We don't want the wx error message about not being able to open the URI
    {
        wxURI     uri( docname );
        wxLogNull logNo; // Disable log messages

        if( uri.HasScheme() )
        {
            wxString scheme = uri.GetScheme().Lower();

            if( scheme != FILEEXT::KiCadUriPrefix )
            {
                if( wxLaunchDefaultBrowser( docname ) )
                    return true;
            }
            else
            {
                if( aFilesStack.empty() )
                {
                    wxLogTrace( wxT( "KICAD_EMBED" ), wxT( "No EMBEDDED_FILES object provided for kicad_embed URI" ) );
                    return false;
                }

                if( !docname.starts_with( FILEEXT::KiCadUriPrefix + "://" ) )
                {
                    wxLogTrace( wxT( "KICAD_EMBED" ), wxT( "Invalid kicad_embed URI '%s'" ), docname );
                    return false;
                }

                docname = docname.Mid( wxString( FILEEXT::KiCadUriPrefix + "://" ).length() );

                // It's a "stack" stored in a std::vector.  Search from the back.
                int        ii = (int) aFilesStack.size() - 1;
                wxFileName temp_file = aFilesStack[ii--]->GetTemporaryFileName( docname, true );

                while( !temp_file.IsOk() && ii >= 0 )
                    temp_file = aFilesStack[ii--]->GetTemporaryFileName( docname, true );

                if( !temp_file.IsOk() )
                {
                    wxLogTrace( wxT( "KICAD_EMBED" ), wxT( "Failed to get temp file '%s' for kicad_embed URI" ),
                                docname );
                    return false;
                }

                wxLogTrace( wxT( "KICAD_EMBED" ), wxT( "Opening embedded file '%s' as '%s'" ), docname,
                            temp_file.GetFullPath() );

                docname = temp_file.GetFullPath();
                embedded = true;
            }
        }
    }

#ifdef __WINDOWS__
    docname.Replace( UNIX_STRING_DIR_SEP, WIN_STRING_DIR_SEP );
#else
    docname.Replace( WIN_STRING_DIR_SEP, UNIX_STRING_DIR_SEP );
#endif

    // Compute the full file name
    if( wxIsAbsolutePath( docname ) || aPaths == nullptr )
    {
        fullfilename = docname;
    }
    else if( wxFileName::FileExists( docname ) )
    {
        // If the file exists, this is a trivial case: return it as-is.  The name can be an absolute path
        // or a relative path such as ../<filename>.
        fullfilename = docname;
    }
    else
    {
        fullfilename = aPaths->FindValidPath( docname );
    }

    wxString extension;

#ifdef __WINDOWS__
    extension = wxT( ".*" );
#endif

    if( wxIsWild( fullfilename ) )
    {
        fullfilename = wxFileSelector( _( "Documentation File" ), wxPathOnly( fullfilename ), fullfilename,
                                       extension, wxFileSelectorDefaultWildcardStr, wxFD_OPEN, aParent );

        if( fullfilename.IsEmpty() )
            return false;
    }

    if( !wxFileExists( fullfilename ) )
    {
        msg.Printf( _( "Documentation file '%s' not found." ), docname );
        DisplayErrorMessage( aParent, msg );
        return false;
    }

    wxFileName currentFileName( fullfilename );

    // Use wxWidgets to resolve any "." and ".." in the path
    fullfilename = currentFileName.GetAbsolutePath();

    wxString file_ext = currentFileName.GetExt();

    if( file_ext.Lower() == wxT( "pdf" ) )
    {
        success = OpenPDF( fullfilename );
        return success;
    }

    if( KIPLATFORM::IO::IsExtensionDangerous( file_ext ) )
    {
        // Most of these will be executables, scripts, etc., for which "Run..." is reasonably generic.

        if( !IsOK( aParent, wxString::Format( _( "Run '%s'?" ), currentFileName.GetFullName() ) ) )
        {
            if( embedded )
            {
                // For hygeine, don't leave executable file in embedded file cache
                KIPLATFORM::IO::DisableFileExecution( currentFileName.GetFullPath() );
            }

            return false;
        }
    }

    /* Try to launch some browser (useful under linux) */
    wxFileType* filetype;

    wxString    type;
    filetype = wxTheMimeTypesManager->GetFileTypeFromExtension( file_ext );

    if( !filetype )       // 2nd attempt.
    {
        mimeDatabase = new wxMimeTypesManager;
        mimeDatabase->AddFallbacks( EDAfallbacks );
        filetype = mimeDatabase->GetFileTypeFromExtension( file_ext );
        delete mimeDatabase;
        mimeDatabase = nullptr;
    }

    if( filetype )
    {
        wxFileType::MessageParameters params( fullfilename, type );

        success = filetype->GetOpenCommand( &command, params );
        delete filetype;

        if( success )
            success = wxExecute( command );
    }

    if( !success )
    {
        msg.Printf( _( "Unknown MIME type for documentation file '%s'" ), fullfilename );
        DisplayErrorMessage( aParent, msg );
    }

    return success;
}
