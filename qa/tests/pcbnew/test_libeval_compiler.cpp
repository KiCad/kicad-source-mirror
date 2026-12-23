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
#include <pcbnew_utils/board_construction_utils.h>
#include <boost/test/data/test_case.hpp>

#include <wx/wx.h>

#include <layer_ids.h>
#include <gal/color4d.h>
#include <geometry/eda_angle.h>
#include <pcbnew/pcbexpr_evaluator.h>
#include <drc/drc_rule.h>
#include <drc/drc_rule_condition.h>
#include <drc/drc_rule_parser.h>
#include <ki_exception.h>
#include <reporter.h>
#include <pcbnew/board.h>
#include <board_design_settings.h>
#include <pcbnew/pcb_shape.h>
#include <pcbnew/pcb_table.h>
#include <pcbnew/pcb_track.h>
#include <pcbnew/footprint.h>
#include <pcbnew/pad.h>
#include <pcbnew/pcb_text.h>
#include <pcbnew/pad.h>
#include <pcbnew/zone.h>
#include <project/net_settings.h>
#include <properties/property.h>
#include <properties/property_mgr.h>
#include <dialogs/dialog_find_by_properties.h>


BOOST_AUTO_TEST_SUITE(Libeval_Compiler)

struct EXPR_TO_TEST
{
    wxString       expression;
    bool           expectError;
    LIBEVAL::VALUE expectedResult;

    friend std::ostream& operator<<( std::ostream& os, const EXPR_TO_TEST& expr )
    {
        os << expr.expression;
        return os;
    }
};

using VAL = LIBEVAL::VALUE;

static bool testEvalExpr( const wxString& expr, const LIBEVAL::VALUE& expectedResult,
                          BOARD_ITEM* itemA, BOARD_ITEM* itemB, bool expectError = false )
{
    PCBEXPR_COMPILER  compiler( new PCBEXPR_UNIT_RESOLVER() );
    PCBEXPR_UCODE     ucode;
    PCBEXPR_CONTEXT   context( NULL_CONSTRAINT, UNDEFINED_LAYER );
    PCBEXPR_CONTEXT   preflightContext( NULL_CONSTRAINT, UNDEFINED_LAYER );
    bool              ok = true;

    context.SetItems( itemA, itemB );

    BOOST_TEST_CONTEXT( "Expr: '" << expr.c_str() << "'" )
    {
        bool error = !compiler.Compile( expr, &ucode, &preflightContext );

        BOOST_CHECK_EQUAL( error, expectError );

        if( error != expectError )
        {
            BOOST_TEST_MESSAGE( "Result: FAIL: " << compiler.GetError().message.c_str() <<
                                " (code pos: " << compiler.GetError().srcPos << ")" );

            return false;
        }

        if( error )
            return true;

        LIBEVAL::VALUE* result = ucode.Run( &context );
        ok = result->EqualTo( &context, &expectedResult );

        if( expectedResult.GetType() == LIBEVAL::VT_NUMERIC )
        {
            BOOST_CHECK_EQUAL( result->AsDouble(), expectedResult.AsDouble() );
        }
        else
        {
            BOOST_CHECK_EQUAL( result->AsString(), expectedResult.AsString() );
        }
    }

    return ok;
}


static void expectCompileError( const wxString& aExpr )
{
    PCBEXPR_COMPILER compiler( new PCBEXPR_UNIT_RESOLVER() );
    PCBEXPR_UCODE    ucode;
    PCBEXPR_CONTEXT  preflight( NULL_CONSTRAINT, UNDEFINED_LAYER );

    bool ok = compiler.Compile( aExpr, &ucode, &preflight );

    BOOST_CHECK_MESSAGE( compiler.IsErrorPending(), "Expected a compile error for: " << aExpr.mb_str() );
    BOOST_CHECK_MESSAGE( !ok, "Expected compilation to fail for: " << aExpr.mb_str() );
}


static void expectCompileSuccess( const wxString& aExpr )
{
    PCBEXPR_COMPILER compiler( new PCBEXPR_UNIT_RESOLVER() );
    PCBEXPR_UCODE    ucode;
    PCBEXPR_CONTEXT  preflight( NULL_CONSTRAINT, UNDEFINED_LAYER );

    bool ok = compiler.Compile( aExpr, &ucode, &preflight );

    BOOST_CHECK_MESSAGE( !compiler.IsErrorPending(), "Expected expression to compile: " << aExpr.mb_str() );
    BOOST_CHECK_MESSAGE( ok, "Expected expression to compile: " << aExpr.mb_str() );
}


BOOST_AUTO_TEST_CASE( SimpleExpressions )
{
    auto test =
        [&]( const wxString& expr, const LIBEVAL::VALUE& expectedResult )
            {
                testEvalExpr( expr, expectedResult, nullptr, nullptr );
            };

    test( "10mm + 20 mm",              VAL( 30e6 ) );
    test( "3*(7+8)",                   VAL( 3 * ( 7 + 8 ) ) );
    test( "3*7+8",                     VAL( 3 * 7 + 8 ) );
    test( "(3*7)+8",                   VAL( 3 * 7 + 8 ) );

    testEvalExpr( "10mm + 20)",        VAL( 0 ), nullptr, nullptr, true );

    test( "1",                         VAL( 1 ) );
    test( "1.5",                       VAL( 1.5 ) );
    test( "1,5",                       VAL( 1.5 ) );
    test( "1mm",                       VAL( 1e6 ) );

    // Any White-space is OK
    test( "   1 +     2    ",          VAL( 3 ) );

    // Decimals are OK in expressions
    test( "1.5 + 0.2 + 0.1",           VAL( 1.8 ) );

    // Negatives are OK
    test( "3 - 10",                    VAL( -7 ) );

    // Lots of operands
    test( "1 + 2 + 10 + 1000.05",      VAL( 1013.05 ) );

    // Operator precedence
    test( "1 + 2 - 4 * 20 / 2",        VAL( -37 ) );

    // Parens
    test( "(1)",                       VAL( 1 ) );

    // Parens affect precedence
    test( "-(1 + (2 - 4)) * 20.8 / 2", VAL( 10.4 ) );

    // Unary addition is a sign, not a leading operator
    test( "+2 - 1",                    VAL( 1 ) );

    // A short-circuited || must yield a normalized 1, not the raw (nonzero) left operand, so a
    // boolean feeding a further operator behaves the same as the non-short-circuited path.
    test( "(2 || 0) == 1",             VAL( 1 ) );
    test( "(7 || 0) + 5",              VAL( 6 ) );
}


BOOST_AUTO_TEST_CASE( IntrospectedProperties )
{
    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    BOARD brd;

    const NETINFO_LIST& netInfo = brd.GetNetInfo();

    std::shared_ptr<NETCLASS> netclass1( new NETCLASS( "HV_LINE" ) );
    std::shared_ptr<NETCLASS> netclass2( new NETCLASS( "otherClass" ) );

    NETINFO_ITEM* net1info = new NETINFO_ITEM( &brd, "net1", 1 );
    NETINFO_ITEM* net2info = new NETINFO_ITEM( &brd, "net2", 2 );

    net1info->SetNetClass( netclass1 );
    net2info->SetNetClass( netclass2 );

    PCB_TRACK trackA( &brd );
    PCB_TRACK trackB( &brd );

    trackA.SetNet( net1info );
    trackB.SetNet( net2info );

    trackB.SetLayer( F_Cu );

    trackA.SetWidth( pcbIUScale.MilsToIU( 10 ) );
    trackB.SetWidth( pcbIUScale.MilsToIU( 20 ) );

    auto test =
        [&]( const wxString& expr, const LIBEVAL::VALUE& expectedResult )
        {
            testEvalExpr( expr, expectedResult, &trackA, &trackB );
        };

    test( "A.type == 'Pad' && B.type == 'Pad' && (A.existsOnLayer('F.Cu'))", VAL( 0.0 ) );
    test( "A.Width > B.Width",            VAL( 0.0 ) );
    test( "A.Width + B.Width",            VAL( pcbIUScale.MilsToIU( 10 ) + pcbIUScale.MilsToIU( 20 ) ) );
    test( "A.Netclass",                   VAL( "HV_LINE" ) );
    test( "A.Net_Class == 'HV_LINE'",     VAL( 1.0 ) );
    test( "(A.Netclass == 'HV_LINE') && (B.netclass == 'otherClass') && (B.netclass != 'F.Cu')", VAL( 1.0 ) );
    test( "A.Netclass + 1.0",             VAL( 1.0 ) );
    test( "A.hasNetclass('HV_LINE')",     VAL( 1.0 ) );
    test( "A.hasNetclass('HV_*')",        VAL( 1.0 ) );
    test( "A.existsOnLayer(B.Layer)",     VAL( 1.0 ) );
    test( "A.type == 'Track' && B.type == 'Track' && A.layer == 'F.Cu'",       VAL( 1.0 ) );
    test( "(A.type == 'Track') && (B.type == 'Track') && (A.layer == 'F.Cu')", VAL( 1.0 ) );
    test( "A.type == 'Via' && A.isMicroVia()",                                 VAL( 0.0 ) );
}


BOOST_AUTO_TEST_CASE( IntrospectedExtendedNumericProperties )
{
    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    BOARD brd;
    ZONE  zone( &brd );

    zone.SetLayer( F_Cu );
    zone.SetAssignedPriority( 7 );
    zone.SetHatchOrientation( EDA_ANGLE( 45.0, DEGREES_T ) );
    zone.SetMinIslandArea( 123456789LL );

    testEvalExpr( wxT( "A.Priority == 7" ),                    VAL( 1.0 ), &zone, &zone );
    testEvalExpr( wxT( "A.Hatch_Orientation == 45deg" ),       VAL( 1.0 ), &zone, &zone );
    testEvalExpr( wxT( "A.Minimum_Island_Area == 123456789" ), VAL( 1.0 ), &zone, &zone );

    PCB_SHAPE ellipse( &brd, SHAPE_T::ELLIPSE );
    ellipse.SetEllipseRotation( EDA_ANGLE( 30.0, DEGREES_T ) );

    testEvalExpr( wxT( "A.Ellipse_Rotation == 30deg" ), VAL( 1.0 ), &ellipse, &ellipse );

    FOOTPRINT footprint( &brd );
    footprint.SetLocalSolderPasteMarginRatio( 0.125 );

    testEvalExpr( wxT( "A.Solderpaste_Margin_Ratio_Override == 0.125" ), VAL( 1.0 ), &footprint, &footprint );

    footprint.SetLocalSolderPasteMarginRatio( std::nullopt );

    testEvalExpr( wxT( "A.Solderpaste_Margin_Ratio_Override == null" ), VAL( 1.0 ), &footprint, &footprint );

    PAD* countersunkPad = new PAD( &footprint );

    countersunkPad->SetAttribute( PAD_ATTRIB::PTH );
    countersunkPad->SetDrillShape( PAD_DRILL_SHAPE::CIRCLE );
    countersunkPad->SetDrillSize( VECTOR2I( 500000, 500000 ) );
    countersunkPad->SetFrontPostMachining( PAD_DRILL_POST_MACHINING_MODE::COUNTERSINK );
    countersunkPad->SetFrontPostMachiningAngle( 820 );
    footprint.Add( countersunkPad );

    // A decidegree property stores 10x the angle the rest of the UI shows, so expressions still
    // read in degrees and the raw store must not match.
    testEvalExpr( wxT( "A.Top_Countersink_Angle == 82deg" ), VAL( 1.0 ), countersunkPad, countersunkPad );
    testEvalExpr( wxT( "A.Top_Countersink_Angle == 820" ), VAL( 0.0 ), countersunkPad, countersunkPad );
}


BOOST_AUTO_TEST_CASE( UnitlessStringProperties )
{
    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    BOARD     brd;
    FOOTPRINT footprint( &brd );
    PAD*      pad = new PAD( &footprint );
    PCB_TEXT  text( &brd );

    footprint.SetReference( wxT( "R1" ) );
    footprint.SetValue( wxT( "4k7" ) );
    pad->SetNumber( wxT( "2" ) );
    footprint.Add( pad );
    text.SetText( wxT( "4k7" ) );

    testEvalExpr( wxT( "A.Pad_Number == '2'" ),        VAL( 1.0 ), pad, pad );
    testEvalExpr( wxT( "A.Pad_Number == 2" ),          VAL( 1.0 ), pad, pad );
    testEvalExpr( wxT( "A.Reference == 'R1'" ),        VAL( 1.0 ), &footprint, &footprint );
    testEvalExpr( wxT( "A.Text == '4k7'" ),            VAL( 1.0 ), &text, &text );
    testEvalExpr( wxT( "A.Text != '4700'" ),           VAL( 1.0 ), &text, &text );
    testEvalExpr( wxT( "A.Text == 4700" ),             VAL( 1.0 ), &text, &text );
    testEvalExpr( wxT( "A.getField('Value') > 3300" ), VAL( 1.0 ), &footprint, &footprint );
    testEvalExpr( wxT( "A.getField('Value') > 3k3" ),  VAL( 1.0 ), &footprint, &footprint );
    testEvalExpr( wxT( "A.Text < 1" ),                 VAL( 0.0 ), &text, &text );

    // Text keeps KiCad's escape tokens in the property, so a query has to carry them too. The find
    // dialog builds its literals against this, not against the unescaped text the grid displays.
    text.SetText( wxT( "say {dblquote}hi{dblquote}" ) );

    testEvalExpr( wxT( "A.Text == 'say {dblquote}hi{dblquote}'" ), VAL( 1.0 ), &text, &text );
    testEvalExpr( wxT( "A.Text == 'say \"hi\"'" ), VAL( 0.0 ), &text, &text );
}


BOOST_AUTO_TEST_CASE( RenamedProperties )
{
    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    BOARD     brd;
    PCB_TRACK track( &brd );

    track.SetStart( VECTOR2I( pcbIUScale.mmToIU( 1.0 ), pcbIUScale.mmToIU( 2.0 ) ) );
    track.SetEnd( VECTOR2I( pcbIUScale.mmToIU( 3.0 ), pcbIUScale.mmToIU( 4.0 ) ) );

    expectCompileSuccess( wxT( "A.Origin_X == 1mm" ) );
    expectCompileSuccess( wxT( "A.Origin_Y == 2mm" ) );

    testEvalExpr( wxT( "A.Origin_X == 1mm" ),     VAL( 1.0 ), &track, &track );
    testEvalExpr( wxT( "A.Origin_Y == 2mm" ),     VAL( 1.0 ), &track, &track );
    testEvalExpr( wxT( "A.Origin_X != A.End_X" ), VAL( 1.0 ), &track, &track );
    testEvalExpr( wxT( "A.origin_y != A.End_Y" ), VAL( 1.0 ), &track, &track );

    testEvalExpr( wxT( "A.Start_X == 1mm" ),      VAL( 1.0 ), &track, &track );
    testEvalExpr( wxT( "A.Start_Y == 2mm" ),      VAL( 1.0 ), &track, &track );
}


BOOST_AUTO_TEST_CASE( IntrospectedColorProperties )
{
    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    BOARD     brd;
    PCB_TABLE table( &brd, 0 );

    auto checkColor =
            [&]( const COLOR4D& aColor, const wxString& aExpectedCss )
            {
                table.SetBorderColor( aColor );
                BOOST_CHECK_EQUAL( aColor.ToCSSString(), aExpectedCss );

                wxString expression = wxT( "A.Border_Color == '" ) + aExpectedCss + wxT( "'" );
                testEvalExpr( expression, VAL( 1.0 ), &table, &table );
            };

    checkColor( COLOR4D( 0.25, 0.5, 0.75, 0.5 ), wxT( "rgba(64, 128, 191, 0.502)" ) );
    checkColor( COLOR4D( 1.0, 0.0, 0.0, 1.0 ), wxT( "rgb(255, 0, 0)" ) );
}


BOOST_AUTO_TEST_CASE( ExpressionPropertyTypesAreSupported )
{
    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    std::set<std::pair<TYPE_ID, PROPERTY_BASE*>> seen;
    std::map<wxString, std::set<LIBEVAL::VAR_TYPE_T>> fieldTypes;

    for( const PROPERTY_MANAGER::CLASS_INFO& cls : propMgr.GetAllClasses() )
    {
        if( !propMgr.IsOfType( cls.type, TYPE_HASH( BOARD_ITEM ) ) )
            continue;

        for( PROPERTY_BASE* prop : cls.properties )
        {
            if( !seen.emplace( cls.type, prop ).second )
                continue;

            PCBEXPR_PROPERTY_KIND kind = PCBEXPR_VAR_REF::ClassifyProperty( prop );

            BOOST_CHECK_MESSAGE( kind != PCBEXPR_PROPERTY_KIND::UNSUPPORTED,
                                 "Unsupported expression property: class=" << cls.name.mb_str()
                                                                           << ", property=" << prop->Name().mb_str()
                                                                           << ", type_hash=" << prop->TypeHash() );

            if( kind != PCBEXPR_PROPERTY_KIND::UNSUPPORTED )
                fieldTypes[prop->Name()].insert( PCBEXPR_VAR_REF::ExpressionType( kind ) );
        }
    }

    // PCB_TARGET::Shape is numeric while EDA_SHAPE::Shape is an enum, so a global
    // expression reference cannot have one stable public type.
    auto shapeTypes = fieldTypes.find( wxT( "Shape" ) );
    BOOST_REQUIRE( shapeTypes != fieldTypes.end() );
    BOOST_CHECK_EQUAL( shapeTypes->second.size(), 2u );
    fieldTypes.erase( shapeTypes );

    for( const auto& [field, types] : fieldTypes )
    {
        BOOST_CHECK_MESSAGE( types.size() == 1, "Incompatible expression types for property: " << field.mb_str() );
    }

    expectCompileError( wxT( "A.Shape" ) );
}


BOOST_AUTO_TEST_CASE( IntrospectedPropertyAvailability )
{
    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    BOARD brd;
    ZONE  zone( &brd );

    zone.SetLayer( F_Cu );
    zone.SetAssignedPriority( 7 );
    zone.SetIsRuleArea( true );

    testEvalExpr( wxT( "A.Priority == 7" ), VAL( 0.0 ), &zone, &zone );

    zone.SetIsRuleArea( false );

    testEvalExpr( wxT( "A.Priority == 7" ), VAL( 1.0 ), &zone, &zone );
}


BOOST_AUTO_TEST_CASE( InNetChainClassWildcard )
{
    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    BOARD brd;

    std::shared_ptr<NET_SETTINGS> netSettings = brd.GetDesignSettings().m_NetSettings;
    netSettings->SetNetChainClass( wxT( "ChainHS" ), wxT( "HighSpeed" ) );

    NETINFO_ITEM* netUnclassified = new NETINFO_ITEM( &brd, "netA", 1 );
    NETINFO_ITEM* netClassified   = new NETINFO_ITEM( &brd, "netB", 2 );
    NETINFO_ITEM* netNoChain      = new NETINFO_ITEM( &brd, "netC", 3 );

    netUnclassified->SetNetChain( wxT( "ChainOrphan" ) );
    netClassified->SetNetChain( wxT( "ChainHS" ) );

    PCB_TRACK trackUnclassified( &brd );
    PCB_TRACK trackClassified( &brd );
    PCB_TRACK trackNoChain( &brd );

    trackUnclassified.SetNet( netUnclassified );
    trackClassified.SetNet( netClassified );
    trackNoChain.SetNet( netNoChain );

    // A chain with no class assignment must not match any inNetChainClass() pattern,
    // including the '*' wildcard.
    testEvalExpr( wxT( "A.inNetChainClass('*')" ),         VAL( 0.0 ), &trackUnclassified, &trackUnclassified );
    testEvalExpr( wxT( "A.inNetChainClass('HighSpeed')" ), VAL( 0.0 ), &trackUnclassified, &trackUnclassified );

    // Net with no chain at all must not match either.
    testEvalExpr( wxT( "A.inNetChainClass('*')" ),         VAL( 0.0 ), &trackNoChain, &trackNoChain );

    // Properly classified chain must match both wildcard and exact patterns.
    testEvalExpr( wxT( "A.inNetChainClass('*')" ),         VAL( 1.0 ), &trackClassified, &trackClassified );
    testEvalExpr( wxT( "A.inNetChainClass('HighSpeed')" ), VAL( 1.0 ), &trackClassified, &trackClassified );
    testEvalExpr( wxT( "A.inNetChainClass('High*')" ),     VAL( 1.0 ), &trackClassified, &trackClassified );
    testEvalExpr( wxT( "A.inNetChainClass('LowSpeed')" ),  VAL( 0.0 ), &trackClassified, &trackClassified );
}

BOOST_AUTO_TEST_CASE( StackedMicroviaExpression )
{
    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    BOARD brd;
    brd.SetCopperLayerCount( 4 );

    auto microvia = []( BOARD* aBoard, const VECTOR2I& aPos, PCB_LAYER_ID aTop, PCB_LAYER_ID aBottom )
    {
        PCB_VIA* via = new PCB_VIA( aBoard );

        via->SetViaType( VIATYPE::MICROVIA );
        via->SetPosition( aPos );
        via->SetLayerPair( aTop, aBottom );
        via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.25 ) );
        via->SetDrill( pcbIUScale.mmToIU( 0.1 ) );
        aBoard->Add( via );

        return via;
    };

    VECTOR2I origin( 0, 0 );
    VECTOR2I away( pcbIUScale.mmToIU( 10 ), 0 );

    PCB_VIA* upperHop = microvia( &brd, origin, F_Cu, In1_Cu );
    PCB_VIA* lowerHop = microvia( &brd, origin, In1_Cu, In2_Cu );
    PCB_VIA* lone = microvia( &brd, away, F_Cu, In1_Cu );

    PCB_VIA* through = new PCB_VIA( &brd );

    through->SetViaType( VIATYPE::THROUGH );
    through->SetPosition( origin );
    through->SetLayerPair( F_Cu, B_Cu );
    through->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
    through->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
    brd.Add( through );

    // Both hops of a stack are in it, not just the one on top.
    testEvalExpr( wxT( "A.isStackedVia()" ), VAL( 1.0 ), upperHop, upperHop );
    testEvalExpr( wxT( "A.isStackedVia()" ), VAL( 1.0 ), lowerHop, lowerHop );

    // A microvia landing on nothing is not a stack.
    testEvalExpr( wxT( "A.isStackedVia()" ), VAL( 0.0 ), lone, lone );

    // A through via sharing the position of a stack is not part of it.
    testEvalExpr( wxT( "A.isStackedVia()" ), VAL( 0.0 ), through, through );

    // The predicate composes with the rest of the language.
    testEvalExpr( wxT( "A.isMicroVia() && !A.isStackedVia()" ), VAL( 1.0 ), lone, lone );

    // The relation is cached for the whole board, so an edit has to drop it.
    PCB_VIA* landing = microvia( &brd, away, In1_Cu, In2_Cu );
    brd.IncrementTimeStamp();

    testEvalExpr( wxT( "A.isStackedVia()" ), VAL( 1.0 ), lone, lone );
    testEvalExpr( wxT( "A.isStackedVia()" ), VAL( 1.0 ), landing, landing );
}

BOOST_AUTO_TEST_CASE( ParentNavigation )
{
    PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
    propMgr.Rebuild();

    BOARD brd;

    FOOTPRINT fp( &brd );
    fp.SetReference( wxT( "J1" ) );

    // A text item living inside the footprint.  Its direct parent is the footprint, so
    // "A.Parent" navigates to J1.
    PCB_TEXT* text = new PCB_TEXT( &fp );
    text->SetText( wxT( "J1" ) );
    fp.Add( text );

    // The headline capability: getField() only returns a value when its receiver is a
    // footprint, so this passes solely because navigation steps from the text to its parent.
    testEvalExpr( wxT( "A.Parent.getField('Reference') == 'J1'" ), VAL( 1.0 ), text, text );

    // The exact pattern from the issue (parent field compared to the text's own value).
    testEvalExpr( wxT( "A.Parent.getField('Reference') == A.Text" ), VAL( 1.0 ), text, text );

    // The parent resolves to a footprint object that can be type-queried.
    testEvalExpr( wxT( "A.Parent.Type == 'Footprint'" ), VAL( 1.0 ), text, text );

    // Regression: the terminal "Parent" string still yields the parent footprint reference,
    // i.e. the object and the string refer to the same parent.
    testEvalExpr( wxT( "A.Parent == 'J1'" ), VAL( 1.0 ), text, text );

    // Without navigation getField() has a non-footprint receiver and returns "", so this must
    // NOT match - it guards against the navigation silently applying to the base item.
    testEvalExpr( wxT( "A.getField('Reference') == 'J1'" ), VAL( 0.0 ), text, text );

    // Error cases.  These are code-generation errors (not parse errors), which the shared
    // testEvalExpr does not observe through Compile()'s return value, so check the pending-error
    // status directly.  None of these expressions contain a bare number, so the only error that
    // can be raised is the unrecognized item/property we are testing for.
    // An unknown property on the parent, an unknown navigation step, and navigation on the
    // layer pseudo-item (which has no parent).
    expectCompileError( wxT( "A.Parent.bogusProperty" ) );
    expectCompileError( wxT( "A.bogus.Reference == 'J1'" ) );
    expectCompileError( wxT( "L.Parent.Type == 'Footprint'" ) );
}


// A property missing on a child item resolves against its parent footprint.
BOOST_AUTO_TEST_CASE( PropertyParentFallback )
{
    PROPERTY_MANAGER::Instance().Rebuild();

    BOARD brd;

    FOOTPRINT fp( &brd );
    fp.SetReference( wxT( "J1" ) );

    PCB_TEXT* text = new PCB_TEXT( &fp );
    fp.Add( text );

    testEvalExpr( wxT( "A.Reference == 'J1'" ), VAL( 1.0 ), text, text );
    testEvalExpr( wxT( "A.Reference == 'J2'" ), VAL( 0.0 ), text, text );
}


// A bool property must be readable in a rule.
BOOST_AUTO_TEST_CASE( BoolPropertyEvaluation )
{
    PROPERTY_MANAGER::Instance().Rebuild();

    BOARD brd;

    FOOTPRINT fp( &brd );

    testEvalExpr( wxT( "A.Do_not_Populate == 0" ), VAL( 1.0 ), &fp, &fp );

    fp.SetDNP( true );

    testEvalExpr( wxT( "A.Do_not_Populate == 1" ), VAL( 1.0 ), &fp, &fp );
}


// Queries read flags and fields through the current assembly variant.
BOOST_AUTO_TEST_CASE( VariantAwareEvaluation )
{
    PROPERTY_MANAGER::Instance().Rebuild();

    BOARD brd;

    FOOTPRINT fp( &brd );
    fp.SetValue( wxT( "BaseVal" ) );

    FOOTPRINT_VARIANT* variant = fp.AddVariant( wxT( "V1" ) );
    variant->SetDNP( true );
    variant->SetFieldValue( wxT( "Value" ), wxT( "VariantVal" ) );

    brd.AddVariant( wxT( "V1" ) );
    brd.SetCurrentVariant( wxT( "V1" ) );

    testEvalExpr( wxT( "A.Do_not_Populate == 1" ),              VAL( 1.0 ), &fp, &fp );
    testEvalExpr( wxT( "A.getField('Value') == 'VariantVal'" ), VAL( 1.0 ), &fp, &fp );

    // Without a current variant the base values apply.
    brd.SetCurrentVariant( wxEmptyString );

    testEvalExpr( wxT( "A.Do_not_Populate == 0" ),           VAL( 1.0 ), &fp, &fp );
    testEvalExpr( wxT( "A.getField('Value') == 'BaseVal'" ), VAL( 1.0 ), &fp, &fp );
}


// Mandatory fields resolve as properties with the fallback above, so the query normalizer
// must leave them alone. getField() has no such fallback.
BOOST_AUTO_TEST_CASE( FieldAliasNormalization )
{
    std::vector<PROPERTY_ROW_DATA> rows;

    BOOST_CHECK_EQUAL( normalizeQueryFieldAliases( wxS( "A.Reference == 'R1'" ), rows ), wxS( "A.Reference == 'R1'" ) );

    BOOST_CHECK_EQUAL( normalizeQueryFieldAliases( wxS( "A.Value == 'X'" ), rows ), wxS( "A.Value == 'X'" ) );

    PROPERTY_ROW_DATA customField;
    customField.propertyName = wxS( "My Field" );
    customField.property = nullptr;
    customField.matchMode = PROPERTY_MATCH_MODE::MATCHING;
    customField.isMixed = false;

    BOOST_CHECK_EQUAL( normalizeQueryFieldAliases( wxS( "A.My_Field == 'X'" ), { customField } ),
                       wxS( "A.getField('My Field') == 'X'" ) );

    // A name that cannot be escaped into a literal is left for the compiler to report.
    PROPERTY_ROW_DATA trailingBackslash;
    trailingBackslash.propertyName = wxS( "Path\\" );
    trailingBackslash.property = nullptr;
    trailingBackslash.matchMode = PROPERTY_MATCH_MODE::MATCHING;
    trailingBackslash.isMixed = false;

    BOOST_CHECK_EQUAL( normalizeQueryFieldAliases( wxS( "A.Path\\ == 'X'" ), { trailingBackslash } ),
                       wxS( "A.Path\\ == 'X'" ) );
}


BOOST_AUTO_TEST_CASE( RenamedLayerMatchesEitherName )
{
    PROPERTY_MANAGER::Instance().Rebuild();

    BOARD brd;
    brd.SetLayerName( F_Cu, wxT( "Top Copper" ) );

    // The editor registers the board name alongside the canonical one on every stackup change.
    ENUM_MAP<PCB_LAYER_ID>::Instance().Map( F_Cu, brd.GetLayerName( F_Cu ) );

    PCB_SHAPE shape( &brd, SHAPE_T::SEGMENT );
    shape.SetLayer( F_Cu );

    testEvalExpr( wxT( "A.Layer == 'Top Copper'" ), VAL( 1.0 ), &shape, &shape );
    testEvalExpr( wxT( "A.Layer == 'F.Cu'" ), VAL( 1.0 ), &shape, &shape );
}


BOOST_AUTO_TEST_CASE( ReceiverValidation )
{
    expectCompileSuccess( wxT( "L == 'F.Cu'" ) );
    expectCompileSuccess( wxT( "AB.isCoupledDiffPair()" ) );
    expectCompileSuccess( wxT( "A.Parent.Reference == 'J1'" ) );
    expectCompileSuccess( wxT( "A.Width == 1mm" ) );

    expectCompileError( wxT( "L.Width == 1mm" ) );
    expectCompileError( wxT( "AB.Width == A.Width" ) );
    expectCompileError( wxT( "AB.Parent.Reference == 'J1'" ) );
}


BOOST_AUTO_TEST_CASE( LayerReceiverLayerField )
{
    PCBEXPR_COMPILER compiler( new PCBEXPR_UNIT_RESOLVER() );
    PCBEXPR_UCODE    ucode;
    PCBEXPR_CONTEXT  preflight( NULL_CONSTRAINT, UNDEFINED_LAYER );

    compiler.Compile( wxT( "L.Layer == '*.Paste'" ), &ucode, &preflight );
    BOOST_REQUIRE( !compiler.IsErrorPending() );

    BOARD           brd;
    PCB_TRACK       track( &brd );
    PCBEXPR_CONTEXT paste( NULL_CONSTRAINT, F_Paste );
    PCBEXPR_CONTEXT copper( NULL_CONSTRAINT, F_Cu );

    paste.SetItems( &track, &track );
    copper.SetItems( &track, &track );

    BOOST_CHECK_EQUAL( ucode.Run( &paste )->AsDouble(), 1.0 );
    BOOST_CHECK_EQUAL( ucode.Run( &copper )->AsDouble(), 0.0 );
}


BOOST_AUTO_TEST_CASE( DynamicCourtyardArgument )
{
    PROPERTY_MANAGER::Instance().Rebuild();

    BOARD board;
    FOOTPRINT* target = new FOOTPRINT( &board );
    target->SetReference( wxS( "U1" ) );
    KI_TEST::DrawRect( *target, { 0, 0 }, { pcbIUScale.mmToIU( 4 ), pcbIUScale.mmToIU( 4 ) },
                      0, pcbIUScale.mmToIU( 0.05 ), F_CrtYd );
    board.Add( target );

    FOOTPRINT* other = new FOOTPRINT( &board );
    other->SetReference( wxS( "U2" ) );
    board.Add( other );

    PCB_SHAPE graphic( other, SHAPE_T::SEGMENT );
    graphic.SetLayer( F_Fab );
    graphic.SetStart( { 0, 0 } );
    graphic.SetEnd( { pcbIUScale.mmToIU( 1 ), 0 } );
    graphic.SetWidth( pcbIUScale.mmToIU( 0.05 ) );

    PCB_TEXT targetChild( target );
    PCB_TEXT otherChild( other );

    for( const wxString& expression : {
                 wxString( "A.intersectsFrontCourtyard(B.Parent)" ),
                 wxString( "A.intersectsCourtyard(B.Parent.Reference)" ),
                 wxString( "A.intersectsFrontCourtyard(B.Parent.getField('Reference'))" ) } )
    {
        BOOST_TEST_CONTEXT( expression )
        {
            PCBEXPR_COMPILER compiler( new PCBEXPR_UNIT_RESOLVER() );
            PCBEXPR_UCODE    ucode;
            PCBEXPR_CONTEXT preflight( NULL_CONSTRAINT, F_Fab );
            PCBEXPR_CONTEXT context( NULL_CONSTRAINT, F_Fab );

            BOOST_REQUIRE( compiler.Compile( expression, &ucode, &preflight ) );
            BOOST_REQUIRE_MESSAGE( !compiler.IsErrorPending(), compiler.GetError().message );
            BOOST_CHECK( ucode.RequiresPairItems() );

            context.SetItems( &graphic, &targetChild );
            BOOST_CHECK_EQUAL( ucode.Run( &context )->AsDouble(), 1.0 );

            context.SetItems( &graphic, &otherChild );
            BOOST_CHECK_EQUAL( ucode.Run( &context )->AsDouble(), 0.0 );

            context.SetItems( &graphic, &targetChild );
            BOOST_CHECK_EQUAL( ucode.Run( &context )->AsDouble(), 1.0 );
        }
    }
}


BOOST_AUTO_TEST_CASE( FunctionArgumentValidation )
{
    expectCompileError( wxS( "A.intersectsFrontCourtyard()" ) );
    expectCompileError( wxS( "A.intersectsFrontCourtyard('')" ) );
    expectCompileError( wxS( "A.memberOfFootprint('')" ) );
    expectCompileError( wxS( "A.fromTo('U1-1')" ) );
    expectCompileError( wxS( "A.intersectsFrontCourtyard(B.UnknownProperty)" ) );
    expectCompileError( wxS( "A.intersectsFrontCourtyard(B.Parent.unknownFunction())" ) );

    // Counts come from the function table, so arguments only known at run time are checked too.
    expectCompileError( wxS( "A.isPlated(1mm)" ) );
    expectCompileError( wxS( "A.existsOnLayer('F.Cu','B.Cu')" ) );
    expectCompileError( wxS( "A.fromTo('U1-1','U1-2','U1-3')" ) );
    expectCompileError( wxS( "A.existsOnLayer(A.Width, A.Width)" ) );
    expectCompileSuccess( wxS( "A.isPlated()" ) );
    expectCompileSuccess( wxS( "A.existsOnLayer(A.Layer)" ) );
}


BOOST_AUTO_TEST_CASE( ExpressionStackCapacity )
{
    LIBEVAL::UCODE   code;
    LIBEVAL::CONTEXT context;

    // Reach the exact capacity before reducing the operands to a single result.
    for( int i = 0; i < LIBEVAL::CONTEXT::STACK_CAPACITY; ++i )
        code.AddOp( new LIBEVAL::UOP( TR_UOP_PUSH_VALUE, std::make_unique<VAL>( 1.0 ) ) );

    for( int i = 1; i < LIBEVAL::CONTEXT::STACK_CAPACITY; ++i )
        code.AddOp( new LIBEVAL::UOP( TR_OP_ADD ) );

    wxString error;
    context.SetErrorCallback( [&]( const wxString& aMessage, int ) { error = aMessage; } );

    BOOST_CHECK_EQUAL( code.Run( &context )->AsDouble(), LIBEVAL::CONTEXT::STACK_CAPACITY );
    BOOST_CHECK( error.IsEmpty() );
    BOOST_CHECK_EQUAL( context.SP(), 0 );

    LIBEVAL::UCODE   overflowCode;
    LIBEVAL::CONTEXT overflowContext;

    for( int i = 0; i <= LIBEVAL::CONTEXT::STACK_CAPACITY; ++i )
        overflowCode.AddOp( new LIBEVAL::UOP( TR_UOP_PUSH_VALUE, std::make_unique<VAL>( 1.0 ) ) );

    wxString overflowError;
    overflowContext.SetErrorCallback(
            [&]( const wxString& aMessage, int )
            {
                overflowError = aMessage;
            } );

    BOOST_CHECK_EQUAL( overflowCode.Run( &overflowContext )->AsDouble(), 0.0 );
    BOOST_CHECK_EQUAL( overflowError, wxS( "Expression evaluation stack overflow" ) );
    BOOST_CHECK_EQUAL( overflowContext.SP(), 0 );
}


BOOST_AUTO_TEST_CASE( ExpressionStackOverflow )
{
    PROPERTY_MANAGER::Instance().Rebuild();

    wxString args = wxS( "'F.Cu'" );

    for( int i = 0; i < LIBEVAL::CONTEXT::STACK_CAPACITY; ++i )
        args += wxS( ", 'F.Cu'" );

    PCBEXPR_COMPILER literalCompiler( new PCBEXPR_UNIT_RESOLVER() );
    PCBEXPR_CONTEXT  preflight( NULL_CONSTRAINT, F_Cu );
    PCBEXPR_UCODE    literalCode;

    BOOST_CHECK( !literalCompiler.Compile( wxS( "A.existsOnLayer(" ) + args + wxS( ")" ), &literalCode, &preflight ) );
    BOOST_CHECK_EQUAL( preflight.SP(), 0 );
    BOOST_CHECK( !preflight.HasErrorCallback() );

    PCBEXPR_COMPILER compiler( new PCBEXPR_UNIT_RESOLVER() );
    PCBEXPR_UCODE    dynamicCode;
    wxString         expression = wxS( "A.Layer == 'F.Cu' && A.existsOnLayer(B.Layer, " )
                                   + args + wxS( ")" );

    BOOST_CHECK( !compiler.Compile( expression, &dynamicCode, &preflight ) );

    BOARD     board;
    PCB_TRACK track( &board );
    track.SetLayer( F_Cu );

    PCBEXPR_CONTEXT context( NULL_CONSTRAINT, F_Cu );
    context.SetItems( &track, &track );

    // The same compiler after a failed compilation.
    PCBEXPR_UCODE validCode;
    BOOST_REQUIRE( compiler.Compile( wxS( "A.existsOnLayer('F.Cu')" ), &validCode, &preflight ) );
    BOOST_CHECK_EQUAL( validCode.Run( &context )->AsDouble(), 1.0 );
}


BOOST_AUTO_TEST_CASE( MalformedConditionSwappedItemRetry )
{
    PROPERTY_MANAGER::Instance().Rebuild();

    BOARD     board;
    PCB_TRACK trackA( &board );
    PCB_TRACK trackB( &board );
    trackA.SetLayer( F_Cu );
    trackB.SetLayer( B_Cu );

    // A call that would leave its unused arguments on the stack is rejected when the rule is
    // read, so no evaluation starts from an unbalanced stack.
    wxString args = wxS( "'F.Cu'" );

    for( int i = 1; i < LIBEVAL::CONTEXT::STACK_CAPACITY / 2; ++i )
        args += wxS( ", 'F.Cu'" );

    wxString                               source = wxS( "(version 1)(rule test (condition \"A.existsOnLayer(" ) + args
                                                    + wxS( ")\")(constraint clearance (min 0.2mm)))" );
    std::vector<std::shared_ptr<DRC_RULE>> rules;
    DRC_RULES_PARSER                       parser( source, wxS( "stack cleanup regression" ) );
    WX_STRING_REPORTER                     reporter;

    parser.Parse( rules, &reporter );
    BOOST_CHECK( reporter.GetMessages().Contains( wxS( "ERROR:" ) ) );

    // Conditions are commutative, so one that is false for (A,B) must be retried as (B,A).
    DRC_RULE_CONDITION validCondition( wxS( "A.Layer == 'B.Cu' && B.Layer == 'F.Cu'" ) );
    BOOST_REQUIRE( validCondition.Compile( nullptr ) );
    BOOST_CHECK( validCondition.EvaluateFor( &trackA, &trackB, CLEARANCE_CONSTRAINT, F_Cu ) );
}


BOOST_AUTO_TEST_CASE( SingleItemRulePreflight )
{
    PROPERTY_MANAGER::Instance().Rebuild();

    for( const wxString& constraint : { wxString( "assertion \"A.Type == 'Graphic'\"" ),
                                        wxString( "hole_size (min 0.2mm)" ),
                                        wxString( "text_height (min 1mm)" ),
                                        wxString( "text_thickness (min 0.1mm)" ),
                                        wxString( "track_segment_length (min 1mm)" ),
                                        wxString( "annular_width (min 0.1mm)" ),
                                        wxString( "solder_mask_expansion (opt 0mm)" ),
                                        wxString( "solder_paste_abs_margin (opt 0mm)" ),
                                        wxString( "solder_paste_rel_margin (opt 0mm)" ),
                                        wxString( "disallow track" ),
                                        wxString( "via_diameter (min 0.5mm)" ),
                                        wxString( "length (max 100mm)" ),
                                        wxString( "net_chain_length (max 100mm)" ),
                                        wxString( "stub_length (max 1mm)" ),
                                        wxString( "return_path (layer 'B.Cu')" ),
                                        wxString( "skew (max 1mm)" ),
                                        wxString( "via_count (max 2)" ),
                                        wxString( "via_dangling (max 0)" ),
                                        wxString( "bridged_mask (min 0)" ),
                                        wxString( "microvia_stack_depth (max 2)" ),
                                        wxString( "hole_aspect_ratio (max 1)" ) } )
    {
        for( bool conditionFirst : { true, false } )
        {
            BOOST_TEST_CONTEXT( constraint << ", condition first: " << conditionFirst )
            {
                wxString condition = wxS( "(condition \"B.Type == 'Graphic'\")" );
                wxString body = wxString::Format( wxS( "(constraint %s)" ), constraint );
                wxString source = wxS( "(version 1)\n(rule test\n" )
                                  + ( conditionFirst ? condition + wxS( "\n" ) + body
                                                     : body + wxS( "\n" ) + condition ) + wxS( "\n)" );
                std::vector<std::shared_ptr<DRC_RULE>> rules;
                WX_STRING_REPORTER reporter;
                wxString controlSource = source;
                controlSource.Replace( wxS( "B.Type" ), wxS( "A.Type" ) );
                DRC_RULES_PARSER controlParser( controlSource, wxS( "single item control" ) );
                controlParser.Parse( rules, &reporter );
                BOOST_REQUIRE_MESSAGE( !reporter.GetMessages().Contains( wxS( "ERROR:" ) ), reporter.GetMessages() );
                reporter.Clear();

                DRC_RULES_PARSER parser( source, wxS( "single item preflight" ) );
                parser.Parse( rules, &reporter );
                BOOST_CHECK_MESSAGE( reporter.GetMessages().Contains( wxS( "Item 'B'" ) ),
                                     reporter.GetMessages() );

                DRC_RULES_PARSER throwingParser( source, wxS( "single item preflight" ) );
                BOOST_CHECK_EXCEPTION( throwingParser.Parse( rules, nullptr ), PARSE_ERROR,
                        [conditionFirst]( const PARSE_ERROR& error )
                        {
                            return error.What().Contains( wxS( "Item 'B' is not available" ) )
                                   && error.lineNumber == ( conditionFirst ? 3 : 4 );
                        } );
            }
        }
    }
}


BOOST_AUTO_TEST_CASE( PairConditionsInSingleItemRules )
{
    PROPERTY_MANAGER::Instance().Rebuild();

    for( const wxString& body : {
                 wxString( "(condition \"A.intersectsFrontCourtyard(B.Parent)\")"
                           "(constraint assertion \"A.Type == 'Graphic'\")" ),
                 wxString( "(condition \"AB.isCoupledDiffPair()\")(constraint hole_size (min 0.2mm))" ),
                 wxString( "(constraint assertion \"B.Type == 'Graphic'\")" ),
                 wxString( "(constraint assertion \"A.intersectsFrontCourtyard(B.Parent.getField('Reference'))\")" ),
                 wxString( "(condition \"B.Type == 'Graphic'\")(constraint clearance (min 0.2mm))"
                           "(constraint hole_size (min 0.2mm))" ),
                 wxString( "(condition \"AB.isCoupledDiffPair() && B.Type == 'Track'\")"
                           "(constraint length (max 100mm))" ) } )
    {
        BOOST_TEST_CONTEXT( body )
        {
            std::vector<std::shared_ptr<DRC_RULE>> rules;
            DRC_RULES_PARSER parser( wxS( "(version 1)(rule test " ) + body + wxS( ")" ), wxS( "preflight" ) );
            BOOST_CHECK_EXCEPTION( parser.Parse( rules, nullptr ), PARSE_ERROR,
                    []( const PARSE_ERROR& error )
                    {
                        return error.What().Contains( wxS( "Item 'B' is not available" ) );
                    } );
        }
    }

    for( const wxString& body : {
                 wxString( "(condition \"A.Reference == 'B.Width'\")(constraint hole_size (min 0.2mm))" ),
                 wxString( "(constraint assertion \"A.Type == 'Graphic'\")" ),
                 wxString( "(condition \"A.intersectsFrontCourtyard(B.Parent)\")"
                           "(constraint physical_clearance (min 100mm))" ),
                 wxString( "(condition \"AB.isCoupledDiffPair()\")(constraint diff_pair_gap (min 0.2mm))" ),
                 wxString( "(condition \"AB.isCoupledDiffPair()\")(constraint track_width (min 0.2mm))" ),
                 wxString( "(condition \"AB.isCoupledDiffPair()\")(constraint diff_pair_uncoupled (max 1mm))" ),
                 wxString( "(condition \"AB.isCoupledDiffPair()\")(constraint length (max 100mm))" ),
                 wxString( "(condition \"AB.isCoupledDiffPair()\")(constraint net_chain_length (max 100mm))" ),
                 wxString( "(condition \"AB.isCoupledDiffPair()\")(constraint skew (max 1mm))" ),
                 wxString( "(condition \"B.Type == 'Track'\")(constraint track_width (min 0.2mm))" ),
                 wxString( "(condition \"B.Type == 'Track'\")(constraint track_angle (min 45))" ),
                 wxString( "(condition \"B.Type == 'Zone'\")(constraint thermal_relief_gap (min 0.2mm))" ) } )
    {
        BOOST_TEST_CONTEXT( body )
        {
            std::vector<std::shared_ptr<DRC_RULE>> rules;
            WX_STRING_REPORTER reporter;
            DRC_RULES_PARSER parser( wxS( "(version 1)(rule test " ) + body + wxS( ")" ), wxS( "preflight" ) );
            parser.Parse( rules, &reporter );
            BOOST_CHECK_MESSAGE( !reporter.GetMessages().Contains( wxS( "ERROR:" ) ), reporter.GetMessages() );
        }
    }
}


BOOST_AUTO_TEST_CASE( AssertionExpressionFailsRuleFile )
{
    PROPERTY_MANAGER::Instance().Rebuild();

    for( const wxString& expression :
         { wxString( "A.unknownMethod(1mm)" ), wxString( "A.existsOnLayer('F.Cu','B.Cu')" ),
           wxString( "A.Track_Width > 0.1mm" ) } )
    {
        BOOST_TEST_CONTEXT( expression )
        {
            wxString source = wxS( "(version 1)(rule test (constraint assertion \"" ) + expression + wxS( "\"))" );
            std::vector<std::shared_ptr<DRC_RULE>> rules;
            DRC_RULES_PARSER                       parser( source, wxS( "assertion expression" ) );

            BOOST_CHECK_EXCEPTION( parser.Parse( rules, nullptr ), PARSE_ERROR,
                                   []( const PARSE_ERROR& error )
                                   {
                                       return error.What().Contains( wxS( "Could not parse expression" ) );
                                   } );
        }
    }
}


BOOST_AUTO_TEST_CASE( PairItemDependency )
{
    auto requiresPairItems =
            []( const wxString& aExpr )
            {
                PCBEXPR_COMPILER compiler( new PCBEXPR_UNIT_RESOLVER() );
                PCBEXPR_UCODE    ucode;
                PCBEXPR_CONTEXT  preflight( NULL_CONSTRAINT, UNDEFINED_LAYER );

                BOOST_REQUIRE( compiler.Compile( aExpr, &ucode, &preflight ) );
                return ucode.RequiresPairItems();
            };

    BOOST_CHECK( !requiresPairItems( wxT( "A.Width == 1mm" ) ) );
    BOOST_CHECK( requiresPairItems( wxT( "B.Width == 1mm" ) ) );
    BOOST_CHECK( requiresPairItems( wxT( "AB.isCoupledDiffPair()" ) ) );
    BOOST_CHECK( !requiresPairItems( wxT( "A.Reference == 'B.Width'" ) ) );
}


BOOST_AUTO_TEST_SUITE_END()
