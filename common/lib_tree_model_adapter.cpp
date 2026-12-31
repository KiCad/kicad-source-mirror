/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2017 Chris Pavlina <pavlina.chris@gmail.com>
 * Copyright (C) 2014 Henner Zeller <h.zeller@acm.org>
 * Copyright (C) 2023 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <core/kicad_algo.h>
#include <eda_base_frame.h>
#include <eda_pattern_match.h>
#include <kiface_base.h>
#include <kiplatform/ui.h>
#include <lib_tree_model_adapter.h>
#include <libraries/library_manager.h>
#include <mdw/client/mdw_baseline_design.h>
#include <mdw/client/mdw_library.h>
#include <mdw/client/mdw_library_sources.h>
#include <mdw/client/mdw_source.h>
#include <pgm_base.h>
#include <project/project_file.h>
#include <settings/app_settings.h>
#include <widgets/mdw_member_index.h>
#include <widgets/mdw_part_state.h>
#include <widgets/ui_common.h>
#include <widgets/wx_dataviewctrl.h>
#include <wx/tokenzr.h>
#include <wx/wupdlock.h>
#include <wx/settings.h>
#include <wx/dc.h>
#include <wx/log.h>
#include <string_utils.h>


static const int kDataViewIndent = 20;


bool LIB_TREE_MODEL_ADAPTER::IsValidColumnWidth( int aWidth )
{
    // An out-of-range persisted width (seen after mixed-DPI monitor changes) can push the
    // tree content out of view and leave the chooser unusable, so anything outside a width
    // that could legitimately fit on a display is treated as corrupt rather than a resize.
    return aWidth > 0 && aWidth <= MAX_COL_WIDTH;
}


class LIB_TREE_RENDERER : public wxDataViewCustomRenderer
{
public:
    LIB_TREE_RENDERER() :
            m_canvasItem( false )
    {}

    wxSize GetSize() const override
    {
        wxSize size( GetOwner()->GetWidth(), GetTextExtent( m_text ).y + 2 );

#if defined( __WXGTK__ ) && !wxCHECK_VERSION( 3, 2, 7 )
        // Somehow returning 0 or negative width prevents the returned height from
        // being taken into account at all, even if we return strictly positive
        // width from later calls to GetSize(), meaning that it's enough to return
        // 0 from it once to completely break the layout for the entire lifetime of
        // the control.
        //
        // As this is completely unexpected, forcefully prevent this from happening
        size.IncTo( wxSize( 1, 1 ) );
#endif

        return size;
    }

    bool GetValue( wxVariant& aValue ) const override
    {
        aValue = m_text;
        return true;
    }

    bool SetValue( const wxVariant& aValue ) override
    {
        m_text = aValue.GetString();
        return true;
    }

    void SetAttr( const wxDataViewItemAttr& aAttr ) override
    {
        // Use strikethrough as a proxy for is-canvas-item
        m_canvasItem = aAttr.GetStrikethrough();

        wxDataViewItemAttr realAttr = aAttr;
        realAttr.SetStrikethrough( false );

        wxDataViewCustomRenderer::SetAttr( realAttr );
    }

    bool Render( wxRect aRect, wxDC *dc, int aState ) override
    {
        RenderBackground( dc, aRect );

        if( m_canvasItem )
        {
            wxPoint points[6];
            points[0] = aRect.GetTopLeft();
            points[1] = aRect.GetTopRight() + wxPoint( -4, 0 );
            points[2] = aRect.GetTopRight() + wxPoint( 0, aRect.GetHeight() / 2 );
            points[3] = aRect.GetBottomRight() + wxPoint( -4, 1 );
            points[4] = aRect.GetBottomLeft() + wxPoint( 0, 1 );
            points[5] = aRect.GetTopLeft();

            dc->SetPen( KIPLATFORM::UI::IsDarkTheme() ? *wxWHITE_PEN : *wxBLACK_PEN );
            dc->DrawLines( 6, points );
        }

        aRect.Deflate( 1 );

#ifdef __WXOSX__
        // We should be able to pass wxDATAVIEW_CELL_SELECTED into RenderText() and have it do
        // the right thing -- but it picks wxSYS_COLOUR_HIGHLIGHTTEXT on MacOS (instead
        // of wxSYS_COLOUR_LISTBOXHIGHLIGHTTEXT).
        if( aState & wxDATAVIEW_CELL_SELECTED )
            dc->SetTextForeground( wxSystemSettings::GetColour( wxSYS_COLOUR_LISTBOXHIGHLIGHTTEXT ) );

        RenderText( m_text, 0, aRect, dc, 0 );
#else
        RenderText( m_text, 0, aRect, dc, aState );
#endif
        return true;
    }

private:
    bool     m_canvasItem;
    wxString m_text;
};


wxDataViewItem LIB_TREE_MODEL_ADAPTER::ToItem( const LIB_TREE_NODE* aNode )
{
    return wxDataViewItem( const_cast<void*>( static_cast<void const*>( aNode ) ) );
}


LIB_TREE_NODE* LIB_TREE_MODEL_ADAPTER::ToNode( wxDataViewItem aItem )
{
    return static_cast<LIB_TREE_NODE*>( aItem.GetID() );
}


LIB_TREE_MODEL_ADAPTER::LIB_TREE_MODEL_ADAPTER( EDA_BASE_FRAME* aParent, const wxString& aPinnedKey,
                                                APP_SETTINGS_BASE::LIB_TREE& aSettingsStruct ) :
        m_parent( aParent ),
        m_cfg( aSettingsStruct ),
        m_widget( nullptr ),
        m_lazyLoadHandler( nullptr ),
        m_sort_mode( BEST_MATCH ),
        m_show_units( true ),
        m_preselect_unit( 0 ),
        m_freeze( 0 ),
        m_filter( nullptr )
{
    // Default column widths.  Do not translate these names.
    m_colWidths[ _HKI( "Item" ) ] = 300;
    m_colWidths[ _HKI( "Description" ) ] = 600;

    m_availableColumns = { _HKI( "Item" ), _HKI( "Description" ) };

    loadColumnConfig();
}


LIB_TREE_MODEL_ADAPTER::~LIB_TREE_MODEL_ADAPTER()
{}


LIB_TREE_MODEL_ADAPTER::ResetTreeView::ResetTreeView( LIB_TREE_MODEL_ADAPTER& aAdapter ) :
        m_adapter( aAdapter )
{
    // A queued GtkTreeView scroll holds a row reference into the nodes the caller is about to
    // free, so drop it while those rows are still valid (#24433, #24757)
    KIPLATFORM::UI::CancelPendingScroll( m_adapter.m_widget );

    m_adapter.Freeze();
    m_adapter.BeforeReset();
}


LIB_TREE_MODEL_ADAPTER::ResetTreeView::~ResetTreeView()
{
    // AfterReset rebuilds the view from GetParent(), which reports no parents while frozen
    m_adapter.Thaw();
    m_adapter.AfterReset();
}


TOOL_DISPATCHER* LIB_TREE_MODEL_ADAPTER::GetToolDispatcher() const
{
    return m_parent->GetToolDispatcher();
}


void LIB_TREE_MODEL_ADAPTER::loadColumnConfig()
{
    for( const std::pair<const wxString, int>& pair : m_cfg.column_widths )
    {
        if( IsValidColumnWidth( pair.second ) )
            m_colWidths[pair.first] = pair.second;
    }

    m_shownColumns = m_cfg.columns;

    if( m_shownColumns.empty() )
        m_shownColumns = {  _HKI( "Item" ), _HKI( "Description" ) };

    if( m_shownColumns[0] != _HKI( "Item" ) )
        m_shownColumns.insert( m_shownColumns.begin(), _HKI( "Item" ) );
}


std::vector<wxString> LIB_TREE_MODEL_ADAPTER::GetOpenLibs() const
{
    std::vector<wxString> openLibs;
    wxDataViewItem        rootItem( nullptr );
    wxDataViewItemArray   children;

    GetChildren( rootItem, children );

    for( const wxDataViewItem& child : children )
    {
        if( m_widget->IsExpanded( child ) )
            openLibs.emplace_back( ToNode( child )->m_LibId.GetLibNickname().wx_str() );
    }

    return openLibs;
}


void LIB_TREE_MODEL_ADAPTER::OpenLibs( const std::vector<wxString>& aLibs )
{
    wxWindowUpdateLocker updateLock( m_widget );

    for( const wxString& lib : aLibs )
    {
        wxDataViewItem item = FindItem( LIB_ID( lib, wxEmptyString ) );

        if( item.IsOk() )
            m_widget->Expand( item );
    }
}


void LIB_TREE_MODEL_ADAPTER::SaveSettings()
{
    if( m_widget )
    {
        m_cfg.columns = GetShownColumns();
        m_cfg.column_widths.clear();

        for( const std::pair<const wxString, wxDataViewColumn*>& pair : m_colNameMap )
        {
            if( !pair.second )
                continue;

            int width = KIPLATFORM::UI::GetColumnWidth( pair.second ) - redrawNudge( pair.first );

            if( IsValidColumnWidth( width ) )
                m_cfg.column_widths[pair.first] = width;
        }

        m_cfg.open_libs = GetOpenLibs();
    }
}


void LIB_TREE_MODEL_ADAPTER::ShowUnits( bool aShow )
{
    m_show_units = aShow;
}


void LIB_TREE_MODEL_ADAPTER::SetPreselectNode( const LIB_ID& aLibId, int aUnit )
{
    m_preselect_lib_id = aLibId;
    m_preselect_unit = aUnit;
}


LIB_TREE_NODE_LIBRARY& LIB_TREE_MODEL_ADAPTER::DoAddLibraryNode( const wxString& aNodeName, const wxString& aDesc,
                                                                 bool pinned )
{
    LIB_TREE_NODE_LIBRARY& lib_node = m_tree.AddLib( aNodeName, aDesc );

    lib_node.m_Pinned = pinned;

    return lib_node;
}


LIB_TREE_NODE_LIBRARY& LIB_TREE_MODEL_ADAPTER::DoAddLibrary( const wxString& aNodeName, const wxString& aDesc,
                                                             const std::vector<LIB_TREE_ITEM*>& aItemList,
                                                             bool pinned, bool presorted )
{
    LIB_TREE_NODE_LIBRARY& lib_node = DoAddLibraryNode( aNodeName, aDesc, pinned );

    for( LIB_TREE_ITEM* item: aItemList )
    {
        if( item )
            lib_node.AddItem( item );
    }

    lib_node.AssignIntrinsicRanks( m_shownColumns, presorted );

    return lib_node;
}


void LIB_TREE_MODEL_ADAPTER::RemoveGroup( bool aRecentGroup, bool aPlacedGroup )
{
    m_tree.RemoveGroup( aRecentGroup, aPlacedGroup );
}


void LIB_TREE_MODEL_ADAPTER::RefillGroup( LIB_TREE_NODE_LIBRARY&                               aGroup,
                                          const std::function<void( LIB_TREE_NODE_LIBRARY& )>& aFill )
{
    wxCHECK( aGroup.m_IsExternalResultsGroup, /* void */ );

    // The selection may be a row about to be deleted; see UpdateSearchString
    m_widget->UnselectAll();

    ResetTreeView reset( *this );

    aGroup.m_Children.clear();
    aFill( aGroup );
    aGroup.AssignIntrinsicRanks( m_shownColumns );
    aGroup.UpdateScore( {}, m_filter );
    aGroup.SortNodes( m_sort_mode == BEST_MATCH );
}


void LIB_TREE_MODEL_ADAPTER::UpdateSearchString( const wxString& aSearch, bool aState )
{
    const LIB_TREE_NODE* firstMatch = nullptr;

    {
        wxWindowUpdateLocker updateLock( m_widget );

        // Even with the updateLock, wxWidgets sometimes ties its knickers in a knot trying to
        // run a wxdataview_selection_changed_callback() on a row that has been deleted.
        // https://bugs.launchpad.net/kicad/+bug/1756255
        m_widget->UnselectAll();

        // This collapse is required before the call to "Freeze()" below.  Once Freeze()
        // is called, GetParent() will return nullptr.  While this works for some calls, it
        // segfaults when we have any expanded elements b/c the sub units in the tree don't
        // have explicit references that are maintained over a search
        // The tree will be expanded again below when we get our matches
        //
        // Also note that this cannot happen when we have deleted a symbol as GTK will also
        // iterate over the tree in this case and find a symbol that has an invalid link
        // and crash https://gitlab.com/kicad/code/kicad/-/issues/6910
        if( !aState && !aSearch.IsNull() && m_tree.m_Children.size() )
        {
            for( std::unique_ptr<LIB_TREE_NODE>& child: m_tree.m_Children )
                m_widget->Collapse( wxDataViewItem( &*child ) );
        }

        // Drop any pending scroll target before BeforeReset/AfterReset tears down the rows
        // it points at.  See KIPLATFORM::UI::CancelPendingScroll and #24433.
        KIPLATFORM::UI::CancelPendingScroll( m_widget );

        // DO NOT REMOVE THE FREEZE/THAW. This freeze/thaw is a flag for this model adapter
        // that tells it when it shouldn't trust any of the data in the model. When set, it will
        // not return invalid data to the UI, since this invalid data can cause crashes.
        // This is different than the update locker, which locks the UI aspects only.
        Freeze();
        BeforeReset();

        // Don't cause KiCad to hang if someone accidentally pastes the PCB or schematic into
        // the search box.
        constexpr int MAX_TERMS = 100;

        wxString search( aSearch );

        if( search.StartsWith( "::" ) )
            search = search.Mid( 2 );

        wxStringTokenizer                                  tokenizer( search, " \t\r\n", wxTOKEN_STRTOK );
        std::vector<std::unique_ptr<EDA_COMBINED_MATCHER>> termMatchers;

        while( tokenizer.HasMoreTokens() && termMatchers.size() < MAX_TERMS )
        {
            wxString term = tokenizer.GetNextToken().Lower();
            termMatchers.emplace_back( std::make_unique<EDA_COMBINED_MATCHER>( term, CTX_LIBITEM ) );
        }

        m_tree.UpdateScore( termMatchers, m_filter );

        m_tree.SortNodes( m_sort_mode == BEST_MATCH );

        // AfterReset rebuilds the view from GetParent(), which reports no parents while frozen
        Thaw();
        AfterReset();

        // Move showResults inside the update locker to ensure all tree manipulation
        // (including ExpandAncestors) happens while the window is frozen. This prevents
        // GTK from rendering stale cached cell data during partial updates.
        // https://gitlab.com/kicad/code/kicad/-/issues/18407
        firstMatch = showResults();
    }

#ifdef __WXGTK__
    // Ensure the control is repainted with the updated data.  Without an explicit
    // refresh the Gtk port can display stale rows until the user interacts with
    // them, leading to mismatched tree contents.
    m_widget->Refresh();
    m_widget->Update();

    // This causes crashes on Linux.  Until someone can figure out why, please leave this commented
    // out.
    // wxSafeYield();
#endif

    if( firstMatch )
    {
        wxDataViewItem item = ToItem( firstMatch );
        m_widget->Select( item );

        // Make sure the *parent* item is visible when the selected item is right below it. This way
        // the user can also see what library the selected part belongs to.
        //
        // This also happens to circumvent https://bugs.launchpad.net/kicad/+bug/1804400 which
        // appears to be a GTK+3 bug.
        EnsureVisibleIfEnabled( m_widget, GetParent( item ) );
        EnsureVisibleIfEnabled( m_widget, item );

        wxDataViewItemArray siblings;

        // GTK only keeps the last request, so ask again for a parent that is right above the item
        if( GetChildren( GetParent( item ), siblings ) && siblings[0] == item )
            EnsureVisibleIfEnabled( m_widget, GetParent( item ) );
    }
}


void LIB_TREE_MODEL_ADAPTER::AttachTo( wxDataViewCtrl* aDataViewCtrl )
{
    m_widget = aDataViewCtrl;
    aDataViewCtrl->SetIndent( kDataViewIndent );
    aDataViewCtrl->AssociateModel( this );
    recreateColumns();
}


void LIB_TREE_MODEL_ADAPTER::recreateColumns()
{
    m_widget->ClearColumns();

    m_columns.clear();
    m_colIdxMap.clear();
    m_colNameMap.clear();
    m_redrawNudge.clear();

    // The Item column is always shown
    doAddColumn( wxT( "Item" ) );
    createMissingColumns();
}


void LIB_TREE_MODEL_ADAPTER::createMissingColumns()
{
    for( const wxString& colName : m_shownColumns )
    {
        if( !m_colNameMap.count( colName ) )
            doAddColumn( colName, colName == wxT( "Description" ) );
    }
}


void LIB_TREE_MODEL_ADAPTER::resortTree()
{
    // See UpdateSearchString -- the resort tears down rows that any queued GtkTreeView
    // scroll target may still reference (#24433).
    KIPLATFORM::UI::CancelPendingScroll( m_widget );

    Freeze();
    BeforeReset();

    m_tree.SortNodes( m_sort_mode == BEST_MATCH );

    AfterReset();
    Thaw();
}


void LIB_TREE_MODEL_ADAPTER::PinLibrary( LIB_TREE_NODE* aTreeNode )
{
    m_parent->Prj().PinLibrary( aTreeNode->m_LibId.GetLibNickname(), getLibType() );
    aTreeNode->m_Pinned = true;

    resortTree();
    EnsureVisibleIfEnabled( m_widget, ToItem( aTreeNode ) );
}


void LIB_TREE_MODEL_ADAPTER::UnpinLibrary( LIB_TREE_NODE* aTreeNode )
{
    m_parent->Prj().UnpinLibrary( aTreeNode->m_LibId.GetLibNickname(), getLibType() );
    aTreeNode->m_Pinned = false;

    resortTree();
    // Keep focus at top when unpinning
}


void LIB_TREE_MODEL_ADAPTER::ShowChangedLanguage()
{
    recreateColumns();

    for( const std::unique_ptr<LIB_TREE_NODE>& lib: m_tree.m_Children )
    {
        if( lib->m_IsRecentlyUsedGroup )
            lib->m_Name = wxT( "-- " ) + _( "Recently Used" ) + wxT( " --" );
        else if( lib->m_IsAlreadyPlacedGroup )
            lib->m_Name = wxT( "-- " ) + _( "Already Placed" ) + wxT( " --" );
    }
}


wxDataViewColumn* LIB_TREE_MODEL_ADAPTER::doAddColumn( const wxString& aHeader, bool aTranslate )
{
    wxString translatedHeader = aTranslate ? wxGetTranslation( aHeader ) : aHeader;

    // The extent of the text doesn't take into account the space on either side
    // in the header, so artificially pad it
    wxSize headerMinWidth = KIUI::GetTextSize( translatedHeader + wxT( "MMM" ), m_widget );

    if( !m_colWidths.count( aHeader ) || m_colWidths[aHeader] < headerMinWidth.x )
        m_colWidths[aHeader] = headerMinWidth.x;

    int index = (int) m_columns.size();

    LIB_TREE_RENDERER* renderer = new LIB_TREE_RENDERER();

    // A clipped state reads by its start, as "Pending R..."
    if( aHeader == _HKI( "Lifecycle" ) )
        renderer->EnableEllipsize( wxELLIPSIZE_END );

    wxDataViewColumn* col = new wxDataViewColumn( translatedHeader, renderer, index, m_colWidths[aHeader], wxALIGN_NOT,
                                                  wxDATAVIEW_CELL_INERT | (int) wxDATAVIEW_COL_RESIZABLE );
    m_widget->AppendColumn( col );

    col->SetMinWidth( headerMinWidth.x );

    m_columns.emplace_back( col );
    m_colNameMap[aHeader] = col;
    m_colIdxMap[m_columns.size() - 1] = aHeader;

    return col;
}


void LIB_TREE_MODEL_ADAPTER::addColumnIfNecessary( const wxString& aHeader )
{
    // A column shown from the settings is created before its data is offered, yet must stay pickable once hidden
    if( !alg::contains( m_availableColumns, aHeader ) )
        m_availableColumns.emplace_back( aHeader );

    // Columns will be created later
    if( !m_colNameMap.count( aHeader ) )
        m_colNameMap[aHeader] = nullptr;
}


void LIB_TREE_MODEL_ADAPTER::offerColumn( const wxString& aHeader, const wxString& aAfter )
{
    if( !alg::contains( m_cfg.offered_columns, aHeader ) )
    {
        m_cfg.offered_columns.push_back( aHeader );

        if( !alg::contains( m_shownColumns, aHeader ) )
        {
            std::vector<wxString> shown = m_shownColumns;
            auto                  after = std::find( shown.begin(), shown.end(), aAfter );

            // Appended last, a new column starts off-screen in a narrow tree pane
            shown.insert( after == shown.end() ? shown.end() : after + 1, aHeader );
            SetShownColumns( shown );
        }
    }

    auto after = std::find( m_shownColumns.begin(), m_shownColumns.end(), aAfter );

    // Each tree fits again while the saved width is still the last fit's, so only a width the user set sticks
    if( !m_armedFits.contains( aHeader ) && isAutoWidth( aHeader ) && after != m_shownColumns.end()
        && after + 1 != m_shownColumns.end() && *( after + 1 ) == aHeader )
    {
        m_armedFits.insert( aHeader );
        m_fitOffered = std::make_pair( aHeader, aAfter );
    }
}


bool LIB_TREE_MODEL_ADAPTER::isAutoWidth( const wxString& aHeader ) const
{
    auto saved = m_cfg.column_widths.find( aHeader );

    if( saved == m_cfg.column_widths.end() )
        return true;

    if( auto fitted = m_cfg.auto_widths.find( aHeader ); fitted != m_cfg.auto_widths.end() )
        return saved->second == fitted->second;

    // Builds before the record fitted Lifecycle without keeping it, where any other saved width is the user's
    return aHeader == _HKI( "Lifecycle" );
}


bool LIB_TREE_MODEL_ADAPTER::mayNarrow( const wxString& aHeader, const wxString& aAfter ) const
{
    // A column offered for the first time ever would start out of sight behind any saved width
    return isAutoWidth( aAfter )
           || ( !m_cfg.column_widths.contains( aHeader ) && !m_cfg.auto_widths.contains( aHeader ) );
}


void LIB_TREE_MODEL_ADAPTER::FitOfferedColumn()
{
    // Only a tree on screen has the width its pane gives it
    if( !m_widget || !m_widget->IsShownOnScreen() )
        return;

    if( m_fitOffered )
    {
        const auto [header, after] = *std::exchange( m_fitOffered, std::nullopt );
        m_autoFit = AUTO_FIT{ header, after, 0, 0, mayNarrow( header, after ) };
        m_cellsChanged = false;
    }
    else if( !m_autoFit || !std::exchange( m_cellsChanged, false ) )
    {
        return;
    }

    auto before = m_colNameMap.find( m_autoFit->after );
    auto offered = m_colNameMap.find( m_autoFit->header );

    if( before == m_colNameMap.end() || offered == m_colNameMap.end() || !before->second || !offered->second )
    {
        m_autoFit.reset();
        return;
    }

    wxDataViewColumn* beforeCol = before->second;
    wxDataViewColumn* offeredCol = offered->second;

    auto shownWidth = [&]( const wxString& aHeader, const wxDataViewColumn* aColumn )
    {
        return KIPLATFORM::UI::GetColumnWidth( aColumn ) - redrawNudge( aHeader );
    };

    if( m_autoFit->width != 0
        && ( shownWidth( m_autoFit->header, offeredCol ) != m_autoFit->width
             || shownWidth( m_autoFit->after, beforeCol ) != m_autoFit->afterWidth ) )
    {
        // The fit follows states as they land until the user sizes either column
        m_autoFit.reset();
        return;
    }

    // Recently Used and Already Placed can bring in a scrollbar after the fit, which must not clip the column
    const int           scrollbar = wxSystemSettings::GetMetric( wxSYS_VSCROLL_X, m_widget );
    const int           shownAfter = shownWidth( m_autoFit->after, beforeCol );
    const FITTED_WIDTHS fitted = FitWidths( m_widget->GetClientSize().x, scrollbar, widestCell( m_autoFit->header ),
                                            offeredCol->GetMinWidth(), shownAfter, beforeCol->GetMinWidth(),
                                            m_autoFit->narrowAfter );

    m_colWidths[m_autoFit->header] = fitted.offered;
    m_cfg.auto_widths[m_autoFit->header] = fitted.offered;
    offeredCol->SetWidth( fitted.offered + redrawNudge( m_autoFit->header ) );

    if( m_autoFit->narrowAfter )
    {
        if( fitted.after != shownAfter )
        {
            m_colWidths[m_autoFit->after] = fitted.after;
            beforeCol->SetWidth( fitted.after + redrawNudge( m_autoFit->after ) );
        }

        // Once saved, a default width the fit left alone would otherwise read as the user's
        m_cfg.auto_widths[m_autoFit->after] = fitted.after;
    }

    m_autoFit->width = fitted.offered;
    m_autoFit->afterWidth = fitted.after;
}


LIB_TREE_MODEL_ADAPTER::FITTED_WIDTHS LIB_TREE_MODEL_ADAPTER::FitWidths( int aClient, int aScrollbar, int aWidest,
                                                                         int aOfferedMin, int aAfter, int aAfterMin,
                                                                         bool aNarrowAfter )
{
    const int room = aClient - aScrollbar;

    // A long state may take more than half the pane, but names stay readable in the third left to them
    const int     keep = std::max( aAfterMin, room / 3 );
    FITTED_WIDTHS fitted;

    fitted.offered = std::max( aOfferedMin, std::min( aWidest, room - keep ) );
    fitted.after = aAfter;

    // A default Item column alone fills a narrow pane, which pushes the column after it out of sight
    if( aNarrowAfter && room - fitted.offered < aAfter )
        fitted.after = std::max( aAfterMin, room - fitted.offered );

    return fitted;
}


int LIB_TREE_MODEL_ADAPTER::cellWidth( const wxString& aText ) const
{
    // Errs wide of any platform's cell padding, so an ellipsized state always gets its tooltip
    return KIUI::GetTextSize( aText, m_widget ).x + m_widget->FromDIP( 16 );
}


wxString LIB_TREE_MODEL_ADAPTER::cellText( const wxString& aField )
{
    // As GetValue draws it
    wxString text = UnescapeString( aField );
    text.Replace( wxS( "\n" ), wxS( " " ) );
    return text;
}


int LIB_TREE_MODEL_ADAPTER::widestCell( const wxString& aHeader ) const
{
    // Cells repeat a handful of states, so each distinct text is measured once
    std::set<wxString> texts;

    for( const std::unique_ptr<LIB_TREE_NODE>& lib : m_tree.m_Children )
    {
        for( const std::unique_ptr<LIB_TREE_NODE>& node : lib->m_Children )
            texts.insert( fieldText( *node, aHeader ) );
    }

    int widest = 0;

    for( const wxString& text : texts )
    {
        if( !text.IsEmpty() )
            widest = std::max( widest, cellWidth( cellText( text ) ) );
    }

    return widest;
}


void LIB_TREE_MODEL_ADAPTER::RefreshLifecycle()
{
    for( std::unique_ptr<LIB_TREE_NODE>& lib : m_tree.m_Children )
        RefreshLifecycle( static_cast<LIB_TREE_NODE_LIBRARY&>( *lib ) );
}


std::optional<MDW_LIBRARY_TYPE> LIB_TREE_MODEL_ADAPTER::libraryType()
{
    switch( getLibType() )
    {
    case PROJECT::LIB_TYPE_T::SYMBOL_LIB:    return MDW_LIBRARY_TYPE::SYMBOL;
    case PROJECT::LIB_TYPE_T::FOOTPRINT_LIB: return MDW_LIBRARY_TYPE::FOOTPRINT;
    default:                                 return std::nullopt;
    }
}


void LIB_TREE_MODEL_ADAPTER::RefreshLifecycle( LIB_TREE_NODE_LIBRARY& aLibNode )
{
    std::optional<MDW_LIBRARY_TYPE> type = libraryType();

    if( !type )
        return;

    const LIBRARY_TABLE_TYPE tableType =
            *type == MDW_LIBRARY_TYPE::SYMBOL ? LIBRARY_TABLE_TYPE::SYMBOL : LIBRARY_TABLE_TYPE::FOOTPRINT;

    if( std::optional<LIBRARY_TABLE_ROW*> row = Pgm().GetLibraryManager().GetRow( tableType, aLibNode.m_Name ) )
        showLifecycle( aLibNode, *type, **row );

    showInGroups( aLibNode );
}


void LIB_TREE_MODEL_ADAPTER::showInGroups( const LIB_TREE_NODE_LIBRARY& aLibNode )
{
    const wxString lifecycle = _HKI( "Lifecycle" );

    for( std::unique_ptr<LIB_TREE_NODE>& group : m_tree.m_Children )
    {
        if( !group->m_IsRecentlyUsedGroup && !group->m_IsAlreadyPlacedGroup )
            continue;

        for( std::unique_ptr<LIB_TREE_NODE>& node : group->m_Children )
        {
            if( node->m_LibId.GetUniStringLibNickname() != aLibNode.m_Name )
                continue;

            auto item = std::ranges::find_if( aLibNode.m_Children,
                                              [&]( const std::unique_ptr<LIB_TREE_NODE>& aItem )
                                              {
                                                  return aItem->m_LibId == node->m_LibId;
                                              } );
            const wxString* state = nullptr;

            if( item != aLibNode.m_Children.end() )
            {
                if( auto field = ( *item )->m_Fields.find( lifecycle ); field != ( *item )->m_Fields.end() )
                    state = &field->second;
            }

            setLifecycle( *node, state );
        }
    }
}


wxString LIB_TREE_MODEL_ADAPTER::lifecycleInfo( const LIB_ID& aLibId )
{
    std::optional<MDW_LIBRARY_TYPE> type = libraryType();

    if( !type )
        return wxEmptyString;

    std::optional<MDW_PART_FACTS> facts = MDW_MEMBER_INDEX::Get().LatestFacts( *type, aLibId );

    if( !facts )
        return wxEmptyString;

    return wxS( "<p><b>" ) + _( "Lifecycle" ) + wxS( ":</b> " ) + EscapeHTML( MdwPlacedStatusText( *facts ) )
           + wxS( "</p>" );
}


void LIB_TREE_MODEL_ADAPTER::FollowLifecycle()
{
    if( m_lifecycleListener || !libraryType() || !MDW_LIBRARY_SOURCES::TeamLibrariesEnabled() )
        return;

    m_lifecycleListener = MDW_MEMBER_INDEX::Get().Listen(
            [this]( const MDW_MEMBER_CHANGES& aChanges )
            {
                RefreshLifecycle( aChanges );

                if( m_widget )
                {
                    createMissingColumns();
                    m_widget->Refresh();
                }
            } );
}


void LIB_TREE_MODEL_ADAPTER::RefreshLifecycle( const MDW_MEMBER_CHANGES& aChanges )
{
    std::set<std::pair<wxString, wxString>> bound;
    std::set<wxString>                      boundLocators;

    for( const auto& [name, team] : m_teamLibs )
    {
        bound.insert( team );
        boundLocators.insert( team.first );
    }

    auto unbound = [&]( const std::pair<wxString, wxString>& aLib )
    {
        return aLib.second.IsEmpty() ? !boundLocators.contains( aLib.first ) : !bound.contains( aLib );
    };

    // A plain row binds only when its source connects, which notifies all, or to a library another tree listed
    // Walking every plain row on each listing would make a refetch quadratic
    const bool mayBind = aChanges.all || std::ranges::any_of( aChanges.libraries, unbound );

    for( std::unique_ptr<LIB_TREE_NODE>& lib : m_tree.m_Children )
    {
        auto team = m_teamLibs.find( lib->m_Name );

        if( team == m_teamLibs.end() ? mayBind : aChanges.Has( team->second.first, team->second.second ) )
            RefreshLifecycle( static_cast<LIB_TREE_NODE_LIBRARY&>( *lib ) );
    }
}


void LIB_TREE_MODEL_ADAPTER::UpdateItem( LIB_TREE_NODE_ITEM& aNode, LIB_TREE_ITEM* aItem )
{
    aNode.Update( aItem );

    // The item's own Lifecycle field just replaced its source's state
    if( LIB_TREE_NODE_LIBRARY* lib = dynamic_cast<LIB_TREE_NODE_LIBRARY*>( aNode.m_Parent ) )
        RefreshLifecycle( *lib );

    // The lifecycle pass rebuilds only parts whose state changed, and this one's text changed regardless
    aNode.RebuildSearchTerms( m_shownColumns );
}


void LIB_TREE_MODEL_ADAPTER::showLifecycle( LIB_TREE_NODE_LIBRARY& aLibNode, MDW_LIBRARY_TYPE aType,
                                            const LIBRARY_TABLE_ROW& aRow )
{
    std::optional<MDW_TEAM_LIBRARY> binding = MdwTeamLibrary( aType, aRow );

    if( binding )
        m_teamLibs[aLibNode.m_Name] = { binding->source->Info().locator, binding->library_id };
    else
        m_teamLibs.erase( aLibNode.m_Name );

    if( !binding || !binding->source->Has( MDW_CAPABILITY_GROUP::LIFECYCLE ) )
    {
        applyLifecycle( aLibNode, binding.has_value(), false, nullptr );
        return;
    }

    std::map<wxString, wxString> states;

    if( const std::map<wxString, MDW_MEMBER_ENTRY>* members = MDW_MEMBER_INDEX::Get().Members( *binding ) )
    {
        // Each call copies the source's capabilities
        const MDW_CAPABILITIES capabilities = binding->source->Capabilities();

        for( const auto& [name, entry] : *members )
        {
            states[name] = MDW_PART_STATE::TreeCell( MDW_MEMBER_INDEX::StateName( capabilities, entry.member.state ),
                                                     entry.lock, false );
        }

        applyLifecycle( aLibNode, true, true, &states );
    }
    else
    {
        applyLifecycle( aLibNode, true, true, nullptr );
    }
}


void LIB_TREE_MODEL_ADAPTER::applyLifecycle( LIB_TREE_NODE_LIBRARY& aLibNode, bool aTeamRow, bool aHasLifecycle,
                                             const std::map<wxString, wxString>* aStates )
{
    const wxString lifecycle = _HKI( "Lifecycle" );

    bool wasManaged = m_lifecycleLibs.erase( aLibNode.m_Name );

    // An unmanaged library's own Lifecycle field is user data
    if( !aTeamRow && !wasManaged )
        return;

    if( aTeamRow && aHasLifecycle )
    {
        m_lifecycleLibs.insert( aLibNode.m_Name );

        // Released and revising parts otherwise look the same until opened
        addColumnIfNecessary( lifecycle );
        offerColumn( lifecycle, wxT( "Item" ) );
    }

    // Only the source's state counts, so drop any state shown while managed or written into a part's file
    for( std::unique_ptr<LIB_TREE_NODE>& node : aLibNode.m_Children )
    {
        const wxString* state = nullptr;

        if( aTeamRow && aHasLifecycle && aStates )
        {
            if( auto it = aStates->find( node->m_LibId.GetUniStringLibItemName() ); it != aStates->end() )
                state = &it->second;
        }

        setLifecycle( *node, state );
    }
}


void LIB_TREE_MODEL_ADAPTER::setLifecycle( LIB_TREE_NODE& aNode, const wxString* aState )
{
    const wxString lifecycle = _HKI( "Lifecycle" );

    auto field = aNode.m_Fields.find( lifecycle );
    bool shown = field != aNode.m_Fields.end();

    // A refresh mostly finds every state as it was, and rebuilding search terms is its main cost
    if( aState ? shown && field->second == *aState : !shown )
        return;

    if( aState )
        aNode.m_Fields[lifecycle] = *aState;
    else
        aNode.m_Fields.erase( field );

    // Searching matches the shown fields, so it follows the states
    aNode.RebuildSearchTerms( m_shownColumns );
    m_cellsChanged = true;
}


wxString LIB_TREE_MODEL_ADAPTER::fieldText( const LIB_TREE_NODE& aNode, const wxString& aKey ) const
{
    auto field = aNode.m_Fields.find( aKey );

    if( field == aNode.m_Fields.end() )
        return wxEmptyString;

    // Edits change with every keystroke, so they join a team part's state only as it is drawn
    if( aKey == _HKI( "Lifecycle" ) && aNode.m_Parent && m_lifecycleLibs.contains( aNode.m_Parent->m_Name )
        && isModified( aNode ) )
    {
        return MDW_PART_STATE::TreeCell( field->second, MDW_LOCK_INFO(), true );
    }

    return field->second;
}


wxString LIB_TREE_MODEL_ADAPTER::ClippedLifecycle( const wxDataViewItem& aItem, const wxDataViewColumn* aColumn ) const
{
    const wxString       lifecycle = _HKI( "Lifecycle" );
    const LIB_TREE_NODE* node = aItem.IsOk() ? ToNode( aItem ) : nullptr;
    auto                 column = m_colNameMap.find( lifecycle );

    if( !node || !m_widget || column == m_colNameMap.end() || !aColumn || column->second != aColumn )
        return wxEmptyString;

    auto field = node->m_Fields.find( lifecycle );

    if( field == node->m_Fields.end() || field->second.IsEmpty() )
        return wxEmptyString;

    wxString state = cellText( field->second );

    if( cellWidth( state ) <= aColumn->GetWidth() )
        return wxEmptyString;

    return state;
}


void LIB_TREE_MODEL_ADAPTER::SetShownColumns( const std::vector<wxString>& aColumnNames )
{
    bool recreate = m_shownColumns != aColumnNames;

    m_shownColumns = aColumnNames;

    if( recreate && m_widget )
        recreateColumns();

    for( std::unique_ptr<LIB_TREE_NODE>& lib: m_tree.m_Children )
        lib->AssignIntrinsicRanks( m_shownColumns );
}


LIB_ID LIB_TREE_MODEL_ADAPTER::GetAliasFor( const wxDataViewItem& aSelection ) const
{
    const LIB_TREE_NODE* node = ToNode( aSelection );
    return node ? node->m_LibId : LIB_ID();
}


int LIB_TREE_MODEL_ADAPTER::GetUnitFor( const wxDataViewItem& aSelection ) const
{
    const LIB_TREE_NODE* node = ToNode( aSelection );
    return node ? node->m_Unit : 0;
}


LIB_TREE_NODE::TYPE LIB_TREE_MODEL_ADAPTER::GetTypeFor( const wxDataViewItem& aSelection ) const
{
    const LIB_TREE_NODE* node = ToNode( aSelection );
    return node ? node->m_Type : LIB_TREE_NODE::TYPE::INVALID;
}


LIB_TREE_NODE* LIB_TREE_MODEL_ADAPTER::GetTreeNodeFor( const wxDataViewItem& aSelection ) const
{
    return ToNode( aSelection );
}


int LIB_TREE_MODEL_ADAPTER::GetItemCount() const
{
    int n = 0;

    for( const std::unique_ptr<LIB_TREE_NODE>& lib: m_tree.m_Children )
    {
        if( lib->m_IsExternalResultsGroup )
            continue;

        if( m_filter )
        {
            for( const std::unique_ptr<LIB_TREE_NODE>& child : lib->m_Children )
            {
                if( (*m_filter)( *child ) )
                    n++;
            }
        }
        else
        {
            n += lib->m_Children.size();
        }
    }

    return n;
}


wxDataViewItem LIB_TREE_MODEL_ADAPTER::FindItem( const LIB_ID& aLibId )
{
    for( std::unique_ptr<LIB_TREE_NODE>& lib: m_tree.m_Children )
    {
        if( lib->m_Name != aLibId.GetLibNickname().wx_str() )
            continue;

        // if part name is not specified, return the library node
        if( aLibId.GetLibItemName() == "" )
            return ToItem( lib.get() );

        for( std::unique_ptr<LIB_TREE_NODE>& alias: lib->m_Children )
        {
            if( alias->m_Name == aLibId.GetLibItemName().wx_str() )
                return ToItem( alias.get() );
        }

        break;  // could not find the part in the requested library
    }

    return wxDataViewItem();
}


wxDataViewItem LIB_TREE_MODEL_ADAPTER::GetCurrentDataViewItem()
{
    return FindItem( m_preselect_lib_id );
}


unsigned int LIB_TREE_MODEL_ADAPTER::GetChildren( const wxDataViewItem& aItem,
                                                  wxDataViewItemArray& aChildren ) const
{
    const LIB_TREE_NODE* node = ( aItem.IsOk() ? ToNode( aItem ) : &m_tree );
    unsigned int         count = 0;

    if( node->m_Type == LIB_TREE_NODE::TYPE::ROOT
            || node->m_Type == LIB_TREE_NODE::TYPE::LIBRARY
            || ( m_show_units && node->m_Type == LIB_TREE_NODE::TYPE::ITEM ) )
    {
        for( std::unique_ptr<LIB_TREE_NODE> const& child: node->m_Children )
        {
            if( child->m_Score > 0 )
            {
                aChildren.Add( ToItem( &*child ) );
                ++count;
            }
        }
    }

    return count;
}


void LIB_TREE_MODEL_ADAPTER::FinishTreeInitialization()
{
    wxDataViewColumn* col        = nullptr;
    size_t            idx        = 0;
    int               totalWidth = 0;
    wxString          header;

    for( ; idx < m_columns.size() - 1; idx++ )
    {
        wxCHECK2( m_colIdxMap.count( idx ), continue );

        col    = m_columns[idx];
        header = m_colIdxMap[idx];

        wxCHECK2( m_colWidths.count( header ), continue );

        col->SetWidth( m_colWidths[header] );
        totalWidth += col->GetWidth();
    }

    int remainingWidth = m_widget->GetSize().x - totalWidth;
    header = m_colIdxMap[idx];

    m_columns[idx]->SetWidth( std::max( m_colWidths[header], remainingWidth ) );
}


void LIB_TREE_MODEL_ADAPTER::RefreshTree()
{
    // Yes, this is an enormous hack.  But it works on all platforms, it doesn't suffer
    // the On^2 sorting issues that ItemChanged() does on OSX, and it doesn't lose the
    // user's scroll position (which re-attaching or deleting/re-inserting columns does).
    static int walk = 1;

    wxCHECK( !m_columns.empty(), /* void */ );

    // Only use the widths read back if they are non-zero.
    // GTK returns the displayed width of the column, which is not calculated immediately
    if( m_columns[0]->GetWidth() > 0 )
    {
        for( const auto& [ colName, colPtr ] : m_colNameMap )
        {
            if( !colPtr )
                continue;

            int width = KIPLATFORM::UI::GetColumnWidth( colPtr ) - redrawNudge( colName );

            // Keep the prior sane width if a DPI change handed back a corrupt one.
            if( IsValidColumnWidth( width ) )
                m_colWidths[ colName ] = width;
        }
    }

    // The nudge only forces the redraw; the widths read back and saved leave it out
    auto first = m_colWidths.begin();
    auto second = std::next( first );

    m_redrawNudge.clear();

    for( const auto& [ colName, colPtr ] : m_colNameMap )
    {
        if( colPtr == m_columns[0] || colPtr == nullptr )
            continue;

        wxCHECK2( m_colWidths.count( colName ), continue );

        if( colName == first->first )
            m_redrawNudge[colName] = walk;
        else if( second != m_colWidths.end() && colName == second->first )
            m_redrawNudge[colName] = -walk;

        colPtr->SetWidth( m_colWidths[ colName ] + redrawNudge( colName ) );
    }

    walk = -walk;
}


int LIB_TREE_MODEL_ADAPTER::redrawNudge( const wxString& aColumn ) const
{
    auto it = m_redrawNudge.find( aColumn );
    return it == m_redrawNudge.end() ? 0 : it->second;
}


bool LIB_TREE_MODEL_ADAPTER::HasContainerColumns( const wxDataViewItem& aItem ) const
{
    return IsContainer( aItem );
}


bool LIB_TREE_MODEL_ADAPTER::IsContainer( const wxDataViewItem& aItem ) const
{
    LIB_TREE_NODE* node = ToNode( aItem );
    return node ? node->m_Children.size() : true;
}


wxDataViewItem LIB_TREE_MODEL_ADAPTER::GetParent( const wxDataViewItem& aItem ) const
{
    if( m_freeze )
        return ToItem( nullptr );

    LIB_TREE_NODE* node   = ToNode( aItem );

    if( !node || node->m_Type == LIB_TREE_NODE::TYPE::INVALID )
        return ToItem( nullptr );

    LIB_TREE_NODE* parent = node->m_Parent;

    // wxDataViewModel has no root node, but rather top-level elements have an invalid (null) parent.
    if( !parent || parent->m_Type == LIB_TREE_NODE::TYPE::ROOT )
        return ToItem( nullptr );

    return ToItem( parent );
}


void LIB_TREE_MODEL_ADAPTER::GetValue( wxVariant& aVariant, const wxDataViewItem& aItem,
                                       unsigned int aCol ) const
{
    if( IsFrozen() )
    {
        aVariant = wxEmptyString;
        return;
    }

    LIB_TREE_NODE* node = ToNode( aItem );
    wxCHECK( node, /* void */ );
    wxString valueStr;

    switch( aCol )
    {
    case NAME_COL:
        if( node->m_Pinned )
            valueStr = GetPinningSymbol() + UnescapeString( node->m_Name );
        else
            valueStr = UnescapeString( node->m_Name );

        break;

    default:
        if( m_colIdxMap.count( aCol ) )
        {
            const wxString& key = m_colIdxMap.at( aCol );

            if( key == wxT( "Description" ) )
                valueStr = UnescapeString( node->m_Desc );
            else
                valueStr = UnescapeString( fieldText( *node, key ) );
        }

        break;
    }

    valueStr.Replace( wxS( "\n" ), wxS( " " ) ); // Clear line breaks

    aVariant = valueStr;
}


bool LIB_TREE_MODEL_ADAPTER::GetAttr( const wxDataViewItem& aItem, unsigned int aCol,
                                      wxDataViewItemAttr& aAttr ) const
{
    if( IsFrozen() )
        return false;

    LIB_TREE_NODE* node = ToNode( aItem );
    wxCHECK( node, false );

    if( node->m_Unavailable )
    {
        aAttr.SetColour( wxSystemSettings::GetColour( wxSYS_COLOUR_GRAYTEXT ) );
        return true;
    }

    if( node->m_Type == LIB_TREE_NODE::TYPE::ITEM )
    {
        if( !node->m_IsRoot && aCol == 0 )
        {
            // Names of non-root aliases are italicized
            aAttr.SetItalic( true );
            return true;
        }
    }

    return false;
}


void recursiveDescent( LIB_TREE_NODE& aNode, const std::function<int( const LIB_TREE_NODE* )>& f )
{
    for( std::unique_ptr<LIB_TREE_NODE>& node: aNode.m_Children )
    {
        int r = f( node.get() );

        if( r == 0 )
            break;
        else if( r == -1 )
            continue;

        recursiveDescent( *node, f );
    }
}


const LIB_TREE_NODE* LIB_TREE_MODEL_ADAPTER::showResults()
{
    const LIB_TREE_NODE* firstMatch = nullptr;

    // Expand parents of leaf nodes with some level of matching
    recursiveDescent( m_tree,
            [&]( const LIB_TREE_NODE* n )
            {
                if( n->m_Type == LIB_TREE_NODE::TYPE::ITEM && n->m_Score > 1 )
                {
                    // Mirror the sort order (see LIB_TREE_NODE::Compare): an exact match
                    // outranks any score, otherwise the higher score wins.  Otherwise the
                    // view would scroll to a high-scoring item that isn't at the top.
                    if( !firstMatch )
                        firstMatch = n;
                    else if( n->m_ExactMatch && !firstMatch->m_ExactMatch )
                        firstMatch = n;
                    else if( n->m_ExactMatch == firstMatch->m_ExactMatch && n->m_Score > firstMatch->m_Score )
                        firstMatch = n;

                    m_widget->ExpandAncestors( ToItem( n ) );
                }

                return 1; // keep going to expand ancestors of all found items
            } );

    // If no matches, find and show the preselect node
    if( !firstMatch && m_preselect_lib_id.IsValid() )
    {
        recursiveDescent( m_tree,
                [&]( const LIB_TREE_NODE* n )
                {
                    // Don't match the recent and already placed libraries
                    if( n->m_Name.StartsWith( "-- " ) )
                        return -1; // Skip this node and its children

                    // A row the filter hides has no native row to select
                    if( n->m_Score <= 0 )
                        return -1;

                    if( n->m_Type == LIB_TREE_NODE::TYPE::ITEM
                              && ( n->m_Children.empty() || !m_preselect_unit )
                              && m_preselect_lib_id == n->m_LibId )
                    {
                        firstMatch = n;
                        m_widget->ExpandAncestors( ToItem( n ) );
                        return 0;
                    }
                    else if( n->m_Type == LIB_TREE_NODE::TYPE::UNIT
                              && ( m_preselect_unit && m_preselect_unit == n->m_Unit )
                              && m_preselect_lib_id == n->m_Parent->m_LibId )
                    {
                        firstMatch = n;
                        m_widget->ExpandAncestors( ToItem( n ) );
                        return 0;
                    }

                    return 1;
                } );
    }

    // If still no matches expand a single library if there is only one
    if( !firstMatch )
    {
        int libraries = 0;

        for( const std::unique_ptr<LIB_TREE_NODE>& child : m_tree.m_Children )
        {
            if( !child->m_Name.StartsWith( "-- " ) )
                 libraries++;
        }

        if( libraries != 1 )
            return nullptr;

        recursiveDescent( m_tree,
                [&]( const LIB_TREE_NODE* n )
                {
                    if( n->m_Score <= 0 )
                        return -1;

                    if( n->m_Type == LIB_TREE_NODE::TYPE::ITEM )
                    {
                        firstMatch = n;
                        m_widget->ExpandAncestors( ToItem( n ) );
                        return 0;
                    }

                    return 1;
                } );
    }

    return firstMatch;
}


