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

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <boost/test/data/test_case.hpp>

#include <board.h>
#include <kiid.h>
#include <footprint.h>
#include <pcb_io/kicad_sexpr/pcb_io_kicad_sexpr.h>
#include <pcbnew_utils/board_file_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <qa_utils/file_utils.h>
#include <settings/settings_manager.h>

#include <filesystem>
#include <fstream>

namespace
{

struct FPLIB_LOAD_FP_TEST_CASE
{
    // The FP to load
    wxString m_libraryPath;
    wxString m_fpName;

    std::optional<unsigned> m_expectedFootprintVersion;

    // If set, the expected number of pads in the footprint
    std::optional<unsigned> m_expectedPadCount;

    // If set, the expected number of zones in the footprint
    std::optional<unsigned> m_expectedZoneCount;

    // For printing the test name
    friend std::ostream& operator<<( std::ostream& os, const FPLIB_LOAD_FP_TEST_CASE& aTestCase )
    {
        os << aTestCase.m_fpName;
        return os;
    }
};


const std::vector<FPLIB_LOAD_FP_TEST_CASE> FpLibLoadSave_testCases{
    {
            "plugins/kicad_sexpr/fp.pretty",
            "R_0201_0603Metric",
            20240108U,
            // 2 SMD pads, 2 paste pads
            4U,
            0U,
    },
    {
            "plugins/kicad_sexpr/Issue25447_FpHasZoneWithNetName",
            "zone_with_netname",
            20260831U,
            1U,
            1U,
    }
};

} // namespace

/**
 * Simple tests cases that run though the given FPs and checks some simple properties.
 *
 * This is not the same as FootprintLoadSave, as that tests the loading and saving of
 * _board files_ that contain footprints. This tests loading and saving of _footprint
 * files_, and includes at least some of the library IO code.
 */
BOOST_DATA_TEST_CASE( FpLibLoadSave, boost::unit_test::data::make( FpLibLoadSave_testCases ),
                      testCase )
{
    const auto doFootprintTest = [&]( const FOOTPRINT& aBoard )
    {
        if( testCase.m_expectedPadCount )
        {
            BOOST_CHECK_EQUAL( aBoard.Pads().size(), *testCase.m_expectedPadCount );
        }
        if( testCase.m_expectedZoneCount )
        {
            BOOST_CHECK_EQUAL( aBoard.Zones().size(), *testCase.m_expectedZoneCount );
        }
    };

    KI_TEST::LoadAndTestFootprintFile( testCase.m_libraryPath, testCase.m_fpName, true,
                                        doFootprintTest, testCase.m_expectedFootprintVersion );
}


BOOST_AUTO_TEST_CASE( FpLibIsWritableWithUnreadableFootprint )
{
    KI_TEST::SCOPED_TEMP_DIR    tmp( "kicad_qa_fp_lib_writable" );
    const std::filesystem::path lib = tmp.CreateChildDir( "Broken.pretty" );

    std::ofstream( lib / "Bad.kicad_mod" ) << "(footprint \"Bad\"\n";

    // Priming the cache first would hide the bug, as the editor's plugin has none
    PCB_IO_KICAD_SEXPR plugin;
    bool               writable = false;

    BOOST_CHECK_NO_THROW( writable = plugin.IsLibraryWritable( tmp.ChildPathStr( "Broken.pretty" ) ) );
    BOOST_CHECK_MESSAGE( writable, "a writable library directory reported as read-only" );

    // createNewLibrary() takes this throw as "no such library"
    BOOST_CHECK_THROW( plugin.IsLibraryWritable( tmp.ChildPathStr( "Absent.pretty" ) ), IO_ERROR );
}
