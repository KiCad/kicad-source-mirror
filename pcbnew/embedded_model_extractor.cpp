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

#include "embedded_model_extractor.h"

#include <3d_cache/model_substitution_helpers.h>
#include <board.h>
#include <board_commit.h>
#include <common.h>
#include <filename_resolver.h>
#include <footprint.h>
#include <gestfich.h>
#include <mmh3_hash.h>
#include <pcb_field.h>
#include <progress_reporter.h>
#include <wildcards_and_files_ext.h>

#include <algorithm>
#include <filesystem>
#include <optional>

#include <wx/file.h>
#include <wx/filename.h>
#include <wx/log.h>


namespace
{

const wxString& embedPrefix()
{
    static const wxString prefix = FILEEXT::KiCadUriPrefix + "://";
    return prefix;
}


// The name the resolver looks up for a link, empty when it is not embedded
wxString embeddedName( const wxString& aLink, const PROJECT* aProject )
{
    wxString expanded = FILENAME_RESOLVER::ExpandPath( aLink, aProject );

    return expanded.StartsWith( embedPrefix() ) ? expanded.Mid( embedPrefix().length() ) : wxString();
}


wxString stemOf( const wxString& aName )
{
    return aName.Contains( '.' ) ? aName.BeforeLast( '.' ) : aName;
}


wxString lowerExt( const wxString& aName )
{
    return aName.Contains( '.' ) ? aName.AfterLast( '.' ).Lower() : wxString();
}


bool isVrml( const wxString& aName )
{
    return lowerExt( aName ) == wxS( "wrl" ) || lowerExt( aName ) == wxS( "wrz" );
}


// STEP_PCB_MODEL::getModelLabel tries these next to a VRML model, in this order
const std::vector<wxString>& stepSubstitutes()
{
    static const std::vector<wxString> exts = { wxS( "stp" ),  wxS( "step" ),    wxS( "STP" ),    wxS( "STEP" ),
                                                wxS( "Stp" ),  wxS( "Step" ),    wxS( "stpz" ),   wxS( "stpZ" ),
                                                wxS( "STPZ" ), wxS( "step.gz" ), wxS( "stp.gz" ), wxS( "iges" ),
                                                wxS( "IGES" ), wxS( "igs" ),     wxS( "IGS" ) };
    return exts;
}


// Embedded substitutes match by exact extension
bool isStepSubstitute( const wxString& aName )
{
    const std::vector<wxString>& exts = stepSubstitutes();

    return aName.Contains( '.' ) && std::find( exts.begin(), exts.end(), aName.AfterLast( '.' ) ) != exts.end();
}


// The case-folded VRML stem a file on disk would stand in for, since a case-insensitive volume finds every
// spelling, or empty when the exporter never substitutes it
wxString substitutedStem( const wxString& aFileName )
{
    const wxString lower = aFileName.Lower();

    for( const wxString& ext : stepSubstitutes() )
    {
        if( lower.EndsWith( wxS( "." ) + ext.Lower() ) )
            return aFileName.Left( aFileName.length() - ext.length() - 1 );
    }

    return wxEmptyString;
}


wxString linkFileName( const wxString& aLink )
{
    return aLink.AfterLast( '/' ).AfterLast( '\\' );
}


wxString linkStem( const wxString& aLink )
{
    return linkFileName( aLink ).BeforeLast( '.' );
}


// The extension of a file name, both parts for a compressed STEP file so a suffix never lands between them
wxString fullExt( const wxString& aFileName )
{
    const wxString lower = aFileName.Lower();

    for( const wxString& ext : { wxString( wxS( "step.gz" ) ), wxString( wxS( "stp.gz" ) ) } )
    {
        if( lower.length() > ext.length() + 1 && lower.EndsWith( wxS( "." ) + ext ) )
            return aFileName.Right( ext.length() );
    }

    return wxFileName( aFileName ).GetExt();
}


// The file name only, so a crafted name cannot reach outside the destination
wxString targetStem( const wxString& aMemberName )
{
    const wxString name = wxFileName( aMemberName ).GetFullName();
    const wxString ext = fullExt( name );

    return ext.IsEmpty() ? name : name.Left( name.length() - ext.length() - 1 );
}


wxString targetName( const wxString& aMemberName, const wxString& aStem )
{
    const wxString ext = fullExt( wxFileName( aMemberName ).GetFullName() );

    return ext.IsEmpty() ? aStem : aStem + wxS( "." ) + ext;
}


// Hash of what a destination name holds or is claimed for in this run, empty when nothing is there
std::string heldHash( const wxString& aDir, const wxString& aName, const std::map<wxString, std::string>& aClaimed )
{
    if( auto claim = aClaimed.find( aName ); claim != aClaimed.end() )
        return claim->second;

    const wxFileName target( aDir, aName );
    std::string      hash;

    if( !wxFileName::Exists( target.GetFullPath(), wxFILE_EXISTS_ANY | wxFILE_EXISTS_NO_FOLLOW ) )
        return hash;

    // A link, a folder or anything unreadable counts as foreign
    if( target.Exists( wxFILE_EXISTS_SYMLINK ) || !target.FileExists()
        || EMBEDDED_FILES::ComputeFileHash( target, hash ) != EMBEDDED_FILES::RETURN_CODE::OK )
    {
        return "?";
    }

    return hash;
}


bool isTaken( const wxString& aDir, const wxString& aName, const std::map<wxString, std::string>& aClaimed )
{
    const wxString path = wxFileName( aDir, aName ).GetFullPath();

    return aClaimed.count( aName ) || wxFileName::Exists( path, wxFILE_EXISTS_ANY | wxFILE_EXISTS_NO_FOLLOW );
}


// Names in aDir or claimed there that start with aStem and a dot, in any case for case-insensitive volumes
// Empty when the folder cannot be listed, since then nothing there is known
std::optional<std::set<wxString>> namesWithStem( const wxString& aDir, const wxString& aStem,
                                                 const std::map<wxString, std::string>& aClaimed )
{
    const wxString     prefix = aStem.Lower() + wxS( "." );
    std::set<wxString> names;

    for( const auto& [name, hash] : aClaimed )
    {
        if( name.Lower().StartsWith( prefix ) )
            names.insert( name );
    }

    std::error_code ec;

    // A listing cut short could hide a file, so only a complete one counts
    for( std::filesystem::directory_iterator it( ToFsPath( aDir ), ec ), end; !ec && it != end; it.increment( ec ) )
    {
        const wxString name = FromFsPath( it->path().filename() );

        if( name.Lower().StartsWith( prefix ) )
            names.insert( name );
    }

    if( ec )
        return std::nullopt;

    return names;
}


} // namespace


bool EMBEDDED_MODEL_EXTRACTOR::LINKS::Needs( const wxString& aName ) const
{
    return names.count( aName ) || ( isStepSubstitute( aName ) && vrmlStems.count( stemOf( aName ) ) );
}


void EMBEDDED_MODEL_EXTRACTOR::CollectLinks( const FOOTPRINT& aFootprint, const PROJECT* aProject, LINKS& aLinks,
                                             const std::function<bool( const FP_3DMODEL& )>& aSkip )
{
    for( const FP_3DMODEL& model : aFootprint.Models() )
    {
        if( aSkip && aSkip( model ) )
            continue;

        if( wxString name = embeddedName( model.m_Filename, aProject ); !name.IsEmpty() )
        {
            aLinks.names.insert( name );

            // Its substitutes only where familyMembers() finds them
            if( isVrml( name ) && model.m_Filename.StartsWith( embedPrefix() ) )
                aLinks.vrmlStems.insert( linkStem( model.m_Filename ) );
        }
    }

    // A field can link an embedded file too, in any variant
    std::vector<wxString> texts;

    for( const PCB_FIELD* field : aFootprint.GetFields() )
        texts.push_back( field->GetText() );

    for( const auto& [variantName, variant] : aFootprint.GetVariants() )
    {
        for( const auto& [fieldName, value] : variant.GetFields() )
            texts.push_back( value );
    }

    // Expanded as the document opener expands them
    for( const wxString& text : texts )
    {
        if( wxString uri = ResolveUriByEnvVars( text, aProject ); uri.StartsWith( embedPrefix() ) )
            aLinks.names.insert( uri.Mid( embedPrefix().length() ) );
    }
}


bool EMBEDDED_MODEL_EXTRACTOR::HasEmbeddedModels( const BOARD& aBoard )
{
    for( const FOOTPRINT* fp : aBoard.Footprints() )
    {
        for( const FP_3DMODEL& model : fp->Models() )
        {
            if( !embeddedName( model.m_Filename, aBoard.GetProject() ).IsEmpty() )
                return true;
        }
    }

    return false;
}


EMBEDDED_MODEL_EXTRACTOR::EMBEDDED_MODEL_EXTRACTOR( BOARD* aBoard ) :
        m_board( aBoard ),
        m_extractedCount( 0 )
{
    plan();
}


void EMBEDDED_MODEL_EXTRACTOR::plan()
{
    m_families.clear();
    m_modelFamily.clear();
    m_externalNames.clear();
    m_vrmlStems.clear();

    std::map<std::vector<std::pair<EMBEDDED_FILES*, wxString>>, size_t> index;

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        for( const FP_3DMODEL& model : fp->Models() )
        {
            wxString name = embeddedName( model.m_Filename, m_board->GetProject() );

            if( name.IsEmpty() )
            {
                const wxString expanded = FILENAME_RESOLVER::ExpandPath( model.m_Filename, m_board->GetProject() );
                wxString       alias;
                wxString       relPath;

                // A relative or missing link is searched for in more places, and asking which links are missing
                // could wait on a model share that does not answer, so every link keeps its name
                m_externalNames.insert( linkFileName( expanded ).Lower() );

                if( FILENAME_RESOLVER::SplitAlias( expanded, alias, relPath ) )
                    m_externalNames.insert( linkFileName( relPath ).Lower() );

                // Opening the board relinks a missing VRML model to a STEP file of the same match stem
                if( MODEL_SUBSTITUTION::IsWrlExtension( model.m_Filename ) )
                    m_vrmlStems[MODEL_SUBSTITUTION::MatchStem( model.m_Filename )].insert( wxEmptyString );

                continue;
            }

            std::vector<MEMBER> members = familyMembers( fp, model.m_Filename, name );

            std::vector<std::pair<EMBEDDED_FILES*, wxString>> key;

            for( const MEMBER& member : members )
                key.emplace_back( member.store, member.name );

            auto [it, added] = index.emplace( key, m_families.size() );

            if( added )
            {
                FAMILY&                         family = m_families.emplace_back();
                std::map<wxString, std::string> sorted;

                for( const MEMBER& member : members )
                    sorted[member.name] = member.file ? member.file->data_hash : std::string();

                // Copies of one model in different stores write the same files, so they count as one owner
                for( const auto& [memberName, hash] : sorted )
                    family.owner += memberName + wxS( "\n" ) + wxString::FromUTF8( hash ) + wxS( "\n" );

                family.members = std::move( members );
            }

            m_modelFamily[&model] = it->second;

            // Whether an embedded VRML link will resolve on the next load is not known here, so only its own
            // family may put a STEP file under its match stem
            if( MODEL_SUBSTITUTION::IsWrlExtension( model.m_Filename ) )
                m_vrmlStems[MODEL_SUBSTITUTION::MatchStem( model.m_Filename )].insert( m_families[it->second].owner );
        }
    }
}


std::vector<EMBEDDED_MODEL_EXTRACTOR::MEMBER>
EMBEDDED_MODEL_EXTRACTOR::familyMembers( FOOTPRINT* aFootprint, const wxString& aLink, const wxString& aName ) const
{
    EMBEDDED_FILES*     boardStore = m_board->GetEmbeddedFiles();
    EMBEDDED_FILES*     fpStore = aFootprint->GetEmbeddedFiles();
    std::vector<MEMBER> members;

    // The 3D viewer stacks the footprint under the board and searches from the top
    if( boardStore->GetEmbeddedFile( aName ) )
        members.push_back( { boardStore, aName, boardStore->EmbeddedFileMap().at( aName ) } );
    else if( fpStore->GetEmbeddedFile( aName ) )
        members.push_back( { fpStore, aName, fpStore->EmbeddedFileMap().at( aName ) } );
    else
        return { { nullptr, aName, nullptr } };

    // EXPORTER_STEP offers embedded substitutes only for a literal embedded link, matched by its stem as written
    if( !isVrml( aName ) || !aLink.StartsWith( embedPrefix() ) )
        return members;

    const wxString     stem = linkStem( aLink );
    std::set<wxString> seen = { aName };

    for( EMBEDDED_FILES* store : { fpStore, boardStore } )
    {
        for( const auto& [name, file] : store->EmbeddedFileMap() )
        {
            if( stemOf( name ) == stem && isStepSubstitute( name ) && seen.insert( name ).second )
                members.push_back( { store, name, file } );
        }
    }

    return members;
}


void EMBEDDED_MODEL_EXTRACTOR::Extract( const wxString&                                   aDir,
                                        const std::function<wxString( const wxString& )>& aMakeLink,
                                        BOARD_COMMIT& aCommit, PROGRESS_REPORTER* aProgress )
{
    plan();
    m_extractedCount = 0;
    m_failedNames.clear();
    m_removedBoardFiles.clear();

    // Destination file name -> hash of the content it holds after this run
    std::map<wxString, std::string> claimed;

    if( aProgress )
        aProgress->SetMaxProgress( (int) m_families.size() );

    for( FAMILY& family : m_families )
    {
        if( aProgress )
        {
            aProgress->Report( family.members.front().name );

            if( !aProgress->KeepRefreshing() )
                break;
        }

        wxString placed = writeFamily( family, aDir, claimed );

        family.written = !placed.IsEmpty();

        if( family.written )
            family.link = aMakeLink( wxFileName( aDir, placed ).GetFullPath() );
        else
            m_failedNames.insert( family.members.front().name );

        if( aProgress )
            aProgress->AdvanceProgress();
    }

    relinkAndPrune( aCommit );
}


wxString EMBEDDED_MODEL_EXTRACTOR::writeFamily( const FAMILY& aFamily, const wxString& aDir,
                                                std::map<wxString, std::string>& aClaimed ) const
{
    for( const MEMBER& member : aFamily.members )
    {
        if( !member.file || member.file->data_hash.empty() || !member.file->Validate() )
            return wxEmptyString;
    }

    // Names count as well as bytes, since families with the same bytes under other names need other files
    MMH3_HASH familyHash( EMBEDDED_FILES::Seed() );
    familyHash.add( aFamily.owner.utf8_string() );

    const wxString mainStem = targetStem( aFamily.members.front().name );
    const wxString suffixed = mainStem + wxS( "_" ) + wxString( familyHash.digest().ToString().substr( 0, 8 ) );

    for( const wxString& stem : { mainStem, suffixed } )
    {
        if( stem.IsEmpty() || stem == wxS( "." ) || stem == wxS( ".." ) )
            continue;

        // Members whose target already holds the same bytes are reused, not written
        std::vector<bool> reuse;

        if( !placeable( aFamily, stem, aDir, aClaimed, reuse ) )
            continue;

        for( size_t ii = 0; ii < aFamily.members.size(); ++ii )
        {
            if( reuse[ii] )
                continue;

            const MEMBER&            member = aFamily.members[ii];
            const wxString           path = wxFileName( aDir, targetName( member.name, stem ) ).GetFullPath();
            const std::vector<char>& data = member.file->decompressedData;

            // Failures are reported once, as the names of the models that stayed embedded
            wxLogNull silence;
            wxFile    out;

            // Exclusive creation never overwrites a file that appeared since the check, and a failure deletes
            // nothing since another editor may already reuse the file
            if( !out.Create( path, false ) )
                return wxEmptyString;

            bool ok = out.Write( data.data(), data.size() ) == data.size();

            if( !out.Close() || !ok )
                return wxEmptyString;
        }

        for( const MEMBER& member : aFamily.members )
            aClaimed[targetName( member.name, stem )] = member.file->data_hash;

        return targetName( aFamily.members.front().name, stem );
    }

    return wxEmptyString;
}


bool EMBEDDED_MODEL_EXTRACTOR::placeable( const FAMILY& aFamily, const wxString& aStem, const wxString& aDir,
                                          const std::map<wxString, std::string>& aClaimed,
                                          std::vector<bool>&                     aReuse ) const
{
    const MEMBER&  main = aFamily.members.front();
    const wxString mainTarget = targetName( main.name, aStem );

    if( !isVrml( mainTarget ) )
    {
        const std::string held = heldHash( aDir, mainTarget, aClaimed );
        const wxString    vrmlStem = substitutedStem( mainTarget );

        aReuse = { !held.empty() };

        if( !held.empty() )
            return held == main.file->data_hash;

        if( shadowsOtherModel( aFamily, mainTarget ) )
            return false;

        // A new substitute beside a VRML file would change what that file exports as, and the probes catch
        // spellings a listing compares differently
        if( !vrmlStem.IsEmpty() )
        {
            std::optional<std::set<wxString>> present = namesWithStem( aDir, vrmlStem, aClaimed );

            if( !present )
                return false;

            for( const wxString& name : *present )
            {
                if( isVrml( name ) && stemOf( name ).IsSameAs( vrmlStem, false ) )
                    return false;
            }

            for( const wxChar* ext : { wxS( "wrl" ), wxS( "wrz" ), wxS( "WRL" ), wxS( "WRZ" ) } )
            {
                if( isTaken( aDir, vrmlStem + wxS( "." ) + ext, aClaimed ) )
                    return false;
            }
        }

        return true;
    }

    // A VRML model and its substitutes take a stem nothing else uses, or one holding exactly them, so the exporter
    // finds the same solids in the same order on disk as embedded
    std::set<wxString> targets;
    std::set<wxString> folded;

    for( const MEMBER& member : aFamily.members )
    {
        targets.insert( targetName( member.name, aStem ) );
        folded.insert( targetName( member.name, aStem ).Lower() );
    }

    // Spellings that differ only in case are one file on a case-insensitive volume
    if( folded.size() != targets.size() )
        return false;

    auto substituteOrder =
            [&]( bool aAnyCase )
            {
                std::vector<std::string> order;
                std::vector<bool>        taken( aFamily.members.size(), false );

                for( const wxString& ext : stepSubstitutes() )
                {
                    for( size_t ii = 1; ii < aFamily.members.size(); ++ii )
                    {
                        const wxString memberExt = aFamily.members[ii].name.AfterLast( '.' );

                        if( !taken[ii] && ( aAnyCase ? memberExt.IsSameAs( ext, false ) : memberExt == ext ) )
                        {
                            taken[ii] = true;
                            order.push_back( aFamily.members[ii].file->data_hash );
                            break;
                        }
                    }
                }

                return order;
            };

    // Embedded substitutes match by exact extension, a case-insensitive volume by any spelling
    if( substituteOrder( true ) != substituteOrder( false ) )
        return false;

    // The listing first, since it settles most stems without hashing anything
    const std::optional<std::set<wxString>> present = namesWithStem( aDir, aStem, aClaimed );

    if( !present || ( !present->empty() && *present != targets ) )
        return false;

    // What the exporter would open under each spelling must be absent or ours, whatever the listing says
    for( const wxString& ext : stepSubstitutes() )
    {
        const wxString name = aStem + wxS( "." ) + ext;

        if( !isTaken( aDir, name, aClaimed ) )
            continue;

        // Only a member of that extension can own it, so nothing else is hashed
        auto it = std::find_if( aFamily.members.begin() + 1, aFamily.members.end(),
                                [&]( const MEMBER& aMember )
                                {
                                    return aMember.name.AfterLast( '.' ).IsSameAs( ext, false );
                                } );

        if( it == aFamily.members.end() || heldHash( aDir, name, aClaimed ) != it->file->data_hash )
            return false;
    }

    aReuse.assign( aFamily.members.size(), !present->empty() );

    if( present->empty() )
    {
        return std::none_of( targets.begin(), targets.end(),
                             [&]( const wxString& aTarget )
                             {
                                 return shadowsOtherModel( aFamily, aTarget );
                             } );
    }

    for( const MEMBER& member : aFamily.members )
    {
        if( heldHash( aDir, targetName( member.name, aStem ), aClaimed ) != member.file->data_hash )
            return false;
    }

    return true;
}


bool EMBEDDED_MODEL_EXTRACTOR::shadowsOtherModel( const FAMILY& aFamily, const wxString& aTarget ) const
{
    // The resolver tries the project before the libraries, so a new file there can take over a relative link
    if( m_externalNames.count( aTarget.Lower() ) )
        return true;

    if( !MODEL_SUBSTITUTION::IsStepFamilyExtension( aTarget ) )
        return false;

    auto it = m_vrmlStems.find( MODEL_SUBSTITUTION::MatchStem( aTarget ) );

    return it != m_vrmlStems.end()
           && std::any_of( it->second.begin(), it->second.end(),
                           [&]( const wxString& aOwner )
                           {
                               return aOwner != aFamily.owner;
                           } );
}


void EMBEDDED_MODEL_EXTRACTOR::relinkAndPrune( BOARD_COMMIT& aCommit )
{
    // Name -> hashes of the payloads now on disk, so other bytes under that name are not ours
    std::map<wxString, std::set<std::string>> extracted;

    for( const FAMILY& family : m_families )
    {
        if( family.written )
        {
            for( const MEMBER& member : family.members )
                extracted[member.name].insert( member.file->data_hash );
        }
    }

    if( extracted.empty() )
        return;

    const PROJECT* project = m_board->GetProject();
    LINKS          boardLinks;

    auto relinked =
            [&]( const FP_3DMODEL& aModel )
            {
                auto it = m_modelFamily.find( &aModel );
                return it != m_modelFamily.end() && m_families[it->second].written;
            };

    auto unused =
            [&]( EMBEDDED_FILES* aStore, const LINKS& aLinks )
            {
                std::vector<wxString> names;

                for( const auto& [name, file] : aStore->EmbeddedFileMap() )
                {
                    auto it = extracted.find( name );

                    if( it != extracted.end() && it->second.count( file->data_hash ) && !aLinks.Needs( name ) )
                        names.push_back( name );
                }

                return names;
            };

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        LINKS links;
        CollectLinks( *fp, project, links, relinked );

        boardLinks.names.insert( links.names.begin(), links.names.end() );
        boardLinks.vrmlStems.insert( links.vrmlStems.begin(), links.vrmlStems.end() );

        const bool            relink = std::any_of( fp->Models().begin(), fp->Models().end(), relinked );
        std::vector<wxString> prune = unused( fp->GetEmbeddedFiles(), links );

        if( !relink && prune.empty() )
            continue;

        aCommit.Modify( fp );

        for( FP_3DMODEL& model : fp->Models() )
        {
            auto it = m_modelFamily.find( &model );

            if( it != m_modelFamily.end() && m_families[it->second].written )
            {
                model.m_Filename = m_families[it->second].link;
                m_extractedCount++;
            }
        }

        for( const wxString& name : prune )
            fp->GetEmbeddedFiles()->RemoveFile( name );
    }

    EMBEDDED_FILES* boardStore = m_board->GetEmbeddedFiles();

    for( const wxString& name : unused( boardStore, boardLinks ) )
    {
        m_removedBoardFiles.push_back( boardStore->EmbeddedFileMap().at( name ) );
        boardStore->RemoveFile( name );
    }
}
