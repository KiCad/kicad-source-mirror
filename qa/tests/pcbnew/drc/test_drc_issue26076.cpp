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
 * or you may search the http://www.gnu.org website for the full text.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <footprint.h>
#include <properties/property_mgr.h>
#include <settings/settings_manager.h>


// https://gitlab.com/kicad/code/kicad/-/issues/26076
//
// A.Value on a pad must resolve to the parent footprint value without the properties panel
BOOST_AUTO_TEST_CASE( DRCRuleFootprintValueResolves )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue26076/issue26076", board );

    BOARD_DESIGN_SETTINGS& bds = board->GetDesignSettings();

    wxString condition = wxS( "A.Type == 'Pad' && A.Value == '2.0k'" );

    BOOST_CHECK_EQUAL( bds.m_DRCEngine->GetItemsMatchingCondition( condition, ASSERTION_CONSTRAINT ).size(),
                       4U );

    condition = wxS( "A.Type == 'Pad' && A.Datasheet == '*vishay*'" );

    BOOST_CHECK_EQUAL( bds.m_DRCEngine->GetItemsMatchingCondition( condition, ASSERTION_CONSTRAINT ).size(),
                       4U );

    BOOST_CHECK( PROPERTY_MANAGER::Instance().GetProperty( TYPE_HASH( FOOTPRINT ), wxS( "Value" ) ) );
}
