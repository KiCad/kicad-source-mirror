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

#include <sch_edit_frame.h>
#include <symbol_edit_frame.h>
#include <tools/sch_selection_tool.h>
#include <sch_view.h>
#include <macros.h>
#include <tool/actions.h>
#include <tool/tool_manager.h>
#include <tools/sch_tool_base.h>

#include <lib_symbol.h>
#include <advanced_config.h>

#include <sch_group.h>
#include <sch_screen.h>
#include <schematic.h>

#include <view/view.h>
#include <sch_commit.h>
#include <connection_graph.h>

#include <functional>
#include <memory>
#include <set>
#include <wx/log.h>


SCH_COMMIT::SCH_COMMIT( TOOL_MANAGER* aToolMgr ) :
        COMMIT(),
        m_toolMgr( aToolMgr ),
        m_isLibEditor( false )
{
    SCH_BASE_FRAME* frame = static_cast<SCH_BASE_FRAME*>( m_toolMgr->GetToolHolder() );
    m_isLibEditor = frame && frame->IsType( FRAME_SCH_SYMBOL_EDITOR );
}


SCH_COMMIT::SCH_COMMIT( TOOL_MANAGER* aToolMgr, bool aIsLibEditor ) :
        COMMIT(),
        m_toolMgr( aToolMgr ),
        m_isLibEditor( aIsLibEditor )
{
}


SCH_COMMIT::SCH_COMMIT( SCH_TOOL_BASE<SCH_BASE_FRAME>* aTool )
{
    m_toolMgr = aTool->GetManager();
    m_isLibEditor = aTool->IsSymbolEditor();
}


SCH_COMMIT::SCH_COMMIT( EDA_DRAW_FRAME* aFrame )
{
    m_toolMgr = aFrame->GetToolManager();
    m_isLibEditor = aFrame->IsType( FRAME_SCH_SYMBOL_EDITOR );
}


SCH_COMMIT::~SCH_COMMIT()
{
}


COMMIT& SCH_COMMIT::Stage( EDA_ITEM *aItem, CHANGE_TYPE aChangeType, BASE_SCREEN *aScreen, RECURSE_MODE aRecurse )
{
    wxCHECK( aItem, *this );

    if( !m_isLibEditor )
    {
        SCH_ITEM*   item = dynamic_cast<SCH_ITEM*>( aItem );
        SCH_SCREEN* screen = dynamic_cast<SCH_SCREEN*>( aScreen );

        if( !screen && item )
            screen = item->GetParentScreen();

        if( screen && item && SCH_SCREEN::IsConnectivitySource( item ) )
            screen->BumpConnectivityRevision( item->Type() );
    }

    if( aRecurse == RECURSE_MODE::RECURSE )
    {
        if( SCH_GROUP* group = dynamic_cast<SCH_GROUP*>( aItem ) )
        {
            for( EDA_ITEM* member : group->GetItems() )
                Stage( member, aChangeType, aScreen, aRecurse );
        }
    }

    // IS_SELECTED flag should not be set on undo items which were added for a drag operation.
    if( aItem->IsSelected() && aItem->HasFlag( SELECTED_BY_DRAG ) )
    {
        aItem->ClearSelected();
        COMMIT::Stage( aItem, aChangeType, aScreen );
        aItem->SetSelected();
    }
    else
    {
        COMMIT::Stage( aItem, aChangeType, aScreen );
    }

    return *this;
}


COMMIT& SCH_COMMIT::Stage( std::vector<EDA_ITEM*> &container, CHANGE_TYPE aChangeType, BASE_SCREEN *aScreen )
{
    for( EDA_ITEM* item : container )
        Stage( item, aChangeType, aScreen );

    return *this;
}


void SCH_COMMIT::pushLibEdit( const wxString& aMessage, int aCommitFlags )
{
    // Symbol editor just saves copies of the whole symbol, so grab the first and discard the rest
    LIB_SYMBOL* symbol = dynamic_cast<LIB_SYMBOL*>( m_entries.front().m_item );
    LIB_SYMBOL* copy = dynamic_cast<LIB_SYMBOL*>( m_entries.front().m_copy );

    if( symbol )
    {
        if( KIGFX::VIEW* view = m_toolMgr->GetView() )
        {
            view->Update( symbol );

            symbol->RunOnChildren(
                    [&]( SCH_ITEM* aChild )
                    {
                        view->Update( aChild );
                    },
                    RECURSE_MODE::NO_RECURSE );
        }

        if( SYMBOL_EDIT_FRAME* frame = static_cast<SYMBOL_EDIT_FRAME*>( m_toolMgr->GetToolHolder() ) )
        {
            if( !( aCommitFlags & SKIP_UNDO ) )
            {
                if( copy )
                {
                    frame->PushSymbolToUndoList( aMessage, copy );
                    copy = nullptr;   // we've transferred ownership to the undo stack
                }
            }
        }

        if( copy )
        {
            // if no undo entry was needed, the copy would create a memory leak
            delete copy;
            copy = nullptr;
        }
    }

    m_toolMgr->PostEvent( { TC_MESSAGE, TA_MODEL_CHANGE, AS_GLOBAL } );
    m_toolMgr->ProcessEvent( EVENTS::SelectedItemsModified );
}


void SCH_COMMIT::pushSchEdit( const wxString& aMessage, int aCommitFlags )
{
    // Objects potentially interested in changes:
    PICKED_ITEMS_LIST   undoList;
    KIGFX::VIEW*        view = m_toolMgr->GetView();

    SCH_EDIT_FRAME*     frame = static_cast<SCH_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );
    SCH_SCREEN*         currentScreen = frame ? frame->GetScreen() : nullptr;
    SCH_SELECTION_TOOL* selTool = m_toolMgr->GetTool<SCH_SELECTION_TOOL>();
    SCH_GROUP*          enteredGroup = selTool ? selTool->GetEnteredGroup() : nullptr;
    bool                itemsDeselected = false;
    bool                selectedModified = false;
    bool                dirtyConnectivity = false;
    bool                refreshConnectivity = false;
    bool                refreshHierarchy = false;
    bool                refSuffixChanged = false;
    SCH_CLEANUP_FLAGS   connectivityCleanUp = NO_CLEANUP;

    if( Empty() )
    {
        return;
    }

    if( !frame )
        aCommitFlags |= SKIP_UNDO;

    undoList.SetDescription( aMessage );

    SCHEMATIC*                             schematic = nullptr;
    std::vector<SCH_ITEM*>                 bulkAddedItems;
    std::vector<SCH_ITEM*>                 bulkRemovedItems;
    std::vector<SCH_ITEM*>                 itemsChanged;
    std::vector<std::unique_ptr<SCH_ITEM>> cleanupRemovedItems;
    std::set<SCH_SCREEN*>                  connectivityScreens;

    auto notifyModel =
            [&]()
            {
                if( !schematic )
                    return;

                if( !bulkAddedItems.empty() )
                    schematic->OnItemsAdded( bulkAddedItems );

                if( !bulkRemovedItems.empty() )
                    schematic->OnItemsRemoved( bulkRemovedItems );

                if( !itemsChanged.empty() )
                    schematic->OnItemsChanged( itemsChanged );

                if( refreshHierarchy )
                    schematic->RefreshHierarchy();

                bulkAddedItems.clear();
                bulkRemovedItems.clear();
                itemsChanged.clear();
            };

    auto updateConnectivityFlag =
            [&]( SCH_ITEM* schItem, SCH_SCREEN* screen, bool fullSheetUpdate = true )
            {
                if( schItem->IsConnectable() || ( schItem->Type() == SCH_RULE_AREA_T ) )
                {
                    dirtyConnectivity = true;
                    connectivityScreens.insert( screen );

                    // Do a local clean up if there are any connectable objects in the commit.
                    if( connectivityCleanUp == NO_CLEANUP )
                        connectivityCleanUp = LOCAL_CLEANUP;

                    if( schItem->Type() == SCH_SHEET_T && fullSheetUpdate )
                        connectivityCleanUp = GLOBAL_CLEANUP;
                }
            };

    // We don't know that anything will be added to the entered group, but it does no harm to
    // add it to the commit anyway (well, as long as we're not trying to remove it).
    if( enteredGroup && GetStatus( enteredGroup ) == 0 )
        Modify( enteredGroup, frame->GetScreen() );


    // Handle wires with Hop Over shapes (view update only; skipped headless):
    if( frame )
    {
        for( COMMIT_LINE& entry : m_entries )
        {
            SCH_ITEM* schCopyItem = dynamic_cast<SCH_ITEM*>( entry.m_copy );
            SCH_ITEM* schItem = dynamic_cast<SCH_ITEM*>( entry.m_item );

            if( schCopyItem && schCopyItem->Type() == SCH_LINE_T )
                frame->UpdateHopOveredWires( schCopyItem );

            if( schItem && schItem->Type() == SCH_LINE_T )
                frame->UpdateHopOveredWires( schItem );
        }
    }

    auto stageRemovedGroups =
            [&]()
            {
                // Modify() appends to m_entries, so collect before staging group changes.
                std::vector<std::pair<EDA_GROUP*, BASE_SCREEN*>> removedItemGroups;

                for( COMMIT_LINE& entry : m_entries )
                {
                    SCH_ITEM* schItem = dynamic_cast<SCH_ITEM*>( entry.m_item );
                    int       changeType = entry.m_type & CHT_TYPE;

                    wxCHECK2( schItem, continue );

                    if( changeType == CHT_REMOVE && schItem->GetParentGroup() )
                        removedItemGroups.emplace_back( schItem->GetParentGroup(), entry.m_screen );
                }

                for( const auto& [group, screen] : removedItemGroups )
                    Modify( group->AsEdaItem(), screen );
            };

    stageRemovedGroups();
    bool cleanupPending = true;
    std::set<SCH_SCREEN*> touchedScreens;

    for( size_t index = 0; ; )
    {
        if( index == m_entries.size() )
        {
            if( !cleanupPending || !dirtyConnectivity || ( aCommitFlags & SKIP_CONNECTIVITY ) || !schematic )
                break;

            cleanupPending = false;
            notifyModel();

            // Cleanup can replace a MODIFY with REMOVE. Keep its staging separate from processed
            // entries while retaining their undo records, so both phases form one user action.
            clear();
            // Legacy cleanup stays schematic-wide; only the engine scopes it to the staged screens
            schematic->CleanUpConnections( this, connectivityCleanUp,
                                           ADVANCED_CFG::GetCfg().m_ConnectivityEngine ? connectivityScreens
                                                                                       : std::set<SCH_SCREEN*>() );

            stageRemovedGroups();
            index = 0;
            continue;
        }

        COMMIT_LINE& entry = m_entries[index++];
        int          changeType = entry.m_type & CHT_TYPE;
        int          changeFlags = entry.m_type & CHT_FLAGS;
        SCH_ITEM*    schItem = dynamic_cast<SCH_ITEM*>( entry.m_item );
        SCH_SCREEN*  screen = dynamic_cast<SCH_SCREEN*>( entry.m_screen );

        wxCHECK2( schItem, continue );
        wxCHECK2( screen, continue );

        if( !schematic )
            schematic = schItem->Schematic();

        // A top-level sheet is saved in its own file, as the virtual root has none
        SCH_SHEET* sheet = dynamic_cast<SCH_SHEET*>( schItem );
        bool       topLevel = sheet && schematic && schematic->IsTopLevelSheet( sheet );

        touchedScreens.insert( topLevel ? sheet->GetScreen() : screen );

        // Staging invalidates captured sources even when the final connectivity is unchanged
        if( ADVANCED_CFG::GetCfg().m_ConnectivityEngine && SCH_SCREEN::IsConnectivitySource( schItem ) )
            refreshConnectivity = true;

        if( schItem->IsSelected() )
        {
            selectedModified = true;
        }
        else
        {
            schItem->RunOnChildren(
                    [&selectedModified]( SCH_ITEM* aChild )
                    {
                        if( aChild->IsSelected() )
                            selectedModified = true;
                    },
                    RECURSE_MODE::NO_RECURSE );
        }

        switch( changeType )
        {
        case CHT_ADD:
        {
            if( enteredGroup && screen == currentScreen && schItem->IsGroupableType() && !schItem->GetParentGroup() )
            {
                selTool->GetEnteredGroup()->AddItem( schItem );
            }

            updateConnectivityFlag( schItem, screen );

            if( !( aCommitFlags & SKIP_UNDO ) )
                undoList.PushItem( ITEM_PICKER( screen, schItem, UNDO_REDO::NEWITEM ) );

            if( !( changeFlags & CHT_DONE ) )
            {
                if( !screen->CheckIfOnDrawList( schItem ) )  // don't want a loop!
                    screen->Append( schItem );

                if( view && screen == currentScreen )
                    view->Add( schItem );
            }

            if( frame && screen == currentScreen )
                frame->UpdateItem( schItem, true, true );
            else if( screen )
                screen->Update( schItem );

            bulkAddedItems.push_back( schItem );

            if( schItem->Type() == SCH_SHEET_T )
                refreshHierarchy = true;

            break;
        }

        case CHT_REMOVE:
        {
            EDA_ITEM* preEditImage = entry.m_copyIsPreEdit ? entry.m_copy : nullptr;

            updateConnectivityFlag( schItem, screen );

            // Undo brings back the pre-edit state, so its connections count too
            if( preEditImage )
                updateConnectivityFlag( static_cast<SCH_ITEM*>( preEditImage ), screen );

            if( !( aCommitFlags & SKIP_UNDO ) )
            {
                ITEM_PICKER itemWrapper( screen, schItem, UNDO_REDO::DELETED );
                itemWrapper.SetLink( entry.m_copy );
                entry.m_copy = nullptr;   // We've transferred ownership to the undo list
                undoList.PushItem( itemWrapper );
            }

            if( schItem->IsSelected() )
            {
                if( selTool )
                    selTool->RemoveItemFromSel( schItem, true /* quiet mode */ );

                // In an undo we're going to re-create from the item, not the image.  That seems wrong, but
                // it would be a big risky change to make it use the image, so let's just reset the selection
                // flag for now (so that on undo it comes back selected).
                schItem->SetFlags( SELECTED );

                itemsDeselected = true;
            }

            if( schItem->Type() == SCH_FIELD_T )
            {
                static_cast<SCH_FIELD*>( schItem )->SetVisible( false );
                break;
            }

            if( ( aCommitFlags & SKIP_UNDO ) && ( !cleanupPending || ( aCommitFlags & DELETE_REMOVED_ITEMS ) ) )
                cleanupRemovedItems.emplace_back( schItem );

            if( EDA_GROUP* group = schItem->GetParentGroup() )
                group->RemoveItem( schItem );

            if( !( changeFlags & CHT_DONE ) )
            {
                screen->Remove( schItem );

                if( view && screen == currentScreen )
                    view->Remove( schItem );
            }

            if( frame && screen == currentScreen )
                frame->UpdateItem( schItem, true, true );
            else if( screen )
                screen->Update( schItem );

            if( schItem->Type() == SCH_SHEET_T )
                refreshHierarchy = true;

            // Ownership may have passed to the undo list, which keeps the image alive
            if( preEditImage )
                restorePreEditState( schItem, preEditImage );

            bulkRemovedItems.push_back( schItem );
            break;
        }

        case CHT_MODIFY:
        {
            const SCH_ITEM* itemCopy = static_cast<const SCH_ITEM*>( entry.m_copy );
            SCH_SHEET_PATH  currentSheet;
            bool            fullSheetUpdate = true;

            if( frame )
                currentSheet = frame->GetCurrentSheet();

            if( schItem->Type() == SCH_SHEET_T )
            {
                const SCH_SHEET* modifiedSheet = static_cast<const SCH_SHEET*>( schItem );
                const SCH_SHEET* originalSheet = static_cast<const SCH_SHEET*>( itemCopy );
                const bool       hierarchyChanged = originalSheet->HasHierarchyChanges( *modifiedSheet );

                refreshHierarchy |= hierarchyChanged;

                if( hierarchyChanged && originalSheet->HasRefSuffixChanges( *modifiedSheet ) )
                {
                    static_cast<SCH_SHEET*>( schItem )->SetDescendantsModified();
                    refSuffixChanged = true;
                }

                // Stable ports are invalidated through their containing screen, including shared instances
                fullSheetUpdate = !ADVANCED_CFG::GetCfg().m_ConnectivityEngine
                                      || hierarchyChanged
                                      || originalSheet->HasPinIdentityChanges( *modifiedSheet );
            }

            if( itemCopy->HasConnectivityChanges( schItem, &currentSheet ) )
            {
                updateConnectivityFlag( schItem, screen, fullSheetUpdate );
            }
            else if( schItem->IsConnectable() && schItem->IsConnectivityDirty() )
            {
                // Move previews can change dangling flags without changing the final geometry.
                refreshConnectivity = true;
            }

            if( schItem->Type() == SCH_SYMBOL_T )
            {
                const SCH_SYMBOL* origSymbol = static_cast<const SCH_SYMBOL*>( itemCopy );
                const SCH_SYMBOL* modSymbol = static_cast<const SCH_SYMBOL*>( schItem );

                if( origSymbol->GetPins( &currentSheet ).size() != modSymbol->GetPins( &currentSheet ).size() )
                    connectivityCleanUp = GLOBAL_CLEANUP;

                if( origSymbol->GetSchSymbolLibraryName() != modSymbol->GetSchSymbolLibraryName() )
                    screen->PruneUnusedLibSymbol( origSymbol->GetSchSymbolLibraryName() );
            }

            if( !( aCommitFlags & SKIP_UNDO ) )
            {
#if 0
                // While this keeps us from marking documents modified when someone OK's a dialog with
                // no changes, it depends on our various SCH_ITEM::operator=='s being bullet-proof. They
                // currently aren't.
                if( *itemCopy == *schItem )
                {
                    // No actual changes made; short-circuit undo
                    delete entry.m_copy;
                    entry.m_copy = nullptr;
                    break;
                }
#endif

                ITEM_PICKER itemWrapper( screen, schItem, UNDO_REDO::CHANGED );
                itemWrapper.SetLink( entry.m_copy );
                entry.m_copy = nullptr;   // We've transferred ownership to the undo list
                undoList.PushItem( itemWrapper );
            }

            if( frame && screen == currentScreen )
                frame->UpdateItem( schItem, false, true );
            else if( screen )
                screen->Update( schItem );

            itemsChanged.push_back( schItem );
            break;
        }

        default:
            wxASSERT( false );
            break;
        }

        // Delete any copies we still have ownership of
        delete entry.m_copy;
        entry.m_copy = nullptr;

        // Clear all flags but SELECTED and others used to move and rotate commands,
        // after edition (selected items must keep their selection flag).
        const int selected_mask = ( SELECTED | STARTPOINT | ENDPOINT );
        schItem->ClearFlags( EDA_ITEM_ALL_FLAGS - selected_mask );

        if( schItem->Type() == SCH_SHEET_T || schItem->Type() == SCH_SYMBOL_T )
        {
            schItem->RunOnChildren(
                    [&]( SCH_ITEM* child )
                    {
                        child->ClearFlags( EDA_ITEM_ALL_FLAGS - selected_mask );
                    },
                    RECURSE_MODE::NO_RECURSE );
        }
    }

    notifyModel();

    // Mark the touched screens dirty so that the state is tracked even in headless API server mode
    if( !( aCommitFlags & SKIP_SET_DIRTY ) )
    {
        for( SCH_SCREEN* screen : touchedScreens )
            screen->SetContentModified();
    }

    if( !( aCommitFlags & SKIP_UNDO ) && frame && undoList.GetCount() > 0 )
        frame->SaveCopyInUndoList( undoList, UNDO_REDO::UNSPECIFIED, false );

    cleanupRemovedItems.clear();

    if( ( dirtyConnectivity || refreshConnectivity ) && !( aCommitFlags & SKIP_CONNECTIVITY ) )
    {
        wxLogTrace( wxS( "CONN_PROFILE" ), wxS( "SCH_COMMIT::pushSchEdit() connectivity refresh, cleanup=%d." ),
                    static_cast<int>( connectivityCleanUp ) );

        if( frame )
        {
            frame->RecalculateConnections( this, connectivityCleanUp, nullptr, true );
        }
        else if( schematic )
        {
            schematic->RecalculateConnections( this, connectivityCleanUp, m_toolMgr, nullptr, nullptr, nullptr,
                                               nullptr, true );
        }
    }

    if( refreshHierarchy && frame )
        frame->UpdateHierarchyNavigator();

    // An API edit can change a suffix while one of its child sheets is on screen
    if( refSuffixChanged && frame )
        frame->RefreshComposedReferences();

    m_toolMgr->PostEvent( { TC_MESSAGE, TA_MODEL_CHANGE, AS_GLOBAL } );

    if( itemsDeselected )
        m_toolMgr->PostEvent( EVENTS::UnselectedEvent );

    if( selectedModified )
        m_toolMgr->ProcessEvent( EVENTS::SelectedItemsModified );
}


void SCH_COMMIT::Push( const wxString& aMessage, int aCommitFlags )
{
    if( Empty() )
        return;

    if( m_isLibEditor )
        pushLibEdit( aMessage, aCommitFlags );
    else
        pushSchEdit( aMessage, aCommitFlags );

    if( SCH_BASE_FRAME* frame = static_cast<SCH_BASE_FRAME*>( m_toolMgr->GetToolHolder() ) )
    {
        if( !( aCommitFlags & SKIP_SET_DIRTY ) )
            frame->OnModify();

        if( frame && frame->GetCanvas() )
            frame->GetCanvas()->Refresh();
    }

    clear();
}


EDA_ITEM* SCH_COMMIT::undoLevelItem( EDA_ITEM* aItem ) const
{
    EDA_ITEM* parent = aItem->GetParent();

    if( m_isLibEditor )
    {
        // Headless commits operate directly on the staged item
        if( SYMBOL_EDIT_FRAME* frame = static_cast<SYMBOL_EDIT_FRAME*>( m_toolMgr->GetToolHolder() ) )
            return frame->GetCurSymbol();

        return aItem;
    }

    // A top-level sheet has the virtual root for a parent, whose copy does not hold the sheet's data
    if( aItem->Type() != SCH_SHEET_T && parent
        && parent->IsType( { SCH_SYMBOL_T, SCH_TABLE_T, SCH_SHEET_T, SCH_LABEL_LOCATE_ANY_T } ) )
    {
        return parent;
    }

    return aItem;
}


EDA_ITEM* SCH_COMMIT::makeImage( EDA_ITEM* aItem ) const
{
    if( m_isLibEditor )
    {
        SYMBOL_EDIT_FRAME* frame = static_cast<SYMBOL_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );

        if( frame && frame->GetCurSymbol() )
        {
            LIB_SYMBOL*        symbol = frame->GetCurSymbol();
            std::vector<KIID>  selected;

            // Cloning will clear the selected flags, but we want to keep them.
            for( const SCH_ITEM& item : symbol->GetDrawItems() )
            {
                if( item.IsSelected() )
                    selected.push_back( item.m_Uuid );
            }

            symbol = new LIB_SYMBOL( *symbol );

            // Restore selected flags.
            for( SCH_ITEM& item : symbol->GetDrawItems() )
            {
                if( alg::contains( selected, item.m_Uuid ) )
                    item.SetSelected();
            }

            return symbol;
        }
    }

    return aItem->Clone();
}


bool SCH_COMMIT::canRestorePreEditState( EDA_ITEM* aItem ) const
{
    // A group emptied by this commit would re-adopt the members it lost
    return aItem->Type() != SCH_FIELD_T && aItem->Type() != SCH_GROUP_T;
}


void SCH_COMMIT::swapImage( EDA_ITEM* aItem, EDA_ITEM* aImage ) const
{
    SCH_ITEM* item = dynamic_cast<SCH_ITEM*>( aItem );
    SCH_ITEM* image = dynamic_cast<SCH_ITEM*>( aImage );

    wxCHECK( item && image && item->Type() == image->Type(), /* void */ );

    item->SwapItemData( image );

    // The graph's pins now belong to the image, which never returns to the model
    if( SCHEMATIC* schematic = item->Schematic(); schematic && schematic->ConnectionGraph() )
    {
        image->RunOnChildren(
                [&]( SCH_ITEM* aChild )
                {
                    if( aChild->IsConnectable() )
                        schematic->ConnectionGraph()->RemoveItem( aChild );
                },
                RECURSE_MODE::NO_RECURSE );
    }
}


void SCH_COMMIT::restoreRemovedItem( EDA_ITEM* aItem, EDA_ITEM* aImage ) const
{
    restorePreEditState( aItem, aImage );

    // Cleanup deselects what it removes, but undo should bring the item back as it was
    if( aImage->IsSelected() )
        aItem->SetFlags( aImage->GetFlags() & ( SELECTED | STARTPOINT | ENDPOINT ) );
}


void SCH_COMMIT::revertLibEdit()
{
    if( Empty() )
        return;

    // Symbol editor just saves copies of the whole symbol, so grab the first and discard the rest
    SYMBOL_EDIT_FRAME*  frame = dynamic_cast<SYMBOL_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );
    LIB_SYMBOL*         copy = dynamic_cast<LIB_SYMBOL*>( m_entries.front().m_copy );
    SCH_SELECTION_TOOL* selTool = m_toolMgr->GetTool<SCH_SELECTION_TOOL>();

    if( frame && copy )
    {
        frame->SetCurSymbol( copy, false );
        m_toolMgr->ResetTools( TOOL_BASE::MODEL_RELOAD );
    }

    if( selTool )
        selTool->RebuildSelection();

    clear();
}


void SCH_COMMIT::Revert()
{
    RevertToCheckpoint( 0 );
    clear();
}


void SCH_COMMIT::RevertToCheckpoint( int aCheckpoint )
{
    KIGFX::VIEW*        view = m_toolMgr->GetView();
    SCH_EDIT_FRAME*     frame = dynamic_cast<SCH_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );
    SCH_SCREEN*         currentScreen = frame ? frame->GetScreen() : nullptr;

    if( !frame )
    {
        if( SCHEMATIC* model = dynamic_cast<SCHEMATIC*>( m_toolMgr->GetModel() ) )
            currentScreen = model->GetCurrentScreen();
    }
    SCH_SELECTION_TOOL* selTool = m_toolMgr->GetTool<SCH_SELECTION_TOOL>();
    SCH_SHEET_LIST      sheets;
    bool                restoredImage = false;

    if( m_entries.empty() )
        return;

    if( m_isLibEditor )
    {
        revertLibEdit();
        return;
    }

    SCHEMATIC*             schematic = nullptr;
    std::vector<SCH_ITEM*> bulkAddedItems;
    std::vector<SCH_ITEM*> bulkRemovedItems;
    std::vector<SCH_ITEM*> itemsChanged;

    // Detach added groups before restoring any saved group memberships.
    for( int ii = aCheckpoint; ii < (int) m_entries.size(); ++ii )
    {
        COMMIT_LINE& entry = m_entries[ii];

        if( ( entry.m_type & CHT_TYPE ) == CHT_ADD )
        {
            if( SCH_GROUP* group = dynamic_cast<SCH_GROUP*>( entry.m_item ) )
                group->RemoveAll();
        }
    }

    for( int ii = aCheckpoint; ii < (int) m_entries.size(); ++ii )
    {
        COMMIT_LINE& entry = m_entries[ii];
        int          changeType = entry.m_type & CHT_TYPE;
        int          changeFlags = entry.m_type & CHT_FLAGS;
        SCH_ITEM*    item = dynamic_cast<SCH_ITEM*>( entry.m_item );
        SCH_ITEM*    copy = dynamic_cast<SCH_ITEM*>( entry.m_copy );
        SCH_SCREEN*  screen = dynamic_cast<SCH_SCREEN*>( entry.m_screen );

        wxCHECK2( item && screen, continue );

        if( !schematic )
            schematic = item->Schematic();

        bool preEditSwap = entry.m_copyFromRemoval;

        // A pending removal is still on screen, and a modified one still has its edits
        if( changeType == CHT_REMOVE && !( changeFlags & CHT_DONE ) )
        {
            item->ClearFlags( STRUCT_DELETED );

            if( entry.m_copyIsPreEdit )
            {
                changeType = CHT_MODIFY;
                preEditSwap = true;
            }
        }

        switch( changeType )
        {
        case CHT_ADD:
            if( !( changeFlags & CHT_DONE ) )
                break;

            if( view && screen == currentScreen )
                view->Remove( item );

            screen->Remove( item );
            bulkRemovedItems.push_back( item );
            break;

        case CHT_REMOVE:
            item->SetConnectivityDirty();

            if( !( changeFlags & CHT_DONE ) )
                break;

            item->ClearFlags( STRUCT_DELETED );

            if( view && screen == currentScreen )
                view->Add( item );

            screen->Append( item );
            bulkAddedItems.push_back( item );

            // Staging may have put pre-edit pins on it that the graph has not seen
            if( item->Type() == SCH_SYMBOL_T || item->Type() == SCH_SHEET_T )
                restoredImage = true;

            break;

        case CHT_MODIFY:
        {
            wxCHECK2( copy, break );

            if( view && screen == currentScreen )
                view->Remove( item );

            bool unselect = !item->IsSelected();

            if( preEditSwap )
            {
                // An image held for a removal predates display changes the caller made since
                takeDisplayState( copy, item );
                swapImage( item, copy );
                restoredImage = true;
            }
            else
            {
                item->SwapItemData( copy );
            }

            if( unselect )
            {
                item->ClearSelected();
                item->RunOnChildren( []( SCH_ITEM* aChild )
                                     {
                                         aChild->ClearSelected();
                                     },
                                     RECURSE_MODE::NO_RECURSE );
            }

            // Special cases for items which have instance data
            if( item->GetParent() && item->GetParent()->Type() == SCH_SYMBOL_T && item->Type() == SCH_FIELD_T )
            {
                SCH_FIELD*  field = static_cast<SCH_FIELD*>( item );
                SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item->GetParent() );

                if( field->GetId() == FIELD_T::REFERENCE )
                {
                    // Lazy eval of sheet list; this is expensive even when unsorted
                    if( sheets.empty() )
                        sheets = schematic->Hierarchy();

                    SCH_SHEET_PATH sheet = sheets.FindSheetForScreen( screen );
                    symbol->SetRef( &sheet, field->GetText() );
                }
            }

            // This must be called before any calls that require stable object pointers.
            screen->Update( item );

            // This hack is to prevent incorrectly parented symbol pins from breaking the
            // connectivity algorithm.
            if( item->Type() == SCH_SYMBOL_T )
            {
                SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );
                SCH_SYMBOL* symbolCopy = static_cast<SCH_SYMBOL*>( copy );

                symbol->UpdatePins();

                if( symbol->GetSchSymbolLibraryName() != symbolCopy->GetSchSymbolLibraryName() )
                    screen->PruneUnusedLibSymbol( symbolCopy->GetSchSymbolLibraryName() );

                CONNECTION_GRAPH* graph = schematic->ConnectionGraph();

                graph->RemoveItem( symbolCopy );

                // Lazy eval of sheet list; this is expensive even when unsorted
                if( sheets.empty() )
                    sheets = schematic->Hierarchy();

                SCH_SHEET_PATH sheet = sheets.FindSheetForScreen( screen );

                for( SCH_PIN* pin : symbolCopy->GetPins( &sheet ) )
                    graph->RemoveItem( pin );
            }

            item->SetConnectivityDirty();

            if( view && screen == currentScreen )
                view->Add( item );

            itemsChanged.push_back( item );
            break;
        }

        default:
            wxASSERT( false );
            break;
        }

        delete copy;
        entry.m_copy = nullptr;
    }

    if( schematic )
    {
        if( bulkAddedItems.size() > 0 )
            schematic->OnItemsAdded( bulkAddedItems );

        if( bulkRemovedItems.size() > 0 )
            schematic->OnItemsRemoved( bulkRemovedItems );

        if( itemsChanged.size() > 0 )
            schematic->OnItemsChanged( itemsChanged );
    }

    if( selTool )
        selTool->RebuildSelection();

    // A restored item brings pins the graph has not seen
    if( frame )
        frame->RecalculateConnections( nullptr, NO_CLEANUP );
    else if( schematic && schematic->IsValid() && restoredImage )
        schematic->RebuildConnectivity();

    dropEntriesAfter( aCheckpoint );
}


EDA_ITEM* SCH_COMMIT::ResolveItem( KIID& aID )
{
    if( aID == niluuid )
        return nullptr;

    for( COMMIT_LINE& entry : m_entries )
    {
        if( entry.m_item && entry.m_item->IsSCH_ITEM() && entry.m_item->m_Uuid == aID )
            return entry.m_item;
    }

    return nullptr;
}
