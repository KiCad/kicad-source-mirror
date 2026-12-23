/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * @author Jon Evans <jon@craftyjon.com>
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
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <api/api_capabilities.h>

namespace kiapi::common
{

const API_CAPABILITY_SET& SupportedApiCapabilities()
{
    // Once you add a capability here, you are committing to supporting it forever.
    // Don't change the meaning or behavior of an existing capability; add a new one instead.
    static const API_CAPABILITY_SET supported = {
        capabilities::ApiCapability::AC_FOOTPRINT_DEFINITION_LOCAL_COORDINATES
    };
    return supported;
}


API_CAPABILITY_SET ResolveApiCapabilities( const ApiRequestHeader& aRequest,
                                           const API_CAPABILITY_SET& aSupportedCapabilities )
{
    API_CAPABILITY_SET active;

    for( int value : aRequest.client_capabilities() )
    {
        const capabilities::ApiCapability requested = static_cast<capabilities::ApiCapability>( value );

        if( aSupportedCapabilities.contains( requested ) )
            active.insert( requested );
    }

    return active;
}


API_CAPABILITY_SET ResolveApiCapabilities( const ApiRequestHeader& aRequest )
{
    return ResolveApiCapabilities( aRequest, SupportedApiCapabilities() );
}

} // namespace kiapi::common
