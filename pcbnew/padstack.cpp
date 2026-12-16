/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 Jon Evans <jon@craftyjon.com>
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

#include <utility> // std::as_const

#include <convert_basic_shapes_to_polygon.h> // RECT_CHAMFER_POSITIONS
#include "padstack.h"
#include <api/api_enums.h>
#include <api/api_utils.h>
#include <api/api_pcb_utils.h>
#include <api/board/board_types.pb.h>
#include <board_design_settings.h>
#include <board_stackup_manager/board_stackup.h>
#include <layer_range.h>
#include <macros.h>
#include <magic_enum.hpp>
#include <pad.h>
#include <board.h>
#include <pcb_shape.h>
#include <properties/property.h>
#include <properties/property_mgr.h>


IMPLEMENT_ENUM_TO_WXANY( PAD_DRILL_POST_MACHINING_MODE );
IMPLEMENT_ENUM_TO_WXANY( BACKDRILL_MODE );
IMPLEMENT_ENUM_TO_WXANY( UNCONNECTED_LAYER_MODE );


PADSTACK::PADSTACK( BOARD_ITEM* aParent ) :
        m_parent( aParent ),
        m_mode( MODE::NORMAL ),
        m_orientation( ANGLE_0 ),
        m_unconnectedLayerMode( UNCONNECTED_LAYER_MODE::KEEP_ALL ),
        m_customShapeInZoneMode( CUSTOM_SHAPE_ZONE_MODE::OUTLINE )
{
    m_copperProps[PADSTACK::ALL_LAYERS].shape = SHAPE_PROPS();
    m_copperProps[PADSTACK::ALL_LAYERS].zone_connection = ZONE_CONNECTION::INHERITED;
    m_copperProps[PADSTACK::ALL_LAYERS].thermal_spoke_width = std::nullopt;
    m_copperProps[PADSTACK::ALL_LAYERS].thermal_spoke_angle = ANGLE_45;
    m_copperProps[PADSTACK::ALL_LAYERS].thermal_gap = std::nullopt;

    m_drill.shape = PAD_DRILL_SHAPE::CIRCLE;
    m_drill.start = F_Cu;
    m_drill.end   = B_Cu;

    m_secondaryDrill.shape = PAD_DRILL_SHAPE::UNDEFINED;
    m_secondaryDrill.start = UNDEFINED_LAYER;
    m_secondaryDrill.end   = UNDEFINED_LAYER;

    m_tertiaryDrill.shape = PAD_DRILL_SHAPE::UNDEFINED;
    m_tertiaryDrill.start = UNDEFINED_LAYER;
    m_tertiaryDrill.end   = UNDEFINED_LAYER;
}


PADSTACK::PADSTACK( const PADSTACK& aOther )
{
    m_parent = aOther.m_parent;
    *this = aOther;

    ForEachUniqueLayer(
        [&]( PCB_LAYER_ID aLayer )
        {
            for( std::shared_ptr<PCB_SHAPE>& shape : CopperLayer( aLayer ).custom_shapes )
                shape->SetParent( m_parent );
        } );
}


PADSTACK& PADSTACK::operator=( const PADSTACK &aOther )
{
    // NOTE: m_parent is not copied from operator=, because this operator is commonly used to
    // update the padstack properties, and such an update must not change the parent PAD to point to
    // the parent of some different padstack.

    m_mode                  = aOther.m_mode;
    m_layerSet              = aOther.m_layerSet;
    SetCustomName( aOther.CustomName() );
    m_orientation           = aOther.m_orientation;
    m_copperProps           = aOther.m_copperProps;
    m_frontMaskProps        = aOther.m_frontMaskProps;
    m_backMaskProps         = aOther.m_backMaskProps;
    m_unconnectedLayerMode  = aOther.m_unconnectedLayerMode;
    m_customShapeInZoneMode = aOther.m_customShapeInZoneMode;
    m_drill                 = aOther.m_drill;
    m_secondaryDrill        = aOther.m_secondaryDrill;
    m_tertiaryDrill         = aOther.m_tertiaryDrill;
    m_frontPostMachining    = aOther.m_frontPostMachining;
    m_backPostMachining     = aOther.m_backPostMachining;

    // Data consistency enforcement logic that used to live in the pad properties dialog.
    // While it might be tempting to put these in the individual property setters, there's no
    // well-defined order in which they're called, and many of the consistency checks are
    // between multiple properties.

    ForEachUniqueLayer(
        [&]( PCB_LAYER_ID aLayer )
        {
            PAD_SHAPE shape = Shape( aLayer );

            // Make sure leftover primitives don't stick around
            ClearPrimitives( aLayer );

            // For custom pad shape, duplicate primitives of the pad to copy
            if( shape == PAD_SHAPE::CUSTOM )
                ReplacePrimitives( aOther.Primitives( aLayer ), aLayer );

            // rounded rect pads with radius ratio = 0 are in fact rect pads.
            // So set the right shape (and perhaps issues with a radius = 0)
            if( shape == PAD_SHAPE::ROUNDRECT && RoundRectRadiusRatio( aLayer ) == 0.0 )
                SetShape( PAD_SHAPE::RECTANGLE, aLayer );
        } );

    return *this;
}


bool PADSTACK::operator==( const PADSTACK& aOther ) const
{
    if( m_mode != aOther.m_mode )
        return false;

    if( m_layerSet != aOther.m_layerSet )
        return false;

    if( m_customName && aOther.m_customName )
    {
        if( *m_customName != *aOther.m_customName )
            return false;
    }
    else if( (bool) m_customName != (bool) aOther.m_customName )
    {
        return false;
    }

    if(  m_orientation != aOther.m_orientation )
        return false;

    if(  m_frontMaskProps != aOther.m_frontMaskProps )
        return false;

    if(  m_backMaskProps != aOther.m_backMaskProps )
        return false;

    if(  m_unconnectedLayerMode != aOther.m_unconnectedLayerMode )
        return false;

    if(  m_customShapeInZoneMode != aOther.m_customShapeInZoneMode )
        return false;

    if(  m_drill != aOther.m_drill )
        return false;

    if(  m_secondaryDrill != aOther.m_secondaryDrill )
        return false;

    if(  m_tertiaryDrill != aOther.m_tertiaryDrill )
        return false;

    if( m_frontPostMachining != aOther.m_frontPostMachining )
        return false;

    if( m_backPostMachining != aOther.m_backPostMachining )
        return false;

    // A custom padstack stores some layers and reads the rest through, so compare what every copper
    // layer resolves to; walking only one side's stored layers makes equality one-sided
    if( m_mode == MODE::CUSTOM )
    {
        if( m_copperProps.empty() || aOther.m_copperProps.empty() )
            return m_copperProps.empty() == aOther.m_copperProps.empty();

        for( PCB_LAYER_ID layer : LSET::AllCuMask().Seq() )
        {
            if( CopperLayer( layer ) != aOther.CopperLayer( layer ) )
                return false;
        }

        return true;
    }

    bool copperMatches = true;

    ForEachUniqueLayer(
            [&]( PCB_LAYER_ID aLayer )
            {
                if( CopperLayer( aLayer ) != aOther.CopperLayer( aLayer ) )
                    copperMatches = false;
            } );

    return copperMatches;
}


bool PADSTACK::unpackCopperLayer( const kiapi::board::types::PadStackLayer& aProto )
{
    using namespace kiapi::board::types;
    PCB_LAYER_ID layer = FromProtoEnum<PCB_LAYER_ID, BoardLayer>( aProto.layer() );

    if( m_mode == MODE::NORMAL && layer != ALL_LAYERS )
        return false;

    if( m_mode == MODE::FRONT_INNER_BACK && layer != F_Cu && layer != INNER_LAYERS && layer != B_Cu )
        return false;

    SetSize( kiapi::common::UnpackVector2( aProto.size() ), layer );
    SetShape( FromProtoEnum<PAD_SHAPE>( aProto.shape() ), layer );
    Offset( layer ) = kiapi::common::UnpackVector2( aProto.offset() );
    SetAnchorShape( FromProtoEnum<PAD_SHAPE>( aProto.custom_anchor_shape() ), layer );

    SHAPE_PROPS& props = CopperLayer( layer ).shape;
    props.chamfered_rect_ratio = aProto.chamfer_ratio();
    props.round_rect_radius_ratio = aProto.corner_rounding_ratio();

    if( Shape( layer ) == PAD_SHAPE::TRAPEZOID && aProto.has_trapezoid_delta() )
        TrapezoidDeltaSize( layer ) = kiapi::common::UnpackVector2( aProto.trapezoid_delta() );

    if( aProto.chamfered_corners().top_left() )
        props.chamfered_rect_positions |= RECT_CHAMFER_TOP_LEFT;

    if( aProto.chamfered_corners().top_right() )
        props.chamfered_rect_positions |= RECT_CHAMFER_TOP_RIGHT;

    if( aProto.chamfered_corners().bottom_left() )
        props.chamfered_rect_positions |= RECT_CHAMFER_BOTTOM_LEFT;

    if( aProto.chamfered_corners().bottom_right() )
        props.chamfered_rect_positions |= RECT_CHAMFER_BOTTOM_RIGHT;

    ClearPrimitives( layer );
    google::protobuf::Any a;

    for( const BoardGraphicShape& shapeProto : aProto.custom_shapes() )
    {
        if( a.PackFrom( shapeProto ) )
        {
            std::unique_ptr<PCB_SHAPE> shape = std::make_unique<PCB_SHAPE>( m_parent );

            if( shape->Deserialize( a ) )
                AddPrimitive( shape.release(), layer );
        }
    }

    return true;
}


bool PADSTACK::Deserialize( const kiapi::board::types::PadStack& padstack )
{
    using namespace kiapi::board::types;

    auto unpackOptional = []<typename ProtoEnum>( const ProtoEnum&     aProto,
                                                  std::optional<bool>& aDest, ProtoEnum aTrueValue,
                                                  ProtoEnum aFalseValue )
    {
        if( aProto == aTrueValue )
            aDest = true;
        else if( aProto == aFalseValue )
            aDest = false;
        else
            aDest = std::nullopt;
    };

    auto unpackPostMachining = []( const PostMachiningProperties& aProto,
                                   PADSTACK::POST_MACHINING_PROPS& aDest )
    {
        switch( aProto.mode() )
        {
        case VDPM_NOT_POST_MACHINED: aDest.mode = PAD_DRILL_POST_MACHINING_MODE::NOT_POST_MACHINED; break;
        case VDPM_COUNTERBORE: aDest.mode = PAD_DRILL_POST_MACHINING_MODE::COUNTERBORE; break;
        case VDPM_COUNTERSINK: aDest.mode = PAD_DRILL_POST_MACHINING_MODE::COUNTERSINK; break;
        default: aDest.mode = std::nullopt; break;
        }

        aDest.size = kiapi::common::UnpackDistance( aProto.size() );
        aDest.depth = kiapi::common::UnpackDistance( aProto.depth() );
        aDest.angle = EDA_ANGLE( aProto.angle().value_degrees(), DEGREES_T ).AsTenthsOfADegree();
    };


    m_mode = FromProtoEnum<MODE>( padstack.type() );
    SetLayerSet( kiapi::board::UnpackLayerSet( padstack.layers() ) );
    SetOrientation( EDA_ANGLE( padstack.angle().value_degrees(), DEGREES_T ) );

    Drill().size = kiapi::common::UnpackVector2( padstack.drill().diameter() );
    Drill().start = FromProtoEnum<PCB_LAYER_ID>( padstack.drill().start_layer() );
    Drill().end = FromProtoEnum<PCB_LAYER_ID>( padstack.drill().end_layer() );
    unpackOptional( padstack.drill().capped(), Drill().is_capped, VDCM_CAPPED, VDCM_UNCAPPED );
    unpackOptional( padstack.drill().filled(), Drill().is_filled, VDFM_FILLED, VDFM_UNFILLED );

    if( padstack.has_front_post_machining() )
        unpackPostMachining( padstack.front_post_machining(), FrontPostMachining() );

    if( padstack.has_back_post_machining() )
        unpackPostMachining( padstack.back_post_machining(), BackPostMachining() );

    Drill().shape = FromProtoEnum<PAD_DRILL_SHAPE>( padstack.drill().shape() );

    if( padstack.has_secondary_drill() )
    {
        const DrillProperties& secondary = padstack.secondary_drill();

        SecondaryDrill().size = kiapi::common::UnpackVector2( secondary.diameter() );
        SecondaryDrill().start = FromProtoEnum<PCB_LAYER_ID>( secondary.start_layer() );
        SecondaryDrill().end = FromProtoEnum<PCB_LAYER_ID>( secondary.end_layer() );
        SecondaryDrill().shape = FromProtoEnum<PAD_DRILL_SHAPE>( secondary.shape() );

        unpackOptional( secondary.capped(), SecondaryDrill().is_capped, VDCM_CAPPED, VDCM_UNCAPPED );
        unpackOptional( secondary.filled(), SecondaryDrill().is_filled, VDFM_FILLED, VDFM_UNFILLED );
    }
    else
    {
        SecondaryDrill().size = { 0, 0 };
        SecondaryDrill().shape = PAD_DRILL_SHAPE::UNDEFINED;
        SecondaryDrill().start = UNDEFINED_LAYER;
        SecondaryDrill().end = UNDEFINED_LAYER;
        SecondaryDrill().is_capped = std::nullopt;
        SecondaryDrill().is_filled = std::nullopt;
    }

    if( padstack.has_tertiary_drill() )
    {
        const DrillProperties& tertiary = padstack.tertiary_drill();

        TertiaryDrill().size = kiapi::common::UnpackVector2( tertiary.diameter() );
        TertiaryDrill().start = FromProtoEnum<PCB_LAYER_ID>( tertiary.start_layer() );
        TertiaryDrill().end = FromProtoEnum<PCB_LAYER_ID>( tertiary.end_layer() );
        TertiaryDrill().shape = FromProtoEnum<PAD_DRILL_SHAPE>( tertiary.shape() );

        unpackOptional( tertiary.capped(), TertiaryDrill().is_capped, VDCM_CAPPED, VDCM_UNCAPPED );
        unpackOptional( tertiary.filled(), TertiaryDrill().is_filled, VDFM_FILLED, VDFM_UNFILLED );
    }
    else
    {
        TertiaryDrill().size = { 0, 0 };
        TertiaryDrill().shape = PAD_DRILL_SHAPE::UNDEFINED;
        TertiaryDrill().start = UNDEFINED_LAYER;
        TertiaryDrill().end = UNDEFINED_LAYER;
        TertiaryDrill().is_capped = std::nullopt;
        TertiaryDrill().is_filled = std::nullopt;
    }

    for( const PadStackLayer& layer : padstack.copper_layers() )
    {
        if( !unpackCopperLayer( layer ) )
            return false;
    }

    CopperLayer( ALL_LAYERS ).thermal_gap = std::nullopt;
    CopperLayer( ALL_LAYERS ).thermal_spoke_width = std::nullopt;

    if( padstack.has_zone_settings() )
    {
        CopperLayer( ALL_LAYERS ).zone_connection =
                FromProtoEnum<ZONE_CONNECTION>( padstack.zone_settings().zone_connection() );

        if( padstack.zone_settings().has_thermal_spokes() )
        {
            const ThermalSpokeSettings& thermals = padstack.zone_settings().thermal_spokes();

            if( thermals.has_gap() )
                CopperLayer( ALL_LAYERS ).thermal_gap = thermals.gap().value_nm();

            if( thermals.has_width() )
                CopperLayer( ALL_LAYERS ).thermal_spoke_width = thermals.width().value_nm();

            SetThermalSpokeAngle( EDA_ANGLE( thermals.angle().value_degrees(), DEGREES_T ), F_Cu );
        }
    }
    else
    {
        CopperLayer( ALL_LAYERS ).zone_connection = ZONE_CONNECTION::INHERITED;
        CopperLayer( ALL_LAYERS ).thermal_spoke_angle = DefaultThermalSpokeAngleForShape( F_Cu );
    }

    SetUnconnectedLayerMode(
        FromProtoEnum<UNCONNECTED_LAYER_MODE>( padstack.unconnected_layer_removal() ) );

    unpackOptional( padstack.front_outer_layers().solder_mask_mode(),
                    FrontOuterLayers().has_solder_mask, SMM_MASKED, SMM_UNMASKED );

    unpackOptional( padstack.back_outer_layers().solder_mask_mode(),
                    BackOuterLayers().has_solder_mask, SMM_MASKED, SMM_UNMASKED );

    unpackOptional( padstack.front_outer_layers().covering_mode(), FrontOuterLayers().has_covering,
                    VCM_COVERED, VCM_UNCOVERED );

    unpackOptional( padstack.back_outer_layers().covering_mode(), BackOuterLayers().has_covering,
                    VCM_COVERED, VCM_UNCOVERED );

    unpackOptional( padstack.front_outer_layers().plugging_mode(), FrontOuterLayers().has_plugging,
                    VPM_PLUGGED, VPM_UNPLUGGED );

    unpackOptional( padstack.back_outer_layers().plugging_mode(), BackOuterLayers().has_plugging,
                    VPM_PLUGGED, VPM_UNPLUGGED );

    unpackOptional( padstack.front_outer_layers().solder_paste_mode(),
                    FrontOuterLayers().has_solder_paste, SPM_PASTE, SPM_NO_PASTE );

    unpackOptional( padstack.back_outer_layers().solder_paste_mode(),
                    BackOuterLayers().has_solder_paste, SPM_PASTE, SPM_NO_PASTE );

    if( padstack.front_outer_layers().has_solder_mask_settings()
        && padstack.front_outer_layers().solder_mask_settings().has_solder_mask_margin() )
    {
        FrontOuterLayers().solder_mask_margin =
            padstack.front_outer_layers().solder_mask_settings().solder_mask_margin().value_nm();
    }
    else
    {
        FrontOuterLayers().solder_mask_margin = std::nullopt;
    }

    if( padstack.back_outer_layers().has_solder_mask_settings()
        && padstack.back_outer_layers().solder_mask_settings().has_solder_mask_margin() )
    {
        BackOuterLayers().solder_mask_margin =
                padstack.back_outer_layers().solder_mask_settings().solder_mask_margin().value_nm();
    }
    else
    {
        BackOuterLayers().solder_mask_margin = std::nullopt;
    }

    if( padstack.front_outer_layers().has_solder_paste_settings()
        && padstack.front_outer_layers().solder_paste_settings().has_solder_paste_margin() )
    {
        FrontOuterLayers().solder_paste_margin =
            padstack.front_outer_layers().solder_paste_settings().solder_paste_margin().value_nm();
    }
    else
    {
        FrontOuterLayers().solder_paste_margin = std::nullopt;
    }

    if( padstack.back_outer_layers().has_solder_paste_settings()
        && padstack.back_outer_layers().solder_paste_settings().has_solder_paste_margin() )
    {
        BackOuterLayers().solder_paste_margin =
            padstack.back_outer_layers().solder_paste_settings().solder_paste_margin().value_nm();
    }
    else
    {
        BackOuterLayers().solder_paste_margin = std::nullopt;
    }

    if( padstack.front_outer_layers().has_solder_paste_settings()
        && padstack.front_outer_layers().solder_paste_settings().has_solder_paste_margin_ratio() )
    {
        FrontOuterLayers().solder_paste_margin_ratio =
            padstack.front_outer_layers().solder_paste_settings().solder_paste_margin_ratio().value();
    }
    else
    {
        FrontOuterLayers().solder_paste_margin_ratio = std::nullopt;
    }

    if( padstack.back_outer_layers().has_solder_paste_settings()
        && padstack.back_outer_layers().solder_paste_settings().has_solder_paste_margin_ratio() )
    {
        BackOuterLayers().solder_paste_margin_ratio =
            padstack.back_outer_layers().solder_paste_settings().solder_paste_margin_ratio().value();
    }
    else
    {
        BackOuterLayers().solder_paste_margin_ratio = std::nullopt;
    }


    return true;
}


bool PADSTACK::Deserialize( const google::protobuf::Any& aContainer )
{
    kiapi::board::types::PadStack padstack;

    if( !aContainer.UnpackTo( &padstack ) )
        return false;

    return Deserialize( padstack );
}


// A backdrill's side is identified by its start layer (F_Cu = top, B_Cu = bottom), not by which
// drill slot it occupies. Reads scan both slots so a board written by KiCad 10.0 - which stored the
// top backdrill in the tertiary slot - is understood, and writes always stamp the start layer so a
// backdrill saved here is read back correctly by older KiCad. Presence is keyed on the drill size.
const PADSTACK::DRILL_PROPS* PADSTACK::findBackdrillDrill( bool aTop ) const
{
    PCB_LAYER_ID side = aTop ? F_Cu : B_Cu;

    if( m_secondaryDrill.size.x > 0 && m_secondaryDrill.start == side )
        return &m_secondaryDrill;

    if( m_tertiaryDrill.size.x > 0 && m_tertiaryDrill.start == side )
        return &m_tertiaryDrill;

    return nullptr;
}


PADSTACK::DRILL_PROPS* PADSTACK::findBackdrillDrill( bool aTop )
{
    return const_cast<DRILL_PROPS*>( std::as_const( *this ).findBackdrillDrill( aTop ) );
}


PADSTACK::DRILL_PROPS& PADSTACK::backdrillWriteSlot( bool aTop )
{
    if( DRILL_PROPS* existing = findBackdrillDrill( aTop ) )
        return *existing;

    DRILL_PROPS& home = aTop ? m_secondaryDrill : m_tertiaryDrill;
    DRILL_PROPS& other = aTop ? m_tertiaryDrill : m_secondaryDrill;
    PCB_LAYER_ID otherSide = aTop ? B_Cu : F_Cu;

    // Displace to the other slot only when the canonical home is already taken by the opposite
    // side, which happens when extending a backdrill on a board written by KiCad 10.0.
    if( home.size.x > 0 && home.start == otherSide )
        return other;

    return home;
}


void PADSTACK::clearBackdrillSide( bool aTop )
{
    PCB_LAYER_ID side = aTop ? F_Cu : B_Cu;

    if( m_secondaryDrill.start == side )
        m_secondaryDrill.size = { 0, 0 };

    if( m_tertiaryDrill.start == side )
        m_tertiaryDrill.size = { 0, 0 };
}


BACKDRILL_MODE PADSTACK::GetBackdrillMode() const
{
    bool hasTop = findBackdrillDrill( true ) != nullptr;
    bool hasBottom = findBackdrillDrill( false ) != nullptr;

    if( hasTop && hasBottom )
        return BACKDRILL_MODE::BACKDRILL_BOTH;

    if( hasTop )
        return BACKDRILL_MODE::BACKDRILL_TOP;

    if( hasBottom )
        return BACKDRILL_MODE::BACKDRILL_BOTTOM;

    return BACKDRILL_MODE::NO_BACKDRILL;
}


void PADSTACK::SetBackdrillMode( BACKDRILL_MODE aMode )
{
    auto apply =
            [this]( bool aTop, bool aWant )
            {
                if( aWant )
                {
                    DRILL_PROPS& drill = backdrillWriteSlot( aTop );
                    drill.start = aTop ? F_Cu : B_Cu;
                    drill.shape = PAD_DRILL_SHAPE::CIRCLE;

                    if( drill.end == UNDEFINED_LAYER )
                        drill.end = drill.start;             // Must-cut a single copper layer

                    if( drill.size.x <= 0 )
                        drill.size = m_drill.size * 1.1;     // Backdrill slightly larger than main drill
                }
                else
                {
                    clearBackdrillSide( aTop );
                }
            };

    apply( true, aMode == BACKDRILL_MODE::BACKDRILL_TOP || aMode == BACKDRILL_MODE::BACKDRILL_BOTH );
    apply( false, aMode == BACKDRILL_MODE::BACKDRILL_BOTTOM || aMode == BACKDRILL_MODE::BACKDRILL_BOTH );
}


std::optional<int> PADSTACK::GetBackdrillSize( bool aTop ) const
{
    if( const DRILL_PROPS* drill = findBackdrillDrill( aTop ) )
        return drill->size.x;

    return std::nullopt;
}


void PADSTACK::SetBackdrillSize( bool aTop, std::optional<int> aSize )
{
    if( aSize.has_value() )
    {
        DRILL_PROPS& target = backdrillWriteSlot( aTop );
        target.size = { *aSize, *aSize };
        target.shape = PAD_DRILL_SHAPE::CIRCLE;
        target.start = aTop ? F_Cu : B_Cu;
    }
    else
    {
        clearBackdrillSide( aTop );
    }
}


PCB_LAYER_ID PADSTACK::GetBackdrillEndLayer( bool aTop ) const
{
    if( const DRILL_PROPS* drill = findBackdrillDrill( aTop ) )
        return drill->end;

    return UNDEFINED_LAYER;
}


void PADSTACK::SetBackdrillEndLayer( bool aTop, PCB_LAYER_ID aLayer )
{
    // A backdrill with no must-cut layer does not exist (matching the via layer sanitizer), so
    // clearing the must-cut clears the side rather than leaving a sizeful drill with no end.
    if( aLayer == UNDEFINED_LAYER )
    {
        clearBackdrillSide( aTop );
        return;
    }

    DRILL_PROPS& target = backdrillWriteSlot( aTop );

    target.end = aLayer;
    target.start = aTop ? F_Cu : B_Cu;
}

void PADSTACK::Serialize( kiapi::board::types::PadStack& padstack ) const
{
    using namespace kiapi::board::types;

    padstack.set_type( ToProtoEnum<MODE, PadStackType>( m_mode ) );
    kiapi::board::PackLayerSet( *padstack.mutable_layers(), m_layerSet );
    padstack.mutable_angle()->set_value_degrees( m_orientation.GetAngle().AsDegrees() );

    kiapi::common::PackVector2( *padstack.mutable_drill()->mutable_diameter(), m_drill.size );
    padstack.mutable_drill()->set_start_layer( ToProtoEnum<PCB_LAYER_ID, BoardLayer>( m_drill.start ) );
    padstack.mutable_drill()->set_end_layer( ToProtoEnum<PCB_LAYER_ID, BoardLayer>( m_drill.end ) );
    padstack.mutable_drill()->set_shape( ToProtoEnum<PAD_DRILL_SHAPE, kiapi::board::types::DrillShape>( m_drill.shape ) );

    if( m_drill.is_capped.has_value() )
        padstack.mutable_drill()->set_capped( m_drill.is_capped.value() ? VDCM_CAPPED : VDCM_UNCAPPED );

    if( m_drill.is_filled.has_value() )
        padstack.mutable_drill()->set_filled( m_drill.is_filled.value() ? VDFM_FILLED : VDFM_UNFILLED );

    if( m_secondaryDrill.size.x > 0 )
    {
        DrillProperties* secondary = padstack.mutable_secondary_drill();
        kiapi::common::PackVector2( *secondary->mutable_diameter(), m_secondaryDrill.size );
        secondary->set_start_layer( ToProtoEnum<PCB_LAYER_ID, BoardLayer>( m_secondaryDrill.start ) );
        secondary->set_end_layer( ToProtoEnum<PCB_LAYER_ID, BoardLayer>( m_secondaryDrill.end ) );
        secondary->set_shape( ToProtoEnum<PAD_DRILL_SHAPE, kiapi::board::types::DrillShape>( m_secondaryDrill.shape ) );

        if( m_secondaryDrill.is_capped.has_value() )
            secondary->set_capped( m_secondaryDrill.is_capped.value() ? VDCM_CAPPED : VDCM_UNCAPPED );

        if( m_secondaryDrill.is_filled.has_value() )
            secondary->set_filled( m_secondaryDrill.is_filled.value() ? VDFM_FILLED : VDFM_UNFILLED );
    }

    if( m_tertiaryDrill.size.x > 0 )
    {
        DrillProperties* tertiary = padstack.mutable_tertiary_drill();
        kiapi::common::PackVector2( *tertiary->mutable_diameter(), m_tertiaryDrill.size );
        tertiary->set_start_layer( ToProtoEnum<PCB_LAYER_ID, BoardLayer>( m_tertiaryDrill.start ) );
        tertiary->set_end_layer( ToProtoEnum<PCB_LAYER_ID, BoardLayer>( m_tertiaryDrill.end ) );
        tertiary->set_shape( ToProtoEnum<PAD_DRILL_SHAPE, kiapi::board::types::DrillShape>( m_tertiaryDrill.shape ) );

        if( m_tertiaryDrill.is_capped.has_value() )
            tertiary->set_capped( m_tertiaryDrill.is_capped.value() ? VDCM_CAPPED : VDCM_UNCAPPED );

        if( m_tertiaryDrill.is_filled.has_value() )
            tertiary->set_filled( m_tertiaryDrill.is_filled.value() ? VDFM_FILLED : VDFM_UNFILLED );
    }

    auto packPostMachining = []( const PADSTACK::POST_MACHINING_PROPS& aProps,
                                 PostMachiningProperties* aProto )
    {
        if( aProps.mode.has_value() )
        {
            switch( aProps.mode.value() )
            {
            case PAD_DRILL_POST_MACHINING_MODE::NOT_POST_MACHINED: aProto->set_mode( VDPM_NOT_POST_MACHINED ); break;
            case PAD_DRILL_POST_MACHINING_MODE::COUNTERBORE:       aProto->set_mode( VDPM_COUNTERBORE );       break;
            case PAD_DRILL_POST_MACHINING_MODE::COUNTERSINK:       aProto->set_mode( VDPM_COUNTERSINK );       break;
            default:                                                                                           break;
            }
        }

        kiapi::common::PackDistance( *aProto->mutable_size(), aProps.size );
        kiapi::common::PackDistance( *aProto->mutable_depth(), aProps.depth );
        aProto->mutable_angle()->set_value_degrees( EDA_ANGLE( aProps.angle / 10.0, DEGREES_T ).AsDegrees() );
    };

    if( m_frontPostMachining.mode.has_value() || m_frontPostMachining.size > 0 )
        packPostMachining( m_frontPostMachining, padstack.mutable_front_post_machining() );

    if( m_backPostMachining.mode.has_value() || m_backPostMachining.size > 0 )
        packPostMachining( m_backPostMachining, padstack.mutable_back_post_machining() );

    ForEachUniqueLayer(
            [&]( PCB_LAYER_ID aLayer )
            {
                PadStackLayer* layer = padstack.add_copper_layers();
                const COPPER_LAYER_PROPS& props = CopperLayer( aLayer );

                layer->set_layer( ToProtoEnum<PCB_LAYER_ID, BoardLayer>( aLayer ) );
                kiapi::common::PackVector2( *layer->mutable_size(), props.shape.size );
                layer->set_shape( ToProtoEnum<PAD_SHAPE, kiapi::board::types::PadStackShape>( props.shape.shape ) );
                kiapi::common::PackVector2( *layer->mutable_offset(), props.shape.offset );
                layer->set_custom_anchor_shape( ToProtoEnum<PAD_SHAPE, kiapi::board::types::PadStackShape>( props.shape.anchor_shape ) );
                layer->set_chamfer_ratio( props.shape.chamfered_rect_ratio );
                layer->set_corner_rounding_ratio( props.shape.round_rect_radius_ratio );

                if( props.shape.shape == PAD_SHAPE::TRAPEZOID )
                    kiapi::common::PackVector2( *layer->mutable_trapezoid_delta(), props.shape.trapezoid_delta_size );

                if( props.shape.chamfered_rect_positions & RECT_CHAMFER_TOP_LEFT )
                    layer->mutable_chamfered_corners()->set_top_left( true );

                if( props.shape.chamfered_rect_positions & RECT_CHAMFER_TOP_RIGHT )
                    layer->mutable_chamfered_corners()->set_top_right( true );

                if( props.shape.chamfered_rect_positions & RECT_CHAMFER_BOTTOM_LEFT )
                    layer->mutable_chamfered_corners()->set_bottom_left( true );

                if( props.shape.chamfered_rect_positions & RECT_CHAMFER_BOTTOM_RIGHT )
                    layer->mutable_chamfered_corners()->set_bottom_right( true );

                for( const std::shared_ptr<PCB_SHAPE>& shape : props.custom_shapes )
                {
                    google::protobuf::Any a;
                    shape->Serialize( a );

                    if( !a.UnpackTo( layer->add_custom_shapes() ) )
                        wxFAIL_MSG( wxT( "Failed to unpack PADSTACK from internal serialization" ) );
                }
            } );

    if( CopperLayer( ALL_LAYERS ).zone_connection.has_value() )
    {
        padstack.mutable_zone_settings()->set_zone_connection(
                ToProtoEnum<ZONE_CONNECTION, kiapi::board::types::ZoneConnectionStyle>( CopperLayer( ALL_LAYERS ).zone_connection.value() ) );
    }

    if( CopperLayer( ALL_LAYERS ).thermal_gap.has_value() )
    {
        padstack.mutable_zone_settings()->mutable_thermal_spokes()->mutable_gap()->set_value_nm(
                CopperLayer( ALL_LAYERS ).thermal_gap.value() );
    }

    if( CopperLayer( ALL_LAYERS ).thermal_spoke_width.has_value() )
    {
        padstack.mutable_zone_settings()->mutable_thermal_spokes()->mutable_width()->set_value_nm(
                CopperLayer( ALL_LAYERS ).thermal_spoke_width.value() );
    }

    if( CopperLayer( ALL_LAYERS ).thermal_spoke_angle.has_value() )
    {
        padstack.mutable_zone_settings()->mutable_thermal_spokes()->mutable_angle()->set_value_degrees(
                CopperLayer( ALL_LAYERS ).thermal_spoke_angle.value().GetAngle().AsDegrees() );
    }

    padstack.set_unconnected_layer_removal( ToProtoEnum<UNCONNECTED_LAYER_MODE,
                                            kiapi::board::types::UnconnectedLayerRemoval>( m_unconnectedLayerMode ) );

    if( FrontOuterLayers().has_solder_mask.has_value() )
    {
        padstack.mutable_front_outer_layers()->set_solder_mask_mode(
                FrontOuterLayers().has_solder_mask.value() ? SMM_MASKED : SMM_UNMASKED );
    }

    if( BackOuterLayers().has_solder_mask.has_value() )
    {
        padstack.mutable_back_outer_layers()->set_solder_mask_mode(
                BackOuterLayers().has_solder_mask.value() ? SMM_MASKED : SMM_UNMASKED );
    }

    if( FrontOuterLayers().has_covering.has_value() )
    {
        padstack.mutable_front_outer_layers()->set_covering_mode(
                FrontOuterLayers().has_covering.value() ? VCM_COVERED : VCM_UNCOVERED );
    }

    if( BackOuterLayers().has_covering.has_value() )
    {
        padstack.mutable_back_outer_layers()->set_covering_mode(
                BackOuterLayers().has_covering.value() ? VCM_COVERED : VCM_UNCOVERED );
    }

    if( FrontOuterLayers().has_plugging.has_value() )
    {
        padstack.mutable_front_outer_layers()->set_plugging_mode(
                FrontOuterLayers().has_plugging.value() ? VPM_PLUGGED : VPM_UNPLUGGED );
    }

    if( BackOuterLayers().has_plugging.has_value() )
    {
        padstack.mutable_back_outer_layers()->set_plugging_mode(
                BackOuterLayers().has_plugging.value() ? VPM_PLUGGED : VPM_UNPLUGGED );
    }

    if( FrontOuterLayers().has_solder_paste.has_value() )
    {
        padstack.mutable_front_outer_layers()->set_solder_paste_mode(
                FrontOuterLayers().has_solder_paste.value() ? SPM_PASTE : SPM_NO_PASTE );
    }

    if( BackOuterLayers().has_solder_paste.has_value() )
    {
        padstack.mutable_back_outer_layers()->set_solder_paste_mode(
                BackOuterLayers().has_solder_paste.value() ? SPM_PASTE : SPM_NO_PASTE );
    }

    if( FrontOuterLayers().solder_mask_margin.has_value() )
    {
        padstack.mutable_front_outer_layers()->mutable_solder_mask_settings()->mutable_solder_mask_margin()->set_value_nm(
                FrontOuterLayers().solder_mask_margin.value() );
    }

    if( BackOuterLayers().solder_mask_margin.has_value() )
    {
        padstack.mutable_back_outer_layers()->mutable_solder_mask_settings()->mutable_solder_mask_margin()->set_value_nm(
                BackOuterLayers().solder_mask_margin.value() );
    }

    if( FrontOuterLayers().solder_paste_margin.has_value() )
    {
        padstack.mutable_front_outer_layers()->mutable_solder_paste_settings()->mutable_solder_paste_margin()->set_value_nm(
                FrontOuterLayers().solder_paste_margin.value() );
    }

    if( BackOuterLayers().solder_paste_margin.has_value() )
    {
        padstack.mutable_back_outer_layers()->mutable_solder_paste_settings()->mutable_solder_paste_margin()->set_value_nm(
                BackOuterLayers().solder_paste_margin.value() );
    }

    if( FrontOuterLayers().solder_paste_margin_ratio.has_value() )
    {
        padstack.mutable_front_outer_layers()->mutable_solder_paste_settings()->mutable_solder_paste_margin_ratio()->set_value(
                FrontOuterLayers().solder_paste_margin_ratio.value() );
    }

    if( BackOuterLayers().solder_paste_margin_ratio.has_value() )
    {
        padstack.mutable_back_outer_layers()->mutable_solder_paste_settings()->mutable_solder_paste_margin_ratio()->set_value(
                BackOuterLayers().solder_paste_margin_ratio.value() );
    }

}


void PADSTACK::Serialize( google::protobuf::Any& aContainer ) const
{
    kiapi::board::types::PadStack padstack;
    Serialize( padstack );

    if( !aContainer.PackFrom( padstack ) )
        wxFAIL_MSG( wxT( "Failed to pack PADSTACK" ) );
}


void PADSTACK::SetSize( const VECTOR2I& aSize, PCB_LAYER_ID aLayer )
{
    VECTOR2I size = aSize;

    if( size.x < 0 )
        size.x = 0;

    if( size.y < 0 )
        size.y = 0;

    CopperLayer( aLayer ).shape.size = size;
}


const VECTOR2I& PADSTACK::Size( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).shape.size;
}


PAD_SHAPE PADSTACK::Shape( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).shape.shape;
}


void PADSTACK::SetShape( PAD_SHAPE aShape, PCB_LAYER_ID aLayer )
{
    CopperLayer( aLayer ).shape.shape = aShape;
}


PAD_DRILL_SHAPE PADSTACK::DrillShape() const
{
    return m_drill.shape;
}


void PADSTACK::SetDrillShape( PAD_DRILL_SHAPE aShape )
{
    m_drill.shape = aShape;
}


VECTOR2I& PADSTACK::Offset( PCB_LAYER_ID aLayer )
{
    return CopperLayer( aLayer ).shape.offset;
}


const VECTOR2I& PADSTACK::Offset( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).shape.offset;
}


void PADSTACK::SetOffset( const VECTOR2I& aOffset, PCB_LAYER_ID aLayer )
{
    CopperLayer( aLayer ).shape.offset = aOffset;
}


PAD_SHAPE PADSTACK::AnchorShape( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).shape.anchor_shape;
}


void PADSTACK::SetAnchorShape( PAD_SHAPE aShape, PCB_LAYER_ID aLayer )
{
    CopperLayer( aLayer ).shape.anchor_shape = aShape;
}


VECTOR2I& PADSTACK::TrapezoidDeltaSize( PCB_LAYER_ID aLayer )
{
    return CopperLayer( aLayer ).shape.trapezoid_delta_size;
}


const VECTOR2I& PADSTACK::TrapezoidDeltaSize( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).shape.trapezoid_delta_size;
}


double PADSTACK::RoundRectRadiusRatio( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).shape.round_rect_radius_ratio;
}


void PADSTACK::SetRoundRectRadiusRatio( double aRatio, PCB_LAYER_ID aLayer )
{
    CopperLayer( aLayer ).shape.round_rect_radius_ratio = aRatio;
}


int PADSTACK::RoundRectRadius( PCB_LAYER_ID aLayer ) const
{
    const VECTOR2I& size = Size( aLayer );
    return KiROUND( std::min( size.x, size.y ) * RoundRectRadiusRatio( aLayer ) );
}


void PADSTACK::SetRoundRectRadius( double aRadius, PCB_LAYER_ID aLayer )
{
    const VECTOR2I& size = Size( aLayer );
    int min_r = std::min( size.x, size.y );

    if( min_r > 0 )
        SetRoundRectRadiusRatio( aRadius / min_r, aLayer );
}


double PADSTACK::ChamferRatio( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).shape.chamfered_rect_ratio;
}


void PADSTACK::SetChamferRatio( double aRatio, PCB_LAYER_ID aLayer )
{
    CopperLayer( aLayer ).shape.chamfered_rect_ratio = aRatio;
}


int& PADSTACK::ChamferPositions( PCB_LAYER_ID aLayer )
{
    return CopperLayer( aLayer ).shape.chamfered_rect_positions;
}


const int& PADSTACK::ChamferPositions( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).shape.chamfered_rect_positions;
}


void PADSTACK::SetChamferPositions( int aPositions, PCB_LAYER_ID aLayer )
{
    CopperLayer( aLayer ).shape.chamfered_rect_positions = aPositions;
}


std::optional<int>& PADSTACK::Clearance( PCB_LAYER_ID aLayer )
{
    return CopperLayer( aLayer ).clearance;
}


const std::optional<int>& PADSTACK::Clearance( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).clearance;
}


std::optional<int>& PADSTACK::SolderMaskMargin( PCB_LAYER_ID aLayer )
{
    if( IsFrontLayer( aLayer ) )
        return FrontOuterLayers().solder_mask_margin;
    else if( IsBackLayer( aLayer ) )
        return BackOuterLayers().solder_mask_margin;
    else
        return FrontOuterLayers().solder_mask_margin; // Should not happen
}


const std::optional<int>& PADSTACK::SolderMaskMargin( PCB_LAYER_ID aLayer ) const
{
    if( IsFrontLayer( aLayer ) )
        return FrontOuterLayers().solder_mask_margin;
    else if( IsBackLayer( aLayer ) )
        return BackOuterLayers().solder_mask_margin;
    else
        return FrontOuterLayers().solder_mask_margin; // Should not happen
}


std::optional<int>& PADSTACK::SolderPasteMargin( PCB_LAYER_ID aLayer )
{
    if( IsFrontLayer( aLayer ) )
        return FrontOuterLayers().solder_paste_margin;
    else if( IsBackLayer( aLayer ) )
        return BackOuterLayers().solder_paste_margin;
    else
        return FrontOuterLayers().solder_paste_margin; // Should not happen
}


const std::optional<int>& PADSTACK::SolderPasteMargin( PCB_LAYER_ID aLayer ) const
{
    if( IsFrontLayer( aLayer ) )
        return FrontOuterLayers().solder_paste_margin;
    else if( IsBackLayer( aLayer ) )
        return BackOuterLayers().solder_paste_margin;
    else
        return FrontOuterLayers().solder_paste_margin; // Should not happen
}


std::optional<double>& PADSTACK::SolderPasteMarginRatio( PCB_LAYER_ID aLayer )
{
    if( IsFrontLayer( aLayer ) )
        return FrontOuterLayers().solder_paste_margin_ratio;
    else if( IsBackLayer( aLayer ) )
        return BackOuterLayers().solder_paste_margin_ratio;
    else
        return FrontOuterLayers().solder_paste_margin_ratio; // Should not happen
}


const std::optional<double>& PADSTACK::SolderPasteMarginRatio( PCB_LAYER_ID aLayer ) const
{
    if( IsFrontLayer( aLayer ) )
        return FrontOuterLayers().solder_paste_margin_ratio;
    else if( IsBackLayer( aLayer ) )
        return BackOuterLayers().solder_paste_margin_ratio;
    else
        return FrontOuterLayers().solder_paste_margin_ratio; // Should not happen
}


std::optional<ZONE_CONNECTION>& PADSTACK::ZoneConnection( PCB_LAYER_ID aLayer )
{
    return CopperLayer( aLayer ).zone_connection;
}


const std::optional<ZONE_CONNECTION>& PADSTACK::ZoneConnection( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).zone_connection;
}


std::optional<int>& PADSTACK::ThermalSpokeWidth( PCB_LAYER_ID aLayer )
{
    return CopperLayer( aLayer ).thermal_spoke_width;
}


const std::optional<int>& PADSTACK::ThermalSpokeWidth( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).thermal_spoke_width;
}


std::optional<int>& PADSTACK::ThermalGap( PCB_LAYER_ID aLayer )
{
    return CopperLayer( aLayer ).thermal_gap;
}


const std::optional<int>& PADSTACK::ThermalGap( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).thermal_gap;
}


EDA_ANGLE PADSTACK::DefaultThermalSpokeAngleForShape( PCB_LAYER_ID aLayer ) const
{
    PAD_SHAPE shape = Shape( aLayer );

    if( shape == PAD_SHAPE::CUSTOM )
        shape = AnchorShape( aLayer );

    return shape == PAD_SHAPE::CIRCLE ? ANGLE_45 : ANGLE_90;
}


EDA_ANGLE PADSTACK::ThermalSpokeAngle( PCB_LAYER_ID aLayer ) const
{
    if( CopperLayer( aLayer ).thermal_spoke_angle.has_value() )
        return CopperLayer( aLayer ).thermal_spoke_angle.value().GetAngle();

    return DefaultThermalSpokeAngleForShape( aLayer );
}


void PADSTACK::SetThermalSpokeAngle( EDA_ANGLE aAngle, PCB_LAYER_ID aLayer )
{
    CopperLayer( aLayer ).thermal_spoke_angle = aAngle;
}


std::vector<std::shared_ptr<PCB_SHAPE>>& PADSTACK::Primitives( PCB_LAYER_ID aLayer )
{
    return CopperLayer( aLayer ).custom_shapes;
}


const std::vector<std::shared_ptr<PCB_SHAPE>>& PADSTACK::Primitives( PCB_LAYER_ID aLayer ) const
{
    return CopperLayer( aLayer ).custom_shapes;
}


void PADSTACK::AddPrimitive( PCB_SHAPE* aShape, PCB_LAYER_ID aLayer )
{
    CopperLayer( aLayer ).custom_shapes.emplace_back( aShape );
}


void PADSTACK::AppendPrimitives( const std::vector<std::shared_ptr<PCB_SHAPE>>& aList,
                                 PCB_LAYER_ID aLayer )
{
    std::vector<std::shared_ptr<PCB_SHAPE>>& list = CopperLayer( aLayer ).custom_shapes;

    for( const std::shared_ptr<PCB_SHAPE>& item : aList )
    {
        PCB_SHAPE* new_shape = static_cast<PCB_SHAPE*>( item->Clone() );
        new_shape->SetParent( m_parent );
        list.emplace_back( new_shape );
    }
}


void PADSTACK::ReplacePrimitives( const std::vector<std::shared_ptr<PCB_SHAPE>>& aList,
                                  PCB_LAYER_ID aLayer )
{
    ClearPrimitives( aLayer );
    AppendPrimitives( aList, aLayer );
}


void PADSTACK::ClearPrimitives( PCB_LAYER_ID aLayer )
{
    CopperLayer( aLayer ).custom_shapes.clear();
}


PADSTACK::COPPER_LAYER_PROPS& PADSTACK::CopperLayer( PCB_LAYER_ID aLayer )
{
    if( m_mode == MODE::NORMAL )
        return m_copperProps[ALL_LAYERS];

    PCB_LAYER_ID key = aLayer;

    if( m_mode == MODE::FRONT_INNER_BACK )
    {
        if( IsFrontLayer( aLayer ) )
            key = F_Cu;
        else if( IsBackLayer( aLayer ) )
            key = B_Cu;
        else
            key = INNER_LAYERS;
    }

    // A write for an undefined non-copper layer must land where the readers look. Copper layers
    // keep their own entry, which per-layer padstacks rely on.
    if( m_mode == MODE::CUSTOM && IsNonCopperLayer( aLayer ) )
        return const_cast<COPPER_LAYER_PROPS&>( std::as_const( *this ).CopperLayer( aLayer ) );

    // A layer without an entry reads through to another one, so a new entry starts from what was read
    const bool readsThrough = m_copperProps.contains( ALL_LAYERS )
                              || ( m_mode == MODE::CUSTOM && !m_copperProps.empty() );

    if( !m_copperProps.contains( key ) && readsThrough )
    {
        COPPER_LAYER_PROPS inherited = std::as_const( *this ).CopperLayer( aLayer );

        // the new layer owns its primitives, as flipping or editing one layer must not change the other
        for( std::shared_ptr<PCB_SHAPE>& shape : inherited.custom_shapes )
        {
            shape.reset( static_cast<PCB_SHAPE*>( shape->Clone() ) );
            shape->SetParent( m_parent );
        }

        return m_copperProps.emplace( key, std::move( inherited ) ).first->second;
    }

    return m_copperProps[key];
}


const PADSTACK::COPPER_LAYER_PROPS& PADSTACK::CopperLayer( PCB_LAYER_ID aLayer ) const
{
    if( m_mode == MODE::FRONT_INNER_BACK )
    {
        if( IsFrontLayer( aLayer ) && m_copperProps.contains( F_Cu ) )
            return m_copperProps.at( F_Cu );
        else if( IsBackLayer( aLayer ) && m_copperProps.contains( B_Cu ) )
            return m_copperProps.at( B_Cu );
        else if( m_copperProps.contains( INNER_LAYERS ) )
            return m_copperProps.at( INNER_LAYERS );
    }
    else if( m_mode == MODE::CUSTOM )
    {
        if( IsFrontLayer( aLayer ) && m_copperProps.contains( F_Cu ) )
            return m_copperProps.at( F_Cu );
        else if( IsBackLayer( aLayer ) && m_copperProps.contains( B_Cu ) )
            return m_copperProps.at( B_Cu );

        if( m_copperProps.count( aLayer ) )
            return m_copperProps.at( aLayer );

        // For CUSTOM mode, fall back to ALL_LAYERS if available (e.g. for layers not yet
        // explicitly defined).  If ALL_LAYERS is also absent (e.g. after a FlipLayers()
        // that renamed the only entry from F_Cu to B_Cu), return whatever entry is first.
        if( m_copperProps.count( ALL_LAYERS ) )
            return m_copperProps.at( ALL_LAYERS );

        wxASSERT( !m_copperProps.empty() );
        return m_copperProps.begin()->second;
    }

    return m_copperProps.at( ALL_LAYERS );
}


void PADSTACK::ForEachUniqueLayer( const std::function<void( PCB_LAYER_ID )>& aMethod ) const
{
    if( m_mode == MODE::NORMAL )
    {
        aMethod( ALL_LAYERS );
    }
    else if( m_mode == MODE::FRONT_INNER_BACK )
    {
        aMethod( F_Cu );
        aMethod( INNER_LAYERS );
        aMethod( B_Cu );
    }
    else
    {
        for( const auto& [layer, props] : m_copperProps )
            aMethod( layer );
    }
}


std::vector<PCB_LAYER_ID> PADSTACK::UniqueLayers() const
{
    std::vector<PCB_LAYER_ID> layers;

    ForEachUniqueLayer(
            [&]( PCB_LAYER_ID layer )
            {
                layers.push_back( layer );
            } );

    return layers;
}


PCB_LAYER_ID PADSTACK::EffectiveLayerFor( PCB_LAYER_ID aLayer ) const
{
    if( m_mode == MODE::NORMAL )
        return ALL_LAYERS;

    if( m_mode == MODE::FRONT_INNER_BACK || IsNonCopperLayer( aLayer ) )
    {
        PCB_LAYER_ID candidate;

        if( IsFrontLayer( aLayer ) )
            candidate = F_Cu;
        else if( IsBackLayer( aLayer ) )
            candidate = B_Cu;
        else
            candidate = INNER_LAYERS;

        // FRONT_INNER_BACK always has all three sides.
        // In CUSTOM mode only return the side if the pad actually defines it.
        if( m_mode == MODE::FRONT_INNER_BACK || m_copperProps.count( candidate ) )
            return candidate;
    }

    if( m_copperProps.count( aLayer ) )
        return aLayer;

    // For CUSTOM mode, if ALL_LAYERS is present use it as the default; otherwise return the
    // first available layer (e.g. after FlipLayers renamed ALL_LAYERS from F_Cu to B_Cu).
    if( m_copperProps.count( ALL_LAYERS ) )
        return ALL_LAYERS;

    wxASSERT( !m_copperProps.empty() );
    return m_copperProps.begin()->first;
}


LSET PADSTACK::RelevantShapeLayers( const PADSTACK& aOther ) const
{
    LSET layers;

    if( m_mode == MODE::NORMAL && aOther.m_mode == MODE::NORMAL )
    {
        layers.set( ALL_LAYERS );
    }
    else
    {
        ForEachUniqueLayer(
                [&]( PCB_LAYER_ID layer )
                {
                    layers.set( layer );
                } );
        aOther.ForEachUniqueLayer(
                [&]( PCB_LAYER_ID layer )
                {
                    layers.set( layer );
                } );
    }

    return layers;
}


// Only an oblong drill's narrow axis is cleared all the way round the hole
static int effectiveDrillDiameter( const VECTOR2I& aSize )
{
    return aSize.y > 0 ? std::min( aSize.x, aSize.y ) : aSize.x;
}


static int surfaceKnockout( const BOARD_STACKUP& aStackup, const PADSTACK::POST_MACHINING_PROPS& aProps,
                            PCB_LAYER_ID aSurface, PCB_LAYER_ID aLayer )
{
    if( !aProps.mode.has_value()
            || *aProps.mode == PAD_DRILL_POST_MACHINING_MODE::NOT_POST_MACHINED
            || *aProps.mode == PAD_DRILL_POST_MACHINING_MODE::UNKNOWN
            || aProps.size <= 0 )
    {
        return 0;
    }

    bool   tapered = *aProps.mode == PAD_DRILL_POST_MACHINING_MODE::COUNTERSINK && aProps.angle > 0;
    double tanHalfAngle = tapered ? tan( ( aProps.angle / 10.0 ) * M_PI / 360.0 ) : 0.0;
    int    depth = aProps.depth;

    // A countersink given no depth bottoms out where its taper closes on the drill
    if( depth <= 0 && tapered )
        depth = static_cast<int>( ( aProps.size / 2.0 ) / tanHalfAngle );

    if( depth <= 0 )
        return 0;

    int layerDist = aStackup.GetLayerDistance( aSurface, aLayer );

    if( layerDist >= depth )
        return 0;

    return std::max( 0, aProps.size - static_cast<int>( 2.0 * layerDist * tanHalfAngle ) );
}


int PADSTACK::PostMachiningKnockout( const BOARD_STACKUP& aStackup, PCB_LAYER_ID aLayer ) const
{
    return std::max( surfaceKnockout( aStackup, m_frontPostMachining, F_Cu, aLayer ),
                     surfaceKnockout( aStackup, m_backPostMachining, B_Cu, aLayer ) );
}


int PADSTACK::MachiningKnockout( const BOARD& aBoard, PCB_LAYER_ID aLayer ) const
{
    if( m_secondaryDrill.size.x <= 0 && m_tertiaryDrill.size.x <= 0
            && !m_frontPostMachining.mode.has_value() && !m_backPostMachining.mode.has_value() )
    {
        return 0;
    }

    int knockout = PostMachiningKnockout( aBoard.GetDesignSettings().GetStackupDescriptor(), aLayer );

    for( const DRILL_PROPS* drill : { &m_secondaryDrill, &m_tertiaryDrill } )
    {
        if( drill->size.x <= 0 || drill->start == UNDEFINED_LAYER || drill->end == UNDEFINED_LAYER )
            continue;

        // An off-stack endpoint would widen the span onto layers the drill never reaches
        if( !aBoard.IsLayerEnabled( drill->start ) || !aBoard.IsLayerEnabled( drill->end ) )
            continue;

        // Contains honours copper Z-order; comparing raw PCB_LAYER_ID values instead puts B_Cu
        // above the inner layers and mis-spans any bottom-anchored backdrill
        if( LAYER_RANGE::Contains( drill->start, drill->end, aLayer ) )
            knockout = std::max( knockout, effectiveDrillDiameter( drill->size ) );
    }

    return knockout;
}


int PADSTACK::GetMaxHoleSize() const
{
    int maxHoleSize = Drill().size.x;

    const PADSTACK::POST_MACHINING_PROPS& frontPM = FrontPostMachining();
    const PADSTACK::POST_MACHINING_PROPS& backPM = BackPostMachining();

    if( frontPM.mode != PAD_DRILL_POST_MACHINING_MODE::NOT_POST_MACHINED
        && frontPM.mode != PAD_DRILL_POST_MACHINING_MODE::UNKNOWN )
    {
        maxHoleSize = std::max( maxHoleSize, frontPM.size );
    }

    if( backPM.mode != PAD_DRILL_POST_MACHINING_MODE::NOT_POST_MACHINED
        && backPM.mode != PAD_DRILL_POST_MACHINING_MODE::UNKNOWN )
    {
        maxHoleSize = std::max( maxHoleSize, backPM.size );
    }

    const PADSTACK::DRILL_PROPS& secondaryDrill = SecondaryDrill();
    const PADSTACK::DRILL_PROPS& tertiaryDrill = TertiaryDrill();

    if( secondaryDrill.start != UNDEFINED_LAYER && secondaryDrill.end != UNDEFINED_LAYER )
        maxHoleSize = std::max( maxHoleSize, secondaryDrill.size.x );

    if( tertiaryDrill.start != UNDEFINED_LAYER && tertiaryDrill.end != UNDEFINED_LAYER )
        maxHoleSize = std::max( maxHoleSize, tertiaryDrill.size.x );

    return maxHoleSize;
}


std::optional<bool> PADSTACK::IsTented( PCB_LAYER_ID aSide ) const
{
    if( IsFrontLayer( aSide ) )
        return FrontOuterLayers().has_solder_mask;
    else if( IsBackLayer( aSide ) )
        return BackOuterLayers().has_solder_mask;
    else
        return std::nullopt;
}


std::optional<bool> PADSTACK::IsCovered( PCB_LAYER_ID aSide ) const
{
    if( IsFrontLayer( aSide ) )
        return FrontOuterLayers().has_covering;
    else if( IsBackLayer( aSide ) )
        return BackOuterLayers().has_covering;
    else
        return std::nullopt;
}


std::optional<bool> PADSTACK::IsPlugged( PCB_LAYER_ID aSide ) const
{
    if( IsFrontLayer( aSide ) )
        return FrontOuterLayers().has_plugging;
    else if( IsBackLayer( aSide ) )
        return BackOuterLayers().has_plugging;
    else
        return std::nullopt;
}


std::optional<bool> PADSTACK::IsCapped() const
{
    return m_drill.is_capped;
}


std::optional<bool> PADSTACK::IsFilled() const
{
    return m_drill.is_filled;
}


#define TEST( a, b ) { if( a != b ) return a - b; }


int PADSTACK::Compare( const PADSTACK* aLeft, const PADSTACK* aRight )
{
    int diff;

    TEST( (int) aLeft->m_mode, (int) aRight->m_mode );

    if( aLeft->m_layerSet != aRight->m_layerSet )
    {
        const LSEQ leftSeq = aLeft->m_layerSet.Seq();
        const LSEQ rightSeq = aRight->m_layerSet.Seq();

        if( leftSeq != rightSeq )
            return leftSeq < rightSeq ? -1 : 1;
    }

    if( ( diff = wxString( aLeft->CustomName() ).Cmp( aRight->CustomName() ) ) != 0 )
        return diff;

    TEST( aLeft->m_orientation.GetAngle().AsTenthsOfADegree(),
          aRight->m_orientation.GetAngle().AsTenthsOfADegree() );

    if( ( diff = aLeft->m_frontMaskProps.Compare( aRight->m_frontMaskProps ) ) != 0 )
        return diff;

    if( ( diff = aLeft->m_backMaskProps.Compare( aRight->m_backMaskProps ) ) != 0 )
        return diff;

    TEST( (int) aLeft->m_unconnectedLayerMode, (int) aRight->m_unconnectedLayerMode );
    TEST( (int) aLeft->m_customShapeInZoneMode, (int) aRight->m_customShapeInZoneMode );

    if( ( diff = aLeft->m_drill.Compare( aRight->m_drill ) ) != 0 )
        return diff;

    if( ( diff = aLeft->m_secondaryDrill.Compare( aRight->m_secondaryDrill ) ) != 0 )
        return diff;

    if( ( diff = aLeft->m_tertiaryDrill.Compare( aRight->m_tertiaryDrill ) ) != 0 )
        return diff;

    if( ( diff = aLeft->m_frontPostMachining.Compare( aRight->m_frontPostMachining ) ) != 0 )
        return diff;

    if( ( diff = aLeft->m_backPostMachining.Compare( aRight->m_backPostMachining ) ) != 0 )
        return diff;

    // Custom padstacks store some layers and read the rest through, so walk every copper layer
    if( aLeft->m_mode == MODE::CUSTOM )
    {
        if( aLeft->m_copperProps.empty() || aRight->m_copperProps.empty() )
            return (int) aRight->m_copperProps.empty() - (int) aLeft->m_copperProps.empty();

        for( PCB_LAYER_ID layer : LSET::AllCuMask().Seq() )
        {
            if( ( diff = aLeft->CopperLayer( layer ).Compare( aRight->CopperLayer( layer ) ) ) != 0 )
                return diff;
        }

        return 0;
    }

    aLeft->ForEachUniqueLayer(
            [&]( PCB_LAYER_ID aLayer )
            {
                if( diff != 0 )     // we want to return the first non-matching layer
                    return;

                diff = aLeft->CopperLayer( aLayer ).Compare( aRight->CopperLayer( aLayer ) );
            } );

    if( diff != 0 )
        return diff;

    return 0;
}


bool PADSTACK::HasExplicitDefinitionForLayer( PCB_LAYER_ID aLayer ) const
{
    return m_copperProps.count( aLayer ) > 0;
}


double PADSTACK::Similarity( const PADSTACK& aOther ) const
{
    double similarity = 1.0;

    if( m_mode != aOther.m_mode )
        similarity *= 0.9;

    if( m_layerSet != aOther.m_layerSet )
        similarity *= 0.9;

    if( CustomName() != aOther.CustomName() )
        similarity *= 0.9;

    if( m_orientation != aOther.m_orientation )
        similarity *= 0.9;

    if( m_frontMaskProps != aOther.m_frontMaskProps )
        similarity *= 0.9;

    if( m_backMaskProps != aOther.m_backMaskProps )
        similarity *= 0.9;

    if( m_unconnectedLayerMode != aOther.m_unconnectedLayerMode )
        similarity *= 0.9;

    if( m_customShapeInZoneMode != aOther.m_customShapeInZoneMode )
        similarity *= 0.9;

    if( m_drill != aOther.m_drill )
        similarity *= 0.9;

    if( m_secondaryDrill != aOther.m_secondaryDrill )
        similarity *= 0.9;

    if( m_tertiaryDrill != aOther.m_tertiaryDrill )
        similarity *= 0.9;

    if( m_frontPostMachining != aOther.m_frontPostMachining )
        similarity *= 0.9;

    if( m_backPostMachining != aOther.m_backPostMachining )
        similarity *= 0.9;

    ForEachUniqueLayer(
            [&]( PCB_LAYER_ID aLayer )
            {
                similarity *= CopperLayer( aLayer ).Similarity( aOther.CopperLayer( aLayer ) );
            } );

    return similarity;
}


void PADSTACK::FlipLayers( BOARD* aBoard )
{
    auto flipLayer = [aBoard]( PCB_LAYER_ID aLayer )
    {
        return aBoard ? aBoard->FlipLayer( aLayer ) : ::FlipLayer( aLayer );
    };

    if( m_mode == MODE::FRONT_INNER_BACK )
    {
        std::unordered_map<PCB_LAYER_ID, COPPER_LAYER_PROPS> oldCopperProps = m_copperProps;
        m_copperProps.clear();

        m_copperProps[flipLayer( F_Cu )] = oldCopperProps[F_Cu];
        m_copperProps[INNER_LAYERS] = oldCopperProps[INNER_LAYERS];
        m_copperProps[flipLayer( B_Cu )] = oldCopperProps[B_Cu];
    }
    else if( m_mode == MODE::CUSTOM )
    {
        std::unordered_map<PCB_LAYER_ID, COPPER_LAYER_PROPS> oldCopperProps = m_copperProps;
        m_copperProps.clear();

        for( const auto& [layer, props] : oldCopperProps )
            m_copperProps[flipLayer( layer )] = props;
    }

    std::swap( m_frontMaskProps, m_backMaskProps );

    m_drill.start = flipLayer( m_drill.start );
    m_drill.end = flipLayer( m_drill.end );

    m_secondaryDrill.start = flipLayer( m_secondaryDrill.start );
    m_secondaryDrill.end = flipLayer( m_secondaryDrill.end );

    m_tertiaryDrill.start = flipLayer( m_tertiaryDrill.start );
    m_tertiaryDrill.end = flipLayer( m_tertiaryDrill.end );

    std::swap( m_frontPostMachining, m_backPostMachining );
}


PCB_LAYER_ID PADSTACK::StartLayer() const
{
    return m_drill.start;
}


PCB_LAYER_ID PADSTACK::EndLayer() const
{
    return m_drill.end;
}


wxString PADSTACK::Name() const
{
    return CustomName();
}


const wxChar* PADSTACK::CustomName() const
{
    if( m_customName )
        return m_customName->wx_str();

    return wxEmptyString;
}


void PADSTACK::SetCustomName( const wxString& aCustomName )
{
    if( aCustomName.IsEmpty() )
    {
        m_customName.reset();
    }
    else if( m_customName )
    {
        *m_customName = aCustomName;
    }
    else
    {
        m_customName = std::make_unique<wxString>( aCustomName );
    }
}


PADSTACK::SHAPE_PROPS::SHAPE_PROPS() :
        shape( PAD_SHAPE::CIRCLE ),
        anchor_shape( PAD_SHAPE::RECTANGLE ),
        size( 0, 0 ),
        offset( 0, 0 ),
        round_rect_radius_ratio( 0.0 ),
        chamfered_rect_ratio( 0.0 ),
        chamfered_rect_positions( 0 ),
        trapezoid_delta_size( 0, 0 )
{
}


bool PADSTACK::SHAPE_PROPS::operator==( const SHAPE_PROPS& aOther ) const
{
    return shape == aOther.shape &&
           anchor_shape == aOther.anchor_shape &&
           size == aOther.size &&
           offset == aOther.offset &&
           round_rect_radius_ratio == aOther.round_rect_radius_ratio &&
           chamfered_rect_ratio == aOther.chamfered_rect_ratio &&
           chamfered_rect_positions == aOther.chamfered_rect_positions &&
           trapezoid_delta_size == aOther.trapezoid_delta_size;
}


int PADSTACK::SHAPE_PROPS::Compare( const PADSTACK::SHAPE_PROPS& aOther ) const
{
    TEST( (int) shape, (int) aOther.shape );
    TEST( (int) anchor_shape, (int) aOther.anchor_shape );
    TEST( size.x, aOther.size.x );

    if( shape != PAD_SHAPE::CIRCLE && ( shape != PAD_SHAPE::CUSTOM || anchor_shape != PAD_SHAPE::CIRCLE ) )
        TEST( size.y, aOther.size.y );

    TEST( offset.x, aOther.offset.x );
    TEST( offset.y, aOther.offset.y );

    if( abs( round_rect_radius_ratio - aOther.round_rect_radius_ratio ) > 0.0001 )
        return round_rect_radius_ratio > aOther.round_rect_radius_ratio ? 1 : -1;

    if( abs( chamfered_rect_ratio - aOther.chamfered_rect_ratio ) > 0.0001 )
        return chamfered_rect_ratio > aOther.chamfered_rect_ratio ? 1 : -1;

    TEST( chamfered_rect_positions, aOther.chamfered_rect_positions );

    return 0;
}


bool PADSTACK::COPPER_LAYER_PROPS::operator==( const COPPER_LAYER_PROPS& aOther ) const
{
    if( !( shape == aOther.shape ) ) return false;
    if( zone_connection != aOther.zone_connection ) return false;
    if( thermal_spoke_width != aOther.thermal_spoke_width ) return false;
    if( thermal_spoke_angle != aOther.thermal_spoke_angle ) return false;
    if( thermal_gap != aOther.thermal_gap ) return false;
    if( clearance != aOther.clearance ) return false;

    if( custom_shapes.size() != aOther.custom_shapes.size() ) return false;

    for( size_t ii = 0; ii < custom_shapes.size(); ++ii )
    {
        if( !( *custom_shapes[ii] == *aOther.custom_shapes[ii] ) )
            return false;
    }

    return true;
}


double PADSTACK::COPPER_LAYER_PROPS::Similarity( const PADSTACK::COPPER_LAYER_PROPS& aOther ) const
{
    double similarity = 1.0;

    if( shape != aOther.shape )
        similarity *= 0.5;

    if( zone_connection != aOther.zone_connection )
        similarity *= 0.9;

    if( thermal_spoke_width != aOther.thermal_spoke_width )
        similarity *= 0.9;

    if( thermal_spoke_angle != aOther.thermal_spoke_angle )
        similarity *= 0.9;

    if( thermal_gap != aOther.thermal_gap )
        similarity *= 0.9;

    if( clearance != aOther.clearance )
        similarity *= 0.9;

    if( custom_shapes != aOther.custom_shapes )
        similarity *= 0.5;

    return similarity;
}


#define TEST_OPT( a, b, v )                                           \
        {                                                             \
            if( a.has_value() != b.has_value() )                      \
                return a.has_value() - b.has_value();                 \
            if( (int) a.value_or( v ) - (int) b.value_or( v ) != 0 )  \
                return (int) a.value_or( v ) - (int) b.value_or( v ); \
        }

#define TEST_OPT_ORIENTATION( a, b, v )                                                          \
        {                                                                                  \
            if( a.has_value() != b.has_value() )                                           \
                return a.has_value() - b.has_value();                                      \
            const EDA_ANGLE aVal = a.value_or( EDA_ORIENTATION( v ) ).GetAngle();          \
            const EDA_ANGLE bVal = b.value_or( EDA_ORIENTATION( v ) ).GetAngle();          \
            if( abs( aVal.AsDegrees() - bVal.AsDegrees() ) > 0.001 )                       \
                return aVal.AsDegrees() > bVal.AsDegrees() ? 1 : -1;                       \
        }


int PADSTACK::COPPER_LAYER_PROPS::Compare( const PADSTACK::COPPER_LAYER_PROPS& aOther ) const
{
    int diff;

    if( ( diff = shape.Compare( aOther.shape ) ) != 0 )
        return diff;

    TEST_OPT( zone_connection, aOther.zone_connection, ZONE_CONNECTION::NONE );
    TEST_OPT( thermal_spoke_width, aOther.thermal_spoke_width, 0 );
    TEST_OPT_ORIENTATION( thermal_spoke_angle, aOther.thermal_spoke_angle, ANGLE_0 );
    TEST_OPT( thermal_gap, aOther.thermal_gap, 0 );
    TEST_OPT( clearance, aOther.clearance, 0 );

    if( ( diff = (int) custom_shapes.size() - (int) aOther.custom_shapes.size() ) != 0 )
        return diff;

    for( int ii = 0; ii < (int) custom_shapes.size(); ++ii )
    {
        if( ( diff = custom_shapes[ii]->Compare( aOther.custom_shapes[ii].get() ) ) != 0 )
            return diff;
    }

    return 0;
}


bool PADSTACK::MASK_LAYER_PROPS::operator==( const MASK_LAYER_PROPS& aOther ) const
{
    return solder_mask_margin == aOther.solder_mask_margin &&
           solder_paste_margin == aOther.solder_paste_margin &&
           solder_paste_margin_ratio == aOther.solder_paste_margin_ratio &&
           has_solder_mask == aOther.has_solder_mask &&
           has_solder_paste == aOther.has_solder_paste &&
           has_covering == aOther.has_covering &&
           has_plugging == aOther.has_plugging;
}


int PADSTACK::MASK_LAYER_PROPS::Compare( const MASK_LAYER_PROPS& aOther ) const
{
    TEST_OPT( solder_mask_margin, aOther.solder_mask_margin, 0 );
    TEST_OPT( solder_paste_margin, aOther.solder_paste_margin, 0 );

    if( solder_paste_margin_ratio.has_value() != aOther.solder_paste_margin_ratio.has_value() )
        return solder_paste_margin_ratio.has_value() - aOther.solder_paste_margin_ratio.has_value();
    if( abs( solder_paste_margin_ratio.value_or( 0.0 ) - aOther.solder_paste_margin_ratio.value_or( 0.0 ) ) > 0.0001 )
        return solder_paste_margin_ratio.value_or( 0.0 ) > aOther.solder_paste_margin_ratio.value_or( 0.0 ) ? 1 : -1;

    TEST_OPT( has_solder_mask, aOther.has_solder_mask, false );
    TEST_OPT( has_solder_paste, aOther.has_solder_paste, false );
    TEST_OPT( has_covering, aOther.has_covering, false );
    TEST_OPT( has_plugging, aOther.has_plugging, false );

    return 0;
}


bool PADSTACK::DRILL_PROPS::operator==( const DRILL_PROPS& aOther ) const
{
    return size == aOther.size &&
           shape == aOther.shape &&
           start == aOther.start &&
           end == aOther.end &&
           is_filled == aOther.is_filled &&
           is_capped == aOther.is_capped;
}


int PADSTACK::DRILL_PROPS::Compare( const DRILL_PROPS& aOther ) const
{
    TEST( (int) shape, (int) aOther.shape );

    TEST( size.x, aOther.size.x );

    if( shape != PAD_DRILL_SHAPE::CIRCLE )
        TEST( size.y, aOther.size.y );

    TEST( (int) start, (int) aOther.start );
    TEST( (int) end, (int) aOther.end );

    TEST_OPT( is_filled, aOther.is_filled, false );
    TEST_OPT( is_capped, aOther.is_capped, false );

    return 0;
}


bool PADSTACK::POST_MACHINING_PROPS::operator==( const POST_MACHINING_PROPS& aOther ) const
{
    return mode == aOther.mode &&
           size == aOther.size &&
           depth == aOther.depth &&
           angle == aOther.angle;
}


int PADSTACK::POST_MACHINING_PROPS::Compare( const PADSTACK::POST_MACHINING_PROPS& aOther ) const
{
    TEST_OPT( mode, aOther.mode, PAD_DRILL_POST_MACHINING_MODE::UNKNOWN );
    TEST( size, aOther.size );
    TEST( depth, aOther.depth );
    TEST( angle, aOther.angle );

    return 0;
}


void PADSTACK::SetMode( MODE aMode )
{
    m_mode = aMode;
}
