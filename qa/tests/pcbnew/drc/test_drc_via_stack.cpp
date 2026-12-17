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

#include <fstream>
#include <memory>

#include <wx/filename.h>

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_file_utils.h>

#include <board.h>
#include <board_design_settings.h>
#include <board_stackup_manager/board_stackup.h>
#include <board_stackup_manager/stackup_predefined_prms.h>
#include <common.h>
#include <footprint.h>
#include <lset.h>
#include <pad.h>
#include <padstack.h>
#include <pcb_track.h>
#include <generators/pcb_via_stack.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <drc/drc_rule_parser.h>
#include <pcbnew_utils/board_test_utils.h>
#include <reporter.h>
#include <settings/settings_manager.h>
#include <widgets/report_severity.h>


struct VIA_STACK_DRC_FIXTURE
{
    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;

    int m_malformedSpans = 0;
    int m_notFilled = 0;
    int m_depth = 0;
    int m_aspect = 0;
    int m_crossesCore = 0;
    int m_spansDielectrics = 0;

    wxString m_spanMessage;

    std::vector<int> m_ignored;

    wxFileName m_rulePath;

    // The temp dir has to outlive run(), so it is kept here rather than in each test.
    std::unique_ptr<KI_TEST::SCOPED_TEMP_DIR> m_ruleDir;

    // The limits these checks read come from rules, so a test states them the way a user would.
    void setRule( const std::string& aConstraint, const std::string& aCondition = "",
                  const std::string& aSeverity = "" )
    {
        m_ruleDir = std::make_unique<KI_TEST::SCOPED_TEMP_DIR>( "microvia_rule" );

        wxFileName rulePath( m_ruleDir->PathStr(), "test.kicad_dru" );

        {
            std::ofstream dru( rulePath.GetFullPath().ToStdString() );
            dru << "(version 1)\n"
                << "(rule \"via stack limits\"\n";

            if( !aCondition.empty() )
                dru << "    (condition \"" << aCondition << "\")\n";

            if( !aSeverity.empty() )
                dru << "    (severity " << aSeverity << ")\n";

            dru << "    (constraint " << aConstraint << ")\n"
                << ")\n";
        }

        m_rulePath = rulePath;
    }

    void buildBoard( int aCopperLayers )
    {
        m_board = std::make_unique<BOARD>();
        m_board->SetCopperLayerCount( aCopperLayers );
        m_board->SetEnabledLayers( LSET::AllCuMask( aCopperLayers ) | LSET::AllTechMask() );

        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
        bds.SetCopperLayerCount( aCopperLayers );
        bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, aCopperLayers );
        bds.m_HasStackup = true;
    }


    // The default stackup alternates core and prepreg, which a case about laser drilling
    // has to override.
    void makeBuildUpStackup()
    {
        for( BOARD_STACKUP_ITEM* item : m_board->GetDesignSettings().GetStackupDescriptor().GetList() )
        {
            if( item->GetType() == BS_ITEM_TYPE_DIELECTRIC )
                item->SetTypeName( KEY_PREPREG );
        }
    }


    // Cases whose subject is the stackup still build their board here: a
    // synthesized stackup is not written to the board file, so a fixture would
    // come back with no thicknesses and quietly test something else.
    //
    // Each case's board is stored under drc_via_stack/ named after the test case,
    // so a renamed case fails loudly here rather than silently reading the wrong
    // board.  Via stacks do not exist in v10, so these fixtures are written by
    // the development build.
    void loadBoard()
    {
        const std::string boardName = boost::unit_test::framework::current_test_case().p_name.get();

        m_board = KI_TEST::RequireBoardFromPcbnewQAData( "drc_via_stack/" + boardName + ".kicad_pcb" );
    }


    void run()
    {
        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

        if( !bds.m_DRCEngine )
            bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( m_board.get(), &bds );

        bds.m_DRCEngine->InitEngine( m_rulePath );

        for( int code = DRCE_FIRST; code <= DRCE_LAST; ++code )
            bds.m_DRCSeverities[code] = SEVERITY::RPT_SEVERITY_IGNORE;

        bds.m_DRCSeverities[DRCE_MALFORMED_MICROVIA_STACK_SPAN] = SEVERITY::RPT_SEVERITY_ERROR;
        bds.m_DRCSeverities[DRCE_MICROVIA_STACK_NOT_FILLED] = SEVERITY::RPT_SEVERITY_ERROR;
        bds.m_DRCSeverities[DRCE_MICROVIA_STACK_DEPTH] = SEVERITY::RPT_SEVERITY_ERROR;
        bds.m_DRCSeverities[DRCE_HOLE_ASPECT_RATIO] = SEVERITY::RPT_SEVERITY_ERROR;
        bds.m_DRCSeverities[DRCE_MICROVIA_CROSSES_CORE] = SEVERITY::RPT_SEVERITY_WARNING;
        bds.m_DRCSeverities[DRCE_MICROVIA_SPANS_DIELECTRICS] = SEVERITY::RPT_SEVERITY_WARNING;

        for( int code : m_ignored )
            bds.m_DRCSeverities[code] = SEVERITY::RPT_SEVERITY_IGNORE;

        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int,
                     const std::function<void( PCB_MARKER* )>& )
                {
                    switch( aItem->GetErrorCode() )
                    {
                    case DRCE_MALFORMED_MICROVIA_STACK_SPAN: m_malformedSpans++; break;
                    case DRCE_MICROVIA_STACK_NOT_FILLED: m_notFilled++; break;
                    case DRCE_MICROVIA_STACK_DEPTH: m_depth++; break;
                    case DRCE_HOLE_ASPECT_RATIO: m_aspect++; break;
                    case DRCE_MICROVIA_CROSSES_CORE: m_crossesCore++; break;
                    case DRCE_MICROVIA_SPANS_DIELECTRICS:
                        m_spansDielectrics++;
                        m_spanMessage = aItem->GetErrorMessage( false );
                        break;
                    default: break;
                    }
                } );

        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );
        bds.m_DRCEngine->ClearViolationHandler();
    }
};


static const VECTOR2I VIA_POS( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) );


static PCB_VIA* makeMicrovia( BOARD* aBoard, const VECTOR2I& aPos, PCB_LAYER_ID aTop, PCB_LAYER_ID aBottom,
                              bool aFilled )
{
    PCB_VIA* via = new PCB_VIA( aBoard );
    via->SetViaType( VIATYPE::MICROVIA );
    via->SetLayerPair( aTop, aBottom );
    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.3 ) );
    via->SetDrill( pcbIUScale.mmToIU( 0.15 ) );
    via->SetPosition( aPos );
    via->Padstack().Drill().is_filled = aFilled;
    aBoard->Add( via );

    return via;
}


static PCB_VIA* makeVia( BOARD* aBoard, const VECTOR2I& aPos, VIATYPE aType, PCB_LAYER_ID aTop, PCB_LAYER_ID aBottom,
                         int aDrill )
{
    PCB_VIA* via = new PCB_VIA( aBoard );
    via->SetViaType( aType );
    via->SetLayerPair( aTop, aBottom );
    via->SetWidth( PADSTACK::ALL_LAYERS, aDrill + pcbIUScale.mmToIU( 0.2 ) );
    via->SetDrill( aDrill );
    via->SetPosition( aPos );
    aBoard->Add( via );

    return via;
}


static PAD* makePthPad( BOARD* aBoard, const VECTOR2I& aPos, const VECTOR2I& aDrill )
{
    FOOTPRINT* footprint = new FOOTPRINT( aBoard );
    footprint->SetPosition( aPos );
    aBoard->Add( footprint );

    PAD* pad = new PAD( footprint );
    pad->SetAttribute( PAD_ATTRIB::PTH );
    pad->SetLayerSet( PAD::PTHMask() );
    pad->SetPosition( aPos );
    pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::OVAL );
    pad->SetSize( PADSTACK::ALL_LAYERS, aDrill + VECTOR2I( pcbIUScale.mmToIU( 0.3 ), pcbIUScale.mmToIU( 0.3 ) ) );
    pad->SetDrillShape( aDrill.x == aDrill.y ? PAD_DRILL_SHAPE::CIRCLE : PAD_DRILL_SHAPE::OBLONG );
    pad->SetDrillSize( aDrill );
    footprint->Add( pad );

    return pad;
}


static PCB_VIA_STACK* makeStack( BOARD* aBoard, PCB_LAYER_ID aStart, PCB_LAYER_ID aEnd )
{
    PCB_VIA_STACK* stack = new PCB_VIA_STACK( aBoard, F_Cu );
    stack->SetStartLayer( aStart );
    stack->SetEndLayer( aEnd );
    stack->SetStyle( VIA_STACK_STYLE::STACKED );
    aBoard->Add( stack );

    return stack;
}


BOOST_AUTO_TEST_SUITE( DRCViaStack )


BOOST_FIXTURE_TEST_CASE( GoodStackNoViolations, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 4 );
    bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, 4 );
    bds.m_HasStackup = true;
    setRule( "hole_aspect_ratio (max 1.0)" );

    for( BOARD_STACKUP_ITEM* item : bds.GetStackupDescriptor().GetList() )
    {
        if( item->GetType() != BS_ITEM_TYPE_DIELECTRIC )
            continue;

        item->SetThickness( pcbIUScale.mmToIU( 0.1 ) );
        item->SetTypeName( KEY_PREPREG );
    }

    PCB_VIA_STACK* stack = makeStack( m_board.get(), F_Cu, In2_Cu );
    stack->SetViaSize( pcbIUScale.mmToIU( 0.3 ) );
    stack->SetViaDrill( pcbIUScale.mmToIU( 0.15 ) );
    stack->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ) );
    stack->Regenerate( m_board.get(), nullptr );

    run();

    BOOST_CHECK_EQUAL( m_malformedSpans, 0 );
    BOOST_CHECK_EQUAL( m_notFilled, 0 );
    BOOST_CHECK_EQUAL( m_depth, 0 );
    BOOST_CHECK_EQUAL( m_aspect, 0 );
    BOOST_CHECK_EQUAL( m_crossesCore, 0 );
}


BOOST_FIXTURE_TEST_CASE( StackNotTilingItsSpanReported, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_malformedSpans, 1 );
}


BOOST_FIXTURE_TEST_CASE( DuplicateHopReported, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    VECTOR2I pos( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) );

    PCB_VIA_STACK* stack = makeStack( m_board.get(), F_Cu, In2_Cu );
    stack->SetViaSize( pcbIUScale.mmToIU( 0.3 ) );
    stack->SetViaDrill( pcbIUScale.mmToIU( 0.15 ) );
    stack->SetPosition( pos );
    stack->Regenerate( m_board.get(), nullptr );

    stack->AddItem( makeMicrovia( m_board.get(), pos, F_Cu, In1_Cu, true ) );

    run();

    BOOST_CHECK_EQUAL( m_malformedSpans, 1 );
}


BOOST_FIXTURE_TEST_CASE( UnfilledInnerHopReported, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_malformedSpans, 0 );
    BOOST_CHECK_EQUAL( m_notFilled, 1 );
}


BOOST_FIXTURE_TEST_CASE( StackTooDeepReported, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    setRule( "microvia_stack_depth (max 1)" );

    run();

    BOOST_CHECK_EQUAL( m_malformedSpans, 0 );
    BOOST_CHECK_EQUAL( m_depth, 1 );
}


BOOST_FIXTURE_TEST_CASE( LooseStackedMicroviasReportNotFilled, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_notFilled, 1 );
}


BOOST_FIXTURE_TEST_CASE( LooseStackedMicroviasReportDepth, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    setRule( "microvia_stack_depth (max 2)" );

    run();

    BOOST_CHECK_EQUAL( m_depth, 1 );
}


// Two microvias sharing an x,y but not touching are two structures, not one three deep.
BOOST_FIXTURE_TEST_CASE( CoaxialButSeparatedMicroviasAreNotOneStack, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    setRule( "microvia_stack_depth (max 1)" );

    run();

    BOOST_CHECK_EQUAL( m_depth, 0 );
    BOOST_CHECK_EQUAL( m_notFilled, 0 );
}


// A generator stack must be judged once, not once as a generator and again as loose geometry.
BOOST_FIXTURE_TEST_CASE( GeneratorStackIsNotReportedTwice, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_notFilled, 2 );
}


// A hair of offset must not split one structure into two. The upper via still lands on the one
// below, so both rules still apply.
BOOST_FIXTURE_TEST_CASE( OverlappingButOffsetMicroviasAreOneStructure, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_notFilled, 1 );
}


// A real stagger clears the via below, so the fill rule does not apply to it.
BOOST_FIXTURE_TEST_CASE( ClearOfTheViaBelowIsAStaggerNotAStack, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_notFilled, 0 );
    BOOST_CHECK_EQUAL( m_depth, 0 );
}


// IPC-6012 requires the hops of a stacked microvia to be filled. That applies to the whole
// structure and not only to the ones carrying another hop.
BOOST_FIXTURE_TEST_CASE( EveryHopOfAStackMustBeFilled, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_notFilled, 2 );
}


// A lone microvia carries nothing, so it may be unfilled.
BOOST_FIXTURE_TEST_CASE( ALoneMicroviaMayBeUnfilled, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_notFilled, 0 );
}


// IPC-2226 caps a microvia at 1:1. A default 6 layer stackup has dielectrics far thicker than a
// 0.1 mm hole, so a microvia across one is well outside that.
BOOST_FIXTURE_TEST_CASE( MicroviaTooDeepForItsDiameterIsReported, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 6 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 6 ) | LSET::AllTechMask() );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 6 );
    bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, 6 );
    bds.m_HasStackup = true;
    setRule( "hole_aspect_ratio (max 1.0)" );

    makeMicrovia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), F_Cu, In1_Cu, true );

    run();

    BOOST_CHECK_EQUAL( m_aspect, 1 );
}


// With no limit set the check says nothing, however thick the dielectric.
BOOST_FIXTURE_TEST_CASE( AspectRatioIsSilentWithoutALimit, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 6 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 6 ) | LSET::AllTechMask() );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 6 );
    bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, 6 );
    bds.m_HasStackup = true;


    makeMicrovia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), F_Cu, In1_Cu, true );

    run();

    BOOST_CHECK_EQUAL( m_aspect, 0 );

    // The same via violates once a limit exists, so the silence came from the missing limit.
    m_aspect = 0;
    setRule( "hole_aspect_ratio (max 1.0)" );

    run();

    BOOST_CHECK_EQUAL( m_aspect, 1 );
}


// The aspect ratio check is independent of the other three, so silencing them must not
// silence it.
BOOST_FIXTURE_TEST_CASE( AspectRatioSurvivesTheOtherChecksBeingIgnored, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 6 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 6 ) | LSET::AllTechMask() );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 6 );
    bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, 6 );
    bds.m_HasStackup = true;
    setRule( "hole_aspect_ratio (max 1.0)" );

    m_ignored = { DRCE_MALFORMED_MICROVIA_STACK_SPAN, DRCE_MICROVIA_STACK_NOT_FILLED, DRCE_MICROVIA_STACK_DEPTH };

    makeMicrovia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), F_Cu, In1_Cu, true );

    run();

    BOOST_CHECK_EQUAL( m_aspect, 1 );
}


BOOST_FIXTURE_TEST_CASE( AspectRatioFallsBackToTheDefaultStackup, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    BOOST_REQUIRE( m_board->GetDesignSettings().GetStackupDescriptor().GetList().empty() );

    setRule( "hole_aspect_ratio (max 0.5)" );

    VECTOR2I at( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) );
    makeMicrovia( m_board.get(), at, F_Cu, In1_Cu, true );

    // The default 4 layer build puts roughly 0.5 mm of dielectric under a 0.15 mm drill.
    run();
    BOOST_CHECK_EQUAL( m_aspect, 1 );
}


BOOST_FIXTURE_TEST_CASE( MicroviaStackDepthRuleIsHonoured, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    setRule( "microvia_stack_depth (max 2)" );

    run();
    BOOST_CHECK_EQUAL( m_depth, 1 );

    m_depth = 0;
    setRule( "microvia_stack_depth (max 4)" );

    // A rule that allows four leaves the same three hops alone.
    run();
    BOOST_CHECK_EQUAL( m_depth, 0 );

    // With a condition the rule still has to match, so a limit of two bites again.
    m_depth = 0;
    setRule( "microvia_stack_depth (max 2)", "A.isStackedVia()" );

    run();
    BOOST_CHECK_MESSAGE( m_depth == 1, "the rule condition did not select the stack" );
}


BOOST_FIXTURE_TEST_CASE( IgnoredDepthRuleIsSilent, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    PCB_VIA_STACK* stack = makeStack( m_board.get(), F_Cu, In2_Cu );
    stack->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ) );
    stack->Regenerate( m_board.get(), nullptr );

    setRule( "microvia_stack_depth (max 1)", "", "ignore" );

    run();

    BOOST_CHECK_EQUAL( m_depth, 0 );
}


BOOST_FIXTURE_TEST_CASE( IgnoredAspectRuleIsSilent, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, 4 );

    for( BOARD_STACKUP_ITEM* item : bds.GetStackupDescriptor().GetList() )
    {
        if( item->GetType() == BS_ITEM_TYPE_DIELECTRIC )
            item->SetThickness( pcbIUScale.mmToIU( 0.1 ) );
    }

    makeMicrovia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), F_Cu, In1_Cu, true );

    setRule( "hole_aspect_ratio (max 0.1)", "", "ignore" );

    run();

    BOOST_CHECK_EQUAL( m_aspect, 0 );
}


// A microvia whose two layers are the same spans no dielectric. Such vias point at each other
// in the chain walk, so a handful of them must not multiply into a pile of violations.
BOOST_FIXTURE_TEST_CASE( ZeroSpanMicroviasDoNotMultiplyViolations, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    // A via spanning one layer forms no column, so there is nothing to report at all.
    BOOST_CHECK_MESSAGE( m_notFilled == 0, "3 vias produced " << m_notFilled << " violations" );
}


// A dielectric built from several sublayers is as deep as all of them together.
BOOST_FIXTURE_TEST_CASE( AspectRatioCountsEveryDielectricSublayer, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 6 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 6 ) | LSET::AllTechMask() );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 6 );
    bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, 6 );
    bds.m_HasStackup = true;

    // Split the dielectric under F.Cu into two 0.1 mm sublayers.
    for( BOARD_STACKUP_ITEM* item : bds.GetStackupDescriptor().GetList() )
    {
        if( item->GetType() != BS_ITEM_TYPE_DIELECTRIC )
            continue;

        item->AddDielectricPrms( 1 );
        item->SetThickness( pcbIUScale.mmToIU( 0.1 ), 0 );
        item->SetThickness( pcbIUScale.mmToIU( 0.1 ), 1 );
        break;
    }

    // 0.2 mm of dielectric over a 0.15 mm drill is a ratio above 1, one sublayer alone is not.
    setRule( "hole_aspect_ratio (max 1.2)" );

    makeMicrovia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), F_Cu, In1_Cu, true );

    run();

    BOOST_CHECK_MESSAGE( m_aspect == 1, "both sublayers must count toward the via depth" );
}


// A microvia reaching B.Cu is drilled from the back, so it passes through the B.Cu foil.
BOOST_FIXTURE_TEST_CASE( AspectRatioUsesTheFoilTheLaserEnters, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 6 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 6 ) | LSET::AllTechMask() );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 6 );
    bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, 6 );
    bds.m_HasStackup = true;

    const std::vector<BOARD_STACKUP_ITEM*>& stack = bds.GetStackupDescriptor().GetList();

    // 1 oz outer foil, half that inside, and a known dielectric between In4.Cu and B.Cu.
    for( BOARD_STACKUP_ITEM* item : stack )
    {
        if( item->GetType() != BS_ITEM_TYPE_COPPER )
            continue;

        bool outer = item->GetBrdLayerId() == F_Cu || item->GetBrdLayerId() == B_Cu;
        item->SetThickness( pcbIUScale.mmToIU( outer ? 0.035 : 0.0175 ) );
    }

    for( int i = (int) stack.size() - 1; i >= 0; --i )
    {
        if( stack[i]->GetType() == BS_ITEM_TYPE_DIELECTRIC )
        {
            stack[i]->SetThickness( pcbIUScale.mmToIU( 0.1 ) );
            break;
        }
    }

    // Through the B.Cu foil the depth is 0.135 mm over a 0.1 mm drill, a ratio of 1.35.
    // Through the In4.Cu foil it would read 1.175 and slip under the limit.
    setRule( "hole_aspect_ratio (max 1.25)" );

    PCB_VIA* via = makeMicrovia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), In4_Cu,
                                 B_Cu, true );
    via->SetDrill( pcbIUScale.mmToIU( 0.1 ) );

    run();

    BOOST_CHECK_MESSAGE( m_aspect == 1, "a back-side microvia must be measured through the B.Cu foil" );
}


// An unset fill means "use the board default", not "unfilled".
BOOST_FIXTURE_TEST_CASE( FillFromBoardHonoursTheBoardDefault, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_MESSAGE( m_notFilled == 0, "board default is filled, but got " << m_notFilled << " not-filled errors" );
}


// Two overlapping hops can both land on the one below them, and it must not be reported once
// for each.
BOOST_FIXTURE_TEST_CASE( AViaCarriedTwiceIsReportedOnce, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_notFilled, 1 );
}


// Holes a drill diameter apart touch, leaving no wall between them.
BOOST_FIXTURE_TEST_CASE( TouchingHolesFormAColumn, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_notFilled, 1 );
}


// Laser drilling needs the resin to ablate, so a microvia belongs in the build-up layers
// rather than through the glass reinforced core.
BOOST_FIXTURE_TEST_CASE( MicroviaThroughCoreIsReported, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 6 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 6 ) | LSET::AllTechMask() );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 6 );
    bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, 6 );
    bds.m_HasStackup = true;

    const std::vector<BOARD_STACKUP_ITEM*>& stack = bds.GetStackupDescriptor().GetList();

    // Name the copper layers either side of the first core, and of the first prepreg.
    PCB_LAYER_ID coreTop = UNDEFINED_LAYER, coreBot = UNDEFINED_LAYER;
    PCB_LAYER_ID pregTop = UNDEFINED_LAYER, pregBot = UNDEFINED_LAYER;
    PCB_LAYER_ID lastCopper = UNDEFINED_LAYER;

    for( size_t i = 0; i < stack.size(); ++i )
    {
        if( stack[i]->GetType() == BS_ITEM_TYPE_COPPER )
        {
            lastCopper = stack[i]->GetBrdLayerId();
            continue;
        }

        if( stack[i]->GetType() != BS_ITEM_TYPE_DIELECTRIC )
            continue;

        PCB_LAYER_ID below = UNDEFINED_LAYER;

        for( size_t j = i + 1; j < stack.size(); ++j )
        {
            if( stack[j]->GetType() == BS_ITEM_TYPE_COPPER )
            {
                below = stack[j]->GetBrdLayerId();
                break;
            }
        }

        if( stack[i]->GetTypeName() == KEY_CORE && coreTop == UNDEFINED_LAYER )
        {
            coreTop = lastCopper;
            coreBot = below;
        }
        else if( stack[i]->GetTypeName() == KEY_PREPREG && pregTop == UNDEFINED_LAYER )
        {
            pregTop = lastCopper;
            pregBot = below;
        }
    }

    BOOST_REQUIRE( coreTop != UNDEFINED_LAYER && coreBot != UNDEFINED_LAYER );
    BOOST_REQUIRE( pregTop != UNDEFINED_LAYER && pregBot != UNDEFINED_LAYER );

    VECTOR2I overCore( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) );
    VECTOR2I overPrepreg( pcbIUScale.mmToIU( 30 ), pcbIUScale.mmToIU( 10 ) );

    makeMicrovia( m_board.get(), overCore, coreTop, coreBot, true );
    makeMicrovia( m_board.get(), overPrepreg, pregTop, pregBot, true );

    run();

    // Only the one crossing core is reported, and it does not need an aspect ratio limit set.
    BOOST_CHECK_EQUAL( m_crossesCore, 1 );
}


// Two hops landing on one shared via below are two structures. The second must still be
// fill checked rather than dropped for sharing.
BOOST_FIXTURE_TEST_CASE( ASecondHopSharingALandingViaIsStillChecked, VIA_STACK_DRC_FIXTURE )
{
    loadBoard();

    run();

    BOOST_CHECK_EQUAL( m_notFilled, 2 );
}


// The core check shares the aspect ratio walk, so an exhausted aspect limit must not end it.
BOOST_FIXTURE_TEST_CASE( AnIgnoredAspectRatioDoesNotStopTheCoreCheck, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 6 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 6 ) | LSET::AllTechMask() );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.SetCopperLayerCount( 6 );
    bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, 6 );
    bds.m_HasStackup = true;

    // A limit is set, but its severity is off. The first via would otherwise end the walk.
    setRule( "hole_aspect_ratio (max 0.1)" );
    m_ignored = { DRCE_HOLE_ASPECT_RATIO };

    const std::vector<BOARD_STACKUP_ITEM*>& stack = bds.GetStackupDescriptor().GetList();
    PCB_LAYER_ID coreTop = UNDEFINED_LAYER, coreBot = UNDEFINED_LAYER, lastCopper = UNDEFINED_LAYER;

    for( size_t i = 0; i < stack.size(); ++i )
    {
        if( stack[i]->GetType() == BS_ITEM_TYPE_COPPER )
        {
            lastCopper = stack[i]->GetBrdLayerId();
            continue;
        }

        if( stack[i]->GetType() == BS_ITEM_TYPE_DIELECTRIC && stack[i]->GetTypeName() == KEY_CORE
            && coreTop == UNDEFINED_LAYER )
        {
            coreTop = lastCopper;

            for( size_t j = i + 1; j < stack.size(); ++j )
            {
                if( stack[j]->GetType() == BS_ITEM_TYPE_COPPER )
                {
                    coreBot = stack[j]->GetBrdLayerId();
                    break;
                }
            }
        }
    }

    BOOST_REQUIRE( coreTop != UNDEFINED_LAYER && coreBot != UNDEFINED_LAYER );

    makeMicrovia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), coreTop, coreBot, true );
    makeMicrovia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 30 ), pcbIUScale.mmToIU( 10 ) ), coreTop, coreBot, true );

    run();

    BOOST_CHECK_EQUAL( m_aspect, 0 );
    BOOST_CHECK_MESSAGE( m_crossesCore == 2, "the walk stopped early, only " << m_crossesCore << " reported" );
}


// 0.035 mm copper and 0.1 mm dielectric on 4 layers, 0.44 mm in all.
static void setUniformStackup( BOARD_DESIGN_SETTINGS& bds )
{
    bds.SetCopperLayerCount( 4 );
    bds.GetStackupDescriptor().BuildDefaultStackupList( &bds, 4 );
    bds.m_HasStackup = true;

    for( BOARD_STACKUP_ITEM* item : bds.GetStackupDescriptor().GetList() )
    {
        if( item->GetType() == BS_ITEM_TYPE_DIELECTRIC )
        {
            item->SetThickness( pcbIUScale.mmToIU( 0.1 ) );
            item->SetTypeName( KEY_PREPREG );
        }
        else if( item->GetType() == BS_ITEM_TYPE_COPPER )
        {
            item->SetThickness( pcbIUScale.mmToIU( 0.035 ) );
        }
    }
}


BOOST_FIXTURE_TEST_CASE( ThroughViaTooDeepForItsDrillIsReported, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    setUniformStackup( m_board->GetDesignSettings() );
    setRule( "hole_aspect_ratio (max 6.0)" );

    // 0.44 / 0.05 = 8.8 fails, 0.44 / 0.1 = 4.4 passes.
    makeVia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), VIATYPE::THROUGH, F_Cu, B_Cu,
             pcbIUScale.mmToIU( 0.05 ) );
    makeVia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 20 ), pcbIUScale.mmToIU( 10 ) ), VIATYPE::THROUGH, F_Cu, B_Cu,
             pcbIUScale.mmToIU( 0.1 ) );

    run();
    BOOST_CHECK_EQUAL( m_aspect, 1 );
}


BOOST_FIXTURE_TEST_CASE( BlindViaMeasuresItsSpanNotTheBoard, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    setUniformStackup( m_board->GetDesignSettings() );
    setRule( "hole_aspect_ratio (max 6.0)" );

    // 0.135 / 0.05 = 2.7 passes where the whole board would give 8.8.
    makeVia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), VIATYPE::BLIND, F_Cu, In1_Cu,
             pcbIUScale.mmToIU( 0.05 ) );

    run();
    BOOST_CHECK_EQUAL( m_aspect, 0 );
}


BOOST_FIXTURE_TEST_CASE( PlatedPadHoleUsesItsNarrowDimension, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    setUniformStackup( m_board->GetDesignSettings() );
    setRule( "hole_aspect_ratio (max 6.0)" );

    // 0.44 / 0.05 = 8.8 fails on the narrow side.
    makePthPad( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ),
                VECTOR2I( pcbIUScale.mmToIU( 0.2 ), pcbIUScale.mmToIU( 0.05 ) ) );

    // 0.44 / 0.1 = 4.4 passes.
    makePthPad( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 20 ), pcbIUScale.mmToIU( 10 ) ),
                VECTOR2I( pcbIUScale.mmToIU( 0.1 ), pcbIUScale.mmToIU( 0.1 ) ) );

    run();
    BOOST_CHECK_EQUAL( m_aspect, 1 );
}


BOOST_FIXTURE_TEST_CASE( AViaTypeConditionScopesTheLimit, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    setUniformStackup( m_board->GetDesignSettings() );
    setRule( "hole_aspect_ratio (max 1.0)", "A.Via_Type == 'Micro'" );

    // 0.135 / 0.1 = 1.35 fails. The through via matches no rule, so it is not checked.
    makeVia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), VIATYPE::MICROVIA, F_Cu,
             In1_Cu, pcbIUScale.mmToIU( 0.1 ) );
    makeVia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 20 ), pcbIUScale.mmToIU( 10 ) ), VIATYPE::THROUGH, F_Cu, B_Cu,
             pcbIUScale.mmToIU( 0.1 ) );

    run();
    BOOST_CHECK_EQUAL( m_aspect, 1 );
}


BOOST_FIXTURE_TEST_CASE( BuriedViaCountsTheFoilItDrillsOutOf, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    setUniformStackup( m_board->GetDesignSettings() );
    setRule( "hole_aspect_ratio (max 3.0)" );

    // The drill leaves through the far foil, so 0.17 over 0.05 is 3.4 and not the 2.7 one foil gives.
    makeVia( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ), VIATYPE::BURIED, In1_Cu,
             In2_Cu, pcbIUScale.mmToIU( 0.05 ) );

    run();
    BOOST_CHECK_EQUAL( m_aspect, 1 );
}


BOOST_FIXTURE_TEST_CASE( UnplatedHoleIsNotChecked, VIA_STACK_DRC_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    setUniformStackup( m_board->GetDesignSettings() );
    setRule( "hole_aspect_ratio (max 6.0)" );

    // The same 0.44 over 0.05 that a plated hole fails on, with nothing to plate.
    PAD* pad = makePthPad( m_board.get(), VECTOR2I( pcbIUScale.mmToIU( 10 ), pcbIUScale.mmToIU( 10 ) ),
                           VECTOR2I( pcbIUScale.mmToIU( 0.05 ), pcbIUScale.mmToIU( 0.05 ) ) );
    pad->SetAttribute( PAD_ATTRIB::NPTH );
    pad->SetLayerSet( PAD::UnplatedHoleMask() );

    run();
    BOOST_CHECK_EQUAL( m_aspect, 0 );
}


// With no core to cross, the core check cannot be what catches this hop.
BOOST_FIXTURE_TEST_CASE( MicroviaSpanningTwoBuildUpDielectricsIsReported, VIA_STACK_DRC_FIXTURE )
{
    buildBoard( 6 );
    makeBuildUpStackup();

    // F_Cu to In2_Cu steps over In1_Cu, so the hole spans two dielectrics.
    makeMicrovia( m_board.get(), VIA_POS, F_Cu, In2_Cu, true );

    run();

    BOOST_CHECK_EQUAL( m_spansDielectrics, 1 );
    BOOST_CHECK_EQUAL( m_crossesCore, 0 );
    BOOST_CHECK( m_spanMessage.Contains( wxT( "2 dielectrics" ) ) );

    // No aspect ratio rule is set, so the span is what reported it.
    BOOST_CHECK_EQUAL( m_aspect, 0 );
}


// One dielectric per hop is what IPC-2226 asks for, so it has to stay silent.
BOOST_FIXTURE_TEST_CASE( MicroviaSpanningOneDielectricIsSilent, VIA_STACK_DRC_FIXTURE )
{
    buildBoard( 6 );
    makeBuildUpStackup();

    makeMicrovia( m_board.get(), VIA_POS, F_Cu, In1_Cu, true );

    run();

    BOOST_CHECK_EQUAL( m_spansDielectrics, 0 );
}


// Only a microvia is laser drilled, so nothing else answers to the one hop rule.
BOOST_FIXTURE_TEST_CASE( NonMicroviaSpanningSeveralDielectricsIsSilent, VIA_STACK_DRC_FIXTURE )
{
    buildBoard( 6 );

    PCB_VIA* via = makeVia( m_board.get(), VIA_POS, VIATYPE::BURIED, In1_Cu, In4_Cu, pcbIUScale.mmToIU( 0.3 ) );

    run();

    BOOST_CHECK_EQUAL( m_spansDielectrics, 0 );

    // The same hole as a microvia reports three, so the via type is what silenced it.
    via->SetViaType( VIATYPE::MICROVIA );
    run();

    BOOST_CHECK_EQUAL( m_spansDielectrics, 1 );
    BOOST_CHECK( m_spanMessage.Contains( wxT( "3 dielectrics" ) ) );
}


// The two checks are independent, so a core in the way must not hide the span.
BOOST_FIXTURE_TEST_CASE( MicroviaCrossingCoreAlsoReportsItsSpan, VIA_STACK_DRC_FIXTURE )
{
    buildBoard( 6 );

    // The default stackup alternates core and prepreg, so this span holds one of each.
    makeMicrovia( m_board.get(), VIA_POS, F_Cu, In2_Cu, true );

    run();

    BOOST_CHECK_EQUAL( m_crossesCore, 1 );
    BOOST_CHECK_EQUAL( m_spansDielectrics, 1 );
}


// Ignoring one check must leave the other alone.
BOOST_FIXTURE_TEST_CASE( IgnoredSpanLeavesTheCoreCheckAlone, VIA_STACK_DRC_FIXTURE )
{
    buildBoard( 6 );

    m_ignored.push_back( DRCE_MICROVIA_SPANS_DIELECTRICS );

    makeMicrovia( m_board.get(), VIA_POS, F_Cu, In2_Cu, true );

    run();

    BOOST_CHECK_EQUAL( m_spansDielectrics, 0 );
    BOOST_CHECK_EQUAL( m_crossesCore, 1 );
}


// Depth comes from stacking single dielectric hops, so a deep structure built the way IPC-2226
// asks for must stay silent however many layers it crosses.
BOOST_FIXTURE_TEST_CASE( StackedColumnGoingDeepIsSilent, VIA_STACK_DRC_FIXTURE )
{
    buildBoard( 6 );
    makeBuildUpStackup();

    makeMicrovia( m_board.get(), VIA_POS, F_Cu, In1_Cu, true );
    makeMicrovia( m_board.get(), VIA_POS, In1_Cu, In2_Cu, true );
    makeMicrovia( m_board.get(), VIA_POS, In2_Cu, In3_Cu, true );
    makeMicrovia( m_board.get(), VIA_POS, In3_Cu, In4_Cu, true );

    BOOST_REQUIRE_EQUAL( m_board->Tracks().size(), 4u );

    run();

    BOOST_CHECK_EQUAL( m_spansDielectrics, 0 );
}


// A buried microvia is drilled from an inner layer, so the span is counted the same way there.
BOOST_FIXTURE_TEST_CASE( BuriedMicroviaSpanningTwoDielectricsIsReported, VIA_STACK_DRC_FIXTURE )
{
    buildBoard( 6 );
    makeBuildUpStackup();

    // In1_Cu to In3_Cu steps over In2_Cu.
    makeMicrovia( m_board.get(), VIA_POS, In1_Cu, In3_Cu, true );

    run();

    BOOST_CHECK_EQUAL( m_spansDielectrics, 1 );
    BOOST_CHECK_EQUAL( m_crossesCore, 0 );
    BOOST_CHECK( m_spanMessage.Contains( wxT( "2 dielectrics" ) ) );
}


BOOST_FIXTURE_TEST_CASE( BuriedMicroviaSpanningOneDielectricIsSilent, VIA_STACK_DRC_FIXTURE )
{
    buildBoard( 6 );
    makeBuildUpStackup();

    makeMicrovia( m_board.get(), VIA_POS, In1_Cu, In2_Cu, true );

    run();

    BOOST_CHECK_EQUAL( m_spansDielectrics, 0 );
}


BOOST_AUTO_TEST_SUITE_END()
