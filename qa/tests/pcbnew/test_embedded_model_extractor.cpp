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

#include <boost/test/unit_test.hpp>

#include <pcbnew_utils/board_file_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <qa_utils/file_utils.h>

#include <board.h>
#include <board_commit.h>
#include <embedded_files_undo_item.h>
#include <embedded_model_extractor.h>
#include <filename_resolver.h>
#include <footprint.h>
#include <gestfich.h>
#include <pcb_field.h>
#include <tool/tool_manager.h>

#include <wx/filename.h>

#include <filesystem>


namespace
{

const wxString PREFIX = wxS( "kicad-embed://" );


std::string dataDir()
{
    return KI_TEST::GetPcbnewTestDataDir() + "extract_embedded_models/";
}


struct EXTRACT_FIXTURE
{
    // U1 and Y2 of demos/royalblue54L_feather, whose models the board embeds
    EXTRACT_FIXTURE() :
            m_board( KI_TEST::ReadBoardFromFile( dataDir() + "extract_embedded_models.kicad_pcb" ) ),
            m_tool( new KI_TEST::DUMMY_TOOL() ),
            m_dir( "kicad_qa_extract_embedded_models" )
    {
        BOOST_REQUIRE( m_board );

        m_mgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );
        m_mgr.RegisterTool( m_tool );

        for( FOOTPRINT* fp : m_board->Footprints() )
        {
            m_hash[fp->GetReference()] = resolvedHash( *m_board, *fp );
            m_link[fp->GetReference()] = fp->Models().front().m_Filename;
            BOOST_REQUIRE( !m_hash[fp->GetReference()].empty() );
        }

        BOOST_REQUIRE_EQUAL( m_hash.size(), 2u );
    }

    static wxString name( const wxString& aLink ) { return aLink.Mid( PREFIX.length() ); }

    static wxString keepPath( const wxString& aPath ) { return aPath; }

    wxString dir() const { return m_dir.PathStr(); }

    FOOTPRINT* footprint( const wxString& aRef ) const
    {
        for( FOOTPRINT* fp : m_board->Footprints() )
        {
            if( fp->GetReference() == aRef )
                return fp;
        }

        BOOST_FAIL( "no footprint " << aRef );
        return nullptr;
    }

    static std::string fileHash( const wxString& aPath )
    {
        std::string hash;
        EMBEDDED_FILES::ComputeFileHash( wxFileName( aPath ), hash );
        return hash;
    }

    // What the 3D viewer shows
    static std::string resolvedHash( const BOARD& aBoard, const FOOTPRINT& aFootprint )
    {
        FILENAME_RESOLVER resolver;
        wxString          path = resolver.ResolvePath( aFootprint.Models().front().m_Filename, wxEmptyString,
                                                       { aFootprint.GetEmbeddedFiles(), aBoard.GetEmbeddedFiles() } );

        return path.IsEmpty() ? std::string() : fileHash( path );
    }

    std::unique_ptr<BOARD> saveAndReload( const std::string& aName )
    {
        std::filesystem::path path = m_dir.Path() / aName;
        KI_TEST::DumpBoardToFile( *m_board, path );
        return KI_TEST::ReadBoardFromFile( path );
    }

    std::unique_ptr<BOARD>          m_board;
    TOOL_MANAGER                    m_mgr;
    KI_TEST::DUMMY_TOOL*            m_tool;
    KI_TEST::SCOPED_TEMP_DIR        m_dir;
    std::map<wxString, std::string> m_hash;
    std::map<wxString, wxString>    m_link;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( EmbeddedModelExtractor, EXTRACT_FIXTURE )


// Loading copies each payload into the footprint's store as well, and the saved board must keep neither
BOOST_AUTO_TEST_CASE( SavedBoardDropsExtractedPayloads )
{
    EMBEDDED_MODEL_EXTRACTOR extractor( m_board.get() );
    BOARD_COMMIT             commit( m_tool );

    extractor.Extract( dir(), &EXTRACT_FIXTURE::keepPath, commit );
    commit.Push( wxT( "Extract" ) );

    BOOST_CHECK_EQUAL( extractor.ExtractedCount(), 2 );
    BOOST_CHECK( extractor.FailedNames().empty() );

    std::unique_ptr<BOARD> reloaded = saveAndReload( "extracted.kicad_pcb" );
    BOOST_REQUIRE( reloaded );
    BOOST_CHECK( reloaded->GetEmbeddedFiles()->IsEmpty() );

    for( FOOTPRINT* fp : reloaded->Footprints() )
    {
        BOOST_TEST_CONTEXT( fp->GetReference() )
        {
            BOOST_CHECK( fp->GetEmbeddedFiles()->IsEmpty() );
            BOOST_CHECK_EQUAL( resolvedHash( *reloaded, *fp ), m_hash.at( fp->GetReference() ) );
        }
    }
}


// A board saved after Collect holds its payloads in the board store only, and undoing the extraction and then
// an older edit must still find them although no footprint image carries a copy
BOOST_AUTO_TEST_CASE( UndoRestoresBoardOnlyPayloads )
{
    const wxString                      u1Name = name( m_link.at( wxS( "U1" ) ) );
    const wxString                      y2Name = name( m_link.at( wxS( "Y2" ) ) );
    const EMBEDDED_FILES::EMBEDDED_FILE u1Bytes = *m_board->GetEmbeddedFiles()->GetEmbeddedFile( u1Name );
    const EMBEDDED_FILES::EMBEDDED_FILE y2Bytes = *m_board->GetEmbeddedFiles()->GetEmbeddedFile( y2Name );

    for( FOOTPRINT* fp : m_board->Footprints() )
        fp->GetEmbeddedFiles()->ClearEmbeddedFiles();

    std::map<FOOTPRINT*, std::unique_ptr<BOARD_ITEM>> olderStep;
    std::map<FOOTPRINT*, std::unique_ptr<BOARD_ITEM>> extractedStep;

    for( FOOTPRINT* fp : m_board->Footprints() )
        olderStep[fp].reset( static_cast<BOARD_ITEM*>( BOARD_COMMIT::MakeImage( fp ) ) );

    EMBEDDED_MODEL_EXTRACTOR extractor( m_board.get() );
    BOARD_COMMIT             commit( m_tool );

    extractor.Extract( dir(), &EXTRACT_FIXTURE::keepPath, commit );
    BOOST_REQUIRE_EQUAL( extractor.ExtractedCount(), 2 );
    BOOST_REQUIRE( m_board->GetEmbeddedFiles()->IsEmpty() );

    for( FOOTPRINT* fp : m_board->Footprints() )
        extractedStep[fp].reset( static_cast<BOARD_ITEM*>( BOARD_COMMIT::MakeImage( fp ) ) );

    EMBEDDED_FILES_UNDO_ITEM boardFiles( extractor.RemovedBoardFiles() );

    BOOST_REQUIRE( !commit.Empty() );
    commit.Revert();

    for( FOOTPRINT* fp : m_board->Footprints() )
        BOOST_CHECK_EQUAL( fp->Models().front().m_Filename, m_link.at( fp->GetReference() ) );

    boardFiles.Toggle( m_board.get() );

    for( auto& [fp, image] : olderStep )
        fp->SwapItemData( image.get() );

    std::unique_ptr<BOARD> reloaded = saveAndReload( "undone.kicad_pcb" );
    BOOST_REQUIRE( reloaded );

    for( FOOTPRINT* fp : reloaded->Footprints() )
    {
        BOOST_TEST_CONTEXT( fp->GetReference() )
        {
            BOOST_CHECK_EQUAL( fp->Models().front().m_Filename, m_link.at( fp->GetReference() ) );
            BOOST_CHECK_EQUAL( resolvedHash( *reloaded, *fp ), m_hash.at( fp->GetReference() ) );
        }
    }

    // Redo puts the footprints back on the extracted files before it reaches the board's files
    for( auto& [fp, image] : olderStep )
        fp->SwapItemData( image.get() );

    for( auto& [fp, image] : extractedStep )
        fp->SwapItemData( image.get() );

    // Since the undo, Board Setup put Y2's bytes under U1's name and a Datasheet links Y2's file
    auto later = std::make_shared<EMBEDDED_FILES::EMBEDDED_FILE>( y2Bytes );
    later->name = u1Name;
    m_board->GetEmbeddedFiles()->RemoveFile( u1Name );
    m_board->GetEmbeddedFiles()->AddFile( later );
    footprint( wxS( "Y2" ) )->GetField( FIELD_T::DATASHEET )->SetText( m_link.at( wxS( "Y2" ) ) );

    boardFiles.Toggle( m_board.get() );

    BOOST_CHECK_EQUAL( m_board->GetEmbeddedFiles()->EmbeddedFileMap().size(), 2u );
    BOOST_CHECK( m_board->GetEmbeddedFiles()->GetEmbeddedFile( u1Name ) == later.get() );
    BOOST_CHECK( m_board->GetEmbeddedFiles()->GetEmbeddedFile( y2Name ) );

    // U1's own bytes attached again after redo saw them replaced are the user's, not the undo's
    auto reattached = std::make_shared<EMBEDDED_FILES::EMBEDDED_FILE>( u1Bytes );
    m_board->GetEmbeddedFiles()->RemoveFile( u1Name );
    m_board->GetEmbeddedFiles()->AddFile( reattached );

    // Once nothing links the file a redo kept, the next redo removes it
    boardFiles.Toggle( m_board.get() );
    footprint( wxS( "Y2" ) )->GetField( FIELD_T::DATASHEET )->SetText( wxEmptyString );
    boardFiles.Toggle( m_board.get() );

    BOOST_CHECK( !m_board->GetEmbeddedFiles()->GetEmbeddedFile( y2Name ) );
    BOOST_CHECK( m_board->GetEmbeddedFiles()->GetEmbeddedFile( u1Name ) == reattached.get() );
}


// Other bytes under an extracted name, or a field linking to it, keep the payload embedded
BOOST_AUTO_TEST_CASE( KeepsPayloadsStillInUse )
{
    FOOTPRINT*     u1 = footprint( wxS( "U1" ) );
    FOOTPRINT*     y2 = footprint( wxS( "Y2" ) );
    const wxString u1Name = name( m_link.at( wxS( "U1" ) ) );
    const wxString y2Name = name( m_link.at( wxS( "Y2" ) ) );

    // A library footprint can bring its own file under the board's name, and the board's copy is the one shown
    auto shadowed =
            std::make_shared<EMBEDDED_FILES::EMBEDDED_FILE>( *m_board->GetEmbeddedFiles()->GetEmbeddedFile( y2Name ) );
    shadowed->name = u1Name;
    u1->GetEmbeddedFiles()->RemoveFile( u1Name );
    u1->GetEmbeddedFiles()->AddFile( shadowed );

    // Expanded as the document opener expands it, with no project behind the board
    wxSetEnv( wxS( "KICAD_QA_EMBEDDED_DATASHEET" ), m_link.at( wxS( "Y2" ) ) );
    y2->GetField( FIELD_T::DATASHEET )->SetText( wxS( "${KICAD_QA_EMBEDDED_DATASHEET}" ) );

    EMBEDDED_MODEL_EXTRACTOR extractor( m_board.get() );
    BOARD_COMMIT             commit( m_tool );

    extractor.Extract( dir(), &EXTRACT_FIXTURE::keepPath, commit );
    wxUnsetEnv( wxS( "KICAD_QA_EMBEDDED_DATASHEET" ) );
    BOOST_REQUIRE_EQUAL( extractor.ExtractedCount(), 2 );

    BOOST_CHECK_EQUAL( fileHash( u1->Models().front().m_Filename ), m_hash.at( wxS( "U1" ) ) );
    BOOST_CHECK( u1->GetEmbeddedFiles()->GetEmbeddedFile( u1Name ) == shadowed.get() );
    BOOST_CHECK( !m_board->GetEmbeddedFiles()->GetEmbeddedFile( u1Name ) );
    BOOST_CHECK( m_board->GetEmbeddedFiles()->GetEmbeddedFile( y2Name ) );
}


// The STEP exporter swaps a VRML model for a STEP file of the same stem beside it, so an unrelated one there
// sends the model to a name of its own
BOOST_AUTO_TEST_CASE( VrmlAvoidsUnrelatedStep )
{
    FOOTPRINT*                  y2 = footprint( wxS( "Y2" ) );
    const wxFileName            wrl( dataDir(), wxS( "subclick_horiz.wrl" ) );
    const std::string           source = dataDir() + "../step_model_colors/TO-252-2.step";
    const std::filesystem::path unrelated = m_dir.Path() / "subclick_horiz.stp";

    // As Collect embeds a model
    BOOST_REQUIRE( m_board->GetEmbeddedFiles()->AddFile( wrl, false ) );
    y2->Models().front().m_Filename = PREFIX + wrl.GetFullName();

    std::filesystem::copy_file( source, unrelated );

    EMBEDDED_MODEL_EXTRACTOR extractor( m_board.get() );
    BOARD_COMMIT             commit( m_tool );

    extractor.Extract( dir(), &EXTRACT_FIXTURE::keepPath, commit );
    BOOST_REQUIRE_EQUAL( extractor.ExtractedCount(), 2 );

    wxFileName written( y2->Models().front().m_Filename );

    BOOST_CHECK( written.GetName().StartsWith( wxS( "subclick_horiz_" ) ) );
    BOOST_CHECK_EQUAL( fileHash( written.GetFullPath() ), fileHash( wrl.GetFullPath() ) );
    BOOST_CHECK_EQUAL( fileHash( FromFsPath( unrelated ) ), fileHash( source ) );
}


// Embedded, the exporter takes .step before .STP, but a case-insensitive folder would hand it .STP first, so the
// model stays embedded
BOOST_AUTO_TEST_CASE( VrmlKeepsSubstituteOrder )
{
    FOOTPRINT*       y2 = footprint( wxS( "Y2" ) );
    EMBEDDED_FILES*  store = m_board->GetEmbeddedFiles();
    const wxFileName wrl( dataDir(), wxS( "subclick_horiz.wrl" ) );

    BOOST_REQUIRE( store->AddFile( wrl, false ) );
    y2->Models().front().m_Filename = PREFIX + wrl.GetFullName();

    // Two distinct real solids, the board's own STEP payloads
    const std::map<wxString, wxString> solids = { { wxS( "U1" ), wxS( "step" ) }, { wxS( "Y2" ), wxS( "STP" ) } };

    for( const auto& [ref, ext] : solids )
    {
        const EMBEDDED_FILES::EMBEDDED_FILE* source = store->GetEmbeddedFile( name( m_link.at( ref ) ) );
        auto                                 solid = std::make_shared<EMBEDDED_FILES::EMBEDDED_FILE>( *source );
        solid->name = wxS( "subclick_horiz." ) + ext;
        store->AddFile( solid );
    }

    EMBEDDED_MODEL_EXTRACTOR extractor( m_board.get() );
    BOARD_COMMIT             commit( m_tool );

    extractor.Extract( dir(), &EXTRACT_FIXTURE::keepPath, commit );

    BOOST_CHECK_EQUAL( extractor.ExtractedCount(), 1 );
    BOOST_CHECK( extractor.FailedNames().count( wrl.GetFullName() ) );
    BOOST_CHECK_EQUAL( y2->Models().front().m_Filename, PREFIX + wrl.GetFullName() );
    BOOST_CHECK( store->GetEmbeddedFile( wxS( "subclick_horiz.STP" ) ) );
}


// A new file must not take over a link the resolver searches for, nor be the STEP file that opening the board
// migrates a missing VRML link to
BOOST_AUTO_TEST_CASE( ExtractionAvoidsOtherLinks )
{
    FOOTPRINT*     u1 = footprint( wxS( "U1" ) );
    FOOTPRINT*     y2 = footprint( wxS( "Y2" ) );
    const wxString u1Name = name( m_link.at( wxS( "U1" ) ) );
    const wxString y2Stem = wxFileName( name( m_link.at( wxS( "Y2" ) ) ) ).GetName();

    FP_3DMODEL relative;
    relative.m_Filename = wxS( "3dmodels/" ) + u1Name;
    u1->Models().push_back( relative );

    FP_3DMODEL legacy;
    legacy.m_Filename = wxS( "Legacy.3dshapes/" ) + y2Stem + wxS( ".wrl" );
    u1->Models().push_back( legacy );

    EMBEDDED_MODEL_EXTRACTOR extractor( m_board.get() );
    BOARD_COMMIT             commit( m_tool );

    extractor.Extract( dir(), &EXTRACT_FIXTURE::keepPath, commit );
    BOOST_REQUIRE_EQUAL( extractor.ExtractedCount(), 2 );

    for( FOOTPRINT* fp : { u1, y2 } )
    {
        BOOST_TEST_CONTEXT( fp->GetReference() )
        {
            const wxFileName written( fp->Models().front().m_Filename );
            const wxString   stem = wxFileName( name( m_link.at( fp->GetReference() ) ) ).GetName();

            BOOST_CHECK( written.GetName().StartsWith( stem + wxS( "_" ) ) );
            BOOST_CHECK_EQUAL( fileHash( written.GetFullPath() ), m_hash.at( fp->GetReference() ) );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
