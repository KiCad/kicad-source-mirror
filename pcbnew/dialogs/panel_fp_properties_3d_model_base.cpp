///////////////////////////////////////////////////////////////////////////
// C++ code generated with wxFormBuilder (version 4.2.1-0-g80c4cb6)
// http://www.wxformbuilder.org/
//
// PLEASE DO *NOT* EDIT THIS FILE!
///////////////////////////////////////////////////////////////////////////

#include "widgets/color_swatch.h"
#include "widgets/std_bitmap_button.h"
#include "widgets/wx_grid.h"

#include "panel_fp_properties_3d_model_base.h"

///////////////////////////////////////////////////////////////////////////

PANEL_FP_PROPERTIES_3D_MODEL_BASE::PANEL_FP_PROPERTIES_3D_MODEL_BASE( wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size, long style, const wxString& name ) : wxPanel( parent, id, pos, size, style, name )
{
	bSizerMain3D = new wxBoxSizer( wxVERTICAL );

	m_splitter1 = new wxSplitterWindow( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_3DSASH|wxSP_LIVE_UPDATE );
	m_splitter1->SetMinimumPaneSize( 60 );

	m_upperPanel = new wxPanel( m_splitter1, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL );
	wxBoxSizer* bSizer4;
	bSizer4 = new wxBoxSizer( wxVERTICAL );

	m_modelsGrid = new WX_GRID( m_upperPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_SIMPLE );

	// Grid
	m_modelsGrid->CreateGrid( 2, 3 );
	m_modelsGrid->EnableEditing( true );
	m_modelsGrid->EnableGridLines( false );
	m_modelsGrid->EnableDragGridSize( false );
	m_modelsGrid->SetMargins( 0, 0 );

	// Columns
	m_modelsGrid->SetColSize( 0, 20 );
	m_modelsGrid->SetColSize( 1, 120 );
	m_modelsGrid->SetColSize( 2, 48 );
	m_modelsGrid->EnableDragColMove( false );
	m_modelsGrid->EnableDragColSize( false );
	m_modelsGrid->SetColLabelValue( 0, wxEmptyString );
	m_modelsGrid->SetColLabelValue( 1, _("3D Model(s)") );
	m_modelsGrid->SetColLabelValue( 2, _("Show") );
	m_modelsGrid->SetColLabelSize( 22 );
	m_modelsGrid->SetColLabelAlignment( wxALIGN_LEFT, wxALIGN_CENTER );

	// Rows
	m_modelsGrid->EnableDragRowSize( false );
	m_modelsGrid->SetRowLabelSize( 0 );
	m_modelsGrid->SetRowLabelAlignment( wxALIGN_CENTER, wxALIGN_CENTER );

	// Label Appearance

	// Cell Defaults
	m_modelsGrid->SetDefaultCellAlignment( wxALIGN_LEFT, wxALIGN_CENTER );
	bSizer4->Add( m_modelsGrid, 1, wxEXPAND|wxTOP|wxRIGHT|wxLEFT, 5 );

	wxBoxSizer* bSizer3DButtons;
	bSizer3DButtons = new wxBoxSizer( wxHORIZONTAL );

	m_button3DShapeAdd = new STD_BITMAP_BUTTON( m_upperPanel, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxSize( -1,-1 ), wxBU_AUTODRAW|0 );
	bSizer3DButtons->Add( m_button3DShapeAdd, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 5 );

	m_button3DShapeBrowse = new STD_BITMAP_BUTTON( m_upperPanel, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxSize( -1,-1 ), wxBU_AUTODRAW|0 );
	bSizer3DButtons->Add( m_button3DShapeBrowse, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 5 );


	bSizer3DButtons->Add( 20, 0, 0, 0, 5 );

	m_button3DShapeRemove = new STD_BITMAP_BUTTON( m_upperPanel, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxSize( -1,-1 ), wxBU_AUTODRAW|0 );
	bSizer3DButtons->Add( m_button3DShapeRemove, 0, wxALIGN_CENTER_VERTICAL, 5 );


	bSizer3DButtons->Add( 50, 0, 1, wxEXPAND, 5 );

	m_workingDirLabel = new wxStaticText( m_upperPanel, wxID_ANY, _("Working directory:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_workingDirLabel->Wrap( -1 );
	bSizer3DButtons->Add( m_workingDirLabel, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 5 );

	wxString m_configuredPathChoiceChoices[] = { _("Automatic") };
	int m_configuredPathChoiceNChoices = sizeof( m_configuredPathChoiceChoices ) / sizeof( wxString );
	m_configuredPathChoice = new wxChoice( m_upperPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_configuredPathChoiceNChoices, m_configuredPathChoiceChoices, 0 );
	m_configuredPathChoice->SetSelection( 0 );
	m_configuredPathChoice->SetToolTip( _("Choose the folder used when opening the 3D model picker") );
	m_configuredPathChoice->SetMaxSize( wxSize( 400,-1 ) );

	bSizer3DButtons->Add( m_configuredPathChoice, 0, wxALL|wxALIGN_CENTER_VERTICAL, 5 );

	m_buttonConfig3DPaths = new wxButton( m_upperPanel, wxID_ANY, _("Configure Paths..."), wxDefaultPosition, wxDefaultSize, 0 );
	bSizer3DButtons->Add( m_buttonConfig3DPaths, 0, wxALL|wxALIGN_CENTER_VERTICAL, 5 );


	bSizer4->Add( bSizer3DButtons, 0, wxEXPAND|wxTOP|wxBOTTOM, 2 );


	bSizer4->Add( 0, 5, 0, 0, 5 );

	m_enableExtrusionCheckbox = new wxCheckBox( m_upperPanel, wxID_ANY, _("Extruded 3D body"), wxDefaultPosition, wxDefaultSize, 0 );
	m_enableExtrusionCheckbox->SetToolTip( _("Enable extruded 3D model for this footprint") );

	bSizer4->Add( m_enableExtrusionCheckbox, 0, wxALL, 5 );

	m_sizerExtrusion = new wxBoxSizer( wxVERTICAL );

	wxGridBagSizer* gbSizerExtrusion;
	gbSizerExtrusion = new wxGridBagSizer( 5, 5 );
	gbSizerExtrusion->SetFlexibleDirection( wxBOTH );
	gbSizerExtrusion->SetNonFlexibleGrowMode( wxFLEX_GROWMODE_SPECIFIED );
	gbSizerExtrusion->SetEmptyCellSize( wxSize( 40,-1 ) );

	m_componentHeightLabel = new wxStaticText( m_upperPanel, wxID_ANY, _("Overall height:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_componentHeightLabel->Wrap( -1 );
	gbSizerExtrusion->Add( m_componentHeightLabel, wxGBPosition( 0, 0 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_componentHeightCtrl = new wxTextCtrl( m_upperPanel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_componentHeightCtrl->SetMinSize( wxSize( 100,-1 ) );

	gbSizerExtrusion->Add( m_componentHeightCtrl, wxGBPosition( 0, 1 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_componentHeightUnits = new wxStaticText( m_upperPanel, wxID_ANY, _("mm"), wxDefaultPosition, wxDefaultSize, 0 );
	m_componentHeightUnits->Wrap( -1 );
	gbSizerExtrusion->Add( m_componentHeightUnits, wxGBPosition( 0, 2 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_standoffHeightLabel = new wxStaticText( m_upperPanel, wxID_ANY, _("Standoff height:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_standoffHeightLabel->Wrap( -1 );
	gbSizerExtrusion->Add( m_standoffHeightLabel, wxGBPosition( 1, 0 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_standoffHeightCtrl = new wxTextCtrl( m_upperPanel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 );
	m_standoffHeightCtrl->SetMinSize( wxSize( 100,-1 ) );

	gbSizerExtrusion->Add( m_standoffHeightCtrl, wxGBPosition( 1, 1 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_standoffHeightUnits = new wxStaticText( m_upperPanel, wxID_ANY, _("mm"), wxDefaultPosition, wxDefaultSize, 0 );
	m_standoffHeightUnits->Wrap( -1 );
	gbSizerExtrusion->Add( m_standoffHeightUnits, wxGBPosition( 1, 2 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	m_extrusionLayerLabel = new wxStaticText( m_upperPanel, wxID_ANY, _("Extrusion source:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_extrusionLayerLabel->Wrap( -1 );
	gbSizerExtrusion->Add( m_extrusionLayerLabel, wxGBPosition( 0, 4 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	wxString m_extrusionLayerChoiceChoices[] = { _("Auto"), _("Courtyard layer"), _("Fabrication layer"), _("Silkscreen layer"), _("Pin bounding box") };
	int m_extrusionLayerChoiceNChoices = sizeof( m_extrusionLayerChoiceChoices ) / sizeof( wxString );
	m_extrusionLayerChoice = new wxChoice( m_upperPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_extrusionLayerChoiceNChoices, m_extrusionLayerChoiceChoices, 0 );
	m_extrusionLayerChoice->SetSelection( 0 );
	gbSizerExtrusion->Add( m_extrusionLayerChoice, wxGBPosition( 0, 5 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL|wxEXPAND, 5 );

	m_extrusionMaterialLabel = new wxStaticText( m_upperPanel, wxID_ANY, _("Material:"), wxDefaultPosition, wxDefaultSize, 0 );
	m_extrusionMaterialLabel->Wrap( -1 );
	gbSizerExtrusion->Add( m_extrusionMaterialLabel, wxGBPosition( 1, 4 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL, 5 );

	wxBoxSizer* bSizer9;
	bSizer9 = new wxBoxSizer( wxHORIZONTAL );

	wxString m_extrusionMaterialChoiceChoices[] = { _("Plastic"), _("Matte"), _("Metal"), _("Copper") };
	int m_extrusionMaterialChoiceNChoices = sizeof( m_extrusionMaterialChoiceChoices ) / sizeof( wxString );
	m_extrusionMaterialChoice = new wxChoice( m_upperPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, m_extrusionMaterialChoiceNChoices, m_extrusionMaterialChoiceChoices, 0 );
	m_extrusionMaterialChoice->SetSelection( 0 );
	bSizer9->Add( m_extrusionMaterialChoice, 1, wxALIGN_CENTER_VERTICAL, 5 );

	m_extrusionColorSwatch = new COLOR_SWATCH( m_upperPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, 0 );
	m_extrusionColorSwatch->SetToolTip( _("Color of the extruded body. Overrides the material default.") );

	bSizer9->Add( m_extrusionColorSwatch, 0, wxALIGN_CENTER_VERTICAL|wxLEFT, 5 );


	gbSizerExtrusion->Add( bSizer9, wxGBPosition( 1, 5 ), wxGBSpan( 1, 1 ), wxEXPAND|wxALIGN_CENTER_VERTICAL, 5 );

	m_showExtrusionCheckbox = new wxCheckBox( m_upperPanel, wxID_ANY, _("Show"), wxDefaultPosition, wxDefaultSize, 0 );
	m_showExtrusionCheckbox->SetValue(true);
	m_showExtrusionCheckbox->SetToolTip( _("Show extruded 3D model") );

	gbSizerExtrusion->Add( m_showExtrusionCheckbox, wxGBPosition( 0, 7 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL|wxLEFT|wxALIGN_RIGHT, 5 );

	m_buttonExportExtruded = new wxButton( m_upperPanel, wxID_ANY, _("Export..."), wxDefaultPosition, wxDefaultSize, 0 );
	m_buttonExportExtruded->SetToolTip( _("Export generated 3D model") );

	gbSizerExtrusion->Add( m_buttonExportExtruded, wxGBPosition( 1, 7 ), wxGBSpan( 1, 1 ), wxALIGN_CENTER_VERTICAL|wxLEFT, 5 );


	gbSizerExtrusion->AddGrowableCol( 5 );
	gbSizerExtrusion->AddGrowableCol( 6 );

	m_sizerExtrusion->Add( gbSizerExtrusion, 0, wxEXPAND|wxBOTTOM|wxRIGHT|wxLEFT, 5 );


	bSizer4->Add( m_sizerExtrusion, 0, wxEXPAND|wxLEFT, 20 );


	m_upperPanel->SetSizer( bSizer4 );
	m_upperPanel->Layout();
	bSizer4->Fit( m_upperPanel );
	m_lowerPanel = new wxPanel( m_splitter1, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL );
	m_LowerSizer3D = new wxBoxSizer( wxHORIZONTAL );


	m_lowerPanel->SetSizer( m_LowerSizer3D );
	m_lowerPanel->Layout();
	m_LowerSizer3D->Fit( m_lowerPanel );
	m_splitter1->SplitHorizontally( m_upperPanel, m_lowerPanel, -1 );
	bSizerMain3D->Add( m_splitter1, 1, wxEXPAND, 5 );


	this->SetSizer( bSizerMain3D );
	this->Layout();

	// Connect Events
	this->Connect( wxEVT_UPDATE_UI, wxUpdateUIEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnUpdateUI ) );
	m_modelsGrid->Connect( wxEVT_GRID_CELL_CHANGED, wxGridEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::On3DModelCellChanged ), NULL, this );
	m_modelsGrid->Connect( wxEVT_GRID_SELECT_CELL, wxGridEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::On3DModelSelected ), NULL, this );
	m_button3DShapeAdd->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnAdd3DRow ), NULL, this );
	m_button3DShapeBrowse->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnAdd3DModel ), NULL, this );
	m_button3DShapeRemove->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnRemove3DModel ), NULL, this );
	m_buttonConfig3DPaths->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::Cfg3DPath ), NULL, this );
	m_enableExtrusionCheckbox->Connect( wxEVT_COMMAND_CHECKBOX_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnEnableExtrusion ), NULL, this );
	m_showExtrusionCheckbox->Connect( wxEVT_COMMAND_CHECKBOX_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnEnableExtrusion ), NULL, this );
	m_buttonExportExtruded->Connect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnExportExtrudedModel ), NULL, this );
}

PANEL_FP_PROPERTIES_3D_MODEL_BASE::~PANEL_FP_PROPERTIES_3D_MODEL_BASE()
{
	// Disconnect Events
	this->Disconnect( wxEVT_UPDATE_UI, wxUpdateUIEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnUpdateUI ) );
	m_modelsGrid->Disconnect( wxEVT_GRID_CELL_CHANGED, wxGridEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::On3DModelCellChanged ), NULL, this );
	m_modelsGrid->Disconnect( wxEVT_GRID_SELECT_CELL, wxGridEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::On3DModelSelected ), NULL, this );
	m_button3DShapeAdd->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnAdd3DRow ), NULL, this );
	m_button3DShapeBrowse->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnAdd3DModel ), NULL, this );
	m_button3DShapeRemove->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnRemove3DModel ), NULL, this );
	m_buttonConfig3DPaths->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::Cfg3DPath ), NULL, this );
	m_enableExtrusionCheckbox->Disconnect( wxEVT_COMMAND_CHECKBOX_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnEnableExtrusion ), NULL, this );
	m_showExtrusionCheckbox->Disconnect( wxEVT_COMMAND_CHECKBOX_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnEnableExtrusion ), NULL, this );
	m_buttonExportExtruded->Disconnect( wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler( PANEL_FP_PROPERTIES_3D_MODEL_BASE::OnExportExtrudedModel ), NULL, this );

}
