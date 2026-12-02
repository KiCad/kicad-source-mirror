///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "widgets/std_bitmap_button.h"

#include "dialog_export_older_version_base.h"

///////////////////////////////////////////////////////////////////////////

DIALOG_EXPORT_OLDER_VERSION_BASE::DIALOG_EXPORT_OLDER_VERSION_BASE( wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style ) : DIALOG_SHIM( parent, id, title, pos, size, style )
{
	this->SetSizeHints( wxDefaultSize, wxDefaultSize );

	wxBoxSizer* bSizerMain;
	bSizerMain = new wxBoxSizer( wxVERTICAL );

	wxGridBagSizer* gbSizer1;
	gbSizer1 = new wxGridBagSizer( 5, 5 );
	gbSizer1->SetFlexibleDirection( wxBOTH );
	gbSizer1->SetNonFlexibleGrowMode( wxFLEX_GROWMODE_SPECIFIED );

	m_targetLabel = new wxStaticText( this, wxID_ANY, _("Target version:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_targetLabel->Wrap( -1 );
	gbSizer1->Add( m_targetLabel, wxGBPosition( 0, 0 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	wxArrayString m_targetChoiceChoices;
	m_targetChoice = new wxChoice( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_targetChoiceChoices, 0 );
	m_targetChoice->SetSelection( 0 );
	gbSizer1->Add( m_targetChoice, wxGBPosition( 0, 1 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL|wxEXPAND|wxRIGHT|wxLEFT, 5 );

	m_variantLabel = new wxStaticText( this, wxID_ANY, _("Variant:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_variantLabel->Wrap( -1 );
	gbSizer1->Add( m_variantLabel, wxGBPosition( 1, 0 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL|wxEXPAND, 5 );

	wxArrayString m_variantChoiceChoices;
	m_variantChoice = new wxChoice( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_variantChoiceChoices, 0 );
	m_variantChoice->SetSelection( 0 );
	gbSizer1->Add( m_variantChoice, wxGBPosition( 1, 1 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL|wxEXPAND|wxRIGHT|wxLEFT, 5 );

	m_destLabel = new wxStaticText( this, wxID_ANY, _("Destination folder:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_destLabel->Wrap( -1 );
	gbSizer1->Add( m_destLabel, wxGBPosition( 2, 0 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	wxBoxSizer* bDestPicker;
	bDestPicker = new wxBoxSizer( wxHORIZONTAL );

	m_destFolder = new wxTextCtrl( this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_destFolder->SetMinSize( wxSize( 360,-1 ) );

	bDestPicker->Add( m_destFolder, 1, wxALIGN_CENTER_VERTICAL, 5 );

	m_browseButton = new STD_BITMAP_BUTTON( this, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxDefaultSize, wxBU_AUTODRAW|0 );
	m_browseButton->SetToolTip( _("Browse") );

	bDestPicker->Add( m_browseButton, 0, wxALIGN_LEFT|wxALIGN_CENTER_VERTICAL|wxLEFT, 2 );


	gbSizer1->Add( bDestPicker, wxGBPosition( 2, 1 ), wxGBSpan( 1, 2 ), wxEXPAND, 5 );


	gbSizer1->AddGrowableCol( 2 );

	bSizerMain->Add( gbSizer1, 0, wxEXPAND|wxALL, 10 );

	wxBoxSizer* bMargins;
	bMargins = new wxBoxSizer( wxVERTICAL );

	m_cbDropInsteadOfApproximate = new wxCheckBox( this, wxID_ANY, _("Drop features instead of approximating them"), wxDefaultPosition, wxDefaultSize, 0 );
	m_cbDropInsteadOfApproximate->SetToolTip( _("Omit features that would otherwise be approximated. This may remove drawing or electrical data from the exported copy.") );

	bMargins->Add( m_cbDropInsteadOfApproximate, 0, wxEXPAND|wxTOP|wxRIGHT|wxLEFT, 5 );


	bSizerMain->Add( bMargins, 0, wxEXPAND|wxALL, 5 );

	m_sdbSizer = new wxStdDialogButtonSizer();
	m_sdbSizerOK = new wxButton( this, wxID_OK );
	m_sdbSizer->AddButton( m_sdbSizerOK );
	m_sdbSizerCancel = new wxButton( this, wxID_CANCEL );
	m_sdbSizer->AddButton( m_sdbSizerCancel );
	m_sdbSizer->Realize();

	bSizerMain->Add( m_sdbSizer, 0, wxALL|wxEXPAND, 5 );


	this->SetSizer( bSizerMain );
	this->Layout();
	bSizerMain->Fit( this );

	this->Centre( wxBOTH );
}

DIALOG_EXPORT_OLDER_VERSION_BASE::~DIALOG_EXPORT_OLDER_VERSION_BASE()
{
}
