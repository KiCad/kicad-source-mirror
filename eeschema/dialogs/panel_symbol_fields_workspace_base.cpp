///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6a)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "widgets/wx_grid.h"

#include "panel_symbol_fields_workspace_base.h"

///////////////////////////////////////////////////////////////////////////

PANEL_SYMBOL_FIELDS_WORKSPACE_BASE::PANEL_SYMBOL_FIELDS_WORKSPACE_BASE( wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size, long style, const wxString& name ) : wxPanel( parent, id, pos, size, style, name )
{
	wxBoxSizer* bMainSizer;
	bMainSizer = new wxBoxSizer( wxVERTICAL );

	wxBoxSizer* bHeaderSizer;
	bHeaderSizer = new wxBoxSizer( wxHORIZONTAL );

	m_header = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_header->Wrap( -1 );
	bHeaderSizer->Add( m_header, 1, wxALIGN_CENTER_VERTICAL|wxRIGHT, 5 );

	m_refresh = new wxButton( this, wxID_ANY, _("Refresh"), wxDefaultPosition, wxDefaultSize, 0 );
	bHeaderSizer->Add( m_refresh, 0, wxALIGN_CENTER_VERTICAL, 5 );


	bMainSizer->Add( bHeaderSizer, 0, wxEXPAND|wxLEFT|wxRIGHT|wxTOP, 5 );

	wxBoxSizer* bActivitySizer;
	bActivitySizer = new wxBoxSizer( wxVERTICAL );

	m_activity = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_activity->Wrap( -1 );
	bActivitySizer->Add( m_activity, 0, wxEXPAND|wxBOTTOM, 5 );

	m_activityLink = new wxHyperlinkCtrl( this, wxID_ANY, _("Change Orders and Reviews..."), wxEmptyString, wxDefaultPosition, wxDefaultSize, wxHL_DEFAULT_STYLE );
	bActivitySizer->Add( m_activityLink, 0, 0, 5 );


	bMainSizer->Add( bActivitySizer, 0, wxEXPAND|wxLEFT|wxRIGHT|wxTOP, 5 );

	wxBoxSizer* bFilterSizer;
	bFilterSizer = new wxBoxSizer( wxHORIZONTAL );

	m_differencesOnly = new wxCheckBox( this, wxID_ANY, _("Show differences only"), wxDefaultPosition, wxDefaultSize, 0 );
	m_differencesOnly->SetValue(true);
	bFilterSizer->Add( m_differencesOnly, 0, wxALIGN_CENTER_VERTICAL|wxRIGHT, 5 );


	bFilterSizer->Add( 0, 0, 1, wxEXPAND, 5 );

	m_summary = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_summary->Wrap( -1 );
	bFilterSizer->Add( m_summary, 0, wxALIGN_CENTER_VERTICAL, 5 );


	bMainSizer->Add( bFilterSizer, 0, wxEXPAND|wxALL, 5 );

	wxBoxSizer* bMessageSizer;
	bMessageSizer = new wxBoxSizer( wxHORIZONTAL );

	m_message = new wxStaticText( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_message->Wrap( -1 );
	bMessageSizer->Add( m_message, 0, wxALIGN_CENTER_VERTICAL|wxRIGHT, 5 );

	m_retry = new wxHyperlinkCtrl( this, wxID_ANY, _("Retry"), wxEmptyString, wxDefaultPosition, wxDefaultSize, wxHL_DEFAULT_STYLE );
	bMessageSizer->Add( m_retry, 0, wxALIGN_CENTER_VERTICAL, 5 );


	bMainSizer->Add( bMessageSizer, 0, wxEXPAND|wxLEFT|wxRIGHT|wxBOTTOM, 5 );

	m_grid = new WX_GRID( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, 0 );

	// Grid
	m_grid->CreateGrid( 0, 6 );
	m_grid->EnableEditing( false );
	m_grid->EnableGridLines( true );
	m_grid->EnableDragGridSize( false );
	m_grid->SetMargins( 0, 0 );

	// Columns
	m_grid->EnableDragColMove( false );
	m_grid->EnableDragColSize( true );
	m_grid->SetColLabelValue( 0, _("Status") );
	m_grid->SetColLabelValue( 1, _("Design") );
	m_grid->SetColLabelValue( 2, _("Design Qty") );
	m_grid->SetColLabelValue( 3, _("Workspace") );
	m_grid->SetColLabelValue( 4, _("Workspace Part") );
	m_grid->SetColLabelValue( 5, _("Workspace Qty") );
	m_grid->SetColLabelSize( wxGRID_AUTOSIZE );
	m_grid->SetColLabelAlignment( wxALIGN_CENTER, wxALIGN_CENTER );

	// Rows
	m_grid->EnableDragRowSize( true );
	m_grid->SetRowLabelSize( 0 );
	m_grid->SetRowLabelAlignment( wxALIGN_CENTER, wxALIGN_CENTER );

	// Label Appearance

	// Cell Defaults
	m_grid->SetDefaultCellAlignment( wxALIGN_LEFT, wxALIGN_CENTER );
	bMainSizer->Add( m_grid, 1, wxEXPAND|wxLEFT|wxRIGHT|wxBOTTOM, 5 );


	this->SetSizer( bMainSizer );
	this->Layout();
	bMainSizer->Fit( this );
}

PANEL_SYMBOL_FIELDS_WORKSPACE_BASE::~PANEL_SYMBOL_FIELDS_WORKSPACE_BASE()
{
}
