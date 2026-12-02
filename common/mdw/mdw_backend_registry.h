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
 * @file mdw_backend_registry.h
 * @brief Discovery of out-of-process MDW backend executables via manifest files.
 *
 * A backend ships a manifest named <name>.kicad-mdw.json beside its executable, alone or in
 * its own folder. The registry scans the stock plugin tree and PCM-installed packages, parses
 * each manifest, and exposes the valid ones so the framework can launch the matching backend.
 * api/schemas/mdw_backend.v1.schema.json describes the format.
 */

#ifndef MDW_BACKEND_REGISTRY_H
#define MDW_BACKEND_REGISTRY_H

#include <kicommon.h>
#include <mdw/client/mdw_capabilities.h>
#include <mdw/client/mdw_client_types.h>

#include <wx/string.h>

#include <optional>
#include <set>
#include <vector>

/// True when aPath names one place whatever the current folder
KICOMMON_API bool MdwIsAbsolutePath( const wxString& aPath );


/**
 * The absolute path of aProgram, a manifest's command[0], for a manifest in aManifestDir with aKiCadDir the folder
 * KiCad runs from. A full path is used as written and a relative path is read from aManifestDir. A bare name is found
 * beside the manifest, then beside KiCad, then in an absolute PATH entry, and comes back beside the manifest, where it
 * will not run, when found nowhere. A drive or a root alone ("D:x", "\\x") is refused with aReason set. A leading
 * '~' is a literal name. Windows adds .exe to a name with no extension.
 */
KICOMMON_API wxString MdwResolveProgram( const wxString& aProgram, const wxString& aManifestDir,
                                         const wxString& aKiCadDir, wxString& aReason );


struct MDW_BACKEND_MANIFEST
{
    wxString                       backend_id;
    wxString                       display_name;
    std::set<MDW_CAPABILITY_GROUP> capability_hints;

    /// The program, resolved to an absolute path, then its arguments. The supervisor appends its own
    std::vector<wxString> command;

    /// Where the backend starts, the manifest's folder, so a script argument may be relative to it
    wxString working_dir;

    /// The sign-in form's ids and kinds, to lay out a dialog before any session. Its AuthChallenge decides the rest
    std::vector<MDW_AUTH_FIELD> auth_fields;

    /// The binding fields the backend needs. Empty means none, and unset means a manifest that does not say
    std::optional<std::vector<MDW_BINDING_FIELD>> binding_fields;

    /// The binding is the project's own repository, so there is no locator to type
    bool binds_project_repository = false;

    /// The backend answers FindBindingTargetsRequest, so a binding can be picked from a list
    bool binding_search = false;

    /// The locator query key that picks the binding target, which is no part of the source's identity
    wxString binding_target_param;

    /// The scheme the server a locator names is reached by, in place of the locator's own unless that is http or
    /// https. Empty reads it as written
    wxString server_scheme;

    /// The login name is kept with each project, not shared by every project on the server
    bool per_project_login = false;

    /// A project file's item id is its path under the bound folder
    bool items_are_relative_paths = false;
};


class KICOMMON_API MDW_BACKEND_REGISTRY
{
public:
    MDW_BACKEND_REGISTRY();

    /// Rescan the search directories, replacing the current manifest set.
    void Discover();

    /**
     * Rescan aDirs and the folders in them, replacing the current manifest set. On an id clash the earlier
     * directory wins, and within one directory the name that sorts first.
     */
    void Discover( const std::vector<wxString>& aDirs );

    const std::vector<MDW_BACKEND_MANIFEST>& Manifests() const { return m_manifests; }

    const MDW_BACKEND_MANIFEST* Find( const wxString& aBackendId ) const;

private:
    void scanDirectory( const wxString& aDir, bool aWithFolders );

    std::vector<MDW_BACKEND_MANIFEST> m_manifests;
};

#endif // MDW_BACKEND_REGISTRY_H
