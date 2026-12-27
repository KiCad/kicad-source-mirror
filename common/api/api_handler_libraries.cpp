/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * @author Jon Evans <jon@craftyjon.com>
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

#include <api/api_handler_libraries.h>

#include <algorithm>
#include <magic_enum.hpp>
#include <ranges>

#include <api/api_enums.h>
#include <api/api_utils.h>
#include <libraries/library_manager.h>
#include <kiway.h>
#include <pgm_base.h>
#include <settings/settings_manager.h>

#include <api/common/types/base_types.pb.h>
#include <api/common/commands/editor_commands.pb.h>
#include <api/common/types/library_types.pb.h>

#include <design_block_library_adapter.h>
#include <design_block.h>

using namespace kiapi::common::commands;
using kiapi::common::types::LibraryCommandStatus;
using kiapi::common::types::LibraryLoadStatus;
using kiapi::common::types::LibraryTableScope;
using kiapi::common::types::LibraryType;

API_HANDLER_LIBRARIES::API_HANDLER_LIBRARIES( LIBRARY_TABLE_TYPE aType ) :
        m_type( aType )
{
    registerHandler<GetLibraryItems, LibraryItemsResponse>( &API_HANDLER_LIBRARIES::handleGetLibraryItems );
    registerHandler<GetLibraryStatuses, LibraryStatusResponse>( &API_HANDLER_LIBRARIES::handleGetLibraryStatuses );
    registerHandler<ReloadLibrary, LibraryCommandStatus>( &API_HANDLER_LIBRARIES::handleReloadLibrary );
    registerHandler<GetItemsFromLibrary, GetItemsResponse>( &API_HANDLER_LIBRARIES::handleGetItemsFromLibrary );

    // Only the design-block instance registers these handlers: it is the dispatcher that
    // lazily loads the schematic and PCB kifaces and forwards to their per-type loads.  If
    // the per-type (SYMBOL/FOOTPRINT) handlers registered them too, the server's handler set
    // (ordered by pointer, not registration order) could route the command to an instance
    // without a KIWAY, which would fail the request.
    if( aType == LIBRARY_TABLE_TYPE::DESIGN_BLOCK )
    {
        registerHandler<LoadAllLibraries, LibraryCommandStatus>( &API_HANDLER_LIBRARIES::handleLoadAllLibraries );

        registerHandler<GetLibraryTable, LibraryTableResponse>( &API_HANDLER_LIBRARIES::handleGetLibraryTable );
        registerHandler<AddLibraryTableEntry, LibraryCommandStatus>(
                &API_HANDLER_LIBRARIES::handleAddLibraryTableEntry );
        registerHandler<UpdateLibraryTableEntry, LibraryCommandStatus>(
                &API_HANDLER_LIBRARIES::handleUpdateLibraryTableEntry );
        registerHandler<DeleteLibraryTableEntry, LibraryCommandStatus>(
                &API_HANDLER_LIBRARIES::handleDeleteLibraryTableEntry );
        registerHandler<CreateLibrary, LibraryCommandStatus>( &API_HANDLER_LIBRARIES::handleCreateLibrary );
    }
}


API_HANDLER_LIBRARIES::~API_HANDLER_LIBRARIES() = default;


LIBRARY_MANAGER_ADAPTER* API_HANDLER_LIBRARIES::adapterForProject( PROJECT& aProject ) const
{
    return aProject.DesignBlockLibs();
}


std::vector<wxString> API_HANDLER_LIBRARIES::getItemNames( LIBRARY_MANAGER_ADAPTER& aAdapter,
                                                           const wxString& aNickname ) const
{
    return static_cast<DESIGN_BLOCK_LIBRARY_ADAPTER&>( aAdapter ).GetDesignBlockNames( aNickname );
}


HANDLER_RESULT<LibraryItemsResponse>
API_HANDLER_LIBRARIES::handleGetLibraryItems( const HANDLER_CONTEXT<GetLibraryItems>& aCtx )
{
    if( aCtx.Request.type() != ToProtoEnum<LIBRARY_TABLE_TYPE, LibraryType>( m_type ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    PROJECT& project = Pgm().GetSettingsManager().Prj();
    LIBRARY_MANAGER_ADAPTER* adapter = adapterForProject( project );

    if( !adapter )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "no library adapter is available for this library type" );
        return tl::unexpected( e );
    }

    std::vector<wxString> nicknames;

    if( aCtx.Request.nickname_size() > 0 )
    {
        for( const std::string& nickname : aCtx.Request.nickname() )
        {
            wxString nicknameStr = wxString::FromUTF8( nickname );

            // TODO(JE) decide whether or not to do blocking loads for explicit requests
            adapter->LoadLibraryEntry( nicknameStr );

            nicknames.emplace_back( nicknameStr );
        }
    }
    else
    {
        for( const LIBRARY_TABLE_ROW* row : adapter->Rows() )
            nicknames.emplace_back( row->Nickname() );
    }

    LibraryItemsResponse response;

    for( const wxString& nickname : nicknames )
    {
        for( const wxString& itemName : getItemNames( *adapter, nickname ) )
        {
            kiapi::common::types::LibraryIdentifier* id = response.add_items();
            id->set_library_nickname( nickname.ToUTF8() );
            id->set_entry_name( itemName.ToUTF8() );
        }
    }

    return response;
}


static void packTableEntry( kiapi::common::types::LibraryTableEntry& aEntry, LIBRARY_TABLE_TYPE aTableType,
                            const LIBRARY_TABLE_ROW& aRow )
{
    aEntry.set_nickname( aRow.Nickname().ToUTF8() );
    aEntry.set_uri( aRow.URI().ToUTF8() );
    aEntry.set_type( ToProtoEnum<LIBRARY_TABLE_TYPE, LibraryType>( aTableType ) );
    aEntry.set_scope( ToProtoEnum<LIBRARY_TABLE_SCOPE, LibraryTableScope>( aRow.Scope() ) );
    aEntry.set_description( aRow.Description().ToUTF8() );

    for( const auto& [key, value] : aRow.GetOptionsMap() )
        ( *aEntry.mutable_options() )[key] = value;

    if( std::optional<LIBRARY_MANAGER_ADAPTER*> adapter = Pgm().GetLibraryManager().Adapter( aTableType ) )
        aEntry.set_writable( ( *adapter )->IsWritable( aRow.Nickname() ) );

    aEntry.set_disabled( aRow.Disabled() );
    aEntry.set_hidden( aRow.Hidden() );
    aEntry.set_plugin_type( aRow.Type().ToUTF8() );
}


static void packLibraryStatusEntry( kiapi::common::types::LibraryStatusEntry* aEntry, LIBRARY_TABLE_TYPE aTableType,
                                    const LIBRARY_TABLE_ROW& aRow, const LIB_STATUS& aStatus )
{
    packTableEntry( *aEntry->mutable_entry(), aTableType, aRow );
    aEntry->set_status( ToProtoEnum<LOAD_STATUS, LibraryLoadStatus>( aStatus.load_status ) );

    if( aStatus.error )
        aEntry->set_error_message( aStatus.error->message.ToUTF8() );
}


HANDLER_RESULT<LibraryStatusResponse>
API_HANDLER_LIBRARIES::handleGetLibraryStatuses( const HANDLER_CONTEXT<GetLibraryStatuses>& aCtx )
{
    LIBRARY_TABLE_SCOPE scope = FromProtoEnum<LIBRARY_TABLE_SCOPE>( aCtx.Request.scope() );

    if( scope == LIBRARY_TABLE_SCOPE::UNINITIALIZED )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "unknown library table scope" );
        return tl::unexpected( e );
    }

    LIBRARY_MANAGER& manager = Pgm().GetLibraryManager();
    LibraryStatusResponse response;

    std::vector types = { LIBRARY_TABLE_TYPE::SYMBOL, LIBRARY_TABLE_TYPE::FOOTPRINT, LIBRARY_TABLE_TYPE::DESIGN_BLOCK };

    if( !aCtx.Request.types().empty() )
    {
        types.clear();

        for( int typeProto : aCtx.Request.types() )
        {
            LIBRARY_TABLE_TYPE type = FromProtoEnum<LIBRARY_TABLE_TYPE>( static_cast<LibraryType>( typeProto ) );

            if( type == LIBRARY_TABLE_TYPE::UNINITIALIZED )
            {
                ApiResponseStatus e;
                e.set_status( ApiStatusCode::AS_BAD_REQUEST );
                e.set_error_message( wxString::Format( "invalid library table type %d", typeProto ).ToUTF8() );
                return tl::unexpected( e );
            }

            types.push_back( type );
        }
    }

    for( LIBRARY_TABLE_TYPE tableType : types )
    {
        LIBRARY_MANAGER_ADAPTER* adapter = nullptr;

        if( std::optional<LIBRARY_MANAGER_ADAPTER*> optAdapter = manager.Adapter( tableType ) )
            adapter = *optAdapter;

        for( const LIBRARY_TABLE_ROW* row : manager.Rows( tableType, scope ) )
        {
            if( row->Disabled() )
                continue;

            kiapi::common::types::LibraryStatusEntry* entry = response.add_libraries();

            if( adapter )
            {
                if( std::optional<LIB_STATUS> status = adapter->GetLibraryStatus( row->Nickname() ) )
                {
                    packLibraryStatusEntry( entry, tableType, *row, *status );
                    continue;
                }
            }

            packLibraryStatusEntry( entry, tableType, *row, LIB_STATUS{} );
        }
    }

    return response;
}


static LibraryCommandStatus makeLibraryCommandStatus( LibraryCommandStatus::Code aCode,
                                                      const wxString& aMessage = wxEmptyString )
{
    LibraryCommandStatus status;
    status.set_code( aCode );

    if( !aMessage.empty() )
        status.set_error_message( aMessage.ToUTF8() );

    return status;
}


static void applyTableEntry( LIBRARY_TABLE_ROW& aRow, const kiapi::common::types::LibraryTableEntry& aEntry,
                             bool aIsNew )
{
    aRow.SetURI( wxString::FromUTF8( aEntry.uri() ) );
    aRow.SetDescription( wxString::FromUTF8( aEntry.description() ) );

    std::map<std::string, UTF8> options;

    for( const auto& [key, value] : aEntry.options() )
        options[key] = UTF8( value );

    aRow.SetOptions( LIBRARY_TABLE::FormatOptions( &options ).wx_str() );

    aRow.SetDisabled( aEntry.disabled() );
    aRow.SetHidden( aEntry.hidden() );

    if( !aEntry.plugin_type().empty() )
        aRow.SetType( wxString::FromUTF8( aEntry.plugin_type() ) );
    else if( aIsNew )
        aRow.SetType( wxT( "KiCad" ) );
}


HANDLER_RESULT<kiapi::common::commands::LibraryTableResponse>
API_HANDLER_LIBRARIES::handleGetLibraryTable( const HANDLER_CONTEXT<GetLibraryTable>& aCtx )
{
    LIBRARY_TABLE_TYPE tableType = FromProtoEnum<LIBRARY_TABLE_TYPE, LibraryType>( aCtx.Request.type() );

    if( tableType == LIBRARY_TABLE_TYPE::UNINITIALIZED )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "invalid library type" );
        return tl::unexpected( e );
    }

    LIBRARY_TABLE_SCOPE scope = FromProtoEnum<LIBRARY_TABLE_SCOPE>( aCtx.Request.scope() );

    if( scope == LIBRARY_TABLE_SCOPE::UNINITIALIZED )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "unknown library table scope" );
        return tl::unexpected( e );
    }

    LIBRARY_MANAGER&                    manager = Pgm().GetLibraryManager();
    LibraryTableResponse                response;
    kiapi::common::types::LibraryTable* outTable = response.mutable_table();
    outTable->set_scope( aCtx.Request.scope() );

    if( scope == LIBRARY_TABLE_SCOPE::BOTH )
    {
        bool          anyTable = false;
        bool          valid = true;
        wxArrayString errors;

        for( LIBRARY_TABLE_SCOPE singleScope : { LIBRARY_TABLE_SCOPE::GLOBAL, LIBRARY_TABLE_SCOPE::PROJECT } )
        {
            std::optional<LIBRARY_TABLE*> table = manager.Table( tableType, singleScope );

            if( !table )
                continue;

            anyTable = true;

            if( !( *table )->IsOk() )
            {
                valid = false;

                if( !( *table )->ErrorDescription().empty() )
                    errors.Add( ( *table )->ErrorDescription() );
            }
        }

        outTable->set_valid( anyTable && valid );

        if( !anyTable )
            outTable->set_error_message( "no library tables are loaded" );
        else if( !errors.IsEmpty() )
            outTable->set_error_message( wxJoin( errors, '\n', '\0' ).ToUTF8() );
    }
    else
    {
        if( std::optional<LIBRARY_TABLE*> table = manager.Table( tableType, scope ) )
        {
            outTable->set_path( ( *table )->Path().ToUTF8() );
            outTable->set_valid( ( *table )->IsOk() );

            if( !( *table )->IsOk() && !( *table )->ErrorDescription().empty() )
                outTable->set_error_message( ( *table )->ErrorDescription().ToUTF8() );
        }
        else
        {
            outTable->set_valid( false );
            outTable->set_error_message( scope == LIBRARY_TABLE_SCOPE::PROJECT ? "no project is open"
                                                                               : "library table is not loaded" );
        }
    }

    PROJECT& project = Pgm().GetSettingsManager().Prj();

    for( LIBRARY_TABLE_ROW* row : manager.Rows( tableType, scope, true ) )
    {
        kiapi::common::types::LibraryTableEntry* entry = response.add_rows();
        packTableEntry( *entry, tableType, *row );

        if( aCtx.Request.substituted() )
            entry->set_uri( manager.GetFullURI( row, true, &project ).ToUTF8() );
    }

    return response;
}


HANDLER_RESULT<LibraryCommandStatus>
API_HANDLER_LIBRARIES::handleAddLibraryTableEntry( const HANDLER_CONTEXT<AddLibraryTableEntry>& aCtx )
{
    const kiapi::common::types::LibraryTableEntry& entry = aCtx.Request.entry();
    LIBRARY_TABLE_TYPE tableType = FromProtoEnum<LIBRARY_TABLE_TYPE, LibraryType>( entry.type() );

    if( tableType == LIBRARY_TABLE_TYPE::UNINITIALIZED )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "invalid library type" );
        return tl::unexpected( e );
    }

    LIBRARY_TABLE_SCOPE scope = FromProtoEnum<LIBRARY_TABLE_SCOPE>( aCtx.Request.scope() );

    if( scope != LIBRARY_TABLE_SCOPE::GLOBAL && scope != LIBRARY_TABLE_SCOPE::PROJECT )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a single library table scope is required" );
        return tl::unexpected( e );
    }

    wxString nickname = wxString::FromUTF8( entry.nickname() );

    if( nickname.IsEmpty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a non-empty nickname is required" );
        return tl::unexpected( e );
    }

    if( entry.uri().empty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a non-empty URI is required" );
        return tl::unexpected( e );
    }

    LIBRARY_MANAGER&              manager = Pgm().GetLibraryManager();
    std::optional<LIBRARY_TABLE*> table = manager.Table( tableType, scope );

    if( !table )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR,
                                         scope == LIBRARY_TABLE_SCOPE::PROJECT
                                                 ? wxString( "no project is open" )
                                                 : wxString( "library table is not loaded" ) );
    }

    if( ( *table )->IsReadOnly() )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_READ_ONLY,
                                         wxString::Format( "library table '%s' is read-only", ( *table )->Path() ) );
    }

    if( ( *table )->HasRow( nickname ) )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ALREADY_EXISTS,
                                         wxString::Format( "library '%s' already exists", nickname ) );
    }

    std::deque<LIBRARY_TABLE_ROW> backup = ( *table )->Rows();
    LIBRARY_TABLE_ROW&            row = ( *table )->InsertRow();
    row.SetNickname( nickname );
    applyTableEntry( row, entry, true );

    if( LIBRARY_RESULT<void> saved = ( *table )->Save(); !saved )
    {
        ( *table )->Rows() = backup;
        manager.ReloadTables( scope, { tableType } );
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR, saved.error().message );
    }

    manager.ReloadTables( scope, { tableType } );
    return makeLibraryCommandStatus( LibraryCommandStatus::LCS_OK );
}


HANDLER_RESULT<LibraryCommandStatus>
API_HANDLER_LIBRARIES::handleUpdateLibraryTableEntry( const HANDLER_CONTEXT<UpdateLibraryTableEntry>& aCtx )
{
    const kiapi::common::types::LibraryTableEntry& entry = aCtx.Request.entry();
    LIBRARY_TABLE_TYPE tableType = FromProtoEnum<LIBRARY_TABLE_TYPE, LibraryType>( entry.type() );

    if( tableType == LIBRARY_TABLE_TYPE::UNINITIALIZED )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "invalid library type" );
        return tl::unexpected( e );
    }

    LIBRARY_TABLE_SCOPE scope = FromProtoEnum<LIBRARY_TABLE_SCOPE>( aCtx.Request.scope() );

    if( scope != LIBRARY_TABLE_SCOPE::GLOBAL && scope != LIBRARY_TABLE_SCOPE::PROJECT )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a single library table scope is required" );
        return tl::unexpected( e );
    }

    wxString nickname = wxString::FromUTF8( entry.nickname() );

    if( nickname.IsEmpty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a non-empty nickname is required" );
        return tl::unexpected( e );
    }

    if( entry.uri().empty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a non-empty URI is required" );
        return tl::unexpected( e );
    }

    LIBRARY_MANAGER&              manager = Pgm().GetLibraryManager();
    std::optional<LIBRARY_TABLE*> table = manager.Table( tableType, scope );

    if( !table )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR,
                                         scope == LIBRARY_TABLE_SCOPE::PROJECT
                                                 ? wxString( "no project is open" )
                                                 : wxString( "library table is not loaded" ) );
    }

    if( ( *table )->IsReadOnly() )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_READ_ONLY,
                                         wxString::Format( "library table '%s' is read-only", ( *table )->Path() ) );
    }

    std::optional<LIBRARY_TABLE_ROW*> row = ( *table )->Row( nickname );

    if( !row.has_value() )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_NOT_FOUND,
                                         wxString::Format( "library '%s' not found", nickname ) );
    }

    if( ( *row )->Type() == LIBRARY_TABLE_ROW::TABLE_TYPE_NAME )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR,
                                         "nested library table rows cannot be modified" );
    }

    std::deque<LIBRARY_TABLE_ROW> backup = ( *table )->Rows();
    applyTableEntry( **row, entry, false );

    if( LIBRARY_RESULT<void> saved = ( *table )->Save(); !saved )
    {
        ( *table )->Rows() = backup;
        manager.ReloadTables( scope, { tableType } );
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR, saved.error().message );
    }

    manager.ReloadTables( scope, { tableType } );
    return makeLibraryCommandStatus( LibraryCommandStatus::LCS_OK );
}


HANDLER_RESULT<LibraryCommandStatus>
API_HANDLER_LIBRARIES::handleDeleteLibraryTableEntry( const HANDLER_CONTEXT<DeleteLibraryTableEntry>& aCtx )
{
    LIBRARY_TABLE_TYPE tableType = FromProtoEnum<LIBRARY_TABLE_TYPE, LibraryType>( aCtx.Request.type() );

    if( tableType == LIBRARY_TABLE_TYPE::UNINITIALIZED )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "invalid library type" );
        return tl::unexpected( e );
    }

    LIBRARY_TABLE_SCOPE scope = FromProtoEnum<LIBRARY_TABLE_SCOPE>( aCtx.Request.scope() );

    if( scope != LIBRARY_TABLE_SCOPE::GLOBAL && scope != LIBRARY_TABLE_SCOPE::PROJECT )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a single library table scope is required" );
        return tl::unexpected( e );
    }

    wxString nickname = wxString::FromUTF8( aCtx.Request.nickname() );

    if( nickname.IsEmpty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a non-empty nickname is required" );
        return tl::unexpected( e );
    }

    LIBRARY_MANAGER&              manager = Pgm().GetLibraryManager();
    std::optional<LIBRARY_TABLE*> table = manager.Table( tableType, scope );

    if( !table )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR,
                                         scope == LIBRARY_TABLE_SCOPE::PROJECT
                                                 ? wxString( "no project is open" )
                                                 : wxString( "library table is not loaded" ) );
    }

    if( ( *table )->IsReadOnly() )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_READ_ONLY,
                                         wxString::Format( "library table '%s' is read-only", ( *table )->Path() ) );
    }

    std::deque<LIBRARY_TABLE_ROW>& rows = ( *table )->Rows();

    auto it = std::ranges::find_if( rows,
                                    [&]( const LIBRARY_TABLE_ROW& aRow )
                                    {
                                        return aRow.Nickname() == nickname;
                                    } );

    if( it == rows.end() )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_NOT_FOUND,
                                         wxString::Format( "library '%s' not found", nickname ) );
    }

    if( it->Type() == LIBRARY_TABLE_ROW::TABLE_TYPE_NAME )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR,
                                         "nested library table rows cannot be deleted" );
    }

    std::deque<LIBRARY_TABLE_ROW> backup = rows;
    rows.erase( it );

    if( LIBRARY_RESULT<void> saved = ( *table )->Save(); !saved )
    {
        ( *table )->Rows() = backup;
        manager.ReloadTables( scope, { tableType } );
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR, saved.error().message );
    }

    manager.ReloadTables( scope, { tableType } );
    return makeLibraryCommandStatus( LibraryCommandStatus::LCS_OK );
}


HANDLER_RESULT<LibraryCommandStatus>
API_HANDLER_LIBRARIES::handleCreateLibrary( const HANDLER_CONTEXT<CreateLibrary>& aCtx )
{
    LIBRARY_TABLE_TYPE tableType = FromProtoEnum<LIBRARY_TABLE_TYPE, LibraryType>( aCtx.Request.type() );

    if( tableType == LIBRARY_TABLE_TYPE::UNINITIALIZED )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "invalid library type" );
        return tl::unexpected( e );
    }

    LIBRARY_TABLE_SCOPE scope = FromProtoEnum<LIBRARY_TABLE_SCOPE>( aCtx.Request.scope() );

    if( scope != LIBRARY_TABLE_SCOPE::GLOBAL && scope != LIBRARY_TABLE_SCOPE::PROJECT )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a single library table scope is required" );
        return tl::unexpected( e );
    }

    wxString nickname = wxString::FromUTF8( aCtx.Request.nickname() );

    if( nickname.IsEmpty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a non-empty nickname is required" );
        return tl::unexpected( e );
    }

    LIBRARY_MANAGER& manager = Pgm().GetLibraryManager();
    std::optional<LIBRARY_TABLE*> table = manager.Table( tableType, scope );

    if( !table )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR,
                                         scope == LIBRARY_TABLE_SCOPE::PROJECT
                                                 ? wxString( "no project is open" )
                                                 : wxString( "library table is not loaded" ) );
    }

    std::optional<LIBRARY_TABLE_ROW*> row = ( *table )->Row( nickname );

    if( !row.has_value() )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_NOT_FOUND,
                                         wxString::Format( "library '%s' not found", nickname ) );
    }

    if( ( *row )->Type() == LIBRARY_TABLE_ROW::TABLE_TYPE_NAME )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR,
                                         "nested library table rows cannot be created" );
    }

    std::optional<LIBRARY_MANAGER_ADAPTER*> adapter = manager.Adapter( tableType );

    if( !adapter )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( !( *adapter )->CreateLibrary( nickname, scope ) )
    {
        return makeLibraryCommandStatus( LibraryCommandStatus::LCS_ERROR,
                                         wxString::Format( "failed to create library '%s'", nickname ) );
    }

    manager.ReloadLibraryEntry( tableType, nickname, scope );
    return makeLibraryCommandStatus( LibraryCommandStatus::LCS_OK );
}


HANDLER_RESULT<LibraryCommandStatus>
API_HANDLER_LIBRARIES::handleReloadLibrary( const HANDLER_CONTEXT<ReloadLibrary>& aCtx )
{
    auto makeStatus =
            []( LibraryCommandStatus::Code aCode, const wxString& aMessage = wxEmptyString )
            {
                LibraryCommandStatus status;
                status.set_code( aCode );

                if( !aMessage.empty() )
                    status.set_error_message( aMessage.ToUTF8() );

                return status;
            };

    if( aCtx.Request.type() == LibraryType::LT_UNKNOWN )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a valid library type is required" );
        return tl::unexpected( e );
    }

    if( aCtx.Request.scope() == LibraryTableScope::LTS_BOTH || aCtx.Request.scope() == LibraryTableScope::LTS_UNKNOWN )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "LTS_BOTH is invalid for ReloadLibrary; choose one table" );
        return tl::unexpected( e );
    }

    const LIBRARY_TABLE_TYPE  tableType = FromProtoEnum<LIBRARY_TABLE_TYPE, LibraryType>( aCtx.Request.type() );
    const LIBRARY_TABLE_SCOPE scope = ( aCtx.Request.scope() == LibraryTableScope::LTS_GLOBAL )
                                                                                      ? LIBRARY_TABLE_SCOPE::GLOBAL
                                                                                      : LIBRARY_TABLE_SCOPE::PROJECT;

    LIBRARY_MANAGER& manager = Pgm().GetLibraryManager();

    if( !manager.Adapter( tableType ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    std::vector<wxString> nicknames;

    if( aCtx.Request.nickname_size() > 0 )
    {
        for( const std::string& nickname : aCtx.Request.nickname() )
        {
            std::optional<LIBRARY_TABLE_ROW*> row = manager.GetRow( tableType, wxString::FromUTF8( nickname ), scope );

            if( !row.has_value() )
            {
                return makeStatus( LibraryCommandStatus::LCS_NOT_FOUND,
                                   wxString::Format( "Library '%s' not found", wxString::FromUTF8( nickname ) ) );
            }
            else if( row.value()->Disabled() )
            {
                return makeStatus( LibraryCommandStatus::LCS_NOT_FOUND,
                                   wxString::Format( "Library '%s' not enabled", wxString::FromUTF8( nickname ) ) );
            }

            nicknames.emplace_back( wxString::FromUTF8( nickname ) );
        }
    }
    else
    {
        for( const LIBRARY_TABLE_ROW* row : manager.Rows( tableType, scope ) )
        {
            if( !row->Disabled() )
                nicknames.emplace_back( row->Nickname() );
        }
    }

    if( nicknames.empty() )
        return makeStatus( LibraryCommandStatus::LCS_NOT_FOUND, "No libraries found to reload" );

    for( const wxString& nickname : nicknames )
        manager.ReloadLibraryEntry( tableType, nickname, scope );

    return makeStatus( LibraryCommandStatus::LCS_OK );
}


HANDLER_RESULT<LibraryCommandStatus>
API_HANDLER_LIBRARIES::handleLoadAllLibraries( const HANDLER_CONTEXT<LoadAllLibraries>& aCtx )
{
    auto makeStatus =
            []( LibraryCommandStatus::Code aCode, const wxString& aMessage = wxEmptyString )
            {
                LibraryCommandStatus status;
                status.set_code( aCode );

                if( !aMessage.empty() )
                    status.set_error_message( aMessage.ToUTF8() );

                return status;
            };

    if( Pgm().IsGUI() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNIMPLEMENTED );
        e.set_error_message( "LoadAllLibraries is not available in GUI mode" );
        return tl::unexpected( e );
    }

    std::map<LIBRARY_TABLE_TYPE, KIWAY::FACE_T> typesToLoad;

    if( aCtx.Request.type_size() == 0 )
    {
        typesToLoad = { { LIBRARY_TABLE_TYPE::SYMBOL,       KIWAY::FACE_SCH },
                        { LIBRARY_TABLE_TYPE::FOOTPRINT,    KIWAY::FACE_PCB },
                        { LIBRARY_TABLE_TYPE::DESIGN_BLOCK, KIWAY::KIWAY_FACE_COUNT } };
    }
    else
    {
        for( int protoRaw : aCtx.Request.type() )
        {
            LibraryType protoType = static_cast<LibraryType>( protoRaw );
            LIBRARY_TABLE_TYPE type = FromProtoEnum<LIBRARY_TABLE_TYPE, LibraryType>( protoType );

            switch( type )
            {
            case LIBRARY_TABLE_TYPE::SYMBOL:        typesToLoad.emplace( type, KIWAY::FACE_SCH );         break;
            case LIBRARY_TABLE_TYPE::FOOTPRINT:     typesToLoad.emplace( type, KIWAY::FACE_PCB );         break;
            case LIBRARY_TABLE_TYPE::DESIGN_BLOCK:  typesToLoad.emplace( type, KIWAY::KIWAY_FACE_COUNT ); break;

            default:
            {
                ApiResponseStatus e;
                e.set_status( ApiStatusCode::AS_BAD_REQUEST );
                e.set_error_message( wxString::Format( wxS( "invalid library type %s" ),
                                                       magic_enum::enum_name( protoType ) ).ToUTF8() );
                return tl::unexpected( e );
            }
            }
        }
    }

    // should always be set in this path
    if( !m_kiway )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_NOT_READY );
        e.set_error_message( "internal error while attempting to load all libraries" );
        return tl::unexpected( e );
    }

    KIWAY& kiway = *m_kiway;
    bool   error = false;

    for( const auto& [type, face] : typesToLoad )
    {
        if( type == LIBRARY_TABLE_TYPE::DESIGN_BLOCK )
        {
            LibraryCommandStatus status = loadAllLibraries();

            if( status.code() != LibraryCommandStatus::LCS_OK )
                error = true;

            continue;
        }

        KIFACE* kiface = kiway.KiFACE( face );

        if( !kiface )
        {
            wxFAIL;
            error = true;
            continue;
        }

        if( m_handlerRegisterCallback )
            m_handlerRegisterCallback( kiface );

        // A result of "true" only means that it -started- a load, not that it finished successfully.
        // But we should still report an error if it couldn't even start.
        if( !kiface->LoadAllLibraries() )
            error = true;
    }

    return makeStatus( error ? LibraryCommandStatus::LCS_ERROR : LibraryCommandStatus::LCS_OK );
}


LibraryCommandStatus API_HANDLER_LIBRARIES::loadAllLibraries()
{
    // This base implementation handles design blocks
    LIBRARY_MANAGER_ADAPTER* adapter = adapterForProject( Pgm().GetSettingsManager().Prj() );
    LibraryCommandStatus     status;

    if( !adapter )
    {
        status.set_code( LibraryCommandStatus::LCS_ERROR );
        return status;
    }

    adapter->AsyncLoad();
    status.set_code( LibraryCommandStatus::LCS_OK );
    return status;
}


HANDLER_RESULT<GetItemsResponse>
API_HANDLER_LIBRARIES::handleGetItemsFromLibrary( const HANDLER_CONTEXT<GetItemsFromLibrary>& aCtx )
{
    if( aCtx.Request.type() != ToProtoEnum<LIBRARY_TABLE_TYPE, LibraryType>( m_type ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    wxString projectPath = wxString::FromUTF8( aCtx.Request.document().project().path() );
    SETTINGS_MANAGER& mgr = Pgm().GetSettingsManager();
    PROJECT* project = projectPath.IsEmpty() ? &mgr.Prj() : mgr.GetProjectForPath( projectPath );

    if( !project )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "the requested project is not open" );
        return tl::unexpected( e );
    }

    LIBRARY_MANAGER_ADAPTER* adapter = adapterForProject( *project );

    if( !adapter )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "no library adapter is available for this library type" );
        return tl::unexpected( e );
    }

    GetItemsResponse response;
    response.mutable_header()->mutable_document()->CopyFrom( aCtx.Request.document() );
    google::protobuf::Any any;

    if( aCtx.Request.item_ids().empty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "specify at least one lib_id to retrieve" );
        return tl::unexpected( e );
    }

    std::map<wxString, std::vector<wxString>> byNickname;

    for( const kiapi::common::types::LibraryIdentifier& id : aCtx.Request.item_ids() )
    {
        byNickname[wxString::FromUTF8( id.library_nickname() )].emplace_back( wxString::FromUTF8( id.entry_name() ) );
    }

    for( auto& [nickname, entryNames] : byNickname )
    {
        // TODO(JE) decide whether or not to do blocking loads for explicit requests
        adapter->LoadLibraryEntry( nickname );

        for( const wxString& entryName : entryNames )
        {
            if( packLibraryItem( LIB_ID( nickname, entryName ), any ) )
            {
                any.Swap( response.add_items() );
                any.Clear();
            }
        }
    }

    if( response.items().empty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "none of the requested items were found" );
        return tl::unexpected( e );
    }

    response.set_status( kiapi::common::types::ItemRequestStatus::IRS_OK );
    return response;
}


bool API_HANDLER_LIBRARIES::packLibraryItem( const LIB_ID& aId, google::protobuf::Any& aOutput ) const
{
    DESIGN_BLOCK_LIBRARY_ADAPTER* adapter =
            static_cast<DESIGN_BLOCK_LIBRARY_ADAPTER*>( adapterForProject( Pgm().GetSettingsManager().Prj() ) );

    std::unique_ptr<DESIGN_BLOCK> designBlock;

    designBlock.reset( adapter->LoadDesignBlock( aId.GetLibNickname(), aId.GetLibItemName() ) );

    if( !designBlock )
        return false;

    designBlock->Serialize( aOutput );
    return true;
}

