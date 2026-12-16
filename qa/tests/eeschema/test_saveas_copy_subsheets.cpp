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
 * Tests for Save As subsheet copy options
 */

#include <qa_utils/env_var_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include "eeschema_test_utils.h"

#include <eeschema/api/sch_api_save.h>
#include <eeschema/eeschema_helpers.h>
#include <eeschema/save_project_utils.h>
#include <sch_io/sch_io.h>
#include <sch_io/sch_io_mgr.h>
#include <pgm_base.h>
#include <schematic.h>
#include <settings/settings_manager.h>
#include <title_block.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_symbol.h>
#include <wildcards_and_files_ext.h>
#include <wx/filename.h>
#include <wx/ffile.h>
#include <wx/filefn.h>

class SAVEAS_SUBSHEET_FIXTURE : public KI_TEST::SCHEMATIC_TEST_FIXTURE
{
public:
    SAVEAS_SUBSHEET_FIXTURE();

    wxFileName GetSchematicPath( const wxString& aRelativePath );

    wxFileName m_baseDir;
    wxFileName m_srcDir;
    wxFileName m_externalDir;
};

SAVEAS_SUBSHEET_FIXTURE::SAVEAS_SUBSHEET_FIXTURE()
{
    wxFileName tmp( wxFileName::CreateTempFileName( wxS( "saveas" ) ) );
    wxString dirPath = tmp.GetPath();      // /tmp
    wxString dirName = tmp.GetName();      // saveasXXXX
    wxRemoveFile( tmp.GetFullPath() );

    wxFileName base( dirPath, wxEmptyString ); // represents /tmp
    base.AppendDir( dirName );                 // now /tmp/saveasXXXX
    base.Mkdir();                               // create the directory
    m_baseDir = base;

    m_srcDir = m_baseDir;
    m_srcDir.AppendDir( wxS( "src" ) );
    m_srcDir.Mkdir();

    // A sibling whose name extends the source folder's is still outside it
    m_externalDir = m_baseDir;
    m_externalDir.AppendDir( wxS( "src2" ) );
    m_externalDir.Mkdir();

    wxFileName dataDir( KI_TEST::GetEeschemaTestDataDir() );

    wxCopyFile( dataDir.GetFullPath() + wxS( "/issue13212.kicad_sch" ),
                m_srcDir.GetFullPath() + wxS( "/issue13212.kicad_sch" ) );
    wxCopyFile( dataDir.GetFullPath() + wxS( "/issue13212_subsheet_1.kicad_sch" ),
                m_srcDir.GetFullPath() + wxS( "/issue13212_subsheet_1.kicad_sch" ) );
    wxCopyFile( dataDir.GetFullPath() + wxS( "/issue13212_subsheet_2.kicad_sch" ),
                m_externalDir.GetFullPath() + wxS( "/issue13212_subsheet_2.kicad_sch" ) );

    wxFileName rootFile( m_srcDir );
    rootFile.SetFullName( wxS( "issue13212.kicad_sch" ) );

    wxFFile file( rootFile.GetFullPath(), wxS( "rb" ) );
    wxString content;
    file.ReadAll( &content );
    file.Close();
    content.Replace( wxS( "issue13212_subsheet_2.kicad_sch" ),
                     wxS( "../src2/issue13212_subsheet_2.kicad_sch" ) );
    wxFFile outFile( rootFile.GetFullPath(), wxS( "wb" ) );
    outFile.Write( content );
    outFile.Close();
}

wxFileName SAVEAS_SUBSHEET_FIXTURE::GetSchematicPath( const wxString& aRelativePath )
{
    wxFileName fn( m_srcDir );
    fn.SetName( aRelativePath );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );
    return fn;
}

static bool ScreensContain( SCH_SCREENS& aScreens, SCH_SCREEN* aScreen )
{
    for( size_t i = 0; i < aScreens.GetCount(); i++ )
    {
        if( aScreens.GetScreen( i ) == aScreen )
            return true;
    }

    return false;
}

BOOST_FIXTURE_TEST_SUITE( SaveAsSubsheetCopy, SAVEAS_SUBSHEET_FIXTURE )

BOOST_AUTO_TEST_CASE( CopyInternalReferenceExternal )
{
    LoadSchematic( GetSchematicPath( wxS( "issue13212" ) ) );

    SCH_SCREENS screens( m_schematic->Root() );
    wxFileName srcRoot = GetSchematicPath( wxS( "issue13212" ) );

    wxFileName destRoot( m_baseDir );
    destRoot.AppendDir( wxS( "new" ) );
    destRoot.AppendDir( wxS( "location" ) );
    destRoot.SetName( wxS( "issue13212" ) );
    destRoot.SetExt( FILEEXT::KiCadSchematicFileExtension );
    { wxFileName destDir( destRoot ); destDir.SetFullName( wxEmptyString ); if( !destDir.DirExists() ) destDir.Mkdir( 0777, wxPATH_MKDIR_FULL ); }

    std::unordered_map<SCH_SCREEN*, wxString> filenameMap;
    wxString msg;

    m_schematic->Root().SetFileName( destRoot.GetFullName() );
    m_schematic->RootScreen()->SetFileName( destRoot.GetFullPath() );

    bool ok = PrepareSaveAsFiles( *m_schematic, screens, srcRoot, destRoot, false, true,
                                  false, filenameMap, msg );
    BOOST_CHECK( ok );

    SCH_SCREEN* internal = nullptr;
    SCH_SCREEN* external = nullptr;

    for( size_t i = 0; i < screens.GetCount(); i++ )
    {
        SCH_SCREEN* s = screens.GetScreen( i );

        if( wxString( s->GetFileName() ).EndsWith( wxS( "issue13212_subsheet_1.kicad_sch" ) ) )
            internal = s;
        else if( wxString( s->GetFileName() ).EndsWith( wxS( "issue13212_subsheet_2.kicad_sch" ) ) )
            external = s;
    }

    wxFileName internalExpected( destRoot.GetPath(), wxS( "issue13212_subsheet_1.kicad_sch" ) );
    BOOST_CHECK_EQUAL( internal->GetFileName(), internalExpected.GetFullPath() );

    wxFileName externalExpected( m_externalDir.GetFullPath(), wxS( "issue13212_subsheet_2.kicad_sch" ) );
    BOOST_CHECK_EQUAL( external->GetFileName(), externalExpected.GetFullPath() );

    SCH_SHEET_LIST sheetList = m_schematic->BuildSheetListSortedByPageNumbers();

    wxString externalSheetPath;

    for( const SCH_SHEET_PATH& path : sheetList )
    {
        if( path.Last()->GetFileName().Contains( wxS( "issue13212_subsheet_2" ) ) )
            externalSheetPath = path.Last()->GetFileName();
    }

    BOOST_CHECK_EQUAL( externalSheetPath, wxS( "../../src2/issue13212_subsheet_2.kicad_sch" ) );
}

BOOST_AUTO_TEST_CASE( CopyIncludingExternal )
{
    LoadSchematic( GetSchematicPath( wxS( "issue13212" ) ) );

    SCH_SCREENS screens( m_schematic->Root() );
    wxFileName srcRoot = GetSchematicPath( wxS( "issue13212" ) );

    wxFileName destRoot( m_baseDir );
    destRoot.AppendDir( wxS( "destall" ) );
    destRoot.SetName( wxS( "issue13212" ) );
    destRoot.SetExt( FILEEXT::KiCadSchematicFileExtension );
    { wxFileName destDir( destRoot ); destDir.SetFullName( wxEmptyString ); if( !destDir.DirExists() ) destDir.Mkdir( 0777, wxPATH_MKDIR_FULL ); }

    std::unordered_map<SCH_SCREEN*, wxString> filenameMap;
    wxString msg;

    m_schematic->Root().SetFileName( destRoot.GetFullName() );
    m_schematic->RootScreen()->SetFileName( destRoot.GetFullPath() );

    bool ok = PrepareSaveAsFiles( *m_schematic, screens, srcRoot, destRoot, false, true,
                                  true, filenameMap, msg );
    BOOST_CHECK( ok );

    SCH_SCREEN* external = nullptr;

    for( size_t i = 0; i < screens.GetCount(); i++ )
    {
        SCH_SCREEN* s = screens.GetScreen( i );

        if( wxString( s->GetFileName() ).EndsWith( wxS( "issue13212_subsheet_2.kicad_sch" ) ) )
            external = s;
    }

    wxFileName externalExpected( destRoot.GetPath(), wxS( "issue13212_subsheet_2.kicad_sch" ) );
    BOOST_CHECK_EQUAL( external->GetFileName(), externalExpected.GetFullPath() );
}

// An absolute sheet path keeps its ".." on load, so the sibling still looked internal by prefix
BOOST_AUTO_TEST_CASE( AbsoluteDottedSiblingStaysExternal )
{
    wxFileName srcRoot = GetSchematicPath( wxS( "issue13212" ) );
    wxFFile    file( srcRoot.GetFullPath(), wxS( "rb" ) );
    wxString   content;
    BOOST_REQUIRE( file.ReadAll( &content ) );
    file.Close();

    // A native Windows path would put lexer escapes such as \t into the quoted string
    wxString prefix = m_srcDir.GetPathWithSep();
    prefix.Replace( wxS( "\\" ), wxS( "/" ) );

    content.Replace( wxS( "../src2/issue13212_subsheet_2.kicad_sch" ),
                     prefix + wxS( "../src2/issue13212_subsheet_2.kicad_sch" ) );

    wxFFile outFile( srcRoot.GetFullPath(), wxS( "wb" ) );
    BOOST_REQUIRE( outFile.Write( content ) );
    outFile.Close();

    LoadSchematic( srcRoot );

    SCH_SCREENS screens( m_schematic->Root() );
    SCH_SCREEN* external = nullptr;

    for( size_t i = 0; i < screens.GetCount(); i++ )
    {
        if( wxString( screens.GetScreen( i )->GetFileName() ).EndsWith( wxS( "issue13212_subsheet_2.kicad_sch" ) ) )
            external = screens.GetScreen( i );
    }

    BOOST_REQUIRE( external );
    BOOST_REQUIRE( wxFileName( external->GetFileName() ).GetDirs().Index( wxS( ".." ) ) != wxNOT_FOUND );

    wxFileName destRoot( m_baseDir.GetPath(), wxS( "copy" ), FILEEXT::KiCadSchematicFileExtension );
    destRoot.AppendDir( wxS( "dotted" ) );

    std::unordered_map<SCH_SCREEN*, wxString> filenameMap;
    wxString                                  msg;

    BOOST_CHECK( PrepareSaveAsFiles( *m_schematic, screens, srcRoot, destRoot, true, true, false, filenameMap,
                                     msg ) );
    BOOST_CHECK_EQUAL( filenameMap[external], wxString() );
}

BOOST_AUTO_TEST_CASE( NoCopyKeepsOriginalPaths )
{
    LoadSchematic( GetSchematicPath( wxS( "issue13212" ) ) );

    SCH_SCREENS screens( m_schematic->Root() );
    wxFileName srcRoot = GetSchematicPath( wxS( "issue13212" ) );

    wxFileName destRoot( m_baseDir );
    destRoot.AppendDir( wxS( "nocopy" ) );
    destRoot.SetName( wxS( "issue13212" ) );
    destRoot.SetExt( FILEEXT::KiCadSchematicFileExtension );
    { wxFileName destDir( destRoot ); destDir.SetFullName( wxEmptyString ); if( !destDir.DirExists() ) destDir.Mkdir( 0777, wxPATH_MKDIR_FULL ); }

    std::unordered_map<SCH_SCREEN*, wxString> filenameMap;
    wxString msg;

    m_schematic->Root().SetFileName( destRoot.GetFullName() );
    m_schematic->RootScreen()->SetFileName( destRoot.GetFullPath() );

    bool ok = PrepareSaveAsFiles( *m_schematic, screens, srcRoot, destRoot, false, false,
                                  false, filenameMap, msg );
    BOOST_CHECK( ok );

    SCH_SCREEN* internal = nullptr;

    for( size_t i = 0; i < screens.GetCount(); i++ )
    {
        SCH_SCREEN* s = screens.GetScreen( i );

        if( wxString( s->GetFileName() ).EndsWith( wxS( "issue13212_subsheet_1.kicad_sch" ) ) )
            internal = s;
    }

    wxFileName internalExpected( m_srcDir.GetFullPath(), wxS( "issue13212_subsheet_1.kicad_sch" ) );
    BOOST_CHECK_EQUAL( internal->GetFileName(), internalExpected.GetFullPath() );
}

// Copying all subsheets sent two external sheets of the same name to one file, and the second replaced the first
BOOST_AUTO_TEST_CASE( RefusesTwoSheetsSavedToOneFile )
{
    wxFileName otherDir( m_baseDir );
    otherDir.AppendDir( wxS( "src3" ) );
    BOOST_REQUIRE( otherDir.Mkdir() );
    BOOST_REQUIRE( wxCopyFile( m_externalDir.GetPathWithSep() + wxS( "issue13212_subsheet_2.kicad_sch" ),
                               otherDir.GetPathWithSep() + wxS( "issue13212_subsheet_2.kicad_sch" ) ) );

    wxFileName srcRoot = GetSchematicPath( wxS( "issue13212" ) );
    wxFFile    file( srcRoot.GetFullPath(), wxS( "rb" ) );
    wxString   content;
    BOOST_REQUIRE( file.ReadAll( &content ) );
    file.Close();

    const wxString sheetFile = wxS( "../src2/issue13212_subsheet_2.kicad_sch" );
    size_t         secondUse = content.rfind( sheetFile );
    BOOST_REQUIRE( secondUse != content.find( sheetFile ) );
    content.replace( secondUse, sheetFile.length(), wxS( "../src3/issue13212_subsheet_2.kicad_sch" ) );

    wxFFile outFile( srcRoot.GetFullPath(), wxS( "wb" ) );
    BOOST_REQUIRE( outFile.Write( content ) );
    outFile.Close();

    LoadSchematic( srcRoot );

    SCH_SCREENS           screens( m_schematic->Root() );
    std::vector<wxString> namesBefore;

    for( size_t i = 0; i < screens.GetCount(); i++ )
        namesBefore.push_back( screens.GetScreen( i )->GetFileName() );

    wxFileName destRoot( m_baseDir.GetPath(), wxS( "copy" ), FILEEXT::KiCadSchematicFileExtension );
    destRoot.AppendDir( wxS( "copyall" ) );

    std::unordered_map<SCH_SCREEN*, wxString> filenameMap;
    wxString                                  msg;

    BOOST_CHECK( !PrepareSaveAsFiles( *m_schematic, screens, srcRoot, destRoot, false, true, true, filenameMap,
                                      msg ) );
    BOOST_CHECK( msg.Contains( m_externalDir.GetPathWithSep() + wxS( "issue13212_subsheet_2.kicad_sch" ) ) );
    BOOST_CHECK( msg.Contains( otherDir.GetPathWithSep() + wxS( "issue13212_subsheet_2.kicad_sch" ) ) );
    BOOST_CHECK( !wxFileName::DirExists( destRoot.GetPath() ) );

    for( size_t i = 0; i < screens.GetCount(); i++ )
        BOOST_CHECK_EQUAL( screens.GetScreen( i )->GetFileName(), namesBefore[i] );
}

// Save a Copy put the external sheet in the new folder but wrote the parent's old relative reference
BOOST_AUTO_TEST_CASE( SaveCopyReferencesItsOwnSheets )
{
    wxFileName srcRoot = GetSchematicPath( wxS( "issue13212" ) );
    LoadSchematic( srcRoot );

    std::vector<wxString> liveNames;

    for( const SCH_SHEET_PATH& path : m_schematic->Hierarchy() )
        liveNames.push_back( path.Last()->GetFileName() );

    wxFileName destRoot( m_baseDir.GetPath(), wxS( "copy" ), FILEEXT::KiCadSchematicFileExtension );
    destRoot.AppendDir( wxS( "savecopy" ) );
    BOOST_REQUIRE( wxFileName::Mkdir( destRoot.GetPath() ) );

    SCH_SCREENS                               screens( m_schematic->Root() );
    std::unordered_map<SCH_SCREEN*, wxString> filenameMap;
    wxString                                  msg;
    SAVE_COPY_SHEET_FILES                     copyReferences;

    filenameMap[m_schematic->RootScreen()] = destRoot.GetFullPath();
    BOOST_REQUIRE( PrepareSaveAsFiles( *m_schematic, screens, srcRoot, destRoot, true, true, true, filenameMap,
                                       msg, &copyReferences ) );

    IO_RELEASER<SCH_IO> pi( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );

    for( size_t i = 0; i < screens.GetCount(); i++ )
    {
        SCH_SCREEN* screen = screens.GetScreen( i );
        wxString    path = filenameMap[screen];

        if( !path.IsEmpty() )
            pi->SaveSchematicFile( path, screens.GetSheet( i ), m_schematic.get(), &copyReferences[screen] );
    }

    std::vector<wxString> namesAfter;

    for( const SCH_SHEET_PATH& path : m_schematic->Hierarchy() )
        namesAfter.push_back( path.Last()->GetFileName() );

    BOOST_CHECK( namesAfter == liveNames );

    LoadSchematic( destRoot );

    SCH_SCREENS copied( m_schematic->Root() );
    size_t      sheetFiles = 0;

    for( size_t i = 0; i < copied.GetCount(); i++ )
    {
        wxFileName fn( copied.GetScreen( i )->GetFileName() );

        if( fn.GetFullName().IsEmpty() )
            continue;

        sheetFiles++;
        BOOST_CHECK_MESSAGE( fn.FileExists() && fn.GetPath() == destRoot.GetPath(), fn.GetFullPath() );
    }

    BOOST_CHECK_EQUAL( sheetFiles, 3 );
}

// Copying subsheets replaced another design's same-named sheet in the destination without asking
BOOST_AUTO_TEST_CASE( ListsSubsheetsThatReplaceExistingFiles )
{
    wxFileName dataDir( KI_TEST::GetEeschemaTestDataDir() );
    wxFileName srcDir( m_baseDir.GetPath(), wxEmptyString );
    wxFileName destDir( m_baseDir.GetPath(), wxEmptyString );

    srcDir.AppendDir( wxS( "issue17771" ) );
    destDir.AppendDir( wxS( "issue18119" ) );
    BOOST_REQUIRE( srcDir.Mkdir() && destDir.Mkdir() );

    for( const wxString& name : { wxS( "issue1771.kicad_pro" ), wxS( "issue1771.kicad_sch" ), wxS( "sub.kicad_sch" ),
                                  wxS( "sub2.kicad_sch" ), wxS( "sub3.kicad_sch" ) } )
    {
        BOOST_REQUIRE( wxCopyFile( dataDir.GetPathWithSep() + wxS( "issue17771/" ) + name,
                                   srcDir.GetPathWithSep() + name ) );
    }

    BOOST_REQUIRE( wxCopyFile( dataDir.GetPathWithSep() + wxS( "issue18119/sub.kicad_sch" ),
                               destDir.GetPathWithSep() + wxS( "sub.kicad_sch" ) ) );

    wxFileName srcRoot( srcDir.GetPath(), wxS( "issue1771" ), FILEEXT::KiCadSchematicFileExtension );
    LoadSchematic( srcRoot );

    SCH_SCREENS screens( m_schematic->Root() );

    wxArrayString replaced = GetSaveAsOverwrittenFiles(
            *m_schematic, screens, srcRoot,
            wxFileName( destDir.GetPath(), wxS( "copy" ), FILEEXT::KiCadSchematicFileExtension ), true, false );

    BOOST_REQUIRE_EQUAL( replaced.size(), 1 );
    BOOST_CHECK_EQUAL( replaced[0], destDir.GetPathWithSep() + wxS( "sub.kicad_sch" ) );

    // Saving beside the original writes each subsheet back onto itself
    replaced = GetSaveAsOverwrittenFiles(
            *m_schematic, screens, srcRoot,
            wxFileName( srcDir.GetPath(), wxS( "copy" ), FILEEXT::KiCadSchematicFileExtension ), true, false );

    BOOST_CHECK( replaced.IsEmpty() );

    // A folder literally named like a variable that expands to the source folder is still another folder
    wxFileName envDir( m_baseDir.GetPath(), wxEmptyString );
    envDir.AppendDir( wxS( "$KICAD_QA_SAVEAS_DIR" ) );
    BOOST_REQUIRE( envDir.Mkdir() );
    BOOST_REQUIRE( wxCopyFile( dataDir.GetPathWithSep() + wxS( "issue18119/sub.kicad_sch" ),
                               envDir.GetPathWithSep() + wxS( "sub.kicad_sch" ) ) );
    KI_TEST::SCOPED_PROCESS_ENV_VAR env( wxS( "KICAD_QA_SAVEAS_DIR" ), wxS( "issue17771" ) );

    replaced = GetSaveAsOverwrittenFiles(
            *m_schematic, screens, srcRoot,
            wxFileName( envDir.GetPath(), wxS( "copy" ), FILEEXT::KiCadSchematicFileExtension ), true, false );

    BOOST_CHECK_EQUAL( replaced.size(), 1 );
}

// A destination on the virtual root's screen becomes a nameless path that the callers stamp
// an extension onto, writing a stray ".kicad_sch" beside the real schematic
BOOST_AUTO_TEST_CASE( VirtualRootScreenGetsNoDestination )
{
    LoadSchematic( GetSchematicPath( wxS( "issue13212" ) ) );

    SCH_SCREENS screens( m_schematic->Root() );
    wxFileName srcRoot = GetSchematicPath( wxS( "issue13212" ) );

    wxFileName destRoot( m_baseDir );
    destRoot.AppendDir( wxS( "virtualroot" ) );
    destRoot.SetName( wxS( "issue13212" ) );
    destRoot.SetExt( FILEEXT::KiCadSchematicFileExtension );

    wxFileName destDir( destRoot );
    destDir.SetFullName( wxEmptyString );
    BOOST_REQUIRE( destDir.DirExists() || destDir.Mkdir( 0777, wxPATH_MKDIR_FULL ) );

    SCH_SCREEN* virtualRootScreen = m_schematic->Root().GetScreen();
    BOOST_REQUIRE( virtualRootScreen );
    BOOST_REQUIRE( virtualRootScreen != m_schematic->RootScreen() );
    BOOST_REQUIRE( ScreensContain( screens, virtualRootScreen ) );

    std::unordered_map<SCH_SCREEN*, wxString> filenameMap;
    wxString msg;

    m_schematic->Root().SetFileName( destRoot.GetFullName() );
    m_schematic->RootScreen()->SetFileName( destRoot.GetFullPath() );

    BOOST_CHECK( PrepareSaveAsFiles( *m_schematic, screens, srcRoot, destRoot, false, true,
                                     false, filenameMap, msg ) );

    BOOST_CHECK_EQUAL( virtualRootScreen->GetFileName(), wxString() );
}

BOOST_AUTO_TEST_CASE( VirtualRootScreenGetsNoDestinationOnCopy )
{
    LoadSchematic( GetSchematicPath( wxS( "issue13212" ) ) );

    SCH_SCREENS screens( m_schematic->Root() );
    wxFileName srcRoot = GetSchematicPath( wxS( "issue13212" ) );

    wxFileName destRoot( m_baseDir );
    destRoot.AppendDir( wxS( "virtualrootcopy" ) );
    destRoot.SetName( wxS( "issue13212" ) );
    destRoot.SetExt( FILEEXT::KiCadSchematicFileExtension );

    wxFileName destDir( destRoot );
    destDir.SetFullName( wxEmptyString );
    BOOST_REQUIRE( destDir.DirExists() || destDir.Mkdir( 0777, wxPATH_MKDIR_FULL ) );

    SCH_SCREEN* virtualRootScreen = m_schematic->Root().GetScreen();
    BOOST_REQUIRE( virtualRootScreen );
    BOOST_REQUIRE( virtualRootScreen != m_schematic->RootScreen() );
    BOOST_REQUIRE( ScreensContain( screens, virtualRootScreen ) );

    std::unordered_map<SCH_SCREEN*, wxString> filenameMap;
    wxString msg;

    filenameMap[m_schematic->RootScreen()] = destRoot.GetFullPath();

    BOOST_CHECK( PrepareSaveAsFiles( *m_schematic, screens, srcRoot, destRoot, true, true,
                                     false, filenameMap, msg ) );

    BOOST_CHECK( !filenameMap.contains( virtualRootScreen ) );
}

// The API save-copy took Root() as the sheet to write, so it emitted the virtual root's
// container screen and the copy came out valid but empty
BOOST_AUTO_TEST_CASE( ApiSaveCopyWritesTheTopLevelSheet )
{
    LoadSchematic( GetSchematicPath( wxS( "issue13212" ) ) );

    std::vector<wxString> references;

    for( SCH_ITEM* item : m_schematic->RootScreen()->Items().OfType( SCH_SYMBOL_T ) )
        references.push_back( static_cast<SCH_SYMBOL*>( item )->GetField( FIELD_T::REFERENCE )->GetText() );

    BOOST_REQUIRE( !references.empty() );

    wxFileName destFile( m_baseDir );
    destFile.AppendDir( wxS( "apicopy" ) );
    destFile.SetName( wxS( "copy" ) );
    destFile.SetExt( FILEEXT::KiCadSchematicFileExtension );

    wxFileName destDir( destFile );
    destDir.SetFullName( wxEmptyString );
    BOOST_REQUIRE( destDir.DirExists() || destDir.Mkdir( 0777, wxPATH_MKDIR_FULL ) );

    BOOST_REQUIRE( SCH_API_SAVE::SaveSchematicCopy( *m_schematic, m_schematic->Project(),
                                                    destFile.GetFullPath(), false ) );

    wxFFile written( destFile.GetFullPath(), wxS( "rb" ) );
    BOOST_REQUIRE( written.IsOpened() );

    wxString content;
    written.ReadAll( &content );

    for( const wxString& reference : references )
        BOOST_CHECK( content.Contains( wxS( "\"" ) + reference + wxS( "\"" ) ) );
}

// The API took the project file from the first top-level sheet, so a project named otherwise
// kept its stale settings
BOOST_AUTO_TEST_CASE( ApiSaveWritesTheLoadedProjectFile )
{
    wxFileName dataDir( KI_TEST::GetEeschemaTestDataDir() );
    dataDir.AppendDir( wxS( "variants" ) );

    for( const wxString& name : { wxS( "variants.kicad_pro" ), wxS( "variants.kicad_sch" ),
                                  wxS( "pic_sockets.kicad_sch" ) } )
    {
        BOOST_REQUIRE( wxCopyFile( dataDir.GetPathWithSep() + name, m_baseDir.GetPathWithSep() + name ) );
    }

    wxFileName projectFile( m_baseDir.GetPath(), wxS( "variants" ), FILEEXT::ProjectFileExtension );
    wxFileName schematicFile( m_baseDir.GetPath(), wxS( "variants" ), FILEEXT::KiCadSchematicFileExtension );

    // The API opens projects through the global manager
    SETTINGS_MANAGER& manager = Pgm().GetSettingsManager();
    bool              loaded = manager.LoadProject( projectFile.GetFullPath(), false );
    PROJECT*          project = manager.GetProject( projectFile.GetFullPath() );

    // A failed check must not leave the project in the global manager
    auto unload = [&manager]( PROJECT* aProject ) { manager.UnloadProject( aProject, false ); };
    std::unique_ptr<PROJECT, decltype( unload )> unloadGuard( project, unload );

    BOOST_REQUIRE( loaded && project );

    std::unique_ptr<SCHEMATIC> schematic(
            EESCHEMA_HELPERS::LoadSchematic( schematicFile.GetFullPath(), false, false, project ) );
    BOOST_REQUIRE( schematic );

    SCH_SCREEN* firstScreen = schematic->RootScreen();
    firstScreen->SetFileName( m_baseDir.GetPathWithSep() + wxS( "first_sheet.kicad_sch" ) );

    TITLE_BLOCK titleBlock = firstScreen->GetTitleBlock();
    titleBlock.SetRevision( wxS( "api-save-revision" ) );
    firstScreen->SetTitleBlock( titleBlock );

    BOOST_CHECK( SCH_API_SAVE::SaveSchematic( *schematic, *project ) );

    wxFFile  written( projectFile.GetFullPath(), wxS( "rb" ) );
    wxString content;
    BOOST_REQUIRE( written.IsOpened() && written.ReadAll( &content ) );
    BOOST_CHECK( content.Contains( wxS( "api-save-revision" ) ) );
}

BOOST_AUTO_TEST_SUITE_END()
