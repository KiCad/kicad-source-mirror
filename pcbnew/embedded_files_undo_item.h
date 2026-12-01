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

#ifndef EMBEDDED_FILES_UNDO_ITEM_H
#define EMBEDDED_FILES_UNDO_ITEM_H

#include <eda_item.h>
#include <embedded_files.h>

#include <memory>
#include <vector>

class BOARD;

/**
 * Undo record for files removed from the board's own embedded files.
 *
 * Footprint images carry their own stores, but nothing else records the board's, so an undone removal would
 * leave older undo steps linking to files that no longer exist.  Each call of Toggle() puts the files back or
 * removes them again.  A file embedded under the same name before the undo is left alone, and redo removes a
 * restored file only while it still holds the restored bytes and nothing links it.
 */
class EMBEDDED_FILES_UNDO_ITEM : public EDA_ITEM
{
public:
    /// @param aRemoved are the files already removed from the board.
    explicit EMBEDDED_FILES_UNDO_ITEM( std::vector<std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>> aRemoved );

    void Toggle( BOARD* aBoard );

    wxString GetClass() const override { return wxT( "EMBEDDED_FILES_UNDO_ITEM" ); }

#if defined( DEBUG )
    void Show( int x, std::ostream& st ) const override {}
#endif

private:
    std::vector<std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>> m_files;
    std::vector<bool>                                           m_restored; ///< Put back by the last undo
    bool                                                        m_removed;
};

#endif // EMBEDDED_FILES_UNDO_ITEM_H
