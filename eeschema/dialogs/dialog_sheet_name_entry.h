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

#include <map>
#include <set>

#include <wx/string.h>

#include "dialog_sheet_name_entry_base.h"

class SCHEMATIC;

/**
 * Ask for a sheet name and the file that will back it, reporting problems while the user types.
 *
 * This can be used to create a new sheet or (later) rename an existing one.
 */
class DIALOG_SHEET_NAME_ENTRY : public DIALOG_SHEET_NAME_ENTRY_BASE
{
public:
    /**
     * @param aParent the parent window.
     * @param aTitle the dialog title
     * @param aSchematic is the schematic whose existing sheets the name and file are checked
     *                   against.  What it holds is copied when the dialog opens.
     * @param aProjectPath is the path that relative sheet file names are resolved against.
     * @param aInitialName the sheet name the dialog starts with.
     * @param aInitialFile the file name the dialog starts with, relative to the project.
     *                     Leave it empty to derive it from aInitialName.
     */
    DIALOG_SHEET_NAME_ENTRY( wxWindow* aParent, const wxString& aTitle, const SCHEMATIC& aSchematic,
                             const wxString& aProjectPath, const wxString& aInitialName,
                             const wxString& aInitialFile = wxEmptyString );

    /**
     * Return the accepted sheet name.
     */
    wxString GetSheetName() const;

    /**
     * Return the accepted file name, normalized and relative to the project path.
     */
    wxString GetSheetFileName() const;

protected:
    bool TransferDataFromWindow() override;

private:
    /**
     * The sheet names and file names already in use by a schematic.
     */
    class SHEET_NAME_INDEX
    {
    public:
        /**
         * The outcome of checking a proposed sheet name and file name against a schematic.
         */
        struct CHECK_RESULT
        {
            /// The file name in the form it should be saved.
            wxString filename;

            /// Reason the pair cannot be used. When set, the proposal must be rejected.
            wxString error;

            /// Message for a pair that can be used but is worth flagging.
            /// For example, a duplicate sheet name is not fatal.
            wxString warning;
        };

        /**
         * @param aSchematic is the schematic whose sheets are recorded.
         * @param aProjectPath is the path that relative sheet file names are resolved against.
         */
        SHEET_NAME_INDEX( const SCHEMATIC& aSchematic, const wxString& aProjectPath );

        /**
         * Check whether a sheet name and file name can be used for a new sheet.
         *
         * @param aSheetName is the proposed sheet name.
         * @param aFileName is the proposed file name, which may be relative to the project.
         */
        CHECK_RESULT Check( const wxString& aSheetName, const wxString& aFileName ) const;

    private:
        wxString                     m_projectPath;
        std::map<wxString, wxString> m_sheetNamesByFile; ///< Lower case absolute file name -> sheet name
        std::set<wxString>           m_sheetNames;       ///< Lower case sheet names
    };

    void onNameChanged( wxCommandEvent& aEvent );
    void onFileNameChanged( wxCommandEvent& aEvent );
    void onResetFileName( wxCommandEvent& aEvent );
    void updateState();

    SHEET_NAME_INDEX m_index;

    /// The file name as the last check normalized it.
    wxString m_normalizedFileName;

    /// Has the user manually set the file name?
    bool m_fileNameIsUserSet = false;
};
