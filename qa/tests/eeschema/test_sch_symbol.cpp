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

#include <settings/settings_manager.h>
#include <sch_screen.h>
#include <schematic.h>
#include <locale_io.h>
#include <schematic_utils/schematic_file_util.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include "eeschema_test_utils.h"
#include <sch_symbol.h>
#include <sch_edit_frame.h>
#include <sch_commit.h>
#include <wildcards_and_files_ext.h>
#include <lib_symbol.h>
#include <eda_search_data.h>
#include <sim/sim_lib_mgr.h>
#include <sim/sim_model.h>
#include <reporter.h>

#include "tool/tool_manager.h"


class TEST_SCH_SYMBOL_FIXTURE : public KI_TEST::SCHEMATIC_TEST_FIXTURE
{
public:
    SCH_SYMBOL* GetFirstSymbol()
    {
        if( !m_schematic )
            return nullptr;

        SCH_SCREEN* screen = m_schematic->RootScreen();

        if( !screen )
            return nullptr;

        for( SCH_ITEM* item : screen->Items().OfType( SCH_SYMBOL_T ) )
        {
            SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

            if( symbol )
                return symbol;
        }

        return nullptr;
    }

    /// #SCH_SYMBOL object with no extra data set.
    SCH_SYMBOL m_symbol;
};


/**
 * Declare the test suite
 */
BOOST_FIXTURE_TEST_SUITE( SchSymbol, TEST_SCH_SYMBOL_FIXTURE )


/**
 * Check that we can get the default properties as expected.
 */
BOOST_AUTO_TEST_CASE( DefaultProperties )
{
}


/**
 * Test the orientation transform changes.
 */
BOOST_AUTO_TEST_CASE( Orientation )
{
    TRANSFORM t = m_symbol.GetTransform();

    m_symbol.SetOrientation( SYM_ORIENT_90 );
    t = m_symbol.GetTransform();
    m_symbol.SetTransform( TRANSFORM() );
    m_symbol.SetOrientation( SYM_ORIENT_180 );
    t = m_symbol.GetTransform();
    m_symbol.SetTransform( TRANSFORM() );
    m_symbol.SetOrientation( SYM_ORIENT_270 );
    t = m_symbol.GetTransform();
}


BOOST_AUTO_TEST_CASE( DuplicatePinMatchingPreservesStoredOrder )
{
    LoadSchematic( SchematicQAPath( wxS( "component_classes" ) ) );
    SCH_SYMBOL* source = nullptr;

    for( SCH_ITEM* item : m_schematic->RootScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        auto* candidate = static_cast<SCH_SYMBOL*>( item );
        std::set<wxString> numbers;

        for( const auto& pin : candidate->GetRawPins() )
            numbers.insert( pin->GetNumber() );

        if( numbers.size() >= 3 && numbers.size() == candidate->GetRawPins().size() )
        {
            source = candidate;
            break;
        }
    }

    BOOST_REQUIRE( source );
    std::unique_ptr<SCH_SYMBOL>            symbol( static_cast<SCH_SYMBOL*>( source->Clone() ) );
    std::vector<std::unique_ptr<SCH_PIN>>& pins = symbol->GetRawPins();
    const wxString                         number = pins.front()->GetNumber();
    const size_t                           originalCount = pins.size();
    pins.emplace_back( static_cast<SCH_PIN*>( pins.front()->Duplicate( false ) ) );

    // Oppose allocation order so the saved order cannot pass by allocator coincidence.
    const auto opposeAllocationOrder =
            [&]
            {
                std::sort( pins.begin(), pins.end(), []( const auto& a, const auto& b )
                           { return std::less<SCH_PIN*>{}( b.get(), a.get() ); } );
            };

    const auto numbered =
            [&]( const auto& pin )
            {
                return pin->GetNumber() == number;
            };

    opposeAllocationOrder();
    const KIID expected = ( *std::find_if( pins.begin(), pins.end(), numbered ) )->m_Uuid;
    symbol->UpdatePins();
    BOOST_CHECK_EQUAL( pins.size(), originalCount );

    for( int pass = 0; pass < 2; ++pass )
    {
        const auto retained = std::find_if( pins.begin(), pins.end(), numbered );
        BOOST_REQUIRE( retained != pins.end() );
        BOOST_CHECK( ( *retained )->m_Uuid == expected );
        symbol->UpdatePins();
    }

    opposeAllocationOrder();
    const std::vector<SCH_PIN*> libraryPins = symbol->GetLibSymbolRef()->GetGraphicalPins( ALL_UNITS, ALL_BODY_STYLES );
    BOOST_REQUIRE_EQUAL( libraryPins.size(), pins.size() );
    const wxString commonNumber = libraryPins.front()->GetNumber();
    std::map<const SCH_PIN*, KIID> expectedMapping;

    for( size_t i = 0; i < pins.size(); ++i )
    {
        expectedMapping.emplace( libraryPins[i], pins[i]->m_Uuid );
        pins[i]->SetNumber( commonNumber );
    }

    // Only the first library pin matches; the others must reuse saved pins in order.
    symbol->UpdatePins();
    BOOST_REQUIRE_EQUAL( pins.size(), originalCount );

    for( const std::unique_ptr<SCH_PIN>& pin : pins )
    {
        BOOST_REQUIRE( expectedMapping.contains( pin->GetLibPin() ) );
        BOOST_CHECK( pin->m_Uuid == expectedMapping.at( pin->GetLibPin() ) );
    }
}


/**
 * Test symbol variant handling.
 */
BOOST_AUTO_TEST_CASE( SchSymbolVariantTest )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_CHECK( symbol );

    // Test for an empty (non-existant) variant.
    wxString                          variantName = wxS( "Variant1" );
    std::optional<SCH_SYMBOL_VARIANT> variant = symbol->GetVariant( m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( !variant );

    // Test DNP property variant.
    BOOST_CHECK( !symbol->GetDNP() );
    symbol->SetDNP( true, &m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( symbol->GetDNP( &m_schematic->Hierarchy()[0], variantName ) );

    // Test exclude from BOM property variant.
    BOOST_CHECK( !symbol->GetExcludedFromBOM() );
    symbol->SetExcludedFromBOM( true, &m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( symbol->GetExcludedFromBOM( &m_schematic->Hierarchy()[0], variantName ) );

    // Test exclude from simulation property variant.
    BOOST_CHECK( !symbol->GetExcludedFromSim() );
    symbol->SetExcludedFromSim( true, &m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( symbol->GetExcludedFromSim( &m_schematic->Hierarchy()[0], variantName ) );

    // Test exclude from board property variant.
    BOOST_CHECK( !symbol->GetExcludedFromBoard() );
    symbol->SetExcludedFromBoard( true, &m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( symbol->GetExcludedFromBoard( &m_schematic->Hierarchy()[0], variantName ) );

    // Test exclude from position files property variant.
    BOOST_CHECK( !symbol->GetExcludedFromPosFiles() );
    symbol->SetExcludedFromPosFiles( true, &m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( symbol->GetExcludedFromPosFiles( &m_schematic->Hierarchy()[0], variantName ) );

    // Test a value field variant change.
    BOOST_CHECK( symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0], INTERNAL )
                    == wxS( "1K" ) );
    symbol->GetField( FIELD_T::VALUE )->SetText( wxS( "10K" ), &m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0], INTERNAL, variantName )
                    == wxS( "10K" ) );
    // BOOST_CHECK( symbol->GetFieldText( FIELD_T::VALUE, &m_schematic->Hierarchy()[0], variantName ) == wxS( "10K" ) );
}


/**
 * Test field addition and retrieval by name.
 * Verifies that GetField(wxString) returns null for non-existent fields and that
 * AddField properly creates new fields (fix for issue #22628).
 */
BOOST_AUTO_TEST_CASE( FieldAdditionByName )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString newFieldName = wxS( "Sim.Library" );

    // GetField by name should return null for non-existent field
    const SCH_FIELD* existing = symbol->GetField( newFieldName );
    BOOST_CHECK( existing == nullptr );

    // Create a field to add
    SCH_FIELD newField( symbol, FIELD_T::USER, newFieldName );
    newField.SetText( wxS( "test_model.lib" ) );

    // AddField should add the field and return a valid pointer
    SCH_FIELD* addedField = symbol->AddField( newField );
    BOOST_REQUIRE( addedField != nullptr );

    // After setting the parent, verify the field is correctly configured
    addedField->SetParent( symbol );
    BOOST_CHECK( addedField->GetParent() == symbol );

    // Now GetField should find the newly added field
    const SCH_FIELD* found = symbol->GetField( newFieldName );
    BOOST_REQUIRE( found != nullptr );
    BOOST_CHECK( found->GetText() == wxS( "test_model.lib" ) );
}


/**
 * Regression test for backannotation unit-swap undo.
 *
 * Undo restores symbols by swapping the current item image with the saved one through
 * SCH_ITEM::SwapItemData().  A symbol whose unit was changed by backannotation must come back
 * with both its per-sheet unit selection and its cached base unit in sync, otherwise the UI can
 * show the restored unit letter while still drawing the other unit's pin numbers.
 */
BOOST_AUTO_TEST_CASE( UndoSwapItemDataRestoresUnitPinDisplayState )
{
    LoadSchematic( SchematicQAPath( wxS( "component_classes" ) ) );
    BOOST_REQUIRE( m_schematic );

    SCH_SHEET_LIST hierarchy = m_schematic->Hierarchy();
    BOOST_REQUIRE( !hierarchy.empty() );

    const SCH_SHEET_PATH& sheet = hierarchy[0];
    SCH_SYMBOL*           symbol = nullptr;

    for( SCH_ITEM* item : m_schematic->RootScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL* candidate = static_cast<SCH_SYMBOL*>( item );

        if( candidate->GetRef( &sheet, false ) == wxS( "U1" )
            && candidate->GetUnitSelection( &sheet ) == 1 )
        {
            symbol = candidate;
            break;
        }
    }

    BOOST_REQUIRE( symbol );

    auto pinNumbers =
            []( const std::vector<SCH_PIN*>& aPins )
            {
                std::set<wxString> numbers;

                for( SCH_PIN* pin : aPins )
                    numbers.insert( pin->GetNumber() );

                return numbers;
            };

    const std::set<wxString> unitAPins = { wxS( "1" ), wxS( "2" ), wxS( "3" ) };
    const std::set<wxString> unitBPins = { wxS( "5" ), wxS( "6" ), wxS( "7" ) };

    BOOST_CHECK_EQUAL( symbol->GetUnitSelection( &sheet ), 1 );
    BOOST_CHECK_EQUAL( symbol->GetUnit(), 1 );
    BOOST_CHECK( pinNumbers( symbol->GetLibPins() ) == unitAPins );

    std::unique_ptr<SCH_SYMBOL> undoImage( static_cast<SCH_SYMBOL*>( symbol->Clone() ) );

    symbol->SetUnitSelection( &sheet, 2 );
    symbol->SetUnit( 2 );

    BOOST_CHECK_EQUAL( symbol->GetUnitSelection( &sheet ), 2 );
    BOOST_CHECK_EQUAL( symbol->GetUnit(), 2 );
    BOOST_CHECK( pinNumbers( symbol->GetLibPins() ) == unitBPins );

    symbol->SwapItemData( undoImage.get() );
    symbol->UpdatePins();

    BOOST_CHECK_EQUAL( symbol->GetUnitSelection( &sheet ), 1 );
    BOOST_CHECK_EQUAL( symbol->GetUnit(), 1 );
    BOOST_CHECK( pinNumbers( symbol->GetLibPins() ) == unitAPins );

    BOOST_CHECK_EQUAL( undoImage->GetUnitSelection( &sheet ), 2 );
    BOOST_CHECK_EQUAL( undoImage->GetUnit(), 2 );
    BOOST_CHECK( pinNumbers( undoImage->GetLibPins() ) == unitBPins );
}


/**
 * Regression test for issue #23545.
 *
 * The symbol properties dialog called SetExcludedFromBoard() and SetExcludedFromPosFiles()
 * without variant parameters, causing them to modify the base property instead of the variant
 * override. When reading back via GetExcludedFromBoard/PosFiles with a variant name, the
 * stale variant value (from InitializeAttributes at variant creation time) was returned instead
 * of the user-intended value.
 *
 * This test simulates the dialog's TransferDataFromWindow call order to verify all five
 * boolean attributes survive a batch commit to the same variant.
 */
BOOST_AUTO_TEST_CASE( VariantDialogBatchCommit )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    SCH_SHEET_LIST        hierarchy = m_schematic->Hierarchy();
    const SCH_SHEET_PATH& sheet = hierarchy[0];
    wxString              variantName = wxS( "DialogTest" );

    // All base properties should start false.
    BOOST_CHECK( !symbol->GetDNP() );
    BOOST_CHECK( !symbol->GetExcludedFromBOM() );
    BOOST_CHECK( !symbol->GetExcludedFromSim() );
    BOOST_CHECK( !symbol->GetExcludedFromBoard() );
    BOOST_CHECK( !symbol->GetExcludedFromPosFiles() );

    // Simulate dialog_symbol_properties TransferDataFromWindow call order.
    // ExcludeFromSim is left unchecked (false), the other four are checked (true).
    symbol->SetExcludedFromSim( false, &sheet, variantName );
    symbol->SetExcludedFromBOM( true, &sheet, variantName );
    symbol->SetExcludedFromBoard( true, &sheet, variantName );
    symbol->SetExcludedFromPosFiles( true, &sheet, variantName );
    symbol->SetDNP( true, &sheet, variantName );

    // All four checked properties must read back as true through the variant.
    BOOST_CHECK( symbol->GetDNP( &sheet, variantName ) );
    BOOST_CHECK( symbol->GetExcludedFromBOM( &sheet, variantName ) );
    BOOST_CHECK( symbol->GetExcludedFromBoard( &sheet, variantName ) );
    BOOST_CHECK( symbol->GetExcludedFromPosFiles( &sheet, variantName ) );
    BOOST_CHECK( !symbol->GetExcludedFromSim( &sheet, variantName ) );

    // Base properties must remain unchanged.
    BOOST_CHECK( !symbol->GetDNP() );
    BOOST_CHECK( !symbol->GetExcludedFromBOM() );
    BOOST_CHECK( !symbol->GetExcludedFromBoard() );
    BOOST_CHECK( !symbol->GetExcludedFromPosFiles() );
}


/**
 * Test variant description methods.
 */
BOOST_AUTO_TEST_CASE( VariantDescription )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    wxString variantName = wxS( "TestVariant" );
    wxString description = wxS( "This is a test variant description" );

    // Add a variant
    m_schematic->AddVariant( variantName );
    BOOST_CHECK( m_schematic->GetVariantNames().contains( variantName ) );

    // Set description
    m_schematic->SetVariantDescription( variantName, description );
    BOOST_CHECK_EQUAL( m_schematic->GetVariantDescription( variantName ), description );

    // Empty description for non-existent variant
    BOOST_CHECK( m_schematic->GetVariantDescription( wxS( "NonExistent" ) ).IsEmpty() );

    // Clear description
    m_schematic->SetVariantDescription( variantName, wxEmptyString );
    BOOST_CHECK( m_schematic->GetVariantDescription( variantName ).IsEmpty() );
}


/**
 * Test ${VARIANT} text variable resolution.
 */
BOOST_AUTO_TEST_CASE( TextVariableVARIANT )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    wxString variantName = wxS( "MilitaryGrade" );

    // Add a variant and set it as current
    m_schematic->AddVariant( variantName );
    m_schematic->SetCurrentVariant( variantName );

    // Test that ${VARIANT} resolves to the current variant name
    wxString token = wxS( "VARIANT" );
    bool resolved = m_schematic->ResolveTextVar( &m_schematic->Hierarchy()[0], &token, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK_EQUAL( token, variantName );

    // Also test VARIANTNAME (legacy/alias)
    token = wxS( "VARIANTNAME" );
    resolved = m_schematic->ResolveTextVar( &m_schematic->Hierarchy()[0], &token, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK_EQUAL( token, variantName );

    // Empty variant
    m_schematic->SetCurrentVariant( wxEmptyString );
    token = wxS( "VARIANT" );
    resolved = m_schematic->ResolveTextVar( &m_schematic->Hierarchy()[0], &token, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK( token.IsEmpty() );
}


/**
 * Test ${VARIANT_DESC} text variable resolution.
 */
BOOST_AUTO_TEST_CASE( TextVariableVARIANT_DESC )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    wxString variantName = wxS( "IndustrialVariant" );
    wxString description = wxS( "Industrial temperature range components" );

    // Add a variant with description and set it as current
    m_schematic->AddVariant( variantName );
    m_schematic->SetVariantDescription( variantName, description );
    m_schematic->SetCurrentVariant( variantName );

    // Test that ${VARIANT_DESC} resolves to the variant description
    wxString token = wxS( "VARIANT_DESC" );
    bool resolved = m_schematic->ResolveTextVar( &m_schematic->Hierarchy()[0], &token, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK_EQUAL( token, description );

    // Test with no description set
    m_schematic->SetVariantDescription( variantName, wxEmptyString );
    token = wxS( "VARIANT_DESC" );
    resolved = m_schematic->ResolveTextVar( &m_schematic->Hierarchy()[0], &token, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK( token.IsEmpty() );
}


/**
 * Test RenameVariant preserves data.
 */
BOOST_AUTO_TEST_CASE( RenameVariantPreservesData )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString oldName = wxS( "OriginalVariant" );
    wxString newName = wxS( "RenamedVariant" );
    wxString description = wxS( "Original description" );

    // Set up the variant with data
    m_schematic->AddVariant( oldName );
    m_schematic->SetVariantDescription( oldName, description );
    m_schematic->SetCurrentVariant( oldName );

    // Set symbol variant properties
    symbol->SetDNP( true, &m_schematic->Hierarchy()[0], oldName );
    symbol->GetField( FIELD_T::VALUE )->SetText( wxS( "100K" ), &m_schematic->Hierarchy()[0], oldName );

    // Verify the data is set
    BOOST_CHECK( symbol->GetDNP( &m_schematic->Hierarchy()[0], oldName ) );
    BOOST_CHECK_EQUAL( symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0],
                                                                         INTERNAL, oldName ), wxS( "100K" ) );

    // Rename the variant
    m_schematic->RenameVariant( oldName, newName, nullptr );

    // Verify old name is gone
    BOOST_CHECK( !m_schematic->GetVariantNames().contains( oldName ) );

    // Verify new name exists
    BOOST_CHECK( m_schematic->GetVariantNames().contains( newName ) );

    // Verify description was preserved
    BOOST_CHECK_EQUAL( m_schematic->GetVariantDescription( newName ), description );

    // Verify current variant was updated
    BOOST_CHECK_EQUAL( m_schematic->GetCurrentVariant(), newName );

    // Verify symbol variant data was preserved
    BOOST_CHECK( symbol->GetDNP( &m_schematic->Hierarchy()[0], newName ) );
    BOOST_CHECK_EQUAL( symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0],
                                                                         INTERNAL, newName ), wxS( "100K" ) );
}


/**
 * Test CopyVariant creates an independent copy.
 */
BOOST_AUTO_TEST_CASE( CopyVariantCreatesIndependentCopy )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString sourceVariant = wxS( "SourceVariant" );
    wxString copyVariant = wxS( "CopiedVariant" );
    wxString description = wxS( "Source description" );

    // Set up the source variant
    m_schematic->AddVariant( sourceVariant );
    m_schematic->SetVariantDescription( sourceVariant, description );

    // Set symbol variant properties for source
    symbol->SetDNP( true, &m_schematic->Hierarchy()[0], sourceVariant );
    symbol->SetExcludedFromBOM( true, &m_schematic->Hierarchy()[0], sourceVariant );
    symbol->SetExcludedFromBoard( true, &m_schematic->Hierarchy()[0], sourceVariant );
    symbol->SetExcludedFromPosFiles( true, &m_schematic->Hierarchy()[0], sourceVariant );
    symbol->GetField( FIELD_T::VALUE )->SetText( wxS( "47K" ), &m_schematic->Hierarchy()[0], sourceVariant );

    // Copy the variant
    m_schematic->CopyVariant( sourceVariant, copyVariant, nullptr );

    // Verify both variants exist
    BOOST_CHECK( m_schematic->GetVariantNames().contains( sourceVariant ) );
    BOOST_CHECK( m_schematic->GetVariantNames().contains( copyVariant ) );

    // Verify description was copied
    BOOST_CHECK_EQUAL( m_schematic->GetVariantDescription( copyVariant ), description );

    // Verify symbol properties were copied
    BOOST_CHECK( symbol->GetDNP( &m_schematic->Hierarchy()[0], copyVariant ) );
    BOOST_CHECK( symbol->GetExcludedFromBOM( &m_schematic->Hierarchy()[0], copyVariant ) );
    BOOST_CHECK( symbol->GetExcludedFromBoard( &m_schematic->Hierarchy()[0], copyVariant ) );
    BOOST_CHECK( symbol->GetExcludedFromPosFiles( &m_schematic->Hierarchy()[0], copyVariant ) );
    BOOST_CHECK_EQUAL( symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0],
                                                                         INTERNAL, copyVariant ), wxS( "47K" ) );

    // Modify the copy and verify source is unchanged
    symbol->SetDNP( false, &m_schematic->Hierarchy()[0], copyVariant );
    symbol->GetField( FIELD_T::VALUE )->SetText( wxS( "100K" ), &m_schematic->Hierarchy()[0], copyVariant );

    // Source should still have original values
    BOOST_CHECK( symbol->GetDNP( &m_schematic->Hierarchy()[0], sourceVariant ) );
    BOOST_CHECK_EQUAL( symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0],
                                                                         INTERNAL, sourceVariant ), wxS( "47K" ) );

    // Copy should have modified values
    BOOST_CHECK( !symbol->GetDNP( &m_schematic->Hierarchy()[0], copyVariant ) );
    BOOST_CHECK_EQUAL( symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0],
                                                                         INTERNAL, copyVariant ), wxS( "100K" ) );
}


/**
 * Test variant field value difference detection.
 */
BOOST_AUTO_TEST_CASE( VariantFieldDifferenceDetection )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString variantName1 = wxS( "DiffTestVariant1" );
    wxString variantName2 = wxS( "DiffTestVariant2" );

    // Get the default value
    wxString defaultValue = symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0],
                                                                              INTERNAL );
    BOOST_CHECK_EQUAL( defaultValue, wxS( "1K" ) );

    // Add a variant and set a different value
    m_schematic->AddVariant( variantName1 );
    symbol->GetField( FIELD_T::VALUE )->SetText( wxS( "2.2K" ), &m_schematic->Hierarchy()[0], variantName1 );

    // Get variant value
    wxString variantValue = symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0],
                                                                              INTERNAL, variantName1 );
    BOOST_CHECK_EQUAL( variantValue, wxS( "2.2K" ) );

    // Verify values differ
    BOOST_CHECK( defaultValue != variantValue );

    // Add another variant with same value as default to verify equality detection
    m_schematic->AddVariant( variantName2 );
    symbol->GetField( FIELD_T::VALUE )->SetText( wxS( "1K" ), &m_schematic->Hierarchy()[0], variantName2 );
    wxString variantValue2 = symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0],
                                                                               INTERNAL, variantName2 );

    // Second variant should have the same value as default
    BOOST_CHECK_EQUAL( defaultValue, variantValue2 );
}


/**
 * Test variant DNP filtering for BOM.
 */
BOOST_AUTO_TEST_CASE( VariantDNPFiltering )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString variantName = wxS( "DNPVariant" );

    // By default, symbol should not be DNP
    BOOST_CHECK( !symbol->GetDNP() );
    BOOST_CHECK( !symbol->GetDNP( &m_schematic->Hierarchy()[0], wxEmptyString ) );

    // Add a variant where symbol is DNP
    m_schematic->AddVariant( variantName );
    symbol->SetDNP( true, &m_schematic->Hierarchy()[0], variantName );

    // Default should still not be DNP
    BOOST_CHECK( !symbol->GetDNP() );
    BOOST_CHECK( !symbol->GetDNP( &m_schematic->Hierarchy()[0], wxEmptyString ) );

    // Variant should be DNP
    BOOST_CHECK( symbol->GetDNP( &m_schematic->Hierarchy()[0], variantName ) );

    // Test exclude from BOM as well
    BOOST_CHECK( !symbol->GetExcludedFromBOM() );
    symbol->SetExcludedFromBOM( true, &m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( symbol->GetExcludedFromBOM( &m_schematic->Hierarchy()[0], variantName ) );
    BOOST_CHECK( !symbol->GetExcludedFromBOM( &m_schematic->Hierarchy()[0], wxEmptyString ) );

    // Test exclude from board as well
    BOOST_CHECK( !symbol->GetExcludedFromBoard() );
    symbol->SetExcludedFromBoard( true, &m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( symbol->GetExcludedFromBoard( &m_schematic->Hierarchy()[0], variantName ) );
    BOOST_CHECK( !symbol->GetExcludedFromBoard( &m_schematic->Hierarchy()[0], wxEmptyString ) );

    // Test exclude from position files as well
    BOOST_CHECK( !symbol->GetExcludedFromPosFiles() );
    symbol->SetExcludedFromPosFiles( true, &m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( symbol->GetExcludedFromPosFiles( &m_schematic->Hierarchy()[0], variantName ) );
    BOOST_CHECK( !symbol->GetExcludedFromPosFiles( &m_schematic->Hierarchy()[0], wxEmptyString ) );
}


/**
 * Test GetVariantNamesForUI returns properly formatted array.
 */
BOOST_AUTO_TEST_CASE( GetVariantNamesForUI )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    // Add some variants
    m_schematic->AddVariant( wxS( "Zebra" ) );
    m_schematic->AddVariant( wxS( "Alpha" ) );
    m_schematic->AddVariant( wxS( "Beta" ) );

    wxArrayString variantNames = m_schematic->GetVariantNamesForUI();

    // Should have at least 4 items (default + 3 variants)
    BOOST_CHECK( variantNames.GetCount() >= 4 );

    // First item should be the default placeholder
    // The actual string may vary but should represent "default"
    BOOST_CHECK( !variantNames[0].IsEmpty() );

    // Remaining items should be sorted
    // Alpha, Beta, Zebra
    bool foundAlpha = false;
    bool foundBeta = false;
    bool foundZebra = false;

    for( size_t i = 1; i < variantNames.GetCount(); i++ )
    {
        if( variantNames[i] == wxS( "Alpha" ) )
            foundAlpha = true;
        else if( variantNames[i] == wxS( "Beta" ) )
            foundBeta = true;
        else if( variantNames[i] == wxS( "Zebra" ) )
            foundZebra = true;
    }

    BOOST_CHECK( foundAlpha );
    BOOST_CHECK( foundBeta );
    BOOST_CHECK( foundZebra );
}


/**
 * Test that SetValueFieldText correctly persists variant field values.
 * This tests the fix for a bug where variant values were not saved because
 * GetVariant returned a copy instead of modifying the instance directly.
 */
BOOST_AUTO_TEST_CASE( SetValueFieldTextPersistsVariantValue )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString variantName = wxS( "PersistenceTest" );
    wxString newValue = wxS( "4.7K" );
    wxString defaultValue = symbol->GetField( FIELD_T::VALUE )->GetText();

    // Add the variant
    m_schematic->AddVariant( variantName );

    // Set value using SetValueFieldText (the function that had the bug)
    symbol->SetValueFieldText( newValue, &m_schematic->Hierarchy()[0], variantName );

    // Verify that the variant value was actually saved by reading it back
    std::optional<SCH_SYMBOL_VARIANT> variant = symbol->GetVariant( m_schematic->Hierarchy()[0], variantName );
    BOOST_REQUIRE( variant.has_value() );

    wxString fieldName = symbol->GetField( FIELD_T::VALUE )->GetName();
    BOOST_CHECK( variant->m_Fields.contains( fieldName ) );
    BOOST_CHECK_EQUAL( variant->m_Fields.at( fieldName ), newValue );

    // Verify through GetValue method as well
    wxString retrievedValue = symbol->GetValue( &m_schematic->Hierarchy()[0], RAW_VALUE, variantName );
    BOOST_CHECK_EQUAL( retrievedValue, newValue );

    // Verify default value is unchanged
    wxString retrievedDefault = symbol->GetValue( &m_schematic->Hierarchy()[0], RAW_VALUE, wxEmptyString );
    BOOST_CHECK_EQUAL( retrievedDefault, defaultValue );
}


/**
 * Test that SetFieldText works consistently with SetValueFieldText for the VALUE field.
 */
BOOST_AUTO_TEST_CASE( SetFieldTextAndSetValueFieldTextConsistency )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString variantName1 = wxS( "MethodTest1" );
    wxString variantName2 = wxS( "MethodTest2" );
    wxString value1 = wxS( "10K" );
    wxString value2 = wxS( "22K" );
    wxString fieldName = symbol->GetField( FIELD_T::VALUE )->GetName();

    m_schematic->AddVariant( variantName1 );
    m_schematic->AddVariant( variantName2 );

    // Set variant 1 using SetValueFieldText
    symbol->SetValueFieldText( value1, &m_schematic->Hierarchy()[0], variantName1 );

    // Set variant 2 using SetFieldText
    symbol->SetFieldText( fieldName, value2, &m_schematic->Hierarchy()[0], variantName2 );

    // Both methods should produce the same result structure
    std::optional<SCH_SYMBOL_VARIANT> variant1 = symbol->GetVariant( m_schematic->Hierarchy()[0], variantName1 );
    std::optional<SCH_SYMBOL_VARIANT> variant2 = symbol->GetVariant( m_schematic->Hierarchy()[0], variantName2 );

    BOOST_REQUIRE( variant1.has_value() );
    BOOST_REQUIRE( variant2.has_value() );

    BOOST_CHECK( variant1->m_Fields.contains( fieldName ) );
    BOOST_CHECK( variant2->m_Fields.contains( fieldName ) );

    BOOST_CHECK_EQUAL( variant1->m_Fields.at( fieldName ), value1 );
    BOOST_CHECK_EQUAL( variant2->m_Fields.at( fieldName ), value2 );

    // Verify through GetValue
    BOOST_CHECK_EQUAL( symbol->GetValue( &m_schematic->Hierarchy()[0], RAW_VALUE, variantName1 ), value1 );
    BOOST_CHECK_EQUAL( symbol->GetValue( &m_schematic->Hierarchy()[0], RAW_VALUE, variantName2 ), value2 );

    // Verify through GetFieldText
    BOOST_CHECK_EQUAL( symbol->GetFieldText( fieldName, &m_schematic->Hierarchy()[0], variantName1 ), value1 );
    BOOST_CHECK_EQUAL( symbol->GetFieldText( fieldName, &m_schematic->Hierarchy()[0], variantName2 ), value2 );
}


/**
 * Test variant name handling in eeschema.
 * Note: Unlike PCB, eeschema variant lookups are currently case-sensitive.
 */
BOOST_AUTO_TEST_CASE( VariantNameHandling )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString variantName = wxS( "ProductionVariant" );

    // Add variant with specific casing
    m_schematic->AddVariant( variantName );

    // Set DNP on variant
    symbol->SetDNP( true, &m_schematic->Hierarchy()[0], variantName );

    // Verify with exact case - this should work
    BOOST_CHECK( symbol->GetDNP( &m_schematic->Hierarchy()[0], wxS( "ProductionVariant" ) ) );

    // Verify variant exists
    BOOST_CHECK( m_schematic->GetVariantNames().contains( wxS( "ProductionVariant" ) ) );

    // Set and get current variant
    m_schematic->SetCurrentVariant( variantName );
    BOOST_CHECK_EQUAL( m_schematic->GetCurrentVariant(), variantName );

    // Unknown variant should return base DNP (false)
    BOOST_CHECK( !symbol->GetDNP( &m_schematic->Hierarchy()[0], wxS( "NonExistentVariant" ) ) );
}


/**
 * Test variant deletion clears symbol variant data.
 */
BOOST_AUTO_TEST_CASE( VariantDeletionCascade )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString variantName = wxS( "DeleteMe" );

    // Add variant and set properties
    m_schematic->AddVariant( variantName );
    symbol->SetDNP( true, &m_schematic->Hierarchy()[0], variantName );
    symbol->GetField( FIELD_T::VALUE )->SetText( wxS( "DeletedValue" ), &m_schematic->Hierarchy()[0], variantName );

    // Verify data is set
    BOOST_CHECK( symbol->GetDNP( &m_schematic->Hierarchy()[0], variantName ) );
    std::optional<SCH_SYMBOL_VARIANT> variant = symbol->GetVariant( m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK( variant.has_value() );

    // Delete the variant
    TOOL_MANAGER manager;
    manager.SetEnvironment( m_schematic.get(), nullptr, nullptr, nullptr, nullptr );
    SCH_COMMIT commit( &manager );
    m_schematic->DeleteVariant( variantName, &commit );

    // Variant should no longer exist at schematic level
    BOOST_CHECK( !m_schematic->GetVariantNames().contains( variantName ) );

    // After deletion, querying DNP for non-existent variant should return base value
    BOOST_CHECK( !symbol->GetDNP( &m_schematic->Hierarchy()[0], variantName ) );
}


/**
 * Test variant field values with unicode and special characters.
 */
BOOST_AUTO_TEST_CASE( VariantFieldUnicodeAndSpecialChars )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString variantName = wxS( "UnicodeTest" );
    m_schematic->AddVariant( variantName );

    // Test Unicode characters in field values
    wxString unicodeValue = wxS( "1kΩ ±5% 日本語" );
    symbol->GetField( FIELD_T::VALUE )->SetText( unicodeValue, &m_schematic->Hierarchy()[0], variantName );

    wxString retrieved;
    retrieved = symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0], INTERNAL, variantName );
    BOOST_CHECK_EQUAL( retrieved, unicodeValue );

    // Test special characters
    wxString specialChars = wxS( "R<1K>\"test\"'value'" );
    symbol->GetField( FIELD_T::VALUE )->SetText( specialChars, &m_schematic->Hierarchy()[0], variantName );

    retrieved = symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0], INTERNAL, variantName );
    BOOST_CHECK_EQUAL( retrieved, specialChars );

    // Test empty string
    symbol->GetField( FIELD_T::VALUE )->SetText( wxEmptyString, &m_schematic->Hierarchy()[0], variantName );
    retrieved = symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0], INTERNAL, variantName );
    BOOST_CHECK( retrieved.IsEmpty() );

    // Test description with unicode
    wxString unicodeDesc = wxS( "Variante für Produktion — 测试" );
    m_schematic->SetVariantDescription( variantName, unicodeDesc );
    BOOST_CHECK_EQUAL( m_schematic->GetVariantDescription( variantName ), unicodeDesc );
}


/**
 * Test variant-specific field dereferencing via ${REF:FIELD:VARIANT} syntax.
 */
BOOST_AUTO_TEST_CASE( VariantSpecificFieldDereferencing )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString variantName = wxS( "MilitaryGrade" );
    wxString variantValue = wxS( "1K-MIL" );
    wxString defaultValue = wxS( "1K" );

    // Create a variant with a different value field
    m_schematic->AddVariant( variantName );
    symbol->GetField( FIELD_T::VALUE )->SetText( variantValue, &m_schematic->Hierarchy()[0], variantName );
    symbol->SetDNP( true, &m_schematic->Hierarchy()[0], variantName );

    // Verify default value
    BOOST_CHECK_EQUAL( symbol->GetField( FIELD_T::VALUE )->GetShownText( &m_schematic->Hierarchy()[0], INTERNAL ),
                       defaultValue );

    // Get the symbol's reference (R1) for cross-reference testing
    wxString symbolRef = symbol->GetRef( &m_schematic->Hierarchy()[0], false );

    // Test 1: ResolveCrossReference with variant syntax - should return variant-specific value
    wxString token = symbolRef + wxS( ":VALUE:" ) + variantName;
    bool resolved = m_schematic->ResolveCrossReference( &token, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK_EQUAL( token, variantValue );

    // Test 2: ResolveCrossReference without variant - should return default value
    token = symbolRef + wxS( ":VALUE" );
    resolved = m_schematic->ResolveCrossReference( &token, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK_EQUAL( token, defaultValue );

    // Test 3: ResolveCrossReference with non-existent variant - should return default value
    token = symbolRef + wxS( ":VALUE:NonExistentVariant" );
    resolved = m_schematic->ResolveCrossReference( &token, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK_EQUAL( token, defaultValue );

    // Test 4: ResolveTextVar with variant parameter directly
    token = wxS( "VALUE" );
    resolved = symbol->ResolveTextVar( &m_schematic->Hierarchy()[0], &token, variantName, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK_EQUAL( token, variantValue );

    // Test 5: ResolveTextVar with empty variant - should return default
    m_schematic->SetCurrentVariant( variantName );
    token = wxS( "VALUE" );
    resolved = symbol->ResolveTextVar( &m_schematic->Hierarchy()[0], &token, wxEmptyString, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK_EQUAL( token, defaultValue );

    // Test 6: ResolveTextVar DNP without a variant parameter - should return current variant
    token = wxS( "DNP" );
    resolved = symbol->ResolveTextVar( &m_schematic->Hierarchy()[0], &token, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK_EQUAL( token, wxS( "DNP" ) );

    // Test 7: ResolveTextVar DNP with empty variant - should return default
    token = wxS( "DNP" );
    resolved = symbol->ResolveTextVar( &m_schematic->Hierarchy()[0], &token, wxEmptyString, 0 );
    BOOST_CHECK( resolved );
    BOOST_CHECK_EQUAL( token, wxEmptyString );
}


/**
 * Test footprint field variant support.
 * Verifies that editing the footprint field when a variant is active creates a variant-specific
 * override instead of modifying the base footprint value.
 */
BOOST_AUTO_TEST_CASE( FootprintFieldVariantSupport )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString variantName = wxS( "FootprintVariant" );
    wxString baseFootprint = wxS( "Resistor_SMD:R_0805_2012Metric" );
    wxString variantFootprint = wxS( "Resistor_SMD:R_0402_1005Metric" );
    wxString fieldName = symbol->GetField( FIELD_T::FOOTPRINT )->GetName();

    // Set a base footprint first
    symbol->SetFootprintFieldText( baseFootprint );
    BOOST_CHECK_EQUAL( symbol->GetFootprintFieldText( nullptr, RAW_VALUE ), baseFootprint );

    // Add the variant
    m_schematic->AddVariant( variantName );

    // Set a different footprint for the variant using SetFieldText
    symbol->SetFieldText( fieldName, variantFootprint, &m_schematic->Hierarchy()[0], variantName );

    // Verify base footprint is unchanged
    wxString retrievedBase = symbol->GetFootprintFieldText( nullptr, RAW_VALUE );
    BOOST_CHECK_EQUAL( retrievedBase, baseFootprint );

    // Verify GetFieldText with no variant returns base footprint
    wxString retrievedDefault = symbol->GetFieldText( fieldName, &m_schematic->Hierarchy()[0], wxEmptyString );
    BOOST_CHECK_EQUAL( retrievedDefault, baseFootprint );

    // Verify GetFieldText with variant returns variant-specific footprint
    wxString retrievedVariant = symbol->GetFieldText( fieldName, &m_schematic->Hierarchy()[0], variantName );
    BOOST_CHECK_EQUAL( retrievedVariant, variantFootprint );

    // Verify that the variant data structure contains the footprint override
    std::optional<SCH_SYMBOL_VARIANT> variant = symbol->GetVariant( m_schematic->Hierarchy()[0], variantName );
    BOOST_REQUIRE( variant.has_value() );
    BOOST_CHECK( variant->m_Fields.contains( fieldName ) );
    BOOST_CHECK_EQUAL( variant->m_Fields.at( fieldName ), variantFootprint );
}


/**
 * Test that setting footprint to same value as base when variant is active does not create an
 * unnecessary override entry.
 */
BOOST_AUTO_TEST_CASE( FootprintFieldVariantNoOpWhenSame )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    wxString variantName = wxS( "NoOpTest" );
    wxString baseFootprint = wxS( "Resistor_SMD:R_0805_2012Metric" );
    wxString fieldName = symbol->GetField( FIELD_T::FOOTPRINT )->GetName();

    // Set a base footprint first
    symbol->SetFootprintFieldText( baseFootprint );

    // Add the variant
    m_schematic->AddVariant( variantName );

    // Set the same footprint value for the variant
    symbol->SetFieldText( fieldName, baseFootprint, &m_schematic->Hierarchy()[0], variantName );

    // Verify that no variant override was created since the value is the same
    std::optional<SCH_SYMBOL_VARIANT> variant = symbol->GetVariant( m_schematic->Hierarchy()[0], variantName );

    // Either no variant was created, or it exists but doesn't have a footprint override
    if( variant.has_value() )
    {
        BOOST_CHECK( !variant->m_Fields.contains( fieldName ) );
    }
}


/**
 * Test that switching variants invalidates field bounding box caches so that field geometry
 * reflects the new variant's text. This is the regression test for GitLab issue #22917.
 */
BOOST_AUTO_TEST_CASE( VariantSwitchInvalidatesBoundingBoxCache )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    // GetShownText(bool) resolves variants via CurrentSheet(), so we must set it
    m_schematic->SetCurrentSheet( m_schematic->Hierarchy()[0] );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    SCH_FIELD* fpField = symbol->GetField( FIELD_T::FOOTPRINT );
    BOOST_REQUIRE( fpField );

    wxString variantName = wxS( "BboxVariant" );
    wxString shortFp = wxS( "R_0402" );
    wxString longFp = wxS( "Resistor_SMD:R_2512_6332Metric_Pad1.52x3.35mm_HandSolder" );

    symbol->SetFootprintFieldText( shortFp );
    fpField->SetVisible( true );
    fpField->ClearBoundingBoxCache();

    m_schematic->AddVariant( variantName );
    symbol->SetFieldText( fpField->GetName(), longFp, &m_schematic->Hierarchy()[0], variantName );

    // Confirm variant text resolution works
    wxString resolvedDefault = fpField->GetShownText( &m_schematic->Hierarchy()[0], INTERNAL, wxEmptyString );
    wxString resolvedVariant = fpField->GetShownText( &m_schematic->Hierarchy()[0], INTERNAL, variantName );
    BOOST_CHECK_EQUAL( resolvedDefault, shortFp );
    BOOST_CHECK_EQUAL( resolvedVariant, longFp );

    // Verify the implicit text resolution via GetShownText(bool) works for each variant
    m_schematic->SetCurrentVariant( wxEmptyString );
    wxString implicitDefault = fpField->GetShownText( INTERNAL );

    m_schematic->SetCurrentVariant( variantName );
    wxString implicitVariant = fpField->GetShownText( INTERNAL );

    BOOST_CHECK_EQUAL( implicitDefault, shortFp );
    BOOST_CHECK_EQUAL( implicitVariant, longFp );

    // Prime the bounding box cache with the default variant (short footprint text)
    m_schematic->SetCurrentVariant( wxEmptyString );
    fpField->ClearBoundingBoxCache();
    BOX2I defaultTextBox = fpField->GetTextBox( nullptr );

    // Switch to the variant with a much longer footprint string.
    // SetCurrentVariant must invalidate caches so the new text is reflected.
    m_schematic->SetCurrentVariant( variantName );
    BOX2I variantTextBox = fpField->GetTextBox( nullptr );

    // The longer text must produce a wider text box.  If the bounding box cache was not
    // invalidated on variant switch, both boxes would be identical.
    BOOST_CHECK_GT( variantTextBox.GetWidth(), defaultTextBox.GetWidth() );

    // Switch back and verify it returns to the original width
    m_schematic->SetCurrentVariant( wxEmptyString );
    BOX2I restoredTextBox = fpField->GetTextBox( nullptr );
    BOOST_CHECK_EQUAL( restoredTextBox.GetWidth(), defaultTextBox.GetWidth() );
}


/**
 * Verify that variant attributes are initialized from the symbol defaults, not all-false.
 *
 * When a variant's attributes match the symbol's default, the serializer omits them.
 * On reload the parser must initialize those attributes from the symbol's defaults rather
 * than from the VARIANT constructor defaults (all false).
 *
 * This test verifies InitializeAttributes correctly copies from the symbol.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23347
 */
BOOST_AUTO_TEST_CASE( VariantAttributeInitFromSymbol )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );
    BOOST_REQUIRE( m_schematic );

    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );

    // Set all default attributes to true on the symbol
    symbol->SetDNP( true );
    symbol->SetExcludedFromBOM( true );
    symbol->SetExcludedFromSim( true );
    symbol->SetExcludedFromBoard( true );
    symbol->SetExcludedFromPosFiles( true );

    // Default-constructed variant has all-false attributes
    SCH_SYMBOL_VARIANT defaultVariant( wxS( "Default" ) );
    BOOST_CHECK( !defaultVariant.m_DNP );
    BOOST_CHECK( !defaultVariant.m_ExcludedFromBOM );
    BOOST_CHECK( !defaultVariant.m_ExcludedFromSim );
    BOOST_CHECK( !defaultVariant.m_ExcludedFromBoard );
    BOOST_CHECK( !defaultVariant.m_ExcludedFromPosFiles );

    // InitializeAttributes should copy the symbol's attributes
    SCH_SYMBOL_VARIANT initializedVariant( wxS( "Initialized" ) );
    initializedVariant.InitializeAttributes( *symbol );

    BOOST_CHECK_MESSAGE( initializedVariant.m_DNP,
                         "InitializeAttributes should copy DNP from symbol" );
    BOOST_CHECK_MESSAGE( initializedVariant.m_ExcludedFromBOM,
                         "InitializeAttributes should copy ExcludedFromBOM from symbol" );
    BOOST_CHECK_MESSAGE( initializedVariant.m_ExcludedFromSim,
                         "InitializeAttributes should copy ExcludedFromSim from symbol" );
    BOOST_CHECK_MESSAGE( initializedVariant.m_ExcludedFromBoard,
                         "InitializeAttributes should copy ExcludedFromBoard from symbol" );
    BOOST_CHECK_MESSAGE( initializedVariant.m_ExcludedFromPosFiles,
                         "InitializeAttributes should copy ExcludedFromPosFiles from symbol" );
}


/**
 * Regression test for issues #23518 and #24828.
 *
 * Fields are searched as separate items, so the symbol itself must not match field
 * text.  Otherwise a single hit in a custom field shows up three times in the find
 * dialog (the field, the symbol, and the reference field).  It also must not match
 * the lib template's field text ("+5V" whole-word matching a derived "+5VA").
 * Metadata is the exception, it has no child item of its own, so the symbol matches
 * it, but only when searchMetadata is set.
 */
BOOST_AUTO_TEST_CASE( MatchesExcludesFieldText )
{
    LIB_SYMBOL* libSym = new LIB_SYMBOL( wxS( "+5V" ) );
    libSym->GetValueField().SetText( wxS( "+5V" ) );
    libSym->SetDescription( wxS( "power rail" ) );

    SCH_SYMBOL symbol( *libSym, libSym->GetLibId(), nullptr, 0, 0, VECTOR2I() );
    symbol.GetField( FIELD_T::VALUE )->SetText( wxS( "+5VA" ) );

    SCH_FIELD customField( &symbol, FIELD_T::USER, wxS( "MyField" ) );
    customField.SetText( wxS( "aayyxx" ) );
    customField.SetVisible( true );
    SCH_FIELD* custom = symbol.AddField( customField );

    SCH_SHEET_PATH sheetPath;

    SCH_SEARCH_DATA data;
    data.findString = wxS( "aayyxx" );
    data.matchMode = EDA_SEARCH_MATCH_MODE::PLAIN;

    // a custom field hit must be a single hit, not also the symbol and the reference
    BOOST_CHECK( custom->Matches( data, &sheetPath ) );
    BOOST_CHECK( !symbol.Matches( data, &sheetPath ) );
    BOOST_CHECK( !symbol.GetField( FIELD_T::REFERENCE )->Matches( data, &sheetPath ) );

    // whole-word "+5V" must not match a symbol whose value is "+5VA"
    data.findString = wxS( "+5V" );
    data.matchMode = EDA_SEARCH_MATCH_MODE::WHOLEWORD;
    BOOST_CHECK( !symbol.Matches( data, &sheetPath ) );
    BOOST_CHECK( !symbol.GetField( FIELD_T::VALUE )->Matches( data, &sheetPath ) );

    data.findString = wxS( "+5VA" );
    BOOST_CHECK( symbol.GetField( FIELD_T::VALUE )->Matches( data, &sheetPath ) );

    // metadata search still surfaces the symbol, via the reference field in the
    // search pane
    data.findString = wxS( "power rail" );
    data.matchMode = EDA_SEARCH_MATCH_MODE::PLAIN;
    data.searchMetadata = true;
    BOOST_CHECK( symbol.Matches( data, &sheetPath ) );
    BOOST_CHECK( symbol.GetField( FIELD_T::REFERENCE )->Matches( data, &sheetPath ) );

    data.searchMetadata = false;
    BOOST_CHECK( !symbol.Matches( data, &sheetPath ) );

    delete libSym;
}


BOOST_AUTO_TEST_CASE( OperatingPointSkipsMissingSymbolPinMappings )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "variant_test" ) );
    fn.SetName( wxS( "variant_test" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );
    LoadSchematic( fn.GetFullPath() );
    SCH_SYMBOL* symbol = GetFirstSymbol();
    BOOST_REQUIRE( symbol );
    BOOST_REQUIRE( symbol->GetPin( wxS( "1" ) ) );
    BOOST_REQUIRE( symbol->GetPin( wxS( "2" ) ) );
    BOOST_REQUIRE( !symbol->GetPin( wxS( "999" ) ) );
    const SCH_SHEET_PATH path = m_schematic->Hierarchy()[0];

    SetFieldValue( symbol->GetFields(), SIM_DEVICE_FIELD, "R" );
    SetFieldValue( symbol->GetFields(), SIM_PARAMS_FIELD, "r=1k" );
    SetFieldValue( symbol->GetFields(), SIM_PINS_FIELD, "999=+ 2=-" );

    SIM_LIB_MGR manager( &m_schematic->Project() );
    WX_STRING_REPORTER reporter;
    const auto input = SIM_LIB_MGR::CaptureModelInput( &path, *symbol, 0, wxString() );
    const auto owned = manager.CreateModel( input, true, reporter );
    const auto live = manager.CreateModel( &path, *symbol, true, 0, wxString(), reporter );
    BOOST_CHECK_MESSAGE( !reporter.HasMessage(), reporter.GetMessages() );
    BOOST_REQUIRE_EQUAL( owned.model.GetPinCount(), 2 );
    BOOST_REQUIRE_EQUAL( live.model.GetPinCount(), 2 );
    BOOST_CHECK_EQUAL( owned.model.GetPin( 0 ).symbolPinNumber, wxString( "999" ) );
    BOOST_CHECK_EQUAL( live.model.GetPin( 0 ).symbolPinNumber, wxString( "999" ) );

    // A stale mapping must not prevent a later valid pin from resolving.
    wxString token = wxS( "OP:2" );
    BOOST_CHECK( symbol->ResolveTextVar( &path, &token, wxString(), 0 ) );
    BOOST_CHECK_EQUAL( token, wxString( "--" ) );

    token = wxS( "OP:999" );
    BOOST_CHECK( symbol->ResolveTextVar( &path, &token, wxString(), 0 ) );
    BOOST_CHECK_EQUAL( token, wxString( "?" ) );
}


BOOST_AUTO_TEST_CASE( ExactMembershipAvoidsTextGeometryAndTracksTreeLifetime )
{
    LoadSchematic( wxString::FromUTF8( KI_TEST::GetEeschemaTestDataDir() ) + wxS( "/issue7203.kicad_sch" ) );
    auto symbols = m_schematic->Hierarchy().front().LastScreen()->Items().OfType( SCH_SYMBOL_T );
    BOOST_REQUIRE( symbols.begin() != symbols.end() );

    struct COUNTED_SYMBOL : SCH_SYMBOL
    {
        explicit COUNTED_SYMBOL( const SCH_SYMBOL& aSource ) : SCH_SYMBOL( aSource ) {}

        const BOX2I GetBoundingBox() const override
        {
            ++boundsReads;
            return SCH_SYMBOL::GetBoundingBox();
        }

        mutable unsigned boundsReads = 0;
    };

    COUNTED_SYMBOL item( *static_cast<SCH_SYMBOL*>( *symbols.begin() ) );
    COUNTED_SYMBOL copy( item );
    EE_RTREE tree;
    tree.insert( &item );
    item.boundsReads = 0;
    copy.boundsReads = 0;
    BOOST_CHECK( tree.contains( &item, true ) );
    BOOST_CHECK( !tree.contains( &copy, true ) );
    BOOST_CHECK_EQUAL( item.boundsReads, 0u );
    BOOST_CHECK_EQUAL( copy.boundsReads, 0u );
    item.Move( VECTOR2I( 100000000, 100000000 ) );
    BOOST_CHECK( tree.contains( &item, true ) );
    tree.insert( &copy );
    BOOST_CHECK( tree.contains( &copy, true ) );
    tree.insert( &item );
    BOOST_REQUIRE( tree.remove( &item ) );
    BOOST_CHECK( tree.contains( &item, true ) );
    BOOST_REQUIRE( tree.remove( &item ) );
    BOOST_CHECK( !tree.contains( &item, true ) );
    BOOST_CHECK( !tree.remove( &item ) );

    EE_RTREE moved( std::move( tree ) );
    BOOST_CHECK( moved.contains( &copy, true ) );
    BOOST_CHECK( !tree.contains( &copy, true ) );
    tree.insert( &item );
    tree = std::move( moved );
    BOOST_CHECK( tree.contains( &copy, true ) );
    BOOST_CHECK( !tree.contains( &item, true ) );
    BOOST_CHECK( !moved.contains( &copy, true ) );
    tree.clear();
    BOOST_CHECK( !tree.contains( &copy, true ) );
    tree.insert( &item );
    BOOST_CHECK( tree.contains( &item, true ) );
}


BOOST_AUTO_TEST_CASE( FieldCustomPropertyWinsOverSymbolProperty )
{
    LoadSchematic( SchematicQAPath( wxS( "component_classes" ) ) );

    SCH_SHEET_PATH path = m_schematic->Hierarchy().front();
    SCH_SYMBOL*    symbol = nullptr;

    for( SCH_ITEM* item : m_schematic->RootScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL* candidate = static_cast<SCH_SYMBOL*>( item );
        wxString    ref = candidate->GetRef( &path, false );

        if( !ref.IsEmpty() && !ref.StartsWith( wxS( "#" ) ) )
        {
            symbol = candidate;
            break;
        }
    }

    BOOST_REQUIRE( symbol );

    const wxString ref = symbol->GetRef( &path, false );
    BOOST_REQUIRE( !ref.IsEmpty() );

    symbol->SetCustomProperty( wxS( "Vendor" ), wxS( "parent" ) );

    SCH_FIELD* field = symbol->AddField( SCH_FIELD( symbol, FIELD_T::USER, wxS( "Note" ) ) );
    field->SetCustomProperty( wxS( "Vendor" ), wxS( "field" ) );
    field->SetText( wxS( "${PROPERTY.Vendor}" ) );

    BOOST_CHECK_EQUAL( field->GetShownText( &path, INTERNAL ), wxS( "field" ) );

    // If you really want the parent's value, you can disambiguate with its reference
    field->SetText( wxS( "${" ) + ref + wxS( ":PROPERTY.Vendor}" ) );
    BOOST_CHECK_EQUAL( field->GetShownText( &path, INTERNAL ), wxS( "parent" ) );

    SCH_FIELD* other = symbol->AddField( SCH_FIELD( symbol, FIELD_T::USER, wxS( "Other" ) ) );
    other->SetText( wxS( "${PROPERTY.Vendor}" ) );
    BOOST_CHECK_EQUAL( other->GetShownText( &path, INTERNAL ), wxS( "parent" ) );
}


BOOST_AUTO_TEST_CASE( SymbolPropertyReferencesUseTheExplicitPath )
{
    LOCALE_IO                  locale;
    SETTINGS_MANAGER           settings;
    std::unique_ptr<SCHEMATIC> schematic;
    KI_TEST::LoadSchematic( settings, wxS( "issue23840/BusAndVectors" ), schematic );
    BOOST_REQUIRE_GT( schematic->Hierarchy().size(), 1 );
    size_t differentReferences = 0;

    for( const SCH_SHEET_PATH& path : schematic->Hierarchy() )
    {
        for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
        {
            auto*          symbol = static_cast<SCH_SYMBOL*>( item );
            const wxString expected = symbol->GetRef( &path );

            for( const SCH_SHEET_PATH& current : schematic->Hierarchy() )
            {
                if( current.LastScreen() != path.LastScreen() )
                    continue;

                schematic->SetCurrentSheet( current );
                differentReferences += symbol->GetRef( &current ) != expected;
                wxString token( "PROPERTY.Reference" );
                BOOST_REQUIRE( symbol->ResolveTextVar( &path, &token, 0 ) );
                BOOST_CHECK_EQUAL( token, expected );
            }
        }
    }

    BOOST_CHECK_GT( differentReferences, 0 );
}


BOOST_AUTO_TEST_SUITE_END()
