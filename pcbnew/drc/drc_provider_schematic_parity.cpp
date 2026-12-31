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

#include <board.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_track.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <drc/drc_rule.h>
#include <drc/drc_provider.h>

#include <kiway.h>
#include <netlist_reader/pcb_netlist.h>

/*
    Schematic parity test.

    Errors generated:
    - DRCE_MISSING_FOOTPRINT
    - DRCE_DUPLICATE_FOOTPRINT
    - DRCE_EXTRA_FOOTPRINT
    - DRCE_SCHEMATIC_PARITY
    - DRCE_FOOTPRINT_FILTERS

    TODO:
    - cross-check PCB netlist against SCH netlist
    - cross-check PCB fields against SCH fields
*/

class DRC_PROVIDER_SCHEMATIC_PARITY : public DRC_PROVIDER
{
public:
    DRC_PROVIDER_SCHEMATIC_PARITY()
    {
        m_isRuleDriven = false;
    }

    ~DRC_PROVIDER_SCHEMATIC_PARITY() override = default;

    bool Run() override;

    const wxString GetName() const override { return wxT( "schematic_parity" ); };

private:
    void testNetlist( NETLIST& aNetlist );
};


// The netlist carries field text with its text variables resolved, so the footprint side is
// resolved here before anything is compared.
void DRC_PROVIDER_SCHEMATIC_PARITY::testNetlist( NETLIST& aNetlist )
{
    BOARD*          board = m_drcEngine->GetBoard();
    const wxString& variant = board->GetCurrentVariant();

    auto compare = []( const FOOTPRINT* x, const FOOTPRINT* y )
                   {
                       return x->GetReference().CmpNoCase( y->GetReference() ) < 0;
                   };

    auto footprints = std::set<FOOTPRINT*, decltype( compare )>( compare );

    // Search for duplicate footprints on the board
    for( FOOTPRINT* footprint : board->Footprints() )
    {
        if( m_drcEngine->IsErrorLimitExceeded( DRCE_DUPLICATE_FOOTPRINT ) )
            break;

        auto ins = footprints.insert( footprint );

        if( !ins.second && !( footprint->GetAttributes() & FP_BOARD_ONLY ) )
        {
            std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_DUPLICATE_FOOTPRINT );
            drcItem->SetItems( footprint, *ins.first );

            reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
        }
    }

    std::set<wxString> knownNets;

    // Search for component footprints in the netlist but not on the board.
    for( unsigned ii = 0; ii < aNetlist.GetCount(); ii++ )
    {
        COMPONENT*   component = aNetlist.GetComponent( ii );
        FOOTPRINT*   footprint = nullptr;
        const LIB_ID componentFpid = component->GetFPID( variant );

        for( unsigned jj = 0; jj < component->GetNetCount(); ++jj )
            knownNets.insert( component->GetNet( jj ).GetNetName() );

        // A footprint-swapping variant leaves one board footprint per FPID under the same reference
        for( FOOTPRINT* candidate : board->Footprints() )
        {
            if( candidate->GetReference() != component->GetReference() )
                continue;

            if( !footprint )
                footprint = candidate;

            if( candidate->GetFPID() == componentFpid )
            {
                footprint = candidate;
                break;
            }
        }

        const wxString componentValue = component->GetValue( variant );

        if( footprint == nullptr )
        {
            if( !m_drcEngine->IsErrorLimitExceeded( DRCE_MISSING_FOOTPRINT ) )
            {
                wxString msg;
                msg.Printf( _( "Missing footprint %s (%s)" ), component->GetReference(), componentValue );

                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_MISSING_FOOTPRINT );

                drcItem->SetErrorMessage( msg );
                reportViolation( drcItem, VECTOR2I(), UNDEFINED_LAYER );
            }
        }
        else
        {
            const wxString footprintValue = footprint->GetField( FIELD_T::VALUE )->GetShownText( variant, RESOLVED );

            if( componentValue != footprintValue && !m_drcEngine->IsErrorLimitExceeded( DRCE_SCHEMATIC_PARITY ) )
            {
                wxString msg;
                msg.Printf( _( "Value (%s) doesn't match symbol value (%s)" ), footprintValue, componentValue );

                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_SCHEMATIC_PARITY );
                drcItem->SetErrorMessage( msg );
                drcItem->SetItems( footprint );
                reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
            }

            if( componentFpid.GetUniStringLibId() != footprint->GetFPID().GetUniStringLibId()
                && !m_drcEngine->IsErrorLimitExceeded( DRCE_SCHEMATIC_PARITY ) )
            {
                wxString msg;
                msg.Printf( _( "%s doesn't match footprint given by symbol (%s)" ),
                            footprint->GetFPID().GetUniStringLibId(),
                            componentFpid.GetUniStringLibId() );

                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_SCHEMATIC_PARITY );
                drcItem->SetErrorMessage( msg );
                drcItem->SetItems( footprint );
                reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
            }

            if( !m_drcEngine->IsErrorLimitExceeded( DRCE_FOOTPRINT_FILTERS ) )
            {
                wxString libIdLower = footprint->GetFPID().GetUniStringLibId().Lower();
                wxString fpNameLower = footprint->GetFPID().GetUniStringLibItemName().Lower();
                size_t   filtercount = component->GetFootprintFilters().GetCount();
                bool     found = ( 0 == filtercount ); // if no entries, do not filter

                for( size_t jj = 0; jj < filtercount && !found; jj++ )
                {
                    wxString filterLower = component->GetFootprintFilters()[jj].Lower();

                    if( filterLower.Find( ':' ) == wxNOT_FOUND )
                        found = fpNameLower.Matches( filterLower );
                    else
                        found = libIdLower.Matches( filterLower );
                }

                if( !found )
                {
                    wxString msg;
                    msg.Printf( _( "%s doesn't match symbol's footprint filters (%s)" ),
                                footprint->GetFPID().GetUniStringLibId(),
                                wxJoin( component->GetFootprintFilters(), ' ' ) );

                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_FOOTPRINT_FILTERS );
                    drcItem->SetErrorMessage( msg );
                    drcItem->SetItems( footprint );
                    reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
                }
            }

            const std::map<wxString, wxString> componentProperties = component->GetProperties( variant );

            if( ( componentProperties.count( "dnp" ) > 0 ) != footprint->GetDNPForVariant( variant )
                && !m_drcEngine->IsErrorLimitExceeded( DRCE_SCHEMATIC_PARITY ) )
            {
                wxString msg;
                msg.Printf( _( "'%s' settings differ" ), _( "Do not populate" ) );

                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_SCHEMATIC_PARITY );
                drcItem->SetErrorMessage( drcItem->GetErrorMessage( true ) + wxS( ": " ) + msg );
                drcItem->SetItems( footprint );
                reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
            }

            if( ( componentProperties.count( "exclude_from_bom" ) > 0 )
                        != footprint->GetExcludedFromBOMForVariant( variant )
                && !m_drcEngine->IsErrorLimitExceeded( DRCE_SCHEMATIC_PARITY ) )
            {
                wxString msg;
                msg.Printf( _( "'%s' settings differ" ), _( "Exclude from bill of materials" ) );

                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_SCHEMATIC_PARITY );
                drcItem->SetErrorMessage( drcItem->GetErrorMessage( true ) + wxS( ": " ) + msg );
                drcItem->SetItems( footprint );
                reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
            }

            if( ( componentProperties.count( "exclude_from_sim" ) > 0 )
                        != footprint->GetExcludedFromSimForVariant( variant )
                && !m_drcEngine->IsErrorLimitExceeded( DRCE_SCHEMATIC_PARITY ) )
            {
                wxString msg;
                msg.Printf( _( "'%s' settings differ" ), _( "Exclude from simulation" ) );

                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_SCHEMATIC_PARITY );
                drcItem->SetErrorMessage( drcItem->GetErrorMessage( true ) + wxS( ": " ) + msg );
                drcItem->SetItems( footprint );
                reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
            }

            if( ( componentProperties.count( "exclude_from_pos_files" ) > 0 )
                        != footprint->GetExcludedFromPosFilesForVariant( variant )
                && !m_drcEngine->IsErrorLimitExceeded( DRCE_SCHEMATIC_PARITY ) )
            {
                wxString msg;
                msg.Printf( _( "'%s' settings differ" ), _( "Exclude from position files" ) );

                std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_SCHEMATIC_PARITY );
                drcItem->SetErrorMessage( drcItem->GetErrorMessage( true ) + wxS( ": " ) + msg );
                drcItem->SetItems( footprint );
                reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
            }

            // Compare custom fields between schematic component and PCB footprint
            if( !m_drcEngine->IsErrorLimitExceeded( DRCE_SCHEMATIC_FIELDS_PARITY ) )
            {
                std::unordered_map<wxString, wxString> fpFieldsAsMap;

                for( PCB_FIELD* field : footprint->GetFields() )
                {
                    wxCHECK2( field, continue );

                    if( field->IsReference() || field->IsValue() || field->IsComponentClass() )
                        continue;

                    fpFieldsAsMap[field->GetName()] = field->GetShownText( variant, RESOLVED );
                }

                if( const FOOTPRINT_VARIANT* fpVariant = footprint->GetVariant( variant ) )
                {
                    for( const auto& [name, value] : fpVariant->GetFields() )
                        fpFieldsAsMap[name] = value;
                }

                // Remove the extra component fields we don't want to evaluate here
                nlohmann::ordered_map<wxString, wxString> compFields = component->GetFields( variant );
                compFields.erase( GetDefaultFieldName( FIELD_T::REFERENCE, UNTRANSLATED ) );
                compFields.erase( GetDefaultFieldName( FIELD_T::VALUE, UNTRANSLATED ) );
                compFields.erase( GetDefaultFieldName( FIELD_T::FOOTPRINT, UNTRANSLATED ) );
                compFields.erase( wxT( "Component Class" ) );

                const wxString datasheetName = GetDefaultFieldName( FIELD_T::DATASHEET, UNTRANSLATED );

                // Boards from 9.0.3+ store a "~" datasheet that the 10.0 schematic loader reads as empty
                auto isBlank =
                        []( const wxString& aText )
                        {
                            return aText.IsEmpty() || aText == wxS( "~" );
                        };

                bool fieldsMatch = true;
                wxString mismatchDetail;

                for( const auto& [name, value] : compFields )
                {
                    auto it = fpFieldsAsMap.find( name );

                    if( it == fpFieldsAsMap.end() )
                    {
                        fieldsMatch = false;
                        mismatchDetail = wxString::Format( _( "Missing symbol field '%s' in footprint" ), name );
                        break;
                    }

                    if( name == datasheetName && isBlank( it->second ) && isBlank( value ) )
                        continue;

                    if( it->second != value )
                    {
                        fieldsMatch = false;
                        mismatchDetail = wxString::Format( _( "Field '%s' differs (PCB: '%s', Schematic: '%s')" ),
                                                           name,
                                                           it->second,
                                                           value );
                        break;
                    }
                }

                if( !fieldsMatch && !mismatchDetail.IsEmpty() )
                {
                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_SCHEMATIC_FIELDS_PARITY );

                    drcItem->SetErrorMessage( mismatchDetail );
                    drcItem->SetItems( footprint );
                    reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
                }
            }

            for( PAD* pad : footprint->Pads() )
            {
                if( m_drcEngine->IsErrorLimitExceeded( DRCE_NET_CONFLICT ) )
                    break;

                if( !pad->CanHaveNumber() )
                    continue;

                const COMPONENT_NET& sch_net = component->GetNet( pad->GetNumber() );
                const wxString&      pcb_netname = pad->GetNetname();

                if( !pcb_netname.IsEmpty() && sch_net.GetPinName().IsEmpty() )
                {
                    wxString msg;
                    msg.Printf( _( "No corresponding pin found in schematic" ) );

                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_NET_CONFLICT );
                    drcItem->SetErrorMessage( msg );
                    drcItem->SetItems( pad );
                    reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
                }
                else if( pcb_netname.IsEmpty() && !sch_net.GetNetName().IsEmpty() )
                {
                    wxString msg;
                    msg.Printf( _( "Pad missing net given by schematic (%s)" ),
                                sch_net.GetNetName() );

                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_NET_CONFLICT );
                    drcItem->SetErrorMessage( msg );
                    drcItem->SetItems( pad );
                    reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
                }
                else if( pcb_netname != sch_net.GetNetName()
                         && !( pcb_netname.starts_with( wxT( "unconnected-" ) )
                                 && pcb_netname.starts_with( sch_net.GetNetName() ) )
                         && !( pad->IsNoConnectPad()
                                 && pcb_netname.starts_with( sch_net.GetNetName() + wxT( "_" ) ) ))
                {
                    wxString msg;
                    msg.Printf( _( "Pad net (%s) doesn't match net given by schematic (%s)" ),
                                pcb_netname,
                                sch_net.GetNetName() );

                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_NET_CONFLICT );
                    drcItem->SetErrorMessage( msg );
                    drcItem->SetItems( pad );
                    reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
                }
            }

            for( unsigned jj = 0; jj < component->GetNetCount(); ++jj )
            {
                if( m_drcEngine->IsErrorLimitExceeded( DRCE_NET_CONFLICT ) )
                    break;

                const COMPONENT_NET& sch_net = component->GetNet( jj );

                if( !footprint->FindPadByNumber( sch_net.GetPinName() ) )
                {
                    wxString msg;

                    if( sch_net.GetNetName().StartsWith( wxT( "unconnected-" ) ) )
                    {
                        msg = sch_net.GetPinName();
                    }
                    else
                    {
                        msg = wxString::Format( wxT( "%s (%s)" ),
                                                sch_net.GetPinName(),
                                                sch_net.GetNetName() );
                    }

                    msg.Printf( _( "No pad found for pin %s in schematic" ), msg );

                    std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_NET_CONFLICT );
                    drcItem->SetErrorMessage( msg );
                    drcItem->SetItems( footprint );
                    reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
                }
            }
        }
    }

    // Updating the PCB renames the net of a matched pad and moves its vias along, so that net counts as known
    for( FOOTPRINT* footprint : board->Footprints() )
    {
        const COMPONENT* component = aNetlist.GetComponentByPath( footprint->GetPath() );

        if( !component || footprint->IsBoardOnly() )
            continue;

        for( PAD* pad : footprint->Pads() )
        {
            if( !component->GetNet( pad->GetNumber() ).GetNetName().IsEmpty() )
                knownNets.insert( pad->GetNetname() );
        }
    }

    // Search for vias whose net is not in the netlist.
    for( PCB_TRACK* track : board->Tracks() )
    {
        if( m_drcEngine->IsErrorLimitExceeded( DRCE_NET_CONFLICT ) )
            break;

        if( track->Type() != PCB_VIA_T || ( track->GetNetCode() > 0 && knownNets.contains( track->GetNetname() ) ) )
            continue;

        std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_NET_CONFLICT );
        drcItem->SetErrorMessage( wxString::Format( _( "Via connected to unknown net %s" ),
                                                    track->GetNetnameMsg() ) );
        drcItem->SetItems( track );
        reportViolation( drcItem, track->GetPosition(), UNDEFINED_LAYER );
    }

    // Search for component footprints found on board but not in netlist.
    for( FOOTPRINT* footprint : board->Footprints() )
    {
        if( m_drcEngine->IsErrorLimitExceeded( DRCE_EXTRA_FOOTPRINT ) )
            break;

        if( footprint->GetAttributes() & FP_BOARD_ONLY )
            continue;

        if( !aNetlist.GetComponentByReference( footprint->GetReference() ) )
        {
            std::shared_ptr<DRC_ITEM> drcItem = DRC_ITEM::Create( DRCE_EXTRA_FOOTPRINT );

            drcItem->SetItems( footprint );
            reportViolation( drcItem, footprint->GetPosition(), UNDEFINED_LAYER );
        }
    }
}


bool DRC_PROVIDER_SCHEMATIC_PARITY::Run()
{
    if( m_drcEngine->GetTestFootprints() )
    {
        if( !reportPhase( _( "Checking PCB to schematic parity..." ) ) )
            return false;

        auto netlist = m_drcEngine->GetSchematicNetlist();

        if( !netlist )
        {
            REPORT_AUX( wxT( "No netlist provided, skipping schematic parity tests." ) );
            return true;
        }

        testNetlist( *netlist );
    }

    return !m_drcEngine->IsCancelled();
}


namespace detail
{
static DRC_REGISTER_PROVIDER<DRC_PROVIDER_SCHEMATIC_PARITY> dummy;
}
