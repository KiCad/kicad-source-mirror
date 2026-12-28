/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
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

#ifndef KICAD_GIT_COMPAT_H_
#define KICAD_GIT_COMPAT_H_

#include <git2.h>

#include <string>

// GIT_BUF_INIT was added in libgit2 1.4
#ifndef GIT_BUF_INIT
#define GIT_BUF_INIT { NULL, 0, 0 }
#endif

#if LIBGIT2_VER_MAJOR > 1 || ( LIBGIT2_VER_MAJOR == 1 && LIBGIT2_VER_MINOR >= 8 )
#include <git2/sys/errors.h>
#endif

// GIT_OPT_GET_HOMEDIR and GIT_OPT_SET_HOMEDIR were added in libgit2 1.6
#define KIGIT_HAS_HOMEDIR_OPT ( LIBGIT2_VER_MAJOR > 1 || ( LIBGIT2_VER_MAJOR == 1 && LIBGIT2_VER_MINOR >= 6 ) )

// libgit2 1.8 added GIT_CONFIG_LEVEL_WORKTREE and started reading config.worktree
#define KIGIT_HAS_WORKTREE_CONFIG ( LIBGIT2_VER_MAJOR > 1 || ( LIBGIT2_VER_MAJOR == 1 && LIBGIT2_VER_MINOR >= 8 ) )

// libgit2 1.9 wraps the entries a config backend returns in git_config_backend_entry
#define KIGIT_HAS_CONFIG_BACKEND_ENTRY ( LIBGIT2_VER_MAJOR > 1 || ( LIBGIT2_VER_MAJOR == 1 && LIBGIT2_VER_MINOR >= 9 ) )

// libgit2 2.0 lets a checkout progress callback stop the checkout by returning non-zero
#if LIBGIT2_VER_MAJOR >= 2
#define KIGIT_CHECKOUT_PROGRESS_RESULT int
#define KIGIT_CHECKOUT_PROGRESS_CONTINUE 0
#else
#define KIGIT_CHECKOUT_PROGRESS_RESULT void
#define KIGIT_CHECKOUT_PROGRESS_CONTINUE
#endif


/// Config levels above the repository, highest priority first. libgit2 2.0 dropped ProgramData
inline constexpr git_config_level_t KIGIT_GLOBAL_CONFIG_LEVELS[] = {
    GIT_CONFIG_LEVEL_GLOBAL,
    GIT_CONFIG_LEVEL_XDG,
    GIT_CONFIG_LEVEL_SYSTEM,
#if LIBGIT2_VER_MAJOR < 2
    GIT_CONFIG_LEVEL_PROGRAMDATA,
#endif
};


inline int KIGIT_OdbBackendOnePack( git_odb_backend** aBackend, const char* aPackIndex )
{
#if LIBGIT2_VER_MAJOR >= 2
    return git_odb_backend_one_pack( aBackend, aPackIndex, nullptr );
#else
    return git_odb_backend_one_pack( aBackend, aPackIndex );
#endif
}


/// Stop a status or diff from rewriting the index, which libgit2 2.0 does by default
template <typename OPTIONS>
void KIGIT_KeepIndexUntouched( [[maybe_unused]] OPTIONS& aOptions )
{
#if LIBGIT2_VER_MAJOR >= 2
    aOptions.update_index = GIT_INDEX_UPDATE_NONE;
#endif
}


/// Read a whole or shortened object id, of the kind aRepo uses
inline int KIGIT_ParseOid( git_oid* aOid, git_repository* aRepo, const std::string& aText )
{
#if LIBGIT2_VER_MAJOR >= 2
    return git_oid_from_prefix( aOid, aText.c_str(), aText.size(), git_repository_oid_type( aRepo ) );
#else
    return git_oid_fromstrn( aOid, aText.c_str(), aText.size() );
#endif
}


/// Open an index for aRepo, in memory when aPath is null
inline int KIGIT_OpenIndex( git_index** aIndex, git_repository* aRepo, const char* aPath )
{
#if LIBGIT2_VER_MAJOR >= 2
    git_index_options options = GIT_INDEX_OPTIONS_INIT;
    options.oid_type = git_repository_oid_type( aRepo );

    return aPath ? git_index_open_ext( aIndex, aPath, &options ) : git_index_new_ext( aIndex, &options );
#else
    return aPath ? git_index_open( aIndex, aPath ) : git_index_new( aIndex );
#endif
}

#endif // KICAD_GIT_COMPAT_H_