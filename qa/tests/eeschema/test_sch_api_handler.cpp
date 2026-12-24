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

#include <memory>
#include <stdexcept>

#include <boost/test/unit_test.hpp>

#include <api/api_handler_sch.h>
#include <api/api_sch_utils.h>
#include <api/sch_api_save.h>
#include <api/api_task_scheduler.h>
#include <api/api_utils.h>
#include <api/common/commands/editor_commands.pb.h>
#include <api/common/envelope.pb.h>
#include <api/common/tasks.pb.h>
#include <api/headless_sch_context.h>
#include <api/schematic/schematic_tasks.pb.h>
#include <api/schematic/schematic_types.pb.h>
#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <schematic_utils/schematic_file_util.h>
#include <settings/settings_manager.h>
#include <locale_io.h>
#include <wx/filename.h>

#include <schematic.h>
#include <advanced_config.h>
#include <connection_graph.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_rule_area.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_symbol.h>
#include <set>
#include <scoped_set_reset.h>


namespace
{

struct API_HANDLER_SCH_FIXTURE
{
    SETTINGS_MANAGER                      m_settingsManager;
    std::unique_ptr<SCHEMATIC>            m_schematic;
    SCHEMATIC*                            m_schematicSlot = nullptr;
    std::shared_ptr<HEADLESS_SCH_CONTEXT> m_context;

    SCHEMATIC* loadSchematic( const wxString& aRelPath )
    {
        KI_TEST::LoadSchematic( m_settingsManager, aRelPath, m_schematic );
        m_schematicSlot = m_schematic.get();
        m_context = std::make_shared<HEADLESS_SCH_CONTEXT>( &m_schematicSlot,
                                                            &m_settingsManager.Prj() );
        return m_schematic.get();
    }

    SCHEMATIC* loadSchematicFromRoot( const wxString& aRootPath )
    {
        m_settingsManager.LoadProject( wxString() );

        m_schematic = std::make_unique<SCHEMATIC>( &m_settingsManager.Prj() );
        m_schematic->Reset();

        SCH_SHEET* defaultSheet = m_schematic->GetTopLevelSheet( 0 );

        SCH_IO_KICAD_SEXPR io;
        SCH_SHEET* rootSheet = io.LoadSchematicFile( std::string( aRootPath.ToUTF8() ), m_schematic.get() );

        if( !rootSheet )
            throw std::runtime_error( "Could not load test schematic root" );

        m_schematic->AddTopLevelSheet( rootSheet );
        m_schematic->RemoveTopLevelSheet( defaultSheet );
        delete defaultSheet;

        SCH_SCREENS screens( m_schematic->Root() );

        for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
            screen->UpdateLocalLibSymbolLinks();

        m_schematicSlot = m_schematic.get();
        m_context = std::make_shared<HEADLESS_SCH_CONTEXT>( &m_schematicSlot, &m_settingsManager.Prj() );
        return m_schematic.get();
    }
};


int countSymbols( SCH_SCREEN* aScreen )
{
    int count = 0;

    for( SCH_ITEM* item : aScreen->Items().OfType( SCH_SYMBOL_T ) )
        ++count;

    return count;
}


kiapi::common::types::DocumentSpecifier makeDocument( const SCHEMATIC& aSchematic )
{
    kiapi::common::types::DocumentSpecifier document;
    document.set_type( kiapi::common::types::DocumentType::DOCTYPE_SCHEMATIC );
    kiapi::common::PackProject( *document.mutable_project(), aSchematic.Project() );

    return document;
}


kiapi::common::ApiRequest makeBeginCommitRequest( const SCHEMATIC& aSchematic )
{
    kiapi::common::commands::BeginCommit command;
    *command.mutable_header()->mutable_document() = makeDocument( aSchematic );

    kiapi::common::ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );

    return request;
}


kiapi::common::ApiRequest makeRevertRequest( const SCHEMATIC& aSchematic )
{
    kiapi::common::commands::RevertDocument command;
    *command.mutable_document() = makeDocument( aSchematic );

    kiapi::common::ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );

    return request;
}


kiapi::common::ApiRequest makeStartErcTaskRequest( const SCHEMATIC& aSchematic )
{
    kiapi::schematic::tasks::StartErcTask command;
    *command.mutable_document() = makeDocument( aSchematic );

    kiapi::common::ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );

    return request;
}


kiapi::common::ApiRequest makeGetErcTaskResultRequest( const std::string& aToken )
{
    kiapi::schematic::tasks::GetErcTaskResult command;
    command.mutable_token()->set_value( aToken );

    kiapi::common::ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );

    return request;
}


schematic::types::SheetSymbol makeSheetSymbol( const KIID& aId, const wxString& aName,
                                               const wxString& aFile )
{
    schematic::types::SheetSymbol sheet;
    sheet.mutable_id()->set_value( aId.AsStdString() );
    sheet.mutable_name_field()->mutable_text()->set_text( aName.ToStdString() );
    sheet.mutable_filename_field()->mutable_text()->set_text( aFile.ToStdString() );
    return sheet;
}


template <typename Command>
API_RESULT sendSchematicCommand( API_HANDLER_SCH& aHandler, const SCHEMATIC& aSchematic,
                                 const Command& aCommand )
{
    Command command = aCommand;
    *command.mutable_header()->mutable_document() = makeDocument( aSchematic );

    ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );

    API_RESULT result = aHandler.Handle( request );
    BOOST_REQUIRE( result.has_value() );
    return result;
}


commands::ItemStatus createSheet( API_HANDLER_SCH& aHandler, const SCHEMATIC& aSchematic,
                                  const schematic::types::SheetSymbol& aSheet )
{
    commands::CreateItems command;
    BOOST_REQUIRE( command.add_items()->PackFrom( aSheet ) );

    API_RESULT result = sendSchematicCommand( aHandler, aSchematic, command );

    commands::CreateItemsResponse response;
    BOOST_REQUIRE( result->message().UnpackTo( &response ) );
    BOOST_REQUIRE_EQUAL( response.created_items_size(), 1 );
    return response.created_items( 0 ).status();
}


commands::ItemStatus updateSheet( API_HANDLER_SCH& aHandler, const SCHEMATIC& aSchematic,
                                  const schematic::types::SheetSymbol& aSheet )
{
    commands::UpdateItems command;
    BOOST_REQUIRE( command.add_items()->PackFrom( aSheet ) );

    API_RESULT result = sendSchematicCommand( aHandler, aSchematic, command );

    commands::UpdateItemsResponse response;
    BOOST_REQUIRE( result->message().UnpackTo( &response ) );
    BOOST_REQUIRE_EQUAL( response.updated_items_size(), 1 );
    return response.updated_items( 0 ).status();
}


commands::ItemStatus changeSheetFileViaApi( API_HANDLER_SCH& aHandler, const SCHEMATIC& aSchematic,
                                            const SCH_SHEET* aSheet, const SCH_SHEET_PATH& aParent,
                                            const wxString& aNewFilename )
{
    schematic::types::SheetSymbol sheet;
    BOOST_REQUIRE( PackSheet( &sheet, aSheet, aParent ) );
    sheet.mutable_filename_field()->mutable_text()->set_text( aNewFilename.ToStdString() );
    return updateSheet( aHandler, aSchematic, sheet );
}


}


BOOST_FIXTURE_TEST_SUITE( ApiHandlerSch, API_HANDLER_SCH_FIXTURE )


BOOST_AUTO_TEST_CASE( RevertDocumentRejectedWithOpenCommit )
{
    SCHEMATIC* schematic = loadSchematic( wxS( "api_kitchen_sink" ) );

    API_HANDLER_SCH handler( m_context );

    kiapi::common::ApiRequest beginRequest = makeBeginCommitRequest( *schematic );
    BOOST_REQUIRE( handler.Handle( beginRequest ).has_value() );

    kiapi::common::ApiRequest request = makeRevertRequest( *schematic );
    API_RESULT                result = handler.Handle( request );

    BOOST_REQUIRE( !result.has_value() );
    BOOST_CHECK_EQUAL( result.error().status(), kiapi::common::ApiStatusCode::AS_BUSY );
    BOOST_CHECK( result.error().error_message().find( "commit" ) != std::string::npos );
}


BOOST_AUTO_TEST_CASE( RejectedSheetCreateLeavesNoChanges )
{
    SCHEMATIC*      model = loadSchematic( wxS( "api_kitchen_sink" ) );
    API_HANDLER_SCH handler( m_context );

    schematic::types::SheetSymbol sheet;
    const KIID                    id;
    sheet.mutable_id()->set_value( id.AsStdString() );
    sheet.mutable_name_field()->mutable_text()->set_text( "RejectedSheet" );
    sheet.mutable_filename_field()->mutable_text()->set_text( "rejected.kicad_sch" );
    sheet.set_page_number( "999" );
    auto* field = sheet.add_user_fields();
    field->set_name( "Reference Suffix" );
    field->mutable_text()->set_text( "_M1" );
    auto* variant = sheet.mutable_variants()->add_variants();
    variant->set_name( "rejected-variant" );
    ( *variant->mutable_fields() )["Reference Suffix"] = "_M2";
    variant->set_dnp( true );

    commands::CreateItems command;
    *command.mutable_header()->mutable_document() = makeDocument( *model );
    BOOST_REQUIRE( command.add_items()->PackFrom( sheet ) );
    ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );
    API_RESULT result = handler.Handle( request );
    BOOST_REQUIRE( result.has_value() );

    commands::CreateItemsResponse response;
    BOOST_REQUIRE( result->message().UnpackTo( &response ) );
    BOOST_REQUIRE_EQUAL( response.created_items_size(), 1 );
    BOOST_CHECK_EQUAL( response.created_items( 0 ).status().code(), commands::ISC_INVALID_DATA );
    BOOST_CHECK( !model->Hierarchy().ResolveItem( id, nullptr, true ) );
    BOOST_CHECK( !model->HasVariant( wxS( "rejected-variant" ) ) );
}


BOOST_AUTO_TEST_CASE( FilelessSheetCreateAndAttachViaApi )
{
    SCHEMATIC* model = loadSchematic( wxS( "api_kitchen_sink" ) );
    API_HANDLER_SCH handler( m_context );

    const KIID id;
    schematic::types::SheetSymbol sheet = makeSheetSymbol( id, wxS( "NoFile" ), wxEmptyString );
    auto* channel = sheet.add_user_fields();
    channel->set_name( "Channel" );
    channel->mutable_text()->set_text( "base" );
    auto* variant = sheet.mutable_variants()->add_variants();
    variant->set_name( "fileless-variant" );
    variant->set_dnp( true );
    ( *variant->mutable_fields() )[ "Channel" ] = "override";

    BOOST_CHECK_EQUAL( createSheet( handler, *model, sheet ).code(), commands::ISC_OK );

    SCH_ITEM* created = model->Hierarchy().ResolveItem( id, nullptr, true );
    BOOST_REQUIRE( created );

    SCH_SHEET* createdSheet = static_cast<SCH_SHEET*>( created );
    BOOST_CHECK( createdSheet->GetScreen() == nullptr );
    BOOST_CHECK( createdSheet->GetFileName().IsEmpty() );

    SCH_SHEET_PATH parent = model->Hierarchy()[0];
    BOOST_REQUIRE( createdSheet->GetInstance( parent.Path() ) );
    BOOST_CHECK( createdSheet->GetDNP( &parent, wxS( "fileless-variant" ) ) );
    BOOST_CHECK_EQUAL( createdSheet->GetFieldText( wxS( "Channel" ), &parent, wxS( "fileless-variant" ) ),
                       wxS( "override" ) );

    SCH_SHEET_PATH createdPath = parent;
    createdPath.push_back( createdSheet );
    BOOST_CHECK( createdPath.GetPageNumber().IsEmpty() );

    BOOST_CHECK_EQUAL( changeSheetFileViaApi( handler, *model, createdSheet, parent,
                                              wxS( "child.kicad_sch" ) ).code(),
                       commands::ISC_OK );

    BOOST_REQUIRE( createdSheet->GetScreen() != nullptr );
    BOOST_CHECK( createdSheet->GetScreen()->GetFileName().EndsWith( wxS( "child.kicad_sch" ) ) );
    BOOST_CHECK_EQUAL( createdSheet->GetFileName(), wxS( "child.kicad_sch" ) );

    createdPath = parent;
    createdPath.push_back( createdSheet );
    BOOST_CHECK( !createdPath.GetPageNumber().IsEmpty() );

    bool inHierarchy = false;

    for( const SCH_SHEET_PATH& path : model->Hierarchy() )
    {
        if( path.Last() == createdSheet )
            inHierarchy = true;
    }

    BOOST_CHECK( inHierarchy );
}


BOOST_AUTO_TEST_CASE( RenameSheetFileViaApi )
{
    LOCALE_IO dummy;
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad_api_sheet_rename" ) );

    SCHEMATIC* model = loadSchematic( wxS( "issue13212" ) );
    API_HANDLER_SCH handler( m_context );
    BOOST_REQUIRE_GE( model->Hierarchy().size(), 2 );
    SCH_SHEET_PATH child = model->Hierarchy()[1];
    SCH_SHEET* original = child.Last();
    SCH_SHEET_PATH parent = child;
    parent.pop_back();
    BOOST_REQUIRE( original->GetScreen() != nullptr );

    const wxString newPath = tempDir.ChildPathStr( wxS( "renamed.kicad_sch" ) );

    BOOST_CHECK_EQUAL( changeSheetFileViaApi( handler, *model, original, parent, newPath ).code(),
                       commands::ISC_OK );

    BOOST_REQUIRE( original->GetScreen() != nullptr );
    BOOST_CHECK( wxFileExists( original->GetScreen()->GetFileName() ) );
    BOOST_CHECK( wxFileName( original->GetScreen()->GetFileName() ).GetFullName()
                 == wxS( "renamed.kicad_sch" ) );
    BOOST_CHECK( wxFileName( original->GetFileName() ).GetFullName() == wxS( "renamed.kicad_sch" ) );
}


BOOST_AUTO_TEST_CASE( LinkExistingScreenViaApi )
{
    SCHEMATIC* model = loadSchematic( wxS( "issue13212" ) );
    API_HANDLER_SCH handler( m_context );
    BOOST_REQUIRE_GE( model->Hierarchy().size(), 4 );

    SCH_SHEET_PATH child = model->Hierarchy()[1];
    SCH_SHEET* original = child.Last();
    SCH_SHEET_PATH target = model->Hierarchy()[2];
    SCH_SHEET* targetSheet = target.Last();
    BOOST_REQUIRE( original->GetScreen() != nullptr );
    BOOST_REQUIRE( targetSheet->GetScreen() != nullptr );
    BOOST_REQUIRE( original->GetScreen() != targetSheet->GetScreen() );

    SCH_SCREEN* targetScreen = targetSheet->GetScreen();
    SCH_SHEET_PATH parent = child;
    parent.pop_back();

    BOOST_CHECK_EQUAL( changeSheetFileViaApi( handler, *model, original, parent,
                                              targetSheet->GetFileName() ).code(),
                       commands::ISC_OK );
    BOOST_CHECK( original->GetScreen() == targetScreen );
}


BOOST_AUTO_TEST_CASE( FilelessSheetLinkExistingFileAssignsPage )
{
    LOCALE_IO dummy;
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad_api_sheet_fileless_load" ) );

    wxFileName source( KI_TEST::GetEeschemaTestDataDir() );
    source.SetFullName( wxS( "issue13212_subsheet_2.kicad_sch" ) );

    wxFileName target( tempDir.ChildPathStr( wxS( "existing.kicad_sch" ) ) );
    BOOST_REQUIRE( wxCopyFile( source.GetFullPath(), target.GetFullPath() ) );

    SCHEMATIC* model = loadSchematic( wxS( "issue13212" ) );
    API_HANDLER_SCH handler( m_context );

    std::set<wxString> usedPages;

    for( const SCH_SHEET_PATH& path : model->Hierarchy() )
    {
        if( !path.GetPageNumber().IsEmpty() )
            usedPages.insert( path.GetPageNumber() );
    }

    const KIID id;
    schematic::types::SheetSymbol sheet = makeSheetSymbol( id, wxS( "NoFile" ), wxEmptyString );
    BOOST_REQUIRE_EQUAL( createSheet( handler, *model, sheet ).code(), commands::ISC_OK );

    SCH_ITEM* created = model->Hierarchy().ResolveItem( id, nullptr, true );
    BOOST_REQUIRE( created );

    SCH_SHEET*     createdSheet = static_cast<SCH_SHEET*>( created );
    SCH_SHEET_PATH parent = model->Hierarchy()[0];

    BOOST_CHECK_EQUAL( changeSheetFileViaApi( handler, *model, createdSheet, parent,
                                              target.GetFullPath() ).code(),
                       commands::ISC_OK );

    BOOST_REQUIRE( createdSheet->GetScreen() != nullptr );
    BOOST_CHECK( createdSheet->GetScreen()->GetFileName() == target.GetFullPath() );

    SCH_SHEET_PATH createdPath = parent;
    createdPath.push_back( createdSheet );
    BOOST_CHECK( !createdPath.GetPageNumber().IsEmpty() );
    BOOST_CHECK( !usedPages.contains( createdPath.GetPageNumber() ) );
}

BOOST_AUTO_TEST_CASE( LoadExistingFileViaApi )
{
    LOCALE_IO dummy;
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad_api_sheet_load" ) );

    wxFileName source( KI_TEST::GetEeschemaTestDataDir() );
    source.SetFullName( wxS( "issue13212_subsheet_2.kicad_sch" ) );

    wxFileName target( tempDir.ChildPathStr( wxS( "loaded.kicad_sch" ) ) );
    BOOST_REQUIRE( wxCopyFile( source.GetFullPath(), target.GetFullPath() ) );

    SCHEMATIC* model = loadSchematic( wxS( "issue13212" ) );
    API_HANDLER_SCH handler( m_context );
    BOOST_REQUIRE_GE( model->Hierarchy().size(), 2 );

    SCH_SHEET_PATH child = model->Hierarchy()[1];
    SCH_SHEET* original = child.Last();
    SCH_SHEET_PATH parent = child;
    parent.pop_back();
    BOOST_REQUIRE( original->GetScreen() != nullptr );
    SCH_SCREEN* oldScreen = original->GetScreen();
    const wxString targetPath = target.GetFullPath();

    BOOST_CHECK_EQUAL( changeSheetFileViaApi( handler, *model, original, parent, targetPath ).code(),
                       commands::ISC_OK );

    BOOST_REQUIRE( original->GetScreen() != nullptr );
    BOOST_CHECK( original->GetScreen() != oldScreen );
    BOOST_CHECK_EQUAL( original->GetScreen()->GetFileName(), targetPath );

    for( SCH_ITEM* item : original->GetScreen()->Items().OfType( SCH_SYMBOL_T ) )
        BOOST_CHECK( static_cast<SCH_SYMBOL*>( item )->GetRef( &child ).EndsWith( wxS( "?" ) ) );
}


BOOST_AUTO_TEST_CASE( CreateSheetReusesExistingScreen )
{
    SCHEMATIC*      model = loadSchematic( wxS( "issue13212" ) );
    API_HANDLER_SCH handler( m_context );
    BOOST_REQUIRE_GE( model->Hierarchy().size(), 4 );

    SCH_SHEET_PATH existingPath = model->Hierarchy()[2];
    SCH_SHEET*     existingSheet = existingPath.Last();
    SCH_SCREEN*    existingScreen = existingSheet->GetScreen();
    BOOST_REQUIRE( existingScreen );
    BOOST_REQUIRE( !existingSheet->GetFileName().IsEmpty() );

    const KIID id;
    schematic::types::SheetSymbol sheet = makeSheetSymbol( id, wxS( "SharedChild" ), existingSheet->GetFileName() );
    BOOST_CHECK_EQUAL( createSheet( handler, *model, sheet ).code(), commands::ISC_OK );

    SCH_ITEM* created = model->Hierarchy().ResolveItem( id, nullptr, true );
    BOOST_REQUIRE( created );
    SCH_SHEET* createdSheet = static_cast<SCH_SHEET*>( created );

    BOOST_CHECK( createdSheet->GetScreen() == existingScreen );

    SCH_SHEET_PATH createdPath;

    for( const SCH_SHEET_PATH& path : model->Hierarchy() )
    {
        if( path.Last() == createdSheet )
            createdPath = path;
    }

    BOOST_REQUIRE( !createdPath.empty() );

    int symbolsWithInstance = 0;

    for( SCH_ITEM* item : existingScreen->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL*         symbol = static_cast<SCH_SYMBOL*>( item );
        SCH_SYMBOL_INSTANCE instance;

        if( symbol->GetInstance( instance, createdPath.Path(), true ) )
        {
            ++symbolsWithInstance;
            BOOST_CHECK( symbol->GetRef( &createdPath ).EndsWith( wxS( "?" ) ) );
        }
    }

    BOOST_CHECK_EQUAL( symbolsWithInstance, countSymbols( existingScreen ) );
}


BOOST_AUTO_TEST_CASE( CreateSheetLoadsExistingFile )
{
    LOCALE_IO                dummy;
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad_api_sheet_create_load" ) );

    wxFileName source( KI_TEST::GetEeschemaTestDataDir() );
    source.SetFullName( wxS( "issue13212_subsheet_2.kicad_sch" ) );
    wxFileName target( tempDir.ChildPathStr( wxS( "existing_child.kicad_sch" ) ) );
    BOOST_REQUIRE( wxCopyFile( source.GetFullPath(), target.GetFullPath() ) );

    SCHEMATIC*      model = loadSchematic( wxS( "issue13212" ) );
    API_HANDLER_SCH handler( m_context );
    BOOST_REQUIRE_GE( model->Hierarchy().size(), 4 );

    SCH_SCREEN* existingScreen = model->Hierarchy()[2].Last()->GetScreen();
    BOOST_REQUIRE( existingScreen );
    BOOST_REQUIRE_GT( countSymbols( existingScreen ), 0 );

    const KIID                    id;
    schematic::types::SheetSymbol sheet = makeSheetSymbol( id, wxS( "LoadedChild" ), target.GetFullPath() );
    BOOST_CHECK_EQUAL( createSheet( handler, *model, sheet ).code(), commands::ISC_OK );

    SCH_ITEM* created = model->Hierarchy().ResolveItem( id, nullptr, true );
    BOOST_REQUIRE( created );
    SCH_SHEET* createdSheet = static_cast<SCH_SHEET*>( created );

    BOOST_REQUIRE( createdSheet->GetScreen() != nullptr );
    BOOST_CHECK( createdSheet->GetScreen() != existingScreen );
    BOOST_CHECK_EQUAL( createdSheet->GetScreen()->GetFileName(), target.GetFullPath() );
    BOOST_CHECK_EQUAL( countSymbols( createdSheet->GetScreen() ), countSymbols( existingScreen ) );
}


BOOST_AUTO_TEST_CASE( CreateSheetSaveKeepsPopulatedChildFile )
{
    LOCALE_IO                dummy;
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad_api_sheet_save" ) );

    wxString dataDir = KI_TEST::GetEeschemaTestDataDir();

    for( const wxString& name : { wxS( "issue13212.kicad_sch" ), wxS( "issue13212_subsheet_1.kicad_sch" ),
                                  wxS( "issue13212_subsheet_2.kicad_sch" ) } )
    {
        wxFileName source( dataDir, name );
        BOOST_REQUIRE( wxCopyFile( source.GetFullPath(), tempDir.ChildPathStr( name ) ) );
    }

    const wxString rootPath = tempDir.ChildPathStr( wxS( "issue13212.kicad_sch" ) );
    const wxString childPath = tempDir.ChildPathStr( wxS( "issue13212_subsheet_2.kicad_sch" ) );

    SCHEMATIC*      model = loadSchematicFromRoot( rootPath );
    API_HANDLER_SCH handler( m_context );

    SCH_SCREEN* childScreen = nullptr;

    for( const SCH_SHEET_PATH& path : model->Hierarchy() )
    {
        if( path.Last()->GetScreen() && path.Last()->GetScreen()->GetFileName() == childPath )
        {
            childScreen = path.Last()->GetScreen();
            break;
        }
    }

    BOOST_REQUIRE( childScreen );
    const int childSymbols = countSymbols( childScreen );
    BOOST_REQUIRE_GT( childSymbols, 0 );

    ApiRequest beginRequest = makeBeginCommitRequest( *model );
    API_RESULT beginResult = handler.Handle( beginRequest );
    BOOST_REQUIRE( beginResult.has_value() );

    commands::BeginCommitResponse beginResponse;
    BOOST_REQUIRE( beginResult->message().UnpackTo( &beginResponse ) );

    const KIID                    id;
    schematic::types::SheetSymbol sheet =
            makeSheetSymbol( id, wxS( "SharedChild" ), wxS( "issue13212_subsheet_2.kicad_sch" ) );
    BOOST_CHECK_EQUAL( createSheet( handler, *model, sheet ).code(), commands::ISC_OK );

    commands::EndCommit endCommit;
    endCommit.mutable_id()->CopyFrom( beginResponse.id() );
    endCommit.set_action( commands::CMA_COMMIT );
    BOOST_REQUIRE( sendSchematicCommand( handler, *model, endCommit ).has_value() );

    std::set<SCH_SCREEN*> childScreens;

    for( const SCH_SHEET_PATH& path : model->Hierarchy() )
    {
        SCH_SCREEN* screen = path.Last()->GetScreen();

        if( screen && screen->GetFileName() == childPath )
            childScreens.insert( screen );
    }

    BOOST_CHECK_EQUAL( childScreens.size(), 1 );

    BOOST_REQUIRE( SCH_API_SAVE::SaveSchematic( *model, model->Project() ) );

    SCH_IO_KICAD_SEXPR io;
    auto               reloaded = std::make_unique<SCHEMATIC>( &model->Project() );
    SCH_SHEET*         reloadedRoot = nullptr;

    BOOST_REQUIRE_NO_THROW( reloadedRoot = io.LoadSchematicFile( childPath, reloaded.get() ) );
    BOOST_REQUIRE( reloadedRoot );
    BOOST_REQUIRE( reloadedRoot->GetScreen() );
    BOOST_CHECK_EQUAL( countSymbols( reloadedRoot->GetScreen() ), childSymbols );
}


BOOST_AUTO_TEST_CASE( RejectedSheetUpdateLeavesNoChanges )
{
    SCHEMATIC*      model = loadSchematic( wxS( "issue13212" ) );
    API_HANDLER_SCH handler( m_context );
    BOOST_REQUIRE_GE( model->Hierarchy().size(), 2 );
    SCH_SHEET_PATH child = model->Hierarchy()[1];
    SCH_SHEET*     original = child.Last();
    SCH_SHEET_PATH parent = child;
    parent.pop_back();
    const wxString originalName = original->GetName();
    const wxString originalPage = child.GetPageNumber();
    const wxString originalFilename = original->GetFileName();
    SCH_SCREEN*  originalScreen = original->GetScreen();
    BOOST_REQUIRE( originalScreen );

    schematic::types::SheetSymbol sheet;
    BOOST_REQUIRE( PackSheet( &sheet, original, parent ) );
    sheet.mutable_name_field()->mutable_text()->set_text( "RejectedName" );
    sheet.set_page_number( "999" );
    auto* field = sheet.add_user_fields();
    field->set_name( "Reference Suffix" );
    field->mutable_text()->set_text( "_M1" );
    auto* variant = sheet.mutable_variants()->add_variants();
    variant->set_name( "rejected-variant" );
    ( *variant->mutable_fields() )["Reference Suffix"] = "_M2";

    commands::UpdateItems command;
    *command.mutable_header()->mutable_document() = makeDocument( *model );
    BOOST_REQUIRE( command.add_items()->PackFrom( sheet ) );
    ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );
    API_RESULT result = handler.Handle( request );
    BOOST_REQUIRE( result.has_value() );

    commands::UpdateItemsResponse response;
    BOOST_REQUIRE( result->message().UnpackTo( &response ) );
    BOOST_REQUIRE_EQUAL( response.updated_items_size(), 1 );
    BOOST_CHECK_EQUAL( response.updated_items( 0 ).status().code(), commands::ISC_INVALID_DATA );
    BOOST_CHECK_EQUAL( original->GetName(), originalName );
    BOOST_CHECK_EQUAL( child.GetPageNumber(), originalPage );
    BOOST_CHECK( !model->HasVariant( wxS( "rejected-variant" ) ) );

    // Clearing the file of an existing sheet is also rejected and leaves the screen linked
    schematic::types::SheetSymbol clearFile;
    BOOST_REQUIRE( PackSheet( &clearFile, original, parent ) );
    clearFile.mutable_filename_field()->mutable_text()->set_text( "" );
    BOOST_CHECK_EQUAL( updateSheet( handler, *model, clearFile ).code(), commands::ISC_INVALID_DATA );
    BOOST_CHECK( original->GetScreen() == originalScreen );
    BOOST_CHECK_EQUAL( original->GetFileName(), originalFilename );
}


// The API carries no rule area instances, so an update must not wipe them
BOOST_AUTO_TEST_CASE( RuleAreaUpdateKeepsVariants )
{
    SCHEMATIC*      model = loadSchematic( wxS( "api_kitchen_sink" ) );
    API_HANDLER_SCH handler( m_context );
    SCH_SHEET_PATH  root = model->Hierarchy()[0];
    SCH_RULE_AREA*  area = nullptr;

    for( SCH_ITEM* item : root.LastScreen()->Items().OfType( SCH_RULE_AREA_T ) )
        area = static_cast<SCH_RULE_AREA*>( item );

    BOOST_REQUIRE( area );
    area->SetDNP( !area->GetDNP(), &root, wxS( "V1" ) );
    BOOST_REQUIRE( area->HasVariantDifferentials() );

    commands::UpdateItems command;
    *command.mutable_header()->mutable_document() = makeDocument( *model );
    area->Serialize( *command.add_items() );
    ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );
    API_RESULT result = handler.Handle( request );
    BOOST_REQUIRE( result.has_value() );

    commands::UpdateItemsResponse response;
    BOOST_REQUIRE( result->message().UnpackTo( &response ) );
    BOOST_REQUIRE_EQUAL( response.updated_items_size(), 1 );
    BOOST_CHECK_EQUAL( response.updated_items( 0 ).status().code(), commands::ISC_OK );
    BOOST_CHECK( area->GetDNP( &root, wxS( "V1" ) ) != area->GetDNP() );
}


BOOST_AUTO_TEST_CASE( SheetBatchKeepsValidItems )
{
    SCHEMATIC*            model = loadSchematic( wxS( "api_kitchen_sink" ) );
    API_HANDLER_SCH       handler( m_context );
    commands::CreateItems command;
    *command.mutable_header()->mutable_document() = makeDocument( *model );
    std::vector<KIID> ids( 3 );

    for( int i = 0; i < 3; ++i )
    {
        schematic::types::SheetSymbol sheet;
        sheet.mutable_id()->set_value( ids[i].AsStdString() );
        sheet.mutable_name_field()->mutable_text()->set_text( "Sheet" + std::to_string( i ) );
        sheet.mutable_filename_field()->mutable_text()->set_text( "batch" + std::to_string( i ) + ".kicad_sch" );
        sheet.set_page_number( std::to_string( 20 + i ) );
        auto* suffix = sheet.add_user_fields();
        suffix->set_name( "Reference Suffix" );
        suffix->mutable_text()->set_text( "_M1" );
        auto* field = sheet.add_user_fields();
        field->set_name( "Channel" );
        field->mutable_text()->set_text( "base" );
        auto* variant = sheet.mutable_variants()->add_variants();
        variant->set_name( "batch-variant-" + std::to_string( i ) );
        variant->set_dnp( true );
        ( *variant->mutable_fields() )["Channel"] = "override";

        if( i == 1 )
            ( *variant->mutable_fields() )["Reference Suffix"] = "_M2";

        BOOST_REQUIRE( command.add_items()->PackFrom( sheet ) );
    }

    ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );
    API_RESULT result = handler.Handle( request );
    BOOST_REQUIRE( result.has_value() );
    commands::CreateItemsResponse response;
    BOOST_REQUIRE( result->message().UnpackTo( &response ) );
    BOOST_REQUIRE_EQUAL( response.created_items_size(), 3 );
    BOOST_CHECK_EQUAL( response.status(), types::IRS_OK );

    SCH_SHEET_PATH parent = model->Hierarchy()[0];

    for( int i = 0; i < 3; ++i )
    {
        const wxString variantName = wxString::Format( wxS( "batch-variant-%d" ), i );
        auto*          sheet = dynamic_cast<SCH_SHEET*>( model->Hierarchy().ResolveItem( ids[i], nullptr, true ) );
        BOOST_CHECK_EQUAL( response.created_items( i ).status().code(),
                           i == 1 ? commands::ISC_INVALID_DATA : commands::ISC_OK );
        BOOST_CHECK_EQUAL( model->HasVariant( variantName ), i != 1 );

        if( i == 1 )
        {
            BOOST_CHECK( !sheet );
            continue;
        }

        BOOST_REQUIRE( sheet );
        BOOST_CHECK( sheet->GetDNP( &parent, variantName ) );
        BOOST_CHECK( sheet->GetFieldText( wxS( "Channel" ), &parent, variantName ) == wxS( "override" ) );
        schematic::types::SheetSymbol stored;
        BOOST_REQUIRE( PackSheet( &stored, sheet, parent ) );
        BOOST_CHECK_EQUAL( stored.page_number(), std::to_string( 20 + i ) );
    }
}


BOOST_AUTO_TEST_CASE( CustomPropertyCannotDuplicateSystemProperty )
{
    SCHEMATIC* schematic = loadSchematic( wxS( "api_kitchen_sink" ) );

    API_HANDLER_SCH handler( m_context );
    ApiRequest beginRequest = makeBeginCommitRequest( *schematic );
    BOOST_REQUIRE( handler.Handle( beginRequest ).has_value() );

    commands::CreateItems command;
    command.mutable_header()->mutable_document()->CopyFrom( makeDocument( *schematic ) );

    schematic::types::SchematicLine line;
    line.mutable_id()->set_value( "83618809-06d6-4cbe-ba0e-ec60fe58921c" );
    line.set_type( schematic::types::SchematicLineType::SLT_WIRE );
    line.add_custom_properties()->set_key( "linE Width" );
    line.add_custom_properties()->set_key( "start X" );

    BOOST_REQUIRE( command.add_items()->PackFrom( line ) );

    ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );

    API_RESULT result = handler.Handle( request );
    BOOST_REQUIRE( result.has_value() );

    commands::CreateItemsResponse response;
    BOOST_REQUIRE( result->message().UnpackTo( &response ) );
    BOOST_REQUIRE_EQUAL( response.created_items_size(), 1 );

    const commands::ItemStatus& status = response.created_items( 0 ).status();

    // Should be rejected; duplicates built in property
    BOOST_CHECK_EQUAL( status.code(), kiapi::common::commands::ItemStatusCode::ISC_INVALID_DATA );
    BOOST_CHECK_NE( status.error_message().find( "Invalid custom properties" ), std::string::npos );
}


BOOST_AUTO_TEST_CASE( SymbolFieldTakesPrecedenceOverCustomProperty )
{
    SCHEMATIC* schematic = loadSchematic( wxS( "api_kitchen_sink" ) );

    API_HANDLER_SCH handler( m_context );
    ApiRequest beginRequest = makeBeginCommitRequest( *schematic );
    BOOST_REQUIRE( handler.Handle( beginRequest ).has_value() );

    commands::CreateItems command;
    command.mutable_header()->mutable_document()->CopyFrom( makeDocument( *schematic ) );

    schematic::types::SchematicSymbolInstance symbol;
    symbol.mutable_id()->set_value( "f8688bac-2fcb-4184-ab0e-0cf46a139c43" );
    symbol.mutable_transform()->set_orientation( schematic::types::SchematicSymbolOrientation::SSO_0 );

    symbol.mutable_definition()->mutable_id()->set_entry_name( "R" );

    schematic::types::SchematicField* field = symbol.add_user_fields();
    field->set_name( "MPN" );
    field->mutable_text()->set_text( "123" );

    types::CustomProperty* prop = symbol.add_custom_properties();
    prop->set_key( "MPN" );
    prop->set_value( "456" );

    BOOST_REQUIRE( command.add_items()->PackFrom( symbol ) );

    ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );

    API_RESULT result = handler.Handle( request );
    BOOST_REQUIRE( result.has_value() );

    commands::CreateItemsResponse response;
    BOOST_REQUIRE( result->message().UnpackTo( &response ) );
    BOOST_REQUIRE_EQUAL( response.created_items_size(), 1 );

    const commands::ItemStatus& status = response.created_items( 0 ).status();

    // The field takes precedence: a custom property duplicating a field name is rejected.
    BOOST_CHECK_EQUAL( status.code(), kiapi::common::commands::ItemStatusCode::ISC_INVALID_DATA );
    BOOST_CHECK_NE( status.error_message().find( "MPN" ), std::string::npos );
}

BOOST_AUTO_TEST_CASE( NetlistRebuildsSelectedConnectivityAndFiltersNativeItems )
{
    auto& enabled = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() ).m_ConnectivityEngine;
    SCOPED_SET_RESET restore( enabled, false );
    SCHEMATIC* model = loadSchematic( wxS( "net_chains_four_nets_labeled" ) );
    const auto path = model->Hierarchy().front();
    SCH_LABEL* label = nullptr;

    for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_LABEL_T ) )
    {
        if( static_cast<SCH_LABEL*>( item )->GetText() == wxS( "SIG" ) )
            label = static_cast<SCH_LABEL*>( item );
    }

    BOOST_REQUIRE( label );
    API_HANDLER_SCH handler( m_context );

    for( bool published : { false, true } )
    {
        BOOST_TEST_CONTEXT( "published=" << published )
        {
            enabled = published;
            const wxString name = published ? wxS( "PUBLISHED_API" ) : wxS( "LEGACY_API" );
            label->SetText( name );

            // Only the engine handler rebuilds; legacy answers from the graph the editor keeps current
            if( published )
                model->ConnectionGraph()->Reset();
            else
                model->RebuildConnectivity();

            for( bool filtered : { false, true } )
            {
                kiapi::schematic::commands::GetSchematicNetlist command;
                *command.mutable_document() = makeDocument( *model );

                if( filtered )
                    command.add_types( kiapi::common::types::KOT_SCH_LABEL );

                ApiRequest request;
                request.mutable_header()->set_client_name( "kicad.qa" );
                BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );
                API_RESULT result = handler.Handle( request );
                BOOST_REQUIRE( result.has_value() );
                kiapi::schematic::commands::SchematicNetlistResponse response;
                BOOST_REQUIRE( result->message().UnpackTo( &response ) );
                std::set<std::string> items;

                for( const auto& net : response.nets() )
                {
                    if( net.name() != ( wxS( "/" ) + name ).ToStdString() )
                        continue;

                    for( const auto& sheet : net.sheets() )
                    {
                        for( const auto& item : sheet.items() )
                            items.insert( item.value() );
                    }
                }

                BOOST_CHECK( items.contains( label->m_Uuid.AsStdString() ) );

                if( filtered )
                    BOOST_CHECK_EQUAL( items.size(), 1 );
                else
                    BOOST_CHECK_GT( items.size(), 1 );
            }
        }
    }
}

BOOST_AUTO_TEST_CASE( NetlistPreservesNativeHierarchyMembershipAndExcludesBuses )
{
    auto& enabled = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() ).m_ConnectivityEngine;
    SCOPED_SET_RESET restore( enabled, false );
    SCHEMATIC* model = loadSchematic( wxS( "netlists/hierarchy_aliases/hierarchy_aliases" ) );
    auto* root = model->Hierarchy().front().LastScreen();
    auto labels = root->Items().OfType( SCH_LABEL_T );
    BOOST_REQUIRE( labels.begin() != labels.end() );
    auto* unusedBus = static_cast<SCH_LABEL*>( ( *labels.begin() )->Clone() );
    const_cast<KIID&>( unusedBus->m_Uuid ) = KIID();
    unusedBus->SetText( wxS( "API_UNUSED[0..1]" ) );
    unusedBus->SetPosition( VECTOR2I( 0, 0 ) );
    root->Append( unusedBus );
    SCH_LINE* undriven = nullptr;

    for( SCH_ITEM* item : root->Items().OfType( SCH_LINE_T ) )
    {
        auto* line = static_cast<SCH_LINE*>( item );

        if( line->IsWire() )
        {
            undriven = static_cast<SCH_LINE*>( line->Clone() );
            break;
        }
    }

    BOOST_REQUIRE( undriven );
    const_cast<KIID&>( undriven->m_Uuid ) = KIID();
    undriven->Move( VECTOR2I( -1000000, -1000000 ) - undriven->GetStartPoint() );
    root->Append( undriven );
    API_HANDLER_SCH handler( m_context );
    using CONTENTS = std::map<std::string, std::map<std::vector<std::string>, std::set<std::string>>>;

    for( bool filtered : { false, true } )
    {
        CONTENTS expected;

        for( bool published : { false, true } )
        {
            BOOST_TEST_CONTEXT( "published=" << published << " filtered=" << filtered )
            {
                enabled = published;

                // Only the engine handler rebuilds; legacy answers from the graph the editor keeps current
                if( published )
                    model->ConnectionGraph()->Reset();
                else
                    model->RebuildConnectivity();

                kiapi::schematic::commands::GetSchematicNetlist command;
                *command.mutable_document() = makeDocument( *model );

                if( filtered )
                    command.add_types( kiapi::common::types::KOT_SCH_PIN );

                ApiRequest request;
                request.mutable_header()->set_client_name( "kicad.qa" );
                BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );
                API_RESULT result = handler.Handle( request );
                BOOST_REQUIRE( result.has_value() );
                kiapi::schematic::commands::SchematicNetlistResponse response;
                BOOST_REQUIRE( result->message().UnpackTo( &response ) );
                CONTENTS actual;
                size_t nestedItems = 0;

                for( const auto& net : response.nets() )
                {
                    BOOST_CHECK_GT( net.sheets_size(), 0 );
                    BOOST_CHECK( net.name().find( '{' ) == std::string::npos );
                    BOOST_CHECK( net.name().find( "API_UNUSED" ) == std::string::npos );

                    for( const auto& sheet : net.sheets() )
                    {
                        std::vector<std::string> path;

                        for( const auto& id : sheet.path().path() )
                            path.push_back( id.value() );

                        auto& items = actual[net.name()][path];

                        for( const auto& item : sheet.items() )
                        {
                            BOOST_CHECK_NE( item.value(), undriven->m_Uuid.AsStdString() );
                            items.insert( item.value() );
                        }

                        if( path.size() > 2 )
                            nestedItems += items.size();
                    }
                }

                BOOST_CHECK( actual.contains( "/S0.BOOT.SDA" ) );
                BOOST_CHECK( actual.contains( "/S1.BOOT.SDA" ) );
                BOOST_CHECK_GT( nestedItems, 0 );

                if( published )
                {
                    BOOST_CHECK( actual == expected );
                }
                else
                {
                    expected = std::move( actual );
                }
            }
        }
    }
}

BOOST_AUTO_TEST_CASE( NetlistReportsRebuildFailureAndAllowsRetry )
{
    struct FAILING_LABEL : SCH_LABEL
    {
        explicit FAILING_LABEL( const SCH_LABEL& source ) : SCH_LABEL( source ) {}

        wxString GetShownText( const SCH_SHEET_PATH* path, RESOLUTION_CONTEXT context, int depth = 0 ) const override
        {
            if( fail )
                throw std::runtime_error( "Native label extraction failed" );

            return SCH_LABEL::GetShownText( path, context, depth );
        }

        bool fail = false;
    };

    auto& enabled = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() ).m_ConnectivityEngine;
    SCOPED_SET_RESET restore( enabled, false );
    SCHEMATIC* model = loadSchematic( wxS( "net_chains_four_nets_labeled" ) );
    auto* screen = model->Hierarchy().front().LastScreen();
    auto labels = screen->Items().OfType( SCH_LABEL_T );
    BOOST_REQUIRE( labels.begin() != labels.end() );
    auto* original = static_cast<SCH_LABEL*>( *labels.begin() );
    auto* replacement = new FAILING_LABEL( *original );
    screen->Remove( original );
    delete original;
    screen->Append( replacement );
    model->ConnectionGraph()->Reset();
    replacement->fail = true;
    enabled = true;
    API_HANDLER_SCH handler( m_context );
    kiapi::schematic::commands::GetSchematicNetlist command;
    *command.mutable_document() = makeDocument( *model );
    ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );
    API_RESULT result = handler.Handle( request );
    BOOST_REQUIRE( !result.has_value() );
    BOOST_CHECK_EQUAL( result.error().status(), ApiStatusCode::AS_UNKNOWN );
    BOOST_CHECK_EQUAL( result.error().error_message(), "Native label extraction failed" );
    replacement->fail = false;
    result = handler.Handle( request );
    BOOST_REQUIRE( result.has_value() );
    kiapi::schematic::commands::SchematicNetlistResponse response;
    BOOST_REQUIRE( result->message().UnpackTo( &response ) );
    BOOST_CHECK_GT( response.nets_size(), 0 );
}


BOOST_AUTO_TEST_CASE( StartErcTaskCompletesWithResults )
{
    SCHEMATIC* schematic = loadSchematic( wxS( "NoConnectOnPin" ) );

    API_HANDLER_SCH handler( m_context );

    kiapi::common::ApiRequest startRequest = makeStartErcTaskRequest( *schematic );
    API_RESULT start = handler.Handle( startRequest );
    BOOST_REQUIRE( start.has_value() );

    kiapi::common::tasks::StartTaskResponse startResponse;
    BOOST_REQUIRE( start->message().UnpackTo( &startResponse ) );
    BOOST_REQUIRE( !startResponse.token().value().empty() );

    API_TASK_SCHEDULER::Instance().Pump();

    auto status = API_TASK_SCHEDULER::Instance().GetStatus( startResponse.token().value() );
    BOOST_REQUIRE( status.has_value() );
    BOOST_CHECK_EQUAL( status->state(), kiapi::common::tasks::TS_COMPLETED );

    kiapi::common::ApiRequest resultRequest = makeGetErcTaskResultRequest( startResponse.token().value() );
    API_RESULT result = handler.Handle( resultRequest );
    BOOST_REQUIRE( result.has_value() );

    kiapi::schematic::tasks::ErcTaskResult ercResult;
    BOOST_REQUIRE( result->message().UnpackTo( &ercResult ) );

    BOOST_CHECK_GT( ercResult.violations_size(), 0 );
    BOOST_CHECK_EQUAL( ercResult.excluded_count(), 0 );

    BOOST_CHECK_GT( ercResult.ignored_count(), 0 );

    int markerCount = 0;
    SCH_SCREENS screens( schematic->Root() );

    for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
    {
        for( SCH_ITEM* item : screen->Items() )
        {
            if( item->Type() == SCH_MARKER_T )
                ++markerCount;
        }
    }

    BOOST_CHECK_EQUAL( markerCount, ercResult.violations_size() );

    for( const kiapi::schematic::ErcMarker& violation : ercResult.violations() )
    {
        BOOST_CHECK( !violation.description().empty() );
        BOOST_CHECK( violation.error_type() != kiapi::schematic::ErcErrorType::ERCET_UNKNOWN );
    }
}


BOOST_AUTO_TEST_CASE( StartErcTaskWhileRunningIsRejected )
{
    SCHEMATIC* schematic = loadSchematic( wxS( "NoConnectOnPin" ) );

    API_HANDLER_SCH handler( m_context );

    kiapi::common::ApiRequest startRequest = makeStartErcTaskRequest( *schematic );
    API_RESULT start = handler.Handle( startRequest );
    BOOST_REQUIRE( start.has_value() );

    kiapi::common::tasks::StartTaskResponse startResponse;
    BOOST_REQUIRE( start->message().UnpackTo( &startResponse ) );
    BOOST_REQUIRE( !startResponse.token().value().empty() );

    // The ERC run event has not been pumped, so the task is still running
    kiapi::common::ApiRequest secondRequest = makeStartErcTaskRequest( *schematic );
    API_RESULT second = handler.Handle( secondRequest );
    BOOST_REQUIRE( !second.has_value() );
    BOOST_CHECK_EQUAL( second.error().status(), kiapi::common::ApiStatusCode::AS_BUSY );

    kiapi::common::ApiRequest runningRequest = makeGetErcTaskResultRequest( startResponse.token().value() );
    API_RESULT runningResult = handler.Handle( runningRequest );
    BOOST_REQUIRE( !runningResult.has_value() );
    BOOST_CHECK_EQUAL( runningResult.error().status(), kiapi::common::ApiStatusCode::AS_BUSY );

    API_TASK_SCHEDULER::Instance().Pump();

    kiapi::common::ApiRequest finishedRequest =
            makeGetErcTaskResultRequest( startResponse.token().value() );
    API_RESULT finishedResult = handler.Handle( finishedRequest );
    BOOST_REQUIRE( finishedResult.has_value() );
}


BOOST_AUTO_TEST_CASE( GetErcTaskResultRejectsUnknownToken )
{
    loadSchematic( wxS( "NoConnectOnPin" ) );

    API_HANDLER_SCH handler( m_context );

    kiapi::common::ApiRequest request = makeGetErcTaskResultRequest( "deadbeef-0000-0000-0000-000000000000" );
    API_RESULT result = handler.Handle( request );

    BOOST_REQUIRE( !result.has_value() );
    BOOST_CHECK_EQUAL( result.error().status(), kiapi::common::ApiStatusCode::AS_BAD_REQUEST );
}

BOOST_AUTO_TEST_SUITE_END()
