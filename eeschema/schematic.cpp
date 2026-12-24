/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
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

#include <text_eval/text_eval_environment.h>
#include <advanced_config.h>
#include <api/api_enums.h>
#include <algorithm>
#include <common.h>
#include <inspectable_impl.h>
#include <set>
#include <tuple>
#include <variant>
#include <bus_alias.h>
#include <commit.h>
#include <connection_graph.h>
#include <core/ignore.h>
#include <core/kicad_algo.h>
#include <core/profile.h>
#include <sch_collectors.h>
#include <erc/erc_settings.h>
#include <font/outline_font.h>
#include <netlist_exporter_spice.h>
#include <pgm_base.h>
#include <progress_reporter.h>
#include <project.h>
#include <project/net_settings.h>
#include <project/project_file.h>
#include <settings/common_settings.h>
#include <refdes_tracker.h>
#include <schematic.h>
#include <mail_type.h>
#include <schematic_text_var_adapter.h>
#include <sch_bus_entry.h>
#include <sch_commit.h>
#include <sch_junction.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_marker.h>
#include <api/schematic/schematic_rules.pb.h>
#include <sch_no_connect.h>
#include <sch_rule_area.h>
#include <sch_symbol.h>
#include <sch_pin.h>
#include <sch_sheet.h>
#include <sch_screen.h>
#include <sch_sheet_pin.h>
#include <sch_selection_tool.h>
#include <sim/spice_settings.h>
#include <sim/spice_value.h>
#include <trace_helpers.h>
#include <string_utils.h>
#include <text_eval/text_eval_wrapper.h>
#include <tool/tool_manager.h>
#include <undo_redo_container.h>
#include <wildcards_and_files_ext.h>
#include <local_history.h>
#include <richio.h>
#include <sch_io/sch_io_mgr.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>
#include <sch_io/sch_io.h>

#include <connectivity/conn_facade.h>
#include <wx/filename.h>
#include <wx/log.h>

SCHEMATIC::SCHEMATIC( PROJECT* aPrj ) :
        EDA_ITEM( nullptr, SCHEMATIC_T ),
        m_project( nullptr ),
        m_rootSheet( nullptr ),
        m_schematicHolder( nullptr )
{
    m_currentSheet = new SCH_SHEET_PATH();
    m_netChains = std::make_unique<SCH_CONNECTIVITY::NETCHAIN_MANAGER>( this );
    m_connectionGraph = new CONNECTION_GRAPH( this, m_netChains.get() );
    m_connectivity = std::make_unique<SCH_CONNECTIVITY::FACADE>();

    SetProject( aPrj );

    // Install the text-variable dependency adapter before any sheets load so
    // add-notifications reach the tracker.
    m_textVarAdapter = std::make_unique<SCHEMATIC_TEXT_VAR_ADAPTER>( *this );
    AddListener( m_textVarAdapter.get() );

    m_fieldListenerSubscription = PROPERTY_MANAGER::Instance().RegisterListener(
            TYPE_HASH( SCH_FIELD ),
            [&]( INSPECTABLE* aItem, PROPERTY_BASE* aProperty, COMMIT* aCommit )
            {
                // Special case: propagate value, footprint, and datasheet fields to other units
                // of a given symbol if they aren't in the selection

                SCH_FIELD* field = dynamic_cast<SCH_FIELD*>( aItem );

                if( !field || !IsValid() )
                    return;

                SCH_SYMBOL* symbol = dynamic_cast<SCH_SYMBOL*>( field->GetParent() );

                if( !symbol || aProperty->Name() != _HKI( "Text" ) )
                    return;

                // TODO(JE) This will need to get smarter to enable API access
                SCH_SHEET_PATH sheetPath = CurrentSheet();

                wxString newValue = aItem->Get<wxString>( aProperty );

                if( field->GetId() == FIELD_T::REFERENCE )
                {
                    wxString base;

                    if( symbol->BaseRefFromUser( sheetPath, newValue, base ).IsEmpty() )
                        symbol->SetUserRef( sheetPath, base );
                    else
                        symbol->SetRef( &sheetPath, newValue );

                    // The user might want to change all the units to the new ref.  Or they
                    // might not.  Since we have no way of knowing, we default to the most
                    // concrete action (change only the selected reference).
                    return;
                }

                wxString ref = symbol->GetRef( &sheetPath );
                int      unit = symbol->GetUnit();
                LIB_ID   libId = symbol->GetLibId();

                for( SCH_SHEET_PATH& sheet : Hierarchy() )
                {
                    std::vector<SCH_SYMBOL*> otherUnits;

                    CollectOtherUnits( ref, unit, libId, sheet, &otherUnits );

                    for( SCH_SYMBOL* otherUnit : otherUnits )
                    {
                        switch( field->GetId() )
                        {
                        case FIELD_T::VALUE:
                        case FIELD_T::FOOTPRINT:
                        case FIELD_T::DATASHEET:
                        {
                            if( aCommit )
                                aCommit->Modify( otherUnit, sheet.LastScreen() );

                            otherUnit->GetField( field->GetId() )->SetText( newValue );
                            break;
                        }

                        default: break;
                        }
                    }
                }
            } );

    Reset();
}


SCHEMATIC::~SCHEMATIC()
{
    m_connectivity->Clear();
    m_fieldListenerSubscription.reset();

    delete m_currentSheet;
    delete m_connectionGraph;
    delete m_rootSheet;
}


void SCHEMATIC::Reset()
{
    m_importNetMap.reset();
    m_unresolvedErcExclusions.clear();
    m_connectivity->Clear();

    delete m_rootSheet;

    m_rootSheet = nullptr;
    m_topLevelSheets.clear();
    m_hierarchy.clear();
    RefreshRefSuffixes();

    m_connectionGraph->Reset();
    m_currentSheet->clear();

    m_busAliases.clear();

    ensureVirtualRoot();
    ensureDefaultTopLevelSheet();
    loadBusAliasesFromProject();
}


void SCHEMATIC::SetProject( PROJECT* aPrj )
{
    if( m_project )
    {
        PROJECT_FILE& project = m_project->GetProjectFile();

        // ERC exclusions migrations can't be resolved until the schematic is loaded.
        // Make sure to process them here if they exist so that they get persisted by the save below.
        if( project.m_ErcSettings && !project.m_ErcSettings->m_ErcExclusionsLegacy.empty() )
            ResolveERCExclusionsPostUpdate();

        // d'tor will save settings to file
        delete project.m_ErcSettings;
        project.m_ErcSettings = nullptr;

        // d'tor will save settings to file
        delete project.m_SchematicSettings;
        project.m_SchematicSettings = nullptr;
    }

    m_unresolvedErcExclusions.clear();
    m_project = aPrj;

    if( m_project )
    {
        PROJECT_FILE& project = m_project->GetProjectFile();
        project.m_ErcSettings = new ERC_SETTINGS( &project, "erc" );
        project.m_SchematicSettings = new SCHEMATIC_SETTINGS( &project, "schematic" );

        project.m_SchematicSettings->LoadFromFile();
        project.m_SchematicSettings->m_NgspiceSettings->LoadFromFile();
        project.m_ErcSettings->LoadFromFile();

        loadBusAliasesFromProject();
    }
}


int SCHEMATIC::CheckAnnotateAll( ANNOTATION_ERROR_HANDLER aErrorHandler )
{
    SCH_REFERENCE_LIST referenceList;
    Hierarchy().GetSymbols( referenceList, SYMBOL_FILTER_NON_POWER, true );

    if( referenceList.GetCount() == 0 )
        return 0;

    return referenceList.CheckAnnotation( aErrorHandler );
}


void SCHEMATIC::CacheExistingAnnotation()
{
    wxCHECK2( m_project, return );

    // Cache all existing annotations in the REFDES_TRACKER
    std::shared_ptr<REFDES_TRACKER> refdesTracker = m_project->GetProjectFile().m_SchematicSettings->m_refDesTracker;

    SCH_SHEET_LIST     sheets = Hierarchy();
    SCH_REFERENCE_LIST references;

    sheets.GetSymbols( references, SYMBOL_FILTER_NON_POWER );

    for( const SCH_REFERENCE& ref : references )
    {
        refdesTracker->Insert( ref.GetCanonicalRef( false ).ToStdString() );
    }
}


bool SCHEMATIC::Contains( const SCH_REFERENCE& aRef ) const
{
    SCH_SHEET_LIST     sheets = Hierarchy();
    SCH_REFERENCE_LIST references;

    /// TODO(snh): This is horribly inefficient, we should be using refdesTracker for this.
    /// REFDES_TRACKER will need to be extended to track if a reference is currently present in the schematic
    /// as well as the units.  For now, this is relatively fast for reasonably sized schematics
    /// Famous last words...
    sheets.GetSymbols( references, SYMBOL_FILTER_NON_POWER );

    // Bases can differ where composed references meet, as U1 on _M2 and U1_M2 on the root, so the
    // package is the composed reference and the unit is compared by number
    auto packageUnit =
            []( const SCH_REFERENCE& aReference )
            {
                int unit = aReference.GetSymbol()->GetUnitCount() > 1 ? aReference.GetUnit() : 0;
                return std::make_pair( aReference.GetComposedRef(), unit );
            };

    return std::any_of( references.begin(), references.end(),
                        [&]( const SCH_REFERENCE& ref )
                        {
                            return packageUnit( ref ) == packageUnit( aRef );
                        } );
}


void SCHEMATIC::ensureVirtualRoot()
{
    if( m_rootSheet && m_rootSheet->m_Uuid == niluuid )
    {
        if( !m_rootSheet->GetScreen() )
            m_rootSheet->SetScreen( new SCH_SCREEN( this ) );

        return;
    }

    SCH_SHEET* previousRoot = m_rootSheet;

    m_rootSheet = new SCH_SHEET( this );
    const_cast<KIID&>( m_rootSheet->m_Uuid ) = niluuid;
    m_rootSheet->SetScreen( new SCH_SCREEN( this ) );

    if( previousRoot )
    {
        previousRoot->SetParent( m_rootSheet );

        if( m_rootSheet->GetScreen() )
            m_rootSheet->GetScreen()->Append( previousRoot );

        m_topLevelSheets.clear();
        m_topLevelSheets.push_back( previousRoot );
    }
}


void SCHEMATIC::ensureDefaultTopLevelSheet()
{
    // Early exit if we're already in the process of setting top-level sheets to avoid recursion
    if( m_settingTopLevelSheets )
        return;

    ensureVirtualRoot();

    if( !m_topLevelSheets.empty() )
        return;

    SCH_SHEET*  rootSheet = new SCH_SHEET( this );
    SCH_SCREEN* rootScreen = new SCH_SCREEN( this );

    rootSheet->SetScreen( rootScreen );
    rootSheet->SyncUuidToScreen();

    SetTopLevelSheets( { rootSheet } );

    SCH_SHEET_PATH rootSheetPath;
    rootSheetPath.push_back( m_rootSheet );
    rootSheetPath.push_back( rootSheet );
    rootSheetPath.SetPageNumber( wxT( "1" ) );
}


void SCHEMATIC::ensureCurrentSheetIsTopLevel()
{
    if( m_topLevelSheets.empty() )
        return;

    if( m_currentSheet->empty() || !IsTopLevelSheet( m_currentSheet->at( 0 ) ) )
    {
        m_currentSheet->clear();
        m_currentSheet->push_back( m_topLevelSheets[0] );
    }
}


void SCHEMATIC::rebuildHierarchyState( bool aResetConnectionGraph )
{
    // Loaders and importers fill screens directly, bypassing the item listeners
    if( m_textVarAdapter )
        m_textVarAdapter->MarkHierarchyChanged();

    RefreshHierarchy();

    if( aResetConnectionGraph )
    {
        m_connectivity->Clear();

        if( m_project )
            m_connectionGraph->Reset();
    }

    m_variantNames.clear();

    if( m_rootSheet && m_rootSheet->GetScreen() )
    {
        SCH_SCREENS        screens( m_rootSheet );
        std::set<wxString> variantNames = screens.GetVariantNames();
        m_variantNames.insert( variantNames.begin(), variantNames.end() );
    }

    // Also include variants from the project file that may not have any diffs yet.
    // This ensures newly created variants with no symbol changes are preserved.
    if( m_project )
    {
        for( const auto& [name, description] : Settings().m_VariantDescriptions )
            m_variantNames.insert( name );
    }
}


void SCHEMATIC::SetTopLevelSheets( const std::vector<SCH_SHEET*>& aSheets )
{
    wxCHECK_RET( !aSheets.empty(), wxS( "Cannot set empty top-level sheets!" ) );

    // Set the recursion guard early before any calls to ensureDefaultTopLevelSheet()
    bool wasAlreadySetting = m_settingTopLevelSheets;
    m_settingTopLevelSheets = true;

    std::vector<SCH_SHEET*> validSheets;
    validSheets.reserve( aSheets.size() );

    for( SCH_SHEET* sheet : aSheets )
    {
        // Skip null sheets and virtual roots (which have niluuid)
        if( sheet && sheet->m_Uuid != niluuid )
            validSheets.push_back( sheet );
    }

    if( validSheets.empty() )
    {
        // Guard against re-entry to prevent infinite recursion
        if( !wasAlreadySetting )
            ensureDefaultTopLevelSheet();

        m_settingTopLevelSheets = wasAlreadySetting;
        return;
    }

    ensureVirtualRoot();

    std::set<SCH_SHEET*> desiredSheets( validSheets.begin(), validSheets.end() );

    if( m_rootSheet->GetScreen() )
    {
        for( SCH_ITEM* item : m_rootSheet->GetScreen()->Items() )
        {
            SCH_SHEET* sheet = dynamic_cast<SCH_SHEET*>( item );

            if( sheet && !desiredSheets.contains( sheet ) )
                delete sheet;
        }

        m_rootSheet->GetScreen()->Clear( false );
    }

    m_currentSheet->clear();
    m_topLevelSheets.clear();

    for( SCH_SHEET* sheet : validSheets )
    {
        // Parent to the root sheet, not the root screen. SCH_SCREEN::Append() reparents to
        // itself, so this has to follow it. A headless import reaches the schematic through
        // the sheet, and SCHEMATIC::AdoptContent() parents the same way.
        if( m_rootSheet->GetScreen() )
            m_rootSheet->GetScreen()->Append( sheet );

        sheet->SetParent( m_rootSheet );
        m_topLevelSheets.push_back( sheet );
    }

    ensureCurrentSheetIsTopLevel();
    rebuildHierarchyState( true );

    // A single top level sheet recovered its packages when it loaded
    if( validSheets.size() > 1 )
        m_hierarchy.RecoverPackageRefs();

    m_settingTopLevelSheets = wasAlreadySetting;
}


void SCHEMATIC::AdoptContent( SCHEMATIC_CONTENT&& aContent ) noexcept
{
    wxCHECK_RET( aContent.connectionGraph && aContent.connectionGraph->m_ownedNetChains,
                 wxS( "AdoptContent requires a staged graph with its own netchain manager" ) );

    SCH_SHEET*  target = aContent.targetSheet ? aContent.targetSheet : m_rootSheet;
    SCH_SCREEN* outgoingScreen = nullptr;

    // Replacing the screen while also replacing the top level sheets frees the outgoing sheets
    // twice, once through the screen's R-tree and once through the sheet list
    wxCHECK_RET( !aContent.screen || aContent.topLevelSheets.empty(),
                 wxS( "AdoptContent cannot replace both the screen and the top level sheets" ) );

    // The virtual root's screen owns the top level sheets through its R-tree, so replacing it
    // outright frees sheets that m_topLevelSheets still names
    wxCHECK_RET( !aContent.screen || target != m_rootSheet,
                 wxS( "AdoptContent cannot replace the virtual root screen" ) );

    // Replacing the top level sheets deletes the outgoing ones and everything below them, so the
    // only coherent target is the virtual root whose container index is being replaced with it
    wxCHECK_RET( aContent.topLevelSheets.empty() || target == m_rootSheet,
                 wxS( "AdoptContent can only replace the top level sheets through the virtual root" ) );

    m_connectivity->Clear();

    if( aContent.screen )
    {
        // A sheet and its screen are one identity to the rest of the schematic, so the
        // incoming screen inherits the identity of the sheet it is hung on.
        aContent.screen->m_uuid = target->m_Uuid;
        aContent.screen->IncRefCount();
        outgoingScreen = std::exchange( target->m_screen, aContent.screen.release() );
    }
    else if( SCH_SCREEN* screen = target->GetScreen() )
    {
        screen->m_rtree = std::move( aContent.screenItems );

        if( aContent.screenLibSymbols )
            screen->m_libSymbols.swap( aContent.screenLibSymbols->m_libSymbols );

        --screen->m_modification_sync;
        screen->BumpConnectivityRevision();

        // The index now owns what it names, so the staged items lose their owners.
        for( std::unique_ptr<SCH_ITEM>& item : aContent.itemOwners )
            item.release();
    }

    std::vector<SCH_SHEET*> outgoingTopLevelSheets;

    if( !aContent.topLevelSheets.empty() )
    {
        outgoingTopLevelSheets.swap( m_topLevelSheets );
        m_topLevelSheets = std::move( aContent.topLevelSheets );

        for( SCH_SHEET* sheet : m_topLevelSheets )
            sheet->SetParent( m_rootSheet );
    }

    m_hierarchy.swap( aContent.hierarchy );
    RefreshRefSuffixes();

    if( aContent.currentSheet )
        m_currentSheet->Swap( *aContent.currentSheet );

    m_labelToPageRefsMap.clear();

    CONNECTION_GRAPH* outgoingGraph = std::exchange( m_connectionGraph, aContent.connectionGraph.release() );

    // The outgoing graph, deleted below, still points at a replaced manager
    std::unique_ptr<SCH_CONNECTIVITY::NETCHAIN_MANAGER> outgoingNetChains;

    if( aContent.preserveNetChains )
        m_connectionGraph->BorrowNetChains( *m_netChains );
    else
        outgoingNetChains = std::exchange( m_netChains, m_connectionGraph->ReleaseNetChains() );

    m_connectionGraph->SetSchematic( this );


    // The hierarchy and the current sheet named sheets that the outgoing screen and the
    // outgoing top level sheets own, so neither could be destroyed before now.
    for( SCH_SHEET* sheet : outgoingTopLevelSheets )
        delete sheet;

    if( outgoingScreen )
    {
        outgoingScreen->DecRefCount();

        if( outgoingScreen->GetRefCount() == 0 )
            delete outgoingScreen;
    }

    if( aContent.embeddedFiles )
    {
        *GetEmbeddedFiles() = std::move( *aContent.embeddedFiles );
        Settings().m_SchDrawingSheetFileName.swap( aContent.drawingSheetFileName );
    }

    // Anything still reachable once the outgoing sheets and screen are gone survived the adoption
    // while holding SCH_CONNECTIONs that name the outgoing graph. Symbol and sheet pins carry
    // their own connection maps, so the indexed items alone are not enough, and Recalculate only
    // re-points what it considers dirty.
    SCH_SCREENS retained( Root() );

    for( SCH_SCREEN* screen = retained.GetFirst(); screen; screen = retained.GetNext() )
    {
        for( SCH_ITEM* item : screen->Items() )
        {
            item->SetConnectionGraph( m_connectionGraph );

            if( SCH_SYMBOL* symbol = dynamic_cast<SCH_SYMBOL*>( item ) )
            {
                for( std::unique_ptr<SCH_PIN>& pin : symbol->GetRawPins() )
                    pin->SetConnectionGraph( m_connectionGraph );
            }
            else if( SCH_SHEET* sheet = dynamic_cast<SCH_SHEET*>( item ) )
            {
                for( SCH_SHEET_PIN* pin : sheet->GetPins() )
                    pin->SetConnectionGraph( m_connectionGraph );
            }
        }
    }

    delete outgoingGraph;

    if( m_textVarAdapter )
        m_textVarAdapter->RebuildIndex();
}


SCH_SCREEN* SCHEMATIC::RootScreen() const
{
    // Virtual root's screen is just a container - return the first top-level sheet's screen
    // which is what callers actually want
    if( !m_topLevelSheets.empty() && m_topLevelSheets[0] )
        return m_topLevelSheets[0]->GetScreen();

    return nullptr;
}


SCH_SHEET_LIST SCHEMATIC::Hierarchy() const
{
    wxCHECK( !m_hierarchy.empty(), m_hierarchy );

    return m_hierarchy;
}


bool SCHEMATIC::IsHierarchyModified() const
{
    return !m_hierarchy.empty() && m_hierarchy.IsModified();
}


void SCHEMATIC::RefreshHierarchy()
{
    ensureDefaultTopLevelSheet();
    m_hierarchy = BuildSheetListSortedByPageNumbers();

    if( m_textVarAdapter )
        m_textVarAdapter->SyncToHierarchy();

    RefreshRefSuffixes();
}


void SCHEMATIC::RefreshRefSuffixes()
{
    SCH_SYMBOL::BumpRefGeneration();

    m_refSuffixes.clear();
    m_refSuffixesBySheetHash.clear();
    m_hasRefSuffixFields = false;

    for( const SCH_SHEET_PATH& path : m_hierarchy )
    {
        if( const SCH_FIELD* field = std::as_const( *path.Last() ).GetField( FIELD_T::SHEET_REF_SUFFIX ) )
            m_hasRefSuffixFields |= !field->GetText().IsEmpty();

        wxString suffix = path.ComposeRefSuffix();

        m_refSuffixesBySheetHash.emplace( path.GetCurrentHash(), suffix );

        if( !suffix.IsEmpty() )
            m_refSuffixes.emplace( path.Path(), std::move( suffix ) );
    }
}


const wxString* SCHEMATIC::findRefSuffix( const SCH_SHEET_PATH& aPath ) const
{
    if( !HasRefSuffixes() )
        return nullptr;

    if( auto it = m_refSuffixesBySheetHash.find( aPath.GetCurrentHash() ); it != m_refSuffixesBySheetHash.end() )
        return &it->second;

    // A path built apart from the hierarchy may hash differently, as one differing only in the virtual root does
    auto it = m_refSuffixes.find( aPath.PathRef() );

    return it == m_refSuffixes.end() ? nullptr : &it->second;
}


wxString SCHEMATIC::GetRefSuffix( const SCH_SHEET_PATH& aPath ) const
{
    const wxString* suffix = findRefSuffix( aPath );

    return suffix ? *suffix : wxString();
}


void SCHEMATIC::AppendRefSuffix( wxString& aRef, const SCH_SHEET_PATH& aPath ) const
{
    if( const wxString* suffix = findRefSuffix( aPath ) )
        aRef += *suffix;
}


wxString SCHEMATIC::GetRefSuffix( const KIID_PATH& aPath ) const
{
    // Designs without suffixes skip the path hash
    if( !HasRefSuffixes() )
        return wxEmptyString;

    auto it = m_refSuffixes.find( aPath );

    return it == m_refSuffixes.end() ? wxString() : it->second;
}


std::optional<wxString> SCHEMATIC::spanningPackageSuffix( const SCH_SYMBOL* aSymbol, const KIID_PATH& aPath ) const
{
    if( aSymbol->GetUnitCount() <= 1 )
        return std::nullopt;

    std::lock_guard<std::mutex> lock( m_packageSuffixesMutex );
    updatePackageSuffixes();

    if( m_packageSuffixes.empty() )
        return std::nullopt;

    if( auto it = m_packageSuffixes.find( { aSymbol->m_Uuid, aPath } ); it != m_packageSuffixes.end() )
        return it->second;

    return std::nullopt;
}


wxString SCHEMATIC::GetPackageRefSuffix( const SCH_SYMBOL* aSymbol, const SCH_SHEET_PATH& aPath ) const
{
    if( !HasRefSuffixes() )
        return wxEmptyString;

    if( std::optional<wxString> suffix = spanningPackageSuffix( aSymbol, aPath.PathRef() ) )
        return *suffix;

    return GetRefSuffix( aPath );
}


wxString SCHEMATIC::GetPackageRefSuffix( const SCH_SYMBOL* aSymbol, const KIID_PATH& aPath ) const
{
    if( !HasRefSuffixes() )
        return wxEmptyString;

    if( std::optional<wxString> suffix = spanningPackageSuffix( aSymbol, aPath ) )
        return *suffix;

    return GetRefSuffix( aPath );
}


wxString SCHEMATIC::GetUnitRefSuffix( const SCH_SYMBOL* aSymbol, const SCH_SHEET_PATH& aPath, int aUnit ) const
{
    if( !HasRefSuffixes() )
        return wxEmptyString;

    {
        std::lock_guard<std::mutex> lock( m_packageSuffixesMutex );
        updatePackageSuffixes();

        auto group = m_packageUnitSuffixes.find( { aSymbol->GetBaseRef( &aPath ), aSymbol->GetLibId().Format() } );

        if( group != m_packageUnitSuffixes.end() )
        {
            if( auto unit = group->second.find( aUnit ); unit != group->second.end() )
                return unit->second;
        }
    }

    // An unplaced unit belongs to the package as a whole
    return GetPackageRefSuffix( aSymbol, aPath );
}


bool SCHEMATIC::CopiesSelectDifferentUnits( const SCH_SYMBOL* aSymbol ) const
{
    if( aSymbol->GetUnitCount() < 2 )
        return false;

    std::lock_guard<std::mutex> lock( m_packageSuffixesMutex );
    updatePackageSuffixes();
    return m_unitSplitSymbols.contains( aSymbol->m_Uuid );
}


std::string SCHEMATIC::FormatRefSuffixes() const
{
    std::map<KIID_PATH, std::vector<std::pair<KIID, wxString>>> packagesOn;

    for( const auto& [key, suffix] : PackageRefSuffixes() )
        packagesOn[key.second].emplace_back( key.first, suffix );

    std::string reply = std::string( MAIL_SCH_REF_SUFFIXES_TAG ) + "\n";

    for( const SCH_SHEET_PATH& path : m_hierarchy )
    {
        const wxString sheet = path.PathAsString();
        reply += sheet.ToStdString() + "\t" + std::string( GetRefSuffix( path ).ToUTF8() ) + "\n";

        // A footprint placed from such an instance carries the package suffix in its reference
        for( const auto& [symbol, suffix] : packagesOn[path.Path()] )
            reply += ( sheet + symbol.AsString() ).ToStdString() + "\t" + std::string( suffix.ToUTF8() ) + "\n";
    }

    return reply;
}


std::set<KIID> SCHEMATIC::SplitUnitSymbols() const
{
    std::lock_guard<std::mutex> lock( m_packageSuffixesMutex );
    updatePackageSuffixes();
    return m_unitSplitSymbols;
}


std::map<std::pair<KIID, KIID_PATH>, wxString> SCHEMATIC::PackageRefSuffixes() const
{
    if( !HasRefSuffixes() )
        return {};

    std::lock_guard<std::mutex> lock( m_packageSuffixesMutex );
    updatePackageSuffixes();
    return m_packageSuffixes;
}


void SCHEMATIC::updatePackageSuffixes() const
{
    const uint64_t generation = SCH_SYMBOL::RefGeneration();

    if( m_packageSuffixesGeneration == generation )
        return;

    struct MEMBER
    {
        KIID      symbol;
        KIID_PATH path;
        int       unit;
        wxString  suffix;
    };

    std::map<std::pair<wxString, wxString>, std::vector<MEMBER>> groups;
    std::map<std::pair<wxString, wxString>, std::set<int>>       units;
    std::set<std::pair<wxString, wxString>>                      repeated;
    std::map<KIID, int>                                          firstUnit;

    // Reused sheets share a screen, so scan each screen once
    std::unordered_map<const SCH_SCREEN*, std::vector<const SCH_SYMBOL*>> multiUnitSymbols;

    m_unitSplitSymbols.clear();

    for( const SCH_SHEET_PATH& path : m_hierarchy )
    {
        auto [screenSymbols, scan] = multiUnitSymbols.try_emplace( path.LastScreen() );

        if( scan )
        {
            for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
            {
                const SCH_SYMBOL* symbol = static_cast<const SCH_SYMBOL*>( item );

                if( symbol->GetUnitCount() > 1 )
                    screenSymbols->second.push_back( symbol );
            }
        }

        for( const SCH_SYMBOL* symbol : screenSymbols->second )
        {
            SCH_SYMBOL_INSTANCE instance;

            if( !symbol->GetInstance( instance, path.PathRef() ) )
                continue;

            if( auto [it, inserted] = firstUnit.emplace( symbol->m_Uuid, instance.m_Unit );
                    !inserted && it->second != instance.m_Unit )
            {
                m_unitSplitSymbols.insert( symbol->m_Uuid );
            }

            if( instance.m_Reference.IsEmpty() || instance.m_Reference.EndsWith( wxS( "?" ) ) )
                continue;

            std::pair<wxString, wxString> key( instance.m_Reference, symbol->GetLibId().Format() );

            if( !units[key].insert( instance.m_Unit ).second )
                repeated.insert( key );

            const wxString* suffix = findRefSuffix( path );

            groups[key].push_back( { symbol->m_Uuid, path.PathRef(), instance.m_Unit, suffix ? *suffix : wxString() } );
        }
    }

    m_packageSuffixes.clear();
    m_packageUnitSuffixes.clear();

    for( const auto& [key, members] : groups )
    {
        if( repeated.count( key ) )
            continue;

        wxString lowest = members.front().suffix;

        for( const MEMBER& member : members )
            lowest = std::min( lowest, member.suffix );

        for( const MEMBER& member : members )
        {
            if( member.suffix != lowest )
                m_packageSuffixes[{ member.symbol, member.path }] = lowest;
        }

        if( std::ranges::any_of( members, [&]( const MEMBER& m ) { return m.suffix != lowest; } ) )
        {
            for( const MEMBER& member : members )
                m_packageUnitSuffixes[key][member.unit] = member.suffix;
        }
    }

    m_packageSuffixesGeneration = generation;
}


std::vector<std::pair<SCH_SHEET_PATH, SCH_SHEET_PATH>> SCHEMATIC::RefSuffixCollisions( bool aIncludeEmpty ) const
{
    std::vector<std::pair<SCH_SHEET_PATH, SCH_SHEET_PATH>>                  collisions;
    std::map<std::pair<const SCH_SCREEN*, wxString>, const SCH_SHEET_PATH*> firstUse;

    for( const SCH_SHEET_PATH& path : m_hierarchy )
    {
        const wxString suffix = GetRefSuffix( path );

        if( suffix.IsEmpty() && !aIncludeEmpty )
            continue;

        auto [it, inserted] = firstUse.emplace( std::make_pair( path.LastScreen(), suffix ), &path );

        if( !inserted )
            collisions.emplace_back( path, *it->second );
    }

    return collisions;
}


void SCHEMATIC::GetContextualTextVars( wxArrayString* aVars ) const
{
    auto add =
            [&]( const wxString& aVar )
            {
                if( !alg::contains( *aVars, aVar ) )
                    aVars->push_back( aVar );
            };

    add( wxT( "#" ) );
    add( wxT( "##" ) );
    add( wxT( "SHEETPATH" ) );
    add( wxT( "SHEETNAME" ) );
    add( wxT( "FILENAME" ) );
    add( wxT( "FILEPATH" ) );
    add( wxT( "PROJECTNAME" ) );
    add( wxT( "VARIANT" ) );
    add( wxT( "VARIANT_DESC" ) );

    if( !CurrentSheet().empty() )
        CurrentSheet().LastScreen()->GetTitleBlock().GetContextualTextVars( aVars );

    for( std::pair<wxString, wxString> entry : m_project->GetTextVars() )
        add( entry.first );
}


bool SCHEMATIC::ResolveTextVar( const SCH_SHEET_PATH* aSheetPath, wxString* token, int aDepth ) const
{
    wxCHECK( aSheetPath, false );

    if( token->IsSameAs( wxT( "#" ) ) )
    {
        *token = aSheetPath->GetPageNumber();
        return true;
    }
    else if( token->IsSameAs( wxT( "##" ) ) )
    {
        int i = 0;

        for( SCH_SHEET* sheet : GetTopLevelSheets() )
            i += sheet->CountSheets();

        *token = wxString::Format( "%i", i );
        return true;
    }
    else if( token->IsSameAs( wxT( "SHEETPATH" ) ) )
    {
        *token = aSheetPath->PathHumanReadable();
        return true;
    }
    else if( token->IsSameAs( wxT( "SHEETNAME" ) ) )
    {
        *token = aSheetPath->Last()->GetName();
        return true;
    }
    else if( token->IsSameAs( wxT( "FILENAME" ) ) )
    {
        wxFileName fn( GetFileName() );
        *token = fn.GetFullName();
        return true;
    }
    else if( token->IsSameAs( wxT( "FILEPATH" ) ) )
    {
        wxFileName fn( GetFileName() );
        *token = fn.GetFullPath();
        return true;
    }
    else if( token->IsSameAs( wxT( "PROJECTNAME" ) ) )
    {
        *token = m_project->GetProjectName();
        return true;
    }
    else if( token->IsSameAs( wxT( "VARIANTNAME" ) ) || token->IsSameAs( wxT( "VARIANT" ) ) )
    {
        *token = m_currentVariant;
        return true;
    }
    else if( token->IsSameAs( wxT( "VARIANT_DESC" ) ) )
    {
        *token = GetVariantDescription( m_currentVariant );
        return true;
    }

    // aSheetPath->LastScreen() can be null during schematic loading
    if( aSheetPath->LastScreen()
            && aSheetPath->LastScreen()->GetTitleBlock().TextVarResolver( token, m_project, INTERNAL ) )
    {
        return true;
    }

    if( m_project->TextVarResolver( token ) )
        return true;

    return false;
}


wxString SCHEMATIC::GetFileName() const
{
    // With virtual root pattern, m_rootSheet is the virtual root with no file
    // Return filename from first top-level sheet if available
    if( !IsValid() )
        return wxString( wxEmptyString );

    if( !m_topLevelSheets.empty() && m_topLevelSheets[0]->GetScreen() )
        return m_topLevelSheets[0]->GetScreen()->GetFileName();

    return wxString( wxEmptyString );
}


SCHEMATIC_SETTINGS& SCHEMATIC::Settings() const
{
    if( !m_project )
    {
        static SCHEMATIC_SETTINGS defaultSettings( nullptr, "schematic" );
        return defaultSettings;
    }
    wxASSERT( m_project );
    return *m_project->GetProjectFile().m_SchematicSettings;
}


ERC_SETTINGS& SCHEMATIC::ErcSettings() const
{
    wxASSERT( m_project );
    return *m_project->GetProjectFile().m_ErcSettings;
}


std::vector<SCH_MARKER*> SCHEMATIC::ResolveERCExclusions()
{
    SCH_SHEET_LIST sheetList = Hierarchy();
    ERC_SETTINGS&  settings = ErcSettings();

    settings.m_ErcExclusions.insert( m_unresolvedErcExclusions.begin(), m_unresolvedErcExclusions.end() );
    m_unresolvedErcExclusions.clear();

    // Child exclusions need the loaded hierarchy to recover nonpersistent item IDs.
    for( const auto& [markerData, comment] : settings.m_ErcExclusionsLegacy )
    {
        ERC_EXCLUSION exclusion = ERC_EXCLUSION::FromLegacyStrings( sheetList, markerData, comment );

        if( !exclusion.GetSortKey().empty() )
        {
            // Legacy format can sometimes have the same exclusion multiple times,
            // without and with a comment.  If this happens, replace the existing one
            // if we can go from no comment to comment
            auto [it, inserted] = settings.m_ErcExclusions.insert( exclusion );

            if( !inserted && !comment.empty() && it->GetComment().empty() )
            {
                ERC_EXCLUSION updated = *it;
                updated.SetComment( comment );
                settings.m_ErcExclusions.erase( it );
                settings.m_ErcExclusions.insert( updated );
            }
        }
    }

    settings.m_ErcExclusionsLegacy.clear();

    using GROUP_ANCHOR = std::variant<KIID, std::pair<int, int>>;
    using GROUP_KEY = std::tuple<int, KIID_PATH, GROUP_ANCHOR>;
    std::map<GROUP_KEY, SCH_MARKER*> groupMarkers;
    using NC_GROUPS = std::map<std::pair<KIID_PATH, VECTOR2I>, SCH_CONNECTIVITY::NO_CONNECT_PIN_CONFLICT,
                               SCH_CONNECTIVITY::SHEET_POSITION_LESS>;
    std::optional<NC_GROUPS> ncGroups;
    std::optional<std::map<GROUP_KEY, KIID>> ncFlagGroups;
    std::optional<std::map<GROUP_KEY, KIID>> hierarchyGroups;
    std::optional<std::vector<SCH_CONNECTIVITY::LABEL_WIRE_CONFLICT>> labelWireGroups;
    std::optional<std::vector<SCH_CONNECTIVITY::FOUR_WAY_JUNCTION>> fourWayGroups;

    const auto groupKey =
            [&]( const SCH_MARKER& aMarker ) -> std::optional<GROUP_KEY>
            {
                const auto error = std::static_pointer_cast<ERC_ITEM>( aMarker.GetRCItem() );

                const bool ncPin = error->GetErrorCode() == ERCE_NOCONNECT_CONNECTED
                                   && !error->MainItemHasSheetPath() && !error->AuxItemHasSheetPath();

                static const std::set<int> groupedCodes = { ERCE_WIRE_DANGLING, ERCE_BUS_TO_NET_CONFLICT,
                                                            ERCE_BUS_TO_BUS_CONFLICT, ERCE_NOCONNECT_CONNECTED,
                                                            ERCE_NOCONNECT_NOT_CONNECTED, ERCE_PIN_NOT_CONNECTED,
                                                            ERCE_LABEL_MULTIPLE_WIRES, ERCE_FOUR_WAY_JUNCTION,
                                                            ERCE_HIERACHICAL_LABEL };

                if( !ADVANCED_CFG::GetCfg().m_ConnectivityEngine || !groupedCodes.contains( error->GetErrorCode() )
                    || !error->IsSheetSpecific() )
                {
                    return std::nullopt;
                }

                if( error->GetErrorCode() == ERCE_FOUR_WAY_JUNCTION )
                {
                    if( error->MainItemHasSheetPath() || error->AuxItemHasSheetPath() )
                        return std::nullopt;

                    if( !fourWayGroups )
                        fourWayGroups = m_connectivity->Engine().FourWayJunctions();

                    const KIID_PATH& path = error->GetSpecificSheetPath().PathRef();
                    const VECTOR2I position = aMarker.GetPosition();
                    const auto group = std::lower_bound( fourWayGroups->begin(), fourWayGroups->end(),
                            std::tie( path, position.x, position.y ),
                            []( const auto& junction, const auto& location )
                            {
                                return std::tie( junction.sheet, junction.position.x, junction.position.y ) < location;
                            } );

                    if( group == fourWayGroups->end() || group->sheet != path || group->position != position )
                        return std::nullopt;

                    for( const KIID& id : error->GetIDs() )
                    {
                        if( !std::binary_search( group->equivalentItems.begin(), group->equivalentItems.end(), id ) )
                            return std::nullopt;
                    }

                    return GROUP_KEY{ ERCE_FOUR_WAY_JUNCTION, path, std::pair{ position.x, position.y } };
                }

                const SCH_ITEM* main = ResolveItem( error->GetMainItemID(), nullptr, true );

                if( !main || main->GetPosition() != aMarker.GetPosition() )
                    return std::nullopt;

                if( error->GetErrorCode() == ERCE_PIN_NOT_CONNECTED )
                {
                    if( main->Type() != SCH_PIN_T )
                        return std::nullopt;

                    // Power-symbol errors identify individual pins, not a canonical witness for an island
                    if( static_cast<const SCH_PIN*>( main )->GetParentSymbol()->IsPower() )
                        return std::nullopt;
                }

                const KIID_PATH& path = error->GetSpecificSheetPath().PathRef();
                const auto instance = m_connectivity->Keys().FindInstance( path );

                if( !instance )
                    return std::nullopt;

                if( error->GetErrorCode() == ERCE_LABEL_MULTIPLE_WIRES )
                {
                    if( ( main->Type() != SCH_LABEL_T
                            && main->Type() != SCH_GLOBAL_LABEL_T
                            && main->Type() != SCH_HIER_LABEL_T )
                        || error->MainItemHasSheetPath()
                        || error->AuxItemHasSheetPath() )
                    {
                        return std::nullopt;
                    }

                    if( !labelWireGroups )
                        labelWireGroups = m_connectivity->Engine().LabelWireConflicts();

                    const auto group = std::find_if( labelWireGroups->begin(), labelWireGroups->end(),
                                                     [&]( const auto& conflict )
                                                     {
                                                         return conflict.sheet == path
                                                                 && conflict.position == aMarker.GetPosition();
                                                     } );

                    if( group == labelWireGroups->end() )
                        return std::nullopt;

                    for( const KIID& id : error->GetIDs() )
                    {
                        if( id != main->m_Uuid && !std::binary_search( group->wires.begin(), group->wires.end(), id ) )
                            return std::nullopt;
                    }

                    return GROUP_KEY{ ERCE_LABEL_MULTIPLE_WIRES, path, group->label };
                }

                if( error->GetErrorCode() == ERCE_HIERACHICAL_LABEL )
                {
                    if( !error->MainItemHasSheetPath()
                        || error->AuxItemHasSheetPath()
                        || error->GetMainItemSheetPath().PathRef() != path )
                    {
                        return std::nullopt;
                    }

                    if( !hierarchyGroups )
                    {
                        hierarchyGroups.emplace();

                        for( const auto& diagnostic : m_connectivity->Engine().HierarchyErrors() )
                        {
                            for( const KIID& id : diagnostic.equivalentItems )
                            {
                                hierarchyGroups->emplace( GROUP_KEY{ ERCE_HIERACHICAL_LABEL, diagnostic.sheet, id },
                                                          diagnostic.item );
                            }
                        }
                    }

                    const auto found = hierarchyGroups->find( { ERCE_HIERACHICAL_LABEL, path, main->m_Uuid } );

                    if( found == hierarchyGroups->end() )
                        return std::nullopt;

                    return GROUP_KEY{ ERCE_HIERACHICAL_LABEL, path, found->second };
                }

                if( ncPin )
                {
                    if( !ncGroups )
                    {
                        ncGroups.emplace();

                        for( auto& group : m_connectivity->Engine().NoConnectPinConflicts() )
                            ncGroups->emplace( std::make_pair( group.sheet, group.position ), std::move( group ) );
                    }

                    const auto found = ncGroups->find( { path, aMarker.GetPosition() } );

                    if( found == ncGroups->end() )
                        return std::nullopt;

                    const auto& group = found->second;
                    const auto isPin =
                            [&]( const KIID& id )
                            {
                                return std::binary_search( group.pins.begin(), group.pins.end(), id );
                            };

                    if( !isPin( error->GetMainItemID() ) )
                        return std::nullopt;

                    for( const KIID& id : error->GetIDs() )
                    {
                        if( id == niluuid )
                            continue;

                        if( !m_connectivity->GetSubgraphForItem( id, path )
                            || ( !isPin( id ) && !std::binary_search( group.others.begin(), group.others.end(), id ) ) )
                        {
                            return std::nullopt;
                        }
                    }

                    return GROUP_KEY{ error->GetErrorCode(), path, group.pins.front() };
                }

                if( error->GetErrorCode() == ERCE_NOCONNECT_CONNECTED
                    || error->GetErrorCode() == ERCE_NOCONNECT_NOT_CONNECTED )
                {
                    if( !error->MainItemHasSheetPath()
                        || error->AuxItemHasSheetPath()
                        || error->GetMainItemSheetPath().PathRef() != path )
                    {
                        return std::nullopt;
                    }

                    KIID flag = niluuid;

                    for( const KIID& id : error->GetIDs() )
                    {
                        const SCH_ITEM* item = ResolveItem( id, nullptr, true );

                        if( item && item->Type() == SCH_NO_CONNECT_T )
                            flag = id;
                    }

                    const auto& islandOf = m_connectivity->Published().Auxiliary().IslandOf();
                    const auto flagIsland = islandOf.find( { flag, *instance } );

                    if( flagIsland == islandOf.end() )
                        return std::nullopt;

                    if( !ncFlagGroups )
                    {
                        ncFlagGroups.emplace();

                        for( const auto& diagnostic : m_connectivity->Engine().NoConnectFlagErrors() )
                        {
                            const auto inst = m_connectivity->Keys().FindInstance( diagnostic.sheet );
                            const auto record = inst ? islandOf.find( { diagnostic.flag, *inst } ) : islandOf.end();

                            if( record == islandOf.end() )
                                continue;

                            const int code = diagnostic.connected ? ERCE_NOCONNECT_CONNECTED
                                                                  : ERCE_NOCONNECT_NOT_CONNECTED;
                            ncFlagGroups->emplace( GROUP_KEY{ code, diagnostic.sheet, record->second.anchor },
                                                   diagnostic.flag );
                        }
                    }

                    const auto group = ncFlagGroups->find( { error->GetErrorCode(), path, flagIsland->second.anchor } );

                    if( group == ncFlagGroups->end() )
                        return std::nullopt;

                    const auto& rows = m_connectivity->Published().Rows();
                    const auto flagRow = rows.find( { flag, *instance } );

                    if( flagRow == rows.end() )
                        return std::nullopt;

                    for( const KIID& id : error->GetIDs() )
                    {
                        if( id == niluuid || id == flag )
                            continue;

                        const SCH_ITEM* item = ResolveItem( id, nullptr, true );
                        const auto row = rows.find( { id, *instance } );

                        if( !item || item->Type() != SCH_PIN_T
                            || row == rows.end()
                            || row->second.component != flagRow->second.component
                            || !m_connectivity->GetSubgraphForItem( id, path ) )
                        {
                            return std::nullopt;
                        }
                    }

                    return GROUP_KEY{ error->GetErrorCode(), path, group->second };
                }

                const auto& islands = m_connectivity->Published().Auxiliary().IslandOf();
                std::optional<GROUP_KEY> key;

                for( const KIID& id : error->GetIDs() )
                {
                    if( id == niluuid )
                        continue;

                    const auto island = islands.find( { id, *instance } );

                    if( !m_connectivity->GetSubgraphForItem( id, path )
                        || island == islands.end()
                        || ( key && std::get<2>( *key ) != GROUP_ANCHOR{ island->second.anchor } ) )
                    {
                        return std::nullopt;
                    }

                    key = GROUP_KEY{ error->GetErrorCode(), path, island->second.anchor };
                }

                return key;
            };

    std::set<ERC_EXCLUSION, ERC_EXCLUSION_COMPARE> legacyPathlessExclusions;
    std::optional<std::vector<SCH_CONNECTIVITY::OFF_GRID_ENDPOINT>> offGridEndpoints;

    const auto findPathless =
            [&]( const ERC_EXCLUSION& aLookup )
            {
                kiapi::schematic::ErcExclusion legacy = aLookup.ToProto();
                legacy.mutable_marker()->clear_sheet_specific_path();
                legacy.mutable_marker()->clear_main_item_sheet_path();
                legacy.mutable_marker()->clear_aux_item_sheet_path();
                auto found = settings.m_ErcExclusions.find( ERC_EXCLUSION::FromProto( legacy ) );

                if( found != settings.m_ErcExclusions.end() )
                    legacyPathlessExclusions.insert( *found );

                return found;
            };

    for( const SCH_SHEET_PATH& sheet : sheetList )
    {
        for( SCH_ITEM* item : sheet.LastScreen()->Items().OfType( SCH_MARKER_T ) )
        {
            SCH_MARKER* marker = static_cast<SCH_MARKER*>( item );
            ERC_EXCLUSION lookup = ERC_EXCLUSION::FromMarker( *marker );
            auto          it = settings.m_ErcExclusions.find( lookup );

            const auto error = std::static_pointer_cast<ERC_ITEM>( marker->GetRCItem() );

            if( it == settings.m_ErcExclusions.end()
                && !settings.m_ErcExclusions.empty()
                && error->IsSheetSpecific()
                && error->GetSpecificSheetPath().PathRef() == sheet.PathRef() )
            {
                const bool engine = ADVANCED_CFG::GetCfg().m_ConnectivityEngine;
                const bool hasMain = error->MainItemHasSheetPath();
                const bool hasAux = error->AuxItemHasSheetPath();
                const bool mainHere = hasMain && error->GetMainItemSheetPath().PathRef() == sheet.PathRef();
                const bool auxHere = hasAux && error->GetAuxItemSheetPath().PathRef() == sheet.PathRef();

                switch( error->GetErrorCode() )
                {
                case ERCE_PIN_NOT_CONNECTED:
                    if( engine && !hasMain && !hasAux && sheet.Last()->IsTopLevelSheet() )
                    {
                        const SCH_ITEM* source = ResolveItem( error->GetMainItemID(), nullptr, true );

                        // Root-label exclusions predating instance-specific ERC omitted the sheet path
                        if( source && source->Type() == SCH_HIER_LABEL_T )
                            it = findPathless( lookup );
                    }

                    break;

                case ERCE_GENERIC_WARNING:
                case ERCE_GENERIC_ERROR:
                case ERCE_UNRESOLVED_VARIABLE:
                case ERCE_VARIANT_SYMBOL_INVALID:
                case ERCE_VARIANT_SYMBOL_INCOMPATIBLE:
                    if( !marker->IsExcluded() && mainHere && !hasAux )
                    {
                        // Older sheet-specific exclusions omitted the main item's sheet path
                        kiapi::schematic::ErcExclusion previous = lookup.ToProto();
                        previous.mutable_marker()->clear_main_item_sheet_path();
                        it = settings.m_ErcExclusions.find( ERC_EXCLUSION::FromProto( previous ) );
                    }

                    break;

                case ERCE_UNDEFINED_NETCLASS:
                case ERCE_ENDPOINT_OFF_GRID:
                case ERCE_FOOTPRINT_LINK_ISSUES:
                case ERCE_LIB_SYMBOL_ISSUES:
                case ERCE_LIB_SYMBOL_MISMATCH:
                case ERCE_SIMULATION_MODEL:
                case ERCE_FOOTPRINT_FILTERS:
                case ERCE_PIN_MAP_UNMAPPED_PIN:
                    // Older source diagnostics excluded the item across all of its sheet instances
                    if( !marker->IsExcluded() && mainHere && !hasAux )
                        it = findPathless( lookup );

                    if( it == settings.m_ErcExclusions.end()
                        && engine
                        && mainHere
                        && !hasAux
                        && error->GetErrorCode() == ERCE_ENDPOINT_OFF_GRID )
                    {
                        if( !offGridEndpoints )
                        {
                            offGridEndpoints =
                                    m_connectivity->Engine().OffGridEndpoints( Settings().m_ConnectionGridSize );
                        }

                        for( const SCH_CONNECTIVITY::OFF_GRID_ENDPOINT& endpoint : *offGridEndpoints )
                        {
                            if( endpoint.sheet != sheet.PathRef()
                                || endpoint.item != error->GetMainItemID()
                                || endpoint.position != marker->GetPosition() )
                            {
                                continue;
                            }

                            for( const auto& [pin, position] : endpoint.equivalentPins )
                            {
                                std::shared_ptr<ERC_ITEM> alternate = ERC_ITEM::Create( ERCE_ENDPOINT_OFF_GRID );
                                alternate->SetItems( std::vector<KIID>{ pin } );
                                alternate->SetSheetSpecificPath( sheet );
                                alternate->SetItemsSheetPaths( sheet );
                                SCH_MARKER witness( std::move( alternate ), position );
                                const ERC_EXCLUSION candidate = ERC_EXCLUSION::FromMarker( witness );
                                it = settings.m_ErcExclusions.find( candidate );

                                if( it == settings.m_ErcExclusions.end() )
                                    it = findPathless( candidate );

                                if( it != settings.m_ErcExclusions.end() )
                                    break;
                            }

                            break;
                        }
                    }

                    break;

                case ERCE_DUPLICATE_SHEET_NAME:
                    // Older duplicate-sheet exclusions covered this pair in every parent instance
                    if( !marker->IsExcluded() && mainHere && auxHere )
                        it = findPathless( lookup );

                    break;

                case ERCE_DIFFERENT_UNIT_FP:
                    // Older exclusions identified the unit pair without either sheet instance
                    if( hasMain && auxHere )
                        it = findPathless( lookup );

                    break;

                default:
                    break;
                }
            }

            if( it != settings.m_ErcExclusions.end() )
            {
                marker->SetExcluded( true, it->GetComment() );

                if( !legacyPathlessExclusions.contains( *it ) )
                    settings.m_ErcExclusions.erase( it );
            }
            else if( !marker->IsExcluded() )
            {
                if( const std::optional<GROUP_KEY> key = groupKey( *marker ) )
                    groupMarkers.emplace( *key, marker );
            }
        }
    }

    for( const ERC_EXCLUSION& exclusion : legacyPathlessExclusions )
        settings.m_ErcExclusions.erase( exclusion );

    std::vector<SCH_MARKER*> newMarkers;

    for( const ERC_EXCLUSION& exclusion : settings.m_ErcExclusions )
    {
        SCH_MARKER* marker = SCH_MARKER::FromProto( exclusion.ToProto().marker(), sheetList );

        if( marker )
        {
            // Canonical connectivity witnesses can change the marker anchor and reported IDs
            if( const std::optional<GROUP_KEY> key = groupKey( *marker ) )
            {
                const auto current = groupMarkers.find( *key );
                const auto itemCount =
                        []( const SCH_MARKER& aMarker )
                        {
                            return std::ranges::count_if( aMarker.GetRCItem()->GetIDs(),
                                                          []( const KIID& id )
                                                          {
                                                              return id != niluuid;
                                                          } );
                        };

                if( current != groupMarkers.end()
                    && itemCount( *current->second ) == itemCount( *marker ) )
                {
                    current->second->SetExcluded( true, exclusion.GetComment() );
                    groupMarkers.erase( current );
                    delete marker;
                    continue;
                }
            }

            marker->SetExcluded( true, exclusion.GetComment() );
            newMarkers.push_back( marker );
        }
        else
        {
            m_unresolvedErcExclusions.push_back( exclusion );
        }
    }

    settings.m_ErcExclusions.clear();

    return newMarkers;
}


std::shared_ptr<BUS_ALIAS> SCHEMATIC::GetBusAlias( const wxString& aLabel ) const
{
    for( auto it = m_busAliases.rbegin(); it != m_busAliases.rend(); ++it )
    {
        const auto& alias = *it;

        if( alias && alias->GetName() == aLabel )
            return alias;
    }

    return nullptr;
}


void SCHEMATIC::AddBusAlias( std::shared_ptr<BUS_ALIAS> aAlias )
{
    if( !aAlias )
        return;

    auto sameDefinition =
            [&]( const std::shared_ptr<BUS_ALIAS>& candidate ) -> bool
            {
                return candidate
                        && candidate->GetName() == aAlias->GetName()
                        && candidate->Members() == aAlias->Members();
            };

    auto it = std::find_if( m_busAliases.begin(), m_busAliases.end(), sameDefinition );

    if( it != m_busAliases.end() )
        std::rotate( it, std::next( it ), m_busAliases.end() );
    else
        m_busAliases.push_back( aAlias->Clone() );

    updateProjectBusAliases();
}


void SCHEMATIC::SetBusAliases( const std::vector<std::shared_ptr<BUS_ALIAS>>& aAliases )
{
    std::vector<std::shared_ptr<BUS_ALIAS>> aliases;

    for( const std::shared_ptr<BUS_ALIAS>& alias : aAliases )
    {
        if( !alias )
            continue;

        std::shared_ptr<BUS_ALIAS> clone = alias->Clone();

        auto sameDefinition =
                [&]( const std::shared_ptr<BUS_ALIAS>& candidate ) -> bool
                {
                    return candidate
                            && candidate->GetName() == clone->GetName()
                            && candidate->Members() == clone->Members();
                };

        auto it = std::find_if( aliases.begin(), aliases.end(), sameDefinition );

        if( it != aliases.end() )
            std::rotate( it, std::next( it ), aliases.end() );
        else
            aliases.push_back( clone );
    }

    m_busAliases.swap( aliases );
    updateProjectBusAliases();

    if( m_project )
    {
        m_project->GetProjectFile().m_BusAliasesDefined = true;
        m_busAliasesFromTable = true;
    }
}


bool SCHEMATIC::HasProjectBusAliases() const
{
    return m_project && m_project->GetProjectFile().m_BusAliasesDefined;
}


void SCHEMATIC::loadBusAliasesFromProject()
{
    m_busAliases.clear();
    m_busAliasesFromTable = HasProjectBusAliases();

    if( !m_project )
        return;

    const std::map<wxString, std::vector<wxString>>& projectAliases = m_project->GetProjectFile().m_BusAliases;

    for( const auto& [name, members] : projectAliases )
    {
        std::shared_ptr<BUS_ALIAS> busAlias = std::make_shared<BUS_ALIAS>();

        busAlias->SetName( name );
        busAlias->SetMembers( members );

        m_busAliases.push_back( busAlias );
    }
}


SCHEMATIC::BUS_ALIAS_RELOAD SCHEMATIC::ReloadProjectBusAliases()
{
    if( !m_project )
        return BUS_ALIAS_RELOAD::UNCHANGED;

    if( !HasProjectBusAliases() )
    {
        // The reread cleared the project copy, and a save without it would drop the aliases in use
        updateProjectBusAliases();

        if( !m_busAliasesFromTable )
            return BUS_ALIAS_RELOAD::UNCHANGED;

        // Kept as a table, so an empty one still suppresses the sheets' legacy aliases on reopen
        m_project->GetProjectFile().m_BusAliasesDefined = true;
        return BUS_ALIAS_RELOAD::TABLE_REMOVED;
    }

    std::map<wxString, std::vector<wxString>> inUse;

    for( const std::shared_ptr<BUS_ALIAS>& alias : m_busAliases )
    {
        if( alias )
            inUse.insert_or_assign( alias->GetName(), alias->Members() );
    }

    loadBusAliasesFromProject();

    return inUse != m_project->GetProjectFile().m_BusAliases ? BUS_ALIAS_RELOAD::CHANGED
                                                              : BUS_ALIAS_RELOAD::UNCHANGED;
}


void SCHEMATIC::updateProjectBusAliases()
{
    if( !m_project )
        return;

    std::map<wxString, std::vector<wxString>>& projectAliases = m_project->GetProjectFile().m_BusAliases;

    projectAliases.clear();

    for( const std::shared_ptr<BUS_ALIAS>& alias : m_busAliases )
    {
        if( !alias )
            continue;

        projectAliases.insert_or_assign( alias->GetName(), alias->Members() );
    }
}


std::set<wxString> SCHEMATIC::GetNetClassAssignmentCandidates()
{
    std::set<wxString> names;

    if( ADVANCED_CFG::GetCfg().m_ConnectivityEngine )
    {
        for( const SCH_CONNECTIVITY::NET_GROUP& group : Connectivity().GetNetMap() )
        {
            // A net without items, such as a member of an unplaced bus, has nothing to assign a netclass to
            if( std::ranges::all_of( group.instances,
                                     []( const SCH_CONNECTIVITY::NET_VIEW& net )
                                     {
                                         return net.Items().empty();
                                     } ) )
            {
                continue;
            }

            const auto& net = group.instances.front();

            if( net.IsNet() && CONNECTION_SUBGRAPH::GetDriverPriority( net.Driver() )
                                      >= CONNECTION_SUBGRAPH::PRIORITY::PIN )
            {
                names.insert( group.name );
            }
        }

        return names;
    }

    for( const auto& [key, subgraphList] : m_connectionGraph->GetNetMap() )
    {
        CONNECTION_SUBGRAPH* firstSubgraph = subgraphList[0];

        if( !firstSubgraph->GetDriverConnection()->IsBus()
            && firstSubgraph->GetDriverPriority() >= CONNECTION_SUBGRAPH::PRIORITY::PIN )
        {
            names.insert( key.Name );
        }
    }

    return names;
}


bool SCHEMATIC::ResolveCrossReference( wxString* token, int aDepth ) const
{
    TEXT_EVAL::ENVIRONMENT* environment = TEXT_EVAL::ENVIRONMENT::Current();

    if( !environment || !environment->IsCollectingSources() )
        return resolveCrossReference( token, aDepth );

    const TEXT_EVAL::ENVIRONMENT::CROSS_REFERENCE_KEY key{ *token, aDepth };
    const bool resolved = resolveCrossReference( token, aDepth );
    environment->RecordCrossReference( key, { *token, resolved } );
    return resolved;
}


bool SCHEMATIC::resolveCrossReference( wxString* token, int aDepth ) const
{
    wxString       remainder;
    wxString       ref = token->BeforeFirst( ':', &remainder );
    KIID_PATH      path( ref );
    KIID           uuid( 0 );

    if( path.size() > 0 )
        uuid = path.back();

    SCH_SHEET_PATH sheetPath;
    SCH_ITEM*      refItem = ResolveItem( KIID( uuid ), &sheetPath, true );

    if( path.size() > 1 )
    {
        path.pop_back();
        sheetPath = Hierarchy().GetSheetPathByKIIDPath( path ).value_or( sheetPath );
    }

    // Parse optional variant name from syntax ${REF:FIELD:VARIANT}
    // remainder is "FIELD" or "FIELD:VARIANT"
    wxString variantName;
    wxString fieldName = remainder;
    int      colonPos = remainder.Find( ':' );

    if( colonPos != wxNOT_FOUND )
    {
        fieldName = remainder.Left( colonPos );
        variantName = remainder.Mid( colonPos + 1 );
    }

    // Note: We don't expand nested variables or evaluate math expressions here.
    // The multi-pass loop in GetShownText handles all variable and expression resolution
    // before cross-references are resolved. This ensures table cell variables like ${ROW}
    // are expanded correctly.

    if( refItem && refItem->Type() == SCH_SYMBOL_T )
    {
        SCH_SYMBOL* refSymbol = static_cast<SCH_SYMBOL*>( refItem );

        if( refSymbol->ResolveTextVar( &sheetPath, &fieldName, variantName, aDepth + 1 ) )
        {
            *token = std::move( fieldName );
        }
        else
        {
            // Field/function not found on symbol
            *token = wxString::Format( wxT( "<Unresolved: %s:%s>" ),
                                       refSymbol->GetRef( &sheetPath, false ),
                                       fieldName );
        }

        return true;    // Stop looking
    }
    else if( refItem && refItem->Type() == SCH_SHEET_T )
    {
        SCH_SHEET* refSheet = static_cast<SCH_SHEET*>( refItem );

        sheetPath.push_back( refSheet );

        if( refSheet->ResolveTextVar( &sheetPath, &remainder, aDepth + 1 ) )
        {
            *token = std::move( remainder );
        }
        else
        {
            // Field/function not found on sheet
            *token = wxString::Format( wxT( "<Unresolved: %s:%s>" ),
                                       refSheet->GetName(),
                                       remainder );
        }

        return true;    // Stop looking
    }

    // If UUID resolution failed, try to resolve by reference designator
    // This handles both exact matches (J601A) and parent references for multi-unit symbols (J601)
    if( !refItem )
    {
        SCH_SYMBOL*    foundSymbol = nullptr;
        SCH_SHEET_PATH foundPath;

        // Walk symbols directly since an SCH_REFERENCE_LIST resolves fields that may refer back here
        auto findSymbol =
                [&]()
                {
                    for( const SCH_SHEET_PATH& sheet : Hierarchy() )
                    {
                        for( SCH_ITEM* item : sheet.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
                        {
                            SCH_SYMBOL*    symbol = static_cast<SCH_SYMBOL*>( item );
                            const wxString baseRef = symbol->GetRef( &sheet, false );

                            if( !symbol->GetLibSymbolRef() || baseRef.StartsWith( wxT( "#" ) ) )
                                continue;

                            // A unit reference (J601A) names one unit exactly
                            if( symbol->GetRef( &sheet, true ) == ref )
                            {
                                foundSymbol = symbol;
                                foundPath = sheet;
                                return;
                            }

                            // The parent reference (J601) names any unit, so keep looking for an
                            // exact match
                            if( !foundSymbol && baseRef == ref )
                            {
                                foundSymbol = symbol;
                                foundPath = sheet;
                            }
                        }
                    }
                };

        findSymbol();

        if( foundSymbol )
        {
            if( foundSymbol->ResolveTextVar( &foundPath, &fieldName, variantName, aDepth + 1 ) )
            {
                *token = std::move( fieldName );
            }
            else
            {
                // Field/function not found on symbol
                *token = wxString::Format( wxT( "<Unresolved: %s:%s>" ),
                                           foundSymbol->GetRef( &foundPath, false ),
                                           fieldName );
            }

            return true;    // Stop looking
        }

        // Allow referencing sheet names as well.
        SCH_SHEET*     foundSheet = nullptr;
        SCH_SHEET_PATH foundSheetPath;

        auto findSheetByName =
                [&]( bool aCaseSensitive )
                {
                    for( const SCH_SHEET_PATH& sheet : Hierarchy() )
                    {
                        SCH_SHEET* candidate = sheet.Last();

                        if( !candidate )
                            continue;

                        if( wxString name = candidate->GetName();
                            aCaseSensitive ? name == ref : name.CmpNoCase( ref ) == 0 )
                        {
                            foundSheet = candidate;
                            foundSheetPath = sheet;
                            return true;
                        }
                    }

                    return false;
                };

        if( !findSheetByName( true ) )
            findSheetByName( false );

        if( foundSheet )
        {
            if( foundSheet->ResolveTextVar( &foundSheetPath, &fieldName, aDepth + 1 ) )
            {
                *token = std::move( fieldName );
            }
            else
            {
                *token = wxString::Format( wxT( "<Unresolved: %s:%s>" ), foundSheet->GetName(),
                                           fieldName );
            }

            return true;
        }

        // Symbol and sheet not found - set unresolved error
        *token = wxString::Format( wxT( "<Unresolved: %s>" ), ref );
        return true;
    }

    // Reference not found - show error message
    *token = wxString::Format( wxT( "<Unknown reference: %s>" ), ref );
    return true;
}


std::map<int, wxString> SCHEMATIC::GetVirtualPageToSheetNamesMap() const
{
    std::map<int, wxString> namesMap;

    for( const SCH_SHEET_PATH& sheet : Hierarchy() )
    {
        if( sheet.size() == 1 )
            namesMap[sheet.GetVirtualPageNumber()] = _( "<root sheet>" );
        else
            namesMap[sheet.GetVirtualPageNumber()] = sheet.Last()->GetName();
    }

    return namesMap;
}


std::map<int, wxString> SCHEMATIC::GetVirtualPageToSheetPagesMap() const
{
    std::map<int, wxString> pagesMap;

    for( const SCH_SHEET_PATH& sheet : Hierarchy() )
        pagesMap[sheet.GetVirtualPageNumber()] = sheet.GetPageNumber();

    return pagesMap;
}


wxString SCHEMATIC::ConvertRefsToKIIDs( const wxString& aSource ) const
{
    wxString newbuf;
    size_t   sourceLen = aSource.length();

    for( size_t i = 0; i < sourceLen; ++i )
    {
        // Check for escaped expressions: \${ or \@{
        // These should be copied verbatim without any ref→KIID conversion
        if( aSource[i] == '\\' && i + 2 < sourceLen && aSource[i + 2] == '{' &&
            ( aSource[i + 1] == '$' || aSource[i + 1] == '@' ) )
        {
            // Copy the escape sequence and the entire escaped expression
            newbuf.append( aSource[i] );     // backslash
            newbuf.append( aSource[i + 1] ); // $ or @
            newbuf.append( aSource[i + 2] ); // {
            i += 2;

            // Find and copy everything until the matching closing brace
            int braceDepth = 1;
            for( i = i + 1; i < sourceLen && braceDepth > 0; ++i )
            {
                if( aSource[i] == '{' )
                    braceDepth++;
                else if( aSource[i] == '}' )
                    braceDepth--;

                newbuf.append( aSource[i] );
            }
            i--; // Back up one since the for loop will increment
            continue;
        }

        if( aSource[i] == '$' && i + 1 < sourceLen && aSource[i + 1] == '{' )
        {
            wxString token;
            bool     isCrossRef = false;
            int      nesting = 0;

            for( i = i + 2; i < sourceLen; ++i )
            {
                if( aSource[i] == '{' && ( aSource[i - 1] == '_' || aSource[i - 1] == '^' || aSource[i - 1] == '~' ) )
                {
                    nesting++;
                }

                if( aSource[i] == '}' )
                {
                    nesting--;

                    if( nesting < 0 )
                        break;
                }

                if( aSource[i] == ':' )
                    isCrossRef = true;

                token.append( aSource[i] );
            }

            if( isCrossRef )
            {
                wxString           remainder;
                wxString           ref = token.BeforeFirst( ':', &remainder );
                SCH_REFERENCE_LIST references;

                Hierarchy().GetSymbols( references, SYMBOL_FILTER_NON_POWER );

                for( size_t jj = 0; jj < references.GetCount(); jj++ )
                {
                    SCH_SYMBOL* refSymbol = references[jj].GetSymbol();

                    if( ref == refSymbol->GetRef( &references[jj].GetSheetPath(), true ) )
                    {
                        KIID_PATH path = references[jj].GetSheetPath().Path();
                        path.push_back( refSymbol->m_Uuid );

                        token = path.AsString() + wxS( ":" ) + remainder;
                        break;
                    }
                }
            }

            newbuf.append( wxS( "${" ) + token + wxS( "}" ) );
        }
        else
        {
            newbuf.append( aSource[i] );
        }
    }

    return newbuf;
}


wxString SCHEMATIC::ConvertKIIDsToRefs( const wxString& aSource ) const
{
    wxString newbuf;
    size_t   sourceLen = aSource.length();

    for( size_t i = 0; i < sourceLen; ++i )
    {
        // Check for escaped expressions: \${ or \@{
        // These should be copied verbatim without any KIID→ref conversion
        if( aSource[i] == '\\' && i + 2 < sourceLen && aSource[i + 2] == '{' &&
            ( aSource[i + 1] == '$' || aSource[i + 1] == '@' ) )
        {
            // Copy the escape sequence and the entire escaped expression
            newbuf.append( aSource[i] );     // backslash
            newbuf.append( aSource[i + 1] ); // $ or @
            newbuf.append( aSource[i + 2] ); // {
            i += 2;

            // Find and copy everything until the matching closing brace
            int braceDepth = 1;
            for( i = i + 1; i < sourceLen && braceDepth > 0; ++i )
            {
                if( aSource[i] == '{' )
                    braceDepth++;
                else if( aSource[i] == '}' )
                    braceDepth--;

                newbuf.append( aSource[i] );
            }
            i--; // Back up one since the for loop will increment
            continue;
        }

        if( aSource[i] == '$' && i + 1 < sourceLen && aSource[i + 1] == '{' )
        {
            wxString token;
            bool     isCrossRef = false;

            for( i = i + 2; i < sourceLen; ++i )
            {
                if( aSource[i] == '}' )
                    break;

                if( aSource[i] == ':' )
                    isCrossRef = true;

                token.append( aSource[i] );
            }

            if( isCrossRef )
            {
                wxString       remainder;
                wxString       ref = token.BeforeFirst( ':', &remainder );
                KIID_PATH      path( ref );
                KIID           uuid = path.back();
                SCH_SHEET_PATH sheetPath;
                SCH_ITEM*      refItem = ResolveItem( uuid, &sheetPath, true );

                if( path.size() > 1 )
                {
                    path.pop_back();
                    sheetPath = Hierarchy().GetSheetPathByKIIDPath( path ).value_or( sheetPath );
                }

                if( refItem && refItem->Type() == SCH_SYMBOL_T )
                {
                    SCH_SYMBOL* refSymbol = static_cast<SCH_SYMBOL*>( refItem );
                    token = refSymbol->GetRef( &sheetPath, true ) + wxS( ":" ) + remainder;
                }
            }

            newbuf.append( wxS( "${" ) + token + wxS( "}" ) );
        }
        else
        {
            newbuf.append( aSource[i] );
        }
    }

    return newbuf;
}


void SCHEMATIC::SetLegacySymbolInstanceData()
{
    SCH_SCREENS screens( m_rootSheet );

    screens.SetLegacySymbolInstanceData();
}


wxString SCHEMATIC::GetUniqueFilenameForCurrentSheet()
{
    // Filename is rootSheetName-sheetName-...-sheetName
    // Note that we need to fetch the rootSheetName out of its filename, as the root SCH_SHEET's
    // name is just a timestamp.

    // Skip virtual root if present
    size_t startIdx = 0;
    if( CurrentSheet().size() > 0 && CurrentSheet().at( 0 )->IsVirtualRootSheet() )
        startIdx = 1;

    // Handle the case where we only have a virtual root (shouldn't happen in practice)
    if( startIdx >= CurrentSheet().size() )
        return wxEmptyString;

    SCH_SHEET* topSheet = CurrentSheet().at( startIdx );

    // A top-level sheet keeps its file on the screen, because the SHEET_FILENAME field is only
    // set on the sheet instances that a parent sheet owns
    wxString topFileName;

    if( topSheet->GetScreen() )
        topFileName = topSheet->GetScreen()->GetFileName();

    if( topFileName.IsEmpty() )
        topFileName = topSheet->GetFileName();

    wxFileName rootFn( topFileName );
    wxString   filename = rootFn.GetName();

    for( unsigned i = startIdx + 1; i < CurrentSheet().size(); i++ )
        filename += wxT( "-" ) + CurrentSheet().at( i )->GetName();

    return filename;
}


void SCHEMATIC::SetSheetNumberAndCount()
{
    SCH_SCREEN* screen;
    SCH_SCREENS s_list( Root() );

    // Set the sheet count, and the sheet number (1 for root sheet)
    int sheet_count;

    // Handle virtual root case
    if( Root().m_Uuid == niluuid )
    {
        // Virtual root: count all top-level sheets
        sheet_count = 0;

        for( const SCH_SHEET* topSheet : m_topLevelSheets )
        {
            if( topSheet )
                sheet_count += topSheet->CountSheets();
        }
    }
    else
    {
        // Traditional single root
        sheet_count = Root().CountSheets();
    }

    int sheet_number = 1;

    if( m_hierarchy.empty() )
    {
        for( screen = s_list.GetFirst(); screen != nullptr; screen = s_list.GetNext() )
            screen->SetPageCount( sheet_count );

        CurrentSheet().SetVirtualPageNumber( sheet_number );
        screen = CurrentSheet().LastScreen();

        if( screen )
            screen->SetVirtualPageNumber( sheet_number );

        return;
    }

    const KIID_PATH& current_sheetpath = CurrentSheet().Path();

    // @todo Remove all pseudo page number system is left over from prior to real page number
    //       implementation.
    for( const SCH_SHEET_PATH& sheet : Hierarchy() )
    {
        if( sheet.Path() == current_sheetpath ) // Current sheet path found
            break;

        sheet_number++; // Not found, increment before this current path
    }

    for( screen = s_list.GetFirst(); screen != nullptr; screen = s_list.GetNext() )
        screen->SetPageCount( sheet_count );

    CurrentSheet().SetVirtualPageNumber( sheet_number );
    CurrentSheet().LastScreen()->SetVirtualPageNumber( sheet_number );
    CurrentSheet().LastScreen()->SetPageNumber( CurrentSheet().GetPageNumber() );
}


void SCHEMATIC::RecomputeIntersheetRefs()
{
    std::map<wxString, std::set<int>>& pageRefsMap = GetPageRefsMap();

    pageRefsMap.clear();

    for( const SCH_SHEET_PATH& sheet : Hierarchy() )
    {
        for( SCH_ITEM* item : sheet.LastScreen()->Items().OfType( SCH_GLOBAL_LABEL_T ) )
        {
            SCH_GLOBALLABEL* global = static_cast<SCH_GLOBALLABEL*>( item );
            wxString         resolvedLabel = global->GetShownText( &sheet, FOR_GUI );

            pageRefsMap[resolvedLabel].insert( sheet.GetVirtualPageNumber() );
        }
    }

    bool show = Settings().m_IntersheetRefsShow;

    // Refresh all visible global labels.  Note that we have to collect them first as the
    // SCH_SCREEN::Update() call is going to invalidate the RTree iterator.

    std::vector<SCH_GLOBALLABEL*> currentSheetGlobalLabels;

    for( EDA_ITEM* item : CurrentSheet().LastScreen()->Items().OfType( SCH_GLOBAL_LABEL_T ) )
        currentSheetGlobalLabels.push_back( static_cast<SCH_GLOBALLABEL*>( item ) );

    for( SCH_GLOBALLABEL* globalLabel : currentSheetGlobalLabels )
    {
        std::vector<SCH_FIELD>& fields = globalLabel->GetFields();

        fields[0].SetVisible( show );

        if( show )
        {
            if( fields.size() == 1 && fields[0].GetTextPos() == globalLabel->GetPosition() )
                globalLabel->AutoplaceFields( CurrentSheet().LastScreen(), AUTOPLACE_AUTO );

            CurrentSheet().LastScreen()->UpdateDisplayBounds( globalLabel );

            for( SCH_FIELD& field : globalLabel->GetFields() )
                field.ClearBoundingBoxCache();

            globalLabel->ClearBoundingBoxCache();

            if( m_schematicHolder )
                m_schematicHolder->IntersheetRefUpdate( globalLabel );
        }
    }
}


void SCHEMATIC::SyncLibSymbolPinMaps( const wxString& aSchLibSymbolName, const LIB_SYMBOL& aSource,
                                      SCH_COMMIT* aCommit )
{
    SCH_SCREENS screens( Root() );

    for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
    {
        auto it = screen->GetLibSymbols().find( aSchLibSymbolName );

        if( it != screen->GetLibSymbols().end() && it->second && it->second != &aSource )
        {
            it->second->SetPinMaps( aSource.GetPinMaps() );
            it->second->SetAssociatedFootprints( aSource.GetAssociatedFootprints() );
        }

        for( SCH_ITEM* item : screen->Items().OfType( SCH_SYMBOL_T ) )
        {
            SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

            if( symbol->GetSchSymbolLibraryName() != aSchLibSymbolName )
                continue;

            LIB_SYMBOL* copy = symbol->GetLibSymbolRef().get();

            if( !copy || copy == &aSource )
                continue;

            if( copy->GetPinMaps() == aSource.GetPinMaps()
                && copy->GetAssociatedFootprints() == aSource.GetAssociatedFootprints() )
            {
                continue;
            }

            if( aCommit )
                aCommit->Modify( symbol, screen );

            copy->SetPinMaps( aSource.GetPinMaps() );
            copy->SetAssociatedFootprints( aSource.GetAssociatedFootprints() );
        }
    }
}


wxString SCHEMATIC::GetOperatingPoint( const wxString& aNetName, int aPrecision, const wxString& aRange )
{
    wxString spiceNetName( aNetName );
    NETLIST_EXPORTER_SPICE::ConvertToSpiceMarkup( &spiceNetName );
    spiceNetName.MakeLower();

    if( spiceNetName == wxS( "gnd" ) || spiceNetName == wxS( "0" ) )
        return wxEmptyString;

    auto it = m_operatingPoints.find( spiceNetName );

    if( it != m_operatingPoints.end() )
        return SPICE_VALUE( it->second ).ToString( { aPrecision, aRange } );
    else if( m_operatingPoints.empty() )
        return wxS( "--" );
    else
        return wxS( "?" );
}


int SCHEMATIC::FixupJunctionsAfterImport( const std::function<void( SCH_LINE*, SCH_LINE* )>& aOnSplit )
{
    SCH_SCREENS screens( Root() );

    return FixupJunctionsAfterImport( screens, aOnSplit );
}


int SCHEMATIC::FixupJunctionsAfterImport( SCH_SCREENS& aScreens,
                                          const std::function<void( SCH_LINE*, SCH_LINE* )>& aOnSplit )
{
    SCH_SCREENS& screens = aScreens;
    int          count = 0;

    for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
    {
        std::deque<EDA_ITEM*> allItems;

        for( SCH_ITEM* item : screen->Items() )
            allItems.push_back( item );

        // Add missing junctions and breakup wires as needed
        for( const VECTOR2I& point : screen->GetNeededJunctions( allItems ) )
        {
            count++;

            SCH_JUNCTION* junction = new SCH_JUNCTION( point );
            screen->Append( junction );

            // Breakup wires
            for( SCH_LINE* wire : screen->GetBusesAndWires( point, true ) )
            {
                SCH_LINE* newSegment = wire->NonGroupAware_BreakAt( point );
                screen->Append( newSegment );

                if( aOnSplit )
                    aOnSplit( wire, newSegment );
            }
        }
    }

    return count;
}


void SCHEMATIC::OnItemsAdded( std::vector<SCH_ITEM*>& aNewItems )
{
    InvokeListeners( &SCHEMATIC_LISTENER::OnSchItemsAdded, *this, aNewItems );
}


void SCHEMATIC::OnItemsRemoved( std::vector<SCH_ITEM*>& aRemovedItems )
{
    InvokeListeners( &SCHEMATIC_LISTENER::OnSchItemsRemoved, *this, aRemovedItems );
}


void SCHEMATIC::OnItemsChanged( std::vector<SCH_ITEM*>& aItems )
{
    InvokeListeners( &SCHEMATIC_LISTENER::OnSchItemsChanged, *this, aItems );
}


void SCHEMATIC::OnSchSheetChanged()
{
    InvokeListeners( &SCHEMATIC_LISTENER::OnSchSheetChanged, *this );
}


void SCHEMATIC::OnSchSelectionChanged()
{
    InvokeListeners( &SCHEMATIC_LISTENER::OnSchSelectionChanged, *this );
}


void SCHEMATIC::AddListener( SCHEMATIC_LISTENER* aListener )
{
    if( !alg::contains( m_listeners, aListener ) )
        m_listeners.push_back( aListener );
}


void SCHEMATIC::RemoveListener( SCHEMATIC_LISTENER* aListener )
{
    auto it = std::find( m_listeners.begin(), m_listeners.end(), aListener );

    if( it != m_listeners.end() )
    {
        std::iter_swap( it, m_listeners.end() - 1 );
        m_listeners.pop_back();
    }
}


void SCHEMATIC::RemoveAllListeners()
{
    m_listeners.clear();
}


void SCHEMATIC::ClearUnresolvedERCExclusions( int aErrorCode )
{
    std::erase_if( m_unresolvedErcExclusions,
            [&]( const ERC_EXCLUSION& exclusion )
            {
                if( aErrorCode >= 0 )
                {
                    kiapi::schematic::ErcErrorType error = exclusion.ToProto().marker().error_type();

                    if( FromProtoEnum<ERCE_T, kiapi::schematic::ErcErrorType>( error ) != aErrorCode )
                        return false;
                }

                ErcSettings().m_ErcExclusions.erase( exclusion );
                return true;
            } );
}


void SCHEMATIC::RecordERCExclusions()
{
    // Use a sorted sheetList to reduce file churn
    SCH_SHEET_LIST sheetList = Hierarchy();
    ERC_SETTINGS& ercSettings = ErcSettings();

    ercSettings.m_ErcExclusions.clear();
    ercSettings.m_ErcExclusions.insert( m_unresolvedErcExclusions.begin(), m_unresolvedErcExclusions.end() );

    for( unsigned i = 0; i < sheetList.size(); i++ )
    {
        for( SCH_ITEM* item : sheetList[i].LastScreen()->Items().OfType( SCH_MARKER_T ) )
        {
            SCH_MARKER* marker = static_cast<SCH_MARKER*>( item );

            if( marker->IsExcluded() )
            {
                ercSettings.m_ErcExclusions.insert( ERC_EXCLUSION::FromMarker( *marker ) );
            }
        }
    }
}


void SCHEMATIC::ResolveERCExclusionsPostUpdate()
{
    SCH_SHEET_LIST sheetList = Hierarchy();

    for( SCH_MARKER* marker : ResolveERCExclusions() )
    {
        SCH_SHEET_PATH errorPath;
        ignore_unused( sheetList.ResolveItem( marker->GetRCItem()->GetMainItemID(), &errorPath ) );

        if( errorPath.LastScreen() )
            errorPath.LastScreen()->Append( marker );
        else
            RootScreen()->Append( marker );
    }

    // Once we have the ERC Exclusions, record them in the project file so that
    // they are retained even before the schematic is saved (PCB Editor can also save the project)
    RecordERCExclusions();
}


std::vector<SCH_MARKER*> SCHEMATIC::ReloadERCExclusions()
{
    // The reread file carries every exclusion the old unresolved list held
    m_unresolvedErcExclusions.clear();

    std::vector<std::pair<SCH_MARKER*, SCH_SCREEN*>> wereExcluded;
    SCH_SCREENS                                       screens( Root() );

    for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
    {
        for( SCH_ITEM* item : screen->Items().OfType( SCH_MARKER_T ) )
        {
            SCH_MARKER* marker = static_cast<SCH_MARKER*>( item );

            if( marker->IsExcluded() )
            {
                wereExcluded.emplace_back( marker, screen );
                marker->SetExcluded( false );
            }
        }
    }

    ResolveERCExclusionsPostUpdate();

    std::vector<SCH_MARKER*> stale;

    for( auto& [marker, screen] : wereExcluded )
    {
        if( !marker->IsExcluded() )
        {
            screen->Remove( marker );
            stale.push_back( marker );
        }
    }

    return stale;
}


EMBEDDED_FILES* SCHEMATIC::GetEmbeddedFiles()
{
    return static_cast<EMBEDDED_FILES*>( this );
}


const EMBEDDED_FILES* SCHEMATIC::GetEmbeddedFiles() const
{
    return static_cast<const EMBEDDED_FILES*>( this );
}


const EMBEDDED_FILES::EMBEDDED_FILE* SCHEMATIC::GetEmbeddedDrawingSheet() const
{
    const wxString prefix = wxString( FILEEXT::KiCadUriPrefix ) + wxS( "://" );
    wxString       name;

    if( !Settings().m_SchDrawingSheetFileName.StartsWith( prefix, &name ) )
        return nullptr;

    const EMBEDDED_FILES::EMBEDDED_FILE* file = GetEmbeddedFiles()->GetEmbeddedFile( name );

    if( !file || file->type != EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::WORKSHEET )
        return nullptr;

    return file;
}


void SCHEMATIC::RunOnNestedEmbeddedFiles( const std::function<void( EMBEDDED_FILES* )>& aFunction )
{
    SCH_SCREENS screens( Root() );

    for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
    {
        for( auto& [name, libSym] : screen->GetLibSymbols() )
            aFunction( libSym->GetEmbeddedFiles() );
    }
}


std::set<KIFONT::OUTLINE_FONT*> SCHEMATIC::GetFonts() const
{
    std::set<KIFONT::OUTLINE_FONT*> fonts;

    SCH_SHEET_LIST sheetList = Hierarchy();

    for( const SCH_SHEET_PATH& sheet : sheetList )
    {
        for( SCH_ITEM* item : sheet.LastScreen()->Items() )
        {
            if( EDA_TEXT* text = dynamic_cast<EDA_TEXT*>( item ) )
            {
                KIFONT::FONT* font = text->GetFont();

                if( !font || font->IsStroke() )
                    continue;

                using EMBEDDING_PERMISSION = KIFONT::OUTLINE_FONT::EMBEDDING_PERMISSION;
                KIFONT::OUTLINE_FONT* outline = static_cast<KIFONT::OUTLINE_FONT*>( font );

                if( outline->GetEmbeddingPermission() == EMBEDDING_PERMISSION::EDITABLE
                    || outline->GetEmbeddingPermission() == EMBEDDING_PERMISSION::INSTALLABLE )
                {
                    fonts.insert( outline );
                }
            }
        }
    }

    return fonts;
}


void SCHEMATIC::EmbedFonts()
{
    std::set<KIFONT::OUTLINE_FONT*> fonts = GetFonts();

    for( KIFONT::OUTLINE_FONT* font : fonts )
    {
        EMBEDDED_FILES::EMBEDDED_FILE* file = GetEmbeddedFiles()->AddFile( font->GetFileName(), false );

        if( !file )
        {
            wxLogTrace( "EMBED", "Failed to add font file: %s", font->GetFileName() );
            continue;
        }

        file->type = EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::FONT;
    }
}


std::set<const SCH_SCREEN*> SCHEMATIC::GetSchematicsSharedByMultipleProjects() const
{
    std::set<const SCH_SCREEN*> retv;

    wxCHECK( m_rootSheet, retv );

    SCH_SHEET_LIST hierarchy( m_rootSheet );
    SCH_SCREENS    screens( m_rootSheet );

    for( const SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
    {
        for( const SCH_ITEM* item : screen->Items().OfType( SCH_SYMBOL_T ) )
        {
            const SCH_SYMBOL* symbol = static_cast<const SCH_SYMBOL*>( item );

            const std::vector<SCH_SYMBOL_INSTANCE> symbolInstances = symbol->GetInstances();

            for( const SCH_SYMBOL_INSTANCE& instance : symbolInstances )
            {
                if( !hierarchy.HasPath( instance.m_Path ) )
                {
                    retv.insert( screen );
                    break;
                }
            }

            if( retv.count( screen ) )
                break;
        }
    }

    return retv;
}


bool SCHEMATIC::IsComplexHierarchy() const
{
    wxCHECK( m_rootSheet, false );

    SCH_SCREENS screens( m_rootSheet );

    for( const SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
    {
        wxCHECK2( screen, continue );

        if( screen->GetRefCount() > 1 )
            return true;
    }

    return false;
}


void SCHEMATIC::CleanUp( SCH_COMMIT* aCommit, SCH_SCREEN* aScreen )
{
    SCH_SELECTION_TOOL*          selectionTool = m_schematicHolder ? m_schematicHolder->GetSelectionTool() : nullptr;
    std::vector<SCH_LINE*>       lines;
    std::vector<SCH_JUNCTION*>   junctions;
    std::vector<SCH_NO_CONNECT*> ncs;
    std::vector<SCH_ITEM*>       items_to_remove;
    std::unordered_set<SCH_LINE*> generatedLines;
    std::vector<std::unique_ptr<SCH_LINE>> retiredLines;
    bool                         changed = true;

    if( aScreen == nullptr )
        aScreen = GetCurrentScreen();

    auto remove_item =
            [&]( SCH_ITEM* aItem ) -> void
            {
                changed = true;

                if( !( aItem->GetFlags() & STRUCT_DELETED ) )
                {
                    aItem->SetFlags( STRUCT_DELETED );

                    if( aItem->IsSelected() && selectionTool )
                        selectionTool->RemoveItemFromSel( aItem, true /*quiet mode*/ );

                    if( m_schematicHolder )
                        m_schematicHolder->RemoveFromScreen( aItem, aScreen );
                    else
                        aScreen->Remove( aItem );

                    aCommit->Removed( aItem, aScreen );

                    if( aItem->Type() == SCH_LINE_T && generatedLines.erase( static_cast<SCH_LINE*>( aItem ) )
                        && !aCommit->GetStatus( aItem, aScreen ) )
                    {
                        // An intermediate merge has no undo owner when its Add/Remove entries cancel.
                        retiredLines.emplace_back( static_cast<SCH_LINE*>( aItem ) );
                    }
                }
            };

    // An item whose deletion is still pending in the commit is already gone as far as cleanup goes
    for( SCH_ITEM* item : aScreen->Items().OfType( SCH_JUNCTION_T ) )
    {
        if( aCommit->IsRemoved( item, aScreen ) )
            continue;

        if( !aScreen->IsExplicitJunctionAllowed( item->GetPosition() ) )
        {
            if( item->IsSelected() || item->HasFlag( SELECTED_BY_DRAG ) )
                continue;

            items_to_remove.push_back( item );
        }
        else
            junctions.push_back( static_cast<SCH_JUNCTION*>( item ) );
    }

    for( SCH_ITEM* item : items_to_remove )
        remove_item( item );

    for( SCH_ITEM* item : aScreen->Items().OfType( SCH_NO_CONNECT_T ) )
    {
        if( !aCommit->IsRemoved( item, aScreen ) )
            ncs.push_back( static_cast<SCH_NO_CONNECT*>( item ) );
    }

    alg::for_all_pairs( junctions.begin(), junctions.end(),
                        [&]( SCH_JUNCTION* aFirst, SCH_JUNCTION* aSecond )
                        {
                            if( ( aFirst->GetEditFlags() & STRUCT_DELETED )
                                || ( aSecond->GetEditFlags() & STRUCT_DELETED ) )
                            {
                                return;
                            }

                            if( aFirst->GetPosition() == aSecond->GetPosition() )
                                remove_item( aSecond );
                        } );

    alg::for_all_pairs( ncs.begin(), ncs.end(),
                        [&]( SCH_NO_CONNECT* aFirst, SCH_NO_CONNECT* aSecond )
                        {
                            if( ( aFirst->GetEditFlags() & STRUCT_DELETED )
                                || ( aSecond->GetEditFlags() & STRUCT_DELETED ) )
                            {
                                return;
                            }

                            if( aFirst->GetPosition() == aSecond->GetPosition() )
                                remove_item( aSecond );
                        } );


    auto minX =
            []( const SCH_LINE* l )
            {
                return std::min( l->GetStartPoint().x, l->GetEndPoint().x );
            };

    auto maxX =
            []( const SCH_LINE* l )
            {
                return std::max( l->GetStartPoint().x, l->GetEndPoint().x );
            };

    auto minY =
            []( const SCH_LINE* l )
            {
                return std::min( l->GetStartPoint().y, l->GetEndPoint().y );
            };

    auto maxY =
            []( const SCH_LINE* l )
            {
                return std::max( l->GetStartPoint().y, l->GetEndPoint().y );
            };

    // Would be nice to put lines in a canonical form here by swapping
    //  start <-> end as needed but I don't know what swapping breaks.
    while( changed )
    {
        changed = false;
        lines.clear();

        for( SCH_ITEM* item : aScreen->Items().OfType( SCH_LINE_T ) )
        {
            if( aCommit->IsRemoved( item, aScreen ) )
                continue;

            if( item->GetLayer() == LAYER_WIRE || item->GetLayer() == LAYER_BUS )
                lines.push_back( static_cast<SCH_LINE*>( item ) );
        }

        // Sort by minimum X position
        std::sort( lines.begin(), lines.end(),
                   [&]( const SCH_LINE* a, const SCH_LINE* b )
                   {
                       return minX( a ) < minX( b );
                   } );

        for( auto it1 = lines.begin(); it1 != lines.end(); ++it1 )
        {
            SCH_LINE* firstLine = *it1;

            if( firstLine->GetEditFlags() & STRUCT_DELETED )
                continue;

            if( firstLine->IsNull() )
            {
                remove_item( firstLine );
                continue;
            }

            int  firstRightXEdge = maxX( firstLine );
            auto it2 = it1;

            for( ++it2; it2 != lines.end(); ++it2 )
            {
                SCH_LINE* secondLine = *it2;
                int       secondLeftXEdge = minX( secondLine );

                // impossible to overlap remaining lines
                if( secondLeftXEdge > firstRightXEdge )
                    break;

                // No Y axis overlap
                if( !( std::max( minY( firstLine ), minY( secondLine ) )
                       <= std::min( maxY( firstLine ), maxY( secondLine ) ) ) )
                {
                    continue;
                }

                if( secondLine->GetFlags() & STRUCT_DELETED )
                    continue;

                if( !secondLine->IsParallel( firstLine ) || !secondLine->IsStrokeEquivalent( firstLine )
                    || secondLine->GetLayer() != firstLine->GetLayer() )
                {
                    continue;
                }

                // Remove identical lines
                if( firstLine->IsEndPoint( secondLine->GetStartPoint() )
                    && firstLine->IsEndPoint( secondLine->GetEndPoint() ) )
                {
                    remove_item( secondLine );
                    continue;
                }

                // See if we can merge an overlap (or two colinear touching segments with
                // no junction where they meet).
                SCH_LINE* mergedLine = secondLine->MergeOverlap( aScreen, firstLine, true );

                if( mergedLine != nullptr )
                {
                    remove_item( firstLine );
                    remove_item( secondLine );

                    if( m_schematicHolder )
                    {
                        m_schematicHolder->AddToScreen( mergedLine, aScreen );
                    }
                    else
                    {
                        aScreen->Append( mergedLine );
                    }

                    generatedLines.insert( mergedLine );
                    aCommit->Added( mergedLine, aScreen );

                    if( selectionTool && ( firstLine->IsSelected() || secondLine->IsSelected() ) )
                        selectionTool->AddItemToSel( mergedLine, true /*quiet mode*/ );

                    break;
                }
            }
        }
    }
}


void SCHEMATIC::CleanUpConnections( SCH_COMMIT* aCommit, SCH_CLEANUP_FLAGS aCleanupFlags,
                                    const std::set<SCH_SCREEN*>& aLocalScreens )
{
    RefreshHierarchy();
    PROF_TIMER timer;

    if( aCleanupFlags == LOCAL_CLEANUP )
    {
        if( aLocalScreens.empty() )
            CleanUp( aCommit, GetCurrentScreen() );
        else
        {
            for( SCH_SCREEN* screen : aLocalScreens )
                CleanUp( aCommit, screen );
        }
    }
    else if( aCleanupFlags == GLOBAL_CLEANUP )
    {
        std::unordered_set<SCH_SCREEN*> cleanedScreens;

        for( const SCH_SHEET_PATH& sheet : Hierarchy() )
        {
            SCH_SCREEN* screen = sheet.LastScreen();

            if( cleanedScreens.insert( screen ).second )
            {
                screen->BumpConnectivityRevision();
                CleanUp( aCommit, screen );
            }
        }
    }

    timer.Stop();
    wxLogTrace( "CONN_PROFILE", "SchematicCleanUp() %0.4f ms", timer.msecs() );

    if( Settings().m_IntersheetRefsShow )
        RecomputeIntersheetRefs();
}


void SCHEMATIC::RebuildConnectivity( std::function<void( SCH_ITEM* )>* aChangedItemHandler,
                                      PROGRESS_REPORTER* aProgressReporter,
                                      KIGFX::SCH_VIEW* aSchView )
{
    // Some importers populate screens after installing the hierarchy
    if( m_textVarAdapter )
        m_textVarAdapter->MarkHierarchyChanged();

    RefreshHierarchy();
    m_project->GetProjectFile().NetSettings()->ClearAllCaches();
    std::unordered_set<SCH_SCREEN*> screens;

    for( const SCH_SHEET_PATH& path : Hierarchy() )
    {
        if( SCH_SCREEN* screen = path.LastScreen() )
            screens.insert( screen );
    }

    SCH_RULE_AREA::UpdateRuleAreasInScreens( screens, aSchView );

    if( ADVANCED_CFG::GetCfg().m_ConnectivityEngine )
    {
        m_connectivity->Recalculate( *this, true,
                                    aChangedItemHandler ? *aChangedItemHandler
                                                        : std::function<void( SCH_ITEM* )>() );
    }
    else
    {
        ConnectionGraph()->Recalculate( Hierarchy(), true, aChangedItemHandler, aProgressReporter );
    }
}


void SCHEMATIC::RecalculateConnections( SCH_COMMIT* aCommit, SCH_CLEANUP_FLAGS aCleanupFlags,
                                        TOOL_MANAGER* aToolManager, PROGRESS_REPORTER* aProgressReporter,
                                        KIGFX::SCH_VIEW* aSchView,
                                        std::function<void( SCH_ITEM* )>* aChangedItemHandler,
                                        PICKED_ITEMS_LIST* aLastChangeList, bool aCleanupDone )
{
    SCH_COMMIT localCommit( aToolManager );

    if( !aCommit )
        aCommit = &localCommit;

    if( !aCleanupDone )
        CleanUpConnections( aCommit, aCleanupFlags );

    SCH_SHEET_LIST list = Hierarchy();

    if( ADVANCED_CFG::GetCfg().m_ConnectivityEngine )
    {
        if( !ADVANCED_CFG::GetCfg().m_IncrementalConnectivity || aCleanupFlags == GLOBAL_CLEANUP )
        {
            if( !localCommit.Empty() )
                localCommit.Push( _( "Schematic Cleanup" ), SKIP_CONNECTIVITY | DELETE_REMOVED_ITEMS );

            RebuildConnectivity( aChangedItemHandler, aProgressReporter, aSchView );
            return;
        }

        std::unordered_set<SCH_SCREEN*> screens;

        for( const SCH_SHEET_PATH& path : list )
            screens.insert( path.LastScreen() );

        SCH_RULE_AREA::UpdateRuleAreasInScreens( screens, aSchView );

        // Commit cleanup before callbacks, which may close or replace the schematic
        if( !localCommit.Empty() )
            localCommit.Push( _( "Schematic Cleanup" ), SKIP_CONNECTIVITY | DELETE_REMOVED_ITEMS );

        m_connectivity->Recalculate( *this, false, aChangedItemHandler ? *aChangedItemHandler
                                                                       : std::function<void( SCH_ITEM* )>() );
        return;
    }

    if( !ADVANCED_CFG::GetCfg().m_IncrementalConnectivity || aCleanupFlags == GLOBAL_CLEANUP
        || aLastChangeList == nullptr || ConnectionGraph()->IsMinor() )
    {
        if( !localCommit.Empty() )
            localCommit.Push( _( "Schematic Cleanup" ), SKIP_CONNECTIVITY | DELETE_REMOVED_ITEMS );

        RebuildConnectivity( aChangedItemHandler, aProgressReporter, aSchView );
        return;
    }
    else
    {
        struct CHANGED_ITEM
        {
            SCH_ITEM*   item;
            SCH_ITEM*   linked_item;
            SCH_SCREEN* screen;
        };

        // Final change sets
        std::set<SCH_ITEM*>                            changed_items;
        std::set<VECTOR2I>                             pts;
        std::set<std::pair<SCH_SHEET_PATH, SCH_ITEM*>> item_paths;

        // Working change sets
        std::unordered_set<SCH_SCREEN*>                  changed_screens;
        std::set<std::pair<SCH_RULE_AREA*, SCH_SCREEN*>> changed_rule_areas;
        std::vector<CHANGED_ITEM>                        changed_connectable_items;

        // Lambda to add an item to the connectivity update sets
        auto addItemToChangeSet =
                [&changed_items, &pts, &item_paths]( CHANGED_ITEM itemData )
                {
                    std::vector<SCH_SHEET_PATH>& paths = itemData.screen->GetClientSheetPaths();

                    std::vector<VECTOR2I> tmp_pts = itemData.item->GetConnectionPoints();
                    pts.insert( tmp_pts.begin(), tmp_pts.end() );
                    changed_items.insert( itemData.item );

                    for( SCH_SHEET_PATH& path : paths )
                        item_paths.insert( std::make_pair( path, itemData.item ) );

                    if( !itemData.linked_item || !itemData.linked_item->IsConnectable() )
                        return;

                    tmp_pts = itemData.linked_item->GetConnectionPoints();
                    pts.insert( tmp_pts.begin(), tmp_pts.end() );
                    changed_items.insert( itemData.linked_item );

                    // We have to directly add the pins here because the link may not exist on the schematic
                    // anymore and so won't be picked up by GetScreen()->Items().Overlapping() below.
                    if( SCH_SYMBOL* symbol = dynamic_cast<SCH_SYMBOL*>( itemData.linked_item ) )
                    {
                        std::vector<SCH_PIN*> pins = symbol->GetGraphicalPins( ALL_UNITS, ALL_BODY_STYLES );
                        changed_items.insert( pins.begin(), pins.end() );
                    }

                    for( SCH_SHEET_PATH& path : paths )
                        item_paths.insert( std::make_pair( path, itemData.linked_item ) );
                };

        // Get all changed connectable items and determine all changed screens
        for( unsigned ii = 0; ii < aLastChangeList->GetCount(); ++ii )
        {
            switch( aLastChangeList->GetPickedItemStatus( ii ) )
            {
            // Only care about changed, new, and deleted items, the other
            // cases are not connectivity-related
            case UNDO_REDO::CHANGED:
            case UNDO_REDO::NEWITEM:
            case UNDO_REDO::DELETED: break;

            default: continue;
            }

            SCH_ITEM* item = dynamic_cast<SCH_ITEM*>( aLastChangeList->GetPickedItem( ii ) );

            if( item )
            {
                SCH_SCREEN* screen = static_cast<SCH_SCREEN*>( aLastChangeList->GetScreenForItem( ii ) );
                changed_screens.insert( screen );

                if( item->Type() == SCH_RULE_AREA_T )
                {
                    SCH_RULE_AREA* ruleArea = static_cast<SCH_RULE_AREA*>( item );
                    changed_rule_areas.insert( { ruleArea, screen } );
                }
                else if( item->IsConnectable() )
                {
                    SCH_ITEM* linked_item = dynamic_cast<SCH_ITEM*>( aLastChangeList->GetPickedItemLink( ii ) );
                    changed_connectable_items.push_back( { item, linked_item, screen } );
                }
            }
        }

        // Update rule areas in changed screens to propagate any directive connectivity changes
        std::vector<std::pair<SCH_RULE_AREA*, SCH_SCREEN*>> forceUpdateRuleAreas =
                SCH_RULE_AREA::UpdateRuleAreasInScreens( changed_screens, aSchView );

        std::for_each( forceUpdateRuleAreas.begin(), forceUpdateRuleAreas.end(),
                       [&]( std::pair<SCH_RULE_AREA*, SCH_SCREEN*>& updatedRuleArea )
                       {
                           changed_rule_areas.insert( updatedRuleArea );
                       } );

        // If a SCH_RULE_AREA was changed, we need to add all past and present contained items to
        // update their connectivity
        std::unordered_map<KIID, EDA_ITEM*> itemMap;
        list.FillItemMap( itemMap );

        auto addPastAndPresentContainedItems =
                [&]( SCH_RULE_AREA* changedRuleArea, SCH_SCREEN* screen )
                {
                    for( const KIID& pastItem : changedRuleArea->GetPastContainedItems() )
                    {
                        if( itemMap.contains( pastItem ) )
                            addItemToChangeSet( { static_cast<SCH_ITEM*>( itemMap[pastItem] ), nullptr, screen } );
                    }

                    for( SCH_ITEM* containedItem : changedRuleArea->GetContainedItems() )
                        addItemToChangeSet( { containedItem, nullptr, screen } );
                };

        for( const auto& [changedRuleArea, screen] : changed_rule_areas )
            addPastAndPresentContainedItems( changedRuleArea, screen );

        // Add all changed items, and associated items, to the change set
        for( CHANGED_ITEM& changed_item : changed_connectable_items )
        {
            addItemToChangeSet( changed_item );

            // If a SCH_DIRECTIVE_LABEL was changed which is attached to a SCH_RULE_AREA, we need
            // to add the contained items to the change set to force update of their connectivity
            if( changed_item.item->Type() == SCH_DIRECTIVE_LABEL_T )
            {
                const std::vector<VECTOR2I> labelConnectionPoints = changed_item.item->GetConnectionPoints();

                auto candidateRuleAreas = changed_item.screen->Items()
                                            .Overlapping( SCH_RULE_AREA_T, changed_item.item->GetBoundingBox() );

                for( SCH_ITEM* candidateRuleArea : candidateRuleAreas )
                {
                    SCH_RULE_AREA* ruleArea = static_cast<SCH_RULE_AREA*>( candidateRuleArea );

                    if( ruleArea->GetPolyShape().CollideEdge( labelConnectionPoints[0], nullptr, 5 ) )
                        addPastAndPresentContainedItems( ruleArea, changed_item.screen );
                }
            }
        }

        for( const VECTOR2I& pt : pts )
        {
            for( SCH_ITEM* item : GetCurrentScreen()->Items().Overlapping( pt ) )
            {
                // Leave this check in place.  Overlapping items are not necessarily connectable.
                if( !item->IsConnectable() )
                    continue;

                SCH_SCREEN* screen = GetCurrentScreen();
                std::vector<SCH_SHEET_PATH>& paths = screen->GetClientSheetPaths();

                if( item->Type() == SCH_LINE_T )
                {
                    if( item->HitTest( pt ) )
                    {
                        changed_items.insert( item );

                        for( SCH_SHEET_PATH& path : paths )
                            item_paths.insert( std::make_pair( path, item ) );
                    }
                }
                else if( item->Type() == SCH_SYMBOL_T && item->IsConnected( pt ) )
                {
                    SCH_SYMBOL*           symbol = static_cast<SCH_SYMBOL*>( item );
                    std::vector<SCH_PIN*> pins = symbol->GetGraphicalPins( ALL_UNITS, ALL_BODY_STYLES );

                    changed_items.insert( pins.begin(), pins.end() );

                    for( SCH_PIN* pin : pins )
                    {
                        for( SCH_SHEET_PATH& path : paths )
                            item_paths.insert( std::make_pair( path, pin ) );
                    }
                }
                else if( item->Type() == SCH_SHEET_T )
                {
                    SCH_SHEET* sheet = static_cast<SCH_SHEET*>( item );

                    wxCHECK2( sheet, continue );

                    std::vector<SCH_SHEET_PIN*> sheetPins = sheet->GetPins();
                    changed_items.insert( sheetPins.begin(), sheetPins.end() );

                    for( SCH_SHEET_PIN* pin : sheetPins )
                    {
                        for( SCH_SHEET_PATH& path : paths )
                            item_paths.insert( std::make_pair( path, pin ) );
                    }
                }
                else
                {
                    if( item->IsConnected( pt ) )
                    {
                        changed_items.insert( item );

                        for( SCH_SHEET_PATH& path : paths )
                            item_paths.insert( std::make_pair( path, item ) );
                    }
                }
            }
        }

        std::set<std::pair<SCH_SHEET_PATH, SCH_ITEM*>> all_items =
                ConnectionGraph()->ExtractAffectedItems( changed_items );

        all_items.insert( item_paths.begin(), item_paths.end() );

        CONNECTION_GRAPH new_graph( this );

        new_graph.SetLastCodes( ConnectionGraph() );

        std::shared_ptr<NET_SETTINGS> netSettings = m_project->GetProjectFile().NetSettings();

        std::set<wxString> affectedNets;

        for( auto& [path, item] : all_items )
        {
            wxCHECK2( item, continue );
            item->SetConnectivityDirty();
            SCH_CONNECTION* conn = item->Connection();

            if( conn )
                affectedNets.insert( conn->Name() );
        }

        // For label items, also capture the old net name from the linked item (original state).
        // This ensures cache is cleared for both old and new net names when a label is renamed.
        for( const CHANGED_ITEM& changedItem : changed_connectable_items )
        {
            if( SCH_LABEL_BASE* label = dynamic_cast<SCH_LABEL_BASE*>( changedItem.item ) )
            {
                const wxString& driverName = label->GetCachedDriverName();

                if( !driverName.IsEmpty() )
                    affectedNets.insert( driverName );
            }

            if( SCH_LABEL_BASE* linkedLabel = dynamic_cast<SCH_LABEL_BASE*>( changedItem.linked_item ) )
            {
                const wxString& driverName = linkedLabel->GetCachedDriverName();

                if( !driverName.IsEmpty() )
                    affectedNets.insert( driverName );
            }
        }

        // Reset resolved netclass cache for this connection
        for( const wxString& netName : affectedNets )
            netSettings->ClearCacheForNet( netName );

        new_graph.Recalculate( list, false, aChangedItemHandler, aProgressReporter );
        ConnectionGraph()->Merge( new_graph );
    }

    if( !localCommit.Empty() )
        localCommit.Push( _( "Schematic Cleanup" ), SKIP_CONNECTIVITY | DELETE_REMOVED_ITEMS );

}


void SCHEMATIC::CreateDefaultScreens()
{
    Reset();

    ensureVirtualRoot();

    // Create the actual first top-level sheet
    SCH_SHEET*  rootSheet = new SCH_SHEET( this );
    SCH_SCREEN* rootScreen = new SCH_SCREEN( this );

    rootSheet->SetScreen( rootScreen );
    rootSheet->SyncUuidToScreen();
    rootScreen->SetFileName( "untitled.kicad_sch" ); // Set default filename to avoid conflicts
    rootScreen->SetPageNumber( wxT( "1" ) );

    // Don't leave root page number empty
    SCH_SHEET_PATH rootSheetPath;
    rootSheetPath.push_back( m_rootSheet );
    rootSheetPath.push_back( rootSheet );
    rootSheetPath.SetPageNumber( wxT( "1" ) );

    SetTopLevelSheets( { rootSheet } );
}


std::vector<SCH_SHEET*> SCHEMATIC::GetTopLevelSheets() const
{
    return m_topLevelSheets;
}

SCH_SHEET* SCHEMATIC::GetTopLevelSheet( int aIndex ) const
{
    if( aIndex < 0 )
        return nullptr;

    size_t index = static_cast<size_t>( aIndex );

    if( index >= m_topLevelSheets.size() )
        return nullptr;

    return m_topLevelSheets[index];
}


std::vector<TOP_LEVEL_SHEET_INFO> SCHEMATIC::TopLevelSheetInfos() const
{
    std::vector<TOP_LEVEL_SHEET_INFO> infos;
    wxString                          projectPath = m_project ? m_project->GetProjectPath() : wxString();

    for( SCH_SHEET* sheet : GetTopLevelSheets() )
    {
        if( !sheet->GetScreen() )
            continue;

        // A top-level sheet's file is its screen's; the SHEET_FILENAME field is for instances
        wxFileName sheetFn( sheet->GetScreen()->GetFileName() );

        if( sheetFn.IsAbsolute() )
            sheetFn.MakeRelativeTo( projectPath );

        infos.emplace_back( sheet->m_Uuid, sheet->GetName(), sheetFn.GetFullPath() );
    }

    return infos;
}


bool SCHEMATIC::TopLevelSheetsMatch( const std::vector<TOP_LEVEL_SHEET_INFO>& aSheets ) const
{
    std::vector<TOP_LEVEL_SHEET_INFO> loaded = TopLevelSheetInfos();

    if( loaded.size() != aSheets.size() )
        return false;

    wxString projectPath = m_project ? m_project->GetProjectPath() : wxString();

    for( size_t ii = 0; ii < loaded.size(); ++ii )
    {
        wxFileName have( loaded[ii].filename );
        have.MakeAbsolute( projectPath );

        wxFileName want = TopLevelSheetFile( aSheets[ii], projectPath,
                                             have.GetExt() == FILEEXT::LegacySchematicFileExtension );

        if( ( aSheets[ii].uuid != niluuid && aSheets[ii].uuid != loaded[ii].uuid )
                || aSheets[ii].name != loaded[ii].name || !have.SameAs( want ) )
        {
            return false;
        }
    }

    return true;
}


wxFileName SCHEMATIC::TopLevelSheetFile( const TOP_LEVEL_SHEET_INFO& aSheet, const wxString& aProjectPath,
                                         bool aLegacy )
{
    wxFileName fn( aSheet.filename );
    fn.MakeAbsolute( aProjectPath );

    if( aLegacy )
        fn.SetExt( FILEEXT::LegacySchematicFileExtension );

    return fn;
}


std::vector<TOP_LEVEL_SHEET_INFO> SCHEMATIC::UnresolvedTopLevelSheets() const
{
    std::vector<TOP_LEVEL_SHEET_INFO> unresolved;

    if( !m_project )
        return unresolved;

    wxString           projectPath = m_project->GetProjectPath();
    std::set<wxString> loadedFiles;

    for( const SCH_SHEET* sheet : m_topLevelSheets )
    {
        if( !sheet->GetScreen() )
            continue;

        wxFileName loadedFn( sheet->GetScreen()->GetFileName() );
        loadedFn.MakeAbsolute( projectPath );
        loadedFiles.insert( loadedFn.GetFullPath() );
    }

    // What loaded is the test, not what is on disk, so a new project's first sheet counts too
    const auto resolves = [&]( const TOP_LEVEL_SHEET_INFO& aInfo )
    {
        // A legacy project lists the KiCad name but keeps the file under the legacy extension
        for( bool legacy : { false, true } )
        {
            if( loadedFiles.contains( TopLevelSheetFile( aInfo, projectPath, legacy ).GetFullPath() ) )
                return true;
        }

        return false;
    };

    for( const TOP_LEVEL_SHEET_INFO& info : m_project->GetProjectFile().GetTopLevelSheets() )
    {
        if( !resolves( info ) )
            unresolved.push_back( info );
    }

    return unresolved;
}


bool SCHEMATIC::IsTopLevelSheetUuid( const KIID& aUuid ) const
{
    if( !m_rootSheet )
        return false;

    // A non-virtual root is the only sheet above the hierarchy
    if( m_rootSheet->m_Uuid != niluuid )
        return aUuid == m_rootSheet->m_Uuid;

    for( const SCH_SHEET* sheet : m_topLevelSheets )
    {
        if( sheet && sheet->m_Uuid == aUuid )
            return true;
    }

    return false;
}


KIID_PATH SCHEMATIC::NormalizeInstancePath( const KIID_PATH& aPath ) const
{
    KIID_PATH path = aPath;

    if( m_rootSheet && m_rootSheet->m_Uuid == niluuid && !path.empty() && path.front() == niluuid )
        path.erase( path.begin() );

    return path;
}


bool SCHEMATIC::IsInstancePathInProject( const KIID_PATH& aPath ) const
{
    const KIID_PATH path = NormalizeInstancePath( aPath );

    return !path.empty() && IsTopLevelSheetUuid( path.front() );
}


void SCHEMATIC::AddTopLevelSheet( SCH_SHEET* aSheet )
{
    wxCHECK_RET( aSheet, wxS( "Cannot add null sheet!" ) );
    wxCHECK_RET( aSheet->GetScreen(), wxS( "Cannot add virtual root as top-level sheet!" ) );

    ensureVirtualRoot();

    // Set parent to virtual root
    aSheet->SetParent( m_rootSheet );

    // Add to the virtual root's screen if it exists
    if( m_rootSheet->GetScreen() )
    {
        m_rootSheet->GetScreen()->Append( aSheet );
    }

    // Add to our list
    m_topLevelSheets.push_back( aSheet );

    ensureCurrentSheetIsTopLevel();
    rebuildHierarchyState( true );
}

bool SCHEMATIC::RemoveTopLevelSheet( SCH_SHEET* aSheet )
{
    auto it = std::find( m_topLevelSheets.begin(), m_topLevelSheets.end(), aSheet );

    if( it == m_topLevelSheets.end() )
        return false;

    if( m_topLevelSheets.size() == 1 )
        return false;

    m_topLevelSheets.erase( it );

    if( m_rootSheet && m_rootSheet->GetScreen() )
        m_rootSheet->GetScreen()->Remove( aSheet, false );

    // If we're removing the current sheet, switch to another one
    if( !m_currentSheet->empty() && m_currentSheet->at( 0 ) == aSheet )
    {
        m_currentSheet->clear();
        if( !m_topLevelSheets.empty() )
        {
            m_currentSheet->push_back( m_topLevelSheets[0] );
        }
    }

    rebuildHierarchyState( true );
    return true;
}


bool SCHEMATIC::IsTopLevelSheet( const SCH_SHEET* aSheet ) const
{
    return std::find( m_topLevelSheets.begin(), m_topLevelSheets.end(), aSheet ) != m_topLevelSheets.end();
}


SCH_SHEET_LIST SCHEMATIC::BuildSheetListSortedByPageNumbers() const
{
    SCH_SHEET_LIST hierarchy;

    wxLogTrace( traceSchSheetPaths, "BuildSheetListSortedByPageNumbers: %zu top-level sheets",
                m_topLevelSheets.size() );

    // Can't build hierarchy without top-level sheets
    if( m_topLevelSheets.empty() )
        return hierarchy;

    // For each top-level sheet, build its hierarchy
    for( SCH_SHEET* sheet : m_topLevelSheets )
    {
        if( sheet )
        {
            wxLogTrace( traceSchSheetPaths, "  Top-level sheet: '%s' (UUID=%s, isVirtualRoot=%d)", sheet->GetName(),
                        sheet->m_Uuid.AsString(), sheet->m_Uuid == niluuid ? 1 : 0 );

            // Build the sheet list for this top-level sheet
            SCH_SHEET_LIST sheetList;
            sheetList.BuildSheetList( sheet, false );

            // Add all sheets from this top-level sheet's hierarchy
            for( const SCH_SHEET_PATH& path : sheetList )
            {
                hierarchy.push_back( path );
            }
        }
    }

    hierarchy.SortByPageNumbers();

    return hierarchy;
}


SCH_SHEET_LIST SCHEMATIC::BuildUnorderedSheetList() const
{
    SCH_SHEET_LIST sheets;

    // For each top-level sheet, build its hierarchy
    for( SCH_SHEET* sheet : m_topLevelSheets )
    {
        if( sheet )
        {
            SCH_SHEET_LIST sheetList;
            sheetList.BuildSheetList( sheet, false );

            // Add all sheets from this top-level sheet's hierarchy
            for( const SCH_SHEET_PATH& path : sheetList )
            {
                sheets.push_back( path );
            }
        }
    }

    return sheets;
}


wxArrayString SCHEMATIC::GetVariantNamesForUI() const
{
    wxArrayString variantNames;

    // There is no default variant name.  This is just a place holder for UI controls.
    variantNames.Add( GetDefaultVariantName() );

    for( const wxString& name : m_variantNames )
        variantNames.Add( name );

    variantNames.Sort( SortVariantNames );  // SortVariantNames ensures the default is always first

    return variantNames;
}


wxString SCHEMATIC::GetCurrentVariant() const
{
    if( m_currentVariant.IsEmpty() || ( m_currentVariant == GetDefaultVariantName() ) )
        return wxEmptyString;

    return m_currentVariant;
}


bool SCHEMATIC::HasVariant( const wxString& aVariantName ) const
{
    for( const wxString& name : m_variantNames )
    {
        if( name.CmpNoCase( aVariantName ) == 0 )
            return true;
    }

    return false;
}


void SCHEMATIC::SetCurrentVariant( const wxString& aVariantName )
{
    wxString newVariant;

    // Internally an empty string is the default variant.  Set to default if the variant name doesn't exist.
    if( ( aVariantName != GetDefaultVariantName() ) && m_variantNames.contains( aVariantName ) )
        newVariant = aVariantName;

    m_currentVariant = newVariant;

    // Variant-specific field values affect text geometry, so bounding box caches computed
    // with the previous variant's text are now stale.
    if( m_rootSheet )
    {
        SCH_SCREENS allScreens( m_rootSheet );

        for( SCH_SCREEN* screen = allScreens.GetFirst(); screen; screen = allScreens.GetNext() )
        {
            for( SCH_ITEM* item : screen->Items() )
                item->ClearCaches();
        }
    }

    // Variant-driven cross-ref / local-field value changes require a
    // reactive fan-out so dependent text items repaint without waiting for
    // an unrelated edit to nudge the view.
    if( m_textVarAdapter )
        m_textVarAdapter->Tracker().InvalidateVariantScoped();
}


void SCHEMATIC::AddVariant( const wxString& aVariantName )
{
    m_variantNames.emplace( aVariantName );

    // Ensure the variant is registered in the project file
    std::map<wxString, wxString>& descriptions = Settings().m_VariantDescriptions;

    if( descriptions.find( aVariantName ) == descriptions.end() )
        descriptions[aVariantName] = wxEmptyString;
}


// By value, so a name taken from m_variantNames or m_currentVariant survives the reset
void SCHEMATIC::DeleteVariantDefinition( wxString aVariantName )
{
    if( m_currentVariant == aVariantName )
        SetCurrentVariant( wxEmptyString );

    m_variantNames.erase( aVariantName );
    Settings().m_VariantDescriptions.erase( aVariantName );
}


// By value, so a name taken from an item variant survives the item erases
void SCHEMATIC::DeleteVariant( wxString aVariantName, SCH_COMMIT* aCommit )
{
    wxCHECK( m_rootSheet, /* void */ );

    SCH_SCREENS allScreens( m_rootSheet );

    allScreens.DeleteVariant( aVariantName, aCommit );
    DeleteVariantDefinition( aVariantName );
}


// By value, so names taken from m_variantNames survive the erase
void SCHEMATIC::RenameVariant( wxString aOldName, wxString aNewName, SCH_COMMIT* aCommit )
{
    wxCHECK( m_rootSheet, /* void */ );
    wxCHECK( !aOldName.IsEmpty() && !aNewName.IsEmpty(), /* void */ );
    wxCHECK( m_variantNames.contains( aOldName ), /* void */ );

    m_variantNames.erase( aOldName );
    m_variantNames.insert( aNewName );

    std::map<wxString, wxString>& descriptions = Settings().m_VariantDescriptions;

    if( descriptions.count( aOldName ) )
    {
        descriptions[aNewName] = descriptions[aOldName];
        descriptions.erase( aOldName );
    }

    // Retarget through SetCurrentVariant so the whole-schematic cache/text-var invalidation runs;
    // otherwise ${VARIANT} text on off-sheet items keeps its stale render cache after the rename.
    if( m_currentVariant == aOldName )
        SetCurrentVariant( aNewName );

    SCH_SCREENS allScreens( m_rootSheet );
    allScreens.RenameVariant( aOldName, aNewName, aCommit );
}


void SCHEMATIC::CopyVariant( const wxString& aSourceVariant, const wxString& aNewVariant,
                             SCH_COMMIT* aCommit )
{
    wxCHECK( m_rootSheet, /* void */ );
    wxCHECK( !aSourceVariant.IsEmpty() && !aNewVariant.IsEmpty(), /* void */ );
    wxCHECK( m_variantNames.contains( aSourceVariant ), /* void */ );
    wxCHECK( !m_variantNames.contains( aNewVariant ), /* void */ );

    AddVariant( aNewVariant );

    std::map<wxString, wxString>& descriptions = Settings().m_VariantDescriptions;

    if( descriptions.count( aSourceVariant ) )
        descriptions[aNewVariant] = descriptions[aSourceVariant];

    SCH_SCREENS allScreens( m_rootSheet );
    allScreens.CopyVariant( aSourceVariant, aNewVariant, aCommit );
}


wxString SCHEMATIC::GetVariantDescription( const wxString& aVariantName ) const
{
    const std::map<wxString, wxString>& descriptions = Settings().m_VariantDescriptions;
    auto it = descriptions.find( aVariantName );

    if( it != descriptions.end() )
        return it->second;

    return wxEmptyString;
}


void SCHEMATIC::SetVariantDescription( const wxString& aVariantName, const wxString& aDescription )
{
    std::map<wxString, wxString>& descriptions = Settings().m_VariantDescriptions;

    if( aDescription.IsEmpty() )
        descriptions.erase( aVariantName );
    else
        descriptions[aVariantName] = aDescription;

    if( m_textVarAdapter )
        m_textVarAdapter->Tracker().InvalidateVariantScoped();
}


void SCHEMATIC::LoadVariants()
{
    if( m_rootSheet && m_rootSheet->GetScreen() )
    {
        SCH_SCREENS        screens( m_rootSheet );
        std::set<wxString> variantNames = screens.GetVariantNames();
        m_variantNames.insert( variantNames.begin(), variantNames.end() );

        // Register any unknown variants to the project file with empty descriptions
        std::map<wxString, wxString>& descriptions = Settings().m_VariantDescriptions;

        for( const wxString& name : variantNames )
        {
            if( descriptions.find( name ) == descriptions.end() )
                descriptions[name] = wxEmptyString;
        }

        // Also include variants from the project file that may not have any diffs yet.
        // This ensures newly created variants with no symbol changes are preserved.
        for( const auto& [name, description] : descriptions )
            m_variantNames.insert( name );
    }
}


bool SCHEMATIC::ReloadProjectVariants()
{
    std::set<wxString> before;
    before.swap( m_variantNames );
    LoadVariants();

    bool changed = m_variantNames != before;

    if( !m_currentVariant.IsEmpty() && !m_variantNames.contains( m_currentVariant ) )
    {
        SetCurrentVariant( wxEmptyString );
        changed = true;
    }

    return changed;
}


void SCHEMATIC::SaveToHistory( const wxString& aProjectPath, std::vector<HISTORY_FILE_DATA>& aFileData )
{
    if( !IsValid() )
        return;

    wxString projPath = m_project->GetProjectPath();

    if( projPath.IsEmpty() )
        return; // no project yet

    // Verify we're saving for the correct project
    if( !projPath.IsSameAs( aProjectPath ) )
    {
        wxLogTrace( traceAutoSave, wxS( "[history] sch saver skipping - project path mismatch: %s vs %s" ), projPath,
                    aProjectPath );
        return;
    }

    if( !projPath.EndsWith( wxFILE_SEP_PATH ) )
        projPath += wxFILE_SEP_PATH;

    SCH_SHEET_LIST sheetList = Hierarchy();

    SCH_IO_KICAD_SEXPR pi;

    KICAD_FORMAT::FORMAT_MODE mode = KICAD_FORMAT::FORMAT_MODE::NORMAL;

    if( ADVANCED_CFG::GetCfg().m_CompactSave )
        mode = KICAD_FORMAT::FORMAT_MODE::COMPACT_TEXT_PROPERTIES;

    // In ZIP mode the only caller is the autosave timer, so skipping clean sheets
    // avoids spurious _autosave-* files.  In INCREMENTAL mode the manual-save flow
    // clears dirty flags before calling here, so filtering would skip the whole
    // snapshot.  Git's diff-against-HEAD check rejects no-op commits there anyway.
    bool filterClean = !Pgm().GetCommonSettings()->AutosaveUsesLocalHistory();

    for( const SCH_SHEET_PATH& path : sheetList )
    {
        SCH_SHEET*  sheet = path.Last();
        SCH_SCREEN* screen = path.LastScreen();

        if( !sheet || !screen )
            continue;

        if( filterClean && !screen->IsContentModified() )
            continue;

        wxFileName abs = m_project->AbsolutePath( screen->GetFileName() );

        if( !abs.IsOk() )
            continue;

        wxString absPath = abs.GetFullPath();

        if( absPath.IsEmpty()
            || !absPath.Left( projPath.length() ).IsSameAs( projPath, wxFileName::IsCaseSensitive() ) )
            continue;

        wxString rel = absPath.Mid( projPath.length() );

        try
        {
            STRING_FORMATTER formatter;
            pi.FormatSchematicToFormatter( &formatter, sheet, this );

            HISTORY_FILE_DATA entry;
            entry.relativePath = rel;
            entry.content = std::move( formatter.MutableString() );
            entry.prettify = true;
            entry.formatMode = mode;
            aFileData.push_back( std::move( entry ) );

            wxLogTrace( traceAutoSave,
                        wxS( "[history] sch saver serialized %zu bytes for '%s' -> '%s'" ),
                        aFileData.back().content.size(), absPath, rel );
        }
        catch( const IO_ERROR& ioe )
        {
            wxLogTrace( traceAutoSave, wxS( "[history] sch saver serialize failed for '%s': %s" ),
                        absPath, wxString::FromUTF8( ioe.What() ) );
        }
    }
}
