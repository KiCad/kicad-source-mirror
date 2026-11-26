/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright Quilter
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

#include "convert/allegro_parser.h"

#include <array>
#include <cstring>

#include <wx/sstream.h>
#include <wx/log.h>
#include <wx/translation.h>

#include <core/profile.h>
#include <core/throttle.h>
#include <core/type_helpers.h>
#include <ki_exception.h>

using namespace ALLEGRO;


/**
 * Flag to enable debug output of Allegro parsing
 *
 * Use "KICAD_ALLEGRO_PARSER" to enable debug output.
 *
 * @ingroup trace_env_vars
 */
static const wxChar* const traceAllegroParser = wxT( "KICAD_ALLEGRO_PARSER" );
static const wxChar* const traceAllegroParserBlocks = wxT( "KICAD_ALLEGRO_PARSER_BLOCKS" );
static const wxChar* const traceAllegroPerf = wxT( "KICAD_ALLEGRO_PERF" );


static FILE_HEADER::LINKED_LIST ReadLL( FILE_STREAM& aStream )
{
    // Every format version stores the tail (chain terminator) first, then the head
    uint32_t tail = aStream.ReadU32();
    uint32_t head = aStream.ReadU32();

    return FILE_HEADER::LINKED_LIST{
        .m_Tail = tail,
        .m_Head = head,
    };
}


static double ReadAllegroFloat( FILE_STREAM& aStream )
{
    const uint32_t a = aStream.ReadU32();
    const uint32_t b = aStream.ReadU32();

    // Combine into a 64-bit integer
    const uint64_t combined = ( static_cast<uint64_t>( a ) << 32 ) + b;

    // Copy the bits into a double
    double result = 0;
    std::memcpy( &result, &combined, sizeof( result ) );
    return result;
}


template <typename ARRAY>
static void ReadArrayU32( FILE_STREAM& aStream, ARRAY& aArray )
{
    for( size_t i = 0; i < aArray.size(); i++ )
    {
        aArray[i] = aStream.ReadU32();
    }
}


template <typename T>
static T ReadField( FILE_STREAM& aStream )
{
    T field;
    if constexpr( std::is_same_v<T, uint32_t> )
    {
        field = aStream.ReadU32();
    }
    else if constexpr( std::is_same_v<T, uint8_t> )
    {
        field = aStream.ReadU8();
    }
    else if constexpr( std::is_same_v<T, char> )
    {
        // char is a distinct type from uint8_t, and is used for raw byte strings
        field = static_cast<char>( aStream.ReadU8() );
    }
    else if constexpr( std::is_same_v<T, uint16_t> )
    {
        field = aStream.ReadU16();
    }
    else if constexpr( std::is_same_v<T, int16_t> )
    {
        field = aStream.ReadS16();
    }
    else if constexpr( std::is_same_v<T, int32_t> )
    {
        field = aStream.ReadS32();
    }
    else if constexpr( std::is_same_v<T, FILE_HEADER::LINKED_LIST> )
    {
        field = ReadLL( aStream );
    }
    else if constexpr( requires { std::tuple_size<T>::value; } )
    {
        using element_type = std::tuple_element_t<0, T>;

        for( size_t i = 0; i < std::tuple_size_v<T>; ++i )
        {
            field[i] = ReadField<element_type>( aStream );
        }
    }
    else
    {
        static_assert( always_false<T>::value, "Unsupported type for ReadField" );
    }

    return field;
}


/**
 * Read a single conditional field from the stream, if it exists at the current
 * version.
 */
template <typename COND_T>
static void ReadCond( FILE_STREAM& aStream, FMT_VER aFmtVer, COND_T& aField )
{
    if( COND_T::exists( aFmtVer ) )
    {
        aField = ReadField<typename COND_T::value_type>( aStream );
    }
}


FMT_VER HEADER_PARSER::FormatFromMagic( uint32_t aMagic )
{
    uint32_t masked = aMagic & 0xFFFFFF00;

    switch( masked )
    {
    case 0x00130000: return FMT_VER::V_160;
    case 0x00130200: return FMT_VER::V_161;
    case 0x00130400:
    case 0x00130500: return FMT_VER::V_162;
    case 0x00130C00: return FMT_VER::V_164;
    case 0x00131000: return FMT_VER::V_165;
    case 0x00131500: return FMT_VER::V_166;
    case 0x00140400:
    case 0x00140500:
    case 0x00140600:
    case 0x00140700: return FMT_VER::V_172;
    case 0x00140900:
    case 0x00140E00: return FMT_VER::V_174;
    case 0x00141500: return FMT_VER::V_175;
    case 0x00150000: return FMT_VER::V_180;
    case 0x00150200: return FMT_VER::V_181;
    case 0x00160100: return FMT_VER::V_190;
    default: break;
    }

    // Pre-v16 Allegro files use a fundamentally different binary format
    // that cannot be parsed by this importer. The header is still compatible enough to read
    // the Allegro version string for a helpful error message.
    uint32_t majorVer = ( aMagic >> 16 ) & 0xFFFF;

    if( majorVer <= 0x0012 )
        return FMT_VER::V_PRE_V16;

    // Allegro 14 and 15 keep the family in the top byte of the magic
    const uint32_t topByte = aMagic >> 24;

    if( topByte >= 0x0F && topByte <= 0x12 && ( aMagic & 0x00FF0000 ) == 0 )
        return FMT_VER::V_PRE_V16;

    // Struct sizes depend on version, so we can't do anything useful with
    // unrecognized formats. Report the magic and ask the user to report it.
    THROW_IO_ERRORF( _( "Unknown Allegro file version %#010x (rev %d)" ), aMagic, majorVer - 3 );
}


std::unique_ptr<ALLEGRO::FILE_HEADER> HEADER_PARSER::ParseHeader()
{
    auto header = std::make_unique<ALLEGRO::FILE_HEADER>();
    const size_t headerStartPos = m_stream.Position();

    uint32_t fileMagic = m_stream.ReadU32();
    m_fmtVer = FormatFromMagic( fileMagic );

    header->m_Magic = fileMagic;

    header->m_Unknown1a = m_stream.ReadU32();
    header->m_FileRole = m_stream.ReadU32();
    header->m_Unknown1b = m_stream.ReadU32();
    header->m_WriterProgram = m_stream.ReadU32();

    header->m_ObjectCount = m_stream.ReadU32();

    header->m_UnknownMagic = m_stream.ReadU32();
    header->m_UnknownFlags = m_stream.ReadU32();

    ReadCond( m_stream, m_fmtVer, header->m_Unknown2_preV18 );

    ReadCond( m_stream, m_fmtVer, header->m_Unknown2a_V18 );
    ReadCond( m_stream, m_fmtVer, header->m_Unknown2b_V18 );
    ReadCond( m_stream, m_fmtVer, header->m_0x27_End_V18 );
    ReadCond( m_stream, m_fmtVer, header->m_Unknown2d_V18 );
    ReadCond( m_stream, m_fmtVer, header->m_Unknown2e_V18 );
    ReadCond( m_stream, m_fmtVer, header->m_StringCount_V18 );
    ReadCond( m_stream, m_fmtVer, header->m_Unknown2g_V18 );

    ReadCond( m_stream, m_fmtVer, header->m_Unknown2h_V18 );

    header->m_LL_0x04 = ReadLL( m_stream );
    header->m_LL_0x06 = ReadLL( m_stream );
    header->m_LL_0x0C = ReadLL( m_stream );
    header->m_LL_Shapes = ReadLL( m_stream );
    header->m_LL_0x14 = ReadLL( m_stream );
    header->m_LL_0x1B_Nets = ReadLL( m_stream );
    header->m_LL_0x1C = ReadLL( m_stream );
    header->m_LL_0x24_0x28 = ReadLL( m_stream );
    header->m_LL_Unknown1 = ReadLL( m_stream );
    header->m_LL_0x2B = ReadLL( m_stream );
    header->m_LL_0x03_0x30 = ReadLL( m_stream );
    header->m_LL_0x0A = ReadLL( m_stream );
    header->m_LL_0x1D_0x1E_0x1F = ReadLL( m_stream );
    header->m_LL_Unknown2 = ReadLL( m_stream );
    header->m_LL_0x38 = ReadLL( m_stream );
    header->m_LL_0x2C = ReadLL( m_stream );
    header->m_LL_0x0C_2 = ReadLL( m_stream );
    header->m_LL_Unknown3 = ReadLL( m_stream );

    header->m_LL_0x35 = ReadLL( m_stream );
    header->m_LL_0x36 = ReadLL( m_stream );
    header->m_LL_Unknown4 = ReadLL( m_stream );
    header->m_LL_Unknown5 = ReadLL( m_stream );
    header->m_LL_0x0A_2 = ReadLL( m_stream );

    ReadCond( m_stream, m_fmtVer, header->m_LL_0x03_2 );

    header->m_Unknown_LlTrailer = m_stream.ReadU32();

    ReadCond( m_stream, m_fmtVer, header->m_Unknown_V181 );

    // Quick check that the positions line up
    // (start of the m_AllegroVersion string is easy to find)
    if( m_fmtVer < FMT_VER::V_180 )
        wxASSERT( m_stream.Position() - headerStartPos == 0xF8 );
    else if( m_fmtVer < FMT_VER::V_181 )
        wxASSERT( m_stream.Position() - headerStartPos == 0x124 );
    else
        wxASSERT( m_stream.Position() - headerStartPos == 0x144 );

    m_stream.ReadBytes( header->m_AllegroVersion.data(), header->m_AllegroVersion.size() );
    header->m_Unknown4 = m_stream.ReadU32();
    header->m_MaxKey = m_stream.ReadU32();

    ReadCond( m_stream, m_fmtVer, header->m_Unknown5_preV18 );
    ReadCond( m_stream, m_fmtVer, header->m_Unknown5_V18 );

    {
        uint8_t units = m_stream.ReadU8();

        switch( units )
        {
        case BOARD_UNITS::MILS:
        case BOARD_UNITS::INCHES:
        case BOARD_UNITS::MILLIMETERS:
        case BOARD_UNITS::CENTIMETERS:
        case BOARD_UNITS::MICROMETERS:
            header->m_BoardUnits = static_cast<BOARD_UNITS>( units );
            break;

        default:
            THROW_IO_ERRORF( _( "Unknown board units %d" ), units );
        }

        m_stream.Skip( 3 );
    }

    header->m_Unknown6 = m_stream.ReadU32();

    ReadCond( m_stream, m_fmtVer, header->m_Unknown7 );
    ReadCond( m_stream, m_fmtVer, header->m_0x27_End_preV18 );

    header->m_Unknown8 = m_stream.ReadU32();

    ReadCond( m_stream, m_fmtVer, header->m_StringCount_preV18 );

    ReadArrayU32( m_stream, header->m_Unknown9 );

    header->m_Unknown10a = m_stream.ReadU32();
    header->m_Unknown10b = m_stream.ReadU32();
    header->m_Unknown10c = m_stream.ReadU32();

    header->m_UnitsDivisor = m_stream.ReadU32();

    m_stream.SkipU32( m_fmtVer >= FMT_VER::V_181 ? 102 : 110 );

    for( size_t i = 0; i < header->m_LayerMap.size(); ++i )
    {
        header->m_LayerMap[i].m_A = m_stream.ReadU32();
        header->m_LayerMap[i].m_LayerList0x2A = m_stream.ReadU32();
    }

    wxLogTrace( traceAllegroParser, wxT( "Parsed header: %d objects, %d strings" ), header->m_ObjectCount,
                header->GetStringsCount() );

    return header;
}


static void ReadStringMap( FILE_STREAM& stream, BRD_DB& aDb, uint32_t count )
{
    // Fixed file offset of the string table in Allegro board files.
    // As far as known, this is always a fixed value.
    static constexpr size_t STRING_TABLE_OFFSET = 0x1200;

    stream.Seek( STRING_TABLE_OFFSET );

    for( uint32_t i = 0; i < count; ++i )
    {
        uint32_t id = stream.ReadU32();
        wxString str = stream.ReadString( true );

        aDb.AddString( id, std::move( str ) );
    }
}


static LAYER_INFO ParseLayerInfo( FILE_STREAM& aStream )
{
    uint8_t classCode = aStream.ReadU8();
    uint8_t subclassCode = aStream.ReadU8();

    // Don't try to be clever and assign enums here - there are loads of them,
    // and we don't have a perfect map yet.
    return LAYER_INFO{
        .m_Class = classCode,
        .m_Subclass = subclassCode,
    };
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x01_ARC( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x01_ARC>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 1 );

    data.m_UnknownByte = aStream.ReadU8();
    data.m_SubType = aStream.ReadU8();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_Parent = aStream.ReadU32();
    data.m_Unknown1 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown6 );

    data.m_Width = aStream.ReadU32();

    data.m_StartX = aStream.ReadS32();
    data.m_StartY = aStream.ReadS32();
    data.m_EndX = aStream.ReadS32();
    data.m_EndY = aStream.ReadS32();

    data.m_CenterX = ReadAllegroFloat( aStream );
    data.m_CenterY = ReadAllegroFloat( aStream );
    data.m_Radius = ReadAllegroFloat( aStream );

    for( size_t i = 0; i < data.m_BoundingBoxCoords.size(); ++i )
    {
        data.m_BoundingBoxCoords[i] = aStream.ReadS32();
    }

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x03( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x03_FIELD>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 1 );

    data.m_Hdr1 = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    ReadCond( aStream, aVer, data.m_Unknown1 );

    data.m_SubType = aStream.ReadU8();
    data.m_Hdr2 = aStream.ReadU8();
    data.m_Size = aStream.ReadU16();

    ReadCond( aStream, aVer, data.m_Unknown2 );

    wxLogTrace( traceAllegroParserBlocks, wxT( "  Parsed block 0x03: subtype %#02x, size %d" ), data.m_SubType,
                data.m_Size );

    switch( data.m_SubType )
    {
    case 0x65:
        // Nothing for this one?
        break;
    case 0x64:
    case 0x66:
    case 0x67:
    case 0x6A:
    {
        data.m_Substruct = aStream.ReadU32();
        break;
    }
    case 0x69:
    {
        data.m_Substruct = std::array<uint32_t, 2>{
            aStream.ReadU32(),
            aStream.ReadU32(),
        };
        break;
    }
    case 0x68:
    case 0x6B:
    case 0x6D:
    case 0x6E:
    case 0x6F:
    case 0x71:
    case 0x73:
    case 0x78:
    {
        data.m_Substruct = aStream.ReadStringFixed( data.m_Size, true );
        break;
    }
    case 0x6C:
    {
        BLK_0x03_FIELD::SUB_0x6C sub;
        sub.m_NumEntries = aStream.ReadU32();

        if( sub.m_NumEntries > 1000000 )
        {
            THROW_IO_ERRORF( wxT( "Block 0x03 subtype 0x6C entry count %u exceeds limit at offset %#010zx" ),
                             sub.m_NumEntries, aStream.Position() );
        }

        sub.m_Entries.reserve( sub.m_NumEntries );
        for( uint32_t i = 0; i < sub.m_NumEntries; ++i )
        {
            sub.m_Entries.push_back( aStream.ReadU32() );
        }

        data.m_Substruct = std::move( sub );
        break;
    }
    case 0x70:
    case 0x74:
    {
        BLK_0x03_FIELD::SUB_0x70_0x74 sub;

        sub.m_X0 = aStream.ReadU16();
        sub.m_X1 = aStream.ReadU16();

        const size_t numEntries = ( sub.m_X1 + 4 * sub.m_X0 );
        sub.m_Entries.reserve( numEntries );
        for( size_t i = 0; i < numEntries; ++i )
        {
            sub.m_Entries.push_back( aStream.ReadU8() );
        }
        data.m_Substruct = std::move( sub );
        break;
    }
    case 0xF6:
    {
        BLK_0x03_FIELD::SUB_0xF6 sub;
        for( size_t i = 0; i < sub.m_Entries.size(); ++i )
        {
            sub.m_Entries[i] = aStream.ReadU32();
        }
        data.m_Substruct = std::move( sub );
        break;
    }
    default:
    {
        if( data.m_Size == 4 )
        {
            data.m_Substruct = aStream.ReadU32();
        }
        else if( data.m_Size == 8 )
        {
            std::array<uint32_t, 2> sub;
            sub[0] = aStream.ReadU32();
            sub[1] = aStream.ReadU32();
            data.m_Substruct = std::move( sub );
        }
        else
        {
            THROW_IO_ERRORF( wxT( "Unknown substruct type %#02x with size %d" ), data.m_SubType, data.m_Size );
        }
        break;
    }
    }

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x04_NET_ASSIGNMENT( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x04_NET_ASSIGNMENT>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_R = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_Net = aStream.ReadU32();
    data.m_ConnItem = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x05_TRACK( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x05_TRACK>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 1 );

    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_NetAssignment = aStream.ReadU32();
    data.m_UnknownPtr1 = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();
    data.m_Unknown3 = aStream.ReadU32();
    data.m_UnknownPtr2a = aStream.ReadU32();
    data.m_UnknownPtr2b = aStream.ReadU32();
    data.m_Unknown4 = aStream.ReadU32();
    data.m_UnknownPtr3a = aStream.ReadU32();
    data.m_UnknownPtr3b = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown5a );
    ReadCond( aStream, aVer, data.m_Unknown5b );

    data.m_FirstSegPtr = aStream.ReadU32();
    data.m_UnknownPtr5 = aStream.ReadU32();
    data.m_Unknown6 = aStream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x06( FILE_STREAM& stream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x06_COMPONENT>>( stream.Position() );

    auto& data = block->GetData();

    stream.Skip( 3 );

    data.m_Key = stream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = stream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_CompDeviceType = stream.ReadU32();
    data.m_SymbolName = stream.ReadU32();
    data.m_FirstInstPtr = stream.ReadU32();
    data.m_PtrFunctionSlot = stream.ReadU32();
    data.m_PtrPinNumber = stream.ReadU32();
    data.m_Fields = stream.ReadU32();

    ReadCond( stream, aVer, data.m_Unknown1 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x07( FILE_STREAM& stream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x07_COMPONENT_INST>>( stream.Position() );

    auto& data = block->GetData();

    stream.Skip( 3 );

    data.m_Key = stream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = stream.ReadU32();
    block->SetNext( data.m_Next );

    ReadCond( stream, aVer, data.m_UnknownPtr1 );
    ReadCond( stream, aVer, data.m_Unknown2 );
    ReadCond( stream, aVer, data.m_Unknown3 );

    data.m_FpInstPtr = stream.ReadU32();

    ReadCond( stream, aVer, data.m_Unknown4 );

    data.m_RefDesStrPtr = stream.ReadU32();
    data.m_FunctionInstPtr = stream.ReadU32();
    data.m_X03Ptr = stream.ReadU32();
    data.m_Unknown5 = stream.ReadU32();
    data.m_FirstPadPtr = stream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x08( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x08_PIN_NUMBER>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_R = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    ReadCond( aStream, aVer, data.m_Previous );
    ReadCond( aStream, aVer, data.m_StrPtr16x );

    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    ReadCond( aStream, aVer, data.m_StrPtr );

    data.m_PinNamePtr = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown1 );

    data.m_Ptr4 = aStream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x09( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x09_FILL_LINK>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 3 );

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    for( size_t i = 0; i < data.m_UnknownArray.size(); ++i )
    {
        data.m_UnknownArray[i] = aStream.ReadU32();
    }

    ReadCond( aStream, aVer, data.m_Unknown1 );

    data.m_UnknownPtr1 = aStream.ReadU32();
    data.m_UnknownPtr2 = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();
    data.m_UnknownPtr3 = aStream.ReadU32();
    data.m_UnknownPtr4 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown3 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x0A_DRC( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x0A_DRC>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_T = aStream.ReadU8();
    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_Unknown1 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown2 );

    for( size_t i = 0; i < data.m_Coords.size(); ++i )
    {
        data.m_Coords[i] = aStream.ReadS32();
    }

    ReadArrayU32( aStream, data.m_Unknown4 );
    ReadArrayU32( aStream, data.m_Unknown5 );

    ReadCond( aStream, aVer, data.m_Unknown6 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x0C( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x0C_PIN_DEF>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_T = aStream.ReadU8();
    data.m_Layer = ParseLayerInfo( aStream );

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    data.m_Unknown1 = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();

    // Older packed format
    ReadCond( aStream, aVer, data.m_Shape );
    ReadCond( aStream, aVer, data.m_DrillChar );
    ReadCond( aStream, aVer, data.m_UnknownPadding );

    // V17.2+
    ReadCond( aStream, aVer, data.m_Shape16x );
    ReadCond( aStream, aVer, data.m_DrillChars );
    ReadCond( aStream, aVer, data.m_Unknown_16x );

    data.m_Unknown4 = aStream.ReadU32();
    ReadCond( aStream, aVer, data.m_Unknown5 );

    for( size_t i = 0; i < data.m_Coords.size(); ++i )
    {
        data.m_Coords[i] = aStream.ReadS32();
    }

    for( size_t i = 0; i < data.m_Size.size(); ++i )
    {
        data.m_Size[i] = aStream.ReadS32();
    }

    data.m_GroupPtr = aStream.ReadU32();
    data.m_Unknown6 = aStream.ReadU32();
    data.m_Unknown7 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown8 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x0D_PAD( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x0D_PAD>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 3 );

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_NameStrId = aStream.ReadU32();
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    ReadCond( aStream, aVer, data.m_Unknown1 );

    data.m_CoordsX = aStream.ReadS32();
    data.m_CoordsY = aStream.ReadS32();

    data.m_PadStack = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown3 );

    data.m_Flags = aStream.ReadU32();
    data.m_Rotation = aStream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x0E( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x0E_RECT>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_T = aStream.ReadU8();
    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_FpPtr = aStream.ReadU32();

    data.m_Unknown1 = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();
    data.m_Unknown3 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown4 );
    ReadCond( aStream, aVer, data.m_Unknown5 );

    for( size_t i = 0; i < data.m_Coords.size(); ++i )
    {
        data.m_Coords[i] = aStream.ReadS32();
    }

    for( size_t i = 0; i < data.m_UnknownArr.size(); ++i )
    {
        data.m_UnknownArr[i] = aStream.ReadU32();
    }

    data.m_Rotation = aStream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x0F( FILE_STREAM& stream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x0F_FUNCTION_SLOT>>( stream.Position() );

    auto& data = block->GetData();

    stream.Skip( 3 );

    data.m_Key = stream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_SlotNameStrId = stream.ReadU32();

    ReadCond( stream, aVer, data.m_Unknown1 );

    ReadCond( stream, aVer, data.m_CompDeviceType );
    ReadCond( stream, aVer, data.m_CompDeviceTypeStrId );

    data.m_Next = stream.ReadU32();
    block->SetNext( data.m_Next );

    ReadCond( stream, aVer, data.m_ParentComponentPtr );

    data.m_PinNamePtr = stream.ReadU32();
    data.m_Unknown2 = stream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x10( FILE_STREAM& stream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x10_FUNCTION_INST>>( stream.Position() );

    auto& data = block->GetData();

    stream.Skip( 3 );

    data.m_Key = stream.ReadU32();
    block->SetKey( data.m_Key );

    ReadCond( stream, aVer, data.m_Next );
    block->SetNext( data.m_Next.value_or( 0 ) );

    data.m_ComponentInstPtr = stream.ReadU32();
    ReadCond( stream, aVer, data.m_Unknown1 );

    data.m_FirstPinInstance16x = stream.ReadU32();
    data.m_FirstPinInstance = stream.ReadU32();

    data.m_FunctionName = stream.ReadU32();
    data.m_Slots = stream.ReadU32();
    data.m_Fields = stream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x11( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x11_PIN_NAME>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_R = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_PinNameStrPtr = aStream.ReadU32();
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_PinNumberPtr = aStream.ReadU32();
    data.m_Unknown1 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown2 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x12( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x12_PIN_INST>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_R = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_PtrPinName = aStream.ReadU32();
    data.m_PtrPad = aStream.ReadU32();
    data.m_Unknown1 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown2 );
    ReadCond( aStream, aVer, data.m_Unknown3 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x14( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x14_GRAPHIC>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_Parent = aStream.ReadU32();
    data.m_Flags = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown2 );

    data.m_SegmentPtr = aStream.ReadU32();
    data.m_Ptr0x03 = aStream.ReadU32();
    data.m_Ptr0x26 = aStream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x15_16_17_SEGMENT( FILE_STREAM& aStream, FMT_VER aVer, uint8_t aType )
{
    auto block = std::make_unique<BLOCK<BLK_0x15_16_17_SEGMENT>>( aType, aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 3 );

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_Parent = aStream.ReadU32();
    data.m_Flags = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown2 );

    data.m_Width = aStream.ReadU32();

    data.m_StartX = aStream.ReadS32();
    data.m_StartY = aStream.ReadS32();
    data.m_EndX = aStream.ReadS32();
    data.m_EndY = aStream.ReadS32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x1A( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x1A_UNKNOWN>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_T2 = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    ReadArrayU32( aStream, data.m_UnknownArray );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x1B_NET( FILE_STREAM& stream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x1B_NET>>( stream.Position() );

    auto& data = block->GetData();

    stream.Skip( 3 );

    data.m_Key = stream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = stream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_NetName = stream.ReadU32();
    data.m_Unknown1 = stream.ReadU32();

    ReadCond( stream, aVer, data.m_Unknown2 );

    data.m_Type = stream.ReadU32();
    data.m_Assignment = stream.ReadU32();
    data.m_Ratline = stream.ReadU32();
    data.m_FieldsPtr = stream.ReadU32();
    data.m_MatchGroupPtr = stream.ReadU32();
    data.m_ModelPtr = stream.ReadU32();
    data.m_UnknownPtr4 = stream.ReadU32();
    data.m_UnknownPtr5 = stream.ReadU32();
    data.m_UnknownPtr6 = stream.ReadU32();

    return block;
}


static PAD_TYPE decodePadType( uint8_t aVal )
{
    // clang-format off
    switch( (aVal & 0xF0) )
    {
    case 0x00:
        return PAD_TYPE::THROUGH_VIA;
    case 0x10:
        return PAD_TYPE::VIA;
        break;
    case 0x20:
    case 0xa0: // Unclear what the difference is
        return PAD_TYPE::SMD_PIN;
    case 0x30:
        return PAD_TYPE::SLOT;
        break;
    case 0x80:
        return PAD_TYPE::NPTH;
        break;
    default:
        THROW_IO_ERRORF( wxT( "Unknown padstack type 0x%x" ), aVal );
        break;
    }
};


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x1C_PADSTACK( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x1C_PADSTACK>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_UnknownByte1 = aStream.ReadU8();
    data.m_N = aStream.ReadU8();
    data.m_StartLayer = aStream.ReadU8();

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_PadStr = aStream.ReadU32();

    if( aVer < FMT_VER::V_172 )
    {
        BLK_0x1C_PADSTACK::HEADER_v16x& hdr = data.m_Header.emplace<BLK_0x1C_PADSTACK::HEADER_v16x>();

        hdr.m_DrillSize = aStream.ReadU32();
        hdr.m_UnknownStr = aStream.ReadU32();
        hdr.m_DrillMarkSizeX = aStream.ReadU32();
        hdr.m_DrillMarkSizeY = aStream.ReadU32();
        hdr.m_DrillOffsetX = aStream.ReadU32();
        hdr.m_DrillOffsetY = aStream.ReadU32();

        hdr.m_DrillMarkShape = aStream.ReadU8();
        hdr.m_Flags = aStream.ReadU8();
        hdr.m_DrillChar = aStream.ReadU8();
        hdr.m_D = aStream.ReadU8();
        hdr.m_Unknown_1 = aStream.ReadU16();

        hdr.m_ArrayNX = aStream.ReadU16();
        hdr.m_ArrayNY = aStream.ReadU16();

        hdr.m_LayerCount = aStream.ReadU16();
        hdr.m_ClearanceX = aStream.ReadU32();
        hdr.m_ClearanceY = aStream.ReadU32();
        hdr.m_TolerancePos = aStream.ReadU32();
        hdr.m_ToleranceNeg = aStream.ReadU32();

        hdr.m_Unknown_2 = aStream.ReadU32();
        hdr.m_SlotX = aStream.ReadU32();
        hdr.m_SlotY = aStream.ReadU32();
        hdr.m_Unknown_3 = aStream.ReadU32();

        ReadCond( aStream, aVer, hdr.m_Unknown_4 );
    }
    else
    {
        BLK_0x1C_PADSTACK::HEADER_v17x& hdr = data.m_Header.emplace<BLK_0x1C_PADSTACK::HEADER_v17x>();

        hdr.m_UnknownStr = aStream.ReadU32();
        hdr.m_Unknown1 = aStream.ReadU32();
        hdr.m_Unknown2 = aStream.ReadU32();

        uint8_t padTypeAndA = aStream.ReadU8();
        hdr.m_PadType = decodePadType( padTypeAndA );
        hdr.m_A = ( padTypeAndA & 0x0F );

        hdr.m_B = aStream.ReadU8();
        hdr.m_Flags = aStream.ReadU8();
        hdr.m_D = aStream.ReadU8();

        hdr.m_unknown3 = aStream.ReadU32();
        hdr.m_Unknown4 = aStream.ReadU32();
        hdr.m_ArrayNX = aStream.ReadU16();
        hdr.m_ArrayNY = aStream.ReadU16();
        hdr.m_LayerCount = aStream.ReadU16();
        hdr.m_Unknown5 = aStream.ReadU16();

        hdr.m_ClearanceX = aStream.ReadU32();
        hdr.m_ClearanceY = aStream.ReadU32();

        hdr.m_Unknown6a = aStream.ReadU32();
        hdr.m_Unknown6b = aStream.ReadU32();

        hdr.m_DrillSize = aStream.ReadU32();
        hdr.m_TolerancePos = aStream.ReadU32();
        hdr.m_ToleranceNeg = aStream.ReadU32();

        hdr.m_SlotX = aStream.ReadU32();
        hdr.m_SlotY = aStream.ReadU32();

        hdr.m_ToleranceTravelPos = aStream.ReadU32();
        hdr.m_ToleranceTravelNeg = aStream.ReadU32();

        hdr.m_DrillMarkSizeX = aStream.ReadU32();
        hdr.m_DrillMarkSizeY = aStream.ReadU32();
        hdr.m_DrillMarkShape = aStream.ReadU32();
        hdr.m_DrillChars = aStream.ReadU32();

        ReadArrayU32( aStream, hdr.m_UnknownArr3 );

        ReadCond( aStream, aVer, hdr.m_UnknownArr_v180 );
    }

    // Chekc the layer count isn't massive - malformed files could make this huge
    static const uint16_t MAX_LAYER_COUNT = 256;
    if( data.GetLayerCount() > MAX_LAYER_COUNT )
        throw std::runtime_error( "Layer count exceeds maximum of " + std::to_string( MAX_LAYER_COUNT ) );

    // Work out how many fixed slots we have
    if( aVer < FMT_VER::V_165 )
        data.m_NumFixedCompEntries = 10;
    else if( aVer < FMT_VER::V_172 )
        data.m_NumFixedCompEntries = 11;
    else
        data.m_NumFixedCompEntries = 21;

    // ...and how many per-layer slots
    data.m_NumCompsPerLayer = aVer < FMT_VER::V_172 ? 3 : 4;

    const size_t nComps = data.m_NumFixedCompEntries + ( data.GetLayerCount() * data.m_NumCompsPerLayer );

    data.m_Components.reserve( nComps );
    for( size_t i = 0; i < nComps; ++i )
    {
        PADSTACK_COMPONENT& comp = data.m_Components.emplace_back();

        comp.m_Type = aStream.ReadU8();

        comp.m_UnknownByte1 = aStream.ReadU8();
        comp.m_UnknownByte2 = aStream.ReadU8();
        comp.m_UnknownByte3 = aStream.ReadU8();

        ReadCond( aStream, aVer, comp.m_Unknown1 );

        comp.m_W = aStream.ReadS32();
        comp.m_H = aStream.ReadS32();

        ReadCond( aStream, aVer, comp.m_Z1 );

        comp.m_OffsetX = aStream.ReadS32();
        comp.m_OffsetY = aStream.ReadS32();

        if( aVer >= FMT_VER::V_172 )
        {
            comp.m_Z2 = aStream.ReadU32();
            comp.m_ShapePtr = aStream.ReadU32();
        }
        else
        {
            comp.m_ShapePtr = aStream.ReadU32();

            if(i < nComps - 1)
                comp.m_Z2 = aStream.ReadU32();
        }
    }

    {
        const size_t nElems = data.m_N * ( ( aVer < FMT_VER::V_172 ) ? 8 : 10 );

        data.m_UnknownArrN.reserve( nElems );
        for( size_t i = 0; i < nElems; ++i )
        {
            data.m_UnknownArrN.push_back( aStream.ReadU32() );
        }
    }

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x1D( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x1D_CONSTRAINT_SET>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 3 );

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_NameStrKey = aStream.ReadU32();
    data.m_FieldPtr = aStream.ReadU32();

    data.m_SizeA = aStream.ReadU16();
    data.m_SizeB = aStream.ReadU16();

    data.m_DataB.resize( data.m_SizeB );

    // This version stores 12 values per copper layer where later ones store 14
    const size_t layerRecordSize = aVer == FMT_VER::V_161 ? 48 : sizeof( data.m_DataB[0] );

    for( auto& item : data.m_DataB )
    {
        item.fill( 0 );
        aStream.ReadBytes( item.data(), layerRecordSize );
    }

    data.m_DataA.resize( data.m_SizeA );

    for( auto& item : data.m_DataA )
        aStream.ReadBytes( item.data(), item.size() );

    ReadCond( aStream, aVer, data.m_Unknown4 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x1E( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x1E_SI_MODEL>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_T2 = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    ReadCond( aStream, aVer, data.m_Unknown2 );
    ReadCond( aStream, aVer, data.m_Unknown3 );

    data.m_StrPtr = aStream.ReadU32();
    data.m_Size = aStream.ReadU32();

    data.m_String = aStream.ReadStringFixed( data.m_Size, true );

    ReadCond( aStream, aVer, data.m_Unknown4 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x1F( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x1F_PADSTACK_DIM>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 3 );

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_Unknown2 = aStream.ReadU32();
    data.m_Unknown3 = aStream.ReadU32();
    data.m_Unknown4 = aStream.ReadU32();
    data.m_Unknown5 = aStream.ReadU16();

    data.m_Size = aStream.ReadU16();

    size_t substructSize = 0;
    if( aVer >= FMT_VER::V_175 )
        substructSize = data.m_Size * 384 + 8;
    else if( aVer >= FMT_VER::V_172 )
        substructSize = data.m_Size * 280 + 8;
    else if( aVer >= FMT_VER::V_162 )
        substructSize = data.m_Size * 280 + 4;
    else
        substructSize = data.m_Size * 240 + 4;

    data.m_Substruct.resize( substructSize );
    aStream.ReadBytes( data.m_Substruct.data(), substructSize );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x20( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x20_HATCH>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_R = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    data.m_FirstSegmentPtr = aStream.ReadU32();
    data.m_LineWidth = aStream.ReadU32();
    data.m_Spacing = aStream.ReadU32();
    data.m_Unknown1 = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();
    data.m_Unknown3 = aStream.ReadU32();
    data.m_Angle = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_UnknownArray2 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x21( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x21_BLOB>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_R = aStream.ReadU16();

    data.m_Size = aStream.ReadU32();

    if( data.m_Size < 12 )
    {
        THROW_IO_ERRORF( wxT( "Block 0x21 size %u too small (minimum 12) at offset %#010zx" ),
                         data.m_Size, aStream.Position() );
    }

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    const size_t nBytes = data.m_Size - 12;
    data.m_Data.resize( nBytes );
    aStream.ReadBytes( data.m_Data.data(), nBytes );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x22( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x22_UNKNOWN>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_T2 = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    ReadCond( aStream, aVer, data.m_Unknown1 );

    ReadArrayU32( aStream, data.m_UnknownArray );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x23_RATLINE( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x23_RATLINE>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    ReadArrayU32( aStream, data.m_Flags );

    data.m_Ptr1 = aStream.ReadU32();
    data.m_Ptr2 = aStream.ReadU32();
    data.m_Ptr3 = aStream.ReadU32();

    for( size_t i = 0; i < data.m_Coords.size(); ++i )
    {
        data.m_Coords[i] = aStream.ReadS32();
    }

    ReadArrayU32( aStream, data.m_Unknown1 );

    ReadCond( aStream, aVer, data.m_Unknown2 );
    ReadCond( aStream, aVer, data.m_Unknown3 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x24_RECT( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x24_RECT>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_Parent = aStream.ReadU32();
    data.m_Unknown1 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown2 );

    for( size_t i = 0; i < data.m_Coords.size(); ++i )
    {
        data.m_Coords[i] = aStream.ReadS32();
    }

    data.m_Ptr2 = aStream.ReadU32();

    data.m_Unknown3 = aStream.ReadU32();
    data.m_Unknown4 = aStream.ReadU32();
    data.m_Rotation = aStream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x26( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x26_MATCH_GROUP>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_R = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_MemberPtr = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown1 );

    data.m_GroupPtr = aStream.ReadU32();
    data.m_ConstPtr = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown2 );

    return block;
}


/**
 * Parse the 0x27 constraint-manager cross-reference block.
 *
 * @param aEndOff one past the last byte of the block, or zero when the file records no end
 *                for it. In that case the block occupies the rest of the file.
 */
static std::unique_ptr<BLOCK_BASE> ParseBlock_0x27( FILE_STREAM& aStream, FMT_VER aVer, size_t aEndOff )
{
    auto block = std::make_unique<BLOCK<BLK_0x27_CSTRMGR_XREF>>( aStream.Position() );

    auto& data = block->GetData();

    size_t totalBytes = 0;

    if( aEndOff == 0 )
    {
        // We take the rest of the file as the block content.
        totalBytes = aStream.Size() - aStream.Position();
    }
    else
    {
        if( aEndOff - 1 > aStream.Size() )
        {
            THROW_IO_ERRORF( wxT( "Block 0x27 end offset %#010zx is past the end of the file at %#010zx" ),
                             aEndOff, aStream.Size() );
        }

        totalBytes = aEndOff - 1 - aStream.Position();
    }

    // The blob starts with 3 bytes of padding, then uint32 LE values
    constexpr size_t kPadding = 3;

    if( totalBytes <= kPadding )
    {
        aStream.Skip( totalBytes );
        return block;
    }

    aStream.Skip( kPadding );

    const size_t payloadBytes = totalBytes - kPadding;
    const size_t numValues = payloadBytes / 4;
    const size_t remainder = payloadBytes % 4;

    // A zero word (apparently) separates sections of the table.
    // Until we work out the exact structure, we simply collect all non-zero references
    // in order.
    for( size_t i = 0; i < numValues; i++ )
    {
        const uint32_t ref = aStream.ReadU32();

        if( ref != 0 )
            data.m_Refs.push_back( ref );
    }

    if( remainder > 0 )
        aStream.Skip( remainder );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x28_SHAPE( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x28_SHAPE>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_ParentPtr = aStream.ReadU32();
    data.m_Unknown1 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown2 );
    ReadCond( aStream, aVer, data.m_Unknown3 );

    data.m_Ptr2 = aStream.ReadU32();
    data.m_Ptr3 = aStream.ReadU32();
    data.m_FirstKeepoutPtr = aStream.ReadU32();
    data.m_FirstSegmentPtr = aStream.ReadU32();
    data.m_HatchPtr = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Flags );

    data.m_FieldPtr = aStream.ReadU32();
    data.m_TablePtr = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_UnusedZero );

    for( size_t i = 0; i < data.m_Coords.size(); ++i )
    {
        data.m_Coords[i] = aStream.ReadS32();
    }

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x29_PIN( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x29_PIN>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_T = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    data.m_Ptr1 = aStream.ReadU32();
    data.m_Ptr2 = aStream.ReadU32();

    data.m_Null = aStream.ReadU32();

    data.m_Ptr3 = aStream.ReadU32();

    data.m_Coord1 = aStream.ReadS32();
    data.m_Coord2 = aStream.ReadS32();

    data.m_PtrPadstack = aStream.ReadU32();

    data.m_Unknown1 = aStream.ReadU32();

    data.m_PtrX30 = aStream.ReadU32();

    data.m_Unknown2 = aStream.ReadU32();
    data.m_Unknown3 = aStream.ReadU32();
    data.m_Unknown4 = aStream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x2A( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x2A_LAYER_LIST>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 1 );

    data.m_NumEntries = aStream.ReadU16();

    ReadCond( aStream, aVer, data.m_Unknown );

    if( data.m_NonRefEntries.exists( aVer ) )
    {
        data.m_NonRefEntries = std::vector<BLK_0x2A_LAYER_LIST::NONREF_ENTRY>();
        data.m_NonRefEntries->reserve( data.m_NumEntries );
        for( size_t i = 0; i < data.m_NumEntries; ++i )
        {
            BLK_0x2A_LAYER_LIST::NONREF_ENTRY& entry = data.m_NonRefEntries->emplace_back();

            entry.m_Name = aStream.ReadStringFixed( 32, true );
            entry.m_Properties = aStream.ReadU32();
        }
    }
    else
    {
        data.m_RefEntries = std::vector<BLK_0x2A_LAYER_LIST::REF_ENTRY>();
        data.m_RefEntries->reserve( data.m_NumEntries );
        for( size_t i = 0; i < data.m_NumEntries; ++i )
        {
            BLK_0x2A_LAYER_LIST::REF_ENTRY& entry = data.m_RefEntries->emplace_back();

            entry.mLayerNameId = aStream.ReadU32();
            entry.m_Properties = aStream.ReadU32();
            entry.m_Unknown = aStream.ReadU32();
        }
    }

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x2B( FILE_STREAM& stream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x2B_FOOTPRINT_DEF>>( stream.Position() );

    auto& data = block->GetData();

    stream.Skip( 3 );

    data.m_Key = stream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_FpStrRef = stream.ReadU32();
    data.m_Unknown1 = stream.ReadU32();
    ReadArrayU32( stream, data.m_Coords );
    data.m_Next = stream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_FirstInstPtr = stream.ReadU32();
    data.m_UnknownPtr3 = stream.ReadU32();
    data.m_UnknownPtr4 = stream.ReadU32();
    data.m_UnknownPtr5 = stream.ReadU32();
    data.m_FieldsPtr = stream.ReadU32();
    data.m_UnknownPtr6 = stream.ReadU32();
    data.m_UnknownPtr7 = stream.ReadU32();
    data.m_UnknownPtr8 = stream.ReadU32();

    ReadCond( stream, aVer, data.m_Unknown2 );
    ReadCond( stream, aVer, data.m_Unknown3 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x2C_TABLE( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x2C_TABLE>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_SubType = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    ReadCond( aStream, aVer, data.m_Unknown1 );
    ReadCond( aStream, aVer, data.m_Unknown2 );
    ReadCond( aStream, aVer, data.m_Unknown3 );

    data.m_StringPtr = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown4 );

    data.m_Ptr1 = aStream.ReadU32();
    data.m_Ptr2 = aStream.ReadU32();
    data.m_Ptr3 = aStream.ReadU32();

    data.m_Flags = aStream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x2D( FILE_STREAM& stream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x2D_FOOTPRINT_INST>>( stream.Position() );

    auto& data = block->GetData();

    data.m_UnknownByte1 = stream.ReadU8();
    data.m_Layer = stream.ReadU8();
    data.m_UnknownByte2 = stream.ReadU8();

    data.m_Key = stream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = stream.ReadU32();
    block->SetNext( data.m_Next );

    ReadCond( stream, aVer, data.m_Unknown1 );

    ReadCond( stream, aVer, data.m_InstRef16x );

    data.m_Unknown2 = stream.ReadU16();
    data.m_Unknown3 = stream.ReadU16();

    ReadCond( stream, aVer, data.m_Unknown4 );

    data.m_Flags = stream.ReadU32();

    data.m_Rotation = stream.ReadU32();
    data.m_CoordX = stream.ReadS32();
    data.m_CoordY = stream.ReadS32();

    ReadCond( stream, aVer, data.m_InstRef );

    data.m_GraphicPtr = stream.ReadU32();
    data.m_FirstPadPtr = stream.ReadU32();
    data.m_TextPtr = stream.ReadU32();

    data.m_AssemblyPtr = stream.ReadU32();
    data.m_AreasPtr = stream.ReadU32();
    data.m_UnknownPtr1 = stream.ReadU32();
    data.m_UnknownPtr2 = stream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x2E( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x2E_CONNECTION>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_T2 = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_NetAssignment = aStream.ReadU32();
    data.m_Unknown1 = aStream.ReadU32();
    data.m_CoordX = aStream.ReadU32();
    data.m_CoordY = aStream.ReadU32();
    data.m_Connection = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown3 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x2F( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x2F_UNKNOWN>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_T2 = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    ReadArrayU32( aStream, data.m_UnknownArray );

    return block;
}


static BLK_0x30_STR_WRAPPER::TEXT_PROPERTIES ParseTextProps( FILE_STREAM& aStream )
{
    BLK_0x30_STR_WRAPPER::TEXT_PROPERTIES props;

    props.m_Key = aStream.ReadU8();
    props.m_Flags = aStream.ReadU8();

    uint8_t alignment = aStream.ReadU8();
    switch( alignment )
    {
    case 0x01: props.m_Alignment = BLK_0x30_STR_WRAPPER::TEXT_ALIGNMENT::LEFT; break;
    case 0x02: props.m_Alignment = BLK_0x30_STR_WRAPPER::TEXT_ALIGNMENT::RIGHT; break;
    case 0x03: props.m_Alignment = BLK_0x30_STR_WRAPPER::TEXT_ALIGNMENT::CENTER; break;
    case 0x1a:
    default:
        props.m_Alignment = BLK_0x30_STR_WRAPPER::TEXT_ALIGNMENT::UNKNOWN;
        // THROW_IO_ERROR( wxString::Format( "Unknown text alignment value: %#02x", alignment ) );
    }

    uint8_t reversal = aStream.ReadU8();
    switch( reversal )
    {
    case 0x00: props.m_Reversal = BLK_0x30_STR_WRAPPER::TEXT_REVERSAL::STRAIGHT; break;
    case 0x01: props.m_Reversal = BLK_0x30_STR_WRAPPER::TEXT_REVERSAL::REVERSED; break;
    case 0x03: props.m_Reversal = BLK_0x30_STR_WRAPPER::TEXT_REVERSAL::REVERSED_3; break;
    case 0x0c:
    default:
        props.m_Reversal = BLK_0x30_STR_WRAPPER::TEXT_REVERSAL::UNKNOWN;
        //THROW_IO_ERROR( wxString::Format( "Unknown text reversal value: %#02x", reversal ) );
    }
    return props;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x30_STR_WRAPPER( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x30_STR_WRAPPER>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    ReadCond( aStream, aVer, data.m_Unknown1 );
    ReadCond( aStream, aVer, data.m_Unknown2 );

    if( data.m_Font.exists( aVer ) )
    {
        data.m_Font = ParseTextProps( aStream );
    }

    ReadCond( aStream, aVer, data.m_Ptr1 );
    ReadCond( aStream, aVer, data.m_Unknown3 );

    data.m_StrGraphicPtr = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_PtrGroup_17x );
    ReadCond( aStream, aVer, data.m_Unknown4 );

    if( data.m_Font16x.exists( aVer ) )
    {
        data.m_Font16x = ParseTextProps( aStream );
    }

    ReadCond( aStream, aVer, data.m_Ptr2 );

    data.m_CoordsX = aStream.ReadU32();
    data.m_CoordsY = aStream.ReadU32();

    data.m_Unknown5 = aStream.ReadU32();
    data.m_Rotation = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_PtrGroup_16x );
    ReadCond( aStream, aVer, data.m_Ptr0x3E_V181 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x31_SGRAPHIC( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x31_SGRAPHIC>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_T = aStream.ReadU8();

    {
        const uint16_t layer = aStream.ReadU16();

        switch( layer )
        {
        case 0xF001: data.m_Layer = BLK_0x31_SGRAPHIC::STRING_LAYER::BOT_TEXT; break;
        case 0xF101: data.m_Layer = BLK_0x31_SGRAPHIC::STRING_LAYER::TOP_TEXT; break;
        case 0xF609: data.m_Layer = BLK_0x31_SGRAPHIC::STRING_LAYER::BOT_PIN; break;
        case 0xF709: data.m_Layer = BLK_0x31_SGRAPHIC::STRING_LAYER::TOP_PIN; break;
        case 0xF801: data.m_Layer = BLK_0x31_SGRAPHIC::STRING_LAYER::TOP_PIN_LABEL; break;
        case 0xFA0D: data.m_Layer = BLK_0x31_SGRAPHIC::STRING_LAYER::BOT_REFDES; break;
        case 0xFB0D: data.m_Layer = BLK_0x31_SGRAPHIC::STRING_LAYER::TOP_REFDES; break;
        default: data.m_Layer = BLK_0x31_SGRAPHIC::STRING_LAYER::UNKNOWN; break;
        }
    }

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_StrGraphicWrapperPtr = aStream.ReadU32();

    data.m_CoordsX = aStream.ReadU32();
    data.m_CoordsY = aStream.ReadU32();

    data.m_Unknown = aStream.ReadU16();
    data.m_Len = aStream.ReadU16();

    ReadCond( aStream, aVer, data.m_Un2 );

    data.m_Value = aStream.ReadStringFixed( data.m_Len, true );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x32_PLACED_PAD( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x32_PLACED_PAD>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_Type = aStream.ReadU8();
    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_NetPtr = aStream.ReadU32();
    data.m_Flags = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Prev );

    data.m_NextInFp = aStream.ReadU32();
    data.m_ParentFp = aStream.ReadU32();
    data.m_Track = aStream.ReadU32();
    data.m_PadPtr = aStream.ReadU32();
    data.m_PinInstance = aStream.ReadU32();
    data.m_Ratline = aStream.ReadU32();
    data.m_PtrPinNumber = aStream.ReadU32();
    data.m_NextInCompInst = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_ComponentInst );

    data.m_NameText = aStream.ReadU32();
    data.m_Ptr11 = aStream.ReadU32();

    for( size_t i = 0; i < data.m_Coords.size(); ++i )
    {
        data.m_Coords[i] = aStream.ReadS32();
    }

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x33_VIA( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x33_VIA>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 1 );

    data.m_LayerInfo = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_NetPtr = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown3 );

    data.m_UnknownPtr1 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_UnknownPtr2 );

    data.m_CoordsX = aStream.ReadS32();
    data.m_CoordsY = aStream.ReadS32();

    data.m_Connection = aStream.ReadU32();
    data.m_Padstack = aStream.ReadU32();
    data.m_UnknownPtr5 = aStream.ReadU32();
    data.m_UnknownPtr6 = aStream.ReadU32();

    data.m_Unknown4 = aStream.ReadU32();
    data.m_Unknown5 = aStream.ReadU32();

    for( size_t i = 0; i < data.m_BoundingBoxCoords.size(); ++i )
    {
        data.m_BoundingBoxCoords[i] = aStream.ReadS32();
    }

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x34_KEEPOUT( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x34_KEEPOUT>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_T = aStream.ReadU8();
    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_Ptr1 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown1 );

    data.m_Flags = aStream.ReadU32();
    data.m_FirstSegmentPtr = aStream.ReadU32();
    data.m_Ptr3 = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x35( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x35_FILE_REF>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_T2 = aStream.ReadU8();
    data.m_T3 = aStream.ReadU16();

    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    data.m_Unknown1 = aStream.ReadU32();

    aStream.ReadBytes( data.m_LogFile.data(), data.m_LogFile.size() );

    data.m_Unknown2 = aStream.ReadU32();

    aStream.ReadBytes( data.m_UnusedFile.data(), data.m_UnusedFile.size() );
    aStream.ReadBytes( data.m_EclReportFile.data(), data.m_EclReportFile.size() );
    aStream.ReadBytes( data.m_EclLogFile.data(), data.m_EclLogFile.size() );

    data.m_Unknown3 = aStream.ReadU32();

    aStream.ReadBytes( data.m_Version.data(), data.m_Version.size() );

    data.m_Unknown4 = aStream.ReadU32();
    data.m_Unknown5 = aStream.ReadU32();
    data.m_Unknown6 = aStream.ReadU32();

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x36( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x36_DEF_TABLE>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 1 );

    data.m_Code = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );

    ReadCond( aStream, aVer, data.m_Unknown1 );

    data.m_NumItems = aStream.ReadU32();
    data.m_Count = aStream.ReadU32();
    data.m_LastIdx = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown3 );

    if( data.m_NumItems > 1000000 )
    {
        THROW_IO_ERRORF( wxT( "Block 0x36 item count %u exceeds limit at offset %#010zx" ),
                         data.m_NumItems,
                         aStream.Position() );
    }

    if( data.m_Count > data.m_NumItems )
    {
        THROW_IO_ERRORF( wxT( "Block 0x36 filled count %u exceeds capacity %u at offset %#010zx" ),
                         data.m_Count,
                         data.m_NumItems,
                         aStream.Position() );
    }

    // Each block has m_NumItems slots but only the first m_Count are populated; the rest are
    // zeroes. Iterate all slots to stride across them correctly, but only keep the
    // actual existing items.
    data.m_Items.reserve( data.m_Count );
    for( uint32_t i = 0; i < data.m_NumItems; ++i )
    {
        const bool keep = i < data.m_Count;

        switch( data.m_Code )
        {
        case 0x02:
        {
            BLK_0x36_DEF_TABLE::X02 item;

            item.m_String = aStream.ReadStringFixed( 32, true );
            ReadArrayU32( aStream, item.m_Xs );
            ReadCond( aStream, aVer, item.m_Ys );
            ReadCond( aStream, aVer, item.m_Zs );

            if( keep )
                data.m_Items.emplace_back( std::move( item ) );
            break;
        }
        case 0x03:
        {
            BLK_0x36_DEF_TABLE::X03 item;
            if( aVer >= FMT_VER::V_172 )
                item.m_Str = aStream.ReadStringFixed( 64, true );
            else
                item.m_Str16x = aStream.ReadStringFixed( 32, true );

            ReadCond( aStream, aVer, item.m_Unknown1 );

            if( keep )
                data.m_Items.emplace_back( std::move( item ) );
            break;
        }
        case 0x05:
        {
            BLK_0x36_DEF_TABLE::X05 item;

            aStream.ReadBytes( item.m_Unknown.data(), item.m_Unknown.size() );
            ReadCond( aStream, aVer, item.m_Unknown2 );

            if( keep )
                data.m_Items.emplace_back( std::move( item ) );
            break;
        }
        case 0x06:
        {
            BLK_0x36_DEF_TABLE::X06 item;

            item.m_N = aStream.ReadU16();
            item.m_R = aStream.ReadU8();
            item.m_S = aStream.ReadU8();
            item.m_Unknown1 = aStream.ReadU32();

            ReadCond( aStream, aVer, item.m_Unknown2 );

            if( keep )
                data.m_Items.emplace_back( std::move( item ) );
            break;
        }
        case 0x08:
        {
            BLK_0x36_DEF_TABLE::FontDef_X08 item;

            item.m_A = aStream.ReadU32();
            item.m_B = aStream.ReadU32();
            item.m_CharHeight = aStream.ReadU32();
            item.m_CharWidth = aStream.ReadU32();

            ReadCond( aStream, aVer, item.m_Unknown2 );

            item.m_CharacterSpace = aStream.ReadU32();
            item.m_LineSpace = aStream.ReadU32();
            item.m_Unknown3 = aStream.ReadU32();
            item.m_StrokeWidth = aStream.ReadU32();

            ReadCond( aStream, aVer, item.m_Ys );

            if( keep )
                data.m_Items.emplace_back( std::move( item ) );
            break;
        }
        case 0x0B:
        {
            BLK_0x36_DEF_TABLE::X0B item;
            aStream.ReadBytes( item.m_Unknown.data(), item.m_Unknown.size() );
            if( keep )
                data.m_Items.emplace_back( std::move( item ) );
            break;
        }
        case 0x0C:
        {
            BLK_0x36_DEF_TABLE::X0C item;
            aStream.ReadBytes( item.m_Unknown.data(), item.m_Unknown.size() );
            if( keep )
                data.m_Items.emplace_back( std::move( item ) );
            break;
        }
        case 0x0D:
        {
            BLK_0x36_DEF_TABLE::X0D item;
            aStream.ReadBytes( item.m_Unknown.data(), item.m_Unknown.size() );
            if( keep )
                data.m_Items.emplace_back( std::move( item ) );
            break;
        }
        case 0x0F:
        {
            BLK_0x36_DEF_TABLE::X0F item;
            item.m_Key = aStream.ReadU32();
            ReadArrayU32( aStream, item.m_Ptrs );
            item.m_Ptr2 = aStream.ReadU32();

            if( keep )
                data.m_Items.emplace_back( std::move( item ) );

            break;
        }
        case 0x10:
        {
            BLK_0x36_DEF_TABLE::X10 item;
            aStream.ReadBytes( item.m_Unknown.data(), item.m_Unknown.size() );
            ReadCond( aStream, aVer, item.m_Unknown2 );

            if( keep )
                data.m_Items.emplace_back( std::move( item ) );

            break;
        }
        case 0x12:
        {
            BLK_0x36_DEF_TABLE::X12 item;
            // aStream.ReadBytes( item.m_Unknown.data(), item.m_Unknown.size() );
            aStream.Skip( 1052 );

            if( keep )
                data.m_Items.emplace_back( std::move( item ) );

            break;
        }
        default: THROW_IO_ERRORF( wxT( "Unknown substruct type %#02x in block 0x36" ), data.m_Code );
        }
    }

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x37( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x37_PTR_ARRAY>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_T = aStream.ReadU8();
    data.m_T2 = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_GroupPtr = aStream.ReadU32();
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_Capacity = aStream.ReadU32();
    data.m_Count = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown3 );

    // The table is m_Capacity entries long. m_Count indicates how many entries are valid.
    // But we read all of them.

    // Defend against a mis-parse that would index beyond the end of the file
    const size_t maxCapacity = ( aStream.Size() - aStream.Position() ) / sizeof( uint32_t );

    if( data.m_Capacity > maxCapacity )
    {
        THROW_IO_ERRORF( wxT( "Block 0x37 capacity %u exceeds the %zu entries left in the file at offset %#010zx" ),
                         data.m_Capacity, maxCapacity, aStream.Position() );
    }

    if( data.m_Count > data.m_Capacity )
    {
        THROW_IO_ERRORF( wxT( "Block 0x37 count %u exceeds capacity %u at offset %#010zx" ),
                         data.m_Count, data.m_Capacity, aStream.Position() );
    }

    data.m_Ptrs.resize( data.m_Capacity );
    ReadArrayU32( aStream, data.m_Ptrs );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x38_FILM( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x38_FILM>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 3 );

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_LayerList = aStream.ReadU32();

    if( data.m_FilmName.exists( aVer ) )
    {
        data.m_FilmName = aStream.ReadStringFixed( 20, true );
    }

    ReadCond( aStream, aVer, data.m_LayerNameStr );
    ReadCond( aStream, aVer, data.m_Unknown2 );

    for( size_t i = 0; i < data.m_UnknownArray1.size(); ++i )
    {
        data.m_UnknownArray1[i] = aStream.ReadU32();
    }

    ReadCond( aStream, aVer, data.m_Unknown3 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x39_FILM_LAYER_LIST( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x39_FILM_LAYER_LIST>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 3 );

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Parent = aStream.ReadU32();
    data.m_Head = aStream.ReadU32();

    for( size_t i = 0; i < data.m_X.size(); ++i )
    {
        data.m_X[i] = aStream.ReadU16();
    }

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x3A_FILM_LIST_NODE( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x3A_FILM_LIST_NODE>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 1 );

    data.m_Layer = ParseLayerInfo( aStream );
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );
    data.m_Next = aStream.ReadU32();
    block->SetNext( data.m_Next );
    data.m_Unknown = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown1 );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x3B( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x3B_PROPERTY>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_T = aStream.ReadU8();
    data.m_SubType = aStream.ReadU16();
    data.m_Len = aStream.ReadU32();

    data.m_Name = aStream.ReadStringFixed( 128, true );
    data.m_Type = aStream.ReadStringFixed( 32, true );

    data.m_Unknown1 = aStream.ReadU32();
    data.m_Unknown2 = aStream.ReadU32();

    ReadCond( aStream, aVer, data.m_Unknown3 );

    data.m_Value = aStream.ReadStringFixed( data.m_Len, true );

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x3E( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x3E>>( aStream.Position() );

    auto& data = block->GetData();

    aStream.Skip( 3 );

    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    for( uint32_t& word : data.m_Unknown )
        word = aStream.ReadU32();

    return block;
}


static std::unique_ptr<BLOCK_BASE> ParseBlock_0x3C( FILE_STREAM& aStream, FMT_VER aVer )
{
    auto block = std::make_unique<BLOCK<BLK_0x3C_KEY_LIST>>( aStream.Position() );

    auto& data = block->GetData();

    data.m_T = aStream.ReadU8();
    data.m_T2 = aStream.ReadU16();
    data.m_Key = aStream.ReadU32();
    block->SetKey( data.m_Key );

    ReadCond( aStream, aVer, data.m_Unknown );

    data.m_NumEntries = aStream.ReadU32();

    if( data.m_NumEntries > 1000000 )
    {
        THROW_IO_ERRORF( wxT( "Block 0x3C entry count %u exceeds limit at offset %#010zx" ),
                         data.m_NumEntries,
                         aStream.Position() );
    }

    data.m_Entries.reserve( data.m_NumEntries );

    for( uint32_t i = 0; i < data.m_NumEntries; ++i )
        data.m_Entries.push_back( aStream.ReadU32() );

    return block;
}


std::unique_ptr<BLOCK_BASE> ALLEGRO::BLOCK_PARSER::ParseBlock( bool& aEndOfObjectsMarker )
{
    // Read the type of the object
    // The file can end here without error.
    uint8_t type = 0x00;
    if( !m_stream.GetU8( type ) )
    {
        aEndOfObjectsMarker = true;
        return nullptr;
    }

    std::unique_ptr<BLOCK_BASE> block;

    switch( type )
    {
    case 0x01:
    {
        block = ParseBlock_0x01_ARC( m_stream, m_ver );
        break;
    }
    case 0x03:
    {
        block = ParseBlock_0x03( m_stream, m_ver );
        break;
    }
    case 0x04:
    {
        block = ParseBlock_0x04_NET_ASSIGNMENT( m_stream, m_ver );
        break;
    }
    case 0x05:
    {
        block = ParseBlock_0x05_TRACK( m_stream, m_ver );
        break;
    }
    case 0x06:
    {
        block = ParseBlock_0x06( m_stream, m_ver );
        break;
    }
    case 0x07:
    {
        block = ParseBlock_0x07( m_stream, m_ver );
        break;
    }
    case 0x08:
    {
        block = ParseBlock_0x08( m_stream, m_ver );
        break;
    }
    case 0x09:
    {
        block = ParseBlock_0x09( m_stream, m_ver );
        break;
    }
    case 0x0A:
    {
        block = ParseBlock_0x0A_DRC( m_stream, m_ver );
        break;
    }
    case 0x0C:
    {
        block = ParseBlock_0x0C( m_stream, m_ver );
        break;
    }
    case 0x0D:
    {
        block = ParseBlock_0x0D_PAD( m_stream, m_ver );
        break;
    }
    case 0x0E:
    {
        block = ParseBlock_0x0E( m_stream, m_ver );
        break;
    }
    case 0x0F:
    {
        block = ParseBlock_0x0F( m_stream, m_ver );
        break;
    }
    case 0x10:
    {
        block = ParseBlock_0x10( m_stream, m_ver );
        break;
    }
    case 0x11:
    {
        block = ParseBlock_0x11( m_stream, m_ver );
        break;
    }
    case 0x12:
    {
        block = ParseBlock_0x12( m_stream, m_ver );
        break;
    }
    case 0x14:
    {
        block = ParseBlock_0x14( m_stream, m_ver );
        break;
    }
    case 0x15:
    case 0x16:
    case 0x17:
    {
        block = ParseBlock_0x15_16_17_SEGMENT( m_stream, m_ver, type );
        break;
    }
    case 0x1A:
    {
        block = ParseBlock_0x1A( m_stream, m_ver );
        break;
    }
    case 0x1B:
    {
        block = ParseBlock_0x1B_NET( m_stream, m_ver );
        break;
    }
    case 0x1C:
    {
        block = ParseBlock_0x1C_PADSTACK( m_stream, m_ver );
        break;
    }
    case 0x1D:
    {
        block = ParseBlock_0x1D( m_stream, m_ver );
        break;
    }
    case 0x1E:
    {
        block = ParseBlock_0x1E( m_stream, m_ver );
        break;
    }
    case 0x1F:
    {
        block = ParseBlock_0x1F( m_stream, m_ver );
        break;
    }
    case 0x20:
    {
        block = ParseBlock_0x20( m_stream, m_ver );
        break;
    }
    case 0x21:
    {
        block = ParseBlock_0x21( m_stream, m_ver );
        break;
    }
    case 0x22:
    {
        block = ParseBlock_0x22( m_stream, m_ver );
        break;
    }
    case 0x23:
    {
        block = ParseBlock_0x23_RATLINE( m_stream, m_ver );
        break;
    }
    case 0x24:
    {
        block = ParseBlock_0x24_RECT( m_stream, m_ver );
        break;
    }
    case 0x26:
    {
        block = ParseBlock_0x26( m_stream, m_ver );
        break;
    }
    case 0x27:
    {
        if( m_x27_end != 0 && m_x27_end <= m_stream.Position() )
        {
            THROW_IO_ERRORF( wxT( "Current offset %#010zx is at or past the expected end of block 0x27 at %#010zx" ),
                             m_stream.Position(), m_x27_end );
        }

        block = ParseBlock_0x27( m_stream, m_ver, m_x27_end );

        // With no end offset, we're done at the end of the file.
        if( m_x27_end == 0 )
            aEndOfObjectsMarker = true;

        break;
    }
    case 0x28:
    {
        block = ParseBlock_0x28_SHAPE( m_stream, m_ver );
        break;
    }
    case 0x29:
    {
        block = ParseBlock_0x29_PIN( m_stream, m_ver );
        break;
    }
    case 0x2A:
    {
        block = ParseBlock_0x2A( m_stream, m_ver );
        break;
    }
    case 0x2B:
    {
        block = ParseBlock_0x2B( m_stream, m_ver );
        break;
    }
    case 0x2C:
    {
        block = ParseBlock_0x2C_TABLE( m_stream, m_ver );
        break;
    }
    case 0x2D:
    {
        block = ParseBlock_0x2D( m_stream, m_ver );
        break;
    }
    case 0x2E:
    {
        block = ParseBlock_0x2E( m_stream, m_ver );
        break;
    }
    case 0x2F:
    {
        block = ParseBlock_0x2F( m_stream, m_ver );
        break;
    }
    case 0x30:
    {
        block = ParseBlock_0x30_STR_WRAPPER( m_stream, m_ver );
        break;
    }
    case 0x31:
    {
        block = ParseBlock_0x31_SGRAPHIC( m_stream, m_ver );
        break;
    }
    case 0x32:
    {
        block = ParseBlock_0x32_PLACED_PAD( m_stream, m_ver );
        break;
    }
    case 0x33:
    {
        block = ParseBlock_0x33_VIA( m_stream, m_ver );
        break;
    }
    case 0x34:
    {
        block = ParseBlock_0x34_KEEPOUT( m_stream, m_ver );
        break;
    }
    case 0x35:
    {
        block = ParseBlock_0x35( m_stream, m_ver );
        break;
    }
    case 0x36:
    {
        block = ParseBlock_0x36( m_stream, m_ver );
        break;
    }
    case 0x37:
    {
        block = ParseBlock_0x37( m_stream, m_ver );
        break;
    }
    case 0x38:
    {
        block = ParseBlock_0x38_FILM( m_stream, m_ver );
        break;
    }
    case 0x39:
    {
        block = ParseBlock_0x39_FILM_LAYER_LIST( m_stream, m_ver );
        break;
    }
    case 0x3A:
    {
        block = ParseBlock_0x3A_FILM_LIST_NODE( m_stream, m_ver );
        break;
    }
    case 0x3B:
    {
        block = ParseBlock_0x3B( m_stream, m_ver );
        break;
    }
    case 0x3C:
    {
        block = ParseBlock_0x3C( m_stream, m_ver );
        break;
    }
    case 0x3E:
    {
        block = ParseBlock_0x3E( m_stream, m_ver );
        break;
    }
    case 0x00:
    {
        // A 0x00 type byte is not a block.
        // It's only "real" if the rest of the file is zero padding, otherwise
        // it's probably an error in the previous block's length.
        aEndOfObjectsMarker = true;
        break;
    }
    default:
        break;
    }

    return block;
}


void ALLEGRO::PARSER::readObjects( BRD_DB& aBoard )
{
    const FMT_VER  ver = aBoard.m_FmtVer;

    if( m_progressReporter )
    {
        m_progressReporter->AdvancePhase( _( "Parsing Allegro objects" ) );
        // This isn't exactly the number we seem to parse, but it's very close
        m_progressReporter->SetMaxProgress( static_cast<int>( aBoard.m_Header->m_ObjectCount ) );
    }

    BLOCK_PARSER blockParser( m_stream, ver, aBoard.m_Header->Get_0x27_End() );

    THROTTLE refreshThrottle( std::chrono::milliseconds( 100 ) );

    while( true )
    {
        const size_t offset = m_stream.Position();

        // Peek at the block type byte before ParseBlock consumes it so we
        // have the value available for error messages if the type is unknown
        // and ParseBlock returns nullptr.
        uint8_t blockTypeByte = 0;
        m_stream.GetU8( blockTypeByte );
        m_stream.Seek( offset );

        // This seems to be always true and is quite useful for debugging out-of-sync
        // objects with non-zero type tags.
        if( blockTypeByte != 0x00 )
        {
            wxASSERT_MSG( offset % 4 == 0,
                          wxString::Format( "Allegro object at %#010zx, offset not aligned to 4 bytes",
                                            offset ) );
        }

        bool                        endOfObjectsMarker = false;
        std::unique_ptr<BLOCK_BASE> block = blockParser.ParseBlock( endOfObjectsMarker );

        if( endOfObjectsMarker )
        {
            // Everything from here has to be zero padding. Anything else means an earlier
            // block was parsed into the wrong length, and ending the stream would junk
            // real content after the presumed end of objects.
            const size_t zeroRunStart = m_stream.Position();

            while( !m_stream.Eof() )
            {
                const size_t  zeroOffset = m_stream.Position();
                const uint8_t zeroValue = m_stream.ReadU8();

                if( zeroValue != 0x00 )
                {
                    THROW_IO_ERRORF( wxT( "Expected only zero padding to the end of the file after the " )
                                     wxT( "zero type byte at offset %#010zx, but found %#02x at offset " )
                                     wxT( "%#010zx, at object index %zu of %u" ),
                                     offset, zeroValue, zeroOffset, aBoard.GetObjectCount(),
                                     aBoard.m_Header->m_ObjectCount );
                }
            }

            if( wxLog::IsAllowedTraceMask( traceAllegroParser ) )
            {
                wxLogTrace( traceAllegroParser,
                            wxString::Format( "End of objects at index %zu, offset %#010zx, "
                                              "%zu bytes of zero padding to the end of the file",
                                              aBoard.GetObjectCount(), offset,
                                              m_stream.Size() - zeroRunStart ) );
            }

            break;
        }

        if( !block )
        {
            if( !m_endAtUnknownBlock )
            {
                THROW_IO_ERRORF( wxT( "Do not have parser for block index %zu type %#02x available at offset %#010zx" ),
                                 aBoard.GetObjectCount() + 1,
                                 blockTypeByte,
                                 offset );
            }
            else
            {
                wxLogTrace( traceAllegroParser,
                            wxString::Format( "Ending at unknown block, index %zu type %#04x at offset %#010zx",
                                              aBoard.GetObjectCount(), blockTypeByte, offset ) );

                wxFAIL_MSG( "Failed to create block" );
                return;
            }
        }
        else
        {
            wxLogTrace( traceAllegroParserBlocks, "Added block %zu, type %#04x from %#010zx to %#010zx",
                        aBoard.GetObjectCount(), block->GetBlockType(), offset, m_stream.Position() );

            aBoard.InsertBlock( std::move( block ) );

            if( m_progressReporter )
            {
                m_progressReporter->AdvanceProgress();

                if( ( aBoard.GetObjectCount() & 0x3F ) == 0 && refreshThrottle.Ready() )
                    m_progressReporter->KeepRefreshing();
            }
        }
    }
}


template <typename T>
void dumpLL( const char* name, const T& aLL )
{
    if constexpr( std::is_same_v<T, FILE_HEADER::LINKED_LIST> )
    {
        wxLogTrace( traceAllegroParser, "  LL %-20s head=%#010x tail=%#010x", name, aLL.m_Head, aLL.m_Tail );
    }
    else if constexpr( VERSIONED_COND_FIELD<T> && std::is_same_v<typename T::value_type, FILE_HEADER::LINKED_LIST> )
    {
        if( aLL.has_value() )
            dumpLL( name, aLL.value() );
    }
}


std::unique_ptr<BRD_DB> ALLEGRO::PARSER::Parse()
{
    std::unique_ptr<BRD_DB> board = std::make_unique<BRD_DB>();

    if( m_progressReporter )
    {
        m_progressReporter->AddPhases( 2 );
        m_progressReporter->AdvancePhase( "Reading file header" );
    }

    PROF_TIMER parseTimer;
    HEADER_PARSER headerParser( m_stream );

    try
    {
        board->m_Header = headerParser.ParseHeader();

        if( !board->m_Header )
            THROW_IO_ERROR( wxT( "Failed to parse file header" ) );

        board->m_FmtVer = headerParser.GetFormatVersion();

        {
            wxLogTrace( traceAllegroParser, "Header linked lists (ver=%#010x):", board->m_Header->m_Magic );

            dumpLL( "0x04", board->m_Header->m_LL_0x04 );
            dumpLL( "0x06", board->m_Header->m_LL_0x06 );
            dumpLL( "0x0C", board->m_Header->m_LL_0x0C );
            dumpLL( "Shapes", board->m_Header->m_LL_Shapes );
            dumpLL( "0x14", board->m_Header->m_LL_0x14 );
            dumpLL( "0x1B_Nets", board->m_Header->m_LL_0x1B_Nets );
            dumpLL( "0x1C", board->m_Header->m_LL_0x1C );
            dumpLL( "0x24_0x28", board->m_Header->m_LL_0x24_0x28 );
            dumpLL( "Unknown1", board->m_Header->m_LL_Unknown1 );
            dumpLL( "0x2B", board->m_Header->m_LL_0x2B );
            dumpLL( "0x03_0x30", board->m_Header->m_LL_0x03_0x30 );
            dumpLL( "0x0A", board->m_Header->m_LL_0x0A );
            dumpLL( "0x1D_0x1E_0x1F", board->m_Header->m_LL_0x1D_0x1E_0x1F );
            dumpLL( "Unknown2", board->m_Header->m_LL_Unknown2 );
            dumpLL( "0x38", board->m_Header->m_LL_0x38 );
            dumpLL( "0x2C", board->m_Header->m_LL_0x2C );
            dumpLL( "0x0C_2", board->m_Header->m_LL_0x0C_2 );
            dumpLL( "Unknown3", board->m_Header->m_LL_Unknown3 );

            dumpLL( "0x35", board->m_Header->m_LL_0x35 );
            dumpLL( "0x36", board->m_Header->m_LL_0x36 );
            dumpLL( "Unknown4", board->m_Header->m_LL_Unknown4 );
            dumpLL( "Unknown5", board->m_Header->m_LL_Unknown5 );
            dumpLL( "0x0A_2", board->m_Header->m_LL_0x0A_2 );

            dumpLL( "0x03_2", board->m_Header->m_LL_0x03_2 );

            wxLogTrace( traceAllegroParser, "  LL trailing word       %#010x",
                        board->m_Header->m_Unknown_LlTrailer );
        }
    }
    catch( const IO_ERROR& e )
    {
        wxString s;
        s += wxString::Format( "Error parsing Allegro file: %s\n", e.What() );
        s += wxString::Format( "Stream position: %#010lx\n", m_stream.Position() );

        if( board->m_Header )
            s += wxString::Format( "File magic: %#010x\n", board->m_Header->m_Magic );
        else
            s += wxString::Format( "File magic: Unknown\n" );

        THROW_IO_ERROR( s );
    }

    wxLogTrace( traceAllegroPerf, wxT( "  ReadHeader: %.3f ms" ), parseTimer.msecs( true ) ); //format:allow

    if( board->m_FmtVer == FMT_VER::V_PRE_V16 )
    {
        wxString verStr( board->m_Header->m_AllegroVersion.data(), 60 );
        verStr.Trim();

        THROW_IO_ERRORF( _( "This file was created with %s, which uses a binary format that predates Allegro 16.0 "
                            "and is not supported by this importer.\n\n"
                            "To import this design, open it in Cadence Allegro PCB Editor version 16.0 or later "
                            "and re-save, then import the resulting file." ), verStr );
    }

    const uint32_t stringsCount = board->m_Header->GetStringsCount();
    board->ReserveCapacity( board->m_Header->m_ObjectCount, stringsCount, m_stream.Size() );

    try
    {
        ReadStringMap( m_stream, *board, stringsCount );

        wxLogTrace( traceAllegroPerf, wxT( "  ReadStringMap (%u strings): %.3f ms" ), //format:allow
                    stringsCount, parseTimer.msecs( true ) );

        readObjects( *board );

        wxLogTrace( traceAllegroPerf, wxT( "  readObjects (%zu objects): %.3f ms" ), //format:allow
                    board->GetObjectCount(), parseTimer.msecs( true ) );
    }
    catch( const IO_ERROR& e )
    {
        wxString s;
        s += wxString::Format( "Error parsing Allegro file: %s\n", e.What() );
        s += wxString::Format( "Stream position: %#010lx\n", m_stream.Position() );

        if( board->m_Header )
            s += wxString::Format( "File magic: %#010x\n", board->m_Header->m_Magic );
        else
            s += wxString::Format( "File magic: Unknown\n" );

        THROW_IO_ERROR( s );
    }

    wxLogTrace( traceAllegroPerf, wxT( "  Phase 1 total: %.3f ms" ), parseTimer.msecs() ); //format:allow

    return board;
}
