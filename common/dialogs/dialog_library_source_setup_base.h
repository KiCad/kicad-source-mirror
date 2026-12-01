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
#include <wx/choice.h>
#include <wx/textctrl.h>
#include <wx/sizer.h>
#include <wx/button.h>
#include <wx/bitmap.h>
#include <wx/image.h>
#include <wx/icon.h>
#include <wx/statline.h>
#include <wx/dialog.h>

///////////////////////////////////////////////////////////////////////////

///////////////////////////////////////////////////////////////////////////////
/// Class DIALOG_LIBRARY_SOURCE_SETUP_BASE
///////////////////////////////////////////////////////////////////////////////
class DIALOG_LIBRARY_SOURCE_SETUP_BASE : public DIALOG_SHIM
{
	private:

	protected:
		wxStaticText* m_backendLabel;
		wxChoice* m_backendChoice;
		wxStaticText* m_locatorLabel;
		wxTextCtrl* m_locatorCtrl;
		wxStaticText* m_nameLabel;
		wxTextCtrl* m_nameCtrl;
		wxStaticText* m_prefixLabel;
		wxTextCtrl* m_prefixCtrl;
		wxStaticText* m_usernameLabel;
		wxTextCtrl* m_usernameCtrl;
		wxStaticText* m_passwordLabel;
		wxTextCtrl* m_passwordCtrl;
		wxButton* m_testButton;
		wxStaticText* m_statusText;
		wxStaticLine* m_staticline;
		wxStdDialogButtonSizer* m_sdbSizer;
		wxButton* m_sdbSizerOK;
		wxButton* m_sdbSizerCancel;

		// Virtual event handlers, override them in your derived class
		virtual void OnLocatorKillFocus( wxFocusEvent& event ) { event.Skip(); }
		virtual void OnLoginText( wxCommandEvent& event ) { event.Skip(); }
		virtual void OnTestConnection( wxCommandEvent& event ) { event.Skip(); }


	public:

		DIALOG_LIBRARY_SOURCE_SETUP_BASE( wxWindow* parent, wxWindowID id = wxID_ANY, const wxString& title = _("Set Up Team Library"), const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxSize( -1,-1 ), long style = wxDEFAULT_DIALOG_STYLE|wxRESIZE_BORDER );

		~DIALOG_LIBRARY_SOURCE_SETUP_BASE();

};

