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

#include <pcbnew_utils/board_file_utils.h>

#include <board.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_shape.h>


BOOST_AUTO_TEST_SUITE( PadstackEquality )


// A custom padstack that inherits an inner layer differs from one that overrides it, in either order
BOOST_AUTO_TEST_CASE( CustomModeComparesInheritedLayers )
{
    BOARD     board;
    FOOTPRINT footprint( &board );
    PAD       inherits( &footprint );

    inherits.SetAttribute( PAD_ATTRIB::PTH );
    inherits.SetLayerSet( PAD::PTHMask() );
    inherits.SetShape( F_Cu, PAD_SHAPE::CIRCLE );
    inherits.SetSize( F_Cu, VECTOR2I( 2000000, 2000000 ) );
    inherits.Padstack().SetMode( PADSTACK::MODE::CUSTOM );

    PAD overrides( inherits );
    overrides.SetSize( In1_Cu, VECTOR2I( 1000000, 1000000 ) );

    BOOST_REQUIRE_EQUAL( inherits.GetSize( In1_Cu ).x, 2000000 );
    BOOST_REQUIRE_EQUAL( overrides.GetSize( In1_Cu ).x, 1000000 );

    BOOST_CHECK( inherits.Padstack() != overrides.Padstack() );
    BOOST_CHECK( overrides.Padstack() != inherits.Padstack() );
    BOOST_CHECK_NE( PADSTACK::Compare( &inherits.Padstack(), &overrides.Padstack() ), 0 );
    BOOST_CHECK_NE( PADSTACK::Compare( &overrides.Padstack(), &inherits.Padstack() ), 0 );
}


// A spoke template differs from the same segment drawn in copper, since the template shapes thermal spokes
BOOST_AUTO_TEST_CASE( ProxyPrimitiveDiffersFromCopper )
{
    BOARD     board;
    FOOTPRINT footprint( &board );
    PAD       copper( &footprint );
    PAD       spoke( &footprint );

    for( PAD* pad : { &copper, &spoke } )
    {
        PCB_SHAPE* segment = new PCB_SHAPE( nullptr, SHAPE_T::SEGMENT );
        segment->SetStart( VECTOR2I( 0, 0 ) );
        segment->SetEnd( VECTOR2I( 1000000, 0 ) );
        segment->SetIsProxyItem( pad == &spoke );
        segment->SetWidth( 200000 );

        pad->SetShape( F_Cu, PAD_SHAPE::CUSTOM );
        pad->AddPrimitive( F_Cu, segment );
    }

    BOOST_CHECK( copper.Padstack() != spoke.Padstack() );
}


// GenCAD sorts and dedups pads on this compare, so it must be a three-way order over the layer set too
BOOST_AUTO_TEST_CASE( CompareIsAntisymmetric )
{
    std::unique_ptr<BOARD>  board = KI_TEST::RequireBoardFromPcbnewQAData( "issue26109/issue26109.kicad_pcb" );
    const std::vector<PAD*> pads = board->GetPads();

    auto sign =
            []( int aValue )
            {
                return ( aValue > 0 ) - ( aValue < 0 );
            };

    int checked = 0;
    int violations = 0;

    for( const PAD* a : pads )
    {
        for( const PAD* b : pads )
        {
            const int  ab = PADSTACK::Compare( &a->Padstack(), &b->Padstack() );
            const int  ba = PADSTACK::Compare( &b->Padstack(), &a->Padstack() );
            const bool layersDiffer = a->GetLayerSet().Seq() != b->GetLayerSet().Seq();

            if( layersDiffer )
                checked++;

            if( sign( ab ) != -sign( ba ) || ( ab == 0 && layersDiffer ) )
                violations++;
        }
    }

    BOOST_REQUIRE_GT( checked, 0 );
    BOOST_CHECK_EQUAL( violations, 0 );
}


BOOST_AUTO_TEST_SUITE_END()
