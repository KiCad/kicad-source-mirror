/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef MDW_GIT_COPY_WRITES_H
#define MDW_GIT_COPY_WRITES_H

#include <api/workspace/workspace_types.pb.h>

#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>


/// Repository path to its bytes, or nullopt for a file that is absent
using MDW_GIT_FILE_BYTES = std::map<std::string, std::optional<std::string>>;


/**
 * Writes the files a library update merged into a copy. A file is replaced only while it still holds the bytes the
 * merge read, so a symbol or footprint saved in between is kept and the update stops.
 */
class MDW_GIT_COPY_WRITES
{
public:
    /// aWrites holds each file's new bytes, or nullopt to remove it. A file missing from aRead was absent
    MDW_GIT_COPY_WRITES( std::filesystem::path aRoot, MDW_GIT_FILE_BYTES aWrites, MDW_GIT_FILE_BYTES aRead ) :
            m_root( std::move( aRoot ) ),
            m_writes( std::move( aWrites ) ),
            m_read( std::move( aRead ) )
    {
    }

    /// Make every write, stopping at the first that fails or meets a file changed since the read
    kiapi::workspace::WorkspaceError Apply();

    /// Put back each file Apply wrote that still holds what it wrote, answering those that could not be
    std::string Undo();

private:
    std::filesystem::path           m_root;
    MDW_GIT_FILE_BYTES              m_writes;
    MDW_GIT_FILE_BYTES              m_read;
    std::vector<std::string>        m_written;
    std::set<std::filesystem::path> m_madeFolders;
};

#endif // MDW_GIT_COPY_WRITES_H
