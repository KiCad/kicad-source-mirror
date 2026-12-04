/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2023 Mike Williams <mike@mikebwilliams.com>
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

#ifndef COMMAND_EXPORT_BOM_H
#define COMMAND_EXPORT_BOM_H

#include "command_pcb_export_base.h"

namespace CLI
{
// Options for selecting presets of the export, e.g. GroupedByValue and CSV
#define ARG_PRESET "--preset"
#define ARG_PRESET_DESC _HKI( "Use a named BOM preset setting from this editor, e.g. \"Grouped By Value\"." )

#define ARG_FMT_PRESET "--format-preset"
#define ARG_FMT_PRESET_DESC _HKI( "Use a named BOM format preset setting from this editor, e.g. CSV." )

// Options for setting the format of the export, e.g. CSV
#define ARG_FIELD_DELIMITER "--field-delimiter"
#define ARG_FIELD_DELIMITER_DESC _HKI( "Separator between output fields/columns." )

#define ARG_STRING_DELIMITER "--string-delimiter"
#define ARG_STRING_DELIMITER_DESC _HKI( "Character to surround fields with." )

#define ARG_REF_DELIMITER "--ref-delimiter"
#define ARG_REF_DELIMITER_DESC _HKI( "Character to place between individual references." )

#define ARG_REF_RANGE_DELIMITER "--ref-range-delimiter"
#define ARG_REF_RANGE_DELIMITER_DESC _HKI( "Character to place in ranges of references. Leave blank for no ranges." )

#define ARG_KEEP_TABS "--keep-tabs"
#define ARG_KEEP_TABS_DESC _HKI( "Keep tab characters from input fields. Stripped by default." )

#define ARG_KEEP_LINE_BREAKS "--keep-line-breaks"
#define ARG_KEEP_LINE_BREAKS_DESC _HKI( "Keep line break characters from input fields. Stripped by default." )

#define ARG_INCLUDE_BYTE_ORDER_MARK "--include-byte-order-mark"
#define ARG_INCLUDE_BYTE_ORDER_MARK_DESC _HKI( "Include a UTF-8 byte order mark at the start of the exported file." )

//Options for controlling the fields and the grouping
#define ARG_FIELDS "--fields"
#define ARG_FIELDS_DESC                                                                                                \
    _HKI( "An ordered list of fields to export. Generated fields such as "                                             \
          "QUANTITY, ITEM_NUMBER, DNP, EXCLUDE_FROM_BOM, EXCLUDE_FROM_BOARD, "                                         \
          "and EXCLUDE_FROM_SIM can be specified with or without ${} delimiters." )

#define ARG_LABELS "--labels"
#define ARG_LABELS_DESC _HKI( "An ordered list of labels to apply the exported fields." )

#define ARG_GROUP_BY "--group-by"
#define ARG_GROUP_BY_DESC _HKI( "Fields to group references by when field values match." )

#define ARG_SORT_FIELD "--sort-field"
#define ARG_SORT_FIELD_DESC _HKI( "Field name to sort by." )

#define ARG_SORT_ASC "--sort-asc"
#define ARG_SORT_ASC_DESC _HKI( "Sort ascending (true) or descending (false)." )

#define ARG_FILTER "--filter"
#define ARG_FILTER_DESC _HKI( "Filter string to remove output lines." )

#define ARG_FILTER_SCOPE "--filter-scope"
#define ARG_FILTER_SCOPE_DESC _HKI( "Fields to search when filtering: reference, visible, or all." )

#define ARG_EXCLUDE_DNP "--exclude-dnp"
#define ARG_EXCLUDE_DNP_DESC _HKI( "Exclude components marked Do-Not-Populate." )

#define DEPRECATED_ARG_INCLUDE_EXCLUDED_FROM_BOM "--include-excluded-from-bom"
#define DEPRECATED_ARG_INCLUDE_EXCLUDED_FROM_BOM_DESC _HKI( "Deprecated.  Has no effect." )
#define DEPRECATED_ARG_INCLUDE_EXCLUDED_FROM_BOM_WARNING "--include-excluded-from-bom has been deprecated as of " \
                                                         "KiCad 10.0.0.  It will have no effect."

class EXPORT_BOM_COMMAND : public COMMAND
{
public:
    EXPORT_BOM_COMMAND( KIWAY::FACE_T aFaceId );

protected:
    // Lets us track which editor, e.g. sch or pcb, we are exporting the BOM from
    KIWAY::FACE_T m_faceId;
    int doPerform( KIWAY& aKiway ) override;

private:
    std::vector<wxString> convertStringList( const wxString& aList );
};
} // namespace CLI

#endif
