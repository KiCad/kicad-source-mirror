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

#pragma once

#include <wx/panel.h>
#include <wx/textctrl.h>
#include <wx/filepicker.h>
#include <widgets/std_bitmap_button.h>


class KICOMMON_API WX_DIRPICKERCTRL : public wxPanel
{
public:
    WX_DIRPICKERCTRL( wxWindow *parent, wxWindowID id, const wxString& path = wxEmptyString,
                      const wxString& message = wxEmptyString, const wxPoint& pos = wxDefaultPosition,
                      const wxSize& size = wxDefaultSize, long style = wxDIRP_DEFAULT_STYLE );

    ~WX_DIRPICKERCTRL() override;

    /**
     * Sets up the picker control with Resolve and Normalize functions.
     * @param aResolveFn takes a relative path potentially with variable references and returns an absolute,
     *                   fully-resolved path.
     * @param aNormalizeFn takes what the user typed (or what the wxDirDlg returned, which will be absolute),
     *                     and normalizes it.  Normally this means making it relative to the project.
     */
    void SetupPathHandlers( const std::function<wxString( const wxString& aRawPath )>& aResolveFn,
                            const std::function<wxString( const wxString& aRawPath )>& aNormalizeFn );

    /**
     * Sets up the resolver with a standard NormalizeFn which relativizes the path to @aDefaultPath.
     *
     * @param aResolveFn
     * @param aDefaultPath
     */
    void SetupPathHandlers( const std::function<wxString( const wxString& aRawPath )>& aResolveFn,
                            const wxString& aDefaultPath );

    void HideBrowseButton() { m_browseButton->Hide(); }

    void SetPath( const wxString& aPath ) { m_textCtrl->SetValue( aPath ); }
    wxString GetPath() const              { return m_textCtrl->GetValue(); }

    wxString GetResolvedPath() const;

private:
    void onBrowseClicked( wxCommandEvent& aEvent );

private:
    wxTextCtrl*         m_textCtrl;
    STD_BITMAP_BUTTON*  m_browseButton;
    wxString            m_pickerDialogTitle;

    std::function<wxString( const wxString& aRawPath )> m_resolveFn;
    std::function<wxString( const wxString& aRawPath )> m_normalizeFn;
};

