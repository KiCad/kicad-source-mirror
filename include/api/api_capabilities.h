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

#ifndef KICAD_API_CAPABILITIES_H
#define KICAD_API_CAPABILITIES_H

#include <set>

#include <kicommon.h>
#include <api/common/capabilities.pb.h>
#include <api/common/envelope.pb.h>

namespace kiapi::common
{

using API_CAPABILITY_SET = std::set<capabilities::ApiCapability>;

/// Capabilities implemented by this KiCad version.
KICOMMON_API const API_CAPABILITY_SET& SupportedApiCapabilities();

/**
 * Returns the capabilities active for one API request/reply.
 *
 * A capability is active when the client advertised it in the request header and KiCad
 * supports it. Unknown values are ignored.
 */
KICOMMON_API API_CAPABILITY_SET ResolveApiCapabilities( const ApiRequestHeader& aRequest,
                                                        const API_CAPABILITY_SET& aSupportedCapabilities );

/**
 * Returns the union of the requested capabilities in aRequest against what is supported.
 */
KICOMMON_API API_CAPABILITY_SET ResolveApiCapabilities( const ApiRequestHeader& aRequest );

} // namespace kiapi::common

#endif // KICAD_API_CAPABILITIES_H
