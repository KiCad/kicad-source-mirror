/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 The KiCad Developers, see AUTHORS.txt for contributors.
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
#include <boost/test/unit_test.hpp>

#include <board.h>
#include <drc/drc_rtree.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_shape.h>
#include <geometry/shape_segment.h>
#include <properties/property_mgr.h>
#include <properties/property.h>
#include <i18n_utility.h>

BOOST_AUTO_TEST_CASE( PCBShapeCornerRadius )
{
    PCB_SHAPE shape( nullptr, SHAPE_T::RECTANGLE );
    shape.SetStart( VECTOR2I( 0, 0 ) );
    shape.SetEnd( VECTOR2I( 1000, 600 ) );
    shape.SetCornerRadius( 200 );
    BOOST_CHECK_EQUAL( shape.GetCornerRadius(), 200 );

    shape.SetCornerRadius( 400 );
    BOOST_CHECK_EQUAL( shape.GetCornerRadius(), 300 );

    shape.SetCornerRadius( -10 );
    BOOST_CHECK_EQUAL( shape.GetCornerRadius(), 0 );
}

BOOST_AUTO_TEST_CASE( PCBShapeCornerRadiusValidation )
{
    PCB_SHAPE shape( nullptr, SHAPE_T::RECTANGLE );
    shape.SetStart( VECTOR2I( 0, 0 ) );
    shape.SetEnd( VECTOR2I( 1000, 500 ) );

    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    PROPERTY_BASE* prop = propMgr.GetProperty( TYPE_HASH( EDA_SHAPE ), _HKI( "Corner Radius" ) );

    auto resultTooLarge = prop->Validate( wxAny( 400 ), &shape );
    BOOST_CHECK( resultTooLarge.has_value() );

    auto resultOK = prop->Validate( wxAny( 200 ), &shape );
    BOOST_CHECK( !resultOK.has_value() );
}


// The corner radius is part of a rectangle's shape, so the library parity check has to see it
BOOST_AUTO_TEST_CASE( PCBShapeCornerRadiusBreaksLibraryParity )
{
    BOARD      board;
    FOOTPRINT  reference( &board );
    PCB_SHAPE* rectangle = new PCB_SHAPE( &reference, SHAPE_T::RECTANGLE );

    rectangle->SetStart( VECTOR2I( 0, 0 ) );
    rectangle->SetEnd( VECTOR2I( 4000000, 2000000 ) );
    rectangle->SetLayer( F_SilkS );
    rectangle->SetCornerRadius( 100000 );
    reference.Add( rectangle );

    FOOTPRINT candidate( reference );
    BOOST_REQUIRE( !candidate.FootprintNeedsUpdate( &reference ) );

    PCB_SHAPE* edited = static_cast<PCB_SHAPE*>( candidate.GraphicalItems().front() );
    BOOST_REQUIRE_EQUAL( edited->GetCornerRadius(), 100000 );

    edited->SetCornerRadius( 300000 );
    BOOST_CHECK( candidate.FootprintNeedsUpdate( &reference ) );

    edited->SetCornerRadius( 100000 );
    BOOST_CHECK( !candidate.FootprintNeedsUpdate( &reference ) );

    // Scaling the placement scales the radius with it, so only the library value can be compared
    candidate.SetTransformScale( 2.0, 2.0 );
    BOOST_REQUIRE_EQUAL( edited->GetCornerRadius(), 200000 );
    BOOST_CHECK( !candidate.FootprintNeedsUpdate( &reference ) );
}


// A custom pad's primitives are compared by their own test, so the corner radius has to be
// checked there as well as in the footprint's graphic shapes
BOOST_AUTO_TEST_CASE( PadPrimitiveCornerRadiusBreaksLibraryParity )
{
    BOARD     board;
    FOOTPRINT reference( &board );
    PAD*      pad = new PAD( &reference );

    pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
    pad->SetNumber( "1" );
    pad->SetAttribute( PAD_ATTRIB::SMD );
    pad->SetLayerSet( LSET( { F_Cu } ) );
    pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( 2000000, 2000000 ) );
    pad->SetAnchorPadShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::RECTANGLE );
    pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CUSTOM );

    PCB_SHAPE* primitive = new PCB_SHAPE( pad, SHAPE_T::RECTANGLE );
    primitive->SetStart( VECTOR2I( 0, 0 ) );
    primitive->SetEnd( VECTOR2I( 4000000, 2000000 ) );
    primitive->SetCornerRadius( 100000 );
    pad->AddPrimitive( PADSTACK::ALL_LAYERS, primitive );

    reference.Add( pad );

    FOOTPRINT candidate( reference );
    BOOST_REQUIRE( !candidate.FootprintNeedsUpdate( &reference ) );

    PCB_SHAPE* edited = candidate.Pads().front()->GetPrimitives( PADSTACK::ALL_LAYERS ).front().get();
    BOOST_REQUIRE_EQUAL( edited->GetLibraryCornerRadius(), 100000 );

    edited->SetCornerRadius( 300000 );
    BOOST_CHECK( candidate.FootprintNeedsUpdate( &reference ) );

    edited->SetCornerRadius( 100000 );
    BOOST_CHECK( !candidate.FootprintNeedsUpdate( &reference ) );
}


BOOST_AUTO_TEST_CASE( ShapeEffectiveGeometryHitsLineEnding )
{
    PCB_SHAPE shape( nullptr, SHAPE_T::SEGMENT );
    shape.SetLayer( F_Cu );
    shape.SetStart( VECTOR2I( 0, 0 ) );
    shape.SetEnd( VECTOR2I( 1000, 0 ) );
    shape.SetWidth( 100 );
    shape.SetStartEndingStyle( LINE_ENDING_STYLE::SQUARE );
    shape.SetStartEndingLength( 400 );
    shape.SetStartEndingWidth( 400 );

    std::shared_ptr<SHAPE> effectiveShape = shape.GetEffectiveShape( F_Cu );
    SHAPE_SEGMENT          probe( VECTOR2I( 0, -150 ), VECTOR2I( 0, 150 ), 20 );

    BOOST_REQUIRE( effectiveShape );
    BOOST_CHECK( effectiveShape->Collide( probe.GetSeg(), 0 ) );
}


BOOST_AUTO_TEST_CASE( PCBShapeLineEndingRTreeQuery )
{
    PCB_SHAPE shape( nullptr, SHAPE_T::SEGMENT );
    shape.SetLayer( F_Cu );
    shape.SetStart( VECTOR2I( 0, 0 ) );
    shape.SetEnd( VECTOR2I( 1000, 0 ) );
    shape.SetWidth( 100 );
    shape.SetStartEndingStyle( LINE_ENDING_STYLE::SQUARE );
    shape.SetStartEndingLength( 400 );
    shape.SetStartEndingWidth( 400 );

    PCB_SHAPE probe( nullptr, SHAPE_T::SEGMENT );
    probe.SetLayer( F_Cu );
    probe.SetStart( VECTOR2I( 0, -150 ) );
    probe.SetEnd( VECTOR2I( 0, 150 ) );
    probe.SetWidth( 20 );

    DRC_RTREE rtree;
    rtree.Insert( &shape, F_Cu, CLEARANCE_CONSTRAINT );
    rtree.Build();

    BOOST_CHECK_EQUAL( rtree.QueryColliding( &probe, F_Cu, F_Cu ), 1 );
}


BOOST_AUTO_TEST_CASE( PCBShapeHitTestHitsLineEnding )
{
    PCB_SHAPE shape( nullptr, SHAPE_T::SEGMENT );
    shape.SetLayer( F_Cu );
    shape.SetStart( VECTOR2I( 0, 0 ) );
    shape.SetEnd( VECTOR2I( 1000, 0 ) );
    shape.SetWidth( 100 );
    shape.SetStartEndingStyle( LINE_ENDING_STYLE::SQUARE );
    shape.SetStartEndingLength( 400 );
    shape.SetStartEndingWidth( 400 );

    BOOST_CHECK( shape.HitTest( VECTOR2I( 0, 150 ), 0 ) );

    BOX2I selection( VECTOR2I( -50, 100 ), VECTOR2I( 100, 80 ) );
    BOOST_CHECK( shape.HitTest( selection, false, 0 ) );
}


BOOST_AUTO_TEST_CASE( PCBShapeShortLineHitTestHitsConsumedBodyEnding )
{
    PCB_SHAPE shape( nullptr, SHAPE_T::SEGMENT );
    shape.SetLayer( F_Cu );
    shape.SetStart( VECTOR2I( 0, 0 ) );
    shape.SetEnd( VECTOR2I( 100, 0 ) );
    shape.SetWidth( 20 );
    shape.SetEndEndingStyle( LINE_ENDING_STYLE::ARROW );
    shape.SetEndEndingLength( 400 );
    shape.SetEndEndingWidth( 400 );

    BOOST_CHECK( shape.HitTest( VECTOR2I( -200, 100 ), 0 ) );
}
