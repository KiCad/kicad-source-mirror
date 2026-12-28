/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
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

#include <dialog_sim_format_value.h>
#include <sim/spice_value.h>
#include <core/kicad_algo.h>


DIALOG_SIM_FORMAT_VALUE::DIALOG_SIM_FORMAT_VALUE( wxWindow* aParent, SPICE_VALUE_FORMAT* aFormat ) :
        DIALOG_SIM_FORMAT_VALUE_BASE( aParent ),
        m_format( aFormat )
{
    OptOut( this );

    m_units = aFormat->Range;

    if( !m_units.IsEmpty()
        && ( m_units[0] == '~' || SPICE_VALUE::ParseSIPrefix( m_units[0] ) != SPICE_VALUE::PFX_NONE ) )
    {
        m_units = m_units.Mid( 1 );
    }

    if( m_units == wxS( "V" ) )
        SetTitle( wxString::Format( GetTitle(), _( "Voltage" ) ) );
    else if( m_units == wxS( "A" ) )
        SetTitle( wxString::Format( GetTitle(), _( "Current" ) ) );
    else if( m_units == wxS( "s" ) )
        SetTitle( wxString::Format( GetTitle(), _( "Time" ) ) );
    else if( m_units == wxS( "Hz" ) )
        SetTitle( wxString::Format( GetTitle(), _( "Frequency" ) ) );
    else if( m_units == wxS( "dB" ) )
        SetTitle( wxString::Format( GetTitle(), _( "Gain" ) ) );
    else if( m_units == wxS( "°" ) )
        SetTitle( wxString::Format( GetTitle(), _( "Phase" ) ) );
    else
        SetTitle( wxString::Format( GetTitle(), _( "Value" ) ) );

    m_precisionCtrl->SetValue( aFormat->Precision );

    const std::vector<wxString> ranges = SPICE_VALUE_FORMAT::Ranges( m_units );

    // Entry 0 is the translated "Auto" from the form
    for( size_t ii = 1; ii < ranges.size(); ++ii )
        m_rangeCtrl->Append( SPICE_VALUE_FORMAT::RangeLabel( ranges[ii] ) );

    m_rangeCtrl->SetSelection( SPICE_VALUE_FORMAT::RangeIndex( aFormat->Range, m_units ) );
}


bool DIALOG_SIM_FORMAT_VALUE::TransferDataFromWindow()
{
    m_format->Precision = std::clamp( m_precisionCtrl->GetValue(), 1, 9 );
    m_format->Range = SPICE_VALUE_FORMAT::Ranges( m_units )[std::max( 0, m_rangeCtrl->GetSelection() )];

    return true;
}

