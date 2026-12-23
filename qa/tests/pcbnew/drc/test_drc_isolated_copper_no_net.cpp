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
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <algorithm>

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <netinfo.h>
#include <zone.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <settings/settings_manager.h>


struct DRC_ISOLATED_COPPER_NO_NET_FIXTURE
{
    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};


// https://gitlab.com/kicad/code/kicad/-/issues/25784
// A zone with no net cannot connect to anything, so its fill is not isolated copper.  A zone on a
// net with nothing else on it still is.
BOOST_FIXTURE_TEST_CASE( IsolatedCopperIgnoresZonesWithoutNet, DRC_ISOLATED_COPPER_NO_NET_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "soldermask_track_to_pad", m_board );
    BOOST_REQUIRE( m_board );

    NETINFO_ITEM* lonelyNet = new NETINFO_ITEM( m_board.get(), wxS( "LONELY" ) );
    m_board->Add( lonelyNet );

    // Two zones far from the board items, one with no net and one on a net with nothing else
    auto addZone =
            [&]( int aNetCode, int aOffsetMm ) -> ZONE*
            {
                ZONE* zone = new ZONE( m_board.get() );
                zone->SetLayer( F_Cu );
                zone->SetNetCode( aNetCode );

                SHAPE_LINE_CHAIN outline;
                int              x = pcbIUScale.mmToIU( 300 + aOffsetMm );
                int              y = pcbIUScale.mmToIU( 300 );
                int              size = pcbIUScale.mmToIU( 10 );

                outline.Append( x, y );
                outline.Append( x + size, y );
                outline.Append( x + size, y + size );
                outline.Append( x, y + size );
                outline.SetClosed( true );

                zone->Outline()->AddOutline( outline );
                m_board->Add( zone );
                return zone;
            };

    ZONE* noNetZone = addZone( NETINFO_LIST::UNCONNECTED, 0 );
    ZONE* netZone = addZone( lonelyNet->GetNetCode(), 50 );

    // A zone with no net whose fill has several islands, like a copper balancing pattern
    ZONE* multiIslandZone = addZone( NETINFO_LIST::UNCONNECTED, 100 );
    SHAPE_LINE_CHAIN secondOutline;
    int              x2 = pcbIUScale.mmToIU( 420 );
    int              y2 = pcbIUScale.mmToIU( 300 );
    int              size2 = pcbIUScale.mmToIU( 10 );

    secondOutline.Append( x2, y2 );
    secondOutline.Append( x2 + size2, y2 );
    secondOutline.Append( x2 + size2, y2 + size2 );
    secondOutline.Append( x2, y2 + size2 );
    secondOutline.SetClosed( true );
    multiIslandZone->Outline()->AddOutline( secondOutline );

    KI_TEST::FillZones( m_board.get() );

    BOOST_REQUIRE( !noNetZone->GetFilledPolysList( F_Cu )->IsEmpty() );
    BOOST_REQUIRE( !netZone->GetFilledPolysList( F_Cu )->IsEmpty() );
    BOOST_REQUIRE_EQUAL( multiIslandZone->GetFilledPolysList( F_Cu )->OutlineCount(), 2 );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_ISOLATED_COPPER] = SEVERITY::RPT_SEVERITY_ERROR;

    std::vector<BOARD_ITEM*> flagged;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_ISOLATED_COPPER )
                    flagged.push_back( m_board->ResolveItem( aItem->GetMainItemID() ) );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, true, false, nullptr );

    BOOST_CHECK_EQUAL( std::count( flagged.begin(), flagged.end(), noNetZone ), 0 );
    BOOST_CHECK_EQUAL( std::count( flagged.begin(), flagged.end(), multiIslandZone ), 0 );
    BOOST_CHECK_EQUAL( std::count( flagged.begin(), flagged.end(), netZone ), 1 );
}
