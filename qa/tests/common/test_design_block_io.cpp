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

#include <qa_utils/scoped_translation.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <design_block_io.h>


namespace
{

// The Finnish/Arabic/Tamil/Thai catalogs that triggered issue 24659 translate the literal "KiCad".
const char* const ORIG_STRING = "KiCad";
const char* const TRANSLATED_STRING = "KiCad (ohjelma)";


} // namespace


/// Translates "KiCad", which is what makes this a real regression test for issue 24659.
struct TRANSLATED_KICAD_FIXTURE
{
    KI_TEST::SCOPED_TRANSLATION m_translation{ ORIG_STRING, TRANSLATED_STRING };
    bool                        m_active = m_translation.IsActive();
};


BOOST_FIXTURE_TEST_SUITE( DesignBlockIo, TRANSLATED_KICAD_FIXTURE )


/**
 * The type token serialized into the design-block-lib-table must be the ASCII literal "KiCad",
 * never a translated string. Locales that translate the product name (Finnish, Arabic, Tamil,
 * Thai) otherwise write a table that no other locale can parse (issue 24659). With a catalog that
 * translates "KiCad" active, ShowType must still emit the bare token; if the production code wraps
 * it in _() this assertion fails.
 */
BOOST_AUTO_TEST_CASE( ShowTypeIsLocaleIndependent )
{
    BOOST_REQUIRE( m_active );
    BOOST_REQUIRE_EQUAL( wxGetTranslation( wxString::FromUTF8( ORIG_STRING ) ),
                         wxString::FromUTF8( TRANSLATED_STRING ) );

    BOOST_CHECK_EQUAL( DESIGN_BLOCK_IO_MGR::ShowType( DESIGN_BLOCK_IO_MGR::KICAD_SEXP ),
                       wxString( wxT( "KiCad" ) ) );
}


/**
 * EnumFromStr must map the ShowType output, and the bare ASCII token, back to KICAD_SEXP even with
 * a translating catalog active. This is the load half of the table portability contract.
 */
BOOST_AUTO_TEST_CASE( EnumFromStrRoundTrips )
{
    wxString token = DESIGN_BLOCK_IO_MGR::ShowType( DESIGN_BLOCK_IO_MGR::KICAD_SEXP );

    BOOST_CHECK_EQUAL( static_cast<int>( DESIGN_BLOCK_IO_MGR::EnumFromStr( token ) ),
                       static_cast<int>( DESIGN_BLOCK_IO_MGR::KICAD_SEXP ) );

    BOOST_CHECK_EQUAL( static_cast<int>( DESIGN_BLOCK_IO_MGR::EnumFromStr( wxT( "KiCad" ) ) ),
                       static_cast<int>( DESIGN_BLOCK_IO_MGR::KICAD_SEXP ) );
}


/**
 * Backward compatibility: a table already corrupted by an older release that wrote the translated
 * token must still load rather than report an unknown library type.
 */
BOOST_AUTO_TEST_CASE( EnumFromStrAcceptsLegacyTranslatedToken )
{
    BOOST_REQUIRE( m_active );

    BOOST_CHECK_EQUAL( static_cast<int>(
                               DESIGN_BLOCK_IO_MGR::EnumFromStr( wxString::FromUTF8( TRANSLATED_STRING ) ) ),
                       static_cast<int>( DESIGN_BLOCK_IO_MGR::KICAD_SEXP ) );
}


BOOST_AUTO_TEST_SUITE_END()
