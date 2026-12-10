/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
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

#pragma once

class BOARD;
class EDA_ITEM;

/**
 * Brings board connectivity up to date after one undo or redo of a picked items list.
 *
 * BOARD::Add() and BOARD::Remove() keep connectivity items in step as the list is applied, so most
 * lists only need their dirty nets searched again, as a BOARD_COMMIT push does.
 */
class UNDO_CONNECTIVITY
{
public:
    /// Note an item of the list before it is swapped, removed or added back.
    void NoteItem( const EDA_ITEM* aItem );

    /// Bring connectivity up to date once every item of the list has been applied.
    void Update( BOARD& aBoard ) const;

private:
    bool m_dirty = false;
    bool m_fullRebuild = false;
};
