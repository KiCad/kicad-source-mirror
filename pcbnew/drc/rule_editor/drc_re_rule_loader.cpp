/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 KiCad Developers, see AUTHORS.txt for contributors.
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

#include "drc_re_rule_loader.h"

#include <base_units.h>
#include <reporter.h>
#include <component_classes/component_class_assignment_rule.h>
#include <drc/drc_rule_parser.h>
#include <drc/drc_rule_condition.h>
#include <wx/ffile.h>

#include <algorithm>
#include <optional>
#include <tuple>
#include <utility>

#include "drc_re_via_style_constraint_data.h"
#include "drc_re_rtg_diff_pair_constraint_data.h"
#include "drc_re_min_txt_ht_th_constraint_data.h"
#include "drc_re_routing_width_constraint_data.h"
#include "drc_re_abs_length_two_constraint_data.h"
#include "drc_re_numeric_input_constraint_data.h"
#include "drc_re_custom_rule_constraint_data.h"
#include "drc_re_bool_input_constraint_data.h"
#include "drc_re_vias_under_smd_constraint_data.h"
#include "drc_re_allowed_orientation_constraint_data.h"
#include "drc_re_permitted_layers_constraint_data.h"
#include "drc_re_numeric_constraint_types.h"
#include "drc_re_custom_rule_constraint_data.h"
#include "drc_rule_editor_utils.h"


DRC_RULE_LOADER::DRC_RULE_LOADER()
{
}


double DRC_RULE_LOADER::toMM( int aValue )
{
    return aValue / 1000000.0;
}


double DRC_RULE_LOADER::toPS( int aValue )
{
    return aValue / pcbIUScale.IU_PER_PS;
}


const DRC_CONSTRAINT* DRC_RULE_LOADER::findConstraint( const DRC_RULE& aRule, DRC_CONSTRAINT_T aType )
{
    for( const DRC_CONSTRAINT& constraint : aRule.m_Constraints )
    {
        if( constraint.m_Type == aType )
            return &constraint;
    }

    return nullptr;
}


static bool isSymmetricMinOptMax( const DRC_CONSTRAINT* aConstraint )
{
    if( !aConstraint )
        return true;

    const auto& value = aConstraint->GetValue();

    if( !value.HasMin() || !value.HasOpt() || !value.HasMax() )
        return true;

    return ( value.Opt() - value.Min() ) == ( value.Max() - value.Opt() );
}


// The width and gap panels write min, opt and max around one optimum, so a range missing any of them
// would be rewritten
static bool isSymmetricTriple( const DRC_CONSTRAINT* aConstraint )
{
    if( !aConstraint )
        return true;

    const auto& value = aConstraint->GetValue();

    return value.HasMin() && value.HasOpt() && value.HasMax() && isSymmetricMinOptMax( aConstraint );
}


// A panel writes the predicate it holds back as "predicate && rest", so it can only take a
// condition that is already in that form
static std::optional<wxString> takeLeadingPredicate( const wxString& aCondition, const wxString& aPredicate )
{
    wxString condition = aCondition;
    condition.Trim( true ).Trim( false );

    if( condition == aPredicate )
        return wxString();

    wxString rest;

    if( !condition.StartsWith( aPredicate + wxS( " &&" ), &rest ) )
        return std::nullopt;

    rest.Trim( true ).Trim( false );

    if( rest.IsEmpty() )
        return std::nullopt;

    return rest;
}


static bool isMinOnly( const DRC_CONSTRAINT* aConstraint )
{
    if( !aConstraint )
        return true;

    const auto& value = aConstraint->GetValue();

    return value.HasMin() && !value.HasOpt() && !value.HasMax();
}


// An absent bound reads back as the largest value of its type, so a panel that writes a bound
// out cannot be given a range that names only the other end.
static bool hasBothBounds( const DRC_CONSTRAINT* aConstraint )
{
    return !aConstraint || ( aConstraint->GetValue().HasMin() && aConstraint->GetValue().HasMax() );
}


static bool hasMaxBound( const DRC_CONSTRAINT* aConstraint )
{
    return !aConstraint || aConstraint->GetValue().HasMax();
}


// The DRC lexer treats a line whose first non-blank character is # as a comment
static bool isOnCommentLine( const wxString& aContent, size_t aPos )
{
    size_t lineStart = aPos == 0 ? wxString::npos : aContent.rfind( '\n', aPos - 1 );

    for( size_t i = ( lineStart == wxString::npos ) ? 0 : lineStart + 1; i <= aPos; ++i )
    {
        if( !wxIsspace( aContent[i] ) )
            return aContent[i] == '#';
    }

    return false;
}


// Offset of the paren closing the expression opened at aOpen, or npos when unbalanced
static size_t findClosingParen( const wxString& aContent, size_t aOpen )
{
    int  parenCount = 0;
    bool inString = false;
    bool escaped = false;

    for( size_t i = aOpen; i < aContent.length(); ++i )
    {
        wxUniChar c = aContent[i];

        if( escaped )
        {
            escaped = false;
            continue;
        }

        if( c == '\\' )
        {
            escaped = true;
            continue;
        }

        if( c == '"' )
        {
            inString = !inString;
            continue;
        }

        if( inString )
            continue;

        if( c == '#' && isOnCommentLine( aContent, i ) )
        {
            i = aContent.find( '\n', i );

            if( i == wxString::npos )
                break;
        }
        else if( c == '(' )
        {
            parenCount++;
        }
        else if( c == ')' )
        {
            if( --parenCount == 0 )
                return i;
        }
    }

    return wxString::npos;
}


// Span of the next top-level expression at or after aFrom, skipping comments
static std::pair<size_t, size_t> findNextExpression( const wxString& aContent, size_t aFrom )
{
    for( size_t i = aFrom; i < aContent.length(); ++i )
    {
        if( aContent[i] == '#' && isOnCommentLine( aContent, i ) )
        {
            i = aContent.find( '\n', i );

            if( i == wxString::npos )
                break;
        }
        else if( aContent[i] == '(' )
        {
            size_t close = findClosingParen( aContent, i );

            if( close == wxString::npos )
                break;

            return { i, close + 1 };
        }
    }

    return { wxString::npos, wxString::npos };
}


static bool isVersionExpression( const wxString& aContent, size_t aOpen )
{
    size_t keyword = aOpen + 1;

    while( keyword < aContent.length() )
    {
        if( aContent[keyword] == '#' && isOnCommentLine( aContent, keyword ) )
            keyword = aContent.find( '\n', keyword );
        else if( wxIsspace( aContent[keyword] ) )
            keyword++;
        else
            break;
    }

    return keyword != wxString::npos && aContent.compare( keyword, 7, wxS( "version" ) ) == 0;
}


// Version clauses may repeat anywhere, so the next rule is the next expression that is not one
static std::pair<size_t, size_t> findNextRule( const wxString& aContent, size_t aFrom )
{
    std::pair<size_t, size_t> span = findNextExpression( aContent, aFrom );

    while( span.first != wxString::npos && isVersionExpression( aContent, span.first ) )
        span = findNextExpression( aContent, span.second );

    return span;
}


// No layer clause means all layers, which an entry stores as an empty set.
static LSET ruleLayers( const DRC_RULE& aRule )
{
    if( aRule.m_LayerCondition == LSET::AllLayersMask() )
        return LSET();

    return aRule.m_LayerCondition;
}


static std::shared_ptr<DRC_RE_BASE_CONSTRAINT_DATA> makeCustomRuleData( const DRC_RULE& aRule )
{
    auto customData = std::make_shared<DRC_RE_CUSTOM_RULE_CONSTRAINT_DATA>();
    customData->SetRuleName( aRule.m_Name );
    return customData;
}


wxString DRC_RULE_LOADER::ExtractRuleBody( const wxString& aOriginalText )
{
    // Comment lines live in the comment field, not in the body.
    wxArrayString kept;

    for( const wxString& line : wxSplit( aOriginalText, '\n', '\0' ) )
    {
        wxString trimmed = line;
        trimmed.Trim( false );

        if( !trimmed.StartsWith( wxS( "#" ) ) )
            kept.Add( line );
    }

    wxString text = wxJoin( kept, '\n', '\0' );

    int ruleKeyword = text.Find( wxS( "rule " ) );
    if( ruleKeyword == wxNOT_FOUND )
        return aOriginalText;

    int bodyStart = text.find( '(', ruleKeyword + 5 );
    if( bodyStart == (int) wxString::npos )
        return aOriginalText;

    // Take the first clause from the start of its line so it keeps its indent beside the others
    size_t lineStart = text.rfind( '\n', bodyStart );
    lineStart = ( lineStart == wxString::npos ) ? 0 : lineStart + 1;

    bool ownLine = text.find_first_not_of( wxS( " \t" ), lineStart ) == (size_t) bodyStart;

    wxString body = text.Mid( ownLine ? lineStart : bodyStart );
    body.Trim( true );

    if( body.EndsWith( wxS( ")" ) ) )
        body = body.Left( body.Length() - 1 );
    body.Trim( true );

    // The body is edited and saved without the indent the lines share; FormatRule puts one back
    wxArrayString           lines = wxSplit( body, '\n', '\0' );
    std::optional<wxString> indent;

    for( size_t i = ownLine ? 0 : 1; i < lines.size(); ++i )
    {
        size_t textStart = lines[i].find_first_not_of( wxS( " \t" ) );

        if( textStart == wxString::npos )
            continue;

        wxString lead = lines[i].Left( textStart );

        if( !indent )
            indent = lead;

        size_t common = 0;

        while( common < indent->length() && common < lead.length() && ( *indent )[common] == lead[common] )
            ++common;

        indent = indent->Left( common );
    }

    if( !indent || indent->IsEmpty() )
        return body;

    for( size_t i = ownLine ? 0 : 1; i < lines.size(); ++i )
    {
        if( lines[i].StartsWith( *indent ) )
            lines[i] = lines[i].Mid( indent->length() );
    }

    return wxJoin( lines, '\n', '\0' );
}


wxString DRC_RULE_LOADER::ExtractRuleComment( const wxString& aOriginalText )
{
    wxString      comment;
    wxArrayString lines = wxSplit( aOriginalText, '\n', '\0' );

    for( const wxString& line : lines )
    {
        wxString trimmed = line;
        trimmed.Trim( false );

        if( trimmed.StartsWith( wxS( "#" ) ) )
        {
            wxString commentLine = trimmed.Mid( 1 );
            commentLine.Trim( false );

            if( !comment.IsEmpty() )
                comment += wxS( "\n" );

            comment += commentLine;
        }
    }

    return comment;
}


wxString DRC_RULE_LOADER::cleanStrippedCondition( const wxString& aCondition )
{
    wxString cleaned = aCondition;

    // Strip empty parentheses left over from removing conditions
    wxString prev;
    do
    {
        prev = cleaned;
        cleaned.Replace( wxS( "()" ), wxS( "" ) );
    } while( cleaned != prev );

    cleaned.Replace( wxS( "&& &&" ), wxS( "&&" ) );
    cleaned.Replace( wxS( "|| ||" ), wxS( "||" ) );
    cleaned.Trim( true ).Trim( false );
    if( cleaned.StartsWith( wxS( "&&" ) ) )
        cleaned = cleaned.Mid( 2 ).Trim( false );
    if( cleaned.EndsWith( wxS( "&&" ) ) )
        cleaned = cleaned.Left( cleaned.Length() - 2 ).Trim( true );
    if( cleaned.StartsWith( wxS( "||" ) ) )
        cleaned = cleaned.Mid( 2 ).Trim( false );
    if( cleaned.EndsWith( wxS( "||" ) ) )
        cleaned = cleaned.Left( cleaned.Length() - 2 ).Trim( true );

    return cleaned;
}


std::shared_ptr<DRC_RE_BASE_CONSTRAINT_DATA>
DRC_RULE_LOADER::createConstraintData( DRC_RULE_EDITOR_CONSTRAINT_NAME   aPanel,
                                        const DRC_RULE&                   aRule,
                                        const std::set<DRC_CONSTRAINT_T>& aClaimedConstraints )
{
    switch( aPanel )
    {
    case VIA_STYLE:
    {
        auto data = std::make_shared<DRC_RE_VIA_STYLE_CONSTRAINT_DATA>();
        data->SetRuleName( aRule.m_Name );
        data->SetConstraintCode( "via_style" );

        const DRC_CONSTRAINT* viaDia = findConstraint( aRule, VIA_DIAMETER_CONSTRAINT );
        const DRC_CONSTRAINT* holeSize = findConstraint( aRule, HOLE_SIZE_CONSTRAINT );

        if( viaDia )
        {
            data->SetMinViaDiameter( toMM( viaDia->GetValue().Min() ) );

            if( viaDia->GetValue().HasMax() )
                data->SetMaxViaDiameter( toMM( viaDia->GetValue().Max() ) );

            if( viaDia->GetValue().HasOpt() )
                data->SetOptViaDiameter( toMM( viaDia->GetValue().Opt() ) );
        }

        if( holeSize )
        {
            data->SetMinViaHoleSize( toMM( holeSize->GetValue().Min() ) );

            if( holeSize->GetValue().HasMax() )
                data->SetMaxViaHoleSize( toMM( holeSize->GetValue().Max() ) );

            if( holeSize->GetValue().HasOpt() )
                data->SetOptViaHoleSize( toMM( holeSize->GetValue().Opt() ) );
        }

        wxString condition = aRule.m_Condition ? aRule.m_Condition->GetExpression() : wxString();

        if( condition.Contains( wxS( "Via_Type" ) ) )
        {
            std::optional<wxString> rest;

            for( VIA_STYLE_TYPE type :
                 { VIA_STYLE_TYPE::MICRO, VIA_STYLE_TYPE::THROUGH, VIA_STYLE_TYPE::BLIND, VIA_STYLE_TYPE::BURIED } )
            {
                data->SetViaType( type );
                rest = takeLeadingPredicate( condition, data->GetConditionPredicate() );

                if( rest )
                    break;
            }

            // The panel's choice cannot write back any other via type test
            if( !rest )
                return makeCustomRuleData( aRule );

            condition = *rest;
        }

        data->SetRuleCondition( condition );

        return data;
    }

    case ROUTING_DIFF_PAIR:
    {
        const DRC_CONSTRAINT* trackWidth = findConstraint( aRule, TRACK_WIDTH_CONSTRAINT );
        const DRC_CONSTRAINT* diffGap = findConstraint( aRule, DIFF_PAIR_GAP_CONSTRAINT );
        const DRC_CONSTRAINT* uncoupled = findConstraint( aRule, MAX_UNCOUPLED_CONSTRAINT );

        if( !isSymmetricTriple( trackWidth ) || !isSymmetricTriple( diffGap ) || !hasMaxBound( uncoupled ) )
            return makeCustomRuleData( aRule );

        auto data = std::make_shared<DRC_RE_ROUTING_DIFF_PAIR_CONSTRAINT_DATA>();
        data->SetRuleName( aRule.m_Name );
        data->SetConstraintCode( "diff_pair_gap" );

        if( trackWidth )
        {
            double opt = toMM( trackWidth->GetValue().PinnedOpt() );
            double min = toMM( trackWidth->GetValue().Min() );

            data->SetOptWidth( opt );
            data->SetWidthTolerance( opt - min );
        }

        if( diffGap )
        {
            double opt = toMM( diffGap->GetValue().PinnedOpt() );
            double min = toMM( diffGap->GetValue().Min() );

            data->SetOptGap( opt );
            data->SetGapTolerance( opt - min );
        }

        if( uncoupled )
        {
            data->SetMaxUncoupledLength( toMM( uncoupled->GetValue().Max() ) );
        }

        return data;
    }

    case MINIMUM_TEXT_HEIGHT_AND_THICKNESS:
    {
        const DRC_CONSTRAINT* textHeight = findConstraint( aRule, TEXT_HEIGHT_CONSTRAINT );
        const DRC_CONSTRAINT* textThickness = findConstraint( aRule, LINE_WIDTH_CONSTRAINT );

        // The panel saves only minimums, so a max or opt would be lost on edit
        if( !isMinOnly( textHeight ) || !isMinOnly( textThickness ) )
            return makeCustomRuleData( aRule );

        auto data = std::make_shared<DRC_RE_MINIMUM_TEXT_HEIGHT_THICKNESS_CONSTRAINT_DATA>();
        data->SetRuleName( aRule.m_Name );
        data->SetConstraintCode( "text_height" );

        if( textHeight )
            data->SetMinTextHeight( toMM( textHeight->GetValue().Min() ) );

        if( textThickness )
            data->SetMinTextThickness( toMM( textThickness->GetValue().Min() ) );

        return data;
    }

    case ROUTING_WIDTH:
    {
        const DRC_CONSTRAINT* trackWidth = findConstraint( aRule, TRACK_WIDTH_CONSTRAINT );

        if( !isSymmetricTriple( trackWidth ) )
            return makeCustomRuleData( aRule );

        auto data = std::make_shared<DRC_RE_ROUTING_WIDTH_CONSTRAINT_DATA>();
        data->SetRuleName( aRule.m_Name );
        data->SetConstraintCode( "track_width" );

        if( trackWidth )
        {
            double opt = toMM( trackWidth->GetValue().PinnedOpt() );
            double min = toMM( trackWidth->GetValue().Min() );

            data->SetOptWidth( opt );
            data->SetWidthTolerance( opt - min );
        }

        return data;
    }

    case ABSOLUTE_LENGTH:
    {
        const DRC_CONSTRAINT* length = findConstraint( aRule, LENGTH_CONSTRAINT );

        if( !isSymmetricMinOptMax( length ) || !hasBothBounds( length ) )
            return makeCustomRuleData( aRule );

        auto data = std::make_shared<DRC_RE_ABSOLUTE_LENGTH_TWO_CONSTRAINT_DATA>();
        data->SetRuleName( aRule.m_Name );
        data->SetConstraintCode( "length" );

        if( length )
        {
            bool timeDomain = length->GetOption( DRC_CONSTRAINT::OPTIONS::TIME_DOMAIN );

            auto convert = [&]( int aValue )
            {
                return timeDomain ? toPS( aValue ) : toMM( aValue );
            };

            double min = convert( length->GetValue().Min() );
            double max = convert( length->GetValue().Max() );

            // A rule without an optimum gets the window center, so saving keeps its min and max.
            double opt = length->GetValue().HasOpt() ? convert( length->GetValue().PinnedOpt() ) : ( min + max ) / 2.0;

            data->SetTimeDomain( timeDomain );
            data->SetOptimumLength( opt );
            data->SetTolerance( ( max - min ) / 2.0 );
        }

        return data;
    }

    case MATCHED_LENGTH_DIFF_PAIR:
    {
        const DRC_CONSTRAINT* length = findConstraint( aRule, LENGTH_CONSTRAINT );
        const DRC_CONSTRAINT* skew = findConstraint( aRule, SKEW_CONSTRAINT );

        if( !isSymmetricMinOptMax( length ) || !hasBothBounds( length ) || !hasMaxBound( skew ) )
            return makeCustomRuleData( aRule );

        auto data = std::make_shared<DRC_RE_MATCHED_LENGTH_DIFF_PAIR_CONSTRAINT_DATA>();
        data->SetRuleName( aRule.m_Name );
        data->SetConstraintCode( "length" );

        if( length )
        {
            double minMM = toMM( length->GetValue().Min() );
            double maxMM = toMM( length->GetValue().Max() );

            // A rule without an optimum gets the window center, so saving keeps its min and max
            double optMM = length->GetValue().HasOpt() ? toMM( length->GetValue().PinnedOpt() )
                                                       : ( minMM + maxMM ) / 2.0;

            data->SetOptimumLength( optMM );
            data->SetTolerance( ( maxMM - minMM ) / 2.0 );
        }

        if( skew )
        {
            data->SetMaxSkew( toMM( skew->GetValue().Max() ) );
            data->SetWithinDiffPairs( skew->GetOption( DRC_CONSTRAINT::OPTIONS::SKEW_WITHIN_DIFF_PAIRS ) );
        }

        return data;
    }

    case PERMITTED_LAYERS:
    {
        auto data = std::make_shared<DRC_RE_PERMITTED_LAYERS_CONSTRAINT_DATA>();
        data->SetRuleName( aRule.m_Name );

        const DRC_CONSTRAINT* constraint = findConstraint( aRule, ASSERTION_CONSTRAINT );

        if( constraint && constraint->m_Test )
        {
            wxString expr = constraint->m_Test->GetExpression();

            data->SetTopLayerEnabled( expr.Contains( wxS( "F.Cu" ) ) );
            data->SetBottomLayerEnabled( expr.Contains( wxS( "B.Cu" ) ) );

            // Check for layer references the panel can't represent
            wxString remaining = expr;
            remaining.Replace( wxS( "A.Layer == 'F.Cu'" ), wxS( "" ) );
            remaining.Replace( wxS( "A.Layer == 'B.Cu'" ), wxS( "" ) );

            if( remaining.Contains( wxS( "A.Layer" ) ) )
            {
                // Inner or non-standard layers — fall back to custom rule
                auto customData = std::make_shared<DRC_RE_CUSTOM_RULE_CONSTRAINT_DATA>();
                customData->SetRuleName( aRule.m_Name );
                return customData;
            }
        }

        return data;
    }

    case ALLOWED_ORIENTATION:
    {
        auto data = std::make_shared<DRC_RE_ALLOWED_ORIENTATION_CONSTRAINT_DATA>();
        data->SetRuleName( aRule.m_Name );
        data->SetConstraintCode( wxS( "allowed_orientation" ) );

        const DRC_CONSTRAINT* constraint = findConstraint( aRule, ASSERTION_CONSTRAINT );

        if( constraint && constraint->m_Test )
        {
            wxString expr = constraint->m_Test->GetExpression();

            data->SetIsZeroDegreesAllowed( expr.Contains( wxS( "== 0 deg" ) ) );
            data->SetIsNinetyDegreesAllowed( expr.Contains( wxS( "== 90 deg" ) ) );
            data->SetIsOneEightyDegreesAllowed( expr.Contains( wxS( "== 180 deg" ) ) );
            data->SetIsTwoSeventyDegreesAllowed( expr.Contains( wxS( "== 270 deg" ) ) );

            if( data->GetIsZeroDegreesAllowed() && data->GetIsNinetyDegreesAllowed()
                && data->GetIsOneEightyDegreesAllowed() && data->GetIsTwoSeventyDegreesAllowed() )
            {
                data->SetIsAllDegreesAllowed( true );
                return data;
            }

            if( data->GetIsZeroDegreesAllowed() || data->GetIsNinetyDegreesAllowed()
                || data->GetIsOneEightyDegreesAllowed() || data->GetIsTwoSeventyDegreesAllowed() )
            {
                return data;
            }

            // Non-standard angles cannot be represented by the
            // orientation panel, fall back to custom rule
            auto customData = std::make_shared<DRC_RE_CUSTOM_RULE_CONSTRAINT_DATA>();
            customData->SetRuleName( aRule.m_Name );
            return customData;
        }
        else
        {
            data->SetIsAllDegreesAllowed( true );
        }

        return data;
    }

    case VIAS_UNDER_SMD:
    {
        const DRC_CONSTRAINT* holeClearance = findConstraint( aRule, PHYSICAL_HOLE_CLEARANCE_CONSTRAINT );

        if( !holeClearance || !isMinOnly( holeClearance ) )
            return makeCustomRuleData( aRule );

        auto data = std::make_shared<DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA>();
        data->SetMinClearance( toMM( holeClearance->GetValue().Min() ) );
        data->SetRuleName( aRule.m_Name );
        data->SetConstraintCode( wxS( "physical_hole_clearance" ) );

        wxString condition = aRule.m_Condition ? aRule.m_Condition->GetExpression() : wxString();

        // The via types live in the condition, so the predicate differs with each selection. Each
        // one is rebuilt by the panel itself and tried, which keeps reading and writing in step.
        std::optional<wxString> rest;

        for( int selection = 1; selection < 8 && !rest; ++selection )
        {
            data->SetDisallowThroughVias( ( selection & 1 ) != 0 );
            data->SetDisallowMicroVias( ( selection & 2 ) != 0 );
            data->SetDisallowBlindVias( ( selection & 4 ) != 0 );

            rest = takeLeadingPredicate( condition, data->GetConditionPredicate() );
        }

        if( !rest )
            return makeCustomRuleData( aRule );

        data->SetRuleCondition( *rest );

        return data;
    }

    case CUSTOM_RULE:
    {
        auto data = std::make_shared<DRC_RE_CUSTOM_RULE_CONSTRAINT_DATA>();
        data->SetRuleName( aRule.m_Name );
        return data;
    }

    default:
    {
        // For numeric input types, create a generic numeric constraint data
        if( DRC_RULE_EDITOR_UTILS::IsNumericInputType( aPanel ) )
        {
            auto data = DRC_RULE_EDITOR_UTILS::CreateNumericConstraintData( aPanel );
            data->SetRuleName( aRule.m_Name );

            wxString code = DRC_RULE_EDITOR_UTILS::GetConstraintCode( aPanel );
            data->SetConstraintCode( code );

            // Find the first matching constraint from the claimed set
            for( DRC_CONSTRAINT_T type : aClaimedConstraints )
            {
                const DRC_CONSTRAINT* constraint = findConstraint( aRule, type );

                if( constraint )
                {
                    if( type == VIA_COUNT_CONSTRAINT || type == MICROVIA_STACK_DEPTH_CONSTRAINT )
                        data->SetNumericInputValue( constraint->GetValue().Max() );
                    else if( type == HOLE_ASPECT_RATIO_CONSTRAINT )
                        data->SetNumericInputValue( constraint->GetValue().Max() / 1000.0 );
                    else if( type == MIN_RESOLVED_SPOKES_CONSTRAINT )
                        data->SetNumericInputValue( constraint->GetValue().Min() );
                    else if( data->IsSigned() )
                    {
                        // Only opt has any effect, so rewriting another clause would change the board
                        if( !constraint->GetValue().HasOpt() )
                            return makeCustomRuleData( aRule );

                        data->SetNumericInputValue( toMM( constraint->GetValue().Opt() ) );
                    }
                    else
                        data->SetNumericInputValue( toMM( constraint->GetValue().Min() ) );

                    break;
                }
            }

            return data;
        }

        // Fallback to custom rule
        auto data = std::make_shared<DRC_RE_CUSTOM_RULE_CONSTRAINT_DATA>();
        data->SetRuleName( aRule.m_Name );
        return data;
    }
    }
}


std::vector<DRC_RE_LOADED_PANEL_ENTRY> DRC_RULE_LOADER::LoadRule( const DRC_RULE& aRule,
                                                                   const wxString& aOriginalText )
{
    std::vector<DRC_RE_LOADED_PANEL_ENTRY> entries;

    // Get condition expression if present
    wxString condition;

    if( aRule.m_Condition )
        condition = aRule.m_Condition->GetExpression();

    // Only the absolute length panel can hold time domain values.
    bool fitsStructuredPanels = true;

    for( const DRC_CONSTRAINT& constraint : aRule.m_Constraints )
    {
        if( constraint.GetOption( DRC_CONSTRAINT::OPTIONS::TIME_DOMAIN )
            && !( constraint.m_Type == LENGTH_CONSTRAINT && aRule.m_Constraints.size() == 1 ) )
        {
            fitsStructuredPanels = false;
            break;
        }
    }

    // Match the rule to panels
    std::vector<DRC_PANEL_MATCH> matches;

    if( fitsStructuredPanels )
        matches = m_matcher.MatchRule( aRule );

    for( DRC_PANEL_MATCH& match : matches )
    {
        if( match.panelType == PERMITTED_LAYERS && match.claimedConstraints.count( ASSERTION_CONSTRAINT ) )
        {
            const DRC_CONSTRAINT* assertion = findConstraint( aRule, ASSERTION_CONSTRAINT );

            if( assertion && assertion->m_Test )
            {
                wxString expr = assertion->m_Test->GetExpression();

                if( expr.Contains( wxS( "Orientation" ) ) && !expr.Contains( wxS( "Layer" ) ) )
                    match.panelType = ALLOWED_ORIENTATION;
            }
        }

        if( match.panelType == SILK_TO_SILK_CLEARANCE && match.claimedConstraints.count( SILK_CLEARANCE_CONSTRAINT ) )
        {
            if( !condition.IsEmpty()
                && ( condition.Contains( wxS( "L == 'F.Mask'" ) ) || condition.Contains( wxS( "L == 'B.Mask'" ) ) ) )
            {
                match.panelType = SILK_TO_SOLDERMASK_CLEARANCE;
            }
            else if( !condition.IsEmpty() && !condition.Contains( wxS( "L == 'F.SilkS'" ) )
                     && !condition.Contains( wxS( "L == 'B.SilkS'" ) ) )
            {
                match.panelType = CUSTOM_RULE;
            }
        }

        auto constraintData = createConstraintData( match.panelType, aRule, match.claimedConstraints );

        if( !constraintData )
            continue;

        // If createConstraintData returned a custom rule fallback (e.g. non-standard
        // orientation angles), update the panel type to match the actual data type
        auto customFallback = std::dynamic_pointer_cast<DRC_RE_CUSTOM_RULE_CONSTRAINT_DATA>( constraintData );

        if( customFallback && match.panelType != CUSTOM_RULE )
        {
            match.panelType = CUSTOM_RULE;
        }

        if( match.panelType == SILK_TO_SOLDERMASK_CLEARANCE )
        {
            wxString cleanedCondition = condition;

            // New format: L == 'F.Mask' || L == 'B.Mask'
            bool hasBothSides = condition.Contains( wxS( "L == 'F.Mask' || L == 'B.Mask'" ) );

            if( hasBothSides )
            {
                constraintData->SetLayers( { F_SilkS, B_SilkS } );
                constraintData->SetLayerSource( wxS( "" ) );

                cleanedCondition.Replace( wxS( "L == 'F.Mask' || L == 'B.Mask'" ), wxS( "" ) );
            }
            else
            {
                bool         isFront = condition.Contains( wxS( "F.Mask" ) );
                PCB_LAYER_ID layer = isFront ? F_SilkS : B_SilkS;
                constraintData->SetLayers( { layer } );
                constraintData->SetLayerSource( isFront ? wxS( "F.SilkS" ) : wxS( "B.SilkS" ) );

                cleanedCondition.Replace( wxS( "L == 'F.Mask'" ), wxS( "" ) );
                cleanedCondition.Replace( wxS( "L == 'B.Mask'" ), wxS( "" ) );
            }

            constraintData->SetRuleCondition( cleanStrippedCondition( cleanedCondition ) );
        }

        if( match.panelType == SILK_TO_SILK_CLEARANCE )
        {
            wxString cleanedCondition = condition;

            bool hasBothSides = condition.Contains( wxS( "L == 'F.SilkS' || L == 'B.SilkS'" ) );

            if( hasBothSides )
            {
                constraintData->SetLayers( { F_SilkS, B_SilkS } );
                constraintData->SetLayerSource( wxS( "" ) );

                cleanedCondition.Replace( wxS( "L == 'F.SilkS' || L == 'B.SilkS'" ), wxS( "" ) );
            }
            else if( condition.Contains( wxS( "L == 'F.SilkS'" ) ) || condition.Contains( wxS( "L == 'B.SilkS'" ) ) )
            {
                bool         isFront = condition.Contains( wxS( "F.SilkS" ) );
                PCB_LAYER_ID layer = isFront ? F_SilkS : B_SilkS;
                constraintData->SetLayers( { layer } );
                constraintData->SetLayerSource( isFront ? wxS( "F.SilkS" ) : wxS( "B.SilkS" ) );

                cleanedCondition.Replace( wxS( "L == 'F.SilkS'" ), wxS( "" ) );
                cleanedCondition.Replace( wxS( "L == 'B.SilkS'" ), wxS( "" ) );
            }

            constraintData->SetRuleCondition( cleanStrippedCondition( cleanedCondition ) );
        }

        if( match.panelType == CUSTOM_RULE && customFallback )
        {
            customFallback->SetRuleText( ExtractRuleBody( aOriginalText ) );
        }

        if( match.panelType != VIA_STYLE && match.panelType != SILK_TO_SOLDERMASK_CLEARANCE
            && match.panelType != SILK_TO_SILK_CLEARANCE && match.panelType != VIAS_UNDER_SMD )
            constraintData->SetRuleCondition( condition );

        // The silk branches above moved the side of the board out of the condition and into the
        // layers they own, so the entry takes what they wrote, not the text it was parsed from
        bool stripped = match.panelType == SILK_TO_SOLDERMASK_CLEARANCE || match.panelType == SILK_TO_SILK_CLEARANCE;

        wxString entryCondition = stripped ? constraintData->GetRuleCondition() : condition;
        LSET     entryLayers = stripped ? LSET( constraintData->GetLayers() ) : ruleLayers( aRule );

        DRC_RE_LOADED_PANEL_ENTRY entry( match.panelType, constraintData, aRule.m_Name, entryCondition,
                                         aRule.m_Severity, entryLayers );

        // Preserve original layer source text for round-trip fidelity
        wxString source = aRule.m_LayerSource;
        if( source.StartsWith( wxS( "'" ) ) && source.EndsWith( wxS( "'" ) ) )
            source = source.Mid( 1, source.Length() - 2 );

        entry.layerSource = stripped ? constraintData->GetLayerSource() : source;

        wxString comment = ExtractRuleComment( aOriginalText );
        if( !comment.IsEmpty() )
            constraintData->SetComment( comment );

        // Store original text only for the first entry to avoid duplication issues
        if( entries.empty() )
            entry.originalRuleText = aOriginalText;

        entries.push_back( std::move( entry ) );
    }

    // Text holds the whole rule body, so beside a panel entry it would drop or revive clauses on save,
    // and a predicate one part took out of the shared condition would leave it for the other parts
    if( entries.size() > 1
        && std::any_of( entries.begin(), entries.end(),
                        []( const DRC_RE_LOADED_PANEL_ENTRY& aEntry )
                        {
                            return aEntry.panelType == CUSTOM_RULE
                                   || !aEntry.constraintData->GetConditionPredicate().IsEmpty();
                        } ) )
    {
        entries.clear();
    }

    // If no matches, create a custom rule entry
    if( entries.empty() )
    {
        auto customData = std::make_shared<DRC_RE_CUSTOM_RULE_CONSTRAINT_DATA>();
        customData->SetRuleName( aRule.m_Name );
        customData->SetRuleCondition( condition );

        wxString comment = ExtractRuleComment( aOriginalText );
        if( !comment.IsEmpty() )
            customData->SetComment( comment );

        customData->SetRuleText( ExtractRuleBody( aOriginalText ) );

        DRC_RE_LOADED_PANEL_ENTRY entry( CUSTOM_RULE, customData, aRule.m_Name, condition, aRule.m_Severity,
                                         ruleLayers( aRule ) );
        wxString                  source = aRule.m_LayerSource;
        if( source.StartsWith( wxS( "'" ) ) && source.EndsWith( wxS( "'" ) ) )
            source = source.Mid( 1, source.Length() - 2 );
        entry.layerSource = source;
        entry.originalRuleText = aOriginalText;
        entries.push_back( std::move( entry ) );
    }

    for( DRC_RE_LOADED_PANEL_ENTRY& entry : entries )
        entry.originalEntryCount = static_cast<int>( entries.size() );

    return entries;
}


std::vector<DRC_RE_LOADED_PANEL_ENTRY> DRC_RULE_LOADER::LoadFromString( const wxString& aRulesText, bool* aParsed )
{
    std::vector<DRC_RE_LOADED_PANEL_ENTRY> allEntries;
    std::vector<std::shared_ptr<DRC_RULE>> parsedRules;

    m_fileTrivia = DRC_RE_FILE_TRIVIA();

    wxString rulesText = aRulesText;
    auto [start, end] = findNextExpression( rulesText, 0 );

    if( start == wxString::npos || !isVersionExpression( rulesText, start ) )
    {
        rulesText.Prepend( "(version 2)\n" );
        std::tie( start, end ) = findNextExpression( rulesText, 0 );
    }

    try
    {
        DRC_RULES_PARSER parser( rulesText, "Rule Loader" );
        parser.Parse( parsedRules, nullptr );
    }
    catch( const IO_ERROR& )
    {
        if( aParsed )
            *aParsed = false;

        return allEntries;
    }

    if( aParsed )
        *aParsed = true;

    // The parser accepted the text, so its non-version expressions are the rules in parse order
    // and everything between them is kept verbatim for the saver
    size_t pos = end;
    m_fileTrivia.header = rulesText.Left( pos );

    int ruleIndex = 0;

    for( const auto& rule : parsedRules )
    {
        wxString originalText;
        wxString leadingTrivia;

        std::tie( start, end ) = findNextRule( rulesText, pos );

        if( start != wxString::npos )
        {
            originalText = rulesText.Mid( start, end - start );
            leadingTrivia = rulesText.Mid( pos, start - pos );
            pos = end;
        }

        m_fileTrivia.leadingTrivia.push_back( leadingTrivia );

        std::vector<DRC_RE_LOADED_PANEL_ENTRY> ruleEntries = LoadRule( *rule, originalText );

        for( auto& entry : ruleEntries )
        {
            entry.sourceRule = ruleIndex;
            entry.ruleGroupId = ruleIndex + 1;
            allEntries.push_back( std::move( entry ) );
        }

        ruleIndex++;
    }

    m_fileTrivia.trailer = rulesText.Mid( pos );

    return allEntries;
}


wxString DRC_RULE_LOADER::ExtractRuleText( const wxString& aContent, const wxString& aRuleName )
{
    // Search for the rule by name, handling both quoted and unquoted names.
    // The quoted form includes the closing quote as a boundary so partial
    // matches like "Clearance" vs "Clearance for BGA" are not possible.
    // The unquoted form needs an explicit boundary check.
    wxString quotedSearch = wxString::Format( wxS( "(rule \"%s\"" ), aRuleName );
    wxString unquotedSearch = wxString::Format( wxS( "(rule %s" ), aRuleName );

    size_t startPos = aContent.find( quotedSearch );

    if( startPos == wxString::npos )
    {
        size_t pos = 0;

        while( ( pos = aContent.find( unquotedSearch, pos ) ) != wxString::npos )
        {
            size_t afterMatch = pos + unquotedSearch.length();

            if( afterMatch >= aContent.length()
                || aContent[afterMatch] == ')'
                || aContent[afterMatch] == ' '
                || aContent[afterMatch] == '\n'
                || aContent[afterMatch] == '\r'
                || aContent[afterMatch] == '\t' )
            {
                startPos = pos;
                break;
            }

            pos = afterMatch;
        }
    }

    if( startPos == wxString::npos )
        return wxEmptyString;

    size_t endPos = findClosingParen( aContent, startPos );

    if( endPos == wxString::npos )
        return wxEmptyString;

    return aContent.Mid( startPos, endPos - startPos + 1 );
}


std::vector<DRC_RE_LOADED_PANEL_ENTRY> DRC_RULE_LOADER::LoadFile( const wxString& aPath )
{
    std::vector<DRC_RE_LOADED_PANEL_ENTRY> allEntries;

    m_fileTrivia = DRC_RE_FILE_TRIVIA();

    wxFFile file( aPath, "r" );

    if( !file.IsOpened() )
        return allEntries;

    wxString content;
    file.ReadAll( &content );
    file.Close();

    return LoadFromString( content );
}
