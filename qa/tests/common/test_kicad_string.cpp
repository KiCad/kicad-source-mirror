/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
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

/**
 * @file
 * Test suite for general string functions
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <fast_float/fast_float.h>
#include <limits>

// Code under test
#include <string_utils.h>

/**
 * Declare the test suite
 */
BOOST_AUTO_TEST_SUITE( KicadString )


/**
 * Test the #GetTrailingInt method.
 */
BOOST_AUTO_TEST_CASE( TrailingInt )
{
    using CASE = std::pair<std::string, int>;

    const std::vector<CASE> cases = {
        { "", 0 }, { "foo", 0 },            // no int
        { "0", 0 },                         // only int
        { "42", 42 },                       // only int
        { "1001", 1001 },                   // only int
        { "Foo42", 42 }, { "12Foo42", 42 }, // only the trailing
        { "12Foo4.2", 2 },                  // no dots
    };

    for( const auto& c : cases )
    {
        BOOST_CHECK_EQUAL( GetTrailingInt( c.first ), c.second );
    }
}


/**
 * Test the #StrNumCmp method.
 */
BOOST_AUTO_TEST_CASE( NaturalNumberCompare )
{
    using CASE = std::pair<std::pair<std::string, std::string>, std::pair<int, int>>;

    const std::vector<CASE> cases = {
        { { "a", "b" }, { -1, -1 } },
        { { "b", "a" }, { 1, 1 } },
        { { "a", "a" }, { 0, 0 } },
        { { "a", "A" }, { 1, 0 } },
        { { "A", "a" }, { -1, 0 } },
        { { "a", "" }, { 1, 1 } },
        { { "", "a" }, { -1, -1 } },
        { { "1", "" }, { 1, 1 } },
        { { "", "1" }, { -1, -1 } },
        { { "10", "2" }, { 1, 1 } },
        { { "2", "10" }, { -1, -1 } },
        { { "2", "2" }, { 0, 0 } },
        { { "10", "10" }, { 0, 0 } },
        { { "01", "1" }, { 0, 0 } },
        { { "01a", "1a" }, { 0, 0 } },
        { { "01a", "1b" }, { -1, -1 } },
        { { "01b", "1a" }, { 1, 1 } },
        { { "10 ten", "2 two" }, { 1, 1 } },
        { { "SYM1", "sym2" }, { -1, -1 } },
        { { "sym2", "SYM1" }, { 1, 1 } },
        { { "a10b20c30", "a10b20c31" }, { -1, -1 } },
        { { "a10b20c31", "a10b20c30" }, { 1, 1 } },
        { { "10UF", "10UF" }, { 0, 0 } },
        { { "10uF", "10uF" }, { 0, 0 } },
        { { "u10", "u10" }, { 0, 0 } },
        { { "U10", "U10" }, { 0, 0 } },
        { { "u10", "U10" }, { 1, 0 } },
        { { "U10", "u10" }, { -1, 0 } },
        { { "U10.1", "U10.10" }, { -1, -1 } },
        { { "U10-1", "U10-10" }, { -1, -1 } },
        { { "U10,1", "U10,10" }, { -1, -1 } },
        { { "U10.A", "U10.a" }, { -1, 0 } },
        { { "U10-A", "U10-a" }, { -1, 0 } },
        { { "U10,A", "U10,a" }, { -1, 0 } },
    };

    for( const auto& c : cases )
    {
        BOOST_CHECK_MESSAGE( StrNumCmp( c.first.first, c.first.second ) == c.second.first,
                                        c.first.first + " AND " + c.first.second + " failed for case sensitive" );

        BOOST_CHECK_MESSAGE( StrNumCmp( c.first.first, c.first.second, CMP_T::IGNORE_CASE ) == c.second.second,
                                        c.first.first + " AND " + c.first.second + " failed for case insensitive" );
    }
}


BOOST_AUTO_TEST_CASE( ValueCompare )
{
    using CASE = std::pair<std::pair<wxString, wxString>, int>;

    const std::vector<CASE> cases = {
            { { wxT( "100" ),   wxT( "10" ) },     1 },
            { { wxT( "10K" ),   wxT( "1K" ) },     1 },
            { { wxT( "10K" ),   wxT( "1K5" ) },    1 },
            { { wxT( "10K" ),   wxT( "10,000" ) }, 0 },
            { { wxT( "1K5" ),   wxT( "1.5K" ) },   0 },
            { { wxT( "1K5" ),   wxT( "1,5K" ) },   0 },
            { { wxT( "K5" ),    wxT( "1K" ) },    -1 },
            { { wxT( "1K5" ),   wxT( "K55" ) },    1 },
            { { wxT( "1R5" ),   wxT( "1.5" ) },    0 },
            // Capacitor values using an SI prefix as the decimal separator.
            { { wxT( "1u5" ),   wxT( "1.5u" ) },   0 },
            { { wxT( "1u5F" ),  wxT( "1.5uF" ) },  0 },
            { { wxT( "2u2F" ),  wxT( "2.2uF" ) },  0 },
            { { wxT( "1n5F" ),  wxT( "1.5nF" ) },  0 },
            { { wxT( "12n1F" ), wxT( "12.1nF" ) }, 0 },
            { { wxT( "5p6F" ),  wxT( "5.6pF" ) },  0 },
            { { wxT( "1µ5" ),   wxT( "1u5" ) },    0 },
    };

    for( const auto& c : cases )
    {
        BOOST_CHECK_MESSAGE( ValueStringCompare( c.first.first, c.first.second ) == c.second,
                             c.first.first + " AND " + c.first.second + " failed" );
    }
}


BOOST_AUTO_TEST_CASE( ValueCompareAlphanumericIdentifiers )
{
    // Textual identifiers must not be parsed as numbers just because they contain SI/RKM letters.
    // They sort after pure numbers and use normal lexical ordering relative to other identifiers.
    BOOST_CHECK_GT( ValueStringCompare( wxT( "T9G" ), wxT( "1" ) ), 0 );
    BOOST_CHECK_GT( ValueStringCompare( wxT( "1182T117P" ), wxT( "9999" ) ), 0 );
    BOOST_CHECK_GT( ValueStringCompare( wxT( "G4W" ), wxT( "F1" ) ), 0 );
}


/**
 * Test the #GetTrailingInt method.
 */
BOOST_AUTO_TEST_CASE( Double2Str )
{
    using CASE = std::pair<double, std::string>;

    // conceptually a little quirky because doubles do have all those pesky additional values
    const std::vector<CASE> cases = {
        { 0, "0" },
        { 1.000, "1" },
        { 1.050, "1.05" },                       // single trailing zero
        { 0.00001523, "0.00001523" },            // value less than the magic 0.0001 threshold
        { 0.00000000000000001523, "0" },         // really small decimal that gets cut off
        { 623523, "623523" },                    // large whole number
    };

    for( const auto& c : cases )
    {
        // Test both of these functions that work the same but the innards are different
        BOOST_CHECK_EQUAL( FormatDouble2Str( c.first ), c.second );
        BOOST_CHECK_EQUAL( UIDouble2Str( c.first ), c.second );
    }
}


BOOST_AUTO_TEST_CASE( Double2StrNearMaxParsesBack )
{
    for( double value : { 1.7976931345e308, std::numeric_limits<double>::max() } )
    {
        std::string str = FormatDouble2Str( value );
        double      parsed = 0.0;

        fast_float::from_chars_result res = fast_float::from_chars( str.data(), str.data() + str.size(), parsed );

        BOOST_CHECK_MESSAGE( res.ec == std::errc(), str );
        BOOST_CHECK_EQUAL( parsed, value );
    }
}


/**
 * Test #EscapeHTML and #UnescapeHTML methods.
 */
BOOST_AUTO_TEST_CASE( HTMLEscape )
{
    using CASE = std::pair<wxString, wxString>;

    const std::vector<CASE> cases = {
        { wxS( "I will display € €" ), wxS( "I will display &#8364; &#x20AC;" ) },
        { wxS( "&lt;" ),               wxS( "&amp;lt;" ) },
        { wxS( "Don't Ω" ),            wxS( "Don&apos;t Ω" ) },
    };

    for( const auto& c : cases )
    {
        wxString original( c.first );
        wxString escaped = EscapeHTML( original );
        wxString unescaped = UnescapeHTML( escaped );

        wxString unescapedTest = UnescapeHTML( c.second );

        BOOST_CHECK_EQUAL( original.utf8_string(), unescaped.utf8_string() );
        BOOST_CHECK_EQUAL( original.utf8_string(), unescapedTest.utf8_string() );
    }
}


/**
 * Test #SortVariantNames().
 */
BOOST_AUTO_TEST_CASE( VariantNameSort )
{
    wxArrayString variantNames;

    // Verify default variant name is always sorted to the beginning of the list.
    variantNames.Add( wxS( "Variant1" ) );
    variantNames.Add( GetDefaultVariantName() );
    variantNames.Sort( SortVariantNames );

    BOOST_CHECK_EQUAL( variantNames[0], GetDefaultVariantName() );
    BOOST_CHECK_EQUAL( variantNames[1], wxS( "Variant1" ) );
}


/**
 * Test #FormatTrimmedDecimal().
 */
BOOST_AUTO_TEST_CASE( FormatTrimmedDecimalKeepsIntegerDigits )
{
    // Precision 0 has no decimal point and must not lose integer zeros
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( 100.0, 0 ), wxString( "100" ) );
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( 1000.0, 0 ), wxString( "1000" ) );

    // Byte-identical with the old exporters for precision >= 1
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( 1.5, 6 ), wxString( "1.50" ) );
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( 1.0, 6 ), wxString( "1.0" ) );
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( 100.0, 4 ), wxString( "100.0" ) );
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( 0.123456, 6 ), wxString( "0.123456" ) );
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( -0.0001, 3 ), wxString( "0.0" ) );
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( -0.3, 0 ), wxString( "0" ) );
}


// Verbatim old ODB and IPC-2581 trim loop, compared only at precision >= 1 away from negative zero
static wxString oldTrimLoop( double aVal, int aPrecision )
{
    wxString str = wxString::FromCDouble( aVal, aPrecision );

    while( str.EndsWith( wxT( "00" ) ) )
        str.RemoveLast();

    return str;
}


BOOST_AUTO_TEST_CASE( FormatTrimmedDecimalMatchesOldTrimLoop )
{
    for( int ii = -300; ii <= 300; ++ii )
    {
        double value = ii * 0.137;

        for( int precision = 1; precision <= 8; ++precision )
            BOOST_CHECK_EQUAL( FormatTrimmedDecimal( value, precision ), oldTrimLoop( value, precision ) );
    }

    // oldTrimLoop() reproduces the precision-0 bug this formatter fixes, so precision 0 is
    // checked against literal values here rather than against oldTrimLoop()
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( 100.0, 0 ), wxString( "100" ) );
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( 1000.0, 0 ), wxString( "1000" ) );
    BOOST_CHECK_EQUAL( FormatTrimmedDecimal( 2500.0, 0 ), wxString( "2500" ) );
}


BOOST_AUTO_TEST_SUITE_END()
