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

#include <board.h>
#include <pcbnew_utils/board_test_utils.h>
#include <settings/settings_manager.h>

#include <router/pns_kicad_iface.h>
#include <router/pns_router.h>
#include <router/pns_sizes_settings.h>

#include <memory>


// via_stack_track_width.kicad_dru holds zdiff_100R_outer and zdiff_100R_inner, which hold a
// differential pair at a different width and gap on an outer layer than on an inner one, and
// dp_via_clearance_outer and dp_via_clearance_inner for the gap between the pair's vias.
struct PNS_RULE_SIZES_FIXTURE
{
    PNS_RULE_SIZES_FIXTURE()
    {
        KI_TEST::LoadBoard( m_settingsManager, "via_stack_track_width", m_board );
        BOOST_REQUIRE( m_board );

        m_iface.SetBoard( m_board.get() );
        m_router.SetInterface( &m_iface );
        m_router.SyncWorld();
    }

    PNS::SIZES_SETTINGS Resolve( PCB_LAYER_ID aLayer )
    {
        NETINFO_ITEM* net = m_board->FindNet( wxS( "/DDR4-PS.CK_P" ) );
        BOOST_REQUIRE( net );

        PNS::SIZES_SETTINGS sizes( m_router.Sizes() );

        BOOST_REQUIRE(
                m_iface.ImportSizes( sizes, nullptr, m_iface.GetPNSLayerFromBoardLayer( aLayer ), net, VECTOR2D() ) );
        return sizes;
    }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
    PNS::ROUTER            m_router;
    PNS_KICAD_IFACE_BASE   m_iface;
};


BOOST_FIXTURE_TEST_CASE( RuleSizesFollowTheLayer, PNS_RULE_SIZES_FIXTURE )
{
    const PNS::SIZES_SETTINGS outer = Resolve( F_Cu );
    const PNS::SIZES_SETTINGS inner = Resolve( In2_Cu );

    BOOST_CHECK_EQUAL( outer.TrackWidth(), pcbIUScale.mmToIU( 0.17 ) );
    BOOST_CHECK_EQUAL( outer.DiffPairWidth(), pcbIUScale.mmToIU( 0.17 ) );
    BOOST_CHECK_EQUAL( outer.DiffPairGap(), pcbIUScale.mmToIU( 0.2 ) );

    BOOST_CHECK_EQUAL( inner.TrackWidth(), pcbIUScale.mmToIU( 0.1 ) );
    BOOST_CHECK_EQUAL( inner.DiffPairWidth(), pcbIUScale.mmToIU( 0.1 ) );
    BOOST_CHECK_EQUAL( inner.DiffPairGap(), pcbIUScale.mmToIU( 0.16 ) );

    // The source is a translated display string, so only the rule name in it is pinned
    BOOST_CHECK( outer.GetWidthSource().Contains( wxS( "zdiff_100R_outer" ) ) );
    BOOST_CHECK( inner.GetWidthSource().Contains( wxS( "zdiff_100R_inner" ) ) );
}


BOOST_FIXTURE_TEST_CASE( DpViaGapFollowsClearanceRule, PNS_RULE_SIZES_FIXTURE )
{
    BOOST_CHECK_EQUAL( Resolve( F_Cu ).EffectiveDiffPairViaGap(), pcbIUScale.mmToIU( 0.8 ) );
    BOOST_CHECK_EQUAL( Resolve( In2_Cu ).EffectiveDiffPairViaGap(), pcbIUScale.mmToIU( 0.4 ) );
}


BOOST_FIXTURE_TEST_CASE( MicroviaDiameterFollowsTheViaType, PNS_RULE_SIZES_FIXTURE )
{
    NETINFO_ITEM* net = m_board->FindNet( wxS( "/DDR4-PS.CK_P" ) );
    BOOST_REQUIRE( net );

    PNS::SIZES_SETTINGS sizes( m_router.Sizes() );
    sizes.SetViaType( VIATYPE::MICROVIA );

    BOOST_REQUIRE( m_iface.ImportSizes( sizes, nullptr, m_iface.GetPNSLayerFromBoardLayer( F_Cu ), net, VECTOR2D() ) );

    BOOST_CHECK_EQUAL( sizes.ViaDiameter(), pcbIUScale.mmToIU( 0.8 ) );
}
