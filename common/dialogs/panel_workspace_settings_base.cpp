///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6a)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "panel_workspace_settings_base.h"

///////////////////////////////////////////////////////////////////////////

PANEL_WORKSPACE_SETTINGS_BASE::PANEL_WORKSPACE_SETTINGS_BASE( wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size, long style, const wxString& name ) : RESETTABLE_PANEL( parent, id, pos, size, style, name )
{
	wxBoxSizer* bPanelSizer;
	bPanelSizer = new wxBoxSizer( wxVERTICAL );

	m_enableIntegration = new wxCheckBox( this, wxID_ANY, _("Enable workspace integration"), wxDefaultPosition, wxDefaultSize, 0 );
	m_enableIntegration->SetToolTip( _("Connect projects and team libraries to a Git or PLM server") );

	bPanelSizer->Add( m_enableIntegration, 0, wxALL, 5 );

	wxBoxSizer* bBackendSizer;
	bBackendSizer = new wxBoxSizer( wxHORIZONTAL );

	m_backendLabel = new wxStaticText( this, wxID_ANY, _("Default backend:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_backendLabel->Wrap( -1 );
	bBackendSizer->Add( m_backendLabel, 0, wxALL|wxALIGN_CENTER_VERTICAL, 5 );

	wxArrayString m_defaultBackendChoices;
	m_defaultBackend = new wxChoice( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_defaultBackendChoices, 0 );
	m_defaultBackend->SetSelection( 0 );
	m_defaultBackend->SetToolTip( _("Backend offered first when connecting a project or team library") );

	bBackendSizer->Add( m_defaultBackend, 1, wxALL|wxALIGN_CENTER_VERTICAL, 5 );


	bPanelSizer->Add( bBackendSizer, 0, wxEXPAND, 0 );


	this->SetSizer( bPanelSizer );
	this->Layout();
	bPanelSizer->Fit( this );
}

PANEL_WORKSPACE_SETTINGS_BASE::~PANEL_WORKSPACE_SETTINGS_BASE()
{
}
