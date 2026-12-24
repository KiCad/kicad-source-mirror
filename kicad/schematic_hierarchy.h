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

#ifndef KICAD_SCHEMATIC_HIERARCHY_H
#define KICAD_SCHEMATIC_HIERARCHY_H

#include <set>
#include <vector>

#include <wx/string.h>

namespace SCH_HIERARCHY
{

/**
 * The key a path is held and looked up under, so that the project file, a sheet property and the
 * directory listing all match on one file. Symbolic links are not resolved.
 */
wxString PathKey( const wxString& aPath );

/// The schematics aSchematic names as its sheets, skipping any that is not on disk
std::vector<wxString> SheetRefs( const wxString& aSchematic );

/**
 * Collect aRootSchematic and every schematic it reaches through its sheets, by PathKey(). A text
 * scan, so it does not load them.
 *
 * @param aSheetFiles collects the keys, and doubles as the recursion guard.
 */
void Scan( const wxString& aRootSchematic, std::set<wxString>& aSheetFiles, int aDepth = 0 );

} // namespace SCH_HIERARCHY

#endif // KICAD_SCHEMATIC_HIERARCHY_H
