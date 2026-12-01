///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6a)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "dialog_workspace_config_base.h"

///////////////////////////////////////////////////////////////////////////

DIALOG_WORKSPACE_CONFIG_BASE::DIALOG_WORKSPACE_CONFIG_BASE( wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style ) : DIALOG_SHIM( parent, id, title, pos, size, style )
{
	this->SetSizeHints( wxDefaultSize, wxDefaultSize );

	wxBoxSizer* bMainSizer;
	bMainSizer = new wxBoxSizer( wxVERTICAL );

	wxBoxSizer* bContentSizer;
	bContentSizer = new wxBoxSizer( wxVERTICAL );

	wxFlexGridSizer* fgSizerBinding;
	fgSizerBinding = new wxFlexGridSizer( 0, 2, 5, 10 );
	fgSizerBinding->AddGrowableCol( 1 );
	fgSizerBinding->SetFlexibleDirection( wxHORIZONTAL );
	fgSizerBinding->SetNonFlexibleGrowMode( wxFLEX_GROWMODE_SPECIFIED );

	m_backendLabel = new wxStaticText( this, wxID_ANY, _("Backend:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_backendLabel->Wrap( -1 );
	fgSizerBinding->Add( m_backendLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	wxArrayString m_backendChoiceChoices;
	m_backendChoice = new wxChoice( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_backendChoiceChoices, 0 );
	m_backendChoice->SetSelection( -1 );
	m_backendChoice->SetMinSize( wxSize( 360,-1 ) );

	fgSizerBinding->Add( m_backendChoice, 1, wxEXPAND, 0 );

	m_workspaceIdLabel = new wxStaticText( this, wxID_ANY, _("Workspace ID:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_workspaceIdLabel->Wrap( -1 );
	fgSizerBinding->Add( m_workspaceIdLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_workspaceIdCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	fgSizerBinding->Add( m_workspaceIdCtrl, 1, wxEXPAND, 0 );

	m_bindingLabel = new wxStaticText( this, wxID_ANY, _("Binding:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_bindingLabel->Wrap( -1 );
	fgSizerBinding->Add( m_bindingLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_bindingCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	fgSizerBinding->Add( m_bindingCtrl, 1, wxEXPAND, 0 );


	bContentSizer->Add( fgSizerBinding, 0, wxEXPAND, 0 );

	m_noFieldsNote = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_noFieldsNote->Wrap( -1 );
	m_noFieldsNote->Hide();

	bContentSizer->Add( m_noFieldsNote, 0, wxEXPAND|wxTOP, 5 );

	m_authLabel = new wxStaticText( this, wxID_ANY, _("Authentication"), wxDefaultPosition, wxDefaultSize, 0 );
	m_authLabel->Wrap( -1 );
	m_authLabel->SetFont( wxFont( wxNORMAL_FONT->GetPointSize(), wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_BOLD, false, wxEmptyString ) );

	bContentSizer->Add( m_authLabel, 0, wxEXPAND|wxTOP, 10 );

	m_authLine = new wxStaticLine( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLI_HORIZONTAL );
	bContentSizer->Add( m_authLine, 0, wxEXPAND|wxTOP|wxBOTTOM, 5 );

	wxFlexGridSizer* fgSizerAuth;
	fgSizerAuth = new wxFlexGridSizer( 0, 2, 5, 10 );
	fgSizerAuth->AddGrowableCol( 1 );
	fgSizerAuth->SetFlexibleDirection( wxHORIZONTAL );
	fgSizerAuth->SetNonFlexibleGrowMode( wxFLEX_GROWMODE_SPECIFIED );

	m_sshKeyCheck = new wxCheckBox( this, wxID_ANY, _("SSH private key:"), wxDefaultPosition, wxDefaultSize, 0 );
	fgSizerAuth->Add( m_sshKeyCheck, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_sshKeyPicker = new wxFilePickerCtrl( this, wxID_ANY, wxEmptyString, _("Select SSH private key file"), _("*"), wxDefaultPosition, wxDefaultSize, wxFLP_DEFAULT_STYLE|wxFLP_FILE_MUST_EXIST|wxFLP_OPEN );
	fgSizerAuth->Add( m_sshKeyPicker, 1, wxEXPAND, 0 );

	m_usernameLabel = new wxStaticText( this, wxID_ANY, _("Username:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_usernameLabel->Wrap( -1 );
	fgSizerAuth->Add( m_usernameLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_usernameCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	fgSizerAuth->Add( m_usernameCtrl, 1, wxEXPAND, 0 );

	m_passwordLabel = new wxStaticText( this, wxID_ANY, _("Password or token:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_passwordLabel->Wrap( -1 );
	fgSizerAuth->Add( m_passwordLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_passwordCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD );
	fgSizerAuth->Add( m_passwordCtrl, 1, wxEXPAND, 0 );


	bContentSizer->Add( fgSizerAuth, 0, wxEXPAND, 0 );

	wxBoxSizer* bTestSizer;
	bTestSizer = new wxBoxSizer( wxHORIZONTAL );

	m_testButton = new wxButton( this, wxID_ANY, _("Test Connection"), wxDefaultPosition, wxDefaultSize, 0 );
	bTestSizer->Add( m_testButton, 0, wxRIGHT, 5 );

	m_findProduct = new wxButton( this, wxID_ANY, _("Find Product..."), wxDefaultPosition, wxDefaultSize, 0 );
	m_findProduct->SetToolTip( _("List the products this server offers, once the connection test passes") );

	bTestSizer->Add( m_findProduct, 0, 0, 0 );


	bContentSizer->Add( bTestSizer, 0, wxTOP, 10 );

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
	m_backendChoice->Connect( wxEVT_COMMAND_CHOICE_SELECTED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnBackendChoice ), NULL, this );
	m_workspaceIdCtrl->Connect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnBindingTextChanged ), NULL, this );
	m_bindingCtrl->Connect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnBindingTextChanged ), NULL, this );
	m_sshKeyCheck->Connect( wxEVT_COMMAND_CHECKBOX_CLICKED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnSSHKeyCheck ), NULL, this );
	m_usernameCtrl->Connect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnLoginText ), NULL, this );
	m_passwordCtrl->Connect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnLoginText ), NULL, this );
	m_testButton->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnTestConnection ), NULL, this );
	m_findProduct->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnFindProduct ), NULL, this );
}

DIALOG_WORKSPACE_CONFIG_BASE::~DIALOG_WORKSPACE_CONFIG_BASE()
{
	// Disconnect Events
	m_backendChoice->Disconnect( wxEVT_COMMAND_CHOICE_SELECTED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnBackendChoice ), NULL, this );
	m_workspaceIdCtrl->Disconnect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnBindingTextChanged ), NULL, this );
	m_bindingCtrl->Disconnect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnBindingTextChanged ), NULL, this );
	m_sshKeyCheck->Disconnect( wxEVT_COMMAND_CHECKBOX_CLICKED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnSSHKeyCheck ), NULL, this );
	m_usernameCtrl->Disconnect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnLoginText ), NULL, this );
	m_passwordCtrl->Disconnect( wxEVT_COMMAND_TEXT_UPDATED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnLoginText ), NULL, this );
	m_testButton->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnTestConnection ), NULL, this );
	m_findProduct->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( DIALOG_WORKSPACE_CONFIG_BASE::OnFindProduct ), NULL, this );

}
