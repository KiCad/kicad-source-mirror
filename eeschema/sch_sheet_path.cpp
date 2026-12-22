/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2017 Jean-Pierre Charras, jp.charras at wanadoo.fr
 * Copyright (C) 2011 Wayne Stambaugh <stambaughw@gmail.com>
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

#include <optional>
#include <set>
#include <tuple>

#include <refdes_utils.h>
#include <hash.h>
#include <sch_screen.h>
#include <sch_marker.h>
#include <sch_label.h>
#include <sch_shape.h>
#include <sch_rule_area.h>
#include <sch_sheet_path.h>
#include <sch_symbol.h>
#include <sch_sheet.h>
#include <schematic.h>
#include <string_utils.h>
#include <template_fieldnames.h>
#include <trace_helpers.h>

#include <wx/filename.h>
#include <wx/log.h>


/**
 * A singleton item of this class is returned for a weak reference that no longer exists.
 *
 * Its sole purpose is to flag the item as having been deleted.
 */
class DELETED_SHEET_ITEM : public SCH_ITEM
{
public:
    DELETED_SHEET_ITEM() :
        SCH_ITEM( nullptr, NOT_USED )
    {}

    wxString GetItemDescription( UNITS_PROVIDER* aUnitsProvider, bool aFull ) const override
    {
        return _( "(Deleted Item)" );
    }

    wxString GetClass() const override
    {
        return wxT( "DELETED_SHEET_ITEM" );
    }

    static DELETED_SHEET_ITEM* GetInstance()
    {
        static DELETED_SHEET_ITEM* item = nullptr;

        if( !item )
            item = new DELETED_SHEET_ITEM();

        return item;
    }

    // pure virtuals:
    void SetPosition( const VECTOR2I& ) override {}
    void Move( const VECTOR2I& aMoveVector ) override {}
    void MirrorHorizontally( int aCenter ) override {}
    void MirrorVertically( int aCenter ) override {}
    void Rotate( const VECTOR2I& aCenter, bool aRotateCCW ) override {}

    double Similarity( const SCH_ITEM& aOther ) const override
    {
        return 0.0;
    }

    bool operator==( const SCH_ITEM& aOther ) const override
    {
        return false;
    }

#if defined(DEBUG)
    void Show( int , std::ostream&  ) const override {}
#endif
};


void SCH_SYMBOL_VARIANT::InitializeAttributes( const SCH_SYMBOL& aSymbol )
{
    m_DNP = aSymbol.GetDNP();
    m_ExcludedFromBOM = aSymbol.GetExcludedFromBOM();
    m_ExcludedFromSim = aSymbol.GetExcludedFromSim();
    m_ExcludedFromBoard = aSymbol.GetExcludedFromBoard();
    m_ExcludedFromPosFiles = aSymbol.GetExcludedFromPosFiles();

    // Snapshot the base pin-map override so a variant created for an unrelated attribute does not
    // mask the base override on read (issue #2282).
    m_PinMapOverride = aSymbol.GetPinMapOverride();
}


bool SCH_SYMBOL_VARIANT::HasDifferentials( const SCH_SYMBOL& aSymbol ) const
{
    return m_DNP != aSymbol.GetDNP() || m_ExcludedFromBOM != aSymbol.GetExcludedFromBOM()
           || m_ExcludedFromSim != aSymbol.GetExcludedFromSim() || m_ExcludedFromBoard != aSymbol.GetExcludedFromBoard()
           || m_ExcludedFromPosFiles != aSymbol.GetExcludedFromPosFiles() || !m_Fields.empty()
           || !m_PinMapOverride.IsDefault() || m_SymbolOverride.has_value();
}


void SCH_SHEET_VARIANT::InitializeAttributes( const SCH_SHEET& aSheet )
{
    m_DNP = aSheet.GetDNP();
    m_ExcludedFromBOM = aSheet.GetExcludedFromBOM();
    m_ExcludedFromSim = aSheet.GetExcludedFromSim();
    m_ExcludedFromBoard = aSheet.GetExcludedFromBoard();
    m_ExcludedFromPosFiles = false;  // Sheets don't have position files exclusion
}


bool SCH_SHEET_VARIANT::HasDifferentials( const SCH_SHEET& aSheet ) const
{
    return m_DNP != aSheet.GetDNP() || m_ExcludedFromBOM != aSheet.GetExcludedFromBOM()
           || m_ExcludedFromSim != aSheet.GetExcludedFromSim() || !m_Fields.empty();
}


namespace std
{
    size_t hash<SCH_SHEET_PATH>::operator()( const SCH_SHEET_PATH& path ) const
    {
        return path.GetCurrentHash();
    }
}


static bool stripRefSuffix( wxString& aRef, const wxString& aSuffix )
{
    if( aSuffix.IsEmpty() || aRef.length() <= aSuffix.length() || !aRef.EndsWith( aSuffix )
        || aRef.EndsWith( wxS( "?" ) ) )
    {
        return false;
    }

    aRef.RemoveLast( aSuffix.length() );
    return true;
}


SCH_SHEET_PATH::SCH_SHEET_PATH()
{
    m_virtualPageNumber = 1;
    m_current_hash = 0;
}


SCH_SHEET_PATH::SCH_SHEET_PATH( const SCH_SHEET_PATH& aOther )
{
    initFromOther( aOther );
}


SCH_SHEET_PATH& SCH_SHEET_PATH::operator=( const SCH_SHEET_PATH& aOther )
{
    initFromOther( aOther );
    return *this;
}


// Move assignment operator
SCH_SHEET_PATH& SCH_SHEET_PATH::operator=( SCH_SHEET_PATH&& aOther )
{
    m_sheets = std::move( aOther.m_sheets );

    m_virtualPageNumber  = aOther.m_virtualPageNumber;
    m_current_hash       = aOther.m_current_hash;
    m_cached_page_number = aOther.m_cached_page_number;
    m_path               = std::move( aOther.m_path );

    m_recursion_test_cache = std::move( aOther.m_recursion_test_cache );

    return *this;
}


void SCH_SHEET_PATH::Swap( SCH_SHEET_PATH& aOther ) noexcept
{
    m_sheets.swap( aOther.m_sheets );
    std::swap( m_virtualPageNumber, aOther.m_virtualPageNumber );
    std::swap( m_current_hash, aOther.m_current_hash );
    m_cached_page_number.swap( aOther.m_cached_page_number );
    m_path.swap( aOther.m_path );
    m_recursion_test_cache.swap( aOther.m_recursion_test_cache );
}


SCH_SHEET_PATH SCH_SHEET_PATH::operator+( const SCH_SHEET_PATH& aOther )
{
    SCH_SHEET_PATH retv = *this;

    size_t size = aOther.size();

    for( size_t i = 0; i < size; i++ )
        retv.push_back( aOther.at( i ) );

    return retv;
}


void SCH_SHEET_PATH::initFromOther( const SCH_SHEET_PATH& aOther )
{
    m_sheets             = aOther.m_sheets;
    m_virtualPageNumber  = aOther.m_virtualPageNumber;
    m_current_hash       = aOther.m_current_hash;
    m_cached_page_number = aOther.m_cached_page_number;
    m_path               = aOther.m_path;

    // Note: don't copy m_recursion_test_cache as it is slow and we want std::vector<SCH_SHEET_PATH>
    // to be very fast to construct for use in the connectivity algorithm.
    m_recursion_test_cache.clear();
}


void SCH_SHEET_PATH::push_back( SCH_SHEET* aSheet )
{
    m_sheets.push_back( aSheet );

    // hash_combine folds sequentially and the path only ever grows at the end, so extend both
    // instead of walking the whole list again.  Hierarchy walks push and pop constantly.
    hash_combine( m_current_hash, aSheet->m_Uuid.Hash() );

    // A virtual root carries the nil UUID and does not belong in the path
    if( m_sheets.size() > 1 || aSheet->m_Uuid != niluuid )
        m_path.push_back( aSheet->m_Uuid );
}


void SCH_SHEET_PATH::Rehash()
{
    m_current_hash = 0;

    // Keep the path built here rather than lazily in Path().  Path() is called from the parallel
    // connectivity workers on sheet paths they share, and a lazy fill races.  Retains capacity, so
    // the repeated push_back/pop_back of a hierarchy walk does not reallocate.
    m_path.clear();

    for( SCH_SHEET* sheet : m_sheets )
        hash_combine( m_current_hash, sheet->m_Uuid.Hash() );

    if( m_sheets.empty() )
        return;

    m_path.reserve( m_sheets.size() );

    // A virtual root carries the nil UUID and does not belong in the path
    if( m_sheets[0]->m_Uuid != niluuid )
        m_path.push_back( m_sheets[0]->m_Uuid );

    for( size_t i = 1; i < m_sheets.size(); i++ )
        m_path.push_back( m_sheets[i]->m_Uuid );
}


int SCH_SHEET_PATH::Cmp( const SCH_SHEET_PATH& aSheetPathToTest ) const
{
    if( size() > aSheetPathToTest.size() )
        return 1;

    if( size() < aSheetPathToTest.size() )
        return -1;

    // otherwise, same number of sheets.
    for( unsigned i = 0; i < size(); i++ )
    {
        if( at( i )->m_Uuid < aSheetPathToTest.at( i )->m_Uuid )
            return -1;

        if( at( i )->m_Uuid != aSheetPathToTest.at( i )->m_Uuid )
            return 1;
    }

    return 0;
}


int SCH_SHEET_PATH::ComparePageNum( const SCH_SHEET_PATH& aSheetPathToTest ) const
{
    wxString pageA = this->GetPageNumber();
    wxString pageB = aSheetPathToTest.GetPageNumber();

    int pageNumComp = SCH_SHEET::ComparePageNum( pageA, pageB );

    if( pageNumComp == 0 )
    {
        int virtualPageA = GetVirtualPageNumber();
        int virtualPageB = aSheetPathToTest.GetVirtualPageNumber();

        if( virtualPageA > virtualPageB )
            pageNumComp = 1;
        else if( virtualPageA < virtualPageB )
            pageNumComp = -1;
    }

    return pageNumComp;
}


bool SCH_SHEET_PATH::IsContainedWithin( const SCH_SHEET_PATH& aSheetPathToTest ) const
{
    if( aSheetPathToTest.size() > size() )
        return false;

    for( size_t i = 0; i < aSheetPathToTest.size(); ++i )
    {
        if( at( i )->m_Uuid != aSheetPathToTest.at( i )->m_Uuid )
        {
            wxLogTrace( traceSchSheetPaths, "Sheet path '%s' is not within path '%s'.",
                        aSheetPathToTest.Path().AsString(), Path().AsString() );

            return false;
        }
    }

    wxLogTrace( traceSchSheetPaths, "Sheet path '%s' is within path '%s'.",
                aSheetPathToTest.Path().AsString(), Path().AsString() );

    return true;
}


SCH_SHEET* SCH_SHEET_PATH::Last() const
{
    if( !empty() )
        return m_sheets.back();

    return nullptr;
}


SCH_SCREEN* SCH_SHEET_PATH::LastScreen()
{
    SCH_SHEET* lastSheet = Last();

    if( lastSheet )
        return lastSheet->GetScreen();

    return nullptr;
}


SCH_SCREEN* SCH_SHEET_PATH::LastScreen() const
{
    SCH_SHEET* lastSheet = Last();

    if( lastSheet )
        return lastSheet->GetScreen();

    return nullptr;
}


bool SCH_SHEET_PATH::GetExcludedFromSim() const
{
    for( SCH_SHEET* sheet : m_sheets )
    {
        if( sheet->ResolveExcludedFromSim() )
            return true;
    }

    return false;
}


bool SCH_SHEET_PATH::GetExcludedFromSim( const wxString& aVariantName ) const
{
    if( aVariantName.IsEmpty() )
        return GetExcludedFromSim();

    SCH_SHEET_PATH copy = *this;

    while( !copy.empty() )
    {
        SCH_SHEET* sheet = copy.Last();
        copy.pop_back();

        if( sheet->ResolveExcludedFromSim( &copy, aVariantName ) )
            return true;
    }

    return false;
}


bool SCH_SHEET_PATH::GetExcludedFromBOM() const
{
    for( SCH_SHEET* sheet : m_sheets )
    {
        if( sheet->ResolveExcludedFromBOM() )
            return true;
    }

    return false;
}


bool SCH_SHEET_PATH::GetExcludedFromBOM( const wxString& aVariantName ) const
{
    if( aVariantName.IsEmpty() )
        return GetExcludedFromBOM();

    SCH_SHEET_PATH copy = *this;

    while( !copy.empty() )
    {
        SCH_SHEET* sheet = copy.Last();
        copy.pop_back();

        if( sheet->ResolveExcludedFromBOM( &copy, aVariantName ) )
            return true;
    }

    return false;
}


bool SCH_SHEET_PATH::GetExcludedFromBoard() const
{
    for( SCH_SHEET* sheet : m_sheets )
    {
        if( sheet->ResolveExcludedFromBoard() )
            return true;
    }

    return false;
}


bool SCH_SHEET_PATH::GetExcludedFromBoard( const wxString& aVariantName ) const
{
    if( aVariantName.IsEmpty() )
        return GetExcludedFromBoard();

    SCH_SHEET_PATH copy = *this;

    while( !copy.empty() )
    {
        SCH_SHEET* sheet = copy.Last();
        copy.pop_back();

        if( sheet->ResolveExcludedFromBoard( &copy, aVariantName ) )
            return true;
    }

    return false;
}


bool SCH_SHEET_PATH::GetDNP() const
{
    for( SCH_SHEET* sheet : m_sheets )
    {
        if( sheet->ResolveDNP() )
            return true;
    }

    return false;
}


bool SCH_SHEET_PATH::GetDNP( const wxString& aVariantName ) const
{
    if( aVariantName.IsEmpty() )
        return GetDNP();

    SCH_SHEET_PATH copy = *this;

    while( !copy.empty() )
    {
        SCH_SHEET* sheet = copy.Last();
        copy.pop_back();

        if( sheet->ResolveDNP( &copy, aVariantName ) )
            return true;
    }

    return false;
}


wxString SCH_SHEET_PATH::PathAsString() const
{
    wxString s;

    s = wxT( "/" );     // This is the root path

    // Start at 1 to avoid the root sheet, which does not need to be added to the path.
    // Its timestamp changes anyway.
    for( unsigned i = 1; i < size(); i++ )
        s += at( i )->m_Uuid.AsString() + "/";

    return s;
}


KIID_PATH SCH_SHEET_PATH::Path() const
{
    return m_path;
}


wxString SCH_SHEET_PATH::ComposeRefSuffix() const
{
    wxString       suffix;
    SCH_SHEET_PATH parentPath;

    for( SCH_SHEET* sheet : m_sheets )
    {
        if( !sheet->IsVirtualRootSheet() )
            suffix << sheet->GetRefSuffix( parentPath );

        parentPath.push_back( sheet );
    }

    return suffix;
}


wxString SCH_SHEET_PATH::PathHumanReadable( bool aUseShortRootName,
                                            bool aStripTrailingSeparator,
                                            bool aEscapeSheetNames ) const
{
    wxString s;

    // Determine the starting index - skip virtual root if present
    size_t startIdx = 0;

    if( !empty() && at( 0 )->IsVirtualRootSheet() )
        startIdx = 1;

    if( aUseShortRootName )
    {
        s = wxS( "/" ); // Use only the short name in netlists
    }
    else
    {
        wxString fileName;

        if( size() > startIdx && at( startIdx )->GetScreen() )
            fileName = at( startIdx )->GetScreen()->GetFileName();

        wxFileName fn = fileName;

        s = fn.GetName() + wxS( "/" );
    }

    // When the schematic has multiple top-level sheets, the top-level sheet
    // belongs in the path: otherwise sibling top-level sheets collapse to the
    // same prefix (just "/") and local labels with identical text on different
    // top-level sheets end up sharing a net.
    size_t loopStart = startIdx + 1;

    if( aUseShortRootName && size() > startIdx )
    {
        SCH_SHEET* first = at( startIdx );
        SCHEMATIC* schem = first ? first->Schematic() : nullptr;

        if( schem && schem->GetTopLevelSheets().size() > 1 && first->IsTopLevelSheet() )
            loopStart = startIdx;
    }

    SCH_SHEET_PATH parentPath;

    for( size_t i = 0; i < loopStart && i < size(); ++i )
        parentPath.push_back( at( i ) );

    for( unsigned i = loopStart; i < size(); i++ )
    {
        wxString sheetName = at( i )->GetField( FIELD_T::SHEET_NAME )->GetShownText( &parentPath, FOR_GUI );
        parentPath.push_back( at( i ) );

        if( aEscapeSheetNames )
            sheetName = EscapeString( sheetName, CTX_NETNAME );

        s << sheetName << wxS( "/" );
    }

    if( aStripTrailingSeparator && s.EndsWith( "/" ) )
        s = s.Left( s.length() - 1 );

    return s;
}


void SCH_SHEET_PATH::UpdateAllScreenReferences() const
{
    std::vector<SCH_ITEM*> items;

    std::copy_if( LastScreen()->Items().begin(), LastScreen()->Items().end(),
                  std::back_inserter( items ),
            []( SCH_ITEM* aItem )
            {
                return ( aItem->Type() == SCH_SYMBOL_T
                        || aItem->Type() == SCH_GLOBAL_LABEL_T
                        || aItem->Type() == SCH_SHAPE_T );
            } );

    for( SCH_ITEM* item : items )
    {
        if( item->Type() == SCH_SYMBOL_T )
        {
            SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

            // GetBaseRef() and GetUnitSelection() are O(1) via the symbol's instance path index.
            // Bypass SCH_FIELD::SetText so a display refresh does not invalidate connectivity
            SCH_FIELD* reference = symbol->GetField( FIELD_T::REFERENCE );
            reference->EDA_TEXT::SetText( symbol->GetBaseRef( this ).Strip( wxString::both ) );
            symbol->SetUnit( symbol->GetUnitSelection( this ) );
            LastScreen()->UpdateDisplayBounds( item );
        }
        else if( item->Type() == SCH_GLOBAL_LABEL_T )
        {
            SCH_GLOBALLABEL* label = static_cast<SCH_GLOBALLABEL*>( item );

            if( label->GetFields().size() > 0 ) // Possible when reading a legacy .sch schematic
            {
                SCH_FIELD* intersheetRefs = label->GetField( FIELD_T::INTERSHEET_REFS );

                // Fixup for legacy files which didn't store a position for the intersheet refs
                // unless they were shown.
                if( intersheetRefs->GetPosition() == VECTOR2I() && !intersheetRefs->IsVisible() )
                    label->AutoplaceFields( LastScreen(), AUTOPLACE_AUTO );

                intersheetRefs->SetVisible( label->Schematic()->Settings().m_IntersheetRefsShow );
                LastScreen()->UpdateDisplayBounds( intersheetRefs );
            }
        }
        else if( item->Type() == SCH_SHAPE_T )
        {
            SCH_SHAPE* shape = static_cast<SCH_SHAPE*>( item );
            shape->UpdateHatching();
        }
    }
}


static bool matchesSymbolFilter( SCH_SYMBOL* aSymbol, const SCH_SHEET_PATH& aSheetPath, SYMBOL_FILTER aSymbolFilter )
{
    if( aSymbolFilter == SYMBOL_FILTER_ALL )
        return true;

    // A # reference still marks virtual symbols that lack the power flag, as in legacy libraries
    const wxString ref = aSymbol->GetRef( &aSheetPath );
    const bool     isPseudoSymbol = aSymbol->IsPower() || ( !ref.IsEmpty() && ref[0] == wxT( '#' ) );

    return aSymbolFilter == SYMBOL_FILTER_POWER ? isPseudoSymbol : !isPseudoSymbol;
}


void SCH_SHEET_PATH::GetSymbols( SCH_REFERENCE_LIST& aReferences, SYMBOL_FILTER aSymbolFilter,
                                 bool aForceIncludeOrphanSymbols ) const
{
    for( SCH_ITEM* item : LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );
        AppendSymbol( aReferences, symbol, aSymbolFilter, aForceIncludeOrphanSymbols );
    }
}


void SCH_SHEET_PATH::AppendSymbol( SCH_REFERENCE_LIST& aReferences, SCH_SYMBOL* aSymbol, SYMBOL_FILTER aSymbolFilter,
                                   bool aForceIncludeOrphanSymbols ) const
{
    // Skip pseudo-symbols, which have a reference starting with #.  This mainly
    // affects power symbols.
    if( matchesSymbolFilter( aSymbol, *this, aSymbolFilter ) )
    {
        if( aSymbol->GetLibSymbolRef() || aForceIncludeOrphanSymbols )
        {
            SCH_REFERENCE schReference( aSymbol, *this );

            schReference.SetSheetNumber( GetPageNumberAsInt() );
            aReferences.AddItem( schReference );
        }
    }
}


void SCH_SHEET_PATH::GetMultiUnitSymbols( SCH_MULTI_UNIT_REFERENCE_MAP& aRefList, SYMBOL_FILTER aSymbolFilter ) const
{
    for( SCH_ITEM* item : LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );
        AppendMultiUnitSymbol( aRefList, symbol, aSymbolFilter );
    }
}


void SCH_SHEET_PATH::AppendMultiUnitSymbol( SCH_MULTI_UNIT_REFERENCE_MAP& aRefList, SCH_SYMBOL* aSymbol,
                                            SYMBOL_FILTER aSymbolFilter ) const
{
    if( !matchesSymbolFilter( aSymbol, *this, aSymbolFilter ) )
        return;

    LIB_SYMBOL* symbol = aSymbol->GetLibSymbolRef().get();

    if( symbol && symbol->GetUnitCount() > 1 )
    {
        SCH_REFERENCE schReference = SCH_REFERENCE( aSymbol, *this );
        schReference.SetSheetNumber( GetPageNumberAsInt() );
        wxString reference_str = schReference.GetRef();

        // Never lock unassigned references
        if( reference_str[reference_str.Len() - 1] == '?' )
            return;

        // Each channel of a reused sheet is its own package
        aRefList[schReference.GetComposedRef()].AddItem( schReference );
    }
}


bool SCH_SHEET_PATH::operator==( const SCH_SHEET_PATH& d1 ) const
{
    return m_current_hash == d1.GetCurrentHash();
}


bool SCH_SHEET_PATH::TestForRecursion( const wxString& aSrcFileName, const wxString& aDestFileName )
{
    auto pair = std::make_pair( aSrcFileName, aDestFileName );

    if( m_recursion_test_cache.count( pair ) )
        return m_recursion_test_cache.at( pair );

    SCHEMATIC* sch = LastScreen()->Schematic();

    wxCHECK_MSG( sch, false, "No SCHEMATIC found in SCH_SHEET_PATH::TestForRecursion!" );

    wxFileName rootFn = sch->GetFileName();
    wxFileName srcFn = aSrcFileName;
    wxFileName destFn = aDestFileName;

    if( srcFn.IsRelative() )
        srcFn.MakeAbsolute( rootFn.GetPath() );

    if( destFn.IsRelative() )
        destFn.MakeAbsolute( rootFn.GetPath() );

    // The source and destination sheet file names cannot be the same.
    if( srcFn == destFn )
    {
        m_recursion_test_cache[pair] = true;
        return true;
    }

    /// @todo Store sheet file names with full path, either relative to project path
    ///       or absolute path.  The current design always assumes subsheet files are
    ///       located in the project folder which may or may not be desirable.
    unsigned i = 0;

    while( i < size() )
    {
        wxFileName cmpFn = at( i )->GetFileName();

        if( cmpFn.IsRelative() )
            cmpFn.MakeAbsolute( rootFn.GetPath() );

        // Test if the file name of the destination sheet is in anywhere in this sheet path.
        if( cmpFn == destFn )
            break;

        i++;
    }

    // The destination sheet file name was not found in the sheet path or the destination
    // sheet file name is the root sheet so no recursion is possible.
    if( i >= size() || i == 0 )
    {
        m_recursion_test_cache[pair] = false;
        return false;
    }

    // Walk back up to the root sheet to see if the source file name is already a parent in
    // the sheet path.  If so, recursion will occur.
    do
    {
        i -= 1;

        wxFileName cmpFn = at( i )->GetFileName();

        if( cmpFn.IsRelative() )
            cmpFn.MakeAbsolute( rootFn.GetPath() );

        if( cmpFn == srcFn )
        {
            m_recursion_test_cache[pair] = true;
            return true;
        }

    } while( i != 0 );

    // The source sheet file name is not a parent of the destination sheet file name.
    m_recursion_test_cache[pair] = false;
    return false;
}


wxString SCH_SHEET_PATH::GetPageNumber() const
{
    SCH_SHEET* sheet = Last();

    wxCHECK( sheet, wxEmptyString );

    KIID_PATH tmpPath = Path();

    if( !tmpPath.empty() )
        tmpPath.pop_back();
    else
        return wxEmptyString;

    return sheet->getPageNumber( tmpPath );
}

int SCH_SHEET_PATH::GetPageNumberAsInt() const
{
    long page;
    wxString pageStr = GetPageNumber();

    if( pageStr.ToLong( &page ) )
        return (int) page;

    return GetVirtualPageNumber();
}


void SCH_SHEET_PATH::SetPageNumber( const wxString& aPageNumber )
{
    SCH_SHEET* sheet = Last();

    wxCHECK( sheet, /* void */ );

    KIID_PATH tmpPath = Path();

    if( !tmpPath.empty() )
    {
        tmpPath.pop_back();
    }
    else
    {
        wxCHECK_MSG( false, /* void */, wxS( "Sheet paths must have a least one valid sheet." ) );
    }

    sheet->addInstance( tmpPath );
    sheet->setPageNumber( tmpPath, aPageNumber );
}


void SCH_SHEET_PATH::AddNewSymbolInstances( const SCH_SHEET_PATH& aPrefixSheetPath, const wxString& aProjectName,
                                            const SCH_SHEET_LIST* aSourceSheets )
{
    wxCHECK( !aProjectName.IsEmpty(), /* void */ );

    SCH_SHEET_PATH newSheetPath( aPrefixSheetPath );
    SCH_SHEET_PATH currentSheetPath( *this );

    // Prefix the new hierarchical path.
    newSheetPath = newSheetPath + currentSheetPath;

    // A loaded root takes the new sheet's UUID, so only the path below it can name a source instance
    KIID_PATH below = Path();

    if( !below.empty() )
        below.erase( below.begin() );

    for( SCH_ITEM* item : LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

        wxCHECK2( symbol, continue );

        SCH_SYMBOL_INSTANCE newSymbolInstance;

        if( symbol->GetInstance( newSymbolInstance, Path(), true )
                || ( !below.empty() && symbol->GetInstance( newSymbolInstance, below, true ) ) )
        {
            newSymbolInstance.m_ProjectName = aProjectName;

            if( aSourceSheets )
                stripRefSuffix( newSymbolInstance.m_Reference,
                                aSourceSheets->SourceRefSuffix( *symbol, newSymbolInstance.m_Path ) );

            // Use an existing symbol instance for this path if it exists.
            newSymbolInstance.m_Path = newSheetPath.Path();
            symbol->AddHierarchicalReference( newSymbolInstance );
        }
        else if( !symbol->GetInstances().empty() )
        {
            newSymbolInstance.m_ProjectName = aProjectName;

            // Use the first symbol instance if any symbol instance data exists.
            newSymbolInstance = symbol->GetInstances()[0];

            if( aSourceSheets )
                stripRefSuffix( newSymbolInstance.m_Reference,
                                aSourceSheets->SourceRefSuffix( *symbol, newSymbolInstance.m_Path ) );

            newSymbolInstance.m_Path = newSheetPath.Path();
            symbol->AddHierarchicalReference( newSymbolInstance );
        }
        else
        {
            newSymbolInstance.m_ProjectName = aProjectName;

            // Fall back to the last saved symbol field and unit settings if there is no
            // instance data.
            newSymbolInstance.m_Path = newSheetPath.Path();
            newSymbolInstance.m_Reference = symbol->GetField( FIELD_T::REFERENCE )->GetText();
            newSymbolInstance.m_Unit = symbol->GetUnit();
            symbol->AddHierarchicalReference( newSymbolInstance );
        }
    }

    // Rule area instances exist only where a variant does, so an unmatched path gets none rather than another's
    for( SCH_ITEM* item : LastScreen()->Items().OfType( SCH_RULE_AREA_T ) )
    {
        SCH_RULE_AREA* ruleArea = static_cast<SCH_RULE_AREA*>( item );

        for( const SCH_RULE_AREA_INSTANCE& instance : ruleArea->GetInstances() )
        {
            bool matches = below.empty() ? instance.m_Path.size() == 1 || instance.m_Path.EndsWith( Path() )
                                         : instance.m_Path.EndsWith( below );

            if( matches )
            {
                SCH_RULE_AREA_INSTANCE newInstance = instance;
                newInstance.m_Path = newSheetPath.Path();
                newInstance.m_ProjectName = aProjectName;
                ruleArea->AddInstance( newInstance );
                break;
            }
        }
    }
}


void SCH_SHEET_PATH::RemoveSymbolInstances( const SCH_SHEET_PATH& aPrefixSheetPath )
{
    for( SCH_ITEM* item : LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

        wxCHECK2( symbol, continue );

        SCH_SHEET_PATH fullSheetPath( aPrefixSheetPath );
        SCH_SHEET_PATH currentSheetPath( *this );

        // Prefix the hierarchical path of the symbol instance to be removed.
        fullSheetPath = fullSheetPath + currentSheetPath;
        symbol->RemoveInstance( fullSheetPath );
    }
}


void SCH_SHEET_PATH::CheckForMissingSymbolInstances( const wxString& aProjectName )
{
    // Skip sheet paths without screens (e.g., sheets that haven't been loaded yet or virtual root)
    if( aProjectName.IsEmpty() || !LastScreen() )
        return;

    wxLogTrace( traceSchSheetPaths, "CheckForMissingSymbolInstances for path: %s (project: %s)",
                PathHumanReadable( false ), aProjectName );
    wxLogTrace( traceSchSheetPaths, "  Sheet path size=%zu, Path().AsString()='%s'",
                size(), Path().AsString() );

    for( SCH_ITEM* item : LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

        wxCHECK2( symbol, continue );

        SCH_SYMBOL_INSTANCE symbolInstance;

        if( !symbol->GetInstance( symbolInstance, Path() ) )
        {
            wxLogTrace( traceSchSheetPaths, "Adding missing symbol \"%s\" instance data for "
                        "sheet path '%s'.",
                        symbol->m_Uuid.AsString(), PathHumanReadable( false ) );

            // Legacy schematics that are not shared do not contain separate instance data.
            // The symbol reference and unit are saved in the reference field and unit entries.
            if( !IsSharedPath() && ( LastScreen()->GetFileFormatVersionAtLoad() <= 20200310 ) )
            {
                SCH_FIELD* refField = symbol->GetField( FIELD_T::REFERENCE );
                symbolInstance.m_Reference = refField->GetText();
                symbolInstance.m_Unit = symbol->GetUnit();

                wxLogTrace( traceSchSheetPaths, "  Legacy format: Using reference '%s' from field, unit %d",
                           symbolInstance.m_Reference, symbolInstance.m_Unit );
            }
            else if( !symbol->GetInstances().empty() )
            {
                // Prefer an instance from the current project; shared schematics may carry
                // instance data for several projects.  Copying the full instance carries
                // variant DNP / value / field overrides across when v9-imported files have
                // been re-rooted and their stored paths no longer match.
                const std::vector<SCH_SYMBOL_INSTANCE>& instances = symbol->GetInstances();

                auto sourceIt = std::find_if( instances.begin(), instances.end(),
                        [&aProjectName]( const SCH_SYMBOL_INSTANCE& aInstance )
                        {
                            return aInstance.m_ProjectName == aProjectName;
                        } );

                if( sourceIt == instances.end() )
                    sourceIt = instances.begin();

                symbolInstance = *sourceIt;

                wxLogTrace( traceSchSheetPaths,
                           "  Using available instance (project '%s'): ref=%s, unit=%d, variants=%zu",
                           sourceIt->m_ProjectName, symbolInstance.m_Reference,
                           symbolInstance.m_Unit, symbolInstance.m_Variants.size() );
            }
            else
            {
                // Fall back to the symbol's reference field and unit if no instance data exists.
                SCH_FIELD* refField = symbol->GetField( FIELD_T::REFERENCE );
                symbolInstance.m_Reference = refField->GetText();
                symbolInstance.m_Unit = symbol->GetUnit();

                wxLogTrace( traceSchSheetPaths,
                           "  No instance data: Using reference '%s' from field, unit %d",
                           symbolInstance.m_Reference, symbolInstance.m_Unit );
            }

            symbolInstance.m_ProjectName = aProjectName;
            symbolInstance.m_Path = Path();
            symbol->AddHierarchicalReference( symbolInstance );

            wxLogTrace( traceSchSheetPaths,
                       "  Created instance: ref=%s, path=%s",
                       symbolInstance.m_Reference, symbolInstance.m_Path.AsString() );
        }
        else
        {
            wxLogTrace( traceSchSheetPaths,
                       "  Symbol %s already has instance: ref=%s, path=%s",
                       symbol->m_Uuid.AsString(),
                       symbolInstance.m_Reference,
                       symbolInstance.m_Path.AsString() );
        }
    }
}


void SCH_SHEET_PATH::MakeFilePathRelativeToParentSheet()
{
    wxCHECK( m_sheets.size() > 1, /* void */  );

    wxFileName sheetFileName = Last()->GetFileName();

    // If the sheet file name is absolute, then the user requested is so don't make it relative.
    if( sheetFileName.IsAbsolute() )
        return;

    SCH_SCREEN* screen = LastScreen();
    SCH_SCREEN* parentScreen = m_sheets[ m_sheets.size() - 2 ]->GetScreen();

    wxCHECK( screen && parentScreen, /* void */ );

    wxFileName fileName = screen->GetFileName();
    wxFileName parentFileName = parentScreen->GetFileName();

    // SCH_SCREEN file names must be absolute.  If they are not, someone set them incorrectly
    // on load or on creation.
    wxCHECK( fileName.IsAbsolute() && parentFileName.IsAbsolute(), /* void */ );

    if( fileName.GetPath() == parentFileName.GetPath() )
    {
        Last()->SetFileName( fileName.GetFullName() );
    }
    else if( fileName.MakeRelativeTo( parentFileName.GetPath() ) )
    {
        Last()->SetFileName( fileName.GetFullPath() );
    }
    else
    {
        Last()->SetFileName( screen->GetFileName() );
    }

    wxLogTrace( tracePathsAndFiles,
                wxT( "\n    File name: '%s'"
                     "\n    parent file name '%s',"
                     "\n    sheet '%s' file name '%s'." ),
                screen->GetFileName(), parentScreen->GetFileName(), PathHumanReadable(),
                Last()->GetFileName() );
}


bool SCH_SHEET_PATH::IsSharedPath() const
{
    SCH_SHEET_PATH tmp = *this;

    while( !tmp.empty() )
    {
        wxCHECK2( tmp.LastScreen(), continue );

        if( tmp.LastScreen()->GetRefCount() > 1 )
            return true;

        tmp.pop_back();
    }

    return false;
}


SCH_SHEET_LIST::SCH_SHEET_LIST( SCH_SHEET* aSheet )
{
    if( aSheet != nullptr )
        BuildSheetList( aSheet, false );
}


void SCH_SHEET_LIST::BuildSheetList( SCH_SHEET* aSheet, bool aCheckIntegrity )
{
    if( !aSheet )
        return;

    wxLogTrace( traceSchSheetPaths,
               "BuildSheetList called with sheet '%s' (UUID=%s, isVirtualRoot=%d)",
               aSheet->GetName(),
               aSheet->m_Uuid.AsString(),
               aSheet->m_Uuid == niluuid ? 1 : 0 );

    // Special handling for virtual root: process its children without adding the root itself
    if( aSheet->IsVirtualRootSheet() )
    {
        wxLogTrace( traceSchSheetPaths, "  Skipping virtual root, processing children only" );

        if( aSheet->GetScreen() )
        {
            std::vector<SCH_ITEM*> childSheets;
            aSheet->GetScreen()->GetSheets( &childSheets );

            for( SCH_ITEM* item : childSheets )
            {
                SCH_SHEET* sheet = static_cast<SCH_SHEET*>( item );
                BuildSheetList( sheet, aCheckIntegrity );
            }
        }

        return;
    }

    if( !aSheet->GetScreen() )
        return;

    std::vector<SCH_SHEET*> badSheets;

    m_currentSheetPath.push_back( aSheet );
    m_currentSheetPath.SetVirtualPageNumber( static_cast<int>( size() ) + 1 );
    push_back( m_currentSheetPath );

    if( m_currentSheetPath.LastScreen() )
    {
        wxString               parentFileName = aSheet->GetFileName();
        std::vector<SCH_ITEM*> childSheets;
        m_currentSheetPath.LastScreen()->GetSheets( &childSheets );

        for( SCH_ITEM* item : childSheets )
        {
            SCH_SHEET* sheet = static_cast<SCH_SHEET*>( item );

            if( !sheet->HasSchematicFile() )
                continue;

            if( aCheckIntegrity )
            {
                if( !m_currentSheetPath.TestForRecursion( sheet->GetFileName(), parentFileName ) )
                    BuildSheetList( sheet, true );
                else
                    badSheets.push_back( sheet );
            }
            else
            {
                // If we are not performing a full recursion test, at least check if we are in
                // a simple recursion scenario to prevent stack overflow crashes
                wxCHECK2_MSG( sheet->GetFileName() != aSheet->GetFileName(), continue,
                              wxT( "Recursion prevented in SCH_SHEET_LIST::BuildSheetList" ) );

                BuildSheetList( sheet, false );
            }
        }
    }

    if( aCheckIntegrity )
    {
        for( SCH_SHEET* sheet : badSheets )
        {
            m_currentSheetPath.LastScreen()->Remove( sheet );
            m_currentSheetPath.LastScreen()->SetContentModified();
        }
    }

    m_currentSheetPath.pop_back();
}


void SCH_SHEET_LIST::SortByHierarchicalPageNumbers( bool aUpdateVirtualPageNums )
{
    for( const SCH_SHEET_PATH& path : *this )
        path.CachePageNumber();

    std::sort( begin(), end(),
        []( const SCH_SHEET_PATH& a, const SCH_SHEET_PATH& b ) -> bool
        {
            // Find the divergence point in the paths
            size_t common_len = 0;
            size_t min_len = std::min( a.size(), b.size() );

            while( common_len < min_len && a.at( common_len )->m_Uuid == b.at( common_len )->m_Uuid )
                common_len++;

            // If one path is a prefix of the other, the shorter one comes first
            // This ensures parents come before children
            if( common_len == a.size() )
                return true;  // a is a prefix of b - a is the parent
            if( common_len == b.size() )
                return false; // b is a prefix of a - b is the parent

            // Paths diverge at common_len
            // If they share the same parent, sort by page number
            // This ensures siblings are sorted by page number
            SCH_SHEET* sheet_a = a.at( common_len );
            SCH_SHEET* sheet_b = b.at( common_len );

            // Create partial paths to get to these sheets for page number comparison
            KIID_PATH ancestor;
            for( size_t i = 0; i < common_len; i++ )
                ancestor.push_back( a.at( i )->m_Uuid );

            // Compare page numbers - use the last sheet's page number
            wxString page_a = sheet_a->getPageNumber( ancestor );
            wxString page_b = sheet_b->getPageNumber( ancestor );

            int retval = SCH_SHEET::ComparePageNum( page_a, page_b );

            if( retval != 0 )
                return retval < 0;

            // If page numbers are the same, use virtual page numbers as a tie-breaker
            if( a.GetVirtualPageNumber() < b.GetVirtualPageNumber() )
                return true;
            else if( a.GetVirtualPageNumber() > b.GetVirtualPageNumber() )
                return false;

            // Finally, use UUIDs for stable ordering when everything else is equal
            return a.GetCurrentHash() < b.GetCurrentHash();
        } );

    if( aUpdateVirtualPageNums )
    {
        int virtualPageNum = 1;

        for( SCH_SHEET_PATH& sheet : *this )
            sheet.SetVirtualPageNumber( virtualPageNum++ );
    }
}


void SCH_SHEET_LIST::SortByPageNumbers( bool aUpdateVirtualPageNums )
{
    for( const SCH_SHEET_PATH& path : *this )
        path.CachePageNumber();

    std::sort( begin(), end(),
        []( const SCH_SHEET_PATH& a, const SCH_SHEET_PATH& b ) -> bool
        {
            int retval = SCH_SHEET::ComparePageNum( a.GetCachedPageNumber(),
                                                    b.GetCachedPageNumber() );

            if( retval < 0 )
                return true;
            else if( retval > 0 )
                return false;

            if( a.GetVirtualPageNumber() < b.GetVirtualPageNumber() )
                return true;
            else if( a.GetVirtualPageNumber() > b.GetVirtualPageNumber() )
                return false;

            // Enforce strict ordering.  If the page numbers are the same, use UUIDs
            return a.GetCurrentHash() < b.GetCurrentHash();
        } );

    if( aUpdateVirtualPageNums )
    {
        int virtualPageNum = 1;

        for( SCH_SHEET_PATH& sheet : *this )
            sheet.SetVirtualPageNumber( virtualPageNum++ );
    }
}


bool SCH_SHEET_LIST::NameExists( const wxString& aSheetName ) const
{
    for( const SCH_SHEET_PATH& sheet : *this )
    {
        if( sheet.Last()->GetName() == aSheetName )
            return true;
    }

    return false;
}


bool SCH_SHEET_LIST::PageNumberExists( const wxString& aPageNumber ) const
{
    for( const SCH_SHEET_PATH& sheet : *this )
    {
        if( sheet.GetPageNumber() == aPageNumber )
            return true;
    }

    return false;
}


void SCH_SHEET_LIST::TrimToPageNumbers( const std::vector<wxString>& aPageInclusions )
{
    auto it = std::remove_if( begin(), end(),
                              [&]( const SCH_SHEET_PATH& sheet )
                              {
                                  return std::find( aPageInclusions.begin(),
                                                    aPageInclusions.end(),
                                                    sheet.GetPageNumber() ) == aPageInclusions.end();
                              } );

    erase( it, end() );
}


wxString SCH_SHEET_LIST::GetNextPageNumber() const
{
    wxString pageNumber;

    // Find the next available page number by checking all existing page numbers
    std::set<int> usedPageNumbers;

    for( const SCH_SHEET_PATH& path : *this )
    {
        wxString existingPageNum = path.GetPageNumber();
        long pageNum = 0;

        if( existingPageNum.ToLong( &pageNum ) && pageNum > 0 )
            usedPageNumbers.insert( static_cast<int>( pageNum ) );
    }

    // Find the first available number starting from 1
    int nextAvailable = 1;

    while( usedPageNumbers.count( nextAvailable ) > 0 )
        nextAvailable++;

    pageNumber.Printf( wxT( "%d" ), nextAvailable );
    return pageNumber;
}


bool SCH_SHEET_LIST::IsModified() const
{
    for( const SCH_SHEET_PATH& sheet : *this )
    {
        if( sheet.LastScreen() && sheet.LastScreen()->IsContentModified() )
            return true;
    }

    return false;
}


void SCH_SHEET_LIST::ClearModifyStatus()
{
    for( const SCH_SHEET_PATH& sheet : *this )
    {
        if( sheet.LastScreen() )
            sheet.LastScreen()->SetContentModified( false );
    }
}


SCH_ITEM* SCH_SHEET_LIST::ResolveItem( const KIID& aID, SCH_SHEET_PATH* aPathOut, bool aAllowNullptrReturn ) const
{
    for( const SCH_SHEET_PATH& sheet : *this )
    {
        SCH_ITEM* item = sheet.ResolveItem( aID );

        if( item )
        {
            if( aPathOut )
                *aPathOut = sheet;

            return item;
        }
    }

    // Not found; weak reference has been deleted.
    if( aAllowNullptrReturn )
        return nullptr;
    else
        return DELETED_SHEET_ITEM::GetInstance();
}


SCH_ITEM* SCH_SHEET_PATH::ResolveItem( const KIID& aID ) const
{
    if( !LastScreen() )
        return nullptr;

    for( SCH_ITEM* aItem : LastScreen()->Items() )
    {
        if( aItem->m_Uuid == aID )
            return aItem;

        SCH_ITEM* childMatch = nullptr;

        aItem->RunOnChildren(
                [&]( SCH_ITEM* aChild )
                {
                    if( aChild->m_Uuid == aID )
                        childMatch = aChild;
                },
                RECURSE_MODE::NO_RECURSE );

        if( childMatch )
            return childMatch;
    }

    return nullptr;
}


void SCH_SHEET_LIST::FillItemMap( std::unordered_map<KIID, EDA_ITEM*>& aMap ) const
{
    for( const SCH_SHEET_PATH& sheet : *this )
    {
        SCH_SCREEN* screen = sheet.LastScreen();

        for( SCH_ITEM* aItem : screen->Items() )
        {
            aMap[ aItem->m_Uuid ] = aItem;

            aItem->RunOnChildren(
                    [&]( SCH_ITEM* aChild )
                    {
                        aMap[ aChild->m_Uuid ] = aChild;
                    },
                    RECURSE_MODE::NO_RECURSE );
        }
    }
}


void SCH_SHEET_LIST::GetSymbols( SCH_REFERENCE_LIST& aReferences, SYMBOL_FILTER aSymbolFilter,
                                 bool aForceIncludeOrphanSymbols ) const
{
    for( const SCH_SHEET_PATH& sheet : *this )
        sheet.GetSymbols( aReferences, aSymbolFilter, aForceIncludeOrphanSymbols );
}


void SCH_SHEET_LIST::GetSymbolsWithinPath( SCH_REFERENCE_LIST& aReferences, const SCH_SHEET_PATH& aSheetPath,
                                           SYMBOL_FILTER aSymbolFilter, bool aForceIncludeOrphanSymbols ) const
{
    for( const SCH_SHEET_PATH& sheet : *this )
    {
        if( sheet.IsContainedWithin( aSheetPath ) )
            sheet.GetSymbols( aReferences, aSymbolFilter, aForceIncludeOrphanSymbols );
    }
}


void SCH_SHEET_LIST::GetSheetsWithinPath( std::vector<SCH_SHEET_PATH>& aSheets,
                                          const SCH_SHEET_PATH& aSheetPath ) const
{
    for( const SCH_SHEET_PATH& sheet : *this )
    {
        if( sheet.IsContainedWithin( aSheetPath ) )
            aSheets.push_back( sheet );
    }
}


std::optional<SCH_SHEET_PATH> SCH_SHEET_LIST::GetSheetPathByKIIDPath( const KIID_PATH& aPath,
                                                                      bool aIncludeLastSheet ) const
{
    for( const SCH_SHEET_PATH& sheet : *this )
    {
        KIID_PATH testPath = sheet.Path();

        if( !aIncludeLastSheet )
            testPath.pop_back();

        if( testPath == aPath )
            return SCH_SHEET_PATH( sheet );
    }

    return std::nullopt;
}


void SCH_SHEET_LIST::GetMultiUnitSymbols( SCH_MULTI_UNIT_REFERENCE_MAP& aRefList, SYMBOL_FILTER aSymbolFilter ) const
{
    for( auto it = begin(); it != end(); ++it )
    {
        SCH_MULTI_UNIT_REFERENCE_MAP tempMap;
        ( *it ).GetMultiUnitSymbols( tempMap, aSymbolFilter );

        for( SCH_MULTI_UNIT_REFERENCE_MAP::value_type& pair : tempMap )
        {
            // Merge this list into the main one
            unsigned n_refs = pair.second.GetCount();

            for( unsigned thisRef = 0; thisRef < n_refs; ++thisRef )
                aRefList[pair.first].AddItem( pair.second[thisRef] );
        }
    }
}


bool SCH_SHEET_LIST::TestForRecursion( const SCH_SHEET_LIST& aSrcSheetHierarchy,
                                       const wxString& aDestFileName )
{
    if( empty() )
        return false;

    SCHEMATIC* sch = at( 0 ).LastScreen()->Schematic();

    wxCHECK_MSG( sch, false, "No SCHEMATIC found in SCH_SHEET_LIST::TestForRecursion!" );

    wxFileName rootFn = sch->GetFileName();
    wxFileName destFn = aDestFileName;

    if( destFn.IsRelative() )
        destFn.MakeAbsolute( rootFn.GetPath() );

    // Test each SCH_SHEET_PATH in this SCH_SHEET_LIST for potential recursion.
    for( unsigned i = 0; i < size(); i++ )
    {
        // Test each SCH_SHEET_PATH in the source sheet.
        for( unsigned j = 0; j < aSrcSheetHierarchy.size(); j++ )
        {
            const SCH_SHEET_PATH* sheetPath = &aSrcSheetHierarchy[j];

            for( unsigned k = 0; k < sheetPath->size(); k++ )
            {
                if( at( i ).TestForRecursion( sheetPath->GetSheet( k )->GetFileName(),
                                              aDestFileName ) )
                {
                    return true;
                }
            }
        }
    }

    // The source sheet file can safely be added to the destination sheet file.
    return false;
}


SCH_SHEET_PATH* SCH_SHEET_LIST::FindSheetForPath( const SCH_SHEET_PATH* aPath )
{
    for( SCH_SHEET_PATH& path : *this )
    {
        if( path.Path() == aPath->Path() )
            return &path;
    }

    return nullptr;
}


SCH_SHEET_PATH SCH_SHEET_LIST::FindSheetForScreen( const SCH_SCREEN* aScreen )
{
    for( SCH_SHEET_PATH& sheetpath : *this )
    {
        if( sheetpath.LastScreen() == aScreen )
            return sheetpath;
    }

    return SCH_SHEET_PATH();
}


SCH_SHEET_LIST SCH_SHEET_LIST::FindAllSheetsForScreen( const SCH_SCREEN* aScreen ) const
{
    SCH_SHEET_LIST retval;

    for( const SCH_SHEET_PATH& sheetpath : *this )
    {
        if( sheetpath.LastScreen() == aScreen )
            retval.push_back( sheetpath );
    }

    return retval;
}


void SCH_SHEET_LIST::UpdateSymbolInstanceData(
                                const std::vector<SCH_SYMBOL_INSTANCE>& aSymbolInstances )
{
    for( SCH_SHEET_PATH& sheetPath : *this )
    {
        for( SCH_ITEM* item : sheetPath.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
        {
            SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

            wxCHECK2( symbol, continue );

            KIID_PATH sheetPathWithSymbolUuid = sheetPath.Path();
            sheetPathWithSymbolUuid.push_back( symbol->m_Uuid );

            auto it = std::find_if( aSymbolInstances.begin(), aSymbolInstances.end(),
                    [ sheetPathWithSymbolUuid ]( const SCH_SYMBOL_INSTANCE& r ) -> bool
                    {
                        return sheetPathWithSymbolUuid == r.m_Path;
                    } );

            if( it == aSymbolInstances.end() )
            {
                wxLogTrace( traceSchSheetPaths, "No symbol instance found for symbol '%s'",
                            sheetPathWithSymbolUuid.AsString() );
                continue;
            }

            // Symbol instance paths are stored and looked up in memory with the root path so use
            // the full path here.
            symbol->AddHierarchicalReference( sheetPath.Path(), it->m_Reference, it->m_Unit );
            symbol->GetField( FIELD_T::REFERENCE )->SetText( it->m_Reference );

            if( !it->m_Value.IsEmpty() )
                symbol->SetValueFieldText( it->m_Value );

            if( !it->m_Footprint.IsEmpty() )
                symbol->SetFootprintFieldText( it->m_Footprint );

            symbol->UpdatePrefix();
        }
    }
}


void SCH_SHEET_LIST::UpdateSheetInstanceData( const std::vector<SCH_SHEET_INSTANCE>& aSheetInstances )
{

    for( SCH_SHEET_PATH& path : *this )
    {
        SCH_SHEET* sheet = path.Last();

        wxCHECK2( sheet && path.Last(), continue );

        auto it = std::find_if( aSheetInstances.begin(), aSheetInstances.end(),
                                [&path]( const SCH_SHEET_INSTANCE& r ) -> bool
                                {
                                    return path.Path() == r.m_Path;
                                } );

        if( it == aSheetInstances.end() )
        {
            wxLogTrace( traceSchSheetPaths, "No sheet instance found for path '%s'",
                        path.Path().AsString() );
            continue;
        }

        wxLogTrace( traceSchSheetPaths, "Setting sheet '%s' instance '%s' page number '%s'",
                    ( sheet->GetName().IsEmpty() ) ? wxString( wxT( "root" ) ) : sheet->GetName(),
                    path.Path().AsString(), it->m_PageNumber );
        path.SetPageNumber( it->m_PageNumber );
    }
}


std::vector<KIID_PATH> SCH_SHEET_LIST::GetPaths() const
{
    std::vector<KIID_PATH> paths;

    for( const SCH_SHEET_PATH& sheetPath : *this )
        paths.emplace_back( sheetPath.Path() );

    return paths;
}


std::vector<SCH_SHEET_INSTANCE> SCH_SHEET_LIST::GetSheetInstances() const
{
    std::vector<SCH_SHEET_INSTANCE> retval;

    for( const SCH_SHEET_PATH& path : *this )
    {
        const SCH_SHEET* sheet = path.Last();

        wxCHECK2( sheet, continue );

        SCH_SHEET_INSTANCE instance;
        SCH_SHEET_PATH tmpPath = path;

        tmpPath.pop_back();
        instance.m_Path = tmpPath.Path();
        instance.m_PageNumber = path.GetPageNumber();

        retval.push_back( std::move( instance ) );
    }

    return retval;
}


bool SCH_SHEET_LIST::AllSheetPageNumbersEmpty() const
{
    for( const SCH_SHEET_PATH& instance : *this )
    {
        if( !instance.GetPageNumber().IsEmpty() )
            return false;
    }

    return true;
}


void SCH_SHEET_LIST::SetInitialPageNumbers()
{
    // Don't accidentally renumber existing sheets.
    wxCHECK( AllSheetPageNumbersEmpty(), /* void */ );

    wxString tmp;
    int pageNumber = 1;

    for( SCH_SHEET_PATH& instance : *this )
    {
        if( instance.Last()->IsVirtualRootSheet() )
            continue;

        tmp.Printf( "%d", pageNumber );
        instance.SetPageNumber( tmp );
        pageNumber += 1;
    }
}


bool SCH_SHEET_LIST::RepairPageNumbers()
{
    // A page number is claimed by the first sheet in the list that uses it.  Any sheet with an
    // empty page number, or one repeating a number an earlier sheet already claimed, is reassigned
    // to the lowest unused positive integer.  The stored string is compared as-is, so custom
    // schemes (e.g. "A", "1.1") are preserved when unique.  Every distinct existing page number is
    // reserved up front so a reassignment never steals a number a later, non-conflicting sheet
    // already holds.
    std::set<wxString> reservedPageIds;

    for( const SCH_SHEET_PATH& instance : *this )
    {
        if( instance.Last()->IsVirtualRootSheet() )
            continue;

        const wxString pageNumber = instance.GetPageNumber();

        if( !pageNumber.IsEmpty() )
            reservedPageIds.insert( pageNumber );
    }

    std::set<wxString> assignedPageIds;
    bool               modified = false;
    long               nextPage = 1;

    for( SCH_SHEET_PATH& instance : *this )
    {
        if( instance.Last()->IsVirtualRootSheet() )
            continue;

        const wxString pageNumber = instance.GetPageNumber();

        // Keep the first sheet to claim a given page number.
        if( !pageNumber.IsEmpty() && assignedPageIds.insert( pageNumber ).second )
            continue;

        wxString pageStr = wxString::Format( wxT( "%ld" ), nextPage );

        while( reservedPageIds.count( pageStr ) || assignedPageIds.count( pageStr ) )
        {
            nextPage++;
            pageStr = wxString::Format( wxT( "%ld" ), nextPage );
        }

        instance.SetPageNumber( pageStr );
        assignedPageIds.insert( pageStr );
        nextPage++;
        modified = true;
    }

    return modified;
}


void SCH_SHEET_LIST::AddNewSymbolInstances( const SCH_SHEET_PATH& aPrefixSheetPath, const wxString& aProjectName,
                                            bool aStripRefSuffixes )
{
    for( SCH_SHEET_PATH& sheetPath : *this )
        sheetPath.AddNewSymbolInstances( aPrefixSheetPath, aProjectName, aStripRefSuffixes ? this : nullptr );
}


void SCH_SHEET_LIST::RemoveSymbolInstances( const SCH_SHEET_PATH& aPrefixSheetPath )
{
    for( SCH_SHEET_PATH& sheetPath : *this )
        sheetPath.RemoveSymbolInstances( aPrefixSheetPath );
}


void SCH_SHEET_LIST::AddNewSheetInstances( const SCH_SHEET_PATH& aPrefixSheetPath,
                                           int aLastVirtualPageNumber )
{
    wxString pageNumber;
    int lastUsedPageNumber = 1;
    int nextVirtualPageNumber = aLastVirtualPageNumber;

    // Fetch the list of page numbers already in use.
    std::vector< wxString > usedPageNumbers;

    if( aPrefixSheetPath.size() )
    {
        SCH_SHEET_LIST prefixHierarchy( aPrefixSheetPath.at( 0 ) );

        for( const SCH_SHEET_PATH& path : prefixHierarchy )
        {
            pageNumber = path.GetPageNumber();

            if( !pageNumber.IsEmpty() )
                usedPageNumbers.emplace_back( pageNumber );
        }
    }

    for( SCH_SHEET_PATH& sheetPath : *this )
    {
        KIID_PATH tmp = sheetPath.Path();
        SCH_SHEET_PATH newSheetPath( aPrefixSheetPath );

        // Prefix the new hierarchical path.
        newSheetPath = newSheetPath + sheetPath;

        // Sheets cannot have themselves in the path.
        tmp.pop_back();

        SCH_SHEET* sheet = sheetPath.Last();

        wxCHECK2( sheet, continue );

        nextVirtualPageNumber += 1;

        SCH_SHEET_INSTANCE instance;

        // Add the instance if it doesn't already exist
        if( !sheet->getInstance( instance, tmp, true ) )
        {
            sheet->addInstance( tmp );
            sheet->getInstance( instance, tmp, true );
        }

        // Get a new page number if we don't have one
        if( instance.m_PageNumber.IsEmpty() )
        {
            // Generate the next available page number.
            do
            {
                pageNumber.Printf( wxT( "%d" ), lastUsedPageNumber );
                lastUsedPageNumber += 1;
            } while( std::find( usedPageNumbers.begin(), usedPageNumbers.end(), pageNumber ) !=
                     usedPageNumbers.end() );

            instance.m_PageNumber = pageNumber;
            newSheetPath.SetVirtualPageNumber( nextVirtualPageNumber );
        }

        newSheetPath.SetPageNumber( instance.m_PageNumber );
        usedPageNumbers.push_back( instance.m_PageNumber );
    }
}


// Units of each package by base, library id and the suffix of the sheet owning it
using PACKAGE_UNITS = std::map<std::tuple<wxString, wxString, wxString>, std::set<int>>;


// Older versions store a package's lowest suffix on every unit, so only a lower suffix can own it
static std::optional<wxString> claimPackageUnit( PACKAGE_UNITS& aPackages, const std::set<wxString>& aSuffixes,
                                                 const wxString& aStored, const wxString& aLibId, int aUnit,
                                                 const wxString& aOwnSuffix )
{
    for( const wxString& suffix : aSuffixes )
    {
        if( suffix >= aOwnSuffix )
            break;

        wxString base = aStored;

        if( !suffix.IsEmpty() && !stripRefSuffix( base, suffix ) )
            continue;

        auto it = aPackages.find( { base, aLibId, suffix } );

        if( it != aPackages.end() && it->second.insert( aUnit ).second )
            return base;
    }

    return std::nullopt;
}


void SCH_SHEET_LIST::StripRefSuffixes()
{
    struct MULTI_UNIT
    {
        SCH_SYMBOL*             symbol;
        const SCH_SHEET_PATH*   path;
        wxString                stored;
        wxString                suffix;
        int                     unit;
        std::optional<wxString> ownBase;
    };

    std::vector<MULTI_UNIT> multiUnits;
    PACKAGE_UNITS           packages;
    std::set<wxString>      suffixes;

    for( SCH_SHEET_PATH& path : *this )
    {
        const wxString suffix = path.ComposeRefSuffix();

        suffixes.insert( suffix );

        for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
        {
            SCH_SYMBOL*         symbol = static_cast<SCH_SYMBOL*>( item );
            SCH_SYMBOL_INSTANCE instance;

            if( !symbol->GetInstance( instance, path.PathRef() ) )
                continue;

            wxString ref = instance.m_Reference;

            if( symbol->GetUnitCount() > 1 )
            {
                std::optional<wxString> ownBase;

                if( suffix.IsEmpty() || stripRefSuffix( ref, suffix ) )
                {
                    ownBase = ref;
                    packages[{ ref, symbol->GetLibId().Format(), suffix }].insert( instance.m_Unit );
                }

                if( !suffix.IsEmpty() )
                {
                    multiUnits.push_back( { symbol, &path, instance.m_Reference, suffix, instance.m_Unit,
                                            ownBase } );
                }
            }
            else if( stripRefSuffix( ref, suffix ) )
            {
                symbol->SetRef( &path, ref );
            }
            else if( !suffix.IsEmpty() && !ref.EndsWith( wxS( "?" ) ) )
            {
                symbol->SetRefLacksSuffix( path.PathRef() );
            }
        }
    }

    // A package's own strip is only a guess, since U7 on _H2_V stores U7_H2_V on a _V unit too
    for( const MULTI_UNIT& entry : multiUnits )
    {
        if( std::optional<wxString> base = claimPackageUnit( packages, suffixes, entry.stored,
                                                             entry.symbol->GetLibId().Format(), entry.unit,
                                                             entry.suffix ) )
        {
            entry.symbol->SetRef( entry.path, *base );
        }
        else if( entry.ownBase )
        {
            entry.symbol->SetRef( entry.path, *entry.ownBase );
        }
        else if( !entry.stored.EndsWith( wxS( "?" ) ) )
        {
            entry.symbol->SetRefLacksSuffix( entry.path->Path() );
        }
    }
}


void SCH_SHEET_LIST::RecoverPackageRefs()
{
    struct PENDING
    {
        SCH_SYMBOL*           symbol;
        const SCH_SHEET_PATH* path;
        wxString              stored;
        wxString              suffix;
        int                   unit;
    };

    std::vector<PENDING> pending;
    PACKAGE_UNITS        packages;
    std::set<wxString>   suffixes;

    for( const SCH_SHEET_PATH& path : *this )
    {
        const wxString suffix = path.ComposeRefSuffix();

        suffixes.insert( suffix );

        for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
        {
            SCH_SYMBOL*         symbol = static_cast<SCH_SYMBOL*>( item );
            SCH_SYMBOL_INSTANCE instance;

            if( symbol->GetUnitCount() < 2 || !symbol->GetInstance( instance, path.PathRef() )
                || instance.m_Reference.EndsWith( wxS( "?" ) ) )
            {
                continue;
            }

            if( !instance.m_RefLacksSuffix )
                packages[{ instance.m_Reference, symbol->GetLibId().Format(), suffix }].insert( instance.m_Unit );

            // A stripped unit's own suffix may only end the suffix of a package in another top level sheet
            if( !suffix.IsEmpty() )
            {
                const wxString stored = instance.m_RefLacksSuffix ? instance.m_Reference
                                                                  : instance.m_Reference + suffix;

                pending.push_back( { symbol, &path, stored, suffix, instance.m_Unit } );
            }
        }
    }

    for( const PENDING& entry : pending )
    {
        if( std::optional<wxString> base = claimPackageUnit( packages, suffixes, entry.stored,
                                                             entry.symbol->GetLibId().Format(), entry.unit,
                                                             entry.suffix ) )
        {
            // A package on an unsuffixed sheet keeps the stored reference, which SetRef() sees as no change
            entry.symbol->SetRef( entry.path, *base );
            entry.symbol->SetRefLacksSuffix( entry.path->Path(), false );
        }
    }
}


int SCH_SHEET_LIST::ShareReusedSheetRef( SCH_SYMBOL* aSymbol, const SCH_SHEET_PATH& aSource ) const
{
    const wxString base = aSymbol->GetBaseRef( &aSource );
    const int      unit = aSymbol->GetUnitSelection( &aSource );
    int            count = 0;

    for( const SCH_SHEET_PATH& path : *this )
    {
        if( path.LastScreen() != aSource.LastScreen() || path == aSource )
            continue;

        aSymbol->SetRef( &path, base );
        aSymbol->SetUnitSelection( &path, unit );
        count++;
    }

    return count;
}


wxString SCH_SHEET_LIST::SourceRefSuffix( const SCH_SYMBOL& aSymbol, const KIID_PATH& aInstancePath ) const
{
    // This project's references were stripped when it loaded
    if( !aSymbol.Schematic() || aSymbol.Schematic()->IsInstancePathInProject( aInstancePath ) )
        return wxEmptyString;

    const SCH_SHEET_PATH* source = nullptr;
    size_t                depth = 0;

    // The loaded root takes the new sheet's UUID, so only the path below it can match the source
    for( const SCH_SHEET_PATH& path : *this )
    {
        KIID_PATH below = path.Path();

        if( !below.empty() )
            below.erase( below.begin() );

        if( ( !source || below.size() > depth ) && aInstancePath.EndsWith( below ) )
        {
            source = &path;
            depth = below.size();
        }
    }

    return source ? source->ComposeRefSuffix() : wxString();
}


void SCH_SHEET_LIST::CheckForMissingSymbolInstances( const wxString& aProjectName )
{
    wxLogTrace( traceSchSheetPaths,
               "SCH_SHEET_LIST::CheckForMissingSymbolInstances: Processing %zu sheet paths",
               size() );

    for( SCH_SHEET_PATH& sheetPath : *this )
    {
        wxLogTrace( traceSchSheetPaths,
                   "  Processing sheet path: '%s' (size=%zu, KIID_PATH='%s')",
                   sheetPath.PathHumanReadable( false ),
                   sheetPath.size(),
                   sheetPath.Path().AsString() );
        sheetPath.CheckForMissingSymbolInstances( aProjectName );
    }
}


int SCH_SHEET_LIST::GetLastVirtualPageNumber() const
{
    int lastVirtualPageNumber = 1;

    for( const SCH_SHEET_PATH& sheetPath : *this )
    {
        if( sheetPath.GetVirtualPageNumber() > lastVirtualPageNumber )
            lastVirtualPageNumber = sheetPath.GetVirtualPageNumber();
    }

    return lastVirtualPageNumber;
}


bool SCH_SHEET_LIST::HasPath( const KIID_PATH& aPath ) const
{
    for( const SCH_SHEET_PATH& path : *this )
    {
        if( path.Path() == aPath )
            return true;
    }

    return false;
}


bool SCH_SHEET_LIST::ContainsSheet( const SCH_SHEET* aSheet ) const
{
    for( const SCH_SHEET_PATH& path : *this )
    {
        for( size_t i = 0; i < path.size(); i++ )
        {
            if( path.at( i ) == aSheet )
                return true;
        }
    }

    return false;
}


std::optional<SCH_SHEET_PATH> SCH_SHEET_LIST::GetOrdinalPath( const SCH_SCREEN* aScreen ) const
{
    // Sheet paths with sheets that do not have a screen object are not valid.
    if( !aScreen )
        return std::nullopt;

    const SCH_SHEET_PATH* ordinal = nullptr;
    wxString              ordinalPageNumber;

    for( const SCH_SHEET_PATH& path: *this )
    {
        if( path.LastScreen() != aScreen )
            continue;

        wxString pageNumber = path.GetPageNumber();

        if( !ordinal )
        {
            ordinal = &path;
            ordinalPageNumber = pageNumber;
            continue;
        }

        int cmp = SCH_SHEET::ComparePageNum( pageNumber, ordinalPageNumber );

        // This list tie-breaks equal page numbers on the canvas position of the sheet symbols,
        // so deferring to its order would let a move rewrite the reference designators
        if( cmp < 0 || ( cmp == 0 && path.Path() < ordinal->Path() ) )
        {
            ordinal = &path;
            ordinalPageNumber = pageNumber;
        }
    }

    if( ordinal )
        return std::optional<SCH_SHEET_PATH>( *ordinal );

    return std::nullopt;
}
