///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "widgets/wx_grid.h"

#include "dialog_multichannel_repeat_layout_base.h"

///////////////////////////////////////////////////////////////////////////

DIALOG_MULTICHANNEL_REPEAT_LAYOUT_BASE::DIALOG_MULTICHANNEL_REPEAT_LAYOUT_BASE( wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style ) : DIALOG_SHIM( parent, id, title, pos, size, style )
{
	this->SetSizeHints( wxSize( -1,-1 ), wxDefaultSize );

	wxBoxSizer* bMainSizer;
	bMainSizer = new wxBoxSizer( wxVERTICAL );

	wxBoxSizer* bSizerMargins;
	bSizerMargins = new wxBoxSizer( wxVERTICAL );

	wxGridSizer* gSizerReference;
	gSizerReference = new wxGridSizer( 0, 2, 0, 40 );

	wxBoxSizer* bSizerRAName;
	bSizerRAName = new wxBoxSizer( wxHORIZONTAL );

	m_RANameLabel = new wxStaticText( this, wxID_ANY, _("Reference rule area:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_RANameLabel->Wrap( -1 );
	bSizerRAName->Add( m_RANameLabel, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 5 );

	m_refRAName = new wxStaticText( this, wxID_ANY, _("MyLabel"), wxDefaultPosition, wxDefaultSize, 0 );
	m_refRAName->Wrap( -1 );
	bSizerRAName->Add( m_refRAName, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 5 );


	gSizerReference->Add( bSizerRAName, 1, wxEXPAND|wxALIGN_CENTER_VERTICAL, 5 );

	wxBoxSizer* bSizerAnchorFP;
	bSizerAnchorFP = new wxBoxSizer( wxHORIZONTAL );

	m_staticText2 = new wxStaticText( this, wxID_ANY, _("Anchor footprint:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_staticText2->Wrap( -1 );
	bSizerAnchorFP->Add( m_staticText2, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 10 );

	wxArrayString m_refAnchorFpChoices;
	m_refAnchorFp = new wxChoice( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_refAnchorFpChoices, 0 );
	m_refAnchorFp->SetSelection( 0 );
	m_refAnchorFp->SetToolTip( _("Optional, use for precise and/or rotated placement.\nSelect reference rule area footprint, place corresponding\ntarget rule area footprint(s).") );
	m_refAnchorFp->SetMaxSize( wxSize( -1,400 ) );

	bSizerAnchorFP->Add( m_refAnchorFp, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 5 );


	gSizerReference->Add( bSizerAnchorFP, 1, wxEXPAND|wxALIGN_CENTER_VERTICAL, 10 );


	bSizerMargins->Add( gSizerReference, 0, wxEXPAND|wxTOP, 5 );

	m_staticline1 = new wxStaticLine( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLI_HORIZONTAL );
	bSizerMargins->Add( m_staticline1, 0, wxEXPAND|wxTOP|wxBOTTOM, 10 );

	m_targetAreaLabel = new wxStaticText( this, wxID_ANY, _("Target areas:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_targetAreaLabel->Wrap( -1 );
	bSizerMargins->Add( m_targetAreaLabel, 0, wxRIGHT|wxLEFT, 5 );


	bSizerMargins->Add( 0, 3, 0, 0, 5 );

	m_raGrid = new WX_GRID( this, wxID_ANY, wxDefaultPosition, wxSize( -1,-1 ), wxVSCROLL );

	// Grid
	m_raGrid->CreateGrid( 0, 4 );
	m_raGrid->EnableEditing( true );
	m_raGrid->EnableGridLines( true );
	m_raGrid->EnableDragGridSize( false );
	m_raGrid->SetMargins( 0, 0 );

	// Columns
	m_raGrid->SetColSize( 0, 50 );
	m_raGrid->SetColSize( 1, 320 );
	m_raGrid->SetColSize( 2, 320 );
	m_raGrid->SetColSize( 3, 50 );
	m_raGrid->EnableDragColMove( false );
	m_raGrid->EnableDragColSize( true );
	m_raGrid->SetColLabelValue( 0, _("Copy") );
	m_raGrid->SetColLabelValue( 1, _("Target Rule Area") );
	m_raGrid->SetColLabelValue( 2, _("Status") );
	m_raGrid->SetColLabelValue( 3, _("Details") );
	m_raGrid->SetColLabelSize( wxGRID_AUTOSIZE );
	m_raGrid->SetColLabelAlignment( wxALIGN_CENTER, wxALIGN_CENTER );

	// Rows
	m_raGrid->AutoSizeRows();
	m_raGrid->EnableDragRowSize( false );
	m_raGrid->SetRowLabelSize( 0 );
	m_raGrid->SetRowLabelAlignment( wxALIGN_CENTER, wxALIGN_CENTER );

	// Label Appearance

	// Cell Defaults
	m_raGrid->SetDefaultCellAlignment( wxALIGN_LEFT, wxALIGN_CENTER );
	m_raGrid->SetMinSize( wxSize( 760,100 ) );

	bSizerMargins->Add( m_raGrid, 1, wxEXPAND|wxBOTTOM|wxRIGHT|wxLEFT, 5 );

	wxGridSizer* gSizerOptions;
	gSizerOptions = new wxGridSizer( 0, 2, 3, 40 );

	m_cbCopyPlacement = new wxCheckBox( this, wxID_ANY, _("Copy footprint placement"), wxDefaultPosition, wxDefaultSize, 0 );
	gSizerOptions->Add( m_cbCopyPlacement, 0, wxTOP, 5 );

	m_cbGroupItems = new wxCheckBox( this, wxID_ANY, _("Group items with their target rule areas"), wxDefaultPosition, wxDefaultSize, 0 );
	gSizerOptions->Add( m_cbGroupItems, 0, wxTOP, 5 );

	m_cbCopyRouting = new wxCheckBox( this, wxID_ANY, _("Copy routing"), wxDefaultPosition, wxDefaultSize, 0 );
	gSizerOptions->Add( m_cbCopyRouting, 0, wxTOP, 5 );

	m_cbIncludeLockedComponents = new wxCheckBox( this, wxID_ANY, _("Include locked items"), wxDefaultPosition, wxDefaultSize, 0 );
	m_cbIncludeLockedComponents->SetToolTip( _("Copy from reference area + delete / update in target area if included") );

	gSizerOptions->Add( m_cbIncludeLockedComponents, 0, wxTOP, 5 );

	m_cbCopyOnlyConnectedRouting = new wxCheckBox( this, wxID_ANY, _("Restrict to routing connected within the area"), wxDefaultPosition, wxDefaultSize, 0 );
	m_cbCopyOnlyConnectedRouting->SetValue(true);
	m_cbCopyOnlyConnectedRouting->SetToolTip( _("Can be useful if unrelated tracks pass through the area") );

	gSizerOptions->Add( m_cbCopyOnlyConnectedRouting, 0, wxLEFT, 25 );

	m_cbLinkAreas = new wxCheckBox( this, wxID_ANY, _("Link these areas"), wxDefaultPosition, wxDefaultSize, 0 );
	m_cbLinkAreas->SetToolTip( _("Update Linked Layouts copies a selected area to the others. Unlink Layout detaches it") );

	gSizerOptions->Add( m_cbLinkAreas, 0, wxTOP, 5 );

	m_cbCopyOtherItems = new wxCheckBox( this, wxID_ANY, _("Copy other items"), wxDefaultPosition, wxDefaultSize, 0 );
	m_cbCopyOtherItems->SetToolTip( _("Copy text, shapes, zones, and other items inside the source rule area") );

	gSizerOptions->Add( m_cbCopyOtherItems, 0, 0, 5 );

	m_cbLooseMatching = new wxCheckBox( this, wxID_ANY, _("Allow loose matching"), wxDefaultPosition, wxDefaultSize, 0 );
	m_cbLooseMatching->SetToolTip( _("Also offer channels that lack some of the selected parts on the edge of the circuit; those parts are left out of every channel") );

	gSizerOptions->Add( m_cbLooseMatching, 0, wxTOP, 5 );


	bSizerMargins->Add( gSizerOptions, 0, wxEXPAND|wxTOP|wxLEFT, 5 );


	bMainSizer->Add( bSizerMargins, 1, wxEXPAND|wxTOP|wxRIGHT|wxLEFT, 5 );

	m_sdbSizerStdButtons = new wxStdDialogButtonSizer();
	m_sdbSizerStdButtonsOK = new wxButton( this, wxID_OK );
	m_sdbSizerStdButtons->AddButton( m_sdbSizerStdButtonsOK );
	m_sdbSizerStdButtonsCancel = new wxButton( this, wxID_CANCEL );
	m_sdbSizerStdButtons->AddButton( m_sdbSizerStdButtonsCancel );
	m_sdbSizerStdButtons->Realize();

	bMainSizer->Add( m_sdbSizerStdButtons, 0, wxALL|wxEXPAND, 5 );


	this->SetSizer( bMainSizer );
	this->Layout();
	bMainSizer->Fit( this );

	// Connect Events
	this->Connect( wxEVT_INIT_DIALOG, wxInitDialogEventHandler( DIALOG_MULTICHANNEL_REPEAT_LAYOUT_BASE::OnInitDlg ) );
	this->Connect( wxEVT_UPDATE_UI, wxUpdateUIEventHandler( DIALOG_MULTICHANNEL_REPEAT_LAYOUT_BASE::OnUpdateUI ) );
}

DIALOG_MULTICHANNEL_REPEAT_LAYOUT_BASE::~DIALOG_MULTICHANNEL_REPEAT_LAYOUT_BASE()
{
	// Disconnect Events
	this->Disconnect( wxEVT_INIT_DIALOG, wxInitDialogEventHandler( DIALOG_MULTICHANNEL_REPEAT_LAYOUT_BASE::OnInitDlg ) );
	this->Disconnect( wxEVT_UPDATE_UI, wxUpdateUIEventHandler( DIALOG_MULTICHANNEL_REPEAT_LAYOUT_BASE::OnUpdateUI ) );

}
