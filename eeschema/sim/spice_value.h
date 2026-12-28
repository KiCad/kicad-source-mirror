/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2016 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * @author Maciej Suminski <maciej.suminski@cern.ch>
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

#pragma once

#include <vector>

#include <wx/string.h>
#include <wx/valtext.h>


/**
 * A SPICE_VALUE_FORMAT holds precision and range info for formatting values.
 *
 * The Precision field indicates the number of significant digits to show in the result.
 *
 * The range field gives the SI unit prefix for the range or '~' for auto-range, and the
 * units.  For instance "mV" or "~Hz".
 */
struct SPICE_VALUE_FORMAT
{
    void FromString( const wxString& aString );
    wxString ToString() const;

    void UpdateUnits( const wxString& aUnits );

    /**
     * Return the ranges a user can pick, in menu order, as they are written to files.
     *
     * The first entry is auto-range.  Files hold these exact strings in every language.
     */
    static std::vector<wxString> Ranges( const wxString& aUnits );

    /**
     * Return the position of a range in Ranges(), or 0 for auto-range if it is not there.
     */
    static int RangeIndex( const wxString& aRange, const wxString& aUnits );

    /**
     * Return the text to show for a range, which uses the correct SI symbol for kilo.
     */
    static wxString RangeLabel( const wxString& aRange );

    /**
     * Convert a range to the spelling returned by Ranges().
     *
     * Older versions saved the range in the user's language, for instance "kV" or "мкВ".
     *
     * @param aUnits replaces the units in \a aRange, or is empty to keep them.
     */
    static wxString CanonicalRange( const wxString& aRange, const wxString& aUnits = wxEmptyString );

    int      Precision;
    wxString Range;
};


/// Helper class to handle Spice way of expressing values (e.g. 10.5 Meg)
class SPICE_VALUE
{
public:
    enum UNIT_PREFIX
    {
        PFX_FEMTO   = -15,
        PFX_PICO    = -12,
        PFX_NANO    = -9,
        PFX_MICRO   = -6,
        PFX_MILI    = -3,
        PFX_NONE    = 0,
        PFX_KILO    = 3,
        PFX_MEGA    = 6,
        PFX_GIGA    = 9,
        PFX_TERA    = 12,
        PFX_PETA    = 15    ///< Only for showing values, ngspice has no such prefix
    };

    SPICE_VALUE() :
            m_base( 0 ),
            m_prefix( PFX_NONE ),
    m_spiceStr( false )
    {
    }

    /// Parses the string to create a Spice value (e.g. 100n)
    SPICE_VALUE( const wxString& aString );

    SPICE_VALUE( int aInt, UNIT_PREFIX aPrefix = PFX_NONE ) :
            m_base( aInt ),
            m_prefix( aPrefix ),
            m_spiceStr( false )
    {
        Normalize();
    }

    SPICE_VALUE( double aDouble, UNIT_PREFIX aPrefix = PFX_NONE ) :
            m_base( aDouble ),
            m_prefix( aPrefix ),
            m_spiceStr( false )
    {
        Normalize();
    }

    /**
     * Normalize the value. The unit prefix is picked so the base is (0.001 <= base < 1000).
     */
    void Normalize();

    double ToNormalizedDouble( wxString* aPrefix );

    double ToDouble() const;

    /**
     * Return string value as when converting double to string (e.g. 123456.789).
     */
    wxString ToString() const;

    /**
     * Return string value with a particular precision and range.
     *
     * @param aFormat is the SPICE format to convert to string.
     */
    wxString ToString( const SPICE_VALUE_FORMAT& aFormat );

    /**
     * Return string value in Spice format (e.g. 123.3456789k).
     */
    wxString ToSpiceString() const;

    /**
     * Return either a normal string or Spice format string, depending on the original
     * value format.
     */
    wxString ToOrigString() const
    {
        return m_spiceStr ? ToSpiceString() : ToString();
    }

    /**
     * Return true if the object was initiated with a Spice formatted string value.
     */
    bool IsSpiceString() const
    {
        return m_spiceStr;
    }

    bool operator==( const SPICE_VALUE& aOther ) const
    {
        return ( m_prefix == aOther.m_prefix && m_base == aOther.m_base );
    }

    bool operator>( const SPICE_VALUE& aOther ) const
    {
        return this->ToDouble() > aOther.ToDouble();
    }

    bool operator<( const SPICE_VALUE& aOther ) const
    {
        return this->ToDouble() < aOther.ToDouble();
    }

    bool operator>=( const SPICE_VALUE& aOther ) const
    {
        return ( *this == aOther || *this > aOther );
    }

    bool operator<=( const SPICE_VALUE& aOther ) const
    {
        return ( *this == aOther || *this < aOther );
    }

    SPICE_VALUE operator-( const SPICE_VALUE& aOther ) const;
    SPICE_VALUE operator+( const SPICE_VALUE& aOther ) const;
    SPICE_VALUE operator*( const SPICE_VALUE& aOther ) const;
    SPICE_VALUE operator/( const SPICE_VALUE& aOther ) const;

    /// Remove redundant zeros from the end of a string.
    static void StripZeros( wxString& aString );

    static UNIT_PREFIX ParseSIPrefix( wxChar c );

private:
    double      m_base;
    UNIT_PREFIX m_prefix;

    /// Was the value defined using the Spice notation?
    bool        m_spiceStr;
};


/// Helper class to recognize Spice formatted values
class SPICE_VALIDATOR : public wxTextValidator
{
public:
    SPICE_VALIDATOR( bool aEmptyAllowed = false ) :
            m_emptyAllowed( aEmptyAllowed )
    {
    }

    wxObject* Clone() const override
    {
        return new SPICE_VALIDATOR( *this );
    }

    bool Validate( wxWindow* aParent ) override;

private:
    /// Is it valid to get an empty value?
    bool m_emptyAllowed;
};
