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

#include "embedded_files_undo_item.h"

#include <board.h>
#include <embedded_model_extractor.h>
#include <footprint.h>


EMBEDDED_FILES_UNDO_ITEM::EMBEDDED_FILES_UNDO_ITEM(
        std::vector<std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>> aRemoved ) :
        EDA_ITEM( WS_PROXY_UNDO_ITEM_T ),
        m_files( std::move( aRemoved ) ),
        m_removed( true )
{
    SetFlags( UR_TRANSIENT );
}


void EMBEDDED_FILES_UNDO_ITEM::Toggle( BOARD* aBoard )
{
    EMBEDDED_FILES*                 store = aBoard->GetEmbeddedFiles();
    EMBEDDED_MODEL_EXTRACTOR::LINKS links;

    m_restored.resize( m_files.size(), false );

    // Redo runs after the footprints are back on their extracted links, so anything still linked was linked since
    if( !m_removed )
    {
        for( const FOOTPRINT* fp : aBoard->Footprints() )
            EMBEDDED_MODEL_EXTRACTOR::CollectLinks( *fp, aBoard->GetProject(), links );
    }

    for( size_t ii = 0; ii < m_files.size(); ++ii )
    {
        const std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>& file = m_files[ii];
        EMBEDDED_FILES::EMBEDDED_FILE*                        current = store->GetEmbeddedFile( file->name );

        // The hash, not the pointer, since the Embedded Files panel commits copies
        const bool ours = m_restored[ii] && current && current->data_hash == file->data_hash;

        if( m_removed )
        {
            // A file embedded under this name since then is the user's newer choice, one a redo kept is still ours
            m_restored[ii] = !current || ours;

            if( !current )
                store->AddFile( file );
        }
        else if( !ours )
        {
            m_restored[ii] = false;
        }
        else if( !links.Needs( file->name ) )
        {
            store->RemoveFile( file->name );
            m_restored[ii] = false;
        }
    }

    m_removed = !m_removed;
}
