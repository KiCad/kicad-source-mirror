/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2020-2021 Roberto Fernandez Bautista <roberto.fer.bau@gmail.com>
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

/**
 * @file cadstar_pcb_archive_loader.cpp
 * @brief Loads a cpa file into a KiCad BOARD object
 */

#include <cadstar_pcb_archive_loader.h>

#include <board_stackup_manager/board_stackup.h>
#include <board_stackup_manager/stackup_predefined_prms.h> // KEY_COPPER, KEY_CORE, KEY_PREPREG
#include <board.h>
#include <board_design_settings.h>
#include <project/net_settings.h>
#include <pcb_dimension.h>
#include <pcb_shape.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_group.h>
#include <pcb_text.h>
#include <project.h>
#include <pcb_track.h>
#include <progress_reporter.h>
#include <zone.h>
#include <convert_basic_shapes_to_polygon.h>
#include <trigo.h>
#include <macros.h>
#include <string_utils.h>
#include <wx/debug.h>
#include <font/fontconfig.h>
#include <font/kicad_font_name.h>
#include <wx/log.h>

#include <limits> // std::numeric_limits

using EDA_UNIT_UTILS::UI::MessageTextFromValue;


void CADSTAR_PCB_ARCHIVE_LOADER::Load( BOARD* aBoard, PROJECT* aProject )
{
    m_board = aBoard;
    m_project = aProject;

    if( m_progressReporter )
        m_progressReporter->SetNumPhases( 3 ); // (0) Read file, (1) Parse file, (2) Load file

    Parse();

    LONGPOINT designLimit = m_Assignments.m_Technology.m_DesignLimit;

    //Note: can't use getKiCadPoint() due wxPoint being int - need long long to make the check
    long long designSizeXkicad = (long long) designLimit.x * m_KiCadUnitMultiplier;
    long long designSizeYkicad = (long long) designLimit.y * m_KiCadUnitMultiplier;

    // Max size limited by the positive dimension of wxPoint (which is an int)
    long long maxDesignSizekicad = std::numeric_limits<int>::max();

    if( designSizeXkicad > maxDesignSizekicad || designSizeYkicad > maxDesignSizekicad )
    {
        // Note that we allow the floating point output here because this message is displayed to the user and should
        // be in their locale.
        THROW_IO_ERRORF( _( "The design is too large and cannot be imported into KiCad. \n"
                            "Please reduce the maximum design size in CADSTAR by navigating to: \n"
                            "Design Tab -> Properties -> Design Options -> Maximum Design Size. \n"
                            "Current Design size: %s x %s. \n"
                            "Maximum permitted design size: %s x %s.\n" ),
                         MessageTextFromValue( pcbIUScale, EDA_UNITS::MM, designSizeXkicad, true ),
                         MessageTextFromValue( pcbIUScale, EDA_UNITS::MM, designSizeYkicad, true ),
                         MessageTextFromValue( pcbIUScale, EDA_UNITS::MM, maxDesignSizekicad, true ),
                         MessageTextFromValue( pcbIUScale, EDA_UNITS::MM, maxDesignSizekicad, true ) );
    }

    m_designCenter = ( m_Assignments.m_Technology.m_DesignArea.first + m_Assignments.m_Technology.m_DesignArea.second )
                        / 2;

    if( m_Layout.m_NetSynch == NETSYNCH::WARNING )
    {
        reportWarning( _( "The selected file indicates that nets might be out of synchronisation with the schematic. "
                          "It is recommended that you carry out an 'Align Nets' procedure in CADSTAR and re-import, "
                          "to avoid inconsistencies between the PCB and the schematic. " ) );
    }

    if( m_progressReporter )
    {
        m_progressReporter->BeginPhase( 2 );

        // Significantly most amount of time spent loading coppers compared to all the other steps
        // (39 seconds vs max of 100ms in other steps). This is due to requirement of boolean
        // operations to join them together into a single polygon.
        long numSteps = m_Layout.m_Coppers.size();

        // A large amount is also spent calculating zone priorities
        numSteps += ( m_Layout.m_Templates.size() * m_Layout.m_Templates.size() ) / 2;

        m_progressReporter->SetMaxProgress( numSteps );
    }

    loadBoardStackup();
    remapUnsureLayers();
    loadDesignRules();
    loadComponentLibrary();
    loadGroups();
    loadBoards();
    loadFigures();
    loadTexts();
    loadDimensions();
    loadAreas();
    loadComponents();
    loadDocumentationSymbols();
    loadTemplates();
    loadCoppers(); // Progress reporting is here as significantly most amount of time spent

    for( PCB_LAYER_ID id : LSET::AllCuMask( m_numCopperLayers ).Seq() )
    {
        if( !calculateZonePriorities( id ) )
        {
            reportError( wxString::Format( _( "Unable to determine zone fill priorities for layer '%s'. A best "
                                              "attempt has been made but it is possible that DRC errors exist and "
                                              "that manual editing of the zone priorities is required." ),
                                           m_board->GetLayerName( id ) ) );
        }
    }

    loadNets();
    loadTextVariables();

    if( m_Layout.m_Trunks.size() > 0 )
    {
        reportWarning( _( "The CADSTAR design contains Trunk routing elements, which have no KiCad "
                          "equivalent. These elements were not loaded." ) );
    }

    if( m_Layout.m_VariantHierarchy.m_Variants.size() > 0 )
    {
        reportWarning( wxString::Format( _( "The CADSTAR design contains variants which have no KiCad equivalent. "
                                            "Only the variant '%s' was loaded." ),
                                         m_Layout.m_VariantHierarchy.m_Variants.begin()->second.m_Name ) );
    }

    if( m_Layout.m_ReuseBlocks.size() > 0 )
    {
        reportWarning( _( "The CADSTAR design contains re-use blocks which has no KiCad equivalent. The "
                          "re-use block information has been discarded during the import." ) );
    }

    reportWarning( _( "CADSTAR fonts are different to the ones in KiCad. This will likely result "
                      "in alignment issues that may cause DRC errors. Please review the imported "
                      "text elements carefully and correct manually if required." ) );

    reportInfo( _( "The CADSTAR design has been imported successfully.\n"
                   "Please review the import errors and warnings (if any)." ) );
}

std::vector<FOOTPRINT*> CADSTAR_PCB_ARCHIVE_LOADER::GetLoadedLibraryFootpints() const
{
    std::vector<FOOTPRINT*> retval;

    for( std::pair<wxString, FOOTPRINT*> fpPair : m_libraryMap )
    {
        retval.push_back( static_cast<FOOTPRINT*>( fpPair.second->Clone() ) );
    }

    return retval;
}


std::vector<std::unique_ptr<FOOTPRINT>> CADSTAR_PCB_ARCHIVE_LOADER::LoadFpLibrary()
{
    // loading the library after parsing takes almost no time in comparison
    if( m_progressReporter )
        m_progressReporter->SetNumPhases( 2 ); // (0) Read file, (1) Parse file

    Parse( true /*aLibrary*/);

    // Some memory handling
    for( std::pair<wxString, FOOTPRINT*> libItem : m_libraryMap )
    {
        FOOTPRINT* footprint = libItem.second;

        delete footprint;
    }

    m_libraryMap.clear();

    delete m_board;

    m_board = new BOARD(); // dummy board for loading
    m_project = nullptr;
    m_designCenter = { 0, 0 }; // load footprints at 0,0

    loadBoardStackup();
    remapUnsureLayers();
    loadComponentLibrary();

    std::vector<std::unique_ptr<FOOTPRINT>> retval;

    for( auto& [id, footprint] : m_libraryMap )
    {
        footprint->SetParent( nullptr ); // remove association to m_board
        retval.emplace_back( footprint );
    }

    delete m_board;

    // Don't delete the generated footprints, but empty the map
    // (the destructor of this class would end up deleting them if not)
    m_libraryMap.clear();

    return retval;
}


void CADSTAR_PCB_ARCHIVE_LOADER::logBoardStackupWarning( const wxString& aCadstarLayerName,
                                                         const PCB_LAYER_ID& aKiCadLayer )
{
    if( m_logLayerWarnings )
    {
        reportWarning( wxString::Format( _( "The CADSTAR layer '%s' has no KiCad equivalent. All elements on this "
                                            "layer have been mapped to KiCad layer '%s' instead." ),
                                         aCadstarLayerName,
                                         LSET::Name( aKiCadLayer ) ) );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::logBoardStackupMessage( const wxString& aCadstarLayerName,
                                                         const PCB_LAYER_ID& aKiCadLayer )
{
    if( m_logLayerWarnings )
    {
        reportInfo( wxString::Format( _( "The CADSTAR layer '%s' has been assumed to be a technical layer. All "
                                         "elements on this layer have been mapped to KiCad layer '%s'." ),
                                      aCadstarLayerName,
                                      LSET::Name( aKiCadLayer ) ) );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::initStackupItem( const LAYER& aCadstarLayer, BOARD_STACKUP_ITEM* aKiCadItem,
                                                  int aDielectricSublayer )
{
    if( !aCadstarLayer.m_MaterialId.IsEmpty() )
    {
        MATERIAL material = m_Assignments.m_Layerdefs.m_Materials.at( aCadstarLayer.m_MaterialId );

        aKiCadItem->SetMaterial( material.m_Name, aDielectricSublayer );
        aKiCadItem->SetEpsilonR( material.m_Permittivity.GetDouble(), aDielectricSublayer );
        aKiCadItem->SetLossTangent( material.m_LossTangent.GetDouble(), aDielectricSublayer );
        //TODO add Resistivity when KiCad supports it
    }

    if( !aCadstarLayer.m_Name.IsEmpty() )
        aKiCadItem->SetLayerName( aCadstarLayer.m_Name );

    if( aCadstarLayer.m_Thickness != 0 )
        aKiCadItem->SetThickness( getKiCadLength( aCadstarLayer.m_Thickness, 0.01 ), aDielectricSublayer );
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadBoardStackup()
{
    // Structure describing an electrical layer with optional dielectric layers below it
    // (construction layers in CADSTAR)
    struct LAYER_BLOCK
    {
        wxString              ElecLayerID = wxEmptyString;   // Normally not empty, but could be empty if the
                                                             // first layer in the stackup is a construction
                                                             // layer
        std::vector<wxString> ConstructionLayers;            // Normally empty for the last electrical layer
                                                             // but it is possible to build a board in CADSTAR
                                                             // with no construction layers or with the bottom
                                                             // layer being a construction layer

        bool IsInitialised() { return !ElecLayerID.IsEmpty() || ConstructionLayers.size() > 0; };
    };

    std::vector<LAYER_BLOCK> cadstarBoardStackup;
    LAYER_BLOCK              currentBlock;
    bool                     first = true;

    // Find the electrical and construction (dielectric) layers in the stackup
    for( const wxString& cadstarLayerID : m_Assignments.m_Layerdefs.m_LayerStack )
    {
        LAYER cadstarLayer = m_Assignments.m_Layerdefs.m_Layers.at( cadstarLayerID );

        if( cadstarLayer.m_Type == LAYER_TYPE::JUMPERLAYER ||
            cadstarLayer.m_Type == LAYER_TYPE::POWER ||
            cadstarLayer.m_Type == LAYER_TYPE::ELEC )
        {
            if( currentBlock.IsInitialised() )
            {
                cadstarBoardStackup.push_back( currentBlock );
                currentBlock = LAYER_BLOCK(); // reset the block
            }

            currentBlock.ElecLayerID = cadstarLayerID;
            first = false;
        }
        else if( cadstarLayer.m_Type == LAYER_TYPE::CONSTRUCTION )
        {
            if( first )
            {
                reportWarning( wxString::Format( _( "The CADSTAR construction layer '%s' is on the outer surface "
                                                    "of the board. It has been ignored." ),
                                                 cadstarLayer.m_Name ) );
            }
            else
            {
                currentBlock.ConstructionLayers.push_back( cadstarLayerID );
            }
        }
    }

    if( currentBlock.IsInitialised() )
        cadstarBoardStackup.push_back( currentBlock );

    m_numCopperLayers = (int) cadstarBoardStackup.size();

    // Special case: last layer in the stackup is a construction layer, drop it
    if( cadstarBoardStackup.back().ConstructionLayers.size() > 0 )
    {
        for( const wxString& layerID : cadstarBoardStackup.back().ConstructionLayers )
        {
            LAYER cadstarLayer = m_Assignments.m_Layerdefs.m_Layers.at( layerID );

            reportWarning( wxString::Format( _( "The CADSTAR construction layer '%s' is on the outer surface "
                                                "of the board. It has been ignored." ),
                                             cadstarLayer.m_Name ) );
        }

        cadstarBoardStackup.back().ConstructionLayers.clear();
    }

    const int sourceCopperLayers = m_numCopperLayers;

    // Make sure it is an even number of layers (KiCad doesn't yet support unbalanced stack-ups)
    if( cadstarBoardStackup.size() == 1 )
    {
        // Single-sided board gets an empty back copper layer
        cadstarBoardStackup.emplace_back();
        ++m_numCopperLayers;
    }
    else if( ( m_numCopperLayers % 2 ) != 0 )
    {
        LAYER_BLOCK bottomLayer = cadstarBoardStackup.back();
        cadstarBoardStackup.pop_back();

        LAYER_BLOCK secondToLastLayer = cadstarBoardStackup.back();
        cadstarBoardStackup.pop_back();

        LAYER_BLOCK dummyLayer;

        if( secondToLastLayer.ConstructionLayers.size() > 0 )
        {
            wxString lastConstruction = secondToLastLayer.ConstructionLayers.back();

            if( secondToLastLayer.ConstructionLayers.size() > 1 )
            {
                // At least two construction layers, lets remove one here and use the
                // other in the dummy layer
                secondToLastLayer.ConstructionLayers.pop_back();
            }
            else
            {
                // There is only one construction layer, lets halve its thickness so it is split
                // evenly between this layer and the dummy layer
                m_Assignments.m_Layerdefs.m_Layers.at( lastConstruction ).m_Thickness /= 2;
            }

            dummyLayer.ConstructionLayers.push_back( lastConstruction );
        }

        cadstarBoardStackup.push_back( secondToLastLayer );
        cadstarBoardStackup.push_back( dummyLayer );
        cadstarBoardStackup.push_back( bottomLayer );
        ++m_numCopperLayers;
    }

    wxASSERT( m_numCopperLayers == (int) cadstarBoardStackup.size() );
    wxASSERT( cadstarBoardStackup.back().ConstructionLayers.size() == 0 );

    // Create a new stackup from default stackup list
    BOARD_DESIGN_SETTINGS& boardDesignSettings = m_board->GetDesignSettings();
    BOARD_STACKUP&         stackup = boardDesignSettings.GetStackupDescriptor();
    stackup.RemoveAll();
    m_board->SetEnabledLayers( LSET::AllLayersMask() );
    m_board->SetVisibleLayers( LSET::AllLayersMask() );
    m_board->SetCopperLayerCount( m_numCopperLayers );
    stackup.BuildDefaultStackupList( &m_board->GetDesignSettings(), m_numCopperLayers );

    size_t stackIndex = 0;

    for( BOARD_STACKUP_ITEM* item : stackup.GetList() )
    {
        if( item->GetType() == BOARD_STACKUP_ITEM_TYPE::BS_ITEM_TYPE_COPPER )
        {
            wxString layerID = cadstarBoardStackup.at( stackIndex ).ElecLayerID;

            if( layerID.IsEmpty() )
            {
                // Loading a dummy layer. Make zero thickness so it doesn't affect overall stackup
                item->SetThickness( 0 );
            }
            else
            {
                LAYER copperLayer = m_Assignments.m_Layerdefs.m_Layers.at( layerID );
                initStackupItem( copperLayer, item, 0 );
                LAYER_T copperType = LAYER_T::LT_SIGNAL;

                switch( copperLayer.m_Type )
                {
                case LAYER_TYPE::JUMPERLAYER:
                    copperType = LAYER_T::LT_JUMPER;
                    break;

                case LAYER_TYPE::ELEC:
                    copperType = LAYER_T::LT_SIGNAL;
                    break;

                case LAYER_TYPE::POWER:
                    copperType = LAYER_T::LT_POWER;
                    m_powerPlaneLayers.push_back( copperLayer.m_ID ); //need to add a Copper zone
                    break;

                default:
                    wxFAIL_MSG( wxT( "Unexpected Layer type. Was expecting an electrical type" ) );
                    break;
                }

                m_board->SetLayerType( item->GetBrdLayerId(), copperType );
                m_board->SetLayerName( item->GetBrdLayerId(), item->GetLayerName() );
                m_layermap.insert( { copperLayer.m_ID, item->GetBrdLayerId() } );
            }
        }
        else if( item->GetType() == BOARD_STACKUP_ITEM_TYPE::BS_ITEM_TYPE_DIELECTRIC )
        {
            LAYER_BLOCK layerBlock = cadstarBoardStackup.at( stackIndex );
            LAYER_BLOCK layerBlockBelow = cadstarBoardStackup.at( stackIndex + 1 );

            if( layerBlock.ConstructionLayers.size() == 0 )
            {
                ++stackIndex;
                continue; // Older cadstar designs have no construction layers - use KiCad defaults
            }

            int dielectricId = stackIndex + 1;
            item->SetDielectricLayerId( dielectricId );

            //Prepreg or core?
            //Look at CADSTAR layer embedding (see LAYER->Embedding) to check whether the electrical
            //layer embeds above and below to decide if current layer is prepreg or core
            if( layerBlock.ElecLayerID.IsEmpty() )
            {
                //Dummy electrical layer, assume prepreg
                item->SetTypeName( KEY_PREPREG );
            }
            else
            {
                LAYER copperLayer = m_Assignments.m_Layerdefs.m_Layers.at( layerBlock.ElecLayerID );

                if( layerBlockBelow.ElecLayerID.IsEmpty() )
                {
                    // Dummy layer below, just use current layer to decide

                    if( copperLayer.m_Embedding == EMBEDDING::ABOVE )
                        item->SetTypeName( KEY_CORE );
                    else
                        item->SetTypeName( KEY_PREPREG );
                }
                else
                {
                    LAYER copperLayerBelow = m_Assignments.m_Layerdefs.m_Layers.at( layerBlockBelow.ElecLayerID );

                    if( copperLayer.m_Embedding == EMBEDDING::ABOVE )
                    {
                        // Need to check layer below is embedding downwards
                        if( copperLayerBelow.m_Embedding == EMBEDDING::BELOW )
                            item->SetTypeName( KEY_CORE );
                        else
                            item->SetTypeName( KEY_PREPREG );
                    }
                    else
                    {
                        item->SetTypeName( KEY_PREPREG );
                    }
                }
            }

            int dielectricSublayer = 0;

            for( const wxString& constructionLaID : layerBlock.ConstructionLayers )
            {
                LAYER dielectricLayer = m_Assignments.m_Layerdefs.m_Layers.at( constructionLaID );

                if( dielectricSublayer )
                    item->AddDielectricPrms( dielectricSublayer );

                initStackupItem( dielectricLayer, item, dielectricSublayer );
                m_board->SetLayerName( item->GetBrdLayerId(), item->GetLayerName() );
                m_layermap.insert( { dielectricLayer.m_ID, item->GetBrdLayerId() } );
                ++dielectricSublayer;
            }

            ++stackIndex;
        }
        else if( item->GetType() == BOARD_STACKUP_ITEM_TYPE::BS_ITEM_TYPE_SILKSCREEN )
        {
            item->SetColor( wxT( "White" ) );
        }
        else if( item->GetType() == BOARD_STACKUP_ITEM_TYPE::BS_ITEM_TYPE_SOLDERMASK )
        {
            item->SetColor( wxT( "Green" ) );
        }
    }

    int thickness = stackup.BuildBoardThicknessFromStackup();
    boardDesignSettings.SetBoardThickness( thickness );
    boardDesignSettings.m_HasStackup = true;

    int numElecLayersProcessed = 0;

    // Non-electrical layers name their side through the physical layer they sit on
    long bottomPhysicalLayer = 1;

    for( const wxString& cadstarLayerID : m_Assignments.m_Layerdefs.m_LayerStack )
    {
        const LAYER& layer = m_Assignments.m_Layerdefs.m_Layers.at( cadstarLayerID );

        if( layer.m_Type == LAYER_TYPE::ELEC || layer.m_Type == LAYER_TYPE::POWER )
            bottomPhysicalLayer = std::max( bottomPhysicalLayer, layer.m_PhysicalLayer );
    }

    // Map CADSTAR documentation layers to KiCad "User layers"
    int                       currentDocLayer = 0;
    std::vector<PCB_LAYER_ID> docLayers = { Dwgs_User, Cmts_User, User_1, User_2, User_3, User_4,
                                            User_5,    User_6,    User_7, User_8, User_9 };

    for( const wxString& cadstarLayerID : m_Assignments.m_Layerdefs.m_LayerStack )
    {
        LAYER        curLayer = m_Assignments.m_Layerdefs.m_Layers.at( cadstarLayerID );
        PCB_LAYER_ID kicadLayerID = PCB_LAYER_ID::UNDEFINED_LAYER;
        wxString     layerName = curLayer.m_Name.Lower();

        enum class LOG_LEVEL
        {
            NONE,
            MSG_LOG,
            WARN
        };

        auto selectLayerID =
            [&]( PCB_LAYER_ID aFront, PCB_LAYER_ID aBack, LOG_LEVEL aLogType )
            {
                // Padding layers have no CADSTAR counterpart to count
                bool isBack = numElecLayersProcessed >= sourceCopperLayers;

                // Stack order is only a fallback, it says nothing about the side
                if( curLayer.m_Type == LAYER_TYPE::NONELEC && curLayer.m_PhysicalLayer != UNDEFINED_PHYSICAL_LAYER )
                {
                    if( curLayer.m_PhysicalLayer <= 1 )
                        isBack = false;
                    else if( curLayer.m_PhysicalLayer >= bottomPhysicalLayer )
                        isBack = true;
                }

                kicadLayerID = isBack ? aBack : aFront;

                switch( aLogType )
                {
                case LOG_LEVEL::NONE:
                    break;

                case LOG_LEVEL::MSG_LOG:
                    logBoardStackupMessage( curLayer.m_Name, kicadLayerID );
                    break;

                case LOG_LEVEL::WARN:
                    logBoardStackupWarning( curLayer.m_Name, kicadLayerID );
                    break;
                }
            };

        switch( curLayer.m_Type )
        {
        case LAYER_TYPE::ALLDOC:
        case LAYER_TYPE::ALLELEC:
        case LAYER_TYPE::ALLLAYER:
        case LAYER_TYPE::ASSCOMPCOPP:
        case LAYER_TYPE::NOLAYER:
            //Shouldn't be here if CPA file is correctly parsed and not corrupt
            THROW_IO_ERRORF( _( "Unexpected layer '%s' in layer stack." ), curLayer.m_Name );
            break;

        case LAYER_TYPE::JUMPERLAYER:
        case LAYER_TYPE::ELEC:
        case LAYER_TYPE::POWER:
            ++numElecLayersProcessed;
            KI_FALLTHROUGH;
        case LAYER_TYPE::CONSTRUCTION:
            //Already dealt with these when loading board stackup
            break;

        case LAYER_TYPE::DOC:

            if( currentDocLayer >= (int) docLayers.size() )
                currentDocLayer = 0;

            kicadLayerID = docLayers.at( currentDocLayer++ );
            logBoardStackupMessage( curLayer.m_Name, kicadLayerID );
            break;

        case LAYER_TYPE::NONELEC:
            switch( curLayer.m_SubType )
            {
            case LAYER_SUBTYPE::LAYERSUBTYPE_ASSEMBLY:
                selectLayerID( PCB_LAYER_ID::F_Fab, PCB_LAYER_ID::B_Fab, LOG_LEVEL::NONE );
                break;

            case LAYER_SUBTYPE::LAYERSUBTYPE_PLACEMENT:
                selectLayerID( PCB_LAYER_ID::F_CrtYd, PCB_LAYER_ID::B_CrtYd, LOG_LEVEL::NONE );
                break;

            case LAYER_SUBTYPE::LAYERSUBTYPE_NONE:
                // Generic Non-electrical layer (older CADSTAR versions).
                // Attempt to detect technical layers by string matching.
                if( layerName.Contains( wxT( "glue" ) ) || layerName.Contains( wxT( "adhesive" ) ) )
                {
                    selectLayerID( PCB_LAYER_ID::F_Adhes, PCB_LAYER_ID::B_Adhes, LOG_LEVEL::MSG_LOG );
                }
                else if( layerName.Contains( wxT( "silk" ) ) || layerName.Contains( wxT( "legend" ) ) )
                {
                    selectLayerID( PCB_LAYER_ID::F_SilkS, PCB_LAYER_ID::B_SilkS, LOG_LEVEL::MSG_LOG );
                }
                else if( layerName.Contains( wxT( "assembly" ) ) || layerName.Contains( wxT( "fabrication" ) ) )
                {
                    selectLayerID( PCB_LAYER_ID::F_Fab, PCB_LAYER_ID::B_Fab, LOG_LEVEL::MSG_LOG );
                }
                else if( layerName.Contains( wxT( "resist" ) ) || layerName.Contains( wxT( "mask" ) ) )
                {
                    selectLayerID( PCB_LAYER_ID::F_Mask, PCB_LAYER_ID::B_Mask, LOG_LEVEL::MSG_LOG );
                }
                else if( layerName.Contains( wxT( "paste" ) ) )
                {
                    selectLayerID( PCB_LAYER_ID::F_Paste, PCB_LAYER_ID::B_Paste, LOG_LEVEL::MSG_LOG );
                }
                else
                {
                    // Does not appear to be a technical layer - Map to Eco layers for now.
                    selectLayerID( PCB_LAYER_ID::Eco1_User, PCB_LAYER_ID::Eco2_User, LOG_LEVEL::WARN );
                }
                break;

            case LAYER_SUBTYPE::LAYERSUBTYPE_PASTE:
                selectLayerID( PCB_LAYER_ID::F_Paste, PCB_LAYER_ID::B_Paste, LOG_LEVEL::MSG_LOG );
                break;

            case LAYER_SUBTYPE::LAYERSUBTYPE_SILKSCREEN:
                selectLayerID( PCB_LAYER_ID::F_SilkS, PCB_LAYER_ID::B_SilkS, LOG_LEVEL::MSG_LOG );
                break;

            case LAYER_SUBTYPE::LAYERSUBTYPE_SOLDERRESIST:
                selectLayerID( PCB_LAYER_ID::F_Mask, PCB_LAYER_ID::B_Mask, LOG_LEVEL::MSG_LOG );
                break;

            case LAYER_SUBTYPE::LAYERSUBTYPE_ROUT:
            case LAYER_SUBTYPE::LAYERSUBTYPE_CLEARANCE:
                //Unsure what these layer types are used for. Map to Eco layers for now.
                selectLayerID( PCB_LAYER_ID::Eco1_User, PCB_LAYER_ID::Eco2_User, LOG_LEVEL::WARN );
                break;

            default:
                wxFAIL_MSG( wxT( "Unknown CADSTAR Layer Sub-type" ) );
                break;
            }
            break;

        default:
            wxFAIL_MSG( wxT( "Unknown CADSTAR Layer Type" ) );
            break;
        }

        m_layermap.insert( { curLayer.m_ID, kicadLayerID } );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::remapUnsureLayers()
{
    LSET enabledLayers        = m_board->GetEnabledLayers();
    LSET validRemappingLayers = enabledLayers    | LSET::AllBoardTechMask() |
                                LSET::UserMask() | LSET::UserDefinedLayersMask();

    std::vector<INPUT_LAYER_DESC> inputLayers;
    std::map<wxString, wxString>  cadstarLayerNameMap;

    for( std::pair<wxString, PCB_LAYER_ID> layerPair : m_layermap )
    {
        LAYER* curLayer = &m_Assignments.m_Layerdefs.m_Layers.at( layerPair.first );

        //Only remap documentation and non-electrical layers
        if( curLayer->m_Type == LAYER_TYPE::NONELEC || curLayer->m_Type == LAYER_TYPE::DOC )
        {
            INPUT_LAYER_DESC iLdesc;
            iLdesc.Name            = curLayer->m_Name;
            iLdesc.PermittedLayers = validRemappingLayers;
            iLdesc.AutoMapLayer    = layerPair.second;

            inputLayers.push_back( iLdesc );
            cadstarLayerNameMap.insert( { curLayer->m_Name, curLayer->m_ID } );
        }
    }

    if( inputLayers.size() == 0 )
        return;

    // Callback:
    std::map<wxString, PCB_LAYER_ID> reMappedLayers = m_layerMappingHandler( inputLayers );

    for( std::pair<wxString, PCB_LAYER_ID> layerPair : reMappedLayers )
    {
        if( layerPair.second == PCB_LAYER_ID::UNDEFINED_LAYER )
        {
            wxFAIL_MSG( wxT( "Unexpected Layer ID" ) );
            continue;
        }

        wxString cadstarLayerID         = cadstarLayerNameMap.at( layerPair.first );
        m_layermap.at( cadstarLayerID ) = layerPair.second;
        enabledLayers |= LSET( { layerPair.second } );
    }

    m_board->SetEnabledLayers( enabledLayers );
    m_board->SetVisibleLayers( enabledLayers );
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadDesignRules()
{
    BOARD_DESIGN_SETTINGS&           bds          = m_board->GetDesignSettings();
    std::map<wxString, SPACINGCODE>& spacingCodes = m_Assignments.m_Codedefs.m_SpacingCodes;

    auto applyRule =
            [&]( const wxString& aID, int* aVal )
            {
                if( spacingCodes.find( aID ) == spacingCodes.end() )
                    reportWarning( wxString::Format( _( "Design rule %s was not found. This was ignored." ), aID ) );
                else
                    *aVal = getKiCadLength( spacingCodes.at( aID ).m_Spacing, UNDEFINED_VALUE );
            };

    //Note: for details on the different spacing codes see SPACINGCODE::ID

    applyRule( "T_T", &bds.m_MinClearance );
    applyRule( "C_B", &bds.m_CopperEdgeClearance );
    applyRule( "H_H", &bds.m_HoleToHoleMin );

    bds.m_TrackMinWidth = getKiCadLength( m_Assignments.m_Technology.m_MinRouteWidth, 0.2 );
    bds.m_ViasMinSize = bds.m_TrackMinWidth; // Not specified, assumed same as track width
    bds.m_ViasMinAnnularWidth = bds.m_TrackMinWidth / 2; // Not specified, assumed half track width
    bds.m_MinThroughDrill = PCB_IU_PER_MM * 0.0508; // CADSTAR does not specify a minimum hole size
                                                    // so set to minimum permitted in KiCad (2 mils)
    bds.m_HoleClearance = 0; // Testing suggests cadstar might not have a copper-to-hole clearance

    auto applyNetClassRule =
            [&]( const wxString& aID, const std::shared_ptr<NETCLASS>& aNetClassPtr )
            {
                int value = UNDEFINED_VALUE;
                applyRule( aID, &value );

                if( value != UNDEFINED_VALUE )
                    aNetClassPtr->SetClearance( value );
            };

    applyNetClassRule( "T_T", bds.m_NetSettings->GetDefaultNetclass() );

    reportWarning( _( "KiCad design rules are different from CADSTAR ones. Only the compatible "
                      "design rules were imported. It is recommended that you review the design "
                      "rules that have been applied." ) );
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadComponentLibrary()
{
    for( std::pair<wxString, SYMDEF_PCB> symPair : m_Library.m_ComponentDefinitions )
    {
        wxString   key = symPair.first;
        SYMDEF_PCB component = symPair.second;

        // Check that we are not loading a documentation symbol.
        // Documentation symbols in CADSTAR are graphical "footprints" that can be assigned
        // to any layer. The definition in the library assigns all elements to an undefined layer.
        wxString componentLayer;

        if( component.m_Figures.size() > 0 )
        {
            FIGURE firstFigure = component.m_Figures.begin()->second;
            componentLayer = firstFigure.m_LayerID;
        }
        else if( component.m_Texts.size() > 0 )
        {
            TEXT firstText = component.m_Texts.begin()->second;
            componentLayer = firstText.m_LayerID;
        }

        if( !componentLayer.IsEmpty() && getLayerType( componentLayer ) == LAYER_TYPE::NOLAYER )
            continue; // don't process documentation symbols

        FOOTPRINT* footprint = new FOOTPRINT( m_board );
        footprint->SetPosition( getKiCadPoint( component.m_Origin ) );

        LIB_ID libID;
        libID.Parse( component.BuildLibName(), true );

        footprint->SetFPID( libID );
        loadLibraryFigures( component, footprint );
        loadLibraryAreas( component, footprint );
        loadLibraryPads( component, footprint );
        loadLibraryCoppers( component, footprint ); // Load coppers after pads to ensure correct
                                                    // ordering of pads in footprint->Pads()

        footprint->SetPosition( { 0, 0 } ); // KiCad expects library footprints at 0,0
        footprint->SetReference( wxT( "REF**" ) );
        footprint->SetValue( libID.GetLibItemName() );
        footprint->AutoPositionFields();
        m_libraryMap.insert( std::make_pair( key, footprint ) );

        if( component.m_Type == SYMDEF_TYPE::STARPOINT )
        {
            std::vector<wxString> numbers;
            bool                  first = true;

            for( PAD* pad : footprint->Pads() )
            {
                numbers.emplace_back( pad->GetNumber() );

                if( first )
                {
                    // Keep a hole in the first pad; remove it in subsequent pads
                    first = false;
                }
                else if( pad->GetAttribute() == PAD_ATTRIB::PTH || pad->GetAttribute() == PAD_ATTRIB::NPTH )
                {
                    pad->SetAttribute( PAD_ATTRIB::SMD );
                    pad->SetDrillSize( { 0, 0 } );
                }
            }

            footprint->AddNetTiePadGroup( wxStringJoin( numbers, ',' ) );
        }
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadLibraryFigures( const SYMDEF_PCB& aComponent, FOOTPRINT* aFootprint )
{
    for( std::pair<wxString, FIGURE> figPair : aComponent.m_Figures )
    {
        FIGURE& fig = figPair.second;

        for( const PCB_LAYER_ID& layer : getKiCadLayerSet( fig.m_LayerID ).Seq() )
        {
            drawCadstarShape( fig.m_Shape, layer, getLineThickness( fig.m_LineCodeID ),
                              getLineStyle( fig.m_LineCodeID ),
                              wxString::Format( wxT( "Component %s:%s -> Figure %s" ),
                                                aComponent.m_ReferenceName,
                                                aComponent.m_Alternate,
                                                fig.m_ID ),
                              aFootprint );
        }
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadLibraryCoppers( const SYMDEF_PCB& aComponent, FOOTPRINT* aFootprint )
{
    for( COMPONENT_COPPER compCopper : aComponent.m_ComponentCoppers )
    {
        int lineThickness = getKiCadLength( getCopperCode( compCopper.m_CopperCodeID ).m_CopperWidth, 0.2 );
        LSET layers = getKiCadLayerSet( compCopper.m_LayerID );
        LSET copperLayers = LSET::AllCuMask() & layers;
        LSET remainingLayers = layers;

        if( compCopper.m_AssociatedPadIDs.size() > 0
                && copperLayers.count() > 0
                && compCopper.m_Shape.m_Type == SHAPE_TYPE::SOLID )
        {
            // The copper is associated with pads and in an electrical layer which means it can
            // have a net associated with it. Load as a pad instead.
            // Note: we can only handle SOLID copper shapes. If the copper shape is an outline or
            // hatched or outline, then we give up and load as a graphical shape instead.

            // Find the first non-PCB-only pad. If there are none, use the first one
            COMPONENT_PAD anchorPad;
            bool          found = false;

            for( long padID : compCopper.m_AssociatedPadIDs )
            {
                anchorPad = aComponent.m_ComponentPads.at( padID );

                if( !anchorPad.m_PCBonlyPad )
                {
                    found = true;
                    break;
                }
            }

            if( !found )
                anchorPad = aComponent.m_ComponentPads.at( compCopper.m_AssociatedPadIDs.front() );

            std::unique_ptr<PAD> pad = std::make_unique<PAD>( aFootprint );
            pad->SetAttribute( PAD_ATTRIB::SMD );
            pad->SetLayerSet( copperLayers );
            pad->SetNumber( anchorPad.m_Identifier.IsEmpty() ? wxString::Format( wxT( "%ld" ), anchorPad.m_ID )
                                                             : anchorPad.m_Identifier );

            // Custom pad shape with an anchor at the position of one of the associated
            // pads and same size as the pad. Shape circle as it fits inside a rectangle
            // but not the other way round
            PADCODE  anchorpadcode = getPadCode( anchorPad.m_PadCodeID );
            int      anchorSize = getKiCadLength( anchorpadcode.m_Shape.m_Size, 0.6 );
            VECTOR2I anchorPos = getKiCadPoint( anchorPad.m_Position );

            if( anchorSize <= 0 )
                anchorSize = 1;

            pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
            pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CUSTOM );
            pad->SetAnchorPadShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
            pad->SetSize( PADSTACK::ALL_LAYERS, { anchorSize, anchorSize } );
            pad->SetPosition( anchorPos );

            SHAPE_POLY_SET shapePolys = getPolySetFromCadstarShape( compCopper.m_Shape, lineThickness, aFootprint );
            shapePolys.Move( -anchorPos );
            pad->AddPrimitivePoly( PADSTACK::ALL_LAYERS, shapePolys, 0, true );

            // Now renumber all the associated pads
            COMPONENT_PAD associatedPad;

            for( long padID : compCopper.m_AssociatedPadIDs )
            {
                PAD* assocPad = getPadReference( aFootprint, padID );
                assocPad->SetNumber( pad->GetNumber() );
            }

            aFootprint->Add( pad.release(), ADD_MODE::APPEND ); // Append so that we get the correct behaviour
                                                                // when finding pads by padID. See loadNets()

            m_librarycopperpads[aComponent.m_ID][anchorPad.m_ID].push_back( aFootprint->Pads().size() );

            remainingLayers ^= copperLayers; // don't process copper layers again!
        }

        if( remainingLayers.any() )
        {
            for( const PCB_LAYER_ID& layer : remainingLayers.Seq() )
            {
                drawCadstarShape( compCopper.m_Shape, layer, lineThickness, LINE_STYLE::SOLID,
                                  wxString::Format( wxT( "Component %s:%s -> Copper element" ),
                                                    aComponent.m_ReferenceName, aComponent.m_Alternate ),
                                  aFootprint );
            }
        }
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadLibraryAreas( const SYMDEF_PCB& aComponent, FOOTPRINT* aFootprint )
{
    for( const auto& [areaId, area] : aComponent.m_ComponentAreas )
    {
        if( area.m_NoVias || area.m_NoTracks )
        {
            int   lineThickness = 0; // CADSTAR areas only use the line width for display purpose
            ZONE* zone = getZoneFromCadstarShape( area.m_Shape, lineThickness, aFootprint );

            aFootprint->Add( zone, ADD_MODE::APPEND );

            if( isLayerSet( area.m_LayerID ) )
                zone->SetLayerSet( getKiCadLayerSet( area.m_LayerID ) );
            else
                zone->SetLayer( getKiCadLayer( area.m_LayerID ) );

            zone->SetIsRuleArea( true );      //import all CADSTAR areas as Keepout zones
            zone->SetDoNotAllowPads( false ); //no CADSTAR equivalent
            zone->SetZoneName( area.m_ID );

            //There is no distinction between tracks and copper pours in CADSTAR Keepout zones
            zone->SetDoNotAllowTracks( area.m_NoTracks );
            zone->SetDoNotAllowZoneFills( area.m_NoTracks );

            zone->SetDoNotAllowVias( area.m_NoVias );
        }
        else
        {
            wxString libName = aComponent.m_ReferenceName;

            if( !aComponent.m_Alternate.IsEmpty() )
                libName << wxT( " (" ) << aComponent.m_Alternate << wxT( ")" );

            reportError( wxString::Format( _( "The CADSTAR area '%s' in library component '%s' does not "
                                              "have a KiCad equivalent. The area is neither a via nor "
                                              "route keepout area. The area was not imported." ),
                                           area.m_ID,
                                           libName ) );
        }
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadLibraryPads( const SYMDEF_PCB& aComponent,
                                                  FOOTPRINT* aFootprint )
{
    for( const auto& [padId, pad] : aComponent.m_ComponentPads )
    {
        if( PAD* kiPad = getKiCadPad( pad, aFootprint ) )
        {
            aFootprint->Add( kiPad, ADD_MODE::APPEND ); // Append so that we get correct behaviour
                                                        // when finding pads by padId - see loadNets()
        }
    }
}


VECTOR2I CADSTAR_PCB_ARCHIVE_LOADER::applyPadShape( PAD* aPad, PCB_LAYER_ID aPadLayer,
                                                    const CADSTAR_PAD_SHAPE& aShape )
{
    // CADSTAR grows some shapes by a left and a right length, moving the centre off the pad origin
    VECTOR2I offset = { 0, 0 };

    auto elongatedSize =
            [&]() -> VECTOR2I
            {
                return { getKiCadLength( aShape.m_Size, 0.6 ) + getKiCadLength( aShape.m_LeftLength, 0.0 )
                                                              + getKiCadLength( aShape.m_RightLength, 0.0 ),
                         getKiCadLength( aShape.m_Size, 0.6 ) };
            };

    auto elongationOffset =
            [&]()
            {
                offset.x = getKiCadOffset( ( (long long) aShape.m_LeftLength / 2 )
                                           - ( (long long) aShape.m_RightLength / 2 ) );
            };

    switch( aShape.m_ShapeType )
    {
    case PAD_SHAPE_TYPE::ANNULUS:
        //todo fix: use custom shape instead (Donught shape, i.e. a circle with a hole)
        aPad->SetShape( aPadLayer, PAD_SHAPE::CIRCLE );
        aPad->SetSize( aPadLayer, { getKiCadLength( aShape.m_Size, 0.6 ),
                                    getKiCadLength( aShape.m_Size, 0.6 ) } );
        break;

    case PAD_SHAPE_TYPE::BULLET:
        aPad->SetShape( aPadLayer, PAD_SHAPE::CHAMFERED_RECT );
        aPad->SetSize( aPadLayer, elongatedSize() );
        aPad->SetChamferPositions( aPadLayer,
                                   RECT_CHAMFER_POSITIONS::RECT_CHAMFER_BOTTOM_LEFT
                                           | RECT_CHAMFER_POSITIONS::RECT_CHAMFER_TOP_LEFT );
        aPad->SetRoundRectRadiusRatio( aPadLayer, 0.5 );
        aPad->SetChamferRectRatio( aPadLayer, 0.0 );

        elongationOffset();
        break;

    case PAD_SHAPE_TYPE::CIRCLE:
        aPad->SetShape( aPadLayer, PAD_SHAPE::CIRCLE );
        aPad->SetSize( aPadLayer, { getKiCadLength( aShape.m_Size, 0.6 ),
                                    getKiCadLength( aShape.m_Size, 0.6 ) } );
        break;

    case PAD_SHAPE_TYPE::DIAMOND:
    {
        // Cadstar diamond shape is a square rotated 45 degrees
        // We convert it in KiCad to a square with chamfered edges
        int sizeOfSquare = KiROUND( getKiCadLength( aShape.m_Size, 0.6 ) * sqrt( 2.0 ) );
        aPad->SetShape( aPadLayer, PAD_SHAPE::RECTANGLE );
        aPad->SetChamferRectRatio( aPadLayer, 0.5 );
        aPad->SetSize( aPadLayer, { sizeOfSquare, sizeOfSquare } );

        elongationOffset();
        break;
    }

    case PAD_SHAPE_TYPE::FINGER:
        aPad->SetShape( aPadLayer, PAD_SHAPE::OVAL );
        aPad->SetSize( aPadLayer, elongatedSize() );

        elongationOffset();
        break;

    case PAD_SHAPE_TYPE::OCTAGON:
        aPad->SetShape( aPadLayer, PAD_SHAPE::CHAMFERED_RECT );
        aPad->SetChamferPositions( aPadLayer, RECT_CHAMFER_POSITIONS::RECT_CHAMFER_ALL );
        aPad->SetChamferRectRatio( aPadLayer, 0.25 );
        aPad->SetSize( aPadLayer, { getKiCadLength( aShape.m_Size, 0.6 ),
                                    getKiCadLength( aShape.m_Size, 0.6 ) } );
        break;

    case PAD_SHAPE_TYPE::RECTANGLE:
        aPad->SetShape( aPadLayer, PAD_SHAPE::RECTANGLE );
        aPad->SetSize( aPadLayer, elongatedSize() );

        elongationOffset();
        break;

    case PAD_SHAPE_TYPE::ROUNDED_RECT:
        aPad->SetShape( aPadLayer, PAD_SHAPE::ROUNDRECT );
        aPad->SetRoundRectCornerRadius( aPadLayer, getKiCadLength( aShape.m_InternalFeature, 0.0 ) );
        aPad->SetSize( aPadLayer, elongatedSize() );

        elongationOffset();
        break;

    case PAD_SHAPE_TYPE::SQUARE:
        aPad->SetShape( aPadLayer, PAD_SHAPE::RECTANGLE );
        aPad->SetSize( aPadLayer, { getKiCadLength( aShape.m_Size, 0.6 ),
                                    getKiCadLength( aShape.m_Size, 0.6 ) } );
        break;

    default:
        wxFAIL_MSG( wxT( "Unknown Pad Shape" ) );
    }

    return offset;
}


PAD* CADSTAR_PCB_ARCHIVE_LOADER::getKiCadPad( const COMPONENT_PAD& aCadstarPad, FOOTPRINT* aParent )
{
    PADCODE csPadcode = getPadCode( aCadstarPad.m_PadCodeID );
    wxString errorMSG;

    std::unique_ptr<PAD> pad = std::make_unique<PAD>( aParent );
    LSET padLayerSet;

    switch( aCadstarPad.m_Side )
    {
    case PAD_SIDE::MAXIMUM: //Bottom side
        padLayerSet |= LSET( { B_Cu, B_Paste, B_Mask } );
        break;

    case PAD_SIDE::MINIMUM: //TOP side
        padLayerSet |= LSET( { F_Cu, F_Paste, F_Mask } );
        break;

    case PAD_SIDE::THROUGH_HOLE:
        padLayerSet = LSET::AllCuMask( m_numCopperLayers ) | LSET( { F_Mask, B_Mask, F_Paste, B_Paste } );
        break;

    default:
        wxFAIL_MSG( wxT( "Unknown Pad type" ) );
    }

    pad->SetAttribute( PAD_ATTRIB::SMD ); // assume SMD pad for now
    pad->SetLocalSolderMaskMargin( 0 );
    pad->SetLocalSolderPasteMargin( 0 );
    pad->SetLocalSolderPasteMarginRatio( 0.0 );

    std::map<PCB_LAYER_ID, CADSTAR_PAD_SHAPE> copperReassigns;

    for( auto& [layer, shape] : csPadcode.m_Reassigns )
    {
        PCB_LAYER_ID kiLayer = getKiCadLayer( layer );

        if( shape.m_Size == 0 )
        {
            if( kiLayer > UNDEFINED_LAYER )
                padLayerSet.reset( kiLayer );
        }
        else
        {
            int newMargin = 0;

            if( shape.m_Size != UNDEFINED_VALUE && csPadcode.m_Shape.m_Size != UNDEFINED_VALUE )
                newMargin = getKiCadOffset( shape.m_Size - csPadcode.m_Shape.m_Size ) / 2;

            if( kiLayer == F_Mask || kiLayer == B_Mask )
            {
                std::optional<int> localMargin = pad->GetLocalSolderMaskMargin();

                if( !localMargin.has_value() )
                    pad->SetLocalSolderMaskMargin( newMargin );
                else if( std::abs( localMargin.value() ) < std::abs( newMargin ) )
                    pad->SetLocalSolderMaskMargin( newMargin );
            }
            else if( kiLayer == F_Paste || kiLayer == B_Paste )
            {
                std::optional<int> localMargin = pad->GetLocalSolderPasteMargin();

                if( !localMargin.has_value() )
                    pad->SetLocalSolderPasteMargin( newMargin );
                else if( std::abs( localMargin.value() ) < std::abs( newMargin ) )
                    pad->SetLocalSolderPasteMargin( newMargin );
            }
            else if( IsCopperLayer( kiLayer ) )
            {
                copperReassigns[kiLayer] = shape;
            }
        }
    }

    pad->SetLayerSet( padLayerSet );

    if( aCadstarPad.m_PCBonlyPad )
    {
        // PCB Only pads in CADSTAR do not have a representation in the schematic - they are
        // purely mechanical pads that have no net associated with them. Make the pad name
        // empty to avoid warnings when importing from the schematic
        pad->SetNumber( wxT( "" ) );
    }
    else
    {
        pad->SetNumber( aCadstarPad.m_Identifier.IsEmpty() ? wxString::Format( wxT( "%ld" ), aCadstarPad.m_ID )
                                                           : aCadstarPad.m_Identifier );
    }

    if( csPadcode.m_Shape.m_Size == 0 )
    {
        if( csPadcode.m_DrillDiameter == UNDEFINED_VALUE && aCadstarPad.m_Side == PAD_SIDE::THROUGH_HOLE )
        {
            // Through-hole, zero sized pad? Lets load this just on the F_Mask for now to
            // prevent DRC errors.
            // TODO: This could be a custom padstack
            pad->SetAttribute( PAD_ATTRIB::SMD );
            pad->SetLayerSet( LSET( { F_Mask } ) );
        }

        // zero sized pads seems to break KiCad so lets make it very small instead
        csPadcode.m_Shape.m_Size = 1;
    }

    VECTOR2I padOffset = applyPadShape( pad.get(), PADSTACK::ALL_LAYERS, csPadcode.m_Shape );
    VECTOR2I drillOffset = { 0, 0 }; // offset of the drill origin w.r.t. the pad (before rotating)

    // A layer reassign needs a full-custom padstack.  The shape centre can move per layer, so
    // the delta from the base shape becomes that layer's offset
    if( !copperReassigns.empty() )
    {
        pad->Padstack().SetMode( PADSTACK::MODE::CUSTOM );

        for( const auto& [kiLayer, shape] : copperReassigns )
        {
            VECTOR2I layerOffset = applyPadShape( pad.get(), kiLayer, shape );
            pad->SetOffset( kiLayer, padOffset - layerOffset );
        }
    }

    if( csPadcode.m_ReliefClearance != UNDEFINED_VALUE )
    {
        pad->Padstack().ForEachUniqueLayer(
                [&]( PCB_LAYER_ID layer )
                {
                    pad->SetThermalGap( layer, getKiCadLength( csPadcode.m_ReliefClearance, 0.5 ) );
                } );
    }

    if( csPadcode.m_ReliefWidth != UNDEFINED_VALUE )
    {
        pad->Padstack().ForEachUniqueLayer(
                [&]( PCB_LAYER_ID layer )
                {
                    pad->SetLocalThermalSpokeWidthOverride( layer, getKiCadLength( csPadcode.m_ReliefWidth, 0.5 ) );
                } );
    }

    if( csPadcode.m_DrillDiameter != UNDEFINED_VALUE )
    {
        if( csPadcode.m_SlotLength != UNDEFINED_VALUE )
        {
            pad->SetDrillShape( PAD_DRILL_SHAPE::OBLONG );
            pad->SetDrillSize( { getKiCadLength( csPadcode.m_DrillDiameter, 0.3 )
                                     + getKiCadLength( csPadcode.m_SlotLength, 0.0 ),
                                 getKiCadLength( csPadcode.m_DrillDiameter, 0.3 ) } );
        }
        else
        {
            pad->SetDrillShape( PAD_DRILL_SHAPE::CIRCLE );
            pad->SetDrillSize( { getKiCadLength( csPadcode.m_DrillDiameter, 0.3 ),
                                 getKiCadLength( csPadcode.m_DrillDiameter, 0.3 ) } );
        }

        drillOffset.x = -getKiCadOffset( csPadcode.m_DrillXoffset );
        drillOffset.y = getKiCadOffset( csPadcode.m_DrillYoffset );

        if( csPadcode.m_Plated )
            pad->SetAttribute( PAD_ATTRIB::PTH );
        else
            pad->SetAttribute( PAD_ATTRIB::NPTH );
    }
    else
    {
        pad->SetDrillSize( { 0, 0 } );
    }

    if( csPadcode.m_SlotOrientation != 0 )
    {
        LSET lset = pad->GetLayerSet();
        lset &= LSET::AllCuMask();

        if( lset.size() > 0 )
        {
            int       maxError = m_board->GetDesignSettings().m_MaxError;
            EDA_ANGLE slotAngle = ANGLE_180 - getAngle( csPadcode.m_SlotOrientation );
            bool      holeInsidePad = true;

            pad->SetPosition( { 0, 0 } );

            // Rotating the slot bakes the copper into a custom primitive, so each padstack
            // layer needs its own
            std::map<PCB_LAYER_ID, std::unique_ptr<PCB_SHAPE>> slotShapes;

            for( PCB_LAYER_ID padLayer : pad->Padstack().UniqueLayers() )
            {
                SHAPE_POLY_SET padOutline;
                pad->TransformShapeToPolygon( padOutline, padLayer, 0, maxError, ERROR_INSIDE );

                auto padShape = std::make_unique<PCB_SHAPE>();
                padShape->SetShape( SHAPE_T::POLY );
                padShape->SetFilled( true );
                padShape->SetPolyShape( padOutline );
                padShape->SetStroke( STROKE_PARAMS( 0 ) );
                padShape->Move( padOffset - drillOffset );
                padShape->Rotate( VECTOR2I( 0, 0 ), slotAngle );

                if( !padShape->GetPolyShape().Contains( { 0, 0 } ) )
                    holeInsidePad = false;

                slotShapes[padLayer] = std::move( padShape );
            }

            if( holeInsidePad )
            {
                for( auto& [padLayer, padShape] : slotShapes )
                {
                    pad->SetAnchorPadShape( padLayer, PAD_SHAPE::RECTANGLE );
                    pad->SetSize( padLayer, VECTOR2I( { 4, 4 } ) );
                    pad->SetShape( padLayer, PAD_SHAPE::CUSTOM );

                    // The outline already includes the layer offset; leaving it set shifts twice
                    pad->SetOffset( padLayer, { 0, 0 } );
                    pad->AddPrimitive( padLayer, padShape.release() );
                }

                padOffset   = { 0, 0 };
            }
            else
            {
                // The CADSTAR pad has the hole shape outside the pad shape
                // Lets just put the hole in the center of the pad instead
                csPadcode.m_SlotOrientation = 0;
                drillOffset                 = { 0, 0 };

                errorMSG += wxT( "\n - " )
                            + wxString::Format( _( "The CADSTAR pad definition '%s' has the hole shape outside the "
                                                   "pad shape. The hole has been moved to the center of the pad." ),
                                                csPadcode.m_Name );
            }
        }
        else
        {
            wxFAIL_MSG( wxT( "No copper layers defined in the pad?" ) );
            csPadcode.m_SlotOrientation = 0;
            pad->SetOffset( PADSTACK::ALL_LAYERS, drillOffset );
        }
    }
    else
    {
        // The reassigned layers already carry the offset that centres their own copper
        for( PCB_LAYER_ID padLayer : pad->Padstack().UniqueLayers() )
            pad->SetOffset( padLayer, pad->GetOffset( padLayer ) + drillOffset );
    }

    EDA_ANGLE padOrientation = getAngle( aCadstarPad.m_OrientAngle ) + getAngle( csPadcode.m_Shape.m_OrientAngle );

    RotatePoint( padOffset, padOrientation );
    RotatePoint( drillOffset, padOrientation );
    pad->SetPosition( getKiCadPoint( aCadstarPad.m_Position ) - padOffset - drillOffset );
    pad->SetOrientation( padOrientation + getAngle( csPadcode.m_SlotOrientation ) );

    //log warnings:
    if( m_padcodesTested.find( csPadcode.m_ID ) == m_padcodesTested.end() && !errorMSG.IsEmpty() )
    {
        reportError( wxString::Format( _( "The CADSTAR pad definition '%s' has import errors: %s" ),
                                       csPadcode.m_Name,
                                       errorMSG ) );

        m_padcodesTested.insert( csPadcode.m_ID );
    }

    return pad.release();
}


PAD*& CADSTAR_PCB_ARCHIVE_LOADER::getPadReference( FOOTPRINT* aFootprint, long aCadstarPadID )
{
    size_t index = aCadstarPadID - (long) 1;

    if( !( index < aFootprint->Pads().size() ) )
    {
        THROW_IO_ERRORF( _( "Unable to find pad index '%ld' in footprint '%s'." ),
                         (long) aCadstarPadID, aFootprint->GetReference() );
    }

    return aFootprint->Pads().at( index );
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadGroups()
{
    for( std::pair<wxString, GROUP> groupPair : m_Layout.m_Groups )
    {
        GROUP& csGroup = groupPair.second;

        PCB_GROUP* kiGroup = new PCB_GROUP( m_board );

        m_board->Add( kiGroup );
        kiGroup->SetName( csGroup.m_Name );
        kiGroup->SetLocked( csGroup.m_Fixed );

        m_groupMap.insert( { csGroup.m_ID, kiGroup } );
    }

    //now add any groups to their parent group
    for( std::pair<wxString, GROUP> groupPair : m_Layout.m_Groups )
    {
        GROUP& csGroup = groupPair.second;

        if( !csGroup.m_GroupID.IsEmpty() )
        {
            if( m_groupMap.find( csGroup.m_GroupID ) == m_groupMap.end() )
            {
                THROW_IO_ERRORF( _( "Unable to find group ID %s in the group definitions." ), csGroup.m_GroupID );
            }
            else if( m_groupMap.find( csGroup.m_ID ) == m_groupMap.end() )
            {
                THROW_IO_ERRORF( _( "Unable to find sub group %s in the group map (parent group ID=%s, Name=%s)." ),
                                 csGroup.m_ID,
                                 csGroup.m_GroupID,
                                 csGroup.m_Name );
            }
            else
            {
                PCB_GROUP* kiCadGroup  = m_groupMap.at( csGroup.m_ID );
                PCB_GROUP* parentGroup = m_groupMap.at( csGroup.m_GroupID );
                parentGroup->AddItem( kiCadGroup );
            }
        }
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadBoards()
{
    for( std::pair<wxString, CADSTAR_BOARD> boardPair : m_Layout.m_Boards )
    {
        CADSTAR_BOARD&   board      = boardPair.second;
        wxString         boardGroup = createUniqueGroupID( wxT( "Board" ) );

        drawCadstarShape( board.m_Shape, PCB_LAYER_ID::Edge_Cuts, getLineThickness( board.m_LineCodeID ),
                          getLineStyle( board.m_LineCodeID ), wxString::Format( wxT( "BOARD %s" ), board.m_ID ),
                          m_board, boardGroup );

        if( !board.m_GroupID.IsEmpty() )
            addToGroup( board.m_GroupID, getKiCadGroup( boardGroup ) );

        //TODO process board attributes when KiCad supports them
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadFigures()
{
    for( std::pair<wxString, FIGURE> figPair : m_Layout.m_Figures )
    {
        FIGURE& fig = figPair.second;

        for( const PCB_LAYER_ID& layer : getKiCadLayerSet( fig.m_LayerID ).Seq() )
        {
            drawCadstarShape( fig.m_Shape, layer, getLineThickness( fig.m_LineCodeID ),
                              getLineStyle( fig.m_LineCodeID ),
                              wxString::Format( wxT( "FIGURE %s" ), fig.m_ID ),
                              m_board, fig.m_GroupID );
        }

        //TODO process "swaprule" (doesn't seem to apply to Layout Figures?)
        //TODO process re-use block when KiCad Supports it
        //TODO process attributes when KiCad Supports attributes in figures
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadTexts()
{
    for( std::pair<wxString, TEXT> txtPair : m_Layout.m_Texts )
    {
        TEXT& csTxt = txtPair.second;
        drawCadstarText( csTxt, m_board );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadDimensions()
{
    for( const auto& [dimId, csDim] : m_Layout.m_Dimensions )
    {
        switch( csDim.m_Type )
        {
        case DIMENSION::TYPE::LINEARDIM:
            switch( csDim.m_Subtype )
            {
            case DIMENSION::SUBTYPE::ANGLED:
                reportWarning( wxString::Format( _( "Dimension ID %s is an angled dimension, which has no KiCad "
                                                    "equivalent. An aligned dimension was loaded instead." ),
                                                 csDim.m_ID ) );
                KI_FALLTHROUGH;
            case DIMENSION::SUBTYPE::DIRECT:
            case DIMENSION::SUBTYPE::ORTHOGONAL:
            {
                if( csDim.m_Line.m_Style == DIMENSION::LINE::STYLE::EXTERNAL )
                {
                    reportWarning( wxString::Format( _( "Dimension ID %s has 'External' style in CADSTAR. External "
                                                        "dimension styles are not yet supported in KiCad. The "
                                                        "dimension object was imported with an internal dimension "
                                                        "style instead." ),
                                                     csDim.m_ID ) );
                }

                PCB_DIM_ALIGNED* dimension = nullptr;

                if( csDim.m_Subtype == DIMENSION::SUBTYPE::ORTHOGONAL )
                {
                    dimension = new PCB_DIM_ORTHOGONAL( m_board );
                    PCB_DIM_ORTHOGONAL* orDim = static_cast<PCB_DIM_ORTHOGONAL*>( dimension );

                    if( csDim.m_ExtensionLineParams.m_Start.x == csDim.m_Line.m_Start.x )
                        orDim->SetOrientation( PCB_DIM_ORTHOGONAL::DIR::HORIZONTAL );
                    else
                        orDim->SetOrientation( PCB_DIM_ORTHOGONAL::DIR::VERTICAL );
                }
                else
                {
                    dimension = new PCB_DIM_ALIGNED( m_board, PCB_DIM_ALIGNED_T );
                }

                m_board->Add( dimension, ADD_MODE::APPEND );
                applyDimensionSettings( csDim, dimension );

                dimension->SetExtensionHeight( getKiCadLength( csDim.m_ExtensionLineParams.m_Overshoot, 0.0 ) );

                // Calculate height:
                VECTOR2I crossbarStart = getKiCadPoint( csDim.m_Line.m_Start );
                VECTOR2I crossbarEnd = getKiCadPoint( csDim.m_Line.m_End );
                VECTOR2I crossbarVector = crossbarEnd - crossbarStart;
                VECTOR2I heightVector = crossbarStart - dimension->GetStart();
                double   height = 0.0;

                if( csDim.m_Subtype == DIMENSION::SUBTYPE::ORTHOGONAL )
                {
                    if( csDim.m_ExtensionLineParams.m_Start.x == csDim.m_Line.m_Start.x )
                        height = heightVector.y;
                    else
                        height = heightVector.x;
                }
                else
                {
                    EDA_ANGLE angle( crossbarVector );
                    angle += ANGLE_90;
                    height = heightVector.x * angle.Cos() + heightVector.y * angle.Sin();
                }

                dimension->SetHeight( height );
            }
            break;

            default:
                // Radius and diameter dimensions are LEADERDIM (even if not actually leader)
                // Angular dimensions are always ANGLEDIM
                reportError( wxString::Format( _( "Unexpected Dimension type (ID %s). This was not imported." ),
                                               csDim.m_ID ) );
                continue;
            }
            break;

        case DIMENSION::TYPE::LEADERDIM:
            //TODO: update import when KiCad supports radius and diameter dimensions

            if( csDim.m_Line.m_Style == DIMENSION::LINE::STYLE::INTERNAL )
            {
                // "internal" is a simple double sided arrow from start to end (no extension lines)
                PCB_DIM_ALIGNED* dimension = new PCB_DIM_ALIGNED( m_board, PCB_DIM_ALIGNED_T );
                m_board->Add( dimension, ADD_MODE::APPEND );
                applyDimensionSettings( csDim, dimension );

                // Lets set again start/end:
                dimension->SetStart( getKiCadPoint( csDim.m_Line.m_Start ) );
                dimension->SetEnd( getKiCadPoint( csDim.m_Line.m_End ) );

                // Do not use any extension lines:
                dimension->SetExtensionOffset( 0 );
                dimension->SetExtensionHeight( 0 );
                dimension->SetHeight( 0 );
            }
            else
            {
                // "external" is a "leader" style dimension
                PCB_DIM_LEADER* leaderDim = new PCB_DIM_LEADER( m_board );
                m_board->Add( leaderDim, ADD_MODE::APPEND );

                applyDimensionSettings( csDim, leaderDim );
                leaderDim->SetStart( getKiCadPoint( csDim.m_Line.m_End ) );

                /*
                 * In CADSTAR, the resulting shape orientation of the leader dimension depends on
                 * on the positions of the #Start (S) and #End (E) points as shown below. In the
                 * diagrams below, the leader angle (angRad) is represented by HEV
                 *
                 * Orientation 1: (orientX = -1,  |     Orientation 2: (orientX = 1,
                 *                 orientY = 1)   |                     orientY = 1)
                 *                                |
                 * --------V                      |               V----------
                 *          \                     |              /
                 *           \                    |             /
                 * H         _E/                  |           \E_           H
                 *                                |
                 *                     S          |     S
                 *                                |
                 *
                 * Orientation 3: (orientX = -1,  |     Orientation 4: (orientX = 1,
                 *                 orientY = -1)  |                     orientY = -1)
                 *                                |
                 *                     S          |     S
                 *             _                  |            _
                 *  H           E\                |          /E             H
                 *             /                  |            \
                 *            /                   |             \
                 * ----------V                    |              V-----------
                 *                                |
                 *
                 * Corner cases:
                 *
                 * It is not possible to generate a leader object with start and end point being
                 * identical. Assume Orientation 2 if start and end points are identical.
                 *
                 * If start and end points are aligned vertically (i.e. S.x == E.x):
                 * - If E.y > S.y - Orientation 2
                 * - If E.y < S.y - Orientation 4
                 *
                 * If start and end points are aligned horitontally (i.e. S.y == E.y):
                 * - If E.x > S.x - Orientation 2
                 * - If E.x < S.x - Orientation 1
                 */
                double  angRad = DEG2RAD( getAngleDegrees( csDim.m_Line.m_LeaderAngle ) );

                double orientX = 1;
                double orientY = 1;

                if( csDim.m_Line.m_End.x >= csDim.m_Line.m_Start.x )
                {
                    if( csDim.m_Line.m_End.y >= csDim.m_Line.m_Start.y )
                    {
                        //Orientation 2
                        orientX = 1;
                        orientY = 1;
                    }
                    else
                    {
                        //Orientation 4
                        orientX = 1;
                        orientY = -1;
                    }
                }
                else
                {
                    if( csDim.m_Line.m_End.y >= csDim.m_Line.m_Start.y )
                    {
                        //Orientation 1
                        orientX = -1;
                        orientY = 1;
                    }
                    else
                    {
                        //Orientation 3
                        orientX = -1;
                        orientY = -1;
                    }
                }

                VECTOR2I endOffset( csDim.m_Line.m_LeaderLineLength * cos( angRad ) * orientX,
                                    csDim.m_Line.m_LeaderLineLength * sin( angRad ) * orientY );

                VECTOR2I endPoint = VECTOR2I( csDim.m_Line.m_End ) + endOffset;
                VECTOR2I txtPoint( endPoint.x + ( csDim.m_Line.m_LeaderLineExtensionLength * orientX ),
                                   endPoint.y );

                leaderDim->SetEnd( getKiCadPoint( endPoint ) );
                leaderDim->SetTextPos( getKiCadPoint( txtPoint ) );
                leaderDim->SetOverrideText( ParseTextFields( csDim.m_Text.m_Text, &m_context ) );
                leaderDim->SetPrefix( wxEmptyString );
                leaderDim->SetSuffix( wxEmptyString );
                leaderDim->SetUnitsFormat( DIM_UNITS_FORMAT::NO_SUFFIX );

                if( orientX == 1 )
                    leaderDim->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
                else
                    leaderDim->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );

                leaderDim->SetExtensionOffset( 0 );
            }
            break;

        case DIMENSION::TYPE::ANGLEDIM:
            //TODO: update import when KiCad supports angular dimensions
            reportError( wxString::Format( _( "Dimension %s is an angular dimension which has no KiCad equivalent. "
                                              "The object was not imported." ),
                                           csDim.m_ID ) );
            break;
        }
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadAreas()
{
    for( const auto& [areaId, area] : m_Layout.m_Areas )
    {
        if( area.m_NoVias || area.m_NoTracks || area.m_Keepout || area.m_Routing )
        {
            int   lineThickness = 0; // CADSTAR areas only use the line width for display purpose
            ZONE* zone = getZoneFromCadstarShape( area.m_Shape, lineThickness, m_board );

            m_board->Add( zone, ADD_MODE::APPEND );

            if( isLayerSet( area.m_LayerID ) )
                zone->SetLayerSet( getKiCadLayerSet( area.m_LayerID ) );
            else
                zone->SetLayer( getKiCadLayer( area.m_LayerID ) );

            zone->SetIsRuleArea( true );      //import all CADSTAR areas as Keepout zones
            zone->SetDoNotAllowPads( false ); //no CADSTAR equivalent
            zone->SetZoneName( area.m_Name );

            zone->SetDoNotAllowFootprints( area.m_Keepout );

            zone->SetDoNotAllowTracks( area.m_NoTracks );
            zone->SetDoNotAllowZoneFills( area.m_NoTracks );

            zone->SetDoNotAllowVias( area.m_NoVias );

            if( area.m_Placement )
            {
                reportWarning( wxString::Format( _( "The CADSTAR area '%s' is marked as a placement area in "
                                                    "CADSTAR. Placement areas are not supported in KiCad. Only "
                                                    "the supported elements for the area were imported." ),
                                                 area.m_Name ) );
            }
        }
        else
        {
            reportError( wxString::Format( _( "The CADSTAR area '%s' does not have a KiCad equivalent. Pure "
                                              "Placement areas are not supported." ),
                                           area.m_Name ) );
        }

        //todo Process area.AreaHeight when KiCad supports 3D design rules
        //TODO process attributes
        //TODO process addition to a group
        //TODO process "swaprule"
        //TODO process re-use block
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadComponents()
{
    for( const auto& [compId, comp] : m_Layout.m_Components )
    {
        if( !comp.m_VariantID.empty() && comp.m_VariantParentComponentID != comp.m_ID )
            continue; // Only load master Variant

        auto fpIter = m_libraryMap.find( comp.m_SymdefID );

        if( fpIter == m_libraryMap.end() )
        {
            THROW_IO_ERRORF( _( "Unable to find component '%s' in the library (Symdef ID: '%s')" ),
                             comp.m_Name,
                             comp.m_SymdefID );
        }

        FOOTPRINT* libFootprint = fpIter->second;

        // Use Duplicate() to ensure unique KIID for all objects
        FOOTPRINT* footprint = static_cast<FOOTPRINT*>( libFootprint->Duplicate( IGNORE_PARENT_GROUP ) );

        m_board->Add( footprint, ADD_MODE::APPEND );

        std::vector<std::vector<wxString>> netTiePadGroups;

        for( const wxString& padGroup : footprint->GetNetTiePadGroups() )
            netTiePadGroups.emplace_back( FOOTPRINT::ParseNetTiePadGroup( padGroup ) );

        auto replaceInNetTies =
                [&]( const wxString& number, const wxString& replacement )
                    {
                        for( std::vector<wxString>& padGroup : netTiePadGroups )
                        {
                            for( wxString& pad : padGroup )
                            {
                                if( pad == number )
                                    pad = replacement;
                            }
                        }
                    };

        // First lets fix the pad names on the footprint.
        // CADSTAR defines the pad name in the PART definition and the SYMDEF (i.e. the PCB
        // footprint definition) uses a numerical sequence. COMP is the only object that has
        // visibility of both the SYMDEF and PART.
        if( m_Parts.m_PartDefinitions.find( comp.m_PartID ) != m_Parts.m_PartDefinitions.end() )
        {
            PART part = m_Parts.m_PartDefinitions.at( comp.m_PartID );

            // CADSTAR joins a part pin to the pad with the same identifier, so the pin count may
            // exceed the pad count. Renames are collected first so one cannot capture another
            std::map<wxString, std::vector<PAD*>> padsByIdentifier;

            for( PAD* pad : footprint->Pads() )
                padsByIdentifier[pad->GetNumber()].push_back( pad );

            std::map<PAD*, wxString> renames;
            const bool               sameCount = part.m_Definition.m_Pins.size() == footprint->Pads().size();

            for( const auto& [pinID, pin] : part.m_Definition.m_Pins )
            {
                wxString pinName = pin.m_Name;

                if( pinName.empty() )
                    pinName = pin.m_Identifier;

                if( pinName.empty() )
                    pinName = wxString::Format( wxT( "%ld" ), pin.m_ID );

                std::vector<PAD*> targets;

                auto it = padsByIdentifier.find( pin.m_Identifier );

                // PCB-only pads have no identifier and must not match a pin without one
                if( !pin.m_Identifier.empty() && it != padsByIdentifier.end() )
                    targets = it->second;
                else if( sameCount )
                    targets.push_back( getPadReference( footprint, pin.m_ID ) );

                for( PAD* pad : targets )
                    renames.emplace( pad, pinName );
            }

            for( const auto& [pad, name] : renames )
            {
                replaceInNetTies( pad->GetNumber(), name );
                pad->SetNumber( name );
            }
        }

        //Override pads with pad exceptions
        if( comp.m_PadExceptions.size() > 0 )
        {
            SYMDEF_PCB fpLibEntry = m_Library.m_ComponentDefinitions.at( comp.m_SymdefID );

            for( std::pair<long, PADEXCEPTION> padPair : comp.m_PadExceptions )
            {
                PADEXCEPTION& padEx = padPair.second;
                COMPONENT_PAD csPad = fpLibEntry.m_ComponentPads.at( padPair.first );

                // Reset the pad to be around 0,0
                csPad.m_Position -= fpLibEntry.m_Origin;
                csPad.m_Position += m_designCenter;

                if( !padEx.m_PadCode.IsEmpty() )
                    csPad.m_PadCodeID = padEx.m_PadCode;

                if( padEx.m_OverrideExits )
                    csPad.m_Exits = padEx.m_Exits;

                if( padEx.m_OverrideOrientation )
                    csPad.m_OrientAngle = padEx.m_OrientAngle;

                if( padEx.m_OverrideSide )
                    csPad.m_Side = padEx.m_Side;

                // Find the pad in the footprint definition
                PAD* kiPad = getPadReference( footprint, padEx.m_ID );

                wxString padNumber = kiPad->GetNumber();

                delete kiPad;

                if( ( kiPad = getKiCadPad( csPad, footprint ) ) )
                {
                    replaceInNetTies( kiPad->GetNumber(), padNumber );
                    kiPad->SetNumber( padNumber );

                    // Change the pointer in the footprint to the newly created pad
                    getPadReference( footprint, padEx.m_ID ) = kiPad;
                }
            }
        }

        footprint->ClearNetTiePadGroups();

        for( const std::vector<wxString>& padGroup : netTiePadGroups )
            footprint->AddNetTiePadGroup( wxStringJoin( padGroup, ',' ) );

        //set to empty string to avoid duplication when loading attributes:
        footprint->SetValue( wxEmptyString );

        footprint->SetPosition( getKiCadPoint( comp.m_Origin ) );
        footprint->SetOrientation( getAngle( comp.m_OrientAngle ) );
        footprint->SetReference( comp.m_Name );

        if( comp.m_Mirror )
        {
            EDA_ANGLE mirroredAngle = - getAngle( comp.m_OrientAngle );
            mirroredAngle.Normalize180();
            footprint->SetOrientation( mirroredAngle );
            footprint->Flip( getKiCadPoint( comp.m_Origin ), FLIP_DIRECTION::LEFT_RIGHT );
        }

        loadComponentAttributes( comp, footprint );

        if( !comp.m_PartID.IsEmpty() && comp.m_PartID != wxT( "NO_PART" ) )
            footprint->SetLibDescription( getPart( comp.m_PartID ).m_Definition.m_Name );

        m_componentMap.insert( { comp.m_ID, footprint } );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadDocumentationSymbols()
{
    //No KiCad equivalent. Loaded as graphic and text elements instead

    for( std::pair<wxString, DOCUMENTATION_SYMBOL> docPair : m_Layout.m_DocumentationSymbols )
    {
        DOCUMENTATION_SYMBOL& docSymInstance = docPair.second;


        auto docSymIter = m_Library.m_ComponentDefinitions.find( docSymInstance.m_SymdefID );

        if( docSymIter == m_Library.m_ComponentDefinitions.end() )
        {
            THROW_IO_ERRORF( _( "Unable to find documentation symbol in the library (Symdef ID: '%s')" ),
                             docSymInstance.m_SymdefID );
        }

        SYMDEF_PCB& docSymDefinition = ( *docSymIter ).second;
        VECTOR2I    moveVector = getKiCadPoint( docSymInstance.m_Origin ) - getKiCadPoint( docSymDefinition.m_Origin );
        double rotationAngle = getAngleTenthDegree( docSymInstance.m_OrientAngle );
        double scalingFactor = (double) docSymInstance.m_ScaleRatioNumerator
                               / (double) docSymInstance.m_ScaleRatioDenominator;
        VECTOR2I centreOfTransform = getKiCadPoint( docSymDefinition.m_Origin );
        bool     mirrorInvert      = docSymInstance.m_Mirror;

        //create a group to store the items in
        wxString groupName = docSymDefinition.m_ReferenceName;

        if( !docSymDefinition.m_Alternate.IsEmpty() )
            groupName += wxT( " (" ) + docSymDefinition.m_Alternate + wxT( ")" );

        wxString groupID = createUniqueGroupID( groupName );

        LSEQ layers = getKiCadLayerSet( docSymInstance.m_LayerID ).Seq();

        for( PCB_LAYER_ID layer : layers )
        {
            for( std::pair<wxString, FIGURE> figPair : docSymDefinition.m_Figures )
            {
                FIGURE fig = figPair.second;
                drawCadstarShape( fig.m_Shape, layer, getLineThickness( fig.m_LineCodeID ),
                                  getLineStyle( fig.m_LineCodeID ),
                                  wxString::Format( wxT( "DOCUMENTATION SYMBOL %s, FIGURE %s" ),
                                                    docSymDefinition.m_ReferenceName,
                                                    fig.m_ID ),
                                  m_board, groupID, moveVector, rotationAngle, scalingFactor,
                                  centreOfTransform, mirrorInvert );
            }
        }

        for( std::pair<wxString, TEXT> textPair : docSymDefinition.m_Texts )
        {
            TEXT txt = textPair.second;
            drawCadstarText( txt, m_board, groupID, docSymInstance.m_LayerID, moveVector, rotationAngle,
                             scalingFactor, centreOfTransform, mirrorInvert );
        }
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadTemplates()
{
    for( const auto& [templateId, csTemplate] : m_Layout.m_Templates )
    {
        int zonelinethickness = 0; // The line thickness in CADSTAR is only for display purposes but
                                   // does not affect the end copper result.
        ZONE* zone = getZoneFromCadstarShape( csTemplate.m_Shape, zonelinethickness, m_board );

        m_board->Add( zone, ADD_MODE::APPEND );

        zone->SetZoneName( csTemplate.m_Name );
        zone->SetLayer( getKiCadLayer( csTemplate.m_LayerID ) );
        zone->SetAssignedPriority( 1 ); // initially 1, we will increase in calculateZonePriorities

        if( !( csTemplate.m_NetID.IsEmpty() || csTemplate.m_NetID == wxT( "NONE" ) ) )
            zone->SetNet( getKiCadNet( csTemplate.m_NetID ) );

        if( csTemplate.m_Pouring.m_AllowInNoRouting )
        {
            reportWarning( wxString::Format( _( "The CADSTAR template '%s' has the setting 'Allow in No Routing "
                                                "Areas' enabled. This setting has no KiCad equivalent, so it has "
                                                "been ignored." ),
                                             csTemplate.m_Name ) );
        }

        if( csTemplate.m_Pouring.m_BoxIsolatedPins )
        {
            reportWarning( wxString::Format( _( "The CADSTAR template '%s' has the setting 'Box Isolated Pins' "
                                                "enabled. This setting has no KiCad equivalent, so it has been "
                                                "ignored." ),
                                             csTemplate.m_Name ) );
        }

        if( csTemplate.m_Pouring.m_AutomaticRepour )
        {
            reportWarning( wxString::Format( _( "The CADSTAR template '%s' has the setting 'Automatic Repour' "
                                                "enabled. This setting has no KiCad equivalent, so it has been "
                                                "ignored." ),
                                             csTemplate.m_Name ) );
        }

        // Sliver width has different behaviour to KiCad Zone's minimum thickness
        // In Cadstar 'Sliver width' has to be greater than the Copper thickness, whereas in
        // Kicad it is the opposite.
        if( csTemplate.m_Pouring.m_SliverWidth != 0 )
        {
            reportWarning( wxString::Format( _( "The CADSTAR template '%s' has a non-zero value defined for the "
                                                "'Sliver Width' setting. There is no KiCad equivalent for "
                                                "this, so this setting was ignored." ),
                                             csTemplate.m_Name ) );
        }


        if( csTemplate.m_Pouring.m_MinIsolatedCopper != csTemplate.m_Pouring.m_MinDisjointCopper )
        {
            reportWarning( wxString::Format( _( "The CADSTAR template '%s' has different settings for "
                                                "'Retain Poured Copper - Disjoint' and "
                                                "'Retain Poured Copper - Isolated'. KiCad does not distinguish "
                                                "between these two settings. The setting for disjoint copper "
                                                "has been applied as the minimum island area of the KiCad Zone." ),
                                             csTemplate.m_Name ) );
        }

        long long minIslandArea = -1;

        if( csTemplate.m_Pouring.m_MinDisjointCopper != UNDEFINED_VALUE )
        {
            minIslandArea = (long long) getKiCadLength( csTemplate.m_Pouring.m_MinDisjointCopper, 0.2 )
                            * (long long) getKiCadLength( csTemplate.m_Pouring.m_MinDisjointCopper, 0.2 );

            zone->SetIslandRemovalMode( ISLAND_REMOVAL_MODE::AREA );
        }
        else
        {
            zone->SetIslandRemovalMode( ISLAND_REMOVAL_MODE::ALWAYS );
        }

        zone->SetMinIslandArea( minIslandArea );

        // In cadstar zone clearance is in addition to the global clearance.
        // TODO: need to create custom rules for individual items: zone to pad, zone to track, etc.
        int clearance = getKiCadLength( csTemplate.m_Pouring.m_AdditionalIsolation, 0.0005 );
        clearance += m_board->GetDesignSettings().m_MinClearance;

        zone->SetLocalClearance( clearance );

        COPPERCODE pouringCopperCode = getCopperCode( csTemplate.m_Pouring.m_CopperCodeID );
        int        minThickness = getKiCadLength( pouringCopperCode.m_CopperWidth, 0.25 );
        zone->SetMinThickness( minThickness );

        if( csTemplate.m_Pouring.m_FillType == TEMPLATE::POURING::COPPER_FILL_TYPE::HATCHED )
        {
            zone->SetFillMode( ZONE_FILL_MODE::HATCH_PATTERN );
            zone->SetHatchGap( getKiCadHatchCodeGap( csTemplate.m_Pouring.m_HatchCodeID ) );
            zone->SetHatchThickness( getKiCadHatchCodeThickness( csTemplate.m_Pouring.m_HatchCodeID ) );
            zone->SetHatchOrientation( getHatchCodeAngle( csTemplate.m_Pouring.m_HatchCodeID ) );
        }
        else
        {
            zone->SetFillMode( ZONE_FILL_MODE::POLYGONS );
        }

        if( csTemplate.m_Pouring.m_ThermalReliefOnPads != csTemplate.m_Pouring.m_ThermalReliefOnVias
            || csTemplate.m_Pouring.m_ThermalReliefPadsAngle != csTemplate.m_Pouring.m_ThermalReliefViasAngle )
        {
            reportWarning( wxString::Format( _( "The CADSTAR template '%s' has different settings for thermal relief "
                                                "in pads and vias. KiCad only supports one single setting for both. "
                                                "The setting for pads has been applied." ),
                                             csTemplate.m_Name ) );
        }

        COPPERCODE reliefCopperCode = getCopperCode( csTemplate.m_Pouring.m_ReliefCopperCodeID );
        int        spokeWidth = getKiCadLength( reliefCopperCode.m_CopperWidth, 0.5 );
        int        reliefWidth = getKiCadLength( csTemplate.m_Pouring.m_ClearanceWidth, 0.5 );

        // Cadstar supports having a spoke width thinner than the minimum thickness of the zone, but
        // this is not permitted in KiCad. We load it as solid fill instead.
        if( csTemplate.m_Pouring.m_ThermalReliefOnPads && reliefWidth > 0 )
        {
            if( spokeWidth < minThickness )
            {
                reportWarning( wxString::Format( _( "The CADSTAR template '%s' has thermal reliefs in the original "
                                                    "design but the spoke width (%s) is thinner than the minimum "
                                                    "thickness of the zone (%s). KiCad requires the minimum thickness "
                                                    "of the zone to be preserved.  Therefore the minimum thickness "
                                                    "has been applied as the new spoke width and will be applied next "
                                                    "time the zones are filled." ),
                                                 csTemplate.m_Name,
                                                 MessageTextFromValue( pcbIUScale, EDA_UNITS::MM,
                                                                       getKiCadLength( spokeWidth, 0.5 ), true ),
                                                 MessageTextFromValue( pcbIUScale, EDA_UNITS::MM,
                                                                       getKiCadLength( minThickness, 0.25 ), true ) ) );

                spokeWidth = minThickness;
            }

            zone->SetThermalReliefGap( reliefWidth );
            zone->SetThermalReliefSpokeWidth( spokeWidth );
            zone->SetPadConnection( ZONE_CONNECTION::THERMAL );
        }
        else
        {
            zone->SetPadConnection( ZONE_CONNECTION::FULL );
        }

        m_zonesMap.insert( { csTemplate.m_ID, zone } );
    }

    //Now create power plane layers:
    for( const wxString& layer : m_powerPlaneLayers )
    {
        wxASSERT( m_Assignments.m_Layerdefs.m_Layers.find( layer ) != m_Assignments.m_Layerdefs.m_Layers.end() );

        //The net name will equal the layer name
        wxString powerPlaneLayerName = m_Assignments.m_Layerdefs.m_Layers.at( layer ).m_Name;
        wxString netid               = wxEmptyString;

        for( std::pair<wxString, NET_PCB> netPair : m_Layout.m_Nets )
        {
            NET_PCB net = netPair.second;

            if( net.m_Name == powerPlaneLayerName )
            {
                netid = net.m_ID;
                break;
            }
        }

        for( std::pair<wxString, CADSTAR_BOARD> boardPair : m_Layout.m_Boards )
        {
            //create a zone in each board shape
            BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
            CADSTAR_BOARD& board = boardPair.second;
            int    defaultLineThicknesss = bds.GetLineThickness( PCB_LAYER_ID::Edge_Cuts );
            ZONE*  zone = getZoneFromCadstarShape( board.m_Shape, defaultLineThicknesss, m_board );

            m_board->Add( zone, ADD_MODE::APPEND );

            zone->SetZoneName( powerPlaneLayerName );
            zone->SetLayer( getKiCadLayer( layer ) );
            zone->SetFillMode( ZONE_FILL_MODE::POLYGONS );
            zone->SetPadConnection( ZONE_CONNECTION::FULL );
            zone->SetMinIslandArea( -1 );
            zone->SetAssignedPriority( 0 ); // Priority always 0 (lowest priority) for implied power planes.
            zone->SetNet( netid.IsEmpty() ? NETINFO_LIST::OrphanedItem() : getKiCadNet( netid ) );
        }
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadCoppers()
{
    for( std::pair<wxString, COPPER> copPair : m_Layout.m_Coppers )
    {
        COPPER& csCopper = copPair.second;
        int     copperWidth = getKiCadLength( getCopperCode( csCopper.m_CopperCodeID ).m_CopperWidth, 0.2 );


        checkPoint();

        if( !csCopper.m_PouredTemplateID.IsEmpty() )
        {
            ZONE* pouredZone = m_zonesMap.at( csCopper.m_PouredTemplateID );
            SHAPE_POLY_SET fill;

            if( csCopper.m_Shape.m_Type == SHAPE_TYPE::OPENSHAPE )
            {
                // This is usually for themal reliefs. They are lines of copper with a thickness.
                // We convert them to an oval in most cases, but handle also the possibility of
                // encountering arcs in here.

                std::vector<PCB_SHAPE*> outlineShapes = getShapesFromVertices( csCopper.m_Shape.m_Vertices );

                for( PCB_SHAPE* shape : outlineShapes )
                {
                    SHAPE_POLY_SET poly;

                    if( shape->GetShape() == SHAPE_T::ARC )
                    {
                        TransformArcToPolygon( poly, shape->GetStart(), shape->GetArcMid(), shape->GetEnd(),
                                               copperWidth, pouredZone->GetMaxError(), ERROR_LOC::ERROR_INSIDE );
                    }
                    else
                    {
                        TransformOvalToPolygon( poly, shape->GetStart(), shape->GetEnd(), copperWidth,
                                                pouredZone->GetMaxError(), ERROR_LOC::ERROR_INSIDE );
                    }

                    poly.ClearArcs();
                    fill.BooleanAdd( poly );
                }

            }
            else
            {
                fill = getPolySetFromCadstarShape( csCopper.m_Shape, -1 );
                fill.ClearArcs();
                fill.Inflate( copperWidth / 2, CORNER_STRATEGY::ROUND_ALL_CORNERS, pouredZone->GetMaxError() );
            }

            if( pouredZone->HasFilledPolysForLayer( getKiCadLayer( csCopper.m_LayerID ) ) )
                fill.BooleanAdd( *pouredZone->GetFill( getKiCadLayer( csCopper.m_LayerID ) ) );

            fill.Fracture();

            pouredZone->SetFilledPolysList( getKiCadLayer( csCopper.m_LayerID ), fill );
            pouredZone->SetIsFilled( true );
            pouredZone->SetNeedRefill( false );
            continue;
        }

        // For now we are going to load coppers to a KiCad zone however this isn't perfect
        //TODO: Load onto a graphical polygon with a net

        if( !m_doneCopperWarning )
        {
            reportWarning( _( "The CADSTAR design contains COPPER elements, which have no direct KiCad "
                              "equivalent. These have been imported as a KiCad Zone if solid or hatch "
                              "filled, or as a KiCad Track if the shape was an unfilled outline (open or "
                              "closed)." ) );
            m_doneCopperWarning = true;
        }


        if( csCopper.m_Shape.m_Type == SHAPE_TYPE::OPENSHAPE || csCopper.m_Shape.m_Type == SHAPE_TYPE::OUTLINE )
        {
            std::vector<PCB_SHAPE*> outlineShapes = getShapesFromVertices( csCopper.m_Shape.m_Vertices );

            std::vector<PCB_TRACK*> outlineTracks = makeTracksFromShapes( outlineShapes, m_board,
                                                      getKiCadNet( csCopper.m_NetRef.m_NetID ),
                                                      getKiCadLayer( csCopper.m_LayerID ), copperWidth );

            //cleanup
            for( PCB_SHAPE* shape : outlineShapes )
                delete shape;

            for( const CUTOUT& cutout : csCopper.m_Shape.m_Cutouts )
            {
                std::vector<PCB_SHAPE*> cutoutShapes = getShapesFromVertices( cutout.m_Vertices );

                std::vector<PCB_TRACK*> cutoutTracks = makeTracksFromShapes( cutoutShapes, m_board,
                                                         getKiCadNet( csCopper.m_NetRef.m_NetID ),
                                                         getKiCadLayer( csCopper.m_LayerID ), copperWidth );

                //cleanup
                for( PCB_SHAPE* shape : cutoutShapes )
                    delete shape;
            }
        }
        else
        {
            ZONE* zone = getZoneFromCadstarShape( csCopper.m_Shape, copperWidth, m_board );

            m_board->Add( zone, ADD_MODE::APPEND );

            zone->SetZoneName( csCopper.m_ID );
            zone->SetLayer( getKiCadLayer( csCopper.m_LayerID ) );
            zone->SetHatchStyle( ZONE_BORDER_DISPLAY_STYLE::NO_HATCH );

            if( csCopper.m_Shape.m_Type == SHAPE_TYPE::HATCHED )
            {
                zone->SetFillMode( ZONE_FILL_MODE::HATCH_PATTERN );
                zone->SetHatchGap( getKiCadHatchCodeGap( csCopper.m_Shape.m_HatchCodeID ) );
                zone->SetHatchThickness( getKiCadHatchCodeThickness( csCopper.m_Shape.m_HatchCodeID ) );
                zone->SetHatchOrientation( getHatchCodeAngle( csCopper.m_Shape.m_HatchCodeID ) );
            }
            else
            {
                zone->SetFillMode( ZONE_FILL_MODE::POLYGONS );
            }

            zone->SetIslandRemovalMode( ISLAND_REMOVAL_MODE::NEVER );
            zone->SetPadConnection( ZONE_CONNECTION::FULL );
            zone->SetNet( getKiCadNet( csCopper.m_NetRef.m_NetID ) );
            zone->SetAssignedPriority( m_zonesMap.size() + 1 ); // Highest priority (always fill first)

            SHAPE_POLY_SET fill( *zone->Outline() );
            fill.Fracture();

            zone->SetFilledPolysList( getKiCadLayer( csCopper.m_LayerID ), fill );
        }
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadNets()
{
    for( std::pair<wxString, NET_PCB> netPair : m_Layout.m_Nets )
    {
        NET_PCB  net                      = netPair.second;
        wxString netnameForErrorReporting = net.m_Name;

        std::map<wxString, long> netelementSizes;

        if( netnameForErrorReporting.IsEmpty() )
            netnameForErrorReporting = wxString::Format( wxT( "$%ld" ), net.m_SignalNum );

        for( std::pair<wxString, NET_PCB::VIA> viaPair : net.m_Vias )
        {
            NET_PCB::VIA via = viaPair.second;

            // viasize is used for calculating route offset (as done in CADSTAR post processor)
            int viaSize = loadNetVia( net.m_ID, via );
            netelementSizes.insert( { viaPair.first, viaSize } );
        }

        for( std::pair<wxString, NET_PCB::PIN> pinPair : net.m_Pins )
        {
            NET_PCB::PIN pin = pinPair.second;
            FOOTPRINT*   footprint = getFootprintFromCadstarID( pin.m_ComponentID );

            if( footprint == nullptr )
            {
                reportWarning( wxString::Format( _( "The net '%s' references component ID '%s' which does not exist. "
                                                    "This has been ignored." ),
                                                 netnameForErrorReporting,
                                                 pin.m_ComponentID ) );
            }
            else if( pin.m_PadID <= 0 || static_cast<size_t>( pin.m_PadID ) > footprint->Pads().size() )
            {
                // Pad IDs are one-based, so the valid range is [1, Pads().size()]. Anything
                // else would throw out of getPadReference() and abort the whole import.
                reportWarning( wxString::Format( _( "The net '%s' references non-existent pad index '%ld' in "
                                                    "component '%s'. This has been ignored." ),
                                                 netnameForErrorReporting,
                                                 pin.m_PadID,
                                                 footprint->GetReference() ) );
            }
            else
            {
                // The below works because we have added the pads in the correct order to the
                // footprint and the padId in Cadstar is a sequential, numerical ID
                PAD* pad = getPadReference( footprint, pin.m_PadID );
                pad->SetNet( getKiCadNet( net.m_ID ) );

                // also set the net to any copper pads (i.e. copper elements that we have imported
                // as pads instead:
                wxString symdefid = m_Layout.m_Components.at( pin.m_ComponentID ).m_SymdefID;

                if( m_librarycopperpads.find( symdefid ) != m_librarycopperpads.end() )
                {
                    ASSOCIATED_COPPER_PADS assocPads = m_librarycopperpads.at( symdefid );

                    if( assocPads.find( pin.m_PadID ) != assocPads.end() )
                    {
                        for( long copperPadID : assocPads.at( pin.m_PadID ) )
                        {
                            PAD* copperpad = getPadReference( footprint, copperPadID );
                            copperpad->SetNet( getKiCadNet( net.m_ID ) );
                        }
                    }
                }

                // padsize is used for calculating route offset (as done in CADSTAR post processor)
                int padsize = std::min( pad->GetSize( PADSTACK::TEMP_ALL_LAYERS ).x,
                                        pad->GetSize( PADSTACK::TEMP_ALL_LAYERS ).y );
                netelementSizes.insert( { pinPair.first, padsize } );
            }
        }

        // For junction points we need to find out the biggest size of the other routes connecting
        // at the junction in order to correctly apply the same "route offset" operation that the
        // CADSTAR post processor applies when generating Manufacturing output. The only exception
        // is if there is just a single route at the junction point, we use that route width
        // Optimal width of a route code, falling back to the default netclass track width when the
        // route code is missing or specifies no usable width. Unlike getRouteCode() this tolerates
        // an absent route code silently, as expected for CADSTAR Revision 7 routes that omit
        // ROUTEWIDTH, and never yields a non-positive track width.
        auto getRouteCodeWidth =
                [&]( const wxString& aRouteCodeID ) -> long
                {
                    auto rcIt = m_Assignments.m_Codedefs.m_RouteCodes.find( aRouteCodeID );

                    if( rcIt != m_Assignments.m_Codedefs.m_RouteCodes.end() && rcIt->second.m_OptimalWidth > 0 )
                        return rcIt->second.m_OptimalWidth;

                    long defaultWidth =
                            m_board->GetDesignSettings().m_NetSettings->GetDefaultNetclass()->GetTrackWidth();

                    return defaultWidth / m_KiCadUnitMultiplier;
                };

        // Resolve a vertex width, falling back to the connection's route code when the
        // ROUTEWIDTH node was omitted (CADSTAR Revision 7 format).
        auto getVertexWidth =
                [&]( const NET_PCB::ROUTE_VERTEX& aVertex, const wxString& aRouteCodeID ) -> long
                {
                    if( aVertex.m_RouteWidthIsExplicit )
                        return aVertex.m_RouteWidth;

                    return getRouteCodeWidth( aRouteCodeID );
                };

        auto getJunctionSize =
                [&]( const wxString& aJptNetElemId, const NET_PCB::CONNECTION_PCB& aConnectionToIgnore ) -> int
                {
                    int jptsize = 0;

                    for( NET_PCB::CONNECTION_PCB connection : net.m_Connections )
                    {
                        if( connection.m_Route.m_RouteVertices.size() == 0 )
                            continue;

                        if( connection.m_StartNode == aConnectionToIgnore.m_StartNode
                            && connection.m_EndNode == aConnectionToIgnore.m_EndNode )
                        {
                            continue;
                        }

                        if( connection.m_StartNode == aJptNetElemId )
                        {
                            int s = getKiCadLength( getVertexWidth( connection.m_Route.m_RouteVertices.front(),
                                                                    connection.m_RouteCodeID ), 0.0 );
                            jptsize = std::max( jptsize, s );
                        }
                        else if( connection.m_EndNode == aJptNetElemId )
                        {
                            int s = getKiCadLength( getVertexWidth( connection.m_Route.m_RouteVertices.back(),
                                                                    connection.m_RouteCodeID ), 0.0 );
                            jptsize = std::max( jptsize, s );
                        }
                    }

                    if( jptsize == 0 && !aConnectionToIgnore.m_Route.m_RouteVertices.empty() )
                    {
                        // aConnectionToIgnore is actually the only one that has a route, so lets use that
                        // to determine junction size
                        NET_PCB::ROUTE_VERTEX vertex = aConnectionToIgnore.m_Route.m_RouteVertices.front();

                        if( aConnectionToIgnore.m_EndNode == aJptNetElemId )
                            vertex = aConnectionToIgnore.m_Route.m_RouteVertices.back();

                        jptsize = getKiCadLength( getVertexWidth( vertex, aConnectionToIgnore.m_RouteCodeID ), 0.0 );
                    }

                    if( jptsize == 0 )
                        jptsize = getKiCadLength( UNDEFINED_VALUE, 0.2 );

                    return jptsize;
                };

        for( const NET_PCB::CONNECTION_PCB& connection : net.m_Connections )
        {
            int startSize = std::numeric_limits<int>::max();
            int endSize = std::numeric_limits<int>::max();

            if( netelementSizes.find( connection.m_StartNode ) != netelementSizes.end() )
                startSize = netelementSizes.at( connection.m_StartNode );
            else if( net.m_Junctions.find( connection.m_StartNode ) != net.m_Junctions.end() )
                startSize = getJunctionSize( connection.m_StartNode, connection );

            if( netelementSizes.find( connection.m_EndNode ) != netelementSizes.end() )
                endSize = netelementSizes.at( connection.m_EndNode );
            else if( net.m_Junctions.find( connection.m_EndNode ) != net.m_Junctions.end() )
                endSize = getJunctionSize( connection.m_EndNode, connection );

            startSize /= m_KiCadUnitMultiplier;
            endSize /= m_KiCadUnitMultiplier;

            if( !connection.m_Unrouted )
            {
                loadNetTracks( net.m_ID, connection.m_Route, getRouteCodeWidth( connection.m_RouteCodeID ),
                               startSize, endSize );
            }
        }
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadTextVariables()
{
    auto findAndReplaceTextField =
            [&]( TEXT_FIELD_NAME aField, const wxString& aValue )
            {
                if( m_context.TextFieldToValuesMap.find( aField ) != m_context.TextFieldToValuesMap.end() )
                {
                    if( m_context.TextFieldToValuesMap.at( aField ) != aValue )
                    {
                        m_context.TextFieldToValuesMap.at( aField ) = aValue;
                        m_context.InconsistentTextFields.insert( aField );
                        return false;
                    }
                }
                else
                {
                    m_context.TextFieldToValuesMap.insert( { aField, aValue } );
                }

                return true;
            };

    if( m_project )
    {
        std::map<wxString, wxString>& txtVars = m_project->GetTextVars();

        // Most of the design text fields can be derived from other elements
        if( m_Layout.m_VariantHierarchy.m_Variants.size() > 0 )
        {
            VARIANT loadedVar = m_Layout.m_VariantHierarchy.m_Variants.begin()->second;

            findAndReplaceTextField( TEXT_FIELD_NAME::VARIANT_NAME, loadedVar.m_Name );
            findAndReplaceTextField( TEXT_FIELD_NAME::VARIANT_DESCRIPTION, loadedVar.m_Description );
        }

        findAndReplaceTextField( TEXT_FIELD_NAME::DESIGN_TITLE, m_Header.m_JobTitle );

        for( std::pair<TEXT_FIELD_NAME, wxString> txtvalue : m_context.TextFieldToValuesMap )
        {
            wxString varName  = CADSTAR_TO_KICAD_FIELDS.at( txtvalue.first );
            wxString varValue = txtvalue.second;

            txtVars.insert( { varName, varValue } );
        }

        for( std::pair<wxString, wxString> txtvalue : m_context.FilenamesToTextMap )
        {
            wxString varName  = txtvalue.first;
            wxString varValue = txtvalue.second;

            txtVars.insert( { varName, varValue } );
        }
    }
    else
    {
        reportError( _( "Text Variables could not be set as there is no project loaded." ) );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadComponentAttributes( const COMPONENT& aComponent, FOOTPRINT* aFootprint )
{
    for( std::pair<wxString, ATTRIBUTE_VALUE> attrPair : aComponent.m_AttributeValues )
    {
        ATTRIBUTE_VALUE& attrval = attrPair.second;

        if( attrval.m_HasLocation ) //only import attributes with location. Ignore the rest
            addAttribute( attrval.m_AttributeLocation, attrval.m_AttributeID, aFootprint, attrval.m_Value );
    }

    for( std::pair<wxString, TEXT_LOCATION> textlocPair : aComponent.m_TextLocations )
    {
        TEXT_LOCATION& textloc = textlocPair.second;
        wxString       attrval;

        if( textloc.m_AttributeID == COMPONENT_NAME_ATTRID )
            attrval = wxEmptyString; // Designator is loaded separately
        else if( textloc.m_AttributeID == COMPONENT_NAME_2_ATTRID )
            attrval = wxT( "${REFERENCE}" );
        else if( textloc.m_AttributeID == PART_NAME_ATTRID )
            attrval = getPart( aComponent.m_PartID ).m_Name;
        else
            attrval = getAttributeValue( textloc.m_AttributeID, aComponent.m_AttributeValues );

        addAttribute( textloc, textloc.m_AttributeID, aFootprint, attrval );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::loadNetTracks( const wxString& aCadstarNetID, const NET_PCB::ROUTE& aCadstarRoute,
                                                long aDefaultRouteWidth, long aStartWidth, long aEndWidth )
{
    if( aCadstarRoute.m_RouteVertices.size() == 0 )
        return;

    std::vector<PCB_SHAPE*> shapes;
    std::vector<NET_PCB::ROUTE_VERTEX> routeVertices = aCadstarRoute.m_RouteVertices;

    // Fill in default route width for vertices that don't have explicit widths (CADSTAR Revision 7)
    for( NET_PCB::ROUTE_VERTEX& v : routeVertices )
    {
        if( !v.m_RouteWidthIsExplicit )
            v.m_RouteWidth = aDefaultRouteWidth;
    }

    // Add thin route at front so that route offsetting works as expected
    if( aStartWidth < routeVertices.front().m_RouteWidth )
    {
        NET_PCB::ROUTE_VERTEX newFrontVertex = aCadstarRoute.m_RouteVertices.front();
        newFrontVertex.m_RouteWidth = aStartWidth;
        newFrontVertex.m_Vertex.m_End = aCadstarRoute.m_StartPoint;
        routeVertices.insert( routeVertices.begin(), newFrontVertex );
    }

    // Add thin route at the back if required
    if( aEndWidth < routeVertices.back().m_RouteWidth )
    {
        NET_PCB::ROUTE_VERTEX newBackVertex = aCadstarRoute.m_RouteVertices.back();
        newBackVertex.m_RouteWidth = aEndWidth;
        routeVertices.push_back( newBackVertex );
    }

    POINT prevEnd = aCadstarRoute.m_StartPoint;

    for( const NET_PCB::ROUTE_VERTEX& v : routeVertices )
    {
        PCB_SHAPE* shape = getShapeFromVertex( prevEnd, v.m_Vertex );
        shape->SetLayer( getKiCadLayer( aCadstarRoute.m_LayerID ) );
        shape->SetStroke( STROKE_PARAMS( getKiCadLength( v.m_RouteWidth, 0.2 ), LINE_STYLE::SOLID ) );
        shape->SetLocked( v.m_Fixed );
        shapes.push_back( shape );
        prevEnd = v.m_Vertex.m_End;

        if( !m_doneTearDropWarning && ( v.m_TeardropAtEnd || v.m_TeardropAtStart ) )
        {
            // TODO: load teardrops
            reportError( _( "The CADSTAR design contains teardrops. This importer does not yet support them, "
                            "so the teardrops in the design have been ignored." ) );

            m_doneTearDropWarning = true;
        }
    }

    NETINFO_ITEM*           net = getKiCadNet( aCadstarNetID );
    std::vector<PCB_TRACK*> tracks = makeTracksFromShapes( shapes, m_board, net );

    //cleanup
    for( PCB_SHAPE* shape : shapes )
        delete shape;
}


int CADSTAR_PCB_ARCHIVE_LOADER::loadNetVia( const wxString& aCadstarNetID, const NET_PCB::VIA& aCadstarVia )
{
    PCB_VIA* via = new PCB_VIA( m_board );
    m_board->Add( via, ADD_MODE::APPEND );

    VIACODE   csViaCode   = getViaCode( aCadstarVia.m_ViaCodeID );
    LAYERPAIR csLayerPair = getLayerPair( aCadstarVia.m_LayerPairID );

    via->SetPadstackMode( PADSTACK::MODE::NORMAL );
    via->SetPosition( getKiCadPoint( aCadstarVia.m_Location ) );
    via->SetDrill( getKiCadLength( csViaCode.m_DrillDiameter, 0.3 ) );
    via->SetLocked( aCadstarVia.m_Fixed );

    if( csViaCode.m_Shape.m_ShapeType != PAD_SHAPE_TYPE::CIRCLE )
    {
        reportError( wxString::Format( _( "The CADSTAR via code '%s' has different shape from a circle defined. "
                                          "KiCad only supports circular vias so this via type has been changed to "
                                          "be a via with circular shape of %s diameter." ),
                                       csViaCode.m_Name,
                                       MessageTextFromValue( pcbIUScale, EDA_UNITS::MM,
                                                             getKiCadLength( csViaCode.m_Shape.m_Size, 0.5 ) ), true ) );
    }

    via->SetWidth( PADSTACK::ALL_LAYERS, getKiCadLength( csViaCode.m_Shape.m_Size, 0.5 ) );

    // A via code can reassign copper per layer, which KiCad holds as a full-custom padstack
    for( const auto& [layer, shape] : csViaCode.m_Reassigns )
    {
        PCB_LAYER_ID kiLayer = getKiCadLayer( layer );

        if( !IsCopperLayer( kiLayer ) || shape.m_Size <= 0 )
            continue;

        via->SetPadstackMode( PADSTACK::MODE::CUSTOM );
        via->SetWidth( kiLayer, getKiCadLength( shape.m_Size, 0.5 ) );
    }

    bool start_layer_outside = csLayerPair.m_PhysicalLayerStart == 1
                               || csLayerPair.m_PhysicalLayerStart == m_Assignments.m_Technology.m_MaxPhysicalLayer;
    bool end_layer_outside = csLayerPair.m_PhysicalLayerEnd == 1
                             || csLayerPair.m_PhysicalLayerEnd == m_Assignments.m_Technology.m_MaxPhysicalLayer;

    if( start_layer_outside && end_layer_outside )
        via->SetViaType( VIATYPE::THROUGH );
    else if( ( !start_layer_outside ) && ( !end_layer_outside ) )
        via->SetViaType( VIATYPE::BURIED );
    else
        via->SetViaType( VIATYPE::BLIND );

    via->SetLayerPair( getKiCadCopperLayerID( csLayerPair.m_PhysicalLayerStart ),
                       getKiCadCopperLayerID( csLayerPair.m_PhysicalLayerEnd ) );
    via->SetNet( getKiCadNet( aCadstarNetID ) );

    return via->GetWidth( PADSTACK::ALL_LAYERS );
}


void CADSTAR_PCB_ARCHIVE_LOADER::drawCadstarText( const TEXT& aCadstarText,
                                                  BOARD_ITEM_CONTAINER* aContainer,
                                                  const wxString& aCadstarGroupID,
                                                  const wxString& aCadstarLayerOverride,
                                                  const VECTOR2I& aMoveVector,
                                                  double aRotationAngle, double aScalingFactor,
                                                  const VECTOR2I& aTransformCentre,
                                                  bool aMirrorInvert )
{
    PCB_TEXT* txt = new PCB_TEXT( aContainer );
    aContainer->Add( txt );
    txt->SetText( aCadstarText.m_Text );

    EDA_ANGLE rotationAngle( aRotationAngle, TENTHS_OF_A_DEGREE_T );
    VECTOR2I  rotatedTextPos = getKiCadPoint( aCadstarText.m_Position );
    RotatePoint( rotatedTextPos, aTransformCentre, rotationAngle );
    rotatedTextPos.x = KiROUND( ( rotatedTextPos.x - aTransformCentre.x ) * aScalingFactor );
    rotatedTextPos.y = KiROUND( ( rotatedTextPos.y - aTransformCentre.y ) * aScalingFactor );
    rotatedTextPos += aTransformCentre;
    txt->SetTextPos( rotatedTextPos );
    txt->SetPosition( rotatedTextPos );

    txt->SetTextAngle( getAngle( aCadstarText.m_OrientAngle ) + rotationAngle );

    txt->SetMirrored( aCadstarText.m_Mirror );

    applyTextCode( txt, aCadstarText.m_TextCodeID );

    switch( aCadstarText.m_Alignment )
    {
    case ALIGNMENT::NO_ALIGNMENT: // Default for Single line text is Bottom Left
    case ALIGNMENT::BOTTOMLEFT:
        txt->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
        txt->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        break;

    case ALIGNMENT::BOTTOMCENTER:
        txt->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
        txt->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
        break;

    case ALIGNMENT::BOTTOMRIGHT:
        txt->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
        txt->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
        break;

    case ALIGNMENT::CENTERLEFT:
        txt->SetVertJustify( GR_TEXT_V_ALIGN_CENTER );
        txt->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        break;

    case ALIGNMENT::CENTERCENTER:
        txt->SetVertJustify( GR_TEXT_V_ALIGN_CENTER );
        txt->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
        break;

    case ALIGNMENT::CENTERRIGHT:
        txt->SetVertJustify( GR_TEXT_V_ALIGN_CENTER );
        txt->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
        break;

    case ALIGNMENT::TOPLEFT:
        txt->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
        txt->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        break;

    case ALIGNMENT::TOPCENTER:
        txt->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
        txt->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
        break;

    case ALIGNMENT::TOPRIGHT:
        txt->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
        txt->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
        break;

    default:
        wxFAIL_MSG( wxT( "Unknown Alignment - needs review!" ) );
    }

    if( aMirrorInvert )
        txt->Flip( aTransformCentre, FLIP_DIRECTION::LEFT_RIGHT );

    //scale it after flipping:
    if( aScalingFactor != 1.0 )
    {
        VECTOR2I unscaledTextSize = txt->GetTextSize();
        int      unscaledThickness = txt->GetTextThickness();

        VECTOR2I scaledTextSize;
        scaledTextSize.x = KiROUND( (double) unscaledTextSize.x * aScalingFactor );
        scaledTextSize.y = KiROUND( (double) unscaledTextSize.y * aScalingFactor );

        txt->SetTextSize( scaledTextSize );
        txt->SetTextThickness( KiROUND( (double) unscaledThickness * aScalingFactor ) );
    }

    txt->Move( aMoveVector );

    if( aCadstarText.m_Alignment == ALIGNMENT::NO_ALIGNMENT )
        FixTextPositionNoAlignment( txt );

    wxString layersToDrawOn = aCadstarLayerOverride;

    if( layersToDrawOn.IsEmpty() )
        layersToDrawOn = aCadstarText.m_LayerID;

    if( isLayerSet( layersToDrawOn ) )
    {
        //Make a copy on each layer
        for( PCB_LAYER_ID layer : getKiCadLayerSet( layersToDrawOn ).Seq() )
        {
            txt->SetLayer( layer );
            PCB_TEXT* newtxt = static_cast<PCB_TEXT*>( txt->Duplicate( IGNORE_PARENT_GROUP ) );
            m_board->Add( newtxt, ADD_MODE::APPEND );

            if( !aCadstarGroupID.IsEmpty() )
                addToGroup( aCadstarGroupID, newtxt );
        }

        m_board->Remove( txt );
        delete txt;
    }
    else
    {
        txt->SetLayer( getKiCadLayer( layersToDrawOn ) );

        if( !aCadstarGroupID.IsEmpty() )
            addToGroup( aCadstarGroupID, txt );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::drawCadstarShape( const SHAPE& aCadstarShape, const PCB_LAYER_ID& aKiCadLayer,
                                                   int aLineThickness, LINE_STYLE aLineStyle,
                                                   const wxString& aShapeName, BOARD_ITEM_CONTAINER* aContainer,
                                                   const wxString& aCadstarGroupID, const VECTOR2I& aMoveVector,
                                                   double aRotationAngle, double aScalingFactor,
                                                   const VECTOR2I& aTransformCentre, bool aMirrorInvert )
{
    auto drawAsOutline =
            [&]()
            {
                drawCadstarVerticesAsShapes( aCadstarShape.m_Vertices, aKiCadLayer, aLineThickness, aLineStyle,
                                             aContainer, aCadstarGroupID, aMoveVector, aRotationAngle,
                                             aScalingFactor, aTransformCentre, aMirrorInvert );
                drawCadstarCutoutsAsShapes( aCadstarShape.m_Cutouts, aKiCadLayer, aLineThickness, aContainer,
                                            aCadstarGroupID, aMoveVector, aRotationAngle, aScalingFactor,
                                            aTransformCentre, aMirrorInvert );
            };

    if( aCadstarShape.m_Type == SHAPE_TYPE::OPENSHAPE || aCadstarShape.m_Type == SHAPE_TYPE::OUTLINE )
    {
        drawAsOutline();
        return;
    }

    // Special case solid shapes that are effectively a single line
    if( aCadstarShape.m_Vertices.size() < 3 )
    {
        drawAsOutline();
        return;
    }

    PCB_SHAPE* shape = new PCB_SHAPE( aContainer, SHAPE_T::POLY );

    if( aCadstarShape.m_Type == SHAPE_TYPE::SOLID )
        shape->SetFillMode( FILL_T::FILLED_SHAPE );
    else if( getHatchCodeAngle( aCadstarShape.m_HatchCodeID ) > ANGLE_90 )
        shape->SetFillMode( FILL_T::REVERSE_HATCH );
    else
        shape->SetFillMode( FILL_T::HATCH );

    SHAPE_POLY_SET shapePolys = getPolySetFromCadstarShape( aCadstarShape, -1, aContainer, aMoveVector,
                                                            aRotationAngle, aScalingFactor, aTransformCentre,
                                                            aMirrorInvert );

    shapePolys.Fracture();

    shape->SetPolyShape( shapePolys );
    shape->SetStroke( STROKE_PARAMS( aLineThickness, aLineStyle ) );
    shape->SetLayer( aKiCadLayer );
    aContainer->Add( shape, ADD_MODE::APPEND );

    if( !aCadstarGroupID.IsEmpty() )
        addToGroup( aCadstarGroupID, shape );
}


void CADSTAR_PCB_ARCHIVE_LOADER::drawCadstarCutoutsAsShapes( const std::vector<CUTOUT>& aCutouts,
                                                             const PCB_LAYER_ID& aKiCadLayer,
                                                             int aLineThickness,
                                                             BOARD_ITEM_CONTAINER* aContainer,
                                                             const wxString& aCadstarGroupID,
                                                             const VECTOR2I& aMoveVector,
                                                             double aRotationAngle,
                                                             double aScalingFactor,
                                                             const VECTOR2I& aTransformCentre,
                                                             bool aMirrorInvert )
{
    for( const CUTOUT& cutout : aCutouts )
    {
        drawCadstarVerticesAsShapes( cutout.m_Vertices, aKiCadLayer, aLineThickness, LINE_STYLE::SOLID, aContainer,
                                     aCadstarGroupID, aMoveVector, aRotationAngle, aScalingFactor, aTransformCentre,
                                     aMirrorInvert );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::drawCadstarVerticesAsShapes( const std::vector<VERTEX>& aCadstarVertices,
                                                              const PCB_LAYER_ID& aKiCadLayer,
                                                              int aLineThickness, LINE_STYLE aLineStyle,
                                                              BOARD_ITEM_CONTAINER* aContainer,
                                                              const wxString& aCadstarGroupID,
                                                              const VECTOR2I& aMoveVector, double aRotationAngle,
                                                              double aScalingFactor, const VECTOR2I& aTransformCentre,
                                                              bool aMirrorInvert )
{
    std::vector<PCB_SHAPE*> shapes = getShapesFromVertices( aCadstarVertices, aContainer, aCadstarGroupID,
                                                            aMoveVector, aRotationAngle, aScalingFactor,
                                                            aTransformCentre, aMirrorInvert );

    for( PCB_SHAPE* shape : shapes )
    {
        shape->SetStroke( STROKE_PARAMS( aLineThickness, aLineStyle ) );
        shape->SetLayer( aKiCadLayer );
        shape->SetParent( aContainer );
        aContainer->Add( shape, ADD_MODE::APPEND );
    }
}


std::vector<PCB_SHAPE*>
CADSTAR_PCB_ARCHIVE_LOADER::getShapesFromVertices( const std::vector<VERTEX>& aCadstarVertices,
                                                   BOARD_ITEM_CONTAINER* aContainer,
                                                   const wxString& aCadstarGroupID,
                                                   const VECTOR2I& aMoveVector,
                                                   double aRotationAngle, double aScalingFactor,
                                                   const VECTOR2I& aTransformCentre,
                                                   bool aMirrorInvert )
{
    std::vector<PCB_SHAPE*> shapes;

    if( aCadstarVertices.size() < 2 )
        //need at least two points to draw a segment! (unlikely but possible to have only one)
        return shapes;

    const VERTEX* prev = &aCadstarVertices.at( 0 ); // first one should always be a point vertex
    const VERTEX* cur;

    for( size_t i = 1; i < aCadstarVertices.size(); i++ )
    {
        cur = &aCadstarVertices.at( i );
        shapes.push_back( getShapeFromVertex( prev->m_End, *cur, aContainer, aCadstarGroupID, aMoveVector,
                                              aRotationAngle, aScalingFactor, aTransformCentre, aMirrorInvert ) );
        prev = cur;
    }

    return shapes;
}


PCB_SHAPE* CADSTAR_PCB_ARCHIVE_LOADER::getShapeFromVertex( const POINT& aCadstarStartPoint,
                                                           const VERTEX& aCadstarVertex,
                                                           BOARD_ITEM_CONTAINER* aContainer,
                                                           const wxString& aCadstarGroupID,
                                                           const VECTOR2I& aMoveVector,
                                                           double aRotationAngle,
                                                           double aScalingFactor,
                                                           const VECTOR2I& aTransformCentre,
                                                           bool aMirrorInvert )
{
    PCB_SHAPE* shape = nullptr;
    bool       cw = false;

    VECTOR2I startPoint = getKiCadPoint( aCadstarStartPoint );
    VECTOR2I endPoint = getKiCadPoint( aCadstarVertex.m_End );
    VECTOR2I centerPoint;

    if( aCadstarVertex.m_Type == VERTEX_TYPE::ANTICLOCKWISE_SEMICIRCLE
            || aCadstarVertex.m_Type == VERTEX_TYPE::CLOCKWISE_SEMICIRCLE )
    {
        centerPoint = ( startPoint + endPoint ) / 2;
    }
    else
    {
        centerPoint = getKiCadPoint( aCadstarVertex.m_Center );
    }

    switch( aCadstarVertex.m_Type )
    {

    case VERTEX_TYPE::VT_POINT:
        shape = new PCB_SHAPE( aContainer, SHAPE_T::SEGMENT );

        shape->SetStart( startPoint );
        shape->SetEnd( endPoint );
        break;

    case VERTEX_TYPE::CLOCKWISE_SEMICIRCLE:
    case VERTEX_TYPE::CLOCKWISE_ARC:
        cw = true;
        KI_FALLTHROUGH;

    case VERTEX_TYPE::ANTICLOCKWISE_SEMICIRCLE:
    case VERTEX_TYPE::ANTICLOCKWISE_ARC:
    {
        shape = new PCB_SHAPE( aContainer, SHAPE_T::ARC );

        shape->SetCenter( centerPoint );
        shape->SetStart( startPoint );

        EDA_ANGLE arcStartAngle( startPoint - centerPoint );
        EDA_ANGLE arcEndAngle( endPoint - centerPoint );
        EDA_ANGLE arcAngle = ( arcEndAngle - arcStartAngle ).Normalize();
        //TODO: detect if we are supposed to draw a circle instead (i.e. two SEMICIRCLEs with opposite
        // start/end points and same centre point)

        if( !cw )
            arcAngle.NormalizeNegative(); // anticlockwise arc

        shape->SetArcAngleAndEnd( arcAngle, true );

        break;
    }
    }

    //Apply transforms
    if( aMirrorInvert )
        shape->Flip( aTransformCentre, FLIP_DIRECTION::LEFT_RIGHT );

    if( aScalingFactor != 1.0 )
    {
        shape->Move( -1*aTransformCentre );
        shape->Scale( aScalingFactor );
        shape->Move( aTransformCentre );
    }

    if( aRotationAngle != 0.0 )
        shape->Rotate( aTransformCentre, EDA_ANGLE( aRotationAngle, TENTHS_OF_A_DEGREE_T ) );

    if( aMoveVector != VECTOR2I{ 0, 0 } )
        shape->Move( aMoveVector );

    if( !aCadstarGroupID.IsEmpty() )
        addToGroup( aCadstarGroupID, shape );

    return shape;
}


ZONE* CADSTAR_PCB_ARCHIVE_LOADER::getZoneFromCadstarShape( const SHAPE& aCadstarShape, const int& aLineThickness,
                                                           BOARD_ITEM_CONTAINER* aParentContainer )
{
    ZONE* zone = new ZONE( aParentContainer );

    if( aCadstarShape.m_Type == SHAPE_TYPE::HATCHED )
    {
        zone->SetFillMode( ZONE_FILL_MODE::HATCH_PATTERN );
        zone->SetHatchStyle( ZONE_BORDER_DISPLAY_STYLE::DIAGONAL_FULL );
    }
    else
    {
        zone->SetHatchStyle( ZONE_BORDER_DISPLAY_STYLE::NO_HATCH );
    }

    SHAPE_POLY_SET polygon = getPolySetFromCadstarShape( aCadstarShape, aLineThickness );

    zone->AddPolygon( polygon.COutline( 0 ) );

    for( int i = 0; i < polygon.HoleCount( 0 ); i++ )
        zone->AddPolygon( polygon.CHole( 0, i ) );

    return zone;
}


SHAPE_POLY_SET CADSTAR_PCB_ARCHIVE_LOADER::getPolySetFromCadstarShape( const SHAPE& aCadstarShape,
                                                                       int aLineThickness,
                                                                       BOARD_ITEM_CONTAINER* aContainer,
                                                                       const VECTOR2I& aMoveVector,
                                                                       double aRotationAngle,
                                                                       double aScalingFactor,
                                                                       const VECTOR2I& aTransformCentre,
                                                                       bool aMirrorInvert )
{
    wxString noGroup = wxEmptyString;

    std::vector<PCB_SHAPE*> outlineShapes = getShapesFromVertices( aCadstarShape.m_Vertices, aContainer, noGroup,
                                                                   aMoveVector, aRotationAngle, aScalingFactor,
                                                                   aTransformCentre, aMirrorInvert );

    SHAPE_POLY_SET polySet( getLineChainFromShapes( outlineShapes ) );

    //cleanup
    for( PCB_SHAPE* shape : outlineShapes )
        delete shape;

    for( const CUTOUT& cutout : aCadstarShape.m_Cutouts )
    {
        std::vector<PCB_SHAPE*> cutoutShapes = getShapesFromVertices( cutout.m_Vertices, aContainer, noGroup,
                                                                      aMoveVector, aRotationAngle, aScalingFactor,
                                                                      aTransformCentre, aMirrorInvert );

        polySet.AddHole( getLineChainFromShapes( cutoutShapes ) );

        //cleanup
        for( PCB_SHAPE* shape : cutoutShapes )
            delete shape;
    }

    polySet.ClearArcs();

    if( aLineThickness > 0 )
    {
        polySet.Inflate( aLineThickness / 2, CORNER_STRATEGY::ROUND_ALL_CORNERS,
                         m_board->GetDesignSettings().m_MaxError );
    }

#ifdef DEBUG
    for( int i = 0; i < polySet.OutlineCount(); ++i )
    {
        wxASSERT( polySet.Outline( i ).PointCount() > 2 );

        for( int j = 0; j < polySet.HoleCount( i ); ++j )
            wxASSERT( polySet.Hole( i, j ).PointCount() > 2 );
    }
#endif

    return polySet;
}


SHAPE_LINE_CHAIN CADSTAR_PCB_ARCHIVE_LOADER::getLineChainFromShapes( const std::vector<PCB_SHAPE*>& aShapes )
{
    SHAPE_LINE_CHAIN lineChain;

    for( PCB_SHAPE* shape : aShapes )
    {
        switch( shape->GetShape() )
        {
        case SHAPE_T::ARC:
        {
            SHAPE_ARC arc( shape->GetCenter(), shape->GetStart(), shape->GetArcAngle() );

            if( shape->EndsSwapped() )
                arc.Reverse();

            lineChain.Append( arc );
            break;
        }

        case SHAPE_T::SEGMENT:
            lineChain.Append( shape->GetStartX(), shape->GetStartY() );
            lineChain.Append( shape->GetEndX(), shape->GetEndY() );
            break;

        default:
            wxFAIL_MSG( wxT( "Drawsegment type is unexpected. Ignored." ) );
        }
    }

    // Shouldn't have less than 3 points to make a closed shape!
    wxASSERT( lineChain.PointCount() > 2 );

    // Check if it is closed
    if( lineChain.GetPoint( 0 ) != lineChain.GetPoint( lineChain.PointCount() - 1 ) )
        lineChain.Append( lineChain.GetPoint( 0 ) );

    lineChain.SetClosed( true );

    return lineChain;
}


std::vector<PCB_TRACK*> CADSTAR_PCB_ARCHIVE_LOADER::makeTracksFromShapes( const std::vector<PCB_SHAPE*>& aShapes,
                                                                          BOARD_ITEM_CONTAINER* aParentContainer,
                                                                          NETINFO_ITEM* aNet,
                                                                          PCB_LAYER_ID aLayerOverride,
                                                                          int aWidthOverride )
{
    std::vector<PCB_TRACK*> tracks;
    PCB_TRACK*              prevTrack = nullptr;
    PCB_TRACK*              track = nullptr;

    auto addTrack =
            [&]( PCB_TRACK* aTrack )
            {
                // Ignore zero length tracks in the same way as the CADSTAR postprocessor does
                // when generating gerbers. Note that CADSTAR reports these as "Route offset
                // errors" when running a DRC within CADSTAR, so we shouldn't be getting this in
                // general, however it is used to remove any synthetic points added to
                // aDrawSegments by the caller of this function.
                if( aTrack->GetLength() != 0 )
                {
                    tracks.push_back( aTrack );
                    aParentContainer->Add( aTrack, ADD_MODE::APPEND );
                }
                else
                {
                    delete aTrack;
                }
            };

    for( PCB_SHAPE* shape : aShapes )
    {
        switch( shape->GetShape() )
        {
        case SHAPE_T::ARC:
        {
            SHAPE_ARC arc( shape->GetStart(), shape->GetArcMid(), shape->GetEnd(), 0 );

            if( shape->EndsSwapped() )
                arc.Reverse();

            track = new PCB_ARC( aParentContainer, &arc );
            break;
        }

        case SHAPE_T::SEGMENT:
            track = new PCB_TRACK( aParentContainer );
            track->SetStart( shape->GetStart() );
            track->SetEnd( shape->GetEnd() );
            break;

        default:
            wxFAIL_MSG( wxT( "Drawsegment type is unexpected. Ignored." ) );
            continue;
        }

        if( aWidthOverride == -1 )
            track->SetWidth( shape->GetWidth() );
        else
            track->SetWidth( aWidthOverride );

        if( aLayerOverride == PCB_LAYER_ID::UNDEFINED_LAYER )
            track->SetLayer( shape->GetLayer() );
        else
            track->SetLayer( aLayerOverride );

        if( aNet != nullptr )
            track->SetNet( aNet );
        else
            track->SetNetCode( -1 );

        track->SetLocked( shape->IsLocked() );

        // Apply route offsetting, mimmicking the behaviour of the CADSTAR post processor
        if( prevTrack != nullptr )
        {
            int offsetAmount = ( track->GetWidth() / 2 ) - ( prevTrack->GetWidth() / 2 );

            if( offsetAmount > 0 )
            {
                // modify the start of the current track
                VECTOR2I newStart = track->GetStart();
                applyRouteOffset( &newStart, track->GetEnd(), offsetAmount );
                track->SetStart( newStart );
            }
            else if( offsetAmount < 0 )
            {
                // amend the end of the previous track
                VECTOR2I newEnd = prevTrack->GetEnd();
                applyRouteOffset( &newEnd, prevTrack->GetStart(), -offsetAmount );
                prevTrack->SetEnd( newEnd );
            } // don't do anything if offsetAmount == 0

            // Add a synthetic track of the thinnest width between the tracks
            // to ensure KiCad features works as expected on the imported design
            // (KiCad expects tracks are contiguous segments)
            if( track->GetStart() != prevTrack->GetEnd() )
            {
                int    minWidth = std::min( track->GetWidth(), prevTrack->GetWidth() );
                PCB_TRACK* synthTrack = new PCB_TRACK( aParentContainer );
                synthTrack->SetStart( prevTrack->GetEnd() );
                synthTrack->SetEnd( track->GetStart() );
                synthTrack->SetWidth( minWidth );
                synthTrack->SetLocked( track->IsLocked() );
                synthTrack->SetNet( track->GetNet() );
                synthTrack->SetLayer( track->GetLayer() );
                addTrack( synthTrack );
            }
        }

        if( prevTrack )
            addTrack( prevTrack );

        prevTrack = track;
    }

    if( track )
        addTrack( track );

    return tracks;
}


void CADSTAR_PCB_ARCHIVE_LOADER::addAttribute( const ATTRIBUTE_LOCATION& aCadstarAttrLoc,
                                               const wxString& aCadstarAttributeID,
                                               FOOTPRINT* aFootprint, const wxString& aAttributeValue )
{
    PCB_FIELD* field;

    if( aCadstarAttributeID == COMPONENT_NAME_ATTRID )
    {
        field = &aFootprint->Reference(); //text should be set outside this function
    }
    else if( aCadstarAttributeID == PART_NAME_ATTRID )
    {
        if( aFootprint->Value().GetText().IsEmpty() )
        {
            // Use PART_NAME_ATTRID as the value is value field is blank
            aFootprint->SetValue( aAttributeValue );
            field = &aFootprint->Value();
        }
        else
        {
            field = new PCB_FIELD( aFootprint, FIELD_T::USER, aCadstarAttributeID );
            aFootprint->Add( field );
            field->SetText( aAttributeValue );
        }
        field->SetVisible( false ); //make invisible to avoid clutter.
    }
    else if( aCadstarAttributeID != COMPONENT_NAME_2_ATTRID
             && getAttributeName( aCadstarAttributeID ) == wxT( "Value" ) )
    {
        if( !aFootprint->Value().GetText().IsEmpty() )
        {
            //copy the object
            aFootprint->Add( aFootprint->Value().Duplicate( IGNORE_PARENT_GROUP ) );
        }

        aFootprint->SetValue( aAttributeValue );
        field = &aFootprint->Value();
        field->SetVisible( false ); //make invisible to avoid clutter.
    }
    else
    {
        field = new PCB_FIELD( aFootprint, FIELD_T::USER, aCadstarAttributeID );
        aFootprint->Add( field );
        field->SetText( aAttributeValue );
        field->SetVisible( false ); //make all user attributes invisible to avoid clutter.
    }

    field->SetPosition( getKiCadPoint( aCadstarAttrLoc.m_Position ) );
    field->SetLayer( getKiCadLayer( aCadstarAttrLoc.m_LayerID ) );
    field->SetMirrored( aCadstarAttrLoc.m_Mirror );
    field->SetTextAngle( getAngle( aCadstarAttrLoc.m_OrientAngle ) );

    if( aCadstarAttrLoc.m_Mirror ) // If mirroring, invert angle to match CADSTAR
        field->SetTextAngle( -field->GetTextAngle() );

    applyTextCode( field, aCadstarAttrLoc.m_TextCodeID );

    field->SetKeepUpright( false ); //Keeping it upright seems to result in incorrect orientation

    switch( aCadstarAttrLoc.m_Alignment )
    {
    case ALIGNMENT::NO_ALIGNMENT: // Default for Single line text is Bottom Left
        FixTextPositionNoAlignment( field );
        KI_FALLTHROUGH;
    case ALIGNMENT::BOTTOMLEFT:
        field->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
        field->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        break;

    case ALIGNMENT::BOTTOMCENTER:
        field->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
        field->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
        break;

    case ALIGNMENT::BOTTOMRIGHT:
        field->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
        field->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
        break;

    case ALIGNMENT::CENTERLEFT:
        field->SetVertJustify( GR_TEXT_V_ALIGN_CENTER );
        field->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        break;

    case ALIGNMENT::CENTERCENTER:
        field->SetVertJustify( GR_TEXT_V_ALIGN_CENTER );
        field->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
        break;

    case ALIGNMENT::CENTERRIGHT:
        field->SetVertJustify( GR_TEXT_V_ALIGN_CENTER );
        field->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
        break;

    case ALIGNMENT::TOPLEFT:
        field->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
        field->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        break;

    case ALIGNMENT::TOPCENTER:
        field->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
        field->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
        break;

    case ALIGNMENT::TOPRIGHT:
        field->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
        field->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
        break;

    default:
        wxFAIL_MSG( wxT( "Unknown Alignment - needs review!" ) );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::applyRouteOffset( VECTOR2I*      aPointToOffset,
                                                   const VECTOR2I& aRefPoint,
                                                   const long& aOffsetAmount )
{
    VECTOR2I v( *aPointToOffset - aRefPoint );
    int      newLength = v.EuclideanNorm() - aOffsetAmount;

    if( newLength > 0 )
    {
        VECTOR2I offsetted = v.Resize( newLength ) + VECTOR2I( aRefPoint );
        aPointToOffset->x = offsetted.x;
        aPointToOffset->y = offsetted.y;
    }
    else
    {
        *aPointToOffset = aRefPoint; // zero length track. Needs to be removed to mimmick
                                     // cadstar behaviour
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER:: applyTextCode( EDA_TEXT* aKiCadText, const wxString& aCadstarTextCodeID )
{
    TEXTCODE tc = getTextCode( aCadstarTextCodeID );

    aKiCadText->SetTextThickness( getKiCadLength( tc.m_LineWidth, 0.08 ) );

    if( tc.m_Font.m_Modifier1 == FONT_BOLD )
        aKiCadText->SetBold( true );

    if( tc.m_Font.m_Italic )
        aKiCadText->SetItalic( true );

    VECTOR2I textSize;
    textSize.x = getKiCadLength( tc.m_Width, 0.8 );

    // The width is zero for all non-cadstar fonts. Using a width equal to the height seems
    // to work well for most fonts.
    if( textSize.x == 0 )
        textSize.x = getKiCadLength( tc.m_Height, 0.8 );

    textSize.y = KiROUND( TXT_HEIGHT_RATIO * (double) getKiCadLength( tc.m_Height, 0.8 ) );

    if( textSize.x == 0 || textSize.y == 0 )
    {
        // Make zero sized text not visible

        aKiCadText->SetTextSize( VECTOR2I( EDA_UNIT_UTILS::Mils2IU( pcbIUScale, DEFAULT_SIZE_TEXT ),
                                           EDA_UNIT_UTILS::Mils2IU( pcbIUScale, DEFAULT_SIZE_TEXT ) ) );
    }
    else
    {
        aKiCadText->SetTextSize( textSize );
    }

    KIFONT::FONT* font;

    if( tc.m_Font.m_Name == CADSTAR_FONT_NAME )
    {
        // Kicad currently only supports a single stroke font, so even if we had a facsimile of the CADSTAR stroke
        // font we wouldn't be able to use it.
        // So, substitute the Kicad stroke font.  (We could default to a similarly-named outline font, but the
        // performance penalty on some designs would be large.  Better to let the user do that if they want.)

        fontconfig::FONTCONFIG::GetReporter().Report( wxString::Format( _( "Font '%s' not found; substituting '%s'." ),
                                                                        CADSTAR_FONT_NAME, KICAD_FONT_NAME ) );

        font = KIFONT::FONT::GetFont( KICAD_FONT_NAME );
    }
    else
    {
        font = KIFONT::FONT::GetFont( tc.m_Font.m_Name, tc.m_Font.m_Modifier1 == FONT_BOLD, tc.m_Font.m_Italic );
    }

    if( font )
        aKiCadText->SetFont( font );

    // The line width is the intended rendered stroke; store the base so Bold doesn't double
    // it. Must run after SetFont() so the stroke-vs-outline check below sees the real font.
    aKiCadText->MigrateLegacyBoldStrokeWidth();
}


int CADSTAR_PCB_ARCHIVE_LOADER::getLineThickness( const wxString& aCadstarLineCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_LineCodes.find( aCadstarLineCodeID )
                    != m_Assignments.m_Codedefs.m_LineCodes.end(),
             getKiCadLength( UNDEFINED_VALUE, 0.05 ) );

    return getKiCadLength( m_Assignments.m_Codedefs.m_LineCodes.at( aCadstarLineCodeID ).m_Width, 0.05 );
}


LINE_STYLE CADSTAR_PCB_ARCHIVE_LOADER::getLineStyle( const wxString& aCadstarLineCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_LineCodes.find( aCadstarLineCodeID )
                    != m_Assignments.m_Codedefs.m_LineCodes.end(),
             LINE_STYLE::SOLID );

    switch( m_Assignments.m_Codedefs.m_LineCodes.at( aCadstarLineCodeID ).m_Style )
    {
    case LINESTYLE::DASH:       return LINE_STYLE::DASH;
    case LINESTYLE::DASHDOT:    return LINE_STYLE::DASHDOT;
    case LINESTYLE::DASHDOTDOT: return LINE_STYLE::DASHDOTDOT;
    case LINESTYLE::DOT:        return LINE_STYLE::DOT;
    case LINESTYLE::SOLID:      return LINE_STYLE::SOLID;
    default:                    return LINE_STYLE::DEFAULT;
    }
}


CADSTAR_PCB_ARCHIVE_LOADER::COPPERCODE CADSTAR_PCB_ARCHIVE_LOADER::getCopperCode( const wxString& aCadstaCopperCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_CopperCodes.find( aCadstaCopperCodeID )
                    != m_Assignments.m_Codedefs.m_CopperCodes.end(),
             COPPERCODE() );

    return m_Assignments.m_Codedefs.m_CopperCodes.at( aCadstaCopperCodeID );
}


CADSTAR_PCB_ARCHIVE_LOADER::TEXTCODE CADSTAR_PCB_ARCHIVE_LOADER::getTextCode( const wxString& aCadstarTextCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_TextCodes.find( aCadstarTextCodeID )
                    != m_Assignments.m_Codedefs.m_TextCodes.end(),
             TEXTCODE() );

    return m_Assignments.m_Codedefs.m_TextCodes.at( aCadstarTextCodeID );
}


CADSTAR_PCB_ARCHIVE_LOADER::PADCODE CADSTAR_PCB_ARCHIVE_LOADER::getPadCode( const wxString& aCadstarPadCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_PadCodes.find( aCadstarPadCodeID ) != m_Assignments.m_Codedefs.m_PadCodes.end(),
             PADCODE() );

    return m_Assignments.m_Codedefs.m_PadCodes.at( aCadstarPadCodeID );
}


CADSTAR_PCB_ARCHIVE_LOADER::VIACODE CADSTAR_PCB_ARCHIVE_LOADER::getViaCode( const wxString& aCadstarViaCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_ViaCodes.find( aCadstarViaCodeID ) != m_Assignments.m_Codedefs.m_ViaCodes.end(),
             VIACODE() );

    return m_Assignments.m_Codedefs.m_ViaCodes.at( aCadstarViaCodeID );
}


CADSTAR_PCB_ARCHIVE_LOADER::LAYERPAIR CADSTAR_PCB_ARCHIVE_LOADER::getLayerPair( const wxString& aCadstarLayerPairID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_LayerPairs.find( aCadstarLayerPairID )
                    != m_Assignments.m_Codedefs.m_LayerPairs.end(),
             LAYERPAIR() );

    return m_Assignments.m_Codedefs.m_LayerPairs.at( aCadstarLayerPairID );
}


wxString CADSTAR_PCB_ARCHIVE_LOADER::getAttributeName( const wxString& aCadstarAttributeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_AttributeNames.find( aCadstarAttributeID )
                     != m_Assignments.m_Codedefs.m_AttributeNames.end(),
            wxEmptyString );

    return m_Assignments.m_Codedefs.m_AttributeNames.at( aCadstarAttributeID ).m_Name;
}


wxString CADSTAR_PCB_ARCHIVE_LOADER::getAttributeValue( const wxString& aCadstarAttributeID,
                                                        const std::map<wxString, ATTRIBUTE_VALUE>& aCadstarAttrMap )
{
    wxCHECK( aCadstarAttrMap.find( aCadstarAttributeID ) != aCadstarAttrMap.end(), wxEmptyString );

    return aCadstarAttrMap.at( aCadstarAttributeID ).m_Value;
}


CADSTAR_PCB_ARCHIVE_LOADER::LAYER_TYPE CADSTAR_PCB_ARCHIVE_LOADER::getLayerType( const wxString& aCadstarLayerID )
{
    if( m_Assignments.m_Layerdefs.m_Layers.find( aCadstarLayerID ) != m_Assignments.m_Layerdefs.m_Layers.end() )
        return m_Assignments.m_Layerdefs.m_Layers.at( aCadstarLayerID ).m_Type;

    return LAYER_TYPE::UNDEFINED;
}


CADSTAR_PCB_ARCHIVE_LOADER::PART CADSTAR_PCB_ARCHIVE_LOADER::getPart( const wxString& aCadstarPartID )
{
    wxCHECK( m_Parts.m_PartDefinitions.find( aCadstarPartID ) != m_Parts.m_PartDefinitions.end(), PART() );

    return m_Parts.m_PartDefinitions.at( aCadstarPartID );
}


CADSTAR_PCB_ARCHIVE_LOADER::ROUTECODE CADSTAR_PCB_ARCHIVE_LOADER::getRouteCode( const wxString& aCadstarRouteCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_RouteCodes.find( aCadstarRouteCodeID )
                    != m_Assignments.m_Codedefs.m_RouteCodes.end(),
             ROUTECODE() );

    return m_Assignments.m_Codedefs.m_RouteCodes.at( aCadstarRouteCodeID );
}


CADSTAR_PCB_ARCHIVE_LOADER::HATCHCODE CADSTAR_PCB_ARCHIVE_LOADER::getHatchCode( const wxString& aCadstarHatchcodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_HatchCodes.find( aCadstarHatchcodeID )
                    != m_Assignments.m_Codedefs.m_HatchCodes.end(),
             HATCHCODE() );

    return m_Assignments.m_Codedefs.m_HatchCodes.at( aCadstarHatchcodeID );
}


EDA_ANGLE CADSTAR_PCB_ARCHIVE_LOADER::getHatchCodeAngle( const wxString& aCadstarHatchcodeID )
{
    checkAndLogHatchCode( aCadstarHatchcodeID );
    HATCHCODE hcode = getHatchCode( aCadstarHatchcodeID );

    if( hcode.m_Hatches.size() < 1 )
        return m_board->GetDesignSettings().GetDefaultZoneSettings().m_HatchOrientation;
    else
        return getAngle( hcode.m_Hatches.at( 0 ).m_OrientAngle );
}


int CADSTAR_PCB_ARCHIVE_LOADER::getKiCadHatchCodeThickness( const wxString& aCadstarHatchcodeID )
{
    checkAndLogHatchCode( aCadstarHatchcodeID );
    HATCHCODE hcode = getHatchCode( aCadstarHatchcodeID );

    if( hcode.m_Hatches.size() < 1 || hcode.m_Hatches.at( 0 ).m_LineWidth == UNDEFINED_VALUE )
        return m_board->GetDesignSettings().GetDefaultZoneSettings().m_HatchThickness;
    else
        return getKiCadLength( hcode.m_Hatches.at( 0 ).m_LineWidth, 1.0 );
}


int CADSTAR_PCB_ARCHIVE_LOADER::getKiCadHatchCodeGap( const wxString& aCadstarHatchcodeID )
{
    checkAndLogHatchCode( aCadstarHatchcodeID );
    HATCHCODE hcode = getHatchCode( aCadstarHatchcodeID );

    if( hcode.m_Hatches.size() < 1 || hcode.m_Hatches.at( 0 ).m_Step == UNDEFINED_VALUE )
        return m_board->GetDesignSettings().GetDefaultZoneSettings().m_HatchGap;
    else
        return getKiCadLength( hcode.m_Hatches.at( 0 ).m_Step, 1.5 );
}


PCB_GROUP* CADSTAR_PCB_ARCHIVE_LOADER::getKiCadGroup( const wxString& aCadstarGroupID )
{
    wxCHECK( m_groupMap.find( aCadstarGroupID ) != m_groupMap.end(), nullptr );

    return m_groupMap.at( aCadstarGroupID );
}


void CADSTAR_PCB_ARCHIVE_LOADER::checkAndLogHatchCode( const wxString& aCadstarHatchcodeID )
{
    if( m_hatchcodesTested.find( aCadstarHatchcodeID ) != m_hatchcodesTested.end() )
    {
        return; //already checked
    }

    HATCHCODE           hcode = getHatchCode( aCadstarHatchcodeID );
    std::vector<HATCH>& hatches = hcode.m_Hatches;

    if( hatches.size() != 2 )
    {
        reportWarning( wxString::Format( _( "The CADSTAR Hatching code '%s' has %d hatches defined. KiCad only "
                                            "supports 2 hatches (crosshatching) 90 degrees apart.  The imported "
                                            "hatching will be crosshatched." ),
                                         hcode.m_Name,
                                         (int) hatches.size() ) );
    }
    else
    {
        if( hatches.at( 0 ).m_LineWidth != hatches.at( 1 ).m_LineWidth )
        {
            reportWarning( wxString::Format( _( "The CADSTAR Hatching code '%s' has different line widths for "
                                                "each hatch. KiCad only supports one width for the hatching. The "
                                                "imported hatching will use the width defined in the first hatch "
                                                "definition, i.e. %s." ),
                                             hcode.m_Name,
                                             MessageTextFromValue( pcbIUScale, EDA_UNITS::MM,
                                                                   getKiCadLength( hatches.at( 0 ).m_LineWidth, 1.0 ),
                                                                   true ) ) );
        }

        if( hatches.at( 0 ).m_Step != hatches.at( 1 ).m_Step )
        {
            reportWarning( wxString::Format( _( "The CADSTAR Hatching code '%s' has different step sizes for "
                                                "each hatch. KiCad only supports one step size for the hatching. "
                                                "The imported hatching will use the step size defined in the first "
                                                "hatching definition, i.e. %s." ),
                                             hcode.m_Name,
                                             MessageTextFromValue( pcbIUScale, EDA_UNITS::MM,
                                                                   getKiCadLength( hatches.at( 0 ).m_Step, 1.5 ),
                                                                   true ) ) );
        }

        if( abs( hatches.at( 0 ).m_OrientAngle - hatches.at( 1 ).m_OrientAngle ) != 90000 )
        {
            reportWarning( wxString::Format( _( "The hatches in CADSTAR Hatching code '%s' have an angle "
                                                "difference of %s. KiCad only supports hatching at 90 degree "
                                                "angles.  The imported hatching will have two hatches 90 degrees "
                                                "apart, oriented %s from horizontal." ),
                                             hcode.m_Name,
                                             MessageTextFromValue( getAngle( abs( hatches.at( 0 ).m_OrientAngle
                                                                                  - hatches.at( 1 ).m_OrientAngle ) ),
                                                                   true ),
                                             MessageTextFromValue( getAngle( hatches.at( 0 ).m_OrientAngle ) ),
                                                                   true ) );
        }
    }

    m_hatchcodesTested.insert( aCadstarHatchcodeID );
}


void CADSTAR_PCB_ARCHIVE_LOADER::applyDimensionSettings( const DIMENSION&  aCadstarDim, PCB_DIMENSION_BASE* aKiCadDim )
{
    UNITS dimensionUnits = aCadstarDim.m_LinearUnits;
    LINECODE linecode = m_Assignments.m_Codedefs.m_LineCodes.at( aCadstarDim.m_Line.m_LineCodeID );

    aKiCadDim->SetLayer( getKiCadLayer( aCadstarDim.m_LayerID ) );
    aKiCadDim->SetPrecision( static_cast<DIM_PRECISION>( aCadstarDim.m_Precision ) );
    aKiCadDim->SetStart( getKiCadPoint( aCadstarDim.m_ExtensionLineParams.m_Start ) );
    aKiCadDim->SetEnd( getKiCadPoint( aCadstarDim.m_ExtensionLineParams.m_End ) );
    aKiCadDim->SetExtensionOffset( getKiCadOffset( aCadstarDim.m_ExtensionLineParams.m_Offset ) );
    aKiCadDim->SetLineThickness( getKiCadLength( linecode.m_Width, 0.05 ) );

    applyTextCode( aKiCadDim, aCadstarDim.m_Text.m_TextCodeID );

    // Find prefix and suffix:
    wxString prefix = wxEmptyString;
    wxString suffix = wxEmptyString;
    int      startpos = aCadstarDim.m_Text.m_Text.Find( wxT( "<@DISTANCE" ) );

    if( startpos != wxNOT_FOUND )
    {
        prefix = ParseTextFields( aCadstarDim.m_Text.m_Text.SubString( 0, startpos - 1 ), &m_context );
        wxString remainingStr = aCadstarDim.m_Text.m_Text.Mid( startpos );
        int      endpos = remainingStr.Find( "@>" );
        suffix = ParseTextFields( remainingStr.Mid( endpos + 2 ), &m_context );
    }

    if( suffix.StartsWith( wxT( "mm" ) ) )
    {
        aKiCadDim->SetUnitsFormat( DIM_UNITS_FORMAT::BARE_SUFFIX );
        suffix = suffix.Mid( 2 );
    }
    else
    {
        aKiCadDim->SetUnitsFormat( DIM_UNITS_FORMAT::NO_SUFFIX );
    }

    aKiCadDim->SetPrefix( prefix );
    aKiCadDim->SetSuffix( suffix );

    if( aCadstarDim.m_LinearUnits == UNITS::DESIGN )
    {
        // For now we will hardcode the units as per the original CADSTAR design.
        // TODO: update this when KiCad supports design units
        aKiCadDim->SetPrecision( static_cast<DIM_PRECISION>( m_Assignments.m_Technology.m_UnitDisplPrecision ) );
        dimensionUnits = m_Assignments.m_Technology.m_Units;
    }

    switch( dimensionUnits )
    {
    case UNITS::METER:
    case UNITS::CENTIMETER:
    case UNITS::MICROMETRE:
        reportWarning( wxString::Format( _( "Dimension ID %s uses a type of unit that is not supported in KiCad. "
                                            "Millimeters were applied instead." ),
                                         aCadstarDim.m_ID ) );
        KI_FALLTHROUGH;
    case UNITS::MM:
        aKiCadDim->SetUnitsMode( DIM_UNITS_MODE::MM );
        break;

    case UNITS::INCH:
        aKiCadDim->SetUnitsMode( DIM_UNITS_MODE::INCH );
        break;

    case UNITS::THOU:
        aKiCadDim->SetUnitsMode( DIM_UNITS_MODE::MILS );
        break;

    case UNITS::DESIGN:
        wxFAIL_MSG( wxT( "We should have handled design units before coming here!" ) );
        break;
    }
}


bool CADSTAR_PCB_ARCHIVE_LOADER::calculateZonePriorities( PCB_LAYER_ID& aLayer )
{
    std::map<wxString, std::set<wxString>> winningOverlaps;

    auto inflateValue =
            [&]( ZONE* aZoneA, ZONE* aZoneB )
            {
                int extra = getKiCadLength( m_Assignments.m_Codedefs.m_SpacingCodes.at( wxT( "C_C" ) ).m_Spacing, 0.2 )
                            - m_board->GetDesignSettings().m_MinClearance;

                int retval = std::max( aZoneA->GetLocalClearance().value(), aZoneB->GetLocalClearance().value() );

                retval += extra;

                return retval;
            };

    // Find the error in fill area when guessing that aHigherZone gets filled before aLowerZone
    auto errorArea =
            [&]( ZONE* aLowerZone, ZONE* aHigherZone ) -> double
            {
                SHAPE_POLY_SET intersectShape( *aHigherZone->Outline() );
                intersectShape.Inflate( inflateValue( aLowerZone, aHigherZone ), CORNER_STRATEGY::ROUND_ALL_CORNERS,
                                        aLowerZone->GetMaxError() );

                SHAPE_POLY_SET lowerZoneFill( *aLowerZone->GetFilledPolysList( aLayer ) );
                SHAPE_POLY_SET lowerZoneOutline( *aLowerZone->Outline() );

                lowerZoneOutline.BooleanSubtract( intersectShape );

                lowerZoneFill.BooleanSubtract( lowerZoneOutline );

                double leftOverArea = lowerZoneFill.Area();

                return leftOverArea;
            };

    auto intersectionAreaOfZoneOutlines =
            [&]( ZONE* aZoneA, ZONE* aZoneB ) -> double
            {
                SHAPE_POLY_SET outLineA( *aZoneA->Outline() );
                outLineA.Inflate( inflateValue( aZoneA, aZoneB ), CORNER_STRATEGY::ROUND_ALL_CORNERS,
                                  aZoneA->GetMaxError() );

                SHAPE_POLY_SET outLineB( *aZoneB->Outline() );
                outLineB.Inflate( inflateValue( aZoneA, aZoneB ), CORNER_STRATEGY::ROUND_ALL_CORNERS,
                                  aZoneA->GetMaxError() );

                outLineA.BooleanIntersection( outLineB );

                return outLineA.Area();
            };

    // Lambda to determine if the zone with template ID 'a' is lower priority than 'b'
    auto isLowerPriority =
            [&]( const wxString& a, const wxString& b ) -> bool
            {
                return winningOverlaps[b].count( a ) > 0;
            };

    for( std::map<wxString, ZONE*>::iterator it1 = m_zonesMap.begin(); it1 != m_zonesMap.end(); ++it1 )
    {
        TEMPLATE& thisTemplate = m_Layout.m_Templates.at( it1->first );
        ZONE*     thisZone = it1->second;

        if( !thisZone->GetLayerSet().Contains( aLayer ) )
            continue;

        for( std::map<wxString, ZONE*>::iterator it2 = it1; it2 != m_zonesMap.end(); ++it2 )
        {
            TEMPLATE& otherTemplate = m_Layout.m_Templates.at( it2->first );
            ZONE*     otherZone = it2->second;

            if( thisTemplate.m_ID == otherTemplate.m_ID )
                continue;

            if( !otherZone->GetLayerSet().Contains( aLayer ) )
            {
                checkPoint();
                continue;
            }

            if( intersectionAreaOfZoneOutlines( thisZone, otherZone ) == 0 )
            {
                checkPoint();
                continue; // The zones do not interact in any way
            }

            SHAPE_POLY_SET thisZonePolyFill = *thisZone->GetFilledPolysList( aLayer );
            SHAPE_POLY_SET otherZonePolyFill = *otherZone->GetFilledPolysList( aLayer );

            if( thisZonePolyFill.Area() > 0.0 && otherZonePolyFill.Area() > 0.0 )
            {
                // Test if this zone were lower priority than other zone, what is the error?
                double areaThis = errorArea( thisZone, otherZone );
                // Vice-versa
                double areaOther = errorArea( otherZone, thisZone );

                if( areaThis > areaOther )
                {
                    // thisTemplate is filled before otherTemplate
                    winningOverlaps[thisTemplate.m_ID].insert( otherTemplate.m_ID );
                }
                else
                {
                    // thisTemplate is filled AFTER otherTemplate
                    winningOverlaps[otherTemplate.m_ID].insert( thisTemplate.m_ID );
                }
            }
            else if( thisZonePolyFill.Area() > 0.0 )
            {
                // The other template is not filled, this one wins
                winningOverlaps[thisTemplate.m_ID].insert( otherTemplate.m_ID );
            }
            else if( otherZonePolyFill.Area() > 0.0 )
            {
                // This template is not filled, the other one wins
                winningOverlaps[otherTemplate.m_ID].insert( thisTemplate.m_ID );
            }
            else
            {
                // Neither of the templates is poured - use zone outlines instead (bigger outlines
                // get a lower priority)
                if( intersectionAreaOfZoneOutlines( thisZone, otherZone ) != 0 )
                {
                    if( thisZone->Outline()->Area() > otherZone->Outline()->Area() )
                        winningOverlaps[otherTemplate.m_ID].insert( thisTemplate.m_ID );
                    else
                        winningOverlaps[thisTemplate.m_ID].insert( otherTemplate.m_ID );
                }
            }

            checkPoint();
        }
    }

    // Build a set of unique TEMPLATE_IDs of all the zones that intersect with another one
    std::set<wxString> intersectingIDs;

    for( const auto& idPair : winningOverlaps )
    {
        intersectingIDs.insert( idPair.first );
        intersectingIDs.insert( idPair.second.begin(), idPair.second.end() );
    }

    // Now store them in a vector
    std::vector<wxString> sortedIDs;

    for( const wxString& id : intersectingIDs )
    {
        sortedIDs.push_back( id );
    }

    // sort by priority
    std::sort( sortedIDs.begin(), sortedIDs.end(), isLowerPriority );

    wxString prevID;

    for( const wxString& id : sortedIDs )
    {
        if( prevID.IsEmpty() )
        {
            prevID = id;
            continue;
        }

        wxASSERT( !isLowerPriority( id, prevID ) );

        int newPriority = m_zonesMap.at( prevID )->GetAssignedPriority();

        // Only increase priority of the current zone
        if( isLowerPriority( prevID, id ) )
            newPriority++;

        m_zonesMap.at( id )->SetAssignedPriority( newPriority );
        prevID = id;
    }

    // Verify
    for( const auto& [winningID, losingIDs] : winningOverlaps )
    {
        for( const wxString& losingID : losingIDs )
        {
            if( m_zonesMap.at( losingID )->GetAssignedPriority() > m_zonesMap.at( winningID )->GetAssignedPriority() )
                return false;
        }
    }

    return true;
}


FOOTPRINT* CADSTAR_PCB_ARCHIVE_LOADER::getFootprintFromCadstarID( const wxString& aCadstarComponentID )
{
    if( m_componentMap.find( aCadstarComponentID ) == m_componentMap.end() )
        return nullptr;
    else
        return m_componentMap.at( aCadstarComponentID );
}


VECTOR2I CADSTAR_PCB_ARCHIVE_LOADER::getKiCadPoint( const VECTOR2I& aCadstarPoint )
{
    VECTOR2I retval;

    retval.x = ( aCadstarPoint.x - m_designCenter.x ) * m_KiCadUnitMultiplier;
    retval.y = -( aCadstarPoint.y - m_designCenter.y ) * m_KiCadUnitMultiplier;

    return retval;
}


NETINFO_ITEM* CADSTAR_PCB_ARCHIVE_LOADER::getKiCadNet( const wxString& aCadstarNetID )
{
    if( aCadstarNetID.IsEmpty() )
    {
        return nullptr;
    }
    else if( m_netMap.find( aCadstarNetID ) != m_netMap.end() )
    {
        return m_netMap.at( aCadstarNetID );
    }
    else
    {
        wxCHECK( m_Layout.m_Nets.find( aCadstarNetID ) != m_Layout.m_Nets.end(), nullptr );

        NET_PCB  csNet   = m_Layout.m_Nets.at( aCadstarNetID );
        wxString newName = csNet.m_Name;

        if( csNet.m_Name.IsEmpty() )
        {
            if( csNet.m_Pins.size() > 0 )
            {
                // Create default KiCad net naming:

                NET_PCB::PIN firstPin = ( *csNet.m_Pins.begin() ).second;
                //we should have already loaded the component with loadComponents() :
                FOOTPRINT* m = getFootprintFromCadstarID( firstPin.m_ComponentID );
                newName   = wxT( "Net-(" );
                newName << m->Reference().GetText();
                newName << wxT( "-Pad" ) << wxString::Format( wxT( "%ld" ), firstPin.m_PadID );
                newName << wxT( ")" );
            }
            else
            {
                wxFAIL_MSG( wxT( "A net with no pins associated?" ) );
                newName = wxT( "csNet-" );
                newName << wxString::Format( wxT( "%i" ), csNet.m_SignalNum );
            }
        }

        if( !m_doneNetClassWarning && !csNet.m_NetClassID.IsEmpty() && csNet.m_NetClassID != wxT( "NONE" ) )
        {
            reportInfo( _( "The CADSTAR design contains nets with a 'Net Class' assigned. KiCad "
                           "does not have an equivalent to CADSTAR's Net Class so these elements "
                           "were not imported. Note: KiCad's version of 'Net Class' is closer to "
                           "CADSTAR's 'Net Route Code' (which has been imported for all nets)." ) );
            m_doneNetClassWarning = true;
        }

        if( !m_doneSpacingClassWarning && !csNet.m_SpacingClassID.IsEmpty() && csNet.m_SpacingClassID != wxT( "NONE" ) )
        {
            reportWarning( _( "The CADSTAR design contains nets with a 'Spacing Class' assigned. "
                              "KiCad does not have an equivalent to CADSTAR's Spacing Class so "
                              "these elements were not imported. Please review the design rules as "
                              "copper pours may be affected by this." ) );
            m_doneSpacingClassWarning = true;
        }

        std::shared_ptr<NET_SETTINGS>& netSettings = m_board->GetDesignSettings().m_NetSettings;
        NETINFO_ITEM*                  netInfo = m_board->FindOrAddNet( newName, ++m_numNets, ADD_MODE::APPEND );
        std::shared_ptr<NETCLASS>      netclass;

        std::tuple<wxString, wxString, wxString> key = { csNet.m_RouteCodeID,
                                                         csNet.m_NetClassID,
                                                         csNet.m_SpacingClassID };

        if( m_netClassMap.find( key ) != m_netClassMap.end() )
        {
            netclass = m_netClassMap.at( key );
        }
        else if( auto rcIt = m_Assignments.m_Codedefs.m_RouteCodes.find( csNet.m_RouteCodeID );
                 !csNet.m_RouteCodeID.IsEmpty() && rcIt != m_Assignments.m_Codedefs.m_RouteCodes.end()
                 && rcIt->second.m_OptimalWidth > 0 )
        {
            wxString  netClassName;

            ROUTECODE rc = getRouteCode( csNet.m_RouteCodeID );
            netClassName += wxT( "Route code: " ) + rc.m_Name;

            if( !csNet.m_NetClassID.IsEmpty() )
            {
                CADSTAR_NETCLASS nc = m_Assignments.m_Codedefs.m_NetClasses.at( csNet.m_NetClassID );
                netClassName += wxT( " | Net class: " ) + nc.m_Name;
            }

            if( !csNet.m_SpacingClassID.IsEmpty() )
            {
                SPCCLASSNAME sp = m_Assignments.m_Codedefs.m_SpacingClassNames.at( csNet.m_SpacingClassID );
                netClassName += wxT( " | Spacing class: " ) + sp.m_Name;
            }

            netclass.reset( new NETCLASS( netClassName ) );
            netSettings->SetNetclass( netClassName, netclass );
            netclass->SetTrackWidth( getKiCadLength( rc.m_OptimalWidth, 0.2 ) );
            m_netClassMap.insert( { key, netclass } );
        }
        else
        {
            // No route code specified, route code not found, or it has no usable width; use the
            // default netclass
            netclass = netSettings->GetDefaultNetclass();
        }

        m_board->GetDesignSettings().m_NetSettings->SetNetclassPatternAssignment( newName, netclass->GetName() );

        netInfo->SetNetClass( netclass );
        m_netMap.insert( { aCadstarNetID, netInfo } );
        return netInfo;
    }
}


PCB_LAYER_ID CADSTAR_PCB_ARCHIVE_LOADER::getKiCadCopperLayerID( unsigned int aLayerNum, bool aDetectMaxLayer )
{
    if( aDetectMaxLayer && aLayerNum == (unsigned int) m_numCopperLayers )
        return PCB_LAYER_ID::B_Cu;

    switch( aLayerNum )
    {
    case 1:   return PCB_LAYER_ID::F_Cu;
    case 2:   return PCB_LAYER_ID::In1_Cu;
    case 3:   return PCB_LAYER_ID::In2_Cu;
    case 4:   return PCB_LAYER_ID::In3_Cu;
    case 5:   return PCB_LAYER_ID::In4_Cu;
    case 6:   return PCB_LAYER_ID::In5_Cu;
    case 7:   return PCB_LAYER_ID::In6_Cu;
    case 8:   return PCB_LAYER_ID::In7_Cu;
    case 9:   return PCB_LAYER_ID::In8_Cu;
    case 10:  return PCB_LAYER_ID::In9_Cu;
    case 11:  return PCB_LAYER_ID::In10_Cu;
    case 12:  return PCB_LAYER_ID::In11_Cu;
    case 13:  return PCB_LAYER_ID::In12_Cu;
    case 14:  return PCB_LAYER_ID::In13_Cu;
    case 15:  return PCB_LAYER_ID::In14_Cu;
    case 16:  return PCB_LAYER_ID::In15_Cu;
    case 17:  return PCB_LAYER_ID::In16_Cu;
    case 18:  return PCB_LAYER_ID::In17_Cu;
    case 19:  return PCB_LAYER_ID::In18_Cu;
    case 20:  return PCB_LAYER_ID::In19_Cu;
    case 21:  return PCB_LAYER_ID::In20_Cu;
    case 22:  return PCB_LAYER_ID::In21_Cu;
    case 23:  return PCB_LAYER_ID::In22_Cu;
    case 24:  return PCB_LAYER_ID::In23_Cu;
    case 25:  return PCB_LAYER_ID::In24_Cu;
    case 26:  return PCB_LAYER_ID::In25_Cu;
    case 27:  return PCB_LAYER_ID::In26_Cu;
    case 28:  return PCB_LAYER_ID::In27_Cu;
    case 29:  return PCB_LAYER_ID::In28_Cu;
    case 30:  return PCB_LAYER_ID::In29_Cu;
    case 31:  return PCB_LAYER_ID::In30_Cu;
    case 32:  return PCB_LAYER_ID::B_Cu;
    }

    return PCB_LAYER_ID::UNDEFINED_LAYER;
}


bool CADSTAR_PCB_ARCHIVE_LOADER::isLayerSet( const wxString& aCadstarLayerID )
{
    wxCHECK( m_Assignments.m_Layerdefs.m_Layers.find( aCadstarLayerID ) != m_Assignments.m_Layerdefs.m_Layers.end(),
             false );

    LAYER& layer = m_Assignments.m_Layerdefs.m_Layers.at( aCadstarLayerID );

    switch( layer.m_Type )
    {
    case LAYER_TYPE::ALLDOC:
    case LAYER_TYPE::ALLELEC:
    case LAYER_TYPE::ALLLAYER:
        return true;

    default:
        return false;
    }
}


PCB_LAYER_ID CADSTAR_PCB_ARCHIVE_LOADER::getKiCadLayer( const wxString& aCadstarLayerID )
{
    if( getLayerType( aCadstarLayerID ) == LAYER_TYPE::NOLAYER )
    {
        //The "no layer" is common for CADSTAR documentation symbols
        //map it to undefined layer for later processing
        return PCB_LAYER_ID::UNDEFINED_LAYER;
    }

    wxCHECK( m_layermap.find( aCadstarLayerID ) != m_layermap.end(), PCB_LAYER_ID::UNDEFINED_LAYER );

    return m_layermap.at( aCadstarLayerID );
}


LSET CADSTAR_PCB_ARCHIVE_LOADER::getKiCadLayerSet( const wxString& aCadstarLayerID )
{
    LAYER_TYPE layerType = getLayerType( aCadstarLayerID );

    switch( layerType )
    {
    case LAYER_TYPE::ALLDOC:
        return LSET( { PCB_LAYER_ID::Dwgs_User,
                       PCB_LAYER_ID::Cmts_User,
                       PCB_LAYER_ID::Eco1_User,
                       PCB_LAYER_ID::Eco2_User } )
                | LSET::UserDefinedLayersMask();

    case LAYER_TYPE::ALLELEC:
        return LSET::AllCuMask( m_numCopperLayers );

    case LAYER_TYPE::ALLLAYER:
        return LSET::AllCuMask( m_numCopperLayers )
                | LSET( { PCB_LAYER_ID::Dwgs_User,
                          PCB_LAYER_ID::Cmts_User,
                          PCB_LAYER_ID::Eco1_User,
                          PCB_LAYER_ID::Eco2_User } )
                | LSET::UserDefinedLayersMask()
                | LSET::AllBoardTechMask();

    default:
        return LSET( { getKiCadLayer( aCadstarLayerID ) } );
    }
}


void CADSTAR_PCB_ARCHIVE_LOADER::addToGroup( const wxString& aCadstarGroupID, BOARD_ITEM* aKiCadItem )
{
    wxCHECK( m_groupMap.find( aCadstarGroupID ) != m_groupMap.end(), );

    PCB_GROUP* parentGroup = m_groupMap.at( aCadstarGroupID );
    parentGroup->AddItem( aKiCadItem );
}


wxString CADSTAR_PCB_ARCHIVE_LOADER::createUniqueGroupID( const wxString& aName )
{
    wxString groupName = aName;
    int      num       = 0;

    while( m_groupMap.find( groupName ) != m_groupMap.end() )
        groupName = aName + wxT( "_" ) + wxString::Format( wxT( "%i" ), ++num );

    PCB_GROUP* docSymGroup = new PCB_GROUP( m_board );
    m_board->Add( docSymGroup );
    docSymGroup->SetName( groupName );
    wxString groupID( groupName );
    m_groupMap.insert( { groupID, docSymGroup } );

    return groupID;
}
