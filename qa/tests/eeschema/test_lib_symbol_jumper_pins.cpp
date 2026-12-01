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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <connectivity/conn_facts.h>
#include <lib_symbol.h>
#include <sch_pin.h>


BOOST_AUTO_TEST_SUITE( LibSymbolJumperPins )


// https://gitlab.com/kicad/code/kicad/-/issues/26153
// A symbol with two pins of the same number (jumper pins) must match an identical copy of itself.
BOOST_AUTO_TEST_CASE( DuplicatePinNumbersMatchIdenticalCopy )
{
    LIB_SYMBOL symbol( wxS( "Pin3Twice" ), nullptr );
    symbol.SetDuplicatePinNumbersAreJumpers( true );

    auto addPin =
            [&]( const wxString& aNumber, const VECTOR2I& aPos )
            {
                SCH_PIN* pin = new SCH_PIN( &symbol );
                pin->SetNumber( aNumber );
                pin->SetPosition( aPos );
                pin->SetType( ELECTRICAL_PINTYPE::PT_PASSIVE );
                symbol.AddDrawItem( pin );
            };

    addPin( wxS( "1" ), VECTOR2I( -1000, 0 ) );
    addPin( wxS( "2" ), VECTOR2I( 1000, 0 ) );
    addPin( wxS( "3" ), VECTOR2I( 0, -1000 ) );
    addPin( wxS( "3" ), VECTOR2I( 0, 1000 ) );

    LIB_SYMBOL copy( symbol );

    const int flags = ~( SCH_ITEM::COMPARE_FLAGS::UUID | SCH_ITEM::COMPARE_FLAGS::UNIT
                         | SCH_ITEM::COMPARE_FLAGS::IDENTITY );

    BOOST_CHECK_EQUAL( symbol.Compare( copy, flags ), 0 );

    BOOST_CHECK( SCH_CONNECTIVITY::ExtractLibrarySymbolFact( symbol )
                         .Matches( SCH_CONNECTIVITY::ExtractLibrarySymbolFact( copy ), flags ) );

    // Moving one of the two pins is still a difference
    for( SCH_PIN* pin : copy.GetGraphicalPins() )
    {
        if( pin->GetNumber() == wxS( "3" ) && pin->GetPosition().y > 0 )
            pin->SetPosition( VECTOR2I( 500, 1000 ) );
    }

    BOOST_CHECK_NE( symbol.Compare( copy, flags ), 0 );

    BOOST_CHECK( !SCH_CONNECTIVITY::ExtractLibrarySymbolFact( symbol )
                          .Matches( SCH_CONNECTIVITY::ExtractLibrarySymbolFact( copy ), flags ) );
}


// Each pin can only be paired once: two pins of the same number on one side must not both match
// a single pin on the other side.
BOOST_AUTO_TEST_CASE( DuplicatePinNumbersPairOneToOne )
{
    LIB_SYMBOL symbol( wxS( "Pin3Twice" ), nullptr );
    symbol.SetDuplicatePinNumbersAreJumpers( true );

    auto addPin =
            [&]( const wxString& aNumber, const VECTOR2I& aPos )
            {
                SCH_PIN* pin = new SCH_PIN( &symbol );
                pin->SetNumber( aNumber );
                pin->SetPosition( aPos );
                pin->SetType( ELECTRICAL_PINTYPE::PT_PASSIVE );
                symbol.AddDrawItem( pin );
            };

    addPin( wxS( "3" ), VECTOR2I( 0, -1000 ) );
    addPin( wxS( "3" ), VECTOR2I( 0, 1000 ) );

    // Move the second pin 3 onto the first one, so both pins 3 of the copy are at the same place
    LIB_SYMBOL copy( symbol );

    for( SCH_PIN* pin : copy.GetGraphicalPins() )
    {
        if( pin->GetPosition().y > 0 )
            pin->SetPosition( VECTOR2I( 0, -1000 ) );
    }

    const int flags = ~( SCH_ITEM::COMPARE_FLAGS::UUID | SCH_ITEM::COMPARE_FLAGS::UNIT
                         | SCH_ITEM::COMPARE_FLAGS::IDENTITY );

    BOOST_CHECK_NE( copy.Compare( symbol, flags ), 0 );

    BOOST_CHECK( !SCH_CONNECTIVITY::ExtractLibrarySymbolFact( copy )
                          .Matches( SCH_CONNECTIVITY::ExtractLibrarySymbolFact( symbol ), flags ) );
}


BOOST_AUTO_TEST_SUITE_END()
