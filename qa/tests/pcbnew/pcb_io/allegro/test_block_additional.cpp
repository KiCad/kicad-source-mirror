/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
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

#include "allegro_block_tests.h"

#include <hash.h>


/**
 * @file test_block_additional.cpp
 *
 * This file contains additional tests for blocks (avoids having to have
 * a really complex JSON structure with keys and/or reflection for tons of block
 * types.
 *
 * For many block types, just making sure the parser consumes the right amount of data
 * if good enough.
 *
 * If any of these get really common, they can be built into the JSON test definitions.
 */


using namespace ALLEGRO;
using namespace KI_TEST;


/**
 * Unique key for identifying a block test, used for looking up additional validation functions.
 */
struct BLOCK_TEST_KEY
{
    std::string m_BoardName;
    size_t      m_BlockOffset;

    bool operator==( const BLOCK_TEST_KEY& other ) const
    {
        return m_BoardName == other.m_BoardName &&
               m_BlockOffset == other.m_BlockOffset;
    }
};


namespace std
{
template <>
struct hash<BLOCK_TEST_KEY>
{
    size_t operator()( const BLOCK_TEST_KEY& key ) const
    {
        return hash_val( key.m_BoardName, key.m_BlockOffset );
    }
};
} // namespace std


using BLOCK_TEST_FUNC = std::function<void( const BLOCK_BASE& )>;


static void TestOlympus0x20( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x20 );

    const auto& blk = static_cast<const BLOCK<BLK_0x20_HATCH>&>( aBlock ).GetData();
    BOOST_TEST( blk.m_R == 0x0507 );
    BOOST_TEST( blk.m_Key == 0x812AB498 );
    BOOST_TEST( blk.m_Next == 0x824DF8F0 );

    // The 45 degree direction of this shape's hatch
    BOOST_TEST( blk.m_FirstSegmentPtr == 0x81928C20 );
    BOOST_TEST( blk.m_LineWidth == 500 );
    BOOST_TEST( blk.m_Spacing == 500 );
    BOOST_TEST( blk.m_Unknown1 == 0 );
    BOOST_TEST( blk.m_Unknown2 == 0 );
    BOOST_TEST( blk.m_Unknown3 == 1 );
    BOOST_TEST( blk.m_Angle == 45000 );
}


/**
 * Tests a V17.2 slot def
 */
static void TestBeagleBoneBlack_0x0F_SlotG1( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x0f );

    const auto& blk = static_cast<const BLOCK<BLK_0x0F_FUNCTION_SLOT>&>( aBlock ).GetData();
    BOOST_TEST( blk.m_Key == 0xbf0 );

    BOOST_TEST( blk.m_Next == 0xb91 );
    BOOST_TEST( blk.m_ParentComponentPtr.value_or( 0 ) == 0xb91 ); // Last slot, so both point at the 0x06

    BOOST_TEST( blk.m_SlotNameStrId == 0x2ba );
    BOOST_TEST( blk.m_PinNamePtr == 0x060aa );

    BOOST_REQUIRE( blk.GetCompDeviceTypeStr().has_value() );
    BOOST_TEST( *blk.GetCompDeviceTypeStr() == "RES_10K_1/16W_1%_0402_402_10K,1" );
}


/**
 * Tests a V17.4 slot def
 */
static void TestOpenBreath_0x0F_SlotAM4096_G1( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x0f );

    const auto& blk = static_cast<const BLOCK<BLK_0x0F_FUNCTION_SLOT>&>( aBlock ).GetData();
    BOOST_TEST( blk.m_Key == 0x12d );

    BOOST_TEST( blk.m_ParentComponentPtr.value_or( 0 ) == 0x126 );
    BOOST_TEST( blk.m_Next == 0x126 ); // Last slot in component

    BOOST_TEST( blk.m_SlotNameStrId == 0x87 );
    BOOST_TEST( blk.m_PinNamePtr == 0x264 ); // ptr to "ZERO"

    BOOST_REQUIRE( blk.GetCompDeviceTypeStr().has_value() );
    BOOST_TEST( *blk.GetCompDeviceTypeStr() == "AM4096" );
}


/**
 * This is a 1-layer SMD padstack in v16.3 format.
 */
static void TestParallellaV163_PS_56X55RT( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x1c );

    const auto& blk = static_cast<const BLOCK<BLK_0x1C_PADSTACK>&>( aBlock ).GetData();

    BOOST_TEST( blk.m_Key == 0x0acda700 );

    BOOST_TEST( blk.GetLayerCount() == 1 );
    BOOST_TEST( blk.m_Components.size() == 10 + 3 * 1);
}


static void TestParallellaV163_PS_28C128N( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x1c );

    const auto& blk = static_cast<const BLOCK<BLK_0x1C_PADSTACK>&>( aBlock ).GetData();

    BOOST_TEST( blk.m_Key == 0x0acd0920 );

    const auto& hdr16x = std::get<BLK_0x1C_PADSTACK::HEADER_v16x>( blk.m_Header );

    BOOST_TEST( blk.IsPlated() == false );

    BOOST_TEST( hdr16x.m_DrillChar == 'L' );
}


static void TestParallellaV163_PS_P65X1P7SLT( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x1c );

    const auto& blk = static_cast<const BLOCK<BLK_0x1C_PADSTACK>&>( aBlock ).GetData();

    BOOST_TEST( blk.m_Key == 0x0acd1ea0 );

    const auto& hdr16x = std::get<BLK_0x1C_PADSTACK::HEADER_v16x>( blk.m_Header );

    BOOST_TEST( hdr16x.m_DrillSize == 2559 );

    BOOST_TEST( hdr16x.m_SlotX == 2559 );
    BOOST_TEST( hdr16x.m_SlotY == 6693 );

    BOOST_TEST( blk.IsPlated() == true );
}


static void TestBeagleBoneBlack_PS_120X040SLOT( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x1c );

    const auto& blk = static_cast<const BLOCK<BLK_0x1C_PADSTACK>&>( aBlock ).GetData();

    BOOST_TEST( blk.m_Key == 0x1421 );
    BOOST_TEST( blk.GetLayerCount() == 6 );

    const auto& hdr17x = std::get<BLK_0x1C_PADSTACK::HEADER_v17x>( blk.m_Header );

    BOOST_TEST( hdr17x.m_DrillSize == 4000 );

    BOOST_TEST( hdr17x.m_SlotX == 12000 );
    BOOST_TEST( hdr17x.m_SlotY == 4000 );

    BOOST_TEST( hdr17x.m_TolerancePos == 300 );
    BOOST_TEST( hdr17x.m_ToleranceNeg == 300 );
    BOOST_TEST( hdr17x.m_ToleranceTravelPos == 300 );
    BOOST_TEST( hdr17x.m_ToleranceTravelNeg == 300 );

    BOOST_TEST( blk.IsPlated() == true );
}


static void TestBeagleBoneAI_PS_200C125D( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x1c );

    const auto& blk = static_cast<const BLOCK<BLK_0x1C_PADSTACK>&>( aBlock ).GetData();

    BOOST_TEST( blk.m_Key == 0x1fda );
    BOOST_TEST( blk.GetLayerCount() == 12 );

    BOOST_TEST( blk.GetDrillSize() == 125000 );

    BOOST_TEST( blk.m_Components.size() == 21 + 4 * 12 );

    BOOST_TEST( blk.m_Components[0].m_Type == PADSTACK_COMPONENT::TYPE_RECTANGLE );
    BOOST_TEST( blk.m_Components[0].m_W == 244000 );
    BOOST_TEST( blk.m_Components[0].m_H == 244000 );

    BOOST_TEST( blk.IsPlated() == true );
}


static void TestCutiePiV166_PS_C50H340M700N( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x1c );

    const auto& blk = static_cast<const BLOCK<BLK_0x1C_PADSTACK>&>( aBlock ).GetData();

    BOOST_TEST( blk.m_Key == 0x0bfa9588 );

    BOOST_TEST( blk.GetLayerCount() == 6 );
    BOOST_TEST( blk.GetDrillSize() == 133858 );

    BOOST_TEST( blk.m_Components.size() == 11 + 3 * 6 );

    BOOST_TEST( blk.m_Components[0].m_Type == PADSTACK_COMPONENT::TYPE_CIRCLE );
    BOOST_TEST( blk.m_Components[0].m_W == 275591 );
    BOOST_TEST( blk.m_Components[0].m_H == 275591 );

    BOOST_TEST( blk.IsPlated() == false );
}


/**
 * A V17.4 0x36 definition table built from sub-code 0x05 records. Each record is a fixed
 * 28 bytes, so the slot array consumes exactly 100 * 28 bytes; reading any extra field per
 * record walks off the end of the block and desyncs every object that follows.
 */
static void TestMIMXRT1170_0x36_X05DefTable( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x36 );

    const auto& blk = static_cast<const BLOCK<BLK_0x36_DEF_TABLE>&>( aBlock ).GetData();

    BOOST_TEST( blk.m_Code == 0x05 );
    BOOST_TEST( blk.m_NumItems == 100 );
    BOOST_TEST( blk.m_Count == 83 );

    // Only the populated slots are retained, and every one is an X05 record
    BOOST_REQUIRE( blk.m_Items.size() == 83 );
    BOOST_TEST( std::holds_alternative<BLK_0x36_DEF_TABLE::X05>( blk.m_Items.front() ) );
}


/**
 * The only 0x35 file reference record in this board. Seems to hold "terminator.log".
 */
static void TestRects0x35FileRef( const BLOCK_BASE& aBlock )
{
    BOOST_REQUIRE( aBlock.GetBlockType() == 0x35 );

    const auto& blk = static_cast<const BLOCK<BLK_0x35_FILE_REF>&>( aBlock ).GetData();

    BOOST_TEST( blk.m_T2 == 0x00 );
    BOOST_TEST( blk.m_T3 == 0x01 );

    // The header pair for this board is tail 0x77, head 0xa5
    BOOST_TEST( blk.m_Next == 0x77 );
    BOOST_TEST( blk.m_Key == 0xa5 );

    BOOST_TEST( aBlock.GetNext() == 0x77 );
    BOOST_TEST( aBlock.GetKey() == 0xa5 );


    BOOST_TEST( std::string( blk.m_LogFile.data() ) == "terminator.log" );
    BOOST_TEST( std::string( blk.m_EclReportFile.data() ) == "eclrpt.txt" );
    BOOST_TEST( std::string( blk.m_EclLogFile.data() ) == "eclrep.log" );
    BOOST_TEST( blk.m_UnusedFile[0] == '\0' );

    BOOST_TEST( std::string( blk.m_Version.data() ) == "1.0" );
}


/**
 * The registry of additional block tests, keyed by board name and block offset.
 *
 * The test function takes the parsed block as an argument, and can perform any additional
 * validation on the block data that isn't easily expressed in the JSON test definitions.
 *
 * You can register any callable here, so it could be a function or function object.
 */
// clang-format off
static const std::unordered_map<BLOCK_TEST_KEY, BLOCK_TEST_FUNC> additionalBlockTests{
    { { "Olympus_15061-1b_v165",      0x0131553c }, TestOlympus0x20 },

    // 0x0F
    { { "BeagleBone_Black_RevC",      0x0000c8b8 }, TestBeagleBoneBlack_0x0F_SlotG1 },
    { { "OpenBreath_encoder_v174",    0x00001c3c }, TestOpenBreath_0x0F_SlotAM4096_G1 },

    // Padstacks
    { { "BeagleBone_Black_RevC",      0x0007c420 }, TestBeagleBoneBlack_PS_120X040SLOT },
    { { "BeagleBone-AI",              0x00047f44 }, TestBeagleBoneAI_PS_200C125D },
    { { "CutiePi_V2_3_v166",          0x0001ef8c }, TestCutiePiV166_PS_C50H340M700N },
    { { "parallella_v163",            0x000368c8 }, TestParallellaV163_PS_56X55RT },
    { { "parallella_v163",            0x0002cc08 }, TestParallellaV163_PS_28C128N },
    { { "parallella_v163",            0x0002e168 }, TestParallellaV163_PS_P65X1P7SLT },

    // 0x36 definition tables
    { { "MIMXRT1170_EVKB",            0x00cce25c }, TestMIMXRT1170_0x36_X05DefTable },

    // 0x35 file reference records
    { { "rects",                      0x00032410 }, TestRects0x35FileRef },
};
// clang-format on


void KI_TEST::RunAdditionalBlockTest( const std::string& aBoardName, size_t aBlockOffset, const BLOCK_BASE& block )
{
    const BLOCK_TEST_KEY key{ aBoardName, aBlockOffset };

    auto it = additionalBlockTests.find( key );
    if( it != additionalBlockTests.end() )
    {
        const auto& testFunc = it->second;
        BOOST_REQUIRE( testFunc );

        testFunc( block );
    }
    else
    {
        BOOST_TEST_FAIL( "No additional test defined for this block" );
    }
}
