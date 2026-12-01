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
#include <wx/statline.h>
#include <wx/checkbox.h>
#include <wx/filepicker.h>
#include <wx/button.h>
#include <wx/bitmap.h>
#include <wx/image.h>
#include <wx/icon.h>
#include <wx/dialog.h>

///////////////////////////////////////////////////////////////////////////

///////////////////////////////////////////////////////////////////////////////
/// Class DIALOG_WORKSPACE_CONFIG_BASE
///////////////////////////////////////////////////////////////////////////////
class DIALOG_WORKSPACE_CONFIG_BASE : public DIALOG_SHIM
{
	private:

	protected:
		wxStaticText* m_backendLabel;
		wxChoice* m_backendChoice;
		wxStaticText* m_workspaceIdLabel;
		wxTextCtrl* m_workspaceIdCtrl;
		wxStaticText* m_bindingLabel;
		wxTextCtrl* m_bindingCtrl;
		wxStaticText* m_noFieldsNote;
		wxStaticText* m_authLabel;
		wxStaticLine* m_authLine;
		wxCheckBox* m_sshKeyCheck;
		wxFilePickerCtrl* m_sshKeyPicker;
		wxStaticText* m_usernameLabel;
		wxTextCtrl* m_usernameCtrl;
		wxStaticText* m_passwordLabel;
		wxTextCtrl* m_passwordCtrl;
		wxButton* m_testButton;
		wxButton* m_findProduct;
		wxStaticText* m_statusText;
		wxStaticLine* m_staticline;
		wxStdDialogButtonSizer* m_sdbSizer;
		wxButton* m_sdbSizerOK;
		wxButton* m_sdbSizerCancel;

		// Virtual event handlers, override them in your derived class
		virtual void OnBackendChoice( wxCommandEvent& event ) { event.Skip(); }
		virtual void OnBindingTextChanged( wxCommandEvent& event ) { event.Skip(); }
		virtual void OnSSHKeyCheck( wxCommandEvent& event ) { event.Skip(); }
		virtual void OnLoginText( wxCommandEvent& event ) { event.Skip(); }
		virtual void OnTestConnection( wxCommandEvent& event ) { event.Skip(); }
		virtual void OnFindProduct( wxCommandEvent& event ) { event.Skip(); }


	public:

		DIALOG_WORKSPACE_CONFIG_BASE( wxWindow* parent, wxWindowID id = wxID_ANY, const wxString& title = _("Configure Design Workspace"), const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxSize( -1,-1 ), long style = wxDEFAULT_DIALOG_STYLE|wxRESIZE_BORDER );

		~DIALOG_WORKSPACE_CONFIG_BASE();

};

