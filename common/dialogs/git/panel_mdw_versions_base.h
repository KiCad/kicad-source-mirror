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
#include <wx/string.h>
#include <wx/stattext.h>
#include <wx/gdicmn.h>
#include <wx/font.h>
#include <wx/colour.h>
#include <wx/settings.h>
#include <wx/listctrl.h>
#include <wx/sizer.h>
#include <wx/panel.h>
#include <wx/splitter.h>
#include <wx/button.h>
#include <wx/bitmap.h>
#include <wx/image.h>
#include <wx/icon.h>

///////////////////////////////////////////////////////////////////////////

///////////////////////////////////////////////////////////////////////////////
/// Class PANEL_MDW_VERSIONS_BASE
///////////////////////////////////////////////////////////////////////////////
class PANEL_MDW_VERSIONS_BASE : public wxPanel
{
	private:

	protected:
		wxStaticText* m_versionsLabel;
		wxSplitterWindow* m_splitter;
		wxPanel* m_listPanel;
		wxListCtrl* m_list;
		wxStaticText* m_copyStatus;
		wxButton* m_saveCopyButton;
		wxButton* m_compareButton;

	public:

		PANEL_MDW_VERSIONS_BASE( wxWindow* parent, wxWindowID id = wxID_ANY, const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxSize( -1,-1 ), long style = wxTAB_TRAVERSAL, const wxString& name = wxEmptyString );

		~PANEL_MDW_VERSIONS_BASE();

};

