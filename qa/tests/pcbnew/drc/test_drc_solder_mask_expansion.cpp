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

#include <qa_utils/timing.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <qa_utils/file_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <pad.h>
#include <pcb_track.h>
#include <pcb_shape.h>
#include <footprint.h>
#include <drc/drc_engine.h>
#include <settings/settings_manager.h>
#include <drc/drc_item.h>
#include <widgets/report_severity.h>
#include <geometry/shape_poly_set.h>
#include <convert_basic_shapes_to_polygon.h>
#include <gal/gal_display_options.h>
#include <gal/graphics_abstraction_layer.h>
#include <pcb_painter.h>

#include <fstream>


struct DRC_SOLDER_MASK_EXPANSION_TEST_FIXTURE
{
    DRC_SOLDER_MASK_EXPANSION_TEST_FIXTURE()
    { }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};


BOOST_FIXTURE_TEST_CASE( FootprintLevelSolderMaskExpansion, DRC_SOLDER_MASK_EXPANSION_TEST_FIXTURE )
{
    // This test verifies that footprint-level solder mask expansion override is correctly
    // applied to pads that don't have their own local override.
    // Regression test for https://gitlab.com/kicad/code/kicad/-/issues/22751

    KI_TEST::LoadBoard( m_settingsManager, "issue22751/issue22751", m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.m_DRCEngine->InitEngine( wxFileName() );

    // Board default solder mask expansion is 0.05mm (50000 IU)
    BOOST_CHECK_EQUAL( bds.m_SolderMaskExpansion, 50000 );

    // Find footprints and their pads
    PAD* padWithFootprintMargin = nullptr;
    PAD* padWithNoMargin = nullptr;
    PAD* padWithOwnMargin = nullptr;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        if( fp->GetFPIDAsString() == "TestFootprint_WithSolderMaskMargin" )
        {
            // Footprint has solder mask margin of 0.1mm (100000 IU)
            BOOST_CHECK( fp->GetLocalSolderMaskMargin().has_value() );
            BOOST_CHECK_EQUAL( fp->GetLocalSolderMaskMargin().value(), 100000 );

            for( PAD* pad : fp->Pads() )
            {
                if( pad->GetNumber() == "1" )
                {
                    padWithFootprintMargin = pad;

                    // Pad should NOT have its own local margin
                    BOOST_CHECK( !pad->GetLocalSolderMaskMargin().has_value() );
                }
            }
        }
        else if( fp->GetFPIDAsString() == "TestFootprint_NoSolderMaskMargin" )
        {
            // Footprint has no solder mask margin
            BOOST_CHECK( !fp->GetLocalSolderMaskMargin().has_value() );

            for( PAD* pad : fp->Pads() )
            {
                if( pad->GetNumber() == "1" )
                    padWithNoMargin = pad;
            }
        }
        else if( fp->GetFPIDAsString() == "TestFootprint_PadOverridesSolderMaskMargin" )
        {
            // Footprint has solder mask margin of 0.1mm
            BOOST_CHECK( fp->GetLocalSolderMaskMargin().has_value() );
            BOOST_CHECK_EQUAL( fp->GetLocalSolderMaskMargin().value(), 100000 );

            for( PAD* pad : fp->Pads() )
            {
                if( pad->GetNumber() == "1" )
                {
                    padWithOwnMargin = pad;

                    // Pad has its own margin of 0.2mm (200000 IU)
                    BOOST_CHECK( pad->GetLocalSolderMaskMargin().has_value() );
                    BOOST_CHECK_EQUAL( pad->GetLocalSolderMaskMargin().value(), 200000 );
                }
            }
        }
    }

    BOOST_REQUIRE( padWithFootprintMargin != nullptr );
    BOOST_REQUIRE( padWithNoMargin != nullptr );
    BOOST_REQUIRE( padWithOwnMargin != nullptr );

    // Test GetSolderMaskExpansion which uses the DRC engine to evaluate the constraint

    // Pad in footprint with solder mask margin should use footprint's margin (0.1mm = 100000 IU)
    int expansionWithFpMargin = padWithFootprintMargin->GetSolderMaskExpansion( F_Mask );
    BOOST_CHECK_EQUAL( expansionWithFpMargin, 100000 );

    // Pad in footprint without solder mask margin should use board default (0.05mm = 50000 IU)
    int expansionNoMargin = padWithNoMargin->GetSolderMaskExpansion( F_Mask );
    BOOST_CHECK_EQUAL( expansionNoMargin, 50000 );

    // Pad with its own solder mask margin should use pad's margin (0.2mm = 200000 IU),
    // overriding the footprint's margin
    int expansionWithPadMargin = padWithOwnMargin->GetSolderMaskExpansion( F_Mask );
    BOOST_CHECK_EQUAL( expansionWithPadMargin, 200000 );
}


BOOST_FIXTURE_TEST_CASE( SolderMaskExpansionPerformance, DRC_SOLDER_MASK_EXPANSION_TEST_FIXTURE )
{
    // Verify that GetSolderMaskExpansion is fast when no custom DRC rules exist.
    // Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23213
    //
    // Before the fix, GetSolderMaskExpansion called EvalRules for every item even when no
    // custom rules existed, causing a 10-14x DRC slowdown vs KiCad 9.

    KI_TEST::LoadBoard( m_settingsManager, "stonehenge", m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.m_DRCEngine->InitEngine( wxFileName() );

    BOOST_REQUIRE( !bds.m_DRCEngine->HasRulesForConstraintType( SOLDER_MASK_EXPANSION_CONSTRAINT ) );

    // Collect all items that would be queried during the solder mask test
    std::vector<PAD*>       pads;
    std::vector<PCB_TRACK*> tracks;
    std::vector<PCB_SHAPE*> shapes;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        for( PAD* pad : fp->Pads() )
            pads.push_back( pad );

        for( BOARD_ITEM* item : fp->GraphicalItems() )
        {
            if( item->Type() == PCB_SHAPE_T )
                shapes.push_back( static_cast<PCB_SHAPE*>( item ) );
        }
    }

    for( PCB_TRACK* track : m_board->Tracks() )
        tracks.push_back( track );

    for( BOARD_ITEM* item : m_board->Drawings() )
    {
        if( item->Type() == PCB_SHAPE_T )
            shapes.push_back( static_cast<PCB_SHAPE*>( item ) );
    }

    // Simulate the access pattern from the solder mask bridge test: call GetSolderMaskExpansion
    // many times for each item (once per potential collision pair).
    const int iterations = 1000;

    long long msecs = KI_TEST::ProcessCpuMsOf(
            [&]()
            {
                for( int i = 0; i < iterations; ++i )
                {
                    for( PAD* pad : pads )
                        pad->GetSolderMaskExpansion( F_Mask );

                    for( PCB_TRACK* track : tracks )
                        track->GetSolderMaskExpansion();

                    for( PCB_SHAPE* shape : shapes )
                        shape->GetSolderMaskExpansion();
                }
            } );

    int totalCalls = iterations * ( pads.size() + tracks.size() + shapes.size() );

    BOOST_TEST_MESSAGE( wxString::Format( "%d calls to GetSolderMaskExpansion took %lld ms "
                                          "(%0.0f ns/call)",
                                          totalCalls, msecs, msecs * 1e6 / totalCalls ) );

    // Sanitizer instrumentation changes execution cost, not the lookup contract
#if !defined( KICAD_SANITIZE_THREADS ) && !defined( KICAD_SANITIZE_ADDRESS )
    // With the fix (direct property lookup), this should be well under 100ms.
    // Without the fix (EvalRules for every call), this was ~500ms+ even in debug builds.
    // Use a generous threshold to avoid flakiness on slow CI machines.
    if( KI_TEST::TimingBoundsApply() )
    {
        BOOST_CHECK_MESSAGE( msecs < 500,
                             wxString::Format( "GetSolderMaskExpansion too slow: %lld ms for %d calls", msecs,
                                               totalCalls ) );
    }
#endif
}


struct SILK_MASK_EXPANSION_FIXTURE
{
    SILK_MASK_EXPANSION_FIXTURE() :
            m_board( std::make_unique<BOARD>() )
    {
        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

        bds.m_SolderMaskExpansion = pcbIUScale.mmToIU( 0.1 );
        bds.m_SolderMaskMinWidth = 0;
        bds.m_TentViasFront = false;
        bds.m_TentViasBack = false;

        FOOTPRINT* footprint = new FOOTPRINT( m_board.get() );
        m_board->Add( footprint );

        PAD* pad = new PAD( footprint );
        pad->SetAttribute( PAD_ATTRIB::PTH );
        pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
        pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1.0 ), pcbIUScale.mmToIU( 1.0 ) ) );
        pad->SetPrimaryDrillSize( VECTOR2I( pcbIUScale.mmToIU( 0.5 ), pcbIUScale.mmToIU( 0.5 ) ) );
        pad->SetLayerSet( LSET( { F_Cu, B_Cu, F_Mask, B_Mask } ) );
        pad->SetPosition( VECTOR2I( 0, 0 ) );
        footprint->Add( pad );

        PCB_VIA* via = new PCB_VIA( m_board.get() );
        via->SetLayerPair( F_Cu, B_Cu );
        via->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 10.0 ), 0 ) );
        via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.8 ) );
        via->SetDrill( pcbIUScale.mmToIU( 0.4 ) );
        m_board->Add( via );

        m_board->BuildConnectivity();

        std::shared_ptr<DRC_ENGINE> engine = std::make_shared<DRC_ENGINE>( m_board.get(), &bds );
        engine->InitEngine( wxFileName() );
        bds.m_DRCEngine = engine;
    }

    void AddSilkLine( double aFromMM, double aToMM, double aOffsetMM )
    {
        PCB_SHAPE* line = new PCB_SHAPE( m_board.get(), SHAPE_T::SEGMENT );
        int        y = pcbIUScale.mmToIU( aOffsetMM );

        line->SetLayer( F_SilkS );
        line->SetStart( VECTOR2I( pcbIUScale.mmToIU( aFromMM ), y ) );
        line->SetEnd( VECTOR2I( pcbIUScale.mmToIU( aToMM ), y ) );
        line->SetWidth( pcbIUScale.mmToIU( 0.15 ) );
        m_board->Add( line );
    }

    int CountMaskViolations()
    {
        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
        int                    count = 0;

        for( int code = 0; code < DRCE_LAST; ++code )
            bds.m_DRCSeverities[code] = SEVERITY::RPT_SEVERITY_IGNORE;

        bds.m_DRCSeverities[DRCE_SILK_MASK_CLEARANCE] = SEVERITY::RPT_SEVERITY_ERROR;

        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                     const std::function<void( PCB_MARKER* )>& )
                {
                    if( aItem->GetErrorCode() == DRCE_SILK_MASK_CLEARANCE )
                        ++count;
                } );

        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );
        bds.m_DRCEngine->ClearViolationHandler();

        return count;
    }

    std::unique_ptr<BOARD> m_board;
};


BOOST_FIXTURE_TEST_CASE( SilkInsideViaMaskOpeningIsReported, SILK_MASK_EXPANSION_FIXTURE )
{
    AddSilkLine( 8.0, 12.0, -0.525 );

    BOOST_CHECK_MESSAGE( CountMaskViolations() == 1, "silk clear of the via copper but inside its mask opening was not "
                                                     "reported" );
}


BOOST_FIXTURE_TEST_CASE( SilkInsidePadMaskOpeningIsReported, SILK_MASK_EXPANSION_FIXTURE )
{
    AddSilkLine( -2.0, 2.0, -0.625 );

    BOOST_CHECK_MESSAGE( CountMaskViolations() == 1, "silk clear of the pad copper but inside its mask opening was not "
                                                     "reported" );
}


BOOST_FIXTURE_TEST_CASE( SilkOutsidePadMaskOpeningIsNotReported, SILK_MASK_EXPANSION_FIXTURE )
{
    AddSilkLine( -2.0, 2.0, 0.75 );

    BOOST_CHECK_MESSAGE( CountMaskViolations() == 0, "silk clear of the pad mask opening was reported" );
}


static const char* PADS_ONLY_RULE = "(version 1)"
                                    "(rule pads (constraint solder_mask_expansion (opt 0mm))"
                                    "           (condition \"A.Type == 'Pad'\"))";


struct MASK_EXPANSION_RULE_FIXTURE
{
    MASK_EXPANSION_RULE_FIXTURE() :
            m_tempDir( "kicad_qa_mask_rules" ),
            m_board( std::make_unique<BOARD>() )
    {
        m_board->GetDesignSettings().m_SolderMaskExpansion = pcbIUScale.mmToIU( 0.05 );

        m_via = new PCB_VIA( m_board.get() );
        m_via->SetLayerPair( F_Cu, B_Cu );
        m_via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
        m_via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
        m_board->Add( m_via );

        m_track = new PCB_TRACK( m_board.get() );
        m_track->SetLayer( F_Cu );
        m_track->SetWidth( pcbIUScale.mmToIU( 0.6 ) );
        m_track->SetHasSolderMask( true );
        m_board->Add( m_track );

        m_shape = new PCB_SHAPE( m_board.get(), SHAPE_T::SEGMENT );
        m_shape->SetLayer( F_Cu );
        m_shape->SetWidth( pcbIUScale.mmToIU( 0.6 ) );
        m_shape->SetHasSolderMask( true );
        m_board->Add( m_shape );
    }

    void LoadRules( const char* aRules )
    {
        wxString path = m_tempDir.ChildPathStr( "rules.kicad_dru" );

        std::ofstream( path.ToStdString() ) << aRules;

        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

        bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( m_board.get(), &bds );
        bds.m_DRCEngine->InitEngine( wxFileName( path ) );

        BOOST_REQUIRE( bds.m_DRCEngine->HasRulesForConstraintType( SOLDER_MASK_EXPANSION_CONSTRAINT ) );
    }

    KI_TEST::SCOPED_TEMP_DIR m_tempDir;
    std::unique_ptr<BOARD>   m_board;
    PCB_VIA*                 m_via;
    PCB_TRACK*               m_track;
    PCB_SHAPE*               m_shape;
};


BOOST_FIXTURE_TEST_CASE( ViaFollowsMatchingMaskExpansionRule, MASK_EXPANSION_RULE_FIXTURE )
{
    LoadRules( "(version 1)"
               "(rule vias (constraint solder_mask_expansion (opt 0mm))"
               "           (condition \"A.Type == 'Via'\"))" );

    BOOST_CHECK_EQUAL( m_via->GetSolderMaskExpansion(), 0 );
}


BOOST_FIXTURE_TEST_CASE( ViaFollowsUnconditionedMaskExpansionRule, MASK_EXPANSION_RULE_FIXTURE )
{
    LoadRules( "(version 1)(rule all (constraint solder_mask_expansion (opt 0.2mm)))" );

    BOOST_CHECK_EQUAL( m_via->GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.2 ) );
}


BOOST_FIXTURE_TEST_CASE( ViaKeepsBoardMaskExpansionWhenNoRuleMatches, MASK_EXPANSION_RULE_FIXTURE )
{
    LoadRules( PADS_ONLY_RULE );

    BOOST_CHECK_EQUAL( m_via->GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.05 ) );
}


BOOST_FIXTURE_TEST_CASE( ViaKeepsBoardMaskExpansionWithNoRules, MASK_EXPANSION_RULE_FIXTURE )
{
    BOOST_CHECK_EQUAL( m_via->GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.05 ) );
}


BOOST_FIXTURE_TEST_CASE( ViaMaskExpansionCannotInvertTheOpening, MASK_EXPANSION_RULE_FIXTURE )
{
    LoadRules( "(version 1)(rule neg (constraint solder_mask_expansion (opt -9mm)))" );

    BOOST_CHECK_EQUAL( m_via->GetSolderMaskExpansion(), -pcbIUScale.mmToIU( 0.6 ) / 2 );
}


BOOST_FIXTURE_TEST_CASE( TrackAndShapeKeepBoardMaskExpansionWhenNoRuleMatches, MASK_EXPANSION_RULE_FIXTURE )
{
    LoadRules( PADS_ONLY_RULE );

    BOOST_CHECK_EQUAL( m_track->GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.05 ) );
    BOOST_CHECK_EQUAL( m_shape->GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.05 ) );
}


BOOST_FIXTURE_TEST_CASE( TrackAndShapeKeepBoardMaskExpansionWithNoRules, MASK_EXPANSION_RULE_FIXTURE )
{
    BOOST_CHECK_EQUAL( m_track->GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.05 ) );
    BOOST_CHECK_EQUAL( m_shape->GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.05 ) );
}


BOOST_FIXTURE_TEST_CASE( TrackFollowsMatchingMaskExpansionRule, MASK_EXPANSION_RULE_FIXTURE )
{
    LoadRules( "(version 1)"
               "(rule tracks (constraint solder_mask_expansion (opt 0.2mm))"
               "             (condition \"A.Type == 'Track'\"))" );

    BOOST_CHECK_EQUAL( m_track->GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.2 ) );
}


BOOST_FIXTURE_TEST_CASE( TrackLocalMaskMarginWinsOverBoardSetting, MASK_EXPANSION_RULE_FIXTURE )
{
    m_track->SetLocalSolderMaskMargin( pcbIUScale.mmToIU( 0.1 ) );

    BOOST_CHECK_EQUAL( m_track->GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.1 ) );
}


BOOST_AUTO_TEST_CASE( BoardlessItemsKeepTheirLocalMaskMargin )
{
    PCB_TRACK track( nullptr );

    track.SetLayer( F_Cu );
    track.SetWidth( pcbIUScale.mmToIU( 0.6 ) );
    track.SetLocalSolderMaskMargin( pcbIUScale.mmToIU( 0.1 ) );

    BOOST_CHECK_EQUAL( track.GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.1 ) );

    FOOTPRINT  footprint( nullptr );
    PCB_SHAPE* shape = new PCB_SHAPE( &footprint, SHAPE_T::SEGMENT );

    shape->SetLayer( F_Cu );
    shape->SetWidth( pcbIUScale.mmToIU( 0.6 ) );
    shape->SetLocalSolderMaskMargin( pcbIUScale.mmToIU( 0.1 ) );
    footprint.Add( shape );

    BOOST_REQUIRE( shape->GetBoard() == nullptr );
    BOOST_CHECK_EQUAL( shape->GetSolderMaskExpansion(), pcbIUScale.mmToIU( 0.1 ) );
}


static int polygonHeight( const BOARD_ITEM& aItem, PCB_LAYER_ID aLayer, int aClearance )
{
    SHAPE_POLY_SET poly;

    aItem.TransformShapeToPolygon( poly, aLayer, aClearance, ARC_HIGH_DEF, ERROR_OUTSIDE );

    return poly.BBox().GetHeight();
}


BOOST_FIXTURE_TEST_CASE( MaskPolygonAddsNoExpansionOfItsOwn, MASK_EXPANSION_RULE_FIXTURE )
{
    m_track->SetStart( VECTOR2I( 0, 0 ) );
    m_track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 5 ), 0 ) );

    BOOST_CHECK_EQUAL( polygonHeight( *m_track, F_Mask, 0 ), polygonHeight( *m_track, F_Cu, 0 ) );
    BOOST_CHECK_EQUAL( polygonHeight( *m_via, F_Mask, 0 ), polygonHeight( *m_via, F_Cu, 0 ) );

    PCB_ARC arc( m_board.get() );

    arc.SetLayer( F_Cu );
    arc.SetWidth( pcbIUScale.mmToIU( 0.6 ) );
    arc.SetStart( VECTOR2I( 0, 0 ) );
    arc.SetMid( VECTOR2I( pcbIUScale.mmToIU( 2.5 ), pcbIUScale.mmToIU( 1 ) ) );
    arc.SetEnd( VECTOR2I( pcbIUScale.mmToIU( 5 ), 0 ) );
    arc.SetHasSolderMask( true );

    BOOST_CHECK_EQUAL( polygonHeight( arc, F_Mask, 0 ), polygonHeight( arc, F_Cu, 0 ) );
}


BOOST_FIXTURE_TEST_CASE( MaskPolygonGrowsByTheCallersClearance, MASK_EXPANSION_RULE_FIXTURE )
{
    m_track->SetStart( VECTOR2I( 0, 0 ) );
    m_track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 5 ), 0 ) );

    const int expansion = m_track->GetSolderMaskExpansion();

    BOOST_REQUIRE_EQUAL( expansion, pcbIUScale.mmToIU( 0.05 ) );

    BOOST_CHECK_EQUAL( polygonHeight( *m_track, F_Mask, expansion ),
                       polygonHeight( *m_track, F_Cu, 0 ) + 2 * expansion );
}


BOOST_FIXTURE_TEST_CASE( ViaMaskExpansionResolvesThroughATrackPointer, MASK_EXPANSION_RULE_FIXTURE )
{
    LoadRules( "(version 1)(rule neg (constraint solder_mask_expansion (opt -0.25mm)))" );

    const PCB_TRACK* asTrack = m_via;

    BOOST_CHECK_EQUAL( asTrack->GetSolderMaskExpansion(), m_via->GetSolderMaskExpansion() );
}


// Collects everything the painter asks the canvas to fill, so the drawn aperture can be
// measured the way the user measures it on screen.
class MASK_RECORDING_GAL : public KIGFX::GAL
{
public:
    MASK_RECORDING_GAL( KIGFX::GAL_DISPLAY_OPTIONS& aOptions ) :
            KIGFX::GAL( aOptions )
    {
    }

    void DrawPolygon( const SHAPE_POLY_SET& aPolySet, bool aStrokeTriangulation = false ) override
    {
        m_drawn.Append( aPolySet );
    }

    void DrawPolygon( const SHAPE_LINE_CHAIN& aChain ) override { m_drawn.AddOutline( aChain ); }

    void DrawSegment( const VECTOR2D& aStart, const VECTOR2D& aEnd, double aWidth ) override
    {
        if( aWidth <= 0 )
            return;

        TransformOvalToPolygon( m_drawn, VECTOR2I( aStart ), VECTOR2I( aEnd ), KiROUND( aWidth ), ARC_HIGH_DEF,
                                ERROR_OUTSIDE );
    }

    BOX2I Aperture()
    {
        m_drawn.Simplify();
        return m_drawn.BBox();
    }

private:
    SHAPE_POLY_SET m_drawn;
};


struct PAINTED_MASK_APERTURE_FIXTURE
{
    PAINTED_MASK_APERTURE_FIXTURE() :
            m_footprint( new FOOTPRINT( &m_board ) )
    {
        m_board.Add( m_footprint );
    }

    PAD* AddPad( PAD_SHAPE aShape, const VECTOR2I& aSize )
    {
        PAD* pad = new PAD( m_footprint );

        pad->SetAttribute( PAD_ATTRIB::SMD );
        pad->SetLayerSet( LSET( { F_Cu, F_Mask, F_Paste } ) );
        pad->SetShape( PADSTACK::ALL_LAYERS, aShape );
        pad->SetSize( PADSTACK::ALL_LAYERS, aSize );
        m_footprint->Add( pad );

        return pad;
    }

    void SetExpansion( double aMillimetres )
    {
        m_board.GetDesignSettings().m_SolderMaskExpansion = pcbIUScale.mmToIU( aMillimetres );
    }

    // The plotted aperture is the one the fabricator gets.
    BOX2I PlottedAperture( const PAD* aPad )
    {
        SHAPE_POLY_SET poly;

        aPad->TransformShapeToPolygon( poly, F_Mask, aPad->GetSolderMaskExpansion( F_Mask ), ARC_HIGH_DEF,
                                       ERROR_INSIDE );

        return poly.BBox();
    }

    BOX2I PaintedAperture( const PAD* aPad )
    {
        KIGFX::GAL_DISPLAY_OPTIONS options;
        MASK_RECORDING_GAL         gal( options );
        KIGFX::PCB_PAINTER         painter( &gal, FRAME_PCB_EDITOR );

        painter.Draw( aPad, F_Mask );

        return gal.Aperture();
    }

    BOARD      m_board;
    FOOTPRINT* m_footprint;
};


static void checkApertures( const wxString& aWhat, const BOX2I& aPainted, const BOX2I& aPlotted )
{
    // The painter rounds corners with segments, so the measurement needs a little slack.
    const int tolerance = pcbIUScale.mmToIU( 0.02 );

    BOOST_CHECK_MESSAGE( std::abs( aPainted.GetWidth() - aPlotted.GetWidth() ) <= tolerance
                                 && std::abs( aPainted.GetHeight() - aPlotted.GetHeight() ) <= tolerance,
                         aWhat << ": painted " << aPainted.GetWidth() / (double) pcbIUScale.IU_PER_MM << " x "
                               << aPainted.GetHeight() / (double) pcbIUScale.IU_PER_MM << " mm, plotted "
                               << aPlotted.GetWidth() / (double) pcbIUScale.IU_PER_MM << " x "
                               << aPlotted.GetHeight() / (double) pcbIUScale.IU_PER_MM << " mm" );
}


BOOST_FIXTURE_TEST_CASE( PaintedPadMaskApertureMatchesThePlot, PAINTED_MASK_APERTURE_FIXTURE )
{
    SetExpansion( 0.5 );

    struct CASE
    {
        const char* m_name;
        PAD_SHAPE   m_shape;
        double      m_w;
        double      m_h;
    };

    const CASE cases[] = {
        { "rectangle", PAD_SHAPE::RECTANGLE, 3.0, 3.0 },
        { "circle", PAD_SHAPE::CIRCLE, 3.0, 3.0 },
        { "oval", PAD_SHAPE::OVAL, 4.0, 2.0 },
        { "roundrect", PAD_SHAPE::ROUNDRECT, 4.0, 2.5 },
    };

    for( const CASE& c : cases )
    {
        PAD* pad = AddPad( c.m_shape, VECTOR2I( pcbIUScale.mmToIU( c.m_w ), pcbIUScale.mmToIU( c.m_h ) ) );

        if( c.m_shape == PAD_SHAPE::ROUNDRECT )
            pad->SetRoundRectRadiusRatio( PADSTACK::ALL_LAYERS, 0.25 );

        checkApertures( c.m_name, PaintedAperture( pad ), PlottedAperture( pad ) );
    }
}


BOOST_FIXTURE_TEST_CASE( PaintedPadMaskApertureMatchesThePlotWhenNegative, PAINTED_MASK_APERTURE_FIXTURE )
{
    SetExpansion( -0.3 );

    PAD* pad = AddPad( PAD_SHAPE::ROUNDRECT, VECTOR2I( pcbIUScale.mmToIU( 4.0 ), pcbIUScale.mmToIU( 2.0 ) ) );
    pad->SetRoundRectRadiusRatio( PADSTACK::ALL_LAYERS, 0.25 );

    checkApertures( "negative roundrect", PaintedAperture( pad ), PlottedAperture( pad ) );
}


BOOST_FIXTURE_TEST_CASE( PaintedPadMaskApertureMatchesThePlotForCustomPads, PAINTED_MASK_APERTURE_FIXTURE )
{
    SetExpansion( 0.5 );

    PAD* pad = AddPad( PAD_SHAPE::CUSTOM, VECTOR2I( pcbIUScale.mmToIU( 2.0 ), pcbIUScale.mmToIU( 2.0 ) ) );
    pad->SetAnchorPadShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::RECTANGLE );

    SHAPE_POLY_SET primitive;

    primitive.NewOutline();
    primitive.Append( pcbIUScale.mmToIU( -2.5 ), pcbIUScale.mmToIU( -1.5 ) );
    primitive.Append( pcbIUScale.mmToIU( 2.5 ), pcbIUScale.mmToIU( -1.5 ) );
    primitive.Append( pcbIUScale.mmToIU( 2.5 ), pcbIUScale.mmToIU( 1.5 ) );
    primitive.Append( pcbIUScale.mmToIU( -2.5 ), pcbIUScale.mmToIU( 1.5 ) );
    pad->AddPrimitivePoly( PADSTACK::ALL_LAYERS, primitive, 0, true );

    checkApertures( "custom", PaintedAperture( pad ), PlottedAperture( pad ) );
}
