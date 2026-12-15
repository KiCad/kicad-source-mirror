/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers.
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

#include <common.h>
#include <pcb_track.h>
#include <pad.h>
#include <footprint.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <drc/drc_provider.h>
#include <macros.h>
#include <convert_basic_shapes_to_polygon.h>
#include <board_design_settings.h>

/*
    Via/pad annular ring width test. Checks if there's sufficient copper ring around
    PTH/NPTH holes (vias/pads)
    Errors generated:
    - DRCE_ANNULAR_WIDTH

    Todo:
    - check pad holes too.
*/


class DRC_PROVIDER_ANNULAR_WIDTH : public DRC_PROVIDER
{
public:
    DRC_PROVIDER_ANNULAR_WIDTH() = default;
    ~DRC_PROVIDER_ANNULAR_WIDTH() override = default;

    bool Run() override;

    const wxString GetName() const override { return wxT( "annular_width" ); };
};


bool DRC_PROVIDER_ANNULAR_WIDTH::Run()
{
    if( m_drcEngine->IsErrorLimitExceeded( DRCE_ANNULAR_WIDTH ) )
    {
        REPORT_AUX( wxT( "Annular width violations ignored. Skipping check." ) );
        return true;    // continue with other tests
    }

    const int progressDelta = 500;

    if( !m_drcEngine->HasRulesForConstraintType( ANNULAR_WIDTH_CONSTRAINT ) )
    {
        REPORT_AUX( wxT( "No annular width constraints found. Tests not run." ) );
        return true;    // continue with other tests
    }

    if( !reportPhase( _( "Checking pad & via annular rings..." ) ) )
        return false;   // DRC cancelled

    auto calcEffort =
            []( BOARD_ITEM* item ) -> size_t
            {
                switch( item->Type() )
                {
                case PCB_VIA_T:
                    return 1;

                case PCB_PAD_T:
                {
                    PAD* pad = static_cast<PAD*>( item );

                    if( !pad->HasHole() || pad->GetAttribute() != PAD_ATTRIB::PTH )
                        return 0;

                    size_t effort = 0;

                    pad->Padstack().ForEachUniqueLayer(
                            [&pad, &effort]( PCB_LAYER_ID aLayer )
                            {
                                if( pad->GetOffset( aLayer ) == VECTOR2I( 0, 0 ) )
                                {
                                    switch( pad->GetShape( aLayer ) )
                                    {
                                    case PAD_SHAPE::CHAMFERED_RECT:
                                        if( pad->GetChamferRectRatio( aLayer ) > 0.30 )
                                            break;

                                        KI_FALLTHROUGH;

                                    case PAD_SHAPE::CIRCLE:
                                    case PAD_SHAPE::OVAL:
                                    case PAD_SHAPE::RECTANGLE:
                                    case PAD_SHAPE::ROUNDRECT:
                                        effort += 1;
                                        break;

                                    default:
                                        break;
                                    }
                                }

                                effort += 5;
                            } );

                    return effort;
                }

                default:
                    return 0;
                }
            };

    auto getPadAnnulusPts =
            []( PAD* pad, PCB_LAYER_ID layer, DRC_CONSTRAINT& constraint, const std::vector<const PAD*>& sameNumPads,
                VECTOR2I* ptA, VECTOR2I* ptB )
            {
                bool handled = false;

                if( pad->GetOffset( layer ) == VECTOR2I( 0, 0 ) )
                {
                    int xDist = KiROUND( ( pad->GetSize( layer ).x - pad->GetDrillSize().x ) / 2.0 );
                    int yDist = KiROUND( ( pad->GetSize( layer ).y - pad->GetDrillSize().y ) / 2.0 );

                    if( yDist < xDist )
                    {
                        *ptA = pad->GetPosition() - VECTOR2I( 0, pad->GetDrillSize().y / 2 );
                        *ptB = pad->GetPosition() - VECTOR2I( 0, pad->GetSize( layer ).y / 2 );
                    }
                    else
                    {
                        *ptA = pad->GetPosition() - VECTOR2I( pad->GetDrillSize().x / 2, 0 );
                        *ptB = pad->GetPosition() - VECTOR2I( pad->GetSize( layer ).x / 2, 0 );
                    }

                    RotatePoint( *ptA, pad->GetPosition(), pad->GetOrientation() );
                    RotatePoint( *ptB, pad->GetPosition(), pad->GetOrientation() );

                    switch( pad->GetShape( layer ) )
                    {
                    case PAD_SHAPE::CHAMFERED_RECT:
                        handled = pad->GetChamferRectRatio( layer ) <= 0.30;
                        break;

                    case PAD_SHAPE::CIRCLE:
                    case PAD_SHAPE::OVAL:
                    case PAD_SHAPE::RECTANGLE:
                    case PAD_SHAPE::ROUNDRECT:
                        handled = true;

                        break;

                    default:
                        break;
                    }
                }

                // A normal padstack shares one cached shape across its layers
                auto copperBBox =
                        [layer]( const PAD* aPad )
                        {
                            return aPad->GetEffectiveShape( layer, FLASHING::ALWAYS_FLASHED )->BBox();
                        };

                BOX2I                   padBBox = copperBBox( pad );
                std::vector<const PAD*> overlappingSameNumPads;

                for( const PAD* p : sameNumPads )
                {
                    if( p->IsOnLayer( layer ) && padBBox.Intersects( copperBBox( p ) ) )
                        overlappingSameNumPads.push_back( p );
                }

                // Same-number pads only add copper. Skip the slow path unless one fully covers this pad
                // (combined outline is then bigger than this pad alone) or one's drill cuts into this pad
                // (drill-to-drill copper becomes the real limit).
                bool overlapHasConstrainingHole = false;
                bool overlapCoversThisPad = false;

                for( const PAD* p : overlappingSameNumPads )
                {
                    if( copperBBox( p ).Contains( padBBox ) )
                        overlapCoversThisPad = true;

                    if( p->HasHole() )
                    {
                        BOX2I holeBBox = p->GetEffectiveHoleShape( layer, ANNULAR_WIDTH_CONSTRAINT )->BBox();

                        if( padBBox.Intersects( holeBBox ) )
                            overlapHasConstrainingHole = true;
                    }

                    if( overlapCoversThisPad && overlapHasConstrainingHole )
                        break;
                }

                if( handled
                        && !overlappingSameNumPads.empty()
                        && !overlapHasConstrainingHole
                        && !overlapCoversThisPad
                        && constraint.Value().HasMin()
                        && !constraint.Value().HasMax() )
                {
                    // Circle: same annular width all around, so the fast value is exact whenever any direction
                    // is uncovered. Non-circle has a narrow side an SMD can rescue by itself, so trust the fast
                    // value here only when it already passes.
                    if( pad->IsRound( layer ) )
                    {
                        return;
                    }
                    else
                    {
                        int width = ( *ptA - *ptB ).EuclideanNorm();

                        if( width >= constraint.Value().Min() )
                            return;
                    }
                }

                if( !handled || !overlappingSameNumPads.empty() )
                {
                    // Slow (but general purpose) method.
                    SHAPE_POLY_SET                 padOutline;
                    std::shared_ptr<SHAPE_SEGMENT> slot = pad->GetEffectiveHoleShape( layer,
                                                                                      ANNULAR_WIDTH_CONSTRAINT );

                    pad->TransformShapeToPolygon( padOutline, layer, 0, pad->GetMaxError(), ERROR_INSIDE );

                    if( sameNumPads.empty() )
                    {
                        if( !padOutline.Collide( pad->GetPosition() ) )
                        {
                            // Hole outside pad
                            *ptA = pad->GetPosition();
                            *ptB = pad->GetPosition();
                        }
                        else
                        {
                            padOutline.NearestPoints( slot.get(), *ptA, *ptB );
                        }
                    }
                    else if( constraint.Value().HasMin() )
                    {
                        SHAPE_POLY_SET aggregatePadOutline = padOutline;
                        SHAPE_POLY_SET otherPadHoles;
                        SHAPE_POLY_SET slotPolygon;

                        slot->TransformToPolygon( slotPolygon, 0, ERROR_INSIDE );

                        for( const PAD* sameNumPad : sameNumPads )
                        {
                            // Construct the full pad with outline and hole.
                            sameNumPad->TransformShapeToPolygon( aggregatePadOutline, layer, 0, pad->GetMaxError(),
                                                                 ERROR_OUTSIDE );

                            sameNumPad->TransformHoleToPolygon( otherPadHoles, 0, pad->GetMaxError(), ERROR_INSIDE );
                        }

                        aggregatePadOutline.BooleanSubtract( otherPadHoles );

                        if( !aggregatePadOutline.Collide( pad->GetPosition() ) )
                        {
                            // Hole outside pad
                            *ptA = pad->GetPosition();
                            *ptB = pad->GetPosition();
                        }
                        else
                        {
                            aggregatePadOutline.NearestPoints( slot.get(), *ptA, *ptB );
                        }
                    }
                }
            };

    auto checkConstraint =
            [&]( DRC_CONSTRAINT& constraint, BOARD_ITEM* item, const VECTOR2I& ptA, const VECTOR2I& ptB,
                 PCB_LAYER_ID aLayer ) -> std::shared_ptr<DRC_ITEM>
            {
                if( constraint.GetSeverity() == RPT_SEVERITY_IGNORE )
                    return nullptr;

                int  v_min = 0;
                int  v_max = 0;
                bool fail_min = false;
                bool fail_max = false;
                int  width = ( ptA - ptB ).EuclideanNorm();

                auto padstackMode =
                        [&]()
                        {
                            if( PCB_VIA* via = dynamic_cast<PCB_VIA*>( item ) )
                                return via->Padstack().Mode();
                            else if( PAD* pad = dynamic_cast<PAD*>( item ) )
                                return pad->Padstack().Mode();
                            else
                                return PADSTACK::MODE::NORMAL;
                        };

                auto layerDesc =
                        [&]() -> wxString
                        {
                            if( aLayer == F_Cu )
                                return m_drcEngine->GetBoard()->GetLayerName( F_Cu );
                            else if( aLayer == B_Cu )
                                return m_drcEngine->GetBoard()->GetLayerName( B_Cu );
                            else if( padstackMode() == PADSTACK::MODE::FRONT_INNER_BACK )
                                return _( "Inner Layers" );
                            else
                                return m_drcEngine->GetBoard()->GetLayerName( aLayer );
                        };

                if( constraint.Value().HasMin() )
                {
                    v_min = constraint.Value().Min();
                    fail_min = width < v_min;
                }

                if( constraint.Value().HasMax() )
                {
                    v_max = constraint.Value().Max();
                    fail_max = width > v_max;
                }

                if( fail_min || fail_max )
                {
                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_ANNULAR_WIDTH );

                    if( fail_min )
                    {
                        if( padstackMode() == PADSTACK::MODE::NORMAL )
                        {
                            drcItem->SetErrorDetail( formatMsg( _( "(%s min annular width %s; actual %s)" ),
                                                                constraint.GetName(),
                                                                v_min,
                                                                width ) );
                        }
                        else
                        {
                            drcItem->SetErrorDetail( formatMsg( _( "(%s min annular width %s; actual %s on %s)" ),
                                                                constraint.GetName(),
                                                                v_min,
                                                                width,
                                                                layerDesc() ) );
                        }
                    }

                    if( fail_max )
                    {
                        drcItem->SetErrorDetail( formatMsg( _( "(%s max annular width %s; actual %s)" ),
                                                            constraint.GetName(),
                                                            v_max,
                                                            width ) );
                    }

                    drcItem->SetItems( item );
                    drcItem->SetViolatingRule( constraint.GetParentRule() );
                    return drcItem;
                }

                return nullptr;
            };

    // Report one marker per padstack shape, for its first most severe failure
    auto checkLayers =
            [&]( BOARD_ITEM* item, const std::vector<PCB_LAYER_ID>& aLayers, PCB_LAYER_ID aShapeLayer,
                 const std::function<void( PCB_LAYER_ID, DRC_CONSTRAINT&, VECTOR2I&, VECTOR2I& )>& aMeasure )
            {
                std::shared_ptr<DRC_ITEM> worst;
                int                       worstRank = -1;
                VECTOR2I                  worstA;
                VECTOR2I                  worstB;
                PCB_LAYER_ID              worstLayer = aShapeLayer;

                for( PCB_LAYER_ID layer : aLayers )
                {
                    DRC_CONSTRAINT constraint = m_drcEngine->EvalRules( ANNULAR_WIDTH_CONSTRAINT, item, nullptr,
                                                                        layer );
                    VECTOR2I       ptA;
                    VECTOR2I       ptB;

                    aMeasure( layer, constraint, ptA, ptB );

                    std::shared_ptr<DRC_ITEM> drcItem = checkConstraint( constraint, item, ptA, ptB, layer );

                    if( !drcItem )
                        continue;

                    int rank = severityRank( constraint, DRCE_ANNULAR_WIDTH );

                    if( rank > worstRank )
                    {
                        worst = drcItem;
                        worstRank = rank;
                        worstA = ptA;
                        worstB = ptB;
                        worstLayer = layer;
                    }

                    if( worstRank == 2 )
                        break;
                }

                if( worst )
                    reportTwoPointGeometry( worst, item->GetPosition(), worstA, worstB, worstLayer );
            };

    auto checkAnnularWidth =
            [&]( BOARD_ITEM* item ) -> bool
            {
                if( m_drcEngine->IsErrorLimitExceeded( DRCE_ANNULAR_WIDTH ) )
                    return false;

                if( item->Type() == PCB_VIA_T )
                {
                    PCB_VIA* via = static_cast<PCB_VIA*>( item );

                    via->Padstack().ForEachUniqueLayer(
                            [&]( PCB_LAYER_ID aLayer )
                            {
                                if( via->IsGhostLayer( aLayer ) )
                                    return;

                                checkLayers( via, padstackRuleLayers( via, via->Padstack(), aLayer ), aLayer,
                                        [&]( PCB_LAYER_ID aRuleLayer, DRC_CONSTRAINT&, VECTOR2I& ptA, VECTOR2I& ptB )
                                        {
                                            ptA = via->GetPosition() - VECTOR2I( via->GetDrillValue() / 2, 0 );
                                            ptB = via->GetPosition() - VECTOR2I( via->GetWidth( aRuleLayer ) / 2, 0 );
                                        } );
                            } );
                }
                else if( item->Type() == PCB_PAD_T )
                {
                    PAD* pad = static_cast<PAD*>( item );

                    if( !pad->HasHole() || pad->GetAttribute() != PAD_ATTRIB::PTH )
                        return true;

                    std::vector<const PAD*> sameNumPads;

                    if( const FOOTPRINT* fp = static_cast<const FOOTPRINT*>( pad->GetParent() ) )
                        sameNumPads = fp->GetPads( pad->GetNumber(), pad );

                    pad->Padstack().ForEachUniqueLayer(
                            [&]( PCB_LAYER_ID aLayer )
                            {
                                std::vector<PCB_LAYER_ID> layers = { aLayer };

                                // Same-number pad aggregation is only trusted on the shape layer
                                if( sameNumPads.empty() )
                                    layers = padstackRuleLayers( pad, pad->Padstack(), aLayer );

                                checkLayers( pad, layers, aLayer,
                                        [&]( PCB_LAYER_ID aRuleLayer, DRC_CONSTRAINT& aConstraint, VECTOR2I& ptA,
                                             VECTOR2I& ptB )
                                        {
                                            getPadAnnulusPts( pad, aRuleLayer, aConstraint, sameNumPads, &ptA, &ptB );
                                        } );
                            } );
                }

                return true;
            };

    BOARD* board = m_drcEngine->GetBoard();
    size_t ii = 0;
    size_t total = 0;

    for( PCB_TRACK* item : board->Tracks() )
        total += calcEffort( item );

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
            total += calcEffort( pad );
    }

    for( PCB_TRACK* item : board->Tracks() )
    {
        ii += calcEffort( item );

        if( !reportProgress( ii, total, progressDelta ) )
            return false;   // DRC cancelled

        if( !checkAnnularWidth( item ) )
            break;
    }

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            ii += calcEffort( pad );

            if( !reportProgress( ii, total, progressDelta ) )
                return false;   // DRC cancelled

            if( !checkAnnularWidth( pad ) )
                break;
        }
    }

    return !m_drcEngine->IsCancelled();
}


namespace detail
{
static DRC_REGISTER_PROVIDER<DRC_PROVIDER_ANNULAR_WIDTH> dummy;
}
