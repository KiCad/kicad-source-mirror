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
class wxListView;

#include "dialog_shim.h"
#include <wx/string.h>
#include <wx/stattext.h>
#include <wx/gdicmn.h>
#include <wx/font.h>
#include <wx/colour.h>
#include <wx/settings.h>
#include <wx/hyperlink.h>
#include <wx/sizer.h>
#include <wx/listctrl.h>
#include <wx/textctrl.h>
#include <wx/button.h>
#include <wx/bitmap.h>
#include <wx/image.h>
#include <wx/icon.h>
#include <wx/dialog.h>

///////////////////////////////////////////////////////////////////////////

///////////////////////////////////////////////////////////////////////////////
/// Class DIALOG_MDW_DESIGN_RELEASE_BASE
///////////////////////////////////////////////////////////////////////////////
class DIALOG_MDW_DESIGN_RELEASE_BASE : public DIALOG_SHIM
{
	private:

	protected:
		wxStaticText* m_summary;
		wxStaticText* m_pendingLine;
		wxStaticText* m_reviewLine;
		wxHyperlinkCtrl* m_reviewLink;
		wxStaticText* m_ecoLine;
		wxListView* m_list;
		wxStaticText* m_noteLabel;
		wxTextCtrl* m_releaseNote;
		wxButton* m_exceptionButton;
		wxStdDialogButtonSizer* m_sdbSizer;
		wxButton* m_sdbSizerOK;
		wxButton* m_sdbSizerCancel;

	public:

		DIALOG_MDW_DESIGN_RELEASE_BASE( wxWindow* parent, wxWindowID id = wxID_ANY, const wxString& title = _("Release Design"), const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxSize( -1,-1 ), long style = wxDEFAULT_DIALOG_STYLE|wxRESIZE_BORDER );

		~DIALOG_MDW_DESIGN_RELEASE_BASE();

};

