/*                                                                                                                    
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2026 KiCad Developers, see AUTHORS.txt for contributors.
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

#ifndef DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA_H_
#define DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA_H_

#include "drc_re_base_constraint_data.h"
#include <drc/drc_rule.h>


class DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA : public DRC_RE_BASE_CONSTRAINT_DATA
{
public:
    DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA() = default;

    explicit DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA( const DRC_RE_BASE_CONSTRAINT_DATA& aBaseData ) :
            DRC_RE_BASE_CONSTRAINT_DATA( aBaseData )
    {
    }

    explicit DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA( int aId, const wxString& aRuleName,
                                                    bool aDisallowThroughVias = false, bool aDisallowMicroVias = false,
                                                    bool aDisallowBlindVias = false ) :
            DRC_RE_BASE_CONSTRAINT_DATA( aId, aRuleName ),
            m_disallowThroughVias( aDisallowThroughVias ),
            m_disallowMicroVias( aDisallowMicroVias ),
            m_disallowBlindVias( aDisallowBlindVias )
    {
    }

    virtual ~DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA() = default;

    BITMAPS GetOverlayBitmap() const override { return BITMAPS::constraint_vias_under_smd; }

    std::vector<DRC_RE_FIELD_POSITION> GetFieldPositions() const override
    {
        return {
            { 400, 615, 52, _( "Disallow through vias" ), LABEL_POSITION::RIGHT,
              _( "Forbid through vias under surface mount pads" ) },
            { 400, 615, 92, _( "Disallow microvias" ), LABEL_POSITION::RIGHT,
              _( "Forbid microvias under surface mount pads" ) },
            { 400, 615, 132, _( "Disallow blind vias" ), LABEL_POSITION::RIGHT,
              _( "Forbid blind vias under surface mount pads" ) },
        };
    }

    VALIDATION_RESULT Validate() const override
    {
        VALIDATION_RESULT result;

        if( !m_disallowThroughVias && !m_disallowMicroVias && !m_disallowBlindVias )
        {
            result.AddError( _( "At least one via type must be selected" ) );
        }

        return result;
    }

    std::vector<wxString> GetConstraintClauses( const RULE_GENERATION_CONTEXT& aContext ) const override
    {
        if( !m_disallowThroughVias && !m_disallowMicroVias && !m_disallowBlindVias )
            return {};

        return { wxString::Format( wxS( "(constraint physical_hole_clearance (min %smm))" ),
                                   formatDouble( m_minClearance ) ) };
    }

    wxString GetConditionPredicate() const override
    {
        wxString viaTypes = viaTypeExpression();

        if( viaTypes.IsEmpty() )
            return wxEmptyString;

        return viaTypes + wxS( " && B.Pad_Type == 'SMD'" );
    }

    wxString GenerateRule( const RULE_GENERATION_CONTEXT& aContext ) override
    {
        RULE_GENERATION_CONTEXT ctx = aContext;

        wxString predicate = GetConditionPredicate();

        if( ctx.conditionExpression.IsEmpty() )
            ctx.conditionExpression = predicate;
        else
            ctx.conditionExpression = predicate + wxS( " && " ) + ctx.conditionExpression;

        return buildRule( ctx, GetConstraintClauses( ctx ) );
    }

    bool GetDisallowThroughVias() const { return m_disallowThroughVias; }
    void SetDisallowThroughVias( bool aValue ) { m_disallowThroughVias = aValue; }

    bool GetDisallowMicroVias() const { return m_disallowMicroVias; }
    void SetDisallowMicroVias( bool aValue ) { m_disallowMicroVias = aValue; }

    bool GetDisallowBlindVias() const { return m_disallowBlindVias; }
    void SetDisallowBlindVias( bool aValue ) { m_disallowBlindVias = aValue; }

    double GetMinClearance() const { return m_minClearance; }
    void   SetMinClearance( double aValue ) { m_minClearance = aValue; }

    void CopyFrom( const ICopyable& aSource ) override
    {
        const auto& source = dynamic_cast<const DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA&>( aSource );

        DRC_RE_BASE_CONSTRAINT_DATA::CopyFrom( source );

        m_disallowThroughVias = source.m_disallowThroughVias;
        m_disallowMicroVias = source.m_disallowMicroVias;
        m_disallowBlindVias = source.m_disallowBlindVias;
        m_minClearance = source.m_minClearance;
    }

private:
    // A choice is parenthesised because && binds looser than || here, so a bare alternation
    // would swallow whatever the rule's own condition adds after it
    wxString viaTypeExpression() const
    {
        if( m_disallowThroughVias && m_disallowMicroVias && m_disallowBlindVias )
            return wxS( "A.Type == 'Via'" );

        wxArrayString terms;

        if( m_disallowThroughVias )
            terms.Add( wxS( "A.Via_Type == 'Through'" ) );
        if( m_disallowMicroVias )
            terms.Add( wxS( "A.Via_Type == 'Micro'" ) );
        if( m_disallowBlindVias )
            terms.Add( wxS( "A.Via_Type == 'Blind'" ) );

        if( terms.IsEmpty() )
            return wxEmptyString;

        if( terms.GetCount() == 1 )
            return terms[0];

        wxString expr = wxJoin( terms, '|' );
        expr.Replace( wxS( "|" ), wxS( " || " ) );

        return wxS( "( " ) + expr + wxS( " )" );
    }

    bool m_disallowThroughVias{ true };
    bool m_disallowMicroVias{ true };
    bool m_disallowBlindVias{ true };

    double m_minClearance{ 0.01 };
};

#endif // DRC_RE_VIAS_UNDER_SMD_CONSTRAINT_DATA_H_
