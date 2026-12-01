///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6a)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "wx/listctrl.h"

#include "dialog_mdw_design_release_base.h"

///////////////////////////////////////////////////////////////////////////

DIALOG_MDW_DESIGN_RELEASE_BASE::DIALOG_MDW_DESIGN_RELEASE_BASE( wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style ) : DIALOG_SHIM( parent, id, title, pos, size, style )
{
	this->SetSizeHints( wxDefaultSize, wxDefaultSize );

	wxBoxSizer* bMainSizer;
	bMainSizer = new wxBoxSizer( wxVERTICAL );

	wxBoxSizer* bContentSizer;
	bContentSizer = new wxBoxSizer( wxVERTICAL );

	m_summary = new wxStaticText( this, wxID_ANY, _("Checking placed parts against their releases..."), wxDefaultPosition, wxDefaultSize, 0 );
	m_summary->Wrap( -1 );
	bContentSizer->Add( m_summary, 0, wxBOTTOM|wxEXPAND, 5 );

	m_pendingLine = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_pendingLine->Wrap( -1 );
	m_pendingLine->Hide();

	bContentSizer->Add( m_pendingLine, 0, wxBOTTOM|wxEXPAND, 5 );

	wxBoxSizer* bReviewSizer;
	bReviewSizer = new wxBoxSizer( wxHORIZONTAL );

	m_reviewLine = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_reviewLine->Wrap( -1 );
	bReviewSizer->Add( m_reviewLine, 1, wxALIGN_CENTER_VERTICAL|wxRIGHT, 5 );

	m_reviewLink = new wxHyperlinkCtrl( this, wxID_ANY, _("View"), wxEmptyString, wxDefaultPosition, wxDefaultSize, wxHL_ALIGN_RIGHT|wxNO_BORDER );
	m_reviewLink->Hide();

	bReviewSizer->Add( m_reviewLink, 0, wxALIGN_CENTER_VERTICAL, 0 );


	bContentSizer->Add( bReviewSizer, 0, wxBOTTOM|wxEXPAND, 5 );

	m_ecoLine = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_ecoLine->Wrap( -1 );
	m_ecoLine->Hide();

	bContentSizer->Add( m_ecoLine, 0, wxBOTTOM|wxEXPAND, 5 );

	m_list = new wxListView( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLC_HRULES|wxLC_REPORT );
	m_list->SetMinSize( wxSize( 760,340 ) );

	bContentSizer->Add( m_list, 1, wxEXPAND, 0 );

	m_noteLabel = new wxStaticText( this, wxID_ANY, _("Release note:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_noteLabel->Wrap( -1 );
	bContentSizer->Add( m_noteLabel, 0, wxTOP, 5 );

	m_releaseNote = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE );
	m_releaseNote->SetMinSize( wxSize( -1,60 ) );

	bContentSizer->Add( m_releaseNote, 0, wxEXPAND|wxTOP, 2 );


	bMainSizer->Add( bContentSizer, 1, wxEXPAND|wxALL, 10 );

	wxBoxSizer* bButtonRow;
	bButtonRow = new wxBoxSizer( wxHORIZONTAL );

	m_exceptionButton = new wxButton( this, wxID_ANY, _("Record Exception..."), wxDefaultPosition, wxDefaultSize, 0 );
	bButtonRow->Add( m_exceptionButton, 0, wxALIGN_CENTER_VERTICAL|wxRIGHT, 5 );

	m_sdbSizer = new wxStdDialogButtonSizer();
	m_sdbSizerOK = new wxButton( this, wxID_OK );
	m_sdbSizer->AddButton( m_sdbSizerOK );
	m_sdbSizerCancel = new wxButton( this, wxID_CANCEL );
	m_sdbSizer->AddButton( m_sdbSizerCancel );
	m_sdbSizer->Realize();

	bButtonRow->Add( m_sdbSizer, 1, wxEXPAND, 0 );


	bMainSizer->Add( bButtonRow, 0, wxEXPAND|wxALL, 5 );


	this->SetSizer( bMainSizer );
	this->Layout();
	bMainSizer->Fit( this );

	this->Centre( wxBOTH );
}

DIALOG_MDW_DESIGN_RELEASE_BASE::~DIALOG_MDW_DESIGN_RELEASE_BASE()
{
}
