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
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <unordered_map>
#include <vector>
#include <wx/string.h>

class FILENAME_RESOLVER;


/**
 * Shared helpers for matching obsolete `.wrl`/`.wrz` 3D model references against
 * current STEP-family replacements.  Used both by the interactive migration
 * dialog (which rewrites board-state references) and by the 3D cache (which
 * substitutes on-the-fly in CLI/scripting contexts).  Keeping the matcher in
 * one place guarantees both code paths agree on "same name".
 */
namespace MODEL_SUBSTITUTION
{

/**
 * Set of paths that recognises another spelling of a path it already holds.  Case is folded
 * only to find earlier spellings; the filesystem decides whether one is the same file.
 */
class SEEN_PATHS
{
public:
    /// Record @p aPath, returning false if it names a path recorded before.
    bool Insert( const wxString& aPath );

    void Clear() { m_byFolded.clear(); }

private:
    std::unordered_map<wxString, std::vector<wxString>> m_byFolded;
};

/// True iff @p aFilename ends in `.wrl` or `.wrz` (case-insensitive).
bool IsWrlExtension( const wxString& aFilename );

/// True iff @p aFilename has an extension the STEP_CATALOG indexes (case-insensitive).
bool IsStepFamilyExtension( const wxString& aFilename );

/// The key STEP_CATALOG matches a WRL reference and its STEP-family replacements by.
wxString MatchStem( const wxString& aFileName );


/**
 * An index of STEP-family model files keyed by normalised filename stem.  The
 * catalog is built by walking the 3D search paths once and is then consulted
 * many times to resolve missing WRL references without re-walking the
 * filesystem per lookup.
 */
class STEP_CATALOG
{
public:
    /**
     * Walk the resolver's search paths, the project's `3dshapes/` subdirectory,
     * and the user's `COMMON_SETTINGS::m_Extra3DSearchDirs` collecting every
     * STEP-family file (`.step`, `.stp`, `.stpz`, `.step.gz`, `.stp.gz`,
     * `.iges`, `.igs`) indexed by normalised stem.  Safe to call multiple
     * times; each call rebuilds the index.
     *
     * @param aProjectPath is the project directory used to locate a local
     *                     `3dshapes/` tree; may be empty.
     * @param aResolver provides the list of standard search paths.  May be
     *                  null, in which case only the project path and common
     *                  settings extra directories are scanned.
     */
    void Build( const wxString& aProjectPath, const FILENAME_RESOLVER* aResolver );

    /**
     * Look up the best STEP-family replacement for a missing WRL reference.
     * When multiple catalog entries share the same stem, prefer one whose
     * parent-directory basename matches the parent directory of
     * @p aMissingWrl (e.g. both sit in `Resistor_SMD.3dshapes`).
     *
     * @param aMissingWrl is the original (unresolved) `.wrl` / `.wrz`
     *                    filename, possibly with `${VAR}` aliases intact.
     * @return absolute path of the best match, or empty if none found or the
     *         input is not a WRL reference.
     */
    wxString FindMatchFor( const wxString& aMissingWrl ) const;

    /**
     * Like FindMatchFor(), but only returns a match that needs no tie-break, which is the only
     * file with that stem or the only one whose parent-directory basename matches that of
     * @p aMissingWrl.  Used where a match is applied without asking the user.
     *
     * @return absolute path of the unambiguous match, or empty if there is none.
     */
    wxString FindUniqueMatchFor( const wxString& aMissingWrl ) const;

    bool Empty() const { return m_byStem.empty(); }

private:
    /// Catalog entries sharing the normalised stem of @p aMissingWrl, or nullptr if none.
    const std::vector<wxString>* candidatesFor( const wxString& aMissingWrl ) const;

    /// Normalised stem → list of absolute STEP-family paths sharing that stem.
    std::unordered_map<wxString, std::vector<wxString>> m_byStem;
};

}  // namespace MODEL_SUBSTITUTION
