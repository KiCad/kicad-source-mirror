/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2018 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * @author Jon Evans <jon@craftyjon.com>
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

#include <regex>
#include <wx/tokenzr.h>

#include <connection_graph.h>
#include <connectivity/conn_bus.h>
#include <sch_symbol.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <project/net_settings.h>
#include <advanced_config.h>
#include <string_utils.h>

#include <sch_connection.h>
#include <boost/algorithm/string/join.hpp>

/**
 *
 * Buses can be defined in multiple ways. A bus vector consists of a prefix and
 * a numeric range of suffixes:
 *
 *     BUS_NAME[M..N]
 *
 * For example, the bus A[3..0] will contain nets A3, A2, A1, and A0.
 * The BUS_NAME is required.  M and N must be integers but do not need to be in
 * any particular order -- A[0..3] produces the same result.
 *
 * Like net names, bus names cannot contain whitespace.
 *
 * A bus group is just a grouping of signals, separated by spaces, some
 * of which may be bus vectors.  Bus groups can have names, but do not need to.
 *
 *     MEMORY{A[15..0] D[7..0] RW CE OE}
 *
 * In named bus groups, the net names are expanded as \<BUS_NAME\>.\<NET_NAME\>
 * In the above example, the nets would be named like MEMORY.A15, MEMORY.D0, etc.
 *
 *     {USB_DP USB_DN}
 *
 * In the above example, the bus is unnamed and so the underlying net names are
 * just USB_DP and USB_DN.
 *
 */

SCH_CONNECTION::SCH_CONNECTION( SCH_ITEM* aParent, const SCH_SHEET_PATH& aPath ) :
        m_sheet( aPath ),
        m_local_sheet( aPath ),
        m_parent( aParent ),
        m_driver( nullptr ),
        m_graph( nullptr )
{
    Reset();
}


SCH_CONNECTION::SCH_CONNECTION( CONNECTION_GRAPH* aGraph ) :
        m_sheet( SCH_SHEET_PATH() ),
        m_local_sheet( SCH_SHEET_PATH() ),
        m_parent( nullptr ),
        m_driver( nullptr ),
        m_graph( aGraph )
{
    Reset();
}


SCH_CONNECTION::SCH_CONNECTION( SCH_CONNECTION& aOther ) :
        m_parent( nullptr ),
        m_driver( nullptr )
{
    Reset();
    Clone( aOther );
}


bool SCH_CONNECTION::operator==( const SCH_CONNECTION& aOther ) const
{
    // NOTE: Not comparing m_dirty or net/bus/subgraph codes
    if( ( aOther.m_driver == m_driver ) &&
        ( aOther.m_type == m_type ) &&
        ( aOther.m_name == m_name ) &&
        ( aOther.m_sheet == m_sheet ) )
    {
        return true;
    }

    return false;
}


void SCH_CONNECTION::SetDriver( SCH_ITEM* aItem )
{
    m_driver = aItem;

    recacheName();

    for( const std::shared_ptr<SCH_CONNECTION>& member : m_members )
        member->SetDriver( aItem );
}


void SCH_CONNECTION::SetSheet( const SCH_SHEET_PATH& aSheet )
{
    m_sheet       = aSheet;
    m_local_sheet = aSheet;

    recacheName();

    for( const std::shared_ptr<SCH_CONNECTION>& member : m_members )
        member->SetSheet( aSheet );
}


bool SCH_CONNECTION::operator!=( const SCH_CONNECTION& aOther ) const
{
    return !( aOther == *this );
}


// Group members arrive escaped ("Bus\ 1", "A{slash}B") while alias names are stored verbatim
static std::shared_ptr<BUS_ALIAS> getGroupMemberAlias( CONNECTION_GRAPH* aGraph, const wxString& aMember )
{
    if( std::shared_ptr<BUS_ALIAS> alias = aGraph->GetBusAlias( aMember ) )
        return alias;

    return aGraph->GetBusAlias( SCH_CONNECTIVITY::BusAliasKey( aMember ) );
}


void SCH_CONNECTION::ConfigureFromLabel( const wxString& aLabel )
{
    std::set<wxString> expandingAliases;
    configureFromLabel( aLabel, expandingAliases );
}


void SCH_CONNECTION::configureFromLabel( const wxString& aLabel, std::set<wxString>& aExpandingAliases )
{
    m_members.clear();

    m_name         = aLabel;
    m_local_name   = aLabel;
    m_local_prefix = m_prefix;

    wxString prefix;
    std::vector<wxString> members;

    wxString unescaped = UnescapeString( aLabel );

    if( NET_SETTINGS::ParseBusVector( unescaped, &prefix, &members ) )
    {
        m_type = CONNECTION_TYPE::BUS;
        m_vector_prefix = std::move( prefix );

        long i = 0;

        for( const wxString& vector_member : members )
        {
            std::shared_ptr<SCH_CONNECTION> member = std::make_shared<SCH_CONNECTION>( m_parent, m_sheet );
            wxString escapedMember = EscapeString( vector_member, CTX_NETNAME );

            member->m_type         = CONNECTION_TYPE::NET;
            member->m_prefix       = m_prefix;
            member->m_local_name   = escapedMember;
            member->m_local_prefix = m_prefix;
            member->m_vector_index = i++;
            member->SetName( escapedMember );
            member->SetGraph( m_graph );
            m_members.push_back( std::move( member ) );
        }
    }
    else if( NET_SETTINGS::ParseBusGroup( unescaped, &prefix, &members ) )
    {
        m_type       = CONNECTION_TYPE::BUS_GROUP;
        m_bus_prefix = prefix;

        // Named bus groups generate a net prefix, unnamed ones don't
        if( !prefix.IsEmpty() )
            prefix += wxT( "." );

        for( const wxString& group_member : members )
        {
            std::shared_ptr<BUS_ALIAS> alias = getGroupMemberAlias( m_graph, group_member );

            // Handle alias inside bus group member list
            if( alias && aExpandingAliases.insert( alias->GetName() ).second )
            {
                for( const wxString& alias_member : alias->Members() )
                {
                    std::shared_ptr<SCH_CONNECTION> member = std::make_shared<SCH_CONNECTION>( m_parent, m_sheet );
                    member->SetPrefix( prefix );
                    member->SetGraph( m_graph );
                    member->configureFromLabel( EscapeString( alias_member, CTX_NETNAME ), aExpandingAliases );
                    m_members.push_back( std::move( member ) );
                }

                aExpandingAliases.erase( alias->GetName() );
            }
            else
            {
                std::shared_ptr<SCH_CONNECTION> member = std::make_shared<SCH_CONNECTION>( m_parent, m_sheet );
                member->SetPrefix( prefix );
                member->SetGraph( m_graph );

                // Keep a repeated alias as one net so a cycle ends without reparsing its name
                if( alias )
                {
                    member->m_type = CONNECTION_TYPE::NET;
                    member->m_local_prefix = prefix;
                    member->m_local_name = EscapeString( alias->GetName(), CTX_NETNAME );
                    member->SetName( member->m_local_name );
                }
                else
                {
                    member->configureFromLabel( EscapeString( group_member, CTX_NETNAME ), aExpandingAliases );
                }

                m_members.push_back( std::move( member ) );
            }
        }
    }
    else
    {
        m_type = CONNECTION_TYPE::NET;
    }

    recacheName();
}


void SCH_CONNECTION::Reset()
{
    m_type = CONNECTION_TYPE::NONE;
    m_name.Empty();
    m_local_name.Empty();
    m_local_prefix.Empty();
    m_cached_name.Empty();
    m_cached_name_with_path.Empty();
    m_prefix.Empty();
    m_bus_prefix.Empty();
    m_suffix .Empty();
    m_lastDriver = m_driver;
    m_driver = nullptr;
    m_members.clear();
    m_dirty = true;
    m_net_code = 0;
    m_bus_code = 0;
    m_subgraph_code = 0;
    m_vector_start = 0;
    m_vector_end = 0;
    m_vector_index = 0;
    m_vector_prefix.Empty();
}


void SCH_CONNECTION::Clone( const SCH_CONNECTION& aOther )
{
    m_graph = aOther.m_graph;

    // Note: m_lastDriver is not cloned as it needs to be the last driver of *this* connection
    m_driver = aOther.Driver();
    m_sheet  = aOther.Sheet();

    // Note: m_local_sheet is not cloned
    m_name   = aOther.m_name;

    CONNECTION_TYPE origType = m_type;
    m_type   = aOther.m_type;

    // Note: m_local_name is not cloned if already set in the target
    if( m_local_name.IsEmpty() )
    {
        m_local_name   = aOther.m_local_name;
        m_local_prefix = aOther.m_local_prefix;
    }

    m_prefix       = aOther.Prefix();

    // m_bus_prefix is not cloned; only used for local names
    m_suffix       = aOther.Suffix();
    m_net_code     = aOther.NetCode();
    m_bus_code     = aOther.BusCode();
    m_vector_start = aOther.VectorStart();
    m_vector_end   = aOther.VectorEnd();

    // Note: m_vector_index is not cloned
    m_vector_prefix = aOther.VectorPrefix();

    // Note: subgraph code isn't cloned, it should remain with the original object

    // Handle vector bus members: make sure local names are preserved where possible
    const std::vector<std::shared_ptr<SCH_CONNECTION>>& otherMembers = aOther.Members();

    auto cloneMember =
        [&]( const SCH_CONNECTION& aSrc ) -> std::shared_ptr<SCH_CONNECTION>
        {
            auto copy = std::make_shared<SCH_CONNECTION>( m_parent, m_sheet );
            copy->SetGraph( m_graph );
            copy->Clone( aSrc );

            copy->m_vector_index = aSrc.m_vector_index;

            return copy;
        };

    if( origType == CONNECTION_TYPE::BUS && aOther.Type() == CONNECTION_TYPE::BUS )
    {
        if( m_members.empty() )
        {
            m_members.reserve( otherMembers.size() );

            for( const std::shared_ptr<SCH_CONNECTION>& src : otherMembers )
                m_members.push_back( cloneMember( *src ) );
        }
        else
        {
            size_t cloneLimit = std::min( m_members.size(), otherMembers.size() );

            for( size_t i = 0; i < cloneLimit; ++i )
                m_members[i]->Clone( *otherMembers[i] );
        }
    }
    else if( origType == CONNECTION_TYPE::BUS_GROUP && aOther.Type() == CONNECTION_TYPE::BUS_GROUP )
    {
        if( m_members.empty() )
        {
            m_members.reserve( otherMembers.size() );

            for( const std::shared_ptr<SCH_CONNECTION>& src : otherMembers )
                m_members.push_back( cloneMember( *src ) );
        }
        else
        {
            // TODO: refactor this once we support deep nesting
            for( std::shared_ptr<SCH_CONNECTION>& member : m_members )
            {
                auto it = std::find_if( otherMembers.begin(), otherMembers.end(),
                                        [&]( const std::shared_ptr<SCH_CONNECTION>& aTest )
                                        {
                                            return aTest->LocalName() == member->LocalName();
                                        } );

                if( it != otherMembers.end() )
                    member->Clone( **it );
            }
        }
    }
    else if( aOther.IsBus() )
    {
        m_members.clear();
        m_members.reserve( otherMembers.size() );

        for( const std::shared_ptr<SCH_CONNECTION>& src : otherMembers )
            m_members.push_back( cloneMember( *src ) );
    }

    m_type = aOther.Type();

    recacheName();
}


bool SCH_CONNECTION::IsDriver() const
{
    wxCHECK( Parent(), false );

    switch( Parent()->Type() )
    {
    case SCH_LABEL_T:
    case SCH_GLOBAL_LABEL_T:
    case SCH_HIER_LABEL_T:
    case SCH_SHEET_PIN_T:
    case SCH_SHEET_T:
    case SCH_PIN_T: return true;

    default:
        return false;
    }
}


bool SCH_CONNECTION::HasDriverChanged() const
{
    return m_driver != m_lastDriver;
}


void SCH_CONNECTION::ClearDriverChanged()
{
    m_lastDriver = m_driver;
}



wxString SCH_CONNECTION::Name( bool aIgnoreSheet ) const
{
    wxASSERT( !m_cached_name.IsEmpty() );
    return aIgnoreSheet ? m_cached_name : m_cached_name_with_path;
}


wxString SCH_CONNECTION::GetNetName() const
{
    wxString retv;

    if( m_graph )
    {
        CONNECTION_SUBGRAPH* subgraph = m_graph->GetSubgraphForItem( m_parent );

        if( subgraph )
            retv = subgraph->GetNetName();
    }

    return retv;
}


void SCH_CONNECTION::recacheName()
{
    m_cached_name = m_name.IsEmpty() ? wxString( wxT( "<NO NET>" ) )
                                     : wxString( m_prefix ) << m_name << m_suffix;

    bool prepend_path = true;

    if( !Parent() || m_type == CONNECTION_TYPE::NONE )
        prepend_path = false;

    if( m_driver )
    {
        switch( m_driver->Type() )
        {
        case SCH_GLOBAL_LABEL_T:
            prepend_path = false;
            break;

        case SCH_PIN_T:
        { // Normal pins and global power pins do not need a path.  But local power pins do
            SCH_PIN* pin = static_cast<SCH_PIN*>( m_driver );

            prepend_path = pin->IsLocalPower();
            break;
        }

        default:
            break;
        }
    }

    // Use aEscapeSheetNames=true so that sheets with '/' in their names have the slash
    // escaped to "{slash}". This ensures pattern matching for net classes works correctly
    // since '/' is used as the hierarchy separator.
    m_cached_name_with_path = prepend_path
            ? m_sheet.PathHumanReadable( true, false, true ) << m_cached_name
            : m_cached_name;
}


void SCH_CONNECTION::SetPrefix( const wxString& aPrefix )
{
    m_prefix = aPrefix;

    recacheName();

    for( const std::shared_ptr<SCH_CONNECTION>& m : Members() )
        m->SetPrefix( aPrefix );
}


void SCH_CONNECTION::SetSuffix( const wxString& aSuffix )
{
    m_suffix = aSuffix;

    recacheName();
}


void SCH_CONNECTION::AppendInfoToMsgPanel( std::vector<MSG_PANEL_ITEM>& aList ) const
{
    wxString msg, group_name;
    std::vector<wxString> group_members;

    aList.emplace_back( _( "Connection Name" ), UnescapeString( Name() ) );

    if( IsBus() )
    {
        if( std::shared_ptr<BUS_ALIAS> alias = m_graph->GetBusAlias( m_name ) )
        {
            msg.Printf( _( "Bus Alias %s Members" ), m_name );
            aList.emplace_back( msg, boost::algorithm::join( alias->Members(), " " ) );
        }
        else if( NET_SETTINGS::ParseBusGroup( UnescapeString( m_name ), &group_name, &group_members ) )
        {
            for( const wxString& group_member : group_members )
            {
                if( std::shared_ptr<BUS_ALIAS> group_alias = getGroupMemberAlias( m_graph, group_member ) )
                {
                    msg.Printf( _( "Bus Alias %s Members" ), group_alias->GetName() );
                    aList.emplace_back( msg, boost::algorithm::join( group_alias->Members(), " " ) );
                }
            }
        }
    }

#if defined(DEBUG)
    // These messages are not flagged as translatable, because they are only debug messages

    if( IsBus() )
        aList.emplace_back( wxT( "Bus Code" ), wxString::Format( "%d", m_bus_code ) );

    aList.emplace_back( wxT( "Subgraph Code" ), wxString::Format( "%d", m_subgraph_code ) );

    if( SCH_ITEM* driver = Driver() )
    {
        UNITS_PROVIDER unitsProvider( schIUScale, EDA_UNITS::MM );

        msg.Printf( wxS( "%s at %p" ),
                    driver->GetItemDescription( &unitsProvider, false ),
                    driver );
        aList.emplace_back( wxT( "Connection Source" ), msg );
    }
#endif
}


bool SCH_CONNECTION::IsBusLabel( const wxString& aLabel )
{
    const wxString& unescaped = UnescapeString( aLabel );

    return NET_SETTINGS::ParseBusVector( unescaped, nullptr, nullptr )
                || NET_SETTINGS::ParseBusGroup( unescaped, nullptr, nullptr );
}


bool SCH_CONNECTION::MightBeBusLabel( const wxString& aLabel )
{
    // Weak heuristic for performance reasons.  Stronger test will be used for connectivity
    wxString label = UnescapeString( aLabel );

    return label.Contains( wxT( "[" ) ) || label.Contains( wxT( "{" ) );
}


const std::vector< std::shared_ptr< SCH_CONNECTION > > SCH_CONNECTION::AllMembers() const
{
    std::vector< std::shared_ptr< SCH_CONNECTION > > ret( m_members );

    for( const std::shared_ptr<SCH_CONNECTION>& member : m_members )
    {
        if( member->IsBus() )
            ret.insert( ret.end(), member->Members().begin(), member->Members().end() );
    }

    return ret;
}


static bool isSuperSubOverbar( wxChar c )
{
    return c == '_' || c == '^' || c == '~';
};


wxString SCH_CONNECTION::PrintBusForUI( const wxString& aGroup )
{
    // Net names are stored escaped (e.g. '/' is encoded as "{slash}") so that they round-trip
    // through the s-expression parser.  The unfold-from-bus menu and similar UI surfaces want
    // the human-readable form, so unescape before walking the formatting markup.  Otherwise
    // the "{slash}" sequence is mis-parsed as an opening overbar/sub/super group and the
    // trailing '}' is silently dropped.
    wxString unescaped = UnescapeString( aGroup );

    size_t   groupLen = unescaped.length();
    size_t   i = 0;
    wxString ret;

    // Parse prefix
    //
    for( ; i < groupLen; ++i )
    {
        if( isSuperSubOverbar( unescaped[i] ) && i + 1 < groupLen && unescaped[i+1] == '{' )
        {
            ret += unescaped[i];
            i++;
            continue;
        }
        else if( unescaped[i] == '}' )
        {
            continue;
        }

        // Handle backslash-escaped spaces (display without the backslash)
        if( unescaped[i] == '\\' && i + 1 < groupLen && unescaped[i + 1] == ' ' )
        {
            ret += ' ';
            i++;
            continue;
        }

        ret += unescaped[i];

        if( unescaped[i] == '{' )
            break;
    }

    // Parse members
    //
    i++;  // '{' character

    for( ; i < groupLen; ++i )
    {
        if( isSuperSubOverbar( unescaped[i] ) && i + 1 < groupLen && unescaped[i+1] == '{' )
        {
            ret += unescaped[i];
            i++;
            continue;
        }
        else if( unescaped[i] == '}' )
        {
            continue;
        }

        // Handle backslash-escaped spaces (display without the backslash)
        if( unescaped[i] == '\\' && i + 1 < groupLen && unescaped[i + 1] == ' ' )
        {
            ret += ' ';
            i++;
            continue;
        }

        ret += unescaped[i];

        if( unescaped[i] == '}' )
            break;
    }

    return ret;
}


bool SCH_CONNECTION::IsSubsetOf( SCH_CONNECTION* aOther ) const
{
    if( !aOther->IsBus() )
        return false;

    if( !IsBus() )
    {
        for( const std::shared_ptr<SCH_CONNECTION>& otherMember : aOther->Members() )
        {
            if( FullLocalName() == otherMember->FullLocalName() )
                return true;
        }

        return false;
    }

    // If both connections are buses, check if all members of this bus are in the other bus
    for( const std::shared_ptr<SCH_CONNECTION>& member : m_members )
    {
        bool found = false;

        for( const std::shared_ptr<SCH_CONNECTION>& otherMember : aOther->Members() )
        {
            if( member->FullLocalName() == otherMember->FullLocalName() )
            {
                found = true;
                break;
            }
        }

        // If one of the members is not found in the other connection, this is not a subset
        if( !found )
            return false;
    }

    return true;
}


bool SCH_CONNECTION::IsMemberOfBus( SCH_CONNECTION* aOther ) const
{
    if( !aOther->IsBus() )
        return false;

    wxString me = Name( true );

    for( const std::shared_ptr<SCH_CONNECTION>& m : aOther->Members() )
    {
        if( m->Name( true ) == me )
            return true;
    }

    return false;
}
