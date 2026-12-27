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

#ifndef DRC_RE_NUMERIC_INPUT_CONSTRAINT_DATA_H_
#define DRC_RE_NUMERIC_INPUT_CONSTRAINT_DATA_H_

#include "drc_re_base_constraint_data.h"


class DRC_RE_NUMERIC_INPUT_CONSTRAINT_DATA : public DRC_RE_BASE_CONSTRAINT_DATA
{
public:
    DRC_RE_NUMERIC_INPUT_CONSTRAINT_DATA() = default;

    explicit DRC_RE_NUMERIC_INPUT_CONSTRAINT_DATA( const DRC_RE_BASE_CONSTRAINT_DATA& aBaseData ) :
            DRC_RE_BASE_CONSTRAINT_DATA( aBaseData )
    {
    }

    explicit DRC_RE_NUMERIC_INPUT_CONSTRAINT_DATA( int aId, double aNumericInputValue, const wxString& aRuleName ) :
            DRC_RE_BASE_CONSTRAINT_DATA( aId, aRuleName ),
            m_numericInputValue( aNumericInputValue )
    {
    }

    virtual ~DRC_RE_NUMERIC_INPUT_CONSTRAINT_DATA() = default;

    BITMAPS GetOverlayBitmap() const override { return BITMAPS::constraint_minimum_track_width; }

    std::vector<DRC_RE_FIELD_POSITION> GetFieldPositions() const override
    {
        return { { 20, 55, 32 } };
    }

    std::vector<wxString> GetConstraintClauses( const RULE_GENERATION_CONTEXT& aContext ) const override
    {
        wxString code = GetConstraintCode();
        wxString valueStr;

        if( code == "via_count" || code == "min_resolved_spokes" || code == "microvia_stack_depth" )
            valueStr = wxString::Format( "%d", (int) m_numericInputValue );
        else
            valueStr = formatDouble( m_numericInputValue );

        if( code == "via_count" || code == "microvia_stack_depth" || code == "hole_aspect_ratio" )
        {
            return { wxString::Format( "(constraint %s (max %s))", code, valueStr ) };
        }
        else if( code == "min_resolved_spokes" )
        {
            return { wxString::Format( "(constraint %s %s)", code, valueStr ) };
        }
        else if( code == "track_angle" )
        {
            return { wxString::Format( "(constraint %s (min %sdeg))", code, valueStr ) };
        }
        else if( IsSigned() )
        {
            return { wxString::Format( "(constraint %s (opt %smm))", code, valueStr ) };
        }
        else
        {
            return { wxString::Format( "(constraint %s (min %smm))", code, valueStr ) };
        }
    }

    wxString GenerateRule( const RULE_GENERATION_CONTEXT& aContext ) override
    {
        return buildRule( aContext, GetConstraintClauses( aContext ) );
    }

    double GetNumericInputValue() { return m_numericInputValue; }

    void SetNumericInputValue( double aNumericInput ) { m_numericInputValue = aNumericInput; }

    virtual bool IsIntegerOnly() const { return false; }

    virtual bool IsUnitless() const { return false; }

    /// A signed value is an expansion to apply (opt) rather than a limit to check (min).
    virtual bool IsSigned() const { return false; }

    VALIDATION_RESULT Validate() const override
    {
        VALIDATION_RESULT result;

        if( !IsSigned() && m_numericInputValue <= 0 )
            result.AddError( _( "Numeric input value must be greater than 0" ));

        return result;
    }

    void CopyFrom( const ICopyable& aSource ) override
    {
        const auto& source = dynamic_cast<const DRC_RE_NUMERIC_INPUT_CONSTRAINT_DATA&>( aSource );

        DRC_RE_BASE_CONSTRAINT_DATA::CopyFrom( source );

        m_numericInputValue = source.m_numericInputValue;
    }

private:
    double m_numericInputValue{ 0 };
};

#endif // DRC_RE_NUMERIC_INPUT_CONSTRAINT_DATA_H_
