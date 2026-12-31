/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2012 CERN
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

#include <wx/dir.h>
#include <wx/ffile.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/mstream.h>

#include <board.h>
#include <board_design_settings.h>
#include <callback_gal.h>
#include <component_classes/component_class.h>
#include <confirm.h>
#include <core/leak_at_exit.h>
#include <convert_basic_shapes_to_polygon.h> // for enum RECT_CHAMFER_POSITIONS definition
#include <fmt/format.h>
#include <font/fontconfig.h>
#include <footprint.h>
#include <gestfich.h>
#include <io/kicad/kicad_io_utils.h>
#include <kiface_base.h>
#include <kiplatform/io.h>
#include <layer_range.h>
#include <macros.h>
#include <pad.h>
#include <pcb_dimension.h>
#include <pcb_generator.h>
#include <pcb_grid_item.h>
#include <pcb_group.h>
#include <constraints/pcb_constraint.h>
#include <pcb_io/kicad_sexpr/pcb_io_kicad_sexpr.h>
#include <pcb_3d_body.h>
#include <pcb_io/kicad_sexpr/pcb_io_kicad_sexpr_parser.h>
#include <pcb_point.h>
#include <pcb_reference_image.h>
#include <pcb_barcode.h>
#include <pcb_shape.h>
#include <pcb_drill_chart.h>
#include <pcb_drill_map.h>
#include <pcb_table.h>
#include <pcb_tablecell.h>
#include <pcb_target.h>
#include <pcb_text.h>
#include <pcb_textbox.h>
#include <pcb_track.h>
#include <pcbnew_settings.h>
#include <pgm_base.h>
#include <progress_reporter.h>
#include <reporter.h>
#include <string_utils.h>
#include <trace_helpers.h>
#include <wildcards_and_files_ext.h>
#include <zone.h>

#include <build_version.h>
#include <filter_reader.h>
#include <ctl_flags.h>


using namespace PCB_KEYS_T;


FP_CACHE_ENTRY::FP_CACHE_ENTRY( FOOTPRINT* aFootprint, const WX_FILENAME& aFileName ) :
        m_filename( aFileName ),
        m_footprint( aFootprint )
{ }


FP_CACHE::FP_CACHE( PCB_IO_KICAD_SEXPR* aOwner, const wxString& aLibraryPath )
{
    m_owner = aOwner;
    m_lib_raw_path = aLibraryPath;
    m_lib_path.SetPath( aLibraryPath );
    m_cache_timestamp = 0;
    m_cache_dirty = true;
}


void FP_CACHE::Save( FOOTPRINT* aFootprintFilter )
{
    m_cache_timestamp = 0;

    if( !m_lib_path.DirExists() && !m_lib_path.Mkdir( wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) )
        THROW_IO_ERRORF( _( "Cannot create footprint library '%s'." ), m_lib_raw_path );

    if( !m_lib_path.IsDirWritable() )
        THROW_IO_ERRORF( _( "Footprint library '%s' is read only." ), m_lib_raw_path );

    for( auto it = m_footprints.begin(); it != m_footprints.end(); ++it )
    {
        FP_CACHE_ENTRY*             fpCacheEntry = it->second;
        std::unique_ptr<FOOTPRINT>& footprint = fpCacheEntry->GetFootprint();

        if( aFootprintFilter && footprint.get() != aFootprintFilter )
            continue;

        WX_FILENAME fn = fpCacheEntry->GetFileName();
        wxString    fileName = fn.GetFullPath();

        // Allow file output stream to go out of scope to close the file stream before
        // renaming the file.
        {
            wxLogTrace( traceKicadPcbPlugin, wxT( "Writing library file '%s'." ), fileName );

            PRETTIFIED_FILE_OUTPUTFORMATTER formatter( fileName );

            m_owner->SetOutputFormatter( &formatter );

            m_owner->FormatFootprintLibFile( footprint.get() );
            formatter.Finish();
        }

        m_cache_timestamp += fn.GetTimestamp();
    }

    if( m_lib_path.IsFileReadable() && m_lib_path.GetModificationTime().IsValid() )
        m_cache_timestamp += m_lib_path.GetModificationTime().GetValue().GetValue();

    // If we've saved the full cache, we clear the dirty flag.
    if( !aFootprintFilter )
        m_cache_dirty = false;
}


void FP_CACHE::Load()
{
    m_cache_dirty = false;
    m_cache_timestamp = 0;

    wxDir dir( m_lib_raw_path );

    if( !dir.IsOpened() )
        THROW_IO_ERRORF( _( "Footprint library '%s' not found." ), m_lib_raw_path );

    wxString fullName;
    wxString fileSpec = wxT( "*." ) + wxString( FILEEXT::KiCadFootprintFileExtension );

    // wxFileName construction is egregiously slow.  Construct it once and just swap out
    // the filename thereafter.
    WX_FILENAME fn( m_lib_raw_path, wxT( "dummyName" ) );

    if( dir.GetFirst( &fullName, fileSpec ) )
    {
        wxString cacheError;

        do
        {
            // A library of thousands of files would otherwise hold up an abort, such as on quit
            if( m_owner->m_loadCancelled.load() )
            {
                // Left empty and dirty so the next validation reads the whole library again
                m_footprints.clear();
                m_cache_dirty = true;
                THROW_IO_ERRORF( _( "Loading footprint library '%s' was cancelled." ), m_lib_raw_path );
            }

            if( m_owner->m_progressReporter && !m_owner->m_progressReporter->KeepRefreshing() )
            {
                m_footprints.clear();
                m_cache_dirty = true;
                THROW_IO_CANCELLED();
            }

            fn.SetFullName( fullName );

            // Queue I/O errors so only files that fail to parse don't get loaded.
            try
            {
                boost::ptr_map<wxString, FP_CACHE_ENTRY> tmp;
                FILE_LINE_READER reader( fn.GetFullPath() );
                PCB_IO_KICAD_SEXPR_PARSER parser( &reader, nullptr, nullptr );

                parser.ParseFootprintLib( tmp );
                wxString fpName = fn.GetName();

                if( tmp.empty() )
                    THROW_IO_ERROR( wxEmptyString );   // caught locally, just below...

                // The parser's entry has no file name, and saving uses the one cached here
                FOOTPRINT* footprint = tmp.release( tmp.begin() )->GetFootprint().release();

                footprint->SetFPID( LIB_ID( wxEmptyString, fpName ) );
                m_footprints.insert( fpName, new FP_CACHE_ENTRY( footprint, fn ) );

                // A warning leaves the footprint usable, and libraries load on worker threads that have no one to
                // show a message to, so it is only traced
                for( const wxString& warning : parser.GetParseWarnings() )
                {
                    wxLogTrace( traceKicadPcbPlugin, wxT( "Warning in file '%s': %s" ), fn.GetFullPath(), warning );
                }
            }
            catch( const IO_ERROR& ioe )
            {
                if( !cacheError.IsEmpty() )
                    cacheError += wxT( "\n\n" );

                cacheError += wxString::Format( _( "Unable to read file '%s'" ) + '\n',
                                                fn.GetFullPath() );
                cacheError += ioe.What();
            }
        } while( dir.GetNext( &fullName ) );

        m_cache_timestamp = GetTimestamp( m_lib_raw_path );

        if( !cacheError.IsEmpty() )
            THROW_IO_ERROR( cacheError );
    }
}


void FP_CACHE::Remove( const wxString& aFootprintName )
{
    auto it = m_footprints.find( aFootprintName );

    if( it == m_footprints.end() )
    {
        THROW_IO_ERRORF( _( "Library '%s' has no footprint '%s'." ),
                         m_lib_raw_path,
                         aFootprintName );
    }

    // Remove the footprint from the cache and delete the footprint file from the library.
    wxString fullPath = it->second->GetFileName().GetFullPath();
    m_footprints.erase( aFootprintName );
    wxRemoveFile( fullPath );
}


bool FP_CACHE::IsPath( const wxString& aPath ) const
{
    return aPath == m_lib_raw_path;
}


void FP_CACHE::SetPath( const wxString& aPath )
{
    m_lib_raw_path = aPath;
    m_lib_path.SetPath( aPath );


    for( const auto& footprint : GetFootprints() )
        footprint.second->SetFilePath( aPath );
}


bool FP_CACHE::IsModified()
{
    m_cache_dirty = m_cache_dirty || GetTimestamp( m_lib_path.GetFullPath() ) != m_cache_timestamp;

    return m_cache_dirty;
}


long long FP_CACHE::GetTimestamp( const wxString& aLibPath )
{
    wxString fileSpec = wxT( "*." ) + wxString( FILEEXT::KiCadFootprintFileExtension );

    return KIPLATFORM::IO::TimestampDir( aLibPath, fileSpec );
}


bool PCB_IO_KICAD_SEXPR::CanReadBoard( const wxString& aFileName ) const
{
    if( !PCB_IO::CanReadBoard( aFileName ) )
        return false;

    try
    {
        FILE_LINE_READER reader( aFileName );
        PCB_IO_KICAD_SEXPR_PARSER       parser( &reader, nullptr, m_queryUserCallback );

        return parser.IsValidBoardHeader();
    }
    catch( const IO_ERROR& )
    {
    }

    return false;
}


void PCB_IO_KICAD_SEXPR::SaveBoard( const wxString& aFileName, BOARD& aBoard,
                                    const std::map<std::string, UTF8>* aProperties )
{
    wxString sanityResult = aBoard.GroupsSanityCheck();

    if( sanityResult != wxEmptyString && m_queryUserCallback )
    {
        if( !m_queryUserCallback(
                    _( "Internal Group Data Error" ), wxICON_ERROR,
                    wxString::Format( _( "Please report this bug.  Error validating group "
                                         "structure: %s\n\nSave anyway?" ), sanityResult ),
                    _( "Save Anyway" ) ) )
        {
            return;
        }
    }

    PRETTIFIED_FILE_OUTPUTFORMATTER formatter( aFileName );
    FormatBoardToFormatter( &formatter, &aBoard, aProperties );
    formatter.Finish();
}


void PCB_IO_KICAD_SEXPR::FormatBoardToFormatter( OUTPUTFORMATTER* aOut, BOARD* aBoard,
                                                  const std::map<std::string, UTF8>* aProperties )
{
    init( aProperties );

    m_board = aBoard;       // after init()

    // If the user wants fonts embedded, make sure that they are added to the board.  Otherwise,
    // remove any fonts that were previously embedded.
    if( m_board->GetAreFontsEmbedded() )
        m_board->EmbedFonts();
    else
        m_board->GetEmbeddedFiles()->ClearEmbeddedFonts();

    m_out = aOut;

    m_out->Print( "(kicad_pcb (version %d) (generator \"pcbnew\") (generator_version %s)", SEXPR_BOARD_FILE_VERSION,
                  m_out->Quotew( GetMajorMinorVersion() ).c_str() );

    Format( aBoard );

    m_out->Print( ")" );

    m_out = nullptr;
}


BOARD_ITEM* PCB_IO_KICAD_SEXPR::Parse( const wxString& aClipboardSourceInput )
{
    std::string input = TO_UTF8( aClipboardSourceInput );

    STRING_LINE_READER reader( input, wxT( "clipboard" ) );
    PCB_IO_KICAD_SEXPR_PARSER         parser( &reader, nullptr, m_queryUserCallback );

    try
    {
        return parser.Parse();
    }
    catch( const PARSE_ERROR& parse_error )
    {
        if( parser.IsTooRecent() )
            throw FUTURE_FORMAT_ERROR( parse_error, parser.GetRequiredVersion() );
        else
            throw;
    }
}


void PCB_IO_KICAD_SEXPR::SyncEmbeddedFonts( FOOTPRINT* aFootprint )
{
    // If we've requested to embed the fonts in the footprint, do so.  Otherwise, clear the
    // embedded fonts from the footprint.  Embedded fonts will be used if available.
    if( aFootprint->GetAreFontsEmbedded() )
        aFootprint->EmbedFonts();
    else
        aFootprint->GetEmbeddedFiles()->ClearEmbeddedFonts();
}


void PCB_IO_KICAD_SEXPR::FormatFootprintLibFile( FOOTPRINT* aFootprint ) const
{
    SyncEmbeddedFonts( aFootprint );

    formatInitialComments( aFootprint );

    m_out->Print( "(kicad_footprint_lib (version %d) (generator \"kicad_footprint_editor\")"
                  " (generator_version \"%s\")\n",
                  SEXPR_FOOTPRINT_LIB_FILE_VERSION,
                  GetMajorMinorVersion().c_str().AsChar() );
    format( aFootprint, true );
    m_out->Print( ")\n" );
}


void PCB_IO_KICAD_SEXPR::Format( const BOARD_ITEM* aItem ) const
{
    switch( aItem->Type() )
    {
    case PCB_T:
        format( static_cast<const BOARD*>( aItem ) );
        break;

    case PCB_DIM_ALIGNED_T:
    case PCB_DIM_CENTER_T:
    case PCB_DIM_RADIAL_T:
    case PCB_DIM_ORTHOGONAL_T:
    case PCB_DIM_LEADER_T:
        format( static_cast<const PCB_DIMENSION_BASE*>( aItem ) );
        break;

    case PCB_SHAPE_T:
        format( static_cast<const PCB_SHAPE*>( aItem ) );
        break;

    case PCB_REFERENCE_IMAGE_T:
        format( static_cast<const PCB_REFERENCE_IMAGE*>( aItem ) );
        break;

    case PCB_POINT_T:
        format( static_cast<const PCB_POINT*>( aItem ) );
        break;

    case PCB_TARGET_T:
        format( static_cast<const PCB_TARGET*>( aItem ) );
        break;

    case PCB_GRID_ITEM_T:
        format( static_cast<const PCB_GRID_ITEM*>( aItem ) );
        break;

    case PCB_FOOTPRINT_T:
        format( static_cast<const FOOTPRINT*>( aItem ) );
        break;

    case PCB_PAD_T:
        format( static_cast<const PAD*>( aItem ) );
        break;

    case PCB_FIELD_T:
        // Handled in the footprint formatter when properties are formatted
        break;

    case PCB_TEXT_T:
        format( static_cast<const PCB_TEXT*>( aItem ) );
        break;

    case PCB_TEXTBOX_T:
        format( static_cast<const PCB_TEXTBOX*>( aItem ) );
        break;

    case PCB_BARCODE_T:
        format( static_cast<const PCB_BARCODE*>( aItem ) );
        break;

    case PCB_TABLE_T:
        format( static_cast<const PCB_TABLE*>( aItem ) );
        break;

    case PCB_DRILL_CHART_T:
    case PCB_STACKUP_TABLE_T:
        format( static_cast<const PCB_GENERATED_TABLE*>( aItem ) );
        break;

    case PCB_DRILL_MAP_T:
        format( static_cast<const PCB_DRILL_MAP*>( aItem ) );
        break;

    case PCB_GROUP_T:
        format( static_cast<const PCB_GROUP*>( aItem ) );
        break;

    case PCB_GENERATOR_T:
        format( static_cast<const PCB_GENERATOR*>( aItem ) );
        break;

    case PCB_CONSTRAINT_T:
        format( static_cast<const PCB_CONSTRAINT*>( aItem ) );
        break;

    case PCB_TRACE_T:
    case PCB_ARC_T:
    case PCB_VIA_T:
        format( static_cast<const PCB_TRACK*>( aItem ) );
        break;

    case PCB_ZONE_T:
        format( static_cast<const ZONE*>( aItem ) );
        break;

    default:
        wxFAIL_MSG( wxT( "Cannot format item " ) + aItem->GetClass() );
    }
}


std::string formatInternalUnits( const int aValue, const EDA_DATA_TYPE aDataType = EDA_DATA_TYPE::DISTANCE )
{
    return EDA_UNIT_UTILS::FormatInternalUnits( pcbIUScale, aValue, aDataType );
}


std::string formatInternalUnits( const VECTOR2I& aCoord )
{
    return EDA_UNIT_UTILS::FormatInternalUnits( pcbIUScale, aCoord );
}


std::string formatInternalUnits( const VECTOR2I& aCoord, const FOOTPRINT* aParentFP )
{
    if( aParentFP )
    {
        return formatInternalUnits( aParentFP->GetTransform().InverseApply( aCoord ) );
    }

    return formatInternalUnits( aCoord );
}


static VECTOR2I unbakeSize( const VECTOR2I& aSize, const FOOTPRINT* aParentFP )
{
    if( !aParentFP )
        return aSize;

    const TRANSFORM_TRS& xform = aParentFP->GetTransform();
    return { KiROUND( aSize.x / xform.GetScaleX() ), KiROUND( aSize.y / xform.GetScaleY() ) };
}


static VECTOR2I unbakeSizeUniform( const VECTOR2I& aSize, const FOOTPRINT* aParentFP )
{
    if( !aParentFP )
        return aSize;

    const TRANSFORM_TRS& xform = aParentFP->GetTransform();
    double               avg = ( xform.GetScaleX() + xform.GetScaleY() ) * 0.5;
    return { KiROUND( aSize.x / avg ), KiROUND( aSize.y / avg ) };
}


static int unbakeLinear( int aValue, const FOOTPRINT* aParentFP )
{
    if( !aParentFP )
        return aValue;

    const TRANSFORM_TRS& xform = aParentFP->GetTransform();
    double               avg = ( xform.GetScaleX() + xform.GetScaleY() ) * 0.5;
    return KiROUND( aValue / avg );
}


void PCB_IO_KICAD_SEXPR::formatLayer( PCB_LAYER_ID aLayer, bool aIsKnockout ) const
{
    m_out->Print( "(layer %s %s)",
                  m_out->Quotew( LSET::Name( aLayer ) ).c_str(),
                  aIsKnockout ? "knockout" : "" );
}


void PCB_IO_KICAD_SEXPR::formatPolyPts( const SHAPE_LINE_CHAIN& outline,
                                        const FOOTPRINT* aParentFP ) const
{
    m_out->Print( "(pts" );

    for( int ii = 0; ii < outline.PointCount();  ++ii )
    {
        int ind = outline.ArcIndex( ii );

        if( ind < 0 )
        {
            m_out->Print( "(xy %s)",
                          formatInternalUnits( outline.CPoint( ii ), aParentFP ).c_str() );
        }
        else
        {
            const SHAPE_ARC& arc = outline.Arc( ind );
            m_out->Print( "(arc (start %s) (mid %s) (end %s))",
                          formatInternalUnits( arc.GetP0(), aParentFP ).c_str(),
                          formatInternalUnits( arc.GetArcMid(), aParentFP ).c_str(),
                          formatInternalUnits( arc.GetP1(), aParentFP ).c_str() );

            do
            {
                ++ii;
            } while( ii < outline.PointCount() && outline.ArcIndex( ii ) == ind );

            --ii;
        }
    }

    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::formatRenderCache( const EDA_TEXT* aText ) const
{
    wxString resolvedText( aText->GetShownText( FOR_CANVAS ) );
    std::vector<std::unique_ptr<KIFONT::GLYPH>>* cache = aText->GetRenderCache( aText->GetFont(),
                                                                                resolvedText );

    m_out->Print( "(render_cache %s %s",
                  m_out->Quotew( resolvedText ).c_str(),
                  EDA_UNIT_UTILS::FormatAngle( aText->GetDrawRotation() ).c_str() );

    KIGFX::GAL_DISPLAY_OPTIONS empty_opts;

    CALLBACK_GAL callback_gal( empty_opts,
            // Polygon callback
            [&]( const SHAPE_LINE_CHAIN& aPoly )
            {
                m_out->Print( "(polygon" );
                formatPolyPts( aPoly );
                m_out->Print( ")" );
            } );

    callback_gal.SetLineWidth( aText->GetTextThickness() );
    callback_gal.DrawGlyphs( *cache );

    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::formatSetup( const BOARD* aBoard ) const
{
    // Setup
    m_out->Print( "(setup" );

    // Save the board physical stackup structure
    const BOARD_DESIGN_SETTINGS& bds = aBoard->GetDesignSettings();
    const BOARD_STACKUP&         stackup = bds.GetStackupDescriptor();

    if( bds.m_HasStackup )
        stackup.FormatBoardStackup( m_out, aBoard );

    m_out->Print( "(pad_to_mask_clearance %s)", formatInternalUnits( bds.m_SolderMaskExpansion ).c_str() );

    if( bds.m_SolderMaskMinWidth )
        m_out->Print( "(solder_mask_min_width %s)", formatInternalUnits( bds.m_SolderMaskMinWidth ).c_str() );

    if( bds.m_SolderPasteMargin != 0 )
        m_out->Print( "(pad_to_paste_clearance %s)", formatInternalUnits( bds.m_SolderPasteMargin ).c_str() );

    if( bds.m_SolderPasteMarginRatio != 0 )
        m_out->Print( "(pad_to_paste_clearance_ratio %s)", FormatDouble2Str( bds.m_SolderPasteMarginRatio ).c_str() );

    KICAD_FORMAT::FormatBool( m_out, "allow_soldermask_bridges_in_footprints", bds.m_AllowSoldermaskBridgesInFPs );

    m_out->Print( 0, " (tenting " );
    KICAD_FORMAT::FormatBool( m_out, "front", bds.m_TentViasFront );
    KICAD_FORMAT::FormatBool( m_out, "back", bds.m_TentViasBack );
    m_out->Print( 0, ")" );

    m_out->Print( 0, " (covering " );
    KICAD_FORMAT::FormatBool( m_out, "front", bds.m_CoverViasFront );
    KICAD_FORMAT::FormatBool( m_out, "back", bds.m_CoverViasBack );
    m_out->Print( 0, ")" );

    m_out->Print( 0, " (plugging " );
    KICAD_FORMAT::FormatBool( m_out, "front", bds.m_PlugViasFront );
    KICAD_FORMAT::FormatBool( m_out, "back", bds.m_PlugViasBack );
    m_out->Print( 0, ")" );

    KICAD_FORMAT::FormatBool( m_out, "capping", bds.m_CapVias );

    KICAD_FORMAT::FormatBool( m_out, "filling", bds.m_FillVias );

    if( !bds.m_ZoneLayerProperties.empty() )
    {
        m_out->Print( 0, " (zone_defaults" );

        for( const auto& [layer, properties] : bds.m_ZoneLayerProperties )
            format( properties, 0, layer );

        m_out->Print( 0, ")\n" );
    }

    VECTOR2I origin = bds.GetAuxOrigin();

    if( origin != VECTOR2I( 0, 0 ) )
    {
        m_out->Print( "(aux_axis_origin %s %s)",
                      formatInternalUnits( origin.x ).c_str(),
                      formatInternalUnits( origin.y ).c_str() );
    }

    origin = bds.GetGridOrigin();

    if( origin != VECTOR2I( 0, 0 ) )
    {
        m_out->Print( "(grid_origin %s %s)",
                      formatInternalUnits( origin.x ).c_str(),
                      formatInternalUnits( origin.y ).c_str() );
    }

    formatDrillSymbolProfile( bds );

    aBoard->GetPlotOptions().Format( m_out );

    m_out->Print( ")" );
}


/// Layers plus the flags that distinguish a backdrill or non-plated span from the primary
/// one that shares its layer pair
static void formatDrillSpan( OUTPUTFORMATTER* aOut, const DRILL_SPAN& aSpan )
{
    aOut->Print( "%s %s", aOut->Quotew( LSET::Name( aSpan.DrillStartLayer() ) ).c_str(),
                 aOut->Quotew( LSET::Name( aSpan.DrillEndLayer() ) ).c_str() );

    if( aSpan.m_IsBackdrill )
        aOut->Print( " backdrill" );

    if( aSpan.m_IsNonPlatedFile )
        aOut->Print( " npth" );
}


void PCB_IO_KICAD_SEXPR::formatDrillSymbolProfile( const BOARD_DESIGN_SETTINGS& aSettings ) const
{
    const DRILL_SYMBOL_PROFILE& profile = aSettings.GetDrillSymbolProfile();
    const DRILL_SYMBOL_PROFILE  defaults;

    // A board nobody has configured writes nothing, so existing files keep their bytes
    if( profile == defaults )
    {
        return;
    }

    m_out->Print( "(drill_symbol_profile" );

    if( !profile.GetName().IsEmpty() )
        m_out->Print( "(name %s)", m_out->Quotew( profile.GetName() ).c_str() );

    m_out->Print( "(group_by" );

    for( DRILL_GROUP_KEY key : profile.GroupKeys() )
        m_out->Print( " %s", DrillGroupKeyToken( key ) );

    m_out->Print( ")" );

    m_out->Print( "(default_marks %s)", DrillMarkPolicyToken( profile.GetMarkPolicy() ) );
    m_out->Print( "(size %s)", formatInternalUnits( profile.GetSymbolSize() ).c_str() );
    m_out->Print( "(width %s)", formatInternalUnits( profile.GetSymbolWidth() ).c_str() );
    KICAD_FORMAT::FormatBool( m_out, "freeze_assignments", profile.GetFreezeAssignments() );

    if( profile.GetPlatedTolerance() || profile.GetNonPlatedTolerance() || !profile.ToleranceOverrides().empty() )
    {
        m_out->Print( "(tolerance" );

        for( const auto& [token, tol] : { std::pair{ "plated", profile.GetPlatedTolerance() },
                                          std::pair{ "non_plated", profile.GetNonPlatedTolerance() } } )
        {
            if( tol )
            {
                m_out->Print( "(%s %s %s)", token, formatInternalUnits( tol->m_Plus ).c_str(),
                              formatInternalUnits( tol->m_Minus ).c_str() );
            }
        }

        for( const auto& [key, tol] : profile.ToleranceOverrides() )
        {
            m_out->Print( "(drill %s %s %s %s)", key.first ? "non_plated" : "plated",
                          formatInternalUnits( key.second ).c_str(), formatInternalUnits( tol.m_Plus ).c_str(),
                          formatInternalUnits( tol.m_Minus ).c_str() );
        }

        m_out->Print( ")" );
    }

    for( const auto& [key, assignment] : profile.Assignments() )
    {
        m_out->Print( "(assignment (key %s) (mark %s",
                      m_out->Quotew( wxString::FromUTF8( key ) ).c_str(),
                      DrillMarkModeToken( assignment.m_MarkMode ) );

        if( assignment.m_MarkMode == DRILL_MARK_MODE::SHAPE )
            m_out->Print( " %d", assignment.m_ShapeIndex );
        else if( assignment.m_MarkMode == DRILL_MARK_MODE::LETTER )
            m_out->Print( " %s", m_out->Quotew( assignment.m_Letter ).c_str() );

        m_out->Print( ")" );

        if( !assignment.m_Description.IsEmpty() )
            m_out->Print( "(descr %s)", m_out->Quotew( assignment.m_Description ).c_str() );

        m_out->Print( ")" );
    }

    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::formatGeneral( const BOARD* aBoard ) const
{
    const BOARD_DESIGN_SETTINGS& bds = aBoard->GetDesignSettings();

    m_out->Print( "(general" );

    m_out->Print( "(thickness %s)", formatInternalUnits( bds.GetBoardThickness() ).c_str() );

    KICAD_FORMAT::FormatBool( m_out, "legacy_teardrops", aBoard->LegacyTeardrops() );

    m_out->Print( ")" );

    aBoard->GetPageSettings().Format( m_out );
    aBoard->GetTitleBlock().Format( m_out );
}


void PCB_IO_KICAD_SEXPR::formatBoardLayers( const BOARD* aBoard ) const
{
    m_out->Print( "(layers" );

    // Save only the used copper layers from front to back.

    for( PCB_LAYER_ID layer : aBoard->GetEnabledLayers().CuStack() )
    {
        m_out->Print( "(%d %s %s %s)",
                      layer,
                      m_out->Quotew( LSET::Name( layer ) ).c_str(),
                      LAYER::ShowType( aBoard->GetLayerType( layer ) ),
                      LSET::Name( layer ) == aBoard->GetLayerName( layer )
                            ? ""
                            : m_out->Quotew( aBoard->GetLayerName( layer ) ).c_str() );

    }

    // Save used non-copper layers in the order they are defined.
    LSEQ seq = aBoard->GetEnabledLayers().TechAndUserUIOrder();

    for( PCB_LAYER_ID layer : seq )
    {
        bool print_type = false;

        // User layers (layer id >= User_1) have a qualifier
        // default is "user", but other qualifiers exist
        if( layer >= User_1 )
        {
            if( IsCopperLayer( layer ) )
                print_type = true;

            if( aBoard->GetLayerType( layer ) == LT_FRONT
                || aBoard->GetLayerType( layer ) == LT_BACK )
                print_type = true;
        }

        m_out->Print( "(%d %s %s %s)",
                      layer,
                      m_out->Quotew( LSET::Name( layer ) ).c_str(),
                      print_type
                            ? LAYER::ShowType( aBoard->GetLayerType( layer ) )
                            : "user",
                      aBoard->GetLayerName( layer ) == LSET::Name( layer )
                            ? ""
                            : m_out->Quotew( aBoard->GetLayerName( layer ) ).c_str() );
    }

    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::formatProperties( const BOARD* aBoard ) const
{
    for( const std::pair<const wxString, wxString>& prop : aBoard->GetProperties() )
    {
        m_out->Print( "(property %s %s)",
                      m_out->Quotew( prop.first ).c_str(),
                      m_out->Quotew( prop.second ).c_str() );
    }
}


void PCB_IO_KICAD_SEXPR::formatVariants( const BOARD* aBoard ) const
{
    const std::vector<wxString>& variantNames = aBoard->GetVariantNames();

    if( variantNames.empty() )
        return;

    m_out->Print( "(variants" );

    for( const wxString& variantName : variantNames )
    {
        m_out->Print( "(variant (name %s)", m_out->Quotew( variantName ).c_str() );

        wxString description = aBoard->GetVariantDescription( variantName );

        if( !description.IsEmpty() )
            m_out->Print( "(description %s)", m_out->Quotew( description ).c_str() );

        m_out->Print( ")" );
    }

    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::formatHeader( const BOARD* aBoard ) const
{
    formatGeneral( aBoard );

    // Layers list.
    formatBoardLayers( aBoard );

    // Setup
    formatSetup( aBoard );

    // Properties
    formatProperties( aBoard );

    // Variants
    formatVariants( aBoard );
}


bool isDefaultTeardropParameters( const TEARDROP_PARAMETERS& tdParams )
{
    static const TEARDROP_PARAMETERS defaults;

    return tdParams.m_Enabled == defaults.m_Enabled
            && tdParams.m_BestLengthRatio == defaults.m_BestLengthRatio
            && tdParams.m_TdMaxLen == defaults.m_TdMaxLen
            && tdParams.m_BestWidthRatio == defaults.m_BestWidthRatio
            && tdParams.m_TdMaxWidth == defaults.m_TdMaxWidth
            && tdParams.m_CurvedEdges == defaults.m_CurvedEdges
            && tdParams.m_WidthtoSizeFilterRatio == defaults.m_WidthtoSizeFilterRatio
            && tdParams.m_AllowUseTwoTracks == defaults.m_AllowUseTwoTracks
            && tdParams.m_TdOnPadsInZones == defaults.m_TdOnPadsInZones;
}


void PCB_IO_KICAD_SEXPR::formatTeardropParameters( const TEARDROP_PARAMETERS& tdParams ) const
{
    m_out->Print( "(teardrops (best_length_ratio %s) (max_length %s) (best_width_ratio %s) "
                  "(max_width %s)",
                  FormatDouble2Str( tdParams.m_BestLengthRatio ).c_str(),
                  formatInternalUnits( tdParams.m_TdMaxLen ).c_str(),
                  FormatDouble2Str( tdParams.m_BestWidthRatio ).c_str(),
                  formatInternalUnits( tdParams.m_TdMaxWidth ).c_str() );

    KICAD_FORMAT::FormatBool( m_out, "curved_edges", tdParams.m_CurvedEdges );

    m_out->Print( "(filter_ratio %s)",
                  FormatDouble2Str( tdParams.m_WidthtoSizeFilterRatio ).c_str() );

    KICAD_FORMAT::FormatBool( m_out, "enabled", tdParams.m_Enabled );
    KICAD_FORMAT::FormatBool( m_out, "allow_two_segments", tdParams.m_AllowUseTwoTracks );
    KICAD_FORMAT::FormatBool( m_out, "prefer_zone_connections", !tdParams.m_TdOnPadsInZones );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::format( const BOARD* aBoard ) const
{
    std::set<BOARD_ITEM*, BOARD_ITEM::ptr_cmp> sorted_footprints( aBoard->Footprints().begin(),
                                                                  aBoard->Footprints().end() );
    std::set<BOARD_ITEM*, BOARD::cmp_drawings> sorted_drawings( aBoard->Drawings().begin(),
                                                                aBoard->Drawings().end() );
    std::set<PCB_TRACK*, PCB_TRACK::cmp_tracks> sorted_tracks( aBoard->Tracks().begin(),
                                                               aBoard->Tracks().end() );
    std::set<PCB_POINT*, PCB_POINT::cmp_points> sorted_points( aBoard->Points().begin(),
                                                               aBoard->Points().end() );
    std::set<ZONE*, ZONE::cmp_zones>           sorted_zones( aBoard->Zones().begin(),
                                                             aBoard->Zones().end() );
    std::set<BOARD_ITEM*, BOARD_ITEM::ptr_cmp> sorted_groups( aBoard->Groups().begin(),
                                                              aBoard->Groups().end() );
    std::set<BOARD_ITEM*, BOARD_ITEM::ptr_cmp>  sorted_generators( aBoard->Generators().begin(),
                                                                   aBoard->Generators().end() );
    std::set<BOARD_ITEM*, BOARD_ITEM::ptr_cmp>  sorted_constraints( aBoard->Constraints().begin(),
                                                                    aBoard->Constraints().end() );
    formatHeader( aBoard );

    // Save the footprints.
    for( BOARD_ITEM* footprint : sorted_footprints )
        Format( footprint );

    // Save the graphical items on the board (not owned by a footprint)
    for( BOARD_ITEM* item : sorted_drawings )
        Format( item );

    // Save the points
    for( PCB_POINT* point : sorted_points )
        Format( point );

    // Do not save PCB_MARKERs, they can be regenerated easily.

    // Save the tracks and vias.
    for( PCB_TRACK* track : sorted_tracks )
        Format( track );

    // Save the polygon (which are the newer technology) zones.
    for( auto zone : sorted_zones )
        Format( zone );

    // Save the groups
    for( BOARD_ITEM* group : sorted_groups )
        Format( group );

    // Save the generators
    for( BOARD_ITEM* gen : sorted_generators )
        Format( gen );

    // Save the geometric constraints last, after every item they may reference.
    for( BOARD_ITEM* constraint : sorted_constraints )
        Format( constraint );

    // After writing all items, write the aggregated net chains section (if any)
    struct CHAIN_INFO
    {
        std::vector<NETINFO_ITEM*> nets;
        PAD* pads[2] = { nullptr, nullptr };
    };

    // Simple lexicographic ordering using ValueStringCompare comparator logic
    auto cmp = []( const wxString& a, const wxString& b )
    {
        return ValueStringCompare( a, b ) < 0;
    };

    std::map<wxString, CHAIN_INFO, decltype( cmp )> chains( cmp );

    for( NETINFO_ITEM* net : aBoard->GetNetInfo() )
    {
        if( !net )
            continue;

        if( net->GetNetChain().IsEmpty() && !net->GetTerminalPad( 0 ) && !net->GetTerminalPad( 1 ) )
            continue; // nothing to aggregate

        wxString chainName = net->GetNetChain();

        if( chainName.IsEmpty() && ( net->GetTerminalPad( 0 ) || net->GetTerminalPad( 1 ) ) )
            chainName = net->GetNetname(); // synthetic name for unnamed terminal association

        CHAIN_INFO& info = chains[chainName];
        info.nets.push_back( net );
        for( int i = 0; i < 2; ++i )
        {
            if( net->GetTerminalPad( i ) && !info.pads[i] )
                info.pads[i] = net->GetTerminalPad( i );
        }
    }

    size_t count = 0;
    for( const auto& kv : chains )
    {
        const CHAIN_INFO& si = kv.second;
        const wxString& chainName = kv.first;
        // Persist if: multi-net OR terminal pads OR explicit (non-empty) chain name
        if( si.nets.size() > 1 || si.pads[0] || si.pads[1] || !chainName.IsEmpty() )
            ++count;
    }

    if( count )
    {
        m_out->Print( "(net_chains" );
        for( const auto& kv : chains )
        {
            const wxString& name = kv.first;
            const CHAIN_INFO& si = kv.second;

            if( si.nets.size() == 1 && !si.pads[0] && !si.pads[1] && name.IsEmpty() )
                continue;

            m_out->Print( " (net_chain (name %s)", m_out->Quotew( name ).c_str() );
            m_out->Print( " (members" );
            for( NETINFO_ITEM* n : si.nets )
            {
                m_out->Print( " (net %s)", m_out->Quotew( n->GetNetname() ).c_str() );
            }
            m_out->Print( ")" );

            for( int i = 0; i < 2; ++i )
            {
                if( si.pads[i] )
                    m_out->Print( " (terminal_pad %s)",
                                   m_out->Quotew( si.pads[i]->m_Uuid.AsString() ).c_str() );
            }

            m_out->Print( ")" );
        }
        m_out->Print( ")" );
    }

    // Save any embedded files
    // Consolidate the embedded models in footprints into a single map
    // to avoid duplicating the same model in the board file.
    EMBEDDED_FILES files_to_write;

    for( auto& file : aBoard->GetEmbeddedFiles()->EmbeddedFileMap() )
        files_to_write.AddFile( file.second );

    for( BOARD_ITEM* item : sorted_footprints )
    {
        FOOTPRINT* fp = static_cast<FOOTPRINT*>( item );

        for( auto& file : fp->GetEmbeddedFiles()->EmbeddedFileMap() )
            files_to_write.AddFile( file.second );
    }

    m_out->Print( "(embedded_fonts %s)",
                  aBoard->GetEmbeddedFiles()->GetAreFontsEmbedded() ? "yes" : "no" );

    if( !files_to_write.IsEmpty() )
        files_to_write.WriteEmbeddedFiles( *m_out, ( m_ctl & CTL_FOR_BOARD ) );

    // Remove the files so that they are not freed in the DTOR
    files_to_write.ClearEmbeddedFiles( false );
}


void PCB_IO_KICAD_SEXPR::format( const PCB_DIMENSION_BASE* aDimension ) const
{
    const PCB_DIM_ALIGNED*    aligned = dynamic_cast<const PCB_DIM_ALIGNED*>( aDimension );
    const PCB_DIM_ORTHOGONAL* ortho   = dynamic_cast<const PCB_DIM_ORTHOGONAL*>( aDimension );
    const PCB_DIM_CENTER*     center  = dynamic_cast<const PCB_DIM_CENTER*>( aDimension );
    const PCB_DIM_RADIAL*     radial  = dynamic_cast<const PCB_DIM_RADIAL*>( aDimension );
    const PCB_DIM_LEADER*     leader  = dynamic_cast<const PCB_DIM_LEADER*>( aDimension );

    m_out->Print( "(dimension" );

    if( ortho ) // must be tested before aligned, because ortho is derived from aligned
                // and aligned is not null
        m_out->Print( "(type orthogonal)" );
    else if( aligned )
        m_out->Print( "(type aligned)" );
    else if( leader )
        m_out->Print( "(type leader)" );
    else if( center )
        m_out->Print( "(type center)" );
    else if( radial )
        m_out->Print( "(type radial)" );
    else
        wxFAIL_MSG( wxT( "Cannot format unknown dimension type!" ) );

    if( aDimension->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", aDimension->IsLocallyLocked() );

    formatLayer( aDimension->GetLayer() );

    KICAD_FORMAT::FormatUuid( m_out, aDimension->m_Uuid );

    m_out->Print( "(pts (xy %s %s) (xy %s %s))",
                  formatInternalUnits( aDimension->GetStart().x ).c_str(),
                  formatInternalUnits( aDimension->GetStart().y ).c_str(),
                  formatInternalUnits( aDimension->GetEnd().x ).c_str(),
                  formatInternalUnits( aDimension->GetEnd().y ).c_str() );

    if( aligned )
        m_out->Print( "(height %s)", formatInternalUnits( aligned->GetHeight() ).c_str() );

    if( radial )
    {
        m_out->Print( "(leader_length %s)",
                      formatInternalUnits( radial->GetLeaderLength() ).c_str() );
    }

    if( ortho )
        m_out->Print( "(orientation %d)", static_cast<int>( ortho->GetOrientation() ) );

    if( !center )
    {
        m_out->Print( "(format (prefix %s) (suffix %s) (units %d) (units_format %d) (precision %d)",
                      m_out->Quotew( aDimension->GetPrefix() ).c_str(),
                      m_out->Quotew( aDimension->GetSuffix() ).c_str(),
                      static_cast<int>( aDimension->GetUnitsMode() ),
                      static_cast<int>( aDimension->GetUnitsFormat() ),
                      static_cast<int>(  aDimension->GetPrecision() ) );

        if( aDimension->GetOverrideTextEnabled() )
        {
            m_out->Print( "(override_value %s)",
                          m_out->Quotew( aDimension->GetOverrideText() ).c_str() );
        }

        if( aDimension->GetSuppressZeroes() )
            KICAD_FORMAT::FormatBool( m_out, "suppress_zeroes", true );

        m_out->Print( ")" );
    }

    m_out->Print( "(style (thickness %s) (arrow_length %s) (text_position_mode %d)",
                  formatInternalUnits( aDimension->GetLineThickness() ).c_str(),
                  formatInternalUnits( aDimension->GetArrowLength() ).c_str(),
                  static_cast<int>( aDimension->GetTextPositionMode() ) );

    if( ortho || aligned )
    {
        switch( aDimension->GetArrowDirection() )
        {
        case DIM_ARROW_DIRECTION::OUTWARD:
            m_out->Print( "(arrow_direction outward)" );
            break;
        case DIM_ARROW_DIRECTION::INWARD:
            m_out->Print( "(arrow_direction inward)" );
            break;
        // No default, handle all cases
        }
    }

    if( aligned )
    {
        m_out->Print( "(extension_height %s)",
                      formatInternalUnits( aligned->GetExtensionHeight() ).c_str() );
    }

    if( leader )
        m_out->Print( "(text_frame %d)", static_cast<int>( leader->GetTextBorder() ) );

    m_out->Print( "(extension_offset %s)",
                  formatInternalUnits( aDimension->GetExtensionOffset() ).c_str() );

    if( aDimension->GetKeepTextAligned() )
        KICAD_FORMAT::FormatBool( m_out, "keep_text_aligned", true );

    m_out->Print( ")" );

    // Write dimension text after all other options to be sure the
    // text options are known when reading the file
    if( !center )
        format( static_cast<const PCB_TEXT*>( aDimension ) );

    KICAD_FORMAT::FormatCustomProperties( m_out, *aDimension );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::format( const PCB_SHAPE* aShape ) const
{
    FOOTPRINT*  parentFP = aShape->GetParentFootprint();
    std::string prefix = parentFP ? "fp" : "gr";

    switch( aShape->GetLibraryShape() )
    {
    case SHAPE_T::SEGMENT:
        m_out->Print( "(%s_line (start %s) (end %s)",
                      prefix.c_str(),
                      formatInternalUnits( aShape->GetLibraryStart() ).c_str(),
                      formatInternalUnits( aShape->GetLibraryEnd() ).c_str() );
        break;

    case SHAPE_T::RECTANGLE:
        m_out->Print( "(%s_rect (start %s) (end %s)", prefix.c_str(),
                      formatInternalUnits( aShape->GetLibraryStart() ).c_str(),
                      formatInternalUnits( aShape->GetLibraryEnd() ).c_str() );

        if( aShape->GetCornerRadius() > 0 )
            m_out->Print( " (radius %s)", formatInternalUnits( aShape->GetLibraryCornerRadius() ).c_str() );

        break;

    case SHAPE_T::CIRCLE:
        m_out->Print( "(%s_circle (center %s) (end %s)", prefix.c_str(),
                      formatInternalUnits( aShape->GetLibraryStart() ).c_str(),
                      formatInternalUnits( aShape->GetLibraryEnd() ).c_str() );
        break;

    case SHAPE_T::ARC:
        m_out->Print( "(%s_arc (start %s) (mid %s) (end %s)", prefix.c_str(),
                      formatInternalUnits( aShape->GetLibraryStart() ).c_str(),
                      formatInternalUnits( aShape->GetLibraryArcMid() ).c_str(),
                      formatInternalUnits( aShape->GetLibraryEnd() ).c_str() );
        break;

    case SHAPE_T::POLY:
        if( aShape->IsPolyShapeValid() )
        {
            m_out->Print( "(%s_poly", prefix.c_str() );

            // Inverting the transform rounds each vertex and drifts on every save
            if( aShape->LibraryPolyMatchesBoard() )
                formatPolyPts( aShape->GetLibPoly().COutline( 0 ) );
            else
                formatPolyPts( aShape->GetPolyShape().COutline( 0 ), parentFP );
        }
        else
        {
            return;
        }

        break;

    case SHAPE_T::BEZIER:
        m_out->Print( "(%s_curve (pts (xy %s) (xy %s) (xy %s) (xy %s))",
                      prefix.c_str(),
                      formatInternalUnits( aShape->GetStart(), parentFP ).c_str(),
                      formatInternalUnits( aShape->GetBezierC1(), parentFP ).c_str(),
                      formatInternalUnits( aShape->GetBezierC2(), parentFP ).c_str(),
                      formatInternalUnits( aShape->GetEnd(), parentFP ).c_str() );
        break;

    case SHAPE_T::ELLIPSE:
        m_out->Print( "(%s_ellipse (center %s) (major_radius %s) (minor_radius %s) "
                      "(rotation_angle %s)",
                      prefix.c_str(),
                      formatInternalUnits( aShape->GetLibraryEllipseCenter() ).c_str(),
                      formatInternalUnits( aShape->GetLibraryEllipseMajorRadius() ).c_str(),
                      formatInternalUnits( aShape->GetLibraryEllipseMinorRadius() ).c_str(),
                      EDA_UNIT_UTILS::FormatAngle( aShape->GetLibraryEllipseRotation() ).c_str() );
        break;

    case SHAPE_T::ELLIPSE_ARC:
        m_out->Print( "(%s_ellipse_arc (center %s) (major_radius %s) (minor_radius %s) "
                      "(rotation_angle %s) (start_angle %s) (end_angle %s)",
                      prefix.c_str(),
                      formatInternalUnits( aShape->GetLibraryEllipseCenter() ).c_str(),
                      formatInternalUnits( aShape->GetLibraryEllipseMajorRadius() ).c_str(),
                      formatInternalUnits( aShape->GetLibraryEllipseMinorRadius() ).c_str(),
                      EDA_UNIT_UTILS::FormatAngle( aShape->GetLibraryEllipseRotation() ).c_str(),
                      EDA_UNIT_UTILS::FormatAngle( aShape->GetLibraryEllipseStartAngle() ).c_str(),
                      EDA_UNIT_UTILS::FormatAngle( aShape->GetLibraryEllipseEndAngle() ).c_str() );
        break;

    default:
        UNIMPLEMENTED_FOR( aShape->SHAPE_T_asString() );
        return;
    };

    {
        STROKE_PARAMS stroke = aShape->GetStroke();
        stroke.SetWidth( unbakeLinear( stroke.GetWidth(), parentFP ) );
        stroke.Format( m_out, pcbIUScale );
    }

    aShape->GetStartEnding().Format( m_out, pcbIUScale, "start_shape" );
    aShape->GetEndEnding().Format( m_out, pcbIUScale, "end_shape" );

    // The filled flag represents if a solid fill is present on circles, rectangles and polygons
    if( ( aShape->GetShape() == SHAPE_T::POLY ) || ( aShape->GetShape() == SHAPE_T::RECTANGLE )
        || ( aShape->GetShape() == SHAPE_T::CIRCLE ) || ( aShape->GetShape() == SHAPE_T::ELLIPSE ) )
    {
        switch( aShape->GetFillMode() )
        {
        case FILL_T::HATCH:
            m_out->Print( "(fill hatch)" );
            break;

        case FILL_T::REVERSE_HATCH:
            m_out->Print( "(fill reverse_hatch)" );
            break;

        case FILL_T::CROSS_HATCH:
            m_out->Print( "(fill cross_hatch)" );
            break;

        case FILL_T::FILLED_SHAPE:
            KICAD_FORMAT::FormatBool( m_out, "fill", true );
            break;

        default:
            KICAD_FORMAT::FormatBool( m_out, "fill", false );
            break;
        }
    }

    if( aShape->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    if( aShape->GetLayerSet().count() > 1 )
        formatLayers( aShape->GetLayerSet(), false /* enumerate layers */ );
    else
        formatLayer( aShape->GetLayer() );

    if( aShape->HasSolderMask()
        && aShape->GetLocalSolderMaskMargin().has_value()
        && IsExternalCopperLayer( aShape->GetLayer() ) )
    {
        m_out->Print( "(solder_mask_margin %s)",
                      formatInternalUnits( aShape->GetLocalSolderMaskMargin().value() ).c_str() );
    }

    if( !( m_ctl & CTL_OMIT_PAD_NETS ) && aShape->GetNetCode() > 0 )
        m_out->Print( "(net %s)", m_out->Quotew( aShape->GetNetname() ).c_str() );

    KICAD_FORMAT::FormatUuid( m_out, aShape->m_Uuid );
    KICAD_FORMAT::FormatCustomProperties( m_out, *aShape );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::format( const PCB_REFERENCE_IMAGE* aBitmap ) const
{
    wxCHECK_RET( aBitmap != nullptr && m_out != nullptr, "" );

    const REFERENCE_IMAGE& refImage = aBitmap->GetReferenceImage();

    const wxImage* image = refImage.GetImage().GetImageData();

    wxCHECK_RET( image != nullptr, "wxImage* is NULL" );

    m_out->Print( "(image (at %s %s)",
                  formatInternalUnits( aBitmap->GetPosition().x ).c_str(),
                  formatInternalUnits( aBitmap->GetPosition().y ).c_str() );

    formatLayer( aBitmap->GetLayer() );

    if( !refImage.GetOrientation().IsZero() )
        m_out->Print( "(rotate %s)", EDA_UNIT_UTILS::FormatAngle( refImage.GetOrientation() ).c_str() );

    if( refImage.GetImageScale() != 1.0 )
        m_out->Print( "%s", fmt::format("(scale {:g})", refImage.GetImageScale()).c_str() );

    if( refImage.GetOpacity() < 1.0 )
        m_out->Print( "%s", fmt::format( "(opacity {:g})", refImage.GetOpacity() ).c_str() );

    if( aBitmap->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    wxMemoryOutputStream ostream;
    refImage.GetImage().SaveImageData( ostream );

    KICAD_FORMAT::FormatStreamData( *m_out, *ostream.GetOutputStreamBuffer() );

    KICAD_FORMAT::FormatUuid( m_out, aBitmap->m_Uuid );
    KICAD_FORMAT::FormatCustomProperties( m_out, *aBitmap );
    m_out->Print( ")" );      // Closes image token.
}


void PCB_IO_KICAD_SEXPR::format( const PCB_POINT* aPoint ) const
{
    m_out->Print( "(point (at %s) (size %s)", formatInternalUnits( aPoint->GetLibraryPosition() ).c_str(),
                  formatInternalUnits( aPoint->GetSize() ).c_str() );

    formatLayer( aPoint->GetLayer() );

    KICAD_FORMAT::FormatUuid( m_out, aPoint->m_Uuid );
    KICAD_FORMAT::FormatCustomProperties( m_out, *aPoint );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::format( const PCB_TARGET* aTarget ) const
{
    m_out->Print( "(target %s (at %s) (size %s)",
                  ( aTarget->GetShape() ) ? "x" : "plus",
                  formatInternalUnits( aTarget->GetPosition() ).c_str(),
                  formatInternalUnits( aTarget->GetSize() ).c_str() );

    if( aTarget->GetWidth() != 0 )
        m_out->Print( "(width %s)", formatInternalUnits( aTarget->GetWidth() ).c_str() );

    formatLayer( aTarget->GetLayer() );
    KICAD_FORMAT::FormatUuid( m_out, aTarget->m_Uuid );
    KICAD_FORMAT::FormatCustomProperties( m_out, *aTarget );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::format( const PCB_GRID_ITEM* aGridItem ) const
{
    const bool polar = aGridItem->GetGridItemType() == PCB_GRID_TYPE::POLAR;

    // Grid type (polar/xy) must be emitted before extent/spacing: those tokens change
    // meaning based on the type (y component = angle for polar, length for cartesian).
    m_out->Print( "(grid_item %s (at %s)", polar ? "polar" : "xy",
                  formatInternalUnits( aGridItem->GetPosition() ).c_str() );

    if( polar )
    {
        // Polar y components are angles; use FormatAngle, not formatInternalUnits.
        m_out->Print( " (extent %s %s) (spacing %s %s)", formatInternalUnits( aGridItem->GetRadiusExtent() ).c_str(),
                      EDA_UNIT_UTILS::FormatAngle( aGridItem->GetPhiExtent() ).c_str(),
                      formatInternalUnits( aGridItem->GetRadiusSpacing() ).c_str(),
                      EDA_UNIT_UTILS::FormatAngle( aGridItem->GetPhiSpacing() ).c_str() );
    }
    else
    {
        m_out->Print( " (extent %s) (spacing %s)", formatInternalUnits( aGridItem->GetExtent() ).c_str(),
                      formatInternalUnits( aGridItem->GetSpacing() ).c_str() );
    }

    if( !aGridItem->GetOrientation().IsZero() )
    {
        m_out->Print( " (angle %s)", EDA_UNIT_UTILS::FormatAngle( aGridItem->GetOrientation() ).c_str() );
    }

    // Priority is always set
    m_out->Print( " (priority %u)", aGridItem->GetAssignedPriority() );

    if( aGridItem->GetTickInterval() > 0 )
        m_out->Print( " (tick_interval %u)", aGridItem->GetTickInterval() );

    const PCB_GRID_AFFECTS& aff = aGridItem->Affects();
    m_out->Print( " (affects (cursor %s) (routing %s) (placement %s))",
                  aff.cursor ? "yes" : "no",
                  aff.routing ? "yes" : "no",
                  aff.placement ? "yes" : "no" );

    if( aGridItem->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    KICAD_FORMAT::FormatUuid( m_out, aGridItem->m_Uuid );
    KICAD_FORMAT::FormatCustomProperties( m_out, *aGridItem );
    m_out->Print( ")\n" );
}


void PCB_IO_KICAD_SEXPR::formatInitialComments( const FOOTPRINT* aFootprint ) const
{
    if( !( m_ctl & CTL_OMIT_INITIAL_COMMENTS ) )
    {
        const wxArrayString* initial_comments = aFootprint->GetInitialComments();

        if( initial_comments )
        {
            for( unsigned i = 0; i < initial_comments->GetCount(); ++i )
                m_out->Print( "%s\n", TO_UTF8( (*initial_comments)[i] ) );
        }
    }
}


void PCB_IO_KICAD_SEXPR::format( const FOOTPRINT* aFootprint, bool aInLibFile ) const
{
    if( !aInLibFile )
        formatInitialComments( aFootprint );

    if( m_ctl & CTL_OMIT_LIBNAME )
    {
        m_out->Print( "(footprint %s",
                      m_out->Quotes( aFootprint->GetFPID().GetLibItemName() ).c_str() );
    }
    else
    {
        m_out->Print( "(footprint %s",
                      m_out->Quotes( aFootprint->GetFPID().Format() ).c_str() );
    }

    if( !aInLibFile && !( m_ctl & CTL_OMIT_FOOTPRINT_VERSION ) )
    {
        m_out->Print( "(version %d) (generator \"pcbnew\") (generator_version %s)", SEXPR_BOARD_FILE_VERSION,
                      m_out->Quotew( GetMajorMinorVersion() ).c_str() );
    }

    if( aFootprint->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    if( aFootprint->IsPlaced() )
        KICAD_FORMAT::FormatBool( m_out, "placed", true );

    formatLayer( aFootprint->GetLayer() );

    if( !( m_ctl & CTL_OMIT_UUIDS ) )
        KICAD_FORMAT::FormatUuid( m_out, aFootprint->m_Uuid );

    if( !( m_ctl & CTL_OMIT_AT ) )
    {
        m_out->Print( "(transform (translate %s) (rotate %s) (scale %s %s))",
                      formatInternalUnits( aFootprint->GetPosition() ).c_str(),
                      EDA_UNIT_UTILS::FormatAngle( aFootprint->GetOrientation() ).c_str(),
                      FormatDouble2Str( aFootprint->GetTransform().GetScaleX() ).c_str(),
                      FormatDouble2Str( aFootprint->GetTransform().GetScaleY() ).c_str() );
    }

    if( !aFootprint->GetLibDescription().IsEmpty() )
        m_out->Print( "(descr %s)", m_out->Quotew( aFootprint->GetLibDescription() ).c_str() );

    if( !aFootprint->GetKeywords().IsEmpty() )
        m_out->Print( "(tags %s)", m_out->Quotew( aFootprint->GetKeywords() ).c_str() );

    if( aFootprint->GetHeight() != 0 )
        m_out->Print( "(height %s)", formatInternalUnits( aFootprint->GetHeight() ).c_str() );

    for( const PCB_FIELD* field : aFootprint->GetFields() )
    {
        if( !field )
            continue;

        m_out->Print( "(property %s %s",
                      m_out->Quotew( field->GetUntranslatedName() ).c_str(),
                      m_out->Quotew( field->GetText() ).c_str() );

        format( field );

        m_out->Print( ")" );
    }

    if( const COMPONENT_CLASS* compClass = aFootprint->GetStaticComponentClass() )
    {
        if( !compClass->IsEmpty() )
        {
            m_out->Print( "(component_classes" );

            for( const COMPONENT_CLASS* constituent : compClass->GetConstituentClasses() )
                m_out->Print( "(class %s)", m_out->Quotew( constituent->GetName() ).c_str() );

            m_out->Print( ")" );
        }
    }

    if( !aFootprint->GetFilters().empty() )
    {
        m_out->Print( "(property ki_fp_filters %s)",
                      m_out->Quotew( aFootprint->GetFilters() ).c_str() );
    }

    if( !( m_ctl & CTL_OMIT_PATH ) && !aFootprint->GetPath().empty() )
        m_out->Print( "(path %s)", m_out->Quotew( aFootprint->GetPath().AsString() ).c_str() );

    if( !aFootprint->GetSheetname().empty() )
        m_out->Print( "(sheetname %s)", m_out->Quotew( aFootprint->GetSheetname() ).c_str() );

    if( !aFootprint->GetSheetfile().empty() )
        m_out->Print( "(sheetfile %s)", m_out->Quotew( aFootprint->GetSheetfile() ).c_str() );

    // Emit unit info for gate swapping metadata (flat pin list form)
    if( !aFootprint->GetUnitInfo().empty() )
    {
        m_out->Print( "(units" );

        for( const FOOTPRINT::FP_UNIT_INFO& u : aFootprint->GetUnitInfo() )
        {
            m_out->Print( "(unit (name %s)", m_out->Quotew( u.m_unitName ).c_str() );
            m_out->Print( "(pins" );

            for( const wxString& n : u.m_pins )
                m_out->Print( " %s", m_out->Quotew( n ).c_str() );

            m_out->Print( ")" ); // </pins>
            m_out->Print( ")" ); // </unit>
        }

        m_out->Print( ")" ); // </units>
    }

    if( aFootprint->GetLocalSolderMaskMargin().has_value() )
    {
        m_out->Print( "(solder_mask_margin %s)",
                      formatInternalUnits( aFootprint->GetLocalSolderMaskMargin().value() ).c_str() );
    }

    if( aFootprint->GetLocalSolderPasteMargin().has_value() )
    {
        m_out->Print( "(solder_paste_margin %s)",
                      formatInternalUnits( aFootprint->GetLocalSolderPasteMargin().value() ).c_str() );
    }

    if( aFootprint->GetLocalSolderPasteMarginRatio().has_value() )
    {
        m_out->Print( "(solder_paste_margin_ratio %s)",
                      FormatDouble2Str( aFootprint->GetLocalSolderPasteMarginRatio().value() ).c_str() );
    }

    if( aFootprint->GetLocalClearance().has_value() )
    {
        m_out->Print( "(clearance %s)",
                      formatInternalUnits( aFootprint->GetLocalClearance().value() ).c_str() );
    }

    if( aFootprint->GetLocalZoneConnection() != ZONE_CONNECTION::INHERITED )
    {
        m_out->Print( "(zone_connect %d)",
                      static_cast<int>( aFootprint->GetLocalZoneConnection() ) );
    }

    // Attributes
    if( aFootprint->GetAttributes()
            || aFootprint->AllowMissingCourtyard()
            || aFootprint->AllowSolderMaskBridges() )
    {
        m_out->Print( "(attr" );

        if( aFootprint->GetAttributes() & FP_SMD )
            m_out->Print( " smd" );

        if( aFootprint->GetAttributes() & FP_THROUGH_HOLE )
            m_out->Print( " through_hole" );

        if( aFootprint->GetAttributes() & FP_BOARD_ONLY )
            m_out->Print( " board_only" );

        if( aFootprint->GetAttributes() & FP_EXCLUDE_FROM_POS_FILES )
            m_out->Print( " exclude_from_pos_files" );

        if( aFootprint->GetAttributes() & FP_EXCLUDE_FROM_BOM )
            m_out->Print( " exclude_from_bom" );

        if( aFootprint->GetAttributes() & FP_EXCLUDE_FROM_SIM )
            m_out->Print( " exclude_from_sim" );

        if( aFootprint->AllowMissingCourtyard() )
            m_out->Print( " allow_missing_courtyard" );

        if( aFootprint->GetAttributes() & FP_DNP )
            m_out->Print( " dnp" );

        if( aFootprint->AllowSolderMaskBridges() )
            m_out->Print( " allow_soldermask_bridges" );

        m_out->Print( ")" );
    }

    // Expand inner layers is the default stackup mode
    if( aFootprint->GetStackupMode() != FOOTPRINT_STACKUP::EXPAND_INNER_LAYERS )
    {
        m_out->Print( "(stackup" );

        const LSET& fpLset = aFootprint->GetStackupLayers();
        for( PCB_LAYER_ID layer : fpLset.Seq() )
        {
            wxString canonicalName( LSET::Name( layer ) );
            m_out->Print( "(layer %s)", m_out->Quotew( canonicalName ).c_str() );
        }

        m_out->Print( ")" );
    }

    if( aFootprint->GetPrivateLayers().any() )
    {
        m_out->Print( "(private_layers" );

        for( PCB_LAYER_ID layer : aFootprint->GetPrivateLayers().Seq() )
        {
            wxString canonicalName( LSET::Name( layer ) );
            m_out->Print( " %s", m_out->Quotew( canonicalName ).c_str() );
        }

        m_out->Print( ")" );
    }

    if( aFootprint->IsNetTie() )
    {
        m_out->Print( "(net_tie_pad_groups" );

        for( const wxString& group : aFootprint->GetNetTiePadGroups() )
            m_out->Print( " %s", m_out->Quotew( group ).c_str() );

        m_out->Print( ")" );
    }

    KICAD_FORMAT::FormatBool( m_out, "duplicate_pad_numbers_are_jumpers",
                              aFootprint->GetDuplicatePadNumbersAreJumpers() );

    const JUMPER_GROUP_SET& jumperGroups = aFootprint->JumperPadGroups();

    if( !jumperGroups.IsEmpty() )
    {
        m_out->Print( "(jumper_pad_groups" );

        for( const JUMPER_GROUP& group : jumperGroups.GetAll() )
        {
            m_out->Print( "(" );

            for( const wxString& padName : group.GetNames() )
                m_out->Print( "%s ", m_out->Quotew( padName ).c_str() );

            m_out->Print( ")" );
        }

        m_out->Print( ")" );
    }

    Format( &aFootprint->Reference() );
    Format( &aFootprint->Value() );

    std::set<PAD*, FOOTPRINT::cmp_pads>            sorted_pads( aFootprint->Pads().begin(), aFootprint->Pads().end() );
    std::set<BOARD_ITEM*, FOOTPRINT::cmp_drawings> sorted_drawings(
            aFootprint->GraphicalItems().begin(),
            aFootprint->GraphicalItems().end() );
    std::set<PCB_POINT*, PCB_POINT::cmp_points> sorted_points(
            aFootprint->Points().begin(),
            aFootprint->Points().end() );
    std::set<ZONE*, ZONE::cmp_zones>          sorted_zones( aFootprint->Zones().begin(), aFootprint->Zones().end() );
    std::set<BOARD_ITEM*, PCB_GROUP::ptr_cmp> sorted_groups( aFootprint->Groups().begin(),
                                                             aFootprint->Groups().end() );
    std::set<BOARD_ITEM*, PCB_GROUP::ptr_cmp> sorted_constraints( aFootprint->Constraints().begin(),
                                                                  aFootprint->Constraints().end() );

    // Save drawing elements.

    for( const BOARD_ITEM* gr : sorted_drawings )
        Format( gr );

    for( const PCB_POINT* point : sorted_points )
        Format( point );

    // Save pads.
    for( const PAD* pad : sorted_pads )
        Format( pad );

    // Save zones.
    for( const ZONE* zone : sorted_zones )
        Format( zone );

    // Save groups.
    for( const BOARD_ITEM* group : sorted_groups )
        Format( group );

    // Save geometric constraints, after the items they reference.
    for( BOARD_ITEM* constraint : sorted_constraints )
        Format( constraint );

    // Save variants.
    const bool baseDnp = aFootprint->IsDNP();
    const bool baseExcludedFromBOM = aFootprint->IsExcludedFromBOM();
    const bool baseExcludedFromSim = aFootprint->IsExcludedFromSim();
    const bool baseExcludedFromPosFiles = aFootprint->IsExcludedFromPosFiles();

    for( const auto& [variantName, variant] : aFootprint->GetVariants() )
    {
        m_out->Print( "(variant (name %s)", m_out->Quotew( variantName ).c_str() );

        if( variant.GetDNP() != baseDnp )
            KICAD_FORMAT::FormatBool( m_out, "dnp", variant.GetDNP() );

        if( variant.GetExcludedFromBOM() != baseExcludedFromBOM )
            KICAD_FORMAT::FormatBool( m_out, "exclude_from_bom", variant.GetExcludedFromBOM() );

        if( variant.GetExcludedFromSim() != baseExcludedFromSim )
            KICAD_FORMAT::FormatBool( m_out, "exclude_from_sim", variant.GetExcludedFromSim() );

        if( variant.GetExcludedFromPosFiles() != baseExcludedFromPosFiles )
        {
            KICAD_FORMAT::FormatBool( m_out, "exclude_from_pos_files",
                                      variant.GetExcludedFromPosFiles() );
        }

        for( const auto& [fieldName, fieldValue] : variant.GetFields() )
        {
            const PCB_FIELD* baseField = aFootprint->GetField( fieldName );
            const wxString baseValue = baseField ? baseField->GetText() : wxString();

            if( fieldValue == baseValue )
                continue;

            m_out->Print( "(field (name %s) (value %s))",
                          m_out->Quotew( fieldName ).c_str(),
                          m_out->Quotew( fieldValue ).c_str() );
        }

        m_out->Print( ")" );
    }

    KICAD_FORMAT::FormatBool( m_out, "embedded_fonts",
                              aFootprint->GetEmbeddedFiles()->GetAreFontsEmbedded() );

    if( !aFootprint->GetEmbeddedFiles()->IsEmpty() )
        aFootprint->WriteEmbeddedFiles( *m_out, !( m_ctl & CTL_FOR_BOARD ) );

    // Save extruded 3D body info.
    for( const PCB_3D_BODY* bodyItem : aFootprint->Bodies() )
    {
        if( bodyItem->GetExtruded()->m_height <= 0 )
            continue;

        const EXTRUDED_3D_BODY* body = bodyItem->GetExtruded();
        m_out->Print( "(model" );
        m_out->Print( "(type extruded)" );
        KICAD_FORMAT::FormatUuid( m_out, bodyItem->m_Uuid );
        KICAD_FORMAT::FormatBool( m_out, "hide", !body->m_show );
        m_out->Print( "(overall_height %s)", formatInternalUnits( body->m_height ).c_str() );
        m_out->Print( "(body_pcb_gap %s)", formatInternalUnits( body->m_standoff ).c_str() );

        if( body->m_layer == UNSELECTED_LAYER )
            m_out->Print( "(layer pad_bbox)" );
        else if( body->m_layer != UNDEFINED_LAYER )
            m_out->Print( "(layer %s)", m_out->Quotew( LSET::Name( body->m_layer ) ).c_str() );
        else
            m_out->Print( "(layer auto)" );

        {
            static const char* matNames[] = { "plastic", "matte", "metal", "copper" };
            m_out->Print( "(material %s)", matNames[static_cast<int>( body->m_material )] );
        }

        if( body->m_color != KIGFX::COLOR4D::UNSPECIFIED )
        {
            m_out->Print( "(color %s %s %s %s)", FormatDouble2Str( body->m_color.r ).c_str(),
                          FormatDouble2Str( body->m_color.g ).c_str(), FormatDouble2Str( body->m_color.b ).c_str(),
                          FormatDouble2Str( body->m_color.a ).c_str() );
        }
        else
        {
            m_out->Print( "(color unspecified)" );
        }

        m_out->Print( "(offset (xyz %s %s %s))", FormatDouble2Str( body->m_offset.x ).c_str(),
                      FormatDouble2Str( body->m_offset.y ).c_str(), FormatDouble2Str( body->m_offset.z ).c_str() );

        m_out->Print( "(scale (xyz %s %s %s))", FormatDouble2Str( body->m_scale.x ).c_str(),
                      FormatDouble2Str( body->m_scale.y ).c_str(), FormatDouble2Str( body->m_scale.z ).c_str() );

        m_out->Print( "(rotate (xyz %s %s %s))", FormatDouble2Str( body->m_rotation.x ).c_str(),
                      FormatDouble2Str( body->m_rotation.y ).c_str(), FormatDouble2Str( body->m_rotation.z ).c_str() );

        m_out->Print( ")" );
    }

    // Save 3D info.
    auto bs3D = aFootprint->Models().begin();
    auto es3D = aFootprint->Models().end();

    while( bs3D != es3D )
    {
        if( !bs3D->m_Filename.IsEmpty() )
        {
            m_out->Print( "(model %s", m_out->Quotew( bs3D->m_Filename ).c_str() );

            if( !bs3D->m_Show )
                KICAD_FORMAT::FormatBool( m_out, "hide", !bs3D->m_Show );

            if( bs3D->m_Opacity != 1.0 )
                m_out->Print( "%s", fmt::format("(opacity {:.4f})", bs3D->m_Opacity).c_str() );

            m_out->Print( "(offset (xyz %s %s %s))",
                          FormatDouble2Str( bs3D->m_Offset.x ).c_str(),
                          FormatDouble2Str( bs3D->m_Offset.y ).c_str(),
                          FormatDouble2Str( bs3D->m_Offset.z ).c_str() );

            m_out->Print( "(scale (xyz %s %s %s))",
                          FormatDouble2Str( bs3D->m_Scale.x ).c_str(),
                          FormatDouble2Str( bs3D->m_Scale.y ).c_str(),
                          FormatDouble2Str( bs3D->m_Scale.z ).c_str() );

            m_out->Print( "(rotate (xyz %s %s %s))",
                          FormatDouble2Str( bs3D->m_Rotation.x ).c_str(),
                          FormatDouble2Str( bs3D->m_Rotation.y ).c_str(),
                          FormatDouble2Str( bs3D->m_Rotation.z ).c_str() );

            m_out->Print( ")" );
        }

        ++bs3D;
    }

    KICAD_FORMAT::FormatCustomProperties( m_out, *aFootprint );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::formatLayers( LSET aLayerMask, bool aEnumerateLayers, bool aIsZone ) const
{
    static const LSET cu_all( LSET::AllCuMask() );
    static const LSET fr_bk(  { B_Cu, F_Cu } );
    static const LSET adhes(  { B_Adhes, F_Adhes } );
    static const LSET paste(  { B_Paste, F_Paste } );
    static const LSET silks(  { B_SilkS, F_SilkS } );
    static const LSET mask(   { B_Mask, F_Mask } );
    static const LSET crt_yd( { B_CrtYd, F_CrtYd } );
    static const LSET fab(    { B_Fab, F_Fab } );

    LSET cu_board_mask = LSET::AllCuMask( m_board ? m_board->GetCopperLayerCount() : MAX_CU_LAYERS );

    std::string output;

    if( !aEnumerateLayers )
    {
        // If all copper layers present on the board are enabled, then output the wildcard
        if( ( aLayerMask & cu_board_mask ) == cu_board_mask )
        {
            output += ' ' + m_out->Quotew( "*.Cu" );

            // Clear all copper bits because pads might have internal layers that aren't part of the
            // board enabled, and we don't want to output those in the layers listing if we already
            // output the wildcard.
            aLayerMask &= ~cu_all;
        }
        else if( ( aLayerMask & cu_board_mask ) == fr_bk )
        {
            if( aIsZone )
                output += ' ' + m_out->Quotew( "F&B.Cu" );
            else
                output += ' ' + m_out->Quotew( "*.Cu" );

            aLayerMask &= ~fr_bk;
        }

        if( ( aLayerMask & adhes ) == adhes )
        {
            output += ' ' + m_out->Quotew( "*.Adhes" );
            aLayerMask &= ~adhes;
        }

        if( ( aLayerMask & paste ) == paste )
        {
            output += ' ' + m_out->Quotew( "*.Paste" );
            aLayerMask &= ~paste;
        }

        if( ( aLayerMask & silks ) == silks )
        {
            output += ' ' + m_out->Quotew( "*.SilkS" );
            aLayerMask &= ~silks;
        }

        if( ( aLayerMask & mask ) == mask )
        {
            output += ' ' + m_out->Quotew( "*.Mask" );
            aLayerMask &= ~mask;
        }

        if( ( aLayerMask & crt_yd ) == crt_yd )
        {
            output += ' ' + m_out->Quotew( "*.CrtYd" );
            aLayerMask &= ~crt_yd;
        }

        if( ( aLayerMask & fab ) == fab )
        {
            output += ' ' + m_out->Quotew( "*.Fab" );
            aLayerMask &= ~fab;
        }
    }

    // output any individual layers not handled in wildcard combos above
    for( int layer = 0; layer < PCB_LAYER_ID_COUNT; ++layer )
    {
        if( aLayerMask[layer] )
            output += ' ' + m_out->Quotew( LSET::Name( PCB_LAYER_ID( layer ) ) );
    }

    m_out->Print( "(layers %s)", output.c_str() );
}


void PCB_IO_KICAD_SEXPR::format( const PAD* aPad ) const
{
    const BOARD*     board = aPad->GetBoard();
    const FOOTPRINT* parentFP = aPad->GetParentFootprint();

    auto shapeName =
        [&]( PCB_LAYER_ID aLayer )
        {
            switch( aPad->GetShape( aLayer ) )
            {
            case PAD_SHAPE::CIRCLE:          return "circle";
            case PAD_SHAPE::RECTANGLE:       return "rect";
            case PAD_SHAPE::OVAL:            return "oval";
            case PAD_SHAPE::TRAPEZOID:       return "trapezoid";
            case PAD_SHAPE::CHAMFERED_RECT:
            case PAD_SHAPE::ROUNDRECT:       return "roundrect";
            case PAD_SHAPE::CUSTOM:          return "custom";

            default:
                THROW_IO_ERRORF( _( "unknown pad type: %d" ), aPad->GetShape( aLayer ) );
            }
        };

    const char* type = nullptr;

    switch( aPad->GetAttribute() )
    {
    case PAD_ATTRIB::PTH:           type = "thru_hole";      break;
    case PAD_ATTRIB::SMD:           type = "smd";            break;
    case PAD_ATTRIB::CONN:          type = "connect";        break;
    case PAD_ATTRIB::NON_COMPONENT: type = "non_component";  break;
    case PAD_ATTRIB::NPTH:          type = "np_thru_hole";   break;

    default:
        THROW_IO_ERRORF( _( "unknown pad attribute: %d" ), aPad->GetAttribute() );
    }

    const char* property = nullptr;

    switch( aPad->GetProperty() )
    {
    case PAD_PROP::NONE:                                                  break;  // could be "none"
    case PAD_PROP::BGA:              property = "pad_prop_bga";           break;
    case PAD_PROP::FIDUCIAL_GLBL:    property = "pad_prop_fiducial_glob"; break;
    case PAD_PROP::FIDUCIAL_LOCAL:   property = "pad_prop_fiducial_loc";  break;
    case PAD_PROP::TESTPOINT:        property = "pad_prop_testpoint";     break;
    case PAD_PROP::HEATSINK:         property = "pad_prop_heatsink";      break;
    case PAD_PROP::CASTELLATED:      property = "pad_prop_castellated";   break;
    case PAD_PROP::MECHANICAL:       property = "pad_prop_mechanical";    break;
    case PAD_PROP::PRESSFIT:         property = "pad_prop_pressfit";      break;

    default:
        THROW_IO_ERRORF( _( "unknown pad property: %d" ), aPad->GetProperty() );
    }

    const char* simElectricalType = nullptr;

    switch( aPad->GetSimElectricalType() )
    {
    case PAD_SIM_ELECTRICAL_TYPE::SOURCE: simElectricalType = "source"; break;
    case PAD_SIM_ELECTRICAL_TYPE::SINK:   simElectricalType = "sink";   break;
    default:                              simElectricalType = nullptr;  break;
    }

    m_out->Print( "(pad %s %s %s",
                  m_out->Quotew( aPad->GetNumber() ).c_str(),
                  type,
                  shapeName( F_Cu ) );

    m_out->Print( "(at %s %s)",
                  formatInternalUnits( aPad->GetFPRelativePosition() ).c_str(),
                  aPad->GetOrientation().IsZero() ? ""
                                                  : EDA_UNIT_UTILS::FormatAngle( aPad->GetOrientation() ).c_str() );

    // Write the stored library size directly: it is the footprint-frame value the parser
    // reads back, and avoids a bake/unbake that is not the inverse of GetSize() for a
    // pad rotated within the footprint.
    m_out->Print( "(size %s)", formatInternalUnits( aPad->Padstack().Size( F_Cu ) ).c_str() );

    if( aPad->GetDelta( F_Cu ).x != 0 || aPad->GetDelta( F_Cu ).y != 0 )
        m_out->Print( "(rect_delta %s)", formatInternalUnits( aPad->GetDelta( F_Cu ) ).c_str() );

    const VECTOR2I  drill = aPad->GetDrillShape() == PAD_DRILL_SHAPE::CIRCLE
                                                                ? unbakeSizeUniform( aPad->GetDrillSize(), parentFP )
                                                                : unbakeSize( aPad->GetDrillSize(), parentFP );
    VECTOR2I        shapeoffset = aPad->GetOffset( F_Cu );
    bool            forceShapeOffsetOutput = false;

    aPad->Padstack().ForEachUniqueLayer(
            [&]( PCB_LAYER_ID layer )
            {
                if( aPad->GetOffset( layer ) != shapeoffset )
                    forceShapeOffsetOutput = true;
            } );

    if( drill.x > 0 || drill.y > 0 || shapeoffset.x != 0 || shapeoffset.y != 0 || forceShapeOffsetOutput )
    {
        m_out->Print( "(drill" );

        if( aPad->GetDrillShape() == PAD_DRILL_SHAPE::OBLONG )
            m_out->Print( " oval" );

        if( drill.x > 0 )
            m_out->Print( " %s", formatInternalUnits( drill.x ).c_str() );

        if( drill.y > 0 && drill.x != drill.y )
            m_out->Print( " %s", formatInternalUnits( drill.y ).c_str() );

        // NOTE: Shape offest is a property of the copper shape, not of the drill, but this was put
        // in the file format under the drill section.  So, it is left here to minimize file format
        // changes, but note that the other padstack layers (if present) will have an offset stored
        // separately.
        if( shapeoffset.x != 0 || shapeoffset.y != 0 || forceShapeOffsetOutput )
            m_out->Print( "(offset %s)", formatInternalUnits( aPad->Padstack().Offset( F_Cu ) ).c_str() );

        m_out->Print( ")" );
    }


    if( aPad->Padstack().SecondaryDrill().size.x > 0 && aPad->Padstack().SecondaryDrill().start != UNDEFINED_LAYER )
    {
        m_out->Print( "(backdrill (size %s) (layers %s %s))",
                        formatInternalUnits( aPad->Padstack().SecondaryDrill().size.x ).c_str(),
                        m_out->Quotew( LSET::Name( aPad->Padstack().SecondaryDrill().start ) ).c_str(),
                        m_out->Quotew( LSET::Name( aPad->Padstack().SecondaryDrill().end ) ).c_str() );
    }

    if( aPad->Padstack().TertiaryDrill().size.x > 0 && aPad->Padstack().TertiaryDrill().start != UNDEFINED_LAYER )
    {
        m_out->Print( "(tertiary_drill (size %s) (layers %s %s))",
                        formatInternalUnits( aPad->Padstack().TertiaryDrill().size.x ).c_str(),
                        m_out->Quotew( LSET::Name( aPad->Padstack().TertiaryDrill().start ) ).c_str(),
                        m_out->Quotew( LSET::Name( aPad->Padstack().TertiaryDrill().end ) ).c_str() );
    }

    auto formatPostMachining =
            [&]( const char* aName, const PADSTACK::POST_MACHINING_PROPS& aProps )
            {
                if( !aProps.mode.has_value() || aProps.mode == PAD_DRILL_POST_MACHINING_MODE::NOT_POST_MACHINED )
                    return;

                m_out->Print( "(%s %s",
                              aName,
                              aProps.mode == PAD_DRILL_POST_MACHINING_MODE::COUNTERBORE ? "counterbore"
                                                                                        : "countersink" );

                if( aProps.size > 0 )
                    m_out->Print( " (size %s)", formatInternalUnits( aProps.size ).c_str() );

                if( aProps.depth > 0 )
                    m_out->Print( " (depth %s)", formatInternalUnits( aProps.depth ).c_str() );

                if( aProps.angle > 0 )
                    m_out->Print( " (angle %s)", FormatDouble2Str( aProps.angle / 10.0 ).c_str() );

                m_out->Print( ")" );
            };

    formatPostMachining( "front_post_machining", aPad->Padstack().FrontPostMachining() );
    formatPostMachining( "back_post_machining", aPad->Padstack().BackPostMachining() );

    // Add pad property, if exists.
    if( property )
        m_out->Print( "(property %s)", property );

    if( simElectricalType )
        m_out->Print( "(sim_electrical_type %s)", simElectricalType );

    formatLayers( aPad->GetLayerSet(), false /* enumerate layers */ );

    if( aPad->GetAttribute() == PAD_ATTRIB::PTH )
    {
        KICAD_FORMAT::FormatBool( m_out, "remove_unused_layers", aPad->GetRemoveUnconnected() );

        if( aPad->GetRemoveUnconnected() )
        {
            KICAD_FORMAT::FormatBool( m_out, "keep_end_layers", aPad->GetKeepTopBottom() );

            if( board )     // Will be nullptr in footprint library
            {
                m_out->Print( "(zone_layer_connections" );

                for( PCB_LAYER_ID layer : board->GetEnabledLayers().CuStack() )
                {
                    if( aPad->GetZoneLayerOverride( layer ) == ZLO_FORCE_FLASHED )
                        m_out->Print( " %s", m_out->Quotew( LSET::Name( layer ) ).c_str() );
                }

                m_out->Print( ")" );
            }
        }
    }

    auto formatCornerProperties =
            [&]( PCB_LAYER_ID aLayer )
            {
                // Output the radius ratio for rounded and chamfered rect pads
                if( aPad->GetShape( aLayer ) == PAD_SHAPE::ROUNDRECT
                    || aPad->GetShape( aLayer ) == PAD_SHAPE::CHAMFERED_RECT)
                {
                    m_out->Print( "(roundrect_rratio %s)",
                                  FormatDouble2Str( aPad->GetRoundRectRadiusRatio( aLayer ) ).c_str() );
                }

                // Output the chamfer corners for chamfered rect pads
                if( aPad->GetShape( aLayer ) == PAD_SHAPE::CHAMFERED_RECT)
                {
                    m_out->Print( "(chamfer_ratio %s)",
                                  FormatDouble2Str( aPad->GetChamferRectRatio( aLayer ) ).c_str() );

                    m_out->Print( "(chamfer" );

                    if( ( aPad->GetChamferPositions( aLayer ) & RECT_CHAMFER_TOP_LEFT ) )
                        m_out->Print( " top_left" );

                    if( ( aPad->GetChamferPositions( aLayer ) & RECT_CHAMFER_TOP_RIGHT ) )
                        m_out->Print( " top_right" );

                    if( ( aPad->GetChamferPositions( aLayer ) & RECT_CHAMFER_BOTTOM_LEFT ) )
                        m_out->Print( " bottom_left" );

                    if( ( aPad->GetChamferPositions( aLayer ) & RECT_CHAMFER_BOTTOM_RIGHT ) )
                        m_out->Print( " bottom_right" );

                    m_out->Print( ")" );
                }

            };

    // For normal padstacks, this is the one and only set of properties.  For complex ones, this
    // will represent the front layer properties, and other layers will be formatted below
    formatCornerProperties( F_Cu );

    // Unconnected pad is default net so don't save it.
    if( !( m_ctl & CTL_OMIT_PAD_NETS ) && aPad->GetNetCode() > 0 )
        m_out->Print( "(net %s)", m_out->Quotew( aPad->GetNetname() ).c_str() );

    // Pin functions and types are closely related to nets, so if CTL_OMIT_NETS is set, omit
    // them as well (for instance when saved from library editor).
    if( !( m_ctl & CTL_OMIT_PAD_NETS ) )
    {
        if( !aPad->GetPinFunction().IsEmpty() )
            m_out->Print( "(pinfunction %s)", m_out->Quotew( aPad->GetPinFunction() ).c_str() );

        if( !aPad->GetPinType().IsEmpty() )
            m_out->Print( "(pintype %s)", m_out->Quotew( aPad->GetPinType() ).c_str() );
    }

    if( aPad->GetPadToDieLength() != 0 )
    {
        m_out->Print( "(die_length %s)",
                      formatInternalUnits( aPad->GetPadToDieLength() ).c_str() );
    }

    if( aPad->GetPadToDieDelay() != 0 )
    {
        m_out->Print( "(die_delay %s)",
                      formatInternalUnits( aPad->GetPadToDieDelay(), EDA_DATA_TYPE::TIME ).c_str() );
    }

    if( aPad->GetLocalSolderMaskMargin().has_value() )
    {
        m_out->Print( "(solder_mask_margin %s)",
                      formatInternalUnits( aPad->GetLocalSolderMaskMargin().value() ).c_str() );
    }

    if( aPad->GetLocalSolderPasteMargin().has_value() )
    {
        m_out->Print( "(solder_paste_margin %s)",
                      formatInternalUnits( aPad->GetLocalSolderPasteMargin().value() ).c_str() );
    }

    if( aPad->GetLocalSolderPasteMarginRatio().has_value() )
    {
        m_out->Print( "(solder_paste_margin_ratio %s)",
                      FormatDouble2Str( aPad->GetLocalSolderPasteMarginRatio().value() ).c_str() );
    }

    if( aPad->GetLocalClearance().has_value() )
    {
        m_out->Print( "(clearance %s)",
                      formatInternalUnits( aPad->GetLocalClearance().value() ).c_str() );
    }

    if( aPad->GetLocalZoneConnection( F_Cu ) != ZONE_CONNECTION::INHERITED )
    {
        m_out->Print( "(zone_connect %d)",
                      static_cast<int>( aPad->GetLocalZoneConnection( F_Cu ) ) );
    }

    if( aPad->GetLocalThermalSpokeWidthOverride( F_Cu ).has_value() )
    {
        m_out->Print( "(thermal_bridge_width %s)",
                      formatInternalUnits( aPad->GetLocalThermalSpokeWidthOverride( F_Cu ).value() ).c_str() );
    }

    if( aPad->GetThermalSpokeAngle( F_Cu ) != aPad->Padstack().DefaultThermalSpokeAngleForShape( F_Cu ) )
    {
        m_out->Print( "(thermal_bridge_angle %s)",
                      EDA_UNIT_UTILS::FormatAngle( aPad->GetThermalSpokeAngle( F_Cu ) ).c_str() );
    }

    if( aPad->GetLocalThermalGapOverride( F_Cu ).has_value() )
    {
        m_out->Print( "(thermal_gap %s)",
                      formatInternalUnits( aPad->GetLocalThermalGapOverride( F_Cu ).value() ).c_str() );
    }

    auto anchorShape =
            [&]( PCB_LAYER_ID aLayer )
            {
                switch( aPad->GetAnchorPadShape( aLayer ) )
                {
                case PAD_SHAPE::RECTANGLE:  return "rect";
                default:
                case PAD_SHAPE::CIRCLE:     return "circle";
                }
            };

    auto formatPrimitives =
            [&]( PCB_LAYER_ID aLayer )
            {
                m_out->Print( "(primitives" );

                // Output all basic shapes
                for( const std::shared_ptr<PCB_SHAPE>& primitive : aPad->GetPrimitives( aLayer ) )
                {
                    const SHAPE_T libShape = primitive->GetLibraryShape();

                    switch( libShape )
                    {
                    case SHAPE_T::SEGMENT:
                        if( primitive->IsProxyItem() )
                        {
                            m_out->Print( "(gr_vector (start %s) (end %s)",
                                          formatInternalUnits( primitive->GetLibraryStart() ).c_str(),
                                          formatInternalUnits( primitive->GetLibraryEnd() ).c_str() );
                        }
                        else
                        {
                            m_out->Print( "(gr_line (start %s) (end %s)",
                                          formatInternalUnits( primitive->GetLibraryStart() ).c_str(),
                                          formatInternalUnits( primitive->GetLibraryEnd() ).c_str() );
                        }
                        break;

                    case SHAPE_T::RECTANGLE:
                        if( primitive->IsProxyItem() )
                        {
                            m_out->Print( "(gr_bbox (start %s) (end %s)",
                                          formatInternalUnits( primitive->GetLibraryStart() ).c_str(),
                                          formatInternalUnits( primitive->GetLibraryEnd() ).c_str() );
                        }
                        else
                        {
                            m_out->Print( "(gr_rect (start %s) (end %s)",
                                          formatInternalUnits( primitive->GetLibraryStart() ).c_str(),
                                          formatInternalUnits( primitive->GetLibraryEnd() ).c_str() );

                            if( primitive->GetCornerRadius() > 0 )
                            {
                                m_out->Print( " (radius %s)",
                                              formatInternalUnits( primitive->GetLibraryCornerRadius() ).c_str() );
                            }
                        }
                        break;

                    case SHAPE_T::ARC:
                        m_out->Print( "(gr_arc (start %s) (mid %s) (end %s)",
                                      formatInternalUnits( primitive->GetLibraryStart() ).c_str(),
                                      formatInternalUnits( primitive->GetLibraryArcMid() ).c_str(),
                                      formatInternalUnits( primitive->GetLibraryEnd() ).c_str() );
                        break;

                    case SHAPE_T::CIRCLE:
                        m_out->Print( "(gr_circle (center %s) (end %s)",
                                      formatInternalUnits( primitive->GetLibraryStart() ).c_str(),
                                      formatInternalUnits( primitive->GetLibraryEnd() ).c_str() );
                        break;

                    case SHAPE_T::BEZIER:
                        // Pad primitives are stored in raw library coordinates and read back
                        // raw, so emit library coordinates like the other primitive types above.
                        m_out->Print( "(gr_curve (pts (xy %s) (xy %s) (xy %s) (xy %s))",
                                      formatInternalUnits( primitive->GetLibraryStart() ).c_str(),
                                      formatInternalUnits( primitive->GetLibraryBezierC1() ).c_str(),
                                      formatInternalUnits( primitive->GetLibraryBezierC2() ).c_str(),
                                      formatInternalUnits( primitive->GetLibraryEnd() ).c_str() );
                        break;

                    case SHAPE_T::POLY:
                        if( primitive->IsPolyShapeValid() )
                        {
                            const SHAPE_POLY_SET    poly = primitive->GetLibraryPolyShape();
                            const SHAPE_LINE_CHAIN& outline = poly.Outline( 0 );

                            m_out->Print( "(gr_poly" );
                            formatPolyPts( outline );
                        }
                        break;

                    default:
                        break;
                    }

                    if( !primitive->IsProxyItem() )
                        m_out->Print( "(width %s)", formatInternalUnits( primitive->GetWidth() ).c_str() );

                    // The filled flag represents if a solid fill is present on circles,
                    // rectangles and polygons
                    if( libShape == SHAPE_T::POLY || libShape == SHAPE_T::RECTANGLE || libShape == SHAPE_T::CIRCLE )
                    {
                        KICAD_FORMAT::FormatBool( m_out, "fill", primitive->IsSolidFill() );
                    }

                    m_out->Print( ")" );
                }

                m_out->Print( ")" );   // end of (primitives
            };

    if( aPad->GetShape( F_Cu ) == PAD_SHAPE::CUSTOM )
    {
        m_out->Print( "(options" );

        if( aPad->GetCustomShapeInZoneOpt() == CUSTOM_SHAPE_ZONE_MODE::CONVEXHULL )
            m_out->Print( "(clearance convexhull)" );
        else
            m_out->Print( "(clearance outline)" );

        // Output the anchor pad shape (circle/rect)
        m_out->Print( "(anchor %s)", anchorShape( F_Cu ) );

        m_out->Print( ")");  // end of (options ...

        // Output graphic primitive of the pad shape
        formatPrimitives( F_Cu );
    }

    if( !isDefaultTeardropParameters( aPad->GetTeardropParams() ) )
        formatTeardropParameters( aPad->GetTeardropParams() );

    if( aPad->Padstack().FrontOuterLayers().has_solder_mask.has_value()
        || aPad->Padstack().BackOuterLayers().has_solder_mask.has_value() )
    {
        m_out->Print( 0, " (tenting " );
        KICAD_FORMAT::FormatOptBool( m_out, "front",
                                     aPad->Padstack().FrontOuterLayers().has_solder_mask );
        KICAD_FORMAT::FormatOptBool( m_out, "back",
                                     aPad->Padstack().BackOuterLayers().has_solder_mask );
        m_out->Print( 0, ")" );
    }

    KICAD_FORMAT::FormatUuid( m_out, aPad->m_Uuid );

    // TODO: Refactor so that we call formatPadLayer( ALL_LAYERS ) above instead of redundant code
    auto formatPadLayer =
            [&]( PCB_LAYER_ID aLayer )
            {
                const PADSTACK& padstack = aPad->Padstack();

                m_out->Print( "(shape %s)", shapeName( aLayer ) );

                m_out->Print( "(size %s)", formatInternalUnits( padstack.Size( aLayer ) ).c_str() );

                const VECTOR2I& delta = aPad->GetDelta( aLayer );

                if( delta.x != 0 || delta.y != 0 )
                    m_out->Print( "(rect_delta %s)", formatInternalUnits( delta ).c_str() );

                shapeoffset = aPad->GetOffset( aLayer );

                if( shapeoffset.x != 0 || shapeoffset.y != 0 )
                    m_out->Print( "(offset %s)", formatInternalUnits( padstack.Offset( aLayer ) ).c_str() );

                formatCornerProperties( aLayer );

                if( aPad->GetShape( aLayer ) == PAD_SHAPE::CUSTOM )
                {
                    m_out->Print( "(options" );

                    if( aPad->GetCustomShapeInZoneOpt() == CUSTOM_SHAPE_ZONE_MODE::CONVEXHULL )
                        m_out->Print( "(clearance convexhull)" );
                    else
                        m_out->Print( "(clearance outline)" );

                    // Output the anchor pad shape (circle/rect)
                    m_out->Print( "(anchor %s)", anchorShape( aLayer ) );

                    m_out->Print( ")" ); // end of (options ...

                    // Output graphic primitive of the pad shape
                    formatPrimitives( aLayer );
                }

                EDA_ANGLE defaultLayerAngle = ANGLE_90;

                if( aPad->GetShape( aLayer ) == PAD_SHAPE::CIRCLE
                    || (   aPad->GetShape( aLayer ) == PAD_SHAPE::CUSTOM
                        && aPad->GetAnchorPadShape( aLayer ) == PAD_SHAPE::CIRCLE ) )
                {
                    defaultLayerAngle = ANGLE_45;
                }

                EDA_ANGLE layerSpokeAngle = padstack.ThermalSpokeAngle( aLayer );

                if( layerSpokeAngle != defaultLayerAngle )
                {
                    m_out->Print( "(thermal_bridge_angle %s)",
                                  EDA_UNIT_UTILS::FormatAngle( layerSpokeAngle ).c_str() );
                }

                if( padstack.ThermalGap( aLayer ).has_value() )
                {
                    m_out->Print( "(thermal_gap %s)",
                                  formatInternalUnits( *padstack.ThermalGap( aLayer ) ).c_str() );
                }

                if( padstack.ThermalSpokeWidth( aLayer ).has_value() )
                {
                    m_out->Print( "(thermal_bridge_width %s)",
                                  formatInternalUnits( *padstack.ThermalSpokeWidth( aLayer ) ).c_str() );
                }

                if( padstack.Clearance( aLayer ).has_value() )
                {
                    m_out->Print( "(clearance %s)",
                                  formatInternalUnits( *padstack.Clearance( aLayer ) ).c_str() );
                }

                if( padstack.ZoneConnection( aLayer ).has_value() )
                {
                    m_out->Print( "(zone_connect %d)",
                                  static_cast<int>( *padstack.ZoneConnection( aLayer ) ) );
                }
            };


    if( aPad->Padstack().Mode() != PADSTACK::MODE::NORMAL )
    {
        if( aPad->Padstack().Mode() == PADSTACK::MODE::FRONT_INNER_BACK )
        {
            m_out->Print( "(padstack (mode front_inner_back)" );

            m_out->Print( "(layer \"Inner\"" );
            formatPadLayer( PADSTACK::INNER_LAYERS );
            m_out->Print( ")" );
            m_out->Print( "(layer \"B.Cu\"" );
            formatPadLayer( B_Cu );
            m_out->Print( ")" );
        }
        else
        {
            m_out->Print( "(padstack (mode custom)" );

            int layerCount = board ? board->GetCopperLayerCount() : MAX_CU_LAYERS;

            for( PCB_LAYER_ID layer : LAYER_RANGE( F_Cu, B_Cu, layerCount ) )
            {
                if( layer == F_Cu )
                    continue;

                // Without a board there is no layer count, so list only the layers the pad defines
                if( !board && !aPad->Padstack().HasExplicitDefinitionForLayer( layer ) )
                    continue;

                m_out->Print( "(layer %s", m_out->Quotew( LSET::Name( layer ) ).c_str() );
                formatPadLayer( layer );
                m_out->Print( ")" );
            }
        }

        m_out->Print( ")" );
    }

    KICAD_FORMAT::FormatCustomProperties( m_out, *aPad );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::format( const PCB_BARCODE* aBarcode ) const
{
    wxCHECK_RET( aBarcode != nullptr && m_out != nullptr, "" );

    m_out->Print( "(barcode" );

    if( aBarcode->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    m_out->Print( "(at %s %s)",
                  formatInternalUnits( aBarcode->GetPosition() ).c_str(),
                  EDA_UNIT_UTILS::FormatAngle( aBarcode->GetAngle() ).c_str() );

    formatLayer( aBarcode->GetLayer() );

    m_out->Print( "(size %s %s)",
                  formatInternalUnits( aBarcode->GetWidth() ).c_str(),
                  formatInternalUnits( aBarcode->GetHeight() ).c_str() );

    m_out->Print( "(text %s)", m_out->Quotew( aBarcode->GetText() ).c_str() );

    m_out->Print( "(text_height %s)", formatInternalUnits( aBarcode->GetTextSize() ).c_str() );

    const char* typeStr = "code39";

    switch( aBarcode->GetKind() )
    {
    case BARCODE_T::CODE_39:       typeStr = "code39";     break;
    case BARCODE_T::CODE_128:      typeStr = "code128";    break;
    case BARCODE_T::DATA_MATRIX:   typeStr = "datamatrix"; break;
    case BARCODE_T::QR_CODE:       typeStr = "qr";         break;
    case BARCODE_T::MICRO_QR_CODE: typeStr = "microqr";    break;
    }

    m_out->Print( "(type %s)", typeStr );

    if( aBarcode->GetKind() == BARCODE_T::QR_CODE
        || aBarcode->GetKind() == BARCODE_T::MICRO_QR_CODE )
    {
        const char* eccStr = "L";
        switch( aBarcode->GetErrorCorrection() )
        {
        case BARCODE_ECC_T::L: eccStr = "L"; break;
        case BARCODE_ECC_T::M: eccStr = "M"; break;
        case BARCODE_ECC_T::Q: eccStr = "Q"; break;
        case BARCODE_ECC_T::H: eccStr = "H"; break;
        }

        m_out->Print( "(ecc_level %s)", eccStr );
    }

    KICAD_FORMAT::FormatBool( m_out, "hide", !aBarcode->GetShowText() );
    KICAD_FORMAT::FormatBool( m_out, "knockout", aBarcode->IsKnockout() );

    if( aBarcode->GetMargin().x != 0 || aBarcode->GetMargin().y != 0 )
    {
        m_out->Print( "(margins %s %s)", formatInternalUnits( aBarcode->GetMargin().x ).c_str(),
                      formatInternalUnits( aBarcode->GetMargin().y ).c_str() );
    }

    KICAD_FORMAT::FormatUuid( m_out, aBarcode->m_Uuid );

    KICAD_FORMAT::FormatCustomProperties( m_out, *aBarcode );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::format( const PCB_TEXT* aText ) const
{
    FOOTPRINT*       parentFP = aText->GetParentFootprint();
    std::string      prefix;
    std::string      type;
    VECTOR2I         pos = aText->GetTextPos();
    // Match the Type() dispatch in Format(); a field body is headerless, so it is only valid
    // inside the (property ...) its caller opened
    const PCB_FIELD* field = aText->Type() == PCB_FIELD_T ? static_cast<const PCB_FIELD*>( aText )
                                                          : nullptr;

    // Always format dimension text as gr_text
    if( dynamic_cast<const PCB_DIMENSION_BASE*>( aText ) )
        parentFP = nullptr;

    if( parentFP )
    {
        prefix = "fp";
        type = "user";

        pos = parentFP->GetTransform().InverseApply( pos );
    }
    else
    {
        prefix = "gr";
    }

    if( !field )
    {
        m_out->Print( "(%s_text %s %s",
                        prefix.c_str(),
                        type.c_str(),
                        m_out->Quotew( aText->GetText() ).c_str() );
    }

    if( aText->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    m_out->Print( "(at %s %s)",
                  formatInternalUnits( pos ).c_str(),
                  EDA_UNIT_UTILS::FormatAngle( aText->GetTextAngle() ).c_str() );

    if( parentFP && !aText->IsKeepUpright() )
        KICAD_FORMAT::FormatBool( m_out, "unlocked", true );

    formatLayer( aText->GetLayer(), aText->IsKnockout() );

    if( field && !field->IsVisible() )
        KICAD_FORMAT::FormatBool( m_out, "hide", true );

    KICAD_FORMAT::FormatUuid( m_out, aText->m_Uuid );

    // Currently, texts have no specific color and no hyperlink.
    // so ensure they are never written in kicad_pcb file
    int ctl_flags = CTL_OMIT_COLOR | CTL_OMIT_HYPERLINK;

    if( parentFP )
    {
        // Footprint text accessors return board-frame sizes, so format the stored library-frame attributes
        EDA_TEXT libText( pcbIUScale );
        libText.SetAttributes( aText->GetAttributes() );
        libText.Format( m_out, ctl_flags );
    }
    else
    {
        aText->EDA_TEXT::Format( m_out, ctl_flags );
    }

    if( aText->GetFont() && aText->GetFont()->IsOutline() )
        formatRenderCache( aText );

    KICAD_FORMAT::FormatCustomProperties( m_out, *aText );

    if( !field )
        m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::format( const PCB_TEXTBOX* aTextBox ) const
{
    FOOTPRINT*  parentFP = aTextBox->GetParentFootprint();

    m_out->Print( "(%s %s",
                  aTextBox->Type() == PCB_TABLECELL_T ? "table_cell"
                                                      : parentFP ? "fp_text_box"
                                                                 : "gr_text_box",
                  m_out->Quotew( aTextBox->GetText() ).c_str() );

    if( aTextBox->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    // Use the lib-frame shape. The board-frame shape can flip to POLY for
    // rendering when the FP rotation is non-cardinal.
    SHAPE_T libShape = aTextBox->GetLibraryShape();

    if( libShape == SHAPE_T::RECTANGLE )
    {
        m_out->Print( "(start %s) (end %s)", formatInternalUnits( aTextBox->GetLibraryStart() ).c_str(),
                      formatInternalUnits( aTextBox->GetLibraryEnd() ).c_str() );
    }
    else if( libShape == SHAPE_T::POLY )
    {
        // Fall back to the runtime polygon if the lib copy was never seeded.
        const SHAPE_POLY_SET& libPoly = aTextBox->GetLibPoly();
        const bool            haveLibPoly = libPoly.OutlineCount() > 0;
        const SHAPE_POLY_SET& poly = haveLibPoly ? libPoly : aTextBox->GetPolyShape();

        if( poly.OutlineCount() > 0 )
            formatPolyPts( poly.Outline( 0 ), haveLibPoly ? nullptr : parentFP );
    }
    else
    {
        UNIMPLEMENTED_FOR( aTextBox->SHAPE_T_asString() );
    }

    m_out->Print( "(margins %s %s %s %s)",
                  formatInternalUnits( aTextBox->GetMarginLeft() ).c_str(),
                  formatInternalUnits( aTextBox->GetMarginTop() ).c_str(),
                  formatInternalUnits( aTextBox->GetMarginRight() ).c_str(),
                  formatInternalUnits( aTextBox->GetMarginBottom() ).c_str() );

    if( const PCB_TABLECELL* cell = dynamic_cast<const PCB_TABLECELL*>( aTextBox ) )
        m_out->Print( "(span %d %d)", cell->GetColSpan(), cell->GetRowSpan() );

    EDA_ANGLE angle = aTextBox->GetTextAngle();

    if( parentFP )
    {
        angle -= parentFP->GetOrientation();
        angle.Normalize720();
    }

    if( !angle.IsZero() )
        m_out->Print( "(angle %s)", EDA_UNIT_UTILS::FormatAngle( angle ).c_str() );

    formatLayer( aTextBox->GetLayer() );

    KICAD_FORMAT::FormatUuid( m_out, aTextBox->m_Uuid );

    aTextBox->EDA_TEXT::Format( m_out, 0 );

    if( aTextBox->Type() != PCB_TABLECELL_T )
    {
        KICAD_FORMAT::FormatBool( m_out, "border", aTextBox->IsBorderEnabled() );
        aTextBox->GetStroke().Format( m_out, pcbIUScale );
    }

    KICAD_FORMAT::FormatBool( m_out, "knockout", aTextBox->IsKnockout() );

    if( aTextBox->GetFont() && aTextBox->GetFont()->IsOutline() )
        formatRenderCache( aTextBox );

    KICAD_FORMAT::FormatCustomProperties( m_out, *aTextBox );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::formatTableData( const PCB_TABLE* aTable ) const
{
    // Carries geometry and cells only. Identity belongs to whatever encloses this, or a
    // drill chart would write its uuid and layer twice and the second copy would win on load
    m_out->Print( "(column_count %d)", aTable->GetColCount() );

    m_out->Print( "(border" );
    KICAD_FORMAT::FormatBool( m_out, "external", aTable->StrokeExternal() );
    KICAD_FORMAT::FormatBool( m_out, "header", aTable->StrokeHeaderSeparator() );

    if( aTable->StrokeExternal() || aTable->StrokeHeaderSeparator() )
        aTable->GetBorderStroke().Format( m_out, pcbIUScale );

    m_out->Print( ")" );                // Close `border` token.

    m_out->Print( "(separators" );
    KICAD_FORMAT::FormatBool( m_out, "rows", aTable->StrokeRows() );
    KICAD_FORMAT::FormatBool( m_out, "cols", aTable->StrokeColumns() );

    if( aTable->StrokeRows() || aTable->StrokeColumns() )
        aTable->GetSeparatorsStroke().Format( m_out, pcbIUScale );

    m_out->Print( ")" );               // Close `separators` token.

    m_out->Print( "(column_widths" );

    for( int col = 0; col < aTable->GetColCount(); ++col )
        m_out->Print( " %s", formatInternalUnits( aTable->GetColWidth( col ) ).c_str() );

    m_out->Print( ")" );

    m_out->Print( "(row_heights" );

    for( int row = 0; row < aTable->GetRowCount(); ++row )
        m_out->Print( " %s", formatInternalUnits( aTable->GetRowHeight( row ) ).c_str() );

    m_out->Print( ")" );

    m_out->Print( "(cells" );

    for( PCB_TABLECELL* cell : aTable->GetCells() )
        format( static_cast<PCB_TEXTBOX*>( cell ) );

    m_out->Print( ")" );        // Close `cells` token.

    KICAD_FORMAT::FormatCustomProperties( m_out, *aTable );
}


void PCB_IO_KICAD_SEXPR::format( const PCB_DRILL_MAP* aMap ) const
{
    wxCHECK_RET( aMap != nullptr && m_out != nullptr, "" );

    m_out->Print( "(drill_map " );

    KICAD_FORMAT::FormatUuid( m_out, aMap->m_Uuid );

    if( aMap->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    formatLayer( aMap->GetLayer() );

    // An offset applied to every mark, not a place of its own. Zero puts the marks on their
    // holes
    m_out->Print( "(offset %s)", formatInternalUnits( aMap->GetOffset() ).c_str() );
    m_out->Print( "(size %s)", formatInternalUnits( aMap->GetSymbolSize() ).c_str() );

    if( aMap->GetAllSpans() )
    {
        m_out->Print( "(span all)" );
    }
    else
    {
        m_out->Print( "(span " );
        formatDrillSpan( m_out, aMap->GetSpan() );
        m_out->Print( ")" );
    }

    KICAD_FORMAT::FormatBool( m_out, "outline_slots", aMap->GetOutlineSlots() );
    KICAD_FORMAT::FormatBool( m_out, "guide_cross", aMap->GetGuideCross() );
    KICAD_FORMAT::FormatCustomProperties( m_out, *aMap );

    m_out->Print( ")" );        // Close `drill_map` token.
}


void PCB_IO_KICAD_SEXPR::format( const PCB_GENERATED_TABLE* aTable ) const
{
    wxCHECK_RET( aTable != nullptr && m_out != nullptr, "" );

    switch( aTable->Type() )
    {
    case PCB_DRILL_CHART_T:   m_out->Print( "(drill_chart " );   break;
    case PCB_STACKUP_TABLE_T: m_out->Print( "(stackup_table " ); break;

    default:
        wxFAIL_MSG( wxT( "Unhandled generated table type " ) + aTable->GetClass() );
        return;
    }

    KICAD_FORMAT::FormatUuid( m_out, aTable->m_Uuid );

    if( aTable->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    formatLayer( aTable->GetLayer() );

    // Anything the reader would arrive at on its own is left out. A table nobody has
    // reconfigured is a handful of bytes rather than a page of them
    const GENERATED_TABLE_SCHEMA& schema = aTable->Schema();

    if( aTable->GetUnits() != schema.DefaultUnits() )
        m_out->Print( "(units %s)", GeneratedTableUnitsToken( aTable->GetUnits() ) );

    if( aTable->GetPrecision() != schema.DefaultPrecision() )
        m_out->Print( "(precision %d)", aTable->GetPrecision() );

    for( const GENERATED_TABLE_COLUMN& col : aTable->AllColumns() )
    {
        const GENERATED_TABLE_COLUMN_DEF* def = schema.Find( col.m_Id );

        m_out->Print( "(column (id %s)", schema.Token( col.m_Id ) );

        // Compared against the def's own literal, never DefaultColumn()'s translated text, so
        // a heading written under one UI language reads back unchanged under another
        if( !def || col.m_Heading != wxString( def->m_Heading ) )
            m_out->Print( "(name %s)", m_out->Quotew( col.m_Heading ).c_str() );

        if( !def || col.m_Align != def->m_Align )
            m_out->Print( "(justify %s)", GeneratedTableAlignToken( col.m_Align ) );

        if( col.m_Width > 0 )
            m_out->Print( "(width %s)", formatInternalUnits( col.m_Width ).c_str() );

        if( !col.m_Visible )
            KICAD_FORMAT::FormatBool( m_out, "hide", true );

        m_out->Print( ")" );
    }

    if( !aTable->RowKeys().empty() )
    {
        // What each row reports, so a rebuild after the board has changed can hand a row's
        // formatting to the row that still reports the same thing
        m_out->Print( "(row_keys" );

        for( const auto& [row, key] : aTable->RowKeys() )
            m_out->Print( "(key %d %s)", row, m_out->Quotew( wxString::FromUTF8( key ) ).c_str() );

        m_out->Print( ")" );
    }

    formatGeneratedTableExtras( aTable );

    // The geometry and cells a generated table shares with any other table, written the same way
    formatTableData( aTable );

    m_out->Print( ")" );        // Close the table's kind token
}


void PCB_IO_KICAD_SEXPR::formatGeneratedTableExtras( const PCB_GENERATED_TABLE* aTable ) const
{
    switch( aTable->Type() )
    {
    case PCB_DRILL_CHART_T:
    {
        const PCB_DRILL_CHART*     chart = static_cast<const PCB_DRILL_CHART*>( aTable );
        const DRILL_CHART_TEMPLATE defaults = DRILL_CHART_TEMPLATE::MakeDefault();
        const DRILL_CHART_FILTER&  filter = chart->Filter();

        if( !( filter == DRILL_CHART_FILTER() ) )
        {
            m_out->Print( "(filter" );
            KICAD_FORMAT::FormatBool( m_out, "plated", filter.m_Plated );
            KICAD_FORMAT::FormatBool( m_out, "npth", filter.m_NonPlated );
            KICAD_FORMAT::FormatBool( m_out, "vias", filter.m_Vias );
            KICAD_FORMAT::FormatBool( m_out, "slots", filter.m_Slots );
            KICAD_FORMAT::FormatBool( m_out, "backdrill", filter.m_Backdrills );
            KICAD_FORMAT::FormatBool( m_out, "castellated", filter.m_Castellated );
            m_out->Print( ")" );
        }

        if( chart->GetShowTotals() != defaults.GetShowTotals() )
            KICAD_FORMAT::FormatBool( m_out, "totals", chart->GetShowTotals() );

        if( chart->GetSymbolColumn() >= 0 && !chart->RowShapes().empty() )
        {
            // Generated payload, like the cell text. A shape mark has no text of its own, so
            // without this the symbol column comes back blank
            m_out->Print( "(row_shapes (column %d)", chart->GetSymbolColumn() );

            for( const auto& [row, shapeIndex] : chart->RowShapes() )
                m_out->Print( "(shape %d %d)", row, shapeIndex );

            m_out->Print( ")" );
        }

        break;
    }

    default:
        break;
    }
}


void PCB_IO_KICAD_SEXPR::format( const PCB_TABLE* aTable ) const
{
    wxCHECK_RET( aTable != nullptr && m_out != nullptr, "" );

    m_out->Print( "(table " );

    KICAD_FORMAT::FormatUuid( m_out, aTable->m_Uuid );

    if( aTable->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    formatLayer( aTable->GetLayer() );

    formatTableData( aTable );

    m_out->Print( ")" );        // Close `table` token.
}


void PCB_IO_KICAD_SEXPR::format( const PCB_GROUP* aGroup ) const
{
    wxArrayString memberIds;

    // Validate member pointers against the board cache to avoid use-after-free on dangling
    // pointers (e.g. when a group held a reference to a deleted item).  This validation only
    // applies when the group itself is part of m_board; for groups created off-board (e.g. a
    // DeepClone() used by the clipboard) the cache contains the originals, not our clones, so
    // skip the validation in that case and trust the member pointers.
    //
    // IsItemIndexedById() is explicitly safe to call on possibly-dangling pointers.
    bool validateAgainstBoard = m_board && m_board->IsItemIndexedById( aGroup );

    memberIds.Alloc( aGroup->GetItems().size() );

    for( EDA_ITEM* member : aGroup->GetItems() )
    {
        if( !validateAgainstBoard
                || m_board->IsItemIndexedById( static_cast<const BOARD_ITEM*>( member ) ) )
        {
            memberIds.Add( member->m_Uuid.AsString() );
        }
    }

    if( memberIds.empty() )
        return;

    m_out->Print( "(group %s", m_out->Quotew( aGroup->GetName() ).c_str() );

    KICAD_FORMAT::FormatUuid( m_out, aGroup->m_Uuid );

    if( aGroup->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    if( aGroup->HasDesignBlockLink() )
        m_out->Print( "(lib_id \"%s\")", aGroup->GetDesignBlockLibId().Format().c_str() );

    memberIds.Sort();

    m_out->Print( "(members" );

    for( const wxString& memberId : memberIds )
        m_out->Print( " %s", m_out->Quotew( memberId ).c_str() );

    m_out->Print( ")" );        // Close `members` token.

    KICAD_FORMAT::FormatCustomProperties( m_out, *aGroup );
    m_out->Print( ")" );        // Close `group` token.
}


void PCB_IO_KICAD_SEXPR::format( const PCB_CONSTRAINT* aConstraint ) const
{
    const std::vector<CONSTRAINT_MEMBER>& members = aConstraint->GetMembers();

    if( members.empty() )
        return;

    // Members are KIID references (not pointers), so unlike format(PCB_GROUP*) there is no
    // use-after-free risk: every member is written verbatim, including one whose item was deleted,
    // so the constraint round-trips in its error state rather than silently losing the reference.
    m_out->Print( "(constraint (type %s)", ConstraintTypeToken( aConstraint->GetConstraintType() ) );

    KICAD_FORMAT::FormatUuid( m_out, aConstraint->m_Uuid );

    m_out->Print( "(members" );

    for( const CONSTRAINT_MEMBER& member : members )
    {
        // Only VERTEX carries an ordinal others stay two-token
        if( member.m_anchor == CONSTRAINT_ANCHOR::VERTEX )
        {
            m_out->Print( "(member %s %s %d)", m_out->Quotew( member.m_item.AsString() ).c_str(),
                          ConstraintAnchorToken( member.m_anchor ), member.m_index );
        }
        else
        {
            m_out->Print( "(member %s %s)", m_out->Quotew( member.m_item.AsString() ).c_str(),
                          ConstraintAnchorToken( member.m_anchor ) );
        }
    }

    m_out->Print( ")" );        // Close `members` token.

    if( aConstraint->HasValue() )
    {
        // Length/radius values are stored in IU but written in mm like every other dimension;
        // angle values are written verbatim in degrees.
        double value = *aConstraint->GetValue();

        if( ConstraintValueIsLength( aConstraint->GetConstraintType() ) )
            value /= pcbIUScale.IU_PER_MM;

        m_out->Print( "(value %s)", FormatDouble2Str( value ).c_str() );
    }

    if( !aConstraint->IsDriving() )
        KICAD_FORMAT::FormatBool( m_out, "driving", false );

    KICAD_FORMAT::FormatCustomProperties( m_out, *aConstraint );
    m_out->Print( ")" );        // Close `constraint` token.
}


void PCB_IO_KICAD_SEXPR::format( const PCB_GENERATOR* aGenerator ) const
{
    // Some conditions appear to still be creating ghost tuning patterns.  Don't save them.
    // A microvia stack with no members is the same kind of ghost: it reloads with no size, so
    // it can be neither seen nor picked, and with no net to rebuild its vias on.
    if( aGenerator->GetItems().empty()
        && ( aGenerator->GetGeneratorType() == wxT( "tuning_pattern" )
             || aGenerator->GetGeneratorType() == wxT( "via_stack" ) ) )
    {
        return;
    }

    m_out->Print( "(generated" );

    KICAD_FORMAT::FormatUuid( m_out, aGenerator->m_Uuid );

    m_out->Print( "(type %s) (name %s) (layer %s)",
                  TO_UTF8( aGenerator->GetGeneratorType() ),
                  m_out->Quotew( aGenerator->GetName() ).c_str(),
                  m_out->Quotew( LSET::Name( aGenerator->GetLayer() ) ).c_str() );

    if( aGenerator->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    for( const auto& [key, value] : aGenerator->GetProperties() )
    {
        if( value.CheckType<double>() || value.CheckType<int>() || value.CheckType<long>()
            || value.CheckType<long long>() )
        {
            double val;

            if( !value.GetAs( &val ) )
                continue;

            std::string buf = fmt::format( "{:.10g}", val );

            // Don't quote numbers
            m_out->Print( "(%s %s)", key.c_str(), buf.c_str() );
        }
        else if( value.CheckType<bool>() )
        {
            bool val;
            value.GetAs( &val );

            KICAD_FORMAT::FormatBool( m_out, key, val );
        }
        else if( value.CheckType<VECTOR2I>() )
        {
            VECTOR2I val;
            value.GetAs( &val );

            m_out->Print( "(%s (xy %s))",
                          key.c_str(),
                          formatInternalUnits( val ).c_str() );
        }
        else if( value.CheckType<SHAPE_LINE_CHAIN>() )
        {
            SHAPE_LINE_CHAIN val;
            value.GetAs( &val );

            m_out->Print( "(%s ", key.c_str() );
            formatPolyPts( val );
            m_out->Print( ")" );
        }
        else if( value.CheckType<std::vector<VECTOR2I>>() )
        {
            // Unitless integer pairs
            std::vector<VECTOR2I> val;
            value.GetAs( &val );

            m_out->Print( "(%s (cells", key.c_str() );

            for( const VECTOR2I& cell : val )
                m_out->Print( "(ij %d %d)", cell.x, cell.y );

            m_out->Print( "))" );
        }
        else
        {
            wxString val;

            if( value.CheckType<wxString>() )
            {
                value.GetAs( &val );
            }
            else if( value.CheckType<std::string>() )
            {
                std::string str;
                value.GetAs( &str );

                val = wxString::FromUTF8( str );
            }

            m_out->Print( "(%s %s)", key.c_str(), m_out->Quotew( val ).c_str() );
        }
    }

    std::vector<std::pair<wxString, const BOARD_ITEM*>> templateItems = aGenerator->GetTemplateItems();

    if( !templateItems.empty() )
    {
        m_out->Print( "(templates" );

        for( const auto& [name, item] : templateItems )
        {
            if( !item )
                continue;

            m_out->Print( "(template (name %s)", m_out->Quotew( name ).c_str() );
            Format( item );
            m_out->Print( ")" ); // Close `template` token.
        }

        m_out->Print( ")" ); // Close `templates` token.
    }

    wxArrayString memberIds;

    for( EDA_ITEM* member : aGenerator->GetItems() )
        memberIds.Add( member->m_Uuid.AsString() );

    memberIds.Sort();

    m_out->Print( "(members" );

    for( const wxString& memberId : memberIds )
        m_out->Print( " %s", m_out->Quotew( memberId ).c_str() );

    m_out->Print( ")" );        // Close `members` token.

    KICAD_FORMAT::FormatCustomProperties( m_out, *aGenerator );
    m_out->Print( ")" );        // Close `generated` token.
}


void PCB_IO_KICAD_SEXPR::format( const PCB_TRACK* aTrack ) const
{
    if( aTrack->Type() == PCB_VIA_T )
    {
        PCB_LAYER_ID  layer1, layer2;

        const PCB_VIA* via = static_cast<const PCB_VIA*>( aTrack );
        const BOARD*   board = via->GetBoard();

        wxCHECK_RET( board != nullptr, wxT( "Via has no parent." ) );

        m_out->Print( "(via" );

        via->LayerPair( &layer1, &layer2 );

        switch( via->GetViaType() )
        {
        case VIATYPE::THROUGH: //  Default shape not saved.
            break;

        case VIATYPE::BLIND:
            m_out->Print( " blind " );
            break;

        case VIATYPE::BURIED:
            m_out->Print( " buried " );
            break;

        case VIATYPE::MICROVIA:
            m_out->Print( " micro " );
            break;

        default:
            THROW_IO_ERRORF( _( "unknown via type %d"  ), via->GetViaType() );
        }

        m_out->Print( "(at %s) (size %s)",
                      formatInternalUnits( aTrack->GetStart() ).c_str(),
                      formatInternalUnits( via->GetWidth( F_Cu ) ).c_str() );

        // Old boards were using UNDEFINED_DRILL_DIAMETER value in file for via drill when
        // via drill was the netclass value.
        // recent boards always set the via drill to the actual value, but now we need to
        // always store the drill value, because netclass value is not stored in the board file.
        // Otherwise the drill value of some (old) vias can be unknown
        if( via->GetDrill() != UNDEFINED_DRILL_DIAMETER )
            m_out->Print( "(drill %s)", formatInternalUnits( via->GetDrill() ).c_str() );
        else
            m_out->Print( "(drill %s)", formatInternalUnits( via->GetDrillValue() ).c_str() );

        if( via->Padstack().SecondaryDrill().size.x > 0 && via->Padstack().SecondaryDrill().start != UNDEFINED_LAYER )
        {
            m_out->Print( "(backdrill (size %s) (layers %s %s))",
                          formatInternalUnits( via->Padstack().SecondaryDrill().size.x ).c_str(),
                          m_out->Quotew( LSET::Name( via->Padstack().SecondaryDrill().start ) ).c_str(),
                          m_out->Quotew( LSET::Name( via->Padstack().SecondaryDrill().end ) ).c_str() );
        }

        if( via->Padstack().TertiaryDrill().size.x > 0 && via->Padstack().TertiaryDrill().start != UNDEFINED_LAYER )
        {
            m_out->Print( "(tertiary_drill (size %s) (layers %s %s))",
                          formatInternalUnits( via->Padstack().TertiaryDrill().size.x ).c_str(),
                          m_out->Quotew( LSET::Name( via->Padstack().TertiaryDrill().start ) ).c_str(),
                          m_out->Quotew( LSET::Name( via->Padstack().TertiaryDrill().end ) ).c_str() );
        }

        auto formatPostMachining = [&]( const char* aName, const PADSTACK::POST_MACHINING_PROPS& aProps )
        {
            if( !aProps.mode.has_value() || aProps.mode == PAD_DRILL_POST_MACHINING_MODE::NOT_POST_MACHINED )
                return;

            m_out->Print( "(%s %s", aName,
                            aProps.mode == PAD_DRILL_POST_MACHINING_MODE::COUNTERBORE ? "counterbore" : "countersink" );

            if( aProps.size > 0 )
                m_out->Print( " (size %s)", formatInternalUnits( aProps.size ).c_str() );

            if( aProps.depth > 0 )
                m_out->Print( " (depth %s)", formatInternalUnits( aProps.depth ).c_str() );

            if( aProps.angle > 0 )
                m_out->Print( " (angle %s)", FormatDouble2Str( aProps.angle / 10.0 ).c_str() );

            m_out->Print( ")" );
        };

        formatPostMachining( "front_post_machining", via->Padstack().FrontPostMachining() );
        formatPostMachining( "back_post_machining", via->Padstack().BackPostMachining() );

        m_out->Print( "(layers %s %s)",
                      m_out->Quotew( LSET::Name( layer1 ) ).c_str(),
                      m_out->Quotew( LSET::Name( layer2 ) ).c_str() );

        switch( via->Padstack().UnconnectedLayerMode() )
        {
        case UNCONNECTED_LAYER_MODE::REMOVE_ALL:
            KICAD_FORMAT::FormatBool( m_out, "remove_unused_layers", true );
            KICAD_FORMAT::FormatBool( m_out, "keep_end_layers", false );
            break;

        case UNCONNECTED_LAYER_MODE::REMOVE_EXCEPT_START_AND_END:
            KICAD_FORMAT::FormatBool( m_out, "remove_unused_layers", true );
            KICAD_FORMAT::FormatBool( m_out, "keep_end_layers", true );
            break;

        case UNCONNECTED_LAYER_MODE::START_END_ONLY:
            KICAD_FORMAT::FormatBool( m_out, "start_end_only", true );
            break;

        case UNCONNECTED_LAYER_MODE::KEEP_ALL:
            break;
        }

        if( via->IsLocallyLocked() )
            KICAD_FORMAT::FormatBool( m_out, "locked", true );

        if( via->GetIsFree() )
            KICAD_FORMAT::FormatBool( m_out, "free", true );

        if( via->GetRemoveUnconnected() )
        {
            m_out->Print( "(zone_layer_connections" );

            for( PCB_LAYER_ID layer : board->GetEnabledLayers().CuStack() )
            {
                if( via->GetZoneLayerOverride( layer ) == ZLO_FORCE_FLASHED )
                    m_out->Print( " %s", m_out->Quotew( LSET::Name( layer ) ).c_str() );
            }

            m_out->Print( ")" );
        }

        const PADSTACK& padstack = via->Padstack();

        if( padstack.FrontOuterLayers().has_solder_mask.has_value()
            || padstack.BackOuterLayers().has_solder_mask.has_value() )
        {
            m_out->Print( 0, " (tenting " );
            KICAD_FORMAT::FormatOptBool( m_out, "front",
                                         padstack.FrontOuterLayers().has_solder_mask );
            KICAD_FORMAT::FormatOptBool( m_out, "back",
                                         padstack.BackOuterLayers().has_solder_mask );
            m_out->Print( 0, ")" );
        }

        if( padstack.Drill().is_capped.has_value() )
            KICAD_FORMAT::FormatOptBool( m_out, "capping", padstack.Drill().is_capped );

        if( padstack.FrontOuterLayers().has_covering.has_value()
            || padstack.BackOuterLayers().has_covering.has_value() )
        {
            m_out->Print( 0, " (covering " );
            KICAD_FORMAT::FormatOptBool( m_out, "front",
                                         padstack.FrontOuterLayers().has_covering );
            KICAD_FORMAT::FormatOptBool( m_out, "back",
                                         padstack.BackOuterLayers().has_covering );
            m_out->Print( 0, ")" );
        }

        if( padstack.FrontOuterLayers().has_plugging.has_value()
            || padstack.BackOuterLayers().has_plugging.has_value() )
        {
            m_out->Print( 0, " (plugging " );
            KICAD_FORMAT::FormatOptBool( m_out, "front",
                                         padstack.FrontOuterLayers().has_plugging );
            KICAD_FORMAT::FormatOptBool( m_out, "back",
                                         padstack.BackOuterLayers().has_plugging );
            m_out->Print( 0, ")" );
        }

        if( padstack.Drill().is_filled.has_value() )
            KICAD_FORMAT::FormatOptBool( m_out, "filling", padstack.Drill().is_filled );

        if( padstack.Mode() != PADSTACK::MODE::NORMAL )
        {
            m_out->Print( "(padstack" );

            if( padstack.Mode() == PADSTACK::MODE::FRONT_INNER_BACK )
            {
                m_out->Print( "(mode front_inner_back)" );

                m_out->Print( "(layer \"Inner\"" );
                m_out->Print( "(size %s)",
                              formatInternalUnits( padstack.Size( PADSTACK::INNER_LAYERS ).x ).c_str() );
                m_out->Print( ")" );
                m_out->Print( "(layer \"B.Cu\"" );
                m_out->Print( "(size %s)",
                              formatInternalUnits( padstack.Size( B_Cu ).x ).c_str() );
                m_out->Print( ")" );
            }
            else
            {
                m_out->Print( "(mode custom)" );

                for( PCB_LAYER_ID layer : LAYER_RANGE( F_Cu, B_Cu, board->GetCopperLayerCount() ) )
                {
                    if( layer == F_Cu )
                        continue;

                    m_out->Print( "(layer %s", m_out->Quotew( LSET::Name( layer ) ).c_str() );
                    m_out->Print( "(size %s)",
                                  formatInternalUnits( padstack.Size( layer ).x ).c_str() );
                    m_out->Print( ")" );
                }
            }

            m_out->Print( ")" );
        }

        if( !isDefaultTeardropParameters( via->GetTeardropParams() ) )
            formatTeardropParameters( via->GetTeardropParams() );
    }
    else
    {
        if( aTrack->Type() == PCB_ARC_T )
        {
            const PCB_ARC* arc = static_cast<const PCB_ARC*>( aTrack );

            m_out->Print( "(arc (start %s) (mid %s) (end %s) (width %s)",
                          formatInternalUnits( arc->GetStart() ).c_str(),
                          formatInternalUnits( arc->GetMid() ).c_str(),
                          formatInternalUnits( arc->GetEnd() ).c_str(),
                          formatInternalUnits( arc->GetWidth() ).c_str() );
        }
        else
        {
            m_out->Print( "(segment (start %s) (end %s) (width %s)",
                          formatInternalUnits( aTrack->GetStart() ).c_str(),
                          formatInternalUnits( aTrack->GetEnd() ).c_str(),
                          formatInternalUnits( aTrack->GetWidth() ).c_str() );
        }

        if( aTrack->IsLocallyLocked() )
            KICAD_FORMAT::FormatBool( m_out, "locked", true );

        if( aTrack->GetLayerSet().count() > 1 )
            formatLayers( aTrack->GetLayerSet(), false /* enumerate layers */ );
        else
            formatLayer( aTrack->GetLayer() );

        if( aTrack->HasSolderMask()
                && aTrack->GetLocalSolderMaskMargin().has_value()
                && IsExternalCopperLayer( aTrack->GetLayer() ) )
        {
            m_out->Print( "(solder_mask_margin %s)",
                          formatInternalUnits( aTrack->GetLocalSolderMaskMargin().value() ).c_str() );
        }
    }

    if( !( m_ctl & CTL_OMIT_PAD_NETS ) )
        m_out->Print( "(net %s)", m_out->Quotew( aTrack->GetNetname() ).c_str() );

    KICAD_FORMAT::FormatUuid( m_out, aTrack->m_Uuid );
    KICAD_FORMAT::FormatCustomProperties( m_out, *aTrack );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::format( const ZONE* aZone ) const
{
    if( aZone->GetIsRuleArea() )
        formatRuleArea( aZone );
    else
        formatCopperOrGraphicalZone( aZone );
}


void PCB_IO_KICAD_SEXPR::formatCopperOrGraphicalZone( const ZONE* aZone ) const
{
    m_out->Print( "(zone" );

    if( !( m_ctl & CTL_OMIT_PAD_NETS ) && aZone->IsOnCopperLayer() && aZone->GetNetCode() > 0 )
        m_out->Print( "(net %s)", m_out->Quotew( aZone->GetNetname() ).c_str() );

    formatZoneHeader( aZone );

    if( aZone->GetAssignedPriority() > 0 )
        m_out->Print( "(priority %d)", aZone->GetAssignedPriority() );

    // Add teardrop keywords in file: (attr (teardrop (type xxx))) where xxx is the teardrop type
    if( aZone->IsTeardropArea() )
    {
        m_out->Print( "(attr (teardrop (type %s)))",
                      aZone->GetTeardropAreaType() == TEARDROP_TYPE::TD_VIAPAD ? "padvia"
                                                                               : "track_end" );
    }

    m_out->Print( "(connect_pads" );

    switch( aZone->GetPadConnection() )
    {
    default:
    case ZONE_CONNECTION::THERMAL: // Default option not saved or loaded.
        break;

    case ZONE_CONNECTION::THT_THERMAL:
        m_out->Print( " thru_hole_only" );
        break;

    case ZONE_CONNECTION::FULL:
        m_out->Print( " yes" );
        break;

    case ZONE_CONNECTION::NONE:
        m_out->Print( " no" );
        break;
    }

    m_out->Print( "(clearance %s)",
                  formatInternalUnits( aZone->GetLocalClearance().value() ).c_str() );

    m_out->Print( ")" );

    m_out->Print( "(min_thickness %s)",
                  formatInternalUnits( aZone->GetMinThickness() ).c_str() );

    m_out->Print( "(fill" );

    // Default is not filled.
    if( aZone->IsFilled() )
        m_out->Print( " yes" );

    // Default is polygon filled.
    if( aZone->GetFillMode() == ZONE_FILL_MODE::HATCH_PATTERN )
        m_out->Print( "(mode hatch)" );
    else if( aZone->GetFillMode() == ZONE_FILL_MODE::COPPER_THIEVING )
        m_out->Print( "(mode thieving)" );

    if( !aZone->IsTeardropArea() )
    {
        m_out->Print( "(thermal_gap %s) (thermal_bridge_width %s)",
                      formatInternalUnits( aZone->GetThermalReliefGap() ).c_str(),
                      formatInternalUnits( aZone->GetThermalReliefSpokeWidth() ).c_str() );
    }

    if( aZone->GetCornerSmoothingType() != ZONE_SETTINGS::CORNER_SMOOTHING::NO_SMOOTHING )
    {
        switch( aZone->GetCornerSmoothingType() )
        {
        case ZONE_SETTINGS::CORNER_SMOOTHING::CHAMFER:
            m_out->Print( "(smoothing chamfer)" );
            break;

        case ZONE_SETTINGS::CORNER_SMOOTHING::FILLET:
            m_out->Print( "(smoothing fillet)" );
            break;

        default:
            THROW_IO_ERRORF( _( "unknown zone corner smoothing type %d"  ), aZone->GetCornerSmoothingType() );
        }

        if( aZone->GetCornerRadius() != 0 )
            m_out->Print( "(radius %s)", formatInternalUnits( aZone->GetCornerRadius() ).c_str() );
    }

    m_out->Print( "(island_removal_mode %d)",
                  static_cast<int>( aZone->GetIslandRemovalMode() ) );

    if( aZone->GetIslandRemovalMode() == ISLAND_REMOVAL_MODE::AREA )
    {
        m_out->Print( "(island_area_min %s)",
                      formatInternalUnits( aZone->GetMinIslandArea() / pcbIUScale.IU_PER_MM ).c_str() );
    }

    if( aZone->GetFillMode() == ZONE_FILL_MODE::HATCH_PATTERN )
    {
        m_out->Print( "(hatch_thickness %s) (hatch_gap %s) (hatch_orientation %s)",
                      formatInternalUnits( aZone->GetHatchThickness() ).c_str(),
                      formatInternalUnits( aZone->GetHatchGap() ).c_str(),
                      FormatDouble2Str( aZone->GetHatchOrientation().AsDegrees() ).c_str() );

        if( aZone->GetHatchSmoothingLevel() > 0 )
        {
            m_out->Print( "(hatch_smoothing_level %d) (hatch_smoothing_value %s)",
                          aZone->GetHatchSmoothingLevel(),
                          FormatDouble2Str( aZone->GetHatchSmoothingValue() ).c_str() );
        }

        m_out->Print( "(hatch_border_algorithm %s) (hatch_min_hole_area %s)",
                      aZone->GetHatchBorderAlgorithm() ? "hatch_thickness" : "min_thickness",
                      FormatDouble2Str( aZone->GetHatchHoleMinArea() ).c_str() );
    }
    else if( aZone->GetFillMode() == ZONE_FILL_MODE::COPPER_THIEVING )
    {
        const THIEVING_SETTINGS& thieving = aZone->GetThievingSettings();
        const char* patternStr = "dots";

        switch( thieving.pattern )
        {
        case THIEVING_PATTERN::SQUARES: patternStr = "squares"; break;
        case THIEVING_PATTERN::HATCH:   patternStr = "hatch";   break;
        case THIEVING_PATTERN::DOTS:
        default:                        patternStr = "dots";    break;
        }

        m_out->Print( "(thieving (type %s) (size %s) (gap %s) (width %s) "
                      "(stagger %s) (orientation %s))",
                      patternStr,
                      formatInternalUnits( thieving.element_size ).c_str(),
                      formatInternalUnits( thieving.gap ).c_str(),
                      formatInternalUnits( thieving.line_width ).c_str(),
                      thieving.stagger ? "yes" : "no",
                      FormatDouble2Str( thieving.orientation.GetAngle().AsDegrees() ).c_str() );
    }

    m_out->Print( ")" );

    for( const auto& [layer, properties] : aZone->LayerProperties() )
        format( properties, 0, layer );

    formatZonePolygon( aZone );

    // Save the PolysList (filled areas)
    for( PCB_LAYER_ID layer : aZone->GetLayerSet().Seq() )
    {
        const std::shared_ptr<SHAPE_POLY_SET>& fv = aZone->GetFilledPolysList( layer );

        for( int ii = 0; ii < fv->OutlineCount(); ++ii )
        {
            m_out->Print( "(filled_polygon" );
            m_out->Print( "(layer %s)", m_out->Quotew( LSET::Name( layer ) ).c_str() );

            if( aZone->IsIsland( layer, ii ) )
                KICAD_FORMAT::FormatBool( m_out, "island", true );

            const SHAPE_LINE_CHAIN& chain = fv->COutline( ii );

            formatPolyPts( chain );
            m_out->Print( ")" );
        }
    }

    KICAD_FORMAT::FormatCustomProperties( m_out, *aZone );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::formatRuleArea( const ZONE* aZone ) const
{
    m_out->Print( "(zone" );

    formatZoneHeader( aZone );

    // Keepout settings
    m_out->Print( "(keepout (tracks %s) (vias %s) (pads %s) (copperpour %s) (footprints %s))",
                  aZone->GetDoNotAllowTracks() ? "not_allowed" : "allowed",
                  aZone->GetDoNotAllowVias() ? "not_allowed" : "allowed",
                  aZone->GetDoNotAllowPads() ? "not_allowed" : "allowed",
                  aZone->GetDoNotAllowZoneFills() ? "not_allowed" : "allowed",
                  aZone->GetDoNotAllowFootprints() ? "not_allowed" : "allowed" );

    // Multichannel settings
    m_out->Print( "(placement" );
    KICAD_FORMAT::FormatBool( m_out, "enabled", aZone->GetPlacementAreaEnabled() );

    switch( aZone->GetPlacementAreaSourceType() )
    {
    case PLACEMENT_SOURCE_T::SHEETNAME:
        m_out->Print( "(sheetname %s)", m_out->Quotew( aZone->GetPlacementAreaSource() ).c_str() );
        break;
    case PLACEMENT_SOURCE_T::COMPONENT_CLASS:
        m_out->Print( "(component_class %s)", m_out->Quotew( aZone->GetPlacementAreaSource() ).c_str() );
        break;
    case PLACEMENT_SOURCE_T::GROUP_PLACEMENT:
        m_out->Print( "(group %s)", m_out->Quotew( aZone->GetPlacementAreaSource() ).c_str() );
        break;
    // These are transitory and should not be saved
    case PLACEMENT_SOURCE_T::DESIGN_BLOCK: break;
    }

    if( aZone->GetLinkSet() != niluuid )
    {
        const REPEAT_LAYOUT_OPTIONS& opts = aZone->GetRepeatOptions();

        m_out->Print( "(link %s", m_out->Quotew( aZone->GetLinkSet().AsString() ).c_str() );
        KICAD_FORMAT::FormatBool( m_out, "placement", opts.m_copyPlacement );
        KICAD_FORMAT::FormatBool( m_out, "routing", opts.m_copyRouting );
        KICAD_FORMAT::FormatBool( m_out, "connected_routing", opts.m_connectedRoutingOnly );
        KICAD_FORMAT::FormatBool( m_out, "other_items", opts.m_copyOtherItems );
        KICAD_FORMAT::FormatBool( m_out, "group_items", opts.m_groupItems );
        KICAD_FORMAT::FormatBool( m_out, "locked_items", opts.m_includeLockedItems );

        if( opts.m_anchor != niluuid )
            m_out->Print( "(anchor %s)", m_out->Quotew( opts.m_anchor.AsString() ).c_str() );

        m_out->Print( ")" );
    }

    m_out->Print( ")" );

    formatZonePolygon( aZone );

    KICAD_FORMAT::FormatCustomProperties( m_out, *aZone );
    m_out->Print( ")" );
}


void PCB_IO_KICAD_SEXPR::formatZoneHeader( const ZONE* aZone ) const
{
    if( aZone->IsLocallyLocked() )
        KICAD_FORMAT::FormatBool( m_out, "locked", true );

    // If a zone exists on multiple layers, format accordingly
    LSET layers = aZone->GetLayerSet();

    if( aZone->GetBoard() )
        layers &= aZone->GetBoard()->GetEnabledLayers();

    // Always enumerate every layer for a zone on a copper layer
    if( layers.count() > 1 )
        formatLayers( layers, aZone->IsOnCopperLayer(), true );
    else
        formatLayer( aZone->GetFirstLayer() );

    if( !aZone->IsTeardropArea() )
        KICAD_FORMAT::FormatUuid( m_out, aZone->m_Uuid );

    if( !aZone->GetZoneName().empty() && !aZone->IsTeardropArea() )
        m_out->Print( "(name %s)", m_out->Quotew( aZone->GetZoneName() ).c_str() );

    // Save the outline aux info
    std::string hatch;

    switch( aZone->GetHatchStyle() )
    {
    default:
    case ZONE_BORDER_DISPLAY_STYLE::NO_HATCH: hatch = "none"; break;
    case ZONE_BORDER_DISPLAY_STYLE::DIAGONAL_EDGE: hatch = "edge"; break;
    case ZONE_BORDER_DISPLAY_STYLE::DIAGONAL_FULL: hatch = "full"; break;
    }

    m_out->Print( "(hatch %s %s)", hatch.c_str(), formatInternalUnits( aZone->GetBorderHatchPitch() ).c_str() );
}


void PCB_IO_KICAD_SEXPR::formatZonePolygon( const ZONE* aZone ) const
{
    if( aZone->GetNumCorners() )
    {
        SHAPE_POLY_SET::POLYGON poly = aZone->Outline()->Polygon( 0 );

        for( const SHAPE_LINE_CHAIN& chain : poly )
        {
            if( chain.PointCount() == 0 )
                continue;

            m_out->Print( "(polygon" );
            formatPolyPts( chain );
            m_out->Print( ")" );
        }
    }
}


void PCB_IO_KICAD_SEXPR::format( const ZONE_LAYER_PROPERTIES& aZoneLayerProperties, int aNestLevel,
                                 PCB_LAYER_ID aLayer ) const
{
    // Do not store the layer properties if no value is actually set.
    if( !aZoneLayerProperties.hatching_offset.has_value() )
        return;

    m_out->Print( aNestLevel, "(property\n" );
    m_out->Print( aNestLevel, "(layer %s)\n", m_out->Quotew( LSET::Name( aLayer ) ).c_str() );

    if( aZoneLayerProperties.hatching_offset.has_value() )
    {
        m_out->Print( aNestLevel, "(hatch_position (xy %s))",
                      formatInternalUnits( aZoneLayerProperties.hatching_offset.value() ).c_str() );
    }

    m_out->Print( aNestLevel, ")\n" );
}


PCB_IO_KICAD_SEXPR::PCB_IO_KICAD_SEXPR( int aControlFlags ) :
        PCB_IO( wxS( "KiCad" ) ),
        m_cache( nullptr ),
        m_ctl( aControlFlags )
{
    init( nullptr );
    m_out = &m_sf;
}


PCB_IO_KICAD_SEXPR::~PCB_IO_KICAD_SEXPR()
{
    if( m_leakCacheAtExit )
        LSAN_IGNORE( m_cache );
    else
        delete m_cache;
}


void PCB_IO_KICAD_SEXPR::loadBoard( const wxString& aFileName, BOARD& aBoard, bool aIsNewLoad,
                                    const std::map<std::string, UTF8>* aProperties, PROJECT* aProject )
{
    FILE_LINE_READER reader( aFileName );

    unsigned lineCount = 0;

    // Collect the font substitution warnings (RAII - automatically reset on scope exit)
    FONTCONFIG_REPORTER_SCOPE fontconfigScope( &LOAD_INFO_REPORTER::GetInstance() );

    if( m_progressReporter )
    {
        m_progressReporter->Report( wxString::Format( _( "Loading %s..." ), aFileName ) );

        if( !m_progressReporter->KeepRefreshing() )
            THROW_IO_CANCELLED();

        while( reader.ReadLine() )
            lineCount++;

        reader.Rewind();
    }

    DoLoad( reader, aBoard, aIsNewLoad, aProperties, m_progressReporter, lineCount );
}


void PCB_IO_KICAD_SEXPR::DoLoad( LINE_READER& aReader, BOARD& aBoard, bool aIsNewLoad,
                                 const std::map<std::string, UTF8>* aProperties, PROGRESS_REPORTER* aProgressReporter,
                                 unsigned aLineCount )
{
    init( aProperties );

    bool preserveDestinationStackup =
            aProperties && aProperties->contains( PCB_IO_LOAD_PROPERTIES::APPEND_PRESERVE_DESTINATION_STACKUP );

    PCB_IO_KICAD_SEXPR_PARSER parser( &aReader, &aBoard, m_queryUserCallback, aProgressReporter, aLineCount,
                                      preserveDestinationStackup, !aIsNewLoad );

    parser.SetLayerMappingHandler( m_layer_mapping_handler );

    std::set<BOARD_ITEM*>   itemsBefore;
    std::set<NETINFO_ITEM*> netsBefore;

    if( !aIsNewLoad )
    {
        for( BOARD_ITEM* item : aBoard.GetItemSet() )
            itemsBefore.insert( item );

        for( NETINFO_ITEM* net : aBoard.GetNetInfo() )
            netsBefore.insert( net );
    }

    auto revertPartialAppend = [&]()
    {
        if( aIsNewLoad )
            return;

        std::vector<BOARD_ITEM*> addedItems;

        for( BOARD_ITEM* item : aBoard.GetItemSet() )
        {
            if( !itemsBefore.contains( item ) )
                addedItems.push_back( item );
        }

        // Remove everything before deleting anything, group member back pointers
        // must be unlinked while their groups are still alive
        for( BOARD_ITEM* item : addedItems )
            aBoard.Remove( item );

        for( BOARD_ITEM* item : addedItems )
            delete item;

        std::vector<NETINFO_ITEM*> addedNets;

        for( NETINFO_ITEM* net : aBoard.GetNetInfo() )
        {
            if( !netsBefore.contains( net ) )
                addedNets.push_back( net );
        }

        for( NETINFO_ITEM* net : addedNets )
        {
            aBoard.Remove( net );
            delete net;
        }
    };

    BOARD* board = nullptr;

    try
    {
        board = dynamic_cast<BOARD*>( parser.Parse() );
    }
    catch( const FUTURE_FORMAT_ERROR& )
    {
        revertPartialAppend();

        // Don't wrap a FUTURE_FORMAT_ERROR in another
        throw;
    }
    catch( const PARSE_ERROR& parse_error )
    {
        revertPartialAppend();

        if( parser.IsTooRecent() )
            throw FUTURE_FORMAT_ERROR( parse_error, parser.GetRequiredVersion() );
        else
            throw;
    }
    catch( ... )
    {
        revertPartialAppend();
        throw;
    }

    if( board != &aBoard )
    {
        // The parser loaded something that was valid, but wasn't a board.
        THROW_PARSE_ERROR( _( "This file does not contain a PCB." ), parser.CurSource(),
                           parser.CurLine(), parser.CurLineNumber(), parser.CurOffset() );
    }

    // Report any non-fatal parse warnings to the load info reporter
    for( const wxString& warning : parser.GetParseWarnings() )
        LOAD_INFO_REPORTER::GetInstance().Report( warning, RPT_SEVERITY_WARNING );
}


void PCB_IO_KICAD_SEXPR::init( const std::map<std::string, UTF8>* aProperties )
{
    m_board = nullptr;
    m_reader = nullptr;
    m_props = aProperties;
}


void PCB_IO_KICAD_SEXPR::validateCache( const wxString& aLibraryPath, bool checkModified )
{
    // Suppress font substitution warnings (RAII - automatically restored on scope exit)
    FONTCONFIG_REPORTER_SCOPE fontconfigScope( nullptr );

    if( !m_cache || !m_cache->IsPath( aLibraryPath ) || ( checkModified && m_cache->IsModified() ) )
    {
        // a spectacular episode in memory management:
        delete m_cache;
        m_cache = new FP_CACHE( this, aLibraryPath );
        m_cache->Load();
    }
}


void PCB_IO_KICAD_SEXPR::FootprintEnumerate( wxArrayString& aFootprintNames,
                                             const wxString& aLibPath, bool aBestEfforts,
                                             const std::map<std::string, UTF8>* aProperties )
{
    wxDir     dir( aLibPath );
    wxString  errorMsg;

    init( aProperties );

    try
    {
        validateCache( aLibPath );

        if( !dir.IsOpened() )
            THROW_IO_ERRORF( _( "Footprint library '%s' not found." ), aLibPath );
    }
    catch( const IO_CANCELLED& )
    {
        throw;
    }
    catch( const IO_ERROR& ioe )
    {
        errorMsg = ioe.What();
    }

    // Some of the files may have been parsed correctly so we want to add the valid files to
    // the library.

    for( const auto& footprint : m_cache->GetFootprints() )
        aFootprintNames.Add( footprint.first );

    if( !errorMsg.IsEmpty() && !aBestEfforts )
        THROW_IO_ERROR( errorMsg );
}


const FOOTPRINT* PCB_IO_KICAD_SEXPR::getFootprint( const wxString& aLibraryPath,
                                                   const wxString& aFootprintName,
                                                   const std::map<std::string, UTF8>* aProperties,
                                                   bool checkModified )
{
    init( aProperties );

    try
    {
        validateCache( aLibraryPath, checkModified );
    }
    catch( const IO_CANCELLED& )
    {
        throw;
    }
    catch( const IO_ERROR& )
    {
        // do nothing with the error
    }

    auto it = m_cache->GetFootprints().find( aFootprintName );

    if( it == m_cache->GetFootprints().end() )
        return nullptr;

    return it->second->GetFootprint().get();
}


const FOOTPRINT* PCB_IO_KICAD_SEXPR::GetEnumeratedFootprint( const wxString& aLibraryPath,
                                                             const wxString& aFootprintName,
                                                             const std::map<std::string, UTF8>* aProperties )
{
    return getFootprint( aLibraryPath, aFootprintName, aProperties, false );
}


bool PCB_IO_KICAD_SEXPR::FootprintExists( const wxString& aLibraryPath,
                                          const wxString& aFootprintName,
                                          const std::map<std::string, UTF8>* aProperties )
{
    // Note: checking the cache sounds like a good idea, but won't catch files which differ
    // only in case.
    //
    // Since this goes out to the native filesystem, we get platform differences (ie: MSW's
    // case-insensitive filesystem) handled "for free".
    // Warning: footprint names frequently contain a point. So be careful when initializing
    // wxFileName, and use a CTOR with extension specified
    wxFileName footprintFile( aLibraryPath, aFootprintName, FILEEXT::KiCadFootprintFileExtension );

    return footprintFile.Exists();
}


std::unique_ptr<FOOTPRINT> PCB_IO_KICAD_SEXPR::ImportFootprint( const wxString&                    aFootprintPath,
                                                                wxString&                          aFootprintNameOut,
                                                                const std::map<std::string, UTF8>* aProperties )
{
    boost::ptr_map<wxString, FP_CACHE_ENTRY> footprints;

    // Suppress font substitution warnings (RAII - automatically restored on scope exit)
    FONTCONFIG_REPORTER_SCOPE fontconfigScope( nullptr );
    FILE_LINE_READER          reader( aFootprintPath );
    PCB_IO_KICAD_SEXPR_PARSER parser( &reader, nullptr, nullptr );

    parser.ParseFootprintLib( footprints );

    if( footprints.empty() )
        return nullptr;

    auto it = footprints.begin();

    aFootprintNameOut = wxFileName( aFootprintPath ).GetName();
    FOOTPRINT* fp = it->second->GetFootprint().release();
    std::unique_ptr<FOOTPRINT> retv;
    retv.reset( fp );

    return retv;
}


std::unique_ptr<FOOTPRINT> PCB_IO_KICAD_SEXPR::FootprintLoad( const wxString& aLibraryPath,
                                                              const wxString& aFootprintName, bool aKeepUUID,
                                                              const std::map<std::string, UTF8>* aProperties )
{
    // Suppress font substitution warnings (RAII - automatically restored on scope exit)
    FONTCONFIG_REPORTER_SCOPE fontconfigScope( nullptr );

    const FOOTPRINT* footprint = getFootprint( aLibraryPath, aFootprintName, aProperties, true );

    if( footprint )
    {
        std::unique_ptr<FOOTPRINT> copy;

        if( aKeepUUID )
            copy.reset( static_cast<FOOTPRINT*>( footprint->Clone() ) );
        else
            copy.reset( static_cast<FOOTPRINT*>( footprint->Duplicate( IGNORE_PARENT_GROUP ) ) );

        copy->SetParent( nullptr );
        return copy;
    }

    return nullptr;
}


void PCB_IO_KICAD_SEXPR::FootprintSave( const wxString& aLibraryPath, const FOOTPRINT* aFootprint,
                                        const std::map<std::string, UTF8>* aProperties )
{
    init( aProperties );

    // In this public PLUGIN API function, we can safely assume it was
    // called for saving into a library path.
    m_ctl = CTL_FOR_LIBRARY;

    // Support saving to a single-file path like "/tmp/foo.kicad_mod" by treating the directory
    // as the library path and the file base-name as the footprint name.
    wxString  libPath = aLibraryPath;
    wxString  singleFileBaseName;    // without extension
    bool      saveSingleFile = false;

    {
        wxFileName asFile( aLibraryPath );

        if( asFile.GetExt() == FILEEXT::KiCadFootprintFileExtension )
        {
            saveSingleFile = true;
            libPath = asFile.GetPath();
            singleFileBaseName = asFile.GetName();
        }
    }

    validateCache( libPath, !aProperties || !aProperties->contains( "skip_cache_validation" ) );

    if( !m_cache->IsWritable() )
    {
        if( !m_cache->Exists() )
        {
            // Nobody can agree to create it headless, and returning would pass for a save
            if( !Pgm().IsGUI() )
                THROW_IO_ERRORF( _( "Library '%s' does not exist." ), libPath );

            const wxString msg = wxString::Format( _( "Library '%s' does not exist.\n"
                                                      "Would you like to create it?"),
                                                      libPath );

            if( wxMessageBox( msg, _( "Library Not Found" ), wxYES_NO | wxICON_QUESTION ) != wxYES )
                return;

            // Save throws its own IO_ERROR on failure, so no need to recreate here
            m_cache->Save( nullptr );
        }
        else
        {
            THROW_IO_ERRORF( _( "Library '%s' is read only." ), libPath );
        }
    }

    // The map key used by the cache and the on-disk filename base.
    wxString footprintName = saveSingleFile ? singleFileBaseName
                                            : aFootprint->GetFPID().GetUniStringLibItemName();

    wxString fpName = saveSingleFile ? singleFileBaseName
                                     : aFootprint->GetFPID().GetUniStringLibItemName();
    ReplaceIllegalFileNameChars( fpName, '_' );

    // Quietly overwrite footprint and delete footprint file from path for any by same name.
    wxFileName fn( libPath, fpName, FILEEXT::KiCadFootprintFileExtension );

    // Write through symlinks, don't replace them
    WX_FILENAME::ResolvePossibleSymlinks( fn );

    if( !fn.IsOk() )
        THROW_IO_ERRORF( _( "Footprint file name '%s' is not valid." ), fn.GetFullPath() );

    if( fn.FileExists() && !fn.IsFileWritable() )
        THROW_IO_ERRORF( _( "Insufficient permissions to delete '%s'." ), fn.GetFullPath() );

    wxString fullPath = fn.GetFullPath();
    wxString fullName = fn.GetFullName();
    auto     it = m_cache->GetFootprints().find( footprintName );

    if( it != m_cache->GetFootprints().end() )
    {
        // Save() below writes atomically via sibling temp + rename, so no pre-delete.
        wxLogTrace( traceKicadPcbPlugin, wxT( "Replacing footprint file '%s'." ), fullPath );
        m_cache->GetFootprints().erase( footprintName );
    }

    // I need my own copy for the cache
    FOOTPRINT* footprint = static_cast<FOOTPRINT*>( aFootprint->Clone() );

    // It's orientation should be zero and it should be on the front layer.
    footprint->SetOrientation( ANGLE_0 );

    if( footprint->GetLayer() != F_Cu )
    {
        PCBNEW_SETTINGS* cfg = dynamic_cast<PCBNEW_SETTINGS*>( Kiface().KifaceSettings() );

        if( cfg )
            footprint->Flip( footprint->GetPosition(), cfg->m_FlipDirection );
        else
            footprint->Flip( footprint->GetPosition(), FLIP_DIRECTION::TOP_BOTTOM );

        // A left-right flip also turns the footprint half a turn
        footprint->SetOrientation( ANGLE_0 );
    }

    // Detach it from the board and its group
    footprint->SetParent( nullptr );
    footprint->SetParentGroup( nullptr );

    // Now that the clone is detached from its parent board, any m_netinfo pointers its
    // descendants still carry reference NETINFO_ITEMs owned by that board and may dangle.
    // Force them all to the board-independent ORPHANED singleton before serialization.
    footprint->ClearAllNets();

    wxLogTrace( traceKicadPcbPlugin, wxT( "Creating s-expr footprint file '%s'." ), fullPath );
    m_cache->GetFootprints().insert( footprintName,
                                     new FP_CACHE_ENTRY( footprint,
                                                         WX_FILENAME( fn.GetPath(), fullName ) ) );
    m_cache->Save( footprint );
}


void PCB_IO_KICAD_SEXPR::FootprintDelete( const wxString& aLibraryPath,
                                          const wxString& aFootprintName,
                                          const std::map<std::string, UTF8>* aProperties )
{
    init( aProperties );

    validateCache( aLibraryPath );

    if( !m_cache->IsWritable() )
        THROW_IO_ERRORF( _( "Library '%s' is read only." ), aLibraryPath.GetData() );

    m_cache->Remove( aFootprintName );
}


void PCB_IO_KICAD_SEXPR::ClearCachedFootprints( const wxString& aLibraryPath )
{
    if( m_cache && m_cache->IsPath( aLibraryPath ) )
    {
        delete m_cache;
        m_cache = nullptr;
    }
}


long long PCB_IO_KICAD_SEXPR::GetLibraryTimestamp( const wxString& aLibraryPath ) const
{
    return FP_CACHE::GetTimestamp( aLibraryPath );
}


void PCB_IO_KICAD_SEXPR::CreateLibrary( const wxString& aLibraryPath,
                                        const std::map<std::string, UTF8>* aProperties )
{
    if( wxDir::Exists( aLibraryPath ) )
        THROW_IO_ERRORF( _( "Cannot overwrite library path '%s'." ), aLibraryPath.GetData() );

    init( aProperties );

    delete m_cache;
    m_cache = new FP_CACHE( this, aLibraryPath );
    m_cache->Save();
}


bool PCB_IO_KICAD_SEXPR::DeleteLibrary( const wxString& aLibraryPath,
                                        const std::map<std::string, UTF8>* aProperties )
{
    wxFileName fn;
    fn.SetPath( aLibraryPath );

    // Return if there is no library path to delete.
    if( !fn.DirExists() )
        return false;

    if( !fn.IsDirWritable() )
        THROW_IO_ERRORF( _( "Insufficient permissions to delete folder '%s'." ), aLibraryPath.GetData() );

    wxDir dir( aLibraryPath );

    if( dir.HasSubDirs() )
        THROW_IO_ERRORF( _( "Library folder '%s' has unexpected sub-folders." ), aLibraryPath.GetData() );

    // All the footprint files must be deleted before the directory can be deleted.
    if( dir.HasFiles() )
    {
        unsigned      i;
        wxFileName    tmp;
        wxArrayString files;

        CollectFilesLoopSafe( aLibraryPath, files );

        for( i = 0;  i < files.GetCount();  i++ )
        {
            tmp = files[i];

            if( tmp.GetExt() != FILEEXT::KiCadFootprintFileExtension )
            {
                THROW_IO_ERRORF( _( "Unexpected file '%s' found in library path '%s'." ),
                                 files[i].GetData(),
                                 aLibraryPath.GetData() );
            }
        }

        for( i = 0;  i < files.GetCount();  i++ )
            wxRemoveFile( files[i] );
    }

    wxLogTrace( traceKicadPcbPlugin, wxT( "Removing footprint library '%s'." ),
                aLibraryPath.GetData() );

    // Some of the more elaborate wxRemoveFile() crap puts up its own wxLog dialog
    // we don't want that.  we want bare metal portability with no UI here.
    if( !wxRmdir( aLibraryPath ) )
        THROW_IO_ERRORF( _( "Footprint library '%s' cannot be deleted." ), aLibraryPath.GetData() );

    // For some reason removing a directory in Windows is not immediately updated.  This delay
    // prevents an error when attempting to immediately recreate the same directory when over
    // writing an existing library.
#ifdef __WINDOWS__
    wxMilliSleep( 250L );
#endif

    if( m_cache && !m_cache->IsPath( aLibraryPath ) )
    {
        delete m_cache;
        m_cache = nullptr;
    }

    return true;
}


bool PCB_IO_KICAD_SEXPR::IsLibraryWritable( const wxString& aLibraryPath )
{
    wxFileName libPath;
    libPath.SetPath( aLibraryPath );

    // createNewLibrary() takes this throw as "no such library".
    if( !libPath.IsOk() || !libPath.DirExists() )
        THROW_IO_ERRORF( _( "Footprint library '%s' not found." ), aLibraryPath );

    return libPath.IsDirWritable();
}
