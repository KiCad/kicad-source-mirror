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

#include <board.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_track.h>
#include <board_statistics.h>


void CollectDrillLineItems( BOARD* board, std::vector<DRILL_LINE_ITEM>& out )
{
    out.clear();

    auto addOrIncrement =
            [&]( const DRILL_LINE_ITEM& d )
            {
                for( DRILL_LINE_ITEM& e : out )
                {
                    if( e == d )
                    {
                        e.m_Qty++;
                        return;
                    }
                }

                DRILL_LINE_ITEM n = d;
                n.m_Qty = 1;
                out.push_back( n );
            };

    if( !board )
        return;

    // Pads
    for( FOOTPRINT* fp : board->Footprints() )
    {
        for( PAD* pad : fp->Pads() )
        {
            if( !pad->HasHole() )
                continue;

            int x = pad->GetDrillSize().x;
            int y = pad->GetDrillSize().y;

            if( x <= 0 || y <= 0 )
                continue;

            bool         isPlated = pad->GetAttribute() != PAD_ATTRIB::NPTH;
            PCB_LAYER_ID top, bottom;
            LSEQ         cuStack = pad->GetLayerSet().CuStack();

            if( cuStack.empty() )
            {
                top = UNDEFINED_LAYER;
                bottom = UNDEFINED_LAYER;
            }
            else
            {
                top = cuStack.front();
                bottom = cuStack.back();
            }

            // DRILL_ENUMERATOR treats slots with equal dimensions as round; we probably want to have
            // this match.
            if( pad->IsRoundDrill() )
                addOrIncrement( DRILL_LINE_ITEM( x, x, PAD_DRILL_SHAPE::CIRCLE, isPlated, true, top, bottom ) );
            else
                addOrIncrement( DRILL_LINE_ITEM( x, y, pad->GetDrillShape(), isPlated, true, top, bottom ) );
        }
    }

    // Vias
    for( PCB_TRACK* t : board->Tracks() )
    {
        if( t->Type() != PCB_VIA_T )
            continue;

        PCB_VIA* via = static_cast<PCB_VIA*>( t );
        int      drill = via->GetDrillValue();

        if( drill <= 0 )
            continue;

        addOrIncrement( DRILL_LINE_ITEM( drill, drill, PAD_DRILL_SHAPE::CIRCLE, true, false, via->TopLayer(),
                                         via->BottomLayer() ) );
    }
}

