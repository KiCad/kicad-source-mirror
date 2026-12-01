///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6a)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "dialog_mdw_sign_in_base.h"

///////////////////////////////////////////////////////////////////////////

DIALOG_MDW_SIGN_IN_BASE::DIALOG_MDW_SIGN_IN_BASE( wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style ) : DIALOG_SHIM( parent, id, title, pos, size, style )
{
	this->SetSizeHints( wxDefaultSize, wxDefaultSize );

	wxBoxSizer* bMainSizer;
	bMainSizer = new wxBoxSizer( wxVERTICAL );

	wxBoxSizer* bContentSizer;
	bContentSizer = new wxBoxSizer( wxVERTICAL );

	m_intro = new wxStaticText( this, wxID_ANY, _("Sign in to the workspace server."), wxDefaultPosition, wxDefaultSize, 0 );
	m_intro->Wrap( -1 );
	bContentSizer->Add( m_intro, 0, wxEXPAND, 0 );

	m_reason = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_reason->Wrap( -1 );
	m_reason->Hide();

	bContentSizer->Add( m_reason, 0, wxEXPAND|wxTOP, 5 );

	wxFlexGridSizer* fgSizer;
	fgSizer = new wxFlexGridSizer( 0, 2, 5, 10 );
	fgSizer->AddGrowableCol( 1 );
	fgSizer->SetFlexibleDirection( wxHORIZONTAL );
	fgSizer->SetNonFlexibleGrowMode( wxFLEX_GROWMODE_SPECIFIED );

	m_usernameLabel = new wxStaticText( this, wxID_ANY, _("Username:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_usernameLabel->Wrap( -1 );
	fgSizer->Add( m_usernameLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_usernameCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_usernameCtrl->SetMinSize( wxSize( 260,-1 ) );

	fgSizer->Add( m_usernameCtrl, 1, wxEXPAND, 0 );

	m_passwordLabel = new wxStaticText( this, wxID_ANY, _("Password:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_passwordLabel->Wrap( -1 );
	fgSizer->Add( m_passwordLabel, 0, wxALIGN_CENTER_VERTICAL, 0 );

	m_passwordCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD );
	fgSizer->Add( m_passwordCtrl, 1, wxEXPAND, 0 );


	bContentSizer->Add( fgSizer, 0, wxEXPAND|wxTOP, 10 );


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
}

DIALOG_MDW_SIGN_IN_BASE::~DIALOG_MDW_SIGN_IN_BASE()
{
}
