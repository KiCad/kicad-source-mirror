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
 * along with this program; if not, you may find one here:
 * http://www.gnu.org/licenses/old-licenses/gpl-2.0.html
 * or you may search the http://www.gnu.org website for the version 2 license,
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include <mdw/client/mdw_types.h>

#include <wx/translation.h>

#include <optional>
#include <utility>


namespace
{

// Where the realm URL's authority starts and ends, the end being npos when nothing follows it
std::optional<std::pair<size_t, size_t>> realmAuthority( const wxString& aRealm )
{
    const size_t scheme = aRealm.find( wxS( "://" ) );

    if( scheme == wxString::npos || scheme == 0 )
        return std::nullopt;

    const size_t start = scheme + 3;

    return std::make_pair( start, aRealm.find_first_of( wxS( "/?#" ), start ) );
}


// An "@" past the realm's authority, where an unescaped password would also put one
bool realmIsAmbiguous( const wxString& aRealm )
{
    const std::optional<std::pair<size_t, size_t>> authority = realmAuthority( aRealm );

    return authority && authority->second != wxString::npos && aRealm.find( '@', authority->second ) != wxString::npos;
}


// A URL holds no blank, so one ends the token a URL is read from
bool isBlank( wxUniChar aChar )
{
    return aChar == ' ' || aChar == '\t' || aChar == '\r' || aChar == '\n' || aChar == '\v' || aChar == '\f';
}


// Where the CSI escape at aStart, as ESC [ or its C1 form, ends, or npos when none starts there. NULs inside one
// are skipped, as KIGIT::PrintableServerText drops them before it reads escapes
size_t escapeEnd( const wxString& aText, size_t aStart )
{
    bool bracket = aText[aStart] == 0x9B;
    bool intermediate = false;

    if( !bracket && aText[aStart] != 0x1B )
        return wxString::npos;

    for( size_t ii = aStart + 1; ii < aText.length(); ++ii )
    {
        const wxUint32 code = aText[ii].GetValue();

        if( code == 0 )
            continue;

        if( !bracket && code != '[' )
            return wxString::npos;

        // Parameter bytes, then intermediate bytes, then the final byte
        if( !bracket )
            bracket = true;
        else if( code >= 0x40 && code <= 0x7E )
            return ii;
        else if( code >= 0x20 && code <= 0x2F )
            intermediate = true;
        else if( intermediate || code < 0x30 || code > 0x3F )
            return wxString::npos;
    }

    return wxString::npos;
}


// What KIGIT::PrintableServerText keeps, without its userinfo cut, read once where its escape regex is quadratic
wxString printableText( const wxString& aText )
{
    wxString printable;

    printable.reserve( aText.length() );

    for( size_t ii = 0; ii < aText.length(); ++ii )
    {
        if( const size_t end = escapeEnd( aText, ii ); end != wxString::npos )
        {
            ii = end;
            continue;
        }

        const wxUint32 code = aText[ii].GetValue();
        const bool     control = code < 0x20 || code == 0x7F || ( code >= 0x80 && code <= 0x9F );
        const bool     bidi = ( code >= 0x202A && code <= 0x202E ) || ( code >= 0x2066 && code <= 0x2069 );

        if( code == '\t' )
            printable += ' ';
        else if( ( !control && !bidi ) || code == '\n' || code == '\r' )
            printable += aText[ii];
    }

    return printable;
}


// The realm URL's host and port as written, since the realm can carry the remote's user and password
wxString realmServer( const wxString& aRealm )
{
    const std::optional<std::pair<size_t, size_t>> authority = realmAuthority( aRealm );

    if( !authority )
        return wxEmptyString;

    const auto [start, end] = *authority;

    // Within the authority the last "@" ends the userinfo, whatever the scheme
    const wxString server = aRealm.substr( start, end - start ).AfterLast( '@' );

    return printableText( server );
}


// A token that is one URL of a plain host, a numeric port and a plain path, as a userinfo, query, fragment or
// parameter needs some other character
bool isPlainUrl( const wxString& aToken )
{
    const wxString alnum( wxS( "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789" ) );
    const size_t   sep = aToken.find( wxS( "://" ) );
    const wxString scheme = aToken.Left( sep );

    // RFC 3986 characters less the userinfo, query and fragment delimiters. Non-ASCII ends a URL, as IRIs are out
    // of scope
    if( sep == wxString::npos || aToken.find( wxS( "://" ), sep + 3 ) != wxString::npos
        || scheme.find_first_not_of( alnum + wxS( "+-._~:/[]!$&'()*,;=%" ) ) != wxString::npos )
    {
        return false;
    }

    const wxString rest = aToken.Mid( sep + 3 );
    const wxString authority = rest.BeforeFirst( '/' );
    wxString       host = authority.BeforeFirst( ':' );
    wxString       plain = host + rest.Mid( authority.length() );

    // An IPv6 host is bracketed, so its colons do not read as a port
    if( authority.StartsWith( wxS( "[" ) ) )
    {
        const size_t close = authority.find( ']' );

        if( close == wxString::npos || authority.find_first_not_of( wxS( "0123456789abcdefABCDEF:." ), 1 ) != close )
            return false;

        host = authority.Left( close + 1 );
        plain = rest.Mid( authority.length() );
    }

    const wxString port = authority.Mid( host.length() );

    // RFC 3986's unreserved characters, "%" and "/" cannot delimit a credential. A password split by a blank leaves
    // "user:pass" where the host and port would be
    return plain.find_first_not_of( alnum + wxS( "-._~%/" ) ) == wxString::npos
           && ( port.IsEmpty()
                || ( port[0] == ':' && port.find_first_not_of( wxS( "0123456789" ), 1 ) == wxString::npos ) );
}


// Each side of a cut display text keeps at most this many characters
constexpr size_t DISPLAY_HALF = ( MDW_MAX_BACKEND_TEXT - 3 ) / 2;


wxString scrubbedToken( const wxString& aToken )
{
    const wxString hidden( wxS( "[...]" ) );

    // A URL too long to show whole is hidden without reading it
    const bool tooLong = aToken.length() > DISPLAY_HALF;

    if( tooLong && aToken.Contains( wxS( "://" ) ) )
        return hidden;

    const wxString printable = printableText( aToken );

    if( !aToken.Contains( wxS( "://" ) ) && !printable.Contains( wxS( "://" ) ) )
        return printable;

    // Prose punctuation after a URL is judged apart from it, but kept only with a URL that is kept
    const size_t   end = aToken.find_last_not_of( wxS( ".,;:!)'" ) ) + 1;
    const wxString url = aToken.Left( end );

    // Keep a URL only when it is provably free of credentials; hide the whole token otherwise
    return !tooLong && isPlainUrl( url ) ? aToken : hidden;
}


// The second half of a UTF-16 surrogate pair, so a cut before it would split the pair
bool isLowSurrogate( const wxString& aText, size_t aPos )
{
    return aPos < aText.length() && aText[aPos].GetValue() >= 0xDC00 && aText[aPos].GetValue() <= 0xDFFF;
}


// The blank-separated word a cut at aPos would split, as [begin, end), or an empty span between words
std::pair<size_t, size_t> splitWord( const wxString& aText, size_t aPos )
{
    if( aPos == 0 || aPos >= aText.length() || isBlank( aText[aPos - 1] ) || isBlank( aText[aPos] ) )
        return { aPos, aPos };

    size_t begin = aPos;
    size_t end = aPos;

    // A word past DISPLAY_HALF is cut by character anyway, so neither scan reads further
    while( begin > 0 && !isBlank( aText[begin - 1] ) && aPos - begin <= DISPLAY_HALF )
        --begin;

    while( end < aText.length() && !isBlank( aText[end] ) && end - begin <= DISPLAY_HALF )
        ++end;

    return { begin, end };
}

} // namespace


wxString MdwScrubBackendText( const wxString& aText )
{
    wxString scrubbed;
    wxString token;

    // Split before printableText, as dropping a control or escape could join a URL to the next word
    for( size_t ii = 0; ii < aText.length(); ++ii )
    {
        // A blank inside an escape is part of it, so the escape stays whole in its token
        if( const size_t end = escapeEnd( aText, ii ); end != wxString::npos )
        {
            token += aText.substr( ii, end - ii + 1 );
            ii = end;
            continue;
        }

        const wxUniChar c = aText[ii];

        if( !isBlank( c ) )
        {
            token += c;
            continue;
        }

        scrubbed += scrubbedToken( token );
        scrubbed += ( c == '\n' || c == '\r' ) ? c : wxUniChar( ' ' );
        token.clear();
    }

    return MdwDisplayText( scrubbed + scrubbedToken( token ) );
}


// Bounded so no backend message can stall the UI that shows it
wxString MdwDisplayText( const wxString& aText )
{
    wxString text = aText;

    text.Replace( wxS( "\r\n" ), wxS( "\n" ) );
    text.Replace( wxS( "\r" ), wxS( "\n" ) );
    text.Replace( wxS( "\u2028" ), wxS( "\n" ) );
    text.Replace( wxS( "\u2029" ), wxS( "\n" ) );

    if( text.length() <= MDW_MAX_BACKEND_TEXT )
        return text;

    size_t head = DISPLAY_HALF;
    size_t tail = text.length() - DISPLAY_HALF;

    // A short word goes whole, so a kept URL never shows part of its host
    if( const auto [begin, end] = splitWord( text, head ); end - begin <= DISPLAY_HALF )
        head = begin;

    if( const auto [begin, end] = splitWord( text, tail ); end - begin <= DISPLAY_HALF )
        tail = end;

    if( isLowSurrogate( text, head ) )
        --head;

    if( isLowSurrogate( text, tail ) )
        ++tail;

    return text.Left( head ) + wxS( "\n\u2026\n" ) + text.Mid( tail );
}


wxString MdwErrorMessage( MDW_ERROR_CODE aCode )
{
    // Every code is listed and there is no default, so adding one to the enum
    // fails the build here rather than reaching a user as a generic message
    switch( aCode )
    {
    case MDW_ERROR_CODE::SUCCESS:                  return wxEmptyString;
    case MDW_ERROR_CODE::NOT_SUPPORTED:            return _( "The backend does not support this operation." );
    case MDW_ERROR_CODE::NOT_AUTHENTICATED:        return _( "Not authenticated to the workspace." );
    case MDW_ERROR_CODE::AUTH_FAILED:              return _( "Authentication failed." );
    case MDW_ERROR_CODE::PERMISSION_DENIED:        return _( "Permission denied." );
    case MDW_ERROR_CODE::NETWORK:                  return _( "A network error occurred." );
    case MDW_ERROR_CODE::TIMEOUT:                  return _( "The operation timed out." );
    case MDW_ERROR_CODE::LOCK_CONFLICT:            return _( "The item is locked by another user." );
    case MDW_ERROR_CODE::NOT_LOCK_OWNER:           return _( "You do not hold the lock on this item." );
    case MDW_ERROR_CODE::ITEM_NOT_FOUND:           return _( "The item was not found." );
    case MDW_ERROR_CODE::REVISION_NOT_FOUND:       return _( "The revision was not found." );
    case MDW_ERROR_CODE::VERSION_CONFLICT:         return _( "The item changed in the workspace since it was "
                                                             "checked out." );
    case MDW_ERROR_CODE::INVALID_STATE_TRANSITION: return _( "That lifecycle transition is not allowed." );
    case MDW_ERROR_CODE::NO_CHANGES:               return _( "There are no changes to check in." );
    case MDW_ERROR_CODE::CANCELLED:                return _( "The operation was cancelled." );
    case MDW_ERROR_CODE::INVALID_PARAMETER:        return _( "The workspace rejected a value as invalid." );
    case MDW_ERROR_CODE::BACKEND_LOST:             return _( "The workspace backend is not available." );
    case MDW_ERROR_CODE::PROTOCOL:                 return _( "The backend sent an unexpected reply." );
    case MDW_ERROR_CODE::INTERNAL:                 return _( "The workspace backend reported an internal "
                                                             "error." );
    case MDW_ERROR_CODE::RATE_LIMITED:             return _( "The workspace server is limiting requests. Try again "
                                                             "later." );
    case MDW_ERROR_CODE::BUSY:                     return _( "The workspace is busy with another operation. Try "
                                                             "again shortly." );
    case MDW_ERROR_CODE::UNTRUSTED_HOST:           return _( "The workspace server's identity has not been "
                                                             "confirmed." );
    case MDW_ERROR_CODE::COPY_BEHIND:              return _( "The library copy is out of date. Get the latest "
                                                             "version, then try again." );
    case MDW_ERROR_CODE::BACKEND_TOO_OLD:          return _( "The workspace backend is too old for this version of "
                                                             "KiCad. Reinstall or rebuild it." );
    }

    return _( "The workspace operation failed." );
}


wxString MdwErrorText( const MDW_RESULT& aResult )
{
    constexpr size_t MAX_DETAIL = 300;

    const wxString headline = MdwErrorMessage( aResult );
    wxString       detail = aResult.detail;

    if( detail.IsEmpty() )
        return MdwDisplayText( headline );

    // A refusal explains itself at the end, so the tail is kept, from a whole line when one is left
    if( detail.length() > MAX_DETAIL )
    {
        detail = detail.Right( MAX_DETAIL );

        const int lineEnd = detail.Find( wxS( '\n' ) );

        if( lineEnd != wxNOT_FOUND && lineEnd + 1 < static_cast<int>( detail.length() ) )
            detail = detail.Mid( lineEnd + 1 );

        detail = wxS( "..." ) + detail;
    }

    return MdwDisplayText( headline + wxS( "\n\n" ) + detail );
}


wxString MdwErrorMessage( const MDW_RESULT& aResult )
{
    if( !aResult.message.IsEmpty() )
        return aResult.message;

    const bool signIn =
            aResult.error == MDW_ERROR_CODE::AUTH_FAILED || aResult.error == MDW_ERROR_CODE::NOT_AUTHENTICATED;

    if( !signIn || !aResult.auth_challenge || aResult.auth_challenge->realm.IsEmpty() )
        return MdwErrorMessage( aResult.error );

    // A realm with an "@" past its authority could name its password as the server, so the headline names none
    if( realmIsAmbiguous( aResult.auth_challenge->realm ) )
        return MdwErrorMessage( aResult.error );

    const wxString server = realmServer( aResult.auth_challenge->realm );

    if( server.IsEmpty() )
        return MdwErrorMessage( aResult.error );

    if( aResult.error == MDW_ERROR_CODE::NOT_AUTHENTICATED )
        return wxString::Format( _( "The server at %s needs you to sign in." ), server );

    const wxString user = MdwScrubBackendText( aResult.auth_challenge->username_hint );

    if( user.IsEmpty() )
        return wxString::Format( _( "The server at %s refused the credentials." ), server );

    return wxString::Format( _( "The server at %s refused the credentials for %s." ), server, user );
}
