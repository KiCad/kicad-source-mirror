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

#include <wx/dirdlg.h>
#include <wx/gbsizer.h>
#include <wx/anybutton.h>
#include <bitmaps/bitmaps_list.h>
#include <bitmaps/bitmap_types.h>
#include <widgets/std_bitmap_button.h>
#include <kiplatform/ui.h>
#include <common.h>

#include <widgets/wx_dirpickerctrl.h>
#include <wx/filepicker.h>


WX_DIRPICKERCTRL::WX_DIRPICKERCTRL( wxWindow *parent, wxWindowID id, const wxString& path, const wxString& message,
                                    const wxPoint& pos, const wxSize& size, long style ) :
        wxPanel( parent, id, pos, size, style ),
        m_textCtrl( nullptr ),
        m_browseButton( nullptr ),
        m_pickerDialogTitle( message )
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

#ifdef __WXOSX_MAC__
    m_pickerDialogTitle = _( "Select Output Folder" );
#else
    m_pickerDialogTitle = _( "Select Output Directory" );
#endif

    m_browseButton->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( WX_DIRPICKERCTRL::onBrowseClicked ),
                             nullptr, this );
}


WX_DIRPICKERCTRL::~WX_DIRPICKERCTRL()
{
    // Disconnect Events
    m_browseButton->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( WX_DIRPICKERCTRL::onBrowseClicked ),
                                nullptr, this );
}


void WX_DIRPICKERCTRL::SetupPathHandlers( const std::function<wxString( const wxString& aRawPath )>& aResolveFn,
                                      const wxString& aDefaultPath )
{
    m_resolveFn = aResolveFn;

    m_normalizeFn =
            [aDefaultPath]( const wxString& aAbsolutePath )
            {
                // Historically we used to ask the user if they wanted a relative path, but having an absolute path
                // into the project is of exceedingly limited value, so we now just silently convert.
                wxFileName dirName = wxFileName::DirName( aAbsolutePath );

                if( dirName.MakeRelativeTo( aDefaultPath ) )
                    return dirName.GetFullPath();
                else
                    return aAbsolutePath;
            };
}


void WX_DIRPICKERCTRL::SetupPathHandlers( const std::function<wxString( const wxString& aRawPath )>& aResolveFn,
                                      const std::function<wxString( const wxString& aAbsolutePath )>& aNormalizeFn )
{
    m_resolveFn = aResolveFn;
    m_normalizeFn = aNormalizeFn;
}


wxString WX_DIRPICKERCTRL::GetResolvedPath() const
{
    return m_resolveFn( GetPath() );
}


void WX_DIRPICKERCTRL::onBrowseClicked( wxCommandEvent& aEvent )
{
    wxString current = m_resolveFn( GetPath() );
    int      style = 0;

    if( GetWindowStyle() & wxDIRP_DIR_MUST_EXIST )
        style |= wxDD_DIR_MUST_EXIST;

    if( GetWindowStyle() & wxDIRP_CHANGE_DIR )
        style |= wxDD_CHANGE_DIR;

    wxDirDialog dirDialog( this, m_pickerDialogTitle, current, style );

    KIPLATFORM::UI::AllowNetworkFileSystems( &dirDialog );

    if( dirDialog.ShowModal() == wxID_CANCEL )
        return;

    m_textCtrl->SetValue( m_normalizeFn( dirDialog.GetPath() ) );
}


