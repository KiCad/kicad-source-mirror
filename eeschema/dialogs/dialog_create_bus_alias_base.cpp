///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "dialog_create_bus_alias_base.h"

///////////////////////////////////////////////////////////////////////////

DIALOG_CREATE_BUS_ALIAS_BASE::DIALOG_CREATE_BUS_ALIAS_BASE( wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style ) : DIALOG_SHIM( parent, id, title, pos, size, style )
{
	this->SetSizeHints( wxDefaultSize, wxDefaultSize );

	wxBoxSizer* bMainSizer;
	bMainSizer = new wxBoxSizer( wxVERTICAL );

	m_nameLabel = new wxStaticText( this, wxID_ANY, _("Alias name:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_nameLabel->Wrap( -1 );
	bMainSizer->Add( m_nameLabel, 0, wxLEFT|wxRIGHT|wxTOP, 5 );

	m_nameCtrl = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	bMainSizer->Add( m_nameCtrl, 0, wxEXPAND|wxLEFT|wxRIGHT, 5 );

	m_membersLabel = new wxStaticText( this, wxID_ANY, _("Members:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_membersLabel->Wrap( -1 );
	bMainSizer->Add( m_membersLabel, 0, wxLEFT|wxRIGHT|wxTOP, 5 );

	m_membersList = new wxListBox( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, 0, NULL, 0 );
	m_membersList->SetMinSize( wxSize( 280,160 ) );

	bMainSizer->Add( m_membersList, 1, wxEXPAND|wxLEFT|wxRIGHT, 5 );

	m_placeLabelCtrl = new wxCheckBox( this, wxID_ANY, _("Place a bus label for this alias"), wxDefaultPosition, wxDefaultSize, 0 );
	m_placeLabelCtrl->SetValue(true);
	bMainSizer->Add( m_placeLabelCtrl, 0, wxALL, 5 );

	m_sdbSizer = new wxStdDialogButtonSizer();
	m_sdbSizerOK = new wxButton( this, wxID_OK );
	m_sdbSizer->AddButton( m_sdbSizerOK );
	m_sdbSizerCancel = new wxButton( this, wxID_CANCEL );
	m_sdbSizer->AddButton( m_sdbSizerCancel );
	m_sdbSizer->Realize();

	bMainSizer->Add( m_sdbSizer, 0, wxALL|wxEXPAND, 5 );


	this->SetSizer( bMainSizer );
	this->Layout();
	bMainSizer->Fit( this );

	this->Centre( wxBOTH );
}

DIALOG_CREATE_BUS_ALIAS_BASE::~DIALOG_CREATE_BUS_ALIAS_BASE()
{
}
