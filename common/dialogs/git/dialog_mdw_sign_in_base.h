///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6a)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#pragma once

#include <wx/artprov.h>
#include <wx/xrc/xmlres.h>
#include <wx/intl.h>
#include "dialog_shim.h"
#include <wx/string.h>
#include <wx/stattext.h>
#include <wx/gdicmn.h>
#include <wx/font.h>
#include <wx/colour.h>
#include <wx/settings.h>
#include <wx/textctrl.h>
#include <wx/sizer.h>
#include <wx/statline.h>
#include <wx/button.h>
#include <wx/dialog.h>

///////////////////////////////////////////////////////////////////////////

///////////////////////////////////////////////////////////////////////////////
/// Class DIALOG_MDW_SIGN_IN_BASE
///////////////////////////////////////////////////////////////////////////////
class DIALOG_MDW_SIGN_IN_BASE : public DIALOG_SHIM
{
	private:

	protected:
		wxStaticText* m_intro;
		wxStaticText* m_reason;
		wxStaticText* m_usernameLabel;
		wxTextCtrl* m_usernameCtrl;
		wxStaticText* m_passwordLabel;
		wxTextCtrl* m_passwordCtrl;
		wxStaticLine* m_staticline;
		wxStdDialogButtonSizer* m_sdbSizer;
		wxButton* m_sdbSizerOK;
		wxButton* m_sdbSizerCancel;

	public:

		DIALOG_MDW_SIGN_IN_BASE( wxWindow* parent, wxWindowID id = wxID_ANY, const wxString& title = _("Sign In"), const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxSize( -1,-1 ), long style = wxDEFAULT_DIALOG_STYLE|wxRESIZE_BORDER );

		~DIALOG_MDW_SIGN_IN_BASE();

};

