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

#include <pcbnew_utils/board_file_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <footprint.h>
#include <pcb_marker.h>
#include <pcb_shape.h>
#include <base_units.h>
#include <drc/drc_item.h>
#include <drc/drc_engine.h>
#include <drc/drc_interactive_courtyard_clearance.h>
#include <view/view.h>
#include <widgets/ui_common.h>

#include "drc_test_utils.h"


/*
 * Struct holding information about a courtyard collision
 */
struct COURTYARD_COLLISION
{
    // The two colliding parts
    std::string m_refdes_a;
    std::string m_refdes_b;
};


std::ostream& operator<<( std::ostream& os, const COURTYARD_COLLISION& aColl )
{
    os << "COURTYARD_COLLISION[ " << aColl.m_refdes_a << " -> " << aColl.m_refdes_b << "]";
    return os;
}


/**
 * A complete courtyard overlap test case: the board fixture to load and the
 * expected collisions.
 */
struct COURTYARD_OVERLAP_TEST_CASE
{
    std::string                      m_board_name;  // Fixture under drc_courtyard/overlap/
    std::vector<COURTYARD_COLLISION> m_collisions;  // The expected collisions
};


BOOST_AUTO_TEST_SUITE( DrcCourtyardOverlap )

// clang-format off
static std::vector<COURTYARD_OVERLAP_TEST_CASE> courtyard_cases = {
    {
        "empty_board",
        {}, // no collisions
    },
    {
        "single_empty_footprint",
        {}, // no collisions
    },
    {
        // A single footprint can't overlap itself
        "single_footprint_single_courtyard",
        {}, // no collisions
    },
    {
        "two_footprints_no_overlap",
        {}, // no collisions
    },
    {
        "two_footprints_touching",
        {}, // Touching means not colliding
    },
    {
        "two_footprints_overlap",
        {
            { "U1", "U2" }, // These two collide
        },
    },
    {
        "two_footprints_overlap_different_sides",
        {}, // but on different sides
    },
    {
        "two_footprints_multiple_courtyards_overlap",
        {
            { "U1", "U2" },
        },
    },
    {
        // The courtyards do not overlap, but their bounding boxes do
        "two_footprints_bbox_overlap_only",
        {},
    },
};
// clang-format on


/**
 * Check if a #PCB_MARKER is described by a particular #COURTYARD_COLLISION object.
 */
static bool CollisionMatchesExpected( BOARD& aBoard, const PCB_MARKER& aMarker,
                                      const COURTYARD_COLLISION& aCollision )
{
    auto reporter = std::static_pointer_cast<DRC_ITEM>( aMarker.GetRCItem() );

    const FOOTPRINT* item_a = dynamic_cast<FOOTPRINT*>( aBoard.ResolveItem( reporter->GetMainItemID(), true ) );
    const FOOTPRINT* item_b = dynamic_cast<FOOTPRINT*>( aBoard.ResolveItem( reporter->GetAuxItemID(), true ) );

    // can't find the items!
    if( !item_a || !item_b )
        return false;

    const bool ref_match_aa_bb = ( item_a->GetReference() == aCollision.m_refdes_a )
                                 && ( item_b->GetReference() == aCollision.m_refdes_b );

    const bool ref_match_ab_ba = ( item_a->GetReference() == aCollision.m_refdes_b )
                                 && ( item_b->GetReference() == aCollision.m_refdes_a );

    // Doesn't matter which way around it is, but both have to match somehow
    return ref_match_aa_bb || ref_match_ab_ba;
}


/**
 * Check that the produced markers match the expected. This does NOT check ordering,
 * as that is not part of the contract of the DRC function.
 *
 * @param aBoard         the board to check for collisions.
 * @param aMarkers       list of markers produced by the DRC.
 * @param aExpCollisions list of expected collisions.
 */
static void CheckCollisionsMatchExpected( BOARD& aBoard,
                                          const std::vector<std::unique_ptr<PCB_MARKER>>& aMarkers,
                                          const std::vector<COURTYARD_COLLISION>& aExpCollisions )
{
    for( const auto& marker : aMarkers )
    {
        BOOST_CHECK_PREDICATE(
                KI_TEST::IsDrcMarkerOfType, ( *marker )( DRCE_OVERLAPPING_FOOTPRINTS ) );
    }

    KI_TEST::CheckUnorderedMatches( aExpCollisions, aMarkers,
            [&]( const COURTYARD_COLLISION& aColl, const std::unique_ptr<PCB_MARKER>& aMarker )
            {
                return CollisionMatchesExpected( aBoard, *aMarker, aColl );
            } );
}


/**
 * Run a single courtyard overlap test case.
 *
 * @param aCase The testcase to run.
 */
static void DoCourtyardOverlapTest( const COURTYARD_OVERLAP_TEST_CASE& aCase )
{
    std::unique_ptr<BOARD> board =
            KI_TEST::RequireBoardFromPcbnewQAData( "drc_courtyard/overlap/" + aCase.m_board_name + ".kicad_pcb" );

    BOARD_DESIGN_SETTINGS& bds = board->GetDesignSettings();

    bds.m_DRCSeverities[ DRCE_OVERLAPPING_FOOTPRINTS ] = RPT_SEVERITY_ERROR;

    // we might not always have courtyards - that's a separate test
    bds.m_DRCSeverities[ DRCE_MISSING_COURTYARD ] = RPT_SEVERITY_IGNORE;

    // list of markers to collect
    std::vector<std::unique_ptr<PCB_MARKER>> markers;

    DRC_ENGINE drcEngine( board.get(), &board->GetDesignSettings() );

    drcEngine.InitEngine( wxFileName() );

    drcEngine.SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if(    aItem->GetErrorCode() == DRCE_OVERLAPPING_FOOTPRINTS
                    || aItem->GetErrorCode() == DRCE_MALFORMED_COURTYARD
                    || aItem->GetErrorCode() == DRCE_MISSING_COURTYARD )
                {
                    markers.push_back( std::make_unique<PCB_MARKER>( aItem, aPos ) );
                }
            } );

    drcEngine.RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    CheckCollisionsMatchExpected( *board, markers, aCase.m_collisions );
}


BOOST_AUTO_TEST_CASE( OverlapCases )
{
    for( const auto& c : courtyard_cases )
    {
        BOOST_TEST_CONTEXT( c.m_board_name )
        {
            DoCourtyardOverlapTest( c );
        }
    }
}


static FOOTPRINT* AddCourtyardFootprint( BOARD& aBoard, const wxString& aReference, const VECTOR2D& aCentreMM,
                                         const VECTOR2D& aSizeMM )
{
    FOOTPRINT* footprint = new FOOTPRINT( &aBoard );

    const VECTOR2I half( pcbIUScale.mmToIU( aSizeMM.x / 2 ), pcbIUScale.mmToIU( aSizeMM.y / 2 ) );

    PCB_SHAPE* courtyard = new PCB_SHAPE( footprint, SHAPE_T::RECTANGLE );
    courtyard->SetLayer( F_CrtYd );
    courtyard->SetStart( -half );
    courtyard->SetEnd( half );
    footprint->Add( courtyard );

    footprint->SetReference( aReference );
    footprint->SetPosition( VECTOR2I( pcbIUScale.mmToIU( aCentreMM.x ), pcbIUScale.mmToIU( aCentreMM.y ) ) );
    aBoard.Add( footprint );

    return footprint;
}


/**
 * Rotating a footprint under the move tool must re-test its courtyard in the orientation it is
 * actually in (issue 26257).
 */
BOOST_AUTO_TEST_CASE( InteractiveOverlapFollowsRotation )
{
    BOARD board;

    std::shared_ptr<DRC_ENGINE> drcEngine = std::make_shared<DRC_ENGINE>( &board, &board.GetDesignSettings() );

    drcEngine->InitEngine( wxFileName() );
    board.GetDesignSettings().m_DRCEngine = drcEngine;

    // Two 2.0 x 0.5mm courtyards stacked 0.6mm apart: side by side they clear each other, but a
    // quarter turn swings the moving one straight through the stationary one
    FOOTPRINT* stationary = AddCourtyardFootprint( board, wxT( "C1" ), { 0.0, 0.0 }, { 2.0, 0.5 } );
    FOOTPRINT* moving = AddCourtyardFootprint( board, wxT( "C2" ), { 0.0, 0.6 }, { 2.0, 0.5 } );

    moving->SetSelected();

    KIGFX::VIEW                         view;
    DRC_INTERACTIVE_COURTYARD_CLEARANCE drc( drcEngine );

    drc.Init( &board );
    drc.m_FpInMove.push_back( moving );

    const auto conflictsReported = [&]()
    {
        drc.Run();
        drc.UpdateConflicts( &view, true );
        return stationary->HasFlag( COURTYARD_CONFLICT ) && moving->HasFlag( COURTYARD_CONFLICT );
    };

    BOOST_CHECK( !conflictsReported() );

    moving->Rotate( moving->GetPosition(), ANGLE_90 );
    BOOST_CHECK( conflictsReported() );
}

BOOST_AUTO_TEST_SUITE_END()
