/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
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
 * Test suite for #SCH_SHEET_PATH and #SCH_SHEET_LIST
 */

#include <qa_utils/uuid_test_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include "eeschema_test_utils.h"

// Code under test
#include <sch_sheet_path.h>

#include <wildcards_and_files_ext.h>
#include <base_units.h>
#include <eeschema_helpers.h>
#include <richio.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <schematic.h>

#include <atomic>
#include <sstream>
#include <thread>

class TEST_SCH_SHEET_PATH_FIXTURE
{
public:
    TEST_SCH_SHEET_PATH_FIXTURE() : m_schematic( nullptr )
    {
        for( unsigned i = 0; i < 4; ++i )
        {
            m_sheets.emplace_back( nullptr, VECTOR2I( i, i ) );

            std::ostringstream ss;
            ss << "Sheet" << i;
            m_sheets[i].GetField( FIELD_T::SHEET_NAME )->SetText( ss.str() );
            m_sheets[i].SetParent( &m_schematic );
        }

        // 0->1->2
        m_linear.push_back( &m_sheets[0] );
        m_linear.push_back( &m_sheets[1] );
        m_linear.push_back( &m_sheets[2] );
    }

    SCHEMATIC      m_schematic;
    SCH_SHEET_PATH m_empty_path;

    /**
     * We look at sheet 2 in the hierarchy:
     * Sheets: 0 -> 1 -> 2
     */
    SCH_SHEET_PATH m_linear;

    /// handy store of SCH_SHEET objects
    std::vector<SCH_SHEET> m_sheets;
};


/**
 * Declare the test suite
 */
BOOST_FIXTURE_TEST_SUITE( SchSheetPath, TEST_SCH_SHEET_PATH_FIXTURE )


/**
 * Check properties of an empty SCH_SHEET_PATH
 */
BOOST_AUTO_TEST_CASE( Empty )
{
    BOOST_CHECK_EQUAL( m_empty_path.size(), 0 );

    BOOST_CHECK_THROW( m_empty_path.at( 0 ), std::out_of_range );

    // Sheet paths with no SCH_SCHEET object are illegal.
    // CHECK_WX_ASSERT( m_empty_path.GetPageNumber() );

    // These accessors return nullptr when empty (i.e. they don't crash)
    BOOST_CHECK_EQUAL( m_empty_path.Last(), nullptr );
    BOOST_CHECK_EQUAL( m_empty_path.LastScreen(), nullptr );

    BOOST_CHECK_EQUAL( m_empty_path.PathAsString(), "/" );
    BOOST_CHECK_EQUAL( m_empty_path.PathHumanReadable(), "/" );
}


/**
 * Check properties of a non-empty SCH_SHEET_PATH
 */
BOOST_AUTO_TEST_CASE( NonEmpty )
{
    BOOST_CHECK_EQUAL( m_linear.size(), 3 );

    BOOST_CHECK_EQUAL( m_linear.at( 0 ), &m_sheets[0] );
    BOOST_CHECK_EQUAL( m_linear.at( 1 ), &m_sheets[1] );
    BOOST_CHECK_EQUAL( m_linear.at( 2 ), &m_sheets[2] );

    BOOST_CHECK_EQUAL( m_linear.Last(), &m_sheets[2] );
    BOOST_CHECK_EQUAL( m_linear.LastScreen(), nullptr );

    // don't know what the uuids will be, but we know the format: /<8-4-4-4-12>/<8-4-4-4-12>/
    BOOST_CHECK_PREDICATE(
            KI_TEST::IsUUIDPathWithLevels, ( m_linear.PathAsString().ToStdString() )( 2 ) );

    // Sheet0 is the root sheet and isn't in the path
    BOOST_CHECK_EQUAL( m_linear.PathHumanReadable(), "/Sheet1/Sheet2/" );
}


BOOST_AUTO_TEST_CASE( Compare )
{
    SCH_SHEET_PATH otherEmpty;

    BOOST_CHECK( m_empty_path == otherEmpty );

    BOOST_CHECK( m_empty_path != m_linear );
}


BOOST_AUTO_TEST_CASE( SheetListGetOrdinalPath )
{
    // The "complex_hierarchy" test project has a root sheet with two sheets that reference the
    // same file.
    std::unique_ptr<SCHEMATIC> schematic;
    wxFileName fn( wxString::Format( wxS( "%snetlists/complex_hierarchy" ),
                                     KI_TEST::GetEeschemaTestDataDir() ),
                   wxS( "complex_hierarchy" ), FILEEXT::KiCadSchematicFileExtension );

    schematic.reset( EESCHEMA_HELPERS::LoadSchematic( fn.GetFullPath(), false, false, nullptr ) );
    BOOST_REQUIRE( schematic );

    SCH_SHEET_LIST hierarchy = schematic->Hierarchy();
    BOOST_CHECK_EQUAL( hierarchy.size(), 3 );

    // A null pointer should always result in an empty return value.
    BOOST_CHECK( !hierarchy.GetOrdinalPath( nullptr ) );

    // The root sheet is a single instance.  It's always ordinal.
    BOOST_CHECK( hierarchy.GetOrdinalPath( schematic->RootScreen() ).value() == hierarchy.at( 0 ) );

    // The shared schematic with the lowest page number is the ordinal sheet path.
    SCH_SHEET* sheet = hierarchy.at( 1 ).Last();
    BOOST_CHECK( hierarchy.GetOrdinalPath( sheet->GetScreen() ).value() == hierarchy.at( 1 ) );

    // The shared sheet with a higher page number is not the ordinal sheet path.
    sheet = hierarchy.at( 2 ).Last();
    BOOST_CHECK( hierarchy.GetOrdinalPath( sheet->GetScreen() ).value() == hierarchy.at( 1 ) );
}


/**
 * Test sheet path page number properties.
 */
BOOST_AUTO_TEST_CASE( SheetPathPageProperties )
{
    // BOOST_CHECK_EQUAL( m_linear.GetPageNumber(), wxEmptyString );

    // Add new instance to sheet object.
    // BOOST_CHECK( m_linear.Last()->AddInstance( m_linear.Path() ) );
    // m_linear.SetPageNumber( "1" );
    // BOOST_CHECK_EQUAL( m_linear.GetPageNumber(), "1" );
    // m_linear.SetPageNumber( "i" );
    // BOOST_CHECK_EQUAL( m_linear.GetPageNumber(), "i" );
}


/**
 * Test PathHumanReadable with sheet names containing slashes.
 * This tests the fix for GitLab issue #21878 where slashes in sheet names
 * caused incorrect netclass pattern matching.
 */
BOOST_AUTO_TEST_CASE( PathHumanReadableWithSlashes )
{
    SCH_SHEET_PATH pathWithSlash;
    SCHEMATIC schematicLocal( nullptr );
    std::vector<SCH_SHEET> sheets;

    for( unsigned i = 0; i < 3; ++i )
    {
        sheets.emplace_back( nullptr, VECTOR2I( i, i ) );
        sheets[i].SetParent( &schematicLocal );
    }

    sheets[0].GetField( FIELD_T::SHEET_NAME )->SetText( "Root" );
    sheets[1].GetField( FIELD_T::SHEET_NAME )->SetText( "Power/Supply" );
    sheets[2].GetField( FIELD_T::SHEET_NAME )->SetText( "SubSheet" );

    pathWithSlash.push_back( &sheets[0] );
    pathWithSlash.push_back( &sheets[1] );
    pathWithSlash.push_back( &sheets[2] );

    // Without escaping, the path contains the literal '/' in the sheet name
    wxString unescaped = pathWithSlash.PathHumanReadable( true, false, false );
    BOOST_CHECK_EQUAL( unescaped, "/Power/Supply/SubSheet/" );

    // With escaping, the '/' in the sheet name becomes "{slash}"
    wxString escaped = pathWithSlash.PathHumanReadable( true, false, true );
    BOOST_CHECK_EQUAL( escaped, "/Power{slash}Supply/SubSheet/" );

    // The escaped version should be unambiguous since '/' only means path separator
    // and "{slash}" means a literal slash character in the sheet name.

    // Test with stripping trailing separator
    wxString escapedNoTrail = pathWithSlash.PathHumanReadable( true, true, true );
    BOOST_CHECK_EQUAL( escapedNoTrail, "/Power{slash}Supply/SubSheet" );
}


/**
 * Check that Path() answers from the current sheet list rather than from stale state.
 */
BOOST_AUTO_TEST_CASE( PathFollowsSheetListChanges )
{
    const KIID_PATH before = m_linear.Path();

    BOOST_REQUIRE_EQUAL( before.size(), 3u );

    m_linear.push_back( &m_sheets[3] );

    const KIID_PATH grown = m_linear.Path();

    BOOST_CHECK_EQUAL( grown.size(), 4u );
    BOOST_CHECK( grown != before );

    m_linear.pop_back();

    BOOST_CHECK( m_linear.Path() == before );
}


/**
 * The parallel connectivity workers all resolve names against sheet paths they share, so Path()
 * has to stay correct when several threads reach the same path at once.  It used to fill a lazy
 * member cache, and concurrent fills reallocated that buffer under each other.
 */
BOOST_AUTO_TEST_CASE( PathIsSafeOnSharedPaths )
{
    // Copy before asking m_linear for its path: a lazily filled cache would otherwise come
    // across already populated and the threads would never race to fill it
    std::vector<SCH_SHEET_PATH> shared( 4000, m_linear );

    const KIID_PATH expected = m_linear.Path();

    unsigned threadCount = std::max( 4u, std::min( 8u, std::thread::hardware_concurrency() ) );

    std::atomic<unsigned> live( 0 );
    std::atomic<unsigned> mismatches( 0 );
    std::vector<std::thread> threads;

    for( unsigned ii = 0; ii < threadCount; ++ii )
    {
        threads.emplace_back(
                [&]()
                {
                    // Walk in step with the other threads so they collide on the same path
                    live.fetch_add( 1 );

                    while( live.load() < threadCount )
                        std::this_thread::yield();

                    for( const SCH_SHEET_PATH& path : shared )
                    {
                        if( path.Path() != expected )
                            mismatches.fetch_add( 1 );
                    }
                } );
    }

    for( std::thread& thread : threads )
        thread.join();

    BOOST_CHECK_EQUAL( mismatches.load(), 0u );
}


BOOST_AUTO_TEST_SUITE_END()


/// Find the first sheet path backed by \a aFileName
static const SCH_SHEET_PATH* findPathByFileName( const SCH_SHEET_LIST& aHierarchy,
                                                 const wxString& aFileName )
{
    for( const SCH_SHEET_PATH& path : aHierarchy )
    {
        if( path.LastScreen() && path.LastScreen()->GetFileName().EndsWith( aFileName ) )
            return &path;
    }

    return nullptr;
}


/// Serialize the screen of \a aSheet through the production save path
static std::string formatSheet( SCH_SHEET* aSheet, SCHEMATIC* aSchematic )
{
    SCH_IO_KICAD_SEXPR io;
    STRING_FORMATTER   formatter;

    io.FormatSchematicToFormatter( &formatter, aSheet, aSchematic );

    return formatter.GetString();
}


/// Drag the last sheet symbol on \a aScreen above the first one
static void moveLastSheetSymbolToTop( SCH_SCREEN* aScreen )
{
    std::vector<SCH_ITEM*> sheets;
    aScreen->GetSheets( &sheets );

    BOOST_REQUIRE( sheets.size() > 1 );

    SCH_SHEET* first = static_cast<SCH_SHEET*>( sheets.front() );
    SCH_SHEET* last = static_cast<SCH_SHEET*>( sheets.back() );

    last->SetPosition( first->GetPosition() - VECTOR2I( 0, schIUScale.mmToIU( 10 ) ) );
}


class TEST_SCH_ORDINAL_PATH_FIXTURE : public KI_TEST::SCHEMATIC_TEST_FIXTURE
{
public:
    /// Load verbatim, so the page numbers stay as the file holds them
    void Load( const wxString& aRelativePath, const wxString& aBaseName )
    {
        wxFileName fn( wxString::Format( wxS( "%s%s" ), KI_TEST::GetEeschemaTestDataDir(),
                                         aRelativePath ),
                       aBaseName, FILEEXT::KiCadSchematicFileExtension );

        LoadSchematic( fn );
        BOOST_REQUIRE( m_schematic );
    }
};


BOOST_FIXTURE_TEST_SUITE( SchSheetPathOrdinal, TEST_SCH_ORDINAL_PATH_FIXTURE )


// sub2 has two unnumbered instances annotated R1/R2 and R3/R4, so the ordinal decides what its file holds
BOOST_AUTO_TEST_CASE( OrdinalPathIgnoresSheetSymbolPosition )
{
    Load( wxS( "netlists/hierarchy_aliases" ), wxS( "hierarchy_aliases" ) );

    SCH_SHEET_LIST        hierarchy = m_schematic->Hierarchy();
    const SCH_SHEET_PATH* sub2 = findPathByFileName( hierarchy, wxS( "sub2.kicad_sch" ) );

    BOOST_REQUIRE( sub2 );

    SCH_SHEET*  sub2Sheet = sub2->Last();
    SCH_SCREEN* sub2Screen = sub2->LastScreen();

    BOOST_REQUIRE( hierarchy.GetOrdinalPath( sub2Screen ) );

    wxString    ordinalBefore = hierarchy.GetOrdinalPath( sub2Screen )->Path().AsString();
    std::string savedBefore = formatSheet( sub2Sheet, m_schematic.get() );

    // R1 is the first instance's reference and is what the shared file holds today
    BOOST_CHECK( savedBefore.find( "\"Reference\" \"R1\"" ) != std::string::npos );

    // The unrelated edit, one level up and nowhere near sub2
    moveLastSheetSymbolToTop( m_schematic->RootScreen() );
    m_schematic->RefreshHierarchy();

    hierarchy = m_schematic->Hierarchy();

    BOOST_REQUIRE( hierarchy.GetOrdinalPath( sub2Screen ) );

    BOOST_CHECK_EQUAL( hierarchy.GetOrdinalPath( sub2Screen )->Path().AsString(), ordinalBefore );
    BOOST_CHECK( formatSheet( sub2Sheet, m_schematic.get() ) == savedBefore );
}


// Four copies of one sheet each hold four copies of another and no instance carries a page number
BOOST_AUTO_TEST_CASE( OrdinalPathStableInReplicatedHierarchy )
{
    Load( wxS( "issue14787" ), wxS( "issue14787" ) );

    SCH_SHEET_LIST        hierarchy = m_schematic->Hierarchy();
    const SCH_SHEET_PATH* motor = findPathByFileName( hierarchy, wxS( "Motor_Driver.kicad_sch" ) );
    const SCH_SHEET_PATH* driver = findPathByFileName( hierarchy, wxS( "DRV8311P.kicad_sch" ) );
    const SCH_SHEET_PATH* sense = findPathByFileName( hierarchy, wxS( "VSENSE.kicad_sch" ) );

    BOOST_REQUIRE( motor );
    BOOST_REQUIRE( driver );
    BOOST_REQUIRE( sense );

    SCH_SCREEN* motorScreen = motor->LastScreen();
    SCH_SCREEN* driverScreen = driver->LastScreen();
    SCH_SCREEN* senseScreen = sense->LastScreen();
    SCH_SHEET*  senseSheet = sense->Last();

    BOOST_REQUIRE( hierarchy.GetOrdinalPath( driverScreen ) );
    BOOST_REQUIRE( hierarchy.GetOrdinalPath( senseScreen ) );

    wxString    driverBefore = hierarchy.GetOrdinalPath( driverScreen )->Path().AsString();
    wxString    senseBefore = hierarchy.GetOrdinalPath( senseScreen )->Path().AsString();
    std::string savedBefore = formatSheet( senseSheet, m_schematic.get() );

    // The unrelated edit from the report, rearranging sheet symbols one level up
    moveLastSheetSymbolToTop( motorScreen );
    m_schematic->RefreshHierarchy();

    hierarchy = m_schematic->Hierarchy();

    BOOST_REQUIRE( hierarchy.GetOrdinalPath( driverScreen ) );
    BOOST_REQUIRE( hierarchy.GetOrdinalPath( senseScreen ) );

    BOOST_CHECK_EQUAL( hierarchy.GetOrdinalPath( driverScreen )->Path().AsString(), driverBefore );
    BOOST_CHECK_EQUAL( hierarchy.GetOrdinalPath( senseScreen )->Path().AsString(), senseBefore );
    BOOST_CHECK( formatSheet( senseSheet, m_schematic.get() ) == savedBefore );
}


BOOST_AUTO_TEST_SUITE_END()
