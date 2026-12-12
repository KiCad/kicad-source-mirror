///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "pcb_layer_box_selector.h"

#include "dialog_microvia_stack_base.h"

///////////////////////////////////////////////////////////////////////////

DIALOG_MICROVIA_STACK_BASE::DIALOG_MICROVIA_STACK_BASE( wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style ) : DIALOG_SHIM( parent, id, title, pos, size, style )
{
	this->SetSizeHints( wxDefaultSize, wxDefaultSize );

	wxBoxSizer* bMainSizer;
	bMainSizer = new wxBoxSizer( wxVERTICAL );

	wxGridBagSizer* gbSizer1;
	gbSizer1 = new wxGridBagSizer( 0, 5 );
	gbSizer1->SetFlexibleDirection( wxBOTH );
	gbSizer1->SetNonFlexibleGrowMode( wxFLEX_GROWMODE_SPECIFIED );
	gbSizer1->SetEmptyCellSize( wxSize( 60,-1 ) );

	m_viaSizeLabel = new wxStaticText( this, wxID_ANY, _("Via diameter:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_viaSizeLabel->Wrap( -1 );
	gbSizer1->Add( m_viaSizeLabel, wxGBPosition( 0, 0 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_viaSizeCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	gbSizer1->Add( m_viaSizeCtrl, wxGBPosition( 0, 1 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_viaSizeUnit = new wxStaticText( this, wxID_ANY, _("mm"), wxDefaultPosition, wxDefaultSize, 0 );
	m_viaSizeUnit->Wrap( -1 );
	gbSizer1->Add( m_viaSizeUnit, wxGBPosition( 0, 2 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_viaDrillLabel = new wxStaticText( this, wxID_ANY, _("Via hole:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_viaDrillLabel->Wrap( -1 );
	gbSizer1->Add( m_viaDrillLabel, wxGBPosition( 1, 0 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_viaDrillCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	gbSizer1->Add( m_viaDrillCtrl, wxGBPosition( 1, 1 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_viaDrillUnit = new wxStaticText( this, wxID_ANY, _("mm"), wxDefaultPosition, wxDefaultSize, 0 );
	m_viaDrillUnit->Wrap( -1 );
	gbSizer1->Add( m_viaDrillUnit, wxGBPosition( 1, 2 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_useNetclass = new wxCheckBox( this, wxID_ANY, _("Use netclass values"), wxDefaultPosition, wxDefaultSize, 0 );
	gbSizer1->Add( m_useNetclass, wxGBPosition( 2, 0 ), wxGBSpan( 1, 2 ), wxALIGN_CENTER_VERTICAL|wxTOP, 5 );

	m_startLayerLabel = new wxStaticText( this, wxID_ANY, _("Start layer:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_startLayerLabel->Wrap( -1 );
	gbSizer1->Add( m_startLayerLabel, wxGBPosition( 0, 4 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_startLayer = new PCB_LAYER_BOX_SELECTOR( this, wxID_ANY, _("Combo!"), wxDefaultPosition, wxDefaultSize, 0, NULL, 0 );
	m_startLayer->SetMinSize( wxSize( 130,-1 ) );

	gbSizer1->Add( m_startLayer, wxGBPosition( 0, 5 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_endLayerLabel = new wxStaticText( this, wxID_ANY, _("End layer:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_endLayerLabel->Wrap( -1 );
	gbSizer1->Add( m_endLayerLabel, wxGBPosition( 1, 4 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_endLayer = new PCB_LAYER_BOX_SELECTOR( this, wxID_ANY, _("Combo!"), wxDefaultPosition, wxDefaultSize, 0, NULL, 0 );
	m_endLayer->SetMinSize( wxSize( 130,-1 ) );

	gbSizer1->Add( m_endLayer, wxGBPosition( 1, 5 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );


	bMainSizer->Add( gbSizer1, 1, wxALL|wxEXPAND, 10 );

	wxBoxSizer* bSizerType;
	bSizerType = new wxBoxSizer( wxHORIZONTAL );

	m_typeLabel = new wxStaticText( this, wxID_ANY, _("Type:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_typeLabel->Wrap( -1 );
	bSizerType->Add( m_typeLabel, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 10 );

	wxString m_typeChoiceChoices[] = { _("Stacked"), _("Staggered") };
	int m_typeChoiceNChoices = sizeof( m_typeChoiceChoices ) / sizeof( wxString );
	m_typeChoice = new wxChoice( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_typeChoiceNChoices, m_typeChoiceChoices, 0 );
	m_typeChoice->SetSelection( 0 );
	bSizerType->Add( m_typeChoice, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 5 );

	m_pitchLabel = new wxStaticText( this, wxID_ANY, _("Pitch:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_pitchLabel->Wrap( -1 );
	bSizerType->Add( m_pitchLabel, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 20 );

	m_pitchCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	bSizerType->Add( m_pitchCtrl, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 5 );

	m_pitchUnit = new wxStaticText( this, wxID_ANY, _("mm"), wxDefaultPosition, wxDefaultSize, 0 );
	m_pitchUnit->Wrap( -1 );
	bSizerType->Add( m_pitchUnit, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 3 );


	bMainSizer->Add( bSizerType, 0, wxTOP, 15 );

	wxBoxSizer* bSizerOptions;
	bSizerOptions = new wxBoxSizer( wxVERTICAL );

	m_filled = new wxCheckBox( this, wxID_ANY, _("Copper-filled"), wxDefaultPosition, wxDefaultSize, 0 );
	bSizerOptions->Add( m_filled, 0, wxALL, 5 );

	m_capped = new wxCheckBox( this, wxID_ANY, _("Capped"), wxDefaultPosition, wxDefaultSize, 0 );
	bSizerOptions->Add( m_capped, 0, wxTOP|wxRIGHT|wxLEFT, 5 );


	bMainSizer->Add( bSizerOptions, 0, wxALL, 5 );

	m_stdButtons = new wxStdDialogButtonSizer();
	m_stdButtonsOK = new wxButton( this, wxID_OK );
	m_stdButtons->AddButton( m_stdButtonsOK );
	m_stdButtonsCancel = new wxButton( this, wxID_CANCEL );
	m_stdButtons->AddButton( m_stdButtonsCancel );
	m_stdButtons->Realize();

	bMainSizer->Add( m_stdButtons, 0, wxALL|wxEXPAND, 5 );


	this->SetSizer( bMainSizer );
	this->Layout();
	bMainSizer->Fit( this );

	this->Centre( wxBOTH );
}

DIALOG_MICROVIA_STACK_BASE::~DIALOG_MICROVIA_STACK_BASE()
{
}
