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

#include "schematic_hierarchy.h"

#include <wx/filename.h>
#include <wx/regex.h>
#include <wx/textfile.h>

/// A symlinked directory spells a new path at each level, so depth is what ends the walk
static constexpr int MAX_SHEET_DEPTH = 100;


static wxString unescapeSexprString( const wxString& aText )
{
    wxString out;
    out.reserve( aText.length() );

    for( size_t ii = 0; ii < aText.length(); ++ii )
    {
        if( aText[ii] == '\\' && ii + 1 < aText.length() )
            ++ii;

        out += aText[ii];
    }

    return out;
}


wxString SCH_HIERARCHY::PathKey( const wxString& aPath )
{
    wxFileName fn( aPath );
    fn.MakeAbsolute();

    wxString key = fn.GetFullPath();

    // wxFileName::IsCaseSensitive() answers for the path format, so it says yes on macOS, where
    // the volume says no
#if defined( __WXMSW__ ) || defined( __WXMAC__ )
    key.MakeLower();
#endif

    return key;
}


std::vector<wxString> SCH_HIERARCHY::SheetRefs( const wxString& aSchematic )
{
    std::vector<wxString> refs;
    wxTextFile            file;

    if( !file.Open( aSchematic ) )
        return refs;

    wxString rootDir = wxFileName( aSchematic ).GetPath();

    // Older files name the field "Sheet file", and a sheet may write its properties on one line
    wxRegEx sheetfileRe( wxS( "\\(property\\s+\"sheet ?file\"\\s+\"((\\\\.|[^\"\\\\])*)\"" ),
                         wxRE_ADVANCED | wxRE_ICASE );

    for( size_t ii = 0; ii < file.GetLineCount(); ++ii )
    {
        wxString rest = file.GetLine( ii );

        while( sheetfileRe.Matches( rest ) )
        {
            size_t at = 0;
            size_t len = 0;

            if( !sheetfileRe.GetMatch( &at, &len, 0 ) )
                break;

            wxFileName sheetFn( unescapeSexprString( sheetfileRe.GetMatch( rest, 1 ) ) );

            // Normalizes an absolute reference too, so one file gives one key
            sheetFn.MakeAbsolute( rootDir );

            if( sheetFn.FileExists() )
                refs.push_back( sheetFn.GetFullPath() );

            rest = rest.Mid( at + len );
        }
    }

    return refs;
}


void SCH_HIERARCHY::Scan( const wxString& aRootSchematic, std::set<wxString>& aSheetFiles, int aDepth )
{
    wxString key = PathKey( aRootSchematic );

    if( aDepth > MAX_SHEET_DEPTH || aSheetFiles.count( key ) )
        return;

    aSheetFiles.insert( key );

    for( const wxString& ref : SheetRefs( aRootSchematic ) )
        Scan( ref, aSheetFiles, aDepth + 1 );
}
