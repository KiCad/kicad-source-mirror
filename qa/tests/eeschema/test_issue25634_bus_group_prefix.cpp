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

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <schematic_utils/schematic_file_util.h>

#include <erc/erc.h>
#include <sch_marker.h>
#include <sch_screen.h>
#include <sch_sheet_path.h>
#include <schematic.h>
#include <settings/settings_manager.h>
#include <locale_io.h>


BOOST_AUTO_TEST_CASE( Issue25634BusGroupPrefixAcrossSheetPin )
{
    LOCALE_IO                  dummy;
    SETTINGS_MANAGER           settingsManager;
    std::unique_ptr<SCHEMATIC> schematic;

    KI_TEST::LoadSchematic( settingsManager, "issue25634/issue25634", schematic );

    ERC_TESTER( schematic.get() ).RunTests( nullptr, nullptr, nullptr, nullptr, nullptr );

    int conflicts = 0;

    for( const SCH_SHEET_PATH& path : schematic->BuildSheetListSortedByPageNumbers() )
    {
        for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_MARKER_T ) )
        {
            if( static_cast<SCH_MARKER*>( item )->GetRCItem()->GetErrorCode() == ERCE_BUS_TO_BUS_CONFLICT )
                conflicts++;
        }
    }

    BOOST_CHECK_EQUAL( conflicts, 0 );
}
