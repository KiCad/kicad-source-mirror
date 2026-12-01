///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6a)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "dialog_library_source_setup_base.h"

///////////////////////////////////////////////////////////////////////////

DIALOG_LIBRARY_SOURCE_SETUP_BASE::DIALOG_LIBRARY_SOURCE_SETUP_BASE( wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style ) : DIALOG_SHIM( parent, id, title, pos, size, style )
{
	this->SetSizeHints( wxDefaultSize, wxDefaultSize );

	wxBoxSizer* bMainSizer;
	bMainSizer = new wxBoxSizer( wxVERTICAL );

	wxBoxSizer* bContentSizer;
	bContentSizer = new wxBoxSizer( wxVERTICAL );

	wxFlexGridSizer* fgSizer;
	fgSizer = new wxFlexGridSizer( 0, 2, 5, 10 );
	fgSizer->AddGrowableCol( 1 );
	fgSizer->SetFlexibleDirection( wxHORIZONTAL );
	fgSizer->SetNonFlexibleGrowMode( wxFLEX_GROWMODE_SPECIFIED );

	m_backendLabel = new wxStaticText( this, wxID_ANY, _("Backend:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_backendLabel->Wrap( -1 );
	fgSizer->Add( m_backendLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	wxArrayString m_backendChoiceChoices;
	m_backendChoice = new wxChoice( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_backendChoiceChoices, 0 );
	m_backendChoice->SetSelection( -1 );
	fgSizer->Add( m_backendChoice, 1, wxEXPAND, 0 );

	m_locatorLabel = new wxStaticText( this, wxID_ANY, _("Location:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_locatorLabel->Wrap( -1 );
	fgSizer->Add( m_locatorLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_locatorCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_locatorCtrl->SetMinSize( wxSize( 360,-1 ) );

	fgSizer->Add( m_locatorCtrl, 1, wxEXPAND, 0 );

	m_nameLabel = new wxStaticText( this, wxID_ANY, _("Name:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_nameLabel->Wrap( -1 );
	fgSizer->Add( m_nameLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_nameCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	fgSizer->Add( m_nameCtrl, 1, wxEXPAND, 0 );

	m_prefixLabel = new wxStaticText( this, wxID_ANY, _("Nickname prefix:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_prefixLabel->Wrap( -1 );
	fgSizer->Add( m_prefixLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_prefixCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	fgSizer->Add( m_prefixCtrl, 1, wxEXPAND, 0 );

	m_usernameLabel = new wxStaticText( this, wxID_ANY, _("Username:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_usernameLabel->Wrap( -1 );
	fgSizer->Add( m_usernameLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_usernameCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	fgSizer->Add( m_usernameCtrl, 1, wxEXPAND, 0 );

	m_passwordLabel = new wxStaticText( this, wxID_ANY, _("Password:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_passwordLabel->Wrap( -1 );
	fgSizer->Add( m_passwordLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_passwordCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD );
	fgSizer->Add( m_passwordCtrl, 1, wxEXPAND, 0 );


	bContentSizer->Add( fgSizer, 0, wxEXPAND, 0 );

	m_testButton = new wxButton( this, wxID_ANY, _("Test Connection"), wxDefaultPosition, wxDefaultSize, 0 );
	bContentSizer->Add( m_testButton, 0, wxTOP, 10 );

	m_statusText = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_statusText->Wrap( -1 );
	m_statusText->Hide();

	bContentSizer->Add( m_statusText, 0, wxEXPAND|wxTOP, 5 );


	bMainSizer->Add( bContentSizer, 1, wxEXPAND|wxALL, 10 );

	m_staticline = new wxStaticLine( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLI_HORIZONTAL );
	bMainSizer->Add( m_staticline, 0, wxEXPAND, 0 );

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
	m_locatorCtrl->Connect( wxEVT_KILL_FOCUS, wxFocusEventHandler( DIALOG_LIBRARY_SOURCE_SETUP_BASE::OnLocatorKillFocus ), NULL, this );
	m_usernameCtrl->Connect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_LIBRARY_SOURCE_SETUP_BASE::OnLoginText ), NULL, this );
	m_passwordCtrl->Connect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_LIBRARY_SOURCE_SETUP_BASE::OnLoginText ), NULL, this );
	m_testButton->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( DIALOG_LIBRARY_SOURCE_SETUP_BASE::OnTestConnection ), NULL, this );
}

DIALOG_LIBRARY_SOURCE_SETUP_BASE::~DIALOG_LIBRARY_SOURCE_SETUP_BASE()
{
	// Disconnect Events
	m_locatorCtrl->Disconnect( wxEVT_KILL_FOCUS, wxFocusEventHandler( DIALOG_LIBRARY_SOURCE_SETUP_BASE::OnLocatorKillFocus ), NULL, this );
	m_usernameCtrl->Disconnect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_LIBRARY_SOURCE_SETUP_BASE::OnLoginText ), NULL, this );
	m_passwordCtrl->Disconnect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_LIBRARY_SOURCE_SETUP_BASE::OnLoginText ), NULL, this );
	m_testButton->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( DIALOG_LIBRARY_SOURCE_SETUP_BASE::OnTestConnection ), NULL, this );

}
