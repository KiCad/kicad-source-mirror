/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "dialog_symbol_properties.h"

#include <algorithm>
#include <deque>
#include <memory>

#include <bitmaps.h>
#include <wx/tooltip.h>
#include <wx/uiaction.h>
#include <grid_tricks.h>
#include <confirm.h>
#include <kiface_base.h>
#include <pin_numbers.h>
#include <string_utils.h>
#include <template_fieldnames.h>
#include <kiplatform/ui.h>
#include <widgets/grid_icon_text_helpers.h>
#include <widgets/grid_combobox.h>
#include <widgets/std_bitmap_button.h>
#include <settings/settings_manager.h>
#include <project/project_file.h>
#include <sch_collectors.h>
#include <fields_grid_table.h>
#include <sch_edit_frame.h>
#include <sch_reference_list.h>
#include <schematic.h>
#include <sch_commit.h>
#include <sch_sheet_path.h>
#include <tool/tool_manager.h>
#include <tools/sch_actions.h>
#include <tools/sch_mdw_part_tool.h>

#include <dialog_sim_model.h>
#include <panel_embedded_files.h>
#include <panel_symbol_pin_map.h>


enum PIN_TABLE_COL_ORDER
{
    COL_NUMBER,
    COL_BASE_NAME,
    COL_ALT_NAME,
    COL_TYPE,
    COL_SHAPE,

    COL_COUNT       // keep as last
};


class SCH_PIN_TABLE_DATA_MODEL : public WX_GRID_TABLE_BASE, public std::vector<SCH_PIN>
{
public:
    SCH_PIN_TABLE_DATA_MODEL() :
            m_readOnlyAttr( nullptr ),
            m_typeAttr( nullptr ),
            m_shapeAttr( nullptr )
    {
    }

    ~SCH_PIN_TABLE_DATA_MODEL()
    {
        for( wxGridCellAttr* attr : m_nameAttrs )
            attr->DecRef();

        m_readOnlyAttr->DecRef();
        m_typeAttr->DecRef();
        m_shapeAttr->DecRef();
    }

    void BuildAttrs()
    {
        for( wxGridCellAttr* attr : m_nameAttrs )
            attr->DecRef();

        m_nameAttrs.clear();

        if( m_readOnlyAttr )
            m_readOnlyAttr->DecRef();

        m_readOnlyAttr = new wxGridCellAttr;
        m_readOnlyAttr->SetReadOnly( true );

        for( const SCH_PIN& pin : *this )
        {
            SCH_PIN*        lib_pin = pin.GetLibPin();
            wxGridCellAttr* attr = nullptr;

            if( !lib_pin || lib_pin->GetAlternates().empty() )
            {
                attr = new wxGridCellAttr;
                attr->SetReadOnly( true );
                attr->SetBackgroundColour( KIPLATFORM::UI::GetDialogBGColour() );
            }
            else
            {
                wxArrayString choices;
                choices.push_back( lib_pin->GetName() );

                for( const std::pair<const wxString, SCH_PIN::ALT>& alt : lib_pin->GetAlternates() )
                    choices.push_back( alt.first );

                attr = new wxGridCellAttr();
                attr->SetEditor( new GRID_CELL_COMBOBOX( choices ) );
            }

            m_nameAttrs.push_back( attr );
        }

        if( m_typeAttr )
            m_typeAttr->DecRef();

        m_typeAttr = new wxGridCellAttr;
        m_typeAttr->SetRenderer( new GRID_CELL_ICON_TEXT_RENDERER( PinTypeIcons(), PinTypeNames() ) );
        m_typeAttr->SetReadOnly( true );

        if( m_shapeAttr )
            m_shapeAttr->DecRef();

        m_shapeAttr = new wxGridCellAttr;
        m_shapeAttr->SetRenderer( new GRID_CELL_ICON_TEXT_RENDERER( PinShapeIcons(), PinShapeNames() ) );
        m_shapeAttr->SetReadOnly( true );
    }

    int GetNumberRows() override { return (int) size(); }
    int GetNumberCols() override { return COL_COUNT; }

    wxString GetColLabelValue( int aCol ) override
    {
        switch( aCol )
        {
        case COL_NUMBER:    return _( "Number" );
        case COL_BASE_NAME: return _( "Base Name" );
        case COL_ALT_NAME:  return _( "Alternate Assignment" );
        case COL_TYPE:      return _( "Electrical Type" );
        case COL_SHAPE:     return _( "Graphic Style" );
        default:   wxFAIL;  return wxEmptyString;
        }
    }

    bool IsEmptyCell( int row, int col ) override
    {
        return false;   // don't allow adjacent cell overflow, even if we are actually empty
    }

    bool CanSetValueAs( int aRow, int aCol, const wxString& aTypeName ) override
    {
        // Don't accept random values; must use the popup to change to a known alternate
        return false;
    }

    wxString GetValue( int aRow, int aCol ) override
    {
        return GetValue( at( aRow ), aCol );
    }

    static wxString GetValue( const SCH_PIN& aPin, int aCol )
    {
        if( aCol == COL_ALT_NAME )
        {
            if( !aPin.GetLibPin() || aPin.GetLibPin()->GetAlternates().empty() )
                return wxEmptyString;
            else if( aPin.GetAlt().IsEmpty() )
                return aPin.GetName();
            else
                return aPin.GetAlt();
        }

        switch( aCol )
        {
        case COL_NUMBER:    return aPin.GetNumber();
        case COL_BASE_NAME: return aPin.GetBaseName();
        case COL_TYPE:      return PinTypeNames()[static_cast<int>( aPin.GetType() )];
        case COL_SHAPE:     return PinShapeNames()[static_cast<int>( aPin.GetShape() )];
        default:   wxFAIL;  return wxEmptyString;
        }
    }

    wxGridCellAttr* GetAttr( int aRow, int aCol, wxGridCellAttr::wxAttrKind aKind ) override
    {
        switch( aCol )
        {
        case COL_NUMBER:
        case COL_BASE_NAME:
            m_readOnlyAttr->IncRef();
            return enhanceAttr( m_readOnlyAttr, aRow, aCol, aKind );

        case COL_ALT_NAME:
            m_nameAttrs[ aRow ]->IncRef();
            return enhanceAttr( m_nameAttrs[ aRow ], aRow, aCol, aKind );

        case COL_TYPE:
            m_typeAttr->IncRef();
            return enhanceAttr( m_typeAttr, aRow, aCol, aKind );

        case COL_SHAPE:
            m_shapeAttr->IncRef();
            return enhanceAttr( m_shapeAttr, aRow, aCol, aKind );

        default:
            wxFAIL;
            return nullptr;
        }
    }

    void SetValue( int aRow, int aCol, const wxString &aValue ) override
    {
        SCH_PIN& pin = at( aRow );

        switch( aCol )
        {
        case COL_ALT_NAME:
            if( pin.GetLibPin() && aValue == pin.GetLibPin()->GetName() )
                pin.SetAlt( wxEmptyString );
            else
                pin.SetAlt( aValue );
            break;

        case COL_NUMBER:
        case COL_BASE_NAME:
        case COL_TYPE:
        case COL_SHAPE:
            // Read-only.
            break;

        default:
            wxFAIL;
            break;
        }
    }

    static bool compare( const SCH_PIN& lhs, const SCH_PIN& rhs, int sortCol, bool ascending )
    {
        wxString lhStr = GetValue( lhs, sortCol );
        wxString rhStr = GetValue( rhs, sortCol );

        if( lhStr == rhStr )
        {
            // Secondary sort key is always COL_NUMBER
            sortCol = COL_NUMBER;
            lhStr = GetValue( lhs, sortCol );
            rhStr = GetValue( rhs, sortCol );
        }

        bool res;

        // N.B. To meet the iterator sort conditions, we cannot simply invert the truth
        // to get the opposite sort.  i.e. ~(a<b) != (a>b)
        auto cmp = [ ascending ]( const auto a, const auto b )
                   {
                       if( ascending )
                           return a < b;
                       else
                           return b < a;
                   };

        switch( sortCol )
        {
        case COL_NUMBER:
        case COL_BASE_NAME:
        case COL_ALT_NAME:
            res = cmp( PIN_NUMBERS::Compare( lhStr, rhStr ), 0 );
            break;
        case COL_TYPE:
        case COL_SHAPE:
            res = cmp( lhStr.CmpNoCase( rhStr ), 0 );
            break;
        default:
            res = cmp( StrNumCmp( lhStr, rhStr ), 0 );
            break;
        }

        return res;
    }

    void SortRows( int aSortCol, bool ascending )
    {
        std::sort( begin(), end(),
                   [ aSortCol, ascending ]( const SCH_PIN& lhs, const SCH_PIN& rhs ) -> bool
                   {
                       return compare( lhs, rhs, aSortCol, ascending );
                   } );
    }

    // Rows point at copies of their library pins, since the schematic can replace the symbol's
    // part while the quasi-modal dialog is open
    void LoadPins( const SCH_SYMBOL& aSymbol )
    {
        const int oldRows = GetNumberRows();

        clear();
        m_libPins.clear();

        for( const std::unique_ptr<SCH_PIN>& pin : aSymbol.GetRawPins() )
        {
            SCH_PIN& row = emplace_back( *pin );

            if( const SCH_PIN* libPin = pin->GetLibPin() )
            {
                SCH_PIN& definition = m_libPins.emplace_back( *libPin );
                definition.SetParent( nullptr );
                row.SetLibPin( &definition );
            }
        }

        SortRows( COL_NUMBER, true );
        BuildAttrs();

        // A Symbol Editor save can change the pin count, and the grid caches its row count
        if( wxGrid* grid = GetView() )
        {
            const int newRows = GetNumberRows();

            if( newRows < oldRows )
            {
                wxGridTableMessage msg( this, wxGRIDTABLE_NOTIFY_ROWS_DELETED, newRows, oldRows - newRows );
                grid->ProcessTableMessage( msg );
            }
            else if( newRows > oldRows )
            {
                wxGridTableMessage msg( this, wxGRIDTABLE_NOTIFY_ROWS_APPENDED, newRows - oldRows );
                grid->ProcessTableMessage( msg );
            }
        }
    }

protected:
    std::deque<SCH_PIN>          m_libPins; // deque keeps row pointers valid as it grows
    std::vector<wxGridCellAttr*> m_nameAttrs;
    wxGridCellAttr*              m_readOnlyAttr;
    wxGridCellAttr*              m_typeAttr;
    wxGridCellAttr*              m_shapeAttr;
};


DIALOG_SYMBOL_PROPERTIES::DIALOG_SYMBOL_PROPERTIES( SCH_EDIT_FRAME* aParent, SCH_SYMBOL* aSymbol ) :
        DIALOG_SYMBOL_PROPERTIES_BASE( aParent ),
        m_symbol( nullptr ),
        m_lastRequestedPinsSize( 0, 0 ),
        m_editorShown( false ),
        m_fields( nullptr ),
        m_dataModel( nullptr ),
        m_embeddedFiles( nullptr ),
        m_pinMapPanel( nullptr )
{
    m_symbol = aSymbol;

    // GetLibSymbolRef() hands back a raw pointer into a unique_ptr owned by the schematic symbol.
    // This dialog is quasi-modal, so the still-live schematic can free that part through
    // SetLibSymbol() (library update, ERC, undo) while the dialog is open.  Keep a private copy
    // alive for the dialog's lifetime instead.
    if( LIB_SYMBOL* libSymbol = aSymbol->GetLibSymbolRef().get() )
        m_part = std::make_unique<LIB_SYMBOL>( *libSymbol );

    std::vector<EMBEDDED_FILES*> embeddedFilesStack;

    if( m_part )
    {
        m_part->AppendParentEmbeddedFiles( embeddedFilesStack );
        embeddedFilesStack.push_back( m_part->GetEmbeddedFiles() );
    }

    embeddedFilesStack.push_back( m_symbol->Schematic() );

    if( m_symbol->GetEmbeddedFiles() )
    {
        m_embeddedFiles = new PANEL_EMBEDDED_FILES( m_notebook1, m_symbol->GetEmbeddedFiles(), 0, embeddedFilesStack );

        // A Symbol Editor save replaces the symbol's part while this quasi-modal dialog is open
        m_embeddedFiles->SetFilesResolver(
                [this]() -> EMBEDDED_FILES*
                {
                    if( EMBEDDED_FILES* files = m_symbol->GetEmbeddedFiles() )
                        return files;

                    return m_part->GetEmbeddedFiles();
                } );

        m_notebook1->AddPage( m_embeddedFiles, _( "Embedded Files" ) );
        embeddedFilesStack.push_back( m_embeddedFiles->GetLocalFiles() );
    }

    m_fields = new FIELDS_GRID_TABLE( this, aParent, m_fieldsGrid, m_symbol, m_part.get(), embeddedFilesStack );
    m_fieldsGrid->SetTable( m_fields );
    m_fieldsGrid->OverrideMinSize( 1.0, 1.0 );
    m_fieldsGrid->PushEventHandler( new FIELDS_GRID_TRICKS( m_fieldsGrid, this, embeddedFilesStack,
                                                            [&]( wxCommandEvent& aEvent )
                                                            {
                                                                OnAddField( aEvent );
                                                            } ) );
    m_fieldsGrid->SetSelectionMode( wxGrid::wxGridSelectRows );

    int minWidth = wxSystemSettings::GetMetric( wxSYS_VSCROLL_X );

    for( int ii = 0; ii <= 7; ++ii )
    {
        if( m_fieldsGrid->IsColShown( ii ) )
            minWidth += m_fieldsGrid->GetColSize( ii );
    }

    m_fieldsGrid->SetMinSize( wxSize( minWidth, -1 ) );

    // Putting too many columns in wxFormBuilder results in the minimum dialog size getting set too
    // large (even with the m_grid->SetMinSize() call above).
    m_fieldsGrid->SetColSize( 13, 48 );     // "Color"
    m_fieldsGrid->SetColSize( 14, 136 );    // "Allow Autoplace"
    m_fieldsGrid->SetupColumnAutosizer( 1 );

    m_fieldsGrid->ShowHideColumns( "0 1 2 3 4 5 6 7" );
    m_shownColumns = m_fieldsGrid->GetShownColumns();

    m_pinMapPanel = new PANEL_SYMBOL_PIN_MAP( m_pinMapPage );
    bPinMapPageSizer->Add( m_pinMapPanel, 1, wxEXPAND, 5 );

    if( m_part && m_part->IsMultiBodyStyle() )
    {
        wxSizer* altPinDefsSizer = m_pinGrid->GetContainingSizer();

        // Multiple body styles are a superclass of alternate pin assignments, so don't allow free-form
        // alternate assignments as well.  (We won't know how to map the alternates back and forth when
        // the body style is changed.)
        wxStaticText* hint = new wxStaticText( m_pinTablePage, wxID_ANY, NO_PIN_FUNCTIONS_WITH_MULTIPLE_BODY_STYLES );
        hint->SetFont( KIUI::GetControlFont( this ).Italic() );
        altPinDefsSizer->AddStretchSpacer( 1 );
        altPinDefsSizer->Add( hint, 0, wxALIGN_CENTER_HORIZONTAL );
        altPinDefsSizer->AddStretchSpacer( 2 );
        m_pinGrid->Hide();
        altPinDefsSizer->Layout();
    }
    else
    {
        m_dataModel = new SCH_PIN_TABLE_DATA_MODEL();
        m_dataModel->LoadPins( *m_symbol );

        m_pinGrid->SetTable( m_dataModel );
    }

    if( m_part && m_part->IsPower() )
        m_spiceFieldsButton->Hide();

    m_pinGrid->PushEventHandler( new GRID_TRICKS( m_pinGrid ) );
    m_pinGrid->SetSelectionMode( wxGrid::wxGridSelectRows );

    wxFont infoFont = KIUI::GetSmallInfoFont( this );
    m_libraryIDLabel->SetFont( infoFont );
    m_tcLibraryID->SetFont( infoFont );
    m_tcLibraryID->SetBackgroundColour( KIPLATFORM::UI::GetDialogBGColour() );

    wxToolTip::Enable( true );
    SetupStandardButtons();

    // Configure button logos
    m_bpAdd->SetBitmap( KiBitmapBundle( BITMAPS::small_plus ) );
    m_bpDelete->SetBitmap( KiBitmapBundle( BITMAPS::small_trash ) );
    m_bpMoveUp->SetBitmap( KiBitmapBundle( BITMAPS::small_up ) );
    m_bpMoveDown->SetBitmap( KiBitmapBundle( BITMAPS::small_down ) );

    // wxFormBuilder doesn't include this event...
    m_fieldsGrid->Bind( wxEVT_GRID_CELL_CHANGING, &DIALOG_SYMBOL_PROPERTIES::OnGridCellChanging, this );
    m_pinGrid->Bind( wxEVT_GRID_COL_SORT, &DIALOG_SYMBOL_PROPERTIES::OnPinTableColSort, this );

    CallAfter( &DIALOG_SYMBOL_PROPERTIES::HandleDelayedSelection, 0, FDC_VALUE );
    CallAfter( &DIALOG_SYMBOL_PROPERTIES::HandleDelayedFocus, 0, FDC_VALUE );

    SCH_MDW_PART_TOOL* partTool = aParent->GetToolManager()->GetTool<SCH_MDW_PART_TOOL>();

    m_assignPartBtn->Show( partTool && partTool->CanAssignPart( *aSymbol ) );

    // Remind user that they are editing the current variant.
    wxString variantName = aParent->Schematic().GetCurrentVariant();

    if( !variantName.IsEmpty() )
    {
        SetTitle( GetTitle() + wxS( " - " ) + variantName + wxS( " " ) + _( "Design Variant" ) );

        m_changeSymbolBtn->SetLabel( _( "Set Variant Symbol..." ) );

        SCH_SHEET_PATH&            currentSheet = aParent->GetCurrentSheet();
        std::optional<SCH_SYMBOL_VARIANT> existingVariant =
                aSymbol->GetVariant( currentSheet, variantName );

        bool hasVariantSymbol = existingVariant.has_value() && existingVariant->m_SymbolOverride.has_value();

        m_clearVariantSymbolBtn->Show( hasVariantSymbol );
    }
    else
    {
        m_clearVariantSymbolBtn->Hide();
    }

    Layout();
    m_fieldsGrid->Layout();

    if( GetSizer() )
        GetSizer()->Fit( this );

    finishDialogSettings();
}


DIALOG_SYMBOL_PROPERTIES::~DIALOG_SYMBOL_PROPERTIES()
{
    // Prevents crash bug in wxGrid's d'tor
    m_fieldsGrid->DestroyTable( m_fields );

    if( m_dataModel )
        m_pinGrid->DestroyTable( m_dataModel );

    m_fieldsGrid->Unbind( wxEVT_GRID_CELL_CHANGING, &DIALOG_SYMBOL_PROPERTIES::OnGridCellChanging, this );
    m_pinGrid->Unbind( wxEVT_GRID_COL_SORT, &DIALOG_SYMBOL_PROPERTIES::OnPinTableColSort, this );

    // Delete the GRID_TRICKS.
    m_fieldsGrid->PopEventHandler( true );
    m_pinGrid->PopEventHandler( true );
}


SCH_EDIT_FRAME* DIALOG_SYMBOL_PROPERTIES::GetParent()
{
    return dynamic_cast<SCH_EDIT_FRAME*>( wxDialog::GetParent() );
}


void DIALOG_SYMBOL_PROPERTIES::SelectPinMapPage()
{
    m_forcePinMapPage = true;
}


bool DIALOG_SYMBOL_PROPERTIES::TransferDataToWindow()
{
    if( !wxDialog::TransferDataToWindow() )
        return false;

    const SCHEMATIC& schematic = GetParent()->Schematic();
    SCH_SHEET_PATH&  sheetPath = schematic.CurrentSheet();
    wxString         variantName = schematic.GetCurrentVariant();

    LIB_SYMBOL*                       libSymbol = m_symbol->GetLibSymbolRef().get();
    std::optional<SCH_SYMBOL_VARIANT> variant = m_symbol->GetVariant( sheetPath, variantName );
    std::set<wxString>                defined;

    std::vector<SCH_FIELD*> orderedFields;
    m_symbol->GetFields( orderedFields, false );

    // Push a copy of each field into m_updateFields
    for( SCH_FIELD* srcField : orderedFields )
    {
        SCH_FIELD field( *srcField );

        // change offset to be symbol-relative
        field.Offset( -m_symbol->GetPosition() );
        field.SetText( schematic.ConvertKIIDsToRefs( m_symbol->GetFieldText( field.GetName(), &sheetPath,
                                                                             variantName ) ) );

        defined.insert( field.GetName() );
        m_fields->push_back( field );
    }

    // Add in any template fieldnames not yet defined:
    for( const TEMPLATE_FIELDNAME& templateFieldname :
         schematic.Project().GetProjectFile().m_TemplateFieldNames.GetResolvedTemplateFieldNames() )
    {
        if( defined.count( templateFieldname.m_Name ) <= 0 )
        {
            SCH_FIELD field( m_symbol, FIELD_T::USER, templateFieldname.m_Name );
            field.SetVisible( templateFieldname.m_Visible );
            m_fields->push_back( field );
        }
    }

    // notify the grid
    wxGridTableMessage msg( m_fields, wxGRIDTABLE_NOTIFY_ROWS_APPENDED, m_fields->GetNumberRows() );
    m_fieldsGrid->ProcessTableMessage( msg );

    // If a multi-unit symbol, set up the unit selector and interchangeable checkbox.
    if( m_symbol->IsMultiUnit() )
    {
        // Ensure symbol unit is the currently selected unit (mandatory in complex hierarchies)
        // from the current sheet path, because it can be modified by previous calculations
        m_symbol->SetUnit( m_symbol->GetUnitSelection( &sheetPath ) );

        for( int ii = 1; ii <= m_symbol->GetUnitCount(); ii++ )
            m_unitChoice->Append( m_symbol->GetUnitDisplayName( ii, false ) );

        if( m_symbol->GetUnit() <= ( int )m_unitChoice->GetCount() )
            m_unitChoice->SetSelection( m_symbol->GetUnit() - 1 );
    }
    else
    {
        m_unitLabel->Enable( false );
        m_unitChoice->Enable( false );
    }

    if( libSymbol && libSymbol->IsMultiBodyStyle() )
    {
        if( libSymbol->HasDeMorganBodyStyles() )
        {
            m_bodyStyleChoice->Append( _( "Standard" ) );
            m_bodyStyleChoice->Append( _( "Alternate" ) );
        }
        else
        {
            wxASSERT( (int) libSymbol->GetBodyStyleNames().size() == libSymbol->GetBodyStyleCount() );

            for( int ii = 0; ii < libSymbol->GetBodyStyleCount(); ii++ )
            {
                try
                {
                    m_bodyStyleChoice->Append( libSymbol->GetBodyStyleNames().at( ii ) );
                }
                catch( ... )
                {
                    m_bodyStyleChoice->Append( wxT( "???" ) );
                }
            }
        }

        if( m_symbol->GetBodyStyle() <= (int) m_bodyStyleChoice->GetCount() )
            m_bodyStyleChoice->SetSelection( m_symbol->GetBodyStyle() - 1 );
    }
    else
    {
        m_bodyStyle->Enable( false );
        m_bodyStyleChoice->Enable( false );
    }

    // Set the symbol orientation and mirroring.
    int orientation = m_symbol->GetOrientation() & ~( SYM_MIRROR_X | SYM_MIRROR_Y );

    switch( orientation )
    {
    default:
    case SYM_ORIENT_0:   m_orientationCtrl->SetSelection( 0 ); break;
    case SYM_ORIENT_90:  m_orientationCtrl->SetSelection( 1 ); break;
    case SYM_ORIENT_270: m_orientationCtrl->SetSelection( 2 ); break;
    case SYM_ORIENT_180: m_orientationCtrl->SetSelection( 3 ); break;
    }

    int mirror = m_symbol->GetOrientation() & ( SYM_MIRROR_X | SYM_MIRROR_Y );

    switch( mirror )
    {
    default:           m_mirrorCtrl->SetSelection( 0 ) ; break;
    case SYM_MIRROR_X: m_mirrorCtrl->SetSelection( 1 );  break;
    case SYM_MIRROR_Y: m_mirrorCtrl->SetSelection( 2 );  break;
    }

    m_cbExcludeFromSim->SetValue( m_symbol->GetExcludedFromSim( &sheetPath, variantName ) );
    m_cbExcludeFromBom->SetValue( m_symbol->GetExcludedFromBOM( &sheetPath, variantName ) );
    m_cbExcludeFromBoard->SetValue( m_symbol->GetExcludedFromBoard( &sheetPath, variantName ) );
    m_cbExcludeFromPosFiles->SetValue( m_symbol->GetExcludedFromPosFiles( &sheetPath, variantName ) );
    m_cbDNP->SetValue( m_symbol->GetDNP( &sheetPath, variantName ) );

    switch( m_symbol->GetPassthroughMode() )
    {
    case SCH_SYMBOL::PASSTHROUGH_MODE::DEFAULT: m_choicePassthrough->SetSelection( 0 ); break;
    case SCH_SYMBOL::PASSTHROUGH_MODE::BLOCK:   m_choicePassthrough->SetSelection( 1 ); break;
    case SCH_SYMBOL::PASSTHROUGH_MODE::FORCE:   m_choicePassthrough->SetSelection( 2 ); break;
    }

    if( libSymbol )
    {
        m_ShowPinNumButt->SetValue( libSymbol->GetShowPinNumbers() );
        m_ShowPinNameButt->SetValue( libSymbol->GetShowPinNames() );
        m_LocalPower->SetValue( libSymbol->IsLocalPower() );
    }

    m_LocalPower->Enable( libSymbol && libSymbol->IsPower() );

    m_openShowPinNumbers = m_ShowPinNumButt->GetValue();
    m_openShowPinNames = m_ShowPinNameButt->GetValue();
    m_openLocalPower = m_LocalPower->GetValue();

    // Set the symbol's library name.
    m_tcLibraryID->SetValue( UnescapeString( m_symbol->GetLibId().Format() ) );

    if( m_embeddedFiles && !m_embeddedFiles->TransferDataToWindow() )
        return false;

    m_pinMapPanel->SetSymbol( libSymbol );
    m_pinMapPanel->TransferDataToWindow();

    const bool hasSuffix = !schematic.GetRefSuffix( sheetPath ).IsEmpty();
    m_composedRefLabel->Show( hasSuffix );
    m_composedRef->Show( hasSuffix );

    m_fieldsGrid->Layout();
    Layout();
    m_fieldsGrid->SetMinVisibleRows( this, 4 );

    // Always open on the General page, unless the caller explicitly asked for the Pin Map
    // tab (the Edit Pin Map button).  This overrides DIALOG_SHIM's remembered-tab restore.
    int targetPage = 0;

    if( m_forcePinMapPage )
    {
        for( size_t page = 0; page < m_notebook1->GetPageCount(); ++page )
        {
            if( m_notebook1->GetPage( page ) == m_pinMapPage )
            {
                targetPage = (int) page;
                break;
            }
        }
    }

    m_notebook1->ChangeSelection( targetPage );

    return true;
}


void DIALOG_SYMBOL_PROPERTIES::OnEditSpiceModel( wxCommandEvent& event )
{
    if( !m_fieldsGrid->CommitPendingChanges() )
        return;

    m_fieldsGrid->ClearSelection();

    std::vector<SCH_FIELD> fields;

    for( const SCH_FIELD& field : *m_fields )
        fields.emplace_back( field );

    DIALOG_SIM_MODEL dialog( this, m_parentFrame, *m_symbol, fields );

    if( dialog.ShowModal() != wxID_OK )
        return;

    // Add in any new fields
    for( const SCH_FIELD& editedField : fields )
    {
        bool found = false;

        for( SCH_FIELD& existingField : *m_fields )
        {
            if( existingField.GetName() == editedField.GetName() )
            {
                found = true;
                existingField.SetText( editedField.GetText() );
                break;
            }
        }

        if( !found )
        {
            m_fields->emplace_back( editedField );
            wxGridTableMessage msg( m_fields, wxGRIDTABLE_NOTIFY_ROWS_APPENDED, 1 );
            m_fieldsGrid->ProcessTableMessage( msg );
        }
    }

    // Remove any deleted fields
    for( int ii = (int) m_fields->size() - 1; ii >= 0; --ii )
    {
        SCH_FIELD& existingField = m_fields->at( ii );
        bool       found = false;

        for( SCH_FIELD& editedField : fields )
        {
            if( editedField.GetName() == existingField.GetName() )
            {
                found = true;
                break;
            }
        }

        if( !found )
        {
            m_fieldsGrid->ClearSelection();
            m_fields->erase( m_fields->begin() + ii );

            wxGridTableMessage msg( m_fields, wxGRIDTABLE_NOTIFY_ROWS_DELETED, ii, 1 );
            m_fieldsGrid->ProcessTableMessage( msg );
        }
    }

    OnModify();
    m_fieldsGrid->ForceRefresh();
}


void DIALOG_SYMBOL_PROPERTIES::OnCancelButtonClick( wxCommandEvent& event )
{
    // Running the Footprint Browser gums up the works and causes the automatic cancel
    // stuff to no longer work.  So we do it here ourselves.
    EndDialogShim( wxID_CANCEL );
}


bool DIALOG_SYMBOL_PROPERTIES::Validate()
{
    LIB_ID   id;

    if( !m_fieldsGrid->CommitPendingChanges() || !m_fieldsGrid->Validate() )
        return false;

    // Check for missing field names.
    for( size_t i = 0; i < m_fields->size(); ++i )
    {
        SCH_FIELD& field = m_fields->at( i );

        if( field.IsMandatory() )
            continue;

        wxString fieldName = field.GetName( false );

        if( fieldName.IsEmpty() )
        {
            DisplayErrorMessage( this, _( "Fields must have a name." ) );

            CallAfter( &DIALOG_SYMBOL_PROPERTIES::HandleDelayedFocus, static_cast<int>( i ), FDC_VALUE );

            return false;
        }
    }

    wxString base;
    wxString msg = m_symbol->BaseRefFromUser( GetParent()->GetCurrentSheet(),
                                              m_fields->GetField( FIELD_T::REFERENCE )->GetText(), base );

    if( !msg.IsEmpty() )
    {
        DisplayErrorMessage( this, msg );
        return false;
    }

    return true;
}


bool DIALOG_SYMBOL_PROPERTIES::TransferDataFromWindow()
{
    if( !wxDialog::TransferDataFromWindow() )  // Calls our Validate() method.
        return false;

    if( m_embeddedFiles && !m_embeddedFiles->CommitPendingChanges() )
        return false;

    if( !m_fieldsGrid->CommitPendingChanges() )
        return false;

    if( !m_pinGrid->CommitPendingChanges() )
        return false;

    if( !m_pinMapPanel->CommitPendingChanges() )
        return false;

    SCH_COMMIT     commit( GetParent() );
    SCH_SCREEN*    currentScreen = GetParent()->GetScreen();
    SCH_SHEET_PATH currentSheet = GetParent()->Schematic().CurrentSheet();
    wxString       currentVariant = GetParent()->Schematic().GetCurrentVariant();
    bool           replaceOnCurrentScreen;

    wxCHECK( currentScreen, false );

    // This needs to be done before the LIB_ID is changed to prevent stale library symbols in
    // the schematic file.
    replaceOnCurrentScreen = currentScreen->Remove( m_symbol );

    // save old cmp in undo list if not already in edit, or moving ...
    if( m_symbol->GetEditFlags() == 0 )
        commit.Modify( m_symbol, currentScreen );

    // Apply pin-map edits after the undo snapshot so undo restores them (issue #2282).
    LIB_SYMBOL* libSymbol = m_symbol->GetLibSymbolRef().get();

    if( libSymbol && m_pinMapPanel->ApplyToSymbol( libSymbol ) )
        GetParent()->Schematic().SyncLibSymbolPinMaps( m_symbol->GetSchSymbolLibraryName(), *libSymbol, &commit );

    // Save current flags which could be modified by next change settings
    EDA_ITEM_FLAGS flags = m_symbol->GetFlags();

    //Set the part selection in multiple part per package
    int unit_selection = m_unitChoice->IsEnabled() ? m_unitChoice->GetSelection() + 1 : 1;
    m_symbol->SetUnitSelection( &GetParent()->GetCurrentSheet(), unit_selection );
    m_symbol->SetUnit( unit_selection );

    int bodyStyle_selection = m_bodyStyleChoice->IsEnabled() ? m_bodyStyleChoice->GetSelection() + 1 : 1;
    m_symbol->SetBodyStyle( bodyStyle_selection );

    switch( m_orientationCtrl->GetSelection() )
    {
    case 0: m_symbol->SetOrientation( SYM_ORIENT_0 );   break;
    case 1: m_symbol->SetOrientation( SYM_ORIENT_90 );  break;
    case 2: m_symbol->SetOrientation( SYM_ORIENT_270 ); break;
    case 3: m_symbol->SetOrientation( SYM_ORIENT_180 ); break;
    }

    switch( m_mirrorCtrl->GetSelection() )
    {
    case 0:                                           break;
    case 1: m_symbol->SetOrientation( SYM_MIRROR_X ); break;
    case 2: m_symbol->SetOrientation( SYM_MIRROR_Y ); break;
    }

    // These live in the library part, which a Symbol Editor save may have changed since open
    if( m_ShowPinNameButt->GetValue() != m_openShowPinNames )
        m_symbol->SetShowPinNames( m_ShowPinNameButt->GetValue() );

    if( m_ShowPinNumButt->GetValue() != m_openShowPinNumbers )
        m_symbol->SetShowPinNumbers( m_ShowPinNumButt->GetValue() );

    if( m_LocalPower->GetValue() != m_openLocalPower )
        m_symbol->SetLocalPowerProp( m_LocalPower->GetValue() );

    // Restore m_Flag modified by SetUnit() and other change settings from the dialog
    m_symbol->ClearFlags();
    m_symbol->SetFlags( flags );

    // change all field positions from relative to absolute
    for( SCH_FIELD& field : *m_fields )
        field.Offset( m_symbol->GetPosition() );

    int ordinal = 42;   // Arbitrarily larger than any mandatory FIELD_T ids.

    for( SCH_FIELD& field : *m_fields )
    {
        const wxString& fieldName = field.GetUntranslatedName();

        if( fieldName.IsEmpty() && field.GetText().IsEmpty() )
            continue;
        else if( fieldName.IsEmpty() )
            field.SetName( _( "untitled" ) );

        if( !field.IsMandatory() )
            field.SetOrdinal( ordinal++, FIELD_T::USER );

        const SCH_FIELD* existingField = m_symbol->GetField( fieldName );
        SCH_FIELD* tmp;

        if( !existingField )
        {
            tmp = m_symbol->AddField( field );
            tmp->SetParent( m_symbol );
        }
        else
        {
            wxString defaultText = m_symbol->Schematic()->ConvertRefsToKIIDs( existingField->GetText() );
            tmp = const_cast<SCH_FIELD*>( existingField );

            *tmp = field;

            // References are not variant data and are set for the sheet below
            if( !currentVariant.IsEmpty() && field.GetId() != FIELD_T::REFERENCE )
            {
                // Restore the default field text for existing fields.
                tmp->SetText( defaultText, &currentSheet );

                wxString variantText = m_symbol->Schematic()->ConvertRefsToKIIDs( field.GetText() );
                tmp->SetText( variantText, &currentSheet, currentVariant );
            }
        }
    }

    for( int ii = (int) m_symbol->GetFields().size() - 1; ii >= 0; ii-- )
    {
        SCH_FIELD& symbolField = m_symbol->GetFields()[ii];

        if( symbolField.IsMandatory() )
            continue;

        bool found = false;

        for( const SCH_FIELD& editedField : *m_fields )
        {
            if( editedField.GetName() == symbolField.GetName() )
            {
                found = true;
                break;
            }
        }

        if( !found )
            m_symbol->RemoveField( symbolField.GetName() );
    }

    std::stable_sort( m_symbol->GetFields().begin(), m_symbol->GetFields().end(),
                      []( const SCH_FIELD& lhs, const SCH_FIELD& rhs )
                      {
                          return lhs.GetOrdinal() < rhs.GetOrdinal();
                      } );

    // Reference has a specific initialization, depending on the current active sheet
    // because for a given symbol, in a complex hierarchy, there are more than one
    // reference.
    wxString base;
    m_symbol->BaseRefFromUser( currentSheet, m_fields->GetField( FIELD_T::REFERENCE )->GetText(), base );
    m_symbol->SetUserRef( currentSheet, base );

    m_symbol->SetExcludedFromSim( m_cbExcludeFromSim->IsChecked(), &currentSheet, currentVariant );
    m_symbol->SetExcludedFromBOM( m_cbExcludeFromBom->IsChecked(), &currentSheet, currentVariant );
    m_symbol->SetExcludedFromBoard( m_cbExcludeFromBoard->IsChecked(), &currentSheet, currentVariant );
    m_symbol->SetExcludedFromPosFiles( m_cbExcludeFromPosFiles->IsChecked(), &currentSheet, currentVariant );
    m_symbol->SetDNP( m_cbDNP->IsChecked(), &currentSheet, currentVariant );

    switch( m_choicePassthrough->GetSelection() )
    {
    case 0: m_symbol->SetPassthroughMode( SCH_SYMBOL::PASSTHROUGH_MODE::DEFAULT ); break;
    case 1: m_symbol->SetPassthroughMode( SCH_SYMBOL::PASSTHROUGH_MODE::BLOCK );   break;
    case 2: m_symbol->SetPassthroughMode( SCH_SYMBOL::PASSTHROUGH_MODE::FORCE );   break;
    default: break;
    }

    // Update any assignments
    if( m_dataModel )
    {
        for( const SCH_PIN& model_pin : *m_dataModel )
        {
            // map from the edited copy back to the "real" pin(s) in the symbol.
            for( SCH_PIN* src_pin : m_symbol->GetPinsByNumber( model_pin.GetNumber() ) )
                src_pin->SetAlt( model_pin.GetAlt() );
        }
    }

    // Keep fields other than the reference, include/exclude flags, and alternate pin assignements
    // in sync in multi-unit parts.
    m_symbol->SyncOtherUnits( currentSheet, commit, nullptr, currentVariant );

    if( m_embeddedFiles )
        (void) m_embeddedFiles->TransferDataFromWindow();

    if( replaceOnCurrentScreen )
        currentScreen->Append( m_symbol );

    if( !commit.Empty() )
        commit.Push( _( "Edit Symbol Properties" ) );

    return true;
}


void DIALOG_SYMBOL_PROPERTIES::OnGridCellChanging( wxGridEvent& event )
{
    wxGridCellEditor* editor = m_fieldsGrid->GetCellEditor( event.GetRow(), event.GetCol() );
    wxControl* control = editor->GetControl();

    if( control && control->GetValidator() && !control->GetValidator()->Validate( control ) )
    {
        event.Veto();
        CallAfter( &DIALOG_SYMBOL_PROPERTIES::HandleDelayedFocus, event.GetRow(), event.GetCol() );
    }
    else if( event.GetCol() == FDC_NAME )
    {
        wxString newName = event.GetString();

        for( int i = 0; i < m_fieldsGrid->GetNumberRows(); ++i )
        {
            if( i == event.GetRow() )
                continue;

            if( FieldNamesAreDuplicates( newName, m_fieldsGrid->GetCellValue( i, FDC_NAME ) ) )
            {
                DisplayErrorMessage( this, wxString::Format( _( "Field name '%s' already in use." ), newName ) );
                event.Veto();
                CallAfter( &DIALOG_SYMBOL_PROPERTIES::HandleDelayedFocus, event.GetRow(), event.GetCol() );
            }
        }
    }

    editor->DecRef();
}


void DIALOG_SYMBOL_PROPERTIES::OnGridEditorShown( wxGridEvent& aEvent )
{
    if( m_fields->GetFieldRow( FIELD_T::REFERENCE ) == aEvent.GetRow() && aEvent.GetCol() == FDC_VALUE )
        CallAfter( &DIALOG_SYMBOL_PROPERTIES::HandleDelayedSelection, aEvent.GetRow(), aEvent.GetCol() );

    m_editorShown = true;

    // Let WX_GRID run its editor-positioning handler
    aEvent.Skip();
}


void DIALOG_SYMBOL_PROPERTIES::OnGridEditorHidden( wxGridEvent& aEvent )
{
    m_editorShown = false;
}


void DIALOG_SYMBOL_PROPERTIES::OnAddField( wxCommandEvent& event )
{
    m_fieldsGrid->OnAddRow(
            [&]() -> std::pair<int, int>
            {
                SCH_FIELD newField( m_symbol, FIELD_T::USER, GetUserFieldName( m_fields->size(), TRANSLATED ) );

                newField.SetTextAngle( m_fields->GetField( FIELD_T::REFERENCE )->GetTextAngle() );
                newField.SetVisible( false );

                m_fields->push_back( newField );

                // notify the grid
                wxGridTableMessage msg( m_fields, wxGRIDTABLE_NOTIFY_ROWS_APPENDED, 1 );
                m_fieldsGrid->ProcessTableMessage( msg );
                OnModify();

                return { m_fields->GetNumberRows() - 1, FDC_NAME };
            } );
}


void DIALOG_SYMBOL_PROPERTIES::OnDeleteField( wxCommandEvent& event )
{
    m_fieldsGrid->OnDeleteRows(
            [&]( int row )
            {
                if( row < m_fields->GetMandatoryRowCount() )
                {
                    DisplayErrorMessage( this, wxString::Format( _( "The first %d fields are mandatory." ),
                                                                 m_fields->GetMandatoryRowCount() ) );
                    return false;
                }

                return true;
            },
            [&]( int row )
            {
                if( !m_fields->EraseRow( row ) )
                    return;

                // notify the grid
                wxGridTableMessage msg( m_fields, wxGRIDTABLE_NOTIFY_ROWS_DELETED, row, 1 );
                m_fieldsGrid->ProcessTableMessage( msg );
            } );

    OnModify();
}


void DIALOG_SYMBOL_PROPERTIES::OnMoveUp( wxCommandEvent& event )
{
    m_fieldsGrid->OnMoveRowUp(
            [&]( int row )
            {
                return row > m_fields->GetMandatoryRowCount();
            },
            [&]( int row )
            {
                m_fields->SwapRows( row, row - 1 );
                m_fieldsGrid->ForceRefresh();
                OnModify();
            } );
}


void DIALOG_SYMBOL_PROPERTIES::OnMoveDown( wxCommandEvent& event )
{
    m_fieldsGrid->OnMoveRowDown(
            [&]( int row )
            {
                return row >= m_fields->GetMandatoryRowCount();
            },
            [&]( int row )
            {
                m_fields->SwapRows( row, row + 1 );
                m_fieldsGrid->ForceRefresh();
                OnModify();
            } );
}


void DIALOG_SYMBOL_PROPERTIES::OnEditSymbol( wxCommandEvent&  )
{
    if( TransferDataFromWindow() )
        EndDialogShim( SYMBOL_PROPS_EDIT_SCHEMATIC_SYMBOL );
}


void DIALOG_SYMBOL_PROPERTIES::OnEditLibrarySymbol( wxCommandEvent&  )
{
    if( TransferDataFromWindow() )
        EndDialogShim( SYMBOL_PROPS_EDIT_LIBRARY_SYMBOL );
}


void DIALOG_SYMBOL_PROPERTIES::OnAssignPart( wxCommandEvent& )
{
    if( TransferDataFromWindow() )
        EndDialogShim( SYMBOL_PROPS_WANT_ASSIGN_PART );
}


void DIALOG_SYMBOL_PROPERTIES::OnUpdateSymbol( wxCommandEvent&  )
{
    if( TransferDataFromWindow() )
        EndDialogShim( SYMBOL_PROPS_WANT_UPDATE_SYMBOL );
}


void DIALOG_SYMBOL_PROPERTIES::OnExchangeSymbol( wxCommandEvent& )
{
    if( !TransferDataFromWindow() )
        return;

    if( !GetParent()->Schematic().GetCurrentVariant().IsEmpty() )
        EndDialogShim( SYMBOL_PROPS_WANT_SET_VARIANT_SYMBOL );
    else
        EndDialogShim( SYMBOL_PROPS_WANT_EXCHANGE_SYMBOL );
}


void DIALOG_SYMBOL_PROPERTIES::OnClearVariantSymbol( wxCommandEvent& )
{
    if( TransferDataFromWindow() )
        EndDialogShim( SYMBOL_PROPS_WANT_CLEAR_VARIANT_SYMBOL );
}


void DIALOG_SYMBOL_PROPERTIES::OnPinTableCellEdited( wxGridEvent& aEvent )
{
    int row = aEvent.GetRow();

    if( m_pinGrid->GetCellValue( row, COL_ALT_NAME ) == m_dataModel->GetValue( row, COL_BASE_NAME ) )
        m_dataModel->SetValue( row, COL_ALT_NAME, wxEmptyString );

    // These are just to get the cells refreshed
    m_dataModel->SetValue( row, COL_TYPE, m_dataModel->GetValue( row, COL_TYPE ) );
    m_dataModel->SetValue( row, COL_SHAPE, m_dataModel->GetValue( row, COL_SHAPE ) );

    OnModify();
}


void DIALOG_SYMBOL_PROPERTIES::OnPinTableColSort( wxGridEvent& aEvent )
{
    int sortCol = aEvent.GetCol();
    bool ascending;

    // This is bonkers, but wxWidgets doesn't tell us ascending/descending in the
    // event, and if we ask it will give us pre-event info.
    if( m_pinGrid->IsSortingBy( sortCol ) )
        // same column; invert ascending
        ascending = !m_pinGrid->IsSortOrderAscending();
    else
        // different column; start with ascending
        ascending = true;

    m_dataModel->SortRows( sortCol, ascending );
    m_dataModel->BuildAttrs();
}


void DIALOG_SYMBOL_PROPERTIES::AdjustPinsGridColumns()
{
    wxGridUpdateLocker deferRepaintsTillLeavingScope( m_pinGrid );

    // Account for scroll bars
    int pinTblWidth = KIPLATFORM::UI::GetUnobscuredSize( m_pinGrid ).x;

    // Stretch the Base Name and Alternate Assignment columns to fit.
    for( int i = 0; i < COL_COUNT; ++i )
    {
        if( i != COL_BASE_NAME && i != COL_ALT_NAME )
            pinTblWidth -= m_pinGrid->GetColSize( i );
    }

    if( pinTblWidth > 2 )
    {
        m_pinGrid->SetColSize( COL_BASE_NAME, pinTblWidth / 2 );
        m_pinGrid->SetColSize( COL_ALT_NAME, pinTblWidth / 2 );
    }
}


void DIALOG_SYMBOL_PROPERTIES::OnUpdateUI( wxUpdateUIEvent& event )
{
    if( m_composedRef->IsShown() )
    {
        const SCH_SHEET_PATH& sheet = GetParent()->GetCurrentSheet();
        wxString              composed;

        m_symbol->BaseRefFromUser( sheet, m_fields->GetField( FIELD_T::REFERENCE )->GetText(), composed );

        const SCHEMATIC& schematic = GetParent()->Schematic();

        // Unannotated references are never suffixed, and a package takes the suffix it shares across sheets
        if( !composed.EndsWith( wxS( "?" ) ) )
            composed += schematic.GetPackageRefSuffix( m_symbol, sheet );

        if( m_composedRef->GetLabelText() != composed )
        {
            m_composedRef->SetLabelText( composed );
            Layout();
        }
    }

    std::bitset<64> shownColumns = m_fieldsGrid->GetShownColumns();

    if( shownColumns != m_shownColumns )
    {
        m_shownColumns = shownColumns;

        if( !m_fieldsGrid->IsCellEditControlShown() )
            m_fieldsGrid->SetGridWidthsDirty();
    }
}


void DIALOG_SYMBOL_PROPERTIES::HandleDelayedFocus( int aRow, int aCol )
{
    // Focusing the grid before the dialog is activated would present it
    KIPLATFORM::UI::RunWhenActive( this,
            [this, aRow, aCol]()
            {
                // Run the AutoColumnSizer before setting focus (as it will clear any shown cell
                // edit control if it has to resize that column).
                m_fieldsGrid->RecomputeGridWidths();

                // Handle a delayed focus

                m_fieldsGrid->SetFocus();
                m_fieldsGrid->MakeCellVisible( aRow, aCol );
                m_fieldsGrid->SetGridCursor( aRow, aCol );

                CallAfter(
                        [this]()
                        {
                            KIPLATFORM::UI::RunWhenActive( this,
                                    [this]()
                                    {
                                        m_fieldsGrid->EnableCellEditControl( true );
                                    } );
                        } );
            } );
}


void DIALOG_SYMBOL_PROPERTIES::HandleDelayedSelection( int aRow, int aCol )
{
    // Handle a delayed selection
    wxGridCellEditor* cellEditor = m_fieldsGrid->GetCellEditor( aRow, aCol );

    if( wxTextEntry* txt = dynamic_cast<wxTextEntry*>( cellEditor->GetControl() ) )
        KIUI::SelectReferenceNumber( txt );

    cellEditor->DecRef();   // we're done; must release
}


void DIALOG_SYMBOL_PROPERTIES::OnSizePinsGrid( wxSizeEvent& event )
{
    wxSize new_size = event.GetSize();

    if( ( !m_editorShown || m_lastRequestedPinsSize != new_size ) && m_pinsSize != new_size )
    {
        m_pinsSize = new_size;

        AdjustPinsGridColumns();
    }

    // We store this value to check whether the dialog is changing size.  This might indicate
    // that the user is scaling the dialog with a grid-cell-editor shown.  Some editors do not
    // close (at least on GTK) when the user drags a dialog corner
    m_lastRequestedPinsSize = new_size;

    // Always propagate for a grid repaint (needed if the height changes, as well as width)
    event.Skip();
}


void DIALOG_SYMBOL_PROPERTIES::OnCheckBox( wxCommandEvent& event )
{
    OnModify();
}


void DIALOG_SYMBOL_PROPERTIES::OnUnitChoice( wxCommandEvent& event )
{
    if( m_dataModel )
    {
        EDA_ITEM_FLAGS flags = m_symbol->GetFlags();

        int unit_selection = m_unitChoice->GetSelection() + 1;

        // We need to select a new unit to build the new unit pin list
        // but we should not change the symbol, so the initial unit will be selected
        // after rebuilding the pin list
        int old_unit = m_symbol->GetUnit();
        m_symbol->SetUnit( unit_selection );

        // Rebuild a copy of the pins of the new unit for editing
        m_dataModel->LoadPins( *m_symbol );

        m_symbol->SetUnit( old_unit );

        // Restore m_Flag modified by SetUnit()
        m_symbol->ClearFlags();
        m_symbol->SetFlags( flags );
    }

    OnModify();
}


void DIALOG_SYMBOL_PROPERTIES::onUpdateEditSymbol( wxUpdateUIEvent& event )
{
    event.Enable( m_symbol && m_symbol->GetLibSymbolRef() );
}


void DIALOG_SYMBOL_PROPERTIES::onUpdateEditLibrarySymbol( wxUpdateUIEvent& event )
{
    event.Enable( m_symbol && m_symbol->GetLibSymbolRef() );
}


void DIALOG_SYMBOL_PROPERTIES::OnPageChanging( wxBookCtrlEvent& aEvent )
{
    if( !m_fieldsGrid->CommitPendingChanges() )
        aEvent.Veto();

    if( !m_pinGrid->CommitPendingChanges() )
        aEvent.Veto();
}
