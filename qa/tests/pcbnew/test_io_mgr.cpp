/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2023 Roberto Fernandez Bautista <roberto.fer.bau@gmail.com>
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

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <boost/test/data/test_case.hpp>
#include <qa_utils/file_utils.h>

#include <cstring>
#include <filesystem>

#include <wx/filename.h>
#include <wx/wfstream.h>

#include <pcbnew_utils/board_test_utils.h>
#include <pcbnew_utils/board_file_utils.h>

#include <wildcards_and_files_ext.h>
#include <pcbnew/pcb_io/pcb_io.h>
#include <pcbnew/pcb_io/pcb_io_mgr.h>
#include <reporter.h>


BOOST_AUTO_TEST_SUITE( IOMGR )


struct PCB_IO_PLUGIN_CASE
{
    std::string            m_case_name;
    std::string            m_file_rel_path;
    PCB_IO_MGR::PCB_FILE_T m_expected_type;

    friend std::ostream& operator<<( std::ostream& os, const PCB_IO_PLUGIN_CASE& aCase )
    {
        os << aCase.m_case_name;
        return os;
    }
};


// clang-format off
static const std::vector<PCB_IO_PLUGIN_CASE> BoardPluginCases = {

    //
    // FAKE Boards (should return FILE_TYPE_NONE):
    //
    {
        "Fake Board file (KiCad *Legacy* / EAGLE file ext)",
        "plugins/fakeboard.brd",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Fake Board file (KiCad file ext)",
        "plugins/fakeboard.kicad_pcb",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Fake Board file (PCAD file ext)",
        "plugins/fakeboard.pcb",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Fake Board file (CADSTAR file ext)",
        "plugins/fakeboard.cpa",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Fake Board file (Altium Circuit Studio file ext)",
        "plugins/fakeboard.CSPcbDoc",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Fake Board file (Altium Circuit Maker file ext)",
        "plugins/fakeboard.CMPcbDoc",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Fake Board file (Altium Designer file ext)",
        "plugins/fakeboard.PcbDoc",
        PCB_IO_MGR::FILE_TYPE_NONE
    },

    {
        "Fake Board file (Solid Works PCB file ext)",
        "plugins/fakeboard.SWPcbDoc",
        PCB_IO_MGR::FILE_TYPE_NONE
    },

    //
    // REAL Boards:
    //

    {
        "Basic KiCad *Legacy* board file",
        "plugins/legacy_demos/flat_hierarchy/flat_hierarchy.brd",
        PCB_IO_MGR::LEGACY
    },
    {
        "Basic KiCad board file",
        "complex_hierarchy.kicad_pcb",
        PCB_IO_MGR::KICAD_SEXP
    },
    {
        "Basic Eagle board file",
        "plugins/eagle/Adafruit-AHT20-PCB/Adafruit AHT20 Temperature & Humidity.brd",
        PCB_IO_MGR::EAGLE
    },
    {
        "Basic PCAD board file",
        "plugins/pcad/pcad_4layer_glyph_test_ascii.PCB",
        PCB_IO_MGR::PCAD
    },
    {
        "Basic CADSTAR board file",
        "plugins/cadstar/route_offset/minimal_route_offset_curved_track.cpa",
        PCB_IO_MGR::CADSTAR_PCB_ARCHIVE
    },
    {
        "Basic EasyEDA Std board json file",
        "plugins/easyeda/PCB_USBMETER-PD QC修改版_2023-09-02.json",
        PCB_IO_MGR::EASYEDA
    },
    {
        "Basic EasyEDA Std backup file",
        "plugins/easyeda/BackupProjects_ESP32-PICO-D4_smart_watch.zip",
        PCB_IO_MGR::EASYEDA
    },
    {
        "Basic EasyEDA Pro zip board project",
        "plugins/easyedapro/Scanning Tunneling Microscope OpenSTM ControlBoard.zip",
        PCB_IO_MGR::EASYEDAPRO
    },
    {
        "Basic EasyEDA Pro epro project",
        "plugins/easyedapro/ProProject_Yuzuki Chameleon_2023-09-02.epro",
        PCB_IO_MGR::EASYEDAPRO
    },
    {
        "Basic EasyEDA Pro v3 epro2 project",
        "plugins/easyedapro/ProProject_LS2K0300Core_2025-11-14.epro2",
        PCB_IO_MGR::EASYEDAPRO_V3
    },
    {
        "Basic Altium Designer board file",
        "plugins/altium/eDP_adapter_dvt1_source/eDP_adapter_dvt1.PcbDoc",
        PCB_IO_MGR::ALTIUM_DESIGNER
    }
    // Todo: Add Altium derivatives and Fabmaster tests
};


static const std::vector<PCB_IO_PLUGIN_CASE> LibraryPluginCases = {

    //
    // NOT libraries (should return FILE_TYPE_NONE):
    //
    {
        "Non-Library file (KiCad *Legacy* / EAGLE file ext)",
        "plugins/fakeboard.brd",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Non-Library file (KiCad file ext)",
        "plugins/fakeboard.kicad_pcb",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Non-Library file (PCAD file ext)",
        "plugins/fakeboard.pcb",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Non-Library file (CADSTAR file ext)",
        "plugins/fakeboard.cpa",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Non-Library file (Altium Circuit Studio file ext)",
        "plugins/fakeboard.CSPcbDoc",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Non-Library file (Altium Circuit Maker file ext)",
        "plugins/fakeboard.CMPcbDoc",
        PCB_IO_MGR::FILE_TYPE_NONE
    },
    {
        "Non-Library file (Altium Designer file ext)",
        "plugins/fakeboard.PcbDoc",
        PCB_IO_MGR::FILE_TYPE_NONE
    },

    {
        "Non-Library file (Solid Works PCB file ext)",
        "plugins/fakeboard.SWPcbDoc",
        PCB_IO_MGR::FILE_TYPE_NONE
    },

    //
    // REAL Libraries:
    //

    {
        "Basic KiCad footprint .pretty library",
        "plugins/eagle/lbr/SparkFun-GPS.pretty",
        PCB_IO_MGR::KICAD_SEXP
    },
    {
        "Basic Eagle library file",
        "plugins/eagle/lbr/SparkFun-GPS.lbr",
        PCB_IO_MGR::EAGLE
    },
    {
        "Basic CADSTAR PCB Archive library file",
        "plugins/cadstar/lib/footprint-with-thermal-pad.cpa",
        PCB_IO_MGR::CADSTAR_PCB_ARCHIVE
    },
    {
        "Basic EasyEDA Std board json file",
        "plugins/easyeda/PCB_USBMETER-PD QC修改版_2023-09-02.json",
        PCB_IO_MGR::EASYEDA
    },
    {
        "Basic EasyEDA Std backup file",
        "plugins/easyeda/BackupProjects_ESP32-PICO-D4_smart_watch.zip",
        PCB_IO_MGR::EASYEDA
    },
    {
        "Basic EasyEDA Pro zip board project",
        "plugins/easyedapro/Scanning Tunneling Microscope OpenSTM ControlBoard.zip",
        PCB_IO_MGR::EASYEDAPRO
    },
    {
        "Basic EasyEDA Pro epro project",
        "plugins/easyedapro/ProProject_Yuzuki Chameleon_2023-09-02.epro",
        PCB_IO_MGR::EASYEDAPRO
    },
    {
        "Altium Designer 'Espressif ESP32-WROOM-32.PcbLib' library file",
        "plugins/altium/pcblib/Espressif ESP32-WROOM-32.PcbLib",
        PCB_IO_MGR::ALTIUM_DESIGNER
    },
    {
        "Altium Designer 'Tracks.v6.PcbLib' library file",
        "plugins/altium/pcblib/Tracks.v6.PcbLib",
        PCB_IO_MGR::ALTIUM_DESIGNER
    }
    // Todo: Add Altium derivatives and Fabmaster tests
};
// clang-format on


BOOST_DATA_TEST_CASE( FindBoardPluginType, boost::unit_test::data::make( BoardPluginCases ), c )
{
    wxString dataPath =
            wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() + c.m_file_rel_path );

    BOOST_CHECK_EQUAL( PCB_IO_MGR::FindPluginTypeFromBoardPath( dataPath ),
                        c.m_expected_type );

    // Todo add tests to check if it still works with upper/lower case ext.
    // ( FindPluginTypeFromBoardPath should be case insensitive)
}


BOOST_DATA_TEST_CASE( GuessLibraryPluginType, boost::unit_test::data::make( LibraryPluginCases ), c )
{
    wxString dataPath =
            wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() + c.m_file_rel_path );

    BOOST_CHECK_EQUAL( PCB_IO_MGR::GuessPluginTypeFromLibPath( dataPath ), c.m_expected_type );

    // Todo add tests to check if it still works with upper/lower case ext.
    // ( GuessPluginTypeFromLibPath should be case insensitive)
}


BOOST_DATA_TEST_CASE( CheckCanReadBoard, boost::unit_test::data::make( BoardPluginCases ), c )
{
    wxString dataPath =
            wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() + c.m_file_rel_path );

    auto& pluginEntries = PCB_IO_MGR::PLUGIN_REGISTRY::Instance()->AllPlugins();

    for( auto& entry : pluginEntries )
    {
        BOOST_TEST_CONTEXT( entry.m_name )
        {
            auto plugin = IO_RELEASER<PCB_IO>( PCB_IO_MGR::FindPlugin( entry.m_type ) );
            bool expectValidHeader = c.m_expected_type == entry.m_type;

            BOOST_CHECK_EQUAL( plugin->CanReadBoard( dataPath ), expectValidHeader );
        }
    }
}

BOOST_AUTO_TEST_SUITE_END()


/**
 * Issue #23291: migrating a nested library table row crashed because FindPlugin( NESTED_TABLE )
 * returns nullptr and ConvertLibrary dereferenced it.  The converter must reject nested tables.
 */
BOOST_AUTO_TEST_SUITE( Issue23291NestedTableMigrate )


BOOST_AUTO_TEST_CASE( NestedTableRejectedByConvertLibrary )
{
    wxFileName table( wxFileName::CreateTempFileName( "kicad_qa_issue23291_" ) );

    {
        wxFFileOutputStream out( table.GetFullPath() );
        BOOST_REQUIRE( out.IsOk() );
        const char* contents =
                "(fp_lib_table\n"
                "  (version 7)\n"
                "  (lib (name \"Battery\") (type \"KiCad\")"
                " (uri \"${KICAD9_FOOTPRINT_DIR}/Battery.pretty\") (options \"\") (descr \"\"))\n"
                ")\n";
        out.WriteAll( contents, std::strlen( contents ) );
    }

    BOOST_REQUIRE_EQUAL( PCB_IO_MGR::GuessPluginTypeFromLibPath( table.GetFullPath() ),
                         PCB_IO_MGR::NESTED_TABLE );

    // Migration appends the destination name as a .pretty directory; mirror that to confirm
    // nothing is written for a nested table.
    wxFileName outLib( table );
    outLib.SetExt( FILEEXT::KiCadFootprintLibPathExtension );

    std::map<std::string, UTF8> props;

    BOOST_CHECK( !PCB_IO_MGR::ConvertLibrary( props, table.GetFullPath(), outLib.GetFullPath(),
                                              nullptr ) );

    // DirExists() on a full path tests the directory portion.
    BOOST_CHECK( !wxFileName::DirExists( outLib.GetFullPath() ) );

    wxRemoveFile( table.GetFullPath() );
}


BOOST_AUTO_TEST_SUITE_END()


// ConvertLibrary freed footprints a caching plugin still owned, so its cache freed them again
BOOST_AUTO_TEST_SUITE( ConvertLibraryOwnership )


BOOST_AUTO_TEST_CASE( CachedFootprintsStayWithPlugin )
{
    const std::filesystem::path source =
            std::filesystem::path( KI_TEST::GetTestDataRootDir() ) / "libraries" / "Resistor_SMD.pretty";

    BOOST_REQUIRE_EQUAL( PCB_IO_MGR::GuessPluginTypeFromLibPath( FromFsPath( source ) ), PCB_IO_MGR::KICAD_SEXP );
    BOOST_REQUIRE(
            IO_RELEASER<PCB_IO>( PCB_IO_MGR::FindPlugin( PCB_IO_MGR::KICAD_SEXP ) )->CachesEnumeratedFootprints() );

    KI_TEST::SCOPED_TEMP_DIR    temp( "kicad_qa_convert_cached" );
    const std::filesystem::path target = temp.Path() / "converted.pretty";

    BOOST_CHECK( PCB_IO_MGR::ConvertLibrary( {}, FromFsPath( source ), FromFsPath( target ), nullptr ) );
    BOOST_CHECK( std::filesystem::exists( target / "R_0603_1608Metric.kicad_mod" ) );
}


// An extensionless output path is the library directory itself
BOOST_AUTO_TEST_CASE( ConvertLibraryCreatesExtensionlessTarget )
{
    const std::filesystem::path dataDir =
            std::filesystem::path( KI_TEST::GetPcbnewTestDataDir() ) / "plugins" / "altium" / "pcblib";
    const std::filesystem::path source = dataDir / "Tracks.v6.PcbLib";

    KI_TEST::SCOPED_TEMP_DIR    temp( "kicad_qa_convert_extensionless" );
    const std::filesystem::path target = temp.Path() / "converted";

    BOOST_REQUIRE( PCB_IO_MGR::ConvertLibrary( {}, FromFsPath( source ), FromFsPath( target ), nullptr ) );

    for( const auto& expected : std::filesystem::directory_iterator( dataDir / "Tracks.pretty" ) )
        BOOST_CHECK_MESSAGE( std::filesystem::exists( target / expected.path().filename() ), expected.path() );
}


BOOST_AUTO_TEST_CASE( ConvertLibraryCreatesMissingParents )
{
    const std::filesystem::path dataDir =
            std::filesystem::path( KI_TEST::GetPcbnewTestDataDir() ) / "plugins" / "altium" / "pcblib";
    const std::filesystem::path source = dataDir / "Tracks.v6.PcbLib";

    KI_TEST::SCOPED_TEMP_DIR    temp( "kicad_qa_convert_parents" );
    const std::filesystem::path target = temp.Path() / "missing" / "parent" / "converted.pretty";

    BOOST_REQUIRE( PCB_IO_MGR::ConvertLibrary( {}, FromFsPath( source ), FromFsPath( target ), nullptr ) );

    for( const auto& expected : std::filesystem::directory_iterator( dataDir / "Tracks.pretty" ) )
        BOOST_CHECK_MESSAGE( std::filesystem::exists( target / expected.path().filename() ), expected.path() );
}


// One malformed gEDA footprint aborted the conversion before any valid footprint was saved
BOOST_AUTO_TEST_CASE( ConvertLibrarySkipsMalformedGedaFootprint )
{
    const std::filesystem::path source =
            std::filesystem::path( KI_TEST::GetPcbnewTestDataDir() ) / "plugins" / "geda" / "tru-hole";

    BOOST_REQUIRE_EQUAL( PCB_IO_MGR::GuessPluginTypeFromLibPath( FromFsPath( source ) ), PCB_IO_MGR::GEDA_PCB );

    KI_TEST::SCOPED_TEMP_DIR    temp( "kicad_qa_convert_geda" );
    const std::filesystem::path target = temp.Path() / "converted.pretty";
    WX_STRING_REPORTER          reporter;

    BOOST_CHECK( PCB_IO_MGR::ConvertLibrary( {}, FromFsPath( source ), FromFsPath( target ), &reporter ) );
    BOOST_CHECK( std::filesystem::exists( target / "TO220.kicad_mod" ) );
    BOOST_CHECK( !std::filesystem::exists( target / "TO220W.kicad_mod" ) );
    BOOST_CHECK_MESSAGE( reporter.GetMessages().Contains( wxS( "TO220W.fp" ) ), reporter.GetMessages() );
}


BOOST_AUTO_TEST_SUITE_END()
