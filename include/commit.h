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

#pragma once

#include <set>
#include <vector>
#include <wx/string.h>
#include <undo_redo_container.h>
#include <kiid.h>
#include <eda_item.h>

class EDA_GROUP;
class BASE_SCREEN;

/// Types of changes
enum CHANGE_TYPE {
    CHT_ADD     = 1,
    CHT_REMOVE  = 2,
    CHT_MODIFY  = 4,
    CHT_TYPE    = CHT_ADD | CHT_REMOVE | CHT_MODIFY,

    CHT_DONE    = 32,             ///< Flag to indicate the change is already applied
    CHT_FLAGS   = CHT_DONE
};

template<typename T>
CHANGE_TYPE operator|( CHANGE_TYPE aTypeA, T aTypeB )
{
    return CHANGE_TYPE( (int) aTypeA | (int) aTypeB );
}

template<typename T>
CHANGE_TYPE operator&( CHANGE_TYPE aTypeA, T aTypeB )
{
    return CHANGE_TYPE( (int) aTypeA & (int) aTypeB );
}


/**
 * Represent a set of changes (additions, deletions or modifications) of a data model
 * (e.g. the BOARD) class.
 *
 * The class can be used to propagate changes to subscribed objects (e.g. views, ratsnest),
 * and automatically create undo/redo points.
 */
class COMMIT
{
public:
    COMMIT();
    virtual ~COMMIT();

    /// Add a new item to the model.
    COMMIT& Add( EDA_ITEM* aItem, BASE_SCREEN *aScreen = nullptr )
    {
        return Stage( aItem, CHT_ADD, aScreen );
    }

    /// Notify observers that aItem has been added.
    COMMIT& Added( EDA_ITEM* aItem, BASE_SCREEN *aScreen = nullptr )
    {
        return Stage( aItem, CHT_ADD | CHT_DONE, aScreen );
    }

    /// Remove a new item from the model.
    COMMIT& Remove( EDA_ITEM* aItem, BASE_SCREEN *aScreen = nullptr )
    {
        return Stage( aItem, CHT_REMOVE, aScreen );
    }

    /// Notify observers that aItem has been removed
    COMMIT& Removed( EDA_ITEM* aItem, BASE_SCREEN *aScreen = nullptr )
    {
        return Stage( aItem, CHT_REMOVE | CHT_DONE, aScreen );
    }

    /**
     * Modify a given item in the model.
     *
     * @note Must be called before modification is performed.
     */
    COMMIT& Modify( EDA_ITEM* aItem, BASE_SCREEN *aScreen = nullptr,
                    RECURSE_MODE aRecurse = RECURSE_MODE::NO_RECURSE )
    {
        return Stage( aItem, CHT_MODIFY, aScreen, aRecurse );
    }

    /**
     * Create an undo entry for an item that has been already modified.
     *
     * @note Requires a copy done before the modification.
     */
    COMMIT& Modified( EDA_ITEM* aItem, EDA_ITEM* aCopy, BASE_SCREEN *aScreen = nullptr );

    /// Add a change of the item aItem of type aChangeType to the change list.
    virtual COMMIT& Stage( EDA_ITEM* aItem, CHANGE_TYPE aChangeType, BASE_SCREEN *aScreen = nullptr,
                           RECURSE_MODE aRecurse = RECURSE_MODE::NO_RECURSE );

    virtual COMMIT& Stage( std::vector<EDA_ITEM*>& container, CHANGE_TYPE aChangeType,
                           BASE_SCREEN *aScreen = nullptr );

    virtual COMMIT& Stage( const PICKED_ITEMS_LIST& aItems, UNDO_REDO aModFlag = UNDO_REDO::UNSPECIFIED,
                           BASE_SCREEN *aScreen = nullptr );

    void Unstage( EDA_ITEM* aItem, BASE_SCREEN* aScreen );
    void Unmodify( EDA_ITEM* aItem, BASE_SCREEN* aScreen );

    /// Execute the changes.
    virtual void Push( const wxString& aMessage = wxEmptyString, int aFlags = 0 ) = 0;

    /// Revert the commit by restoring the modified items state.
    virtual void Revert() = 0;

    int Checkpoint()
    {
        m_checkpointTaken = true;
        m_checkpointIndex = m_entries.size();
        return (int) m_checkpointIndex;
    }

    /// Drop a checkpoint nothing will roll back to, so later removals keep pre-edit state again
    void ReleaseCheckpoint()
    {
        m_checkpointTaken = false;
        m_checkpointIndex = 0;
    }

    virtual void RevertToCheckpoint( int aCheckpoint ) = 0;

    /**
     * Search for an item in this commit that matches the provided KIID.
     *
     * @param aID is the KIID to search for in the committed items.
     * @return null pointer if \a aID is null or the item is not found.
     */
    virtual EDA_ITEM* ResolveItem( KIID& aID ) = 0;

    bool Empty() const
    {
        return m_entries.empty();
    }

    /// Returns status of an item.
    int GetStatus( EDA_ITEM* aItem, BASE_SCREEN *aScreen = nullptr );

    /// True when \a aItem is staged for removal from \a aScreen, applied or not
    bool IsRemoved( EDA_ITEM* aItem, BASE_SCREEN* aScreen = nullptr ) const
    {
        return m_deletedItems.contains( { aItem, aScreen } );
    }

    EDA_ITEM* GetFirst() const { return m_entries.empty() ? nullptr : m_entries[0].m_item; }

    std::vector<std::pair<EDA_ITEM*, int>> StagedItems() const
    {
        std::vector<std::pair<EDA_ITEM*, int>> items;
        items.reserve( m_entries.size() );

        for( const COMMIT_LINE& entry : m_entries )
            items.push_back( std::make_pair( entry.m_item, entry.m_type ) );

        return items;
    };

protected:
    struct COMMIT_LINE
    {
        EDA_ITEM*    m_item = nullptr;      ///< Main item that is added/deleted/modified
        EDA_ITEM*    m_copy = nullptr;      ///< Optional copy of the item
        CHANGE_TYPE  m_type = CHT_ADD;      ///< Modification type
        BASE_SCREEN* m_screen = nullptr;

        /// A pending removal whose copy holds the pre-edit state of an item modified earlier in this commit
        bool         m_copyIsPreEdit = false;

        /// A modify line left by a cancelled removal, whose copy is a pre-edit image
        bool         m_copyFromRemoval = false;
    };

    /// Should be called in Push() & Revert() methods
    void clear()
    {
        m_checkpointTaken = false;
        m_checkpointIndex = 0;
        m_addedItems.clear();
        m_changedItems.clear();
        m_deletedItems.clear();
        m_entries.clear();
    }

    void dropEntriesAfter( int aCheckpoint )
    {
        m_entries.erase( m_entries.begin() + aCheckpoint, m_entries.end() );

        m_addedItems.clear();
        m_changedItems.clear();
        m_deletedItems.clear();

        for( const COMMIT_LINE& entry : m_entries )
        {
            switch( entry.m_type & CHT_TYPE )
            {
            case CHT_ADD: m_addedItems.insert( { entry.m_item, entry.m_screen } ); break;
            case CHT_REMOVE: m_deletedItems.insert( { entry.m_item, entry.m_screen } ); break;
            case CHT_MODIFY: m_changedItems.insert( { entry.m_item, entry.m_screen } ); break;
            default: break;
            }
        }
    }

    virtual void makeEntry( EDA_ITEM* aItem, CHANGE_TYPE aType, EDA_ITEM* aCopy = nullptr,
                            BASE_SCREEN *aScreen = nullptr );

    /**
     * Search for an entry describing change for a particular item.
     *
     * @return null if there is no related entry.
     */
    COMMIT_LINE* findEntry( EDA_ITEM* aItem, BASE_SCREEN *aScreen = nullptr );

    virtual EDA_ITEM* undoLevelItem( EDA_ITEM* aItem ) const = 0;

    virtual EDA_ITEM* makeImage( EDA_ITEM* aItem ) const = 0;

    /**
     * Return true if a removed \a aItem can take back its pre-edit state.
     *
     * Undo reinserts a removed item itself rather than its image, so an item modified and then
     * removed in one commit must carry its pre-edit state.  Refuse items whose swap would disturb
     * objects still in the model, such as a group's members or a footprint's pads.
     */
    virtual bool canRestorePreEditState( EDA_ITEM* aItem ) const = 0;

    /// Exchange the data of \a aItem with \a aImage, an image created by makeImage()
    virtual void swapImage( EDA_ITEM* aItem, EDA_ITEM* aImage ) const = 0;

    /**
     * Put the pre-edit state held by \a aImage back on \a aItem.  Call only once \a aItem has
     * left the model, as its geometry changes under any index still holding it.
     */
    void restorePreEditState( EDA_ITEM* aItem, EDA_ITEM* aImage ) const;

    /// Copy state that no edit records, such as selection, from \a aItem onto its older \a aImage
    virtual void takeDisplayState( EDA_ITEM* aImage, const EDA_ITEM* aItem ) const
    {
        constexpr EDA_ITEM_FLAGS viewFlags = SELECTED | STARTPOINT | ENDPOINT | SELECTED_BY_DRAG | BRIGHTENED
                                             | ENTERED | SELECTION_CANDIDATE;

        aImage->XorFlags( ( aImage->GetFlags() ^ aItem->GetFlags() ) & viewFlags );
    }

    /// Put a removed item back in the state held by \a aImage, as undo should reinsert it
    virtual void restoreRemovedItem( EDA_ITEM* aItem, EDA_ITEM* aImage ) const
    {
        restorePreEditState( aItem, aImage );
    }

    CHANGE_TYPE convert( UNDO_REDO aType ) const;
    UNDO_REDO convert( CHANGE_TYPE aType ) const;

protected:
    std::set<std::pair<EDA_ITEM*, BASE_SCREEN*>> m_addedItems;
    std::set<std::pair<EDA_ITEM*, BASE_SCREEN*>> m_changedItems;
    std::set<std::pair<EDA_ITEM*, BASE_SCREEN*>> m_deletedItems;
    std::vector<COMMIT_LINE>                     m_entries;

    /**
     * Rollback reverts entries by index, so after a checkpoint a pending removal can't hold a
     * pre-edit image, and an applied one takes its pre-edit state only for edits since then.
     */
    bool                                         m_checkpointTaken = false;
    size_t                                       m_checkpointIndex = 0;
};
