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

#include <advanced_config.h>
#include <api/api_enums.h>
#include <api/api_utils.h>
#include <api/board/board_types.pb.h>
#include <common.h>
#include <pcb_edit_frame.h>
#include <font/font.h>
#include <widgets/msgpanel.h>
#include <string_utils.h>
#include <board.h>
#include <pcb_generated_table.h>
#include <pcb_table.h>
#include <footprint.h>
#include <properties/property.h>
#include <properties/property_mgr.h>


PCB_TABLECELL::PCB_TABLECELL( BOARD_ITEM* aParentTable ) :
        PCB_TEXTBOX( aParentTable, PCB_TABLECELL_T ),
        m_colSpan( 1 ),
        m_rowSpan( 1 )
{
    if( FOOTPRINT* parentFP = aParentTable->GetParentFootprint() )
        SetMirrored( parentFP->IsFlipped() );
    else if( BOARD* board = aParentTable->GetBoard() )
        SetMirrored( board->IsBackLayer( aParentTable->GetLayer() ) );
    else
        SetMirrored( IsBackLayer( aParentTable->GetLayer() ) );

    SetRectangleHeight( std::numeric_limits<int>::max() / 2 );
    SetRectangleWidth( std::numeric_limits<int>::max() / 2 );
}


void PCB_TABLECELL::swapData( BOARD_ITEM* aImage )
{
    wxASSERT( aImage->Type() == PCB_TABLECELL_T );

    std::swap( *( (PCB_TABLECELL*) this ), *( (PCB_TABLECELL*) aImage ) );
}


void PCB_TABLECELL::Serialize( kiapi::board::types::TableCell& cell ) const
{
    using namespace kiapi::board;

    cell.set_column_span( m_colSpan );
    cell.set_row_span( m_rowSpan );

    PCB_TEXTBOX::Serialize( *cell.mutable_text_box() );

    kiapi::common::PackCustomProperties( cell.mutable_custom_properties(), *this );
}


void PCB_TABLECELL::Serialize( google::protobuf::Any& aContainer ) const
{
    kiapi::board::types::TableCell cell;
    Serialize( cell );

    if( !aContainer.PackFrom( cell ) )
        wxFAIL_MSG( wxT( "Failed to pack PCB_TABLECELL" ) );
}


bool PCB_TABLECELL::Deserialize( const kiapi::board::types::TableCell& cell )
{
    using namespace kiapi::board;


    if( !cell.has_text_box() )
        return false;

    if( !PCB_TEXTBOX::Deserialize( cell.text_box() ) )
        return false;

    SetColSpan( cell.column_span() );
    SetRowSpan( cell.row_span() );

    kiapi::common::UnpackCustomProperties( cell.custom_properties(), *this );

    return true;
}


bool PCB_TABLECELL::Deserialize( const google::protobuf::Any& aContainer )
{
    kiapi::board::types::TableCell cell;

    if( !aContainer.UnpackTo( &cell ) )
        return false;

    return Deserialize( cell );
}


wxString PCB_TABLECELL::GetItemDescription( UNITS_PROVIDER* aUnitsProvider, bool aFull ) const
{
    return wxString::Format( _( "Table cell %s" ), GetAddr() );
}


void PCB_TABLECELL::CopyFrom( const BOARD_ITEM* aOther )
{
    wxCHECK( aOther && aOther->Type() == PCB_TABLECELL_T, /* void */ );
    *this = *static_cast<const PCB_TABLECELL*>( aOther );
}


int PCB_TABLECELL::GetRow() const
{
    const PCB_TABLE* table = static_cast<const PCB_TABLE*>( GetParent() );

    for( int row = 0; row < table->GetRowCount(); ++row )
    {
        for( int col = 0; col < table->GetColCount(); ++col )
        {
            if( table->GetCell( row, col ) == this )
                return row;
        }
    }

    return -1;
}


int PCB_TABLECELL::GetColumn() const
{
    const PCB_TABLE* table = static_cast<const PCB_TABLE*>( GetParent() );

    for( int row = 0; row < table->GetRowCount(); ++row )
    {
        for( int col = 0; col < table->GetColCount(); ++col )
        {
            if( table->GetCell( row, col ) == this )
                return col;
        }
    }

    return -1;
}


// Column names run A to Z, then AA, AB and so on.
static wxString columnName( int aColumn )
{
    wxString name;

    for( int index = aColumn; index >= 0; index = index / 26 - 1 )
        name.Prepend( wxUniChar( 'A' + index % 26 ) );

    return name;
}


wxString PCB_TABLECELL::GetAddr() const
{
    return columnName( GetColumn() ) + wxString::Format( wxT( "%d" ), GetRow() + 1 );
}


wxString PCB_TABLECELL::GetUnwrappedShownText( RESOLUTION_CONTEXT aContext, int aDepth ) const
{
    const FOOTPRINT* parentFootprint = GetParentFootprint();
    const BOARD*     board = GetBoard();

    std::function<bool( wxString* )> tableCellResolver =
            [&]( wxString* token ) -> bool
            {
                if( token->IsSameAs( wxT( "ROW" ) ) )
                {
                    *token = wxString::Format( wxT( "%d" ), GetRow() + 1 ); // 1-based
                    return true;
                }
                else if( token->IsSameAs( wxT( "COL" ) ) )
                {
                    *token = wxString::Format( wxT( "%d" ), GetColumn() + 1 ); // 1-based
                    return true;
                }
                else if( token->IsSameAs( wxT( "ADDR" ) ) )
                {
                    *token = GetAddr();
                    return true;
                }
                else if( token->IsSameAs( wxT( "LAYER" ) ) )
                {
                    *token = GetLayerName();
                    return true;
                }

                if( parentFootprint && parentFootprint->ResolveTextVar( token, aDepth + 1 ) )
                    return true;

                if( board && board->ResolveTextVar( token, aDepth + 1 ) )
                    return true;

                return false;
            };

    wxString text = EDA_TEXT::GetShownText( aContext, aDepth );

    if( HasTextVars() && aContext != RAW_VALUE )
    {
        text = ResolveTextVars( text, &tableCellResolver, aDepth );

        // Only do this at the top level (aDepth == 0) to avoid premature unescaping in nested CELL() calls
        if( aDepth == 0 )
            FinalizeTextVarExpansion( text, aContext );
    }

    return text;
}


wxString PCB_TABLECELL::GetShownText( RESOLUTION_CONTEXT aContext, int aDepth ) const
{
    wxString text = GetUnwrappedShownText( aContext, aDepth );

    KIFONT::FONT*         font = GetDrawFont( nullptr );
    EDA_ANGLE             drawAngle = GetDrawRotation();
    std::vector<VECTOR2I> corners = GetCornersInSequence( drawAngle );
    int                   colWidth = ( corners[1] - corners[0] ).EuclideanNorm();

    if( GetTextAngle().IsHorizontal() )
        colWidth -= ( GetMarginLeft() + GetMarginRight() );
    else
        colWidth -= ( GetMarginTop() + GetMarginBottom() );

    font->LinebreakText( text, colWidth, GetTextSize(), GetEffectiveTextPenWidth(), IsBold(), IsItalic() );

    return text;
}


double PCB_TABLECELL::GetCoverageArea( int aTextMargin ) const
{
    // A cell covers its whole box, not only the text a text box would measure
    return BOARD_ITEM::GetCoverageArea( aTextMargin );
}


int PCB_TABLECELL::GetColumnWidth() const
{
    return static_cast<PCB_TABLE*>( GetParent() )->GetColWidth( GetColumn() );
}


void PCB_TABLECELL::SetColumnWidth( int aWidth )
{
    PCB_TABLE* table = static_cast<PCB_TABLE*>( GetParent() );

    // A generated table autosizes its columns on every rebuild, keeping only the authored width
    if( table->IsGenerated() )
    {
        std::vector<GENERATED_TABLE_COLUMN>& columns = static_cast<PCB_GENERATED_TABLE*>( table )->Columns();

        if( GetColumn() < static_cast<int>( columns.size() ) )
            columns[GetColumn()].m_Width = aWidth;
    }

    table->SetColWidth( GetColumn(), aWidth );
    table->Normalize();
}


int PCB_TABLECELL::GetRowHeight() const
{
    return static_cast<PCB_TABLE*>( GetParent() )->GetRowHeight( GetRow() );
}


void PCB_TABLECELL::SetRowHeight( int aHeight )
{
    if( PCB_GENERATED_TABLE* generated = dynamic_cast<PCB_GENERATED_TABLE*>( GetParent() ) )
    {
        generated->SetRowHeightToFit( GetRow(), aHeight );
        return;
    }

    PCB_TABLE* table = static_cast<PCB_TABLE*>( GetParent() );

    table->SetRowHeight( GetRow(), aHeight );
    table->Normalize();
}


wxPGChoices PCB_TABLECELL::FontChoices( INSPECTABLE* aItem )
{
    return PROPERTY_MANAGER::Instance().GetProperty( TYPE_HASH( EDA_TEXT ), _HKI( "Font" ) )->GetChoices( aItem );
}


void PCB_TABLECELL::GetMsgPanelInfo( EDA_DRAW_FRAME* aFrame, std::vector<MSG_PANEL_ITEM>& aList )
{
    aList.emplace_back( _( "Table Cell" ), GetAddr() );

    // Don't use GetShownText() here; we want to show the user the variable references
    aList.emplace_back( _( "Text" ), KIUI::EllipsizeStatusText( aFrame, GetText() ) );

    if( aFrame->GetName() == PCB_EDIT_FRAME_NAME && IsLocked() )
        aList.emplace_back( _( "Status" ), _( "Locked" ) );

    aList.emplace_back( _( "Layer" ), GetLayerName() );
    aList.emplace_back( _( "Mirror" ), IsMirrored() ? _( "Yes" ) : _( "No" ) );

    aList.emplace_back( _( "Cell Width" ), aFrame->MessageTextFromValue( std::abs( GetEnd().x - GetStart().x ) ) );
    aList.emplace_back( _( "Cell Height" ), aFrame->MessageTextFromValue( std::abs( GetEnd().y - GetStart().y ) ) );

    aList.emplace_back( _( "Font" ), GetFont() ? GetFont()->GetName() : _( "Default" ) );

    if( GetTextThickness() )
        aList.emplace_back( _( "Text Thickness" ), aFrame->MessageTextFromValue( GetEffectiveTextPenWidth() ) );
    else
        aList.emplace_back( _( "Text Thickness" ), _( "Auto" ) );

    aList.emplace_back( _( "Text Width" ), aFrame->MessageTextFromValue( GetTextWidth() ) );
    aList.emplace_back( _( "Text Height" ), aFrame->MessageTextFromValue( GetTextHeight() ) );
}


double PCB_TABLECELL::Similarity( const BOARD_ITEM& aBoardItem ) const
{
    if( aBoardItem.Type() != Type() )
        return 0.0;

    const PCB_TABLECELL& other = static_cast<const PCB_TABLECELL&>( aBoardItem );

    double similarity = 1.0;

    if( m_colSpan != other.m_colSpan )
        similarity *= 0.9;

    if( m_rowSpan != other.m_rowSpan )
        similarity *= 0.9;

    similarity *= PCB_TEXTBOX::Similarity( other );

    return similarity;
}

bool PCB_TABLECELL::operator==( const BOARD_ITEM& aBoardItem ) const
{
    if( aBoardItem.Type() != Type() )
        return false;

    const PCB_TABLECELL& other = static_cast<const PCB_TABLECELL&>( aBoardItem );

    return *this == other;
}

bool PCB_TABLECELL::operator==( const PCB_TABLECELL& aOther ) const
{
    return m_colSpan == aOther.m_colSpan && m_rowSpan == aOther.m_rowSpan && PCB_TEXTBOX::operator==( aOther );
}


static struct PCB_TABLECELL_DESC
{
    PCB_TABLECELL_DESC()
    {
        PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
        REGISTER_TYPE( PCB_TABLECELL );

        propMgr.AddTypeCast( new TYPE_CAST<PCB_TABLECELL, BOARD_ITEM> );
        propMgr.AddTypeCast( new TYPE_CAST<PCB_TABLECELL, BOARD_CONNECTED_ITEM> );
        propMgr.AddTypeCast( new TYPE_CAST<PCB_TABLECELL, PCB_TEXTBOX> );
        propMgr.AddTypeCast( new TYPE_CAST<PCB_TABLECELL, PCB_SHAPE> );
        propMgr.AddTypeCast( new TYPE_CAST<PCB_TABLECELL, EDA_SHAPE> );
        propMgr.AddTypeCast( new TYPE_CAST<PCB_TABLECELL, EDA_TEXT> );
        propMgr.InheritsAfter( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( BOARD_ITEM ) );
        propMgr.InheritsAfter( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( BOARD_CONNECTED_ITEM ) );
        propMgr.InheritsAfter( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( PCB_TEXTBOX ) );
        propMgr.InheritsAfter( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( PCB_SHAPE ) );
        propMgr.InheritsAfter( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ) );
        propMgr.InheritsAfter( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_TEXT ) );

        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( BOARD_ITEM ), _HKI( "Position X" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( BOARD_ITEM ), _HKI( "Position Y" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( PCB_SHAPE ), _HKI( "Layer" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( PCB_SHAPE ), _HKI( "Soldermask" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( PCB_SHAPE ), _HKI( "Soldermask Margin Override" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "Corner Radius" ) );

        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( BOARD_CONNECTED_ITEM ), _HKI( "Net" ) );

        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( PCB_TEXTBOX ), _HKI( "Border" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( PCB_TEXTBOX ), _HKI( "Border Style" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( PCB_TEXTBOX ), _HKI( "Border Width" ) );

        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "Start X" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "Start Y" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "End X" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "End Y" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "Shape" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "Width" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "Height" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "Line Width" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "Line Style" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_SHAPE ), _HKI( "Line Color" ) );

        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_TEXT ), _HKI( "Orientation" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_TEXT ), _HKI( "Hyperlink" ) );
        propMgr.Mask( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_TEXT ), _HKI( "Color" ) );

        // A generated table reports the board, so cell contents are not the user's to edit but
        // their formatting is. Scoped here, not on EDA_TEXT's descriptor, which eeschema shares
        propMgr.OverrideWriteability( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_TEXT ), _HKI( "Text" ),
                []( INSPECTABLE* aItem ) -> bool
                {
                    return !IsGeneratedTableCell( dynamic_cast<PCB_TABLECELL*>( aItem ) );
                } );

        const auto isGeneratedCell =
                []( INSPECTABLE* aItem ) -> bool
                {
                    return IsGeneratedTableCell( dynamic_cast<PCB_TABLECELL*>( aItem ) );
                };

        const auto isPlainCell =
                [=]( INSPECTABLE* aItem ) -> bool
                {
                    return !isGeneratedCell( aItem );
                };

        const std::vector<wxString> fontGroupProps = { _HKI( "Font" ), _HKI( "Width" ), _HKI( "Height" ) };

        // A generated cell takes its font and size through the Font group, the same as its table
        for( const wxString& name : fontGroupProps )
            propMgr.OverrideAvailability( TYPE_HASH( PCB_TABLECELL ), TYPE_HASH( EDA_TEXT ), name, isPlainCell );

        const wxString fontProps = _HKI( "Font" );

        propMgr.AddProperty( new PROPERTY<PCB_TABLECELL, wxString, EDA_TEXT>( _HKI( "Font Name" ),
                    &EDA_TEXT::SetFontProp, &EDA_TEXT::GetFontProp ),
                    fontProps )
                .SetAvailableFunc( isGeneratedCell )
                .SetIsHiddenFromRulesEditor()
                .SetIsCopyable()
                .SetChoicesFunc( &PCB_TABLECELL::FontChoices );

        propMgr.AddProperty( new PROPERTY<PCB_TABLECELL, int>( _HKI( "Font Size" ),
                    &PCB_TABLECELL::SetFontSize, &PCB_TABLECELL::GetFontSize, PROPERTY_DISPLAY::PT_SIZE ),
                    fontProps )
                .SetAvailableFunc( isGeneratedCell )
                .SetIsCopyable()
                .SetIndeterminateFunc(
                        []( INSPECTABLE* aItem ) -> bool
                        {
                            PCB_TABLECELL* cell = dynamic_cast<PCB_TABLECELL*>( aItem );
                            return cell && !cell->HasSquareFontSize();
                        } );

        const wxString tableProps = _( "Table" );

        propMgr.AddProperty( new PROPERTY<PCB_TABLECELL, int>( _HKI( "Column Width" ),
                    &PCB_TABLECELL::SetColumnWidth, &PCB_TABLECELL::GetColumnWidth, PROPERTY_DISPLAY::PT_SIZE ),
                    tableProps );

        propMgr.AddProperty( new PROPERTY<PCB_TABLECELL, int>( _HKI( "Row Height" ),
                    &PCB_TABLECELL::SetRowHeight, &PCB_TABLECELL::GetRowHeight, PROPERTY_DISPLAY::PT_SIZE ),
                    tableProps );
    }
} _PCB_TABLECELL_DESC;
