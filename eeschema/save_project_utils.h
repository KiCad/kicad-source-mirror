#ifndef SAVE_PROJECT_UTILS_H
#define SAVE_PROJECT_UTILS_H

#include <map>
#include <string>
#include <unordered_map>
#include <core/utf8.h>
#include <wx/arrstr.h>
#include <wx/filename.h>

class SCHEMATIC;
class SCH_SCREEN;
class SCH_SCREENS;

/// SCH_IO_KICAD_SEXPR properties to write with each parent screen
using SAVE_COPY_SHEET_FILES = std::unordered_map<SCH_SCREEN*, std::map<std::string, UTF8>>;

/**
 * @param aCopySheetFiles receives, for a copy, the sheet file reference each written parent needs.
 *                        Only \a aFilenameMap knows where the copy puts each screen, so the live
 *                        references would point back at the source files.
 */
bool PrepareSaveAsFiles( SCHEMATIC& aSchematic, SCH_SCREENS& aScreens,
                         const wxFileName& aOldRoot, const wxFileName& aNewRoot,
                         bool aSaveCopy, bool aCopySubsheets, bool aIncludeExternSheets,
                         std::unordered_map<SCH_SCREEN*, wxString>& aFilenameMap,
                         wxString& aErrorMsg, SAVE_COPY_SHEET_FILES* aCopySheetFiles = nullptr );

/**
 * List the existing files that copying subsheets in a Save As would replace with another sheet.
 *
 * A subsheet saved back onto its own file is not listed.
 */
wxArrayString GetSaveAsOverwrittenFiles( SCHEMATIC& aSchematic, SCH_SCREENS& aScreens,
                                         const wxFileName& aOldRoot, const wxFileName& aNewRoot,
                                         bool aCopySubsheets, bool aIncludeExternSheets );

#endif
