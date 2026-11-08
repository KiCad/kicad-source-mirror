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

#include <mdw_runtime/mdw_strings.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <locale>


namespace
{

std::string lower( std::string aText )
{
    // The classic locale, since a Turkish one leaves 'I' alone and so would keep PRIVATE_TOKEN
    std::transform( aText.begin(), aText.end(), aText.begin(),
                    []( char c )
                    {
                        return std::tolower( c, std::locale::classic() );
                    } );

    return aText;
}


/// A URL scheme as RFC 3986 spells one, here in lower case, so a folder whose name holds "://" is no URL
bool isScheme( const std::string& aScheme )
{
    return !aScheme.empty() && aScheme.front() >= 'a' && aScheme.front() <= 'z'
           && aScheme.find_first_not_of( "abcdefghijklmnopqrstuvwxyz0123456789+-." ) == std::string::npos;
}


std::string percentDecoded( const std::string& aText )
{
    std::string decoded;

    for( size_t ii = 0; ii < aText.size(); ++ii )
    {
        if( aText[ii] == '%' && ii + 2 < aText.size() && std::isxdigit( static_cast<unsigned char>( aText[ii + 1] ) )
            && std::isxdigit( static_cast<unsigned char>( aText[ii + 2] ) ) )
        {
            decoded += static_cast<char>( std::stoi( aText.substr( ii + 1, 2 ), nullptr, 16 ) );
            ii += 2;
        }
        else
        {
            decoded += aText[ii];
        }
    }

    return decoded;
}


// A fixed list, since dropping every parameter would change the identity of a locator that pins a ref
bool isSecretParameter( const std::string& aParameter )
{
    static const std::array<const char*, 11> SECRETS = { "token",    "access_token", "private_token", "job_token",
                                                         "password", "passwd",       "key",           "api_key",
                                                         "apikey",   "secret",       "auth" };

    // A server decodes the name before reading it, so an encoded spelling carries the same secret
    const std::string name = lower( percentDecoded( aParameter.substr( 0, aParameter.find( '=' ) ) ) );

    return std::find( SECRETS.begin(), SECRETS.end(), name ) != SECRETS.end();
}

} // namespace


std::string MdwUrlWithoutSecrets( const std::string& aUrl )
{
    const size_t schemeEnd = aUrl.find( "://" );

    if( schemeEnd == std::string::npos )
        return aUrl;

    // Blanks before the scheme would hide an http user name behind ssh's rule
    const size_t      schemeStart = std::min( aUrl.find_first_not_of( " \t\r\n\f\v" ), schemeEnd );
    const std::string scheme = lower( aUrl.substr( schemeStart, schemeEnd - schemeStart ) );

    if( !isScheme( scheme ) )
        return aUrl;

    const size_t authorityStart = schemeEnd + 3;
    const size_t authorityEnd = std::min( aUrl.find_first_of( "/?#", authorityStart ), aUrl.size() );
    std::string  authority = aUrl.substr( authorityStart, authorityEnd - authorityStart );

    if( const size_t at = authority.rfind( '@' ); at != std::string::npos )
    {
        const std::string user = authority.substr( 0, std::min( authority.find( ':' ), at ) );
        const std::string host = authority.substr( at + 1 );

        // An HTTP user name is often a token, while ssh needs its user name to log in at all
        if( scheme == "http" || scheme == "https" || user.empty() )
            authority = host;
        else
            authority = user + "@" + host;
    }

    std::string  rest = aUrl.substr( authorityEnd );
    const size_t fragment = std::min( rest.find( '#' ), rest.size() );
    const size_t query = rest.find( '?' );

    // A local path names its folder by every byte, so a query there is part of the name
    if( scheme != "file" && query < fragment )
    {
        std::string kept;
        bool        removed = false;

        for( size_t start = query + 1; start <= fragment; )
        {
            const size_t      end = std::min( rest.find( '&', start ), fragment );
            const std::string parameter = rest.substr( start, end - start );

            if( isSecretParameter( parameter ) )
            {
                removed = true;
            }
            else if( !parameter.empty() )
            {
                kept += ( kept.empty() ? "" : "&" ) + parameter;
            }

            start = end + 1;
        }

        // A locator names a copy by its exact text, so one without a secret must keep every byte
        if( removed )
            rest = rest.substr( 0, query ) + ( kept.empty() ? std::string() : "?" + kept ) + rest.substr( fragment );
    }

    return aUrl.substr( 0, authorityStart ) + authority + rest;
}
