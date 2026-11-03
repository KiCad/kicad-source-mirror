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

#include "mdw_git_copy_writes.h"

#include <mdw_runtime/mdw_backend_server.h>
#include <mdw_runtime/mdw_file_io.h>
#include <mdw_runtime/mdw_paths.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace ws = kiapi::workspace;


namespace
{

/// Remove aPath only when it is an empty folder
void removeEmptyFolder( const fs::path& aPath )
{
#ifdef _WIN32
    _wrmdir( aPath.c_str() );
#else
    ::rmdir( aPath.c_str() );
#endif
}

} // namespace


ws::WorkspaceError MDW_GIT_COPY_WRITES::Apply()
{
    for( const auto& [file, text] : m_writes )
    {
        const fs::path  path = m_root / MdwFsPath( file );
        std::error_code ec;

        auto unchanged = [&]()
        {
            return !MdwLinkFreePath( m_root, file, true ).empty() && MDW_FileHolds( path, m_read[file] );
        };

        // Checked again just before the write, since a link made after planning would still be followed
        if( MdwLinkFreePath( m_root, file, true ).empty() )
            return MdwFail( ws::WE_VERSION_CONFLICT, file + " lies behind a link in the copy" );

        for( fs::path folder = path.parent_path();
             folder != m_root && folder.has_relative_path() && !fs::exists( folder, ec );
             folder = folder.parent_path() )
        {
            m_madeFolders.insert( folder );
        }

        if( text )
        {
            fs::create_directories( path.parent_path(), ec );

            if( !ec )
                ec = MDW_ReplaceFileIf( path, *text, unchanged );
        }
        else if( !unchanged() )
        {
            ec = std::make_error_code( std::errc::operation_canceled );
        }
        else
        {
            fs::remove( path, ec );
        }

        if( ec == std::errc::operation_canceled )
            return MdwFail( ws::WE_VERSION_CONFLICT, file + " was saved during the update" );

        if( ec )
            return MdwFail( ws::WE_INTERNAL, "Cannot write " + file + ": " + ec.message() );

        m_written.push_back( file );
    }

    return MdwOk();
}


std::string MDW_GIT_COPY_WRITES::Undo()
{
    std::string lost;

    for( auto it = m_written.rbegin(); it != m_written.rend(); ++it )
    {
        const fs::path                    path = m_root / MdwFsPath( *it );
        const std::optional<std::string>& original = m_read[*it];
        std::error_code                   ec;

        // A file saved since this update wrote it is someone's newer work, so it stays
        bool restored = !MdwLinkFreePath( m_root, *it, true ).empty() && MDW_FileHolds( path, m_writes.at( *it ) );

        if( restored && original )
        {
            fs::create_directories( path.parent_path(), ec );
            restored = !ec && !MDW_ReplaceFile( path, *original );
        }
        else if( restored )
        {
            restored = fs::remove( path, ec ) || !ec;
        }

        if( !restored )
            lost += ( lost.empty() ? "" : ", " ) + *it;
    }

    // Deepest first, as a set orders a folder before those inside it
    for( auto it = m_madeFolders.rbegin(); it != m_madeFolders.rend(); ++it )
        removeEmptyFolder( *it );

    return lost;
}
