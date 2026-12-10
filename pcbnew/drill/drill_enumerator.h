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

#ifndef DRILL_ENUMERATOR_H
#define DRILL_ENUMERATOR_H

#include <vector>

#include <drill/drill_operation.h>

class BOARD;
class PAD;


/**
 * The one place that decides what the board's holes are.
 *
 * Every drill consumer goes through here so that no two of them can disagree about the
 * board. Results come back in board order. Callers wanting the drill writers' ordering sort
 * afterwards.
 */
std::vector<DRILL_OPERATION> EnumerateDrillOperations( const BOARD& aBoard,
                                                       const DRILL_QUERY& aQuery );

/**
 * Every drill span present on the board, through-holes first.
 * Shared with the drill writers so a per-span chart and a per-span drill file cannot disagree
 * about which spans exist. Pad backdrills are optional so NC drill retains its established spans.
 */
std::vector<DRILL_SPAN> EnumerateDrillSpans( const BOARD& aBoard, bool aPadBackdrills = false );


#endif // DRILL_ENUMERATOR_H
