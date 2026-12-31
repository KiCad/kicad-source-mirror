/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * Based on the dsn2kicad reference implementation and on OrCAD file format
 * documentation from the OpenOrCadParser project (MIT licensed).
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



#include <sch_io/orcad/sch_io_orcad.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <wx/string.h>
#include <wx/translation.h>

#include <compoundfilereader.h>
#include <utf.h>

#include <io/altium/altium_binary_parser.h>
#include <io/io_utils.h>
#include <ki_exception.h>
#include <kiid.h>
#include <progress_reporter.h>

#include <lib_symbol.h>
#include <schematic.h>
#include <sch_screen.h>
#include <sch_sheet.h>

#include <sch_io/orcad/orcad_cache.h>
#include <sch_io/orcad/orcad_cis.h>
#include <sch_io/orcad/orcad_converter.h>
#include <sch_io/orcad/orcad_library.h>
#include <sch_io/orcad/orcad_page.h>
#include <sch_io/orcad/orcad_records.h>
#include <sch_io/orcad/orcad_stream.h>

#include "libraries/symbol_library_adapter.h"


std::string OrcadNormalizeCfbName( const std::string& aName )
{
    std::string name = aName;
    std::replace( name.begin(), name.end(), '\x02', '/' );
    std::replace( name.begin(), name.end(), '\x03', ':' );
    return name;
}


namespace
{

std::vector<char> readStream( const ALTIUM_COMPOUND_FILE& aFile, const CFB::COMPOUND_FILE_ENTRY* aEntry )
{
    const CFB::CompoundFileReader& reader = aFile.GetCompoundFileReader();

    // Stream cannot exceed file; corrupt entry claiming more must not drive huge allocation
    uint64_t size = reader.GetStreamSize( aEntry );

    if( size > reader.GetBufferLen() )
        THROW_IO_ERROR( _( "OrCAD stream size exceeds the compound file" ) );

    std::vector<char> data( static_cast<size_t>( size ) );

    if( !data.empty() )
        reader.ReadFile( aEntry, 0, data.data(), data.size() );

    return data;
}


bool isLongFramedPackageStream( const std::vector<char>& aData )
{
    if( aData.size() < 11 )
        return false;

    ORCAD_STREAM stream( aData );
    stream.Skip( 3 );

    uint32_t bodyLength = stream.ReadU32();

    return stream.ReadU32() == 0 && bodyLength <= aData.size() - 11;
}


// Direct children of storage, filtered to streams (aStreams) or sub-storages, in directory order.
std::vector<std::pair<std::string, const CFB::COMPOUND_FILE_ENTRY*>>
enumChildren( const ALTIUM_COMPOUND_FILE& aFile, const CFB::COMPOUND_FILE_ENTRY* aParent, bool aStreams )
{
    std::vector<std::pair<std::string, const CFB::COMPOUND_FILE_ENTRY*>> out;

    const CFB::CompoundFileReader& reader = aFile.GetCompoundFileReader();

    reader.EnumFiles( aParent, 1,
                      [&]( const CFB::COMPOUND_FILE_ENTRY* aEntry, const CFB::utf16string&, int ) -> int
                      {
                          if( reader.IsStream( aEntry ) == aStreams )
                              out.emplace_back( OrcadNormalizeCfbName( UTF16ToUTF8( aEntry->name ) ), aEntry );

                          return 0;
                      } );

    return out;
}


void collectPartOccurrences( const ORCAD_OCC_SCOPE& aScope, std::multimap<uint32_t, uint32_t>& aOccurrences )
{
    for( const auto& [dbId, occurrence] : aScope.partOccurrenceIds )
        aOccurrences.emplace( dbId, occurrence );

    for( const ORCAD_OCC_BLOCK& block : aScope.blocks )
        collectPartOccurrences( block.scope, aOccurrences );
}


void readCisVariants( const ALTIUM_COMPOUND_FILE& aFile, const CFB::COMPOUND_FILE_ENTRY* aRoot,
                      const std::map<std::string, UTF8>* aProperties, ORCAD_DESIGN& aDesign, REPORTER* aReporter )
{
    const CFB::COMPOUND_FILE_ENTRY* cisStorage = aFile.FindStreamSingleLevel( aRoot, "CIS", false );

    if( !cisStorage )
        return;

    const CFB::COMPOUND_FILE_ENTRY* variantStore = aFile.FindStreamSingleLevel( cisStorage, "VariantStore", false );

    if( !variantStore )
        return;

    const CFB::COMPOUND_FILE_ENTRY* bomStorage = aFile.FindStreamSingleLevel( variantStore, "BOM", false );

    if( !bomStorage )
        return;

    const CFB::COMPOUND_FILE_ENTRY* bomData = aFile.FindStreamSingleLevel( bomStorage, "BOMDataStream", true );

    if( !bomData )
        return;

    std::vector<std::string>   names = OrcadCisParseCountedList( readStream( aFile, bomData ), 0xF9 );
    std::optional<std::string> requested;

    if( aProperties )
    {
        auto request = aProperties->find( "orcad_cis_variant" );

        if( request != aProperties->end() )
            requested = request->second;
    }

    std::string selected = OrcadCisSelectVariant( names, requested );

    if( selected.empty() )
        return;

    // Capture shows the active variant name where the title block reads "<Core Design>"
    auto applyVariantName = [&]( std::vector<ORCAD_RAW_PAGE>& aPages )
    {
        constexpr std::string_view placeholder = "<Core Design>";
        constexpr std::string_view variantVar = "${VARIANT}";

        for( ORCAD_RAW_PAGE& page : aPages )
        {
            for( ORCAD_GRAPHIC_INST& titleBlock : page.titleBlocks )
            {
                for( auto& [name, value] : titleBlock.props )
                {
                    size_t offset = 0;

                    while( ( offset = value.find( placeholder, offset ) ) != std::string::npos )
                    {
                        value.replace( offset, placeholder.size(), variantVar );
                        offset += variantVar.size();
                    }
                }
            }
        }
    };

    applyVariantName( aDesign.pages );

    for( auto& [folder, pages] : aDesign.childFolderPages )
        applyVariantName( pages );

    for( auto& [folder, pages] : aDesign.unreferencedFolderPages )
        applyVariantName( pages );

    struct CIS_GROUP
    {
        const CFB::COMPOUND_FILE_ENTRY* membership = nullptr;
        const CFB::COMPOUND_FILE_ENTRY* updates = nullptr;
        std::string                     schematicName;
    };

    // Variant definitions name subgroups "<group>_<sub>"; schematic info names them "<group>-<sub>"
    std::map<std::string, CIS_GROUP> groups;

    if( const CFB::COMPOUND_FILE_ENTRY* groupsStorage =
                aFile.FindStreamSingleLevel( variantStore, "Groups", false ) )
    {
        for( const auto& [groupName, groupEntry] : enumChildren( aFile, groupsStorage, false ) )
        {
            groups[groupName] = { aFile.FindStreamSingleLevel( groupEntry, groupName, true ),
                                  aFile.FindStreamSingleLevel( groupEntry, "UpdateStorageGroupDataStream", true ),
                                  groupName };

            for( const auto& [subgroupName, subgroupEntry] : enumChildren( aFile, groupEntry, false ) )
            {
                groups[groupName + "_" + subgroupName] = {
                    aFile.FindStreamSingleLevel( subgroupEntry, subgroupName, true ),
                    aFile.FindStreamSingleLevel( subgroupEntry, "UpdateStorageSubGroupDataStream", true ),
                    groupName + "-" + subgroupName
                };
            }
        }
    }

    ORCAD_CIS_SCHEMATIC_INFO        schematicInfo;
    const CFB::COMPOUND_FILE_ENTRY* viewsStorage = aFile.FindStreamSingleLevel( aRoot, "Views", false );

    if( viewsStorage )
    {
        for( const auto& [folderName, folderEntry] : enumChildren( aFile, viewsStorage, false ) )
        {
            const CFB::COMPOUND_FILE_ENTRY* cisSchematic =
                    aFile.FindStreamSingleLevel( folderEntry, "CISSchematic", false );

            if( !cisSchematic )
                continue;

            const CFB::COMPOUND_FILE_ENTRY* infoStorage =
                    aFile.FindStreamSingleLevel( cisSchematic, "SchematicInfoStorage", false );

            if( !infoStorage )
                continue;

            for( const auto& [streamName, streamEntry] : enumChildren( aFile, infoStorage, true ) )
            {
                if( streamName == "SchematicInfoStream" )
                    continue;

                ORCAD_CIS_SCHEMATIC_INFO pageInfo = OrcadCisParseSchematicInfo( readStream( aFile, streamEntry ) );

                for( auto& [groupName, occurrences] : pageInfo )
                {
                    auto& target = schematicInfo[groupName];

                    for( auto& [occurrence, properties] : occurrences )
                        target.insert_or_assign( occurrence, std::move( properties ) );
                }
            }
        }
    }

    // Schematic info is keyed by placement; repeated child pages give one placement several occurrences
    std::multimap<uint32_t, uint32_t> partOccurrences;
    collectPartOccurrences( aDesign.occurrenceRoot, partOccurrences );

    std::map<std::string, const CFB::COMPOUND_FILE_ENTRY*> variantEntries;

    for( const auto& [name, entry] : enumChildren( aFile, bomStorage, false ) )
        variantEntries.emplace( name, entry );

    for( const std::string& name : names )
    {
        ORCAD_CIS_VARIANT variant;
        variant.name = name;

        // Capture matches property names without case, so a later spelling replaces an earlier one
        auto overlay = [&]( uint32_t aOccurrence, const ORCAD_CIS_PROPERTIES& aOverlay )
        {
            ORCAD_CIS_PROPERTIES& target = variant.props[aOccurrence];

            for( const auto& [property, value] : aOverlay )
            {
                auto existing = std::find_if( target.begin(), target.end(),
                                              [&]( const auto& aExisting )
                                              {
                                                  return OrcadIEquals( aExisting.first, property );
                                              } );

                if( existing != target.end() )
                    target.erase( existing );

                target.emplace( property, value );
            }
        };

        auto entry = variantEntries.find( name );
        const CFB::COMPOUND_FILE_ENTRY* definition =
                entry != variantEntries.end() ? aFile.FindStreamSingleLevel( entry->second, name, true ) : nullptr;

        if( !definition )
            THROW_IO_ERROR( wxString::Format( _( "The OrCAD CIS variant '%s' has no definition stream." ),
                                              wxString::FromUTF8( name ) ) );

        // Later groups override earlier ones, and schematic info overrides a group's stored updates
        for( const std::string& groupName : OrcadCisParseCountedList( readStream( aFile, definition ), 0xF9 ) )
        {
            auto group = groups.find( groupName );

            if( group == groups.end() )
            {
                if( groupName == "Common" || groupName == "CommonNI" )
                    continue;

                THROW_IO_ERROR( wxString::Format( _( "The OrCAD CIS variant '%s' references an unknown "
                                                     "property group." ),
                                                  wxString::FromUTF8( name ) ) );
            }

            if( group->second.membership )
            {
                for( const auto& [occurrence, installed] :
                     OrcadCisParseMemberships( readStream( aFile, group->second.membership ) ) )
                {
                    variant.installed[occurrence] = installed;
                }
            }

            if( group->second.updates )
            {
                for( const auto& [occurrence, properties] :
                     OrcadCisParsePropertyUpdates( readStream( aFile, group->second.updates ) ) )
                {
                    overlay( occurrence, properties );
                }
            }

            auto info = schematicInfo.find( group->second.schematicName );

            if( info == schematicInfo.end() )
                continue;

            for( const auto& [dbId, properties] : info->second )
            {
                auto [first, last] = partOccurrences.equal_range( dbId );

                for( auto it = first; it != last; ++it )
                    overlay( it->second, properties );
            }
        }

        aDesign.cisVariants.push_back( std::move( variant ) );
    }

    aDesign.cisCurrentVariant = selected;

    if( aReporter )
    {
        aReporter->Report( wxString::Format( _( "Using OrCAD CIS variant '%s'." ), wxString::FromUTF8( selected ) ),
                           RPT_SEVERITY_INFO );
    }
}

} // namespace


bool SCH_IO_ORCAD::CanReadSchematicFile( const wxString& aFileName ) const
{
    if( !SCH_IO::CanReadSchematicFile( aFileName ) )
        return false;

    // .dsn also names plain-text SPECCTRA session files; OrCAD design is OLE2/CFB compound doc
    if( !IO_UTILS::fileHasBinaryHeader( aFileName, IO_UTILS::COMPOUND_FILE_HEADER ) )
        return false;

    try
    {
        ALTIUM_COMPOUND_FILE cfbFile( aFileName );

        const CFB::CompoundFileReader&  reader = cfbFile.GetCompoundFileReader();
        const CFB::COMPOUND_FILE_ENTRY* root = reader.GetRootEntry();

        if( !root )
            return false;

        if( !cfbFile.FindStreamSingleLevel( root, "Library", true ) )
            return false;

        return cfbFile.FindStreamSingleLevel( root, "Views", false ) != nullptr
               || cfbFile.FindStreamSingleLevel( root, "Schematics", false ) != nullptr;
    }
    catch( const IO_ERROR& )
    {
        return false;
    }
    catch( const CFB::CFBException& )
    {
        return false;
    }
    catch( const std::exception& )
    {
        return false;
    }
}


bool SCH_IO_ORCAD::CanReadLibrary( const wxString& aFileName ) const
{
    if( !SCH_IO::CanReadLibrary( aFileName )
        || !IO_UTILS::fileHasBinaryHeader( aFileName, IO_UTILS::COMPOUND_FILE_HEADER ) )
    {
        return false;
    }

    try
    {
        ALTIUM_COMPOUND_FILE            cfbFile( aFileName );
        const CFB::CompoundFileReader&  reader = cfbFile.GetCompoundFileReader();
        const CFB::COMPOUND_FILE_ENTRY* root = reader.GetRootEntry();

        return root && cfbFile.FindStreamSingleLevel( root, "Library", true );
    }
    catch( const std::exception& )
    {
        return false;
    }
}


SCH_SHEET* SCH_IO_ORCAD::LoadSchematicFile( const wxString& aFileName, SCHEMATIC* aSchematic, SCH_SHEET* aAppendToMe,
                                            const std::map<std::string, UTF8>* aProperties )
{
    wxASSERT( !aFileName.IsEmpty() && aSchematic );

    // A Capture design is a whole document whose load replaces the live top-level sheets and settings
    if( aProperties && aProperties->count( "hierarchical_sheet_load" ) )
    {
        THROW_IO_ERROR( wxString::Format( _( "'%s' contains a complete OrCAD Capture design and cannot be "
                                             "loaded as a hierarchical sheet. Use File > Import > "
                                             "Non-KiCad Schematic... instead." ),
                                          aFileName ) );
    }

    std::optional<wxString> sourceHash = IO_UTILS::fileHashMMH3( aFileName );

    if( !sourceHash )
        THROW_IO_ERROR( _( "The OrCAD file could not be read." ) );

    std::string sourceId( sourceHash->ToUTF8() );

    SCH_SHEET* rootSheet = nullptr;

    if( aAppendToMe )
    {
        wxCHECK_MSG( aSchematic->IsValid(), nullptr, wxS( "Can't append to a schematic with no root!" ) );
        rootSheet = aAppendToMe;
    }
    else
    {
        rootSheet = new SCH_SHEET( aSchematic );
        rootSheet->SetFileName( aFileName );
        aSchematic->SetTopLevelSheets( { rootSheet } );
    }

    if( !rootSheet->GetScreen() )
    {
        SCH_SCREEN* screen = new SCH_SCREEN( aSchematic );
        const_cast<KIID&>( screen->GetUuid() ) = KIID::FromName( "orcad-import:" + sourceId + ":screen:0" );
        screen->SetFileName( aFileName );
        rootSheet->SetScreen( screen );

        // Top-level sheet UUID must match schematic file UUID
        rootSheet->SyncUuidToScreen();
    }

    if( m_progressReporter )
    {
        m_progressReporter->Report( wxString::Format( _( "Loading %s..." ), aFileName ) );

        if( !m_progressReporter->KeepRefreshing() )
            THROW_IO_CANCELLED();
    }

    ORCAD_WARN_FN warnFn = [this]( const wxString& aMsg )
    {
        if( m_reporter )
            m_reporter->Report( aMsg, RPT_SEVERITY_WARNING );
    };

    ORCAD_DESIGN design;
    design.sourceId = sourceId;

    try
    {
        ALTIUM_COMPOUND_FILE cfbFile( aFileName );

        const CFB::CompoundFileReader&  reader = cfbFile.GetCompoundFileReader();
        const CFB::COMPOUND_FILE_ENTRY* root = reader.GetRootEntry();

        // 'Library' stream: version, fonts, string table
        const CFB::COMPOUND_FILE_ENTRY* libraryEntry = cfbFile.FindStreamSingleLevel( root, "Library", true );

        if( !libraryEntry )
        {
            THROW_IO_ERROR( _( "The file does not contain the 'Library' stream of an OrCAD "
                               "Capture design." ) );
        }

        design.library = OrcadParseLibrary( readStream( cfbFile, libraryEntry ) );

        // Pre-2003 designs use pre-preamble framing, read as the legacy dialect
        bool          isV2 = design.library.versionMajor < 3;
        ORCAD_DIALECT dialect{ isV2, design.library.versionMajor < 2 };

        // 'Cache' stream: symbol defs and package pin maps. The legacy cache has only ever been read
        // with the long display-property layout
        if( const CFB::COMPOUND_FILE_ENTRY* cacheEntry = cfbFile.FindStreamSingleLevel( root, "Cache", true ) )
        {
            OrcadParseCache( readStream( cfbFile, cacheEntry ), design.library.strings, warnFn, design.symbols,
                             design.packages, ORCAD_DIALECT{ isV2, false } );
        }
        else
        {
            warnFn( _( "The design has no 'Cache' stream; placeholder symbols will be "
                       "synthesized for all parts." ) );
        }

        // 'Packages/<name>' streams: locally modified parts
        if( const CFB::COMPOUND_FILE_ENTRY* packagesStorage =
                    cfbFile.FindStreamSingleLevel( root, "Packages", false ) )
        {
            for( const auto& [streamName, entry] : enumChildren( cfbFile, packagesStorage, true ) )
            {
                std::map<std::string, ORCAD_SYMBOL_DEF> extraSymbols;
                std::map<std::string, ORCAD_PACKAGE>    extraPackages;

                try
                {
                    std::vector<char> data = readStream( cfbFile, entry );

                    // Modern designs can also hold short-framed package streams
                    ORCAD_DIALECT packageDialect{ isV2 || !isLongFramedPackageStream( data ),
                                                  dialect.shortDisplayProp };

                    OrcadParsePackageStream( data, design.library.strings, extraSymbols, extraPackages,
                                             packageDialect );
                }
                catch( const IO_ERROR& e )
                {
                    // CFB entry names UTF-16 in container, UTF-8 here
                    warnFn( wxString::Format( _( "Package stream '%s' could not be parsed: %s" ),
                                              wxString::FromUTF8( streamName ), e.What() ) );
                    continue;
                }

                if( isV2 )
                    OrcadMergeSymbolGeneralProperties( design.symbols, extraSymbols );
                else
                    OrcadMergeCacheStreams( design.symbols, design.packages, std::move( extraSymbols ),
                                            std::move( extraPackages ) );
            }
        }

        // 'Views/<folder>': one storage per schematic folder
        const CFB::COMPOUND_FILE_ENTRY* viewsStorage = cfbFile.FindStreamSingleLevel( root, "Views", false );

        if( !viewsStorage )
        {
            THROW_IO_ERROR( _( "The file does not contain a 'Views' storage; it is not a "
                               "supported OrCAD Capture design." ) );
        }

        std::vector<std::string>                               folders;
        std::map<std::string, const CFB::COMPOUND_FILE_ENTRY*> folderEntries;

        for( const auto& [folderName, entry] : enumChildren( cfbFile, viewsStorage, false ) )
        {
            if( folderEntries.emplace( folderName, entry ).second )
                folders.push_back( folderName );
        }

        if( const CFB::COMPOUND_FILE_ENTRY* directoryEntry =
                    cfbFile.FindStreamSingleLevel( root, "Views Directory", true ) )
        {
            try
            {
                std::vector<std::string> visibleFolders;

                for( std::string folder : OrcadParseSchematicFolderOrder( readStream( cfbFile, directoryEntry ) ) )
                {
                    folder = OrcadNormalizeCfbName( folder );

                    if( folderEntries.count( folder )
                        && std::find( visibleFolders.begin(), visibleFolders.end(), folder ) == visibleFolders.end() )
                    {
                        visibleFolders.push_back( std::move( folder ) );
                    }
                }

                folders = std::move( visibleFolders );
            }
            catch( const IO_ERROR& e )
            {
                warnFn( wxString::Format( _( "The schematic folder directory could not be read (%s); all stored "
                                             "folders are imported." ),
                                          e.What() ) );
                std::sort( folders.begin(), folders.end() );
            }
        }
        else
        {
            std::sort( folders.begin(), folders.end() );
        }

        if( folders.empty() )
            THROW_IO_ERROR( _( "The design contains no schematic folders." ) );

        // Root folder = folder matching Library schematic name (any case); others are
        // hierarchical children, skipped here
        std::string rootFolder;
        std::string schematicName = OrcadLower( design.library.schematicName );

        if( !schematicName.empty() )
        {
            for( const std::string& folder : folders )
            {
                if( OrcadLower( folder ) == schematicName )
                {
                    rootFolder = folder;
                    break;
                }
            }
        }

        if( rootFolder.empty() )
        {
            // A missing or unmatched root name requires a warning because it changes the sheet hierarchy.
            if( design.library.schematicName.empty() )
            {
                warnFn( _( "The design does not name its root schematic; the first schematic "
                           "folder is used instead." ) );
            }
            else
            {
                warnFn( wxString::Format( _( "The design names '%s' as its root schematic, but no such "
                                             "folder is present; the first schematic folder is used "
                                             "instead." ),
                                          wxString::FromUTF8( design.library.schematicName ) ) );
            }

            rootFolder = folders.front();
        }

        design.name = design.library.schematicName.empty() ? rootFolder : design.library.schematicName;


        std::map<uint32_t, std::string> hierarchyLinks;

        auto parseFolderPages = [&]( const std::string& aFolderName, const CFB::COMPOUND_FILE_ENTRY* aFolderEntry,
                                     std::vector<ORCAD_RAW_PAGE>& aOutPages )
        {
            const CFB::COMPOUND_FILE_ENTRY* pagesStorage =
                    cfbFile.FindStreamSingleLevel( aFolderEntry, "Pages", false );

            std::vector<std::string>                               available;
            std::map<std::string, const CFB::COMPOUND_FILE_ENTRY*> pageEntries;

            if( pagesStorage )
            {
                for( const auto& [pageName, entry] : enumChildren( cfbFile, pagesStorage, true ) )
                {
                    if( pageEntries.emplace( pageName, entry ).second )
                        available.push_back( pageName );
                }
            }

            // Display order from folder's 'Schematic' stream; fall back to name order if absent
            std::vector<std::string> ordered;
            bool                     orderKnown = false;

            if( const CFB::COMPOUND_FILE_ENTRY* orderEntry =
                        cfbFile.FindStreamSingleLevel( aFolderEntry, "Schematic", true ) )
            {
                try
                {
                    std::vector<char> orderData = readStream( cfbFile, orderEntry );

                    for( const std::string& pageName : OrcadParsePageOrder( orderData, dialect ) )
                    {
                        if( pageEntries.count( pageName )
                            && std::find( ordered.begin(), ordered.end(), pageName ) == ordered.end() )
                        {
                            ordered.push_back( pageName );
                        }
                    }

                    orderKnown = true;
                }
                catch( const IO_ERROR& e )
                {
                    warnFn( wxString::Format( _( "The page display order for schematic folder '%s' could not be "
                                                 "read (%s); pages are imported in name order." ),
                                              wxString::FromUTF8( aFolderName ), e.What() ) );
                    ordered.clear();
                }
            }

            if( orderKnown )
            {
                for( const std::string& pageName : available )
                {
                    if( std::find( ordered.begin(), ordered.end(), pageName ) == ordered.end() )
                        ordered.push_back( pageName );
                }
            }
            else
            {
                ordered = available;
                std::sort( ordered.begin(), ordered.end() );
            }

            for( size_t pageIndex = 0; pageIndex < ordered.size(); ++pageIndex )
            {
                const std::string& pageName = ordered[pageIndex];

                try
                {
                    std::vector<char> pageData = readStream( cfbFile, pageEntries[pageName] );
                    ORCAD_RAW_PAGE    page = OrcadParsePage( pageData, design.library.strings, warnFn, dialect );
                    page.sourcePageNumber = pageIndex + 1;
                    page.sourcePageCount = ordered.size();
                    aOutPages.push_back( std::move( page ) );
                }
                catch( const IO_ERROR& e )
                {
                    warnFn( wxString::Format( _( "Page '%s' could not be parsed and was "
                                                 "skipped: %s" ),
                                              wxString::FromUTF8( pageName ), e.What() ) );
                }
            }
        };

        parseFolderPages( rootFolder, folderEntries[rootFolder], design.pages );

        // Root folder's Hierarchy stream holds whole occurrence tree (part refdes + nested blocks)
        if( const CFB::COMPOUND_FILE_ENTRY* hierarchyEntry =
                    cfbFile.FindStream( folderEntries[rootFolder], { "Hierarchy", "Hierarchy" } ) )
        {
            std::vector<char> hierarchyData = readStream( cfbFile, hierarchyEntry );

            design.occurrenceRoot = OrcadReadOccurrenceTree( hierarchyData, design.library.strings, warnFn, dialect );

            // Block instance dbId -> child folder name, from occurrence tree
            std::function<void( const ORCAD_OCC_SCOPE& )> collectLinks = [&]( const ORCAD_OCC_SCOPE& aScope )
            {
                for( const ORCAD_OCC_BLOCK& block : aScope.blocks )
                {
                    hierarchyLinks[block.targetDbId] = block.childFolder;
                    collectLinks( block.scope );
                }
            };

            collectLinks( design.occurrenceRoot );

        }

        if( design.pages.empty() )
            THROW_IO_ERROR( _( "No schematic pages could be read from the design." ) );

        // Parse pages of every block-reachable folder once; instantiated per block occurrence
        // during conversion.
        std::map<std::string, std::string> folderByLowerName;

        for( const auto& folderEntry : folderEntries )
            folderByLowerName.emplace( OrcadLower( folderEntry.first ), folderEntry.first );

        for( const auto& [dbId, childName] : hierarchyLinks )
        {
            std::string key = OrcadLower( childName );

            if( key == OrcadLower( rootFolder ) || design.childFolderPages.count( key ) )
                continue;

            auto childIt = folderByLowerName.find( key );

            if( childIt != folderByLowerName.end() )
                parseFolderPages( childIt->second, folderEntries[childIt->second], design.childFolderPages[key] );
        }

        for( const std::string& folder : folders )
        {
            std::string key = OrcadLower( folder );

            if( key == OrcadLower( rootFolder ) || design.childFolderPages.count( key ) )
                continue;

            std::vector<ORCAD_RAW_PAGE>& pages = design.unreferencedFolderPages[key];
            parseFolderPages( folder, folderEntries[folder], pages );

            if( pages.empty() )
                design.unreferencedFolderPages.erase( key );
        }

        for( ORCAD_RAW_PAGE& page : design.pages )
        {
            if( OrcadPageHasHierarchyBlocks( page ) )
                design.hasHierarchyBlocks = true;

            for( ORCAD_DRAWN_INSTANCE& block : page.blocks )
            {
                if( block.childName.empty() )
                {
                    auto it = hierarchyLinks.find( block.dbId );

                    if( it != hierarchyLinks.end() )
                        block.childName = it->second;
                }

                // A block linked to no folder or back to the root has no imported implementation
                std::string childKey = OrcadLower( block.childName );

                if( childKey.empty() || childKey == OrcadLower( rootFolder )
                    || !design.childFolderPages.count( childKey ) )
                {
                    warnFn( wxString::Format( _( "Hierarchical block '%s' could not be linked to an imported "
                                                 "schematic." ),
                                              wxString::FromUTF8( block.name ) ) );
                }
            }
        }

        readCisVariants( cfbFile, root, aProperties, design, m_reporter );
    }
    catch( const CFB::CFBException& e )
    {
        THROW_IO_ERROR( e.what() );
    }

    ORCAD_CONVERTER converter( design, aSchematic, m_reporter, m_progressReporter );

    converter.Convert( rootSheet );

    // KiCad's default variant is Capture's core design; the variant selected for import becomes current
    for( const ORCAD_CIS_VARIANT& variant : design.cisVariants )
        aSchematic->AddVariant( FromOrcadString( variant.name ) );

    if( !design.cisCurrentVariant.empty() )
        aSchematic->SetCurrentVariant( FromOrcadString( design.cisCurrentVariant ) );

    aSchematic->Settings().m_ShowDNPMarkers = false;

    auto [dashRatio, gapRatio] = OrcadDashRatios( design.library.versionMajor );
    aSchematic->Settings().m_DashedLineDashRatio = dashRatio;
    aSchematic->Settings().m_DashedLineGapRatio = gapRatio;


    aSchematic->CurrentSheet().UpdateAllScreenReferences();

    return rootSheet;
}


const std::vector<std::unique_ptr<LIB_SYMBOL>>& SCH_IO_ORCAD::loadOlbSymbols( const wxString& aLibraryPath )
{
    if( auto it = m_libCache.find( aLibraryPath ); it != m_libCache.end() )
        return it->second;

    ORCAD_WARN_FN warnFn = [this]( const wxString& aMsg )
    {
        if( m_reporter )
            m_reporter->Report( aMsg, RPT_SEVERITY_WARNING );
    };

    ORCAD_DESIGN design;

    try
    {
        ALTIUM_COMPOUND_FILE cfbFile( aLibraryPath );

        const CFB::CompoundFileReader&  reader = cfbFile.GetCompoundFileReader();
        const CFB::COMPOUND_FILE_ENTRY* root = reader.GetRootEntry();

        const CFB::COMPOUND_FILE_ENTRY* libraryEntry = cfbFile.FindStreamSingleLevel( root, "Library", true );

        if( !libraryEntry )
            THROW_IO_ERROR( _( "The file is not an OrCAD Capture library (no 'Library' stream)." ) );

        design.library = OrcadParseLibrary( readStream( cfbFile, libraryEntry ) );

        bool          isV2 = design.library.versionMajor < 3;
        ORCAD_DIALECT dialect{ isV2, design.library.versionMajor < 2 };

        // Parse one stream, tolerating a single bad/oversized stream without aborting the
        // library. Modern streams use preamble-framed cache reader; v2.0 uses short-prefix readers

        auto parseStream = [&]( const CFB::COMPOUND_FILE_ENTRY* aEntry, const std::string& aStreamName,
                                bool aIsPackage, bool aIsCache = false )
        {
            std::map<std::string, ORCAD_SYMBOL_DEF> extraSymbols;
            std::map<std::string, ORCAD_PACKAGE>    extraPackages;

            try
            {
                std::vector<char> data = readStream( cfbFile, aEntry );

                if( aIsPackage )
                {
                    ORCAD_DIALECT packageDialect{ isV2 || !isLongFramedPackageStream( data ),
                                                  dialect.shortDisplayProp };

                    OrcadParsePackageStream( data, design.library.strings, extraSymbols, extraPackages,
                                             packageDialect );
                }
                else if( aIsCache )
                {
                    OrcadParseCache( data, design.library.strings, warnFn, extraSymbols, extraPackages );
                }
                else
                {
                    OrcadParseSymbolStream( data, design.library.strings, extraSymbols, dialect );
                }
            }
            catch( const std::exception& e )
            {
                // Single bad stream must not abort whole library, but a library that quietly
                // drops a part looks complete and is not.
                warnFn( wxString::Format( _( "The library stream '%s' could not be read and was skipped (%s)." ),
                                          wxString::FromUTF8( aStreamName ), wxString::FromUTF8( e.what() ) ) );
                return;
            }

            OrcadMergeCacheStreams( design.symbols, design.packages, std::move( extraSymbols ),
                                    std::move( extraPackages ) );
        };

        // Design 'Cache' usually empty in a library; read anyway for rare cached symbol
        if( !isV2 )
        {
            if( const CFB::COMPOUND_FILE_ENTRY* cacheEntry = cfbFile.FindStreamSingleLevel( root, "Cache", true ) )
            {
                parseStream( cacheEntry, "Cache", false, true );
            }
        }

        // Symbols and parts live one per stream under 'Symbols' and 'Packages' storages
        for( const char* storageName : { "Symbols", "Packages" } )
        {
            bool isPackage = std::string( storageName ) == "Packages";

            const CFB::COMPOUND_FILE_ENTRY* storage = cfbFile.FindStreamSingleLevel( root, storageName, false );

            if( storage )
            {
                for( const auto& [streamName, entry] : enumChildren( cfbFile, storage, true ) )
                {
                    // '$Types$' and similar helper streams are not symbol defs
                    if( !streamName.empty() && streamName.front() == '$' )
                        continue;

                    parseStream( entry, streamName, isPackage );
                }
            }
        }
    }
    catch( const CFB::CFBException& e )
    {
        THROW_IO_ERROR( e.what() );
    }
    catch( const IO_ERROR& )
    {
        // Reportable errors (e.g. pre-2003 version gate) propagate
        throw;
    }
    catch( const std::exception& e )
    {
        // Malformed Library stream can drive over-sized allocation; degrade to recovered symbols
        warnFn( wxString::Format( _( "The OrCAD library could not be fully parsed (%s); some "
                                     "symbols may be missing." ),
                                  wxString::FromUTF8( e.what() ) ) );
    }

    ORCAD_CONVERTER converter( design, nullptr, m_reporter, m_progressReporter );

    // Build fully before caching so mid-parse failure does not cache an empty library
    std::vector<std::unique_ptr<LIB_SYMBOL>> built;

    for( LIB_SYMBOL* symbol : converter.BuildSymbolLibrary() )
        built.emplace_back( symbol );

    return m_libCache[aLibraryPath] = std::move( built );
}


void SCH_IO_ORCAD::EnumerateSymbolLib( wxArrayString& aSymbolNameList, const wxString& aLibraryPath,
                                       const std::map<std::string, UTF8>* aProperties )
{
    bool powerSymbolsOnly = ( aProperties &&
                              aProperties->contains( SYMBOL_LIBRARY_ADAPTER::PropPowerSymsOnly ) );

    for( const std::unique_ptr<LIB_SYMBOL>& symbol : loadOlbSymbols( aLibraryPath ) )
    {
        if( powerSymbolsOnly && !symbol->IsPower() )
            continue;

        aSymbolNameList.Add( symbol->GetName() );
    }
}


void SCH_IO_ORCAD::EnumerateSymbolLib( std::vector<LIB_SYMBOL*>& aSymbolList, const wxString& aLibraryPath,
                                       const std::map<std::string, UTF8>* aProperties )
{
    bool powerSymbolsOnly = ( aProperties &&
                              aProperties->contains( SYMBOL_LIBRARY_ADAPTER::PropPowerSymsOnly ) );

    for( const std::unique_ptr<LIB_SYMBOL>& symbol : loadOlbSymbols( aLibraryPath ) )
    {
        if( powerSymbolsOnly && !symbol->IsPower() )
            continue;

        aSymbolList.push_back( symbol.get() );
    }
}


LIB_SYMBOL* SCH_IO_ORCAD::LoadSymbol( const wxString& aLibraryPath, const wxString& aAliasName,
                                      const std::map<std::string, UTF8>* )
{
    for( const std::unique_ptr<LIB_SYMBOL>& symbol : loadOlbSymbols( aLibraryPath ) )
    {
        if( symbol->GetName() == aAliasName )
            return symbol.get();
    }

    return nullptr;
}
