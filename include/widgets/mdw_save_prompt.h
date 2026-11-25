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

#ifndef MDW_SAVE_PROMPT_H
#define MDW_SAVE_PROMPT_H

#include <wx/string.h>

#include <vector>

class PROJECT;
class WX_INFOBAR;
class wxWindow;

/**
 * Before an explicit save of aLocalPath, a file in aProject, ask whether to go ahead when its workspace
 * item blocks writes or another user holds it. Waits at most three seconds for the workspace and then
 * saves; when the item was found but its release state was not read, aInfoBar says the save went
 * unchecked. Returns true to save.
 */
bool MdwConfirmSave( wxWindow* aParent, WX_INFOBAR* aInfoBar, const PROJECT& aProject, const wxString& aLocalPath );

/**
 * MdwConfirmSave for every file of one save. The checks share the three second wait, aInfoBar says once that
 * some went unchecked, and the prompts come in the order of aLocalPaths. Returns false at the first refusal.
 */
bool MdwConfirmSaves( wxWindow* aParent, WX_INFOBAR* aInfoBar, const PROJECT& aProject,
                      const std::vector<wxString>& aLocalPaths );

#endif // MDW_SAVE_PROMPT_H
