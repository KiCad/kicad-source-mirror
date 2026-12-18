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
 * along with this program; if not, you may find one here:
 * http://www.gnu.org/licenses/old-licenses/gpl-2.0.html
 * or you may search the http://www.gnu.org website for the version 2 license,
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include <filesystem>
#include <fstream>

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <eda_text.h>
#include <font/font.h>
#include <pcb_marker.h>
#include <progress_reporter.h>
#include <settings/settings_manager.h>


namespace
{
struct DRC_TEXT_DIMS_FIXTURE
{
    ~DRC_TEXT_DIMS_FIXTURE()
    {
        if( m_board && m_board->GetDesignSettings().m_DRCEngine )
        {
            m_board->GetDesignSettings().m_DRCEngine->SetProgressReporter( nullptr );
            m_board->GetDesignSettings().m_DRCEngine->ClearViolationHandler();
        }

        if( m_board )
            m_board->SetProject( nullptr );
    }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};


class PHASE_PROGRESS_RECORDER : public PROGRESS_REPORTER
{
public:
    PHASE_PROGRESS_RECORDER( const wxString& aPhase ) :
            m_phase( aPhase )
    {}

    void SetNumPhases( int aNumPhases ) override {}
    void AddPhases( int aNumPhases ) override {}
    void BeginPhase( int aPhase ) override {}
    void AdvancePhase() override { m_inPhase = false; }
    void AdvancePhase( const wxString& aMessage ) override { m_inPhase = aMessage == m_phase; }
    void Report( const wxString& aMessage ) override {}
    void SetMaxProgress( int aMaxProgress ) override {}
    void AdvanceProgress() override {}
    bool KeepRefreshing( bool aWait ) override { return true; }
    void SetTitle( const wxString& aTitle ) override {}
    bool IsCancelled() const override { return false; }

    void SetCurrentProgress( double aProgress ) override
    {
        if( m_inPhase )
            m_progress.push_back( aProgress );
    }

    std::vector<double> m_progress;

private:
    wxString m_phase;
    bool     m_inPhase = false;
};
} // namespace


BOOST_FIXTURE_TEST_CASE( DRCTextDimsProgressWithOutlineFont, DRC_TEXT_DIMS_FIXTURE )
{
    // Real board with TrueType silkscreen texts after the first text item
    KI_TEST::LoadBoard( m_settingsManager, "issue14549", m_board );
    BOOST_REQUIRE( m_board );

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_LINE_WIDTH] = SEVERITY::RPT_SEVERITY_ERROR;

    // Without an outline font substitute the glyph loops never run
    const KIID debugText( "8966225b-8a98-45ac-9e7e-e1a7fe2449ee" );
    EDA_TEXT*  text = dynamic_cast<EDA_TEXT*>( m_board->ResolveItem( debugText, true ) );

    BOOST_REQUIRE( text );
    BOOST_REQUIRE( text->GetDrawFont( nullptr )->IsOutline() );

    PHASE_PROGRESS_RECORDER reporter( wxT( "Checking text dimensions and mirroring..." ) );

    bds.m_DRCEngine->SetProgressReporter( &reporter );
    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, true, false, nullptr );

    BOOST_REQUIRE( !reporter.m_progress.empty() );

    // The last item always reports (n-1)/n
    BOOST_CHECK_GT( reporter.m_progress.back(), 0.9 );
}


BOOST_FIXTURE_TEST_CASE( DRCTextDimsSkipsTextlessItems, DRC_TEXT_DIMS_FIXTURE )
{
    // Real board with a dimension center mark and empty table cells
    KI_TEST::LoadBoard( m_settingsManager, "api_kitchen_sink", m_board );
    BOOST_REQUIRE( m_board );

    KI_TEST::SCOPED_TEMP_DIR    tmpDir( wxT( "drc_text_dims_textless" ) );
    const std::filesystem::path druPath = tmpDir.Path() / "textless.kicad_dru";

    {
        std::ofstream out( druPath );
        out << "(version 1)\n(rule tall (constraint text_height (min 50mm)))\n";
    }

    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    bds.m_DRCEngine->InitEngine( wxFileName( FromFsPath( druPath ) ) );

    for( int ii = DRCE_FIRST; ii <= DRCE_LAST; ++ii )
        bds.m_DRCSeverities[ii] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCSeverities[DRCE_TEXT_HEIGHT] = SEVERITY::RPT_SEVERITY_ERROR;

    int flagged = 0;
    int textless = 0;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() != DRCE_TEXT_HEIGHT )
                    return;

                flagged++;

                BOARD_ITEM* item = m_board->ResolveItem( aItem->GetMainItemID(), true );
                EDA_TEXT*   text = dynamic_cast<EDA_TEXT*>( item );

                if( text && text->GetShownText( FOR_CANVAS ).IsEmpty() )
                    textless++;
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, true, false, nullptr );

    BOOST_CHECK_GT( flagged, 0 );
    BOOST_CHECK_EQUAL( textless, 0 );
}
