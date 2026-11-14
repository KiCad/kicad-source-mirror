/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright Quilter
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

/**
 * @brief Pcbnew PLUGIN for Allegro brd format.
 */

#include "pcb_io_allegro.h"

#include <board.h>
#include <footprint.h>
#include <ki_exception.h>
#include <reporter.h>
#include <io/io_utils.h>
#include <kiplatform/io.h>

#include <convert/allegro_parser.h>
#include <allegro_builder.h>

#include <core/profile.h>

#include <wx/filename.h>

#include <stdexcept>


static const wxChar* const traceAllegroPerf = wxT( "KICAD_ALLEGRO_PERF" );


static bool fileMatchesRole( const wxString& aFileName, bool aAsBoard )
{
    using ROLE = ALLEGRO::FILE_HEADER::FILE_ROLE;
    static constexpr size_t           fileRoleOffset = 8;
    std::vector<std::vector<uint8_t>> acceptableRoles;

    if( aAsBoard )
    {
        acceptableRoles.push_back( { ROLE::BOARD, 0x00, 0x00, 0x00 } );  // board role
        acceptableRoles.push_back( { ROLE::MODULE, 0x00, 0x00, 0x00 } ); // module role
    }
    else
    {
        acceptableRoles.push_back( { ROLE::FOOTPRINT, 0x00, 0x00, 0x00 } ); // footprint role
    }

    // Any of the acceptable roles matches the file header, return true.
    for( const auto& candidateRole : acceptableRoles )
    {
        if( IO_UTILS::fileHasBinaryHeader( aFileName, candidateRole, fileRoleOffset ) )
            return true;
    }

    // None of the acceptable roles matched, log and return false.
    wxLogTrace( wxT( "KICAD_ALLEGRO" ), wxString::Format( "File role does not match." ) );

    return false;
}


/**
 * Check that a file looks like an Allegro file.
 *
 * @param aFileName the file to inspect.
 * @param aFileRole when set, the file must also declare this role in its header.
 */
static bool checkFileHeader( const wxString& aFileName, bool aAsBoard )
{
    // Pre-v18 files contain the string "all" at offset 0xF8 (start of version string)
    static const std::vector<uint8_t> allegroVString = { 'a', 'l', 'l' };
    static const size_t               allegroVStringOffset = 0xf8;

    // The role is only in the v16+ header, for those files we can check
    const auto roleMatches16Plus = [&]()
    {
        return fileMatchesRole( aFileName, aAsBoard );
    };

    if( IO_UTILS::fileHasBinaryHeader( aFileName, allegroVString, allegroVStringOffset ) )
        return roleMatches16Plus();

    // Files processed by Cadence dbdoctor replace the version string at 0xF8 with a
    // database version string (e.g. "dbd..."), so the "all" check above fails.
    // Detect these by checking the magic number at offset 0. The upper two bytes
    // of the little-endian magic identify the major Allegro format family:
    //   0x0013 = v16.x, 0x0014 = v17.x, 0x0015 = v18.x, 0x0016 = revision 19
    static const std::vector<uint8_t> v16Magic = { 0x13, 0x00 };
    static const std::vector<uint8_t> v17Magic = { 0x14, 0x00 };
    static const std::vector<uint8_t> v18Magic = { 0x15, 0x00 };
    static const std::vector<uint8_t> v19Magic = { 0x16, 0x00 };
    static const size_t               magicMajorOffset = 2;

    if( IO_UTILS::fileHasBinaryHeader( aFileName, v16Magic, magicMajorOffset ) )
        return roleMatches16Plus();

    if( IO_UTILS::fileHasBinaryHeader( aFileName, v17Magic, magicMajorOffset ) )
        return roleMatches16Plus();

    if( IO_UTILS::fileHasBinaryHeader( aFileName, v18Magic, magicMajorOffset ) )
        return roleMatches16Plus();

    if( IO_UTILS::fileHasBinaryHeader( aFileName, v19Magic, magicMajorOffset ) )
        return roleMatches16Plus();

    // Allegro 14 and 15 keep the family in the top byte of the magic, recognized so the refusal can say why
    for( uint8_t family = 0x0F; family <= 0x12; ++family )
    {
        if( IO_UTILS::fileHasBinaryHeader( aFileName, { 0x00, family }, magicMajorOffset ) )
            return true;
    }

    // dbdoctor also rewrites the version string of pre-16 files, so match their family together with the fixed
    // words after the magic, which tell them from other .brd binaries
    static const std::vector<uint8_t> headerWords = { 3, 0, 0, 0, 1, 0, 0, 0, 3, 0, 0, 0, 9, 0, 0, 0 };

    if( !IO_UTILS::fileHasBinaryHeader( aFileName, headerWords, 4 ) )
        return false;

    for( uint8_t family = 0x0F; family <= 0x12; ++family )
    {
        if( IO_UTILS::fileHasBinaryHeader( aFileName, { family, 0x00 }, magicMajorOffset ) )
            return true;
    }

    return false;
}


static std::map<wxString, PCB_LAYER_ID>
allegroDefaultLayerMappingCallback( const std::vector<INPUT_LAYER_DESC>& aInputLayerDescriptionVector )
{
    std::map<wxString, PCB_LAYER_ID> retval;

    for( const INPUT_LAYER_DESC& layerDesc : aInputLayerDescriptionVector )
        retval.insert( { layerDesc.Name, layerDesc.AutoMapLayer } );

    return retval;
}


/**
 * Parse a whole Allegro file into the intermediate database of blocks and strings.
 *
 * The parsed database owns copies of everything it needs, so the source data can go away
 * once this returns.
 */
static std::unique_ptr<ALLEGRO::BRD_DB> parseAllegroData( const uint8_t* aData, size_t aSize,
                                                          PROGRESS_REPORTER* aProgressReporter )
{
    ALLEGRO::FILE_STREAM allegroStream( aData, aSize );

    ALLEGRO::PARSER parser( allegroStream, aProgressReporter );

    // When parsing a file "for real", encountering an unknown block is fatal, as we then
    // cannot know how long that block is, and thus can't proceed to find any later blocks.
    parser.EndAtUnknownBlock( false );

    return parser.Parse();
}


PCB_IO_ALLEGRO::PCB_IO_ALLEGRO() : PCB_IO( wxS( "Allegro" ) )
{
    LAYER_MAPPABLE_PLUGIN::RegisterCallback( allegroDefaultLayerMappingCallback );
}


bool PCB_IO_ALLEGRO::CanReadBoard( const wxString& aFileName ) const
{
    if( !PCB_IO::CanReadBoard( aFileName ) )
        return false;

    return checkFileHeader( aFileName, true );
}


bool PCB_IO_ALLEGRO::CanReadFootprint( const wxString& aFileName ) const
{
    if( !PCB_IO::CanReadFootprint( aFileName ) )
        return false;

    return checkFileHeader( aFileName, false );
}


bool PCB_IO_ALLEGRO::CanReadLibrary( const wxString& aFileName ) const
{
    if( !PCB_IO::CanReadLibrary( aFileName ) )
        return false;

    return false;
}


void PCB_IO_ALLEGRO::loadBoard( const wxString& aFileName, BOARD& aBoard, bool aIsNewLoad,
                                const std::map<std::string, UTF8>* aProperties, PROJECT* aProject )
{
    m_props = aProperties;
    m_board = &aBoard;

    std::unique_ptr<KIPLATFORM::IO::MAPPED_FILE> mappedFile;

    try
    {
        mappedFile = std::make_unique<KIPLATFORM::IO::MAPPED_FILE>( aFileName );
    }
    catch( const std::runtime_error& e )
    {
        THROW_IO_ERROR( e.what() );
    }

    if( !mappedFile->Data() || mappedFile->Size() == 0 )
        THROW_IO_ERRORF( _( "File is empty: %s" ), aFileName );

    if( !LoadBoardFromData( mappedFile->Data(), mappedFile->Size(), *m_board ) )
        THROW_IO_ERRORF( _( "Failed to load Allegro board from file: %s" ), aFileName );
}


bool PCB_IO_ALLEGRO::LoadBoardFromData( const uint8_t* aData, size_t aSize, BOARD& aBoard )
{
    PROF_TIMER totalTimer;

    wxLogTrace( traceAllegroPerf, wxT( "=== Allegro Import Performance ===" ) );

    // Import phase 1: turn the file into the C++ structs
    PROF_TIMER phaseTimer;
    std::unique_ptr<ALLEGRO::BRD_DB> brdDb = parseAllegroData( aData, aSize, m_progressReporter );
    phaseTimer.Stop();

    wxLogTrace( traceAllegroPerf, wxT( "Phase 1 (binary parse): %.3f ms" ), phaseTimer.msecs() ); //format:allow

    REPORTER& reporter = m_reporter ? *m_reporter : NULL_REPORTER::GetInstance();

    // Import Phase 2: turn the C++ structs into the KiCad BOARD
    ALLEGRO::BOARD_BUILDER builder( *brdDb, aBoard, reporter, m_progressReporter, m_layer_mapping_handler );

    phaseTimer.Start();
    const bool phase2Ok = builder.BuildBoard();
    phaseTimer.Stop();

    wxLogTrace( traceAllegroPerf, wxT( "Phase 2 (board construction): %.3f ms" ), phaseTimer.msecs() ); //format:allow

    if( !phase2Ok )
    {
        wxLogTrace( wxT( "KICAD_ALLEGRO" ), "Phase 2 board construction failed" );
        reporter.Report( _( "Failed to build board from Allegro data" ), RPT_SEVERITY_ERROR );
        return false;
    }

    wxLogTrace( wxT( "KICAD_ALLEGRO" ), "Board construction completed successfully" );
    wxLogTrace( traceAllegroPerf, wxT( "LoadBoard total (Phase 1 + Phase 2): %.3f ms" ), totalTimer.msecs() ); //format:allow

    aBoard.m_LegacyNetclassesLoaded = true;
    aBoard.m_LegacyDesignSettingsLoaded = true;

    return true;
}


std::unique_ptr<FOOTPRINT> PCB_IO_ALLEGRO::ImportFootprint( const wxString& aFootprintPath, wxString& aFootprintNameOut,
                                                            const std::map<std::string, UTF8>* aProperties )
{
    std::unique_ptr<KIPLATFORM::IO::MAPPED_FILE> mappedFile;

    try
    {
        mappedFile = std::make_unique<KIPLATFORM::IO::MAPPED_FILE>( aFootprintPath );
    }
    catch( const std::runtime_error& e )
    {
        THROW_IO_ERROR( e.what() );
    }

    if( !mappedFile->Data() || mappedFile->Size() == 0 )
        THROW_IO_ERRORF( _( "File is empty: %s" ), aFootprintPath );

    PROF_TIMER totalTimer;

    std::unique_ptr<ALLEGRO::BRD_DB> brdDb =
            parseAllegroData( mappedFile->Data(), mappedFile->Size(), m_progressReporter );

    if( brdDb->m_Header->m_FileRole != ALLEGRO::FILE_HEADER::FILE_ROLE::FOOTPRINT )
        THROW_IO_ERRORF( _( "'%s' is not an Allegro footprint drawing." ), aFootprintPath );

    REPORTER& reporter = m_reporter ? *m_reporter : NULL_REPORTER::GetInstance();

    // The footprint is built against a board that supplies the layer stack and acts as a
    // parent while its children are created. It is detached before that board goes away.
    BOARD                      scratchBoard;
    std::unique_ptr<FOOTPRINT> footprint;

    {
        ALLEGRO::BOARD_BUILDER builder( *brdDb, scratchBoard, reporter, m_progressReporter, m_layer_mapping_handler );
        footprint = builder.BuildFootprint();
    }

    if( !footprint )
    {
        wxLogTrace( wxT( "KICAD_ALLEGRO" ), "Footprint construction failed" );
        return nullptr;
    }

    footprint->SetParent( nullptr );

    aFootprintNameOut = wxFileName( aFootprintPath ).GetName();

    wxLogTrace( traceAllegroPerf, wxT( "Footprint import total: %.3f ms" ), totalTimer.msecs() ); //format:allow

    return footprint;
}
