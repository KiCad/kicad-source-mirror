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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <geometry/shape_poly_set.h>
#include <geometry/shape_utils.h>


BOOST_AUTO_TEST_SUITE( OrthogonalHull )


// Diagonal boxes and boxes that barely touch share no wide column or row, and a tall span overflows int
BOOST_AUTO_TEST_CASE( DisjointBoxesStayOneSimpleOutline )
{
    struct CASE
    {
        std::vector<BOX2I> boxes;
        int                bridge;
        double             maxArea;
    };

    const std::vector<CASE> cases = {
        { { BOX2I( { 0, 0 }, { 10, 10 } ), BOX2I( { 20, 20 }, { 10, 10 } ) }, 2, 300 },
        { { BOX2I( { 0, 20 }, { 10, 10 } ), BOX2I( { 20, 0 }, { 10, 10 } ) }, 2, 300 },
        { { BOX2I( { 0, 0 }, { 10, 10 } ), BOX2I( { 10, 20 }, { 10, 10 } ) }, 2, 300 },
        { { BOX2I( { 0, 0 }, { 10, 10 } ), BOX2I( { 20, 10 }, { 10, 10 } ) }, 2, 300 },
        { { BOX2I( { 0, 0 }, { 10, 10 } ), BOX2I( { 10, 9 }, { 10, 10 } ) }, 1, 300 },
        { { BOX2I( { 0, -1200000000 }, { 100, 100 } ), BOX2I( { 0, 1200000000 }, { 100, 100 } ) }, 2, 3e11 },
    };

    for( const CASE& c : cases )
    {
        SHAPE_POLY_SET hull( KIGEOM::OrthogonalHull( c.boxes, c.bridge ) );

        BOOST_CHECK( !hull.IsSelfIntersecting() );
        BOOST_CHECK_LT( hull.Area(), c.maxArea );

        for( const BOX2I& box : c.boxes )
        {
            SHAPE_POLY_SET uncovered( BOX2D( box.GetOrigin(), box.GetSize() ) );
            uncovered.BooleanSubtract( hull );
            BOOST_CHECK( uncovered.IsEmpty() );
        }

        hull.Simplify();
        BOOST_CHECK_EQUAL( hull.OutlineCount(), 1 );
    }
}


BOOST_AUTO_TEST_SUITE_END()
