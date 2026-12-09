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

#include "pad_utils.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <vector>

#include <wx/debug.h>
#include <wx/intl.h>

#include <convert_basic_shapes_to_polygon.h>
#include <footprint.h>
#include <geometry/shape_segment.h>
#include <math/util.h>
#include <pad.h>
#include <padstack.h>
#include <pcb_shape.h>
#include <units_provider.h>


double PAD_UTILS::GetDefaultIpcRoundingRatio( const PAD& aPad, PCB_LAYER_ID aLayer )
{
    const double defaultProportion = 0.25;
    const double minimumSizeIU = pcbIUScale.mmToIU( 0.25 );

    const VECTOR2I& size = aPad.GetSize( aLayer );
    const int       padMinSizeIU = std::min( size.x, size.y );
    const double    defaultRadiusIU = std::min( minimumSizeIU, padMinSizeIU * defaultProportion );

    // Convert back to a ratio
    return defaultRadiusIU / padMinSizeIU;
}


bool PAD_UTILS::PadHasMeaningfulRoundingRadius( const PAD& aPad, PCB_LAYER_ID aLayer )
{
    const PAD_SHAPE shape = aPad.GetShape( aLayer );
    return shape == PAD_SHAPE::ROUNDRECT || shape == PAD_SHAPE::CHAMFERED_RECT;
}


void PAD_UTILS::RemoveAllDrillsFromPadstack( PADSTACK& aPadstack )
{
    aPadstack.Drill() = {};
    aPadstack.SecondaryDrill() = {};
    aPadstack.TertiaryDrill() = {};
    aPadstack.FrontPostMachining() = {};
    aPadstack.BackPostMachining() = {};
}


wxString PAD_UTILS::GetPadAttributeString( PAD_ATTRIB aAttrib )
{
    switch( aAttrib )
    {
        case PAD_ATTRIB::PTH:           return _( "Through-hole" );
        case PAD_ATTRIB::SMD:           return _( "SMD" );
        case PAD_ATTRIB::NPTH:          return _( "NPTH" );
        case PAD_ATTRIB::CONN:          return _( "Connector" );
        case PAD_ATTRIB::NON_COMPONENT: return _( "Non-component" );
    }

    wxFAIL_MSG( wxT( "Invalid pad attribute" ) );
    return _( "Unknown" );
}


namespace
{

/**
 * The copper layer a mask or paste layer is drawn against, or UNDEFINED_LAYER for a layer that
 * is neither.
 */
static PCB_LAYER_ID copperLayerForTech( PCB_LAYER_ID aLayer )
{
    switch( aLayer )
    {
    case F_Mask:
    case F_Paste: return F_Cu;
    case B_Mask:
    case B_Paste: return B_Cu;
    default: return UNDEFINED_LAYER;
    }
}


/**
 * True if both props draw the same outline, ignoring the fields the shape does not use.
 *
 * A padstack can carry "junk" values for fields that its shape does not use. This function ignores
 * those fields, for example a rectangular pad still has a roundrect corner ratio.
 */
static bool shapePropAreSameOutline( const PADSTACK::SHAPE_PROPS& aCopper, const PADSTACK::SHAPE_PROPS& aAperture )
{
    if( aCopper.shape != aAperture.shape || aCopper.size != aAperture.size || aCopper.offset != aAperture.offset )
    {
        return false;
    }

    switch( aCopper.shape )
    {
    case PAD_SHAPE::CIRCLE:
    case PAD_SHAPE::RECTANGLE:
    case PAD_SHAPE::OVAL:
        return true;

    case PAD_SHAPE::ROUNDRECT:
        return aCopper.round_rect_radius_ratio == aAperture.round_rect_radius_ratio;

    case PAD_SHAPE::CHAMFERED_RECT:
        return aCopper.chamfered_rect_ratio == aAperture.chamfered_rect_ratio
               && aCopper.chamfered_rect_positions == aAperture.chamfered_rect_positions;

    case PAD_SHAPE::TRAPEZOID:
        return aCopper.trapezoid_delta_size == aAperture.trapezoid_delta_size;

    case PAD_SHAPE::CUSTOM:
        return false;
    }

    return false;
}

} // namespace

std::optional<int> PAD_UTILS::FindScalarMargin( const PAD& aPad, PCB_LAYER_ID aLayer,
                                                const PADSTACK::COPPER_LAYER_PROPS& aOpening )
{
    const PCB_LAYER_ID cuLayer = copperLayerForTech( aLayer );

    if( cuLayer == UNDEFINED_LAYER || !aPad.IsOnLayer( cuLayer ) )
        return std::nullopt;

    const PADSTACK& padstack = aPad.Padstack();

    // A custom padstack that stores no layer has no shape to grow, and reading one asserts
    if( padstack.Mode() == PADSTACK::MODE::CUSTOM && padstack.UniqueLayers().empty() )
        return std::nullopt;

    const PADSTACK::COPPER_LAYER_PROPS& copper = padstack.CopperLayer( cuLayer );

    // Everything but the size has to match or the opening is not considered a margin of this
    // copper layer shape.
    PADSTACK::SHAPE_PROPS openingShape = aOpening.shape;
    openingShape.size = copper.shape.size;

    if( !shapePropAreSameOutline( copper.shape, openingShape ) )
        return std::nullopt;

    const VECTOR2I expansion = aOpening.shape.size - copper.shape.size;

    // A margin is one value for both axes. Allow a little slack for integer rounding.
    static constexpr int kTolerance = pcbIUScale.mmToIU( 0.001 );
    if( std::abs( expansion.x - expansion.y ) > kTolerance )
        return std::nullopt;

    const int margin = expansion.x / 2;

    // KiCad clamps a margin that would erase the opening, so the result would not be the
    // opening the caller asked for
    if( 2 * margin <= -std::min( copper.shape.size.x, copper.shape.size.y ) )
        return std::nullopt;

    return margin;
}


std::unique_ptr<PAD> PAD_UTILS::MakeAperturePad( FOOTPRINT* aParent, PCB_LAYER_ID aLayer,
                                                 const PADSTACK::COPPER_LAYER_PROPS& aOpening )
{
    PADSTACK padStack( aParent );
    padStack.SetLayerSet( LSET( { aLayer } ) );

    padStack.CopperLayer( aLayer ) = aOpening;

    std::unique_ptr<PAD> pad = std::make_unique<PAD>( aParent );
    pad->SetPadstack( padStack );

    // SMD apertures are always marked with the SMD attribute
    pad->SetAttribute( PAD_ATTRIB::SMD );

    return pad;
}


std::vector<std::unique_ptr<PAD>> PAD_UTILS::CombineAperturesIntoPad( PAD&                             aPad,
                                                                      const std::vector<APERTURE_DEF>& aApertures )
{
    std::vector<std::unique_ptr<PAD>> aperturePads;

    // First, clear out any existing aperture pads for this pad.
    aPad.SetLocalSolderMaskMargin( std::nullopt );
    aPad.SetLocalSolderPasteMargin( std::nullopt );

    // Find the aperture for a given layer, if it exists, in the list of apertures
    // Return null when not found.
    const auto findApertureDef = [&]( PCB_LAYER_ID aLayer ) -> const APERTURE_DEF*
    {
        if( !aPad.IsOnLayer( aLayer ) )
            return nullptr;

        for( const APERTURE_DEF& opening : aApertures )
        {
            if( opening.m_Layer == aLayer )
                return &opening;
        }

        return nullptr;
    };

    // The mask and paste families are independently applied. So a pad can
    // get a scalar margin for, say, mask and not for paste.
    for( PCB_LAYER_ID frontLayer : { F_Mask, F_Paste } )
    {
        const PCB_LAYER_ID backLayer = frontLayer == F_Mask ? B_Mask : B_Paste;

        const APERTURE_DEF* frontDef = findApertureDef( frontLayer );
        const APERTURE_DEF* backDef = findApertureDef( backLayer );

        // Don't have a defined aperture for either side of this type of aperture
        // So nothing to do.
        if( !frontDef && !backDef )
            continue;

        std::optional<int> frontMargin;
        std::optional<int> backMargin;

        if( frontDef )
            frontMargin = FindScalarMargin( aPad, frontLayer, frontDef->m_Props );
        if( backDef )
            backMargin = FindScalarMargin( aPad, backLayer, backDef->m_Props );

        // Pads only keep one margin for the family, so we can only do this if both sides agree.
        std::optional<int> stored;
        bool               sidesDiffer = false;

        for( const std::optional<int>& margin : { frontMargin, backMargin } )
        {
            if( !margin )
                continue;

            if( !stored )
                stored = margin;
            else if( *stored != *margin )
                sidesDiffer = true;
        }

        if( sidesDiffer )
            stored.reset();

        if( stored && *stored != 0 )
        {
            if( frontLayer == F_Mask )
                aPad.SetLocalSolderMaskMargin( stored );
            else if( frontLayer == F_Paste )
                aPad.SetLocalSolderPasteMargin( stored );
        }

        // A side is already handled when its own margin is the value that got stored
        const auto makeAperturePadIfNeeded = [&]( const APERTURE_DEF* aAperture, const std::optional<int>& aMargin )
        {
            if( !aAperture || ( aMargin && stored && *aMargin == *stored ) )
                return;

            aperturePads.push_back(
                    MakeAperturePad( aPad.GetParentFootprint(), aAperture->m_Layer, aAperture->m_Props ) );

            // The dedicated aperture pad draws this layer now. Strip it from the "main" pad.
            aPad.SetLayerSet( aPad.GetLayerSet().reset( aAperture->m_Layer ) );
        };

        makeAperturePadIfNeeded( frontDef, frontMargin );
        makeAperturePadIfNeeded( backDef, backMargin );
    }

    return aperturePads;
}


namespace
{

void checkPadLayer( const PAD& aPad, PCB_LAYER_ID aLayer, const UNITS_PROVIDER& aUnitsProvider, bool aForPadProperties,
                    const PAD_UTILS::PAD_CHECK_HANDLER& aErrorHandler )
{
    VECTOR2I pad_size = aPad.GetSize( aLayer );

    if( aPad.GetShape( aLayer ) == PAD_SHAPE::CUSTOM )
        pad_size = aPad.GetBoundingBox().GetSize();
    else if( pad_size.x <= 0 || ( pad_size.y <= 0 && aPad.GetShape( aLayer ) != PAD_SHAPE::CIRCLE ) )
        aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::PAD_SIZE_NOT_POSITIVE, _( "Pad must have a positive size" ) } );

    // Test hole against pad shape
    if( aPad.IsOnCopperLayer() && aPad.GetDrillSize().x > 0 )
    {
        // Ensure the drill size can be handled in next calculations.
        // Use min size = 4 IU to be able to build a polygon from a hole shape
        const int min_drill_size = 4;

        if( aPad.GetDrillSize().x <= min_drill_size || aPad.GetDrillSize().y <= min_drill_size )
        {
            aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::PTH_HOLE_TOO_SMALL,
                             wxString::Format( _( "PTH pad hole size must be larger than %s" ),
                                               aUnitsProvider.StringFromValue( min_drill_size, true ) ) } );
        }

        SHAPE_POLY_SET padOutline;

        aPad.TransformShapeToPolygon( padOutline, aLayer, 0, aPad.GetMaxError(), ERROR_INSIDE );

        if( aPad.GetAttribute() == PAD_ATTRIB::PTH )
        {
            // Test if there is copper area outside hole
            std::shared_ptr<SHAPE_SEGMENT> hole = aPad.GetEffectiveHoleShape();
            SHAPE_POLY_SET                 holeOutline;

            TransformOvalToPolygon( holeOutline, hole->GetSeg().A, hole->GetSeg().B, hole->GetWidth(),
                                    aPad.GetMaxError(), ERROR_OUTSIDE );

            SHAPE_POLY_SET copper = padOutline;
            copper.BooleanSubtract( holeOutline );

            if( copper.IsEmpty() )
            {
                aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::PTH_HOLE_LEAVES_NO_COPPER,
                                 _( "PTH pad hole leaves no copper" ) } );
            }
            else if( aForPadProperties )
            {
                // Test if the pad hole is fully inside the copper area.  Note that we only run
                // this check for pad properties because we run the more complete annular ring
                // checker on the board (which handles multiple pads with the same name).
                holeOutline.BooleanSubtract( padOutline );

                if( !holeOutline.IsEmpty() )
                {
                    aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::PTH_HOLE_NOT_INSIDE_COPPER,
                                     _( "PTH pad hole not fully inside copper" ) } );
                }
            }
        }
        else
        {
            // Test only if the pad hole's centre is inside the copper area
            if( !padOutline.Collide( aPad.GetPosition() ) )
            {
                aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::HOLE_NOT_INSIDE_PAD,
                                 _( "pad hole not inside pad shape" ) } );
            }
        }
    }

    if( aPad.GetLocalClearance().value_or( 0 ) < 0 )
    {
        aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::NEGATIVE_LOCAL_CLEARANCE,
                         _( "negative local clearance values have no effect" ) } );
    }

    // Some pads need a negative solder mask clearance (mainly for BGA with small pads)
    // However the negative solder mask clearance must not create negative mask size
    // Therefore test for minimal acceptable negative value
    std::optional<int> solderMaskMargin = aPad.GetLocalSolderMaskMargin();

    if( solderMaskMargin.has_value() && solderMaskMargin.value() < 0 )
    {
        int absMargin = abs( solderMaskMargin.value() );

        if( aPad.GetShape( aLayer ) == PAD_SHAPE::CUSTOM )
        {
            for( const std::shared_ptr<PCB_SHAPE>& shape : aPad.GetPrimitives( aLayer ) )
            {
                BOX2I shapeBBox = shape->GetBoundingBox();

                if( absMargin > shapeBBox.GetWidth() || absMargin > shapeBBox.GetHeight() )
                {
                    aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::NEGATIVE_MASK_CLEARANCE_TOO_LARGE,
                                     _( "negative solder mask clearance is larger than some shape primitives; "
                                        "results may be surprising" ) } );

                    break;
                }
            }
        }
        else if( absMargin > pad_size.x || absMargin > pad_size.y )
        {
            aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::NEGATIVE_MASK_CLEARANCE_TOO_LARGE,
                             _( "negative solder mask clearance is larger than pad; no solder mask will "
                              "be generated" ) } );
        }
    }

    // Some pads need a positive solder paste clearance (mainly for BGA with small pads)
    // However, a positive value can create issues if the resulting shape is too big.
    // (like a solder paste creating a solder paste area on a neighbor pad or on the solder mask)
    // So we could ask for user to confirm the choice
    // For now we just check for disappearing paste
    wxSize paste_size;
    int    paste_margin = aPad.GetLocalSolderPasteMargin().value_or( 0 );
    auto   mratio = aPad.GetLocalSolderPasteMarginRatio();

    paste_size.x = pad_size.x + paste_margin + KiROUND( pad_size.x * mratio.value_or( 0 ) );
    paste_size.y = pad_size.y + paste_margin + KiROUND( pad_size.y * mratio.value_or( 0 ) );

    if( paste_size.x <= 0 || paste_size.y <= 0 )
    {
        aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::NEGATIVE_PASTE_MARGIN_TOO_LARGE,
                         _( "negative solder paste margin is larger than pad; no solder paste mask will "
                            "be generated" )  } );
    }

    if( aPad.GetShape( aLayer ) == PAD_SHAPE::ROUNDRECT )
    {
        if( aPad.GetRoundRectRadiusRatio( aLayer ) < 0.0 )
        {
            aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::ROUNDRECT_RADIUS_NEGATIVE,
                             _( "negative corner radius is not allowed" ) } );
        }
        else if( aPad.GetRoundRectRadiusRatio( aLayer ) > 50.0 )
        {
            aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::ROUNDRECT_RADIUS_TOO_LARGE,
                             _( "corner size will make pad circular" ) } );
        }
    }
    else if( aPad.GetShape( aLayer ) == PAD_SHAPE::CHAMFERED_RECT )
    {
        if( aPad.GetChamferRectRatio( aLayer ) < 0.0 )
        {
            aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::CHAMFER_NEGATIVE,
                             _( "negative corner chamfer is not allowed" ) } );
        }
        else if( aPad.GetChamferRectRatio( aLayer ) > 50.0 )
        {
            aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::CHAMFER_TOO_LARGE,
                             _( "corner chamfer is too large" ) } );
        }
    }
    else if( aPad.GetShape( aLayer ) == PAD_SHAPE::TRAPEZOID )
    {
        if(    ( aPad.GetDelta( aLayer ).x < 0 && aPad.GetDelta( aLayer ).x < -aPad.GetSize( aLayer ).y )
            || ( aPad.GetDelta( aLayer ).x > 0 && aPad.GetDelta( aLayer ).x > aPad.GetSize( aLayer ).y )
            || ( aPad.GetDelta( aLayer ).y < 0 && aPad.GetDelta( aLayer ).y < -aPad.GetSize( aLayer ).x )
            || ( aPad.GetDelta( aLayer ).y > 0 && aPad.GetDelta( aLayer ).y > aPad.GetSize( aLayer ).x ) )
        {
            aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::TRAPEZOID_DELTA_TOO_LARGE,
                             _( "trapezoid delta is too large" ) } );
        }
    }

    if( aPad.GetShape( aLayer ) == PAD_SHAPE::CUSTOM )
    {
        SHAPE_POLY_SET mergedPolygon;
        aPad.MergePrimitivesAsPolygon( aLayer, &mergedPolygon );

        if( mergedPolygon.OutlineCount() > 1 )
        {
            aErrorHandler( { PAD_UTILS::PAD_CHECK_CODE::CUSTOM_SHAPE_NOT_SINGLE_POLYGON,
                             _( "custom pad shape must resolve to a single polygon" )  });
        }
    }
}

} // namespace


void PAD_UTILS::CheckPad( const PAD& aPad, const UNITS_PROVIDER& aUnitsProvider, bool aForPadProperties,
                          const PAD_CHECK_HANDLER& aErrorHandler )
{
    const wxString padTypeString = PAD_UTILS::GetPadAttributeString( aPad.GetAttribute() );

    /**
     * Check single-sided copper pads have mask and paste layers on the same side.
     * Applies to SMD, CONN, NON_COMPONENT
     */
    const auto checkTechLayerSide = [&]()
    {
        if( ( aPad.IsOnLayer( F_Cu ) && aPad.IsOnLayer( B_Mask ) ) ||
            ( aPad.IsOnLayer( B_Cu ) && aPad.IsOnLayer( F_Mask ) ) )
        {
            aErrorHandler( {
                    PAD_CHECK_CODE::MASK_WRONG_SIDE,
                    wxString::Format( _( "%s pad has copper and mask layers on different sides of the board" ),
                                    padTypeString ),
            } );
        }

        if( ( aPad.IsOnLayer( F_Cu ) && aPad.IsOnLayer( B_Paste ) ) ||
            ( aPad.IsOnLayer( B_Cu ) && aPad.IsOnLayer( F_Paste ) ) )
        {
            aErrorHandler( {
                    PAD_CHECK_CODE::PASTE_WRONG_SIDE,
                    wxString::Format( _( "%s pad has copper and paste layers on different sides of the board" ),
                                    padTypeString ),
            } );
        }
    };

    aPad.Padstack().ForEachUniqueLayer(
            [&]( PCB_LAYER_ID aLayer )
            {
                checkPadLayer( aPad, aLayer, aUnitsProvider, aForPadProperties, aErrorHandler );
            } );

    const LSET     padlayers_mask = aPad.GetLayerSet();
    const VECTOR2I drill_size = aPad.GetDrillSize();

    if( !padlayers_mask[F_Cu] && !padlayers_mask[B_Cu] )
    {
        if( ( drill_size.x || drill_size.y ) && aPad.GetAttribute() != PAD_ATTRIB::NPTH )
        {
            aErrorHandler( { PAD_CHECK_CODE::PTH_NO_OUTER_COPPER,
                             _( "plated through holes normally have a copper pad on at least one outer layer" ) } );
        }
    }

    if( ( aPad.GetProperty() == PAD_PROP::FIDUCIAL_GLBL || aPad.GetProperty() == PAD_PROP::FIDUCIAL_LOCAL )
        && aPad.GetAttribute() == PAD_ATTRIB::NPTH )
    {
        aErrorHandler( { PAD_CHECK_CODE::FIDUCIAL_NOT_PLATED, _( "'fiducial' pads are normally plated" ) } );
    }

    if( aPad.GetProperty() == PAD_PROP::TESTPOINT && aPad.GetAttribute() == PAD_ATTRIB::NPTH )
    {
        aErrorHandler( { PAD_CHECK_CODE::TESTPOINT_NOT_PLATED, _( "'testpoint' pads are normally plated" ) } );
    }

    if( aPad.GetProperty() == PAD_PROP::HEATSINK && aPad.GetAttribute() == PAD_ATTRIB::NPTH )
    {
        aErrorHandler( { PAD_CHECK_CODE::HEATSINK_NOT_PLATED, _( "'heatsink' pads are normally plated" ) } );
    }

    if( aPad.GetProperty() == PAD_PROP::CASTELLATED && aPad.GetAttribute() != PAD_ATTRIB::PTH )
    {
        aErrorHandler( { PAD_CHECK_CODE::CASTELLATED_NOT_PTH, _( "'castellated' pads are normally PTH" ) } );
    }

    if( aPad.GetProperty() == PAD_PROP::BGA && aPad.GetAttribute() != PAD_ATTRIB::SMD )
    {
        aErrorHandler( { PAD_CHECK_CODE::BGA_NOT_SMD, _( "'BGA' property is for SMD pads" ) } );
    }

    if( aPad.GetProperty() == PAD_PROP::MECHANICAL && aPad.GetAttribute() != PAD_ATTRIB::PTH )
    {
        aErrorHandler( { PAD_CHECK_CODE::MECHANICAL_NOT_PTH, _( "'mechanical' pads are normally PTH" ) } );
    }

    if( aPad.GetProperty() == PAD_PROP::PRESSFIT
            && ( aPad.GetAttribute() != PAD_ATTRIB::PTH || !aPad.HasDrilledHole() ) )
    {
        aErrorHandler( { PAD_CHECK_CODE::PRESSFIT_NOT_PTH,
                         _( "'press-fit' pads are normally PTH with round holes" ) } );
    }

    switch( aPad.GetAttribute() )
    {
    case PAD_ATTRIB::NPTH:   // Not plated, but through hole, a hole is expected
    case PAD_ATTRIB::PTH:    // Pad through hole, a hole is also expected
        if( drill_size.x <= 0
            || ( drill_size.y <= 0 && aPad.GetDrillShape() == PAD_DRILL_SHAPE::OBLONG ) )
        {
            aErrorHandler( { PAD_CHECK_CODE::TH_NO_HOLE, wxEmptyString } );
        }
        break;

    case PAD_ATTRIB::CONN:      // Connector pads are smd pads, just they do not have solder paste.
        if( padlayers_mask[B_Paste] || padlayers_mask[F_Paste] )
        {
            aErrorHandler( { PAD_CHECK_CODE::CONN_HAS_PASTE,
                             _( "connector pads normally have no solder paste; use a SMD pad instead" ) } );
        }
        KI_FALLTHROUGH;

    case PAD_ATTRIB::SMD:       // SMD and Connector pads (One external copper layer only)
    {
        if( drill_size.x > 0 || drill_size.y > 0 )
        {
            aErrorHandler(
                    { PAD_CHECK_CODE::UNEXPECTED_HOLE, wxString::Format( _( "%s pad has a hole" ), padTypeString ) } );
        }

        const LSET copperLayers = padlayers_mask & LSET::AllCuMask();

        if( copperLayers.count() > 1 )
        {
            aErrorHandler( { PAD_CHECK_CODE::MULTIPLE_COPPER_LAYERS,
                             wxString::Format( _( "%s pad has more than one copper layer" ), padTypeString ) } );
        }

        // SMD also includes aperture pads without copper on any layers
        if( ( copperLayers.any() ) )
        {
            if( ( copperLayers & LSET{ F_Cu, B_Cu } ).none() )
            {
                aErrorHandler( { PAD_CHECK_CODE::PAD_NO_OUTER_COPPER,
                                 wxString::Format( _( "%s pad has no outer layers" ), padTypeString ) } );
            }

            checkTechLayerSide();
        }

        break;
    }
    case PAD_ATTRIB::NON_COMPONENT:
    {
        if( drill_size.x > 0 || drill_size.y > 0 )
        {
            aErrorHandler(
                    { PAD_CHECK_CODE::UNEXPECTED_HOLE, wxString::Format( _( "%s pad has a hole" ), padTypeString ) } );
        }

        const LSET copperLayers = padlayers_mask & LSET::AllCuMask();

        if( copperLayers.none() )
        {
            aErrorHandler( { PAD_CHECK_CODE::NON_COMPONENT_NO_COPPER,
                             wxString::Format( _( "%s pad has no copper layers" ), padTypeString ) } );
            break;
        }

        if( copperLayers.count() > 1 )
        {
            aErrorHandler( { PAD_CHECK_CODE::MULTIPLE_COPPER_LAYERS,
                             wxString::Format( _( "%s pad has more than one copper layer" ), padTypeString ) } );
        }

        if( ( copperLayers & LSET::ExternalCuMask() ).none()
            && ( padlayers_mask & LSET( { F_Mask, B_Mask, F_Paste, B_Paste } ) ).any() )
        {
            aErrorHandler( { PAD_CHECK_CODE::NON_COMPONENT_TECH_ON_INNER,
                             wxString::Format( _( "%s pad on an inner layer cannot have mask or paste layers" ),
                                               padTypeString ) } );
        }

        checkTechLayerSide();

        const FOOTPRINT* parentFp = aPad.GetParentFootprint();

        if( parentFp && parentFp->GetStackupMode() == FOOTPRINT_STACKUP::EXPAND_INNER_LAYERS
            && ( copperLayers & LSET::InternalCuMask() ).any() )
        {
            aErrorHandler( { PAD_CHECK_CODE::NON_COMPONENT_INNER_NEEDS_CUSTOM_STACKUP,
                             wxString::Format( _( "%s pad on inner layers requires a custom footprint stackup" ),
                                               padTypeString ) } );
        }

        break;
    }
    }
}
