/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2017 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * @author Maciej Suminski <maciej.suminski@cern.ch>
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

#include "symbol_library_manager.h"

#include <dialogs/html_message_box.h>
#include <symbol_edit_frame.h>
#include <env_paths.h>
#include <pgm_base.h>
#include <project_sch.h>
#include <kiway.h>
#include <core/kicad_algo.h>
#include <core/profile.h>
#include <core/wx_stl_compat.h>
#include <unordered_map>
#include <wx_filename.h>
#include <sch_io/kicad_legacy/sch_io_kicad_legacy.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>
#include <richio.h>
#include <gestfich.h>
#include <filesystem>
#include <optional>
#include <set>
#include <progress_reporter.h>
#include <algorithm>
#include <list>
#include <locale_io.h>
#include <confirm.h>
#include <string_utils.h>
#include <wildcards_and_files_ext.h>
#include <kiplatform/io.h>
#include <wx/msgdlg.h>
#include <libraries/library_manager.h>
#include <libraries/symbol_library_adapter.h>

#include "lib_logger.h"


SYMBOL_LIBRARY_MANAGER::SYMBOL_LIBRARY_MANAGER( SCH_BASE_FRAME& aFrame ) :
        m_frame( aFrame )
{
    m_logger = new LIB_LOGGER();
}


SYMBOL_LIBRARY_MANAGER::~SYMBOL_LIBRARY_MANAGER()
{
    delete m_logger;
}


bool SYMBOL_LIBRARY_MANAGER::HasModifications() const
{
    for( const auto& [name, buffer] : m_libs )
    {
        if( buffer.IsModified() )
            return true;
    }

    return false;
}


int SYMBOL_LIBRARY_MANAGER::GetHash() const
{
    SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );
    return adapter->GetModifyHash();
}


int SYMBOL_LIBRARY_MANAGER::GetLibraryHash( const wxString& aLibrary ) const
{
    if( const auto libBufIt = m_libs.find( aLibrary ); libBufIt != m_libs.end() )
        return libBufIt->second.GetHash();

    LIBRARY_MANAGER& manager = Pgm().GetLibraryManager();

    if( std::optional<wxString> uri = manager.GetFullURI( LIBRARY_TABLE_TYPE::SYMBOL, aLibrary, true ); uri )
        return LibraryFileHash( aLibrary, *uri );

    return -1;
}


int SYMBOL_LIBRARY_MANAGER::LibraryFileHash( const wxString& aLibrary, const wxString& aUri )
{
    // Mix a file modification timestamp into the hash so that external changes (e.g. a git
    // branch switch) are detected by the library tree synchronizer without a restart.
    wxFileName fn( aUri );
    long long  mtime = 0;

    wxLogNull silence;

    fn.Normalize( FN_NORMALIZE_FLAGS );

    // The member DirExists() tests the parent folder, which every file library has
    if( wxFileName::DirExists( fn.GetFullPath() ) )
    {
        mtime = KIPLATFORM::IO::TimestampDir( fn.GetFullPath(),
                    wxS( "*." ) + wxString( FILEEXT::KiCadSymbolLibFileExtension ) );
    }
    else if( fn.IsFileReadable() )
    {
        mtime = fn.GetModificationTime().GetValue().GetValue();
    }

    size_t base = std::hash<std::string>{}( aLibrary.ToStdString() + aUri.ToStdString() );
    return static_cast<int>( base ^ static_cast<size_t>( mtime ) );
}


wxArrayString SYMBOL_LIBRARY_MANAGER::GetLibraryNames() const
{
    wxArrayString res;

    LIBRARY_MANAGER& manager = Pgm().GetLibraryManager();

    for( const LIBRARY_TABLE_ROW* row : manager.Rows( LIBRARY_TABLE_TYPE::SYMBOL ) )
    {
        // Database libraries are hidden from the symbol editor at the moment
        if( row->Type() == SCH_IO_MGR::ShowType( SCH_IO_MGR::SCH_DATABASE ) )
            continue;

        res.Add( row->Nickname() );
    }

    res.Sort( []( const wxString& lhs, const wxString& rhs ) -> int
              {
                  return StrNumCmp( lhs, rhs, CMP_T::IGNORE_CASE );
              } );

    return res;
}


/// Delete aName from aFileName if it is there. Deleting a root also deletes its derived symbols.
static bool deleteSymbol( SCH_IO* aPlugin, const wxString& aFileName, const wxString& aName )
{
    std::map<std::string, UTF8> properties{ { SCH_IO_KICAD_LEGACY::PropBuffering, "" } };

    try
    {
        if( aPlugin->LoadSymbol( aFileName, aName ) )
            aPlugin->DeleteSymbol( aFileName, aName, &properties );
    }
    catch( const IO_ERROR& ioe )
    {
        wxLogError( wxS( "%s\n%s" ),
                    wxString::Format( _( "Error deleting symbol %s from library '%s'." ),
                                      UnescapeString( aName ), aFileName ),
                    ioe.What() );
        return false;
    }

    return true;
}


bool SYMBOL_LIBRARY_MANAGER::SaveLibrary( const wxString& aLibrary, const wxString& aFileName,
                                          SCH_IO_MGR::SCH_FILE_T aFileType, bool aReplacesOwnFile )
{
    wxCHECK( aFileType != SCH_IO_MGR::SCH_FILE_T::SCH_LEGACY, false );

    wxFileName fn( aFileName );

    if( fn.FileExists() && !fn.IsFileWritable() )
        return false;

    IO_RELEASER<SCH_IO>         pi( SCH_IO_MGR::FindPlugin( aFileType ) );
    bool                        res = true;    // assume all libraries are successfully saved
    std::map<std::string, UTF8> properties;

    properties.emplace( SCH_IO_KICAD_LEGACY::PropBuffering, "" );

    auto it = m_libs.find( aLibrary );

    if( it != m_libs.end() )
    {
        // Handle buffered library
        LIB_BUFFER& libBuf = it->second;

        wxFileName original, destination( aFileName );
        LIBRARY_MANAGER& manager = Pgm().GetLibraryManager();

        if( std::optional<wxString> uri = manager.GetFullURI( LIBRARY_TABLE_TYPE::SYMBOL, aLibrary, true ); uri )
        {
            original = *uri;
            original.Normalize( FN_NORMALIZE_FLAGS | wxPATH_NORM_ENV_VARS );
        }

        destination.Normalize( FN_NORMALIZE_FLAGS | wxPATH_NORM_ENV_VARS );

        if( original != destination )
            return libBuf.SaveAs( aFileName, &*pi, aReplacesOwnFile );

        // Files a save rewrites one at a time may change under it, so later saves always check
        libBuf.SetFileStamp( 0 );

        res = libBuf.SaveModifiedBuffers( aFileName, &*pi );

        try
        {
            pi->SaveLibrary( aFileName );
        }
        catch( ... )
        {
            // return false because something happened; the library was not successfully saved
            res = false;
        }

        // clear the deleted symbols buffer only if data is saved to the original file
        if( res )
        {
            // Delete symbols that were removed from the buffer before clearing the deleted list
            res = libBuf.RemoveDeletedSymbols( aFileName, &*pi );
            libBuf.ClearAddedAndDeletedBufferLists();
        }

        return res;
    }

    // Handle original library
    for( LIB_SYMBOL* symbol : getOriginalSymbols( aLibrary ) )
    {
        try
        {
            if( symbol->IsDerived() )
            {
                std::shared_ptr< LIB_SYMBOL > oldParent = symbol->GetParent().lock();

                wxCHECK_MSG( oldParent, false, wxString::Format( wxT( "Derived symbol '%s' found with undefined "
                                                                      "parent." ),
                                                                 symbol->GetName() ) );

                LIB_SYMBOL* libParent = pi->LoadSymbol( aFileName, oldParent->GetName(), &properties );

                if( !libParent )
                {
                    std::unique_ptr<LIB_SYMBOL> newParent = std::make_unique<LIB_SYMBOL>( *oldParent );
                    pi->SaveSymbol( aFileName, std::move( newParent ), &properties );

                    // We cannot use the old parent after handing it to the plugin, we
                    // must borrow a new copy from the plugin cache to reparent the derived symbol.
                    libParent = pi->LoadSymbol( aFileName, oldParent->GetName(), &properties );
                }
                else
                {
                    // Copy embedded files from the in-memory parent to the loaded parent
                    // This ensures that any embedded files added to the parent are preserved
                    //
                    // We do this manually rather than using the assignment operator to avoid
                    // potential ABI issues where the size of EMBEDDED_FILES differs between
                    // compilation units, potentially causing the assignment to overwrite
                    // members of LIB_SYMBOL (like m_me) that follow the EMBEDDED_FILES base.
                    libParent->ClearEmbeddedFiles();

                    for( const auto& [name, file] : oldParent->EmbeddedFileMap() )
                        libParent->AddFile( new EMBEDDED_FILES::EMBEDDED_FILE( *file ) );

                    libParent->SetAreFontsEmbedded( oldParent->GetAreFontsEmbedded() );
                    libParent->SetFileAddedCallback( oldParent->GetFileAddedCallback() );
                }

                std::unique_ptr<LIB_SYMBOL> newSymbol = std::make_unique<LIB_SYMBOL>( *symbol );
                newSymbol->SetParent( libParent );
                pi->SaveSymbol( aFileName, std::move( newSymbol ), &properties );
            }
            else if( !pi->LoadSymbol( aFileName, symbol->GetName(), &properties ) )
            {
                pi->SaveSymbol( aFileName, std::make_unique<LIB_SYMBOL>( *symbol ), &properties );
            }
        }
        catch( ... )
        {
            res = false;
            break;
        }
    }

    try
    {
        pi->SaveLibrary( aFileName );
    }
    catch( ... )
    {
        // return false because something happened; the library was not successfully saved
        res = false;
    }

    return res;
}


std::vector<wxString> SYMBOL_LIBRARY_MANAGER::SymbolsChangedOnDisk( const wxString& aLibrary,
                                                                   const wxString& aFileName,
                                                                   SCH_IO_MGR::SCH_FILE_T aFileType ) const
{
    auto it = m_libs.find( aLibrary );

    if( it == m_libs.end() )
        return {};

    return it->second.SymbolsChangedOnDisk( aFileName, aFileType );
}


bool SYMBOL_LIBRARY_MANAGER::IsLibraryModified( const wxString& aLibrary ) const
{
    auto it = m_libs.find( aLibrary );
    return it != m_libs.end() ? it->second.IsModified() : false;
}


bool SYMBOL_LIBRARY_MANAGER::IsLibraryModifiedBesides( const wxString& aLibrary, const wxString& aSymbolName ) const
{
    auto libIt = m_libs.find( aLibrary );

    if( libIt == m_libs.end() )
        return false;

    const LIB_BUFFER& buf = libIt->second;

    if( !buf.GetDeletedBuffers().empty() )
        return true;

    return std::ranges::any_of( buf.GetBuffers(),
                                [&]( const std::shared_ptr<SYMBOL_BUFFER>& aBuffer )
                                {
                                    return aBuffer->IsModified() && aBuffer->GetSymbol().GetName() != aSymbolName;
                                } );
}


bool SYMBOL_LIBRARY_MANAGER::IsSymbolModified( const wxString& aSymbolName, const wxString& aLibrary ) const
{
    auto libIt = m_libs.find( aLibrary );

    if( libIt == m_libs.end() )
        return false;

    const LIB_BUFFER&                    buf = libIt->second;
    const std::shared_ptr<SYMBOL_BUFFER> symbolBuf = buf.GetBuffer( aSymbolName );

    return symbolBuf ? symbolBuf->IsModified() : false;
}


void SYMBOL_LIBRARY_MANAGER::SetSymbolModified( const wxString& aSymbolName, const wxString& aLibrary )
{
    auto libIt = m_libs.find( aLibrary );

    if( libIt == m_libs.end() )
        return;

    const LIB_BUFFER&              buf = libIt->second;
    std::shared_ptr<SYMBOL_BUFFER> symbolBuf = buf.GetBuffer( aSymbolName );

    wxCHECK( symbolBuf, /* void */ );

    symbolBuf->GetScreen()->SetContentModified();
}


bool SYMBOL_LIBRARY_MANAGER::ClearLibraryModified( const wxString& aLibrary ) const
{
    auto libIt = m_libs.find( aLibrary );

    if( libIt == m_libs.end() )
        return false;

    for( const std::shared_ptr<SYMBOL_BUFFER>& symbolBuf : libIt->second.GetBuffers() )
    {
        SCH_SCREEN* screen = symbolBuf->GetScreen();

        if( screen )
            screen->SetContentModified( false );
    }

    return true;
}


bool SYMBOL_LIBRARY_MANAGER::IsLibraryReadOnly( const wxString& aLibrary ) const
{
    SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );
    return !adapter->IsSymbolLibWritable( aLibrary );
}


bool SYMBOL_LIBRARY_MANAGER::IsLibraryLoaded( const wxString& aLibrary ) const
{
    SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );
    return adapter->IsLibraryLoaded( aLibrary );
}


std::list<LIB_SYMBOL*> SYMBOL_LIBRARY_MANAGER::EnumerateSymbols( const wxString& aLibrary ) const
{
    std::list<LIB_SYMBOL*> ret;
    auto libIt = m_libs.find( aLibrary );

    if( libIt != m_libs.end() )
    {
        for( const std::shared_ptr<SYMBOL_BUFFER>& symbolBuf : libIt->second.GetBuffers() )
            ret.push_back( &symbolBuf->GetSymbol() );
    }
    else
    {
        SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );
        std::vector<LIB_SYMBOL*> symbols = adapter->GetSymbols( aLibrary );

        std::copy( symbols.begin(), symbols.end(), std::back_inserter( ret ) );
    }

    return ret;
}


LIB_SYMBOL* SYMBOL_LIBRARY_MANAGER::GetBufferedSymbol( const wxString& aSymbolName, const wxString& aLibrary )
{
    // try the library buffers first
    LIB_BUFFER& libBuf = getLibraryBuffer( aLibrary );
    LIB_SYMBOL* bufferedSymbol = libBuf.GetSymbol( aSymbolName );

    if( !bufferedSymbol ) // no buffer symbol found
    {
        SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );

        // create a copy of the symbol
        try
        {
            LIB_SYMBOL* symbol = adapter->LoadSymbol( aLibrary, aSymbolName );

            if( symbol == nullptr )
                THROW_IO_ERROR( _( "Symbol not found." ) );

            bufferedSymbol = libBuf.BufferLibrarySymbol( *symbol );
        }
        catch( const IO_ERROR& e )
        {
            wxString msg;

            msg.Printf( _( "Error loading symbol %s from library '%s'." ),
                        aSymbolName,
                        aLibrary );
            DisplayErrorMessage( &m_frame, msg, e.Problem() );
            bufferedSymbol = nullptr;
        }
    }

    return bufferedSymbol;
}


std::optional<SYMBOL_AVAILABILITY> SYMBOL_LIBRARY_MANAGER::BufferAvailability( const wxString& aSymbolName,
                                                                               const wxString& aLibrary ) const
{
    auto it = m_libs.find( aLibrary );

    if( it == m_libs.end() )
        return std::nullopt;

    return it->second.Availability( aSymbolName );
}


SYMBOL_AVAILABILITY SYMBOL_LIBRARY_MANAGER::SymbolAvailability( const wxString& aSymbolName,
                                                                const wxString& aLibrary ) const
{
    if( std::optional<SYMBOL_AVAILABILITY> buffered = BufferAvailability( aSymbolName, aLibrary ) )
        return *buffered;

    if( PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() )->SymbolExists( aLibrary, aSymbolName ) )
        return SYMBOL_AVAILABILITY::IN_LIBRARY;

    return SYMBOL_AVAILABILITY::MISSING;
}


SCH_SCREEN* SYMBOL_LIBRARY_MANAGER::GetScreen( const wxString& aSymbolName, const wxString& aLibrary )
{
    auto it = m_libs.find( aLibrary );
    wxCHECK( it != m_libs.end(), nullptr );

    LIB_BUFFER&                    buf = it->second;
    std::shared_ptr<SYMBOL_BUFFER> symbolBuf = buf.GetBuffer( aSymbolName );

    return symbolBuf ? symbolBuf->GetScreen() : nullptr;
}


SYMBOL_BUFFER* SYMBOL_LIBRARY_MANAGER::GetBuffer( const wxString& aSymbolName, const wxString& aLibrary )
{
    if( !LibraryExists( aLibrary ) )
        return nullptr;

    LIB_BUFFER& libBuf = getLibraryBuffer( aLibrary );

    // Buffers live as long as the manager, so the raw pointer dangles only if a caller outlives it.
    return libBuf.GetBuffer( aSymbolName ).get();
}


bool SYMBOL_LIBRARY_MANAGER::UpdateSymbol( LIB_SYMBOL* aSymbol, const wxString& aLibrary )
{
    LIB_BUFFER&                    libBuf = getLibraryBuffer( aLibrary );
    std::shared_ptr<SYMBOL_BUFFER> symbolBuf = libBuf.GetBuffer( aSymbol->GetName() );

    if( symbolBuf )     // Existing symbol.
    {
        LIB_SYMBOL& bufferedSymbol = symbolBuf->GetSymbol();

        // If we are coming from a different library, the library ID needs to be preserved
        const LIB_ID libId = bufferedSymbol.GetLibId();
        bufferedSymbol = *aSymbol;
        bufferedSymbol.SetLibId( libId );

        symbolBuf->GetScreen()->SetContentModified();
    }
    else                // New symbol
    {
        std::unique_ptr<LIB_SYMBOL> symbolCopy = std::make_unique<LIB_SYMBOL>( *aSymbol, nullptr );

        symbolCopy->SetLibId( LIB_ID( aLibrary, aSymbol->GetLibId().GetLibItemName() ) );

        std::unique_ptr<SCH_SCREEN> newScreen = std::make_unique<SCH_SCREEN>();
        newScreen->SetContentModified();

        libBuf.CreateBuffer( std::move( symbolCopy ), std::move( newScreen ), true );
    }

    return true;
}


bool SYMBOL_LIBRARY_MANAGER::UpdateSymbolAfterRename( LIB_SYMBOL* aSymbol, const wxString& aOldName,
                                                      const wxString& aLibrary )
{
    LIB_BUFFER&                    libBuf = getLibraryBuffer( aLibrary );
    std::shared_ptr<SYMBOL_BUFFER> symbolBuf = libBuf.GetBuffer( aOldName );

    wxCHECK( symbolBuf && aSymbol, false );

    libBuf.UpdateBuffer( *symbolBuf, *aSymbol );
    OnDataChanged();

    return true;
}


bool SYMBOL_LIBRARY_MANAGER::CanRevertSymbol( const LIB_ID& aId, bool aDropNeverSaved ) const
{
    auto                           it = m_libs.find( aId.GetLibNickname() );
    std::shared_ptr<SYMBOL_BUFFER> buf = it == m_libs.end() ? nullptr : it->second.GetBuffer( aId.GetLibItemName() );

    if( !buf || it->second.CanRevertBuffer( *buf, aDropNeverSaved ) )
        return true;

    wxLogWarning( _( "Symbol %s cannot be reverted without a conflict in the library." ),
                  UnescapeString( aId.GetLibItemName() ) );
    return false;
}


LIB_ID SYMBOL_LIBRARY_MANAGER::RevertSymbol( const LIB_ID& aIdToRevert, bool aDropNeverSaved )
{
    auto it = m_libs.find( aIdToRevert.GetLibNickname() );

    if( it == m_libs.end() )    // no items to flush
        return aIdToRevert;

    std::shared_ptr<SYMBOL_BUFFER> symbolBuf = it->second.GetBuffer( aIdToRevert.GetLibItemName() );
    wxCHECK( symbolBuf, aIdToRevert );

    const wxString name = it->second.RevertBuffer( *symbolBuf, aDropNeverSaved );
    OnDataChanged();

    return LIB_ID( aIdToRevert.GetLibNickname(), name );
}


bool SYMBOL_LIBRARY_MANAGER::RevertLibrary( const wxString& aLibrary )
{
    auto it = m_libs.find( aLibrary );

    if( it == m_libs.end() )    // nothing to reverse
        return false;

    m_libs.erase( it );
    OnDataChanged();

    return true;
}


bool SYMBOL_LIBRARY_MANAGER::RevertAll()
{
    bool retv = true;

    // Nothing to revert.
    if( GetHash() == 0 )
        return true;

    for( auto& [libName, libBuffer] : m_libs )
    {
        if( !libBuffer.IsModified() )
            continue;

        // A buffer could be modified and then deleted, so make sure it's replaced on the
        // active list first, and any previous changes can then be reverted below.
        libBuffer.RevertDeletedBuffers();

        for( const std::shared_ptr<SYMBOL_BUFFER>& buffer : libBuffer.GetBuffers() )
        {
            if( !buffer->IsModified() )
                continue;

            // Restore the buffer itself, since renames can pass its name to another buffer
            libBuffer.UpdateBuffer( *buffer, buffer->GetOriginal() );
            buffer->GetScreen()->SetContentModified( false );
        }

        libBuffer.RevertAddedBuffers();
    }

    OnDataChanged();
    return retv;
}


bool SYMBOL_LIBRARY_MANAGER::RemoveSymbol( const wxString& aSymbolName, const wxString& aLibrary )
{
    LIB_BUFFER&                    libBuf = getLibraryBuffer( aLibrary );
    std::shared_ptr<SYMBOL_BUFFER> symbolBuf = libBuf.GetBuffer( aSymbolName );
    wxCHECK( symbolBuf, false );

    bool retv = true;

    retv &= libBuf.DeleteBuffer( *symbolBuf );
    OnDataChanged();

    return retv;
}


LIB_SYMBOL* SYMBOL_LIBRARY_MANAGER::GetSymbol( const wxString& aSymbolName, const wxString& aLibrary ) const
{
    // Try the library buffers first
    auto libIt = m_libs.find( aLibrary );

    if( libIt != m_libs.end() )
    {
        LIB_SYMBOL* symbol = libIt->second.GetSymbol( aSymbolName );

        if( symbol )
            return symbol;
    }

    // Get the original symbol
    SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );
    LIB_SYMBOL* symbol = nullptr;

    try
    {
        symbol = adapter->LoadSymbol( aLibrary, aSymbolName );
    }
    catch( const IO_ERROR& e )
    {
        wxString msg;

        msg.Printf( _( "Cannot load symbol '%s' from library '%s'." ),
                    aSymbolName,
                    aLibrary );
        DisplayErrorMessage( &m_frame, msg, e.What() );
    }

    return symbol;
}


bool SYMBOL_LIBRARY_MANAGER::SymbolExists( const wxString& aSymbolName, const wxString& aLibrary ) const
{
    auto        libBufIt = m_libs.find( aLibrary );
    LIB_SYMBOL* symbol = nullptr;

    if( libBufIt != m_libs.end() )
        return libBufIt->second.GetBuffer( aSymbolName ) != nullptr;

    SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );

    try
    {
        symbol = adapter->LoadSymbol( aLibrary, aSymbolName );
    }
    catch( IO_ERROR& )
    {
        // checking if certain symbol exists, so its absence is perfectly fine
    }

    return symbol != nullptr;
}


bool SYMBOL_LIBRARY_MANAGER::SymbolNameInUse( const wxString& aName, const wxString& aLibrary )
{
    wxArrayString existing;

    // NB: GetSymbolNames() is mostly used for GUI stuff, so it returns unescaped names
    GetSymbolNames( aLibrary, existing );

    wxString unescapedName = UnescapeString( aName );

    for( wxString& candidate : existing )
    {
        if( candidate.CmpNoCase( unescapedName ) == 0 )
            return true;
    }

    return false;
}


bool SYMBOL_LIBRARY_MANAGER::LibraryExists( const wxString& aLibrary, bool aCheckEnabled ) const
{
    if( aLibrary.IsEmpty() )
        return false;

    if( m_libs.count( aLibrary ) > 0 )
        return true;

    SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );

    return adapter->HasLibrary( aLibrary, aCheckEnabled );
}


wxString SYMBOL_LIBRARY_MANAGER::GetUniqueLibraryName() const
{
    wxString name = "New_Library";

    if( !LibraryExists( name ) )
        return name;

    name += "_";

    for( unsigned int i = 0; i < std::numeric_limits<unsigned int>::max(); ++i )
    {
        if( !LibraryExists( name + wxString::Format( "%u", i ) ) )
            return name + wxString::Format( "%u", i );
    }

    wxFAIL;
    return wxEmptyString;
}


void SYMBOL_LIBRARY_MANAGER::GetSymbolNames( const wxString& aLibraryName, wxArrayString& aSymbolNames,
                                             SYMBOL_NAME_FILTER aFilter )
{
    LIB_BUFFER& libBuf = getLibraryBuffer( aLibraryName );

    libBuf.GetSymbolNames( aSymbolNames, aFilter );
}


size_t SYMBOL_LIBRARY_MANAGER::GetDerivedSymbolNames( const wxString& aSymbolName, const wxString& aLibraryName,
                                                      wxArrayString& aList )
{
    LIB_BUFFER& libBuf = getLibraryBuffer( aLibraryName );

    return libBuf.GetDerivedSymbolNames( aSymbolName, aList );
}


bool SYMBOL_LIBRARY_MANAGER::HasDerivedSymbols( const wxString& aSymbolName, const wxString& aLibraryName )
{
    LIB_BUFFER& libBuf = getLibraryBuffer( aLibraryName );

    return libBuf.HasDerivedSymbols( aSymbolName );
}


size_t SYMBOL_LIBRARY_MANAGER::GetLibraryCount() const
{
    SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );
    return adapter->GetLibraryNames().size();
}


wxString SYMBOL_LIBRARY_MANAGER::getLibraryName( const wxString& aFilePath )
{
    wxFileName fn( aFilePath );
    return fn.GetName();
}


bool SYMBOL_LIBRARY_MANAGER::addLibrary( const wxString& aFilePath, bool aCreate, LIBRARY_TABLE_SCOPE aScope )
{
    wxString libName = getLibraryName( aFilePath );
    wxCHECK( !LibraryExists( libName ), false );  // either create or add an existing one

    // try to use path normalized to an environmental variable or project path
    wxString relPath = NormalizePath( aFilePath, &Pgm().GetLocalEnvVariables(), &m_frame.Prj() );

    SCH_IO_MGR::SCH_FILE_T schFileType = SCH_IO_MGR::GuessPluginTypeFromLibPath( aFilePath, aCreate ? KICTL_CREATE
                                                                                                    : 0 );

    if( schFileType == SCH_IO_MGR::SCH_FILE_UNKNOWN )
        schFileType = SCH_IO_MGR::SCH_LEGACY;

    SYMBOL_LIBRARY_ADAPTER*       adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );
    LIBRARY_MANAGER&              manager = Pgm().GetLibraryManager();
    std::optional<LIBRARY_TABLE*> optTable = manager.Table( LIBRARY_TABLE_TYPE::SYMBOL, aScope );

    wxCHECK( optTable, false );
    LIBRARY_TABLE* table = optTable.value();

    try
    {
        bool               success = true;
        LIBRARY_TABLE_ROW& row = table->InsertRow();

        row.SetNickname( libName );
        row.SetURI( relPath );
        row.SetType( SCH_IO_MGR::ShowType( schFileType ) );

        table->Save().map_error(
                [&]( const LIBRARY_ERROR& aError )
                {
                    wxMessageBox( _( "Error saving library table:\n\n" ) + aError.message,
                                  _( "File Save Error" ), wxOK | wxICON_ERROR );
                    success = false;
                } );

        if( !success )
            return false;

        if( aCreate )
        {
            wxCHECK( schFileType != SCH_IO_MGR::SCH_FILE_T::SCH_LEGACY, false );

            if( !adapter->CreateLibrary( libName ) )
            {
                table->Rows().erase( table->Rows().end() - 1 );

                table->Save().map_error(
                        [&]( const LIBRARY_ERROR& aError )
                        {
                            wxMessageBox( _( "Error saving library table:\n\n" ) + aError.message,
                                          _( "File Save Error" ), wxOK | wxICON_ERROR );
                        } );

                return false;
            }
        }

        adapter->LoadOne( libName );
        OnDataChanged();
    }
    catch( const IO_ERROR& ioe )
    {
        DisplayError( nullptr, ioe.What() );
        return false;
    }

    return true;
}


std::set<LIB_SYMBOL*> SYMBOL_LIBRARY_MANAGER::getOriginalSymbols( const wxString& aLibrary )
{
    std::set<LIB_SYMBOL*> symbols;
    wxCHECK( LibraryExists( aLibrary ), symbols );

    SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() );

    // A library a table reload is still reading would be buffered empty, and waiting on the whole table stalls
    if( !adapter->IsLibraryLoaded( aLibrary ) )
        adapter->LoadOne( aLibrary );

    for( LIB_SYMBOL* symbol : adapter->GetSymbols( aLibrary ) )
        symbols.insert( symbol );

    return symbols;
}


LIB_BUFFER& SYMBOL_LIBRARY_MANAGER::getLibraryBuffer( const wxString& aLibrary )
{
    auto it = m_libs.find( aLibrary );

    if( it != m_libs.end() )
        return it->second;

    // The requested buffer does not exist yet, so create one
    auto ret = m_libs.emplace( aLibrary, LIB_BUFFER( aLibrary ) );
    LIB_BUFFER& buf = ret.first->second;

    const std::set<LIB_SYMBOL*> originals = getOriginalSymbols( aLibrary );
    buf.BufferOriginals( { originals.begin(), originals.end() } );

    // Taken before the plugin read the files, so a file rewritten since never matches it
    buf.SetFileStamp( PROJECT_SCH::SymbolLibAdapter( &m_frame.Prj() )->LoadedFileStamp( aLibrary ) );

    return buf;
}


bool SYMBOL_LIBRARY_MANAGER::UpdateLibraryBuffer( const wxString& aLibrary )
{
    try
    {
        m_libs.erase( aLibrary );
        getLibraryBuffer( aLibrary );
    }
    catch( const std::exception& e )
    {
        wxLogError( _( "Error updating library buffer: %s" ), e.what() );
        return false;
    }
    catch(...)
    {
        wxLogError( _( "Error updating library buffer." ) );
        return false;
    }

    getLibraryBuffer( aLibrary );

    return true;
}


std::set<wxString> SYMBOL_LIBRARY_MANAGER::GetBufferedLibraries() const
{
    std::set<wxString> libraries;

    for( const auto& [name, buffer] : m_libs )
        libraries.insert( name );

    return libraries;
}


std::vector<wxString> SYMBOL_LIBRARY_MANAGER::DropUnmodifiedBuffers( const std::set<wxString>& aLibraries )
{
    std::vector<wxString> dropped;

    for( auto it = m_libs.begin(); it != m_libs.end(); )
    {
        if( it->second.IsModified() || !aLibraries.contains( it->first ) )
        {
            ++it;
            continue;
        }

        dropped.push_back( it->first );
        it = m_libs.erase( it );
    }

    return dropped;
}


SYMBOL_BUFFER::SYMBOL_BUFFER( std::unique_ptr<LIB_SYMBOL> aSymbol, std::unique_ptr<SCH_SCREEN> aScreen ) :
        m_screen( std::move( aScreen ) ),
        m_symbol( std::move( aSymbol ) )
{
    wxASSERT( m_symbol );
    m_original = std::make_unique<LIB_SYMBOL>( *m_symbol );
    wxASSERT( m_original );
}


SYMBOL_BUFFER::~SYMBOL_BUFFER()
{
}


void SYMBOL_BUFFER::SetSymbol( std::unique_ptr<LIB_SYMBOL> aSymbol )
{
    wxCHECK( m_symbol != aSymbol, /* void */ );
    wxCHECK2( aSymbol, return );
    m_symbol = std::move( aSymbol );

    // If the symbol moves libraries then the original moves with it
    if( m_original->GetLibId().GetLibNickname() != m_symbol->GetLibId().GetLibNickname() )
    {
        m_original->SetLibId( LIB_ID( m_symbol->GetLibId().GetLibNickname(),
                                      m_original->GetLibId().GetLibItemName() ) );
    }
}


void SYMBOL_BUFFER::SetOriginal( std::unique_ptr<LIB_SYMBOL> aSymbol )
{
    wxCHECK( m_original != aSymbol, /* void */ );
    wxCHECK2( aSymbol, return );
    m_original = std::move( aSymbol );

    // The original is not allowed to have a different library than its symbol
    if( m_original->GetLibId().GetLibNickname() != m_symbol->GetLibId().GetLibNickname() )
    {
        m_original->SetLibId( LIB_ID( m_symbol->GetLibId().GetLibNickname(),
                                      m_original->GetLibId().GetLibItemName() ) );
    }
}


bool SYMBOL_BUFFER::IsModified() const
{
    return m_screen && m_screen->IsContentModified();
}


LIB_SYMBOL* LIB_BUFFER::GetSymbol( const wxString& aAlias ) const
{
    std::shared_ptr<SYMBOL_BUFFER> buf = GetBuffer( aAlias );

    if( !buf )
        return nullptr;

    return &buf->GetSymbol();
}


void LIB_BUFFER::BufferOriginals( std::vector<LIB_SYMBOL*> aOriginals )
{
    // A parent must be buffered before its derived symbols, which would otherwise buffer a second copy of it
    std::ranges::stable_sort( aOriginals, {}, &LIB_SYMBOL::GetInheritanceDepth );

    for( LIB_SYMBOL* symbol : aOriginals )
    {
        if( symbol->IsDerived() )
        {
            std::shared_ptr<LIB_SYMBOL> oldParent = symbol->GetParent().lock();

            wxCHECK_MSG( oldParent, /* void */, wxString::Format( "Derived symbol '%s' found with undefined parent.",
                                                                  symbol->GetName() ) );

            LIB_SYMBOL* libParent = GetSymbol( oldParent->GetName() );

            if( !libParent )
            {
                std::unique_ptr<LIB_SYMBOL> newParent = std::make_unique<LIB_SYMBOL>( *oldParent.get() );
                libParent = newParent.get();
                CreateBuffer( std::move( newParent ), std::make_unique<SCH_SCREEN>() );
            }

            std::unique_ptr<LIB_SYMBOL> newSymbol = std::make_unique<LIB_SYMBOL>( *symbol );
            newSymbol->SetParent( libParent );
            CreateBuffer( std::move( newSymbol ), std::make_unique<SCH_SCREEN>() );
        }
        else if( !GetSymbol( symbol->GetName() ) )
        {
            CreateBuffer( std::make_unique<LIB_SYMBOL>( *symbol ), std::make_unique<SCH_SCREEN>() );
        }
    }
}


bool LIB_BUFFER::CreateBuffer( std::unique_ptr<LIB_SYMBOL> aCopy, std::unique_ptr<SCH_SCREEN> aScreen, bool aNew )
{
    wxCHECK( aCopy, false );
    wxASSERT( aCopy->GetLib() == nullptr );

    // Set the parent library name,
    // otherwise it is empty as no library has been given as the owner during object construction
    LIB_ID libId = aCopy->GetLibId();
    libId.SetLibNickname( m_libName );
    aCopy->SetLibId( libId );

    std::shared_ptr<SYMBOL_BUFFER> symbolBuf = std::make_shared<SYMBOL_BUFFER>( std::move( aCopy ),
                                                                                std::move( aScreen ) );
    m_symbols.push_back( std::move( symbolBuf ) );

    if( aNew )
        m_added.push_back( m_symbols.back() );

    ++m_hash;

    return true;
}


bool LIB_BUFFER::UpdateBuffer( SYMBOL_BUFFER& aSymbolBuf, const LIB_SYMBOL& aCopy )
{
    LIB_SYMBOL& bufferedSymbol = aSymbolBuf.GetSymbol();

    bufferedSymbol = aCopy;

    // Children are looked up by recorded parent name, so a rename must reach them
    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : m_symbols )
    {
        LIB_SYMBOL& symbol = buf->GetSymbol();

        if( symbol.GetParent().lock().get() == &bufferedSymbol )
            symbol.SetParentName( bufferedSymbol.GetName() );
    }

    ++m_hash;

    return true;
}


bool LIB_BUFFER::DeleteBuffer( const SYMBOL_BUFFER& aSymbolBuf )
{
    const auto sameBufferPredicate =
            [&]( const std::shared_ptr<SYMBOL_BUFFER>& aBuf )
            {
                return aBuf.get() == &aSymbolBuf;
            };

    wxCHECK( std::any_of( m_symbols.begin(), m_symbols.end(), sameBufferPredicate ), false );

    bool retv = true;

    // Remove all derived symbols to prevent broken inheritance.
    if( HasDerivedSymbols( aSymbolBuf.GetSymbol().GetName() )
        && ( removeChildSymbols( aSymbolBuf ) == 0 ) )
    {
        retv = false;
    }

    // Erasing the children invalidated any earlier iterator into the deque
    auto symbolBufIt = std::find_if( m_symbols.begin(), m_symbols.end(), sameBufferPredicate );
    wxCHECK( symbolBufIt != m_symbols.end(), false );

    m_deleted.emplace_back( *symbolBufIt );
    m_symbols.erase( symbolBufIt );
    ++m_hash;

    return retv;
}


void LIB_BUFFER::RevertDeletedBuffers()
{
    for( std::shared_ptr<SYMBOL_BUFFER>& buffer : m_deleted )
        m_symbols.emplace_back( buffer );

    m_deleted.clear();
    ++m_hash;
}


void LIB_BUFFER::RevertAddedBuffers()
{
    std::erase_if( m_symbols,
                   [&]( const std::shared_ptr<SYMBOL_BUFFER>& item )
                   {
                       for( const std::shared_ptr<SYMBOL_BUFFER>& added : m_added )
                       {
                           if( added.get() == item.get() )
                               return true;
                       }

                       return false;
                   } );

    m_added.clear();
    ++m_hash;
}


wxString LIB_BUFFER::RevertBuffer( SYMBOL_BUFFER& aSymbolBuf, bool aDropNeverSaved )
{
    const auto sameBufferPredicate =
            [&]( const std::shared_ptr<SYMBOL_BUFFER>& aBuf )
            {
                return aBuf.get() == &aSymbolBuf;
            };

    auto addedIt = std::find_if( m_added.begin(), m_added.end(), sameBufferPredicate );

    if( aDropNeverSaved && canDropBuffer( aSymbolBuf ) )
    {
        std::erase_if( m_symbols, sameBufferPredicate );
        m_added.erase( addedIt );
        ++m_hash;

        return wxEmptyString;
    }

    std::vector<std::shared_ptr<SYMBOL_BUFFER>> undeleted;

    if( !findDeletedAncestors( aSymbolBuf, undeleted ) )
        return aSymbolBuf.GetSymbol().GetName();

    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : undeleted )
    {
        std::erase( m_deleted, buf );
        m_symbols.push_back( buf );
        ++m_hash;
    }

    LIB_SYMBOL original( aSymbolBuf.GetOriginal() );

    // The tree only shows a reverted rename once the hash changes
    if( original.GetName() != aSymbolBuf.GetSymbol().GetName() )
        UpdateBuffer( aSymbolBuf, original );
    else
        aSymbolBuf.GetSymbol() = original;

    // A never-saved symbol must stay modified, or no save would ever write it
    aSymbolBuf.GetScreen()->SetContentModified( addedIt != m_added.end() );

    return original.GetName();
}


bool LIB_BUFFER::canDropBuffer( const SYMBOL_BUFFER& aSymbolBuf ) const
{
    if( std::ranges::none_of( m_added,
                              [&]( const std::shared_ptr<SYMBOL_BUFFER>& aBuf )
                              {
                                  return aBuf.get() == &aSymbolBuf;
                              } )
        || HasDerivedSymbols( aSymbolBuf.GetSymbol().GetName() ) )
    {
        return false;
    }

    // Walk every parent link a revert of another symbol could restore, including those of the deleted ancestors
    // it undeletes, which a later revert takes back to their own saved parents. A path a refused revert would
    // need is walked too, since another revert can lift the refusal after the drop.
    std::set<const LIB_SYMBOL*>              visited;
    std::vector<std::shared_ptr<LIB_SYMBOL>> pending;

    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : m_symbols )
    {
        if( buf.get() != &aSymbolBuf )
            pending.push_back( buf->GetOriginal().GetParent().lock() );
    }

    while( !pending.empty() )
    {
        std::shared_ptr<LIB_SYMBOL> parent = std::move( pending.back() );
        pending.pop_back();

        if( !parent || !visited.insert( parent.get() ).second )
            continue;

        if( parent.get() == &aSymbolBuf.GetSymbol() )
            return false;

        pending.push_back( parent->GetParent().lock() );

        auto deletedIt = std::ranges::find_if( m_deleted,
                                               [&]( const std::shared_ptr<SYMBOL_BUFFER>& aBuf )
                                               {
                                                   return &aBuf->GetSymbol() == parent.get();
                                               } );

        if( deletedIt != m_deleted.end() )
            pending.push_back( ( *deletedIt )->GetOriginal().GetParent().lock() );
    }

    return true;
}


bool LIB_BUFFER::CanRevertBuffer( const SYMBOL_BUFFER& aSymbolBuf, bool aDropNeverSaved ) const
{
    std::vector<std::shared_ptr<SYMBOL_BUFFER>> deleted;
    return ( aDropNeverSaved && canDropBuffer( aSymbolBuf ) ) || findDeletedAncestors( aSymbolBuf, deleted );
}


bool LIB_BUFFER::findDeletedAncestors( const SYMBOL_BUFFER&                         aSymbolBuf,
                                       std::vector<std::shared_ptr<SYMBOL_BUFFER>>& aDeleted ) const
{
    // The names every buffer will have once aSymbolBuf is reverted, compared as SymbolNameInUse does
    std::set<wxString> names;

    const auto nameKey =
            []( const LIB_SYMBOL& aSymbol )
            {
                return UnescapeString( aSymbol.GetName() ).Lower();
            };

    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : m_symbols )
    {
        if( buf.get() != &aSymbolBuf )
            names.insert( nameKey( buf->GetSymbol() ) );
    }

    // A rename cannot revert to a name another symbol took since
    if( !names.insert( nameKey( aSymbolBuf.GetOriginal() ) ).second
        && aSymbolBuf.GetOriginal().GetName() != aSymbolBuf.GetSymbol().GetName() )
    {
        return false;
    }

    for( std::shared_ptr<LIB_SYMBOL> parent = aSymbolBuf.GetOriginal().GetParent().lock(); parent;
         parent = parent->GetParent().lock() )
    {
        if( parent.get() == &aSymbolBuf.GetSymbol() )
            return false;

        const auto holdsParent =
                [&]( const std::shared_ptr<SYMBOL_BUFFER>& aBuf )
                {
                    return &aBuf->GetSymbol() == parent.get();
                };

        auto deletedIt = std::ranges::find_if( m_deleted, holdsParent );

        if( deletedIt == m_deleted.end() )
            continue;

        if( !names.insert( nameKey( *parent ) ).second )
            return false;

        aDeleted.push_back( *deletedIt );
    }

    return true;
}


bool LIB_BUFFER::RemoveDeletedSymbols( const wxString& aFileName, SCH_IO* aPlugin ) const
{
    bool res = true;

    for( const std::shared_ptr<SYMBOL_BUFFER>& deletedBuf : m_deleted )
    {
        const wxString& name = deletedBuf->GetOriginal().GetName();

        // The file now holds the live symbol of that name
        if( !GetBuffer( name ) && !deleteSymbol( aPlugin, aFileName, name ) )
            res = false;
    }

    return res;
}


bool LIB_BUFFER::SaveModifiedBuffers( const wxString& aFileName, SCH_IO* aPlugin )
{
    // Skipped symbols rely on the plugin cache holding the file, and an empty cache would be saved over it
    if( wxFileName::FileExists( aFileName ) || wxFileName::DirExists( aFileName ) )
    {
        wxArrayString names;

        try
        {
            aPlugin->EnumerateSymbolLib( names, aFileName );
        }
        catch( const IO_ERROR& ioe )
        {
            wxLogError( _( "Error loading library '%s'." ) + wxS( "\n%s" ), aFileName, ioe.What() );
            return false;
        }
    }

    bool res = true;

    for( const std::shared_ptr<SYMBOL_BUFFER>& symbolBuf : m_symbols )
    {
        wxCHECK2( symbolBuf, continue );

        if( !symbolBuf->IsModified() )
            continue;

        // A symbol written here is no longer new, even if another symbol fails and the library save reports failure
        if( SaveBuffer( *symbolBuf, aFileName, aPlugin, true ) )
            std::erase( m_added, symbolBuf );
        else
            res = false;
    }

    return res;
}


bool LIB_BUFFER::SaveAs( const wxString& aFileName, SCH_IO* aPlugin, bool aReplacesOwnFile )
{
    // Only a packed file was confirmed as overwritten, and a folder may hold other libraries' symbols
    if( wxFileName::FileExists( aFileName ) )
    {
        wxArrayString existing;

        try
        {
            aPlugin->EnumerateSymbolLib( existing, aFileName );
        }
        catch( const IO_ERROR& ioe )
        {
            wxLogError( _( "Error loading library '%s'." ) + wxS( "\n%s" ), aFileName, ioe.What() );
            return false;
        }

        for( const wxString& name : existing )
        {
            if( !GetSymbol( name ) && !deleteSymbol( aPlugin, aFileName, name ) )
                return false;
        }
    }

    // A parent saved after its child replaces the cached child and orphans the grandchild linked to it
    std::deque<std::shared_ptr<SYMBOL_BUFFER>> symbols = m_symbols;

    std::ranges::stable_sort( symbols, {},
                              []( const std::shared_ptr<SYMBOL_BUFFER>& aBuf )
                              {
                                  return aBuf->GetSymbol().GetInheritanceDepth();
                              } );

    bool res = true;

    for( const std::shared_ptr<SYMBOL_BUFFER>& symbolBuf : symbols )
    {
        // Saving a buffer moves its original to what was written, which would drop a pending rename
        SYMBOL_BUFFER copy( std::make_unique<LIB_SYMBOL>( symbolBuf->GetSymbol() ) );

        if( !SaveBuffer( copy, aFileName, aPlugin, true ) )
            res = false;
        else if( aReplacesOwnFile )
            symbolBuf->SetOriginal( std::make_unique<LIB_SYMBOL>( symbolBuf->GetSymbol() ) );
    }

    try
    {
        aPlugin->SaveLibrary( aFileName );
    }
    catch( ... )
    {
        res = false;
    }

    return res;
}


/// The symbol as a save writes it, so two loads of the same text compare equal
static std::string savedText( const LIB_SYMBOL& aSymbol )
{
    LIB_SYMBOL       copy( aSymbol );
    STRING_FORMATTER formatter;

    SCH_IO_KICAD_SEXPR::FormatLibSymbol( &copy, formatter );
    return formatter.GetString();
}


LIB_BUFFER LIB_BUFFER::clone() const
{
    LIB_BUFFER                                                     copy( m_libName );
    std::map<const SYMBOL_BUFFER*, std::shared_ptr<SYMBOL_BUFFER>> twins;
    std::map<const LIB_SYMBOL*, LIB_SYMBOL*>                       symbols;

    auto twinOf = [&]( const std::shared_ptr<SYMBOL_BUFFER>& aBuf )
    {
        std::shared_ptr<SYMBOL_BUFFER>& twin = twins[aBuf.get()];

        if( !twin )
        {
            auto screen = std::make_unique<SCH_SCREEN>();

            if( aBuf->IsModified() )
                screen->SetContentModified();

            twin = std::make_shared<SYMBOL_BUFFER>( std::make_unique<LIB_SYMBOL>( aBuf->GetSymbol() ),
                                                    std::move( screen ) );
            twin->SetOriginal( std::make_unique<LIB_SYMBOL>( aBuf->GetOriginal() ) );
            symbols[&aBuf->GetSymbol()] = &twin->GetSymbol();
            symbols[&aBuf->GetOriginal()] = &twin->GetOriginal();
        }

        return twin;
    };

    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : m_symbols )
        copy.m_symbols.push_back( twinOf( buf ) );

    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : m_added )
        copy.m_added.push_back( twinOf( buf ) );

    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : m_deleted )
        copy.m_deleted.push_back( twinOf( buf ) );

    // The copies still link to parents in this buffer
    for( const auto& [buf, twin] : twins )
    {
        for( LIB_SYMBOL* symbol : { &twin->GetSymbol(), &twin->GetOriginal() } )
        {
            std::shared_ptr<LIB_SYMBOL> parent = symbol->GetParent().lock();

            if( parent && symbols.contains( parent.get() ) )
                symbol->SetParent( symbols[parent.get()] );
        }
    }

    return copy;
}


/// The files of the library at aPath, which for a folder are the symbol files directly inside it
static std::optional<std::vector<std::filesystem::path>> libraryFiles( const std::filesystem::path& aPath )
{
    namespace fs = std::filesystem;

    const wxString        ext = wxS( "." ) + wxString( FILEEXT::KiCadSymbolLibFileExtension );
    std::error_code       ec;
    std::vector<fs::path> files;

    if( fs::is_regular_file( aPath, ec ) )
        return std::vector<fs::path>{ aPath };

    for( fs::directory_iterator it( aPath, ec ), end; !ec && it != end; it.increment( ec ) )
    {
        if( FromFsPath( it->path().extension() ).IsSameAs( ext, false ) && it->is_regular_file( ec ) )
            files.push_back( it->path() );
    }

    if( ec )
        return std::nullopt;

    return files;
}


/// Every symbol of the library at aPath by name, as a save writes it
static std::map<wxString, std::string> readLibrary( SCH_IO& aPlugin, const wxString& aPath )
{
    std::vector<LIB_SYMBOL*>        symbols;
    std::map<wxString, std::string> texts;

    aPlugin.EnumerateSymbolLib( symbols, aPath );

    for( const LIB_SYMBOL* symbol : symbols )
        texts[symbol->GetName()] = savedText( *symbol );

    return texts;
}


std::vector<wxString> LIB_BUFFER::SymbolsChangedOnDisk( const wxString& aFileName,
                                                       SCH_IO_MGR::SCH_FILE_T aFileType ) const
{
    namespace fs = std::filesystem;

    std::vector<wxString> changed;

    if( !wxFileName::FileExists( aFileName ) && !wxFileName::DirExists( aFileName ) )
        return changed;

    // Files still as the buffer read them need no parse
    if( m_fileStamp && LIBRARY_MANAGER::FileStamp( aFileName ) == m_fileStamp )
        return changed;

    auto isAdded = [&]( const std::shared_ptr<SYMBOL_BUFFER>& aBuf )
    {
        return std::ranges::any_of( m_added,
                                    [&]( const std::shared_ptr<SYMBOL_BUFFER>& aAdded )
                                    {
                                        return aAdded.get() == aBuf.get();
                                    } );
    };

    auto bufferOf = [&]( const LIB_SYMBOL* aSymbol ) -> const SYMBOL_BUFFER*
    {
        for( const std::deque<std::shared_ptr<SYMBOL_BUFFER>>* buffers : { &m_symbols, &m_deleted } )
        {
            for( const std::shared_ptr<SYMBOL_BUFFER>& buf : *buffers )
            {
                if( &buf->GetSymbol() == aSymbol || &buf->GetOriginal() == aSymbol )
                    return buf.get();
            }
        }

        return nullptr;
    };

    // The whole library is buffered when it is read. An original derived symbol links to its parent's working
    // copy, which a rename changes, so it is written against the parent as read
    std::map<wxString, std::string> read;

    for( const std::deque<std::shared_ptr<SYMBOL_BUFFER>>* buffers : { &m_symbols, &m_deleted } )
    {
        for( const std::shared_ptr<SYMBOL_BUFFER>& buf : *buffers )
        {
            if( isAdded( buf ) )
                continue;

            LIB_SYMBOL original( buf->GetOriginal() );

            if( const SYMBOL_BUFFER* parent = bufferOf( buf->GetOriginal().GetParent().lock().get() ) )
                original.SetParent( &parent->GetOriginal() );

            read[original.GetName()] = savedText( original );
        }
    }

    auto textOf = []( const std::map<wxString, std::string>& aTexts, const wxString& aName )
    {
        auto it = aTexts.find( aName );
        return it != aTexts.end() ? std::optional<std::string>( it->second ) : std::nullopt;
    };

    try
    {
        IO_RELEASER<SCH_IO>             plugin( SCH_IO_MGR::FindPlugin( aFileType ) );
        std::map<wxString, std::string> onDisk = readLibrary( *plugin, aFileName );
        std::set<wxString>              pulled;

        for( const auto& [name, text] : onDisk )
        {
            if( textOf( read, name ) != text )
                pulled.insert( name );
        }

        for( const auto& [name, text] : read )
        {
            if( !onDisk.contains( name ) )
                pulled.insert( name );
        }

        if( pulled.empty() )
            return changed;

        // Run the save itself on a copy of the files as they are now, since a save rewrites more than the edits
        const fs::path   source = ToFsPath( aFileName ).lexically_normal();
        SCOPED_TEMP_PATH folder;

        auto save = [&]() -> std::optional<std::map<wxString, std::string>>
        {
            std::optional<std::vector<fs::path>> files = libraryFiles( source );

            if( !files || !folder.MakeDirectory( wxS( "kicad_symsave" ), 0700 ) )
                return std::nullopt;

            const fs::path  name = ( source.has_filename() ? source : source.parent_path() ).filename();
            const fs::path  copy = ToFsPath( folder.Path() ) / name;
            std::error_code ec;
            const bool      inFolder = fs::is_directory( source, ec );

            if( inFolder && !fs::create_directory( copy, ec ) )
                return std::nullopt;

            for( const fs::path& file : *files )
            {
                if( !fs::copy_file( file, inFolder ? copy / file.filename() : copy, ec ) )
                    return std::nullopt;
            }

            const wxString      path = FromFsPath( copy );
            LIB_BUFFER          twin = clone();
            IO_RELEASER<SCH_IO> sim( SCH_IO_MGR::FindPlugin( aFileType ) );

            if( !twin.SaveModifiedBuffers( path, &*sim ) || !twin.RemoveDeletedSymbols( path, &*sim ) )
                return std::nullopt;

            sim->SaveLibrary( path );

            IO_RELEASER<SCH_IO> reader( SCH_IO_MGR::FindPlugin( aFileType ) );
            return readLibrary( *reader, path );
        };

        std::optional<std::map<wxString, std::string>> saved;

        try
        {
            saved = save();
        }
        catch( const IO_ERROR& )
        {
        }

        // Without a save to compare with, any symbol that changed on disk may be written over
        if( !saved )
            return { pulled.begin(), pulled.end() };

        for( const wxString& name : pulled )
        {
            if( textOf( *saved, name ) != textOf( onDisk, name ) )
                changed.push_back( name );
        }
    }
    catch( const IO_ERROR& )
    {
        // The save reads the file again and reports why it cannot
    }

    return changed;
}


bool LIB_BUFFER::SaveBuffer( SYMBOL_BUFFER& aSymbolBuf, const wxString& aFileName, SCH_IO* aPlugin,
                             bool aBuffer )
{
    wxCHECK( !aFileName.IsEmpty(), false );

    auto logSaveError =
            [&aFileName]( const wxString& aSymbolName, const IO_ERROR& aError )
            {
                wxLogError( wxS( "%s\n%s" ),
                            wxString::Format( _( "Error saving symbol %s to library '%s'." ),
                                              UnescapeString( aSymbolName ), aFileName ),
                            aError.What() );
            };

    // Set properties to prevent saving the file on every symbol save.
    std::map<std::string, UTF8> properties;
    properties.emplace( SCH_IO_KICAD_LEGACY::PropBuffering, "" );

    LIB_SYMBOL& libSymbol = aSymbolBuf.GetSymbol();

    // Collect symbols that are *directly* derived from this symbol before renaming it
    wxArrayString derivedSymbols;

    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : m_symbols )
    {
        if( buf->GetSymbol().GetParentName() == libSymbol.GetName() )
            derivedSymbols.push_back( buf->GetSymbol().GetName() );
    }

    {
        LIB_SYMBOL&    originalSymbol = aSymbolBuf.GetOriginal();
        const wxString originalName = originalSymbol.GetName();

        // Delete the original symbol if the symbol name has been changed.
        if( libSymbol.GetName() != originalSymbol.GetName() )
        {
            const bool nameTaken = std::any_of( m_symbols.begin(), m_symbols.end(),
                                                [&]( const std::shared_ptr<SYMBOL_BUFFER>& aBuf )
                                                {
                                                    return aBuf->GetSymbol().GetName() == originalName;
                                                } );

            try
            {
                if( !nameTaken && aPlugin->LoadSymbol( aFileName, originalName ) )
                    aPlugin->DeleteSymbol( aFileName, originalName, &properties );
            }
            catch( const IO_ERROR& ioe )
            {
                logSaveError( originalName, ioe );
                return false;
            }
        }
    }

    if( libSymbol.IsDerived() )
    {
        std::unique_ptr<LIB_SYMBOL> newCachedSymbol = std::make_unique<LIB_SYMBOL>( libSymbol );
        std::shared_ptr<LIB_SYMBOL> bufferedParent = libSymbol.GetParent().lock();

        wxCHECK( bufferedParent, false );

        // A borrowed pointer to the cached parent symbol in the library.
        LIB_SYMBOL* cachedParent = nullptr;

        try
        {
            cachedParent = aPlugin->LoadSymbol( aFileName, bufferedParent->GetName() );
        }
        catch( const IO_ERROR& )
        {
            return false;
        }

        if( !cachedParent )
        {
            // The parent symbol does not exist in the library, so we need to save it first.

            std::unique_ptr<LIB_SYMBOL> newParent = std::make_unique<LIB_SYMBOL>( *bufferedParent );
            newCachedSymbol->SetParent( newParent.get() );

            const wxString cachedParentName = newParent->GetName();

            try
            {
                aPlugin->SaveSymbol( aFileName, std::move( newParent ), aBuffer ? &properties : nullptr );
            }
            catch( const IO_ERROR& ioe )
            {
                logSaveError( cachedParentName, ioe );
                return false;
            }

            const wxString newCachedSymbolName = newCachedSymbol->GetName();

            try
            {
                aPlugin->SaveSymbol( aFileName, std::move( newCachedSymbol ), aBuffer ? &properties : nullptr );
            }
            catch( const IO_ERROR& ioe )
            {
                logSaveError( newCachedSymbolName, ioe );
                return false;
            }

            // Link to the buffered parent, since a buffered copy may still link to one the source library owns
            LIB_SYMBOL* originalParent = GetSymbol( bufferedParent->GetName() );

            std::unique_ptr<LIB_SYMBOL> newSymbol = std::make_unique<LIB_SYMBOL>( libSymbol );
            newSymbol->SetParent( originalParent ? originalParent : bufferedParent.get() );
            aSymbolBuf.SetOriginal( std::move( newSymbol ) );
        }
        else
        {
            // Copy embedded files from the buffered parent to the cached parent
            // This ensures that any embedded files added to the parent are preserved
            //
            // We do this manually rather than using the assignment operator to avoid
            // potential ABI issues where the size of EMBEDDED_FILES differs between
            // compilation units, potentially causing the assignment to overwrite
            // members of LIB_SYMBOL (like m_me) that follow the EMBEDDED_FILES base.
            cachedParent->ClearEmbeddedFiles();

            for( const auto& [name, file] : bufferedParent->EmbeddedFileMap() )
                cachedParent->AddFile( new EMBEDDED_FILES::EMBEDDED_FILE( *file ) );

            cachedParent->SetAreFontsEmbedded( bufferedParent->GetAreFontsEmbedded() );
            cachedParent->SetFileAddedCallback( bufferedParent->GetFileAddedCallback() );

            newCachedSymbol->SetParent( cachedParent );

            const wxString newCachedSymbolName = newCachedSymbol->GetName();

            try
            {
                aPlugin->SaveSymbol( aFileName, std::move( newCachedSymbol ), aBuffer ? &properties : nullptr );
            }
            catch( const IO_ERROR& ioe )
            {
                logSaveError( newCachedSymbolName, ioe );
                return false;
            }

            std::shared_ptr<SYMBOL_BUFFER> originalBufferedParent = GetBuffer( bufferedParent->GetName() );
            wxCHECK( originalBufferedParent, false );

            std::unique_ptr<LIB_SYMBOL> newSymbol = std::make_unique<LIB_SYMBOL>( libSymbol );
            newSymbol->SetParent( &originalBufferedParent->GetSymbol() );
            aSymbolBuf.SetOriginal( std::move( newSymbol ) );
        }
    }
    else
    {
        std::unique_ptr<LIB_SYMBOL> newSymbol = std::make_unique<LIB_SYMBOL>( libSymbol );

        try
        {
            aPlugin->SaveSymbol( aFileName, std::move( newSymbol ), aBuffer ? &properties : nullptr );
        }
        catch( const IO_ERROR& ioe )
        {
            logSaveError( libSymbol.GetName(), ioe );
            return false;
        }

        aSymbolBuf.SetOriginal( std::make_unique<LIB_SYMBOL>( libSymbol ) );
    }

    bool res = true;

    // Reparent all symbols derived from the saved symbol.
    if( !derivedSymbols.IsEmpty() )
    {
        // The saved copy is owned by the plugin cache. Borrow it back to reparent the
        // derived symbols. The lookup cannot normally fail since it was just added.
        LIB_SYMBOL* parentSymbol = aPlugin->LoadSymbol( aFileName, libSymbol.GetName(), aBuffer ? &properties
                                                                                                : nullptr );

        wxCHECK_MSG( parentSymbol, false, wxS( "Failed to borrow the saved symbol back from the plugin cache." ) );

        // Save the derived symbols.
        for( const wxString& entry : derivedSymbols )
        {
            std::shared_ptr<SYMBOL_BUFFER> symbol = GetBuffer( entry );

            wxCHECK2( symbol, continue );

            std::unique_ptr<LIB_SYMBOL> derivedSymbol = std::make_unique<LIB_SYMBOL>( symbol->GetSymbol() );

            derivedSymbol->SetParent( parentSymbol );

            const wxString derivedSymbolName = derivedSymbol->GetName();

            try
            {
                aPlugin->SaveSymbol( aFileName, std::move( derivedSymbol ), aBuffer ? &properties : nullptr );
            }
            catch( const IO_ERROR& ioe )
            {
                logSaveError( derivedSymbolName, ioe );

                // Something went wrong, but try to save other derived symbols
                res = false;
            }
        }
    }

    ++m_hash;
    return res;
}


std::shared_ptr<SYMBOL_BUFFER> LIB_BUFFER::GetBuffer( const wxString& aSymbolName ) const
{
    for( std::shared_ptr<SYMBOL_BUFFER> entry : m_symbols )
    {
        if( entry->GetSymbol().GetName() == aSymbolName )
            return entry;
    }

    return std::shared_ptr<SYMBOL_BUFFER>( nullptr );
}


LIB_SYMBOL* LIB_BUFFER::BufferLibrarySymbol( const LIB_SYMBOL& aSymbol )
{
    LIB_SYMBOL* bufferedParent = nullptr;

    // Create parent symbols on demand so parent symbol can be set.
    if( aSymbol.IsDerived() )
    {
        std::shared_ptr<LIB_SYMBOL> parent = aSymbol.GetParent().lock();
        wxCHECK_MSG( parent, nullptr,
                     wxString::Format( "Derived symbol '%s' found with undefined parent.", aSymbol.GetName() ) );

        // Check if the parent symbol buffer has already be created.
        bufferedParent = GetSymbol( parent->GetName() );

        // A second buffer under a name a pending rename or delete took would be saved beside it
        if( !bufferedParent && Availability( parent->GetName() ) == SYMBOL_AVAILABILITY::RENAMED_OR_DELETED )
        {
            wxString msg = wxString::Format( _( "Symbol '%s' was renamed or deleted in the Symbol Editor." ),
                                             UnescapeString( parent->GetName() ) );

            msg << wxS( " " )
                << wxString::Format( _( "Save or revert library '%s' first." ), UnescapeString( m_libName ) );
            THROW_IO_ERROR( msg );
        }

        if( !bufferedParent )
        {
            std::unique_ptr<LIB_SYMBOL> newParent = std::make_unique<LIB_SYMBOL>( *parent );
            bufferedParent = newParent.get();
            CreateBuffer( std::move( newParent ), std::make_unique<SCH_SCREEN>() );
        }
    }

    std::unique_ptr<LIB_SYMBOL> newSymbol = std::make_unique<LIB_SYMBOL>( aSymbol );
    LIB_SYMBOL*                 bufferedSymbol = newSymbol.get();

    if( bufferedParent )
        newSymbol->SetParent( bufferedParent );

    CreateBuffer( std::move( newSymbol ), std::make_unique<SCH_SCREEN>() );
    return bufferedSymbol;
}


std::optional<SYMBOL_AVAILABILITY> LIB_BUFFER::Availability( const wxString& aName ) const
{
    if( GetBuffer( aName ) )
        return SYMBOL_AVAILABILITY::BUFFERED;

    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : m_symbols )
    {
        if( buf->GetOriginal().GetName() == aName )
            return SYMBOL_AVAILABILITY::RENAMED_OR_DELETED;
    }

    for( const std::shared_ptr<SYMBOL_BUFFER>& buf : m_deleted )
    {
        if( buf->GetOriginal().GetName() == aName || buf->GetSymbol().GetName() == aName )
            return SYMBOL_AVAILABILITY::RENAMED_OR_DELETED;
    }

    return std::nullopt;
}


bool LIB_BUFFER::HasDerivedSymbols( const wxString& aParentName ) const
{
    wxCHECK( !aParentName.IsEmpty(), false );

    for( const std::shared_ptr<SYMBOL_BUFFER>& entry : m_symbols )
    {
        if( entry->GetSymbol().GetParentName() == aParentName )
            return true;
    }

    return false;
}


void LIB_BUFFER::GetSymbolNames( wxArrayString& aSymbolNames, SYMBOL_NAME_FILTER aFilter )
{
    for( std::shared_ptr<SYMBOL_BUFFER>& entry : m_symbols )
    {
        const LIB_SYMBOL& symbol = entry->GetSymbol();

        if( ( symbol.IsDerived() && ( aFilter == SYMBOL_NAME_FILTER::ROOT_ONLY ) )
            || ( symbol.IsRoot() && ( aFilter == SYMBOL_NAME_FILTER::DERIVED_ONLY ) ) )
        {
            continue;
        }

        aSymbolNames.Add( UnescapeString( symbol.GetName() ) );
    }
}


size_t LIB_BUFFER::GetDerivedSymbolNames( const wxString& aSymbolName, wxArrayString& aList ) const
{
    wxCHECK( !aSymbolName.IsEmpty(), 0 );

    // Links resolve by parent name rather than by parent object, because a buffered child can
    // still point at an unbuffered copy of its parent
    std::unordered_map<wxString, std::vector<wxString>> derivedMap;

    // Resolve every parent link up front so the walk below is only map lookups
    for( const std::shared_ptr<SYMBOL_BUFFER>& entry : m_symbols )
    {
        const wxString parentName = entry->GetSymbol().GetParentName();

        if( !parentName.IsEmpty() )
            derivedMap[parentName].emplace_back( entry->GetSymbol().GetName() );
    }

    // Seeded with the query so that a name cycle in a corrupt library neither recurses forever nor
    // reports the root as its own descendant, which would have removeChildSymbols() delete it
    std::set<wxString> visited{ aSymbolName };

    // Assign to std::function to allow recursion
    const std::function<void( const wxString& )> getDerived =
            [&]( const wxString& aParentName )
            {
                auto it = derivedMap.find( aParentName );

                if( it != derivedMap.end() )
                {
                    for( const wxString& derivedName : it->second )
                    {
                        if( !visited.insert( derivedName ).second )
                            continue;

                        aList.Add( derivedName );

                        // Recurse to get symbols derived from this one
                        getDerived( derivedName );
                    }
                }
            };

    // A name that is not buffered simply has no children here
    getDerived( aSymbolName );

    return aList.GetCount();
}


int LIB_BUFFER::removeChildSymbols( const SYMBOL_BUFFER& aSymbolBuf )
{
    int                                                  cnt = 0;
    wxArrayString                                        derivedSymbolNames;
    std::deque<std::shared_ptr<SYMBOL_BUFFER>>::iterator it;

    if( GetDerivedSymbolNames( aSymbolBuf.GetSymbol().GetName(), derivedSymbolNames ) )
    {
        for( const wxString& symbolName : derivedSymbolNames )
        {
            it = std::find_if( m_symbols.begin(), m_symbols.end(),
                               [symbolName]( std::shared_ptr<SYMBOL_BUFFER>& buf )
                               {
                                   return buf->GetSymbol().GetName() == symbolName;
                               } );

            wxCHECK2( it != m_symbols.end(), continue );

            m_deleted.emplace_back( *it );
            m_symbols.erase( it );
            cnt += 1;
        }
    }

    return cnt;
}
