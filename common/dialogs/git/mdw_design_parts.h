/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file mdw_design_parts.h
 * The parts a project's saved schematic and board place, read through the editors' kifaces.
 */

#ifndef MDW_DESIGN_PARTS_H
#define MDW_DESIGN_PARTS_H

#include <mdw/client/mdw_baseline_design.h>

#include <wx/string.h>

#include <filesystem>
#include <vector>

class KIWAY;
class PROJECT;
class wxWindow;


struct MDW_DESIGN_PARTS_READ
{
    wxString                                     unread; ///< Why the design could not be read, or empty
    std::vector<MDW_PLACED_INPUT>                inputs;
    std::vector<wxString>                        files;   ///< Every file read, the root files first
    std::vector<std::filesystem::file_time_type> savedAt; ///< Each file's write time, taken before the read opened it
};

/// True when the project has a schematic or board to read
bool MdwDesignExists( PROJECT& aProject );

/// Write times of aFiles in order, the minimum for one that does not exist
std::vector<std::filesystem::file_time_type> MdwWriteTimes( const std::vector<wxString>& aFiles );

/**
 * Collect the parts placed in the project's saved schematic and board, showing progress over aParent. The files
 * always start with the schematic, board and project file, whether or not they exist.
 */
MDW_DESIGN_PARTS_READ MdwCollectPlacedParts( wxWindow* aParent, KIWAY& aKiway, PROJECT& aProject );

/// The references that place aMember, each once, in the order a schematic numbers them
std::vector<wxString> MdwWhereUsed( const std::vector<MDW_PLACED_INPUT>& aInputs, const MDW_ITEM_REF& aMember );

#endif // MDW_DESIGN_PARTS_H
