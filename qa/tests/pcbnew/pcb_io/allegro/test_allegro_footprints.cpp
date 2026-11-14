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
 * @file test_allegro_footprints.cpp
 * Test suite for import of Cadence Allegro package symbols (.dra files)
 */

#include "allegro_test_utils.h"

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <wx/filename.h>

#include <board.h>
#include <footprint.h>
#include <ki_exception.h>
#include <pad.h>
#include <pcb_text.h>
#include <zone.h>

#include <pcbnew/pcb_io/allegro/pcb_io_allegro.h>


using namespace KI_TEST;


struct ALLEGRO_FOOTPRINT_FIXTURE
{
    /**
     * Import a .dra from the test data, and check it was named after the file.
     */
    std::unique_ptr<FOOTPRINT> loadDraFile( const std::string& aFileName )
    {
        wxString name;

        std::unique_ptr<FOOTPRINT> fp =
                m_plugin.ImportFootprint( wxString( AllegroFootprintFile( aFileName ) ), name, nullptr );

        if( fp )
        {
            BOOST_REQUIRE_EQUAL( name.ToStdString(), wxFileName( aFileName ).GetName().ToStdString() );
            BOOST_REQUIRE( fp->GetParent() == nullptr );
        }

        return fp;
    }

    /**
     * Get the pad numbers of a footprint, sorted lexicographically.
     */
    static std::vector<wxString> padNumbers( const FOOTPRINT& aFp )
    {
        std::vector<wxString> numbers;

        for( const PAD* pad : aFp.Pads() )
            numbers.push_back( pad->GetNumber() );

        std::sort( numbers.begin(), numbers.end() );

        return numbers;
    }

    /**
     * Check if a footprint has any graphical items on the specified layer.
     */
    static bool hasGraphicOnLayer( const FOOTPRINT& aFp, PCB_LAYER_ID aLayer )
    {
        return std::any_of( aFp.GraphicalItems().begin(), aFp.GraphicalItems().end(),
                            [aLayer]( const BOARD_ITEM* aItem )
                            {
                                return aItem->GetLayer() == aLayer;
                            } );
    }

    PCB_IO_ALLEGRO m_plugin;
};


BOOST_FIXTURE_TEST_SUITE( AllegroFootprints, ALLEGRO_FOOTPRINT_FIXTURE )


/**
 * Check we can read Allegro footprint files and reject board files.
 */
BOOST_AUTO_TEST_CASE( FileCanReadChecks )
{
    BOOST_CHECK( m_plugin.GetLibraryFileDesc().m_FileExtensions == std::vector<std::string>{ "dra" } );
    BOOST_CHECK( m_plugin.GetLibraryDesc().m_FileExtensions.empty() );

    BOOST_CHECK( m_plugin.CanReadBoard( wxString( AllegroBoardFile( "TRS80_POWER/TRS80_POWER.brd" ) ) ) );
    BOOST_CHECK( !m_plugin.CanReadBoard( wxString( AllegroFootprintFile( "0805.dra" ) ) ) );

    BOOST_CHECK( m_plugin.CanReadFootprint( wxString( AllegroFootprintFile( "0805.dra" ) ) ) );
    BOOST_CHECK( !m_plugin.CanReadFootprint( wxString( AllegroBoardFile( "TRS80_POWER/TRS80_POWER.brd" ) ) ) );
}


/**
 * A board file is not a footprint, even if it is handed to the importer directly.
 */
BOOST_AUTO_TEST_CASE( FootprintImportRejectsBoardFile )
{
    wxString name;

    BOOST_CHECK_THROW(
            m_plugin.ImportFootprint( wxString( AllegroBoardFile( "TRS80_POWER/TRS80_POWER.brd" ) ), name, nullptr ),
            IO_ERROR );
}


/**
 * An SMD chip footprint.
 */
BOOST_AUTO_TEST_CASE( SMD0805 )
{
    std::unique_ptr<FOOTPRINT> fp = loadDraFile( "0805.dra" );

    BOOST_REQUIRE( fp != nullptr );

    BOOST_REQUIRE_EQUAL( fp->Pads().size(), 2 );
    BOOST_CHECK( padNumbers( *fp ) == std::vector<wxString>( { wxS( "1" ), wxS( "2" ) } ) );

    for( const PAD* pad : fp->Pads() )
    {
        BOOST_CHECK( pad->GetAttribute() == PAD_ATTRIB::SMD );
        BOOST_CHECK( pad->IsOnLayer( F_Cu ) );
        BOOST_CHECK_EQUAL( pad->GetSize( F_Cu ), VECTOR2I( 1500000, 1300000 ) );

        // The pins are rotated 90 degs, which presents the 1.5 x 1.3 padstack as 1.3 x 1.5
        // on screen.
        BOOST_CHECK_EQUAL( pad->GetFPRelativeOrientation().AsDegrees(), 90.0 );

        // Pads sit either side of the origin, on the X axis
        BOOST_CHECK_EQUAL( pad->GetPosition().y, 0 );
        BOOST_CHECK_EQUAL( std::abs( pad->GetPosition().x ), 950000 );
    }

    // Allegro's refdes placeholder becomes KiCad's placeholder field
    BOOST_CHECK_EQUAL( fp->GetReference(), wxS( "REF**" ) );
    BOOST_CHECK( fp->Reference().IsVisible() );

    // The mounting style is derived from the pads
    BOOST_CHECK( fp->GetFootprintType() == FOOTPRINT_TYPE::SMD );

    // The silkscreen body and the place-bound courtyard both survive
    BOOST_CHECK( hasGraphicOnLayer( *fp, F_SilkS ) );
    BOOST_CHECK( hasGraphicOnLayer( *fp, F_CrtYd ) );

    // A package symbol holds its drawing frame on the board geometry classes, which are not
    // part of the footprint
    BOOST_CHECK( !hasGraphicOnLayer( *fp, Edge_Cuts ) );

    // Pin numbers are pad numbers, not graphic text
    for( const BOARD_ITEM* item : fp->GraphicalItems() )
    {
        if( item->Type() != PCB_TEXT_T )
            continue;

        const wxString& text = static_cast<const PCB_TEXT*>( item )->GetText();

        BOOST_CHECK( text != wxS( "1" ) );
        BOOST_CHECK( text != wxS( "2" ) );
    }
}


/**
 * A plated through-hole footprint: the drill and the pad both come from the padstack the pin
 * points at.
 */
BOOST_AUTO_TEST_CASE( ThroughHolePad )
{
    std::unique_ptr<FOOTPRINT> fp = loadDraFile( "pth1100c40u_m4.dra" );

    BOOST_REQUIRE( fp != nullptr );

    BOOST_REQUIRE_GE( fp->Pads().size(), 1 );

    const PAD* pad = fp->Pads().front();

    BOOST_CHECK( pad->GetAttribute() == PAD_ATTRIB::PTH );
    BOOST_CHECK_GT( pad->GetDrillSize().x, 0 );

    BOOST_CHECK( fp->GetFootprintType() == FOOTPRINT_TYPE::THROUGH_HOLE );
}


/**
 * An SD card socket drawn in Allegro 16.5: thirteen contacts, numbered 1 to 12 with a
 * split 3A, plus two unnumbered NPTH board-lock pads
 */
BOOST_AUTO_TEST_CASE( SDCardSocket )
{
    std::unique_ptr<FOOTPRINT> fp = loadDraFile( "con_sdcard_13f_sm_ra_511.dra" );

    BOOST_REQUIRE( fp != nullptr );

    BOOST_REQUIRE_EQUAL( fp->Pads().size(), 15 );

    // Thirteen numbered contacts; the two unnumbered pads are board locks, checked below
    std::vector<wxString> numbered;

    for( const PAD* pad : fp->Pads() )
    {
        if( !pad->GetNumber().IsEmpty() )
            numbered.push_back( pad->GetNumber() );
    }

    std::sort( numbered.begin(), numbered.end() );

    BOOST_CHECK( numbered
                 == std::vector<wxString>( { wxS( "1" ), wxS( "10" ), wxS( "11" ), wxS( "12" ), wxS( "2" ), wxS( "3" ),
                                             wxS( "3A" ), wxS( "4" ), wxS( "5" ), wxS( "6" ), wxS( "7" ), wxS( "8" ),
                                             wxS( "9" ) } ) );

    int smdCount = 0;
    int npthCount = 0;

    for( const PAD* pad : fp->Pads() )
    {
        if( pad->GetAttribute() == PAD_ATTRIB::SMD )
        {
            smdCount++;
            BOOST_CHECK_EQUAL( pad->GetDrillSize().x, 0 );
        }
        else if( pad->GetAttribute() == PAD_ATTRIB::NPTH )
        {
            npthCount++;
            BOOST_CHECK_GT( pad->GetDrillSize().x, 0 );
        }
        else
        {
            BOOST_ERROR( "unexpected pad attribute" );
        }
    }

    BOOST_CHECK_EQUAL( smdCount, 13 );
    BOOST_CHECK_EQUAL( npthCount, 2 );

    // The body is drawn on silkscreen, courtyard and fab
    // There are no graphics on copper layers or edge cuts
    BOOST_CHECK( hasGraphicOnLayer( *fp, F_SilkS ) );
    BOOST_CHECK( hasGraphicOnLayer( *fp, F_CrtYd ) );
    BOOST_CHECK( hasGraphicOnLayer( *fp, F_Fab ) );
    BOOST_CHECK( !hasGraphicOnLayer( *fp, F_Cu ) );
    BOOST_CHECK( !hasGraphicOnLayer( *fp, B_Cu ) );
    BOOST_CHECK( !hasGraphicOnLayer( *fp, Edge_Cuts ) );
}


/**
 * Check that shapes that should become rule areas, do become rule areas.
 */
BOOST_AUTO_TEST_CASE( ShapesToRuleAreas )
{
    std::unique_ptr<FOOTPRINT> fp = loadDraFile( "con_sdcard_13f_sm_ra_511.dra" );

    BOOST_REQUIRE( fp != nullptr );

    int bottomCopper = 0;
    int allCopper = 0;
    int userLayer = 0;

    for( const ZONE* zone : fp->Zones() )
    {
        // All the zones in this footprint should be rule areas.
        BOOST_CHECK( zone->GetIsRuleArea() );

        const LSET layers = zone->GetLayerSet();

        if( layers == LSET( { B_Cu } ) )
        {
            bottomCopper++;
        }
        else if( layers == LSET::AllCuMask() )
        {
            allCopper++;
        }
        else if( layers.count() == 1 && !IsCopperLayer( layers.Seq().front() ) )
        {
            // DFA bounds have no natural home in KiCad, so they land on a user layer
            userLayer++;
        }
        else
        {
            BOOST_ERROR( "rule area covers an unexpected layer set" );
        }
    }

    BOOST_CHECK_EQUAL( bottomCopper, 2 );
    BOOST_CHECK_EQUAL( allCopper, 4 );
    BOOST_CHECK_EQUAL( userLayer, 4 );
    BOOST_CHECK_EQUAL( fp->Zones().size(), 10 );
}

BOOST_AUTO_TEST_SUITE_END()
