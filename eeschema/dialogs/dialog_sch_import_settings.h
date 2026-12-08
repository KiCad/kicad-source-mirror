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

#include <widgets/wx_filepickerctrl.h>
#include "dialog_sch_import_settings_base.h"


class DIALOG_SCH_IMPORT_SETTINGS : public DIALOG_SCH_IMPORT_SETTINGS_BASE
{
public:
    DIALOG_SCH_IMPORT_SETTINGS( wxWindow* aParent );

    bool TransferDataToWindow() override;
    bool TransferDataFromWindow() override;

    wxString GetFilePath() { return m_filePickerCtrl->GetPath(); }

protected:
    void OnSelectAll( wxCommandEvent& event ) override;
    void OnCheckboxClicked( wxCommandEvent& event ) override;

    bool anyOptionSelected() const;

    /**
     * Label the toggle for what it will actually do to the current selection.
     */
    void updateSelectAllButton();

private:
    /**
     * Every import selection checkbox, so that the enable, select-all and deselect-all paths
     * cannot drift apart as options are added.
     */
    std::vector<wxCheckBox*> m_options;
};

