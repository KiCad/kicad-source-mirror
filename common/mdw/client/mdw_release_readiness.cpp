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

#include <mdw/client/mdw_release_readiness.h>

#include <wx/intl.h>


MDW_RELEASE_READINESS MdwReleaseReadiness( bool aDirtyEditors, const MDW_PROJECT_STATE& aState,
                                           const MDW_BASELINE_VERDICT& aVerdict, MDW_CHECKIN_MODEL aModel )
{
    const bool workingCopy = aModel == MDW_CHECKIN_MODEL::WORKING_COPY;

    // Saving first, since a save is itself a change the later steps must carry
    if( aDirtyEditors )
    {
        return { MDW_RELEASE_STEP::SAVE, MDW_RELEASE_ACTION::SAVE_ALL,
                 workingCopy ? _( "The design has unsaved changes, so it is not committed yet. Save it, then commit "
                                  "and push it." )
                             : _( "The design has unsaved changes, so it is not checked in yet. Save it, then check it "
                                  "in." ) };
    }

    // No step here clears another user's checkout, so it comes before them all
    if( aVerdict.hold == MDW_BASELINE_HOLD::LOCKED )
    {
        return { MDW_RELEASE_STEP::LOCKED, MDW_RELEASE_ACTION::NONE,
                 wxString::Format( _( "Locked by %s." ), aVerdict.holder ) };
    }

    // The source orders its own holds, and one it reports may make a commit made here unshareable
    if( aVerdict.hold == MDW_BASELINE_HOLD::BACKEND )
        return { MDW_RELEASE_STEP::BACKEND, MDW_RELEASE_ACTION::NONE, aVerdict.hold_message };

    // Without a base the files on disk are not a revision the source holds
    if( aState.base_revision_id.IsEmpty() )
    {
        return { MDW_RELEASE_STEP::COMMIT, MDW_RELEASE_ACTION::COMMIT,
                 workingCopy ? _( "The design is not committed yet. Commit and push it before releasing." )
                             : _( "The design is not checked in yet. Check it in before releasing." ) };
    }

    if( aVerdict.hold == MDW_BASELINE_HOLD::UNCOMMITTED || aState.locally_modified )
    {
        return { MDW_RELEASE_STEP::COMMIT, MDW_RELEASE_ACTION::COMMIT,
                 workingCopy ? _( "The design has changes that are not committed yet. Commit and push them "
                                  "before releasing." )
                             : _( "The design has changes that are not checked in yet. Check them in before "
                                  "releasing." ) };
    }

    return { MDW_RELEASE_STEP::READY, MDW_RELEASE_ACTION::RELEASE, _( "The design is ready to release." ) };
}
