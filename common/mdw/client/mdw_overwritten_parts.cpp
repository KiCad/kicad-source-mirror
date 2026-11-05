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
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include "mdw_overwritten_parts.h"

#include <kiplatform/io.h>
#include <mdw/client/mdw_file_lock.h>
#include <paths.h>
#include <remote_provider_utils.h>

#include <nlohmann/json.hpp>

#include <wx/filename.h>



MDW_OVERWRITTEN_PARTS& MDW_OVERWRITTEN_PARTS::Get()
{
    static MDW_OVERWRITTEN_PARTS store(
            wxFileName( PATHS::GetUserSettingsPath(), wxS( "mdw_overwritten_parts.json" ) ).GetFullPath() );
    return store;
}


MDW_OVERWRITTEN_PARTS::MDW_OVERWRITTEN_PARTS( const wxString& aFile ) :
        m_file( aFile )
{
}


MDW_OVERWRITTEN_PARTS::PARTS MDW_OVERWRITTEN_PARTS::read( bool* aWhole ) const
{
    PARTS                       parts;
    std::vector<nlohmann::json> rows;
    bool                        whole = MdwReadJsonRows( m_file, "parts", rows );

    for( const nlohmann::json& row : rows )
    {
        wxString marker = RemoteProviderJsonString( row, "copy" );
        wxString item = RemoteProviderJsonString( row, "item" );

        // A guard this cannot read must still hold, so a rewrite of the others must not drop it
        if( marker.IsEmpty() || item.IsEmpty() )
            whole = false;
        else
            parts.emplace( marker, item );
    }

    if( aWhole )
        *aWhole = whole;

    return parts;
}


bool MDW_OVERWRITTEN_PARTS::update( const std::function<bool( PARTS& )>& aChange )
{
    std::lock_guard<std::mutex> lock( m_mutex );
    bool                        written = true;

    bool locked = MdwWithFileLock(
            m_file,
            [&]()
            {
                PARTS parts = read( &written );

                // Read as empty, an unreadable file would be replaced and every mark lost
                if( !written || !aChange( parts ) )
                    return;

                nlohmann::json rows = nlohmann::json::array();

                for( const auto& [marker, item] : parts )
                    rows.push_back( { { "copy", marker.utf8_string() }, { "item", item.utf8_string() } } );

                std::string data = nlohmann::json( { { "version", MDW_FILE_VERSION }, { "parts", rows } } ).dump( 2 );
                written = KIPLATFORM::IO::AtomicWriteFile( m_file, data.data(), data.size() );
            } );

    return locked && written;
}


bool MDW_OVERWRITTEN_PARTS::Mark( const wxString& aMarker, const std::vector<wxString>& aItemIds )
{
    return update(
            [&]( PARTS& aParts )
            {
                const size_t before = aParts.size();

                for( const wxString& item : aItemIds )
                    aParts.emplace( aMarker, item );

                return aParts.size() != before;
            } );
}


bool MDW_OVERWRITTEN_PARTS::Clear( const wxString& aMarker, const wxString& aItemId )
{
    return update(
            [&]( PARTS& aParts )
            {
                return aParts.erase( { aMarker, aItemId } ) > 0;
            } );
}


bool MDW_OVERWRITTEN_PARTS::Has( const wxString& aMarker, const wxString& aItemId ) const
{
    std::lock_guard<std::mutex> lock( m_mutex );
    bool                        whole = true;
    PARTS                       parts = read( &whole );

    // An unreadable record holds every part, so none is published over a newer version unseen
    return !whole || parts.count( { aMarker, aItemId } ) > 0;
}
