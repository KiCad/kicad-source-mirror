///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6)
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
#include <wx/statline.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/textctrl.h>
#include <wx/sizer.h>
#include <wx/button.h>
#include <wx/bitmap.h>
#include <wx/image.h>
#include <wx/icon.h>
#include <wx/panel.h>

///////////////////////////////////////////////////////////////////////////

///////////////////////////////////////////////////////////////////////////////
/// Class PANEL_SETUP_DRILL_CHART_BASE
///////////////////////////////////////////////////////////////////////////////
class PANEL_SETUP_DRILL_CHART_BASE : public wxPanel
{
	private:

	protected:
		wxStaticText* m_symbolsLabel;
		wxStaticLine* m_staticline1;
		wxStaticText* m_groupByLabel;
		wxCheckBox* m_groupBySize;
		wxCheckBox* m_groupBySlot;
		wxCheckBox* m_groupByPlating;
		wxCheckBox* m_groupBySpan;
		wxCheckBox* m_groupByOperation;
		wxCheckBox* m_groupByHoleFunction;
		wxCheckBox* m_groupByProtection;
		wxCheckBox* m_groupByPostMachining;
		wxStaticText* m_markPolicyLabel;
		wxChoice* m_markPolicyCtrl;
		wxStaticText* m_markPolicyPad;
		wxStaticText* m_symbolSizeLabel;
		wxTextCtrl* m_symbolSizeCtrl;
		wxStaticText* m_symbolSizeUnits;
		wxStaticText* m_symbolWidthLabel;
		wxTextCtrl* m_symbolWidthCtrl;
		wxStaticText* m_symbolWidthUnits;
		wxCheckBox* m_freezeAssignments;
		wxStaticText* m_toleranceLabel;
		wxStaticText* m_tolSpacer;
		wxStaticText* m_tolPlusHeader;
		wxStaticText* m_tolMinusHeader;
		wxStaticText* m_tolHeaderPad;
		wxStaticText* m_platedTolLabel;
		wxTextCtrl* m_platedPlusCtrl;
		wxTextCtrl* m_platedMinusCtrl;
		wxStaticText* m_platedTolUnits;
		wxStaticText* m_nonPlatedTolLabel;
		wxTextCtrl* m_nonPlatedPlusCtrl;
		wxTextCtrl* m_nonPlatedMinusCtrl;
		wxStaticText* m_nonPlatedTolUnits;
		wxButton* m_applyIpcButton;
		wxButton* m_editGroupsButton;

		// Virtual event handlers, override them in your derived class
		virtual void onApplyIpc6012( wxCommandEvent& event ) { event.Skip(); }
		virtual void onEditGroups( wxCommandEvent& event ) { event.Skip(); }


	public:

		PANEL_SETUP_DRILL_CHART_BASE( wxWindow* parent, wxWindowID id = wxID_ANY, const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxSize( -1,-1 ), long style = wxTAB_TRAVERSAL, const wxString& name = wxEmptyString );

		~PANEL_SETUP_DRILL_CHART_BASE();

};

