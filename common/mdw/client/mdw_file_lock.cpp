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
 * along with this program; if not, you may find one here:
 * http://www.gnu.org/licenses/old-licenses/gpl-2.0.html
 * or you may search the http://www.gnu.org website for the version 2 license,
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include <mdw/client/mdw_file_lock.h>

#include <kiplatform/io.h>

#include <nlohmann/json.hpp>

#include <wx/ffile.h>
#include <wx/filename.h>

#include <chrono>
#include <thread>


bool MdwWithFileLock( const wxString& aFile, const std::function<void()>& aLocked )
{
    constexpr int LOCK_ATTEMPTS = 250;

    KIPLATFORM::IO::FILE_LOCK        fileLock;
    KIPLATFORM::IO::FILE_LOCK::STATE state = KIPLATFORM::IO::FILE_LOCK::STATE::NONE;
    bool                             created = false;

    for( int attempt = 0; attempt < LOCK_ATTEMPTS; ++attempt )
    {
        state = fileLock.Acquire( aFile + wxS( ".lock" ), created );

        if( state != KIPLATFORM::IO::FILE_LOCK::STATE::BUSY )
            break;

        fileLock.Release();
        std::this_thread::sleep_for( std::chrono::milliseconds( 20 ) );
    }

    // Writing beside a live holder would drop its change
    if( state != KIPLATFORM::IO::FILE_LOCK::STATE::HELD && state != KIPLATFORM::IO::FILE_LOCK::STATE::UNSUPPORTED )
        return false;

    aLocked();
    return true;
}


nlohmann::json MdwUnknownKeys( const nlohmann::json& aObject, std::initializer_list<const char*> aKnown )
{
    if( !aObject.is_object() )
        return nlohmann::json();

    nlohmann::json unknown = aObject;

    for( const char* key : aKnown )
        unknown.erase( key );

    return unknown.empty() ? nlohmann::json() : unknown;
}


bool MdwReadJsonRows( const wxString& aFile, const char* aKey, std::vector<nlohmann::json>& aRows )
{
    wxFFile  file;
    wxString content;

    aRows.clear();

    if( !wxFileName::FileExists( aFile ) )
        return true;

    if( !file.Open( aFile, wxS( "rb" ) ) || !file.ReadAll( &content, wxConvUTF8 ) )
        return false;

    nlohmann::json root = nlohmann::json::parse( content.utf8_string(), nullptr, false );

    if( root.is_object() && root.empty() )
        return true;

    auto rows = root.find( aKey );

    if( rows == root.end() || !rows->is_array() )
        return false;

    bool whole = true;

    // A row this cannot read is still an entry a rewrite would drop
    for( nlohmann::json& row : *rows )
    {
        if( row.is_object() )
            aRows.push_back( std::move( row ) );
        else
            whole = false;
    }

    return whole;
}
