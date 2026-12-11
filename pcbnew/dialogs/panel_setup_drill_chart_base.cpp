///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "panel_setup_drill_chart_base.h"

///////////////////////////////////////////////////////////////////////////

PANEL_SETUP_DRILL_CHART_BASE::PANEL_SETUP_DRILL_CHART_BASE( wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size, long style, const wxString& name ) : wxPanel( parent, id, pos, size, style, name )
{
	wxBoxSizer* bMain;
	bMain = new wxBoxSizer( wxVERTICAL );

	m_symbolsLabel = new wxStaticText( this, wxID_ANY, _("Symbols"), wxDefaultPosition, wxDefaultSize, 0 );
	m_symbolsLabel->Wrap( -1 );
	bMain->Add( m_symbolsLabel, 0, wxLEFT|wxRIGHT|wxTOP, 13 );

	m_staticline1 = new wxStaticLine( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLI_HORIZONTAL );
	bMain->Add( m_staticline1, 0, wxBOTTOM|wxEXPAND, 5 );

	m_groupByLabel = new wxStaticText( this, wxID_ANY, _("Group holes by:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_groupByLabel->Wrap( -1 );
	bMain->Add( m_groupByLabel, 0, wxTOP|wxRIGHT|wxLEFT, 5 );

	m_groupBySize = new wxCheckBox( this, wxID_ANY, _("Hole size"), wxDefaultPosition, wxDefaultSize, 0 );
	bMain->Add( m_groupBySize, 0, wxLEFT|wxRIGHT|wxTOP, 5 );

	m_groupBySlot = new wxCheckBox( this, wxID_ANY, _("Slot shape"), wxDefaultPosition, wxDefaultSize, 0 );
	bMain->Add( m_groupBySlot, 0, wxLEFT|wxRIGHT|wxTOP, 5 );

	m_groupByPlating = new wxCheckBox( this, wxID_ANY, _("Plating"), wxDefaultPosition, wxDefaultSize, 0 );
	bMain->Add( m_groupByPlating, 0, wxLEFT|wxRIGHT|wxTOP, 5 );

	m_groupBySpan = new wxCheckBox( this, wxID_ANY, _("Layer span"), wxDefaultPosition, wxDefaultSize, 0 );
	bMain->Add( m_groupBySpan, 0, wxLEFT|wxRIGHT|wxTOP, 5 );

	m_groupByOperation = new wxCheckBox( this, wxID_ANY, _("Drill operation"), wxDefaultPosition, wxDefaultSize, 0 );
	bMain->Add( m_groupByOperation, 0, wxLEFT|wxRIGHT|wxTOP, 5 );

	m_groupByHoleFunction = new wxCheckBox( this, wxID_ANY, _("Hole function"), wxDefaultPosition, wxDefaultSize, 0 );
	bMain->Add( m_groupByHoleFunction, 0, wxLEFT|wxRIGHT|wxTOP, 5 );

	m_groupByProtection = new wxCheckBox( this, wxID_ANY, _("IPC-4761 protection"), wxDefaultPosition, wxDefaultSize, 0 );
	bMain->Add( m_groupByProtection, 0, wxLEFT|wxRIGHT|wxTOP, 5 );

	m_groupByPostMachining = new wxCheckBox( this, wxID_ANY, _("Post-machining"), wxDefaultPosition, wxDefaultSize, 0 );
	bMain->Add( m_groupByPostMachining, 0, wxLEFT|wxRIGHT|wxTOP, 5 );

	wxFlexGridSizer* fgSymbols;
	fgSymbols = new wxFlexGridSizer( 0, 3, 5, 5 );
	fgSymbols->SetFlexibleDirection( wxBOTH );
	fgSymbols->SetNonFlexibleGrowMode( wxFLEX_GROWMODE_SPECIFIED );

	m_markPolicyLabel = new wxStaticText( this, wxID_ANY, _("Default marks:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_markPolicyLabel->Wrap( -1 );
	fgSymbols->Add( m_markPolicyLabel, 0, wxALIGN_CENTER_VERTICAL|wxRIGHT|wxLEFT, 5 );

	wxString m_markPolicyCtrlChoices[] = { _("Curated shapes"), _("Letters"), _("Curated shapes, then letters"), _("Hole size text") };
	int m_markPolicyCtrlNChoices = sizeof( m_markPolicyCtrlChoices ) / sizeof( wxString );
	m_markPolicyCtrl = new wxChoice( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_markPolicyCtrlNChoices, m_markPolicyCtrlChoices, 0 );
	m_markPolicyCtrl->SetSelection( 0 );
	fgSymbols->Add( m_markPolicyCtrl, 0, wxEXPAND, 5 );

	m_markPolicyPad = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_markPolicyPad->Wrap( -1 );
	fgSymbols->Add( m_markPolicyPad, 0, wxRIGHT, 5 );

	m_symbolSizeLabel = new wxStaticText( this, wxID_ANY, _("Symbol size:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_symbolSizeLabel->Wrap( -1 );
	fgSymbols->Add( m_symbolSizeLabel, 0, wxALIGN_CENTER_VERTICAL|wxRIGHT|wxLEFT, 5 );

	m_symbolSizeCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	fgSymbols->Add( m_symbolSizeCtrl, 0, wxEXPAND, 5 );

	m_symbolSizeUnits = new wxStaticText( this, wxID_ANY, _("mm"), wxDefaultPosition, wxDefaultSize, 0 );
	m_symbolSizeUnits->Wrap( -1 );
	fgSymbols->Add( m_symbolSizeUnits, 0, wxALIGN_CENTER_VERTICAL|wxRIGHT|wxLEFT, 5 );

	m_symbolWidthLabel = new wxStaticText( this, wxID_ANY, _("Symbol line width:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_symbolWidthLabel->Wrap( -1 );
	fgSymbols->Add( m_symbolWidthLabel, 0, wxALIGN_CENTER_VERTICAL|wxRIGHT|wxLEFT, 5 );

	m_symbolWidthCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	fgSymbols->Add( m_symbolWidthCtrl, 0, wxEXPAND, 5 );

	m_symbolWidthUnits = new wxStaticText( this, wxID_ANY, _("mm"), wxDefaultPosition, wxDefaultSize, 0 );
	m_symbolWidthUnits->Wrap( -1 );
	fgSymbols->Add( m_symbolWidthUnits, 0, wxALIGN_CENTER_VERTICAL|wxRIGHT|wxLEFT, 5 );


	bMain->Add( fgSymbols, 0, wxEXPAND|wxALL, 5 );

	m_freezeAssignments = new wxCheckBox( this, wxID_ANY, _("Keep existing symbol assignments when holes change"), wxDefaultPosition, wxDefaultSize, 0 );
	m_freezeAssignments->SetValue(true);
	bMain->Add( m_freezeAssignments, 0, wxALL|wxEXPAND, 5 );

	m_editGroupsButton = new wxButton( this, wxID_ANY, _("Close and Edit Drill Groups..."), wxDefaultPosition, wxDefaultSize, 0 );
	bMain->Add( m_editGroupsButton, 0, wxALL, 5 );


	this->SetSizer( bMain );
	this->Layout();
	bMain->Fit( this );

	// Connect Events
	m_editGroupsButton->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_SETUP_DRILL_CHART_BASE::onEditGroups ), NULL, this );
}

PANEL_SETUP_DRILL_CHART_BASE::~PANEL_SETUP_DRILL_CHART_BASE()
{
	// Disconnect Events
	m_editGroupsButton->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_SETUP_DRILL_CHART_BASE::onEditGroups ), NULL, this );

}
