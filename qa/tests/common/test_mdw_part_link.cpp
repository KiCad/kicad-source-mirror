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

#include <mdw_part_link.h>


BOOST_AUTO_TEST_SUITE( MdwPartLink )


// A link written by a later release keeps the three parts this one reads, whatever escapes the rest uses
BOOST_AUTO_TEST_CASE( LaterFieldsAreIgnored )
{
    std::optional<MDW_PART_IDENTITY> part = MdwParsePartField( wxS( "src|item|rev|future%2F|more" ) );

    BOOST_REQUIRE( part );
    BOOST_CHECK_EQUAL( part->revision_id, wxS( "rev" ) );
}


BOOST_AUTO_TEST_SUITE_END()
