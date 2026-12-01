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

#ifndef EMBEDDED_MODEL_EXTRACTOR_H
#define EMBEDDED_MODEL_EXTRACTOR_H

#include <embedded_files.h>

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

class BOARD;
class BOARD_COMMIT;
class FOOTPRINT;
class PROGRESS_REPORTER;
class PROJECT;
class FP_3DMODEL;

/**
 * Write a board's embedded 3D models to a folder and link its footprints to the written files.
 *
 * A model is looked up the way the 3D viewer resolves it, in the board's store first and then in the footprint's
 * own.  A VRML model is written together with the embedded STEP and IGES files of the same stem, which the STEP
 * exporter substitutes for it, and never next to an unrelated file the exporter would pick instead.
 */
class EMBEDDED_MODEL_EXTRACTOR
{
public:
    using FILE_PTR = std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>;

    /// What footprints still link in the embedded stores.
    struct LINKS
    {
        std::set<wxString> names;     ///< Linked file names, expanded
        std::set<wxString> vrmlStems; ///< Stems whose substitutes a linked VRML model keeps

        bool Needs( const wxString& aName ) const;
    };

    explicit EMBEDDED_MODEL_EXTRACTOR( BOARD* aBoard );

    /**
     * Add the embedded files the models and fields of @a aFootprint link to @a aLinks.
     *
     * @param aSkip leaves out the models it accepts.
     */
    static void CollectLinks( const FOOTPRINT& aFootprint, const PROJECT* aProject, LINKS& aLinks,
                              const std::function<bool( const FP_3DMODEL& )>& aSkip = nullptr );

    /**
     * @return true when a footprint of @a aBoard links an embedded 3D model, without planning the extraction.
     */
    static bool HasEmbeddedModels( const BOARD& aBoard );

    /**
     * @return the number of files to write, counting a model once together with the companions it is written with.
     */
    size_t FileSetCount() const { return m_families.size(); }

    /**
     * @return the number of footprint model links to embedded files.
     */
    size_t ModelCount() const { return m_modelFamily.size(); }

    /**
     * Write the models into @a aDir, link the footprints to the files and drop the payloads nothing links anymore.
     *
     * Every changed footprint is staged in @a aCommit before it changes.  Payloads removed from the board's own store
     * are listed by RemovedBoardFiles(), because no footprint image can restore them.
     *
     * @param aDir is an existing, writable folder.
     * @param aMakeLink turns the full path of a written file into the text the footprint links to.
     * @param aCommit receives the modified footprints; the caller pushes it.
     * @param aProgress is optional.  Cancelling it stops before the next model, and what was written stays linked.
     */
    void Extract( const wxString& aDir, const std::function<wxString( const wxString& )>& aMakeLink,
                  BOARD_COMMIT& aCommit, PROGRESS_REPORTER* aProgress = nullptr );

    /**
     * @return the number of footprint model links Extract() pointed at written files.
     */
    int ExtractedCount() const { return m_extractedCount; }

    /**
     * @return the names of the models left embedded because they could not be written.
     */
    const std::set<wxString>& FailedNames() const { return m_failedNames; }

    const std::vector<FILE_PTR>& RemovedBoardFiles() const { return m_removedBoardFiles; }

private:
    struct MEMBER
    {
        EMBEDDED_FILES* store;
        wxString        name;
        FILE_PTR        file;
    };

    /// A linked model and its companions, which share one stem on disk.  The linked model comes first.
    struct FAMILY
    {
        std::vector<MEMBER> members;
        wxString            owner; ///< Names and hashes of the members, equal for copies in other stores
        wxString            link;
        bool                written = false;
    };

    void plan();

    std::vector<MEMBER> familyMembers( FOOTPRINT* aFootprint, const wxString& aLink, const wxString& aName ) const;

    /// @return the file name the family's linked model went under, empty on failure.
    wxString writeFamily( const FAMILY& aFamily, const wxString& aDir,
                          std::map<wxString, std::string>& aClaimed ) const;

    /**
     * @return true when @a aFamily can go under @a aStem in @a aDir and every STEP export still reads the solid it
     *         read before.  @a aReuse tells, per member, whether its file is already there.
     */
    bool placeable( const FAMILY& aFamily, const wxString& aStem, const wxString& aDir,
                    const std::map<wxString, std::string>& aClaimed, std::vector<bool>& aReuse ) const;

    /**
     * @return true when a new file named @a aTarget could change what another model link resolves to, or what
     *         opening the board migrates a VRML link of another family to.
     */
    bool shadowsOtherModel( const FAMILY& aFamily, const wxString& aTarget ) const;

    void relinkAndPrune( BOARD_COMMIT& aCommit );

    BOARD*                                 m_board;
    std::vector<FAMILY>                    m_families;
    std::map<const FP_3DMODEL*, size_t>    m_modelFamily;
    std::set<wxString>                     m_externalNames; ///< Lower-case names of links to files on disk
    std::map<wxString, std::set<wxString>> m_vrmlStems;     ///< VRML match stem -> owners linking it, empty for files
    int                                    m_extractedCount;
    std::set<wxString>                     m_failedNames;
    std::vector<FILE_PTR>                  m_removedBoardFiles;
};

#endif // EMBEDDED_MODEL_EXTRACTOR_H
