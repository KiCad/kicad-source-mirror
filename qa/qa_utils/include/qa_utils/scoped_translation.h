/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef QA_UTILS_SCOPED_TRANSLATION_H
#define QA_UTILS_SCOPED_TRANSLATION_H

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <wx/arrstr.h>
#include <wx/buffer.h>
#include <wx/translation.h>


namespace KI_TEST
{

/**
 * Build a minimal GNU gettext .mo image in memory that maps a single original string to a single
 * translation. The layout follows the documented MO format: a header, two string-descriptor
 * tables (original and translation), then the NUL-terminated string data.
 */
inline wxScopedCharBuffer MakeSingleEntryMo( const char* aOrig, const char* aTranslated )
{
    const uint32_t origLen = static_cast<uint32_t>( std::strlen( aOrig ) );
    const uint32_t transLen = static_cast<uint32_t>( std::strlen( aTranslated ) );

    const uint32_t headerSize = 28;
    const uint32_t numStrings = 1;
    const uint32_t origTableOffset = headerSize;
    const uint32_t transTableOffset = origTableOffset + numStrings * 8;
    const uint32_t origDataOffset = transTableOffset + numStrings * 8;
    const uint32_t transDataOffset = origDataOffset + origLen + 1;
    const uint32_t totalSize = transDataOffset + transLen + 1;

    // wxScopedCharBuffer::CreateOwned releases with free(), so the block must come from malloc().
    char* buf = static_cast<char*>( std::malloc( totalSize ) );
    std::memset( buf, 0, totalSize );

    auto put32 = [&]( uint32_t aOffset, uint32_t aValue )
    {
        std::memcpy( buf + aOffset, &aValue, sizeof( aValue ) );
    };

    put32( 0, 0x950412de ); // magic, native byte order
    put32( 4, 0 );          // revision
    put32( 8, numStrings );
    put32( 12, origTableOffset );
    put32( 16, transTableOffset );

    put32( origTableOffset, origLen );
    put32( origTableOffset + 4, origDataOffset );
    put32( transTableOffset, transLen );
    put32( transTableOffset + 4, transDataOffset );

    std::memcpy( buf + origDataOffset, aOrig, origLen );
    std::memcpy( buf + transDataOffset, aTranslated, transLen );

    return wxScopedCharBuffer::CreateOwned( buf, totalSize );
}


/**
 * A translations loader that always serves the in-memory single-entry catalog, regardless of which
 * domain or language wxTranslations asks for.
 */
class SINGLE_ENTRY_LOADER : public wxTranslationsLoader
{
public:
    SINGLE_ENTRY_LOADER( const std::string& aOrig, const std::string& aTranslated ) :
            m_orig( aOrig ),
            m_translated( aTranslated )
    {
    }

    wxMsgCatalog* LoadCatalog( const wxString& aDomain, const wxString& aLang ) override
    {
        return wxMsgCatalog::CreateFromData( MakeSingleEntryMo( m_orig.c_str(), m_translated.c_str() ), aDomain );
    }

    wxArrayString GetAvailableTranslations( const wxString& aDomain ) const override
    {
        wxArrayString langs;
        langs.Add( wxT( "fi" ) );
        return langs;
    }

private:
    std::string m_orig;
    std::string m_translated;
};


/**
 * Makes _() translate one string while in scope. wxTranslations::Set both takes ownership of the
 * new object and deletes the previous one. Teardown installs a fresh catalog-less wxTranslations
 * rather than a saved pointer, which reproduces the default no-translation state of the QA
 * programs and avoids double-freeing a saved pointer.
 */
class SCOPED_TRANSLATION
{
public:
    SCOPED_TRANSLATION( const char* aOrig, const char* aTranslated )
    {
        wxTranslations* trans = new wxTranslations();
        trans->SetLoader( new SINGLE_ENTRY_LOADER( aOrig, aTranslated ) );
        wxTranslations::Set( trans );
        trans->AddCatalog( wxT( "kicad" ) );

        m_active = trans->GetTranslatedString( aOrig ) != nullptr;
    }

    ~SCOPED_TRANSLATION() { wxTranslations::Set( new wxTranslations() ); }

    SCOPED_TRANSLATION( const SCOPED_TRANSLATION& ) = delete;
    SCOPED_TRANSLATION& operator=( const SCOPED_TRANSLATION& ) = delete;

    bool IsActive() const { return m_active; }

private:
    bool m_active = false;
};

} // namespace KI_TEST

#endif // QA_UTILS_SCOPED_TRANSLATION_H
