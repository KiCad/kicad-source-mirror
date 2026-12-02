/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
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
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <settings/settings_manager.h>
#include <board.h>
#include <board_design_settings.h>
#include <gal/color4d.h>
#include <netclass.h>
#include <project/net_settings.h>


struct NET_SETTINGS_COUNTER : public BOARD_LISTENER
{
    void OnBoardNetSettingsChanged( BOARD& aBoard ) override { m_count++; }

    int m_count = 0;
};


struct NET_SETTINGS_LISTENER_FIXTURE
{
    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};


BOOST_FIXTURE_TEST_SUITE( BoardNetSettingsListener, NET_SETTINGS_LISTENER_FIXTURE )

// Listeners rebuild every net on notify, so the Board Setup open-time net rebuild must stay quiet
// while an in-place recolour that leaves every net's netclasses alone must still reach them
BOOST_AUTO_TEST_CASE( NotifiesOnlyOnChange )
{
    KI_TEST::LoadBoard( m_settingsManager, "complex_hierarchy", m_board );

    NET_SETTINGS_COUNTER counter;
    m_board->AddListener( &counter );

    m_board->BuildListOfNets();
    BOOST_CHECK_EQUAL( counter.m_count, 0 );

    std::shared_ptr<NETCLASS> power = m_board->GetDesignSettings().m_NetSettings->GetNetClassByName( wxS( "power" ) );
    BOOST_REQUIRE_EQUAL( power->GetName(), wxS( "power" ) );

    power->SetPcbColor( KIGFX::COLOR4D( 0.1, 0.2, 0.3, 1.0 ) );
    m_board->SynchronizeNetsAndNetClasses( false );
    BOOST_CHECK_EQUAL( counter.m_count, 1 );

    m_board->RemoveListener( &counter );
}

BOOST_AUTO_TEST_SUITE_END()
