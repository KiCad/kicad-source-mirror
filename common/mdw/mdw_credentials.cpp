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


#include "mdw_credentials.h"
#include "mdw_session.h"

#include <git/kigit_platform.h>
#include <git/kigit_remote_url.h>
#include <json_common.h>
#include <trace_helpers.h>

#include <wx/log.h>
#include <wx/uri.h>

#include <algorithm>
#include <string>


namespace
{

const wxString USERNAME = wxS( "username" );
const wxString PASSWORD = wxS( "password" );


wxString field( const MDW_TYPED_CREDENTIALS& aCredentials, const wxString& aName )
{
    auto it = aCredentials.fields.find( aName );
    return it == aCredentials.fields.end() ? wxString() : it->second;
}


bool asks( const MDW_AUTH_CHALLENGE& aForm, const wxString& aFieldId, MDW_AUTH_FIELD_KIND aKind )
{
    return std::any_of( aForm.fields.begin(), aForm.fields.end(),
                        [&]( const MDW_AUTH_FIELD& aField )
                        {
                            return aField.field_id == aFieldId && aField.kind == aKind;
                        } );
}


bool named( const MDW_AUTH_CHALLENGE& aForm )
{
    return asks( aForm, USERNAME, MDW_AUTH_FIELD_KIND::TEXT );
}


// The username a login signs in as, never a secret a form happens to call username
wxString identity( const MDW_TYPED_CREDENTIALS& aCredentials, const MDW_AUTH_CHALLENGE& aForm )
{
    return named( aForm ) ? field( aCredentials, USERNAME ) : wxString();
}


// The password the Version Control pane reads and writes as the realm's own item
bool sharesPassword( const MDW_AUTH_CHALLENGE& aForm )
{
    return named( aForm ) && asks( aForm, PASSWORD, MDW_AUTH_FIELD_KIND::SECRET );
}


// Each secret has one home, so no read ever has to pick the newer of two
bool inFieldSet( const MDW_AUTH_CHALLENGE& aForm, const wxString& aFieldId )
{
    return asks( aForm, aFieldId, MDW_AUTH_FIELD_KIND::SECRET ) && !( aFieldId == PASSWORD && sharesPassword( aForm ) );
}


bool hasFieldSet( const MDW_AUTH_CHALLENGE& aForm )
{
    return std::any_of( aForm.fields.begin(), aForm.fields.end(),
                        [&]( const MDW_AUTH_FIELD& aField )
                        {
                            return inFieldSet( aForm, aField.field_id );
                        } );
}


// The keychain service and account of a login's field set; a form with no username has its own service
std::pair<wxString, wxString> fieldSetKey( const wxString& aRealm, const MDW_AUTH_CHALLENGE& aForm,
                                           const wxString& aUsername )
{
    if( named( aForm ) )
        return { wxS( "mdw1:" ) + aRealm, aUsername };

    return { wxS( "mdw1-unnamed:" ) + aRealm, wxS( "kicad-workspace" ) };
}


// Who a login of aForm is stored under, empty for a form with no username
// and none for a named form with no one to sign in as
std::optional<wxString> signInName( const wxString& aRealm, const wxString& aUsername, const MDW_AUTH_CHALLENGE& aForm )
{
    if( !named( aForm ) )
        return wxString();

    const KIGIT::PLATFORM_SERVICES& services = KIGIT::PlatformServices();
    wxString                        name = aUsername;

    if( name.IsEmpty() && services.getAccount )
        name = services.getAccount( aRealm );

    if( name.IsEmpty() )
        return std::nullopt;

    return name;
}


// The secrets of aForm a stored field set holds, or none when it is not a JSON object of strings
std::optional<MDW_TYPED_CREDENTIALS> unpack( const wxString& aFieldSet, const MDW_AUTH_CHALLENGE& aForm )
{
    const nlohmann::json  fields = nlohmann::json::parse( aFieldSet.utf8_string(), nullptr, false );
    MDW_TYPED_CREDENTIALS found;

    // The parser reads a NUL as the end, so a set cut short by one would pass as whole
    if( !fields.is_object() || aFieldSet.find( wxUniChar( 0 ) ) != wxString::npos )
        return std::nullopt;

    for( const auto& [name, value] : fields.items() )
    {
        if( !value.is_string() )
            return std::nullopt;

        const wxString     fieldId = wxString::FromUTF8( name );
        const std::string& text = value.get_ref<const std::string&>();

        if( inFieldSet( aForm, fieldId ) && !text.empty() )
            found.fields[fieldId] = wxString::FromUTF8( text );
    }

    return found;
}


// The server aLocator names, reached by aServerScheme in place of a non-HTTP(S) locator's own when one is given
wxString locatorServer( const wxString& aLocator, const wxString& aServerScheme )
{
    const wxURI    uri( aLocator );
    const wxString scheme = uri.GetScheme().Lower();

    // An scp address has no server to swap, and an HTTP(S) locator's scheme is the transport its secret goes over
    if( aServerScheme.IsEmpty() || !uri.HasServer() || scheme == wxS( "http" ) || scheme == wxS( "https" ) )
        return aLocator;

    return aServerScheme + aLocator.Mid( uri.GetScheme().length() );
}

} // anonymous namespace


std::optional<MDW_TYPED_CREDENTIALS> MDW_CREDENTIALS::Find( const wxString& aRealm, const wxString& aUsername,
                                                            const MDW_AUTH_CHALLENGE& aForm ) const
{
    const KIGIT::PLATFORM_SERVICES& services = KIGIT::PlatformServices();
    const bool                      shared = sharesPassword( aForm );
    const bool                      fieldSet = hasFieldSet( aForm );
    wxString                        secret;
    MDW_TYPED_CREDENTIALS           found;

    if( aRealm.IsEmpty() )
        return std::nullopt;

    const std::optional<wxString> name = signInName( aRealm, aUsername, aForm );

    if( !name )
        return std::nullopt;

    const wxString&                     username = *name;
    const std::pair<wxString, wxString> account = fieldSetKey( aRealm, aForm, username );

    auto read = [&]( const std::pair<wxString, wxString>& aItem )
    {
        {
            std::lock_guard<std::mutex> lock( m_mutex );

            if( auto it = m_unsaved.find( aItem ); it != m_unsaved.end() )
            {
                secret = it->second;
                return true;
            }
        }

        return services.getSecretNoPrompt && services.getSecretNoPrompt( aItem.first, aItem.second, secret );
    };

    if( shared && read( { aRealm, username } ) && !secret.IsEmpty() )
        found.fields[PASSWORD] = secret;

    if( fieldSet && read( account ) )
    {
        std::optional<MDW_TYPED_CREDENTIALS> stored = unpack( secret, aForm );

        if( !stored )
            return std::nullopt;

        found.fields.merge( stored->fields );
    }

    if( found.fields.empty() )
        return std::nullopt;

    if( named( aForm ) )
        found.fields[USERNAME] = username;

    return found;
}


const MDW_AUTH_CHALLENGE& MDW_CREDENTIALS::PasswordForm()
{
    static const MDW_AUTH_CHALLENGE form{ wxEmptyString,
                                          { { USERNAME, wxEmptyString, MDW_AUTH_FIELD_KIND::TEXT, true },
                                            { PASSWORD, wxEmptyString, MDW_AUTH_FIELD_KIND::SECRET, true } },
                                          wxEmptyString };

    return form;
}


bool MDW_CREDENTIALS::Save( const wxString& aRealm, const MDW_TYPED_CREDENTIALS& aCredentials,
                            const MDW_AUTH_CHALLENGE& aForm )
{
    const KIGIT::PLATFORM_SERVICES&     services = KIGIT::PlatformServices();
    const wxString                      username = identity( aCredentials, aForm );
    const wxString                      password = field( aCredentials, PASSWORD );
    const std::pair<wxString, wxString> account = fieldSetKey( aRealm, aForm, username );
    const bool                          shared = sharesPassword( aForm );
    const bool                          fieldSet = hasFieldSet( aForm );
    bool                                stored = true;

    if( aRealm.IsEmpty() || ( named( aForm ) && username.IsEmpty() ) )
        return false;

    std::lock_guard<std::mutex> saving( m_saveMutex );

    // An item the keychain refused still serves this process, in place of whatever the keychain holds
    auto store = [&]( const std::pair<wxString, wxString>& aItem, const wxString& aSecret )
    {
        const bool written = services.storeSecret && services.storeSecret( aItem.first, aItem.second, aSecret );

        std::lock_guard<std::mutex> lock( m_mutex );

        if( written )
            m_unsaved.erase( aItem );
        else
            m_unsaved[aItem] = aSecret;

        return written;
    };

    if( shared && !password.IsEmpty() )
        stored = store( { aRealm, username }, password );

    if( fieldSet )
    {
        nlohmann::json secrets = nlohmann::json::object();

        for( const auto& [name, value] : aCredentials.fields )
        {
            if( inFieldSet( aForm, name ) && !value.IsEmpty() )
                secrets[name.utf8_string()] = value.utf8_string();
        }

        // An empty set still replaces whatever an earlier login left there
        stored = store( account, wxString::FromUTF8( secrets.dump() ) ) && stored;
    }

    // A test of one binding as someone else must not re-point every other binding on the server
    if( named( aForm ) && services.setAccount && ( !services.getAccount || services.getAccount( aRealm ).IsEmpty() ) )
        services.setAccount( aRealm, username );

    if( m_onSave )
        m_onSave( aRealm, username );

    return stored;
}


MDW_RESULT MDW_CREDENTIALS::SignIn( MDW_SESSION& aSession, const MDW_TYPED_CREDENTIALS& aCredentials, int aTimeoutMs )
{
    MDW_RESULT result = aSession.Authenticate( aCredentials, aTimeoutMs );

    // A refused credential is never kept, and one the keychain cannot keep still serves this process
    if( result.IsOk() )
    {
        const MDW_AUTH_CHALLENGE form = aSession.SignInForm();

        Save( aSession.Status().realm, aCredentials, form );
        aSession.SetUsername( identity( aCredentials, form ) );
    }

    return result;
}


void MDW_CREDENTIALS::Forget( const wxString& aRealm )
{
    {
        std::lock_guard<std::mutex> lock( m_mutex );

        std::erase_if( m_unsaved,
                       [&]( const auto& aEntry )
                       {
                           return aEntry.first.first == aRealm;
                       } );
    }

    if( m_onSave )
        m_onSave( aRealm, wxEmptyString );
}


void MDW_CREDENTIALS::SetSaveListener(
        std::function<void( const wxString& aRealm, const wxString& aUsername )> aListener )
{
    m_onSave = std::move( aListener );
}


std::size_t MDW_CREDENTIALS::Fingerprint( const MDW_TYPED_CREDENTIALS& aCredentials )
{
    std::string joined;

    // An empty field is never sent, so a login typed with one is the same login
    for( const auto& [name, value] : aCredentials.fields )
    {
        if( !value.IsEmpty() )
            joined += name.utf8_string() + '\0' + value.utf8_string() + '\0';
    }

    return std::hash<std::string>()( joined );
}


void MDW_CREDENTIALS::JudgeStored( const wxString& aRealm, const MDW_TYPED_CREDENTIALS& aStored, bool aRefused )
{
    const std::pair<wxString, wxString> key( aRealm, field( aStored, wxS( "username" ) ) );
    std::lock_guard<std::mutex>         lock( m_mutex );

    if( aRefused )
        m_refused[key] = Fingerprint( aStored );
    else
        m_refused.erase( key );
}


bool MDW_CREDENTIALS::Refused( const wxString& aRealm, const MDW_TYPED_CREDENTIALS& aStored ) const
{
    std::lock_guard<std::mutex> lock( m_mutex );
    auto                        it = m_refused.find( { aRealm, field( aStored, wxS( "username" ) ) } );

    return it != m_refused.end() && it->second == Fingerprint( aStored );
}


bool MDW_CREDENTIALS::LoginRefused( const wxString& aRealm, const wxString& aUsername,
                                    const MDW_AUTH_CHALLENGE& aForm ) const
{
    const std::optional<wxString> username = signInName( aRealm, aUsername, aForm );

    // A named form with no one to sign in as has no stored login to have been refused
    if( !username )
        return false;

    std::lock_guard<std::mutex> lock( m_mutex );
    return m_refused.contains( { aRealm, *username } );
}


wxString MDW_CREDENTIALS::Realm( const wxString& aLocator, const wxString& aServerScheme )
{
    return KIGIT::CredentialRealm( locatorServer( aLocator, aServerScheme ) );
}


wxString MDW_CREDENTIALS::BoundRealm( const wxString& aRealm, const wxString& aLocator, const wxString& aServerScheme,
                                      bool aBindsProjectRepository )
{
    const wxString realm = KIGIT::CredentialRealm( aRealm );

    // A backend on the project's own repository runs with the user's rights and could read the keychain itself
    if( realm.IsEmpty() || ( aLocator.IsEmpty() && aBindsProjectRepository ) )
        return realm;

    const wxString bound = locatorServer( aLocator, aServerScheme );

    // An HTTP(S) server is its scheme and port too, so neither plain HTTP nor an SSH locator gets an HTTPS login
    if( realm == KIGIT::CredentialRealm( bound ) )
        return realm;

    wxLogTrace( traceMdw, wxS( "A backend bound to %s named %s, which gets no stored credential" ),
                KIGIT::CredentialServer( bound ), KIGIT::CredentialServer( realm ) );
    return wxEmptyString;
}
