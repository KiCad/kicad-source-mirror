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

#include <gestfich.h>
#include <kiplatform/io.h>
#include <mdw_runtime/mdw_file_io.h>

#include <nlohmann/json.hpp>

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


bool MdwReadJsonObject( const wxString& aFile, nlohmann::json& aRoot )
{
    std::optional<std::string> text = MDW_ReadFile( ToFsPath( aFile ) );

    aRoot = nlohmann::json::parse( text.value_or( "" ), nullptr, false );

    if( !aRoot.is_object() )
        aRoot = nlohmann::json();

    // A file that cannot be read may hold anything, so only one confirmed missing has no object
    return text ? aRoot.is_object() : MDW_FileHolds( ToFsPath( aFile ), std::nullopt );
}


bool MdwReadJsonRows( const wxString& aFile, const char* aKey, std::vector<nlohmann::json>& aRows )
{
    nlohmann::json root;

    aRows.clear();

    if( !MdwReadJsonObject( aFile, root ) )
        return false;

    if( root.empty() )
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
