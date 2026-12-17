///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "dialog_git_mr_review_base.h"

///////////////////////////////////////////////////////////////////////////

DIALOG_GIT_MR_REVIEW_BASE::DIALOG_GIT_MR_REVIEW_BASE( wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style ) : DIALOG_SHIM( parent, id, title, pos, size, style )
{
	this->SetSizeHints( wxSize( 700,500 ), wxDefaultSize );

	wxBoxSizer* bMainSizer;
	bMainSizer = new wxBoxSizer( wxVERTICAL );

	wxBoxSizer* bSizer2;
	bSizer2 = new wxBoxSizer( wxHORIZONTAL );

	m_labelBase = new wxStaticText( this, wxID_ANY, _("Base ref:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_labelBase->Wrap( -1 );
	m_labelBase->SetMinSize( wxSize( 75,-1 ) );

	bSizer2->Add( m_labelBase, 0, wxALIGN_CENTER_VERTICAL|wxALL, 5 );

	m_comboBase = new wxComboBox( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0, NULL, 0 );
	bSizer2->Add( m_comboBase, 1, wxEXPAND|wxALL, 5 );

	m_comboBaseCommit = new wxComboBox( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0, NULL, 0 );
	m_comboBaseCommit->SetMinSize( wxSize( 280,-1 ) );

	bSizer2->Add( m_comboBaseCommit, 0, wxALL|wxEXPAND, 5 );


	bMainSizer->Add( bSizer2, 0, wxEXPAND|wxLEFT|wxRIGHT, 5 );

	wxStaticBoxSizer* sbSizerCommitBase;
	sbSizerCommitBase = new wxStaticBoxSizer( new wxStaticBox( this, wxID_ANY, _("Base commit") ), wxVERTICAL );

	m_labelBaseCommitSubject = new wxStaticText( sbSizerCommitBase->GetStaticBox(), wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END|wxST_NO_AUTORESIZE );
	m_labelBaseCommitSubject->Wrap( -1 );
	sbSizerCommitBase->Add( m_labelBaseCommitSubject, 0, wxEXPAND|wxLEFT|wxRIGHT|wxTOP, 5 );

	m_labelBaseCommitMeta = new wxStaticText( sbSizerCommitBase->GetStaticBox(), wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END|wxST_NO_AUTORESIZE );
	m_labelBaseCommitMeta->Wrap( -1 );
	sbSizerCommitBase->Add( m_labelBaseCommitMeta, 0, wxBOTTOM|wxEXPAND|wxLEFT|wxRIGHT, 5 );


	bMainSizer->Add( sbSizerCommitBase, 0, wxEXPAND|wxLEFT|wxRIGHT, 5 );

	wxBoxSizer* bSizer3;
	bSizer3 = new wxBoxSizer( wxHORIZONTAL );

	m_labelHead = new wxStaticText( this, wxID_ANY, _("Head ref:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_labelHead->Wrap( -1 );
	m_labelHead->SetMinSize( wxSize( 75,-1 ) );

	bSizer3->Add( m_labelHead, 0, wxALIGN_CENTER_VERTICAL|wxALL, 5 );

	m_comboHead = new wxComboBox( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0, NULL, 0 );
	bSizer3->Add( m_comboHead, 1, wxEXPAND|wxALL, 5 );

	m_comboHeadCommit = new wxComboBox( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0, NULL, 0 );
	m_comboHeadCommit->SetMinSize( wxSize( 280,-1 ) );

	bSizer3->Add( m_comboHeadCommit, 0, wxALL|wxEXPAND, 5 );


	bMainSizer->Add( bSizer3, 0, wxEXPAND|wxLEFT|wxRIGHT, 5 );

	wxStaticBoxSizer* sbSizerCommitHead;
	sbSizerCommitHead = new wxStaticBoxSizer( new wxStaticBox( this, wxID_ANY, _("Head commit") ), wxVERTICAL );

	m_labelHeadCommitSubject = new wxStaticText( sbSizerCommitHead->GetStaticBox(), wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END|wxST_NO_AUTORESIZE );
	m_labelHeadCommitSubject->Wrap( -1 );
	sbSizerCommitHead->Add( m_labelHeadCommitSubject, 0, wxEXPAND|wxLEFT|wxRIGHT|wxTOP, 5 );

	m_labelHeadCommitMeta = new wxStaticText( sbSizerCommitHead->GetStaticBox(), wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END|wxST_NO_AUTORESIZE );
	m_labelHeadCommitMeta->Wrap( -1 );
	sbSizerCommitHead->Add( m_labelHeadCommitMeta, 0, wxBOTTOM|wxEXPAND|wxLEFT|wxRIGHT, 5 );


	bMainSizer->Add( sbSizerCommitHead, 0, wxEXPAND|wxLEFT|wxRIGHT, 5 );

	m_separator = new wxStaticLine( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLI_HORIZONTAL );
	bMainSizer->Add( m_separator, 0, wxEXPAND|wxLEFT|wxRIGHT, 5 );

	m_labelChanged = new wxStaticText( this, wxID_ANY, _("Changed files (double-click to open):"), wxDefaultPosition, wxDefaultSize, 0 );
	m_labelChanged->Wrap( -1 );
	bMainSizer->Add( m_labelChanged, 0, wxALL|wxEXPAND, 5 );

	m_listFiles = new wxListCtrl( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLC_REPORT|wxLC_HRULES|wxLC_VRULES|wxLC_SINGLE_SEL );
	m_listFiles->SetMinSize( wxSize( 600,250 ) );

	bMainSizer->Add( m_listFiles, 1, wxALL|wxEXPAND, 5 );

	m_sdbSizer = new wxStdDialogButtonSizer();
	m_sdbSizerCancel = new wxButton( this, wxID_CANCEL );
	m_sdbSizer->AddButton( m_sdbSizerCancel );
	m_sdbSizer->Realize();

	bMainSizer->Add( m_sdbSizer, 0, wxEXPAND|wxALL, 5 );


	this->SetSizer( bMainSizer );
	this->Layout();

	this->Centre( wxBOTH );

	// Connect Events
	this->Connect( wxEVT_CLOSE_WINDOW, wxCloseEventHandler( DIALOG_GIT_MR_REVIEW_BASE::OnClose ) );
	m_listFiles->Connect( wxEVT_COMMAND_LIST_ITEM_ACTIVATED, wxListEventHandler( DIALOG_GIT_MR_REVIEW_BASE::OnFileActivated ), NULL, this );
}

DIALOG_GIT_MR_REVIEW_BASE::~DIALOG_GIT_MR_REVIEW_BASE()
{
	// Disconnect Events
	this->Disconnect( wxEVT_CLOSE_WINDOW, wxCloseEventHandler( DIALOG_GIT_MR_REVIEW_BASE::OnClose ) );
	m_listFiles->Disconnect( wxEVT_COMMAND_LIST_ITEM_ACTIVATED, wxListEventHandler( DIALOG_GIT_MR_REVIEW_BASE::OnFileActivated ), NULL, this );

}
