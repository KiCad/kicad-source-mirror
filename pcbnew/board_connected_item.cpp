/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2015 Jean-Pierre Charras, jp.charras at wanadoo.fr
 * Copyright (C) 2012 SoftPLC Corporation, Dick Hollenbeck <dick@softplc.com>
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

#include <board.h>
#include <board_connected_item.h>
#include <board_design_settings.h>
#include <project/net_settings.h>
#include <drc/drc_engine.h>
#include <connectivity/connectivity_data.h>
#include <lset.h>
#include <properties/property_validators.h>
#include <properties/property.h>
#include <properties/property_mgr.h>
#include <string_utils.h>
#include <i18n_utility.h>
#include <netinfo.h>
#include <api/board/board_types.pb.h>

using namespace std::placeholders;

static thread_local bool s_allowNetCreation = true;


BOARD_CONNECTED_ITEM::NET_CREATION_BLOCKER::NET_CREATION_BLOCKER() :
        m_previous( s_allowNetCreation )
{
    s_allowNetCreation = false;
}


BOARD_CONNECTED_ITEM::NET_CREATION_BLOCKER::~NET_CREATION_BLOCKER()
{
    s_allowNetCreation = m_previous;
}


BOARD_CONNECTED_ITEM::BOARD_CONNECTED_ITEM( BOARD_ITEM* aParent, KICAD_T idtype ) :
    BOARD_ITEM( aParent, idtype ),
    m_netinfo( NETINFO_LIST::OrphanedItem() )
{
    m_localRatsnestVisible = true;
}


void BOARD_CONNECTED_ITEM::SetLayer( PCB_LAYER_ID aLayer )
{
    BOARD_ITEM::SetLayer( aLayer );

    if( !( GetFlags() & ROUTER_TRANSIENT ) )
    {
        if( BOARD* board = GetBoard() )
            board->InvalidateClearanceCache( m_Uuid );
    }
}


void BOARD_CONNECTED_ITEM::UnpackNet( const kiapi::board::types::Net& aProto )
{
    if( BOARD* board = GetBoard() )
    {
        wxString name = wxString::FromUTF8( aProto.name() );

        if( NETINFO_ITEM* net = board->FindNet( name ) )
        {
            SetNet( net );
        }
        else if( s_allowNetCreation )
        {
            NETINFO_ITEM* newnet = new NETINFO_ITEM( board, name, 0 );
            board->Add( newnet );
            SetNet( newnet );
        }
    }
}


void BOARD_CONNECTED_ITEM::PackNet( kiapi::board::types::Net* aProto ) const
{
    aProto->set_name( GetNetname().ToUTF8() );
}


bool BOARD_CONNECTED_ITEM::SetNetCode( int aNetCode, bool aNoAssert )
{
    if( !IsOnCopperLayer() )
        aNetCode = 0;

    // if aNetCode < 0 (typically NETINFO_LIST::FORCE_ORPHANED) or no parent board,
    // set the m_netinfo to the dummy NETINFO_LIST::ORPHANED

    BOARD* board = GetBoard();

    if( ( aNetCode >= 0 ) && board )
        m_netinfo = board->FindNet( aNetCode );
    else
        m_netinfo = NETINFO_LIST::OrphanedItem();

    const bool found = m_netinfo != nullptr;

    wxASSERT_MSG( found || aNoAssert, wxString::Format( wxS( "Net code %d is not on the board" ), aNetCode ) );

    // GetNet() callers do not expect null, so a missing net falls back to unconnected
    if( !found && board )
        m_netinfo = board->FindNet( NETINFO_LIST::UNCONNECTED );

    if( !m_netinfo )
        m_netinfo = NETINFO_LIST::OrphanedItem();

    if( board && !( GetFlags() & ROUTER_TRANSIENT ) )
        board->InvalidateClearanceCache( m_Uuid );

    return found;
}


int BOARD_CONNECTED_ITEM::GetOwnClearance( PCB_LAYER_ID aLayer, wxString* aSource ) const
{
    if( GetBoard() && GetBoard()->GetDesignSettings().m_DRCEngine )
    {
        const BOARD_DESIGN_SETTINGS& bds = GetBoard()->GetDesignSettings();
        return bds.m_DRCEngine->GetCachedOwnClearance( this, aLayer, aSource );
    }

    return 0;
}


int BOARD_CONNECTED_ITEM::GetNetCode() const
{
    return m_netinfo ? m_netinfo->GetNetCode() : -1;
}


// Note: do NOT return a std::shared_ptr from this.  It is used heavily in DRC, and the
// std::shared_ptr stuff shows up large in performance profiling.
NETCLASS* BOARD_CONNECTED_ITEM::GetEffectiveNetClass() const
{
    // Static fallback netclass for items without a valid board (e.g., during DRC evaluation
    // of dummy items, or items not yet added to a board).
    static std::shared_ptr<NETCLASS> fallbackNetclass = std::make_shared<NETCLASS>( NETCLASS::Default );

    if( m_netinfo && m_netinfo->GetNetClass() )
        return m_netinfo->GetNetClass();

    if( const BOARD* board = GetBoard() )
    {
        if( board->GetDesignSettings().m_NetSettings )
            return board->GetDesignSettings().m_NetSettings->GetDefaultNetclass().get();
    }

    return fallbackNetclass.get();
}


wxString BOARD_CONNECTED_ITEM::GetNetClassName() const
{
    return GetEffectiveNetClass()->GetName();
}


wxString BOARD_CONNECTED_ITEM::GetNetname() const
{
    return m_netinfo ? m_netinfo->GetNetname() : wxString();
}


wxString BOARD_CONNECTED_ITEM::GetNetnameMsg() const
{
    if( !GetBoard() )
        return wxT( "[** NO BOARD DEFINED **]" );

    wxString netname = GetNetname();

    if( !netname.length() )
        return wxT( "[<no net>]" );
    else if( GetNetCode() < 0 )
        return wxT( "[" ) + UnescapeString( netname ) + wxT( "](" ) + _( "Not Found" ) + wxT( ")" );
    else
        return wxT( "[" ) + UnescapeString( netname ) + wxT( "]" );
}


const wxString& BOARD_CONNECTED_ITEM::GetShortNetname() const
{
    static wxString emptyString;

    return m_netinfo ? m_netinfo->GetShortNetname() : emptyString;
}


const wxString& BOARD_CONNECTED_ITEM::GetDisplayNetname() const
{
    static wxString emptyString;

    if( !m_netinfo )
        return emptyString;

    if( const BOARD* board = GetBoard() )
    {
        if( board->GetNetInfo().m_DisplayNetnamesDirty )
            board->GetNetInfo().RebuildDisplayNetnames();
    }

    return m_netinfo->GetDisplayNetname();
}


static struct BOARD_CONNECTED_ITEM_DESC
{
    BOARD_CONNECTED_ITEM_DESC()
    {
        ENUM_MAP<PCB_LAYER_ID>& layerEnum = ENUM_MAP<PCB_LAYER_ID>::Instance();

        if( layerEnum.Choices().GetCount() == 0 )
        {
            layerEnum.Undefined( UNDEFINED_LAYER );

            for( PCB_LAYER_ID layer : LSET::AllLayersMask() )
                layerEnum.Map( layer, LSET::Name( layer ) );
        }

        PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
        REGISTER_TYPE( BOARD_CONNECTED_ITEM );
        propMgr.InheritsAfter( TYPE_HASH( BOARD_CONNECTED_ITEM ), TYPE_HASH( BOARD_ITEM ) );

        // Replace layer property as the properties panel will set a restriction for copper layers
        // only for BOARD_CONNECTED_ITEM that we don't want to apply to BOARD_ITEM
        propMgr.ReplaceProperty( TYPE_HASH( BOARD_ITEM ), _HKI( "Layer" ),
                    new PROPERTY_ENUM<BOARD_CONNECTED_ITEM, PCB_LAYER_ID>( _HKI( "Layer" ),
                                &BOARD_CONNECTED_ITEM::SetLayer, &BOARD_CONNECTED_ITEM::GetLayer ) )
                            .SetIsCopyable()
                            .SetChoices( layerEnum.Choices() );

        propMgr.AddProperty( new PROPERTY_ENUM<BOARD_CONNECTED_ITEM, int>( _HKI( "Net" ),
                    &BOARD_CONNECTED_ITEM::SetNetCode, &BOARD_CONNECTED_ITEM::GetNetCode, PT_NET ) )
                .SetIsHiddenFromRulesEditor()
                .SetIsHiddenFromLibraryEditors();

        /**
         * This property should just be an alias for the one below, it only exists so that we
         * maintain compatibility with both `NetClass` and `Net_Class` in custom rules.
         * It has the name we would show in the GUI if we wanted to show this in the GUI, but we
         * don't at the moment because there is no way to edit the netclass of a net from a selected
         * connected item, and showing it makes users think they can change it.
         */
        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, wxString>( _HKI( "Net Class" ),
                    NO_SETTER( BOARD_CONNECTED_ITEM, wxString ), &BOARD_CONNECTED_ITEM::GetNetClassName ) )
                .SetIsHiddenFromRulesEditor()
                .SetIsHiddenFromPropertiesManager()
                .SetIsHiddenFromLibraryEditors();

        // Compatibility alias for DRC engine
        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, wxString>( _HKI( "NetClass" ),
                    NO_SETTER( BOARD_CONNECTED_ITEM, wxString ), &BOARD_CONNECTED_ITEM::GetNetClassName ) )
                .SetIsHiddenFromPropertiesManager()
                .SetIsHiddenFromLibraryEditors();

        // Used only in DRC engine
        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, wxString>( _HKI( "NetName" ),
                    NO_SETTER( BOARD_CONNECTED_ITEM, wxString ), &BOARD_CONNECTED_ITEM::GetNetname ) )
                .SetIsHiddenFromPropertiesManager()
                .SetIsHiddenFromLibraryEditors();

        auto supportsTeardrops =
                []( INSPECTABLE* aItem ) -> bool
                {
                    if( BOARD_CONNECTED_ITEM* bci = dynamic_cast<BOARD_CONNECTED_ITEM*>( aItem ) )
                    {
                        if( !bci->GetBoard() || bci->GetBoard()->LegacyTeardrops() )
                            return false;

                        return bci->Type() == PCB_PAD_T || bci->Type() == PCB_VIA_T;
                    }

                    return false;
                };

        auto supportsTeardropPreferZoneSetting =
                []( INSPECTABLE* aItem ) -> bool
                {
                    if( BOARD_CONNECTED_ITEM* bci = dynamic_cast<BOARD_CONNECTED_ITEM*>( aItem ) )
                    {
                        if( !bci->GetBoard() || bci->GetBoard()->LegacyTeardrops() )
                            return false;

                        return bci->Type() == PCB_PAD_T;
                    }

                    return false;
                };

        const wxString groupTeardrops = _HKI( "Teardrops" );

        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, bool>( _HKI( "Enable Teardrops" ),
                    &BOARD_CONNECTED_ITEM::SetTeardropsEnabled, &BOARD_CONNECTED_ITEM::GetTeardropsEnabled ),
                    groupTeardrops )
                .SetAvailableFunc( supportsTeardrops );

        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, double>( _HKI( "Best Length Ratio" ),
                    &BOARD_CONNECTED_ITEM::SetTeardropBestLengthRatio,
                    &BOARD_CONNECTED_ITEM::GetTeardropBestLengthRatio ),
                    groupTeardrops )
                .SetAvailableFunc( supportsTeardrops )
                .SetValidator( PROPERTY_VALIDATORS::PositiveRatioValidator );

        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, int>( _HKI( "Max Length" ),
                    &BOARD_CONNECTED_ITEM::SetTeardropMaxLength, &BOARD_CONNECTED_ITEM::GetTeardropMaxLength,
                    PROPERTY_DISPLAY::PT_SIZE ),
                    groupTeardrops )
                .SetAvailableFunc( supportsTeardrops );

        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, double>( _HKI( "Best Width Ratio" ),
                     &BOARD_CONNECTED_ITEM::SetTeardropBestWidthRatio,
                     &BOARD_CONNECTED_ITEM::GetTeardropBestWidthRatio ),
                     groupTeardrops )
                .SetAvailableFunc( supportsTeardrops )
                .SetValidator( PROPERTY_VALIDATORS::PositiveRatioValidator );

        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, int>( _HKI( "Max Width" ),
                    &BOARD_CONNECTED_ITEM::SetTeardropMaxWidth, &BOARD_CONNECTED_ITEM::GetTeardropMaxWidth,
                    PROPERTY_DISPLAY::PT_SIZE ),
                    groupTeardrops )
                .SetAvailableFunc( supportsTeardrops );

        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, bool>( _HKI( "Curved Teardrops" ),
                    &BOARD_CONNECTED_ITEM::SetTeardropCurved, &BOARD_CONNECTED_ITEM::GetTeardropCurved ),
                    groupTeardrops )
                .SetAvailableFunc( supportsTeardrops );

        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, bool>( _HKI( "Prefer Zone Connections" ),
                    &BOARD_CONNECTED_ITEM::SetTeardropPreferZoneConnections,
                    &BOARD_CONNECTED_ITEM::GetTeardropPreferZoneConnections ),
                    groupTeardrops )
                .SetAvailableFunc( supportsTeardropPreferZoneSetting );

        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, bool>( _HKI( "Allow Teardrops To Span Two Tracks" ),
                    &BOARD_CONNECTED_ITEM::SetTeardropAllowSpanTwoTracks,
                    &BOARD_CONNECTED_ITEM::GetTeardropAllowSpanTwoTracks ),
                    groupTeardrops )
                .SetAvailableFunc( supportsTeardrops );

        propMgr.AddProperty( new PROPERTY<BOARD_CONNECTED_ITEM, double>( _HKI( "Max Width Ratio" ),
                    &BOARD_CONNECTED_ITEM::SetTeardropMaxTrackWidth, &BOARD_CONNECTED_ITEM::GetTeardropMaxTrackWidth ),
                    groupTeardrops )
                .SetAvailableFunc( supportsTeardrops );
    }
} _BOARD_CONNECTED_ITEM_DESC;
