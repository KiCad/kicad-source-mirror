/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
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

#include <boost/test/unit_test.hpp>

#include <board.h>
#include <board_design_settings.h>
#include <drill/drill_enumerator.h>
#include <footprint.h>
#include <netinfo.h>
#include <pad.h>
#include <pcb_shape.h>
#include <pcbnew/exporters/gendrill_excellon_writer.h>
#include <pcbnew/exporters/gendrill_gerber_writer.h>
#include <pcbnew/pcb_io/odbpp/pcb_io_odbpp.h>
#include <pcbnew/pcb_track.h>
#include <pcbnew_utils/board_test_utils.h>
#include <pcbnew_utils/board_file_utils.h>
#include <qa_utils/file_utils.h>
#include <settings/settings_manager.h>
#include <base_units.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>

#include <core/utf8.h>

#include <wx/dir.h>
#include <wx/ffile.h>
#include <wx/filename.h>
#include <wx/tokenzr.h>


namespace
{
std::vector<wxString> ExportGerberDrill( BOARD& aBoard, const KI_TEST::SCOPED_TEMP_DIR& aDir )
{
    GERBER_WRITER gerber( &aBoard );
    gerber.SetOptions( VECTOR2I( 0, 0 ) );
    gerber.SetFormat( 6 );
    BOOST_REQUIRE( gerber.CreateDrillandMapFilesSet( aDir.PathStr(), true, false, true ) );
    return gerber.GetCreatedFiles();
}


size_t CountContaining( const std::vector<wxString>& aFiles, const wxString& aPart )
{
    return std::count_if( aFiles.begin(), aFiles.end(), [&]( const wxString& aName )
    {
        return aName.Contains( aPart );
    } );
}
} // anonymous namespace


BOOST_AUTO_TEST_CASE( GerberDrillBoardDefaultsCreateProtectionFiles )
{
    std::unique_ptr<BOARD> board =
            KI_TEST::RequireBoardFromPcbnewQAData( "drc_via_stack/FillFromBoardHonoursTheBoardDefault.kicad_pcb" );
    BOOST_REQUIRE( board->GetDesignSettings().m_FillVias );
    BOOST_REQUIRE( board->GetDesignSettings().m_TentViasFront );

    KI_TEST::SCOPED_TEMP_DIR dir( wxT( "gerber_default_protection" ) );
    std::vector<wxString> created = ExportGerberDrill( *board, dir );
    auto front = std::find_if( created.begin(), created.end(), []( const wxString& aName )
    {
        return aName.EndsWith( wxT( "-tenting-front.gbr" ) );
    } );
    BOOST_REQUIRE( front != created.end() );
    std::ifstream stream( std::filesystem::path( front->ToStdString() ), std::ios::binary );
    std::string frontTenting( std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} );

    BOOST_CHECK_EQUAL( CountContaining( created, wxT( "-filling-" ) ), 2 );
    BOOST_CHECK_EQUAL( CountContaining( created, wxT( "-tenting-" ) ), 1 );
    BOOST_CHECK_EQUAL( CountContaining( created, wxT( "-tenting-front.gbr" ) ), 1 );
    BOOST_CHECK( frontTenting.find( "TF,FileFunction,Other,Tenting-Front" ) != std::string::npos );
}


// Plating belongs to TF.FileFunction, so only the bare Gerber drill functions may appear
static std::set<std::string> ExcellonToolFunctions( const char* aBoard )
{
    std::unique_ptr<BOARD> board = KI_TEST::RequireBoardFromPcbnewQAData( aBoard );

    KI_TEST::SCOPED_TEMP_DIR dir( wxT( "excellon_tool_attributes" ) );
    EXCELLON_WRITER          excellon( board.get() );
    excellon.SetOptions( false, false, VECTOR2I( 0, 0 ), false );
    excellon.SetFormat( true );
    BOOST_REQUIRE( excellon.CreateDrillandMapFilesSet( dir.PathStr(), true, false, nullptr ) );

    const std::set<std::string> allowed = { "ViaDrill", "BackDrill", "ComponentDrill", "ComponentDrill,PressFit",
                                            "CastellatedDrill", "MechanicalDrill" };
    const std::string           prefix = "; #@! TA.AperFunction,";
    std::set<std::string>       found;

    for( const wxString& name : excellon.GetCreatedFiles() )
    {
        if( !name.EndsWith( wxT( ".drl" ) ) )
            continue;

        std::ifstream stream( std::filesystem::path( name.ToStdString() ), std::ios::binary );
        std::string   line;

        while( std::getline( stream, line ) )
        {
            if( line.rfind( prefix, 0 ) != 0 )
                continue;

            while( !line.empty() && ( line.back() == '\r' || line.back() == '\n' ) )
                line.pop_back();

            std::string function = line.substr( prefix.size() );
            BOOST_CHECK_MESSAGE( allowed.count( function ), "Unexpected tool function " << function );
            found.insert( function );
        }
    }

    return found;
}


BOOST_AUTO_TEST_CASE( ExcellonToolAttributesUseGerberDrillFunctions )
{
    std::set<std::string> roles = ExcellonToolFunctions( "odbpp/pad_roles.kicad_pcb" );

    BOOST_CHECK( roles.count( "ViaDrill" ) );
    BOOST_CHECK( roles.count( "ComponentDrill" ) );
    BOOST_CHECK( roles.count( "ComponentDrill,PressFit" ) );
    BOOST_CHECK( roles.count( "MechanicalDrill" ) );

    BOOST_CHECK( ExcellonToolFunctions( "issue19325/issue19325.kicad_pcb" ).count( "CastellatedDrill" ) );
    BOOST_CHECK( ExcellonToolFunctions( "odbpp/pad_backdrill.kicad_pcb" ).count( "BackDrill" ) );
}


BOOST_AUTO_TEST_CASE( GerberPadBackdrillUsesBackDrillFunction )
{
    std::unique_ptr<BOARD> board = KI_TEST::RequireBoardFromPcbnewQAData( "odbpp/pad_backdrill.kicad_pcb" );

    KI_TEST::SCOPED_TEMP_DIR dir( wxT( "gerber_pad_backdrill" ) );
    std::vector<wxString>    created = ExportGerberDrill( *board, dir );
    bool                     found = false;

    for( const wxString& name : created )
    {
        if( !name.Contains( wxT( "Backdrill" ) ) || !name.EndsWith( wxT( "-drl.gbr" ) ) )
            continue;

        std::ifstream stream( std::filesystem::path( name.ToStdString() ), std::ios::binary );
        std::string   contents( std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} );

        found = true;
        BOOST_CHECK( contents.find( "TA.AperFunction,BackDrill" ) != std::string::npos );
        BOOST_CHECK( contents.find( "TA.AperFunction,ComponentDrill" ) == std::string::npos );
    }

    BOOST_CHECK( found );
}


BOOST_AUTO_TEST_CASE( GerberNpthHolesUseMechanicalDrillFunction )
{
    std::unique_ptr<BOARD> board = KI_TEST::RequireBoardFromPcbnewQAData( "odbpp/pad_roles.kicad_pcb" );

    KI_TEST::SCOPED_TEMP_DIR dir( wxT( "gerber_npth_mechanical" ) );
    std::vector<wxString>    created = ExportGerberDrill( *board, dir );
    bool                     found = false;

    for( const wxString& name : created )
    {
        if( !name.Contains( wxT( "NPTH" ) ) || !name.EndsWith( wxT( "-drl.gbr" ) ) )
            continue;

        std::ifstream stream( std::filesystem::path( name.ToStdString() ), std::ios::binary );
        std::string   contents( std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} );

        found = true;
        BOOST_CHECK( contents.find( "TA.AperFunction,MechanicalDrill" ) != std::string::npos );
        BOOST_CHECK( contents.find( "TA.AperFunction,ComponentDrill" ) == std::string::npos );

        // pad_roles has one NPTH slot among its round NPTH holes
        const std::string slotComment = "G04 aperture for slot hole*";
        size_t            slotCount = 0;

        for( size_t pos = contents.find( slotComment ); pos != std::string::npos;
             pos = contents.find( slotComment, pos + 1 ) )
        {
            slotCount++;
        }

        BOOST_CHECK_EQUAL( slotCount, 1U );
    }

    BOOST_CHECK( found );
}


BOOST_AUTO_TEST_CASE( GerberBackdrillDoesNotInheritViaProtection )
{
    std::unique_ptr<BOARD> board = KI_TEST::RequireBoardFromPcbnewQAData( "issue25021/backdrill.kicad_pcb" );
    BOOST_REQUIRE( board->GetDesignSettings().m_TentViasFront );
    BOOST_REQUIRE( board->GetDesignSettings().m_TentViasBack );

    for( const DRILL_SPAN& span : EnumerateDrillSpans( *board ) )
    {
        if( !span.m_IsBackdrill )
            continue;

        DRILL_QUERY query;
        query.m_Span = span;

        for( const DRILL_OPERATION& op : EnumerateDrillOperations( *board, query ) )
        {
            BOOST_CHECK( !op.m_TopTented );
            BOOST_CHECK( !op.m_BottomTented );
            BOOST_CHECK( !op.m_TopCovered );
            BOOST_CHECK( !op.m_BottomCovered );
            BOOST_CHECK( !op.m_TopPlugged );
            BOOST_CHECK( !op.m_BottomPlugged );
        }
    }

    KI_TEST::SCOPED_TEMP_DIR dir( wxT( "gerber_backdrill_protection" ) );
    std::vector<wxString> created = ExportGerberDrill( *board, dir );
    BOOST_CHECK_EQUAL( CountContaining( created, wxT( "-tenting-front.gbr" ) ), 1 );
    BOOST_CHECK_EQUAL( CountContaining( created, wxT( "-tenting-back.gbr" ) ), 1 );
}


BOOST_AUTO_TEST_CASE( BackdrillCamOutputs )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_cam_outputs" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "backdrill_board.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 6 );
    board.SetFileName( boardFile.GetFullPath() );

    PCB_VIA* via = new PCB_VIA( &board );
    via->SetPadstackMode( PADSTACK::MODE::NORMAL );
    via->SetPosition( VECTOR2I( 0, 0 ) );
    via->SetLayerPair( F_Cu, B_Cu );
    via->SetDrill( pcbIUScale.mmToIU( 0.30 ) );
    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.60 ) );
    via->SetSecondaryDrillSize( pcbIUScale.mmToIU( 0.20 ) );
    via->SetSecondaryDrillStartLayer( F_Cu );
    via->SetSecondaryDrillEndLayer( In3_Cu );
    via->SetFrontPostMachiningMode( PAD_DRILL_POST_MACHINING_MODE::COUNTERSINK );
    via->SetFrontPostMachiningSize( pcbIUScale.mmToIU( 0.60 ) );
    via->SetFrontPostMachiningDepth( pcbIUScale.mmToIU( 0.15 ) );
    via->SetFrontPostMachiningAngle( 900 );
    board.Add( via );

    EXCELLON_WRITER excellon( &board );
    excellon.SetOptions( false, false, VECTOR2I( 0, 0 ), false );
    excellon.SetFormat( true );
    BOOST_REQUIRE( excellon.CreateDrillandMapFilesSet( tempDir.PathStr(), true, false, nullptr ) );

    wxFileName excellonFile( tempDir.PathStr(), wxT( "backdrill_board_Backdrills_Drill_1_4.drl" ) );
    BOOST_REQUIRE( excellonFile.FileExists() );

    wxFFile excellonStream( excellonFile.GetFullPath(), wxT( "rb" ) );
    wxString excellonContents;
    BOOST_REQUIRE( excellonStream.ReadAll( &excellonContents ) );
    BOOST_CHECK( excellonContents.Contains( wxT( "TF.FileFunction,NonPlated,1,4,Blind" ) ) );
    BOOST_CHECK( excellonContents.Contains( wxT( "; Backdrill" ) ) );
    BOOST_CHECK( excellonContents.Contains( wxT( "post-machining" ) ) );

    wxFileName layerPairFile( tempDir.PathStr(), wxT( "backdrill_board-front-in3-backdrill.drl" ) );
    BOOST_CHECK( !layerPairFile.FileExists() );

    wxFileName pthFile( tempDir.PathStr(), wxT( "backdrill_board-PTH.drl" ) );
    BOOST_REQUIRE( pthFile.FileExists() );

    wxFFile pthStream( pthFile.GetFullPath(), wxT( "rb" ) );
    wxString pthContents;
    BOOST_REQUIRE( pthStream.ReadAll( &pthContents ) );
    BOOST_CHECK( pthContents.Contains( wxT( "; Post-machining front countersink dia 0.600mm depth 0.150mm angle 90deg" ) ) );

    GERBER_WRITER gerber( &board );
    gerber.SetOptions( VECTOR2I( 0, 0 ) );
    gerber.SetFormat( 6 );
    BOOST_REQUIRE( gerber.CreateDrillandMapFilesSet( tempDir.PathStr(), true, false, false, nullptr ) );

    wxFileName gerberFile( tempDir.PathStr(), wxT( "backdrill_board_Backdrills_Drill_1_4-drl.gbr" ) );
    BOOST_REQUIRE( gerberFile.FileExists() );

    wxFFile gerberStream( gerberFile.GetFullPath(), wxT( "rb" ) );
    wxString gerberContents;
    BOOST_REQUIRE( gerberStream.ReadAll( &gerberContents ) );
    BOOST_CHECK( gerberContents.Contains( wxT( "%TA.AperFunction,BackDrill*%" ) ) );
    BOOST_CHECK( gerberContents.Contains( wxT( "%TF.FileFunction,NonPlated,1,4,Blind,Drill*%" ) ) );

    wxFileName gerberLayerPairFile( tempDir.PathStr(), wxT( "backdrill_board-front-in3-backdrill-drl.gbr" ) );
    BOOST_CHECK( !gerberLayerPairFile.FileExists() );

    wxFileName odbRoot( tempDir.PathStr(), wxEmptyString );
    odbRoot.AppendDir( wxT( "odb_out" ) );
    BOOST_REQUIRE( odbRoot.Mkdir( wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) );

    PCB_IO_ODBPP odbExporter;
    std::map<std::string, UTF8> props;
    props["units"] = "mm";
    props["sigfig"] = "4";
    BOOST_REQUIRE_NO_THROW( odbExporter.SaveBoard( odbRoot.GetFullPath(), board, &props ) );

    wxFileName drill1Dir( odbRoot.GetFullPath(), wxEmptyString );
    drill1Dir.AppendDir( wxT( "steps" ) );
    drill1Dir.AppendDir( wxT( "pcb" ) );
    drill1Dir.AppendDir( wxT( "layers" ) );
    drill1Dir.AppendDir( wxT( "drill1" ) );
    BOOST_REQUIRE( drill1Dir.DirExists() );

    wxFileName toolsFile( drill1Dir.GetFullPath(), wxT( "tools" ) );
    BOOST_REQUIRE( toolsFile.FileExists() );

    wxFFile toolsStream( toolsFile.GetFullPath(), wxT( "rb" ) );
    wxString toolsContents;
    BOOST_REQUIRE( toolsStream.ReadAll( &toolsContents ) );
    BOOST_CHECK( toolsContents.Contains( wxT( "TYPE=NON_PLATED" ) ) );
    BOOST_CHECK( toolsContents.Contains( wxT( "TYPE2=BLIND" ) ) );

    wxFileName matrixFile( odbRoot.GetFullPath(), wxEmptyString );
    matrixFile.AppendDir( wxT( "matrix" ) );
    matrixFile.SetFullName( wxT( "matrix" ) );
    BOOST_REQUIRE( matrixFile.FileExists() );

    wxFFile matrixStream( matrixFile.GetFullPath(), wxT( "rb" ) );
    wxString matrixContents;
    BOOST_REQUIRE( matrixStream.ReadAll( &matrixContents ) );
    BOOST_CHECK( matrixContents.Contains( wxT( "ADD_TYPE=BACKDRILL" ) ) );

    matrixStream.Close();
    toolsStream.Close();
    gerberStream.Close();
    excellonStream.Close();
    pthStream.Close();
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23914
// Only front-side (secondary) backdrill holes were exported; back-side (tertiary)
// backdrill operations never produced a drill file.
BOOST_AUTO_TEST_CASE( FrontAndBackBackdrillCamOutputs )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_cam_front_back" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "backdrill_pair_board.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 6 );
    board.SetFileName( boardFile.GetFullPath() );

    PCB_VIA* topVia = new PCB_VIA( &board );
    topVia->SetPadstackMode( PADSTACK::MODE::NORMAL );
    topVia->SetPosition( VECTOR2I( 0, 0 ) );
    topVia->SetLayerPair( F_Cu, B_Cu );
    topVia->SetDrill( pcbIUScale.mmToIU( 0.30 ) );
    topVia->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.60 ) );
    topVia->SetSecondaryDrillSize( pcbIUScale.mmToIU( 0.40 ) );
    topVia->SetSecondaryDrillStartLayer( F_Cu );
    topVia->SetSecondaryDrillEndLayer( In1_Cu );
    board.Add( topVia );

    PCB_VIA* bottomVia = new PCB_VIA( &board );
    bottomVia->SetPadstackMode( PADSTACK::MODE::NORMAL );
    bottomVia->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 5.0 ), 0 ) );
    bottomVia->SetLayerPair( F_Cu, B_Cu );
    bottomVia->SetDrill( pcbIUScale.mmToIU( 0.30 ) );
    bottomVia->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.60 ) );
    bottomVia->SetTertiaryDrillSize( pcbIUScale.mmToIU( 0.40 ) );
    bottomVia->SetTertiaryDrillStartLayer( B_Cu );
    bottomVia->SetTertiaryDrillEndLayer( In3_Cu );
    board.Add( bottomVia );

    EXCELLON_WRITER excellon( &board );
    excellon.SetOptions( false, false, VECTOR2I( 0, 0 ), false );
    excellon.SetFormat( true );
    BOOST_REQUIRE( excellon.CreateDrillandMapFilesSet( tempDir.PathStr(), true, false, nullptr ) );

    wxFileName topBackdrillFile( tempDir.PathStr(), wxT( "backdrill_pair_board_Backdrills_Drill_1_2.drl" ) );
    BOOST_CHECK_MESSAGE( topBackdrillFile.FileExists(),
                         "Front-side backdrill drill file should be produced" );

    // Start=B_Cu (UI index 6) drilled toward In3_Cu (UI index 4) in a 6-layer board
    wxFileName bottomBackdrillFile( tempDir.PathStr(), wxT( "backdrill_pair_board_Backdrills_Drill_6_4.drl" ) );
    BOOST_CHECK_MESSAGE( bottomBackdrillFile.FileExists(),
                         "Back-side (tertiary) backdrill drill file should be produced" );

    if( bottomBackdrillFile.FileExists() )
    {
        wxFFile stream( bottomBackdrillFile.GetFullPath(), wxT( "rb" ) );
        wxString contents;
        BOOST_REQUIRE( stream.ReadAll( &contents ) );
        BOOST_CHECK( contents.Contains( wxT( "; Backdrill" ) ) );
        stream.Close();
    }
}


// Stronger coverage for https://gitlab.com/kicad/code/kicad/-/issues/23914
// A single via can carry both a front-side (secondary) and a back-side
// (tertiary) backdrill. Both drill files must be produced.
BOOST_AUTO_TEST_CASE( DualBackdrillSameViaCamOutputs )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_cam_dual" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "dual_backdrill_board.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 6 );
    board.SetFileName( boardFile.GetFullPath() );

    PCB_VIA* via = new PCB_VIA( &board );
    via->SetPadstackMode( PADSTACK::MODE::NORMAL );
    via->SetPosition( VECTOR2I( 0, 0 ) );
    via->SetLayerPair( F_Cu, B_Cu );
    via->SetDrill( pcbIUScale.mmToIU( 0.30 ) );
    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.60 ) );
    via->SetSecondaryDrillSize( pcbIUScale.mmToIU( 0.40 ) );
    via->SetSecondaryDrillStartLayer( F_Cu );
    via->SetSecondaryDrillEndLayer( In1_Cu );
    via->SetTertiaryDrillSize( pcbIUScale.mmToIU( 0.40 ) );
    via->SetTertiaryDrillStartLayer( B_Cu );
    via->SetTertiaryDrillEndLayer( In3_Cu );
    board.Add( via );

    EXCELLON_WRITER excellon( &board );
    excellon.SetOptions( false, false, VECTOR2I( 0, 0 ), false );
    excellon.SetFormat( true );
    BOOST_REQUIRE( excellon.CreateDrillandMapFilesSet( tempDir.PathStr(), true, false, nullptr ) );

    wxFileName topBackdrillFile( tempDir.PathStr(), wxT( "dual_backdrill_board_Backdrills_Drill_1_2.drl" ) );
    BOOST_CHECK( topBackdrillFile.FileExists() );

    wxFileName bottomBackdrillFile( tempDir.PathStr(), wxT( "dual_backdrill_board_Backdrills_Drill_6_4.drl" ) );
    BOOST_CHECK( bottomBackdrillFile.FileExists() );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26309
// A backdrilled through-hole pad reached IPC-2581 and ODB++ but was dropped from the NC drill
// output, so the fabricator was silently given drill data that did not match the design.
BOOST_AUTO_TEST_CASE( PadBackdrillCamOutputs )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_cam_pad" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "pad_backdrill_board.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 4 );
    board.SetFileName( boardFile.GetFullPath() );

    FOOTPRINT* footprint = new FOOTPRINT( &board );
    footprint->SetPosition( VECTOR2I( 0, 0 ) );
    board.Add( footprint );

    PAD* pad = new PAD( footprint );
    pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
    pad->SetAttribute( PAD_ATTRIB::PTH );
    pad->SetLayerSet( PAD::PTHMask() );
    pad->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 5.0 ), 0 ) );
    pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
    pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 2.0 ), pcbIUScale.mmToIU( 2.0 ) ) );
    pad->SetDrillSize( VECTOR2I( pcbIUScale.mmToIU( 1.475 ), pcbIUScale.mmToIU( 1.475 ) ) );
    pad->SetTertiaryDrillSize( VECTOR2I( pcbIUScale.mmToIU( 2.0 ), pcbIUScale.mmToIU( 2.0 ) ) );
    pad->SetTertiaryDrillStartLayer( B_Cu );
    pad->SetTertiaryDrillEndLayer( B_Cu );
    footprint->Add( pad );

    // A via backdrilled over the same span, so the pad has to share the span's drill file
    PCB_VIA* via = new PCB_VIA( &board );
    via->SetPadstackMode( PADSTACK::MODE::NORMAL );
    via->SetPosition( VECTOR2I( 0, 0 ) );
    via->SetLayerPair( F_Cu, B_Cu );
    via->SetDrill( pcbIUScale.mmToIU( 0.60 ) );
    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 1.10 ) );
    via->SetTertiaryDrillSize( pcbIUScale.mmToIU( 1.20 ) );
    via->SetTertiaryDrillStartLayer( B_Cu );
    via->SetTertiaryDrillEndLayer( B_Cu );
    board.Add( via );

    EXCELLON_WRITER excellon( &board );
    excellon.SetOptions( false, false, VECTOR2I( 0, 0 ), false );
    excellon.SetFormat( true );
    BOOST_REQUIRE( excellon.CreateDrillandMapFilesSet( tempDir.PathStr(), true, false, nullptr ) );

    wxFileName backdrillFile( tempDir.PathStr(), wxT( "pad_backdrill_board_Backdrills_Drill_4_4.drl" ) );
    BOOST_REQUIRE( backdrillFile.FileExists() );

    wxFFile  excellonStream( backdrillFile.GetFullPath(), wxT( "rb" ) );
    wxString excellonContents;
    BOOST_REQUIRE( excellonStream.ReadAll( &excellonContents ) );
    BOOST_CHECK_MESSAGE( excellonContents.Contains( wxT( "C2.000" ) ),
                         "The pad backdrill should be written to the span's drill file" );
    BOOST_CHECK_MESSAGE( excellonContents.Contains( wxT( "C1.200" ) ),
                         "The via backdrill should still share the span's drill file" );
    BOOST_CHECK( excellonContents.Contains( wxT( "X5.0Y0.0" ) ) );
    excellonStream.Close();

    GERBER_WRITER gerber( &board );
    gerber.SetOptions( VECTOR2I( 0, 0 ) );
    gerber.SetFormat( 6 );
    BOOST_REQUIRE( gerber.CreateDrillandMapFilesSet( tempDir.PathStr(), true, false, false, nullptr ) );

    wxFileName gerberFile( tempDir.PathStr(), wxT( "pad_backdrill_board_Backdrills_Drill_4_4-drl.gbr" ) );
    BOOST_REQUIRE( gerberFile.FileExists() );

    wxFFile  gerberStream( gerberFile.GetFullPath(), wxT( "rb" ) );
    wxString gerberContents;
    BOOST_REQUIRE( gerberStream.ReadAll( &gerberContents ) );
    BOOST_CHECK( gerberContents.Contains( wxT( "C,2.000000" ) ) );
    BOOST_CHECK( gerberContents.Contains( wxT( "C,1.200000" ) ) );
    gerberStream.Close();
}


// A pad keeps its backdrill layers when its footprint is placed on a shallower board, and an
// endpoint outside the stackup must not reach the drill files as a layer the board lacks.
BOOST_AUTO_TEST_CASE( OffStackPadBackdrillIsSkipped )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_cam_offstack" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "offstack_board.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 2 );
    board.SetFileName( boardFile.GetFullPath() );

    FOOTPRINT* footprint = new FOOTPRINT( &board );
    footprint->SetPosition( VECTOR2I( 0, 0 ) );
    board.Add( footprint );

    auto addBackdrilledPad = [&]( const VECTOR2I& aPos, PCB_LAYER_ID aEndLayer )
    {
        PAD* pad = new PAD( footprint );
        pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
        pad->SetAttribute( PAD_ATTRIB::PTH );
        pad->SetLayerSet( PAD::PTHMask() );
        pad->SetPosition( aPos );
        pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
        pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 2.0 ), pcbIUScale.mmToIU( 2.0 ) ) );
        pad->SetDrillSize( VECTOR2I( pcbIUScale.mmToIU( 1.475 ), pcbIUScale.mmToIU( 1.475 ) ) );
        pad->SetTertiaryDrillSize( VECTOR2I( pcbIUScale.mmToIU( 2.0 ), pcbIUScale.mmToIU( 2.0 ) ) );
        pad->SetTertiaryDrillStartLayer( B_Cu );
        pad->SetTertiaryDrillEndLayer( aEndLayer );
        footprint->Add( pad );
    };

    // Only the on-stack pad may be drilled, and it also keeps the case from passing green
    // if pad backdrills ever go missing again
    addBackdrilledPad( VECTOR2I( 0, 0 ), In2_Cu );
    addBackdrilledPad( VECTOR2I( pcbIUScale.mmToIU( 5.0 ), 0 ), B_Cu );

    EXCELLON_WRITER excellon( &board );
    excellon.SetOptions( false, false, VECTOR2I( 0, 0 ), false );
    excellon.SetFormat( true );
    BOOST_REQUIRE( excellon.CreateDrillandMapFilesSet( tempDir.PathStr(), true, false, nullptr ) );

    wxFileName onStackFile( tempDir.PathStr(), wxT( "offstack_board_Backdrills_Drill_2_2.drl" ) );
    BOOST_CHECK_MESSAGE( onStackFile.FileExists(), "A backdrill inside the stackup should still be drilled" );

    wxFileName offStackFile( tempDir.PathStr(), wxT( "offstack_board_Backdrills_Drill_2_3.drl" ) );
    BOOST_CHECK_MESSAGE( !offStackFile.FileExists(), "A backdrill to a layer outside the stackup should be skipped" );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23451
// GERBER_WRITER::SetFormat() precision was not passed to the plotter; output always used 4.6.
BOOST_AUTO_TEST_CASE( GerberDrillPrecision )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_gerber_drill_precision" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "precision_board.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 2 );
    board.SetFileName( boardFile.GetFullPath() );

    PCB_VIA* via = new PCB_VIA( &board );
    via->SetPadstackMode( PADSTACK::MODE::NORMAL );
    via->SetPosition( VECTOR2I( 0, 0 ) );
    via->SetLayerPair( F_Cu, B_Cu );
    via->SetDrill( pcbIUScale.mmToIU( 0.30 ) );
    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.60 ) );
    board.Add( via );

    // Verify precision 5 produces "Fmt 4.5" in the file header
    GERBER_WRITER gerber5( &board );
    gerber5.SetOptions( VECTOR2I( 0, 0 ) );
    gerber5.SetFormat( 5 );
    BOOST_REQUIRE( gerber5.CreateDrillandMapFilesSet( tempDir.PathStr(), true, false, false, nullptr ) );

    wxFileName gerberFile5( tempDir.PathStr(), wxT( "precision_board-PTH-drl.gbr" ) );
    BOOST_REQUIRE( gerberFile5.FileExists() );

    wxFFile gerberStream5( gerberFile5.GetFullPath(), wxT( "rb" ) );
    wxString gerberContents5;
    BOOST_REQUIRE( gerberStream5.ReadAll( &gerberContents5 ) );
    BOOST_CHECK_MESSAGE( gerberContents5.Contains( wxT( "Fmt 4.5" ) ),
                         "Expected 'Fmt 4.5' in gerber header with precision=5" );
    BOOST_CHECK( !gerberContents5.Contains( wxT( "Fmt 4.6" ) ) );
    gerberStream5.Close();

    // Verify precision 6 produces "Fmt 4.6" in the file header
    GERBER_WRITER gerber6( &board );
    gerber6.SetOptions( VECTOR2I( 0, 0 ) );
    gerber6.SetFormat( 6 );
    BOOST_REQUIRE( gerber6.CreateDrillandMapFilesSet( tempDir.PathStr(), true, false, false, nullptr ) );

    wxFFile gerberStream6( gerberFile5.GetFullPath(), wxT( "rb" ) );
    wxString gerberContents6;
    BOOST_REQUIRE( gerberStream6.ReadAll( &gerberContents6 ) );
    BOOST_CHECK_MESSAGE( gerberContents6.Contains( wxT( "Fmt 4.6" ) ),
                         "Expected 'Fmt 4.6' in gerber header with precision=6" );
    BOOST_CHECK( !gerberContents6.Contains( wxT( "Fmt 4.5" ) ) );
    gerberStream6.Close();
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23452
// Drill files for vias spanning inner-to-back or back-to-inner layers produced
// reversed layer order in the generated file name (e.g. "back-in2" instead of "in2-back").
BOOST_AUTO_TEST_CASE( DrillFileLayerOrderInFilename )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_drill_layer_order" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "layer_order_board.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 4 );
    board.SetFileName( boardFile.GetFullPath() );

    // Via spanning In2 (bottom inner) to B_Cu: file must be named "in2-back", not "back-in2".
    PCB_VIA* via = new PCB_VIA( &board );
    via->SetPadstackMode( PADSTACK::MODE::NORMAL );
    via->SetPosition( VECTOR2I( 0, 0 ) );
    via->SetViaType( VIATYPE::BURIED );
    via->SetLayerPair( In2_Cu, B_Cu );
    via->SetDrill( pcbIUScale.mmToIU( 0.30 ) );
    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.60 ) );
    board.Add( via );

    EXCELLON_WRITER excellon( &board );
    excellon.SetOptions( false, false, VECTOR2I( 0, 0 ), false );
    excellon.SetFormat( true );
    BOOST_REQUIRE( excellon.CreateDrillandMapFilesSet( tempDir.PathStr(), true, false, nullptr ) );

    // Correct order: top inner layer first, then back layer.
    wxFileName correctFile( tempDir.PathStr(), wxT( "layer_order_board-in2-back.drl" ) );
    wxFileName reversedFile( tempDir.PathStr(), wxT( "layer_order_board-back-in2.drl" ) );
    BOOST_CHECK_MESSAGE( correctFile.FileExists(), "Expected drill file 'in2-back' not found" );
    BOOST_CHECK_MESSAGE( !reversedFile.FileExists(), "Incorrectly named drill file 'back-in2' found" );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23005
// GenDrillReportFile crashed when aReporter was null (the default)
BOOST_AUTO_TEST_CASE( DrillReportNullReporter )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_drill_report_null" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "test_board.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 2 );
    board.SetFileName( boardFile.GetFullPath() );

    wxFileName reportFile( tempDir.PathStr(), wxT( "test_board-drl.rpt" ) );

    // Valid path with null reporter should succeed without crashing
    EXCELLON_WRITER excellon( &board );
    BOOST_CHECK( excellon.GenDrillReportFile( reportFile.GetFullPath() ) );
    BOOST_CHECK( reportFile.FileExists() );

    GERBER_WRITER gerber( &board );
    BOOST_CHECK( gerber.GenDrillReportFile( reportFile.GetFullPath() ) );

    // Invalid path with null reporter should return false without crashing
    EXCELLON_WRITER excellon2( &board );
    BOOST_CHECK( !excellon2.GenDrillReportFile( wxT( "/nonexistent/path/report.rpt" ) ) );

    GERBER_WRITER gerber2( &board );
    BOOST_CHECK( !gerber2.GenDrillReportFile( wxT( "/nonexistent/path/report.rpt" ) ) );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23289
// GenDrillReportFile crashed with SIGSEGV when the board had drills because
// printToolSummary() passed integer literal 0 instead of the FILE* to fmt::print()
BOOST_AUTO_TEST_CASE( DrillReportWithTools )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_drill_report_tools" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "test_board_with_drills.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 2 );
    board.SetFileName( boardFile.GetFullPath() );

    PCB_VIA* via = new PCB_VIA( &board );
    via->SetPadstackMode( PADSTACK::MODE::NORMAL );
    via->SetPosition( VECTOR2I( 0, 0 ) );
    via->SetLayerPair( F_Cu, B_Cu );
    via->SetDrill( pcbIUScale.mmToIU( 0.30 ) );
    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.60 ) );
    board.Add( via );

    wxFileName reportFile( tempDir.PathStr(), wxT( "test_board_with_drills-drl.rpt" ) );

    EXCELLON_WRITER excellon( &board );
    excellon.SetOptions( false, false, VECTOR2I( 0, 0 ), false );
    excellon.SetFormat( true );
    BOOST_CHECK_NO_THROW( excellon.GenDrillReportFile( reportFile.GetFullPath() ) );
    BOOST_CHECK( reportFile.FileExists() );

    wxFFile reportStream( reportFile.GetFullPath(), wxT( "rb" ) );
    wxString reportContents;
    BOOST_REQUIRE( reportStream.ReadAll( &reportContents ) );
    BOOST_CHECK( reportContents.Contains( wxT( "T1" ) ) );
    BOOST_CHECK( reportContents.Contains( wxT( "0.300mm" ) ) );
    reportStream.Close();
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24014
// A non-filled PCB_SHAPE rectangle on F.SilkS was emitted as a donut_rc symbol with a
// corner radius smaller than half the line width.  Many ODB++ viewers reject the
// resulting degenerate symbol, so the outline appeared to be missing.  The exporter now
// emits the four outline edges as line features, matching how a rectangle built from
// individual line segments is exported.
BOOST_AUTO_TEST_CASE( OdbPpUnfilledRectangleOnSilk )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_odb_unfilled_rect_silk" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "silk_rect_board.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 2 );
    board.SetFileName( boardFile.GetFullPath() );

    // Non-filled rectangle on F.SilkS
    PCB_SHAPE* rect = new PCB_SHAPE( &board, SHAPE_T::RECTANGLE );
    rect->SetStart( VECTOR2I( pcbIUScale.mmToIU( 10.0 ), pcbIUScale.mmToIU( 10.0 ) ) );
    rect->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 30.0 ), pcbIUScale.mmToIU( 20.0 ) ) );
    rect->SetLayer( F_SilkS );
    rect->SetFilled( false );
    rect->SetWidth( pcbIUScale.mmToIU( 0.15 ) );
    board.Add( rect );

    wxFileName odbRoot( tempDir.PathStr(), wxEmptyString );
    odbRoot.AppendDir( wxT( "odb_out" ) );
    BOOST_REQUIRE( odbRoot.Mkdir( wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) );

    PCB_IO_ODBPP                odbExporter;
    std::map<std::string, UTF8> props;
    props["units"] = "mm";
    props["sigfig"] = "4";
    BOOST_REQUIRE_NO_THROW( odbExporter.SaveBoard( odbRoot.GetFullPath(), board, &props ) );

    wxFileName silkFeatures( odbRoot.GetFullPath(), wxT( "features" ) );
    silkFeatures.AppendDir( wxT( "steps" ) );
    silkFeatures.AppendDir( wxT( "pcb" ) );
    silkFeatures.AppendDir( wxT( "layers" ) );
    silkFeatures.AppendDir( wxT( "f.silkscreen" ) );
    BOOST_REQUIRE( silkFeatures.FileExists() );

    wxFFile silkStream( silkFeatures.GetFullPath(), wxT( "rb" ) );
    wxString silkContents;
    BOOST_REQUIRE( silkStream.ReadAll( &silkContents ) );
    silkStream.Close();

    // Four ODB++ line ("L ...") features describe the rectangle outline.
    int lineCount = 0;
    wxStringTokenizer lines( silkContents, wxT( "\n" ) );

    while( lines.HasMoreTokens() )
    {
        if( lines.GetNextToken().StartsWith( wxT( "L " ) ) )
            lineCount++;
    }

    BOOST_CHECK_EQUAL( lineCount, 4 );

    // The degenerate donut_rc symbol should not appear anymore.
    BOOST_CHECK( !silkContents.Contains( wxT( "donut_rc" ) ) );
}


BOOST_AUTO_TEST_CASE( OdbPpDegenerateTrackArc )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_odb_degenerate_track_arc" ) );

    BOARD board;
    board.SetCopperLayerCount( 2 );

    NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxT( "TestNet" ), 1 );
    board.Add( net );

    PCB_ARC* arc = new PCB_ARC( &board );
    arc->SetStart( VECTOR2I( 110737101, 51206997 ) );
    arc->SetMid( VECTOR2I( 110737003, 51206898 ) );
    arc->SetEnd( VECTOR2I( 110736905, 51206799 ) );
    arc->SetWidth( pcbIUScale.mmToIU( 0.11684 ) );
    arc->SetLayer( F_Cu );
    arc->SetNet( net );

    board.Add( arc );

    wxFileName odbRoot( tempDir.PathStr(), wxEmptyString );
    odbRoot.AppendDir( wxT( "odb_out" ) );
    BOOST_REQUIRE( odbRoot.Mkdir( wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) );

    PCB_IO_ODBPP                odbExporter;
    std::map<std::string, UTF8> props;
    props["units"] = "mm";
    props["sigfig"] = "4";
    BOOST_REQUIRE_NO_THROW( odbExporter.SaveBoard( odbRoot.GetFullPath(), board, &props ) );

    wxFileName copperFeatures( odbRoot.GetFullPath(), wxT( "features" ) );
    copperFeatures.AppendDir( wxT( "steps" ) );
    copperFeatures.AppendDir( wxT( "pcb" ) );
    copperFeatures.AppendDir( wxT( "layers" ) );
    copperFeatures.AppendDir( wxT( "f.cu" ) );
    BOOST_REQUIRE( copperFeatures.FileExists() );

    wxFFile  copperStream( copperFeatures.GetFullPath(), wxT( "rb" ) );
    wxString copperContents;
    BOOST_REQUIRE( copperStream.ReadAll( &copperContents ) );
    copperStream.Close();

    int               lineCount = 0;
    int               arcCount = 0;
    wxStringTokenizer lines( copperContents, wxT( "\n" ) );

    while( lines.HasMoreTokens() )
    {
        wxString line = lines.GetNextToken();

        if( line.StartsWith( wxT( "L " ) ) )
            lineCount++;
        else if( line.StartsWith( wxT( "A " ) ) )
            arcCount++;
    }

    BOOST_CHECK_EQUAL( lineCount, 1 );
    BOOST_CHECK_EQUAL( arcCount, 0 );
}


// Export aBoard to a fresh ODB++ tree below aParentDir and return the root of that tree.  Symbol
// dimensions come out in micrometres because the file units are millimetres.
static wxFileName ExportOdbTree( BOARD* aBoard, const std::filesystem::path& aParentDir )
{
    wxFileName odbRoot( FromFsPath( aParentDir ), wxEmptyString );
    odbRoot.AppendDir( wxT( "odb_out" ) );
    BOOST_REQUIRE( odbRoot.Mkdir( wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) );

    PCB_IO_ODBPP                odbExporter;
    std::map<std::string, UTF8> props;
    props["units"] = "mm";
    props["sigfig"] = "4";
    BOOST_REQUIRE_NO_THROW( odbExporter.SaveBoard( odbRoot.GetFullPath(), *aBoard, &props ) );

    return odbRoot;
}


static wxString ReadOdbLayerFeatures( const wxFileName& aOdbRoot, const wxString& aLayerDir )
{
    wxFileName features( aOdbRoot.GetFullPath(), wxT( "features" ) );
    features.AppendDir( wxT( "steps" ) );
    features.AppendDir( wxT( "pcb" ) );
    features.AppendDir( wxT( "layers" ) );
    features.AppendDir( aLayerDir );
    BOOST_REQUIRE( features.FileExists() );

    wxFFile  stream( features.GetFullPath(), wxT( "rb" ) );
    wxString contents;
    BOOST_REQUIRE( stream.ReadAll( &contents ) );
    stream.Close();

    return contents;
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25089
// The inner diameter of the donut_r symbol standing in for an unfilled circle subtracted only
// half the line width from the diameter, so the exported annulus was a quarter width too thin
// and sat off-centre from the circle it came from.  The board is the reporter's own project.
BOOST_AUTO_TEST_CASE( OdbPpUnfilledCircleAnnulus )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, wxT( "issue25089/odb_circles" ), board );
    BOOST_REQUIRE( board );

    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_odb_unfilled_circle_annulus" ) );
    wxFileName               odbRoot = ExportOdbTree( board.get(), tempDir.Path() );

    // Each copper circle is 2 mm across with a 0.1 mm stroke, so the ring spans radius
    // 0.95 mm to 1.05 mm
    wxString contents = ReadOdbLayerFeatures( odbRoot, wxT( "f.cu" ) );
    BOOST_CHECK_MESSAGE( contents.Contains( wxT( "donut_r2100.0x1900.0" ) ),
                         "Wrong copper annulus, features file holds:\n" + contents );
}


// Companion to OdbPpUnfilledCircleAnnulus covering the two circles that have no donut_r spelling,
// derived from the same project.  On F.Cu the stroke is as wide as the circle and closes the hole;
// on B.Cu the radius sits at the EDA_SHAPE clamp of INT_MAX / 2, where the doubled diameter used to
// overflow a signed int and emit a negative dimension.
BOOST_AUTO_TEST_CASE( OdbPpUnfilledCircleWithoutHole )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, wxT( "issue25089/odb_circle_edge_cases" ), board );
    BOOST_REQUIRE( board );

    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_odb_unfilled_circle_no_hole" ) );
    wxFileName               odbRoot = ExportOdbTree( board.get(), tempDir.Path() );

    wxString frontContents = ReadOdbLayerFeatures( odbRoot, wxT( "f.cu" ) );

    BOOST_CHECK_MESSAGE( frontContents.Contains( wxT( "r400.0" ) )
                                 && !frontContents.Contains( wxT( "donut" ) ),
                         "Circle with a hole-closing stroke should export as a solid pad, "
                         "features file holds:\n"
                                 + frontContents );

    // Feature records carry signed Y coordinates, so only the symbol definitions can be checked
    wxString          backContents = ReadOdbLayerFeatures( odbRoot, wxT( "b.cu" ) );
    wxStringTokenizer backLines( backContents, wxT( "\n" ) );

    while( backLines.HasMoreTokens() )
    {
        wxString line = backLines.GetNextToken();

        if( line.StartsWith( wxT( "$" ) ) )
        {
            BOOST_CHECK_MESSAGE( !line.Contains( wxT( "-" ) ),
                                 "Oversized circle overflowed to a negative symbol dimension: "
                                         + line );
        }
    }
}


namespace
{
PAD* AddSlotPad( FOOTPRINT* aFootprint, const VECTOR2I& aPos, PAD_ATTRIB aAttribute )
{
    PAD* pad = new PAD( aFootprint );
    pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
    pad->SetAttribute( aAttribute );
    pad->SetLayerSet( aAttribute == PAD_ATTRIB::NPTH ? PAD::UnplatedHoleMask()
                                                     : PAD::PTHMask() );
    pad->SetPosition( aPos );
    pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::OVAL );
    pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 2.0 ), pcbIUScale.mmToIU( 1.0 ) ) );
    pad->SetDrillShape( PAD_DRILL_SHAPE::OBLONG );
    pad->SetDrillSize( VECTOR2I( pcbIUScale.mmToIU( 1.7 ), pcbIUScale.mmToIU( 0.6 ) ) );
    aFootprint->Add( pad );

    return pad;
}
} // anonymous namespace


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24677
// Plated through-hole pads with a slotted (oval) drill were dropped entirely from the
// ODB++ drill output.  Round holes and non-plated slots exported fine, but plated slots
// were never written to the plated drill layer.  The exporter now emits PTH slots on the
// plated drill layer just like NPTH slots on the non-plated layer.
BOOST_AUTO_TEST_CASE( OdbPpPlatedSlotDrill )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_odb_plated_slot_drill" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "plated_slot_board.kicad_pcb" ) );

    BOARD board;
    board.SetCopperLayerCount( 2 );
    board.SetFileName( boardFile.GetFullPath() );

    FOOTPRINT* fp = new FOOTPRINT( &board );
    fp->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 50.0 ), pcbIUScale.mmToIU( 50.0 ) ) );
    board.Add( fp );

    // A plated slot and a non-plated slot in the same design.
    AddSlotPad( fp, VECTOR2I( pcbIUScale.mmToIU( 50.0 ), pcbIUScale.mmToIU( 50.0 ) ),
                PAD_ATTRIB::PTH );
    AddSlotPad( fp, VECTOR2I( pcbIUScale.mmToIU( 60.0 ), pcbIUScale.mmToIU( 50.0 ) ),
                PAD_ATTRIB::NPTH );

    wxFileName odbRoot( tempDir.PathStr(), wxEmptyString );
    odbRoot.AppendDir( wxT( "odb_out" ) );
    BOOST_REQUIRE( odbRoot.Mkdir( wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) );

    PCB_IO_ODBPP                odbExporter;
    std::map<std::string, UTF8> props;
    props["units"] = "mm";
    props["sigfig"] = "4";
    BOOST_REQUIRE_NO_THROW( odbExporter.SaveBoard( odbRoot.GetFullPath(), board, &props ) );

    auto layerDir = [&]( const wxString& aLayer )
    {
        wxFileName dir( odbRoot.GetFullPath(), wxEmptyString );
        dir.AppendDir( wxT( "steps" ) );
        dir.AppendDir( wxT( "pcb" ) );
        dir.AppendDir( wxT( "layers" ) );
        dir.AppendDir( aLayer );

        return dir;
    };

    auto readFile = []( const wxFileName& aFile )
    {
        wxFFile  stream( aFile.GetFullPath(), wxT( "rb" ) );
        wxString contents;
        BOOST_REQUIRE( stream.ReadAll( &contents ) );
        stream.Close();

        return contents;
    };

    // ODB++ array members (e.g. drill tools) are indented, so trim before matching.
    auto countLinesStartingWith = []( const wxString& aContents, const wxString& aPrefix )
    {
        int               count = 0;
        wxStringTokenizer lines( aContents, wxT( "\n" ) );

        while( lines.HasMoreTokens() )
        {
            wxString line = lines.GetNextToken();
            line.Trim( false );

            if( line.StartsWith( aPrefix ) )
                count++;
        }

        return count;
    };

    auto containsOvalSymbol = []( const wxString& aContents )
    {
        wxStringTokenizer lines( aContents, wxT( "\n" ) );

        while( lines.HasMoreTokens() )
        {
            wxString line = lines.GetNextToken();

            // Symbol definition lines look like "$0 oval<w>x<h>".
            if( line.StartsWith( wxT( "$" ) ) && line.Contains( wxT( "oval" ) ) )
                return true;
        }

        return false;
    };

    // The plated slot must appear on the plated drill layer as exactly one line feature (drill
    // layers hold only lines and circular pads), and must NOT leak onto this layer as a
    // non-plated hole.
    wxFileName platedDir = layerDir( wxT( "drill_plated_f.cu-b.cu" ) );
    BOOST_REQUIRE_MESSAGE( platedDir.DirExists(), "Plated drill layer should exist" );

    wxFileName platedFeatures( platedDir.GetFullPath(), wxT( "features" ) );
    BOOST_REQUIRE( platedFeatures.FileExists() );
    wxString platedContents = readFile( platedFeatures );

    BOOST_CHECK_EQUAL( countLinesStartingWith( platedContents, wxT( "L " ) ), 1 );
    BOOST_CHECK_MESSAGE( !containsOvalSymbol( platedContents ),
                         "Plated slot should be a line, not an oval pad" );

    wxFileName platedTools( platedDir.GetFullPath(), wxT( "tools" ) );
    BOOST_REQUIRE( platedTools.FileExists() );
    wxString platedToolsContents = readFile( platedTools );
    BOOST_CHECK_EQUAL( countLinesStartingWith( platedToolsContents, wxT( "TYPE=PLATED" ) ), 1 );
    BOOST_CHECK_EQUAL( countLinesStartingWith( platedToolsContents, wxT( "TYPE=NON_PLATED" ) ), 0 );

    // The non-plated slot must still appear on the non-plated drill layer (unchanged), and
    // the plated slot must NOT leak onto it.
    wxFileName nonPlatedDir = layerDir( wxT( "drill_non-plated_f.cu-b.cu" ) );
    BOOST_REQUIRE_MESSAGE( nonPlatedDir.DirExists(), "Non-plated drill layer should exist" );

    wxFileName nonPlatedFeatures( nonPlatedDir.GetFullPath(), wxT( "features" ) );
    BOOST_REQUIRE( nonPlatedFeatures.FileExists() );
    wxString nonPlatedContents = readFile( nonPlatedFeatures );

    BOOST_CHECK_EQUAL( countLinesStartingWith( nonPlatedContents, wxT( "L " ) ), 1 );
    BOOST_CHECK_MESSAGE( !containsOvalSymbol( nonPlatedContents ),
                         "Non-plated slot should be a line, not an oval pad" );

    wxFileName nonPlatedTools( nonPlatedDir.GetFullPath(), wxT( "tools" ) );
    BOOST_REQUIRE( nonPlatedTools.FileExists() );
    wxString nonPlatedToolsContents = readFile( nonPlatedTools );
    BOOST_CHECK_EQUAL( countLinesStartingWith( nonPlatedToolsContents, wxT( "TYPE=NON_PLATED" ) ),
                       1 );
    BOOST_CHECK_EQUAL( countLinesStartingWith( nonPlatedToolsContents, wxT( "TYPE=PLATED" ) ), 0 );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25021
// Backdrill holes are recorded as non-plated, so the report's backdrill sections asked
// printToolSummary() for plated tools only and always claimed zero holes, even though
// the matching Excellon files carried them.
BOOST_AUTO_TEST_CASE( DrillReportBackdrillHoleCount )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, wxT( "issue25021/backdrill" ), board );
    BOOST_REQUIRE( board );

    KI_TEST::SCOPED_TEMP_DIR tempDir( wxT( "kicad_backdrill_drill_report_hole_count" ) );
    wxFileName               boardFile( tempDir.PathStr(), wxT( "backdrill.kicad_pcb" ) );

    // Keep the derived drill file names out of the source tree
    board->SetFileName( boardFile.GetFullPath() );

    wxFileName reportFile( tempDir.PathStr(), wxT( "backdrill-drl.rpt" ) );

    EXCELLON_WRITER excellon( board.get() );
    excellon.SetOptions( false, false, VECTOR2I( 0, 0 ), false );
    excellon.SetFormat( true );
    BOOST_REQUIRE( excellon.GenDrillReportFile( reportFile.GetFullPath() ) );

    wxFFile  reportStream( reportFile.GetFullPath(), wxT( "rb" ) );
    wxString reportContents;
    BOOST_REQUIRE( reportStream.ReadAll( &reportContents ) );
    reportStream.Close();

    struct BACKDRILL_SECTION
    {
        long holes = -1;
        int  toolLines = 0;
    };

    std::map<wxString, BACKDRILL_SECTION> sections;
    wxString                              currentFile;
    wxStringTokenizer                     lines( reportContents, wxT( "\n" ) );

    while( lines.HasMoreTokens() )
    {
        wxString line = lines.GetNextToken();
        line.Trim( true ).Trim( false );

        if( line.StartsWith( wxT( "Drill file '" ) ) )
            currentFile = line.AfterFirst( '\'' ).BeforeFirst( '\'' );

        if( line.StartsWith( wxT( "T" ) ) && line.Contains( wxT( "0.330mm" ) ) )
            sections[currentFile].toolLines++;

        wxString count;

        if( line.StartsWith( wxT( "Total backdrilled holes count " ), &count ) )
        {
            long value = -1;
            BOOST_REQUIRE( count.ToLong( &value ) );
            sections[currentFile].holes = value;
        }
    }

    // The board backdrills two vias from F.Cu down to In3.Cu, and one via each from
    // B.Cu up to In3.Cu and to In6.Cu
    const std::map<wxString, long> expected = {
        { wxT( "backdrill_Backdrills_Drill_1_4.drl" ), 2 },
        { wxT( "backdrill_Backdrills_Drill_10_4.drl" ), 1 },
        { wxT( "backdrill_Backdrills_Drill_10_7.drl" ), 1 }
    };

    // No backdrill section beyond the three expected ones
    BOOST_CHECK_EQUAL( sections.size(), expected.size() );

    for( const auto& [file, holes] : expected )
    {
        auto section = sections.find( file );

        if( section == sections.end() )
        {
            BOOST_ERROR( "No backdrill section for " << file );
            continue;
        }

        BOOST_CHECK_EQUAL( section->second.holes, holes );

        // The section must also list the 0.33mm backdrill tool it counted
        BOOST_CHECK_EQUAL( section->second.toolLines, 1 );
    }

    // Plated through holes and the unplated summary must be unaffected
    BOOST_CHECK( reportContents.Contains( wxT( "Total plated holes count 4" ) ) );
    BOOST_CHECK( reportContents.Contains( wxT( "Total unplated holes count 0" ) ) );
}
