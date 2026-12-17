/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright 2016-2017 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * @author Tomasz Wlostowski <tomasz.wlostowski@cern.ch>
 * @author Maciej Suminski <maciej.suminski@cern.ch>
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

#include <core/kicad_algo.h>
#include <commit.h>
#include <eda_item.h>
#include <eda_group.h>
#include <macros.h>

COMMIT::COMMIT()
{
}


COMMIT::~COMMIT()
{
    for( COMMIT_LINE& ent : m_entries )
        delete ent.m_copy;
}


COMMIT& COMMIT::Stage( EDA_ITEM* aItem, CHANGE_TYPE aChangeType, BASE_SCREEN* aScreen, RECURSE_MODE aRecurse )
{
    int       flags = aChangeType & CHT_FLAGS;
    int       changeType = aChangeType & CHT_TYPE;
    EDA_ITEM* undoItem = undoLevelItem( aItem );

    if( undoItem != aItem )
    {
        changeType = CHT_MODIFY;

        // CHT_DONE means the original add/remove was already applied to the child, but that
        // semantic doesn't carry over when we remap to a modify of the parent
        flags &= ~CHT_DONE;
    }

    wxASSERT( changeType != CHT_MODIFY || ( flags & CHT_DONE ) == 0 );

    auto removeExistingLinesMatchingType =
        [this, aItem, aScreen]( const CHANGE_TYPE aType )
        {
            std::erase_if( m_entries,
                           [&]( const COMMIT_LINE& line )
                           {
                               if( line.m_item == aItem && line.m_screen == aScreen
                                   && ( line.m_type & CHT_TYPE ) == aType )
                               {
                                   delete line.m_copy;
                                   return true;
                               }

                               return false;
                           } );
        };

    // Remove the item's removal lines and return a pre-edit image one of them held
    auto takeRemoval =
        [this, aItem, aScreen]() -> EDA_ITEM*
        {
            EDA_ITEM* image = nullptr;

            std::erase_if( m_entries,
                           [&]( COMMIT_LINE& line )
                           {
                               if( line.m_item != aItem || line.m_screen != aScreen
                                   || ( line.m_type & CHT_TYPE ) != CHT_REMOVE )
                               {
                                   return false;
                               }

                               // A rollback must not reach an edit made before the checkpoint
                               if( line.m_copyIsPreEdit && !image && !m_checkpointTaken )
                                   image = line.m_copy;
                               else
                                   delete line.m_copy;

                               return true;
                           } );

            return image;
        };

    switch( changeType )
    {
    case CHT_ADD:
        if( m_addedItems.find( { aItem, aScreen } ) != m_addedItems.end() )
            break;

        // Guard against code that removes and then re-adds items during the same commit.
        // Tuning patterns, for example, can add and then remove the baseline segment.
        if( m_deletedItems.erase( { aItem, aScreen } ) )
        {
            removeExistingLinesMatchingType( CHT_REMOVE );
            return *this;
        }

        makeEntry( aItem, CHT_ADD | flags, nullptr, aScreen );
        break;

    case CHT_REMOVE:
    {
        if( m_deletedItems.find( { aItem, aScreen } ) != m_deletedItems.end() )
            break;

        // Guard against code that adds and then removes items during the same commit.
        // Tuning patterns, for example, can add and then remove the baseline segment.
        if( m_addedItems.erase( { aItem, aScreen } ) )
        {
            removeExistingLinesMatchingType( CHT_ADD );
            return *this;
        }

        // Generator children can be inserted as CHT_MODIFY but then removed by the generator
        // itself as part of its property-changed listener.
        EDA_ITEM* preEditImage = nullptr;
        bool      editedSinceCheckpoint = false;

        if( m_changedItems.erase( { aItem, aScreen } ) )
        {
            auto isModifyLine =
                    [&]( const COMMIT_LINE& line )
                    {
                        return line.m_item == aItem && line.m_screen == aScreen
                               && ( line.m_type & CHT_TYPE ) == CHT_MODIFY;
                    };

            auto first = std::find_if( m_entries.begin(), m_entries.end(), isModifyLine );
            editedSinceCheckpoint = (size_t) ( first - m_entries.begin() ) >= m_checkpointIndex;

            std::erase_if( m_entries,
                           [&]( const COMMIT_LINE& line )
                           {
                               if( !isModifyLine( line ) )
                                   return false;

                               if( preEditImage )
                                   delete line.m_copy;
                               else
                                   preEditImage = line.m_copy;

                               return true;
                           } );
        }

        // Undo reinserts the removed item itself, so it needs its pre-edit state back
        if( preEditImage && ( !canRestorePreEditState( aItem ) || !canRestorePreEditState( preEditImage ) ) )
        {
            delete preEditImage;
            preEditImage = nullptr;
        }
        else if( preEditImage && ( ( flags & CHT_DONE ) || m_checkpointTaken ) )
        {
            // An applied removal is out of the model and can take its pre-edit state now
            // A rollback must not undo an edit made before its checkpoint
            if( ( flags & CHT_DONE ) && ( !m_checkpointTaken || editedSinceCheckpoint ) )
                restoreRemovedItem( aItem, preEditImage );

            delete preEditImage;
            preEditImage = nullptr;
        }

        makeEntry( aItem, CHT_REMOVE | flags, preEditImage ? preEditImage : makeImage( aItem ), aScreen );
        m_entries.back().m_copyIsPreEdit = preEditImage != nullptr;

        if( EDA_GROUP* parentGroup = aItem->GetParentGroup() )
        {
            if( parentGroup->AsEdaItem()->GetFlags() & STRUCT_DELETED )
                Modify( parentGroup->AsEdaItem(), aScreen, RECURSE_MODE::NO_RECURSE );
        }

        break;
    }

    case CHT_MODIFY:
        if( m_addedItems.find( { aItem, aScreen } ) != m_addedItems.end() )
            break;

        if( m_changedItems.find( { undoItem, aScreen } ) != m_changedItems.end() )
            break;

        if( m_deletedItems.erase( { aItem, aScreen } ) )
        {
            // Editing an item cancels its removal, which may hold the item's pre-edit state
            EDA_ITEM* preEditImage = takeRemoval();

            if( preEditImage && undoItem == aItem )
            {
                // A fresh image would hold the current display state, which may have changed since
                takeDisplayState( preEditImage, aItem );
                makeEntry( undoItem, CHT_MODIFY | flags, preEditImage, aScreen );
                m_entries.back().m_copyFromRemoval = true;
                break;
            }

            delete preEditImage;
        }

        makeEntry( undoItem, CHT_MODIFY | flags, makeImage( undoItem ), aScreen );
        break;

    default:
        UNIMPLEMENTED_FOR( undoItem->GetClass() );
    }

    return *this;
}


COMMIT& COMMIT::Stage( std::vector<EDA_ITEM*> &container, CHANGE_TYPE aChangeType, BASE_SCREEN *aScreen )
{
    for( EDA_ITEM* item : container )
        Stage( item, aChangeType, aScreen);

    return *this;
}


COMMIT& COMMIT::Stage( const PICKED_ITEMS_LIST &aItems, UNDO_REDO aModFlag, BASE_SCREEN *aScreen )
{
    for( unsigned int i = 0; i < aItems.GetCount(); i++ )
    {
        UNDO_REDO change_type = aItems.GetPickedItemStatus( i );
        EDA_ITEM* item = aItems.GetPickedItem( i );

        if( change_type == UNDO_REDO::UNSPECIFIED )
            change_type = aModFlag;

        if( EDA_ITEM* copy = aItems.GetPickedItemLink( i ) )
        {
            assert( change_type == UNDO_REDO::CHANGED );

            // There was already a copy created, so use it
            Modified( item, copy, aScreen );
        }
        else
        {
            Stage( item, convert( change_type ), aScreen );
        }
    }

    return *this;
}


void COMMIT::Unstage( EDA_ITEM* aItem, BASE_SCREEN* aScreen )
{
    std::erase_if( m_entries,
                   [&]( COMMIT_LINE& line )
                   {
                       if( line.m_item == aItem && line.m_screen == aScreen )
                       {
                           // Only new items which have never been committed can be unstaged
                           wxASSERT( ( line.m_type & CHT_TYPE ) == CHT_ADD );

                           delete line.m_item;
                           delete line.m_copy;
                           return true;
                       }

                       return false;
                   } );

    // Otherwise a later item allocated at the same address is taken as already added
    m_addedItems.erase( { aItem, aScreen } );
}


void COMMIT::Unmodify( EDA_ITEM* aItem, BASE_SCREEN* aScreen )
{
    auto changedIt = m_changedItems.find( { aItem, aScreen } );

    if( changedIt == m_changedItems.end() )
        return;

    std::erase_if( m_entries,
                   [&]( COMMIT_LINE& line )
                   {
                       if( line.m_item == aItem && line.m_screen == aScreen
                           && ( line.m_type & CHT_TYPE ) == CHT_MODIFY )
                       {
                           delete line.m_copy;
                           return true;
                       }

                       return false;
                   } );

    m_changedItems.erase( changedIt );
}


COMMIT& COMMIT::Modified( EDA_ITEM* aItem, EDA_ITEM* aCopy, BASE_SCREEN *aScreen )
{
    if( undoLevelItem( aItem ) != aItem )
        wxFAIL_MSG( "We've no way to get a copy of the undo level item at this point" );
    else
        makeEntry( aItem, CHT_MODIFY, aCopy, aScreen );

    return *this;
}


void COMMIT::restorePreEditState( EDA_ITEM* aItem, EDA_ITEM* aImage ) const
{
    // Each side keeps its own flags, such as STRUCT_DELETED on the item and UR_TRANSIENT on the image
    EDA_ITEM_FLAGS itemFlags = aItem->GetFlags();
    EDA_ITEM_FLAGS imageFlags = aImage->GetFlags();

    swapImage( aItem, aImage );
    aItem->XorFlags( aItem->GetFlags() ^ itemFlags );
    aImage->XorFlags( aImage->GetFlags() ^ imageFlags );
}


int COMMIT::GetStatus( EDA_ITEM* aItem, BASE_SCREEN *aScreen )
{
    COMMIT_LINE* entry = findEntry( undoLevelItem( aItem ), aScreen );

    return entry ? entry->m_type : 0;
}


void COMMIT::makeEntry( EDA_ITEM* aItem, CHANGE_TYPE aType, EDA_ITEM* aCopy, BASE_SCREEN *aScreen )
{
    COMMIT_LINE ent;

    ent.m_item = aItem;
    ent.m_type = aType;
    ent.m_copy = aCopy;
    ent.m_screen = aScreen;

    // N.B. Do not throw an assertion for multiple changed items.  An item can be changed
    // multiple times in a single commit such as when importing graphics and grouping them.

    switch( aType & CHT_TYPE )
    {
    case CHT_ADD:    m_addedItems.insert( { aItem, aScreen } );   break;
    case CHT_REMOVE: m_deletedItems.insert( { aItem, aScreen } ); break;
    case CHT_MODIFY: m_changedItems.insert( { aItem, aScreen } ); break;
    default:         wxFAIL;                                      break;
    }

    m_entries.push_back( ent );
}


COMMIT::COMMIT_LINE* COMMIT::findEntry( EDA_ITEM* aItem, BASE_SCREEN *aScreen )
{
    for( COMMIT_LINE& entry : m_entries )
    {
        if( entry.m_item == aItem && entry.m_screen == aScreen )
            return &entry;
    }

    return nullptr;
}


CHANGE_TYPE COMMIT::convert( UNDO_REDO aType ) const
{
    switch( aType )
    {
    case UNDO_REDO::NEWITEM: return CHT_ADD;
    case UNDO_REDO::DELETED: return CHT_REMOVE;
    case UNDO_REDO::CHANGED: return CHT_MODIFY;
    default:     wxFAIL;     return CHT_MODIFY;
    }
}


UNDO_REDO COMMIT::convert( CHANGE_TYPE aType ) const
{
    switch( aType )
    {
    case CHT_ADD:    return UNDO_REDO::NEWITEM;
    case CHT_REMOVE: return UNDO_REDO::DELETED;
    case CHT_MODIFY: return UNDO_REDO::CHANGED;
    default: wxFAIL; return UNDO_REDO::CHANGED;
    }
}

