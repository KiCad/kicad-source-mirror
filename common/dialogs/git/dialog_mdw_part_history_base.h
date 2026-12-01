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
#include <dialogs/git/panel_mdw_versions.h>
#include <wx/gdicmn.h>
#include <wx/font.h>
#include <wx/colour.h>
#include <wx/settings.h>
#include <wx/string.h>
#include <wx/sizer.h>
#include <wx/button.h>
#include <wx/dialog.h>

///////////////////////////////////////////////////////////////////////////

///////////////////////////////////////////////////////////////////////////////
/// Class DIALOG_MDW_PART_HISTORY_BASE
///////////////////////////////////////////////////////////////////////////////
class DIALOG_MDW_PART_HISTORY_BASE : public DIALOG_SHIM
{
	private:

	protected:
		PANEL_MDW_VERSIONS* m_versions;
		wxStdDialogButtonSizer* m_sdbSizer;
		wxButton* m_sdbSizerCancel;

	public:

		DIALOG_MDW_PART_HISTORY_BASE( wxWindow* parent, wxWindowID id = wxID_ANY, const wxString& title = _("Part History"), const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxSize( -1,-1 ), long style = wxDEFAULT_DIALOG_STYLE|wxRESIZE_BORDER );

		~DIALOG_MDW_PART_HISTORY_BASE();

};

