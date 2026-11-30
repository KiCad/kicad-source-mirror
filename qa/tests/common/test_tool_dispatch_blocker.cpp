/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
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
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <boost/test/unit_test.hpp>
#include <tool/tool_action.h>
#include <tool/tool_event.h>
#include <tool/tool_interactive.h>
#include <tool/tool_manager.h>

namespace
{
const std::string RUN_NAME( "test.dispatchBlocker.run" );
const TOOL_EVENT  RUN_EVENT( TC_COMMAND, TA_ACTION, RUN_NAME );


class RUN_COUNTER_TOOL : public TOOL_INTERACTIVE
{
public:
    RUN_COUNTER_TOOL() :
            TOOL_INTERACTIVE( "test.dispatchBlocker" ),
            m_runs( 0 )
    {
    }

    void Reset( RESET_REASON aReason ) override {}

    int Run( const TOOL_EVENT& aEvent )
    {
        m_runs++;
        return 0;
    }

    int m_runs;

private:
    void setTransitions() override { Go( &RUN_COUNTER_TOOL::Run, RUN_EVENT ); }
};
} // namespace


BOOST_AUTO_TEST_SUITE( ToolManagerDispatchBlocker )

BOOST_AUTO_TEST_CASE( BlockedEventsNeverReachTools )
{
    TOOL_MANAGER      mgr;
    RUN_COUNTER_TOOL* tool = new RUN_COUNTER_TOOL();
    TOOL_ACTION       runAction( TOOL_ACTION_ARGS().Name( RUN_NAME ).Scope( AS_GLOBAL ) );

    mgr.SetEnvironment( nullptr, nullptr, nullptr, nullptr, nullptr );
    mgr.RegisterTool( tool );
    mgr.ResetTools( TOOL_BASE::RUN );

    {
        TOOL_MANAGER::DISPATCH_BLOCKER outer( &mgr );

        {
            TOOL_MANAGER::DISPATCH_BLOCKER inner( &mgr );
        }

        mgr.ProcessEvent( RUN_EVENT );
        mgr.RunAction( runAction );
        mgr.PostAction( runAction );
        mgr.PostEvent( RUN_EVENT );
    }

    // A post made while blocked must not be drained once the block ends
    mgr.ProcessEvent( TOOL_EVENT( TC_MOUSE, TA_MOUSE_MOTION ) );
    BOOST_CHECK_EQUAL( tool->m_runs, 0 );

    mgr.ProcessEvent( RUN_EVENT );
    BOOST_CHECK_EQUAL( tool->m_runs, 1 );
}

BOOST_AUTO_TEST_SUITE_END()
