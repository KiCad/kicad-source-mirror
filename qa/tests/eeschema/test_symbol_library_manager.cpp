/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2023 Wayne Stambaugh <stambaughw@gmail.com>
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

/**
 * @file
 * Test suite for SYMBOL_LIBRARY_MANAGER object.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

// Code under test
#include <symbol_library_manager.h>
#include <symbol_editor/lib_symbol_library_manager.h>
#include <sch_field.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr_lib_cache.h>
#include <sch_io/sch_io_mgr.h>
#include <richio.h>

#include <wx/ffile.h>
#include <wx/filename.h>

class SYMBOL_LIBRARY_MANAGER_TEST_FIXTURE
{
public:
    SYMBOL_LIBRARY_MANAGER_TEST_FIXTURE()
    {
    }
};


BOOST_FIXTURE_TEST_SUITE( SymbolLibraryManager, SYMBOL_LIBRARY_MANAGER_TEST_FIXTURE )


/**
 * Test the SYMBOL_BUFFER object.
 */
BOOST_AUTO_TEST_CASE( SymbolBuffer )
{
    std::unique_ptr<LIB_SYMBOL> symbol = std::make_unique<LIB_SYMBOL>( wxS( "Symbol" ) );
    std::unique_ptr<SCH_SCREEN> screen = std::make_unique<SCH_SCREEN>();

    LIB_SYMBOL& symbolRef = *symbol;

    SYMBOL_BUFFER buffer( std::move( symbol ), std::move( screen ) );

    BOOST_CHECK( !buffer.IsModified() );
    BOOST_CHECK( &buffer.GetSymbol() == &symbolRef );
    BOOST_CHECK( buffer.GetOriginal() == symbolRef );

    buffer.GetScreen()->SetContentModified();
    BOOST_CHECK( buffer.IsModified() );

    std::unique_ptr<LIB_SYMBOL> originalSymbol =
            std::make_unique<LIB_SYMBOL>( wxS( "OriginalSymbol" ) );
    LIB_SYMBOL& originalSymbolRef = *originalSymbol;

    buffer.SetOriginal( std::move( originalSymbol ) );

    BOOST_CHECK( &buffer.GetOriginal() == &originalSymbolRef );
    BOOST_CHECK( buffer.GetOriginal() == originalSymbolRef );
    BOOST_CHECK( &buffer.GetSymbol() != &buffer.GetOriginal() );
}


/**
 * Test the LIB_BUFFER object.
 */
BOOST_AUTO_TEST_CASE( LibBuffer )
{
    wxArrayString symbolNames;
    LIB_BUFFER    libBuffer( wxS( "TestLibrary" ) );

    BOOST_CHECK( !libBuffer.IsModified() );
    BOOST_CHECK_EQUAL( libBuffer.GetHash(), 1 );

    auto        parentSymbol1 = std::make_unique<LIB_SYMBOL>( wxS( "Parent1" ) );
    // A but clunky, but real code would get symbol from the LIB_BUFFER
    // via GetSymbol etc, rather than retaining a reference after construction.
    LIB_SYMBOL& parentSymbol1Ref = *parentSymbol1;

    BOOST_CHECK_EQUAL( libBuffer.GetSymbol( parentSymbol1->GetName() ), nullptr );

    parentSymbol1->GetValueField().SetText( parentSymbol1->GetName() );
    libBuffer.CreateBuffer( std::move( parentSymbol1 ), std::make_unique<SCH_SCREEN>() );
    BOOST_CHECK( libBuffer.GetSymbol( parentSymbol1Ref.GetName() ) == &parentSymbol1Ref );
    BOOST_CHECK( !libBuffer.HasDerivedSymbols( parentSymbol1Ref.GetName() ) );
    BOOST_CHECK_EQUAL( libBuffer.GetHash(), 2 );

    libBuffer.GetSymbolNames( symbolNames );
    BOOST_CHECK_EQUAL( symbolNames.GetCount(), 1 );
    BOOST_CHECK_EQUAL( symbolNames[0], parentSymbol1Ref.GetName() );

    symbolNames.Clear();
    libBuffer.GetSymbolNames( symbolNames, SYMBOL_NAME_FILTER::ROOT_ONLY );
    BOOST_CHECK_EQUAL( symbolNames.GetCount(), 1 );
    BOOST_CHECK_EQUAL( symbolNames[0], parentSymbol1Ref.GetName() );

    symbolNames.Clear();
    libBuffer.GetSymbolNames( symbolNames, SYMBOL_NAME_FILTER::DERIVED_ONLY );
    BOOST_CHECK_EQUAL( symbolNames.GetCount(), 0 );

    auto        childSymbol1 = std::make_unique<LIB_SYMBOL>( wxS( "Child1" ) );
    LIB_SYMBOL& childSymbol1Ref = *childSymbol1;

    childSymbol1->SetParent( &parentSymbol1Ref );
    childSymbol1->GetValueField().SetText( childSymbol1->GetName() );
    libBuffer.CreateBuffer( std::move( childSymbol1 ), std::make_unique<SCH_SCREEN>() );
    BOOST_CHECK( libBuffer.GetSymbol( childSymbol1Ref.GetName() ) == &childSymbol1Ref );
    BOOST_CHECK( libBuffer.HasDerivedSymbols( parentSymbol1Ref.GetName() ) );
    BOOST_CHECK_EQUAL( libBuffer.GetHash(), 3 );

    symbolNames.Clear();
    libBuffer.GetSymbolNames( symbolNames );
    BOOST_CHECK_EQUAL( symbolNames.GetCount(), 2 );
    BOOST_CHECK_EQUAL( symbolNames[0], parentSymbol1Ref.GetName() );
    BOOST_CHECK_EQUAL( symbolNames[1], childSymbol1Ref.GetName() );

    symbolNames.Clear();
    libBuffer.GetSymbolNames( symbolNames, SYMBOL_NAME_FILTER::DERIVED_ONLY );
    BOOST_CHECK_EQUAL( symbolNames.GetCount(), 1 );
    BOOST_CHECK_EQUAL( symbolNames[0], childSymbol1Ref.GetName() );

    symbolNames.Clear();

    BOOST_CHECK_EQUAL( libBuffer.GetDerivedSymbolNames( parentSymbol1Ref.GetName(), symbolNames ),
                       1 );
    BOOST_CHECK_EQUAL( symbolNames[0], childSymbol1Ref.GetName() );

    std::shared_ptr<SYMBOL_BUFFER> buf = libBuffer.GetBuffer( parentSymbol1Ref.GetName() );

    LIB_SYMBOL tmp( parentSymbol1Ref );
    tmp.GetDescriptionField().SetText( wxS( "Description" ) );

    libBuffer.UpdateBuffer( *buf, tmp );
    BOOST_CHECK_EQUAL( libBuffer.GetHash(), 4 );
    BOOST_CHECK( *libBuffer.GetSymbol( parentSymbol1Ref.GetName() ) == tmp );

    const bool deletedOk = libBuffer.DeleteBuffer( *buf );
    BOOST_CHECK( deletedOk );
    BOOST_CHECK( libBuffer.GetBuffers().empty() );
}


/**
 * Test new symbol creation routines.
 */
BOOST_AUTO_TEST_CASE( NewSymbolCreation )
{
    NEW_SYMBOL_PROPERTIES props;

    props.name = wxS( "Standalone" );
    props.reference = wxS( "U" );
    props.unitCount = 2;
    props.pinNameInside = true;
    props.pinTextPosition = 2;
    props.powerSymbol = false;
    props.showPinNumber = true;
    props.showPinName = true;
    props.unitsInterchangeable = false;
    props.includeInBom = true;
    props.includeOnBoard = true;
    props.alternateBodyStyle = false;

    std::unique_ptr<LIB_SYMBOL> standalone =
            LIB_SYMBOL_LIBRARY_MANAGER::CreateSymbol( props, nullptr );

    BOOST_CHECK_EQUAL( standalone->GetReferenceField().GetText(), props.reference );
    BOOST_CHECK_EQUAL( standalone->GetUnitCount(), props.unitCount );
    BOOST_CHECK( standalone->GetPinNameOffset() > 0 );

    auto parent = std::make_unique<LIB_SYMBOL>( wxS( "Parent" ) );
    parent->GetValueField().SetText( parent->GetName() );
    SCH_FIELD* user = new SCH_FIELD( parent.get(), FIELD_T::USER, wxS( "UF" ) );
    user->SetText( wxS( "V" ) );
    parent->AddField( user );

    props.name = wxS( "Child" );
    props.parentSymbolName = parent->GetName();
    props.keepFootprint = false;
    props.keepDatasheet = false;
    props.transferUserFields = true;
    props.keepContentUserFields = false;

    std::unique_ptr<LIB_SYMBOL> child =
            LIB_SYMBOL_LIBRARY_MANAGER::CreateSymbol( props, parent.get() );

    BOOST_CHECK( child->GetParent().lock().get() == parent.get() );
    BOOST_CHECK( child->GetFootprintField().GetText().IsEmpty() );
    BOOST_CHECK( child->GetDatasheetField().GetText().IsEmpty() );

    std::vector<SCH_FIELD*> childFields;
    child->GetFields( childFields );

    bool found = false;

    for( SCH_FIELD* field : childFields )
    {
        if( field->GetId() == FIELD_T::USER )
        {
            found = true;
            BOOST_CHECK( field->GetText().IsEmpty() );
        }
    }

    BOOST_CHECK( found );
}


/**
 * A power symbol's Value field is its net name, and the symbol properties dialog no longer
 * forces that field to match the symbol name. Creation is the only place left that fills it
 * in, so a new power symbol arriving with an empty Value would place an unnamed net.
 */
BOOST_AUTO_TEST_CASE( NewPowerSymbolSeedsValueFromName )
{
    NEW_SYMBOL_PROPERTIES props;

    props.name = wxS( "+5V" );
    props.reference = wxS( "#PWR" );
    props.unitCount = 1;
    props.pinNameInside = false;
    props.pinTextPosition = 0;
    props.powerSymbol = true;
    props.showPinNumber = false;
    props.showPinName = false;
    props.unitsInterchangeable = true;
    props.includeInBom = false;
    props.includeOnBoard = false;
    props.alternateBodyStyle = false;

    std::unique_ptr<LIB_SYMBOL> symbol = LIB_SYMBOL_LIBRARY_MANAGER::CreateSymbol( props, nullptr );

    BOOST_REQUIRE( symbol->IsGlobalPower() );
    BOOST_CHECK_EQUAL( symbol->GetValueField().GetText(), props.name );
}


/**
 * Test that LIB_BUFFER correctly deletes symbols from the library file when saved.
 *
 * This test verifies the fix for the bug where deleting a derived symbol from the symbol
 * editor tree and saving would result in the symbol reappearing as a non-derived symbol
 * when the library was reloaded. The root cause was that SaveBuffer only saved existing
 * symbols but never called DeleteSymbol on the plugin for symbols in the m_deleted list.
 */
BOOST_AUTO_TEST_CASE( DeletedSymbolsAreRemovedFromFile )
{
    // Create a temporary directory and library file
    wxString tempDir = wxFileName::CreateTempFileName( wxS( "kicad_test_" ) );
    wxRemoveFile( tempDir );
    wxFileName::Mkdir( tempDir );
    wxString libPath = wxFileName( tempDir, wxS( "test_lib.kicad_sym" ) ).GetFullPath();

    // Step 1: Create a library with a parent and derived symbol using the plugin directly
    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        plugin->CreateLibrary( libPath );

        // Create parent symbol
        std::unique_ptr<LIB_SYMBOL> parentSymbol = std::make_unique<LIB_SYMBOL>( wxS( "Parent" ) );
        parentSymbol->GetValueField().SetText( wxS( "Parent" ) );
        parentSymbol->GetReferenceField().SetText( wxS( "U" ) );

        LIB_SYMBOL* parentPtr = parentSymbol.get();
        plugin->SaveSymbol( libPath, std::make_unique<LIB_SYMBOL>( *parentSymbol ) );

        // Create derived symbol
        std::unique_ptr<LIB_SYMBOL> derivedSymbol = std::make_unique<LIB_SYMBOL>( wxS( "Derived" ) );
        derivedSymbol->GetValueField().SetText( wxS( "Derived" ) );
        derivedSymbol->SetParent( parentPtr );

        plugin->SaveSymbol( libPath, std::make_unique<LIB_SYMBOL>( *derivedSymbol ) );
        plugin->SaveLibrary( libPath );
    }

    // Step 2: Verify both symbols exist in the library
    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        LIB_SYMBOL* parent = plugin->LoadSymbol( libPath, wxS( "Parent" ) );
        LIB_SYMBOL* derived = plugin->LoadSymbol( libPath, wxS( "Derived" ) );

        BOOST_REQUIRE( parent != nullptr );
        BOOST_REQUIRE( derived != nullptr );
        BOOST_CHECK( derived->IsDerived() );
    }

    // Step 3: Load symbols into LIB_BUFFER and delete the derived symbol
    LIB_BUFFER libBuffer( wxS( "TestLibrary" ) );

    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        LIB_SYMBOL* loadedParent = plugin->LoadSymbol( libPath, wxS( "Parent" ) );
        LIB_SYMBOL* loadedDerived = plugin->LoadSymbol( libPath, wxS( "Derived" ) );

        BOOST_REQUIRE( loadedParent != nullptr );
        BOOST_REQUIRE( loadedDerived != nullptr );

        // Set up parent relationship
        loadedDerived->SetParent( loadedParent );

        // Create buffers (parent first, then derived)
        libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( *loadedParent ),
                                std::make_unique<SCH_SCREEN>() );

        std::unique_ptr<LIB_SYMBOL> derivedCopy = std::make_unique<LIB_SYMBOL>( *loadedDerived );
        derivedCopy->SetParent( libBuffer.GetSymbol( wxS( "Parent" ) ) );
        libBuffer.CreateBuffer( std::move( derivedCopy ), std::make_unique<SCH_SCREEN>() );
    }

    // Verify buffer state before deletion
    BOOST_CHECK_EQUAL( libBuffer.GetBuffers().size(), 2 );
    BOOST_CHECK( libBuffer.GetSymbol( wxS( "Parent" ) ) != nullptr );
    BOOST_CHECK( libBuffer.GetSymbol( wxS( "Derived" ) ) != nullptr );

    // Delete the derived symbol from the buffer
    std::shared_ptr<SYMBOL_BUFFER> derivedBuf = libBuffer.GetBuffer( wxS( "Derived" ) );
    BOOST_REQUIRE( derivedBuf != nullptr );

    bool deleteResult = libBuffer.DeleteBuffer( *derivedBuf );
    BOOST_CHECK( deleteResult );

    // Verify buffer state after deletion
    BOOST_CHECK_EQUAL( libBuffer.GetBuffers().size(), 1 );
    BOOST_CHECK( libBuffer.GetSymbol( wxS( "Parent" ) ) != nullptr );
    BOOST_CHECK( libBuffer.GetSymbol( wxS( "Derived" ) ) == nullptr );

    // Step 4: Save the library using the same pattern as SYMBOL_LIBRARY_MANAGER::SaveLibrary
    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        std::map<std::string, UTF8> properties;
        properties.emplace( SCH_IO_KICAD_SEXPR::PropBuffering, "" );

        // Save remaining buffers (just Parent)
        for( const std::shared_ptr<SYMBOL_BUFFER>& symbolBuf : libBuffer.GetBuffers() )
        {
            libBuffer.SaveBuffer( *symbolBuf, libPath, &*plugin, true );
        }

        // Delete symbols that were removed from the buffer (this is the fix for the bug)
        for( const std::shared_ptr<SYMBOL_BUFFER>& deletedBuf : libBuffer.GetDeletedBuffers() )
        {
            const wxString& originalName = deletedBuf->GetOriginal().GetName();

            if( plugin->LoadSymbol( libPath, originalName ) )
                plugin->DeleteSymbol( libPath, originalName, &properties );
        }

        plugin->SaveLibrary( libPath );
        libBuffer.ClearAddedAndDeletedBufferLists();
    }

    // Step 5: Reload the library and verify the derived symbol is gone
    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );

        LIB_SYMBOL* parent = plugin->LoadSymbol( libPath, wxS( "Parent" ) );
        LIB_SYMBOL* derived = plugin->LoadSymbol( libPath, wxS( "Derived" ) );

        BOOST_CHECK( parent != nullptr );
        // This is the actual check for the bug - the derived symbol should be deleted
        BOOST_CHECK_MESSAGE( derived == nullptr,
                             "Derived symbol should have been deleted from the library file" );
    }

    // Cleanup
    if( wxFileName::DirExists( tempDir ) )
    {
        wxFileName::Rmdir( tempDir, wxPATH_RMDIR_RECURSIVE );
    }
}


/**
 * Test that saving symbols to a new file using buffered mode works when the target file
 * does not yet exist.
 *
 * This exercises the same code path as "Save Library As" in the symbol editor: a fresh
 * SCH_IO plugin instance buffers symbols and then flushes to a new file path. Before the
 * fix, cacheLib() would call Load() on the non-existent target file and throw, resulting
 * in an empty library (header only).
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23337
 */
BOOST_AUTO_TEST_CASE( SaveLibraryAsToNewFile )
{
    wxString tempDir = wxFileName::CreateTempFileName( wxS( "kicad_test_" ) );
    wxRemoveFile( tempDir );
    wxFileName::Mkdir( tempDir );

    wxString srcPath = wxFileName( tempDir, wxS( "source.kicad_sym" ) ).GetFullPath();
    wxString dstPath = wxFileName( tempDir, wxS( "destination.kicad_sym" ) ).GetFullPath();

    // Create a source library with two symbols (one parent, one derived)
    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        plugin->CreateLibrary( srcPath );

        auto parent = std::make_unique<LIB_SYMBOL>( wxS( "Parent" ) );
        parent->GetValueField().SetText( wxS( "Parent" ) );
        parent->GetReferenceField().SetText( wxS( "U" ) );
        LIB_SYMBOL* parentPtr = parent.get();

        plugin->SaveSymbol( srcPath, std::make_unique<LIB_SYMBOL>( *parent ) );

        auto derived = std::make_unique<LIB_SYMBOL>( wxS( "Derived" ) );
        derived->GetValueField().SetText( wxS( "Derived" ) );
        derived->SetParent( parentPtr );

        plugin->SaveSymbol( srcPath, std::make_unique<LIB_SYMBOL>( *derived ) );
        plugin->SaveLibrary( srcPath );
    }

    // Simulate "Save Library As" to a new file that does not exist yet.
    // This mirrors the else-branch in SYMBOL_LIBRARY_MANAGER::SaveLibrary.
    {
        IO_RELEASER<SCH_IO> srcPlugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        IO_RELEASER<SCH_IO> dstPlugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        std::map<std::string, UTF8> properties;
        properties.emplace( SCH_IO_KICAD_SEXPR::PropBuffering, "" );

        LIB_SYMBOL* loadedParent = srcPlugin->LoadSymbol( srcPath, wxS( "Parent" ) );
        LIB_SYMBOL* loadedDerived = srcPlugin->LoadSymbol( srcPath, wxS( "Derived" ) );
        BOOST_REQUIRE( loadedParent != nullptr );
        BOOST_REQUIRE( loadedDerived != nullptr );

        // Buffer symbols into the destination plugin using the target path (which
        // does not exist yet). This must not throw.
        BOOST_CHECK_NO_THROW(
                dstPlugin->SaveSymbol( dstPath, std::make_unique<LIB_SYMBOL>( *loadedParent ),
                                       &properties ) );

        auto newDerived = std::make_unique<LIB_SYMBOL>( *loadedDerived );
        LIB_SYMBOL* dstParent = dstPlugin->LoadSymbol( dstPath, wxS( "Parent" ), &properties );
        BOOST_REQUIRE( dstParent != nullptr );
        newDerived->SetParent( dstParent );

        BOOST_CHECK_NO_THROW(
                dstPlugin->SaveSymbol( dstPath, std::move( newDerived ), &properties ) );

        BOOST_CHECK_NO_THROW( dstPlugin->SaveLibrary( dstPath ) );
    }

    // Reload the destination library and verify both symbols are present
    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );

        LIB_SYMBOL* parent = plugin->LoadSymbol( dstPath, wxS( "Parent" ) );
        LIB_SYMBOL* derived = plugin->LoadSymbol( dstPath, wxS( "Derived" ) );

        BOOST_CHECK_MESSAGE( parent != nullptr,
                             "Parent symbol should exist in the saved-as library" );
        BOOST_CHECK_MESSAGE( derived != nullptr,
                             "Derived symbol should exist in the saved-as library" );

        if( derived )
            BOOST_CHECK( derived->IsDerived() );
    }

    if( wxFileName::DirExists( tempDir ) )
        wxFileName::Rmdir( tempDir, wxPATH_RMDIR_RECURSIVE );
}


/**
 * Test that SetParent keeps the recorded parent name in sync.
 *
 * The "Save As" / "Save Copy As" crash (issue #24412) happened because the SEXPR writer
 * dereferenced the live parent pointer to obtain the parent name. That pointer can dangle (the
 * parent LIB_SYMBOL uses a null_deleter shared_ptr whose control block can outlive the object),
 * so the writer now serializes the recorded parent name instead. For that to be correct, the
 * recorded name must track the live parent.
 */
BOOST_AUTO_TEST_CASE( SetParentKeepsParentNameInSync )
{
    auto parent = std::make_unique<LIB_SYMBOL>( wxS( "BaseSymbol" ) );

    LIB_SYMBOL derived( wxS( "DerivedSymbol" ) );
    BOOST_CHECK( derived.GetParentName().IsEmpty() );

    derived.SetParent( parent.get() );
    BOOST_CHECK( derived.IsDerived() );
    BOOST_CHECK_EQUAL( derived.GetParentName(), wxS( "BaseSymbol" ) );

    // Detaching the live pointer must not erase the recorded name, so a derived symbol whose live
    // parent has been lost can still be serialized by name.
    derived.SetParent( static_cast<LIB_SYMBOL*>( nullptr ) );
    BOOST_CHECK_EQUAL( derived.GetParent().lock(), nullptr );
    BOOST_CHECK_EQUAL( derived.GetParentName(), wxS( "BaseSymbol" ) );
}


/**
 * Test that serializing a derived symbol uses the recorded parent name rather than dereferencing
 * the live parent pointer.
 *
 * This guards the "Save As" / "Save Copy As" crash from the symbol editor: a derived symbol (e.g.
 * an STM32 part inheriting from a base symbol) is copied to another library and the buffered parent
 * can be freed before the child is written out. In release builds the writer dereferenced the
 * (dangling) parent pointer and crashed; debug builds only tripped a wxASSERT, which is why the
 * issue was "not reproducible" for testers using debug builds.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24412
 */
BOOST_AUTO_TEST_CASE( SerializeDerivedSymbolUsesParentName )
{
    auto parent = std::make_unique<LIB_SYMBOL>( wxS( "BaseSymbol" ) );
    parent->GetValueField().SetText( wxS( "BaseSymbol" ) );
    parent->GetReferenceField().SetText( wxS( "U" ) );

    LIB_SYMBOL derived( wxS( "DerivedSymbol" ) );
    derived.SetParent( parent.get() );
    derived.GetValueField().SetText( wxS( "DerivedSymbol" ) );

    BOOST_REQUIRE( derived.IsDerived() );

    // Force the recorded name to differ from the live parent's name. The writer must emit the
    // recorded name, proving it does not read through the live (potentially dangling) pointer.
    derived.SetParentName( wxS( "RecordedParent" ) );

    STRING_FORMATTER formatter;

    BOOST_REQUIRE_NO_THROW(
            SCH_IO_KICAD_SEXPR_LIB_CACHE::SaveSymbol( &derived, formatter, wxEmptyString, true ) );

    const std::string out = formatter.GetString();

    BOOST_CHECK_MESSAGE( out.find( "(extends \"RecordedParent\")" ) != std::string::npos,
                         "Derived symbol should serialize (extends ...) using the recorded parent name" );
}


/**
 * Test that "Save Copy As" of a derived symbol to a new library produces a valid, round-trippable
 * result where the copied child keeps a valid parent link and parent name.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24412
 */
BOOST_AUTO_TEST_CASE( SaveCopyAsDerivedSymbolToNewLibrary )
{
    wxString tempDir = wxFileName::CreateTempFileName( wxS( "kicad_test_" ) );
    wxRemoveFile( tempDir );
    wxFileName::Mkdir( tempDir );

    wxString dstPath = wxFileName( tempDir, wxS( "copy_target.kicad_sym" ) ).GetFullPath();

    // Build an in-memory parent/derived pair like the symbol editor holds while editing.
    auto parent = std::make_unique<LIB_SYMBOL>( wxS( "BaseSymbol" ) );
    parent->GetValueField().SetText( wxS( "BaseSymbol" ) );
    parent->GetReferenceField().SetText( wxS( "U" ) );

    auto derived = std::make_unique<LIB_SYMBOL>( wxS( "DerivedSymbol" ) );
    derived->SetParent( parent.get() );
    derived->SetParentName( parent->GetName() );
    derived->GetValueField().SetText( wxS( "DerivedSymbol" ) );

    // Save the parent then the child to a brand new library, mirroring SYMBOL_SAVE_AS_HANDLER.
    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        std::map<std::string, UTF8> properties;
        properties.emplace( SCH_IO_KICAD_SEXPR::PropBuffering, "" );

        BOOST_CHECK_NO_THROW(
                plugin->SaveSymbol( dstPath, std::make_unique<LIB_SYMBOL>( *parent ), &properties ) );

        LIB_SYMBOL* dstParent = plugin->LoadSymbol( dstPath, wxS( "BaseSymbol" ), &properties );
        BOOST_REQUIRE( dstParent != nullptr );

        auto newChild = std::make_unique<LIB_SYMBOL>( *derived );
        newChild->SetParent( dstParent );
        newChild->SetParentName( dstParent->GetName() );

        BOOST_CHECK_NO_THROW( plugin->SaveSymbol( dstPath, std::move( newChild ), &properties ) );
        BOOST_CHECK_NO_THROW( plugin->SaveLibrary( dstPath ) );
    }

    // Reload and verify the derived symbol survived with a valid parent.
    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );

        LIB_SYMBOL* reloadedParent = plugin->LoadSymbol( dstPath, wxS( "BaseSymbol" ) );
        LIB_SYMBOL* reloadedChild = plugin->LoadSymbol( dstPath, wxS( "DerivedSymbol" ) );

        BOOST_CHECK( reloadedParent != nullptr );
        BOOST_REQUIRE( reloadedChild != nullptr );
        BOOST_CHECK( reloadedChild->IsDerived() );
        BOOST_CHECK_EQUAL( reloadedChild->GetParent().lock().get(), reloadedParent );
    }

    if( wxFileName::DirExists( tempDir ) )
        wxFileName::Rmdir( tempDir, wxPATH_RMDIR_RECURSIVE );
}


/**
 * Test that querying the derived symbols of a name that is not in the buffer is harmless.
 *
 * The symbol editor evaluates its context menu conditions against whatever LIB_ID the library
 * tree or the open symbol names, and that symbol need not be buffered.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24970
 */
BOOST_AUTO_TEST_CASE( DerivedSymbolNamesForUnbufferedSymbol )
{
    LIB_BUFFER libBuffer( wxS( "TestLibrary" ) );

    auto        parent = std::make_unique<LIB_SYMBOL>( wxS( "Parent" ) );
    LIB_SYMBOL& parentRef = *parent;

    libBuffer.CreateBuffer( std::move( parent ), std::make_unique<SCH_SCREEN>() );

    auto child = std::make_unique<LIB_SYMBOL>( wxS( "Child" ) );
    child->SetParent( &parentRef );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>() );

    wxArrayString names;

    BOOST_CHECK_EQUAL( libBuffer.GetDerivedSymbolNames( wxS( "NeverBuffered" ), names ), 0 );
    BOOST_CHECK( names.IsEmpty() );

    // Deleting a symbol drops it from the buffer while the tree selection and the open symbol can
    // still name it.
    std::shared_ptr<SYMBOL_BUFFER> parentBuf = libBuffer.GetBuffer( wxS( "Parent" ) );
    BOOST_REQUIRE( parentBuf != nullptr );
    BOOST_CHECK( libBuffer.DeleteBuffer( *parentBuf ) );
    BOOST_CHECK( libBuffer.GetSymbol( wxS( "Parent" ) ) == nullptr );

    names.Clear();
    BOOST_CHECK_EQUAL( libBuffer.GetDerivedSymbolNames( wxS( "Parent" ), names ), 0 );
    BOOST_CHECK( names.IsEmpty() );
}


/**
 * Test that the inheritance walk follows symbol names rather than parent object identity.
 *
 * SYMBOL_LIBRARY_MANAGER::getLibraryBuffer() copies the original symbols in an unspecified order,
 * so a buffered child can point at a copy of its parent that is not the buffered one.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24970
 */
BOOST_AUTO_TEST_CASE( DerivedSymbolNamesAcrossRebufferedParent )
{
    // The originals, as the library adapter owns them.  The buffer only ever holds copies.
    auto originalRoot = std::make_unique<LIB_SYMBOL>( wxS( "Root" ) );
    auto originalMid = std::make_unique<LIB_SYMBOL>( wxS( "Mid" ) );
    auto originalLeaf = std::make_unique<LIB_SYMBOL>( wxS( "Leaf" ) );

    originalMid->SetParent( originalRoot.get() );
    originalLeaf->SetParent( originalMid.get() );

    LIB_BUFFER libBuffer( wxS( "TestLibrary" ) );

    // Reaching Leaf first buffers a copy of Mid whose parent link still points at the unbuffered
    // original Root.
    auto        midCopy = std::make_unique<LIB_SYMBOL>( *originalMid );
    LIB_SYMBOL* midCopyPtr = midCopy.get();

    libBuffer.CreateBuffer( std::move( midCopy ), std::make_unique<SCH_SCREEN>() );

    auto leafCopy = std::make_unique<LIB_SYMBOL>( *originalLeaf );
    leafCopy->SetParent( midCopyPtr );
    libBuffer.CreateBuffer( std::move( leafCopy ), std::make_unique<SCH_SCREEN>() );

    auto        rootCopy = std::make_unique<LIB_SYMBOL>( *originalRoot );
    LIB_SYMBOL* rootCopyPtr = rootCopy.get();

    libBuffer.CreateBuffer( std::move( rootCopy ), std::make_unique<SCH_SCREEN>() );

    // Reaching Mid itself then buffers a second copy, this time parented to the buffered Root.
    // The duplicate entry is a separate getLibraryBuffer() defect; the walk has to tolerate it.
    auto midDuplicate = std::make_unique<LIB_SYMBOL>( *originalMid );
    midDuplicate->SetParent( rootCopyPtr );
    libBuffer.CreateBuffer( std::move( midDuplicate ), std::make_unique<SCH_SCREEN>() );

    wxArrayString names;

    BOOST_CHECK_EQUAL( libBuffer.GetDerivedSymbolNames( wxS( "Root" ), names ), 2 );
    BOOST_CHECK( names.Index( wxS( "Mid" ) ) != wxNOT_FOUND );
    BOOST_CHECK( names.Index( wxS( "Leaf" ) ) != wxNOT_FOUND );

    // HasDerivedSymbols() has always matched on the name.  The two have to agree or DeleteBuffer()
    // reports failure and orphans the children it did not remove.
    BOOST_CHECK( libBuffer.HasDerivedSymbols( wxS( "Root" ) ) );
    BOOST_CHECK( libBuffer.HasDerivedSymbols( wxS( "Mid" ) ) );
}


/**
 * Test that a symbol is never reported as derived from itself.
 *
 * A hand-edited library can name a cycle, and reporting the root as its own descendant would have
 * removeChildSymbols() erase the buffer DeleteBuffer() is in the middle of removing.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24970
 */
BOOST_AUTO_TEST_CASE( DerivedSymbolNamesExcludeRootFromNameCycle )
{
    // Unbuffered originals that close the cycle by name
    auto originalA = std::make_unique<LIB_SYMBOL>( wxS( "A" ) );
    auto originalB = std::make_unique<LIB_SYMBOL>( wxS( "B" ) );

    LIB_BUFFER libBuffer( wxS( "TestLibrary" ) );

    auto symbolA = std::make_unique<LIB_SYMBOL>( wxS( "A" ) );
    symbolA->SetParent( originalB.get() );
    libBuffer.CreateBuffer( std::move( symbolA ), std::make_unique<SCH_SCREEN>() );

    auto symbolB = std::make_unique<LIB_SYMBOL>( wxS( "B" ) );
    symbolB->SetParent( originalA.get() );
    libBuffer.CreateBuffer( std::move( symbolB ), std::make_unique<SCH_SCREEN>() );

    wxArrayString names;

    BOOST_CHECK_EQUAL( libBuffer.GetDerivedSymbolNames( wxS( "A" ), names ), 1 );
    BOOST_REQUIRE_EQUAL( names.GetCount(), 1 );
    BOOST_CHECK_EQUAL( names[0], wxS( "B" ) );

    std::shared_ptr<SYMBOL_BUFFER> bufferA = libBuffer.GetBuffer( wxS( "A" ) );
    BOOST_REQUIRE( bufferA != nullptr );
    BOOST_CHECK( libBuffer.DeleteBuffer( *bufferA ) );
    BOOST_CHECK( libBuffer.GetBuffers().empty() );
}


/**
 * Test that renaming a base symbol keeps its derived symbols attached to it.
 */
BOOST_AUTO_TEST_CASE( RenamedBaseKeepsDerivedSymbols )
{
    IO_RELEASER<SCH_IO>      plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    std::vector<LIB_SYMBOL*> symbols;
    plugin->EnumerateSymbolLib( symbols, KI_TEST::GetEeschemaTestDataDir() + "/issue25900_74xx.kicad_sym" );

    LIB_BUFFER libBuffer( wxS( "74xx" ) );
    libBuffer.BufferOriginals( symbols );

    std::shared_ptr<SYMBOL_BUFFER> base = libBuffer.GetBuffer( wxS( "74LS02" ) );
    BOOST_REQUIRE( base );

    LIB_SYMBOL renamed( base->GetSymbol() );
    renamed.SetName( wxS( "74LS02_Renamed" ) );
    libBuffer.UpdateBuffer( *base, renamed );

    wxArrayString names;
    BOOST_CHECK_EQUAL( libBuffer.GetDerivedSymbolNames( wxS( "74LS02_Renamed" ), names ), 4 );
}

namespace
{

wxString makeTempLibrary( const std::vector<wxString>& aNames, wxString& aDir )
{
    aDir = wxFileName::CreateTempFileName( wxS( "kicad_test_" ) );
    wxRemoveFile( aDir );
    wxFileName::Mkdir( aDir );

    wxString            path = wxFileName( aDir, wxS( "lib.kicad_sym" ) ).GetFullPath();
    IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );

    plugin->CreateLibrary( path );

    for( const wxString& name : aNames )
        plugin->SaveSymbol( path, std::make_unique<LIB_SYMBOL>( name ) );

    plugin->SaveLibrary( path );
    return path;
}


void bufferSymbols( LIB_BUFFER& aBuffer, const wxString& aPath, const std::vector<wxString>& aNames )
{
    IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );

    for( const wxString& name : aNames )
    {
        LIB_SYMBOL* loaded = plugin->LoadSymbol( aPath, name );
        BOOST_REQUIRE( loaded );
        aBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( *loaded ), std::make_unique<SCH_SCREEN>() );
    }
}


void renameBuffer( LIB_BUFFER& aBuffer, SYMBOL_BUFFER& aSymbolBuf, const wxString& aNewName )
{
    LIB_SYMBOL renamed( aSymbolBuf.GetSymbol() );
    renamed.SetName( aNewName );
    aBuffer.UpdateBuffer( aSymbolBuf, renamed );
}


void saveLibrary( LIB_BUFFER& aBuffer, const wxString& aPath )
{
    IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );

    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : aBuffer.GetBuffers() )
        aBuffer.SaveBuffer( *buf, aPath, &*plugin, true );

    plugin->SaveLibrary( aPath );
}


bool inLibrary( const wxString& aPath, const wxString& aName )
{
    IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    return plugin->LoadSymbol( aPath, aName ) != nullptr;
}

} // namespace


/**
 * Two symbols that trade names must both survive the save.
 */
BOOST_AUTO_TEST_CASE( SwappedSymbolNamesSurviveSave )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "A" ), wxS( "B" ) }, dir );

    LIB_BUFFER libBuffer( wxS( "TestLibrary" ) );
    bufferSymbols( libBuffer, path, { wxS( "A" ), wxS( "B" ) } );

    // Both buffers must be found before either is renamed, or the second lookup returns the
    // buffer the first rename just moved onto that name
    std::shared_ptr<SYMBOL_BUFFER> bufA = libBuffer.GetBuffer( wxS( "A" ) );
    std::shared_ptr<SYMBOL_BUFFER> bufB = libBuffer.GetBuffer( wxS( "B" ) );

    BOOST_REQUIRE( bufA );
    BOOST_REQUIRE( bufB );

    renameBuffer( libBuffer, *bufA, wxS( "B" ) );
    renameBuffer( libBuffer, *bufB, wxS( "A" ) );
    saveLibrary( libBuffer, path );

    BOOST_CHECK( inLibrary( path, wxS( "A" ) ) );
    BOOST_CHECK( inLibrary( path, wxS( "B" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


/**
 * An ordinary rename must still drop the old name, which is what the delete exists for.
 */
BOOST_AUTO_TEST_CASE( RenamedSymbolLosesItsOldName )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "Old" ) }, dir );

    LIB_BUFFER libBuffer( wxS( "TestLibrary" ) );
    bufferSymbols( libBuffer, path, { wxS( "Old" ) } );

    std::shared_ptr<SYMBOL_BUFFER> buf = libBuffer.GetBuffer( wxS( "Old" ) );

    BOOST_REQUIRE( buf );

    renameBuffer( libBuffer, *buf, wxS( "New" ) );
    saveLibrary( libBuffer, path );

    BOOST_CHECK( inLibrary( path, wxS( "New" ) ) );
    BOOST_CHECK( !inLibrary( path, wxS( "Old" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


/**
 * Opening a name the editor renamed must not read the old symbol back into a second buffer, which the save would
 * keep beside the new name.
 */
BOOST_AUTO_TEST_CASE( RenamedSymbolIsNotReopenedFromTheFile )
{
    wxString dir = wxFileName::CreateTempFileName( wxS( "kicad_test_" ) );
    wxRemoveFile( dir );
    wxFileName::Mkdir( dir );

    wxFileName source( KI_TEST::GetTestDataRootDir(), wxS( "Device.kicad_sym" ) );
    source.AppendDir( wxS( "libraries" ) );
    source.AppendDir( wxS( "test_project" ) );

    wxString path = wxFileName( dir, wxS( "Device.kicad_sym" ) ).GetFullPath();
    BOOST_REQUIRE( wxCopyFile( source.GetFullPath(), path ) );

    LIB_BUFFER libBuffer( wxS( "Device" ) );
    bufferSymbols( libBuffer, path, { wxS( "C" ) } );

    std::shared_ptr<SYMBOL_BUFFER> buf = libBuffer.GetBuffer( wxS( "C" ) );
    BOOST_REQUIRE( buf );

    renameBuffer( libBuffer, *buf, wxS( "C_Renamed" ) );
    BOOST_CHECK( libBuffer.Availability( wxS( "C_Renamed" ) ) == SYMBOL_AVAILABILITY::BUFFERED );

    // An open reads the file only for a name no buffer decides, as the Symbol Editor does
    if( !libBuffer.Availability( wxS( "C" ) ) )
        bufferSymbols( libBuffer, path, { wxS( "C" ) } );

    saveLibrary( libBuffer, path );

    BOOST_CHECK( inLibrary( path, wxS( "C_Renamed" ) ) );
    BOOST_CHECK( !inLibrary( path, wxS( "C" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


/**
 * Opening a derived symbol whose parent the editor renamed must not read the parent back into a second buffer,
 * which the save would keep beside the new name.
 */
BOOST_AUTO_TEST_CASE( RenamedParentIsNotReopenedForAChild )
{
    wxString dir = wxFileName::CreateTempFileName( wxS( "kicad_test_" ) );
    wxRemoveFile( dir );
    wxFileName::Mkdir( dir );

    wxString path = wxFileName( dir, wxS( "4xxx.kicad_sym" ) ).GetFullPath();
    BOOST_REQUIRE( wxCopyFile( KI_TEST::GetEeschemaTestDataDir() + "/libs/4xxx.kicad_sym", path ) );

    LIB_BUFFER libBuffer( wxS( "4xxx" ) );
    bufferSymbols( libBuffer, path, { wxS( "4016" ) } );

    std::shared_ptr<SYMBOL_BUFFER> buf = libBuffer.GetBuffer( wxS( "4016" ) );
    BOOST_REQUIRE( buf );

    renameBuffer( libBuffer, *buf, wxS( "4016_Renamed" ) );

    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        LIB_SYMBOL*         child = plugin->LoadSymbol( path, wxS( "4066" ) );

        BOOST_REQUIRE( child && child->IsDerived() );
        BOOST_CHECK_THROW( libBuffer.BufferLibrarySymbol( *child ), IO_ERROR );
    }

    saveLibrary( libBuffer, path );

    BOOST_CHECK( inLibrary( path, wxS( "4016_Renamed" ) ) );
    BOOST_CHECK( !inLibrary( path, wxS( "4016" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


/*
 * A pull can change a library under the editor's buffers. Saving one edited symbol must keep what the
 * file now holds for the others, and leave its derived symbols derived.
 */
BOOST_AUTO_TEST_CASE( SaveKeepsChangesMadeUnderTheBuffer )
{
    wxString tempDir = wxFileName::CreateTempFileName( wxS( "kicad_test_" ) );
    wxRemoveFile( tempDir );
    wxFileName::Mkdir( tempDir );
    wxString libPath = wxFileName( tempDir, wxS( "4xxx.kicad_sym" ) ).GetFullPath();

    BOOST_REQUIRE( wxCopyFile( KI_TEST::GetEeschemaTestDataDir() + "/libs/4xxx.kicad_sym", libPath ) );

    LIB_BUFFER libBuffer( wxS( "4xxx" ) );

    {
        IO_RELEASER<SCH_IO>      plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        std::vector<LIB_SYMBOL*> originals;
        plugin->EnumerateSymbolLib( originals, libPath );

        for( LIB_SYMBOL* symbol : originals )
        {
            if( libBuffer.GetSymbol( symbol->GetName() ) )
                continue;

            auto copy = std::make_unique<LIB_SYMBOL>( *symbol );

            if( symbol->IsDerived() )
            {
                LIB_SYMBOL* parent = libBuffer.GetSymbol( symbol->GetParent().lock()->GetName() );

                if( !parent )
                {
                    auto newParent = std::make_unique<LIB_SYMBOL>( *symbol->GetParent().lock() );
                    parent = newParent.get();
                    libBuffer.CreateBuffer( std::move( newParent ), std::make_unique<SCH_SCREEN>() );
                }

                copy->SetParent( parent );
            }

            libBuffer.CreateBuffer( std::move( copy ), std::make_unique<SCH_SCREEN>() );
        }
    }

    {
        wxFFile     file( libPath, wxS( "rb" ) );
        std::string text( static_cast<size_t>( file.Length() ), '\0' );
        BOOST_REQUIRE( file.Read( text.data(), text.size() ) == text.size() );
        file.Close();

        size_t description = text.find( "Dual D  FlipFlop, Set & reset" );
        BOOST_REQUIRE( description != std::string::npos );
        text.replace( description, 29, "Dual D flip-flop, pulled" );

        wxFFile out( libPath, wxS( "wb" ) );
        BOOST_REQUIRE( out.Write( text.data(), text.size() ) == text.size() );
    }

    std::shared_ptr<SYMBOL_BUFFER> edited = libBuffer.GetBuffer( wxS( "4016" ) );
    BOOST_REQUIRE( edited );
    edited->GetSymbol().GetDescriptionField().SetText( wxS( "Quad bilateral switch, edited" ) );
    edited->GetScreen()->SetContentModified();

    // The second save has nothing modified and must leave the file whole
    for( int ii = 0; ii < 2; ++ii )
    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        BOOST_CHECK( libBuffer.SaveModifiedBuffers( libPath, &*plugin ) );
        plugin->SaveLibrary( libPath );
        edited->GetScreen()->SetContentModified( false );
    }

    IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    LIB_SYMBOL*         pulled = plugin->LoadSymbol( libPath, wxS( "4013" ) );
    LIB_SYMBOL*         parent = plugin->LoadSymbol( libPath, wxS( "4016" ) );
    LIB_SYMBOL*         derived = plugin->LoadSymbol( libPath, wxS( "4066" ) );

    BOOST_REQUIRE( pulled && parent && derived );
    BOOST_CHECK_EQUAL( pulled->GetDescription(), wxS( "Dual D flip-flop, pulled" ) );
    BOOST_CHECK_EQUAL( parent->GetDescription(), wxS( "Quad bilateral switch, edited" ) );
    BOOST_CHECK( derived->IsDerived() );

    wxFileName::Rmdir( tempDir, wxPATH_RMDIR_RECURSIVE );
}


/*
 * The tree re-reads a library only when its hash changes, so a pull that rewrites an unbuffered library file
 * must change it
 */
BOOST_AUTO_TEST_CASE( LibraryFileHashFollowsFileWrites )
{
    wxString dir = wxFileName::CreateTempFileName( wxS( "kicad_test_" ) );
    wxRemoveFile( dir );
    wxFileName::Mkdir( dir );

    wxFileName lib( dir, wxS( "4xxx.kicad_sym" ) );
    BOOST_REQUIRE( wxCopyFile( KI_TEST::GetEeschemaTestDataDir() + "/libs/4xxx.kicad_sym", lib.GetFullPath() ) );

    wxDateTime written( 1, wxDateTime::Jan, 2026, 12, 0, 0 );
    BOOST_REQUIRE( lib.SetTimes( &written, &written, nullptr ) );

    const int before = SYMBOL_LIBRARY_MANAGER::LibraryFileHash( wxS( "4xxx" ), lib.GetFullPath() );

    written.Add( wxTimeSpan::Seconds( 5 ) );
    BOOST_REQUIRE( lib.SetTimes( &written, &written, nullptr ) );

    BOOST_CHECK_NE( SYMBOL_LIBRARY_MANAGER::LibraryFileHash( wxS( "4xxx" ), lib.GetFullPath() ), before );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


/// Fill a buffer from the acme power library the way SYMBOL_LIBRARY_MANAGER does
static void loadAcmePower( LIB_BUFFER& aBuffer, const wxString& aPath )
{
    IO_RELEASER<SCH_IO>      plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    std::vector<LIB_SYMBOL*> originals;
    plugin->EnumerateSymbolLib( originals, aPath );

    for( LIB_SYMBOL* symbol : originals )
        aBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( *symbol ), std::make_unique<SCH_SCREEN>() );

    BOOST_REQUIRE_EQUAL( aBuffer.GetBuffers().size(), 4 );
}


static wxString acmePowerPath()
{
    return wxFileName( KI_TEST::GetEeschemaTestDataDir(), wxS( "acme_power.kicad_sym" ) ).GetFullPath();
}


// Reverting a symbol that was never saved left it in the library tree
BOOST_AUTO_TEST_CASE( RevertDropsNeverSavedSymbol )
{
    LIB_BUFFER libBuffer( wxS( "acme-power" ) );
    loadAcmePower( libBuffer, acmePowerPath() );

    auto parent = std::make_unique<LIB_SYMBOL>( wxS( "TPS7A2033" ) );
    auto child = std::make_unique<LIB_SYMBOL>( wxS( "TPS7A2033_ALT" ) );
    child->SetParent( parent.get() );

    libBuffer.CreateBuffer( std::move( parent ), std::make_unique<SCH_SCREEN>(), true );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>(), true );

    std::shared_ptr<SYMBOL_BUFFER> saved = libBuffer.GetBuffer( wxS( "GND" ) );
    std::shared_ptr<SYMBOL_BUFFER> added = libBuffer.GetBuffer( wxS( "TPS7A2033" ) );
    std::shared_ptr<SYMBOL_BUFFER> derived = libBuffer.GetBuffer( wxS( "TPS7A2033_ALT" ) );
    BOOST_REQUIRE( saved && added && derived );

    BOOST_CHECK_EQUAL( libBuffer.RevertBuffer( *saved, true ), wxS( "GND" ) );

    // A never-saved parent stays while a symbol derives from it
    BOOST_CHECK_EQUAL( libBuffer.RevertBuffer( *added, true ), wxS( "TPS7A2033" ) );
    BOOST_CHECK( libBuffer.RevertBuffer( *derived, true ).IsEmpty() );
    BOOST_CHECK( libBuffer.RevertBuffer( *added, true ).IsEmpty() );

    BOOST_CHECK_EQUAL( libBuffer.GetBuffers().size(), 4 );
    BOOST_CHECK( libBuffer.GetSymbol( wxS( "GND" ) ) );
    BOOST_CHECK( !libBuffer.GetSymbol( wxS( "TPS7A2033" ) ) );
}


// Discarding a tab's edits must keep a pasted or new symbol, and keep it for the next save
BOOST_AUTO_TEST_CASE( DiscardKeepsNeverSavedSymbol )
{
    wxString tempDir = wxFileName::CreateTempFileName( wxS( "kicad_test_" ) );
    wxRemoveFile( tempDir );
    wxFileName::Mkdir( tempDir );
    wxString libPath = wxFileName( tempDir, wxS( "acme_power.kicad_sym" ) ).GetFullPath();

    BOOST_REQUIRE( wxCopyFile( acmePowerPath(), libPath ) );

    LIB_BUFFER libBuffer( wxS( "acme-power" ) );
    loadAcmePower( libBuffer, libPath );

    auto newScreen = std::make_unique<SCH_SCREEN>();
    newScreen->SetContentModified();
    libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( wxS( "TPS7A2033" ) ), std::move( newScreen ), true );

    std::shared_ptr<SYMBOL_BUFFER> added = libBuffer.GetBuffer( wxS( "TPS7A2033" ) );
    BOOST_REQUIRE( added );

    BOOST_CHECK_EQUAL( libBuffer.RevertBuffer( *added, false ), wxS( "TPS7A2033" ) );
    BOOST_CHECK( libBuffer.GetSymbol( wxS( "TPS7A2033" ) ) );
    BOOST_CHECK( added->IsModified() );

    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        BOOST_REQUIRE( libBuffer.SaveModifiedBuffers( libPath, &*plugin ) );
        plugin->SaveLibrary( libPath );
    }

    IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    BOOST_CHECK( plugin->LoadSymbol( libPath, wxS( "TPS7A2033" ) ) );

    wxFileName::Rmdir( tempDir, wxPATH_RMDIR_RECURSIVE );
}


// A symbol already written to the file must survive Revert even if the rest of its library save failed
BOOST_AUTO_TEST_CASE( RevertKeepsWrittenSymbol )
{
    wxString tempDir = wxFileName::CreateTempFileName( wxS( "kicad_test_" ) );
    wxRemoveFile( tempDir );
    wxFileName::Mkdir( tempDir );
    wxString libPath = wxFileName( tempDir, wxS( "acme_power.kicad_sym" ) ).GetFullPath();

    BOOST_REQUIRE( wxCopyFile( acmePowerPath(), libPath ) );

    LIB_BUFFER libBuffer( wxS( "acme-power" ) );
    loadAcmePower( libBuffer, libPath );

    auto newScreen = std::make_unique<SCH_SCREEN>();
    newScreen->SetContentModified();
    libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( wxS( "TPS7A2033" ) ), std::move( newScreen ), true );

    std::shared_ptr<SYMBOL_BUFFER> added = libBuffer.GetBuffer( wxS( "TPS7A2033" ) );
    BOOST_REQUIRE( added );

    IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    BOOST_REQUIRE( libBuffer.SaveModifiedBuffers( libPath, &*plugin ) );

    BOOST_CHECK_EQUAL( libBuffer.RevertBuffer( *added, true ), wxS( "TPS7A2033" ) );
    BOOST_CHECK( libBuffer.GetSymbol( wxS( "TPS7A2033" ) ) );

    wxFileName::Rmdir( tempDir, wxPATH_RMDIR_RECURSIVE );
}


static bool saveAs( LIB_BUFFER& aBuffer, const wxString& aPath, bool aReplacesOwnFile = false )
{
    IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    return aBuffer.SaveAs( aPath, &*plugin, aReplacesOwnFile );
}


// Save As must leave the buffer owing its own file a pending rename
BOOST_AUTO_TEST_CASE( SaveCopyKeepsPendingRename )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "R" ), wxS( "C" ) }, dir );

    LIB_BUFFER libBuffer( wxS( "lib" ) );
    bufferSymbols( libBuffer, path, { wxS( "R" ), wxS( "C" ) } );
    renameBuffer( libBuffer, *libBuffer.GetBuffer( wxS( "C" ) ), wxS( "C_Renamed" ) );

    BOOST_CHECK( saveAs( libBuffer, wxFileName( dir, wxS( "copy.kicad_sym" ) ).GetFullPath() ) );

    saveLibrary( libBuffer, path );
    BOOST_CHECK( !inLibrary( path, wxS( "C" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// A Save As that replaces the table entry must hand its new file a later rename
BOOST_AUTO_TEST_CASE( ReplacingSaveAsTakesLaterRename )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "C" ), wxS( "R" ) }, dir );
    wxString copyPath = wxFileName( dir, wxS( "copy.kicad_sym" ) ).GetFullPath();

    LIB_BUFFER libBuffer( wxS( "lib" ) );
    bufferSymbols( libBuffer, path, { wxS( "C" ), wxS( "R" ) } );

    SYMBOL_BUFFER& buf = *libBuffer.GetBuffer( wxS( "C" ) );
    renameBuffer( libBuffer, buf, wxS( "C_Exported" ) );
    BOOST_REQUIRE( saveAs( libBuffer, copyPath, true ) );

    renameBuffer( libBuffer, buf, wxS( "C_Later" ) );
    saveLibrary( libBuffer, copyPath );

    BOOST_CHECK( inLibrary( copyPath, wxS( "C_Later" ) ) );
    BOOST_CHECK( !inLibrary( copyPath, wxS( "C_Exported" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// An unpacked export must keep another library's file named as a renamed symbol was
BOOST_AUTO_TEST_CASE( SaveCopyToFolderKeepsOtherSymbolFiles )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "D" ) }, dir );
    wxString folder = wxFileName( dir, wxS( "export" ) ).GetFullPath();
    BOOST_REQUIRE( wxFileName::Mkdir( folder ) );

    LIB_BUFFER otherBuffer( wxS( "other" ) );
    bufferSymbols( otherBuffer, path, { wxS( "D" ) } );
    BOOST_REQUIRE( saveAs( otherBuffer, folder ) );

    LIB_BUFFER libBuffer( wxS( "lib" ) );
    bufferSymbols( libBuffer, path, { wxS( "D" ) } );
    renameBuffer( libBuffer, *libBuffer.GetBuffer( wxS( "D" ) ), wxS( "D_New" ) );
    BOOST_REQUIRE( saveAs( libBuffer, folder ) );

    BOOST_CHECK( inLibrary( folder, wxS( "D" ) ) );
    BOOST_CHECK( inLibrary( folder, wxS( "D_New" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// An export over an earlier one must leave only the symbols the library now has
BOOST_AUTO_TEST_CASE( SaveCopyOverExportKeepsOnlyCurrentSymbols )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "R" ), wxS( "C" ) }, dir );
    wxString copyPath = wxFileName( dir, wxS( "copy.kicad_sym" ) ).GetFullPath();

    LIB_BUFFER libBuffer( wxS( "lib" ) );
    bufferSymbols( libBuffer, path, { wxS( "R" ), wxS( "C" ) } );
    BOOST_REQUIRE( saveAs( libBuffer, copyPath ) );

    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "R" ) ) ) );
    BOOST_REQUIRE( saveAs( libBuffer, copyPath ) );

    BOOST_CHECK( inLibrary( copyPath, wxS( "C" ) ) );
    BOOST_CHECK( !inLibrary( copyPath, wxS( "R" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// Symbols whose file names differ only in case must both survive an unpacked save
BOOST_AUTO_TEST_CASE( FolderSaveKeepsSymbolsDifferingInCase )
{
    wxString dir;
    makeTempLibrary( {}, dir );
    wxString folder = wxFileName( dir, wxS( "export" ) ).GetFullPath();
    BOOST_REQUIRE( wxFileName::Mkdir( folder ) );

    {
        IO_RELEASER<SCH_IO>         plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        std::map<std::string, UTF8> properties{ { SCH_IO_KICAD_SEXPR::PropBuffering, "" } };

        for( const wxString& name : { wxS( "part" ), wxS( "Part" ) } )
            plugin->SaveSymbol( folder, std::make_unique<LIB_SYMBOL>( name ), &properties );

        plugin->SaveLibrary( folder );
    }

    BOOST_CHECK( inLibrary( folder, wxS( "part" ) ) );
    BOOST_CHECK( inLibrary( folder, wxS( "Part" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// A case-only rename in an unpacked library must leave only the new name
BOOST_AUTO_TEST_CASE( FolderSaveTakesCaseOnlyRename )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "part" ) }, dir );
    wxString folder = wxFileName( dir, wxS( "export" ) ).GetFullPath();
    BOOST_REQUIRE( wxFileName::Mkdir( folder ) );

    LIB_BUFFER source( wxS( "lib" ) );
    bufferSymbols( source, path, { wxS( "part" ) } );
    BOOST_REQUIRE( saveAs( source, folder ) );

    LIB_BUFFER libBuffer( wxS( "export" ) );
    bufferSymbols( libBuffer, folder, { wxS( "part" ) } );
    renameBuffer( libBuffer, *libBuffer.GetBuffer( wxS( "part" ) ), wxS( "Part" ) );
    saveLibrary( libBuffer, folder );

    BOOST_CHECK( inLibrary( folder, wxS( "Part" ) ) );
    BOOST_CHECK( !inLibrary( folder, wxS( "part" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// Save As must keep a grandchild's parent when the buffer holds a child before its root
BOOST_AUTO_TEST_CASE( SaveCopyKeepsGrandchildParent )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "C" ), wxS( "D" ), wxS( "P" ) }, dir );
    wxString copyPath = wxFileName( dir, wxS( "copy.kicad_sym" ) ).GetFullPath();

    LIB_BUFFER libBuffer( wxS( "lib" ) );
    bufferSymbols( libBuffer, path, { wxS( "C" ), wxS( "D" ), wxS( "P" ) } );
    libBuffer.GetSymbol( wxS( "C" ) )->SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    libBuffer.GetSymbol( wxS( "D" ) )->SetParent( libBuffer.GetSymbol( wxS( "C" ) ) );

    BOOST_REQUIRE( saveAs( libBuffer, copyPath ) );

    IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    LIB_SYMBOL*         c = plugin->LoadSymbol( copyPath, wxS( "C" ) );
    LIB_SYMBOL*         d = plugin->LoadSymbol( copyPath, wxS( "D" ) );
    BOOST_REQUIRE( c && d );
    BOOST_CHECK( d->GetParent().lock().get() == c );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// Buffering a library must buffer each symbol once, even when a grandchild comes before its parent
BOOST_AUTO_TEST_CASE( BufferOriginalsTakesParentsFirst )
{
    LIB_SYMBOL root( wxS( "R" ) );
    LIB_SYMBOL middle( wxS( "M" ) );
    LIB_SYMBOL leaf( wxS( "L" ) );
    middle.SetParent( &root );
    leaf.SetParent( &middle );

    LIB_BUFFER libBuffer( wxS( "lib" ) );
    libBuffer.BufferOriginals( { &leaf, &middle, &root } );

    BOOST_CHECK_EQUAL( libBuffer.GetBuffers().size(), 3 );
    BOOST_CHECK( libBuffer.GetSymbol( wxS( "M" ) )->GetParent().lock().get() == libBuffer.GetSymbol( wxS( "R" ) ) );
}


// Replacing a derived symbol in the plugin cache must keep the symbols derived from it
BOOST_AUTO_TEST_CASE( ReplacingParentKeepsGrandchild )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "C" ), wxS( "M" ), wxS( "R" ) }, dir );

    LIB_BUFFER libBuffer( wxS( "lib" ) );
    bufferSymbols( libBuffer, path, { wxS( "C" ), wxS( "M" ), wxS( "R" ) } );
    libBuffer.GetSymbol( wxS( "M" ) )->SetParent( libBuffer.GetSymbol( wxS( "R" ) ) );
    libBuffer.GetSymbol( wxS( "C" ) )->SetParent( libBuffer.GetSymbol( wxS( "M" ) ) );
    saveLibrary( libBuffer, path );

    IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    plugin->SaveSymbol( path, std::make_unique<LIB_SYMBOL>( *libBuffer.GetSymbol( wxS( "M" ) ) ) );

    IO_RELEASER<SCH_IO> reader( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    LIB_SYMBOL*         c = reader->LoadSymbol( path, wxS( "C" ) );
    LIB_SYMBOL*         m = reader->LoadSymbol( path, wxS( "M" ) );
    BOOST_REQUIRE( c && m );
    BOOST_CHECK( c->GetParent().lock().get() == m );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// Reverting a symbol saved under a parent the file does not hold yet must keep it derived
BOOST_AUTO_TEST_CASE( RevertKeepsNewParentOfSavedChild )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "C" ) }, dir );

    LIB_BUFFER libBuffer( wxS( "lib" ) );
    bufferSymbols( libBuffer, path, { wxS( "C" ) } );
    libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( wxS( "Q" ) ), std::make_unique<SCH_SCREEN>(), true );

    SYMBOL_BUFFER& child = *libBuffer.GetBuffer( wxS( "C" ) );
    child.GetSymbol().SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );
    saveLibrary( libBuffer, path );

    libBuffer.RevertBuffer( child, false );
    BOOST_CHECK( child.GetSymbol().IsDerived() );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// Reverting a symbol must bring back its deleted saved parent, and a save must keep it in the file
BOOST_AUTO_TEST_CASE( RevertRestoresDeletedParent )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "C" ), wxS( "P" ), wxS( "Q" ) }, dir );

    LIB_BUFFER libBuffer( wxS( "lib" ) );
    bufferSymbols( libBuffer, path, { wxS( "C" ), wxS( "P" ), wxS( "Q" ) } );

    SYMBOL_BUFFER& child = *libBuffer.GetBuffer( wxS( "C" ) );
    child.GetSymbol().SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    saveLibrary( libBuffer, path );

    // A replacement P, deleted too, leaves a second deletion of that name
    child.GetSymbol().SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );
    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "P" ) ) ) );
    libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( wxS( "P" ) ), std::make_unique<SCH_SCREEN>(), true );
    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "P" ) ) ) );

    libBuffer.RevertBuffer( child, false );

    {
        IO_RELEASER<SCH_IO> plugin( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        BOOST_REQUIRE( libBuffer.SaveModifiedBuffers( path, &*plugin ) );
        BOOST_CHECK( libBuffer.RemoveDeletedSymbols( path, &*plugin ) );
        plugin->SaveLibrary( path );
    }

    libBuffer.ClearAddedAndDeletedBufferLists();

    LIB_SYMBOL* parent = libBuffer.GetSymbol( wxS( "P" ) );
    BOOST_CHECK( parent && child.GetSymbol().GetParent().lock().get() == parent );
    BOOST_CHECK( inLibrary( path, wxS( "P" ) ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// A revert must not restore a deleted parent under a name the reverted symbol takes back
BOOST_AUTO_TEST_CASE( RevertRefusesParentNameTakenBack )
{
    wxString dir;
    wxString path = makeTempLibrary( { wxS( "C" ), wxS( "P" ), wxS( "Q" ) }, dir );

    LIB_BUFFER libBuffer( wxS( "lib" ) );
    bufferSymbols( libBuffer, path, { wxS( "C" ), wxS( "P" ), wxS( "Q" ) } );

    SYMBOL_BUFFER& child = *libBuffer.GetBuffer( wxS( "C" ) );
    child.GetSymbol().SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    saveLibrary( libBuffer, path );

    renameBuffer( libBuffer, child, wxS( "D" ) );
    child.GetSymbol().SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );
    renameBuffer( libBuffer, *libBuffer.GetBuffer( wxS( "P" ) ), wxS( "C" ) );
    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "C" ) ) ) );

    BOOST_CHECK( !libBuffer.CanRevertBuffer( child, false ) );
    BOOST_CHECK_EQUAL( libBuffer.RevertBuffer( child, false ), wxS( "D" ) );

    wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
}


// Dropping a never-saved symbol must keep it while a revert can restore a symbol derived from it
BOOST_AUTO_TEST_CASE( DropKeepsParentOfRevertableChild )
{
    LIB_BUFFER libBuffer( wxS( "lib" ) );

    for( const wxString& name : { wxS( "P" ), wxS( "Q" ) } )
        libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( name ), std::make_unique<SCH_SCREEN>(), true );

    auto child = std::make_unique<LIB_SYMBOL>( wxS( "C" ) );
    child->SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>(), true );

    SYMBOL_BUFFER& childBuf = *libBuffer.GetBuffer( wxS( "C" ) );
    childBuf.GetSymbol().SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );

    BOOST_CHECK( !libBuffer.RevertBuffer( *libBuffer.GetBuffer( wxS( "P" ) ), true ).IsEmpty() );
    libBuffer.RevertBuffer( childBuf, false );

    LIB_SYMBOL* parent = libBuffer.GetSymbol( wxS( "P" ) );
    BOOST_CHECK( parent && childBuf.GetSymbol().GetParent().lock().get() == parent );
}


// Dropping a never-saved symbol must not keep it for a deleted symbol that no revert brings back
BOOST_AUTO_TEST_CASE( DropReleasesParentOfDeletedChild )
{
    LIB_BUFFER libBuffer( wxS( "lib" ) );
    libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( wxS( "P" ) ), std::make_unique<SCH_SCREEN>(), true );

    auto child = std::make_unique<LIB_SYMBOL>( wxS( "C" ) );
    child->SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>(), true );
    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "C" ) ) ) );

    BOOST_CHECK( libBuffer.RevertBuffer( *libBuffer.GetBuffer( wxS( "P" ) ), true ).IsEmpty() );
    BOOST_CHECK( !libBuffer.GetBuffer( wxS( "P" ) ) );
}


// A revert must not restore a deleted parent beside a new symbol whose name differs only in case
BOOST_AUTO_TEST_CASE( RevertRefusesParentNameDifferingInCase )
{
    LIB_BUFFER libBuffer( wxS( "lib" ) );

    for( const wxString& name : { wxS( "Parent" ), wxS( "Q" ) } )
        libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( name ), std::make_unique<SCH_SCREEN>(), true );

    auto child = std::make_unique<LIB_SYMBOL>( wxS( "C" ) );
    child->SetParent( libBuffer.GetSymbol( wxS( "Parent" ) ) );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>(), true );

    SYMBOL_BUFFER& childBuf = *libBuffer.GetBuffer( wxS( "C" ) );
    childBuf.GetSymbol().SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );
    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "Parent" ) ) ) );
    libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( wxS( "parent" ) ), std::make_unique<SCH_SCREEN>(), true );

    BOOST_CHECK( !libBuffer.CanRevertBuffer( childBuf, false ) );
}


// A revert that keeps a symbol's name must not depend on other buffers of that name
BOOST_AUTO_TEST_CASE( RevertIgnoresDuplicateOfKeptName )
{
    LIB_BUFFER libBuffer( wxS( "lib" ) );

    for( int i = 0; i < 2; ++i )
        libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( wxS( "M" ) ), std::make_unique<SCH_SCREEN>() );

    BOOST_CHECK( libBuffer.CanRevertBuffer( *libBuffer.GetBuffer( wxS( "M" ) ), false ) );
}


// A revert must not take back a name another symbol took since
BOOST_AUTO_TEST_CASE( RevertRefusesNameTakenSince )
{
    LIB_BUFFER libBuffer( wxS( "lib" ) );

    for( const wxString& name : { wxS( "P" ), wxS( "Q" ) } )
        libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( name ), std::make_unique<SCH_SCREEN>(), true );

    auto child = std::make_unique<LIB_SYMBOL>( wxS( "C" ) );
    child->SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>(), true );

    libBuffer.GetSymbol( wxS( "C" ) )->SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );
    renameBuffer( libBuffer, *libBuffer.GetBuffer( wxS( "P" ) ), wxS( "P2" ) );
    libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( wxS( "P" ) ), std::make_unique<SCH_SCREEN>(), true );

    BOOST_CHECK_EQUAL( libBuffer.RevertBuffer( *libBuffer.GetBuffer( wxS( "P2" ) ), true ), wxS( "P2" ) );
}


// Dropping a never-saved symbol must keep it while a deleted ancestor a revert restores can revert to it
BOOST_AUTO_TEST_CASE( DropKeepsSavedParentOfDeletedAncestor )
{
    LIB_BUFFER libBuffer( wxS( "lib" ) );

    for( const wxString& name : { wxS( "P" ), wxS( "Q" ) } )
        libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( name ), std::make_unique<SCH_SCREEN>(), true );

    auto middle = std::make_unique<LIB_SYMBOL>( wxS( "M" ) );
    middle->SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    libBuffer.CreateBuffer( std::move( middle ), std::make_unique<SCH_SCREEN>(), true );

    auto child = std::make_unique<LIB_SYMBOL>( wxS( "C" ) );
    child->SetParent( libBuffer.GetSymbol( wxS( "M" ) ) );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>(), true );

    for( const wxString& name : { wxS( "M" ), wxS( "C" ) } )
        libBuffer.GetSymbol( name )->SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );

    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "M" ) ) ) );
    BOOST_CHECK( !libBuffer.RevertBuffer( *libBuffer.GetBuffer( wxS( "P" ) ), true ).IsEmpty() );
}


// Dropping a never-saved symbol must keep it when it closes the cycle that refuses a revert
BOOST_AUTO_TEST_CASE( DropKeepsSymbolInCyclicRevertPath )
{
    LIB_BUFFER libBuffer( wxS( "lib" ) );

    for( const wxString& name : { wxS( "M" ), wxS( "Q" ) } )
        libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( name ), std::make_unique<SCH_SCREEN>() );

    auto child = std::make_unique<LIB_SYMBOL>( wxS( "C" ) );
    child->SetParent( libBuffer.GetSymbol( wxS( "M" ) ) );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>() );
    libBuffer.GetSymbol( wxS( "C" ) )->SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );

    auto added = std::make_unique<LIB_SYMBOL>( wxS( "P" ) );
    added->SetParent( libBuffer.GetSymbol( wxS( "C" ) ) );
    libBuffer.CreateBuffer( std::move( added ), std::make_unique<SCH_SCREEN>(), true );

    libBuffer.GetSymbol( wxS( "M" ) )->SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "M" ) ) ) );

    BOOST_CHECK( !libBuffer.RevertBuffer( *libBuffer.GetBuffer( wxS( "P" ) ), true ).IsEmpty() );
}


// Dropping a never-saved symbol must ignore its own saved ancestors
BOOST_AUTO_TEST_CASE( DropIgnoresOwnSavedAncestors )
{
    LIB_BUFFER libBuffer( wxS( "lib" ) );

    for( const wxString& name : { wxS( "P" ), wxS( "Q" ) } )
        libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( name ), std::make_unique<SCH_SCREEN>(), true );

    auto child = std::make_unique<LIB_SYMBOL>( wxS( "C" ) );
    child->SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>(), true );

    libBuffer.GetSymbol( wxS( "C" ) )->SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );
    libBuffer.GetSymbol( wxS( "P" ) )->SetParent( libBuffer.GetSymbol( wxS( "C" ) ) );
    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "P" ) ) ) );

    BOOST_CHECK( libBuffer.RevertBuffer( *libBuffer.GetBuffer( wxS( "C" ) ), true ).IsEmpty() );
}


// A revert that drops a never-saved symbol must not need its saved parent
BOOST_AUTO_TEST_CASE( DropIgnoresTakenParentName )
{
    LIB_BUFFER libBuffer( wxS( "lib" ) );

    for( const wxString& name : { wxS( "P" ), wxS( "Q" ) } )
        libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( name ), std::make_unique<SCH_SCREEN>(), true );

    auto child = std::make_unique<LIB_SYMBOL>( wxS( "C" ) );
    child->SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>(), true );

    SYMBOL_BUFFER& childBuf = *libBuffer.GetBuffer( wxS( "C" ) );
    childBuf.GetSymbol().SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );
    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "P" ) ) ) );
    libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( wxS( "P" ) ), std::make_unique<SCH_SCREEN>(), true );

    BOOST_CHECK( libBuffer.CanRevertBuffer( childBuf, true ) );
    BOOST_CHECK( !libBuffer.CanRevertBuffer( childBuf, false ) );
}


// Dropping a never-saved symbol must keep it while a deleted symbol a revert brings back derives from it
BOOST_AUTO_TEST_CASE( DropKeepsParentOfDeletedAncestor )
{
    LIB_BUFFER libBuffer( wxS( "lib" ) );

    for( const wxString& name : { wxS( "P" ), wxS( "Q" ), wxS( "R" ) } )
        libBuffer.CreateBuffer( std::make_unique<LIB_SYMBOL>( name ), std::make_unique<SCH_SCREEN>(), true );

    // C was created under M, then M moved to P and C to Q before M was deleted
    auto middle = std::make_unique<LIB_SYMBOL>( wxS( "M" ) );
    middle->SetParent( libBuffer.GetSymbol( wxS( "R" ) ) );
    libBuffer.CreateBuffer( std::move( middle ), std::make_unique<SCH_SCREEN>(), true );

    auto child = std::make_unique<LIB_SYMBOL>( wxS( "C" ) );
    child->SetParent( libBuffer.GetSymbol( wxS( "M" ) ) );
    libBuffer.CreateBuffer( std::move( child ), std::make_unique<SCH_SCREEN>(), true );

    SYMBOL_BUFFER& childBuf = *libBuffer.GetBuffer( wxS( "C" ) );
    childBuf.GetSymbol().SetParent( libBuffer.GetSymbol( wxS( "Q" ) ) );
    libBuffer.GetSymbol( wxS( "M" ) )->SetParent( libBuffer.GetSymbol( wxS( "P" ) ) );
    BOOST_REQUIRE( libBuffer.DeleteBuffer( *libBuffer.GetBuffer( wxS( "M" ) ) ) );

    libBuffer.RevertBuffer( *libBuffer.GetBuffer( wxS( "P" ) ), true );
    libBuffer.RevertBuffer( childBuf, false );

    LIB_SYMBOL* restored = libBuffer.GetSymbol( wxS( "M" ) );
    BOOST_CHECK( restored && restored->IsDerived() );
}


BOOST_AUTO_TEST_SUITE_END()
