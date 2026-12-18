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
 * @file cadstar_sch_archive_loader.cpp
 * @brief Loads a csa file into a KiCad SCHEMATIC object
 */

#include <sch_io/cadstar/cadstar_sch_archive_loader.h>
#include <io/cadstar/cadstar_parts_lib_parser.h>

#include <bus_alias.h>
#include <core/mirror.h>
#include <core/kicad_algo.h>
#include <set>
#include <eda_text.h>
#include <macros.h>
#include <progress_reporter.h>
#include <string_utils.h>
#include <sch_bus_entry.h>
#include <sch_edit_frame.h> //SYMBOL_ORIENTATION_T
#include <sch_io/sch_io_mgr.h>
#include <sch_io/sch_io_wire_detour.h>
#include <sch_junction.h>
#include <sch_line.h>
#include <sch_screen.h>
#include <sch_shape.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_sheet_pin.h>
#include <sch_label.h>
#include <schematic.h>
#include <sim/sim_model.h>
#include <trigo.h>
#include <wildcards_and_files_ext.h>


const wxString PartNameFieldName = "Part Name";
const wxString PartNumberFieldName = "Part Number";
const wxString PartVersionFieldName = "Part Version";
const wxString PartAcceptanceFieldName = "Part Acceptance";


wxString CADSTAR_SCH_ARCHIVE_LOADER::CreateLibName( const wxFileName& aFileName, const SCH_SHEET* aRootSheet )
{
    wxString libName = aFileName.GetName();

    if( libName.IsEmpty() && aRootSheet )
    {
        wxFileName fn( aRootSheet->GetFileName() );
        libName = fn.GetName();
    }

    if( libName.IsEmpty() )
        libName = "noname";

    return libName;
}


std::vector<LIB_SYMBOL*> CADSTAR_SCH_ARCHIVE_LOADER::LoadPartsLib( const wxString& aFilename )
{
    if( m_progressReporter )
        m_progressReporter->SetNumPhases( 3 ); // (0) Read csa, (1) Parse csa, (3) Load lib

    Parse();

    CADSTAR_PARTS_LIB_PARSER p;

    if( !p.CheckFileHeader( aFilename.utf8_string() ) )
        THROW_IO_ERROR( _( "File does not appear to be a CADSTAR parts Library file" ) );

    // TODO: we could add progress reporting for reading .lib
    CADSTAR_PARTS_LIB_MODEL csLib = p.ReadFile( aFilename.utf8_string() );

    if( m_progressReporter )
    {
        m_progressReporter->BeginPhase( 2 );
        long numSteps = csLib.m_PartEntries.size();
        m_progressReporter->SetMaxProgress( numSteps );
    }

    std::vector<LIB_SYMBOL*> retVal;

    for( const CADSTAR_PART_ENTRY& part : csLib.m_PartEntries )
    {
        std::unique_ptr<LIB_SYMBOL> loadedPart = loadLibPart( part );

        checkPoint();

        if( loadedPart )
            retVal.push_back( loadedPart.release() );
    }

    return retVal;
}


std::unique_ptr<LIB_SYMBOL>
CADSTAR_SCH_ARCHIVE_LOADER::loadLibPart( const CADSTAR_PART_ENTRY& aPart )
{
    std::unique_ptr<LIB_SYMBOL> retSym;

    int unit = 0;

    for( const CADSTAR_PART_SYMBOL_ENTRY& sym : aPart.m_Symbols )
    {
        ++unit;
        wxString  alternateName = sym.m_SymbolAlternateName.value_or( "" );
        SYMDEF_ID symbolID = getSymDefFromName( sym.m_SymbolName, alternateName );

        if( !m_Library.m_SymbolDefinitions.count( symbolID ) )
        {
            m_reporter->Report( wxString::Format( _( "Unable to find symbol %s, referenced by part "
                                                     "%s. The part was not loaded." ),
                                                  generateLibName( sym.m_SymbolName, alternateName ),
                                                  aPart.m_Name ),
                                RPT_SEVERITY_ERROR );

            return nullptr;
        }

        // Load the graphical symbol for this gate
        std::unique_ptr<LIB_SYMBOL> kiSymDef( loadSymdef( symbolID )->Duplicate() );

        if( (int)sym.m_Pins.size() != kiSymDef->GetPinCount() )
        {
            m_reporter->Report( wxString::Format( _( "Inconsistent pin numbers in symbol %s "
                                                     "compared to the one defined in part %s. The "
                                                     "part was not loaded." ),
                                                  generateLibName( sym.m_SymbolName, alternateName ),
                                                  aPart.m_Name ),
                                RPT_SEVERITY_ERROR );

            return nullptr;
        }

        wxASSERT( m_symDefTerminalsMap.count( symbolID ) ); //loadSymDef should have populated this


        // Look up every terminal's pins before renumbering, as a new number can match a later terminal
        std::vector<std::pair<TERMINAL_ID, std::vector<SCH_PIN*>>> terminalPins;

        for( auto& [storedPinNum, termID] : m_symDefTerminalsMap[symbolID] )
            terminalPins.emplace_back( termID, kiSymDef->GetPinsByNumber( storedPinNum ) );

        // Update the pin numbers to match those defined in the Cadstar part
        for( auto& [termID, pins] : terminalPins )
        {
            wxCHECK( termID > 0 && sym.m_Pins.size() >= size_t( termID ), nullptr );
            size_t                termIdx = size_t( termID ) - 1;

            // For now leave numerical pin number. Otherwise, when loading the
            // .cpa file we won't be able to link up to the footprint pads, but if
            // we solve this, we could then load alphanumeric pin numbers as below:
            //
            // if( aPart.m_PinNamesMap.count( termID ) )
            //  partPinNum = wxString( aPart.m_PinNamesMap.at( termID ) );
            //
            wxString partPinNum = wxString::Format( "%ld", sym.m_Pins[termIdx].m_Identifier );

            for( SCH_PIN* pin : pins )
            {
                pin->SetNumber( partPinNum );

                if( aPart.m_PinNamesMap.count( termID ) )
                    pin->SetName( HandleTextOverbar( aPart.m_PinNamesMap.at( termID ) ) );
                else if( aPart.m_PinLabelsMap.count( termID ) )
                    pin->SetName( HandleTextOverbar( aPart.m_PinLabelsMap.at( termID ) ) );

                pin->SetType( getKiCadPinType( sym.m_Pins[termIdx].m_Type ) );
            }

            // @todo: Load pin/gate swapping information once kicad supports this
        }

        if( unit == 1 )
        {
            wxCHECK( kiSymDef->GetUnitCount() == 1, nullptr );
            // The first unit can just be moved to the part symbol
            retSym = std::move( kiSymDef );

            retSym->SetUnitCount( aPart.m_Symbols.size(), true );

            retSym->SetName( LIB_ID::FixIllegalLibItemChars( aPart.m_Name ) );
            retSym->GetReferenceField().SetText( aPart.m_ComponentStem );
            retSym->GetValueField().SetText( aPart.m_Value.value_or( "" ) );
            addNewFieldToSymbol( PartNameFieldName, retSym.get() )->SetText( aPart.m_Name );
            retSym->SetDescription( aPart.m_Description.value_or( "" ) );

            auto addFieldIfHasValue =
                    [&]( const wxString& name, const std::optional<std::string>& value )
                    {
                        if( value.has_value() )
                            addNewFieldToSymbol( name, retSym.get() )->SetText( value.value() );
                    };

            addFieldIfHasValue( PartNumberFieldName,        aPart.m_Number );
            addFieldIfHasValue( PartVersionFieldName,       aPart.m_Version );
            addFieldIfHasValue( PartAcceptanceFieldName,    aPart.m_AcceptancePartName );

            setFootprintOnSymbol( retSym.get(), aPart.m_Pcb_component,
                                  aPart.m_Pcb_alternate.value_or( "" ) );

            if( aPart.m_SpiceModel.has_value() )
            {
                wxString modelVal = wxString::Format( "model=\"%s\"", aPart.m_SpiceModel.value() );
                addNewFieldToSymbol( SIM_DEVICE_FIELD, retSym.get() )->SetText( "SPICE" );
                addNewFieldToSymbol( SIM_PARAMS_FIELD, retSym.get() )->SetText( modelVal );
            }

            // Load all part attributes, regardless of original cadstar type, to the symbol

            // @todo some cadstar part attributes have a "read-only" flag. We should load this
            // when KiCad supports read-only fields.

            for( auto& [fieldName, value] : aPart.m_UserAttributes )
                addNewFieldToSymbol( fieldName, retSym.get() )->SetText( value );

            for( auto& [fieldName, attrValue] : aPart.m_SchAttributes )
                addNewFieldToSymbol( fieldName, retSym.get() )->SetText( attrValue.m_Value );

            for( auto& [fieldName, attrValue] : aPart.m_PcbAttributes )
                addNewFieldToSymbol( fieldName, retSym.get() )->SetText( attrValue.m_Value );

            for( auto& [fieldName, attrValue] : aPart.m_SchAndPcbAttributes )
                addNewFieldToSymbol( fieldName, retSym.get() )->SetText( attrValue.m_Value );

            for( auto& [fieldName, attrValue] : aPart.m_PartAttributes )
                addNewFieldToSymbol( fieldName, retSym.get() )->SetText( attrValue.m_Value );

            // Load all hidden pins onto the first unit of the symbol in KiCad
            // We load them in a spiral sequence, starting at the center of the symbol BBOX
            VECTOR2I symCenter = retSym->GetBodyBoundingBox( unit, 0, false, false ).GetCenter();
            symCenter.y = -symCenter.y; // need to invert the y coord for lib symbols.

            VECTOR2I delta( 0, 1 );
            VECTOR2I direction( 0, -1 );
            int spacing = schIUScale.MilsToIU( 50 ); // for now, place on a 50mil grid

            for( auto& [signalName, csPinVector] : aPart.m_HiddenPins )
            {
                for(  const CADSTAR_PART_PIN& csPin : csPinVector )
                {
                    std::unique_ptr<SCH_PIN> pin = std::make_unique<SCH_PIN>( retSym.get() );

                    long pinNum = csPin.m_Identifier;
                    pin->SetNumber( wxString::Format( "%ld", pinNum ) );
                    pin->SetName( signalName );
                    pin->SetType( ELECTRICAL_PINTYPE::PT_POWER_IN );

                    pin->SetVisible( false );

                    // Generate the coordinate for the pin. We don't want overlapping pins
                    // and ideally close to the center of the symbol, so we load pins in a
                    // spiral sequence around the center
                    if( delta.x == delta.y
                        || ( delta.x < 0 && delta.x == -delta.y )
                        || ( delta.x > 0 && delta.x == 1 - delta.y ) )
                    {
                        // change direction
                        direction = { -direction.y, direction.x };
                    }

                    delta += direction;
                    VECTOR2I offset = delta * spacing;
                    pin->SetPosition( symCenter + offset );
                    pin->SetLength( 0 ); //CADSTAR Pins are just a point (have no length)
                    pin->SetShape( GRAPHIC_PINSHAPE::LINE );
                    pin->SetUnit( unit );
                    retSym->AddDrawItem( pin.release() );
                }
            }
        }
        else
        {                 // Source:   Dest:
            copySymbolItems( kiSymDef.get(), retSym.get(), unit, false /* aOverrideFields */ );
        }


        retSym->SetShowPinNames( aPart.m_PinsVisible );
        retSym->SetShowPinNumbers( aPart.m_PinsVisible );
    }


    return retSym;
}


void CADSTAR_SCH_ARCHIVE_LOADER::copySymbolItems( LIB_SYMBOL* aSourceSym, LIB_SYMBOL* aDestSym,
                                                  int aDestUnit, bool aOverrideFields )
{
    // Ensure there are no items on the unit we want to load onto
    for( SCH_ITEM* item : aDestSym->GetUnitDrawItems( aDestUnit, ALL_BODY_STYLES ) )
        aDestSym->RemoveDrawItem( item );

    // Copy all draw items
    for( SCH_ITEM* newItem : aSourceSym->GetUnitDrawItems( 1, ALL_BODY_STYLES ) )
    {
        SCH_ITEM* itemCopy = static_cast<SCH_ITEM*>( newItem->Clone() );
        itemCopy->SetParent( aDestSym );
        itemCopy->SetUnit( aDestUnit );
        aDestSym->AddDrawItem( itemCopy );
    }

    //Copy / override all fields
    if( aOverrideFields )
    {
        std::vector<SCH_FIELD*> fieldsToCopy;
        aSourceSym->GetFields( fieldsToCopy );

        for( SCH_FIELD* templateField : fieldsToCopy )
        {
            SCH_FIELD* appliedField = addNewFieldToSymbol( templateField->GetName(), aDestSym );
            templateField->Copy( appliedField );
        }
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::Load( SCHEMATIC* aSchematic, SCH_SHEET* aRootSheet )
{
    wxCHECK( aSchematic, /* void */ );

    if( m_progressReporter )
        m_progressReporter->SetNumPhases( 3 ); // (0) Read file, (1) Parse file, (2) Load file

    Parse();

    checkDesignLimits(); // Throws if error found

    // Assume the center at 0,0 since we are going to be translating the design afterwards anyway
    m_designCenter = { 0, 0 };

    m_schematic = aSchematic;
    m_rootSheet = aRootSheet;

    if( m_progressReporter )
    {
        m_progressReporter->BeginPhase( 2 );
        long numSteps = 11; // one step for each of below functions + one at the end of import

        // Step 4 is by far the longest - add granularity in reporting
        numSteps += m_Parts.m_PartDefinitions.size();

        m_progressReporter->SetMaxProgress( numSteps );
    }

    loadTextVariables(); // Load text variables right at the start to ensure bounding box
                         // calculations work correctly for text items
    checkPoint(); // Step 1
    loadSheets();
    checkPoint(); // Step 2
    loadHierarchicalSheetPins();
    checkPoint(); // Step 3
    loadPartsLibrary();
    checkPoint(); // Step 4, Subdivided into extra steps
    loadSchematicSymbolInstances();
    checkPoint(); // Step 5
    loadBusses();
    checkPoint(); // Step 6
    loadNets();
    checkPoint(); // Step 7
    loadFigures();
    checkPoint(); // Step 8
    loadTexts();
    checkPoint(); // Step 9
    loadDocumentationSymbols();
    checkPoint(); // Step 10

    if( m_Schematic.m_VariantHierarchy.m_Variants.size() > 0 )
    {
        // TODO: implement variant importing
        m_reporter->Report( wxString::Format( _( "The CADSTAR design contains variants are not currently "
                                                 "supported.  Only the master variant ('%s') was loaded." ),
                                              m_Schematic.m_VariantHierarchy.m_Variants.at( "V0" ).m_Name ),
                            RPT_SEVERITY_WARNING );
    }

    if( m_Schematic.m_Groups.size() > 0 )
    {
        // TODO: implement group importing
        m_reporter->Report( _( "The CADSTAR design contains grouped items which are not currently supported.  "
                               "Any grouped items have been ungrouped." ),
                            RPT_SEVERITY_WARNING );
    }

    if( m_Schematic.m_ReuseBlocks.size() > 0 )
    {
        // TODO: implement design block importing
        m_reporter->Report( _( "The CADSTAR design contains re-use blocks which are not curretly supported.  "
                               "The re-use block information has been discarded during the import." ),
                            RPT_SEVERITY_WARNING );
    }


    // For all sheets, center all elements and re calculate the page size:
    for( std::pair<LAYER_ID, SCH_SHEET*> sheetPair : m_sheetMap )
    {
        SCH_SHEET* sheet = sheetPair.second;

        // Calculate the new sheet size.
        BOX2I sheetBoundingBox;

        for( SCH_ITEM* item : sheet->GetScreen()->Items() )
        {
            BOX2I bbox;

            // Only use the visible fields of the symbols to calculate their bounding box
            // (hidden fields could be very long and artificially enlarge the sheet bounding box)
            if( item->Type() == SCH_SYMBOL_T )
            {
                SCH_SYMBOL* comp = static_cast<SCH_SYMBOL*>( item );
                bbox = comp->GetBodyAndPinsBoundingBox();

                for( const SCH_FIELD& field : comp->GetFields() )
                {
                    if( field.IsVisible() )
                        bbox.Merge( field.GetBoundingBox() );
                }
            }
            else if( item->Type() == SCH_TEXT_T )
            {
                SCH_TEXT* txtItem = static_cast<SCH_TEXT*>( item );
                wxString  txt = txtItem->GetText();

                if( txt.Contains( "${" ) )
                    continue; // We can't calculate bounding box of text items with variables
                else
                    bbox = txtItem->GetBoundingBox();
            }
            else
            {
                bbox = item->GetBoundingBox();
            }

            sheetBoundingBox.Merge( bbox );
        }

        // Find the screen grid of the original CADSTAR design
        int grid = UNDEFINED_VALUE;

        if( m_Assignments.m_Grids.m_ScreenGrid.m_Param1 != UNDEFINED_VALUE )
            grid = m_Assignments.m_Grids.m_ScreenGrid.m_Param1;

        if( m_Assignments.m_Grids.m_ScreenGrid.m_Param2 != UNDEFINED_VALUE )
        {
            if( m_Assignments.m_Grids.m_ScreenGrid.m_Type == GRID_TYPE::FRACTIONALGRID )
                grid = grid / m_Assignments.m_Grids.m_ScreenGrid.m_Param2;
            else if( m_Assignments.m_Grids.m_ScreenGrid.m_Param2 > grid )
                grid = m_Assignments.m_Grids.m_ScreenGrid.m_Param2;
        }

        grid = getKiCadLength( grid, 50.0 );

        auto roundToNearestGrid =
                [&]( int aNumber ) -> int
                {
                    int error = aNumber % grid;
                    int absError = sign( error ) * error;

                    if( absError > ( grid / 2 ) )
                        return aNumber + ( sign( error ) * grid ) - error;
                    else
                        return aNumber - error;
                };

        // When exporting to pdf, CADSTAR applies a margin of 3percent of the longest dimension (height
        // or width) to all 4 sides (top, bottom, left right). For the import, we are also rounding
        // the margin to the nearest grid, ensuring all items remain on the grid.
        VECTOR2I targetSheetSize = sheetBoundingBox.GetSize();
        int      longestSide = std::max( targetSheetSize.x, targetSheetSize.y );
        int      margin = ( (double) longestSide * 0.03 );
        margin = roundToNearestGrid( margin );
        targetSheetSize += margin * 2;

        // Update page size always
        PAGE_INFO pageInfo = sheet->GetScreen()->GetPageSettings();
        pageInfo.SetWidthMils( schIUScale.IUToMils( targetSheetSize.x ) );
        pageInfo.SetHeightMils( schIUScale.IUToMils( targetSheetSize.y ) );

        // Set the new sheet size.
        sheet->GetScreen()->SetPageSettings( pageInfo );

        VECTOR2I pageSizeIU = sheet->GetScreen()->GetPageSettings().GetSizeIU( schIUScale.IU_PER_MILS );
        VECTOR2I sheetcentre( pageSizeIU.x / 2, pageSizeIU.y / 2 );
        VECTOR2I itemsCentre = sheetBoundingBox.Centre();

        // round the translation to nearest point on the grid
        VECTOR2I translation = sheetcentre - itemsCentre;
        translation.x = roundToNearestGrid( translation.x );
        translation.y = roundToNearestGrid( translation.y );

        // Translate the items.
        std::vector<SCH_ITEM*> allItems;

        std::copy( sheet->GetScreen()->Items().begin(), sheet->GetScreen()->Items().end(),
                   std::back_inserter( allItems ) );

        for( SCH_ITEM* item : allItems )
        {
            item->Move( translation );
            item->ClearFlags();
            sheet->GetScreen()->Update( item );
        }
    }

    checkPoint();

    m_reporter->Report( _( "CADSTAR fonts are different to the ones in KiCad. This will likely "
                           "result in alignment issues. Please review the imported text elements "
                           "carefully and correct manually if required." ),
                        RPT_SEVERITY_WARNING );

    m_reporter->Report( _( "The CADSTAR design has been imported successfully.\n"
                           "Please review the import errors and warnings (if any)." ) );
}


void CADSTAR_SCH_ARCHIVE_LOADER::checkDesignLimits()
{
    LONGPOINT designLimit = m_Assignments.m_Settings.m_DesignLimit;

    //Note: can't use getKiCadPoint() due VECTOR2I being int - need long long to make the check
    long long designSizeXkicad = (long long) designLimit.x / m_KiCadUnitDivider;
    long long designSizeYkicad = (long long) designLimit.y / m_KiCadUnitDivider;

    // Max size limited by the positive dimension of VECTOR2I (which is an int)
    constexpr long long maxDesignSizekicad = std::numeric_limits<int>::max();

    if( designSizeXkicad > maxDesignSizekicad || designSizeYkicad > maxDesignSizekicad )
    {
        THROW_IO_ERRORF( _( "The design is too large and cannot be imported into KiCad. \n"
                            "Please reduce the maximum design size in CADSTAR by navigating to: \n"
                            "Design Tab -> Properties -> Design Options -> Maximum Design Size. \n"
                            "Current Design size: %.2f, %.2f millimeters. \n" //format:allow
                            "Maximum permitted design size: %.2f, %.2f millimeters.\n" ), //format:allow
                            (double) designSizeXkicad / SCH_IU_PER_MM,
                            (double) designSizeYkicad / SCH_IU_PER_MM,
                            (double) maxDesignSizekicad / SCH_IU_PER_MM,
                            (double) maxDesignSizekicad / SCH_IU_PER_MM );
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadSheets()
{
    const std::vector<LAYER_ID>& orphanSheets = findOrphanSheets();
    SCH_SHEET_PATH               rootPath;
    rootPath.push_back( m_rootSheet );
    rootPath.SetPageNumber( wxT( "1" ) );

    if( orphanSheets.size() > 1 )
    {
        int x = 1;
        int y = 1;

        for( LAYER_ID sheetID : orphanSheets )
        {
            VECTOR2I pos( x * schIUScale.MilsToIU( 1000 ), y * schIUScale.MilsToIU( 1000 ) );
            VECTOR2I siz( schIUScale.MilsToIU( 1000 ), schIUScale.MilsToIU( 1000 ) );

            loadSheetAndChildSheets( sheetID, pos, siz, rootPath );

            x += 2;

            if( x > 10 ) // start next row
            {
                x = 1;
                y += 2;
            }
        }
    }
    else if( orphanSheets.size() > 0 )
    {
        LAYER_ID rootSheetID = orphanSheets.at( 0 );

        wxFileName loadedFilePath = wxFileName( m_Filename );

        std::string filename = wxString::Format( "%s_%02d", loadedFilePath.GetName(),
                                                 getSheetNumber( rootSheetID ) )
                                       .ToStdString();
        ReplaceIllegalFileNameChars( filename );
        filename += wxT( "." ) + wxString( FILEEXT::KiCadSchematicFileExtension );

        wxFileName fn( m_schematic->Project().GetProjectPath() + filename );
        m_rootSheet->GetScreen()->SetFileName( fn.GetFullPath() );

        m_sheetMap.insert( { rootSheetID, m_rootSheet } );
        loadChildSheets( rootSheetID, rootPath );
    }
    else if( m_Header.m_Format.m_Type == "SYMBOL" )
    {
        THROW_IO_ERROR( _( "The selected file is a CADSTAR symbol library. It does not contain a "
                           "schematic design so cannot be imported/opened in this way." ) );
    }
    else
    {
        THROW_IO_ERROR( _( "The CADSTAR schematic might be corrupt: there is no root sheet." ) );
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadHierarchicalSheetPins()
{
    for( std::pair<BLOCK_ID, BLOCK> blockPair : m_Schematic.m_Blocks )
    {
        BLOCK&   block   = blockPair.second;
        LAYER_ID sheetID = "";

        if( block.m_Type == BLOCK::TYPE::PARENT )
            sheetID = block.m_LayerID;
        else if( block.m_Type == BLOCK::TYPE::CHILD )
            sheetID = block.m_AssocLayerID;
        else
            continue;

        if( m_sheetMap.find( sheetID ) != m_sheetMap.end() )
        {
            SCH_SHEET* sheet = m_sheetMap.at( sheetID );

            for( std::pair<TERMINAL_ID, TERMINAL> termPair : block.m_Terminals )
            {
                TERMINAL term = termPair.second;
                wxString name = "YOU SHOULDN'T SEE THIS TEXT. THIS IS A BUG.";

                SCH_HIERLABEL* sheetPin = nullptr;

                if( block.m_Type == BLOCK::TYPE::PARENT )
                    sheetPin = new SCH_HIERLABEL();
                else if( block.m_Type == BLOCK::TYPE::CHILD )
                    sheetPin = new SCH_SHEET_PIN( sheet );

                sheetPin->SetText( name );
                sheetPin->SetShape( LABEL_FLAG_SHAPE::L_UNSPECIFIED );
                sheetPin->SetSpinStyle( getSpinStyle( term.m_OrientAngle, false ) );
                sheetPin->SetPosition( getKiCadPoint( term.m_Position ) );

                if( sheetPin->Type() == SCH_SHEET_PIN_T )
                    sheet->AddPin( (SCH_SHEET_PIN*) sheetPin );
                else
                    sheet->GetScreen()->Append( sheetPin );

                BLOCK_PIN_ID blockPinID = std::make_pair( block.m_ID, term.m_ID );
                m_sheetPinMap.insert( { blockPinID, sheetPin } );
            }
        }
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadPartsLibrary()
{
    for( std::pair<PART_ID, PART> partPair : m_Parts.m_PartDefinitions )
    {
        PART_ID partID = partPair.first;
        PART    part = partPair.second;

        wxString                    escapedPartName = EscapeString( part.m_Name, CTX_LIBID );
        std::unique_ptr<LIB_SYMBOL> kiSym = std::make_unique<LIB_SYMBOL>( escapedPartName );

        kiSym->SetUnitCount( part.m_Definition.m_GateSymbols.size(), true );
        bool ok = true;

        for( std::pair<GATE_ID, PART::DEFINITION::GATE> gatePair : part.m_Definition.m_GateSymbols )
        {
            GATE_ID                gateID   = gatePair.first;
            PART::DEFINITION::GATE gate     = gatePair.second;
            SYMDEF_ID              symbolID;

            if( gate.m_Name.IsEmpty() && gate.m_PinCount <= 0 )
            {
                // CADSTAR allows empty gates, so we will too
            }
            else
            {
                symbolID = getSymDefFromName( gate.m_Name, gate.m_Alternate );

                if( symbolID.IsEmpty() )
                {
                    m_reporter->Report( wxString::Format( _( "Part definition '%s' references symbol "
                                                             "'%s' (alternate '%s') which could not be "
                                                             "found in the symbol library. The part has "
                                                             "not been loaded into the KiCad library." ),
                                                          part.m_Name,
                                                          gate.m_Name,
                                                          gate.m_Alternate ),
                                        RPT_SEVERITY_WARNING);

                    ok = false;
                    break;
                }
            }

            m_partSymbolsMap.insert( { { partID, gateID }, symbolID } );
            loadSymbolGateAndPartFields( symbolID, part, gateID, kiSym.get() );
        }

        bool saveInLibrary = ok && part.m_Definition.m_GateSymbols.size() != 0;

        if( !saveInLibrary )
        {
            if( part.m_Definition.m_GateSymbols.size() == 0 )
            {
                m_reporter->Report( wxString::Format( _( "Part definition '%s' has an incomplete "
                                                         "definition (no symbol definitions are "
                                                         "associated with it). The part has not "
                                                         "been loaded into the KiCad library." ),
                                                      part.m_Name ),
                                    RPT_SEVERITY_WARNING );
            }

            // Don't save in the library, but still keep it cached as some of the units might have
            // been loaded correctly (saving us time later on), plus the part definition contains
            // the part name, which is important to load
        }

        // The loader owns the symbol for the rest of the load; the maps below only hold aliases
        LIB_SYMBOL* symbol = kiSym.get();
        m_ownedSymbols.push_back( std::move( kiSym ) );

        bool inserted = m_partMap.insert( { partID, symbol } ).second;
        wxCHECK2( inserted, continue );

        if( saveInLibrary )
            m_loadedSymbols.push_back( symbol );

        checkPoint();
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadSchematicSymbolInstances()
{
    for( std::pair<SYMBOL_ID, SYMBOL> symPair : m_Schematic.m_Symbols )
    {
        SYMBOL sym = symPair.second;

        if( !sym.m_VariantID.empty() && sym.m_VariantParentSymbolID != sym.m_ID )
            continue; // Only load master Variant

        if( sym.m_IsComponent )
        {
            if( m_partMap.find( sym.m_PartRef.m_RefID ) == m_partMap.end() )
            {
                m_reporter->Report( wxString::Format( _( "Symbol '%s' references part '%s' which could not be "
                                                         "found in the library. The symbol was not loaded." ),
                                                      sym.m_ComponentRef.m_Designator,
                                                      sym.m_PartRef.m_RefID ),
                                    RPT_SEVERITY_ERROR );

                continue;
            }

            if( sym.m_GateID.IsEmpty() )
                sym.m_GateID = wxT( "A" ); // Assume Gate "A" if unspecified

            PART_GATE_ID partSymbolID = { sym.m_PartRef.m_RefID, sym.m_GateID };
            LIB_SYMBOL*                 kiSym = m_partMap.at( sym.m_PartRef.m_RefID );
            std::unique_ptr<LIB_SYMBOL> kiSymCopy;

            // The symbol definition in the part either does not exist for this gate number
            // or is different to the symbol instance. We need to reload the gate for this
            // symbol
            if( m_partSymbolsMap.find( partSymbolID ) == m_partSymbolsMap.end()
                || m_partSymbolsMap.at( partSymbolID ) != sym.m_SymdefID )
            {
                kiSymCopy = std::make_unique<LIB_SYMBOL>( *kiSym );
                kiSym = kiSymCopy.get();
                const PART& part = m_Parts.m_PartDefinitions.at( sym.m_PartRef.m_RefID );
                loadSymbolGateAndPartFields( sym.m_SymdefID, part, sym.m_GateID, kiSym );
            }

            std::unique_ptr<LIB_SYMBOL> scaledPart( getScaledLibPart( kiSym, sym.m_ScaleRatioNumerator,
                                                                      sym.m_ScaleRatioDenominator ) );

            EDA_ANGLE   symOrient = ANGLE_0;
            SCH_SYMBOL* symbol = loadSchematicSymbol( sym, *scaledPart, symOrient );

            if( !symbol )
                continue;

            SCH_FIELD* refField = symbol->GetField( FIELD_T::REFERENCE );

            sym.m_ComponentRef.m_Designator.Replace( wxT( "\n" ), wxT( "\\n" ) );
            sym.m_ComponentRef.m_Designator.Replace( wxT( "\r" ), wxT( "\\r" ) );
            sym.m_ComponentRef.m_Designator.Replace( wxT( "\t" ), wxT( "\\t" ) );
            sym.m_ComponentRef.m_Designator.Replace( wxT( " " ), wxT( "_" ) );

            refField->SetText( sym.m_ComponentRef.m_Designator );
            loadSymbolFieldAttribute( sym.m_ComponentRef.m_AttrLoc, symOrient, sym.m_Mirror, refField );

            if( sym.m_HasPartRef )
            {
                SCH_FIELD* partField = symbol->GetField( PartNameFieldName );

                if( !partField )
                    partField = symbol->AddField( SCH_FIELD( symbol, FIELD_T::USER, PartNameFieldName ) );

                wxASSERT( partField->GetName() == PartNameFieldName );

                wxString partname = getPart( sym.m_PartRef.m_RefID ).m_Name;
                partname.Replace( wxT( "\n" ), wxT( "\\n" ) );
                partname.Replace( wxT( "\r" ), wxT( "\\r" ) );
                partname.Replace( wxT( "\t" ), wxT( "\\t" ) );
                partField->SetText( partname );

                loadSymbolFieldAttribute( sym.m_PartRef.m_AttrLoc, symOrient, sym.m_Mirror, partField );

                partField->SetVisible( m_SymbolPartNameColor.m_IsVisible );
            }

            for( auto& attr : sym.m_AttributeValues )
            {
                ATTRIBUTE_VALUE attrVal = attr.second;

                if( attrVal.m_HasLocation )
                {
                    wxString attrName = getAttributeName( attrVal.m_AttributeID );
                    SCH_FIELD* attrField = symbol->GetField( attrName );

                    if( !attrField )
                        attrField = symbol->AddField( SCH_FIELD( symbol, FIELD_T::USER, attrName ) );

                    wxASSERT( attrField->GetName() == attrName );

                    attrVal.m_Value.Replace( wxT( "\n" ), wxT( "\\n" ) );
                    attrVal.m_Value.Replace( wxT( "\r" ), wxT( "\\r" ) );
                    attrVal.m_Value.Replace( wxT( "\t" ), wxT( "\\t" ) );
                    attrField->SetText( attrVal.m_Value );

                    loadSymbolFieldAttribute( attrVal.m_AttributeLocation, symOrient, sym.m_Mirror, attrField );
                    attrField->SetVisible( isAttributeVisible( attrVal.m_AttributeID ) );
                }
            }
        }
        else if( sym.m_IsSymbolVariant )
        {
            if( m_Library.m_SymbolDefinitions.find( sym.m_SymdefID ) == m_Library.m_SymbolDefinitions.end() )
            {
                THROW_IO_ERRORF( _( "Symbol ID '%s' references library symbol '%s' which could not be found "
                                    "in the library. Did you export all items of the design?" ),
                                 sym.m_ID,
                                 sym.m_PartRef.m_RefID );
            }

            SYMDEF_SCM libSymDef = m_Library.m_SymbolDefinitions.at( sym.m_SymdefID );

            if( libSymDef.m_Terminals.size() != 1 )
            {
                THROW_IO_ERRORF( _( "Symbol ID '%s' is a signal reference or global signal but it has too "
                                    "many pins. The expected number of pins is 1 but %d were found." ),
                                 sym.m_ID,
                                 libSymDef.m_Terminals.size() );
            }

            if( sym.m_SymbolVariant.m_Type == SYMBOLVARIANT::TYPE::GLOBALSIGNAL )
            {
                SYMDEF_ID symID  = sym.m_SymdefID;
                LIB_SYMBOL* kiPart = nullptr;

                // In CADSTAR "GlobalSignal" is a special type of symbol which defines
                // a Power Symbol. The "Alternate" name defines the default net name of
                // the power symbol but this can be overridden in the design itself.
                wxString libraryNetName = m_Library.m_SymbolDefinitions.at( symID ).m_Alternate;

                // Name of the net that the symbol instance in CADSTAR refers to:
                wxString symbolInstanceNetName = sym.m_SymbolVariant.m_Reference;
                symbolInstanceNetName = EscapeString( symbolInstanceNetName, CTX_LIBID );

                // Name of the symbol we will use for saving the part in KiCad
                // Note: In CADSTAR all power symbols will start have the reference name be
                // "GLOBALSIGNAL" followed by the default net name, so it makes sense to save
                // the symbol in KiCad as the default net name as well.
                wxString libPartName = libraryNetName;

                // In CADSTAR power symbol instances can refer to a different net to that defined
                // in the library. This causes problems in KiCad v6 as it breaks connectivity when
                // the user decides to update all symbols from library. We handle this by creating
                // individual versions of the power symbol for each net name.
                if( libPartName != symbolInstanceNetName )
                    libPartName += wxT( " (" ) + symbolInstanceNetName + wxT( ")" );

                libPartName = LIB_ID::FixIllegalLibItemChars( libPartName ).wx_str();

                if( m_powerSymLibMap.find( libPartName ) == m_powerSymLibMap.end() )
                {
                    const LIB_SYMBOL* templatePart = loadSymdef( symID );
                    wxCHECK( templatePart, /*void*/ );

                    auto ownedPart = std::make_unique<LIB_SYMBOL>( *templatePart );
                    kiPart = ownedPart.get();
                    m_ownedSymbols.push_back( std::move( ownedPart ) );

                    kiPart->SetGlobalPower();
                    kiPart->SetName( libPartName );
                    kiPart->GetValueField().SetText( symbolInstanceNetName );
                    kiPart->SetShowPinNames( false );
                    kiPart->SetShowPinNumbers( false );

                    std::vector<SCH_PIN*> pins = kiPart->GetGraphicalPins( 0, 0 );
                    wxCHECK( pins.size() == 1, /*void*/ );

                    pins.at( 0 )->SetType( ELECTRICAL_PINTYPE::PT_POWER_IN );
                    pins.at( 0 )->SetName( symbolInstanceNetName );

                    if( libSymDef.m_TextLocations.find( SIGNALNAME_ORIGIN_ATTRID )
                        != libSymDef.m_TextLocations.end() )
                    {
                        TEXT_LOCATION& txtLoc =
                                libSymDef.m_TextLocations.at( SIGNALNAME_ORIGIN_ATTRID );

                        VECTOR2I valPos = getKiCadLibraryPoint( txtLoc.m_Position, libSymDef.m_Origin );

                        kiPart->GetValueField().SetPosition( valPos );
                        kiPart->GetValueField().SetVisible( true );
                    }
                    else
                    {
                        kiPart->GetValueField().SetVisible( false );
                    }

                    kiPart->GetReferenceField().SetText( "#PWR" );
                    kiPart->GetReferenceField().SetVisible( false );
                    m_loadedSymbols.push_back( kiPart );
                    m_powerSymLibMap.insert( { libPartName, kiPart } );
                }
                else
                {
                    kiPart = m_powerSymLibMap.at( libPartName );
                    wxASSERT( kiPart->GetValueField().GetText() == symbolInstanceNetName );
                }

                std::unique_ptr<LIB_SYMBOL> scaledPart( getScaledLibPart( kiPart, sym.m_ScaleRatioNumerator,
                                                                          sym.m_ScaleRatioDenominator ) );

                EDA_ANGLE returnedOrient = ANGLE_0;

                if( SCH_SYMBOL* symbol = loadSchematicSymbol( sym, *scaledPart, returnedOrient ) )
                    m_powerSymMap.insert( { sym.m_ID, symbol } );
            }
            else if( sym.m_SymbolVariant.m_Type == SYMBOLVARIANT::TYPE::SIGNALREF )
            {
                // There should only be one pin and we'll use that to set the position
                TERMINAL& symbolTerminal = libSymDef.m_Terminals.begin()->second;
                VECTOR2I  terminalPosOffset = symbolTerminal.m_Position - libSymDef.m_Origin;
                EDA_ANGLE rotate = getAngle( sym.m_OrientAngle );

                if( sym.m_Mirror )
                    rotate += ANGLE_180;

                RotatePoint( terminalPosOffset, -rotate );

                SCH_GLOBALLABEL* netLabel = new SCH_GLOBALLABEL;
                netLabel->SetPosition( getKiCadPoint( VECTOR2I( sym.m_Origin.x, sym.m_Origin.y ) + terminalPosOffset ) );
                netLabel->SetText( "***UNKNOWN NET****" ); // This should be later updated when we load the netlist
                netLabel->SetTextSize( VECTOR2I( schIUScale.MilsToIU( 50 ), schIUScale.MilsToIU( 50 ) ) );

                SYMDEF_SCM symbolDef = m_Library.m_SymbolDefinitions.at( sym.m_SymdefID );

                if( symbolDef.m_TextLocations.count( LINK_ORIGIN_ATTRID ) )
                {
                    TEXT_LOCATION linkOrigin = symbolDef.m_TextLocations.at( LINK_ORIGIN_ATTRID );
                    applyTextSettings( netLabel, linkOrigin.m_TextCodeID, linkOrigin.m_Alignment,
                                       linkOrigin.m_Justification );
                }

                netLabel->SetSpinStyle( getSpinStyle( sym.m_OrientAngle, sym.m_Mirror ) );

                if( libSymDef.m_Alternate.Lower().Contains( "in" ) )
                    netLabel->SetShape( LABEL_FLAG_SHAPE::L_INPUT );
                else if( libSymDef.m_Alternate.Lower().Contains( "bi" ) )
                    netLabel->SetShape( LABEL_FLAG_SHAPE::L_BIDI );
                else if( libSymDef.m_Alternate.Lower().Contains( "out" ) )
                    netLabel->SetShape( LABEL_FLAG_SHAPE::L_OUTPUT );
                else
                    netLabel->SetShape( LABEL_FLAG_SHAPE::L_UNSPECIFIED );

                SCH_SCREEN* screen = m_sheetMap.at( sym.m_LayerID )->GetScreen();

                // autoplace intersheet refs
                netLabel->AutoplaceFields( screen, AUTOPLACE_AUTO );

                screen->Append( netLabel );
                m_globalLabelsMap.insert( { sym.m_ID, netLabel } );
            }
            else
            {
                wxASSERT_MSG( false, "Unknown Symbol Variant." );
            }
        }
        else
        {
            m_reporter->Report( wxString::Format( _( "Symbol ID '%s' is of an unknown type. It is neither a "
                                                     "symbol or a net power / symbol. The symbol was not loaded." ),
                                                  sym.m_ID ),
                                RPT_SEVERITY_ERROR );
        }

        if( sym.m_ScaleRatioDenominator != 1 || sym.m_ScaleRatioNumerator != 1 )
        {
            wxString symbolName = sym.m_ComponentRef.m_Designator;

            if( symbolName.empty() )
                symbolName = wxString::Format( "ID: %s", sym.m_ID );
            else
                symbolName += sym.m_GateID;

            m_reporter->Report( wxString::Format( _( "Symbol '%s' is scaled in the original CADSTAR schematic "
                                                     "but this is not supported in KiCad. When the symbol is "
                                                     "reloaded from the library, it will revert to the original "
                                                     "1:1 scale." ),
                                                  symbolName,
                                                  sym.m_PartRef.m_RefID ),
                                RPT_SEVERITY_ERROR );
        }
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadBusses()
{
    for( std::pair<BUS_ID, BUS> busPair : m_Schematic.m_Buses )
    {
        BUS    bus     = busPair.second;
        bool   firstPt = true;
        VERTEX last;

        if( bus.m_LayerID != wxT( "NO_SHEET" ) )
        {
            SCH_SCREEN*                screen     = m_sheetMap.at( bus.m_LayerID )->GetScreen();
            std::shared_ptr<BUS_ALIAS> kiBusAlias = std::make_shared<BUS_ALIAS>();

            kiBusAlias->SetName( bus.m_Name );
            screen->AddBusAlias( kiBusAlias );
            m_busesMap.insert( { bus.m_ID, kiBusAlias } );

            SCH_LABEL* label = new SCH_LABEL();

            wxString busname = HandleTextOverbar( bus.m_Name );

            label->SetText( wxT( "{" ) + busname + wxT( "}" ) );
            label->SetVisible( true );
            screen->Append( label );

            SHAPE_LINE_CHAIN busLineChain; // to compute nearest segment to bus label

            for( const VERTEX& cur : bus.m_Shape.m_Vertices )
            {
                busLineChain.Append( getKiCadPoint( cur.m_End ) );

                if( firstPt )
                {
                    last    = cur;
                    firstPt = false;

                    if( !bus.m_HasBusLabel )
                    {
                        // Add a bus label on the starting point if the original CADSTAR design
                        // does not have an explicit label
                        label->SetPosition( getKiCadPoint( last.m_End ) );
                    }

                    continue;
                }


                SCH_LINE* kiBus = new SCH_LINE();

                kiBus->SetStartPoint( getKiCadPoint( last.m_End ) );
                kiBus->SetEndPoint( getKiCadPoint( cur.m_End ) );
                kiBus->SetLayer( LAYER_BUS );
                kiBus->SetLineWidth( getLineThickness( bus.m_LineCodeID ) );
                screen->Append( kiBus );

                last = cur;
            }

            if( bus.m_HasBusLabel )
            {
                //lets find the closest point in the busline to the label
                VECTOR2I busLabelLoc = getKiCadPoint( bus.m_BusLabel.m_Position );
                VECTOR2I nearestPt = busLineChain.NearestPoint( busLabelLoc );

                label->SetPosition( nearestPt );

                applyTextSettings( label, bus.m_BusLabel.m_TextCodeID, bus.m_BusLabel.m_Alignment,
                                   bus.m_BusLabel.m_Justification );

                // Re-set bus name as it might have been "double-escaped" after applyTextSettings
                label->SetText( wxT( "{" ) + busname + wxT( "}" ) );

                // Note orientation of the bus label will be determined in loadNets
                // (the position of the wire will determine how best to place the bus label)
            }
        }
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadNets()
{
    // Every pin is an obstacle for wires of other nets, the terminals of a net carry its identity
    std::map<LAYER_ID, SCH_IO_WIRE_DETOUR> detours;
    std::map<NET_ID, int>                  netIds;
    std::set<std::pair<LAYER_ID, VECTOR2I>> terminalPoints;

    for( const auto& [netID, net] : m_Schematic.m_Nets )
    {
        const int netIndex = netIds.try_emplace( netID, static_cast<int>( netIds.size() ) + 1 ).first->second;

        for( const auto& [termID, term] : net.m_Terminals )
        {
            auto  symIt = m_Schematic.m_Symbols.find( term.m_SymbolID );
            POINT pos = getLocationOfNetElement( net, termID );

            if( symIt == m_Schematic.m_Symbols.end() || pos.x == UNDEFINED_VALUE )
                continue;

            const VECTOR2I kiPos = getKiCadPoint( pos );

            detours[symIt->second.m_LayerID].AddContact( kiPos, netIndex );
            terminalPoints.emplace( symIt->second.m_LayerID, kiPos );
        }
    }

    for( const auto& [layerID, sheet] : m_sheetMap )
    {
        for( SCH_ITEM* item : sheet->GetScreen()->Items().OfType( SCH_SYMBOL_T ) )
        {
            SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

            for( const SCH_PIN* pin : symbol->GetLibPins() )
            {
                if( symbol->GetUnit() && pin->GetUnit() && pin->GetUnit() != symbol->GetUnit() )
                    continue;

                const VECTOR2I pos = symbol->GetPinPhysicalPosition( pin );

                if( !terminalPoints.count( { layerID, pos } ) )
                    detours[layerID].AddContact( pos, detours[layerID].AnonymousNet() );
            }
        }
    }

    auto getHierarchicalLabel =
            [&]( const NET_SCH& aNet, const NETELEMENT_ID& aNode ) -> SCH_HIERLABEL*
            {
                if( aNode.Contains( "BLKT" ) )
                {
                    NET_SCH::BLOCK_TERM blockTerm = aNet.m_BlockTerminals.at( aNode );
                    BLOCK_PIN_ID        blockPinID = std::make_pair( blockTerm.m_BlockID, blockTerm.m_TerminalID );

                    if( m_sheetPinMap.find( blockPinID ) != m_sheetPinMap.end() )
                        return m_sheetPinMap.at( blockPinID );
                }

                return nullptr;
            };

    // Connections are routed once every net has registered its geometry
    struct PENDING_CONNECTION
    {
        NET_ID                              NetID;
        NET_SCH::CONNECTION_SCH             Conn;
        SHAPE_LINE_CHAIN                    Chain;
        std::map<NETELEMENT_ID, SCH_LABEL_BASE*> Labels;
    };

    std::vector<PENDING_CONNECTION> pending;

    for( std::pair<NET_ID, NET_SCH> netPair : m_Schematic.m_Nets )
    {
        const int                           netIndex = netIds.at( netPair.first );
        NET_SCH                             net     = netPair.second;
        wxString                            netName = net.m_Name;
        std::map<NETELEMENT_ID, SCH_LABEL_BASE*> netlabels;

        if( netName.IsEmpty() )
            netName = wxString::Format( "$%ld", net.m_SignalNum );

        netName = HandleTextOverbar( netName );

        // A CADSTAR signal name is design-wide, so a label on a named net spanning sheets must be global
        std::set<LAYER_ID> netSheets;

        for( const auto& [id, term] : net.m_Terminals )
        {
            if( m_Schematic.m_Symbols.count( term.m_SymbolID ) )
                netSheets.insert( m_Schematic.m_Symbols.at( term.m_SymbolID ).m_LayerID );
        }

        for( const auto& [id, dangler] : net.m_Danglers )
            netSheets.insert( dangler.m_LayerID );

        for( const auto& [id, junc] : net.m_Junctions )
            netSheets.insert( junc.m_LayerID );

        for( const auto& [id, busTerm] : net.m_BusTerminals )
            netSheets.insert( m_Schematic.m_Buses.at( busTerm.m_BusID ).m_LayerID );

        for( const NET_SCH::CONNECTION_SCH& conn : net.m_Connections )
            netSheets.insert( conn.m_LayerID );

        netSheets.erase( wxT( "NO_SHEET" ) );

        const bool globalNetLabels = !net.m_Name.IsEmpty() && netSheets.size() > 1;

        auto newNetLabel =
                [&]() -> SCH_LABEL_BASE*
                {
                    if( globalNetLabels )
                    {
                        SCH_GLOBALLABEL* label = new SCH_GLOBALLABEL;
                        label->SetShape( LABEL_FLAG_SHAPE::L_UNSPECIFIED );
                        return label;
                    }

                    return new SCH_LABEL();
                };

        for( std::pair<NETELEMENT_ID, NET_SCH::SYM_TERM> terminalPair : net.m_Terminals )
        {
            NET_SCH::SYM_TERM netTerm = terminalPair.second;

            if( m_powerSymMap.find( netTerm.m_SymbolID ) != m_powerSymMap.end() )
            {
                SCH_FIELD* val = m_powerSymMap.at( netTerm.m_SymbolID )->GetField( FIELD_T::VALUE );
                val->SetText( netName );
                val->SetBold( false );
                val->SetVisible( false );

                if( netTerm.m_HasNetLabel )
                {
                    val->SetVisible( true );
                    val->SetPosition( getKiCadPoint( netTerm.m_NetLabel.m_Position ) );

                    applyTextSettings( val, netTerm.m_NetLabel.m_TextCodeID, netTerm.m_NetLabel.m_Alignment,
                                       netTerm.m_NetLabel.m_Justification, netTerm.m_NetLabel.m_OrientAngle,
                                       netTerm.m_NetLabel.m_Mirror  );
                }
            }
            else if( m_globalLabelsMap.find( netTerm.m_SymbolID ) != m_globalLabelsMap.end() )
            {
                m_globalLabelsMap.at( netTerm.m_SymbolID )->SetText( netName );

                LAYER_ID sheet = m_Schematic.m_Symbols.at( netTerm.m_SymbolID ).m_LayerID;

                if( m_sheetMap.count( sheet ) )
                {
                    SCH_SCREEN* screen = m_sheetMap.at( sheet )->GetScreen();

                    // autoplace intersheet refs again since we've changed the name
                    m_globalLabelsMap.at( netTerm.m_SymbolID )->AutoplaceFields( screen, AUTOPLACE_AUTO );
                }
            }
            else if( !net.m_Name.IsEmpty() && m_Schematic.m_Symbols.count( netTerm.m_SymbolID )
                     && netTerm.m_HasNetLabel )
            {
                // This is a named net that connects to a schematic symbol pin - we need to put a label
                SCH_LABEL_BASE* label = newNetLabel();
                label->SetText( netName );

                POINT pinLocation = getLocationOfNetElement( net, netTerm.m_ID );
                label->SetPosition( getKiCadPoint( pinLocation ) );
                label->SetVisible( true );

                applyTextSettings( label, netTerm.m_NetLabel.m_TextCodeID, netTerm.m_NetLabel.m_Alignment,
                                   netTerm.m_NetLabel.m_Justification );

                netlabels.insert( { netTerm.m_ID, label } );

                LAYER_ID sheet = m_Schematic.m_Symbols.at( netTerm.m_SymbolID ).m_LayerID;
                m_sheetMap.at( sheet )->GetScreen()->Append( label );
            }
        }

        //Add net name to all hierarchical pins (block terminals in CADSTAR)
        for( std::pair<NETELEMENT_ID, NET_SCH::BLOCK_TERM> blockPair : net.m_BlockTerminals )
        {
            SCH_HIERLABEL* label = getHierarchicalLabel( net, blockPair.first );

            if( label )
                label->SetText( netName );

            // Terminals a connection ends on are registered after their position is fixed up below
            const bool connected = std::any_of( net.m_Connections.begin(), net.m_Connections.end(),
                                                [&]( const NET_SCH::CONNECTION_SCH& aConn )
                                                {
                                                    return aConn.m_LayerID != wxT( "NO_SHEET" )
                                                           && ( aConn.m_StartNode == blockPair.first
                                                                || aConn.m_EndNode == blockPair.first );
                                                } );

            if( label && !connected )
            {
                detours[m_Schematic.m_Blocks.at( blockPair.second.m_BlockID ).m_LayerID]
                        .AddContact( label->GetPosition(), netIndex );
            }
        }

        // Load all bus entries and add net label if required
        for( std::pair<NETELEMENT_ID, NET_SCH::BUS_TERM> busPair : net.m_BusTerminals )
        {
            NET_SCH::BUS_TERM busTerm = busPair.second;
            BUS               bus     = m_Schematic.m_Buses.at( busTerm.m_BusID );

            if( !alg::contains( m_busesMap.at( bus.m_ID )->Members(), netName ) )
                m_busesMap.at( bus.m_ID )->AddMember( netName );

            SCH_BUS_WIRE_ENTRY* busEntry = new SCH_BUS_WIRE_ENTRY( getKiCadPoint( busTerm.m_FirstPoint ), false );

            VECTOR2I size = getKiCadPoint( busTerm.m_SecondPoint ) - getKiCadPoint( busTerm.m_FirstPoint );
            busEntry->SetSize( VECTOR2I( size.x, size.y ) );

            m_sheetMap.at( bus.m_LayerID )->GetScreen()->Append( busEntry );

            // Always add a label at bus terminals to ensure connectivity.
            // If the original design does not have a label, just make it very small
            // to keep connectivity but make the design look visually similar to
            // the original.
            SCH_LABEL_BASE* label = newNetLabel();
            label->SetText( netName );
            label->SetPosition( getKiCadPoint( busTerm.m_SecondPoint ) );
            label->SetVisible( true );

            if( busTerm.m_HasNetLabel )
            {
                applyTextSettings( label, busTerm.m_NetLabel.m_TextCodeID, busTerm.m_NetLabel.m_Alignment,
                                   busTerm.m_NetLabel.m_Justification );
            }
            else
            {
                label->SetTextSize( VECTOR2I( SMALL_LABEL_SIZE, SMALL_LABEL_SIZE ) );
            }

            netlabels.insert( { busTerm.m_ID, label } );
            detours[bus.m_LayerID].AddContact( label->GetPosition(), netIndex );
            m_sheetMap.at( bus.m_LayerID )->GetScreen()->Append( label );
        }

        for( std::pair<NETELEMENT_ID, NET_SCH::DANGLER> danglerPair : net.m_Danglers )
        {
            NET_SCH::DANGLER dangler = danglerPair.second;

            SCH_LABEL_BASE* label = newNetLabel();
            label->SetPosition( getKiCadPoint( dangler.m_Position ) );
            label->SetVisible( true );

            if( dangler.m_HasNetLabel )
            {
                applyTextSettings( label, dangler.m_NetLabel.m_TextCodeID, dangler.m_NetLabel.m_Alignment,
                                   dangler.m_NetLabel.m_Justification );
            }

            label->SetText( netName ); // set text after applying settings to avoid double-escaping
            netlabels.insert( { dangler.m_ID, label } );
            detours[dangler.m_LayerID].AddContact( label->GetPosition(), netIndex );

            m_sheetMap.at( dangler.m_LayerID )->GetScreen()->Append( label );
        }

        for( NET_SCH::CONNECTION_SCH conn : net.m_Connections )
        {
            if( conn.m_LayerID == wxT( "NO_SHEET" ) )
                continue; // No point loading virtual connections. KiCad handles that internally

            POINT start = getLocationOfNetElement( net, conn.m_StartNode );
            POINT end = getLocationOfNetElement( net, conn.m_EndNode );

            if( start.x == UNDEFINED_VALUE || end.x == UNDEFINED_VALUE )
                continue;

            // Connections in CADSTAR are always implied between symbols even if the route
            // doesn't start and end exactly at the connection points
            if( conn.m_Path.size() < 1 || conn.m_Path.front().m_End != start )
                conn.m_Path.insert( conn.m_Path.begin(), VERTEX( VERTEX_TYPE::VT_POINT, start ) );

            if( conn.m_Path.size() < 2 || conn.m_Path.back().m_End != end )
                conn.m_Path.push_back( VERTEX( VERTEX_TYPE::VT_POINT, end ) );

            SHAPE_LINE_CHAIN wireChain; // Create a temp. line chain representing the connection

            auto cadstarToKicadPoint = [this]( const VECTOR2I& aPoint ) -> VECTOR2I
            {
                return getKiCadPoint( aPoint );
            };

            for( const VERTEX& vertex : conn.m_Path )
                vertex.AppendToChain( &wireChain, cadstarToKicadPoint, ARC_ACCURACY );

            // AUTO-FIX SHEET PINS
            //--------------------
            // KiCad constrains the sheet pin on the edge of the sheet object whereas in
            // CADSTAR it can be anywhere. Let's find the intersection of the wires with the sheet
            // and place the hierarchical
            std::vector<NETELEMENT_ID> nodes;
            nodes.push_back( conn.m_StartNode );
            nodes.push_back( conn.m_EndNode );

            for( const NETELEMENT_ID& node : nodes )
            {
                SCH_HIERLABEL* sheetPin = getHierarchicalLabel( net, node );

                if( sheetPin )
                {
                    if( sheetPin->Type() == SCH_SHEET_PIN_T
                            && SCH_SHEET::ClassOf( sheetPin->GetParent() ) )
                    {
                        SCH_SHEET* parentSheet   = static_cast<SCH_SHEET*>( sheetPin->GetParent() );
                        VECTOR2I   sheetSize = parentSheet->GetSize();
                        VECTOR2I   sheetPosition = parentSheet->GetPosition();

                        int leftSide  = sheetPosition.x;
                        int rightSide = sheetPosition.x + sheetSize.x;
                        int topSide   = sheetPosition.y;
                        int botSide   = sheetPosition.y + sheetSize.y;

                        SHAPE_LINE_CHAIN sheetEdge;

                        sheetEdge.Append( leftSide, topSide );
                        sheetEdge.Append( rightSide, topSide );
                        sheetEdge.Append( rightSide, botSide );
                        sheetEdge.Append( leftSide, botSide );
                        sheetEdge.Append( leftSide, topSide );

                        std::vector<SHAPE_LINE_CHAIN::INTERSECTION> wireToSheetIntersects;

                        if( !wireChain.Intersect( sheetEdge, wireToSheetIntersects ) )
                        {
                            // The block terminal is outside the block shape in the original
                            // CADSTAR design. Since KiCad's Sheet Pin will already be constrained
                            // on the edge, we will simply join to it with a straight line.
                            if( node == conn.m_StartNode )
                                wireChain = wireChain.Reverse();

                            wireChain.Append( sheetPin->GetPosition() );

                            if( node == conn.m_StartNode )
                                wireChain = wireChain.Reverse();
                        }
                        else
                        {
                            // The block terminal is either inside or on the shape edge. Lets use
                            // the first intersection point.
                            VECTOR2I intsctPt   = wireToSheetIntersects.at( 0 ).p;
                            int      intsctIndx = wireChain.FindSegment( intsctPt );
                            wxASSERT_MSG( intsctIndx != -1, "Can't find intersecting segment" );

                            if( node == conn.m_StartNode )
                                wireChain.Replace( 0, intsctIndx, intsctPt );
                            else
                                wireChain.Replace( intsctIndx + 1, /*end index*/ -1, intsctPt );

                            sheetPin->SetPosition( intsctPt );
                        }
                    }
                }
            }

            for( int i = 1; i < wireChain.PointCount(); i++ )
                detours[conn.m_LayerID].AddWire( SEG( wireChain.CPoint( i - 1 ), wireChain.CPoint( i ) ), netIndex );

            for( const NETELEMENT_ID& node : nodes )
            {
                if( SCH_HIERLABEL* sheetPin = getHierarchicalLabel( net, node ) )
                    detours[conn.m_LayerID].AddContact( sheetPin->GetPosition(), netIndex );
            }

            pending.push_back( { netPair.first, conn, wireChain, netlabels } );
        }

        for( std::pair<NETELEMENT_ID, NET_SCH::JUNCTION_SCH> juncPair : net.m_Junctions )
        {
            NET_SCH::JUNCTION_SCH junc = juncPair.second;

            SCH_JUNCTION* kiJunc = new SCH_JUNCTION();

            kiJunc->SetPosition( getKiCadPoint( junc.m_Location ) );
            detours[junc.m_LayerID].AddContact( kiJunc->GetPosition(), netIndex );
            m_sheetMap.at( junc.m_LayerID )->GetScreen()->Append( kiJunc );

            if( junc.m_HasNetLabel )
            {
                // In CADSTAR the label can be placed anywhere, but in KiCad it has to be placed
                // in the same location as the junction for it to be connected to it.
                SCH_LABEL_BASE* label = newNetLabel();
                label->SetText( netName );
                label->SetPosition( getKiCadPoint( junc.m_Location ) );
                label->SetVisible( true );

                EDA_ANGLE  labelAngle = getAngle( junc.m_NetLabel.m_OrientAngle );
                SPIN_STYLE spin = getSpinStyle( labelAngle );

                label->SetSpinStyle( spin );

                m_sheetMap.at( junc.m_LayerID )->GetScreen()->Append( label );
            }
        }
    }

    for( PENDING_CONNECTION& pend : pending )
    {
        const NET_SCH&                  net = m_Schematic.m_Nets.at( pend.NetID );
        const NET_SCH::CONNECTION_SCH&  conn = pend.Conn;
        SCH_IO_WIRE_DETOUR&             detour = detours[conn.m_LayerID];
        const int                       netIndex = netIds.at( pend.NetID );
        SHAPE_LINE_CHAIN                wireChain;
        bool                            detourFailed = false;

        for( int i = 0; i < pend.Chain.PointCount(); i++ )
        {
            if( i == 0 )
            {
                wireChain.Append( pend.Chain.CPoint( 0 ) );
                continue;
            }

            SCH_IO_WIRE_DETOUR::RESULT result =
                    detour.Route( SEG( pend.Chain.CPoint( i - 1 ), pend.Chain.CPoint( i ) ), netIndex );

            detourFailed |= result.Failed;

            // A bend lying on another net's pin cannot be detoured by moving one segment
            if( i + 1 < pend.Chain.PointCount() && detour.TouchesOtherNet( pend.Chain.CPoint( i ), netIndex ) )
                detourFailed = true;

            for( const SEG& piece : result.Pieces )
                wireChain.Append( piece.B );
        }

        if( detourFailed )
        {
            m_reporter->Report( wxString::Format( _( "A connection of net %s passes over a pin or wire of another "
                                                     "net and could not be rerouted. The nets may be joined and "
                                                     "require manual fixing." ),
                                                  getNetName( net ) ),
                                RPT_SEVERITY_WARNING );
        }

        auto fixNetLabelsAndSheetPins =
                [&]( const EDA_ANGLE& aWireAngle, const NETELEMENT_ID& aNetEleID )
                {
                    SPIN_STYLE spin = getSpinStyle( aWireAngle );

                    if( pend.Labels.find( aNetEleID ) != pend.Labels.end() )
                        pend.Labels.at( aNetEleID )->SetSpinStyle( spin.MirrorY() );

                    SCH_HIERLABEL* sheetPin = getHierarchicalLabel( net, aNetEleID );

                    if( sheetPin )
                        sheetPin->SetSpinStyle( spin.MirrorX() );
                };

        bool      firstPt = true;
        bool      secondPt = false;
        VECTOR2I  last;
        SCH_LINE* wire = nullptr;

        // Now we can load the wires and fix the label orientations
        for( const VECTOR2I& pt : wireChain.CPoints() )
        {
            if( firstPt )
            {
                last = pt;
                firstPt = false;
                secondPt = true;
                continue;
            }

            if( secondPt )
            {
                secondPt = false;

                EDA_ANGLE wireAngle( last - pt );
                fixNetLabelsAndSheetPins( wireAngle, conn.m_StartNode );
            }

            wire = new SCH_LINE();

            wire->SetStartPoint( last );
            wire->SetEndPoint( pt );
            wire->SetLayer( LAYER_WIRE );

            if( !conn.m_ConnectionLineCode.IsEmpty() )
                wire->SetLineWidth( getLineThickness( conn.m_ConnectionLineCode ) );

            last = pt;

            m_sheetMap.at( conn.m_LayerID )->GetScreen()->Append( wire );
        }

        //Fix labels on the end wire
        if( wire )
        {
            EDA_ANGLE wireAngle( wire->GetEndPoint() - wire->GetStartPoint() );
            fixNetLabelsAndSheetPins( wireAngle, conn.m_EndNode );
        }
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadFigures()
{
    for( std::pair<FIGURE_ID, FIGURE> figPair : m_Schematic.m_Figures )
    {
        FIGURE fig = figPair.second;

        loadFigure( fig, fig.m_LayerID, LAYER_NOTES );
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadTexts()
{
    for( std::pair<TEXT_ID, TEXT> textPair : m_Schematic.m_Texts )
    {
        TEXT txt = textPair.second;

        SCH_TEXT* kiTxt = getKiCadSchText( txt );
        loadItemOntoKiCadSheet( txt.m_LayerID, kiTxt );
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadDocumentationSymbols()
{
    for( std::pair<DOCUMENTATION_SYMBOL_ID, DOCUMENTATION_SYMBOL> docSymPair :
         m_Schematic.m_DocumentationSymbols )
    {
        DOCUMENTATION_SYMBOL docSym = docSymPair.second;

        if( m_Library.m_SymbolDefinitions.find( docSym.m_SymdefID ) == m_Library.m_SymbolDefinitions.end() )
        {
            m_reporter->Report( wxString::Format( _( "Documentation Symbol '%s' refers to symbol definition "
                                                     "ID '%s' which does not exist in the library. The symbol "
                                                     "was not loaded." ),
                                                  docSym.m_ID,
                                                  docSym.m_SymdefID ),
                                RPT_SEVERITY_ERROR );
            continue;
        }

        SYMDEF_SCM docSymDef  = m_Library.m_SymbolDefinitions.at( docSym.m_SymdefID );
        VECTOR2I   moveVector = getKiCadPoint( docSym.m_Origin ) - getKiCadPoint( docSymDef.m_Origin );
        EDA_ANGLE  rotationAngle     = getAngle( docSym.m_OrientAngle );
        double     scalingFactor     = (double) docSym.m_ScaleRatioNumerator
                                        / (double) docSym.m_ScaleRatioDenominator;
        VECTOR2I   centreOfTransform = getKiCadPoint( docSymDef.m_Origin );
        bool       mirrorInvert      = docSym.m_Mirror;

        for( std::pair<FIGURE_ID, FIGURE> figPair : docSymDef.m_Figures )
        {
            FIGURE fig = figPair.second;

            loadFigure( fig, docSym.m_LayerID, LAYER_NOTES, moveVector, rotationAngle, scalingFactor,
                        centreOfTransform, mirrorInvert );
        }

        for( std::pair<TEXT_ID, TEXT> textPair : docSymDef.m_Texts )
        {
            TEXT txt = textPair.second;

            txt.m_Mirror = ( txt.m_Mirror ) ? !mirrorInvert : mirrorInvert;
            txt.m_OrientAngle = docSym.m_OrientAngle - txt.m_OrientAngle;

            SCH_TEXT* kiTxt = getKiCadSchText( txt );

            VECTOR2I newPosition = applyTransform( kiTxt->GetPosition(), moveVector, rotationAngle,
                                                   scalingFactor, centreOfTransform, mirrorInvert );

            int     newTxtWidth     = KiROUND( kiTxt->GetTextWidth() * scalingFactor );
            int     newTxtHeight    = KiROUND( kiTxt->GetTextHeight() * scalingFactor );
            int     newTxtThickness = KiROUND( kiTxt->GetTextThickness() * scalingFactor );

            kiTxt->SetPosition( newPosition );
            kiTxt->SetTextWidth( newTxtWidth );
            kiTxt->SetTextHeight( newTxtHeight );
            kiTxt->SetTextThickness( newTxtThickness );

            loadItemOntoKiCadSheet( docSym.m_LayerID, kiTxt );
        }
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadTextVariables()
{
    auto findAndReplaceTextField =
            [&]( TEXT_FIELD_NAME aField, wxString aValue )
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

    PROJECT* pj = &m_schematic->Project();

    if( pj )
    {
        std::map<wxString, wxString>& txtVars = pj->GetTextVars();

        // Most of the design text fields can be derived from other elements
        if( m_Schematic.m_VariantHierarchy.m_Variants.size() > 0 )
        {
            VARIANT loadedVar = m_Schematic.m_VariantHierarchy.m_Variants.begin()->second;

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
        m_reporter->Report( _( "Text Variables could not be set as there is no project attached." ),
                            RPT_SEVERITY_ERROR );
    }
}


SCH_FIELD* CADSTAR_SCH_ARCHIVE_LOADER::addNewFieldToSymbol( const wxString& aFieldName,
                                                            LIB_SYMBOL*     aKiCadSymbol )
{
    // First Check if field already exists
    if( SCH_FIELD* existingField = aKiCadSymbol->GetField( aFieldName ) )
        return existingField;

    SCH_FIELD* newfield = new SCH_FIELD( aKiCadSymbol, FIELD_T::USER, aFieldName );
    newfield->SetVisible( false );
    aKiCadSymbol->AddField( newfield );
    /*
    @todo we should load that a field is a URL by checking if it starts with "Link"
    e.g.:
    if( aFieldName.Lower().StartsWith( "link" ) )
        newfield->SetAsURL*/

    return newfield;
}


const LIB_SYMBOL* CADSTAR_SCH_ARCHIVE_LOADER::loadSymdef( const SYMDEF_ID& aSymdefID )
{
    wxCHECK( m_Library.m_SymbolDefinitions.find( aSymdefID ) != m_Library.m_SymbolDefinitions.end(), nullptr );

    if( m_symDefMap.count( aSymdefID ) )
        return m_symDefMap.at( aSymdefID ).get(); // return a non-owning ptr

    SYMDEF_SCM csSym = m_Library.m_SymbolDefinitions.at( aSymdefID );
    std::unique_ptr<LIB_SYMBOL> kiSym = std::make_unique<LIB_SYMBOL>( csSym.BuildLibName() );
    const int                   gateNumber = 1; // Always load to gate "A" - we will change the unit later

    // Load Graphical Figures
    for( std::pair<FIGURE_ID, FIGURE> figPair : csSym.m_Figures )
    {
        FIGURE         fig = figPair.second;
        int            lineThickness = getLineThickness( fig.m_LineCodeID );
        LINE_STYLE     linestyle = getLineStyle( fig.m_LineCodeID );

        if( fig.m_Shape.m_Type == SHAPE_TYPE::OPENSHAPE )
        {
            loadLibrarySymbolShapeVertices( fig.m_Shape.m_Vertices, csSym.m_Origin, kiSym.get(), gateNumber,
                                            lineThickness, linestyle );
        }
        else
        {
            SCH_SHAPE* shape = new SCH_SHAPE( SHAPE_T::POLY, LAYER_DEVICE );

            shape->SetPolyShape( fig.m_Shape.ConvertToPolySet( [&]( const VECTOR2I& aPt )
                                                               {
                                                                   return getKiCadLibraryPoint( aPt, csSym.m_Origin );
                                                               },
                                                               ARC_ACCURACY ) );

            shape->SetUnit( gateNumber );

            shape->SetStroke( STROKE_PARAMS( lineThickness, linestyle ) );

            if( fig.m_Shape.m_Type == SHAPE_TYPE::SOLID )
                shape->SetFillMode( FILL_T::FILLED_SHAPE );
            else if( fig.m_Shape.m_Type == SHAPE_TYPE::OUTLINE )
                shape->SetFillMode( FILL_T::NO_FILL );
            else if( fig.m_Shape.m_Type == SHAPE_TYPE::HATCHED ) // We don't have an equivalent
                shape->SetFillMode( FILL_T::FILLED_WITH_BG_BODYCOLOR );

            kiSym->AddDrawItem( shape );
        }
    }

    PINNUM_TO_TERMINAL_MAP pinNumToTerminals;

    // Load Pins
    for( std::pair<TERMINAL_ID, TERMINAL> termPair : csSym.m_Terminals )
    {
        TERMINAL term = termPair.second;
        wxString pinNum = wxString::Format( "%ld", term.m_ID );
        wxString pinName = wxEmptyString;
        std::unique_ptr<SCH_PIN> pin = std::make_unique<SCH_PIN>( kiSym.get() );

        // Assume passive pin for now (we will set it later once we load the parts)
        pin->SetType( ELECTRICAL_PINTYPE::PT_PASSIVE );

        pin->SetPosition( getKiCadLibraryPoint( term.m_Position, csSym.m_Origin ) );
        pin->SetLength( 0 ); //CADSTAR Pins are just a point (have no length)
        pin->SetShape( GRAPHIC_PINSHAPE::LINE );
        pin->SetUnit( gateNumber );
        pin->SetNumber( pinNum );
        pin->SetName( pinName );

        // TC0 is the default CADSTAR text size for name/number if none specified
        int pinNumberHeight = getTextHeightFromTextCode( wxT( "TC0" ) );
        int pinNameHeight = getTextHeightFromTextCode( wxT( "TC0" ) );

        if( csSym.m_PinNumberLocations.count( term.m_ID ) )
        {
            PIN_NUM_LABEL_LOC pinNumLocation = csSym.m_PinNumberLocations.at( term.m_ID );
            pinNumberHeight = getTextHeightFromTextCode( pinNumLocation.m_TextCodeID );
        }

        if( csSym.m_PinLabelLocations.count( term.m_ID ) )
        {
            PIN_NUM_LABEL_LOC pinNameLocation = csSym.m_PinLabelLocations.at( term.m_ID );
            pinNameHeight = getTextHeightFromTextCode( pinNameLocation.m_TextCodeID );
        }

        pin->SetNumberTextSize( pinNumberHeight );
        pin->SetNameTextSize( pinNameHeight );

        pinNumToTerminals.insert( { pin->GetNumber(), term.m_ID } );
        kiSym->AddDrawItem( pin.release() );
    }

    m_symDefTerminalsMap.insert( { aSymdefID, pinNumToTerminals } );
    fixUpLibraryPins( kiSym.get(), gateNumber );


    // Load Text items
    for( std::pair<TEXT_ID, TEXT> textPair : csSym.m_Texts )
    {
        TEXT csText = textPair.second;
        VECTOR2I pos = getKiCadLibraryPoint( csText.m_Position, csSym.m_Origin );
        auto     libtext = std::make_unique<SCH_TEXT>( pos, csText.m_Text, LAYER_DEVICE );

        libtext->SetUnit( gateNumber );
        libtext->SetPosition( getKiCadLibraryPoint( csText.m_Position, csSym.m_Origin ) );
        libtext->SetMultilineAllowed( true ); // temporarily so that we calculate bbox correctly

        applyTextSettings( libtext.get(), csText.m_TextCodeID, csText.m_Alignment, csText.m_Justification,
                           csText.m_OrientAngle, csText.m_Mirror );

        // Split out multi line text items into individual text elements
        if( csText.m_Text.Contains( "\n" ) )
        {
            wxArrayString strings;
            wxStringSplit( csText.m_Text, strings, '\n' );

            for( size_t ii = 0; ii < strings.size(); ++ii )
            {
                BOX2I    bbox = libtext->GetTextBox( nullptr, ii );
                VECTOR2I linePos = { bbox.GetLeft(), -bbox.GetBottom() };

                RotatePoint( linePos, libtext->GetTextPos(), -libtext->GetTextAngle() );

                SCH_TEXT* textLine = static_cast<SCH_TEXT*>( libtext->Duplicate( IGNORE_PARENT_GROUP ) );
                textLine->SetText( strings[ii] );
                textLine->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
                textLine->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
                textLine->SetTextPos( linePos );

                // Multiline text not allowed in LIB_TEXT
                textLine->SetMultilineAllowed( false );
                kiSym->AddDrawItem( textLine );
            }
        }
        else
        {
            // Multiline text not allowed in LIB_TEXT
            libtext->SetMultilineAllowed( false );
            kiSym->AddDrawItem( libtext.release() );
        }
    }

    // CADSTAR uses TC1 when fields don't have explicit text/attribute location
    static const TEXTCODE_ID defaultTextCode = "TC1";

    // Load field locations (Attributes in CADSTAR)

    // Symbol name (e.g. R1)
    if( csSym.m_TextLocations.count( SYMBOL_NAME_ATTRID ) )
    {
        TEXT_LOCATION& textLoc = csSym.m_TextLocations.at( SYMBOL_NAME_ATTRID );
        applyToLibraryFieldAttribute( textLoc, csSym.m_Origin, &kiSym->GetReferenceField() );
    }
    else
    {
        applyTextCodeIfExists( &kiSym->GetReferenceField(), defaultTextCode );
    }

    // Always add the part name field (even if it doesn't have a specific location defined)
    SCH_FIELD* partField = addNewFieldToSymbol( PartNameFieldName, kiSym.get() );
    wxCHECK( partField, nullptr );
    wxASSERT( partField->GetName() == PartNameFieldName );

    if( csSym.m_TextLocations.count( PART_NAME_ATTRID ) )
    {
        TEXT_LOCATION& textLoc = csSym.m_TextLocations.at( PART_NAME_ATTRID );
        applyToLibraryFieldAttribute( textLoc, csSym.m_Origin, partField );
    }
    else
    {
        applyTextCodeIfExists( partField, defaultTextCode );
    }

    partField->SetVisible( m_SymbolPartNameColor.m_IsVisible );


    for( auto& [attributeId, textLocation] : csSym.m_TextLocations )
    {
        if( attributeId == PART_NAME_ATTRID || attributeId == SYMBOL_NAME_ATTRID
            || attributeId == SIGNALNAME_ORIGIN_ATTRID || attributeId == LINK_ORIGIN_ATTRID )
        {
            continue;
        }

        wxString attributeName = getAttributeName( attributeId );
        SCH_FIELD* field = addNewFieldToSymbol( attributeName, kiSym.get() );
        applyToLibraryFieldAttribute( textLocation, csSym.m_Origin, field );
    }


    for( auto& [attributeId, attrValue] : csSym.m_AttributeValues )
    {
        if( attributeId == PART_NAME_ATTRID || attributeId == SYMBOL_NAME_ATTRID
            || attributeId == SIGNALNAME_ORIGIN_ATTRID || attributeId == LINK_ORIGIN_ATTRID )
        {
            continue;
        }

        wxString   attributeName = getAttributeName( attributeId );
        SCH_FIELD* field = addNewFieldToSymbol( attributeName, kiSym.get() );

        if( attrValue.m_HasLocation )
            applyToLibraryFieldAttribute( attrValue.m_AttributeLocation, csSym.m_Origin, field );
        else
            applyTextCodeIfExists( field, defaultTextCode );
    }


    m_symDefMap.insert( { aSymdefID, std::move( kiSym ) } );

    return m_symDefMap.at( aSymdefID ).get(); // return a non-owning ptr
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadSymbolGateAndPartFields( const SYMDEF_ID& aSymdefID, const PART& aCadstarPart,
                                                              const GATE_ID& aGateID, LIB_SYMBOL* aSymbol )
{
    if( aSymdefID.IsEmpty() )
    {
        // Since KiCad 9 we've kept all defined units even if they don't have any content, so there's
        // nothing to do here.
        return;
    }

    wxCHECK( m_Library.m_SymbolDefinitions.find( aSymdefID ) != m_Library.m_SymbolDefinitions.end(), /*void*/ );

    std::unique_ptr<LIB_SYMBOL> kiSymDef( loadSymdef( aSymdefID )->Duplicate() );
    wxCHECK( kiSymDef, /*void*/ );

    // Look up every terminal's pins before renumbering, as a new number can match a later terminal
    std::vector<std::pair<TERMINAL_ID, std::vector<SCH_PIN*>>> terminalPins;

    for( auto&& [storedPinNum, termID] : m_symDefTerminalsMap[aSymdefID] )
        terminalPins.emplace_back( termID, kiSymDef->GetPinsByNumber( storedPinNum ) );

    // Update the pin numbers to match those defined in the Cadstar part
    TERMINAL_TO_PINNUM_MAP pinNumMap;

    for( auto&& [termID, pins] : terminalPins )
    {
        PART::DEFINITION::PIN     csPin = getPartDefinitionPin( aCadstarPart, aGateID, termID );

        wxString pinName = HandleTextOverbar( csPin.m_Label );
        wxString pinNum = HandleTextOverbar( csPin.m_Name );

        if( pinNum.IsEmpty() )
        {
            if( !csPin.m_Identifier.IsEmpty() )
                pinNum = csPin.m_Identifier;
            else if( csPin.m_ID == UNDEFINED_VALUE )
                pinNum = wxString::Format( "%ld", termID );
            else
                pinNum = wxString::Format( "%ld", csPin.m_ID );
        }

        for( SCH_PIN* pin : pins )
        {
            pin->SetType( getKiCadPinType( csPin.m_Type ) );
            pin->SetNumber( pinNum );
            pin->SetName( pinName );
        }

        pinNumMap.insert( { termID, pinNum } );
    }

    m_pinNumsMap.insert( { aCadstarPart.m_ID + aGateID, pinNumMap } );

    // COPY ITEMS
    int gateNumber = getKiCadUnitNumberFromGate( aGateID );
    copySymbolItems( kiSymDef.get(), aSymbol, gateNumber );

    // Hide the value field for now (it might get unhidden if an attribute exists in the cadstar
    // design with the text "Value"
    aSymbol->GetValueField().SetVisible( false );


    if( SCH_FIELD* partNameField = aSymbol->GetField( PartNameFieldName ) )
        partNameField->SetText( EscapeFieldText( aCadstarPart.m_Name ) );

    const POINT& symDefOrigin = m_Library.m_SymbolDefinitions.at( aSymdefID ).m_Origin;
    wxString     footprintRefName = wxEmptyString;
    wxString     footprintAlternateName = wxEmptyString;

    auto loadLibraryField = [&]( const ATTRIBUTE_VALUE& aAttributeVal )
    {
        wxString attrName = getAttributeName( aAttributeVal.m_AttributeID );

        // Remove invalid field characters
        wxString attributeValue = aAttributeVal.m_Value;
        attributeValue.Replace( wxT( "\n" ), wxT( "\\n" ) );
        attributeValue.Replace( wxT( "\r" ), wxT( "\\r" ) );
        attributeValue.Replace( wxT( "\t" ), wxT( "\\t" ) );

        //TODO: Handle "links": In cadstar a field can be a "link" if its name starts
        // with the characters "Link ". Need to figure out how to convert them to
        // equivalent in KiCad.

        if( attrName == wxT( "(PartDefinitionNameStem)" ) )
        {
            //Space not allowed in Reference field
            attributeValue.Replace( wxT( " " ), "_" );
            aSymbol->GetReferenceField().SetText( attributeValue );
            return;
        }
        else if( attrName == wxT( "(PartDescription)" ) )
        {
            aSymbol->SetDescription( attributeValue );
            return;
        }
        else if( attrName == wxT( "(PartDefinitionReferenceName)" ) )
        {
            footprintRefName = attributeValue;
            return;
        }
        else if( attrName == wxT( "(PartDefinitionAlternateName)" ) )
        {
            footprintAlternateName = attributeValue;
            return;
        }

        bool       attrIsNew = aSymbol->GetField( attrName ) == nullptr;
        SCH_FIELD* attrField = addNewFieldToSymbol( attrName, aSymbol );

        wxASSERT( attrField->GetName() == attrName );
        attrField->SetText( attributeValue );
        attrField->SetUnit( gateNumber );

        const ATTRIBUTE_ID& attrid = aAttributeVal.m_AttributeID;
        attrField->SetVisible( isAttributeVisible( attrid ) );

        if( aAttributeVal.m_HasLocation )
        {
            // Check if the part itself defined a location for the field
            applyToLibraryFieldAttribute( aAttributeVal.m_AttributeLocation, symDefOrigin, attrField );
        }
        else if( attrIsNew )
        {
            attrField->SetVisible( false );
            applyTextSettings( attrField, wxT( "TC1" ), ALIGNMENT::NO_ALIGNMENT, JUSTIFICATION::LEFT, false, true );
        }
    };

    // Load all attributes in the Part Definition
    for( auto& [attrId, attrVal] : aCadstarPart.m_Definition.m_AttributeValues )
        loadLibraryField( attrVal );

    // Load all attributes in the Part itself.
    for( auto& [attrId, attrVal] : aCadstarPart.m_AttributeValues )
        loadLibraryField( attrVal );

    setFootprintOnSymbol( aSymbol, footprintRefName, footprintAlternateName );

    if( aCadstarPart.m_Definition.m_HidePinNames )
    {
        aSymbol->SetShowPinNames( false );
        aSymbol->SetShowPinNumbers( false );
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::setFootprintOnSymbol( LIB_SYMBOL* aKiCadSymbol,
                                                       const wxString& aFootprintName,
                                                       const wxString& aFootprintAlternate )
{
    wxString fpNameInLibrary = generateLibName( aFootprintName, aFootprintAlternate );

    if( !fpNameInLibrary.IsEmpty() )
    {
        wxArrayString fpFilters;
        fpFilters.Add( aFootprintName ); // In cadstar one footprint has several "alternates"

        if( !aFootprintAlternate.IsEmpty() )
            fpFilters.Add( fpNameInLibrary );

        aKiCadSymbol->SetFPFilters( fpFilters );

        LIB_ID libID( m_footprintLibName, fpNameInLibrary );
        aKiCadSymbol->GetFootprintField().SetText( libID.Format() );
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadLibrarySymbolShapeVertices( const std::vector<VERTEX>& aCadstarVertices,
                                                                 const VECTOR2I& aSymbolOrigin,
                                                                 LIB_SYMBOL* aSymbol, int aGateNumber,
                                                                 int aLineThickness, LINE_STYLE aLineStyle )
{
    const VERTEX* prev = aCadstarVertices.empty() ? nullptr : &aCadstarVertices.at( 0 );
    const VERTEX* cur;

    wxASSERT_MSG( prev && prev->m_Type == VERTEX_TYPE::VT_POINT, "First vertex should always be a point." );

    for( size_t i = 1; i < aCadstarVertices.size(); i++ )
    {
        cur = &aCadstarVertices.at( i );

        SCH_SHAPE* shape      = nullptr;
        bool       cw         = false;
        VECTOR2I   startPoint = getKiCadLibraryPoint( prev->m_End, aSymbolOrigin );
        VECTOR2I   endPoint   = getKiCadLibraryPoint( cur->m_End, aSymbolOrigin );
        VECTOR2I   centerPoint;

        if( cur->m_Type == VERTEX_TYPE::ANTICLOCKWISE_SEMICIRCLE || cur->m_Type == VERTEX_TYPE::CLOCKWISE_SEMICIRCLE )
            centerPoint = ( startPoint + endPoint ) / 2;
        else
            centerPoint = getKiCadLibraryPoint( cur->m_Center, aSymbolOrigin );

        switch( cur->m_Type )
        {
        case VERTEX_TYPE::VT_POINT:
            shape = new SCH_SHAPE( SHAPE_T::POLY, LAYER_DEVICE );
            shape->AddPoint( startPoint );
            shape->AddPoint( endPoint );
            break;

        case VERTEX_TYPE::CLOCKWISE_SEMICIRCLE:
        case VERTEX_TYPE::CLOCKWISE_ARC:
            cw = true;
            KI_FALLTHROUGH;

        case VERTEX_TYPE::ANTICLOCKWISE_SEMICIRCLE:
        case VERTEX_TYPE::ANTICLOCKWISE_ARC:
            shape = new SCH_SHAPE( SHAPE_T::ARC, LAYER_DEVICE );

            shape->SetPosition( centerPoint );

            if( cw )
            {
                shape->SetStart( endPoint );
                shape->SetEnd( startPoint );
            }
            else
            {
                shape->SetStart( startPoint );
                shape->SetEnd( endPoint );
            }

            break;
        }

        shape->SetUnit( aGateNumber );
        shape->SetStroke( STROKE_PARAMS( aLineThickness, aLineStyle ) );
        aSymbol->AddDrawItem( shape, false );

        prev = cur;
    }

    aSymbol->GetDrawItems().sort();
}


void CADSTAR_SCH_ARCHIVE_LOADER::applyToLibraryFieldAttribute( const ATTRIBUTE_LOCATION& aCadstarAttrLoc,
                                                               const VECTOR2I& aSymbolOrigin,
                                                               SCH_FIELD* aKiCadField )
{
    aKiCadField->SetTextPos( getKiCadLibraryPoint( aCadstarAttrLoc.m_Position, aSymbolOrigin ) );

    applyTextSettings( aKiCadField, aCadstarAttrLoc.m_TextCodeID, aCadstarAttrLoc.m_Alignment,
                       aCadstarAttrLoc.m_Justification, aCadstarAttrLoc.m_OrientAngle,
                       aCadstarAttrLoc.m_Mirror );
}


SCH_SYMBOL* CADSTAR_SCH_ARCHIVE_LOADER::loadSchematicSymbol( const SYMBOL& aCadstarSymbol,
                                                             const LIB_SYMBOL& aKiCadPart,
                                                             EDA_ANGLE& aComponentOrientation )
{
    wxString libName = CreateLibName( m_footprintLibName, m_rootSheet );

    LIB_ID libId;
    libId.SetLibItemName( LIB_ID::FixIllegalLibItemChars( aKiCadPart.GetName() ) );
    libId.SetLibNickname( LIB_ID::FixIllegalLibNicknameChars( libName ) );

    int unit = getKiCadUnitNumberFromGate( aCadstarSymbol.m_GateID );

    if( m_sheetMap.find( aCadstarSymbol.m_LayerID ) == m_sheetMap.end() )
    {
        m_reporter->Report( wxString::Format( _( "Symbol '%s' references sheet ID '%s' which does not exist "
                                                 "in the design. The symbol was not loaded." ),
                                              aCadstarSymbol.m_ComponentRef.m_Designator,
                                              aCadstarSymbol.m_LayerID ),
                            RPT_SEVERITY_ERROR );

        return nullptr;
    }

    SCH_SHEET_PATH sheetpath;
    SCH_SHEET* kiSheet = m_sheetMap.at( aCadstarSymbol.m_LayerID );
    m_rootSheet->LocatePathOfScreen( kiSheet->GetScreen(), &sheetpath );

    SCH_SYMBOL* symbol = new SCH_SYMBOL( aKiCadPart, libId, &sheetpath, unit );

    if( aCadstarSymbol.m_IsComponent )
        symbol->SetRef( &sheetpath, aCadstarSymbol.m_ComponentRef.m_Designator );

    symbol->SetPosition( getKiCadPoint( aCadstarSymbol.m_Origin ) );

    EDA_ANGLE compAngle = getAngle( aCadstarSymbol.m_OrientAngle );
    int       compOrientation = 0;

    if( aCadstarSymbol.m_Mirror )
    {
        compAngle = -compAngle;
        compOrientation += SYMBOL_ORIENTATION_T::SYM_MIRROR_Y;
    }

    compOrientation += getComponentOrientation( compAngle, aComponentOrientation );
    EDA_ANGLE test1( compAngle );
    EDA_ANGLE test2( aComponentOrientation );

    if( test1.Normalize180() != test2.Normalize180() )
    {
        m_reporter->Report( wxString::Format( _( "Symbol '%s' is rotated by an angle of %.1f " //format:allow
                                                 "degrees in the original CADSTAR design but "
                                                 "KiCad only supports rotation angles multiples "
                                                 "of 90 degrees. The connecting wires will need "
                                                 "manual fixing." ),
                                              aCadstarSymbol.m_ComponentRef.m_Designator,
                                              compAngle.AsDegrees() ),
                            RPT_SEVERITY_ERROR );
    }

    symbol->SetOrientation( compOrientation );

    wxString gate = ( aCadstarSymbol.m_GateID.IsEmpty() ) ? wxString( wxT( "A" ) ) : aCadstarSymbol.m_GateID;
    wxString partGateIndex = aCadstarSymbol.m_PartRef.m_RefID + gate;

    //Handle pin swaps
    if( m_pinNumsMap.find( partGateIndex ) != m_pinNumsMap.end() )
    {
        TERMINAL_TO_PINNUM_MAP termNumMap = m_pinNumsMap.at( partGateIndex );

        std::map<wxString, std::vector<SCH_PIN*>> pinNumToLibPinsMap;

        for( auto& term : termNumMap )
        {
            wxString pinNum = term.second;
            std::vector<SCH_PIN*> pins =
                    symbol->GetLibSymbolRef()->GetPinsByNumber( term.second );
            pinNumToLibPinsMap.insert( { pinNum, pins } );
        }

        auto replacePinNumber =
                [&]( const wxString& aOldPinNum, const wxString& aNewPinNum )
                {
                    if( aOldPinNum == aNewPinNum )
                        return;

                    for( SCH_PIN* libpin : pinNumToLibPinsMap.at( aOldPinNum ) )
                        libpin->SetNumber( HandleTextOverbar( aNewPinNum ) );
                };

        //Older versions of Cadstar used pin numbers
        for( auto& pinPair : aCadstarSymbol.m_PinNumbers )
        {
            SYMBOL::PIN_NUM pin = pinPair.second;

            replacePinNumber( termNumMap.at( pin.m_TerminalID ),
                              wxString::Format( "%ld", pin.m_PinNum ) );
        }

        //Newer versions of Cadstar use pin names
        for( auto& pinPair : aCadstarSymbol.m_PinNames )
        {
            SYMPINNAME_LABEL pin = pinPair.second;
            replacePinNumber( termNumMap.at( pin.m_TerminalID ), pin.m_NameOrLabel );
        }

        symbol->UpdatePins();
    }

    kiSheet->GetScreen()->Append( symbol );

    return symbol;
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadSymbolFieldAttribute( const ATTRIBUTE_LOCATION& aCadstarAttrLoc,
                                                           const EDA_ANGLE& aComponentOrientation,
                                                           bool aIsMirrored, SCH_FIELD* aKiCadField )
{
    aKiCadField->SetPosition( getKiCadPoint( aCadstarAttrLoc.m_Position ) );
    aKiCadField->SetVisible( true );

    ALIGNMENT alignment = aCadstarAttrLoc.m_Alignment;
    EDA_ANGLE textAngle = getAngle( aCadstarAttrLoc.m_OrientAngle );

    if( aIsMirrored )
    {
        // We need to change the aligment when the symbol is mirrored based on the text orientation
        // To ensure the anchor point is the same in KiCad.

        int textIsVertical = KiROUND( textAngle.AsDegrees() / 90.0 ) % 2;

        if( textIsVertical )
            alignment = rotate180( alignment );

        alignment = mirrorX( alignment );
    }

    applyTextSettings( aKiCadField, aCadstarAttrLoc.m_TextCodeID, alignment, aCadstarAttrLoc.m_Justification,
                       getCadstarAngle( textAngle - aComponentOrientation ), aCadstarAttrLoc.m_Mirror );
}


int CADSTAR_SCH_ARCHIVE_LOADER::getComponentOrientation( const EDA_ANGLE& aOrientAngle,
                                                         EDA_ANGLE& aReturnedOrientation )
{
    int compOrientation = SYMBOL_ORIENTATION_T::SYM_ORIENT_0;

    EDA_ANGLE oDeg = aOrientAngle;
    oDeg.Normalize180();

    if( oDeg >= -ANGLE_45 && oDeg <= ANGLE_45 )
    {
        compOrientation      = SYMBOL_ORIENTATION_T::SYM_ORIENT_0;
        aReturnedOrientation = ANGLE_0;
    }
    else if( oDeg >= ANGLE_45 && oDeg <= ANGLE_135 )
    {
        compOrientation      = SYMBOL_ORIENTATION_T::SYM_ORIENT_90;
        aReturnedOrientation = ANGLE_90;
    }
    else if( oDeg >= ANGLE_135 || oDeg <= -ANGLE_135 )
    {
        compOrientation      = SYMBOL_ORIENTATION_T::SYM_ORIENT_180;
        aReturnedOrientation = ANGLE_180;
    }
    else
    {
        compOrientation      = SYMBOL_ORIENTATION_T::SYM_ORIENT_270;
        aReturnedOrientation = ANGLE_270;
    }

    return compOrientation;
}


CADSTAR_SCH_ARCHIVE_LOADER::POINT
CADSTAR_SCH_ARCHIVE_LOADER::getLocationOfNetElement( const NET_SCH& aNet, const NETELEMENT_ID& aNetElementID )
{
    auto logUnknownNetElementError =
            [&]()
            {
                m_reporter->Report( wxString::Format( _( "Net %s references unknown net element %s. The net was "
                                                         "not properly loaded and may require manual fixing." ),
                                                      getNetName( aNet ),
                                                      aNetElementID ),
                                    RPT_SEVERITY_ERROR );

                return POINT();
            };

    if( aNetElementID.Contains( "J" ) ) // Junction
    {
        if( aNet.m_Junctions.find( aNetElementID ) == aNet.m_Junctions.end() )
            return logUnknownNetElementError();

        return aNet.m_Junctions.at( aNetElementID ).m_Location;
    }
    else if( aNetElementID.Contains( "P" ) ) // Terminal/Pin of a symbol
    {
        if( aNet.m_Terminals.find( aNetElementID ) == aNet.m_Terminals.end() )
            return logUnknownNetElementError();

        SYMBOL_ID   symid  = aNet.m_Terminals.at( aNetElementID ).m_SymbolID;
        TERMINAL_ID termid = aNet.m_Terminals.at( aNetElementID ).m_TerminalID;

        if( m_Schematic.m_Symbols.find( symid ) == m_Schematic.m_Symbols.end() )
            return logUnknownNetElementError();

        SYMBOL    sym      = m_Schematic.m_Symbols.at( symid );
        SYMDEF_ID symdefid = sym.m_SymdefID;
        VECTOR2I  symbolOrigin( sym.m_Origin.x, sym.m_Origin.y );

        if( m_Library.m_SymbolDefinitions.find( symdefid ) == m_Library.m_SymbolDefinitions.end() )
            return logUnknownNetElementError();

        const SYMDEF_SCM symdef = m_Library.m_SymbolDefinitions.at( symdefid );
        VECTOR2I         libOrigin( symdef.m_Origin.x, symdef.m_Origin.y );

        if( symdef.m_Terminals.find( termid ) == symdef.m_Terminals.end() )
        {
            m_reporter->Report( wxString::Format( _( "Net %s references unknown terminal %s on symbol %s. "
                                                     "The net was not properly loaded and may require manual "
                                                     "fixing." ),
                                                  getNetName( aNet ),
                                                  termid,
                                                  symdefid ),
                                RPT_SEVERITY_ERROR );

            return POINT();
        }

        TERMINAL term = symdef.m_Terminals.at( termid );
        VECTOR2I libpinPosition( term.m_Position.x, term.m_Position.y );

        VECTOR2I pinOffset = libpinPosition - libOrigin;
        pinOffset.x = ( pinOffset.x * sym.m_ScaleRatioNumerator ) / sym.m_ScaleRatioDenominator;
        pinOffset.y = ( pinOffset.y * sym.m_ScaleRatioNumerator ) / sym.m_ScaleRatioDenominator;

        VECTOR2I  pinPosition = symbolOrigin + pinOffset;
        EDA_ANGLE compAngle = getAngle( sym.m_OrientAngle );

        if( sym.m_Mirror )
            pinPosition.x = ( 2 * symbolOrigin.x ) - pinPosition.x;

        EDA_ANGLE adjustedOrientation;
        getComponentOrientation( compAngle, adjustedOrientation );

        RotatePoint( pinPosition, symbolOrigin, -adjustedOrientation );

        POINT retval;
        retval.x = pinPosition.x;
        retval.y = pinPosition.y;

        return retval;
    }
    else if( aNetElementID.Contains( "BT" ) ) // Bus Terminal
    {
        if( aNet.m_BusTerminals.find( aNetElementID ) == aNet.m_BusTerminals.end() )
            return logUnknownNetElementError();

        return aNet.m_BusTerminals.at( aNetElementID ).m_SecondPoint;
    }
    else if( aNetElementID.Contains( "BLKT" ) ) // Block Terminal (sheet hierarchy connection)
    {
        if( aNet.m_BlockTerminals.find( aNetElementID ) == aNet.m_BlockTerminals.end() )
            return logUnknownNetElementError();

        BLOCK_ID    blockid = aNet.m_BlockTerminals.at( aNetElementID ).m_BlockID;
        TERMINAL_ID termid  = aNet.m_BlockTerminals.at( aNetElementID ).m_TerminalID;

        if( m_Schematic.m_Blocks.find( blockid ) == m_Schematic.m_Blocks.end() )
            return logUnknownNetElementError();

        BLOCK block = m_Schematic.m_Blocks.at( blockid );

        if( block.m_Terminals.find( termid ) == block.m_Terminals.end() )
        {
            m_reporter->Report( wxString::Format( _( "Net %s references unknown terminal %s on block %s. The net "
                                                     "was not properly loaded and may require manual fixing." ),
                                                  getNetName( aNet ),
                                                  termid,
                                                  blockid ),
                                RPT_SEVERITY_ERROR );

            return POINT();
        }

        return block.m_Terminals.at( termid ).m_Position;
    }
    else if( aNetElementID.Contains( "D" ) ) // Dangler
    {
        if( aNet.m_Danglers.find( aNetElementID ) == aNet.m_Danglers.end() )
            return logUnknownNetElementError();

        return aNet.m_Danglers.at( aNetElementID ).m_Position;
    }
    else
    {
        return logUnknownNetElementError();
    }
}


wxString CADSTAR_SCH_ARCHIVE_LOADER::getNetName( const NET_SCH& aNet )
{
    wxString netname = aNet.m_Name;

    if( netname.IsEmpty() )
        netname = wxString::Format( "$%ld", aNet.m_SignalNum );

    return netname;
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadShapeVertices( const std::vector<VERTEX>& aCadstarVertices,
                                                    LINECODE_ID aCadstarLineCodeID, LAYER_ID aCadstarSheetID,
                                                    SCH_LAYER_ID aKiCadSchLayerID, const VECTOR2I& aMoveVector,
                                                    const EDA_ANGLE& aRotation, const double& aScalingFactor,
                                                    const VECTOR2I& aTransformCentre, const bool& aMirrorInvert )
{
    int lineWidth = KiROUND( getLineThickness( aCadstarLineCodeID ) * aScalingFactor );
    LINE_STYLE lineStyle = getLineStyle( aCadstarLineCodeID );

    const VERTEX* prev = aCadstarVertices.empty() ? nullptr : &aCadstarVertices.at( 0 );
    const VERTEX* cur;

    wxASSERT_MSG( prev && prev->m_Type == VERTEX_TYPE::VT_POINT, "First vertex should always be a point vertex" );

    auto pointTransform =
            [&]( const VECTOR2I& aV )
            {
                return applyTransform( getKiCadPoint( aV ), aMoveVector, aRotation,
                                       aScalingFactor, aTransformCentre, aMirrorInvert );
            };

    for( size_t ii = 1; ii < aCadstarVertices.size(); ii++ )
    {
        cur = &aCadstarVertices.at( ii );

        VECTOR2I transformedStartPoint = pointTransform( prev->m_End );
        VECTOR2I transformedEndPoint = pointTransform( cur->m_End );

        switch( cur->m_Type )
        {
        case VERTEX_TYPE::CLOCKWISE_SEMICIRCLE:
        case VERTEX_TYPE::CLOCKWISE_ARC:
        case VERTEX_TYPE::ANTICLOCKWISE_SEMICIRCLE:
        case VERTEX_TYPE::ANTICLOCKWISE_ARC:
        {
            SHAPE_ARC tempArc = cur->BuildArc( transformedStartPoint, pointTransform );

            SCH_SHAPE* arcShape = new SCH_SHAPE( SHAPE_T::ARC, LAYER_NOTES, lineWidth );
            arcShape->SetArcGeometry( tempArc.GetP0(), tempArc.GetArcMid(), tempArc.GetP1() );
            arcShape->SetLineStyle( lineStyle );

            loadItemOntoKiCadSheet( aCadstarSheetID, arcShape );
            break;
        }

        case VERTEX_TYPE::VT_POINT:
        {
            SCH_LINE* segment = new SCH_LINE();

            segment->SetLayer( aKiCadSchLayerID );
            segment->SetLineWidth( lineWidth );
            segment->SetLineStyle( lineStyle );

            segment->SetStartPoint( transformedStartPoint );
            segment->SetEndPoint( transformedEndPoint );

            loadItemOntoKiCadSheet( aCadstarSheetID, segment );
            break;
        }

        default:
            wxFAIL_MSG( "Unknown CADSTAR Vertex type" );
        }

        prev = cur;
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadFigure( const FIGURE& aCadstarFigure, const LAYER_ID& aCadstarSheetIDOverride,
                                             SCH_LAYER_ID aKiCadSchLayerID, const VECTOR2I& aMoveVector,
                                             const EDA_ANGLE& aRotation, const double& aScalingFactor,
                                             const VECTOR2I& aTransformCentre, const bool& aMirrorInvert )
{
    loadShapeVertices( aCadstarFigure.m_Shape.m_Vertices, aCadstarFigure.m_LineCodeID,
                       aCadstarSheetIDOverride, aKiCadSchLayerID, aMoveVector, aRotation,
                       aScalingFactor, aTransformCentre, aMirrorInvert );

    for( const CUTOUT& cutout : aCadstarFigure.m_Shape.m_Cutouts )
    {
        loadShapeVertices( cutout.m_Vertices, aCadstarFigure.m_LineCodeID, aCadstarSheetIDOverride,
                           aKiCadSchLayerID, aMoveVector, aRotation, aScalingFactor,
                           aTransformCentre, aMirrorInvert );
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadSheetAndChildSheets( const LAYER_ID& aCadstarSheetID, const VECTOR2I& aPosition,
                                                          const VECTOR2I& aSheetSize,
                                                          const SCH_SHEET_PATH& aParentSheet )
{
    wxCHECK_MSG( m_sheetMap.find( aCadstarSheetID ) == m_sheetMap.end(), ,
                 "Sheet already loaded!" );

    SCH_SHEET*     sheet = new SCH_SHEET(
        /* aParent */ aParentSheet.Last(),
        /* aPosition */ aPosition,
        /* aSize */ VECTOR2I( aSheetSize ) );
    SCH_SCREEN*    screen = new SCH_SCREEN( m_schematic );
    SCH_SHEET_PATH instance( aParentSheet );

    sheet->SetScreen( screen );

    wxString name = m_Sheets.m_SheetNames.at( aCadstarSheetID );

    sheet->GetField( FIELD_T::SHEET_NAME )->SetText( name );

    int         sheetNum = getSheetNumber( aCadstarSheetID );
    wxString    loadedFilename = wxFileName( m_Filename ).GetName();
    std::string filename = wxString::Format( "%s_%02d", loadedFilename, sheetNum ).ToStdString();

    ReplaceIllegalFileNameChars( filename );
    filename += wxT( "." ) + wxString( FILEEXT::KiCadSchematicFileExtension );

    sheet->GetField( FIELD_T::SHEET_FILENAME )->SetText( filename );

    wxFileName fn( m_schematic->Project().GetProjectPath() + filename );
    sheet->GetScreen()->SetFileName( fn.GetFullPath() );
    aParentSheet.Last()->GetScreen()->Append( sheet );
    instance.push_back( sheet );

    wxString pageNumStr = wxString::Format( "%d", getSheetNumber( aCadstarSheetID ) );
    instance.SetPageNumber( pageNumStr );

    sheet->AutoplaceFields( nullptr, AUTOPLACE_AUTO );

    m_sheetMap.insert( { aCadstarSheetID, sheet } );

    loadChildSheets( aCadstarSheetID, instance );
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadChildSheets( const LAYER_ID& aCadstarSheetID, const SCH_SHEET_PATH& aSheet )
{
    wxCHECK_MSG( m_sheetMap.find( aCadstarSheetID ) != m_sheetMap.end(), ,
                 "FIXME! Parent sheet should be loaded before attempting to load subsheets" );

    for( std::pair<BLOCK_ID, BLOCK> blockPair : m_Schematic.m_Blocks )
    {
        BLOCK& block = blockPair.second;

        if( block.m_LayerID == aCadstarSheetID && block.m_Type == BLOCK::TYPE::CHILD )
        {
            if( block.m_AssocLayerID == wxT( "NO_LINK" ) )
            {
                if( block.Figures.size() > 0 )
                {
                    m_reporter->Report( wxString::Format( _( "The block ID %s (Block name: '%s') is drawn on sheet "
                                                             "'%s' but is not linked to another sheet in the design. "
                                                             "KiCad requires all sheet symbols to be associated to a "
                                                             "sheet, so the block was not loaded." ),
                                                          block.m_ID,
                                                          block.m_Name,
                                                          m_Sheets.m_SheetNames.at( aCadstarSheetID ) ),
                                        RPT_SEVERITY_ERROR );
                }

                continue;
            }

            // In KiCad you can only draw rectangular shapes whereas in Cadstar arbitrary shapes
            // are allowed. We will calculate the extents of the Cadstar shape and draw a rectangle

            std::pair<VECTOR2I, VECTOR2I> blockExtents;

            if( block.Figures.size() > 0 )
            {
                blockExtents = getFigureExtentsKiCad( block.Figures.begin()->second );
            }
            else
            {
                THROW_IO_ERROR( wxString::Format( _( "The CADSTAR schematic might be corrupt: Block %s references "
                                                     "a child sheet but has no Figure defined." ),
                                                  block.m_ID ) );
            }

            loadSheetAndChildSheets( block.m_AssocLayerID, blockExtents.first, blockExtents.second,
                                     aSheet );

            // Hide all KiCad sheet properties (sheet name/filename is not applicable in CADSTAR)
            SCH_SHEET*             loadedSheet = m_sheetMap.at( block.m_AssocLayerID );
            std::vector<SCH_FIELD> fields = loadedSheet->GetFields();

            for( SCH_FIELD& field : fields )
            {
                field.SetVisible( false );
            }

            if( block.m_HasBlockLabel )
            {
                //@todo use below code when KiCad supports multi-line fields
                /*
                // Add the block label as a separate field
                SCH_FIELD blockNameField( getKiCadPoint( block.BlockLabel.Position ), 2,
                        loadedSheet, wxString( "Block name" ) );
                blockNameField.SetText( block.Name );
                blockNameField.SetVisible( true );

                applyTextSettings( &blockNameField,
                                    block.BlockLabel.TextCodeID,
                                    block.BlockLabel.Alignment,
                                    block.BlockLabel.Justification,
                                    block.BlockLabel.OrientAngle,
                                    block.BlockLabel.Mirror );

                fields.push_back( blockNameField );*/

                // For now as as a text item (supports multi-line properly)
                SCH_TEXT* kiTxt = new SCH_TEXT();

                kiTxt->SetParent( m_schematic );
                kiTxt->SetPosition( getKiCadPoint( block.m_BlockLabel.m_Position ) );
                kiTxt->SetText( block.m_Name );

                applyTextSettings( kiTxt, block.m_BlockLabel.m_TextCodeID, block.m_BlockLabel.m_Alignment,
                                   block.m_BlockLabel.m_Justification, block.m_BlockLabel.m_OrientAngle,
                                   block.m_BlockLabel.m_Mirror );

                loadItemOntoKiCadSheet( aCadstarSheetID, kiTxt );
            }

            loadedSheet->SetFields( fields );
        }
    }
}


std::vector<CADSTAR_SCH_ARCHIVE_LOADER::LAYER_ID> CADSTAR_SCH_ARCHIVE_LOADER::findOrphanSheets()
{
    std::vector<LAYER_ID> childSheets, orphanSheets;

    //Find all sheets that are child of another
    for( std::pair<BLOCK_ID, BLOCK> blockPair : m_Schematic.m_Blocks )
    {
        BLOCK&    block        = blockPair.second;
        LAYER_ID& assocSheetID = block.m_AssocLayerID;

        if( block.m_Type == BLOCK::TYPE::CHILD )
            childSheets.push_back( assocSheetID );
    }

    //Add sheets that do not have a parent
    for( const LAYER_ID& sheetID : m_Sheets.m_SheetOrder )
    {
        if( std::find( childSheets.begin(), childSheets.end(), sheetID ) == childSheets.end() )
            orphanSheets.push_back( sheetID );
    }

    return orphanSheets;
}


int CADSTAR_SCH_ARCHIVE_LOADER::getSheetNumber( const LAYER_ID& aCadstarSheetID )
{
    int i = 1;

    for( const LAYER_ID& sheetID : m_Sheets.m_SheetOrder )
    {
        if( sheetID == aCadstarSheetID )
            return i;

        ++i;
    }

    return -1;
}


void CADSTAR_SCH_ARCHIVE_LOADER::loadItemOntoKiCadSheet( const LAYER_ID& aCadstarSheetID, SCH_ITEM* aItem )
{
    wxCHECK_MSG( aItem, /*void*/, wxT( "aItem is null" ) );

    if( aCadstarSheetID == "ALL_SHEETS" )
    {
        for( std::pair<LAYER_ID, SHEET_NAME> sheetPair : m_Sheets.m_SheetNames )
        {
            LAYER_ID sheetID = sheetPair.first;
            m_sheetMap.at( sheetID )->GetScreen()->Append( aItem->Duplicate( IGNORE_PARENT_GROUP ) );
        }

        delete aItem;
    }
    else if( aCadstarSheetID == "NO_SHEET" )
    {
        wxFAIL_MSG( wxT( "Trying to add an item to NO_SHEET? This might be a documentation symbol." ) );
    }
    else
    {
        if( m_sheetMap.find( aCadstarSheetID ) != m_sheetMap.end() )
        {
            m_sheetMap.at( aCadstarSheetID )->GetScreen()->Append( aItem );
        }
        else
        {
            delete aItem;
            wxFAIL_MSG( wxT( "Unknown Sheet ID." ) );
        }
    }
}


CADSTAR_SCH_ARCHIVE_LOADER::SYMDEF_ID
CADSTAR_SCH_ARCHIVE_LOADER::getSymDefFromName( const wxString& aSymdefName, const wxString& aSymDefAlternate )
{
    if( m_SymDefNamesCache.size() != m_Library.m_SymbolDefinitions.size() )
    {
        // Re-initialise
        m_SymDefNamesCache.clear();
        m_DefaultSymDefNamesCache.clear();

        // Create a lower case cache to avoid searching each time
        for( auto& [id, symdef] : m_Library.m_SymbolDefinitions )
        {
            wxString refKey = symdef.m_ReferenceName.Lower();
            wxString altKey = symdef.m_Alternate.Lower();

            m_SymDefNamesCache[{ refKey, altKey }] = id;

            // Secondary cache to find symbols just by the Name (e.g. if the alternate
            // does not exist, we still want to return a symbo - the same behaviour
            // as CADSTAR

            if( !m_DefaultSymDefNamesCache.count( refKey ) )
            {
                m_DefaultSymDefNamesCache.insert( { refKey, id } );
            }
            else if( altKey.IsEmpty() )
            {
                // Always use the empty alternate if it exists
                m_DefaultSymDefNamesCache[refKey] = id;
            }
        }
    }

    wxString refKeyToFind = aSymdefName.Lower();
    wxString altKeyToFind = aSymDefAlternate.Lower();

    if( m_SymDefNamesCache.count( { refKeyToFind, altKeyToFind } ) )
    {
        return m_SymDefNamesCache[{ refKeyToFind, altKeyToFind }];
    }
    else if( m_DefaultSymDefNamesCache.count( refKeyToFind ) )
    {
        return m_DefaultSymDefNamesCache[refKeyToFind];
    }

    return SYMDEF_ID();
}


bool CADSTAR_SCH_ARCHIVE_LOADER::isAttributeVisible( const ATTRIBUTE_ID& aCadstarAttributeID )
{
    // Use CADSTAR visibility settings to determine if an attribute is visible
    if( m_AttrColors.m_AttributeColors.find( aCadstarAttributeID ) != m_AttrColors.m_AttributeColors.end() )
        return m_AttrColors.m_AttributeColors.at( aCadstarAttributeID ).m_IsVisible;

    return false; // If there is no visibility setting, assume not displayed
}


int CADSTAR_SCH_ARCHIVE_LOADER::getLineThickness( const LINECODE_ID& aCadstarLineCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_LineCodes.find( aCadstarLineCodeID ) != m_Assignments.m_Codedefs.m_LineCodes.end(),
             schIUScale.MilsToIU( DEFAULT_WIRE_WIDTH_MILS ) );

    return getKiCadLength( m_Assignments.m_Codedefs.m_LineCodes.at( aCadstarLineCodeID ).m_Width, 6.0 );
}


LINE_STYLE CADSTAR_SCH_ARCHIVE_LOADER::getLineStyle( const LINECODE_ID& aCadstarLineCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_LineCodes.find( aCadstarLineCodeID ) != m_Assignments.m_Codedefs.m_LineCodes.end(),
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


CADSTAR_SCH_ARCHIVE_LOADER::TEXTCODE
CADSTAR_SCH_ARCHIVE_LOADER::getTextCode( const TEXTCODE_ID& aCadstarTextCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_TextCodes.find( aCadstarTextCodeID ) != m_Assignments.m_Codedefs.m_TextCodes.end(),
             TEXTCODE() );

    return m_Assignments.m_Codedefs.m_TextCodes.at( aCadstarTextCodeID );
}


int CADSTAR_SCH_ARCHIVE_LOADER::getTextHeightFromTextCode( const TEXTCODE_ID& aCadstarTextCodeID )
{
    TEXTCODE txtCode = getTextCode( aCadstarTextCodeID );

    return KiROUND( (double) getKiCadLength( txtCode.m_Height, 50.0 ) * TXT_HEIGHT_RATIO );
}


wxString CADSTAR_SCH_ARCHIVE_LOADER::getAttributeName( const ATTRIBUTE_ID& aCadstarAttributeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_AttributeNames.find( aCadstarAttributeID )
                     != m_Assignments.m_Codedefs.m_AttributeNames.end(),
             aCadstarAttributeID );

    return m_Assignments.m_Codedefs.m_AttributeNames.at( aCadstarAttributeID ).m_Name;
}


CADSTAR_SCH_ARCHIVE_LOADER::PART
CADSTAR_SCH_ARCHIVE_LOADER::getPart( const PART_ID& aCadstarPartID )
{
    wxCHECK( m_Parts.m_PartDefinitions.find( aCadstarPartID ) != m_Parts.m_PartDefinitions.end(), PART() );

    return m_Parts.m_PartDefinitions.at( aCadstarPartID );
}


CADSTAR_SCH_ARCHIVE_LOADER::ROUTECODE
CADSTAR_SCH_ARCHIVE_LOADER::getRouteCode( const ROUTECODE_ID& aCadstarRouteCodeID )
{
    wxCHECK( m_Assignments.m_Codedefs.m_RouteCodes.find( aCadstarRouteCodeID ) != m_Assignments.m_Codedefs.m_RouteCodes.end(),
             ROUTECODE() );

    return m_Assignments.m_Codedefs.m_RouteCodes.at( aCadstarRouteCodeID );
}


CADSTAR_SCH_ARCHIVE_LOADER::PART::DEFINITION::PIN
CADSTAR_SCH_ARCHIVE_LOADER::getPartDefinitionPin( const PART& aCadstarPart, const GATE_ID& aGateID,
                                                  const TERMINAL_ID& aTerminalID )
{
    for( std::pair<PART_DEFINITION_PIN_ID, PART::DEFINITION::PIN> pinPair :
         aCadstarPart.m_Definition.m_Pins )
    {
        PART::DEFINITION::PIN partPin = pinPair.second;

        if( partPin.m_TerminalGate == aGateID && partPin.m_TerminalPin == aTerminalID )
            return partPin;
    }

    return PART::DEFINITION::PIN();
}


ELECTRICAL_PINTYPE CADSTAR_SCH_ARCHIVE_LOADER::getKiCadPinType( const CADSTAR_PIN_TYPE& aPinType )
{
    switch( aPinType )
    {
    case CADSTAR_PIN_TYPE::UNCOMMITTED:        return ELECTRICAL_PINTYPE::PT_PASSIVE;
    case CADSTAR_PIN_TYPE::PIN_INPUT:          return ELECTRICAL_PINTYPE::PT_INPUT;
    case CADSTAR_PIN_TYPE::OUTPUT_OR:          return ELECTRICAL_PINTYPE::PT_OPENCOLLECTOR;
    case CADSTAR_PIN_TYPE::OUTPUT_NOT_OR:      return ELECTRICAL_PINTYPE::PT_OUTPUT;
    case CADSTAR_PIN_TYPE::OUTPUT_NOT_NORM_OR: return ELECTRICAL_PINTYPE::PT_OUTPUT;
    case CADSTAR_PIN_TYPE::POWER:              return ELECTRICAL_PINTYPE::PT_POWER_IN;
    case CADSTAR_PIN_TYPE::GROUND:             return ELECTRICAL_PINTYPE::PT_POWER_IN;
    case CADSTAR_PIN_TYPE::TRISTATE_BIDIR:     return ELECTRICAL_PINTYPE::PT_BIDI;
    case CADSTAR_PIN_TYPE::TRISTATE_INPUT:     return ELECTRICAL_PINTYPE::PT_INPUT;
    case CADSTAR_PIN_TYPE::TRISTATE_DRIVER:    return ELECTRICAL_PINTYPE::PT_OUTPUT;
    }

    return ELECTRICAL_PINTYPE::PT_UNSPECIFIED;
}

int CADSTAR_SCH_ARCHIVE_LOADER::getKiCadUnitNumberFromGate( const GATE_ID& aCadstarGateID )
{
    if( aCadstarGateID.IsEmpty() )
        return 1;

    return (int) aCadstarGateID.Upper().GetChar( 0 ) - (int) wxUniChar( 'A' ) + 1;
}


SPIN_STYLE CADSTAR_SCH_ARCHIVE_LOADER::getSpinStyle( const long long& aCadstarOrientation, bool aMirror )
{
    EDA_ANGLE  orientation = getAngle( aCadstarOrientation );
    SPIN_STYLE spinStyle   = getSpinStyle( orientation );

    if( aMirror )
    {
        spinStyle = spinStyle.RotateCCW();
        spinStyle = spinStyle.RotateCCW();
    }

    return spinStyle;
}


SPIN_STYLE CADSTAR_SCH_ARCHIVE_LOADER::getSpinStyle( const EDA_ANGLE& aOrientation )
{
    SPIN_STYLE spinStyle = SPIN_STYLE::LEFT;

    EDA_ANGLE oDeg = aOrientation;
    oDeg.Normalize180();

    if( oDeg >= -ANGLE_45 && oDeg <= ANGLE_45 )
        spinStyle = SPIN_STYLE::RIGHT;                  // 0deg
    else if( oDeg >= ANGLE_45 && oDeg <= ANGLE_135 )
        spinStyle = SPIN_STYLE::UP;                     // 90deg
    else if( oDeg >= ANGLE_135 || oDeg <= -ANGLE_135 )
        spinStyle = SPIN_STYLE::LEFT;                   // 180deg
    else
        spinStyle = SPIN_STYLE::BOTTOM;                 // 270deg

    return spinStyle;
}


CADSTAR_SCH_ARCHIVE_LOADER::ALIGNMENT
CADSTAR_SCH_ARCHIVE_LOADER::mirrorX( const ALIGNMENT& aCadstarAlignment )
{
    switch( aCadstarAlignment )
    {
    // Change left to right:
    case ALIGNMENT::NO_ALIGNMENT:
    case ALIGNMENT::BOTTOMLEFT:    return ALIGNMENT::BOTTOMRIGHT;
    case ALIGNMENT::CENTERLEFT:    return ALIGNMENT::CENTERRIGHT;
    case ALIGNMENT::TOPLEFT:       return ALIGNMENT::TOPRIGHT;

    //Change right to left:
    case ALIGNMENT::BOTTOMRIGHT:   return ALIGNMENT::BOTTOMLEFT;
    case ALIGNMENT::CENTERRIGHT:   return ALIGNMENT::CENTERLEFT;
    case ALIGNMENT::TOPRIGHT:      return ALIGNMENT::TOPLEFT;

    // Center alignment does not mirror:
    case ALIGNMENT::BOTTOMCENTER:
    case ALIGNMENT::CENTERCENTER:
    case ALIGNMENT::TOPCENTER:     return aCadstarAlignment;

    // Shouldn't be here
    default: wxFAIL_MSG( "Unknown Cadstar Alignment" ); return aCadstarAlignment;
    }
}


CADSTAR_SCH_ARCHIVE_LOADER::ALIGNMENT
CADSTAR_SCH_ARCHIVE_LOADER::rotate180( const ALIGNMENT& aCadstarAlignment )
{
    switch( aCadstarAlignment )
    {
    case ALIGNMENT::NO_ALIGNMENT:
    case ALIGNMENT::BOTTOMLEFT:    return ALIGNMENT::TOPRIGHT;
    case ALIGNMENT::BOTTOMCENTER:  return ALIGNMENT::TOPCENTER;
    case ALIGNMENT::BOTTOMRIGHT:   return ALIGNMENT::TOPLEFT;
    case ALIGNMENT::TOPLEFT:       return ALIGNMENT::BOTTOMRIGHT;
    case ALIGNMENT::TOPCENTER:     return ALIGNMENT::BOTTOMCENTER;
    case ALIGNMENT::TOPRIGHT:      return ALIGNMENT::BOTTOMLEFT;
    case ALIGNMENT::CENTERLEFT:    return ALIGNMENT::CENTERRIGHT;
    case ALIGNMENT::CENTERCENTER:  return ALIGNMENT::CENTERCENTER;
    case ALIGNMENT::CENTERRIGHT:   return ALIGNMENT::CENTERLEFT;

    // Shouldn't be here
    default: wxFAIL_MSG( "Unknown Cadstar Alignment" ); return aCadstarAlignment;
    }
}


void CADSTAR_SCH_ARCHIVE_LOADER::applyTextCodeIfExists( EDA_TEXT*          aKiCadTextItem,
                                                        const TEXTCODE_ID& aCadstarTextCodeID )
{
    // Ensure we have no Cadstar overbar characters
    wxString escapedText = HandleTextOverbar( aKiCadTextItem->GetText() );
    aKiCadTextItem->SetText( escapedText );

    if( !m_Assignments.m_Codedefs.m_TextCodes.count( aCadstarTextCodeID ) )
        return;

    TEXTCODE textCode = getTextCode( aCadstarTextCodeID );
    int      textHeight = KiROUND( (double) getKiCadLength( textCode.m_Height, 50.0 ) * TXT_HEIGHT_RATIO );
    int      textWidth = getKiCadLength( textCode.m_Width, 50.0 );

    // The width is zero for all non-cadstar fonts. Using a width equal to 2/3 the height seems
    // to work well for most fonts.
    if( textWidth == 0 )
        textWidth = getKiCadLength( 2LL * textCode.m_Height / 3LL, 50.0 );

    aKiCadTextItem->SetTextWidth( textWidth );
    aKiCadTextItem->SetTextHeight( textHeight );

#if 0
    // EEschema currently supports only normal vs bold for text thickness.
    aKiCadTextItem->SetTextThickness( getKiCadLength( textCode.LineWidth, 6.0 ) );
#endif

    // Must come after SetTextSize()
    aKiCadTextItem->SetBold( textCode.m_Font.m_Modifier1 == FONT_BOLD );
    aKiCadTextItem->SetItalic( textCode.m_Font.m_Italic );
}


void CADSTAR_SCH_ARCHIVE_LOADER::applyTextSettings( EDA_TEXT*            aKiCadTextItem,
                                                    const TEXTCODE_ID&   aCadstarTextCodeID,
                                                    const ALIGNMENT&     aCadstarAlignment,
                                                    const JUSTIFICATION& aCadstarJustification,
                                                    const long long      aCadstarOrientAngle,
                                                    bool                 aMirrored )
{
    applyTextCodeIfExists( aKiCadTextItem, aCadstarTextCodeID );
    aKiCadTextItem->SetTextAngle( getAngle( aCadstarOrientAngle ) );

    // Justification ignored for now as not supported in Eeschema, but leaving this code in
    // place for future upgrades.
    // TODO update this when Eeschema supports justification independent of anchor position.
    ALIGNMENT textAlignment = aCadstarAlignment;

    // KiCad mirrors the justification and alignment when the symbol is mirrored but CADSTAR
    // specifies it post-mirroring. In contrast, if the text item itself is mirrored (not
    // supported in KiCad), CADSTAR specifies the alignment and justification pre-mirroring
    if( aMirrored )
        textAlignment = mirrorX( aCadstarAlignment );

    auto setAlignment =
            [&]( EDA_TEXT* aText, ALIGNMENT aAlignment )
            {
                switch( aAlignment )
                {
                case ALIGNMENT::NO_ALIGNMENT: // Bottom left of the first line
                    //No exact KiCad equivalent, so lets move the position of the text
                    FixTextPositionNoAlignment( aText );
                    KI_FALLTHROUGH;
                case ALIGNMENT::BOTTOMLEFT:
                    aText->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
                    aText->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
                    break;

                case ALIGNMENT::BOTTOMCENTER:
                    aText->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
                    aText->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
                    break;

                case ALIGNMENT::BOTTOMRIGHT:
                    aText->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
                    aText->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
                    break;

                case ALIGNMENT::CENTERLEFT:
                    aText->SetVertJustify( GR_TEXT_V_ALIGN_CENTER );
                    aText->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
                    break;

                case ALIGNMENT::CENTERCENTER:
                    aText->SetVertJustify( GR_TEXT_V_ALIGN_CENTER );
                    aText->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
                    break;

                case ALIGNMENT::CENTERRIGHT:
                    aText->SetVertJustify( GR_TEXT_V_ALIGN_CENTER );
                    aText->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
                    break;

                case ALIGNMENT::TOPLEFT:
                    aText->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
                    aText->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
                    break;

                case ALIGNMENT::TOPCENTER:
                    aText->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
                    aText->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
                    break;

                case ALIGNMENT::TOPRIGHT:
                    aText->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
                    aText->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
                    break;
                }
            };

    SPIN_STYLE spin = getSpinStyle( aCadstarOrientAngle, aMirrored );
    EDA_ITEM*  textEdaItem = dynamic_cast<EDA_ITEM*>( aKiCadTextItem );
    wxCHECK( textEdaItem, /* void */ ); // ensure this is a EDA_ITEM

    if( textEdaItem->Type() == SCH_FIELD_T )
    {
        // Spin style not used. All text justifications are permitted. However, only orientations
        // of 0 deg or 90 deg are supported
        EDA_ANGLE angle = aKiCadTextItem->GetTextAngle();
        angle.Normalize();

        int quadrant = KiROUND( angle.AsDegrees() / 90.0 );
        quadrant %= 4;

        switch( quadrant )
        {
        case 0:
            angle = ANGLE_HORIZONTAL;
            break;
        case 1:
            angle = ANGLE_VERTICAL;
            break;
        case 2:
            angle = ANGLE_HORIZONTAL;
            textAlignment = rotate180( textAlignment );
            break;
        case 3:
            angle = ANGLE_VERTICAL;
            textAlignment = rotate180( textAlignment );
            break;
        default:
            wxFAIL_MSG( "Unknown Quadrant" );
        }

        aKiCadTextItem->SetTextAngle( angle );
        setAlignment( aKiCadTextItem, textAlignment );
    }
    else if( textEdaItem->Type() == SCH_TEXT_T )
    {
        // Note spin style in a SCH_TEXT results in a vertical alignment GR_TEXT_V_ALIGN_BOTTOM
        // so need to adjust the location of the text element based on Cadstar's original text
        // alignment (anchor position).
        setAlignment( aKiCadTextItem, textAlignment );
        BOX2I    bb = textEdaItem->GetBoundingBox();
        int      off = static_cast<SCH_TEXT*>( aKiCadTextItem )->GetTextOffset();
        VECTOR2I pos;

        // Change the anchor point of the text item to make it match the same bounding box
        // And correct the error introduced by the text offsetting in KiCad
        switch( spin )
        {
        case SPIN_STYLE::BOTTOM: pos = { bb.GetRight() - off, bb.GetTop()          }; break;
        case SPIN_STYLE::UP:     pos = { bb.GetRight() - off, bb.GetBottom()       }; break;
        case SPIN_STYLE::LEFT:   pos = { bb.GetRight()      , bb.GetBottom() + off }; break;
        case SPIN_STYLE::RIGHT:  pos = { bb.GetLeft()       , bb.GetBottom() + off }; break;
        default:                 wxFAIL_MSG( "Unexpected Spin Style" );               break;
        }

        aKiCadTextItem->SetTextPos( pos );

        switch( spin )
        {
        case SPIN_STYLE::RIGHT:            // Horiz Normal Orientation
            aKiCadTextItem->SetTextAngle( ANGLE_HORIZONTAL );
            aKiCadTextItem->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
            break;

        case SPIN_STYLE::UP:               // Vert Orientation UP
            aKiCadTextItem->SetTextAngle( ANGLE_VERTICAL );
            aKiCadTextItem->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
            break;

        case SPIN_STYLE::LEFT:             // Horiz Orientation - Right justified
            aKiCadTextItem->SetTextAngle( ANGLE_HORIZONTAL );
            aKiCadTextItem->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
            break;

        case SPIN_STYLE::BOTTOM:           //  Vert Orientation BOTTOM
            aKiCadTextItem->SetTextAngle( ANGLE_VERTICAL );
            aKiCadTextItem->SetHorizJustify( GR_TEXT_H_ALIGN_RIGHT );
            break;

        default:
            wxFAIL_MSG( "Unexpected Spin Style" );
            break;
        }

        aKiCadTextItem->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
    }
    else if( SCH_LABEL_BASE* label = dynamic_cast<SCH_LABEL_BASE*>( aKiCadTextItem ) )
    {
        // We don't want to change position of net labels as that would break connectivity
        label->SetSpinStyle( spin );
    }
    else
    {
        wxFAIL_MSG( "Unexpected item type" );
    }
}


SCH_TEXT* CADSTAR_SCH_ARCHIVE_LOADER::getKiCadSchText( const TEXT& aCadstarTextElement )
{
    SCH_TEXT* kiTxt = new SCH_TEXT();

    kiTxt->SetParent( m_schematic ); // set to the schematic for now to avoid asserts
    kiTxt->SetPosition( getKiCadPoint( aCadstarTextElement.m_Position ) );
    kiTxt->SetText( aCadstarTextElement.m_Text );

    applyTextSettings( kiTxt, aCadstarTextElement.m_TextCodeID, aCadstarTextElement.m_Alignment,
                       aCadstarTextElement.m_Justification, aCadstarTextElement.m_OrientAngle,
                       aCadstarTextElement.m_Mirror );

    return kiTxt;
}


LIB_SYMBOL* CADSTAR_SCH_ARCHIVE_LOADER::getScaledLibPart( const LIB_SYMBOL* aSymbol,
                                                          long long aScalingFactorNumerator,
                                                          long long aScalingFactorDenominator )
{
    LIB_SYMBOL* retval = new LIB_SYMBOL( *aSymbol );

    if( aScalingFactorNumerator == aScalingFactorDenominator )
        return retval; // 1:1 scale, nothing to do

    auto scaleLen =
        [&]( int aLength ) -> int
        {
            return( aLength * aScalingFactorNumerator ) / aScalingFactorDenominator;
        };

    auto scalePt =
        [&]( VECTOR2I aCoord ) -> VECTOR2I
        {
            return VECTOR2I( scaleLen( aCoord.x ), scaleLen( aCoord.y ) );
        };

    auto scaleSize =
        [&]( VECTOR2I aSize ) -> VECTOR2I
        {
            return VECTOR2I( scaleLen( aSize.x ), scaleLen( aSize.y ) );
        };

    LIB_ITEMS_CONTAINER& items = retval->GetDrawItems();

    for( SCH_ITEM& item : items )
    {
        switch( item.Type() )
        {
        case KICAD_T::SCH_SHAPE_T:
        {
            SCH_SHAPE& shape = static_cast<SCH_SHAPE&>( item );

            if( shape.GetShape() == SHAPE_T::ARC )
            {
                shape.SetPosition( scalePt( shape.GetPosition() ) );
                shape.SetStart( scalePt( shape.GetStart() ) );
                shape.SetEnd( scalePt( shape.GetEnd() ) );
            }
            else if( shape.GetShape() == SHAPE_T::POLY && !shape.GetPolyShape().IsEmpty() )
            {
                SHAPE_LINE_CHAIN& poly = shape.GetPolyShape().Outline( 0 );

                for( int ii = 0; ii < (int) poly.GetPointCount(); ++ii )
                    poly.SetPoint( ii, scalePt( poly.CPoint( ii ) ) );
            }

            break;
        }

        case KICAD_T::SCH_PIN_T:
        {
            SCH_PIN& pin = static_cast<SCH_PIN&>( item );

            pin.SetPosition( scalePt( pin.GetPosition() ) );
            pin.SetLength( scaleLen( pin.GetLength() ) );
            break;
        }

        case KICAD_T::SCH_TEXT_T:
        {
            SCH_TEXT& txt = static_cast<SCH_TEXT&>( item );

            txt.SetPosition( scalePt( txt.GetPosition() ) );
            txt.SetTextSize( scaleSize( txt.GetTextSize() ) );
            break;
        }

        default:
            break;
        }
    }

    return retval;
}


void CADSTAR_SCH_ARCHIVE_LOADER::fixUpLibraryPins( LIB_SYMBOL* aSymbolToFix, int aGateNumber )
{
    auto compLambda =
            []( const VECTOR2I& aA, const VECTOR2I& aB )
            {
                return LexicographicalCompare( aA, aB ) < 0;
            };

    // Store a list of vertical or horizontal segments in the symbol
    // Note: Need the custom comparison function to ensure the map is sorted correctly
    std::map<VECTOR2I, SHAPE_LINE_CHAIN, decltype( compLambda )> uniqueSegments( compLambda );

    LIB_ITEMS_CONTAINER::ITERATOR shapeIt = aSymbolToFix->GetDrawItems().begin( SCH_SHAPE_T );

    for( ; shapeIt != aSymbolToFix->GetDrawItems().end( SCH_SHAPE_T ); ++shapeIt )
    {
        SCH_SHAPE& shape = static_cast<SCH_SHAPE&>( *shapeIt );

        if( aGateNumber > 0 && shape.GetUnit() != aGateNumber )
            continue;

        if( shape.GetShape() != SHAPE_T::POLY )
            continue;

        SHAPE_LINE_CHAIN poly = shape.GetPolyShape().Outline( 0 );

        if( poly.GetPointCount() == 2 )
        {
            VECTOR2I pt0 = poly.CPoint( 0 );
            VECTOR2I pt1 = poly.CPoint( 1 );

            if( pt0 != pt1 && uniqueSegments.count( pt0 ) == 0 && uniqueSegments.count( pt1 ) == 0 )
            {
                // we are only interested in vertical or horizontal segments
                if( pt0.x == pt1.x || pt0.y == pt1.y )
                {
                    uniqueSegments.insert( { pt0, poly } );
                    uniqueSegments.insert( { pt1, poly } );
                }
            }
        }
    }

    for( SCH_PIN* pin : aSymbolToFix->GetGraphicalPins( aGateNumber, 0 ) )
    {
        auto setPinOrientation =
                [&]( const EDA_ANGLE& aAngle )
                {
                    EDA_ANGLE angle( aAngle );
                    angle.Normalize180();

                    if( angle >= -ANGLE_45 && angle <= ANGLE_45 )
                        pin->SetOrientation( PIN_ORIENTATION::PIN_RIGHT ); // 0 degrees
                    else if( angle >= ANGLE_45 && angle <= ANGLE_135 )
                        pin->SetOrientation( PIN_ORIENTATION::PIN_UP ); // 90 degrees
                    else if( angle >= ANGLE_135 || angle <= -ANGLE_135 )
                        pin->SetOrientation( PIN_ORIENTATION::PIN_LEFT ); // 180 degrees
                    else
                        pin->SetOrientation( PIN_ORIENTATION::PIN_DOWN ); // -90 degrees
                };

        if( uniqueSegments.count( pin->GetPosition() ) )
        {
            SHAPE_LINE_CHAIN& poly = uniqueSegments.at( pin->GetPosition() );

            VECTOR2I otherPt = poly.CPoint( 0 );

            if( otherPt == pin->GetPosition() )
                otherPt = poly.CPoint( 1 );

            VECTOR2I vec( otherPt - pin->GetPosition() );

            pin->SetLength( vec.EuclideanNorm() );
            setPinOrientation( EDA_ANGLE( vec ) );
        }
    }
}


std::pair<VECTOR2I, VECTOR2I>
CADSTAR_SCH_ARCHIVE_LOADER::getFigureExtentsKiCad( const FIGURE& aCadstarFigure )
{
    VECTOR2I upperLeft( m_Assignments.m_Settings.m_DesignLimit.x, 0 );
    VECTOR2I lowerRight( 0, m_Assignments.m_Settings.m_DesignLimit.y );

    for( const VERTEX& v : aCadstarFigure.m_Shape.m_Vertices )
    {
        if( upperLeft.x > v.m_End.x )
            upperLeft.x = v.m_End.x;

        if( upperLeft.y < v.m_End.y )
            upperLeft.y = v.m_End.y;

        if( lowerRight.x < v.m_End.x )
            lowerRight.x = v.m_End.x;

        if( lowerRight.y > v.m_End.y )
            lowerRight.y = v.m_End.y;
    }

    for( CUTOUT cutout : aCadstarFigure.m_Shape.m_Cutouts )
    {
        for( const VERTEX& v : aCadstarFigure.m_Shape.m_Vertices )
        {
            if( upperLeft.x > v.m_End.x )
                upperLeft.x = v.m_End.x;

            if( upperLeft.y < v.m_End.y )
                upperLeft.y = v.m_End.y;

            if( lowerRight.x < v.m_End.x )
                lowerRight.x = v.m_End.x;

            if( lowerRight.y > v.m_End.y )
                lowerRight.y = v.m_End.y;
        }
    }

    VECTOR2I upperLeftKiCad = getKiCadPoint( upperLeft );
    VECTOR2I lowerRightKiCad = getKiCadPoint( lowerRight );

    VECTOR2I size = lowerRightKiCad - upperLeftKiCad;

    return { upperLeftKiCad, VECTOR2I( abs( size.x ), abs( size.y ) ) };
}


VECTOR2I CADSTAR_SCH_ARCHIVE_LOADER::getKiCadPoint( const VECTOR2I& aCadstarPoint )
{
    VECTOR2I retval;

    retval.x = getKiCadOffset( aCadstarPoint.x - m_designCenter.x );
    retval.y = -getKiCadOffset( aCadstarPoint.y - m_designCenter.y );

    return retval;
}


VECTOR2I CADSTAR_SCH_ARCHIVE_LOADER::getKiCadLibraryPoint( const VECTOR2I& aCadstarPoint,
                                                           const VECTOR2I& aCadstarCentre )
{
    VECTOR2I retval;

    retval.x = getKiCadOffset( aCadstarPoint.x - aCadstarCentre.x );
    retval.y = -getKiCadOffset( aCadstarPoint.y - aCadstarCentre.y );

    return retval;
}


VECTOR2I CADSTAR_SCH_ARCHIVE_LOADER::applyTransform( const VECTOR2I& aPoint,
                                                     const VECTOR2I& aMoveVector,
                                                     const EDA_ANGLE& aRotation,
                                                     const double& aScalingFactor,
                                                     const VECTOR2I& aTransformCentre,
                                                     const bool& aMirrorInvert )
{
    VECTOR2I retVal = aPoint;

    if( aScalingFactor != 1.0 )
    {
        //scale point
        retVal -= aTransformCentre;
        retVal.x = KiROUND( retVal.x * aScalingFactor );
        retVal.y = KiROUND( retVal.y * aScalingFactor );
        retVal += aTransformCentre;
    }

    if( aMirrorInvert )
        MIRROR( retVal.x, aTransformCentre.x );

    if( !aRotation.IsZero() )
        RotatePoint( retVal, aTransformCentre, aRotation );

    if( aMoveVector != VECTOR2I{ 0, 0 } )
        retVal += aMoveVector;

    return retVal;
}


double CADSTAR_SCH_ARCHIVE_LOADER::getPolarRadius( const VECTOR2I& aPoint )
{
    return sqrt( ( (double) aPoint.x * (double) aPoint.x )
                 + ( (double) aPoint.y * (double) aPoint.y ) );
}
