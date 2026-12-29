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
#include <board_design_settings.h>
#include <footprint.h>
#include <layer_range.h>
#include <pcb_shape.h>
#include <pad.h>
#include <pcb_track.h>
#include <thread_pool.h>
#include <zone.h>

#include <geometry/seg.h>
#include <geometry/shape_poly_set.h>
#include <geometry/shape_segment.h>
#include <geometry/rtree/packed_rtree.h>

#include <drc/drc_engine.h>
#include <drc/drc_rtree.h>
#include <drc/drc_item.h>
#include <drc/drc_rule.h>
#include <drc/drc_provider.h>
#include <drc/drc_creepage_utils.h>
#include <drc/drc_zone_index.h>
#include <pcb_dimension.h>

#include <future>
#include <optional>
#include <set>

/*
    Copper clearance test. Checks all copper items (pads, vias, tracks, drawings, zones) for their
    electrical clearance.

    Errors generated:
    - DRCE_CLEARANCE
    - DRCE_HOLE_CLEARANCE
    - DRCE_TRACKS_CROSSING
    - DRCE_SHORTING_ITEMS
*/

class DRC_PROVIDER_COPPER_CLEARANCE : public DRC_PROVIDER
{
public:
    DRC_PROVIDER_COPPER_CLEARANCE () :
            m_drcEpsilon( 0 )
    {}

    ~DRC_PROVIDER_COPPER_CLEARANCE() override = default;

    bool Run() override;

    const wxString GetName() const override { return wxT( "clearance" ); };

private:
    /**
     * Checks for track/via/hole <-> clearance
     *
     * @param aItem Track to text
     * @param aItemShape Primitive track shape
     * @param aLayer Which layer to test (in case of vias this can be multiple
     * @param aOther item against which to test the track item
     * @param aPreparedOther
     * @return false if there is a clearance violation reported, true if there is none
     */
    bool testItemOnLayerAgainstItem( BOARD_ITEM* aItem, SHAPE* aItemShape, PCB_LAYER_ID aLayer, BOARD_ITEM* aOther,
                                     SHAPE* aPreparedOther );

    void testTrackClearances();

    bool testPadOnLayerAgainstItem( PAD* pad, const std::shared_ptr<SHAPE>& padShape, PCB_LAYER_ID layer,
                                    BOARD_ITEM* other, SHAPE* aPreparedOther );

    void testPadClearances();

    /// Copper zones on aLayer reachable from aItem at the worst clearance; aZones is reused
    void collectZonesNear( BOARD_ITEM* aItem, PCB_LAYER_ID aLayer, std::vector<ZONE*>& aZones );

    void testGraphicClearances();

    void testZonesToZones();

    void testTeardropClearances();

    void testItemAgainstZone( BOARD_ITEM* aItem, ZONE* aZone, PCB_LAYER_ID aLayer );

    void testKnockoutTextAgainstZone( BOARD_ITEM* aText, NETINFO_ITEM** aInheritedNet, ZONE* aZone );

    int sub_e( int aClearance )
    {
        return std::max( 0, aClearance - m_drcEpsilon );
    };

private:
    int            m_drcEpsilon;
    DRC_ZONE_INDEX m_zoneIndex;
};


bool DRC_PROVIDER_COPPER_CLEARANCE::Run()
{
    m_board = m_drcEngine->GetBoard();

    if( m_board->m_DRCMaxClearance <= 0 )
    {
        REPORT_AUX( wxT( "No Clearance constraints found. Tests not run." ) );
        return true;   // continue with other tests
    }

    m_drcEpsilon = m_board->GetDesignSettings().GetDRCEpsilon();

    struct ZONE_INDEX_GUARD
    {
        ~ZONE_INDEX_GUARD() { index.Clear(); }
        DRC_ZONE_INDEX& index;
    } zoneIndexGuard{ m_zoneIndex };

    m_zoneIndex.Build( m_board->m_DRCCopperZonesByLayer );

    if( !m_drcEngine->IsErrorLimitExceeded( DRCE_CLEARANCE ) )
    {
        if( !reportPhase( _( "Checking track & via clearances..." ) ) )
            return false;   // DRC cancelled

        testTrackClearances();
    }
    else if( !m_drcEngine->IsErrorLimitExceeded( DRCE_HOLE_CLEARANCE ) )
    {
        if( !reportPhase( _( "Checking hole clearances..." ) ) )
            return false;   // DRC cancelled

        testTrackClearances();
    }

    if( !m_drcEngine->IsErrorLimitExceeded( DRCE_CLEARANCE ) )
    {
        if( !reportPhase( _( "Checking pad clearances..." ) ) )
            return false;   // DRC cancelled

        testPadClearances();
    }
    else if( !m_drcEngine->IsErrorLimitExceeded( DRCE_SHORTING_ITEMS )
            || !m_drcEngine->IsErrorLimitExceeded( DRCE_HOLE_CLEARANCE ) )
    {
        if( !reportPhase( _( "Checking pads..." ) ) )
            return false;   // DRC cancelled

        testPadClearances();
    }

    if( !m_drcEngine->IsErrorLimitExceeded( DRCE_CLEARANCE ) )
    {
        if( !reportPhase( _( "Checking copper graphic clearances..." ) ) )
            return false;   // DRC cancelled

        testGraphicClearances();
    }
    else if( !m_drcEngine->IsErrorLimitExceeded( DRCE_HOLE_CLEARANCE ) )
    {
        if( !reportPhase( _( "Checking copper graphic hole clearances..." ) ) )
            return false;   // DRC cancelled

        testGraphicClearances();
    }

    if( !m_drcEngine->IsErrorLimitExceeded( DRCE_CLEARANCE ) )
    {
        if( !reportPhase( _( "Checking copper zone clearances..." ) ) )
            return false;   // DRC cancelled

        testZonesToZones();

        if( !reportPhase( _( "Checking teardrop clearances..." ) ) )
            return false; // DRC cancelled

        testTeardropClearances();
    }

    return !m_drcEngine->IsCancelled();
}


void DRC_PROVIDER_COPPER_CLEARANCE::collectZonesNear( BOARD_ITEM* aItem, PCB_LAYER_ID aLayer,
                                                      std::vector<ZONE*>& aZones )
{
    aZones.clear();

    // Tested before the bounding box, which costs an effective-shape build for arcs
    if( !m_zoneIndex.HasLayer( aLayer ) )
        return;

    BOX2I query = aItem->GetBoundingBox();
    query.Inflate( m_board->m_DRCMaxClearance );

    m_zoneIndex.Query( aLayer, query, aZones );
}


bool DRC_PROVIDER_COPPER_CLEARANCE::testItemOnLayerAgainstItem( BOARD_ITEM* aItem, SHAPE* aItemShape,
                                                                PCB_LAYER_ID aLayer, BOARD_ITEM* aOther,
                                                                SHAPE* aPreparedOther )
{
    bool           testClearance = !m_drcEngine->IsErrorLimitExceeded( DRCE_CLEARANCE );
    bool           testShorting = !m_drcEngine->IsErrorLimitExceeded( DRCE_SHORTING_ITEMS );
    bool           testHoles = !m_drcEngine->IsErrorLimitExceeded( DRCE_HOLE_CLEARANCE );
    DRC_CONSTRAINT constraint;
    int            clearance = -1;
    int            actual;
    VECTOR2I       pos;
    bool           has_error = false;
    NETINFO_ITEM*  itemNet = nullptr;
    NETINFO_ITEM*  otherNet = nullptr;

    if( aItem->IsConnected() )
        itemNet = static_cast<BOARD_CONNECTED_ITEM*>( aItem )->GetNet();

    if( aOther->IsConnected() )
        otherNet = static_cast<BOARD_CONNECTED_ITEM*>( aOther )->GetNet();

    if( itemNet == otherNet )
        testClearance = testShorting = false;

    std::shared_ptr<SHAPE> otherShape_shared_ptr;

    if( aOther->Type() == PCB_PAD_T )
    {
        PAD* pad = static_cast<PAD*>( aOther );

        if( !pad->FlashLayer( aLayer ) )
        {
            if( pad->GetAttribute() == PAD_ATTRIB::NPTH )
                testClearance = testShorting = false;

            otherShape_shared_ptr = pad->GetEffectiveHoleShape( aLayer, HOLE_CLEARANCE_CONSTRAINT );
        }
    }
    else if( aOther->Type() == PCB_VIA_T )
    {
        PCB_VIA* via = static_cast<PCB_VIA*>( aOther );

        if( !via->FlashLayer( aLayer ) )
            otherShape_shared_ptr = via->GetEffectiveHoleShape( aLayer, HOLE_CLEARANCE_CONSTRAINT );
    }

    // The explicit hole shape, where one was selected above, still outranks the prepared parent
    SHAPE* otherShape = otherShape_shared_ptr ? otherShape_shared_ptr.get() : aPreparedOther;

    // Collide (and generate violations) based on a well-defined order so that exclusion checking
    // against previously-generated violations will work.
    if( aItem->m_Uuid > aOther->m_Uuid )
    {
        std::swap( aItem, aOther );
        std::swap( aItemShape, otherShape );
        std::swap( itemNet, otherNet );
    }

    if( testClearance || testShorting )
    {
        constraint = m_drcEngine->EvalRules( CLEARANCE_CONSTRAINT, aItem, aOther, aLayer );
        clearance = constraint.GetValue().Min();
    }

    if( constraint.GetSeverity() != RPT_SEVERITY_IGNORE && clearance > 0 )
    {
        // Special processing for track:track intersections
        if( aItem->Type() == PCB_TRACE_T && aOther->Type() == PCB_TRACE_T )
        {
            PCB_TRACK* track = static_cast<PCB_TRACK*>( aItem );
            PCB_TRACK* otherTrack = static_cast<PCB_TRACK*>( aOther );

            SEG          trackSeg( track->GetStart(), track->GetEnd() );
            SEG          otherSeg( otherTrack->GetStart(), otherTrack->GetEnd() );
            OPT_VECTOR2I crossing = trackSeg.Intersect( otherSeg );

            if( trackSeg.A == trackSeg.B || otherSeg.A == otherSeg.B )
            {
                // Zero-length tracks can intersect, but they can't cross
            }
            else if( crossing.has_value() )
            {
                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_TRACKS_CROSSING );
                drcItem->SetItems( aItem, aOther );
                drcItem->SetViolatingRule( constraint.GetParentRule() );
                reportTwoPointGeometry( drcItem, crossing.value(), crossing.value(), crossing.value(), aLayer );
                return false;
            }
        }

        if( aItemShape->Collide( otherShape, sub_e( clearance ), &actual, &pos ) )
        {
            if( ( itemNet && m_drcEngine->IsNetTieExclusion( itemNet->GetNetCode(), aLayer, pos, aOther ) )
                || ( otherNet && m_drcEngine->IsNetTieExclusion( otherNet->GetNetCode(), aLayer, pos, aItem ) ) )
            {
                // Collision occurred as a copper item entered a pad marked as a net-tie.  We allow
                // these regardless of which side DRC happened to test first.
            }
            else if( actual == 0 && otherNet && testShorting )
            {
                int itemNetCode = itemNet ? itemNet->GetNetCode() : 0;
                int otherNetCode = otherNet ? otherNet->GetNetCode() : 0;

                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_SHORTING_ITEMS );
                drcItem->SetErrorDetail( wxString::Format( _( "(nets %s and %s)" ),
                                                           itemNetCode ? itemNet->GetNetname() : _( "<no net>" ),
                                                           otherNetCode ? otherNet->GetNetname() : _( "<no net>" ) ) );
                drcItem->SetItems( aItem, aOther );
                reportTwoPointGeometry( drcItem, pos, pos, pos, aLayer );
                has_error = true;

                if( !m_drcEngine->GetReportAllTrackErrors() )
                    return false;
            }
            else if( testClearance )
            {
                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_CLEARANCE );
                drcItem->SetErrorDetail( formatMsg( _( "(%s clearance %s; actual %s)" ),
                                                    constraint.GetName(),
                                                    clearance,
                                                    actual ) );
                drcItem->SetItems( aItem, aOther );
                drcItem->SetViolatingRule( constraint.GetParentRule() );
                reportTwoShapeGeometry( drcItem, pos, aItemShape, otherShape, aLayer, actual );
                has_error = true;

                if( !m_drcEngine->GetReportAllTrackErrors() )
                    return false;
            }
        }
    }

    if( testHoles && ( aItem->HasHole() || aOther->HasHole() ) )
    {
        std::array<BOARD_ITEM*, 2>   a{ aItem, aOther };
        std::array<BOARD_ITEM*, 2>   b{ aOther, aItem };
        std::array<NETINFO_ITEM*, 2> b_net{ otherNet, itemNet };
        std::array<SHAPE*, 2>        a_shape{ aItemShape, otherShape };

        for( size_t ii = 0; ii < 2; ++ii )
        {
            std::shared_ptr<SHAPE_SEGMENT> holeShape;

            if( b[ii]->Type() == PCB_VIA_T )
            {
                if( b[ii]->GetLayerSet().Contains( aLayer ) )
                    holeShape = b[ii]->GetEffectiveHoleShape( aLayer, HOLE_CLEARANCE_CONSTRAINT );
                else
                    continue;
            }
            else
            {
                if( b[ii]->HasHole() )
                    holeShape = b[ii]->GetEffectiveHoleShape( aLayer, HOLE_CLEARANCE_CONSTRAINT );
                else
                    continue;
            }

            const int netcode = b_net[ii] ? b_net[ii]->GetNetCode() : 0;

            // Footprint-internal net-tie pads can be left unassigned, so net code 0 must be
            // tested too. For example, a net tie that connects across two layers by a PTH
            // pad that isn't connected to the external nets directly.
            if( m_drcEngine->IsNetTieExclusion( netcode, aLayer, holeShape->Centre(), a[ii] ) )
                continue;

            constraint = m_drcEngine->EvalRules( HOLE_CLEARANCE_CONSTRAINT, b[ii], a[ii], aLayer );
            clearance = constraint.GetValue().Min();

            // Test for hole to item clearance even if clearance is 0, because the item cannot be
            // inside (or intersect) the hole.
            if( constraint.GetSeverity() != RPT_SEVERITY_IGNORE )
            {
                if( a_shape[ii]->Collide( holeShape.get(), sub_e( clearance ), &actual, &pos ) )
                {
                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_HOLE_CLEARANCE );
                    drcItem->SetErrorDetail( formatMsg( clearance ? _( "(%s clearance %s; actual %s)" )
                                                                  : _( "(%s clearance %s; actual < 0)" ),
                                                        constraint.GetName(),
                                                        clearance,
                                                        actual ) );
                    drcItem->SetItems( a[ii], b[ii] );
                    drcItem->SetViolatingRule( constraint.GetParentRule() );
                    reportTwoShapeGeometry( drcItem, pos, a_shape[ii], holeShape.get(), aLayer, actual );
                }
            }
        }
    }

    return !has_error;
}


void DRC_PROVIDER_COPPER_CLEARANCE::testItemAgainstZone( BOARD_ITEM* aItem, ZONE* aZone, PCB_LAYER_ID aLayer )
{
    if( !aZone->GetLayerSet().test( aLayer ) )
        return;

    if( aZone->GetNetCode() && aItem->IsConnected() )
    {
        if( aZone->GetNetCode() == static_cast<BOARD_CONNECTED_ITEM*>( aItem )->GetNetCode() )
            return;
    }

    BOX2I itemBBox = aItem->GetBoundingBox();
    BOX2I worstCaseBBox = itemBBox;

    worstCaseBBox.Inflate( m_board->m_DRCMaxClearance );

    if( !worstCaseBBox.Intersects( aZone->GetBoundingBox() ) )
        return;

    FOOTPRINT* parentFP = aItem->GetParentFootprint();

    // Ignore graphic items which implement a net-tie to the zone's net on the layer being tested.
    if( parentFP && parentFP->IsNetTie() && dynamic_cast<PCB_SHAPE*>( aItem ) )
    {
        std::set<PAD*> allowedNetTiePads;

        for( PAD* pad : parentFP->Pads() )
        {
            if( pad->GetNetCode() == aZone->GetNetCode() && aZone->GetNetCode() != 0 )
            {
                if( pad->IsOnLayer( aLayer ) )
                    allowedNetTiePads.insert( pad );

                for( PAD* other : parentFP->GetNetTiePads( pad ) )
                {
                    if( other->IsOnLayer( aLayer ) )
                        allowedNetTiePads.insert( other );
                }
            }
        }

        if( !allowedNetTiePads.empty() )
        {
            std::shared_ptr<SHAPE> itemShape = aItem->GetEffectiveShape();

            for( PAD* pad : allowedNetTiePads )
            {
                if( pad->GetBoundingBox( aLayer ).Intersects( itemBBox )
                        && pad->GetEffectiveShape( aLayer )->Collide( itemShape.get() ) )
                {
                    return;
                }
            }
        }
    }

    bool testClearance = !m_drcEngine->IsErrorLimitExceeded( DRCE_CLEARANCE );
    bool testHoles = !m_drcEngine->IsErrorLimitExceeded( DRCE_HOLE_CLEARANCE );

    if( !testClearance && !testHoles )
        return;

    DRC_RTREE* zoneTree = m_board->GetCopperZoneRTree( aZone );

    if( !zoneTree )
        return;

    DRC_CONSTRAINT constraint;
    int            clearance = -1;
    int            actual;
    VECTOR2I       pos;

    if( aItem->Type() == PCB_PAD_T )
    {
        PAD* pad = static_cast<PAD*>( aItem );
        bool flashedPad = pad->FlashLayer( aLayer );
        bool platedHole = pad->HasHole() && pad->GetAttribute() == PAD_ATTRIB::PTH;

        if( !flashedPad && !platedHole )
            testClearance = false;
    }

    if( testClearance )
    {
        constraint = m_drcEngine->EvalRules( CLEARANCE_CONSTRAINT, aItem, aZone, aLayer );
        clearance = constraint.GetValue().Min();
    }

    if( constraint.GetSeverity() != RPT_SEVERITY_IGNORE && clearance > 0 )
    {
        std::shared_ptr<SHAPE> itemShape = aItem->GetEffectiveShape( aLayer, FLASHING::DEFAULT );

        if( zoneTree->QueryColliding( itemBBox, itemShape.get(), aLayer, sub_e( clearance ), &actual, &pos ) )
        {
            std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_CLEARANCE );
            drcItem->SetErrorDetail( formatMsg( _( "(%s clearance %s; actual %s)" ),
                                                constraint.GetName(),
                                                clearance,
                                                actual ) );
            drcItem->SetItems( aItem, aZone );
            drcItem->SetViolatingRule( constraint.GetParentRule() );
            reportTwoItemGeometry( drcItem, pos, aItem, aZone, aLayer, actual );
        }
    }

    if( testHoles && aItem->HasHole() )
    {
        std::shared_ptr<SHAPE_SEGMENT> holeShape;

        if( aItem->Type() == PCB_VIA_T )
        {
            if( aItem->GetLayerSet().Contains( aLayer ) )
                holeShape = aItem->GetEffectiveHoleShape( aLayer, HOLE_CLEARANCE_CONSTRAINT );
        }
        else
        {
            holeShape = aItem->GetEffectiveHoleShape( aLayer, HOLE_CLEARANCE_CONSTRAINT );
        }

        if( holeShape )
        {
            constraint = m_drcEngine->EvalRules( HOLE_CLEARANCE_CONSTRAINT, aItem, aZone, aLayer );
            clearance = constraint.GetValue().Min();

            if( constraint.GetSeverity() != RPT_SEVERITY_IGNORE && clearance > 0 )
            {
                if( zoneTree->QueryColliding( itemBBox, holeShape.get(), aLayer, sub_e( clearance ), &actual, &pos ) )
                {
                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_HOLE_CLEARANCE );
                    drcItem->SetErrorDetail( formatMsg( _( "(%s clearance %s; actual %s)" ),
                                                        constraint.GetName(),
                                                        clearance,
                                                        actual ) );
                    drcItem->SetItems( aItem, aZone );
                    drcItem->SetViolatingRule( constraint.GetParentRule() );

                    std::shared_ptr<SHAPE> zoneShape = aZone->GetEffectiveShape( aLayer );
                    reportTwoShapeGeometry( drcItem, pos, holeShape.get(), zoneShape.get(), aLayer, actual );
                }
            }
        }
    }
}


/*
 * We have to special-case knockout text as it's most often knocked-out of a zone, so it's
 * presumed to collide with one.  However, if it collides with more than one, and they have
 * different nets, then we have a short.
 */
void DRC_PROVIDER_COPPER_CLEARANCE::testKnockoutTextAgainstZone( BOARD_ITEM* aText, NETINFO_ITEM** aInheritedNet,
                                                                 ZONE* aZone )
{
    bool testClearance = !m_drcEngine->IsErrorLimitExceeded( DRCE_CLEARANCE );
    bool testShorts = !m_drcEngine->IsErrorLimitExceeded( DRCE_SHORTING_ITEMS );

    if( !testClearance && !testShorts )
        return;

    PCB_LAYER_ID layer = aText->GetLayer();

    if( !aZone->GetLayerSet().test( layer ) )
        return;

    BOX2I itemBBox = aText->GetBoundingBox();
    BOX2I worstCaseBBox = itemBBox;

    worstCaseBBox.Inflate( m_board->m_DRCMaxClearance );

    if( !worstCaseBBox.Intersects( aZone->GetBoundingBox() ) )
        return;

    DRC_RTREE* zoneTree = m_board->GetCopperZoneRTree( aZone );

    if( !zoneTree )
        return;

    std::shared_ptr<SHAPE> itemShape = aText->GetEffectiveShape( layer, FLASHING::DEFAULT );

    if( *aInheritedNet == nullptr )
    {
        if( zoneTree->QueryColliding( itemBBox, itemShape.get(), layer ) )
            *aInheritedNet = aZone->GetNet();
    }

    if( *aInheritedNet == aZone->GetNet() )
        return;

    DRC_CONSTRAINT constraint = m_drcEngine->EvalRules( CLEARANCE_CONSTRAINT, aText, aZone, layer );
    int            clearance = constraint.GetValue().Min();
    int            actual;
    VECTOR2I       pos;

    if( constraint.GetSeverity() != RPT_SEVERITY_IGNORE && clearance >= 0 )
    {
        if( zoneTree->QueryColliding( itemBBox, itemShape.get(), layer, sub_e( clearance ), &actual, &pos ) )
        {
            std::shared_ptr<DRC_ITEM> drcItem;

            if( testShorts && actual == 0 && *aInheritedNet )
            {
                int             inheritedNetCode = ( *aInheritedNet )->GetNetCode();
                const wxString& inheritedNetname = ( *aInheritedNet )->GetNetname();
                int             zoneNetCode = aZone->GetNetCode();

                drcItem = DRC_ITEM::Create( DRCE_SHORTING_ITEMS );
                drcItem->SetErrorDetail( wxString::Format( _( "(nets %s and %s)" ),
                                                           inheritedNetCode ? inheritedNetname : _( "<no net>" ),
                                                           zoneNetCode ? aZone->GetNetname() : _( "<no net>" ) ) );
            }
            else
            {
                drcItem = DRC_ITEM::Create( DRCE_CLEARANCE );
                drcItem->SetErrorDetail( formatMsg( _( "(%s clearance %s; actual %s)" ),
                                                   constraint.GetName(),
                                                   clearance,
                                                   actual ) );
            }

            drcItem->SetItems( aText, aZone );
            drcItem->SetViolatingRule( constraint.GetParentRule() );
            reportTwoItemGeometry( drcItem, pos, aText, aZone, layer, actual );
        }
    }
}


void DRC_PROVIDER_COPPER_CLEARANCE::testTrackClearances()
{
    std::atomic<size_t> done( 0 );
    size_t              count = m_board->Tracks().size();

    REPORT_AUX( wxString::Format( wxT( "Testing %zu tracks & vias..." ), count ) );

    LSET boardCopperLayers = LSET::AllCuMask( m_board->GetCopperLayerCount() );

    // A free pad takes the net of its lowest-UUID track, not of whichever worker reaches it first
    std::map<BOARD_ITEM*, std::pair<KIID, int>> freePadNets;

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            if( !pad->IsFreePad() )
                continue;

            // Match the copper tree, where a hole pierces every layer
            LSET padLayers = pad->HasHole() ? boardCopperLayers : LSET( pad->GetLayerSet() & boardCopperLayers );

            for( PCB_LAYER_ID layer : padLayers )
            {
                std::shared_ptr<SHAPE> padShape = pad->GetEffectiveShape( layer );

                m_board->m_CopperItemRTreeCache->QueryCollidingPreparedCopper( pad, padShape, layer,
                        [&]( BOARD_ITEM* other ) -> bool
                        {
                            KICAD_T type = other->Type();

                            // Same-net tracks never reach the pad in the track loop, so they cannot claim it
                            return ( type == PCB_TRACE_T || type == PCB_ARC_T || type == PCB_VIA_T )
                                   && static_cast<PCB_TRACK*>( other )->GetNetCode() != pad->GetNetCode();
                        },
                        [&]( BOARD_ITEM* other, const std::shared_ptr<SHAPE>& ) -> bool
                        {
                            PCB_TRACK* track = static_cast<PCB_TRACK*>( other );
                            auto [it, inserted] = freePadNets.try_emplace( pad, track->m_Uuid, track->GetNetCode() );

                            if( !inserted && track->m_Uuid < it->second.first )
                                it->second = { track->m_Uuid, track->GetNetCode() };

                            return true;
                        } );
            }
        }
    }

    auto testTrack =
            [&]( const int trackIdx )
            {
                PCB_TRACK*         track = m_board->Tracks()[trackIdx];
                std::vector<ZONE*> zones;

                for( PCB_LAYER_ID layer : LSET( track->GetLayerSet() & boardCopperLayers ) )
                {
                    std::shared_ptr<SHAPE> trackShape = track->GetEffectiveShape( layer );

                    m_board->m_CopperItemRTreeCache->QueryCollidingPreparedCopper( track, trackShape, layer,
                            // Filter:
                            [&]( BOARD_ITEM* other ) -> bool
                            {
                                if( other->IsConnected() )
                                {
                                    BOARD_CONNECTED_ITEM* other_bci = static_cast<BOARD_CONNECTED_ITEM*>( other );

                                    if( other_bci->GetNetCode() == track->GetNetCode() )
                                        return false;
                                }

                                // For a track:track test, initiate only from the item with the lower UUID.
                                // Furthermore, if it's a multi-layer via:via test, and the via layers are
                                // consistent, initiate only from the lowest shared layer.
                                //
                                // These rules de-duplicate tests without requiring shared mutable state between
                                // DRC worker threads.
                                //
                                // Note that we have to use the UUID (rather than a quicker raw pointer test) so
                                // that compares with previously-generated exclusions will work.

                                KICAD_T otherType = other->Type();

                                if( otherType == PCB_TRACE_T || otherType == PCB_ARC_T || otherType == PCB_VIA_T )
                                {
                                    if( track->m_Uuid > other->m_Uuid )
                                        return false;

                                    if( track->Type() == PCB_VIA_T && otherType == PCB_VIA_T )
                                    {
                                        PCB_VIA*  via = static_cast<PCB_VIA*>( track );
                                        PCB_VIA*  otherVia = static_cast<PCB_VIA*>( other );
                                        LSET      sharedLayers = via->GetLayerSet() & otherVia->GetLayerSet();
                                        PADSTACK& viastack = via->Padstack();
                                        PADSTACK& otherStack = otherVia->Padstack();

                                        if( viastack.Mode() == PADSTACK::MODE::NORMAL
                                            && otherStack.Mode() == PADSTACK::MODE::NORMAL
                                            && viastack.UnconnectedLayerMode() == UNCONNECTED_LAYER_MODE::KEEP_ALL
                                            && otherStack.UnconnectedLayerMode() == UNCONNECTED_LAYER_MODE::KEEP_ALL )
                                        {
                                            if( layer != *sharedLayers.begin() )
                                                return false;
                                        }
                                        else if( IsInnerCopperLayer( layer )
                                            && viastack.Mode() != PADSTACK::MODE::CUSTOM
                                            && otherStack.Mode() != PADSTACK::MODE::CUSTOM
                                            && viastack.UnconnectedLayerMode() != UNCONNECTED_LAYER_MODE::REMOVE_ALL
                                            && otherStack.UnconnectedLayerMode() != UNCONNECTED_LAYER_MODE::REMOVE_ALL )
                                        {
                                            LSET sharedInnerLayers = sharedLayers & LSET::InternalCuMask();

                                            if( layer != *sharedInnerLayers.begin() )
                                                return false;
                                        }
                                    }
                                }
                                else if( track->Type() == PCB_VIA_T && otherType == PCB_PAD_T )
                                {
                                    PCB_VIA*  via = static_cast<PCB_VIA*>( track );
                                    PAD*      pad = static_cast<PAD*>( other );
                                    LSET      sharedLayers = via->GetLayerSet() & pad->GetLayerSet();
                                    PADSTACK& viastack = via->Padstack();
                                    PADSTACK& padstack = pad->Padstack();

                                    if( viastack.Mode() == PADSTACK::MODE::NORMAL
                                        && padstack.Mode() == PADSTACK::MODE::NORMAL
                                        && viastack.UnconnectedLayerMode() == UNCONNECTED_LAYER_MODE::KEEP_ALL
                                        && padstack.UnconnectedLayerMode() == UNCONNECTED_LAYER_MODE::KEEP_ALL )
                                    {
                                        if( layer != *sharedLayers.begin() )
                                            return false;
                                    }
                                    else if( IsInnerCopperLayer( layer )
                                        && viastack.Mode() != PADSTACK::MODE::CUSTOM
                                        && padstack.Mode() != PADSTACK::MODE::CUSTOM
                                        && viastack.UnconnectedLayerMode() != UNCONNECTED_LAYER_MODE::REMOVE_ALL
                                        && padstack.UnconnectedLayerMode() != UNCONNECTED_LAYER_MODE::REMOVE_ALL )
                                    {
                                        LSET sharedInnerLayers = sharedLayers & LSET::InternalCuMask();

                                        if( layer != *sharedInnerLayers.begin() )
                                            return false;
                                    }
                                }

                                return true;
                            },
                            // Visitor:
                            [&]( BOARD_ITEM* other, const std::shared_ptr<SHAPE>& aPreparedOther ) -> bool
                            {
                                if( m_drcEngine->IsCancelled() )
                                    return false;

                                if( other->Type() == PCB_PAD_T && static_cast<PAD*>( other )->IsFreePad() )
                                {
                                    auto it = freePadNets.find( other );

                                    // The pad is already on this net, so it needs no clearance to it
                                    if( it != freePadNets.end() && it->second.second == track->GetNetCode() )
                                        return true;
                                }

                                if( !testItemOnLayerAgainstItem( track, trackShape.get(), layer, other,
                                                                 aPreparedOther.get() ) )
                                {
                                    if( !m_drcEngine->GetReportAllTrackErrors() )
                                        return false;
                                }

                                return !m_drcEngine->IsCancelled();
                            },
                            m_board->m_DRCMaxClearance, true );

                    collectZonesNear( track, layer, zones );

                    for( ZONE* zone : zones )
                    {
                        testItemAgainstZone( track, zone, layer );

                        if( m_drcEngine->IsCancelled() )
                            break;
                    }
                }

                done.fetch_add( 1 );
            };

    thread_pool& tp = GetKiCadThreadPool();

    auto track_futures = tp.submit_loop( 0, m_board->Tracks().size(), testTrack, m_board->Tracks().size() );

    while( done < count )
    {
        reportProgress( done, count );

        if( m_drcEngine->IsCancelled() )
        {
            // Wait for the submitted loop tasks to finish
            track_futures.wait();
            break;
        }

        track_futures.wait_for( std::chrono::milliseconds( 250 ) );
    }
}


bool DRC_PROVIDER_COPPER_CLEARANCE::testPadOnLayerAgainstItem( PAD* pad, const std::shared_ptr<SHAPE>& padShape,
                                                               PCB_LAYER_ID aLayer, BOARD_ITEM* other,
                                                               SHAPE* aPreparedOther )
{
    bool testClearance = !m_drcEngine->IsErrorLimitExceeded( DRCE_CLEARANCE );
    bool testShorting = !m_drcEngine->IsErrorLimitExceeded( DRCE_SHORTING_ITEMS );
    bool testHoles = !m_drcEngine->IsErrorLimitExceeded( DRCE_HOLE_CLEARANCE );

    // Disable some tests for net-tie objects in a footprint
    if( other->GetParent() == pad->GetParent() )
    {
        FOOTPRINT* fp = pad->GetParentFootprint();

        // Building the map costs a string insert per pad, so skip it for the common footprint without ties
        std::map<wxString, int> padToNetTieGroupMap;

        if( fp->IsNetTie() )
            padToNetTieGroupMap = fp->MapPadNumbersToNetTieGroups();

        auto groupOf =
                [&]( PAD* aPad )
                {
                    auto it = padToNetTieGroupMap.find( aPad->GetNumber() );
                    return it == padToNetTieGroupMap.end() ? -1 : it->second;
                };

        int padGroupIdx = groupOf( pad );

        if( other->Type() == PCB_PAD_T )
        {
            PAD* otherPad = static_cast<PAD*>( other );

            if( padGroupIdx >= 0 && padGroupIdx == groupOf( otherPad ) )
                testClearance = testShorting = false;

            if( pad->SameLogicalPadAs( otherPad ) )
                testHoles = false;
        }

        if( other->Type() == PCB_SHAPE_T && padGroupIdx >= 0 )
            testClearance = testShorting = false;
    }

    BOARD_CONNECTED_ITEM* otherCItem = other->IsConnected() ? static_cast<BOARD_CONNECTED_ITEM*>( other )
                                                            : nullptr;
    PAD*                  otherPad = nullptr;

    if( other->Type() == PCB_PAD_T )
        otherPad = static_cast<PAD*>( other );

    if( !IsCopperLayer( aLayer ) )
        testClearance = testShorting = false;

    // A NPTH has no cylinder, but it may still have pads on some layers
    if( pad->GetAttribute() == PAD_ATTRIB::NPTH && !pad->FlashLayer( aLayer ) )
        testClearance = testShorting = false;

    if( otherPad && otherPad->GetAttribute() == PAD_ATTRIB::NPTH && !otherPad->FlashLayer( aLayer ) )
        testClearance = testShorting = false;

    // Track clearances are tested in testTrackClearances()
    if( other->Type() == PCB_TRACE_T || other->Type() == PCB_ARC_T || other->Type() == PCB_VIA_T )
        testClearance = testShorting = false;

    // Graphic clearances are tested in testGraphicClearances()
    if( other->Type() == PCB_SHAPE_T || other->Type() == PCB_TEXTBOX_T )
        testClearance = testShorting = false;

    int padNet = pad->GetNetCode();
    int otherNet = otherCItem ? otherCItem->GetNetCode() : 0;

    // Other objects of the same (defined) net get a waiver on clearance and hole tests
    if( otherNet && otherNet == padNet )
    {
        testClearance = testShorting = false;
        testHoles = false;
    }

    bool padHole = pad->GetDrillSize().x > 0;
    bool otherPadHole = otherPad && otherPad->GetDrillSize().x > 0;

    if( !padHole && !otherPadHole )
        testHoles = false;

    // Pad:via holes are tested in testTrackClearances()

    if( !testClearance && !testShorting && !testHoles )
        return true;

    SHAPE*                 otherShape = aPreparedOther;
    DRC_CONSTRAINT         constraint;
    int                    clearance = 0;
    int                    actual = 0;
    VECTOR2I               pos;
    bool                   has_error = false;

    if( otherPad && pad->SameLogicalPadAs( otherPad ) )
    {
        // If pads are equivalent (ie: from the same footprint with the same pad number)...
        // ... and have "real" nets...
        // then they must be the same net
        if( testShorting )
        {
            if( pad->GetNetCode() == 0 || pad->GetNetCode() == otherPad->GetNetCode() )
                return true;

            if( pad->GetShortNetname().StartsWith( wxS( "unconnected-(" ) )
                    && otherPad->GetShortNetname().StartsWith( wxS( "unconnected-(" ) ) )
            {
                return true;
            }

            std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_SHORTING_ITEMS );
            drcItem->SetErrorDetail( wxString::Format( _( "(nets %s and %s)" ),
                                                       padNet ? pad->GetNetname() : _( "<no net>" ),
                                                       otherNet ? otherPad->GetNetname() : _( "<no net>" ) ) );

            drcItem->SetItems( pad, otherPad );
            reportViolation( drcItem, otherPad->GetPosition(), aLayer );
            has_error = true;
        }

        return !has_error;
    }

    if( testClearance || testShorting )
    {
        constraint = m_drcEngine->EvalRules( CLEARANCE_CONSTRAINT, pad, other, aLayer );
        clearance = constraint.GetValue().Min();

        if( constraint.GetSeverity() != RPT_SEVERITY_IGNORE && clearance > 0 )
        {
            if( padShape->Collide( otherShape, sub_e( clearance ), &actual, &pos ) )
            {
                if( m_drcEngine->IsNetTieExclusion( pad->GetNetCode(), aLayer, pos, other ) )
                {
                    // Pads connected to pads of a net-tie footprint are allowed to collide
                    // with the net-tie footprint's graphics.
                }
                else if( actual == 0 && padNet && otherNet && testShorting )
                {
                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_SHORTING_ITEMS );
                    drcItem->SetErrorDetail( wxString::Format( _( "(nets %s and %s)" ),
                                                               padNet ? pad->GetNetname() : _( "<no net>" ),
                                                               otherNet ? otherPad->GetNetname() : _( "<no net>" ) ) );
                    drcItem->SetItems( pad, other );
                    reportTwoPointGeometry( drcItem, pos, pos, pos, aLayer );
                    has_error = true;
                    testHoles = false;  // No need for multiple violations
                }
                else if( testClearance )
                {
                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_CLEARANCE );
                    drcItem->SetErrorDetail( formatMsg( _( "(%s clearance %s; actual %s)" ),
                                                        constraint.GetName(),
                                                        clearance,
                                                        actual ) );
                    drcItem->SetItems( pad, other );
                    drcItem->SetViolatingRule( constraint.GetParentRule() );
                    reportTwoItemGeometry( drcItem, pos, pad, other, aLayer, actual );
                    has_error = true;
                    testHoles = false;  // No need for multiple violations
                }
            }
        }
    }

    auto doTestHole =
            [&]( BOARD_ITEM* item, const SHAPE* shape, BOARD_ITEM* otherItem,
                 const std::shared_ptr<SHAPE_SEGMENT>& aOtherShape, int aClearance )
            {
                if( shape->Collide( aOtherShape.get(), sub_e( aClearance ), &actual, &pos ) )
                {
                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_HOLE_CLEARANCE );
                    drcItem->SetErrorDetail( formatMsg( _( "(%s clearance %s; actual %s)" ),
                                             constraint.GetName(),
                                             aClearance, actual ) );
                    drcItem->SetItems( item, otherItem );
                    drcItem->SetViolatingRule( constraint.GetParentRule() );
                    reportTwoShapeGeometry( drcItem, pos, shape, aOtherShape.get(), aLayer, actual );
                    has_error = true;
                    testHoles = false; // No need for multiple violations
                }
            };

    if( testHoles )
    {
        constraint = m_drcEngine->EvalRules( HOLE_CLEARANCE_CONSTRAINT, pad, other, aLayer );

        if( constraint.GetSeverity() == RPT_SEVERITY_IGNORE )
            testHoles = false;
    }

    if( testHoles && otherPad && otherPad->HasHole() && pad->FlashLayer( aLayer ) )
    {
        clearance = constraint.GetValue().Min();

        if( clearance > 0 )
        {
            doTestHole( pad, padShape.get(), otherPad,
                        otherPad->GetEffectiveHoleShape( aLayer, HOLE_CLEARANCE_CONSTRAINT ), clearance );
        }
    }

    if( testHoles && pad->HasHole() && otherPad && otherPad->FlashLayer( aLayer ) )
    {
        clearance = constraint.GetValue().Min();

        if( clearance > 0 )
        {
            doTestHole( otherPad, otherShape, pad, pad->GetEffectiveHoleShape( aLayer, HOLE_CLEARANCE_CONSTRAINT ),
                        clearance );
        }
    }

    return !has_error;
}


void DRC_PROVIDER_COPPER_CLEARANCE::testPadClearances( )
{
    thread_pool&        tp = GetKiCadThreadPool();
    std::atomic<size_t> done( 1 );
    std::vector<PAD*>   pads;

    for( FOOTPRINT* footprint : m_board->Footprints() )
        pads.insert( pads.end(), footprint->Pads().begin(), footprint->Pads().end() );

    LSET boardCopperLayers = LSET::AllCuMask( m_board->GetCopperLayerCount() );

    // One task per pad, not per footprint, so a large BGA does not leave a single worker running
    const auto pad_check =
            [&]( size_t ii )
            {
                PAD*               pad = pads[ ii ];
                std::vector<ZONE*> zones;

                for( PCB_LAYER_ID layer : LSET( pad->GetLayerSet() & boardCopperLayers ) )
                {
                    if( m_drcEngine->IsCancelled() )
                        return;

                    std::shared_ptr<SHAPE> padShape = pad->GetEffectiveShape( layer );

                    m_board->m_CopperItemRTreeCache->QueryCollidingPreparedCopper(
                            pad, padShape, layer,
                            // Filter:
                            [&]( BOARD_ITEM* other ) -> bool
                            {
                                // For a pad:pad test, initiate only from the item with the lower UUID, and
                                // for consistent pads, only on the lowest shared layer.
                                //
                                // These rules de-duplicate tests without requiring shared mutable state between
                                // DRC worker threads.
                                //
                                // Note that we have to use the UUID (rather than a quicker raw pointer test) so
                                // that compares with previously-generated exclusions will work.
                                if( other->Type() == PCB_PAD_T )
                                {
                                    if( pad->m_Uuid > other->m_Uuid )
                                        return false;

                                    PAD*      otherPad = static_cast<PAD*>( other );
                                    LSET      sharedLayers = pad->GetLayerSet() & otherPad->GetLayerSet();
                                    PADSTACK& padstack = pad->Padstack();
                                    PADSTACK& otherStack = otherPad->Padstack();

                                    if( padstack.Mode() == PADSTACK::MODE::NORMAL
                                            && otherStack.Mode() == PADSTACK::MODE::NORMAL
                                            && padstack.UnconnectedLayerMode() == UNCONNECTED_LAYER_MODE::KEEP_ALL
                                            && otherStack.UnconnectedLayerMode() == UNCONNECTED_LAYER_MODE::KEEP_ALL )
                                    {
                                        if( layer != *sharedLayers.begin() )
                                            return false;
                                    }
                                    else if( IsInnerCopperLayer( layer )
                                            && padstack.Mode() != PADSTACK::MODE::CUSTOM
                                            && otherStack.Mode() != PADSTACK::MODE::CUSTOM
                                            && padstack.UnconnectedLayerMode() != UNCONNECTED_LAYER_MODE::REMOVE_ALL
                                            && otherStack.UnconnectedLayerMode() != UNCONNECTED_LAYER_MODE::REMOVE_ALL )
                                    {
                                        LSET sharedInnerLayers = sharedLayers & LSET::InternalCuMask();

                                        if( layer != *sharedInnerLayers.begin() )
                                            return false;
                                    }
                                }

                                return true;
                            },
                            // Visitor
                            [&]( BOARD_ITEM* other, const std::shared_ptr<SHAPE>& aPreparedOther ) -> bool
                            {
                                testPadOnLayerAgainstItem( pad, padShape, layer, other, aPreparedOther.get() );
                                return !m_drcEngine->IsCancelled();
                            },
                            m_board->m_DRCMaxClearance, true );

                    collectZonesNear( pad, layer, zones );

                    for( ZONE* zone : zones )
                    {
                        testItemAgainstZone( pad, zone, layer );

                        if( m_drcEngine->IsCancelled() )
                            return;
                    }
                }

                done.fetch_add( 1 );
            };

    auto returns = tp.submit_loop( 0, pads.size(), pad_check, pads.size() );

    // Wait for all threads to finish
    for( const std::future<void>& ret : returns )
    {
        while( ret.wait_for( std::chrono::milliseconds( 250 ) ) != std::future_status::ready )
            reportProgress( done, pads.size() );
    }
}


void DRC_PROVIDER_COPPER_CLEARANCE::testGraphicClearances()
{
    thread_pool&        tp = GetKiCadThreadPool();
    size_t              count = m_board->Drawings().size();
    std::atomic<size_t> done( 1 );

    for( FOOTPRINT* footprint : m_board->Footprints() )
        count += footprint->GraphicalItems().size() + footprint->GetFields().size();

    REPORT_AUX( wxString::Format( wxT( "Testing %zu graphics..." ), count ) );

    auto isKnockoutText =
            []( BOARD_ITEM* item )
            {
                return ( item->Type() == PCB_TEXT_T || item->Type() == PCB_FIELD_T ) && item->IsKnockout();
            };

    auto testGraphicAgainstZone =
            [this, isKnockoutText]( BOARD_ITEM* item )
            {
                if( item->Type() == PCB_REFERENCE_IMAGE_T || isInvisibleText( item ) )
                    return;

                if( !IsCopperLayer( item->GetLayer() ) )
                    return;

                // Knockout text is most often knocked-out of a zone, so it's presumed to
                // collide with one.  However, if it collides with more than one, and they
                // have different nets, then we have a short.
                NETINFO_ITEM* inheritedNet = nullptr;

                PCB_LAYER_ID       layer = item->GetLayer();
                std::vector<ZONE*> zones;

                collectZonesNear( item, layer, zones );

                for( ZONE* zone : zones )
                {
                    if( isKnockoutText( item ) )
                        testKnockoutTextAgainstZone( item, &inheritedNet, zone );
                    else
                        testItemAgainstZone( item, zone, layer );

                    if( m_drcEngine->IsCancelled() )
                        return;
                }
            };

    auto testCopperGraphic =
            [this]( BOARD_ITEM* graphic )
            {
                PCB_LAYER_ID layer = graphic->GetLayer();
                std::shared_ptr<SHAPE> queryShape = graphic->GetEffectiveShape( layer );
                std::shared_ptr<SHAPE> semanticShape;

                m_board->m_CopperItemRTreeCache->QueryCollidingPreparedCopper( graphic, queryShape, layer,
                        // Filter:
                        [&]( BOARD_ITEM* other ) -> bool
                        {
                             // Graphics are often compound shapes so ignore collisions between shapes
                             // in a single footprint.
                             if( graphic->Type() == PCB_SHAPE_T
                                        && other->Type() == PCB_SHAPE_T
                                        && graphic->GetParentFootprint()
                                        && graphic->GetParentFootprint() == other->GetParentFootprint() )
                             {
                                 return false;
                             }

                            // Track clearances are tested in testTrackClearances()
                            if( other->Type() == PCB_TRACE_T
                                    || other->Type() == PCB_ARC_T
                                    || other->Type() == PCB_VIA_T )
                            {
                                return false;
                            }

                            int graphicNet = graphic->IsConnected()
                                    ? static_cast<BOARD_CONNECTED_ITEM*>( graphic )->GetNetCode()
                                    : 0;
                            int otherNet = other->IsConnected()
                                    ? static_cast<BOARD_CONNECTED_ITEM*>( other )->GetNetCode()
                                    : 0;

                            if( graphicNet && graphicNet == otherNet )
                                return false;

                            // Dedup on UUID, not heap address, so that exclusion checking
                            // against previously-generated violations will work
                            if( ( other->Type() == PCB_SHAPE_T
                                        || other->Type() == PCB_TEXTBOX_T
                                        || other->Type() == PCB_BARCODE_T )
                                    && graphic->m_Uuid > other->m_Uuid )
                            {
                                return false;
                            }

                            return true;
                        },
                        // Visitor:
                        [&]( BOARD_ITEM* other, const std::shared_ptr<SHAPE>& aPreparedOther ) -> bool
                        {
                            if( !semanticShape )
                                semanticShape = graphic->GetEffectiveShape();

                            testItemOnLayerAgainstItem( graphic, semanticShape.get(), layer, other,
                                                        aPreparedOther.get() );

                            return !m_drcEngine->IsCancelled();
                        },
                        // A graphic's bbox inflates by width/2 where its shape inflates by
                        // (width + 1)/2, and arc bounds differ again, so the credit is unsafe here
                        m_board->m_DRCMaxClearance, false );
            };

    BS::multi_future<void> graphic_futures;

    for( BOARD_ITEM* item : m_board->Drawings() )
    {
        graphic_futures.push_back( tp.submit_task(
                [this, item, &done, testGraphicAgainstZone, testCopperGraphic]()
                {
                    if( !m_drcEngine->IsCancelled() )
                    {
                        testGraphicAgainstZone( item );

                        if( ( item->Type() == PCB_SHAPE_T || item->Type() == PCB_BARCODE_T )
                                && item->IsOnCopperLayer() )
                        {
                            testCopperGraphic( item );
                        }

                        done.fetch_add( 1 );
                    }
                } ) );
    }

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        graphic_futures.push_back( tp.submit_task(
                [this, footprint, &done, testGraphicAgainstZone, testCopperGraphic]()
                {
                    for( BOARD_ITEM* item : footprint->GraphicalItems() )
                    {
                        if( !m_drcEngine->IsCancelled() )
                        {
                            testGraphicAgainstZone( item );

                            if( ( item->Type() == PCB_SHAPE_T || item->Type() == PCB_BARCODE_T )
                                    && item->IsOnCopperLayer() )
                            {
                                testCopperGraphic( item );
                            }

                            done.fetch_add( 1 );
                        }
                    }

                    // Fields (reference, value, etc.) live in their own list but render as real
                    // copper when placed on a copper layer, so they must be tested too.
                    for( PCB_FIELD* field : footprint->GetFields() )
                    {
                        if( !m_drcEngine->IsCancelled() )
                        {
                            testGraphicAgainstZone( field );
                            done.fetch_add( 1 );
                        }
                    }
                } ) );
    }

    // Wait on our own futures, not the pool; the tasks hold done by reference until they return.
    // reportProgress() pumps the dialog and latches a Cancel click, so run it even when ready.
    for( std::future<void>& future : graphic_futures )
    {
        do
        {
            reportProgress( done, count );
        } while( future.wait_for( std::chrono::milliseconds( 250 ) ) != std::future_status::ready );
    }
}


void DRC_PROVIDER_COPPER_CLEARANCE::testTeardropClearances()
{
    LSET               boardCopperLayers = LSET::AllCuMask( m_board->GetCopperLayerCount() );
    std::vector<ZONE*> zones;

    for( ZONE* teardrop : m_board->m_DRCCopperZones )
    {
        if( !teardrop->IsTeardropArea() )
            continue;

        for( PCB_LAYER_ID layer : LSET( teardrop->GetLayerSet() & boardCopperLayers ) )
        {
            if( m_drcEngine->IsCancelled() )
                return;

            collectZonesNear( teardrop, layer, zones );

            for( ZONE* zone : zones )
            {
                if( zone == teardrop )
                    continue;

                // For teardrop-vs-teardrop pairs, use pointer ordering so each
                // pair is tested only once.
                if( zone->IsTeardropArea() && zone < teardrop )
                    continue;

                testItemAgainstZone( teardrop, zone, layer );

                if( m_drcEngine->IsCancelled() )
                    return;
            }
        }
    }
}


/// Finds an aInner outline lying in aOuter's copper.  With no boundaries within clearance, one vertex
/// inside means the whole outline is inside
static std::optional<VECTOR2I> findNestedOutlineVertex( const SHAPE_POLY_SET& aInner, const SHAPE_POLY_SET& aOuter,
                                                         const DRC_ENGINE& aEngine )
{
    for( int ii = 0; ii < aInner.OutlineCount(); ++ii )
    {
        if( aEngine.IsCancelled() )
            return std::nullopt;

        const SHAPE_LINE_CHAIN& inner = aInner.COutline( ii );

        // Stored fills can hold degenerate outlines with no copper
        if( inner.PointCount() < 3 )
            continue;

        for( int jj = 0; jj < aOuter.OutlineCount(); ++jj )
        {
            if( aOuter.COutline( jj ).GetCachedBBox()->Contains( *inner.GetCachedBBox() )
                    && aOuter.Contains( inner.CPoint( 0 ), jj ) )
            {
                return inner.CPoint( 0 );
            }
        }
    }

    return std::nullopt;
}


void DRC_PROVIDER_COPPER_CLEARANCE::testZonesToZones()
{
    using SEG_RTREE = KIRTREE::PACKED_RTREE<size_t, int, 2>;

    std::vector<std::map<PCB_LAYER_ID, std::vector<SEG>>> poly_segments( m_board->m_DRCCopperZones.size() );
    std::vector<std::map<PCB_LAYER_ID, SEG_RTREE>>        seg_rtrees( m_board->m_DRCCopperZones.size() );

    thread_pool&           tp = GetKiCadThreadPool();
    std::atomic<size_t>    done( 0 );
    size_t                 count = 0;
    BS::multi_future<void> zone_futures;

    auto reportZoneZoneViolation =
            [this]( ZONE* zoneA, ZONE* zoneB, const VECTOR2I& pt, const VECTOR2I& otherPt, int actual,
                    const DRC_CONSTRAINT& constraint, PCB_LAYER_ID layer ) -> void
            {
                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_CLEARANCE );
                drcItem->SetErrorDetail( formatMsg( _( "(%s clearance %s; actual %s)" ),
                                                    constraint.GetName(),
                                                    constraint.GetValue().Min(),
                                                    std::max( actual, 0 ) ) );
                drcItem->SetItems( zoneA, zoneB );
                drcItem->SetViolatingRule( constraint.GetParentRule() );
                reportTwoPointGeometry( drcItem, pt, pt, actual > 0 ? otherPt : pt, layer );
            };

    auto checkZones =
            [this, reportZoneZoneViolation, &poly_segments, &seg_rtrees, &done]
            ( size_t zoneA_idx, size_t zoneB_idx, PCB_LAYER_ID layer ) -> void
            {
                if( m_drcEngine->IsCancelled() )
                {
                    done.fetch_add( 1 );
                    return;
                }

                ZONE*          zoneA = m_board->m_DRCCopperZones[zoneA_idx];
                ZONE*          zoneB = m_board->m_DRCCopperZones[zoneB_idx];
                int            actual = 0;
                VECTOR2I       pt;
                VECTOR2I       otherPt;
                DRC_CONSTRAINT constraint = m_drcEngine->EvalRules( CLEARANCE_CONSTRAINT, zoneA, zoneB, layer );
                int            clearance = constraint.GetValue().Min();

                if( constraint.GetSeverity() != RPT_SEVERITY_IGNORE && clearance > 0 )
                {
                    const auto refIt = poly_segments[zoneA_idx].find( layer );
                    const auto targetIt = poly_segments[zoneB_idx].find( layer );
                    const auto testIt = seg_rtrees[zoneB_idx].find( layer );

                    if( refIt == poly_segments[zoneA_idx].end()
                            || targetIt == poly_segments[zoneB_idx].end()
                            || testIt == seg_rtrees[zoneB_idx].end() )
                    {
                        done.fetch_add( 1 );
                        return;
                    }

                    const std::vector<SEG>& refSegments = refIt->second;
                    const std::vector<SEG>& testSegments = targetIt->second;

                    if( !testIt->second.empty() )
                    {
                        const SEG_RTREE& testTree = testIt->second;

                        for( const SEG& refSegment : refSegments )
                        {
                            // A single zone pair can be a long scan on a dense board.
                            if( m_drcEngine->IsCancelled() )
                            {
                                done.fetch_add( 1 );
                                return;
                            }

                            int minX = std::min( refSegment.A.x, refSegment.B.x ) - clearance;
                            int minY = std::min( refSegment.A.y, refSegment.B.y ) - clearance;
                            int maxX = std::max( refSegment.A.x, refSegment.B.x ) + clearance;
                            int maxY = std::max( refSegment.A.y, refSegment.B.y ) + clearance;
                            int qmin[2] = { minX, minY };
                            int qmax[2] = { maxX, maxY };
                            bool found = false;

                            auto visitor =
                                    [&]( size_t segIdx ) -> bool
                                    {
                                        const SEG& testSegment = testSegments[segIdx];
                                        int64_t  dist_sq = 0;

                                        refSegment.NearestPoints( testSegment, pt, otherPt, dist_sq );
                                        actual = std::floor( std::sqrt( dist_sq ) + 0.5 );

                                        if( actual < clearance )
                                        {
                                            found = true;
                                            return false;
                                        }

                                        return true;
                                    };

                            testTree.Search( qmin, qmax, visitor );

                            if( found )
                            {
                                done.fetch_add( 1 );
                                reportZoneZoneViolation( zoneA, zoneB, pt, otherPt, actual, constraint, layer );
                                return;
                            }
                        }
                    }

                    // Boundaries clear of each other can still nest one fill inside the other
                    const SHAPE_POLY_SET&   fillA = *zoneA->GetFill( layer );
                    const SHAPE_POLY_SET&   fillB = *zoneB->GetFill( layer );
                    std::optional<VECTOR2I> nested = findNestedOutlineVertex( fillA, fillB, *m_drcEngine );

                    if( !nested )
                        nested = findNestedOutlineVertex( fillB, fillA, *m_drcEngine );

                    if( nested )
                    {
                        done.fetch_add( 1 );
                        reportZoneZoneViolation( zoneA, zoneB, *nested, *nested, 0, constraint, layer );
                        return;
                    }
                }

                done.fetch_add( 1 );
            };

    // Pre-sort zones into layers
    std::map<PCB_LAYER_ID, std::vector<size_t>> zone_idx_by_layer;

    for ( size_t ii = 0; ii < m_board->m_DRCCopperZones.size(); ii++ )
    {
        ZONE* zone = m_board->m_DRCCopperZones[ii];

        // Teardrop areas are tested as tracks, not zones
        if( zone->IsTeardropArea() )
            continue;

        for( PCB_LAYER_ID layer : zone->GetLayerSet() )
        {
            if( !IsCopperLayer( layer ) )
                continue;

            zone_idx_by_layer[layer].push_back( ii );
        }
    }

    struct ZONE_PAIR
    {
        size_t       first;
        size_t       second;
        PCB_LAYER_ID layer;
    };

    std::vector<ZONE_PAIR> candidates;
    std::set<std::pair<size_t, PCB_LAYER_ID>> participating;

    for( PCB_LAYER_ID layer : LAYER_RANGE( F_Cu, B_Cu, m_board->GetCopperLayerCount() ) )
    {
        if( !m_board->IsLayerEnabled( layer ) )
            continue;

        auto fillBox =
                [&]( size_t aIndex ) -> std::optional<BOX2I>
                {
                    if( SHAPE_POLY_SET* poly = m_board->m_DRCCopperZones[aIndex]->GetFill( layer ) )
                        return poly->BBoxFromCaches();

                    return std::nullopt;
                };

        for( const auto& [ia, ia2] : CollectOverlappingPairs( zone_idx_by_layer[layer], fillBox ) )
        {
            ZONE* zoneA = m_board->m_DRCCopperZones[ia];
            ZONE* zoneB = m_board->m_DRCCopperZones[ia2];

            bool sameNet = zoneA->GetNetCode() == zoneB->GetNetCode() && zoneA->GetNetCode() >= 0;

            if( sameNet )
                continue;

            // rule areas may overlap at will
            if( zoneA->GetIsRuleArea() || zoneB->GetIsRuleArea() )
                continue;

            SHAPE_POLY_SET* polyA = zoneA->GetFill( layer );
            SHAPE_POLY_SET* polyB = zoneB->GetFill( layer );

            // Redundant with the enumeration above; retained as the parity boundary because a
            // future widening of this gate has to widen the enumeration by the same amount
            if( !polyA || !polyB || !polyA->BBoxFromCaches().Intersects( polyB->BBoxFromCaches() ) )
                continue;

            candidates.push_back( { ia, ia2, layer } );
            participating.emplace( ia, layer );
            participating.emplace( ia2, layer );
        }
    }

    for( const auto& [zoneIndex, layer] : participating )
    {
        SHAPE_POLY_SET* poly = m_board->m_DRCCopperZones[zoneIndex]->GetFill( layer );

        if( !poly )
            continue;

        std::vector<SEG>& segments = poly_segments[zoneIndex][layer];
        segments.reserve( poly->FullPointCount() );

        for( const SHAPE_POLY_SET::POLYGON& polygon : poly->CPolygons() )
        {
            for( const SHAPE_LINE_CHAIN& contour : polygon )
            {
                // An empty stored contour would otherwise yield a bogus segment at the origin
                if( contour.PointCount() < 2 )
                    continue;

                for( int si = 0; si < contour.SegmentCount(); ++si )
                {
                    SEG seg = contour.CSegment( si );

                    if( seg.A.x > seg.B.x )
                        seg.Reverse();

                    segments.push_back( seg );
                }
            }
        }

        SEG_RTREE::Builder builder;
        builder.Reserve( segments.size() );

        for( size_t si = 0; si < segments.size(); ++si )
        {
            const SEG& seg = segments[si];
            int min[2] = { std::min( seg.A.x, seg.B.x ), std::min( seg.A.y, seg.B.y ) };
            int max[2] = { std::max( seg.A.x, seg.B.x ), std::max( seg.A.y, seg.B.y ) };
            builder.Add( min, max, si );
        }

        seg_rtrees[zoneIndex].emplace( layer, builder.Build() );
    }

    count = candidates.size();

    for( const ZONE_PAIR& pair : candidates )
    {
        zone_futures.push_back( tp.submit_task(
                [checkZones, pair]()
                {
                    checkZones( pair.first, pair.second, pair.layer );
                } ) );
    }

    // Wait on our own futures, not the pool; checkZones holds done and poly_segments by reference.
    // reportProgress() pumps the dialog and latches a Cancel click, so run it even when ready.
    for( std::future<void>& future : zone_futures )
    {
        do
        {
            reportProgress( done, count );
        } while( future.wait_for( std::chrono::milliseconds( 250 ) ) != std::future_status::ready );
    }
}

namespace detail
{
    static DRC_REGISTER_PROVIDER<DRC_PROVIDER_COPPER_CLEARANCE> dummy;
}
