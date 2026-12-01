///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6a)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "panel_mdw_versions_base.h"

///////////////////////////////////////////////////////////////////////////

PANEL_MDW_VERSIONS_BASE::PANEL_MDW_VERSIONS_BASE( wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size, long style, const wxString& name ) : wxPanel( parent, id, pos, size, style, name )
{
	wxBoxSizer* bPanelSizer;
	bPanelSizer = new wxBoxSizer( wxVERTICAL );

	m_versionsLabel = new wxStaticText( this, wxID_ANY, _("Versions:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_versionsLabel->Wrap( -1 );
	bPanelSizer->Add( m_versionsLabel, 0, wxBOTTOM, 5 );

	m_splitter = new wxSplitterWindow( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_3DSASH|wxSP_LIVE_UPDATE );
	m_splitter->SetSashGravity( 0 );
	m_splitter->SetMinimumPaneSize( 60 );

	m_listPanel = new wxPanel( m_splitter, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL );
	wxBoxSizer* bListSizer;
	bListSizer = new wxBoxSizer( wxVERTICAL );

	m_list = new wxListCtrl( m_listPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLC_REPORT );
	bListSizer->Add( m_list, 1, wxEXPAND, 0 );


	m_listPanel->SetSizer( bListSizer );
	m_listPanel->Layout();
	bListSizer->Fit( m_listPanel );
	m_splitter->Initialize( m_listPanel );
	bPanelSizer->Add( m_splitter, 1, wxEXPAND, 0 );

	m_copyStatus = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_MIDDLE|wxST_NO_AUTORESIZE );
	m_copyStatus->Wrap( -1 );
	m_copyStatus->Hide();

	bPanelSizer->Add( m_copyStatus, 0, wxEXPAND|wxTOP, 5 );

	wxBoxSizer* bButtonSizer;
	bButtonSizer = new wxBoxSizer( wxHORIZONTAL );

	m_saveCopyButton = new wxButton( this, wxID_ANY, _("Save Copy..."), wxDefaultPosition, wxDefaultSize, 0 );
	m_saveCopyButton->Enable( false );
	m_saveCopyButton->SetToolTip( _("Save the selected version to a file.") );

	bButtonSizer->Add( m_saveCopyButton, 0, wxALL, 5 );

	m_compareButton = new wxButton( this, wxID_ANY, _("Compare"), wxDefaultPosition, wxDefaultSize, 0 );
	m_compareButton->Enable( false );
	m_compareButton->SetToolTip( _("Select a version to compare it with the previous one.") );

	bButtonSizer->Add( m_compareButton, 0, wxALL, 5 );


	bPanelSizer->Add( bButtonSizer, 0, wxALIGN_RIGHT, 0 );


	this->SetSizer( bPanelSizer );
	this->Layout();
	bPanelSizer->Fit( this );
}

PANEL_MDW_VERSIONS_BASE::~PANEL_MDW_VERSIONS_BASE()
{
}
