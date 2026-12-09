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

#include <boost/test/unit_test.hpp>

#include <gal/gal_display_options.h>
#include <gal/gal_modern.h>
#include <rhi/render_thread.h>
#include <rhi/rhi_device_proxy.h>


// A fingerprint that followed paint reordered tied groups on every highlight and rebuilt the scene
BOOST_AUTO_TEST_CASE( PaintLeavesDrawOrderFingerprint )
{
    KIGFX::GAL_DISPLAY_OPTIONS options;
    KIGFX::RENDER_THREAD       thread( nullptr );
    KIGFX::RHI_DEVICE_PROXY    proxy( thread );
    KIGFX::GAL_MODERN          gal( options, proxy );

    auto drawGroup = [&]( const KIGFX::COLOR4D& aColor )
    {
        const int group = gal.BeginGroup();
        gal.SetIsFill( true );
        gal.SetIsStroke( false );
        gal.SetFillColor( aColor );
        gal.DrawCircle( VECTOR2D( 0, 0 ), 500000 );
        gal.DrawPolygon( std::deque<VECTOR2D>{ { 0, 0 }, { 1e6, 0 }, { 0, 1e6 } } );
        gal.EndGroup();
        return group;
    };

    const KIGFX::COLOR4D dimmed( 0.1, 0.1, 0.1, 0.5 );
    const int            shown = drawGroup( KIGFX::COLOR4D( 0.2, 0.4, 0.6, 1.0 ) );
    const int            faded = drawGroup( dimmed );

    gal.ChangeGroupUndimmed( faded, true );

    const std::array<uint64_t, 2> drawn = gal.GroupContentFingerprint( shown );

    BOOST_CHECK( gal.GroupContentFingerprint( faded ) == drawn );

    gal.ChangeGroupColor( shown, dimmed );
    BOOST_CHECK( gal.GroupContentFingerprint( shown ) == drawn );
}
