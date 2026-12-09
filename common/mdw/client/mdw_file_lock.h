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

/**
 * @file mdw_file_lock.h
 * Edits of a small JSON file that several KiCad processes share.
 */

#ifndef MDW_FILE_LOCK_H
#define MDW_FILE_LOCK_H

#include <kicommon.h>

#include <functional>
#include <initializer_list>
#include <vector>

#include <nlohmann/json_fwd.hpp>
#include <wx/string.h>


/**
 * Run aLocked holding the lock beside aFile ("<aFile>.lock"), so a read, change and atomic write of aFile
 * cannot interleave with another process's. Another process holds it only for one rewrite, so this waits up to
 * five seconds and a filesystem that cannot answer is used as is.
 *
 * @return false when another process held the lock throughout, in which case aLocked did not run
 */
KICOMMON_API bool MdwWithFileLock( const wxString& aFile, const std::function<void()>& aLocked );

/// The "version" every MDW settings and state file is written with; a file without one is version 1
constexpr int MDW_FILE_VERSION = 1;

/// The members of aObject not named in aKnown, or null when there are none, for a rewrite to keep
KICOMMON_API nlohmann::json MdwUnknownKeys( const nlohmann::json& aObject, std::initializer_list<const char*> aKnown );

/**
 * Read the objects in the array aKey of aFile's top-level JSON object into aRows. A missing file holds no rows. A
 * store must not rewrite a file this refuses, or it would drop every entry it could not read.
 *
 * @return false when aFile exists but cannot be read or parsed, or holds a row that is no object
 */
KICOMMON_API bool MdwReadJsonRows( const wxString& aFile, const char* aKey, std::vector<nlohmann::json>& aRows );

/// Read aFile's top-level JSON object into aRoot, null when the file is missing. False when it exists, or cannot
/// be shown missing, but cannot be read or holds no object
KICOMMON_API bool MdwReadJsonObject( const wxString& aFile, nlohmann::json& aRoot );

#endif // MDW_FILE_LOCK_H
