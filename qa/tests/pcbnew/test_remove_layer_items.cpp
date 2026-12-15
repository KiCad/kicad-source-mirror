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

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <kiid.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <settings/settings_manager.h>


BOOST_AUTO_TEST_SUITE( RemoveLayerItems )


BOOST_AUTO_TEST_CASE( RemovingMaskLayerClosesCopperOpenings )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "api_kitchen_sink", board );
    BOOST_REQUIRE( board );

    const std::vector<KIID> exposedItems = { KIID( "f0d13343-ad3f-4a47-aba7-e70711c71e3f" ),
                                             KIID( "a5054360-9a44-42b3-8994-84b572b6d18c" ),
                                             KIID( "0c07eb2c-c5db-4f8e-8275-48f152e9e126" ) };

    for( const KIID& id : exposedItems )
    {
        BOARD_ITEM* item = board->ResolveItem( id, true );

        BOOST_REQUIRE( item );
        BOOST_REQUIRE( item->GetLayerSet() == LSET( { F_Cu, F_Mask } ) );
    }

    board->RemoveAllItemsOnLayer( F_Mask );

    for( const KIID& id : exposedItems )
    {
        BOARD_ITEM* item = board->ResolveItem( id, true );

        BOOST_REQUIRE( item );
        BOOST_TEST_INFO( "item " << id.AsStdString() );
        BOOST_CHECK( item->GetLayerSet() == LSET( { F_Cu } ) );
    }
}


BOOST_AUTO_TEST_SUITE_END()
