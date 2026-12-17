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


#include <qa_utils/wx_utils/unit_test_utils.h>

#include <layer_ids.h>
#include <sch_view.h>


BOOST_AUTO_TEST_SUITE( SchViewLayerOrder )


// Clipboard renders draw through a plain VIEW and must stack wires above images like the canvas
BOOST_AUTO_TEST_CASE( WiresDrawOverImages )
{
    KIGFX::SCH_VIEW schView( nullptr );
    BOOST_CHECK_LT( schView.GetLayerOrder( LAYER_WIRE ), schView.GetLayerOrder( LAYER_DRAW_BITMAPS ) );

    KIGFX::VIEW view;
    ApplySchLayerOrder( view );
    BOOST_CHECK_LT( view.GetLayerOrder( LAYER_WIRE ), view.GetLayerOrder( LAYER_DRAW_BITMAPS ) );
}


BOOST_AUTO_TEST_SUITE_END()
