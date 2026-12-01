///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6a)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "dialog_mdw_record_exception_base.h"

///////////////////////////////////////////////////////////////////////////

DIALOG_MDW_RECORD_EXCEPTION_BASE::DIALOG_MDW_RECORD_EXCEPTION_BASE( wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style ) : DIALOG_SHIM( parent, id, title, pos, size, style )
{
	this->SetSizeHints( wxDefaultSize, wxDefaultSize );

	wxBoxSizer* bMainSizer;
	bMainSizer = new wxBoxSizer( wxVERTICAL );

	wxFlexGridSizer* fgSizer;
	fgSizer = new wxFlexGridSizer( 0, 2, 0, 0 );
	fgSizer->AddGrowableCol( 1 );
	fgSizer->SetFlexibleDirection( wxBOTH );
	fgSizer->SetNonFlexibleGrowMode( wxFLEX_GROWMODE_SPECIFIED );

	m_reasonLabel = new wxStaticText( this, wxID_ANY, _("Reason:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_reasonLabel->Wrap( -1 );
	fgSizer->Add( m_reasonLabel, 0, wxALIGN_CENTER_VERTICAL|wxALL, 5 );

	m_reason = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_reason->SetMinSize( wxSize( 400,-1 ) );

	fgSizer->Add( m_reason, 1, wxALL|wxEXPAND, 5 );

	m_ecoLabel = new wxStaticText( this, wxID_ANY, _("Change order:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_ecoLabel->Wrap( -1 );
	fgSizer->Add( m_ecoLabel, 0, wxALIGN_CENTER_VERTICAL|wxALL, 5 );

	wxArrayString m_ecoChoiceChoices;
	m_ecoChoice = new wxChoice( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_ecoChoiceChoices, 0 );
	m_ecoChoice->SetSelection( 0 );
	fgSizer->Add( m_ecoChoice, 1, wxALL|wxEXPAND, 5 );


	bMainSizer->Add( fgSizer, 1, wxEXPAND|wxALL, 5 );

	m_sdbSizer = new wxStdDialogButtonSizer();
	m_sdbSizerOK = new wxButton( this, wxID_OK );
	m_sdbSizer->AddButton( m_sdbSizerOK );
	m_sdbSizerCancel = new wxButton( this, wxID_CANCEL );
	m_sdbSizer->AddButton( m_sdbSizerCancel );
	m_sdbSizer->Realize();

	bMainSizer->Add( m_sdbSizer, 0, wxEXPAND|wxALL, 5 );


	this->SetSizer( bMainSizer );
	this->Layout();
	bMainSizer->Fit( this );

	this->Centre( wxBOTH );

	// Connect Events
	m_reason->Connect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_MDW_RECORD_EXCEPTION_BASE::OnReasonText ), NULL, this );
}

DIALOG_MDW_RECORD_EXCEPTION_BASE::~DIALOG_MDW_RECORD_EXCEPTION_BASE()
{
	// Disconnect Events
	m_reason->Disconnect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_MDW_RECORD_EXCEPTION_BASE::OnReasonText ), NULL, this );

}
