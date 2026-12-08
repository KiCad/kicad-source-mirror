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

#include <wx/filedlg.h>
#include <wx/sizer.h>
#include <bitmaps/bitmaps_list.h>
#include <bitmaps/bitmap_types.h>
#include <widgets/std_bitmap_button.h>
#include <kiplatform/ui.h>
#include <common.h>

#include <widgets/wx_filepickerctrl.h>
#include <wx/filepicker.h>



WX_FILEPICKERCTRL::WX_FILEPICKERCTRL( wxWindow *parent, wxWindowID id, const wxString& path, const wxString& message,
                                      const wxString& wildcard, const wxPoint& pos, const wxSize& size, long style ) :
        wxPanel( parent, id, pos, size, style ),
        m_textCtrl( nullptr ),
        m_browseButton( nullptr ),
        m_pickerDialogTitle( message ),
        m_wildcard( wildcard )
{
    wxBoxSizer* bSizer;
    bSizer = new wxBoxSizer( wxHORIZONTAL );

    m_textCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );

    bSizer->Add( m_textCtrl, 1, wxALIGN_CENTER_VERTICAL, 5 );

    m_browseButton = new STD_BITMAP_BUTTON( this, wxID_ANY, wxNullBitmap );
    m_browseButton->SetToolTip( _( "Browse" ) );

    bSizer->Add( m_browseButton, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 2 );

    SetSizer( bSizer );

    m_browseButton->SetBitmap( KiBitmapBundle( BITMAPS::small_folder ) );

    m_browseButton->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( WX_FILEPICKERCTRL::onBrowseClicked ),
                             nullptr, this );

    // Will also get called after a browse, as we update the text control with whatever the browser returns
    m_textCtrl->Bind( wxEVT_TEXT,
            [this]( wxCommandEvent& event )
            {
                wxFileDirPickerEvent pickerEvent( wxEVT_FILEPICKER_CHANGED, this, m_windowId, m_textCtrl->GetValue() );
                wxPostEvent( this, pickerEvent );
                event.Skip();
            } );
}


WX_FILEPICKERCTRL::~WX_FILEPICKERCTRL()
{
    // Disconnect Events
    m_browseButton->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED,
                                wxCommandEventHandler( WX_FILEPICKERCTRL::onBrowseClicked ), nullptr, this );
}


void WX_FILEPICKERCTRL::SetupPathHandlers( const std::function<wxString( const wxString& aRawPath )>& aResolveFn,
                                           const wxString& aDefaultPath )
{
    m_resolveFn = aResolveFn;

    m_normalizeFn =
            [aDefaultPath]( const wxString& aAbsolutePath )
            {
                // Our default behavior is to use a relative path for things in the project, and an absolute path
                // for things outside the project.

                wxFileName fileName = wxFileName::DirName( aAbsolutePath );

                if( fileName.MakeRelativeTo( aDefaultPath ) && !fileName.GetFullPath().StartsWith( "../" ) )
                    return fileName.GetFullPath();
                else
                    return aAbsolutePath;
            };
}


void WX_FILEPICKERCTRL::SetupPathHandlers( const std::function<wxString( const wxString& aRawPath )>& aResolveFn,
                                      const std::function<wxString( const wxString& aAbsolutePath )>& aNormalizeFn )
{
    m_resolveFn = aResolveFn;
    m_normalizeFn = aNormalizeFn;
}


wxString WX_FILEPICKERCTRL::GetResolvedPath() const
{
    return m_resolveFn( GetPath() );
}


void WX_FILEPICKERCTRL::onBrowseClicked( wxCommandEvent& aEvent )
{
    wxString   current = m_resolveFn( GetPath() );
    wxFileName currentFn( current );
    int        style = 0;

    wxString   defaultDir = currentFn.GetPath();

    if( current.IsEmpty() )
    {
        wxFileName projectFn( m_resolveFn( "." ) );
        defaultDir = projectFn.GetPath();
    }
    else
    {
        defaultDir = currentFn.GetPath();
    }

    if( GetWindowStyle() & wxFLP_OPEN )
        style |= wxFD_OPEN;

    if( GetWindowStyle() & wxFLP_SAVE )
        style |= wxFD_SAVE;

    if( GetWindowStyle() & wxFLP_OVERWRITE_PROMPT )
        style |= wxFD_OVERWRITE_PROMPT;

    if( GetWindowStyle() & wxFLP_FILE_MUST_EXIST )
        style |= wxFD_FILE_MUST_EXIST;

    wxFileDialog fileDialog( this, m_pickerDialogTitle, defaultDir, currentFn.GetFullName(), m_wildcard, style );

    KIPLATFORM::UI::AllowNetworkFileSystems( &fileDialog );

    if( fileDialog.ShowModal() == wxID_CANCEL )
        return;

    m_textCtrl->SetValue( m_normalizeFn( fileDialog.GetPath() ) );
}


