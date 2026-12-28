/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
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

#include <schematic_settings.h>
#include <sim/spice_value.h>


BOOST_AUTO_TEST_SUITE( SpiceValue )


BOOST_AUTO_TEST_CASE( AutoRangeBelowFemtoDropsPrefix )
{
    SPICE_VALUE_FORMAT format{ 3, wxS( "~V" ) };

    // Smaller than the femto prefix can show, so an exponent and a prefix would both appear
    BOOST_CHECK_EQUAL( SPICE_VALUE( -2.69e-26 ).ToString( format ), wxS( "-2.69e-26V" ) );

    BOOST_CHECK_EQUAL( SPICE_VALUE( 4.7e-6 ).ToString( format ), wxS( "4.70uV" ) );
    BOOST_CHECK_EQUAL( SPICE_VALUE( 1.5 ).ToString( format ), wxS( "1.50V" ) );
}


BOOST_AUTO_TEST_CASE( NegativeKeepsPrefixAndPrecision )
{
    SPICE_VALUE_FORMAT format{ 3, wxS( "~V" ) };

    BOOST_CHECK_EQUAL( SPICE_VALUE( -3.68e-3 ).ToString( format ), wxS( "-3.68mV" ) );
    BOOST_CHECK_EQUAL( SPICE_VALUE( -1.5 ).ToString( format ), wxS( "-1.50V" ) );
}


BOOST_AUTO_TEST_CASE( RoundingUpPicksNextPrefix )
{
    SPICE_VALUE_FORMAT format{ 3, wxS( "~V" ) };

    BOOST_CHECK_EQUAL( SPICE_VALUE( 0.99995 ).ToString( format ), wxS( "1.00V" ) );
    BOOST_CHECK_EQUAL( SPICE_VALUE( -0.99995 ).ToString( format ), wxS( "-1.00V" ) );
    BOOST_CHECK_EQUAL( SPICE_VALUE( 999.96e-6 ).ToString( format ), wxS( "1.00mV" ) );
    BOOST_CHECK_EQUAL( SPICE_VALUE( 0.0 ).ToString( format ), wxS( "0.00V" ) );
}


BOOST_AUTO_TEST_CASE( FixedRangesScale )
{
    auto show = []( double aValue, const wxString& aRange )
    {
        return SPICE_VALUE( aValue ).ToString( SPICE_VALUE_FORMAT{ 3, aRange } );
    };

    BOOST_CHECK_EQUAL( show( 1500.0, wxS( "KV" ) ), wxS( "1.50kV" ) );
    BOOST_CHECK_EQUAL( show( 1500.0, wxS( "~V" ) ), wxS( "1.50kV" ) );
    BOOST_CHECK_EQUAL( show( 2.5e15, wxS( "PV" ) ), wxS( "2.50PV" ) );

    // Every range on offer must be readable, and show one of itself as one
    const std::vector<wxString> ranges = SPICE_VALUE_FORMAT::Ranges( wxS( "V" ) );
    double                      scale = 1e-15;

    for( size_t ii = 1; ii < ranges.size(); ++ii, scale *= 1000.0 )
        BOOST_CHECK_EQUAL( show( scale, ranges[ii] ), wxS( "1.00" ) + SPICE_VALUE_FORMAT::RangeLabel( ranges[ii] ) );
}


// Older versions saved the translated text of the range choice in projects and workbooks
BOOST_AUTO_TEST_CASE( TranslatedRangesAreRead )
{
    SCHEMATIC_SETTINGS settings( nullptr, "" );

    auto load = [&]( const wxString& aVoltage, const wxString& aCurrent )
    {
        settings.Set<wxString>( "drawing.operating_point_overlay_v_range", aVoltage );
        settings.Set<wxString>( "drawing.operating_point_overlay_i_range", aCurrent );
        settings.Load();
        return settings.m_OPO_VRange + wxS( " " ) + settings.m_OPO_IRange;
    };

    BOOST_CHECK_EQUAL( load( wxS( "kV" ), wxS( "\u03BCA" ) ), wxS( "KV uA" ) );
    BOOST_CHECK_EQUAL( load( wxS( "\u00B5V" ), wxS( "\u03BA\u0391" ) ), wxS( "uV KA" ) );
    BOOST_CHECK_EQUAL( load( wxS( "мкВ" ), wxS( "мА" ) ), wxS( "uV mA" ) );
    BOOST_CHECK_EQUAL( load( wxS( "გვ" ), wxS( "ไมโครแอมป์" ) ), wxS( "GV uA" ) );
    BOOST_CHECK_EQUAL( load( wxS( "~V" ), wxS( "~A" ) ), wxS( "~V ~A" ) );

    for( const wxString& range : SPICE_VALUE_FORMAT::Ranges( wxS( "V" ) ) )
        BOOST_CHECK_EQUAL( load( range, wxS( "A" ) ), range + wxS( " A" ) );

    SPICE_VALUE_FORMAT format;
    format.FromString( wxS( "3kHz" ) );
    BOOST_CHECK_EQUAL( format.ToString(), wxS( "3KHz" ) );
}


BOOST_AUTO_TEST_SUITE_END()
