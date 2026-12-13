///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "widgets/std_bitmap_button.h"

#include "panel_setup_tuning_profiles_base.h"

///////////////////////////////////////////////////////////////////////////

PANEL_SETUP_TUNING_PROFILES_BASE::PANEL_SETUP_TUNING_PROFILES_BASE( wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size, long style, const wxString& name ) : wxPanel( parent, id, pos, size, style, name )
{
	wxFlexGridSizer* fgSizer1;
	fgSizer1 = new wxFlexGridSizer( 0, 1, 0, 0 );
	fgSizer1->AddGrowableCol( 0 );
	fgSizer1->AddGrowableRow( 3 );
	fgSizer1->SetFlexibleDirection( wxBOTH );
	fgSizer1->SetNonFlexibleGrowMode( wxFLEX_GROWMODE_ALL );

	m_tuningProfilesLabel = new wxStaticText( this, wxID_ANY, _("Tuning Profiles"), wxDefaultPosition, wxDefaultSize, 0 );
	m_tuningProfilesLabel->Wrap( -1 );
	fgSizer1->Add( m_tuningProfilesLabel, 0, wxLEFT|wxRIGHT|wxTOP, 13 );

	m_staticline1 = new wxStaticLine( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLI_HORIZONTAL );
	fgSizer1->Add( m_staticline1, 0, wxEXPAND | wxALL, 5 );

	m_tuningProfilesHelp = new wxStaticText( this, wxID_ANY, _("A tuning profile gives each layer a propagation delay, so net classes can be tuned by time instead of length."), wxDefaultPosition, wxDefaultSize, 0 );
	m_tuningProfilesHelp->Wrap( -1 );
	fgSizer1->Add( m_tuningProfilesHelp, 0, wxLEFT|wxRIGHT|wxTOP, 13 );

	m_tuningProfiles = new wxNotebook( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, 0 );

	fgSizer1->Add( m_tuningProfiles, 1, wxEXPAND | wxALL, 5 );

	wxBoxSizer* bSizer91;
	bSizer91 = new wxBoxSizer( wxHORIZONTAL );

	m_addTuningProfileButton = new STD_BITMAP_BUTTON( this, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxDefaultSize, wxBU_AUTODRAW|0 );
	m_addTuningProfileButton->SetToolTip( _("Add a tuning profile") );

	bSizer91->Add( m_addTuningProfileButton, 0, wxTOP|wxBOTTOM|wxLEFT, 5 );


	bSizer91->Add( 20, 0, 1, wxEXPAND, 5 );

	m_removeTuningProfileButton = new STD_BITMAP_BUTTON( this, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxDefaultSize, wxBU_AUTODRAW|0 );
	m_removeTuningProfileButton->SetToolTip( _("Delete the selected tuning profile") );

	bSizer91->Add( m_removeTuningProfileButton, 0, wxTOP|wxBOTTOM|wxLEFT, 5 );


	fgSizer1->Add( bSizer91, 1, wxTOP, 5 );


	this->SetSizer( fgSizer1 );
	this->Layout();

	// Connect Events
	m_addTuningProfileButton->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_SETUP_TUNING_PROFILES_BASE::OnAddTuningProfileClick ), NULL, this );
	m_removeTuningProfileButton->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_SETUP_TUNING_PROFILES_BASE::OnRemoveTuningProfileClick ), NULL, this );
}

PANEL_SETUP_TUNING_PROFILES_BASE::~PANEL_SETUP_TUNING_PROFILES_BASE()
{
}
