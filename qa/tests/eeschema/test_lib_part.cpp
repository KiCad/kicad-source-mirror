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
 * @file
 * Test suite for LIB_SYMBOL
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

// Code under test
#include <sch_shape.h>
#include <sch_pin.h>
#include <lib_symbol.h>
#include <functional>
#include <connectivity/conn_facts.h>
#include <font/font.h>
#include <locale_io.h>
#include <sch_file_versions.h>
#include <sch_io/sch_io.h>
#include <sch_io/sch_io_mgr.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>
#include <richio.h>
#include <locale_io.h>
#include <units_provider.h>

#include <wx/file.h>
#include <wx/filename.h>

#include "lib_field_test_utils.h"

extern void CheckDuplicatePins( LIB_SYMBOL* aSymbol, std::vector<wxString>& aMessages,
                               UNITS_PROVIDER* aUnitsProvider );

class TEST_LIB_SYMBOL_FIXTURE
{
public:
    TEST_LIB_SYMBOL_FIXTURE() :
        m_part_no_data( "part_name", nullptr )
    {
    }

    /// Part with no extra data set
    LIB_SYMBOL m_part_no_data;
};


/**
 * A temporary symbol library that is removed when it goes out of scope.
 */
class SCOPED_TEMP_LIB
{
public:
    SCOPED_TEMP_LIB()
    {
        m_dir = wxFileName::CreateTempFileName( wxS( "kicad_lib_part_" ) );
        wxRemoveFile( m_dir );
        wxFileName::Mkdir( m_dir );

        m_path = wxFileName( m_dir, wxS( "test_lib.kicad_sym" ) ).GetFullPath();
    }

    ~SCOPED_TEMP_LIB()
    {
        if( wxFileName::DirExists( m_dir ) )
            wxFileName::Rmdir( m_dir, wxPATH_RMDIR_RECURSIVE );
    }

    const wxString& GetPath() const { return m_path; }

private:
    wxString m_dir;
    wxString m_path;
};


/**
 * Return the number of draw items belonging to a body style beyond the standard one.
 */
static int alternateBodyStyleItemCount( LIB_SYMBOL& aSymbol )
{
    int count = 0;

    for( SCH_ITEM& item : aSymbol.GetDrawItems() )
    {
        if( item.GetBodyStyle() > BODY_STYLE::BASE )
            count++;
    }

    return count;
}


/**
 * Load 4001, a four unit NOR gate carrying a De Morgan alternate body style.
 */
static std::unique_ptr<LIB_SYMBOL> loadDeMorganSymbol()
{
    wxFileName libPath( KI_TEST::GetEeschemaTestDataDir() );
    libPath.AppendDir( "libs" );
    libPath.SetFullName( "4xxx.kicad_sym" );

    IO_RELEASER<SCH_IO> pi( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );

    // The plugin cache owns the returned symbol, so hand back a copy
    LIB_SYMBOL* cached = pi->LoadSymbol( libPath.GetFullPath(), wxS( "4001" ) );

    return cached ? std::make_unique<LIB_SYMBOL>( *cached ) : nullptr;
}


/**
 * Write a symbol to its own library file.
 */
static void saveToLib( const wxString& aLibPath, const LIB_SYMBOL& aSymbol )
{
    IO_RELEASER<SCH_IO> pi( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );

    pi->CreateLibrary( aLibPath );
    pi->SaveSymbol( aLibPath, std::make_unique<LIB_SYMBOL>( aSymbol ) );
    pi->SaveLibrary( aLibPath );
}


/**
 * Build a footprint filter list.
 */
static wxArrayString filterList( const std::vector<wxString>& aFilters )
{
    wxArrayString filters;

    for( const wxString& filter : aFilters )
        filters.Add( filter );

    return filters;
}


/**
 * Serialize one symbol the way the library writer would.
 */
static wxString formatted( LIB_SYMBOL& aSymbol )
{
    STRING_FORMATTER out;
    SCH_IO_KICAD_SEXPR::FormatLibSymbol( &aSymbol, out );
    return wxString( out.GetString() );
}


/**
 * Declare the test suite
 */
BOOST_FIXTURE_TEST_SUITE( LibPart, TEST_LIB_SYMBOL_FIXTURE )


/**
 * Check that we can get the basic properties out as expected
 */
BOOST_AUTO_TEST_CASE( DefaultProperties )
{
    BOOST_CHECK_EQUAL( m_part_no_data.GetName(), "part_name" );

    // Didn't set a library, so this is empty
    BOOST_CHECK_EQUAL( m_part_no_data.GetLibraryName(), "" );
    BOOST_CHECK_EQUAL( m_part_no_data.GetLib(), nullptr );

    // only get the root
    BOOST_CHECK_EQUAL( m_part_no_data.IsRoot(), true );
    BOOST_CHECK_EQUAL( m_part_no_data.IsDerived(), false );
    BOOST_CHECK_EQUAL( m_part_no_data.SharedPtr().use_count(), 2 );

    // no sub units
    BOOST_CHECK_EQUAL( m_part_no_data.GetUnitCount(), 1 );
    BOOST_CHECK_EQUAL( m_part_no_data.IsMultiUnit(), false );

    // single body style
    BOOST_CHECK_EQUAL( m_part_no_data.HasDeMorganBodyStyles(), false );
}


/**
 * Check the drawings on a "blank" LIB_SYMBOL
 */
BOOST_AUTO_TEST_CASE( DefaultDrawings )
{
    // default drawings exist
    BOOST_CHECK_EQUAL( m_part_no_data.GetDrawItems().size(), 5 );
    BOOST_CHECK_EQUAL( m_part_no_data.GetGraphicalPins( 0, 0 ).size(), 0 );
}


/**
 * Check the default fields are present as expected
 */
BOOST_AUTO_TEST_CASE( DefaultFields )
{
    std::vector<SCH_FIELD> fields;
    m_part_no_data.CopyFields( fields );

    // Should get the 4 default fields
    BOOST_CHECK_PREDICATE( KI_TEST::AreDefaultFieldsCorrect, ( fields ) );

    // but no more (we didn't set them)
    BOOST_CHECK_EQUAL( fields.size(), 5 );

    // also check the default field accessors
    BOOST_CHECK_PREDICATE( KI_TEST::FieldNameIdMatches,
            ( m_part_no_data.GetReferenceField() )( "Reference" )( (int) FIELD_T::REFERENCE ) );
    BOOST_CHECK_PREDICATE( KI_TEST::FieldNameIdMatches,
            ( m_part_no_data.GetValueField() )( "Value" )( (int) FIELD_T::VALUE ) );
    BOOST_CHECK_PREDICATE( KI_TEST::FieldNameIdMatches,
            ( m_part_no_data.GetFootprintField() )( "Footprint" )( (int) FIELD_T::FOOTPRINT ) );
    BOOST_CHECK_PREDICATE( KI_TEST::FieldNameIdMatches,
            ( m_part_no_data.GetDatasheetField() )( "Datasheet" )( (int) FIELD_T::DATASHEET ) );
    BOOST_CHECK_PREDICATE( KI_TEST::FieldNameIdMatches,
            ( m_part_no_data.GetDescriptionField() )( "Description" )( (int) FIELD_T::DESCRIPTION ) );
}


/**
 * Test adding fields to a LIB_SYMBOL
 */
BOOST_AUTO_TEST_CASE( AddedFields )
{
    std::vector<SCH_FIELD> fields;
    m_part_no_data.CopyFields( fields );

    // Ctor takes non-const ref (?!)
    const std::string newFieldName = "new_field";
    wxString          nonConstNewFieldName = newFieldName;
    fields.push_back( SCH_FIELD( nullptr, FIELD_T::USER, nonConstNewFieldName ) );

    // fairly roundabout way to add a field, but it is what it is
    m_part_no_data.SetFields( fields );

    // Should get the 4 default fields
    BOOST_CHECK_PREDICATE( KI_TEST::AreDefaultFieldsCorrect, ( fields ) );

    // and our new one
    BOOST_REQUIRE_EQUAL( fields.size(), 6 );

    // Check by-name lookup

    SCH_FIELD* gotNewField = m_part_no_data.GetField( newFieldName );

    BOOST_REQUIRE_NE( gotNewField, nullptr );
    BOOST_CHECK_PREDICATE( KI_TEST::FieldNameIdMatches, ( *gotNewField )( newFieldName )( 0 ) );
}


/**
 * Test adding draw items to a LIB_SYMBOL
 */
BOOST_AUTO_TEST_CASE( AddedDrawItems )
{
    const size_t defaultCount = m_part_no_data.GetDrawItems().size();

    SCH_PIN* pin = new SCH_PIN( &m_part_no_data );
    pin->SetNumber( "1" );
    m_part_no_data.AddDrawItem( pin );

    BOOST_CHECK_EQUAL( m_part_no_data.GetDrawItems().size(), defaultCount + 1 );
    BOOST_CHECK( pin->GetParentSymbol() == &m_part_no_data );
    BOOST_CHECK_EQUAL( m_part_no_data.GetPinCount(), 1 );

    m_part_no_data.RemoveDrawItem( pin );

    BOOST_CHECK_EQUAL( m_part_no_data.GetDrawItems().size(), defaultCount );
    BOOST_CHECK_EQUAL( m_part_no_data.GetPinCount(), 0 );

    // Mandatory fields are never removable, so the accessors can't be left dangling
    m_part_no_data.RemoveDrawItem( &m_part_no_data.GetReferenceField() );

    BOOST_CHECK_EQUAL( m_part_no_data.GetDrawItems().size(), defaultCount );
}


/**
 * A stacked pin is one drawn pin standing for several numbered contacts, written as a
 * bracketed list.  Both the list itself and each contact it names are pins of the symbol.
 */
BOOST_AUTO_TEST_CASE( StackedPinNumberLookup )
{
    SCH_PIN* pin = new SCH_PIN( &m_part_no_data );
    pin->SetNumber( "[A1,A12,B1,B12]" );
    m_part_no_data.AddDrawItem( pin );

    BOOST_CHECK( m_part_no_data.HasPinNumber( "[A1,A12,B1,B12]" ) );

    BOOST_CHECK( m_part_no_data.HasPinNumber( "A1" ) );
    BOOST_CHECK( m_part_no_data.HasPinNumber( "A12" ) );
    BOOST_CHECK( m_part_no_data.HasPinNumber( "B1" ) );
    BOOST_CHECK( m_part_no_data.HasPinNumber( "B12" ) );

    BOOST_CHECK( !m_part_no_data.HasPinNumber( "A2" ) );
    BOOST_CHECK( !m_part_no_data.HasPinNumber( "[A1" ) );
}


/**
 * The same, for range notation.  The bracketed form must keep matching: it is the spelling
 * that works today and is stored in existing symbols.
 */
BOOST_AUTO_TEST_CASE( RangeStackedPinNumberLookup )
{
    SCH_PIN* pin = new SCH_PIN( &m_part_no_data );
    pin->SetNumber( "[1-4]" );
    m_part_no_data.AddDrawItem( pin );

    BOOST_CHECK( m_part_no_data.HasPinNumber( "[1-4]" ) );

    BOOST_CHECK( m_part_no_data.HasPinNumber( "1" ) );
    BOOST_CHECK( m_part_no_data.HasPinNumber( "3" ) );

    BOOST_CHECK( !m_part_no_data.HasPinNumber( "5" ) );
}


struct TEST_LIB_SYMBOL_SUBREF_CASE
{
    int         m_index;
    bool        m_addSep;
    std::string m_expSubRef;
};


/**
 * Test the subreference indexing
 */
BOOST_AUTO_TEST_CASE( SubReference )
{
    const std::vector<TEST_LIB_SYMBOL_SUBREF_CASE> cases = {
        {
            1,
            false,
            "A",
        },
        {
            2,
            false,
            "B",
        },
        {
            26,
            false,
            "Z",
        },
        {
            27,
            false,
            "AA",
        },
        {
            28,
            false,
            "AB",
        },
        {
            53,
            false,
            "BA",
        },
        {
            79,
            false,
            "CA",
        },
        {
            105,
            false,
            "DA",
        },
        {
            131,
            false,
            "EA",
        },
        {
            157,
            false,
            "FA",
        },
        {
            183,
            false,
            "GA",
        },
        {
            209,
            false,
            "HA",
        },
        {
            235,
            false,
            "IA",
        },
        {
            261,
            false,
            "JA",
        },
        {
            287,
            false,
            "KA",
        },
        {
            313,
            false,
            "LA",
        },
        {
            339,
            false,
            "MA",
        },
        {
            365,
            false,
            "NA",
        },
        {
            391,
            false,
            "OA",
        },
        {
            417,
            false,
            "PA",
        },
        {
            443,
            false,
            "QA",
        },
        {
            469,
            false,
            "RA",
        },
        {
            495,
            false,
            "SA",
        },
        {
            521,
            false,
            "TA",
        },
        {
            547,
            false,
            "UA",
        },
        {
            573,
            false,
            "VA",
        },
        {
            599,
            false,
            "WA",
        },
        {
            625,
            false,
            "XA",
        },
        {
            651,
            false,
            "YA",
        },
        {
            677,
            false,
            "ZA",
        },
        {
            702,
            false,
            "ZZ",
        },
        {
            703,
            false,
            "AAA",
        },
        {
            728,
            false,
            "AAZ",
        },
    };

    for( const auto& c : cases )
    {
        BOOST_TEST_CONTEXT(
                "Subref: " << c.m_index << ", " << c.m_addSep << " -> '" << c.m_expSubRef << "'" )
        {
            const auto subref = LIB_SYMBOL::LetterSubReference( c.m_index, 'A' );
            BOOST_CHECK_EQUAL( subref, c.m_expSubRef );
        }
    }
}


BOOST_AUTO_TEST_CASE( NativeBezierComparisonHandlesUnequalCaches )
{
    LOCALE_IO locale;
    auto symbol = loadDeMorganSymbol();
    BOOST_REQUIRE( symbol );
    SCH_SHAPE* shape = nullptr;

    for( SCH_ITEM& item : symbol->GetDrawItems()[SCH_SHAPE_T] )
    {
        shape = static_cast<SCH_SHAPE*>( &item );
        break;
    }

    BOOST_REQUIRE( shape );
    shape->SetShape( SHAPE_T::BEZIER );
    shape->SetStart( VECTOR2I( 0, 0 ) );
    shape->SetEnd( VECTOR2I( 100000, 0 ) );
    shape->SetBezierC1( VECTOR2I( 0, 100000 ) );
    shape->SetBezierC2( VECTOR2I( 100000, 100000 ) );
    BOOST_REQUIRE( shape->GetBezierPoints().empty() );
    SCH_SHAPE rebuilt( *shape );
    rebuilt.RebuildBezierToSegmentsPointsList( 100 );
    BOOST_REQUIRE( !rebuilt.GetBezierPoints().empty() );
    const auto& empty = static_cast<const EDA_SHAPE&>( *shape );
    const auto& populated = static_cast<const EDA_SHAPE&>( rebuilt );
    BOOST_REQUIRE_NE( empty.Compare( &populated ), 0 );
    BOOST_CHECK_LT( empty.Compare( &populated ), 0 );
    BOOST_CHECK_GT( populated.Compare( &empty ), 0 );
}


BOOST_AUTO_TEST_CASE( NativeCapturedDuplicatePinsMatchChecker )
{
    LOCALE_IO locale;
    const auto original = loadDeMorganSymbol();
    BOOST_REQUIRE( original );
    UNITS_PROVIDER units( schIUScale, EDA_UNITS::MILS );
    std::vector<wxString> messages;
    CheckDuplicatePins( original.get(), messages, &units );
    BOOST_REQUIRE( messages.empty() );

    for( int change = 0; change < 7; ++change )
    {
        BOOST_TEST_CONTEXT( "native duplicate pin change=" << change )
        {
            auto changed = std::make_unique<LIB_SYMBOL>( *original );
            const auto pins = changed->GetGraphicalPins( 0, 0 );
            BOOST_REQUIRE( !pins.empty() );
            auto* extra = static_cast<SCH_PIN*>( pins.front()->Clone() );
            changed->AddDrawItem( extra );

            switch( change )
            {
            case 0: break;
            case 1: extra->SetBodyStyle( 99 ); break;
            case 2: extra->SetBodyStyle( 0 ); break;
            case 3: extra->SetUnit( 0 ); break;
            case 4: extra->SetNumber( wxS( "[" ) + pins.front()->GetNumber() + wxS( ",98765]" ) ); break;
            case 5: extra->SetNumber( wxS( "[98765,98765]" ) ); break;
            case 6: extra->SetNumber( wxS( "[malformed" ) ); break;
            }

            messages.clear();
            CheckDuplicatePins( changed.get(), messages, &units );
            const bool expected = change == 0 || change == 2 || change == 3 || change == 4;
            BOOST_REQUIRE_EQUAL( !messages.empty(), expected );
            const auto captured = SCH_CONNECTIVITY::ExtractLibrarySymbolFact( *changed );
            BOOST_CHECK_EQUAL( captured.HasDuplicatePins(), expected );
        }
    }
}


BOOST_AUTO_TEST_CASE( NativeLibrarySnapshotsMatchLiveComparison )
{
    LOCALE_IO locale;
    auto original = loadDeMorganSymbol();
    BOOST_REQUIRE( original );
    const auto captured = SCH_CONNECTIVITY::ExtractLibrarySymbolFact( *original );
    using FLAGS = SCH_ITEM::COMPARE_FLAGS;
    const int baseFlags = ~( FLAGS::UUID | FLAGS::UNIT | FLAGS::IDENTITY );
    const std::vector<int> masks{ 0, FLAGS::PIN_VISIBILITIES, FLAGS::PIN_ALT_DEFS, FLAGS::FIELD_TEXT,
            FLAGS::FIELD_POSITIONS, FLAGS::FIELD_SIZE_AND_STYLE, FLAGS::FIELD_VISIBILITY,
            FLAGS::MISSING_FIELDS, FLAGS::EXTRA_FIELDS };

    for( int change = 0; change < 13; ++change )
    {
        BOOST_TEST_CONTEXT( "native snapshot change=" << change )
        {
            LIB_SYMBOL changed( *original );
            const auto pins = changed.GetGraphicalPins( 0, 0 );
            BOOST_REQUIRE( !pins.empty() );
            SCH_PIN* pin = pins.front();
            SCH_FIELD* field = changed.GetField( FIELD_T::VALUE );
            BOOST_REQUIRE( field );

            switch( change )
            {
            case 0: break;
            case 1: pin->SetName( pin->GetName() + "_Changed" ); break;
            case 2: pin->SetVisible( !pin->IsVisible() ); break;
            case 3:
                pin->GetAlternates().emplace( wxS( "CapturedAlt" ),
                        SCH_PIN::ALT{ wxS( "CapturedAlt" ), GRAPHIC_PINSHAPE::CLOCK,
                                      ELECTRICAL_PINTYPE::PT_OUTPUT } );
                break;
            case 4:
            {
                auto* extra = static_cast<SCH_PIN*>( pin->Clone() );
                extra->SetNumber( wxS( "CapturedExtra" ) );
                changed.AddDrawItem( extra );
                break;
            }
            case 5: changed.AddField( new SCH_FIELD( &changed, FIELD_T::USER, wxS( "CapturedField" ) ) ); break;
            case 6: field->SetText( field->GetText() + "_Changed" ); break;
            case 7: field->SetPosition( field->GetPosition() + VECTOR2I( 1000, 2000 ) ); break;
            case 8: field->SetFont( field->GetFont() ? nullptr : KIFONT::FONT::GetFont( wxString() ) ); break;
            case 9: changed.SetKeyWords( changed.GetKeyWords() + "_Changed" ); break;
            case 10:
                BOOST_REQUIRE( !changed.GetDrawItems()[SCH_SHAPE_T].empty() );
                static_cast<SCH_SHAPE&>( changed.GetDrawItems()[SCH_SHAPE_T].front() ).Move( VECTOR2I( 1000, 2000 ) );
                break;
            case 11: changed.GetField( FIELD_T::REFERENCE )->SetText( wxS( "ChangedReference" ) ); break;
            case 12: field->SetVisible( !field->IsVisible() ); break;
            }

            const auto values = SCH_CONNECTIVITY::ExtractLibrarySymbolFact( changed );

            for( int mask : masks )
            {
                const int flags = baseFlags & ~mask;
                BOOST_CHECK_EQUAL( captured.Matches( values, flags ), original->Compare( changed, flags ) == 0 );
                BOOST_CHECK_EQUAL( values.Matches( captured, flags ), changed.Compare( *original, flags ) == 0 );
            }
        }
    }

    LIB_SYMBOL baseline( *original );
    LIB_SYMBOL derived( *original );
    derived.SetParent( original.get() );
    const auto inherited = SCH_CONNECTIVITY::ExtractLibrarySymbolFact( derived );
    BOOST_REQUIRE( inherited.inheritedPins );
    BOOST_REQUIRE( captured.Matches( inherited, baseFlags ) );
    SCH_PIN* parentPin = original->GetGraphicalPins( 0, 0 ).front();
    parentPin->SetLength( parentPin->GetLength() + 1 );
    const auto editedParent = SCH_CONNECTIVITY::ExtractLibrarySymbolFact( derived );
    BOOST_CHECK( !captured.Matches( editedParent, baseFlags ) );
    BOOST_CHECK_NE( baseline.Compare( derived, baseFlags ), 0 );
}


BOOST_AUTO_TEST_CASE( NativeSymbolAttributesMatchCompareFlags )
{
    LOCALE_IO locale;
    auto original = loadDeMorganSymbol();
    BOOST_REQUIRE( original );
    const auto captured = original->ComparisonAttributes();
    using FLAGS = SCH_ITEM::COMPARE_FLAGS;
    const int flags = ~( FLAGS::UUID | FLAGS::UNIT | FLAGS::IDENTITY );
    const std::vector<std::pair<int, std::function<void( LIB_SYMBOL& )>>> changes{
        { 0, []( auto& symbol ) { symbol.SetLocalPower(); } },
        { 0, []( auto& symbol ) { symbol.SetUnitCount( symbol.GetUnitCount() + 1, false ); } },
        { 0, []( auto& symbol ) { symbol.SetKeyWords( symbol.GetKeyWords() + " CapturedKeyword" ); } },
        { 0, []( auto& symbol ) { symbol.SetPinNameOffset( symbol.GetPinNameOffset() + 1 ); } },
        { 0, []( auto& symbol ) { symbol.LockUnits( !symbol.UnitsLocked() ); } },
        { 0, []( auto& symbol ) { symbol.GetUnitDisplayNames()[1] = wxS( "CapturedUnit" ); } },
        { 0, []( auto& symbol ) { symbol.SetBodyStyleNames( { wxS( "CapturedBody" ) } ); } },
        { 0, []( auto& symbol )
            {
                auto filters = symbol.GetFPFilters();
                filters.Add( wxS( "CapturedFilter*" ) );
                symbol.SetFPFilters( filters );
            } },
        { FLAGS::PIN_VISIBILITIES, []( auto& symbol ) { symbol.SetShowPinNames( !symbol.GetShowPinNames() ); } },
        { FLAGS::PIN_VISIBILITIES, []( auto& symbol ) { symbol.SetShowPinNumbers( !symbol.GetShowPinNumbers() ); } },
        { FLAGS::EXCLUDE_FROM_SIM,
          []( auto& symbol ) { symbol.SetExcludedFromSim( !symbol.GetExcludedFromSim() ); } },
        { FLAGS::EXCLUDE_FROM_BOM,
          []( auto& symbol ) { symbol.SetExcludedFromBOM( !symbol.GetExcludedFromBOM() ); } },
        { FLAGS::EXCLUDE_FROM_BOARD,
          []( auto& symbol ) { symbol.SetExcludedFromBoard( !symbol.GetExcludedFromBoard() ); } },
        { FLAGS::EXCLUDE_FROM_POS_FILES,
          []( auto& symbol ) { symbol.SetExcludedFromPosFiles( !symbol.GetExcludedFromPosFiles() ); } },
        { FLAGS::DNP, []( auto& symbol ) { symbol.SetDNP( !symbol.GetDNP() ); } }
    };

    for( size_t i = 0; i < changes.size(); ++i )
    {
        BOOST_TEST_CONTEXT( "native attribute change=" << i )
        {
            LIB_SYMBOL changed( *original );
            BOOST_REQUIRE( captured.Matches( changed.ComparisonAttributes(), flags ) );
            BOOST_REQUIRE_EQUAL( original->Compare( changed, flags ), 0 );
            const auto& [optionalFlag, mutate] = changes[i];
            mutate( changed );
            const auto values = changed.ComparisonAttributes();
            BOOST_CHECK( captured != values );
            BOOST_CHECK( !captured.Matches( values, flags ) );
            BOOST_CHECK_NE( original->Compare( changed, flags ), 0 );

            if( optionalFlag )
            {
                BOOST_CHECK( captured.Matches( values, flags & ~optionalFlag ) );
                BOOST_CHECK_EQUAL( original->Compare( changed, flags & ~optionalFlag ), 0 );
            }
        }
    }

    original->SetDuplicatePinNumbersAreJumpers( !captured.duplicatePinNumbersAreJumpers );
    const auto jumpers = original->ComparisonAttributes();
    BOOST_CHECK( captured != jumpers );
    BOOST_CHECK( captured.Matches( jumpers, flags ) );

    const auto pins = original->GetGraphicalPins( 0, 0 );
    BOOST_REQUIRE( !pins.empty() );
    PIN_MAP map( wxS( "CapturedAttributes" ) );
    map.SetEntry( pins.front()->GetNumber(), wxS( "CapturedPad" ) );
    original->PinMaps().AddOrReplace( map );
    const auto mapped = original->ComparisonAttributes();
    BOOST_CHECK( !captured.Matches( mapped, flags ) );
    original->PinMaps().FindByName( map.GetName() )->SetEntry( pins.front()->GetNumber(), wxS( "LaterPad" ) );
    BOOST_CHECK( !mapped.Matches( original->ComparisonAttributes(), flags ) );
    BOOST_CHECK_EQUAL( mapped.pinMaps.FindByName( map.GetName() )->GetPadNumber( pins.front()->GetNumber() ),
                       wxString( "CapturedPad" ) );

    LIB_ID footprint;
    footprint.SetLibNickname( wxS( "CapturedLibrary" ) );
    footprint.SetLibItemName( wxS( "CapturedFootprint" ) );
    original->SetAssociatedFootprints( { { footprint, map.GetName() } } );
    const auto associated = original->ComparisonAttributes();
    original->SetAssociatedFootprints( {} );
    BOOST_CHECK( !associated.Matches( original->ComparisonAttributes(), flags ) );
}


/**
 * Check the compare method.
 */
BOOST_AUTO_TEST_CASE( Compare )
{
    // Identical root part to m_part_no_data sans time stamp.
    LIB_SYMBOL testPart( "part_name" );

    // Self comparison test.
    BOOST_CHECK_EQUAL( m_part_no_data.Compare( m_part_no_data ), 0 );

    // Test for identical LIB_SYMBOL.
    BOOST_CHECK_EQUAL( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ), 0 );

    // Test name.
    testPart.SetName( "tart_name" );
    BOOST_CHECK( m_part_no_data.Compare( testPart ) < 0 );
    testPart.SetName( "cart_name" );
    BOOST_CHECK( m_part_no_data.Compare( testPart ) > 0 );
    testPart.SetName( "part_name" );

    // LIB_ID comparison tests.
    LIB_ID id = testPart.GetLibId();
    id.SetLibItemName( "tart_name" );
    testPart.SetLibId( id );
    BOOST_CHECK( m_part_no_data.Compare( testPart ) < 0 );
    id.SetLibItemName( "cart_name" );
    testPart.SetLibId( id );
    BOOST_CHECK( m_part_no_data.Compare( testPart ) > 0 );
    id.SetLibItemName( "part_name" );
    testPart.SetLibId( id );

    // Unit count comparison tests.
    testPart.SetUnitCount( 2, true );
    BOOST_CHECK( m_part_no_data.Compare( testPart ) < 0 );
    testPart.SetUnitCount( 1, true );
    m_part_no_data.SetUnitCount( 2, true );
    BOOST_CHECK( m_part_no_data.Compare( testPart ) > 0 );
    m_part_no_data.SetUnitCount( 1, true );

    // Options flag comparison tests.
    testPart.SetGlobalPower();
    BOOST_CHECK( m_part_no_data.Compare( testPart ) < 0 );
    testPart.SetNormal();
    m_part_no_data.SetGlobalPower();
    BOOST_CHECK( m_part_no_data.Compare( testPart ) > 0 );
    m_part_no_data.SetNormal();

    // Draw item list size comparison tests.
    testPart.AddDrawItem( new SCH_SHAPE( SHAPE_T::RECTANGLE, LAYER_DEVICE ) );
    m_part_no_data.AddDrawItem( new SCH_SHAPE( SHAPE_T::RECTANGLE, LAYER_DEVICE ) );
    BOOST_CHECK_EQUAL( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ), 0 );
    m_part_no_data.RemoveDrawItem( &m_part_no_data.GetDrawItems()[SCH_SHAPE_T].front() );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    testPart.RemoveDrawItem( &testPart.GetDrawItems()[SCH_SHAPE_T].front() );
    m_part_no_data.AddDrawItem( new SCH_SHAPE( SHAPE_T::RECTANGLE, LAYER_DEVICE ) );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    m_part_no_data.RemoveDrawItem( &m_part_no_data.GetDrawItems()[SCH_SHAPE_T].front() );

    // Draw item list contents comparison tests.
    testPart.AddDrawItem( new SCH_SHAPE( SHAPE_T::RECTANGLE, LAYER_DEVICE ) );
    m_part_no_data.AddDrawItem( new SCH_SHAPE( SHAPE_T::ARC, LAYER_DEVICE ) );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    m_part_no_data.RemoveDrawItem( &m_part_no_data.GetDrawItems()[SCH_SHAPE_T].front() );
    testPart.RemoveDrawItem( &testPart.GetDrawItems()[SCH_SHAPE_T].front() );
    m_part_no_data.AddDrawItem( new SCH_PIN( &m_part_no_data ) );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    m_part_no_data.RemoveDrawItem( &m_part_no_data.GetDrawItems()[SCH_PIN_T].front() );

    // Footprint filter array comparison tests.
    wxArrayString footPrintFilters;
    BOOST_CHECK( m_part_no_data.GetFPFilters() == footPrintFilters );
    footPrintFilters.Add( "b" );
    testPart.SetFPFilters( footPrintFilters );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    m_part_no_data.SetFPFilters( footPrintFilters );
    footPrintFilters.Clear();
    testPart.SetFPFilters( footPrintFilters );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    footPrintFilters.Clear();
    m_part_no_data.SetFPFilters( footPrintFilters );
    testPart.SetFPFilters( footPrintFilters );

    // Description string tests.
    m_part_no_data.SetDescription( "b" );
    testPart.SetDescription( "b" );
    BOOST_CHECK_EQUAL( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ), 0 );
    m_part_no_data.SetDescription( "a" );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    m_part_no_data.SetDescription( "c" );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    m_part_no_data.SetDescription( wxEmptyString );
    testPart.SetDescription( wxEmptyString );

    // Key word string tests.
    m_part_no_data.SetKeyWords( "b" );
    testPart.SetKeyWords( "b" );
    BOOST_CHECK_EQUAL( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ), 0 );
    m_part_no_data.SetKeyWords( "a" );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    m_part_no_data.SetKeyWords( "c" );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    m_part_no_data.SetKeyWords( wxEmptyString );
    testPart.SetKeyWords( wxEmptyString );

    // Pin name offset comparison tests.
    testPart.SetPinNameOffset( testPart.GetPinNameOffset() + 1 );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    testPart.SetPinNameOffset( testPart.GetPinNameOffset() - 2 );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    testPart.SetPinNameOffset( testPart.GetPinNameOffset() + 1 );

    // Units locked flag comparison tests.
    testPart.LockUnits( true );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    testPart.LockUnits( false );
    m_part_no_data.LockUnits( true );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    m_part_no_data.LockUnits( false );

    // Include in BOM support tests.
    testPart.SetExcludedFromBOM( true );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    testPart.SetExcludedFromBOM( false );
    m_part_no_data.SetExcludedFromBOM( true );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    m_part_no_data.SetExcludedFromBOM( false );

    // Include on board support tests.
    testPart.SetExcludedFromBoard( true );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    testPart.SetExcludedFromBoard( false );
    m_part_no_data.SetExcludedFromBoard( true );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    m_part_no_data.SetExcludedFromBoard( false );

    // Include in position files support tests.
    testPart.SetExcludedFromPosFiles( true );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    testPart.SetExcludedFromPosFiles( false );
    m_part_no_data.SetExcludedFromPosFiles( true );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    m_part_no_data.SetExcludedFromPosFiles( false );

    // Show pin names flag comparison tests.
    m_part_no_data.SetShowPinNames( false );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    m_part_no_data.SetShowPinNames( true );
    testPart.SetShowPinNames( false );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    testPart.SetShowPinNames( true );

    // Show pin numbers flag comparison tests.
    m_part_no_data.SetShowPinNumbers( false );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) < 0 );
    m_part_no_data.SetShowPinNumbers( true );
    testPart.SetShowPinNumbers( false );
    BOOST_CHECK( m_part_no_data.Compare( testPart, ~SCH_ITEM::COMPARE_FLAGS::UUID ) > 0 );
    testPart.SetShowPinNumbers( true );

    // Time stamp comparison tests.

    // Check to see if we broke the copy ctor.
    LIB_SYMBOL copy( testPart );
    BOOST_CHECK( testPart.Compare( copy ) == 0 );
}


/**
 * Check the fetch unit items code.
 */
BOOST_AUTO_TEST_CASE( GetUnitItems )
{
    // There are no unit draw items in the empty LIB_SYMBOL object.
    BOOST_CHECK( m_part_no_data.GetUnitDrawItems( 1, 1 ).size() == 0 );

    // A single unique unit with 1 pin common to all units and all body styles.
    SCH_PIN* pin1 = new SCH_PIN( &m_part_no_data );
    m_part_no_data.AddDrawItem( pin1 );
    BOOST_CHECK( m_part_no_data.GetUnitDrawItems( ALL_UNITS, ALL_BODY_STYLES ).size() == 1 );

    // A single unique unit with 1 pin in unit 1 and common to all body styles.
    pin1->SetUnit( 1 );
    BOOST_CHECK( m_part_no_data.GetUnitDrawItems( 1, ALL_BODY_STYLES ).size() == 1 );

    // A single unique unit with 1 pin in unit 1 and body style 1.
    pin1->SetBodyStyle( 1 );
    BOOST_CHECK( m_part_no_data.GetUnitDrawItems( 1, 1 ).size() == 1 );

    // Two unique units with pin 1 assigned to unit 1 and body style 1 and pin 2 assigned to
    // unit 2 and body style 1.
    SCH_PIN* pin2 = new SCH_PIN( &m_part_no_data );
    m_part_no_data.SetUnitCount( 2, true );
    pin2->SetUnit( 2 );
    pin2->SetBodyStyle( 2 );
    pin2->SetNumber( "4" );
    m_part_no_data.AddDrawItem( pin2 );
    BOOST_CHECK( m_part_no_data.GetUnitDrawItems( 2, 2 ).size() == 1 );

    // Make pin 1 body style common to all body styles.
    pin1->SetBodyStyle( ALL_BODY_STYLES );
    BOOST_CHECK( m_part_no_data.GetUnitDrawItems( 1, 1 ).size() == 1 );
    BOOST_CHECK( m_part_no_data.GetUnitDrawItems( 2, 1 ).size() == 1 );

    m_part_no_data.RemoveDrawItem( pin2 );
    m_part_no_data.RemoveDrawItem( pin1 );
    m_part_no_data.RemoveDrawItem( &*m_part_no_data.GetDrawItems().begin() );
}


/**
 * Check the fetch unit draw items code.
 */
BOOST_AUTO_TEST_CASE( GetUnitDrawItems )
{
    // An empty symbol still reports its unit and body style so the saver writes them out
    std::vector<struct LIB_SYMBOL_UNIT> units = m_part_no_data.GetUnitDrawItems();

    BOOST_REQUIRE_EQUAL( units.size(), 1u );
    BOOST_CHECK_EQUAL( units[0].m_unit, 1 );
    BOOST_CHECK_EQUAL( units[0].m_bodyStyle, 1 );
    BOOST_CHECK( units[0].m_items.empty() );

    // A pin common to all units and all body styles matches no numbered unit and gets a
    // record of its own rather than being dropped
    SCH_PIN* pin1 = new SCH_PIN( &m_part_no_data );
    pin1->SetNumber( "1" );
    m_part_no_data.AddDrawItem( pin1 );

    units = m_part_no_data.GetUnitDrawItems();

    BOOST_REQUIRE_EQUAL( units.size(), 2u );
    BOOST_CHECK_EQUAL( units[0].m_unit, 0 );
    BOOST_CHECK_EQUAL( units[0].m_bodyStyle, 0 );
    BOOST_REQUIRE_EQUAL( units[0].m_items.size(), 1u );
    BOOST_CHECK_EQUAL( units[0].m_items[0], pin1 );
    BOOST_CHECK_EQUAL( units[1].m_unit, 1 );
    BOOST_CHECK_EQUAL( units[1].m_bodyStyle, 1 );
    BOOST_CHECK( units[1].m_items.empty() );

    // Units without draw items of their own are still reported
    m_part_no_data.SetUnitCount( 3, true );

    units = m_part_no_data.GetUnitDrawItems();

    BOOST_REQUIRE_EQUAL( units.size(), 4u );
    BOOST_CHECK_EQUAL( units[0].m_unit, 0 );
    BOOST_CHECK_EQUAL( units[1].m_unit, 1 );
    BOOST_CHECK_EQUAL( units[2].m_unit, 2 );
    BOOST_CHECK_EQUAL( units[3].m_unit, 3 );
    BOOST_CHECK( units[1].m_items.empty() );
    BOOST_CHECK( units[2].m_items.empty() );
    BOOST_CHECK( units[3].m_items.empty() );

    // Both body styles of every unit are reported once De Morgan is enabled
    m_part_no_data.SetHasDeMorganBodyStyles( true );

    units = m_part_no_data.GetUnitDrawItems();

    BOOST_REQUIRE_EQUAL( units.size(), 7u );
    BOOST_CHECK_EQUAL( units[1].m_bodyStyle, 1 );
    BOOST_CHECK_EQUAL( units[2].m_bodyStyle, 2 );
}


/**
 * Check inheritance support.
 */
BOOST_AUTO_TEST_CASE( Inheritance )
{
    std::unique_ptr<LIB_SYMBOL> parent = std::make_unique<LIB_SYMBOL>( "parent" );
    BOOST_CHECK( parent->IsRoot() );
    BOOST_CHECK_EQUAL( parent->GetInheritanceDepth(), 0 );

    std::unique_ptr<LIB_SYMBOL> ref = std::make_unique<LIB_SYMBOL>( *parent );

    std::unique_ptr<LIB_SYMBOL> child = std::make_unique<LIB_SYMBOL>( "child", parent.get() );
    BOOST_CHECK( child->IsDerived() );
    BOOST_CHECK_EQUAL( child->GetInheritanceDepth(), 1 );

    std::unique_ptr<LIB_SYMBOL> grandChild = std::make_unique<LIB_SYMBOL>( "grandchild", child.get() );
    BOOST_CHECK( grandChild->IsDerived() );
    BOOST_CHECK_EQUAL( grandChild->GetInheritanceDepth(), 2 );

    BOOST_CHECK( parent->GetRootSymbol().get() == parent.get() );
    BOOST_CHECK( child->GetRootSymbol().get() == parent.get() );
    BOOST_CHECK( grandChild->GetRootSymbol().get() == parent.get() );

    std::shared_ptr<LIB_SYMBOL> parentRef = child->GetParent().lock();
    BOOST_CHECK( parentRef );
    BOOST_CHECK( parentRef == parent->SharedPtr() );
    BOOST_CHECK_EQUAL( parent->SharedPtr().use_count(), 3 );

    std::shared_ptr<LIB_SYMBOL> childRef = grandChild->GetParent().lock();
    BOOST_CHECK( childRef );
    BOOST_CHECK( childRef == child->SharedPtr() );
    BOOST_CHECK_EQUAL( child->SharedPtr().use_count(), 3 );

    BOOST_CHECK_EQUAL( child->GetUnitCount(), 1 );
    parent->SetUnitCount( 4, true );
    BOOST_CHECK_EQUAL( child->GetUnitCount(), 4 );
    parent->SetUnitCount( 1, true );

    parent->GetField( FIELD_T::DATASHEET )->SetText( "https://kicad/resistors.pdf" );
    ref->GetField( FIELD_T::DATASHEET )->SetText( "https://kicad/resistors.pdf" );

    BOOST_CHECK( *parent == *ref );

    ref->SetName( "child" );
    SCH_FIELD* field = new SCH_FIELD( nullptr, FIELD_T::USER, "Manufacturer" );
    field->SetText( "KiCad" );
    child->AddField( field );
    field->SetParent( child.get() );

    field = new SCH_FIELD( nullptr, FIELD_T::USER, "Manufacturer" );
    field->SetText( "KiCad" );
    ref->AddField( field );
    field->SetParent( ref.get() );

    BOOST_CHECK( *ref == *child->Flatten() );

    ref->SetName( "grandchild" );
    field = new SCH_FIELD( nullptr, FIELD_T::USER, "MPN" );
    field->SetText( "123456" );
    grandChild->AddField( field );
    field->SetParent( grandChild.get() );

    field = new SCH_FIELD( nullptr, FIELD_T::USER, "MPN" );
    field->SetText( "123456" );
    ref->AddField( field );
    field->SetParent( ref.get() );

    BOOST_CHECK( *ref == *grandChild->Flatten() );

    BOOST_CHECK_EQUAL( grandChild->Flatten()->GetField( FIELD_T::DATASHEET )->GetText(),
                       "https://kicad/resistors.pdf" );

    child->SetParent();
    BOOST_CHECK_EQUAL( child->GetUnitCount(), 1 );

    parentRef.reset();
    BOOST_CHECK_EQUAL( parent->SharedPtr().use_count(), 2 );
}


/**
 * Check the copy constructor.
 */
BOOST_AUTO_TEST_CASE( CopyConstructor )
{
    std::shared_ptr<LIB_SYMBOL> copy = std::make_shared<LIB_SYMBOL>( m_part_no_data );
    BOOST_CHECK( m_part_no_data == *copy.get() );
}


/**
 * Check the power and legacy power symbol tests.
 */
BOOST_AUTO_TEST_CASE( IsPowerTest )
{
    std::unique_ptr<LIB_SYMBOL> symbol = std::make_unique<LIB_SYMBOL>( "power" );
    SCH_PIN* pin = new SCH_PIN( symbol.get() );
    pin->SetNumber( "1" );
    pin->SetType( ELECTRICAL_PINTYPE::PT_POWER_IN );
    pin->SetVisible( false );
    symbol->AddDrawItem( pin );

    BOOST_CHECK( !symbol->IsPower() );
    BOOST_CHECK( symbol->IsNormal() );

    symbol->SetGlobalPower();
    BOOST_CHECK( symbol->IsPower() );
    BOOST_CHECK( !symbol->IsNormal() );

    // symbol->SetNormal();
    // symbol->GetReferenceField().SetText( wxS( "#PWR" ) );
    // BOOST_CHECK( symbol->IsPower() );

    // Legacy power symbols are limited to a single pin.
    // pin = new LIB_PIN( symbol.get() );
    // pin->SetNumber( "2" );
    // pin->SetType( ELECTRICAL_PINTYPE::PT_POWER_IN );
    // pin->SetVisible( false );
    // symbol->AddDrawItem( pin );
    // BOOST_CHECK( !symbol->IsPower() );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23788
 *
 * SetUnitCount() must reject values less than 1. Previously, an importer (Altium .schdoc)
 * could pass a negative or zero unit count, which caused the deletion loop to erase the
 * mandatory fields (REFERENCE, VALUE, etc.) because their m_unit (== 0) was greater than
 * the requested aCount. The symbol then crashed later when GetReferenceField() returned
 * a null pointer that was implicitly dereferenced.
 */
BOOST_AUTO_TEST_CASE( SetUnitCountRejectsInvalidValues )
{
    auto checkMandatoryFields = []( LIB_SYMBOL& aSymbol )
    {
        BOOST_CHECK_EQUAL( aSymbol.GetUnitCount(), 1 );
        BOOST_CHECK_NE( aSymbol.GetField( FIELD_T::REFERENCE ), nullptr );
        BOOST_CHECK_NE( aSymbol.GetField( FIELD_T::VALUE ), nullptr );
        BOOST_CHECK_NE( aSymbol.GetField( FIELD_T::FOOTPRINT ), nullptr );
        BOOST_CHECK_NE( aSymbol.GetField( FIELD_T::DATASHEET ), nullptr );
        BOOST_CHECK_NE( aSymbol.GetField( FIELD_T::DESCRIPTION ), nullptr );

        // Reading the reference field text must not crash. This was the original SIGSEGV
        // path through CONNECTION_SUBGRAPH::GetDriverPriority() reported in issue 23788.
        BOOST_CHECK_NO_THROW( (void) aSymbol.GetReferenceField().GetText() );
    };

    // Sanity check the freshly constructed symbol.
    LIB_SYMBOL baseline( wxS( "test_part" ) );
    checkMandatoryFields( baseline );

    // When wxDEBUG_LEVEL > 0 the wxCHECK fires (caught by CHECK_WX_ASSERT) and the function
    // does not modify the symbol. With wxDEBUG_LEVEL == 0 the wxCHECK is silent and the
    // function returns early without modification. Cover both call paths so the test
    // exercises the actual SetUnitCount entry on every build configuration.
    LIB_SYMBOL zeroCount( wxS( "test_part" ) );
    CHECK_WX_ASSERT( zeroCount.SetUnitCount( 0, true ) );
#if wxDEBUG_LEVEL == 0
    zeroCount.SetUnitCount( 0, true );
#endif
    checkMandatoryFields( zeroCount );

    LIB_SYMBOL negativeCount( wxS( "test_part" ) );
    CHECK_WX_ASSERT( negativeCount.SetUnitCount( -1, true ) );
#if wxDEBUG_LEVEL == 0
    negativeCount.SetUnitCount( -1, true );
#endif
    checkMandatoryFields( negativeCount );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25004
 *
 * Dropping a symbol back to a single body style must delete the alternate drawings whichever
 * order the caller updates the body style metadata in.  DIALOG_LIB_SYMBOL_PROPERTIES cleared
 * the De Morgan flag first, which made SetBodyStyleCount() see a previous count of 1 and skip
 * the deletion.  The orphans then drew on top of the standard body style because renderers ask
 * for body style 0 (all) when a symbol has only one.
 */
BOOST_AUTO_TEST_CASE( DeleteDeMorganBodyStyleDrawItems )
{
    for( bool clearFlagFirst : { false, true } )
    {
        std::unique_ptr<LIB_SYMBOL> symbol = loadDeMorganSymbol();
        BOOST_REQUIRE( symbol );
        BOOST_REQUIRE( symbol->HasDeMorganBodyStyles() );
        BOOST_REQUIRE( alternateBodyStyleItemCount( *symbol ) > 0 );

        if( clearFlagFirst )
        {
            symbol->SetHasDeMorganBodyStyles( false );
            symbol->SetBodyStyleCount( 1, false, false );
        }
        else
        {
            symbol->SetBodyStyleCount( 1, false, false );
            symbol->SetHasDeMorganBodyStyles( false );
        }

        symbol->SetBodyStyleNames( {} );

        BOOST_CHECK_EQUAL( symbol->GetBodyStyleCount(), 1 );
        BOOST_CHECK_EQUAL( alternateBodyStyleItemCount( *symbol ), 0 );
    }
}


/**
 * Libraries already written with orphaned alternate drawings must load without them.  The
 * declared body style count is authoritative for V10 and later files.
 */
BOOST_AUTO_TEST_CASE( OrphanedBodyStyleItemsAreNotLoaded )
{
    std::unique_ptr<LIB_SYMBOL> symbol = loadDeMorganSymbol();
    BOOST_REQUIRE( symbol );

    // Reproduce what a broken save left on disk: no De Morgan declaration, alternate drawings
    symbol->SetHasDeMorganBodyStyles( false );
    BOOST_REQUIRE( alternateBodyStyleItemCount( *symbol ) > 0 );

    SCOPED_TEMP_LIB tempLib;
    saveToLib( tempLib.GetPath(), *symbol );

    IO_RELEASER<SCH_IO> pi( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    LIB_SYMBOL* reloaded = pi->LoadSymbol( tempLib.GetPath(), wxS( "4001" ) );

    BOOST_REQUIRE( reloaded );
    BOOST_CHECK_EQUAL( reloaded->GetBodyStyleCount(), 1 );
    BOOST_CHECK_EQUAL( alternateBodyStyleItemCount( *reloaded ), 0 );

    // The standard body style must survive the pruning
    BOOST_CHECK( !reloaded->GetUnitDrawItems( 1, BODY_STYLE::BASE ).empty() );
    BOOST_CHECK_EQUAL( reloaded->GetUnitCount(), symbol->GetUnitCount() );
}


BOOST_AUTO_TEST_CASE( NativeComparisonDetectsPinTypeChanges )
{
    LOCALE_IO locale;
    const auto original = loadDeMorganSymbol();
    BOOST_REQUIRE( original );
    LIB_SYMBOL changed( *original );
    const int flags = ~( SCH_ITEM::COMPARE_FLAGS::UUID | SCH_ITEM::COMPARE_FLAGS::UNIT
                        | SCH_ITEM::COMPARE_FLAGS::IDENTITY );
    BOOST_REQUIRE_EQUAL( original->Compare( changed, flags ), 0 );
    BOOST_REQUIRE_EQUAL( changed.Compare( *original, flags ), 0 );
    SCH_PIN* pin = changed.GetGraphicalPins( 0, 0 ).front();
    BOOST_REQUIRE( pin );
    const auto previous = pin->GetType();
    pin->SetType( previous == ELECTRICAL_PINTYPE::PT_INPUT ? ELECTRICAL_PINTYPE::PT_OUTPUT
                                                         : ELECTRICAL_PINTYPE::PT_INPUT );
    BOOST_REQUIRE( pin->GetType() != previous );
    BOOST_CHECK_NE( original->Compare( changed, flags ), 0 );
    BOOST_CHECK_NE( changed.Compare( *original, flags ), 0 );
}


BOOST_AUTO_TEST_CASE( NativeComparisonDetectsAddedPins )
{
    LOCALE_IO locale;
    const auto original = loadDeMorganSymbol();
    BOOST_REQUIRE( original );
    LIB_SYMBOL changed( *original );
    const int flags = ~( SCH_ITEM::COMPARE_FLAGS::UUID | SCH_ITEM::COMPARE_FLAGS::UNIT
                        | SCH_ITEM::COMPARE_FLAGS::IDENTITY );
    BOOST_REQUIRE_EQUAL( original->Compare( changed, flags ), 0 );
    BOOST_REQUIRE_EQUAL( changed.Compare( *original, flags ), 0 );
    const auto pins = original->GetGraphicalPins( 0, 0 );
    BOOST_REQUIRE( !pins.empty() );
    auto* extra = static_cast<SCH_PIN*>( pins.front()->Clone() );
    extra->SetNumber( "NativeExtra" );
    changed.AddDrawItem( extra );
    BOOST_REQUIRE_EQUAL( changed.GetGraphicalPins( 0, 0 ).size(), pins.size() + 1 );
    BOOST_CHECK_NE( original->Compare( changed, flags ), 0 );
    BOOST_CHECK_NE( changed.Compare( *original, flags ), 0 );
}


BOOST_AUTO_TEST_CASE( NativeComparisonHonorsMissingAndExtraFieldFlags )
{
    LOCALE_IO locale;
    const auto original = loadDeMorganSymbol();
    BOOST_REQUIRE( original );
    LIB_SYMBOL changed( *original );
    const int flags = ~( SCH_ITEM::COMPARE_FLAGS::UUID | SCH_ITEM::COMPARE_FLAGS::UNIT
                        | SCH_ITEM::COMPARE_FLAGS::IDENTITY );
    BOOST_REQUIRE_EQUAL( original->Compare( changed, flags ), 0 );
    BOOST_REQUIRE_EQUAL( changed.Compare( *original, flags ), 0 );
    const wxString name( "Native comparison field" );
    BOOST_REQUIRE( !original->GetField( name ) );
    changed.AddField( new SCH_FIELD( &changed, FIELD_T::USER, name ) );
    BOOST_REQUIRE( changed.GetField( name ) );
    BOOST_CHECK_EQUAL( original->Compare( changed, flags & ~SCH_ITEM::COMPARE_FLAGS::MISSING_FIELDS ), 0 );
    BOOST_CHECK_EQUAL( changed.Compare( *original, flags & ~SCH_ITEM::COMPARE_FLAGS::EXTRA_FIELDS ), 0 );
    BOOST_CHECK_NE( original->Compare( changed, flags ), 0 );
    BOOST_CHECK_NE( changed.Compare( *original, flags ), 0 );
}


BOOST_AUTO_TEST_CASE( NativeComparisonHonorsPinVisibilityFlag )
{
    LOCALE_IO locale;
    const auto original = loadDeMorganSymbol();
    BOOST_REQUIRE( original );
    LIB_SYMBOL changed( *original );
    const int flags = ~( SCH_ITEM::COMPARE_FLAGS::UUID | SCH_ITEM::COMPARE_FLAGS::UNIT
                        | SCH_ITEM::COMPARE_FLAGS::IDENTITY );
    BOOST_REQUIRE_EQUAL( original->Compare( changed, flags ), 0 );
    BOOST_REQUIRE_EQUAL( changed.Compare( *original, flags ), 0 );
    const auto pins = changed.GetGraphicalPins( 0, 0 );
    BOOST_REQUIRE( !pins.empty() );
    SCH_PIN* pin = pins.front();
    pin->SetVisible( !pin->IsVisible() );
    BOOST_CHECK_EQUAL( original->Compare( changed, flags & ~SCH_ITEM::COMPARE_FLAGS::PIN_VISIBILITIES ), 0 );
    BOOST_CHECK_EQUAL( changed.Compare( *original, flags & ~SCH_ITEM::COMPARE_FLAGS::PIN_VISIBILITIES ), 0 );
    BOOST_CHECK_NE( original->Compare( changed, flags ), 0 );
    BOOST_CHECK_NE( changed.Compare( *original, flags ), 0 );
}


BOOST_AUTO_TEST_CASE( NativeComparisonHonorsAlternateDefinitionFlag )
{
    LOCALE_IO locale;
    const auto original = loadDeMorganSymbol();
    BOOST_REQUIRE( original );
    LIB_SYMBOL changed( *original );
    const int flags = ~( SCH_ITEM::COMPARE_FLAGS::UUID | SCH_ITEM::COMPARE_FLAGS::UNIT
                        | SCH_ITEM::COMPARE_FLAGS::IDENTITY );
    BOOST_REQUIRE_EQUAL( original->Compare( changed, flags ), 0 );
    BOOST_REQUIRE_EQUAL( changed.Compare( *original, flags ), 0 );
    const auto pins = changed.GetGraphicalPins( 0, 0 );
    BOOST_REQUIRE( !pins.empty() );
    SCH_PIN* pin = pins.front();
    const wxString name( "Native alternate" );
    BOOST_REQUIRE( !pin->GetAlternates().contains( name ) );
    pin->GetAlternates().emplace( name, SCH_PIN::ALT{ name, GRAPHIC_PINSHAPE::LINE,
                                                     ELECTRICAL_PINTYPE::PT_INPUT } );
    BOOST_CHECK_EQUAL( original->Compare( changed, flags & ~SCH_ITEM::COMPARE_FLAGS::PIN_ALT_DEFS ), 0 );
    BOOST_CHECK_EQUAL( changed.Compare( *original, flags & ~SCH_ITEM::COMPARE_FLAGS::PIN_ALT_DEFS ), 0 );
    BOOST_CHECK_NE( original->Compare( changed, flags ), 0 );
    BOOST_CHECK_NE( changed.Compare( *original, flags ), 0 );
}


/**
 * Shapes at one position with disjoint custom properties must both be compared.
 */
BOOST_AUTO_TEST_CASE( NativeComparisonSeesShapesWithDisjointCustomProperties )
{
    LOCALE_IO  locale;
    wxFileName libPath( wxString::FromUTF8( KI_TEST::GetTestDataRootDir() ) );
    libPath.AppendDir( "libraries" );
    libPath.SetFullName( "Device.kicad_sym" );

    IO_RELEASER<SCH_IO> pi( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    LIB_SYMBOL*         cached = pi->LoadSymbol( libPath.GetFullPath(), wxS( "Antenna_Chip" ) );
    BOOST_REQUIRE( cached );

    LIB_SYMBOL              original( *cached );
    const VECTOR2I          start( schIUScale.mmToIU( -2.54 ), 0 );
    std::vector<SCH_SHAPE*> shapes;

    for( SCH_ITEM& item : original.GetDrawItems()[SCH_SHAPE_T] )
    {
        if( item.GetPosition() == start )
            shapes.push_back( static_cast<SCH_SHAPE*>( &item ) );
    }

    BOOST_REQUIRE_EQUAL( shapes.size(), 2 );
    shapes[0]->SetCustomProperty( wxS( "A" ), wxS( "1" ) );
    shapes[1]->SetCustomProperty( wxS( "B" ), wxS( "1" ) );

    const int flags =
            ~( SCH_ITEM::COMPARE_FLAGS::UUID | SCH_ITEM::COMPARE_FLAGS::UNIT | SCH_ITEM::COMPARE_FLAGS::IDENTITY );

    for( const wxString& key : { wxS( "A" ), wxS( "B" ) } )
    {
        LIB_SYMBOL changed( original );
        BOOST_REQUIRE_EQUAL( original.Compare( changed, flags ), 0 );

        for( SCH_ITEM& item : changed.GetDrawItems()[SCH_SHAPE_T] )
        {
            if( item.GetCustomProperties().contains( key ) )
                static_cast<SCH_SHAPE&>( item ).SetWidth( schIUScale.mmToIU( 0.5 ) );
        }

        BOOST_CHECK_NE( original.Compare( changed, flags ), 0 );
    }
}


/**
 * A derived symbol that defines no filters of its own must not be written carrying its
 * parent's, because the parser assigns whatever it reads straight onto the symbol, so a
 * written inherited value comes back as an override and the symbol stops following its parent.
 */
BOOST_AUTO_TEST_CASE( InheritedFootprintFiltersAreNotWritten )
{
    LIB_SYMBOL parent( wxS( "MAX291" ) );
    LIB_SYMBOL derived( wxS( "MAX293" ) );

    parent.SetFPFilters( filterList( { wxS( "DIP*" ), wxS( "SOIC*" ) } ) );
    derived.SetParent( &parent );

    BOOST_REQUIRE( derived.IsDerived() );
    BOOST_CHECK( derived.GetRawFPFilters().IsEmpty() );

    // The resolving accessor must keep reporting what the symbol uses
    BOOST_CHECK( derived.GetFPFilters() == parent.GetFPFilters() );

    BOOST_CHECK( formatted( parent ).Contains( wxS( "ki_fp_filters" ) ) );
    BOOST_CHECK( !formatted( derived ).Contains( wxS( "ki_fp_filters" ) ) );

    // A schematic caches a flattened copy, which is a root and so must carry the filters
    std::unique_ptr<LIB_SYMBOL> flattened = derived.Flatten();
    BOOST_REQUIRE( flattened );
    BOOST_CHECK( flattened->IsRoot() );
    BOOST_CHECK( flattened->GetRawFPFilters() == parent.GetFPFilters() );
    BOOST_CHECK( formatted( *flattened ).Contains( wxS( "ki_fp_filters" ) ) );
}


/**
 * Filters the derived symbol does own are a deliberate override and must still be written.
 */
BOOST_AUTO_TEST_CASE( OwnFootprintFiltersAreWritten )
{
    LIB_SYMBOL parent( wxS( "MAX291" ) );
    LIB_SYMBOL derived( wxS( "MAX293" ) );

    parent.SetFPFilters( filterList( { wxS( "DIP*" ) } ) );
    derived.SetParent( &parent );
    derived.SetFPFilters( filterList( { wxS( "QFN*" ) } ) );

    BOOST_CHECK( derived.GetFPFilters() == filterList( { wxS( "QFN*" ) } ) );

    wxString text = formatted( derived );
    BOOST_CHECK( text.Contains( wxS( "ki_fp_filters" ) ) );
    BOOST_CHECK( text.Contains( wxS( "QFN*" ) ) );
    BOOST_CHECK( !text.Contains( wxS( "DIP*" ) ) );
}


/**
 * Clearing a derived symbol's filters returns it to inheriting rather than writing a copy of
 * the parent's list onto it.  An empty own-list is how a symbol says "inherit", so a derived
 * symbol cannot express "deliberately no filters" at all, the same as for its keywords and its
 * empty mandatory fields.
 */
BOOST_AUTO_TEST_CASE( ClearingOwnFootprintFiltersReturnsToInheriting )
{
    LIB_SYMBOL parent( wxS( "MAX291" ) );
    LIB_SYMBOL derived( wxS( "MAX293" ) );

    parent.SetFPFilters( filterList( { wxS( "DIP*" ), wxS( "SOIC*" ) } ) );
    derived.SetParent( &parent );

    // Dropping one of two inherited filters is a real override and must be kept
    derived.SetFPFilters( filterList( { wxS( "SOIC*" ) } ) );
    BOOST_CHECK( derived.GetFPFilters() == filterList( { wxS( "SOIC*" ) } ) );

    wxString kept = formatted( derived );
    BOOST_CHECK( kept.Contains( wxS( "SOIC*" ) ) );
    BOOST_CHECK( !kept.Contains( wxS( "DIP*" ) ) );

    // Dropping the last one leaves nothing of its own, so the parent's list applies again
    derived.SetFPFilters( wxArrayString() );
    BOOST_CHECK( derived.GetRawFPFilters().IsEmpty() );
    BOOST_CHECK( derived.GetFPFilters() == parent.GetFPFilters() );

    // What must not happen is the parent's list being stamped onto the child as an override
    BOOST_CHECK( !formatted( derived ).Contains( wxS( "ki_fp_filters" ) ) );
}


/**
 * The round trip through a real library file is what makes the leak permanent: write, read
 * back, and the child owns filters nobody set on it.
 */
BOOST_AUTO_TEST_CASE( FootprintFiltersSurviveSaveAndReload )
{
    SCOPED_TEMP_LIB tempLib;

    {
        LIB_SYMBOL parent( wxS( "MAX291" ) );
        parent.GetValueField().SetText( wxS( "MAX291" ) );
        parent.SetFPFilters( filterList( { wxS( "DIP*" ), wxS( "SOIC*" ) } ) );

        LIB_SYMBOL derived( wxS( "MAX293" ) );
        derived.GetValueField().SetText( wxS( "MAX293" ) );
        derived.SetParent( &parent );

        // saveToLib() writes a single symbol, and the parent has to land first
        IO_RELEASER<SCH_IO> pi( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
        pi->CreateLibrary( tempLib.GetPath() );
        pi->SaveSymbol( tempLib.GetPath(), std::make_unique<LIB_SYMBOL>( parent ) );
        pi->SaveSymbol( tempLib.GetPath(), std::make_unique<LIB_SYMBOL>( derived ) );
        pi->SaveLibrary( tempLib.GetPath() );
    }

    IO_RELEASER<SCH_IO> pi( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
    LIB_SYMBOL*         parent = pi->LoadSymbol( tempLib.GetPath(), wxS( "MAX291" ) );
    LIB_SYMBOL*         derived = pi->LoadSymbol( tempLib.GetPath(), wxS( "MAX293" ) );

    BOOST_REQUIRE( parent && derived );
    BOOST_REQUIRE( derived->IsDerived() );

    BOOST_CHECK( derived->GetRawFPFilters().IsEmpty() );
    BOOST_CHECK( derived->GetFPFilters() == filterList( { wxS( "DIP*" ), wxS( "SOIC*" ) } ) );

    // Retracking the parent is the point: a new parent filter reaches the child
    parent->SetFPFilters( filterList( { wxS( "QFN*" ) } ) );
    BOOST_CHECK( derived->GetFPFilters() == filterList( { wxS( "QFN*" ) } ) );
}


BOOST_AUTO_TEST_SUITE_END()
