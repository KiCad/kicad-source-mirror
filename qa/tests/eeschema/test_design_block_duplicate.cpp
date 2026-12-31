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
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file test_design_block_duplicate.cpp
 * Test for issue #22060: Multiple identical design blocks break connections
 *
 * When placing multiple instances of the same design block in the same sheet,
 * connections should be preserved after save/reload. This test verifies that
 * groups and their members maintain correct associations.
 */

#include <boost/test/unit_test.hpp>
#include <eeschema_test_utils.h>

#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_group.h>
#include <sch_line.h>
#include <sch_junction.h>
#include <sch_pin.h>
#include <sch_sheet_path.h>
#include <sch_symbol.h>
#include <lib_symbol.h>
#include <sch_edit_frame.h>
#include <eeschema_helpers.h>
#include <tool/tool_manager.h>
#include <schematic.h>
#include <kiid.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <wx/filename.h>
#include <wx/stdpaths.h>


struct DESIGN_BLOCK_FIXTURE
{
    DESIGN_BLOCK_FIXTURE() :
            m_settingsManager()
    {
        wxString tempDir = wxStandardPaths::Get().GetTempDir();
        wxString projectPath = tempDir + wxFileName::GetPathSeparator()
                               + wxT( "test_design_block.kicad_pro" );
        m_tempFiles.push_back( projectPath );

        m_settingsManager.LoadProject( projectPath.ToStdString() );
        m_schematic = std::make_unique<SCHEMATIC>( nullptr );
        m_project = &m_settingsManager.Prj();
        m_schematic->SetProject( m_project );
    }

    ~DESIGN_BLOCK_FIXTURE()
    {
        for( const wxString& file : m_tempFiles )
        {
            if( wxFileExists( file ) )
                wxRemoveFile( file );
        }

        m_schematic.reset();
    }

    wxString GetTempFileName( const wxString& aPrefix )
    {
        wxString tempDir = wxStandardPaths::Get().GetTempDir();
        wxString fileName = wxFileName::CreateTempFileName(
                tempDir + wxFileName::GetPathSeparator() + aPrefix );
        m_tempFiles.push_back( fileName );
        return fileName;
    }

    /**
     * Create a simple design block content: a wire and junction in a group
     */
    void CreateDesignBlockContent( SCH_SCREEN* aScreen, SCH_GROUP** aOutGroup,
                                   const VECTOR2I& aOffset )
    {
        // Create a wire
        SCH_LINE* wire = new SCH_LINE( aOffset + VECTOR2I( 0, 0 ), LAYER_WIRE );
        wire->SetEndPoint( aOffset + VECTOR2I( 1000000, 0 ) ); // 10mm wire
        aScreen->Append( wire );

        // Create a junction at the wire endpoint
        SCH_JUNCTION* junction = new SCH_JUNCTION( aOffset + VECTOR2I( 1000000, 0 ) );
        aScreen->Append( junction );

        // Create a group containing both items
        SCH_GROUP* group = new SCH_GROUP( aScreen );
        group->SetName( "DesignBlock" );
        group->AddItem( wire );
        group->AddItem( junction );
        aScreen->Append( group );

        if( aOutGroup )
            *aOutGroup = group;
    }

    SETTINGS_MANAGER m_settingsManager;
    std::unique_ptr<SCHEMATIC> m_schematic;
    PROJECT* m_project;
    std::vector<wxString> m_tempFiles;
};


BOOST_FIXTURE_TEST_SUITE( DesignBlockDuplicate, DESIGN_BLOCK_FIXTURE )


/**
 * Test that multiple design block instances maintain correct group membership after save/reload
 * This is a regression test for issue #22060
 */
BOOST_AUTO_TEST_CASE( TestMultipleDesignBlocksGroupIntegrity )
{
    // Create a simple schematic
    m_schematic->CreateDefaultScreens();

    std::vector<SCH_SHEET*> topSheets = m_schematic->GetTopLevelSheets();
    BOOST_REQUIRE( !topSheets.empty() );

    SCH_SCREEN* screen = topSheets[0]->GetScreen();
    BOOST_REQUIRE( screen != nullptr );

    screen->SetFileName( "test_design_block.kicad_sch" );

    // Create first "design block" instance
    SCH_GROUP* group1 = nullptr;
    CreateDesignBlockContent( screen, &group1, VECTOR2I( 0, 0 ) );
    BOOST_REQUIRE( group1 != nullptr );

    KIID group1Uuid = group1->m_Uuid;
    size_t group1MemberCount = group1->GetItems().size();
    BOOST_CHECK_EQUAL( group1MemberCount, 2 ); // Wire + junction

    // Create second "design block" instance at a different position
    SCH_GROUP* group2 = nullptr;
    CreateDesignBlockContent( screen, &group2, VECTOR2I( 5000000, 0 ) ); // 50mm offset
    BOOST_REQUIRE( group2 != nullptr );

    KIID group2Uuid = group2->m_Uuid;
    size_t group2MemberCount = group2->GetItems().size();
    BOOST_CHECK_EQUAL( group2MemberCount, 2 ); // Wire + junction

    // Verify both groups exist and are distinct
    BOOST_CHECK( group1Uuid != group2Uuid );

    // Count total groups before save
    int groupCountBefore = 0;

    for( SCH_ITEM* item : screen->Items().OfType( SCH_GROUP_T ) )
    {
        groupCountBefore++;
        SCH_GROUP* group = static_cast<SCH_GROUP*>( item );
        BOOST_TEST_MESSAGE( "Group before save: " << group->GetName().ToStdString()
                            << " UUID: " << group->m_Uuid.AsString().ToStdString()
                            << " Members: " << group->GetItems().size() );
    }

    BOOST_CHECK_EQUAL( groupCountBefore, 2 );

    // Save the schematic
    wxString fileName = GetTempFileName( "test_design_block" );
    fileName += ".kicad_sch";
    m_tempFiles.push_back( fileName );

    SCH_IO_KICAD_SEXPR io;
    BOOST_CHECK_NO_THROW( io.SaveSchematicFile( fileName, topSheets[0], m_schematic.get() ) );
    BOOST_CHECK( wxFileExists( fileName ) );

    // Reset and reload
    m_schematic->Reset();
    SCH_SHEET* defaultSheet = m_schematic->GetTopLevelSheet( 0 );
    SCH_SHEET* loadedSheet = nullptr;

    BOOST_CHECK_NO_THROW( loadedSheet = io.LoadSchematicFile( fileName, m_schematic.get() ) );
    BOOST_REQUIRE( loadedSheet != nullptr );

    m_schematic->AddTopLevelSheet( loadedSheet );
    m_schematic->RemoveTopLevelSheet( defaultSheet );
    delete defaultSheet;

    SCH_SCREEN* loadedScreen = loadedSheet->GetScreen();
    BOOST_REQUIRE( loadedScreen != nullptr );

    // Verify groups after reload
    int groupCountAfter = 0;
    int totalMembersAfter = 0;

    for( SCH_ITEM* item : loadedScreen->Items().OfType( SCH_GROUP_T ) )
    {
        groupCountAfter++;
        SCH_GROUP* group = static_cast<SCH_GROUP*>( item );

        BOOST_TEST_MESSAGE( "Group after load: " << group->GetName().ToStdString()
                            << " UUID: " << group->m_Uuid.AsString().ToStdString()
                            << " Members: " << group->GetItems().size() );

        // Each group should still have exactly 2 members
        BOOST_CHECK_EQUAL( group->GetItems().size(), 2 );
        totalMembersAfter += group->GetItems().size();

        // Verify members are actual items on the screen
        for( EDA_ITEM* member : group->GetItems() )
        {
            bool found = false;

            for( SCH_ITEM* screenItem : loadedScreen->Items() )
            {
                if( screenItem == member )
                {
                    found = true;
                    break;
                }
            }

            BOOST_CHECK_MESSAGE( found, "Group member should exist on screen" );
        }
    }

    // CRITICAL: We should have 2 groups, each with 2 members
    BOOST_CHECK_EQUAL( groupCountAfter, 2 );
    BOOST_CHECK_EQUAL( totalMembersAfter, 4 );

    BOOST_TEST_MESSAGE( "Test passed: Groups maintained integrity after save/reload" );
}


/**
 * Test that ReplaceDuplicateTimeStamps correctly handles ALL item types
 * (wires, junctions, groups), not just hierarchical items (symbols, sheets, labels).
 * This is the core fix for issue #22060.
 */
BOOST_AUTO_TEST_CASE( TestDesignBlockDuplicateUuidHandling )
{
    m_schematic->CreateDefaultScreens();

    std::vector<SCH_SHEET*> topSheets = m_schematic->GetTopLevelSheets();
    BOOST_REQUIRE( !topSheets.empty() );

    SCH_SCREEN* mainScreen = topSheets[0]->GetScreen();
    BOOST_REQUIRE( mainScreen != nullptr );
    mainScreen->SetFileName( "test_duplicate_uuid.kicad_sch" );

    // To properly simulate design block placement, we simulate what happens when
    // the same design block file is loaded twice: groups are created pointing to
    // the items they were loaded with, then items are moved to the target screen.
    //
    // We'll create two sets of items with the SAME UUIDs (as if loaded from
    // the same design block file), with groups properly pointing to their own items.

    // Fixed UUIDs to simulate loading from same source file
    KIID wireUuid1( "11111111-1111-1111-1111-111111111111" );
    KIID junctionUuid1( "22222222-2222-2222-2222-222222222222" );
    KIID groupUuid1( "33333333-3333-3333-3333-333333333333" );

    // First "design block placement" - create items at origin
    SCH_LINE* wire1 = new SCH_LINE( VECTOR2I( 0, 0 ), LAYER_WIRE );
    wire1->SetEndPoint( VECTOR2I( 1000000, 0 ) );
    const_cast<KIID&>( wire1->m_Uuid ) = wireUuid1;
    mainScreen->Append( wire1 );

    SCH_JUNCTION* junction1 = new SCH_JUNCTION( VECTOR2I( 1000000, 0 ) );
    const_cast<KIID&>( junction1->m_Uuid ) = junctionUuid1;
    mainScreen->Append( junction1 );

    SCH_GROUP* group1 = new SCH_GROUP( mainScreen );
    group1->SetName( "DesignBlock" );
    const_cast<KIID&>( group1->m_Uuid ) = groupUuid1;
    group1->AddItem( wire1 );
    group1->AddItem( junction1 );
    mainScreen->Append( group1 );

    // Second "design block placement" - create items at offset with SAME UUIDs
    // (simulating loading same design block file again)
    SCH_LINE* wire2 = new SCH_LINE( VECTOR2I( 5000000, 0 ), LAYER_WIRE );
    wire2->SetEndPoint( VECTOR2I( 6000000, 0 ) );
    const_cast<KIID&>( wire2->m_Uuid ) = wireUuid1;  // SAME UUID!
    mainScreen->Append( wire2 );

    SCH_JUNCTION* junction2 = new SCH_JUNCTION( VECTOR2I( 6000000, 0 ) );
    const_cast<KIID&>( junction2->m_Uuid ) = junctionUuid1;  // SAME UUID!
    mainScreen->Append( junction2 );

    SCH_GROUP* group2 = new SCH_GROUP( mainScreen );
    group2->SetName( "DesignBlock" );
    const_cast<KIID&>( group2->m_Uuid ) = groupUuid1;  // SAME UUID!
    group2->AddItem( wire2 );  // Points to wire2, not wire1
    group2->AddItem( junction2 );  // Points to junction2, not junction1
    mainScreen->Append( group2 );

    // Verify we have duplicate UUIDs
    std::map<KIID, int> uuidCounts;

    for( SCH_ITEM* item : mainScreen->Items() )
        uuidCounts[item->m_Uuid]++;

    int duplicatesFound = 0;

    for( const auto& pair : uuidCounts )
    {
        if( pair.second > 1 )
        {
            duplicatesFound += pair.second - 1;
            BOOST_TEST_MESSAGE( "Found duplicate UUID: " << pair.first.AsString().ToStdString()
                                << " count: " << pair.second );
        }
    }

    // Should have 3 duplicate pairs: wire, junction, group
    BOOST_CHECK_EQUAL( duplicatesFound, 3 );

    // This is the critical test: ReplaceDuplicateTimeStamps should now handle
    // ALL item types, not just hierarchical items
    SCH_SCREENS screens( topSheets[0] );
    int replaced = screens.ReplaceDuplicateTimeStamps();

    BOOST_TEST_MESSAGE( "ReplaceDuplicateTimeStamps replaced: " << replaced );

    // Should replace exactly 3 items (one from each duplicate pair)
    BOOST_CHECK_EQUAL( replaced, 3 );

    // Verify UUIDs are now unique
    uuidCounts.clear();

    for( SCH_ITEM* item : mainScreen->Items() )
        uuidCounts[item->m_Uuid]++;

    for( const auto& pair : uuidCounts )
    {
        BOOST_CHECK_MESSAGE( pair.second == 1,
                             "UUID should be unique after ReplaceDuplicateTimeStamps: "
                             << pair.first.AsString().ToStdString() );
    }

    // Verify both groups still have their correct members
    int groupCount = 0;

    for( SCH_ITEM* item : mainScreen->Items().OfType( SCH_GROUP_T ) )
    {
        groupCount++;
        SCH_GROUP* group = static_cast<SCH_GROUP*>( item );

        BOOST_TEST_MESSAGE( "Group: " << group->GetName().ToStdString()
                            << " UUID: " << group->m_Uuid.AsString().ToStdString()
                            << " Members: " << group->GetItems().size() );

        // Each group should have exactly 2 members
        BOOST_CHECK_EQUAL( group->GetItems().size(), 2 );

        // Verify all members are on the screen
        for( EDA_ITEM* member : group->GetItems() )
        {
            bool memberOnScreen = false;

            for( SCH_ITEM* screenItem : mainScreen->Items() )
            {
                if( screenItem == member )
                {
                    memberOnScreen = true;
                    break;
                }
            }

            BOOST_CHECK_MESSAGE( memberOnScreen,
                                 "Group member should be on screen. Member UUID: "
                                 << member->m_Uuid.AsString().ToStdString() );
        }
    }

    BOOST_CHECK_EQUAL( groupCount, 2 );

    // Save and reload to test full round-trip
    wxString fileName = GetTempFileName( "test_dup_uuid" );
    fileName += ".kicad_sch";
    m_tempFiles.push_back( fileName );

    SCH_IO_KICAD_SEXPR io;
    BOOST_CHECK_NO_THROW( io.SaveSchematicFile( fileName, topSheets[0], m_schematic.get() ) );

    m_schematic->Reset();
    SCH_SHEET* defaultSheet = m_schematic->GetTopLevelSheet( 0 );
    SCH_SHEET* loadedSheet = io.LoadSchematicFile( fileName, m_schematic.get() );
    BOOST_REQUIRE( loadedSheet != nullptr );

    m_schematic->AddTopLevelSheet( loadedSheet );
    m_schematic->RemoveTopLevelSheet( defaultSheet );
    delete defaultSheet;

    SCH_SCREEN* loadedScreen = loadedSheet->GetScreen();

    // Verify groups after reload - each should have 2 members
    groupCount = 0;
    int membersWithValidPointers = 0;

    for( SCH_ITEM* item : loadedScreen->Items().OfType( SCH_GROUP_T ) )
    {
        groupCount++;
        SCH_GROUP* group = static_cast<SCH_GROUP*>( item );

        BOOST_TEST_MESSAGE( "Loaded group: " << group->GetName().ToStdString()
                            << " Members: " << group->GetItems().size() );

        // CRITICAL CHECK: Each group should have 2 members after reload
        BOOST_CHECK_EQUAL( group->GetItems().size(), 2 );

        for( EDA_ITEM* member : group->GetItems() )
        {
            bool memberOnScreen = false;

            for( SCH_ITEM* screenItem : loadedScreen->Items() )
            {
                if( screenItem == member )
                {
                    memberOnScreen = true;
                    membersWithValidPointers++;
                    break;
                }
            }

            BOOST_CHECK_MESSAGE( memberOnScreen,
                                 "Loaded group member should be on screen" );
        }
    }

    BOOST_CHECK_EQUAL( groupCount, 2 );
    BOOST_CHECK_EQUAL( membersWithValidPointers, 4 ); // 2 groups * 2 members each

    BOOST_TEST_MESSAGE( "Test passed: Duplicate UUIDs correctly handled and groups preserved" );
}


/**
 * Test that loading a design block twice renews only the UUIDs of the second copy.
 */
BOOST_AUTO_TEST_CASE( TestDesignBlockLoadedTwice )
{
    m_schematic->CreateDefaultScreens();

    SCH_SHEET*  root = m_schematic->GetTopLevelSheet( 0 );
    LIB_SYMBOL* libSymbol = new LIB_SYMBOL( wxS( "TestPart" ) );
    SCH_PIN*    libPin = new SCH_PIN( libSymbol );
    libPin->SetNumber( wxS( "1" ) );
    libPin->SetType( ELECTRICAL_PINTYPE::PT_PASSIVE );
    libSymbol->AddDrawItem( libPin );

    SCH_SYMBOL source;
    source.SetLibSymbol( libSymbol );

    SCH_SYMBOL nestedSource;
    nestedSource.SetLibSymbol( new LIB_SYMBOL( *libSymbol ) );

    const KIID nestedUuid;

    struct COPY
    {
        SCH_SYMBOL* symbol;
        SCH_PIN*    pin;
        SCH_SHEET*  nested;
        SCH_SYMBOL* nestedSymbol;
    };

    auto addSymbol = []( const SCH_SYMBOL& aSource, SCH_SCREEN* aScreen, const VECTOR2I& aPos )
    {
        SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( aSource.Clone() );
        symbol->SetParent( aScreen );
        symbol->SetPosition( aPos );
        aScreen->Append( symbol );
        return symbol;
    };

    auto addBlock = [&]( SCH_SHEET* aSheet, const VECTOR2I& aPos )
    {
        COPY copy;
        copy.symbol = addSymbol( source, aSheet->GetScreen(), aPos );
        copy.pin = copy.symbol->GetGraphicalPins( ALL_UNITS, ALL_BODY_STYLES ).at( 0 );

        SCH_LINE* wire = new SCH_LINE( copy.pin->GetPosition(), LAYER_WIRE );
        wire->SetEndPoint( wire->GetStartPoint() + VECTOR2I( 1000000, 0 ) );
        aSheet->GetScreen()->Append( wire );

        copy.nested = new SCH_SHEET( aSheet );
        const_cast<KIID&>( copy.nested->m_Uuid ) = nestedUuid;
        copy.nested->SetFileName( wxS( "nested.kicad_sch" ) );
        copy.nested->SetScreen( new SCH_SCREEN( m_schematic.get() ) );
        copy.nestedSymbol = addSymbol( nestedSource, copy.nested->GetScreen(), VECTOR2I( 0, 0 ) );
        aSheet->GetScreen()->Append( copy.nested );
        return copy;
    };

    SCH_SHEET loadedSheet( m_schematic.get() );
    loadedSheet.SetFileName( wxS( "block.kicad_sch" ) );
    loadedSheet.SetScreen( new SCH_SCREEN( m_schematic.get() ) );

    COPY placed = addBlock( root, VECTOR2I( 0, 0 ) );
    COPY loaded = addBlock( &loadedSheet, VECTOR2I( 5000000, 0 ) );

    const KIID symbolUuid = placed.symbol->m_Uuid;
    const KIID pinUuid = placed.pin->m_Uuid;

    BOOST_REQUIRE( loaded.symbol->m_Uuid == symbolUuid );
    BOOST_REQUIRE( loaded.pin->m_Uuid == pinUuid );

    // R7 is the reference for this sheet. R1 belongs to another one.
    KIID_PATH otherPath( wxS( "/" ) + KIID().AsString() + wxS( "/" ) + KIID().AsString() );
    KIID_PATH sourcePath( wxS( "/" ) + KIID().AsString() + wxS( "/" ) + nestedUuid.AsString() );
    loaded.nestedSymbol->AddHierarchicalReference( otherPath, wxS( "R1" ), 1 );
    loaded.nestedSymbol->AddHierarchicalReference( sourcePath, wxS( "R7" ), 1 );

    SCH_SHEET_PATH parentPath;
    parentPath.push_back( root );

    // These are the steps of loadSheetFromFile().
    SCH_SHEET_LIST loadedSheets( &loadedSheet );
    SCH_SCREENS    screens( root );
    screens.AddScreens( &loadedSheet );
    screens.ReplaceDuplicateTimeStamps();
    loadedSheets.AddNewSymbolInstances( parentPath, wxS( "test" ) );

    BOOST_CHECK( placed.symbol->m_Uuid == symbolUuid );
    BOOST_CHECK( placed.pin->m_Uuid == pinUuid );
    BOOST_CHECK( placed.nested->m_Uuid == nestedUuid );

    BOOST_CHECK( loaded.symbol->m_Uuid != symbolUuid );
    BOOST_CHECK( loaded.pin->m_Uuid != pinUuid );
    BOOST_CHECK( loaded.nested->m_Uuid != nestedUuid );

    SCH_SHEET_PATH nestedPath( parentPath );
    nestedPath.push_back( &loadedSheet );
    nestedPath.push_back( loaded.nested );

    SCH_SYMBOL_INSTANCE instance;
    BOOST_REQUIRE( loaded.nestedSymbol->GetInstance( instance, nestedPath.Path() ) );
    BOOST_CHECK_EQUAL( instance.m_Reference, wxS( "R7" ) );

    root->GetScreen()->Append( loadedSheet.GetScreen() );
    m_schematic->RebuildConnectivity();

    BOOST_CHECK( !placed.pin->IsDangling() );
    BOOST_CHECK( !loaded.pin->IsDangling() );
}


/**
 * Test that giving a shared sheet its own file keeps the symbol UUIDs that the board links to.
 */
BOOST_AUTO_TEST_CASE( TestSplitSharedSheetKeepsUuids )
{
    m_schematic->CreateDefaultScreens();

    SCH_SHEET* root = m_schematic->GetTopLevelSheet( 0 );
    wxString   sharedFile = GetTempFileName( "test_shared" ) + ".kicad_sch";
    wxString   splitFile = GetTempFileName( "test_split" ) + ".kicad_sch";
    m_tempFiles.push_back( sharedFile );
    m_tempFiles.push_back( splitFile );

    root->GetScreen()->SetFileName( GetTempFileName( "test_root" ) + ".kicad_sch" );

    SCH_SCREEN* shared = new SCH_SCREEN( m_schematic.get() );
    shared->SetFileName( sharedFile );

    LIB_SYMBOL* libSymbol = new LIB_SYMBOL( wxS( "TestPart" ) );
    libSymbol->SetLibId( LIB_ID( wxS( "test" ), wxS( "TestPart" ) ) );

    SCH_SYMBOL* symbol = new SCH_SYMBOL();
    symbol->SetLibId( libSymbol->GetLibId() );
    symbol->SetLibSymbol( libSymbol );
    shared->Append( symbol );

    std::vector<SCH_SHEET*> sheets;

    for( int ii = 0; ii < 2; ++ii )
    {
        SCH_SHEET* sheet = new SCH_SHEET( root, VECTOR2I( ii * 5000000, 0 ) );
        sheet->SetFileName( sharedFile );
        sheet->SetScreen( shared );
        root->GetScreen()->Append( sheet );
        sheets.push_back( sheet );
    }

    m_schematic->RefreshHierarchy();

    SCH_SHEET_PATH rootPath;
    rootPath.push_back( root );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( m_schematic.get(), nullptr, nullptr, nullptr, nullptr );

    wxString error;
    BOOST_REQUIRE_MESSAGE( ChangeSheetFile( *m_schematic, rootPath, sheets[1], splitFile, nullptr, nullptr,
                                            nullptr, nullptr, &toolManager, &error ),
                           error );
    BOOST_REQUIRE( sheets[1]->GetScreen() != shared );

    int count = 0;

    for( SCH_ITEM* item : sheets[1]->GetScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        BOOST_CHECK( item->m_Uuid == symbol->m_Uuid );
        count++;
    }

    BOOST_CHECK_EQUAL( count, 1 );
}


/**
 * Test that neither previewing nor placing a design block brings in the variants of its source project.
 *
 * https://gitlab.com/kicad/code/kicad/-/issues/25915
 */
BOOST_AUTO_TEST_CASE( TestDesignBlockVariantsStayBehind )
{
    wxString source = KI_TEST::GetEeschemaTestDataDir() + "issue24217/issue24217.kicad_sch";

    // The design block preview loads the block into the open project
    std::unique_ptr<SCHEMATIC> preview( EESCHEMA_HELPERS::LoadSchematic( source, false, true, nullptr, false ) );
    BOOST_REQUIRE( preview );
    BOOST_REQUIRE( preview->GetVariantNames().contains( wxS( "H0" ) ) );
    BOOST_CHECK( !preview->Settings().m_VariantDescriptions.contains( wxS( "H0" ) ) );

    wxString blockDir = GetTempFileName( "test_block" ) + ".kicad_block";
    wxString blockFile = blockDir + wxFileName::GetPathSeparator() + "block.kicad_sch";
    wxString sheetFile = GetTempFileName( "test_placed" ) + ".kicad_sch";
    m_tempFiles.push_back( sheetFile );

    BOOST_REQUIRE( wxFileName::Mkdir( blockDir ) );
    BOOST_REQUIRE( wxCopyFile( source, blockFile ) );

    m_schematic->CreateDefaultScreens();

    SCH_SHEET* root = m_schematic->GetTopLevelSheet( 0 );
    root->GetScreen()->SetFileName( GetTempFileName( "test_root" ) + ".kicad_sch" );

    SCH_SHEET_PATH rootPath;
    rootPath.push_back( root );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( m_schematic.get(), nullptr, nullptr, nullptr, nullptr );

    SCH_SHEET* sheet = new SCH_SHEET( root );
    wxString   error;
    bool       placed = ChangeSheetFile( *m_schematic, rootPath, sheet, sheetFile, nullptr, nullptr, &blockFile,
                                         nullptr, &toolManager, &error );

    root->GetScreen()->Append( sheet );
    wxFileName::Rmdir( blockDir, wxPATH_RMDIR_RECURSIVE );

    BOOST_REQUIRE_MESSAGE( placed, error );
    BOOST_REQUIRE( sheet->GetScreen() );
    BOOST_CHECK( sheet->GetScreen()->Items().OfType( SCH_SYMBOL_T ).begin()
                 != sheet->GetScreen()->Items().OfType( SCH_SYMBOL_T ).end() );
    BOOST_CHECK( sheet->GetScreen()->GetVariantNames().empty() );
}


BOOST_AUTO_TEST_SUITE_END()
