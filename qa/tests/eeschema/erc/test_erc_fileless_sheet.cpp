/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation, either version 3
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

#include <advanced_config.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <schematic_utils/schematic_file_util.h>

#include <erc/erc.h>
#include <erc/erc_settings.h>
#include <locale_io.h>
#include <sch_marker.h>
#include <sch_screen.h>
#include <schematic.h>
#include <scoped_set_reset.h>
#include <settings/settings_manager.h>


namespace
{

struct FILELESS_SHEET_ERC_FIXTURE
{
    SETTINGS_MANAGER           m_settingsManager;
    std::unique_ptr<SCHEMATIC> m_schematic;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( ErcFilelessSheet, FILELESS_SHEET_ERC_FIXTURE )


BOOST_AUTO_TEST_CASE( FilelessSheetKeepsDanglingPinAndSkipsMismatch )
{
    LOCALE_IO dummy;
    auto&     enabled = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() ).m_ConnectivityEngine;
    SCOPED_SET_RESET restore( enabled, enabled );

    for( bool useEngine : { false, true } )
    {
        BOOST_TEST_CONTEXT( "engine=" << useEngine )
        {
            enabled = useEngine;
            KI_TEST::LoadSchematic( m_settingsManager, "fileless_sheet/fileless_sheet", m_schematic );

            ERC_TESTER tester( m_schematic.get() );
            tester.RunTests( nullptr, nullptr, nullptr, &m_settingsManager.Prj(), nullptr );

            int mismatch = 0;
            int dangling = 0;

            SCH_SCREENS screens( m_schematic->Root() );

            for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
            {
                for( SCH_ITEM* item : screen->Items().OfType( SCH_MARKER_T ) )
                {
                    SCH_MARKER* marker = static_cast<SCH_MARKER*>( item );

                    if( marker->GetRCItem()->GetErrorCode() == ERCE_HIERACHICAL_LABEL )
                        mismatch++;
                    else if( marker->GetRCItem()->GetErrorCode() == ERCE_PIN_NOT_CONNECTED )
                        dangling++;
                }
            }

            BOOST_CHECK_EQUAL( mismatch, 0 );
            BOOST_CHECK_EQUAL( dangling, 1 );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
