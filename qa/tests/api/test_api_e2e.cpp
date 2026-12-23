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
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "api_e2e_utils.h"

#include <utility>

#include <boost/test/unit_test.hpp>
#include <qa_utils/file_utils.h>

#include <magic_enum.hpp>

#include <wx/ffile.h>
#include <wx/filefn.h>
#include <wx/filename.h>

#include <api/board/board.pb.h>
#include <api/board/board_commands.pb.h>
#include <api/board/board_rules.pb.h>
#include <api/board/board_types.pb.h>
#include <api/common/commands/annotation_commands.pb.h>
#include <api/common/commands/editor_commands.pb.h>
#include <api/common/commands/library_commands.pb.h>
#include <api/common/types/library_types.pb.h>
#include <api/internal/annotation.pb.h>
#include <api/schematic/schematic_types.pb.h>
#include <kiid.h>
#include <pcb_field.h>


class TEMP_KITCHEN_SINK_COPY
{
public:
    TEMP_KITCHEN_SINK_COPY() :
            m_tempRoot( "kicad_api_e2e" )
    {
    }

    bool Create( wxString* aError, const wxString& aRulesName = wxS( "api_kitchen_sink.kicad_dru" ) )
    {
        wxString   testDataDir = wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() );
        wxFileName srcPcb( testDataDir, wxS( "api_kitchen_sink.kicad_pcb" ) );
        wxFileName srcPro( testDataDir, wxS( "api_kitchen_sink.kicad_pro" ) );
        wxFileName srcDru( testDataDir + wxFileName::GetPathSeparator() + aRulesName );

        wxFileName dstPcb( m_tempRoot.PathStr(), srcPcb.GetFullName() );
        wxFileName dstPro( m_tempRoot.PathStr(), srcPro.GetFullName() );
        wxFileName dstDru( m_tempRoot.PathStr(), wxS( "api_kitchen_sink.kicad_dru" ) );

        if( !wxCopyFile( srcPcb.GetFullPath(), dstPcb.GetFullPath(), true )
            || !wxCopyFile( srcPro.GetFullPath(), dstPro.GetFullPath(), true )
            || !wxCopyFile( srcDru.GetFullPath(), dstDru.GetFullPath(), true ) )
        {
            if( aError )
                *aError = wxS( "Failed to copy fixture files into temporary directory" );

            return false;
        }

        m_boardPath = dstPcb.GetFullPath();
        return true;
    }

    const wxString& BoardPath() const { return m_boardPath; }

private:
    KI_TEST::SCOPED_TEMP_DIR m_tempRoot;
    wxString                 m_boardPath;
};


bool SendGetBoardDesignRules( API_TEST_CLIENT& aClient, const kiapi::common::types::DocumentSpecifier& aDocument,
                              kiapi::board::commands::BoardDesignRulesResponse* aOut, wxString* aError = nullptr )
{
    kiapi::board::commands::GetBoardDesignRules request;
    *request.mutable_board() = aDocument;

    kiapi::common::ApiResponse response;

    if( !aClient.SendCommand( request, &response ) )
    {
        if( aError )
            *aError = aClient.LastError();

        return false;
    }

    if( response.status().status() != kiapi::common::AS_OK )
    {
        if( aError )
            *aError = response.status().error_message();

        return false;
    }

    if( !response.message().UnpackTo( aOut ) )
    {
        if( aError )
            *aError = wxS( "Failed to unpack BoardDesignRulesResponse" );

        return false;
    }

    return true;
}


bool SendGetCustomDesignRules( API_TEST_CLIENT& aClient, const kiapi::common::types::DocumentSpecifier& aDocument,
                               kiapi::board::commands::CustomRulesResponse* aOut, wxString* aError = nullptr )
{
    kiapi::board::commands::GetCustomDesignRules request;
    *request.mutable_board() = aDocument;

    kiapi::common::ApiResponse response;

    if( !aClient.SendCommand( request, &response ) )
    {
        if( aError )
            *aError = aClient.LastError();

        return false;
    }

    if( response.status().status() != kiapi::common::AS_OK )
    {
        if( aError )
            *aError = response.status().error_message();

        return false;
    }

    if( !response.message().UnpackTo( aOut ) )
    {
        if( aError )
            *aError = wxS( "Failed to unpack CustomRulesResponse" );

        return false;
    }

    return true;
}


BOOST_AUTO_TEST_SUITE( ApiE2E )


BOOST_FIXTURE_TEST_CASE( ServerStartsAndResponds, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    BOOST_CHECK_MESSAGE( Client().GetVersion(), "GetVersion failed: " + Client().LastError() );
}


BOOST_FIXTURE_TEST_CASE( OpenSingleBoard, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    kiapi::common::types::DocumentSpecifier document;
    wxString                                testDataDir = wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() );
    wxFileName                              boardPath( testDataDir, wxS( "api_kitchen_sink.kicad_pcb" ) );

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( boardPath.GetFullPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    BOOST_REQUIRE( document.type() == kiapi::common::types::DOCTYPE_PCB );
    BOOST_REQUIRE( boardPath.GetFullName().Matches( document.board_filename() ) );

    int footprintCount = 0;

    BOOST_REQUIRE_MESSAGE( Client().GetItemsCount( document, kiapi::common::types::KOT_PCB_FOOTPRINT, &footprintCount ),
                           "GetItems failed: " + Client().LastError() );

    BOOST_CHECK_GT( footprintCount, 0 );
}


// An unset page_size must be refused because mapping it asserts, and a debug server blocks on the assert
BOOST_FIXTURE_TEST_CASE( SetPageSettingsRequiresPageSize, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    kiapi::common::types::DocumentSpecifier document;
    wxFileName boardPath( wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() ), wxS( "api_kitchen_sink.kicad_pcb" ) );

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( boardPath.GetFullPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    kiapi::common::commands::SetPageSettings request;
    request.mutable_document()->CopyFrom( document );
    request.mutable_page_settings()->set_orientation( kiapi::common::types::PO_PORTRAIT );

    kiapi::common::ApiResponse response;
    BOOST_REQUIRE_MESSAGE( Client().SendCommand( request, &response ),
                           "SetPageSettings failed to send: " + Client().LastError() );
    BOOST_CHECK( response.status().status() == kiapi::common::AS_BAD_REQUEST );
    BOOST_CHECK_EQUAL( response.status().error_message(), "SetPageSettings requires page_size" );
}


// A footprint stripped of its reference or value is a state neither the editor nor the const
// field accessors can cope with, so the deletion has to be refused outright
BOOST_FIXTURE_TEST_CASE( DeleteMandatoryFieldIsRefused, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    kiapi::common::types::DocumentSpecifier document;
    wxFileName boardPath( wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() ), wxS( "api_kitchen_sink.kicad_pcb" ) );

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( boardPath.GetFullPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    FOOTPRINT footprint( nullptr );

    BOOST_REQUIRE_MESSAGE( Client().GetFirstFootprint( document, &footprint ),
                           "GetFirstFootprint failed: " + Client().LastError() );

    const PCB_FIELD* reference = std::as_const( footprint ).GetField( FIELD_T::REFERENCE );
    BOOST_REQUIRE( reference );

    kiapi::common::commands::DeleteItems request;
    *request.mutable_header()->mutable_document() = document;
    request.add_item_ids()->set_value( reference->m_Uuid.AsStdString() );

    kiapi::common::ApiResponse response;

    BOOST_REQUIRE_MESSAGE( Client().SendCommand( request, &response ),
                           "DeleteItems failed: " + Client().LastError() );
    BOOST_REQUIRE_EQUAL( response.status().status(), kiapi::common::AS_OK );

    kiapi::common::commands::DeleteItemsResponse deleteResponse;

    BOOST_REQUIRE( response.message().UnpackTo( &deleteResponse ) );
    BOOST_REQUIRE_EQUAL( deleteResponse.deleted_items_size(), 1 );
    BOOST_CHECK_EQUAL( deleteResponse.deleted_items( 0 ).status(),
                       kiapi::common::commands::ItemDeletionStatus::IDS_IMMUTABLE );

    FOOTPRINT after( nullptr );

    BOOST_REQUIRE_MESSAGE( Client().GetFirstFootprint( document, &after ),
                           "GetFirstFootprint after delete failed: " + Client().LastError() );

    const PCB_FIELD* survivor = std::as_const( after ).GetField( FIELD_T::REFERENCE );

    BOOST_REQUIRE( survivor );
    BOOST_CHECK( survivor->m_Uuid == reference->m_Uuid );
}


BOOST_FIXTURE_TEST_CASE( SwitchBoards, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    wxString   testDataDir = wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() );
    wxFileName boardPathA( testDataDir, wxS( "api_kitchen_sink.kicad_pcb" ) );
    wxFileName boardPathB( testDataDir, wxS( "padstacks.kicad_pcb" ) );

    kiapi::common::types::DocumentSpecifier documentA;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( boardPathA.GetFullPath(), &documentA ),
                           "OpenDocument for first board failed: " + Client().LastError() );

    FOOTPRINT footprintA( nullptr );

    BOOST_REQUIRE_MESSAGE( Client().GetFirstFootprint( documentA, &footprintA ),
                           "GetFirstFootprint for first board failed: " + Client().LastError() );

    // Switching projects requires an explicit close
    kiapi::common::ApiStatusCode closeStatusA = kiapi::common::AS_UNKNOWN;

    BOOST_REQUIRE_MESSAGE( Client().CloseDocument( &documentA, &closeStatusA ),
                           "CloseDocument for first board failed: " + Client().LastError() );
    BOOST_CHECK_EQUAL( closeStatusA, kiapi::common::AS_OK );

    kiapi::common::types::DocumentSpecifier documentB;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( boardPathB.GetFullPath(), &documentB ),
                           "OpenDocument for second board failed: " + Client().LastError() );

    FOOTPRINT footprintB( nullptr );

    BOOST_REQUIRE_MESSAGE( Client().GetFirstFootprint( documentB, &footprintB ),
                           "GetFirstFootprint for second board failed: " + Client().LastError() );

    BOOST_CHECK_NE( footprintA.Similarity( footprintB ), 1.0 );

    kiapi::common::ApiStatusCode closeStatus = kiapi::common::AS_UNKNOWN;

    BOOST_REQUIRE_MESSAGE( Client().CloseDocument( &documentB, &closeStatus ),
                           "CloseDocument failed: " + Client().LastError() );
    BOOST_CHECK_EQUAL( closeStatus, kiapi::common::AS_OK );

    BOOST_REQUIRE_MESSAGE( Client().CloseDocument( nullptr, &closeStatus ),
                           "CloseDocument after already closed failed: " + Client().LastError() );
    BOOST_CHECK_EQUAL( closeStatus, kiapi::common::AS_BAD_REQUEST );
}


BOOST_FIXTURE_TEST_CASE( GetBoardDesignRules, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    kiapi::common::types::DocumentSpecifier document;
    wxFileName boardPath( wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() ), wxS( "api_kitchen_sink.kicad_pcb" ) );

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( boardPath.GetFullPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    kiapi::board::commands::BoardDesignRulesResponse rulesResponse;
    wxString                                         error;

    BOOST_REQUIRE_MESSAGE( SendGetBoardDesignRules( Client(), document, &rulesResponse, &error ),
                           "GetBoardDesignRules failed: " + error );

    BOOST_CHECK_GE( rulesResponse.rules().constraints().min_clearance().value_nm(), 0 );
    BOOST_CHECK_GE( rulesResponse.rules().constraints().min_track_width().value_nm(), 0 );
    BOOST_CHECK( rulesResponse.custom_rules_status() == kiapi::board::commands::CRS_VALID );
}


BOOST_FIXTURE_TEST_CASE( SetBoardDesignRules, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    TEMP_KITCHEN_SINK_COPY fixtureCopy;
    wxString               copyError;

    BOOST_REQUIRE_MESSAGE( fixtureCopy.Create( &copyError ), copyError );

    kiapi::common::types::DocumentSpecifier document;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( fixtureCopy.BoardPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    kiapi::board::commands::BoardDesignRulesResponse getResponse;

    BOOST_REQUIRE_MESSAGE( SendGetBoardDesignRules( Client(), document, &getResponse, &copyError ),
                           "Initial GetBoardDesignRules failed: " + copyError );

    int newWidth = getResponse.rules().constraints().min_track_width().value_nm() + 1000;

    kiapi::board::commands::SetBoardDesignRules setRequest;
    *setRequest.mutable_board() = document;
    *setRequest.mutable_rules()->mutable_constraints() = getResponse.rules().constraints();
    setRequest.mutable_rules()->mutable_constraints()->mutable_min_track_width()->set_value_nm( newWidth );

    kiapi::common::ApiResponse setApiResponse;

    BOOST_REQUIRE_MESSAGE( Client().SendCommand( setRequest, &setApiResponse ),
                           "SetBoardDesignRules failed to send: " + Client().LastError() );
    BOOST_REQUIRE( setApiResponse.status().status() == kiapi::common::AS_OK );

    kiapi::board::commands::BoardDesignRulesResponse setResponse;
    BOOST_REQUIRE( setApiResponse.message().UnpackTo( &setResponse ) );

    BOOST_CHECK_EQUAL( setResponse.rules().constraints().min_track_width().value_nm(), newWidth );

    kiapi::board::commands::BoardDesignRulesResponse verifyResponse;

    BOOST_REQUIRE_MESSAGE( SendGetBoardDesignRules( Client(), document, &verifyResponse, &copyError ),
                           "Verification GetBoardDesignRules failed: " + copyError );

    BOOST_CHECK_EQUAL( verifyResponse.rules().constraints().min_track_width().value_nm(), newWidth );
}


BOOST_FIXTURE_TEST_CASE( SetBoardDesignRules_ValidationFailure, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    TEMP_KITCHEN_SINK_COPY fixtureCopy;
    wxString               copyError;

    BOOST_REQUIRE_MESSAGE( fixtureCopy.Create( &copyError ), copyError );

    kiapi::common::types::DocumentSpecifier document;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( fixtureCopy.BoardPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    kiapi::board::commands::BoardDesignRulesResponse getResponse;

    BOOST_REQUIRE_MESSAGE( SendGetBoardDesignRules( Client(), document, &getResponse, &copyError ),
                           "Initial GetBoardDesignRules failed: " + copyError );

    kiapi::board::commands::SetBoardDesignRules setRequest;
    *setRequest.mutable_board() = document;
    *setRequest.mutable_rules()->mutable_constraints() = getResponse.rules().constraints();
    setRequest.mutable_rules()->mutable_constraints()->mutable_min_track_width()->set_value_nm( 1000000000 );

    kiapi::common::ApiResponse response;

    BOOST_REQUIRE_MESSAGE( Client().SendCommand( setRequest, &response ),
                           "SetBoardDesignRules failed to send: " + Client().LastError() );

    BOOST_CHECK( response.status().status() == kiapi::common::AS_BAD_REQUEST );
    BOOST_CHECK( !response.status().error_message().empty() );
}


BOOST_FIXTURE_TEST_CASE( SetBoardDesignRules_SeverityOverrides, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    TEMP_KITCHEN_SINK_COPY fixtureCopy;
    wxString               copyError;

    BOOST_REQUIRE_MESSAGE( fixtureCopy.Create( &copyError ), copyError );

    kiapi::common::types::DocumentSpecifier document;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( fixtureCopy.BoardPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    kiapi::board::commands::BoardDesignRulesResponse getResponse;
    BOOST_REQUIRE_MESSAGE( SendGetBoardDesignRules( Client(), document, &getResponse, &copyError ),
                           "Initial GetBoardDesignRules failed: " + copyError );

    auto applySeverityAndVerify = [&]( kiapi::common::types::RuleSeverity aSeverity )
    {
        kiapi::board::commands::SetBoardDesignRules setRequest;
        *setRequest.mutable_board() = document;

        kiapi::board::DrcSeveritySetting* setting = setRequest.mutable_rules()->add_severities();
        setting->set_rule_type( kiapi::board::DrcErrorType::DRCET_UNCONNECTED_ITEMS );
        setting->set_severity( aSeverity );

        kiapi::common::ApiResponse setApiResponse;
        BOOST_REQUIRE_MESSAGE( Client().SendCommand( setRequest, &setApiResponse ),
                               "SetBoardDesignRules failed to send: " + Client().LastError() );
        BOOST_REQUIRE( setApiResponse.status().status() == kiapi::common::AS_OK );

        kiapi::board::commands::BoardDesignRulesResponse verifyResponse;
        BOOST_REQUIRE_MESSAGE( SendGetBoardDesignRules( Client(), document, &verifyResponse, &copyError ),
                               "Verification GetBoardDesignRules failed: " + copyError );

        bool found = false;

        for( const kiapi::board::DrcSeveritySetting& severity : verifyResponse.rules().severities() )
        {
            if( severity.rule_type() == kiapi::board::DrcErrorType::DRCET_UNCONNECTED_ITEMS )
            {
                found = true;
                BOOST_CHECK( severity.severity() == aSeverity );
                break;
            }
        }

        BOOST_CHECK( found );
    };

    applySeverityAndVerify( kiapi::common::types::RS_IGNORE );
    applySeverityAndVerify( kiapi::common::types::RS_ERROR );
}


BOOST_FIXTURE_TEST_CASE( GetCustomDesignRules_ReturnsFixtureRules, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    kiapi::common::types::DocumentSpecifier document;
    wxFileName boardPath( wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() ), wxS( "api_kitchen_sink.kicad_pcb" ) );

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( boardPath.GetFullPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    kiapi::board::commands::CustomRulesResponse response;
    wxString                                    error;

    BOOST_REQUIRE_MESSAGE( SendGetCustomDesignRules( Client(), document, &response, &error ),
                           "GetCustomDesignRules failed: " + error );

    BOOST_CHECK( response.status() == kiapi::board::commands::CRS_VALID );
    BOOST_CHECK_GT( response.rules_size(), 0 );

    bool foundFixtureRule = false;

    for( const kiapi::board::CustomRule& rule : response.rules() )
    {
        if( rule.name() == "myrule" )
        {
            foundFixtureRule = true;
            BOOST_CHECK_EQUAL( rule.condition(), "A.Name == 'test'" );
            BOOST_CHECK_EQUAL( rule.constraints_size(), 2 );
            BOOST_REQUIRE( !rule.comments().empty() );
            break;
        }
    }

    BOOST_CHECK( foundFixtureRule );
}


BOOST_FIXTURE_TEST_CASE( SetCustomDesignRules_RoundTripSingleRule, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    TEMP_KITCHEN_SINK_COPY fixtureCopy;
    wxString               copyError;

    BOOST_REQUIRE_MESSAGE( fixtureCopy.Create( &copyError ), copyError );

    kiapi::common::types::DocumentSpecifier document;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( fixtureCopy.BoardPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    kiapi::board::commands::CustomRulesResponse response;
    wxString                                    error;

    BOOST_REQUIRE_MESSAGE( SendGetCustomDesignRules( Client(), document, &response, &error ),
                           "GetCustomDesignRules failed: " + error );

    BOOST_CHECK( response.status() == kiapi::board::commands::CRS_VALID );
    BOOST_CHECK_GT( response.rules_size(), 0 );

    kiapi::board::commands::SetCustomDesignRules setRequest;
    *setRequest.mutable_board() = document;

    setRequest.mutable_rules()->CopyFrom( response.rules() );

    kiapi::board::CustomRule* rule = setRequest.add_rules();
    rule->set_name( "api_roundtrip_rule" );
    rule->set_condition( "A.NetClass == 'HV'" );
    rule->set_layer_mode( kiapi::board::CRLM_OUTER );
    rule->set_severity( kiapi::common::types::RS_WARNING );

    kiapi::board::CustomRuleConstraint* annular = rule->add_constraints();
    annular->set_type( kiapi::board::CRCT_TRACK_WIDTH );
    annular->mutable_numeric()->set_min( 3000000 );
    annular->mutable_numeric()->set_opt( 4000000 );
    annular->mutable_numeric()->set_max( 5000000 );

    kiapi::board::CustomRuleConstraint* disallow = rule->add_constraints();
    disallow->set_type( kiapi::board::CRCT_DISALLOW );
    disallow->mutable_disallow()->add_types( kiapi::board::CRDT_BLIND_VIAS );

    kiapi::common::ApiResponse setApiResponse;

    BOOST_REQUIRE_MESSAGE( Client().SendCommand( setRequest, &setApiResponse ),
                           "SetCustomDesignRules failed to send: " + Client().LastError() );
    BOOST_REQUIRE( setApiResponse.status().status() == kiapi::common::AS_OK );

    kiapi::board::commands::CustomRulesResponse setResponse;
    BOOST_REQUIRE( setApiResponse.message().UnpackTo( &setResponse ) );

    int num_rules = setResponse.rules_size();
    BOOST_CHECK( setResponse.status() == kiapi::board::commands::CRS_VALID );
    BOOST_CHECK_EQUAL( num_rules, response.rules_size() + 1 );
    BOOST_CHECK_EQUAL( setResponse.rules( num_rules - 1 ).name(), "api_roundtrip_rule" );
}


BOOST_FIXTURE_TEST_CASE( SetCustomDesignRules_RoundTripIsLossless, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    TEMP_KITCHEN_SINK_COPY fixtureCopy;
    wxString               copyError;

    BOOST_REQUIRE_MESSAGE( fixtureCopy.Create( &copyError, wxS( "issue25846/custom_rules.kicad_dru" ) ),
                           copyError );

    kiapi::common::types::DocumentSpecifier document;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( fixtureCopy.BoardPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    kiapi::board::commands::CustomRulesResponse getResponse;
    wxString                                    error;

    BOOST_REQUIRE_MESSAGE( SendGetCustomDesignRules( Client(), document, &getResponse, &error ),
                           "GetCustomDesignRules failed: " + error );
    BOOST_REQUIRE( getResponse.status() == kiapi::board::commands::CRS_VALID );
    BOOST_REQUIRE_GT( getResponse.rules_size(), 0 );

    bool sawReturnPath = false;

    for( const kiapi::board::CustomRule& rule : getResponse.rules() )
    {
        for( const kiapi::board::CustomRuleConstraint& constraint : rule.constraints() )
        {
            if( constraint.type() != kiapi::board::CRCT_NET_CHAIN_RETURN_PATH )
                continue;

            sawReturnPath = true;
            BOOST_CHECK_EQUAL( constraint.return_path().reference_layer(), "B.Cu" );
            BOOST_CHECK_EQUAL( constraint.return_path().reference_net(), "GND" );
        }
    }

    BOOST_CHECK( sawReturnPath );

    kiapi::board::commands::SetCustomDesignRules setRequest;
    *setRequest.mutable_board() = document;
    setRequest.mutable_rules()->CopyFrom( getResponse.rules() );

    kiapi::common::ApiResponse setApiResponse;

    BOOST_REQUIRE_MESSAGE( Client().SendCommand( setRequest, &setApiResponse ),
                           "SetCustomDesignRules failed to send: " + Client().LastError() );
    BOOST_REQUIRE_MESSAGE( setApiResponse.status().status() == kiapi::common::AS_OK,
                           setApiResponse.status().error_message() );

    kiapi::board::commands::CustomRulesResponse setResponse;
    BOOST_REQUIRE( setApiResponse.message().UnpackTo( &setResponse ) );
    BOOST_REQUIRE( setResponse.status() == kiapi::board::commands::CRS_VALID );
    BOOST_REQUIRE_EQUAL( setResponse.rules_size(), getResponse.rules_size() );

    for( int ii = 0; ii < getResponse.rules_size(); ++ii )
    {
        BOOST_CHECK_MESSAGE( setResponse.rules( ii ).SerializeAsString() == getResponse.rules( ii ).SerializeAsString(),
                             getResponse.rules( ii ).name() << " changed in the round trip" );
    }
}


BOOST_FIXTURE_TEST_CASE( OpenProjectWithBoardAndSchematic, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    wxString testDataDir = wxString::FromUTF8( KI_TEST::GetTestDataRootDir() ) + wxS( "cli/basic_test/" );

    kiapi::common::types::DocumentSpecifier projectDoc;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( testDataDir + wxS( "basic_test.kicad_pro" ),
                                                  kiapi::common::types::DOCTYPE_PROJECT, &projectDoc ),
                           "OpenDocument for project failed: " + Client().LastError() );

    BOOST_REQUIRE( projectDoc.type() == kiapi::common::types::DOCTYPE_PROJECT );

    kiapi::common::types::DocumentSpecifier boardDoc;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( testDataDir + wxS( "basic_test.kicad_pcb" ),
                                                  kiapi::common::types::DOCTYPE_PCB, &boardDoc ),
                           "OpenDocument for board failed: " + Client().LastError() );

    BOOST_REQUIRE( boardDoc.type() == kiapi::common::types::DOCTYPE_PCB );
    BOOST_REQUIRE( !boardDoc.board_filename().empty() );

    int footprintCount = 0;
    BOOST_REQUIRE_MESSAGE( Client().GetItemsCount( boardDoc, kiapi::common::types::KOT_PCB_FOOTPRINT, &footprintCount ),
                           "GetItems for board failed: " + Client().LastError() );
    BOOST_CHECK_GT( footprintCount, 0 );

    kiapi::common::types::DocumentSpecifier schDoc;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( testDataDir + wxS( "basic_test.kicad_sch" ),
                                                  kiapi::common::types::DOCTYPE_SCHEMATIC, &schDoc ),
                           "OpenDocument for schematic failed: " + Client().LastError() );

    BOOST_REQUIRE( schDoc.type() == kiapi::common::types::DOCTYPE_SCHEMATIC );

    // Verify the board is still open by querying it again.
    footprintCount = 0;
    BOOST_REQUIRE_MESSAGE( Client().GetItemsCount( boardDoc, kiapi::common::types::KOT_PCB_FOOTPRINT, &footprintCount ),
                           "GetItems for board after opening schematic failed: " + Client().LastError() );
    BOOST_CHECK_GT( footprintCount, 0 );

    // Verify that opening a document from a different project is rejected.
    wxString otherDataDir = wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() );

    kiapi::common::types::DocumentSpecifier otherBoardDoc;

    BOOST_REQUIRE_MESSAGE( !Client().OpenDocument( otherDataDir + wxS( "api_kitchen_sink.kicad_pcb" ),
                                                   kiapi::common::types::DOCTYPE_PCB, &otherBoardDoc ),
                           "OpenDocument for a different-project board should have failed" );

    BOOST_CHECK( Client().LastError().Contains( wxS( "already open" ) ) );
}


BOOST_FIXTURE_TEST_CASE( CreateDocument, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    auto test =
        [&]( kiapi::common::types::DocumentType aType, const wxString& aExpectedExt )
        {
            KI_TEST::SCOPED_TEMP_DIR tempDir( "kicad_api_e2e_createdoc" );

            wxString   tempFn = tempDir.ChildPathStr( "new_doc" );
            wxFileName fileWithExt( tempDir.ChildPathStr( "new_doc" + aExpectedExt ) );
            wxFileName projectWithExt( tempDir.ChildPathStr( "new_doc.kicad_pro" ) );

            kiapi::common::types::DocumentSpecifier document;

            BOOST_REQUIRE_MESSAGE( Client().CreateDocument( tempFn, aType, &document ),
                                   "CreateDocument failed: " + Client().LastError() );

            BOOST_CHECK( document.type() == aType );
            BOOST_CHECK( document.project().name() == projectWithExt.GetName() );
            BOOST_CHECK( document.project().path() == projectWithExt.GetPath( wxPATH_GET_SEPARATOR | wxPATH_GET_VOLUME ) );

            kiapi::common::ApiResponse response;
            kiapi::common::commands::GetDocumentModifiedState state;
            state.mutable_document()->CopyFrom( document );
            BOOST_CHECK( Client().SendCommand( state, &response ) );

            // Just creating the document doesn't save it
            BOOST_CHECK( !wxFileName( fileWithExt ).FileExists() );
            BOOST_CHECK( !wxFileName( projectWithExt ).FileExists() );

            kiapi::common::commands::SaveDocument save;
            save.mutable_document()->CopyFrom( document );
            BOOST_CHECK( Client().SendCommand( save, &response ) );

            BOOST_CHECK( wxFileName( fileWithExt ).FileExists() );
            BOOST_CHECK( wxFileName( projectWithExt ).FileExists() );
        };

    std::map<kiapi::common::types::DocumentType, wxString> cases = {
        { kiapi::common::types::DOCTYPE_PCB, wxS( ".kicad_pcb" )},
        { kiapi::common::types::DOCTYPE_SCHEMATIC, wxS( ".kicad_sch" ) }
    };

    for( const auto& [docType, ext] : cases )
    {
        BOOST_TEST_CONTEXT( magic_enum::enum_name( docType ) )
        {
            test( docType, ext );
        }
    }
}


BOOST_FIXTURE_TEST_CASE( CreateDocumentRejectsUnsavedModifications, API_SERVER_E2E_FIXTURE )
{
    using namespace kiapi::common::commands;

    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    auto test =
        [&]( kiapi::common::types::DocumentType aType, const wxString& aExistingPath )
        {
            KI_TEST::SCOPED_TEMP_DIR tempDir( "kicad_api_e2e_createdoc" );
            wxString                 docFileName = tempDir.ChildPathStr( "new_doc" );

            kiapi::common::types::DocumentSpecifier existingDoc;

            BOOST_REQUIRE_MESSAGE( Client().OpenDocument( aExistingPath, aType, &existingDoc ),
                                   "OpenDocument failed: " + Client().LastError() );

            SetPageSettings modify;
            modify.mutable_document()->CopyFrom( existingDoc );
            modify.mutable_page_settings()->set_page_size( kiapi::common::types::PS_A4 );
            modify.mutable_page_settings()->set_orientation( kiapi::common::types::PO_PORTRAIT );
            kiapi::common::ApiResponse response;
            BOOST_CHECK( Client().SendCommand( modify, &response ) );

            GetDocumentModifiedState stateQuery;
            stateQuery.mutable_document()->CopyFrom( existingDoc );
            BOOST_CHECK( Client().SendCommand( stateQuery, &response ) );
            GetDocumentModifiedStateResponse state;
            BOOST_CHECK( response.message().UnpackTo( &state ) );
            BOOST_CHECK( state.state() == DocumentModifiedState::DMS_MODIFIED );

            kiapi::common::types::DocumentSpecifier newDoc;

            BOOST_REQUIRE( !Client().CreateDocument( docFileName, aType, &newDoc ) );

            BOOST_CHECK( Client().LastError().Contains( wxS( "save or revert" ) ) );

            kiapi::common::commands::RevertDocument revert;
            revert.mutable_document()->CopyFrom( existingDoc );
            BOOST_CHECK( Client().SendCommand( revert, &response ) );

            BOOST_REQUIRE( Client().CreateDocument( docFileName, aType, &newDoc ) );

            BOOST_CHECK( Client().CloseAllDocuments() );
        };

    std::map<kiapi::common::types::DocumentType, wxString> cases = {
        { kiapi::common::types::DOCTYPE_PCB,
          wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() ) + wxS( "api_kitchen_sink.kicad_pcb" ) },
        { kiapi::common::types::DOCTYPE_SCHEMATIC,
          wxString::FromUTF8( KI_TEST::GetEeschemaTestDataDir() ) + wxS( "api_kitchen_sink.kicad_sch" ) }
    };

    for( const auto& [docType, path] : cases )
    {
        BOOST_TEST_CONTEXT( magic_enum::enum_name( docType ) )
        {
            test( docType, path );
        }
    }
}


BOOST_FIXTURE_TEST_CASE( SaveDocumentAs, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    auto test =
            [&]( kiapi::common::types::DocumentType aType, const wxString& aSourcePath,
                 const wxString& aSourceName, const wxString& aDocumentExt )
            {
                KI_TEST::SCOPED_TEMP_DIR tempDir( "kicad_api_e2e_saveas" );

                wxString sourceCopy = tempDir.ChildPathStr( aSourceName );
                BOOST_REQUIRE( wxCopyFile( aSourcePath, sourceCopy, true ) );

                kiapi::common::types::DocumentSpecifier document;

                BOOST_REQUIRE_MESSAGE( Client().OpenDocument( sourceCopy, aType, &document ),
                                       "OpenDocument failed: " + Client().LastError() );

                wxFileName newDocFile( tempDir.ChildPathStr( "renamed" + aDocumentExt ) );
                wxFileName newProjectFile( tempDir.ChildPathStr( "renamed.kicad_pro" ) );

                kiapi::common::commands::SaveDocumentAs saveAs;
                saveAs.mutable_document()->CopyFrom( document );
                saveAs.set_path( tempDir.ChildPathStr( "renamed" ).ToStdString() );

                kiapi::common::ApiResponse response;
                BOOST_REQUIRE_MESSAGE( Client().SendCommand( saveAs, &response ),
                                       "SaveDocumentAs failed to send: " + Client().LastError() );
                BOOST_REQUIRE( response.status().status() == kiapi::common::AS_OK );

                BOOST_CHECK( newDocFile.FileExists() );
                BOOST_CHECK( newProjectFile.FileExists() );

                kiapi::common::commands::GetOpenDocuments openDocs;
                openDocs.set_type( aType );
                BOOST_REQUIRE( Client().SendCommand( openDocs, &response ) );

                kiapi::common::commands::GetOpenDocumentsResponse docsResponse;
                BOOST_REQUIRE( response.message().UnpackTo( &docsResponse ) );
                BOOST_REQUIRE_EQUAL( docsResponse.documents_size(), 1 );

                kiapi::common::types::DocumentSpecifier renamedDoc = docsResponse.documents( 0 );

                // TODO(JE) clean up
                // pcb reports the project directory without a trailing separator, schematic via
                // PackProject which uses GetProjectPath() including the separator
                wxString expectedProjectPath = ( aType == kiapi::common::types::DOCTYPE_PCB )
                                                   ? newProjectFile.GetPath()
                                                   : newProjectFile.GetPath( wxPATH_GET_SEPARATOR | wxPATH_GET_VOLUME );

                BOOST_CHECK_EQUAL( renamedDoc.project().path(), expectedProjectPath.ToStdString() );
                BOOST_CHECK_EQUAL( renamedDoc.project().name(), newProjectFile.GetName().ToStdString() );

                if( aType == kiapi::common::types::DOCTYPE_PCB )
                    BOOST_CHECK_EQUAL( renamedDoc.board_filename(), newDocFile.GetFullName().ToStdString() );

                // The old specifier must now be rejected: the document identity has changed
                kiapi::common::commands::GetDocumentModifiedState stateQuery;
                stateQuery.mutable_document()->CopyFrom( document );
                BOOST_CHECK( Client().SendCommand( stateQuery, &response ) );
                BOOST_CHECK( response.status().status() != kiapi::common::AS_OK );

                // The new specifier works, and saving to the new location succeeds
                stateQuery.mutable_document()->CopyFrom( renamedDoc );
                BOOST_CHECK( Client().SendCommand( stateQuery, &response ) );
                BOOST_REQUIRE( response.status().status() == kiapi::common::AS_OK );

                kiapi::common::commands::GetDocumentModifiedStateResponse state;
                BOOST_REQUIRE( response.message().UnpackTo( &state ) );
                BOOST_CHECK( state.state() == kiapi::common::commands::DocumentModifiedState::DMS_UNMODIFIED );

                kiapi::common::commands::SaveDocument save;
                save.mutable_document()->CopyFrom( renamedDoc );
                BOOST_CHECK( Client().SendCommand( save, &response ) );
                BOOST_CHECK( response.status().status() == kiapi::common::AS_OK );

                // Closing with the new specifier must succeed; the server's bookkeeping follows the rename
                kiapi::common::ApiStatusCode closeStatus = kiapi::common::AS_UNKNOWN;
                BOOST_REQUIRE_MESSAGE( Client().CloseDocument( &renamedDoc, &closeStatus ),
                                       "CloseDocument after SaveAs failed: " + Client().LastError() );
                BOOST_CHECK_EQUAL( closeStatus, kiapi::common::AS_OK );
            };

    struct SaveAsCase
    {
        wxString sourcePath;
        wxString sourceName;
        wxString documentExt;
    };

    std::map<kiapi::common::types::DocumentType, SaveAsCase> cases = {
        { kiapi::common::types::DOCTYPE_PCB,
          { wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() ) + wxS( "api_kitchen_sink.kicad_pcb" ),
            wxS( "api_kitchen_sink.kicad_pcb" ), wxS( ".kicad_pcb" ) } },
        { kiapi::common::types::DOCTYPE_SCHEMATIC,
          { wxString::FromUTF8( KI_TEST::GetEeschemaTestDataDir() ) + wxS( "api_kitchen_sink.kicad_sch" ),
            wxS( "api_kitchen_sink.kicad_sch" ), wxS( ".kicad_sch" ) } }
    };

    for( const auto& [docType, source] : cases )
    {
        BOOST_TEST_CONTEXT( magic_enum::enum_name( docType ) )
        {
            test( docType, source.sourcePath, source.sourceName, source.documentExt );
        }
    }
}


BOOST_FIXTURE_TEST_CASE( SaveCopyOfDocumentProjectAndRules, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    TEMP_KITCHEN_SINK_COPY copy;
    wxString               error;
    BOOST_REQUIRE_MESSAGE( copy.Create( &error ), error );

    kiapi::common::types::DocumentSpecifier document;
    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( copy.BoardPath(), &document ),
                           "OpenDocument failed: " + Client().LastError() );

    wxFileName boardFile( copy.BoardPath() );
    wxString   dir = boardFile.GetPath();

    auto sendCopy = [&]( const wxString& aBoardPath, bool aIncludeProject, bool aOverwrite )
    {
        kiapi::common::commands::SaveCopyOfDocument request;
        request.mutable_document()->CopyFrom( document );
        request.set_path( aBoardPath.ToStdString() );
        request.mutable_options()->set_overwrite( aOverwrite );
        request.mutable_options()->set_include_project( aIncludeProject );

        kiapi::common::ApiResponse response;
        BOOST_REQUIRE( Client().SendCommand( request, &response ) );
        return response.status();
    };

    auto readFile = []( const wxString& aPath )
    {
        wxFFile  file( aPath, "rb" );
        wxString contents;
        BOOST_REQUIRE( file.IsOpened() );
        BOOST_REQUIRE( file.ReadAll( &contents ) );
        return contents;
    };

    wxFileName copyPcb( dir, "copy.kicad_pcb" );
    wxFileName copyPro( dir, "copy.kicad_pro" );
    wxFileName copyRules( dir, "copy.kicad_dru" );

    BOOST_CHECK_EQUAL( sendCopy( copyPcb.GetFullPath(), true, true ).status(), kiapi::common::AS_OK );
    BOOST_CHECK( copyPcb.FileExists() );
    BOOST_CHECK( copyPro.FileExists() );
    BOOST_CHECK( copyRules.FileExists() );

    // Repeating the copy with overwrite replaces existing project/rules as well as the board
    wxFFile proFile( copyPro.GetFullPath(), "wb" );
    BOOST_REQUIRE( proFile.Write( "sentinel project" ) );
    proFile.Close();

    wxFFile rulesFile( copyRules.GetFullPath(), "wb" );
    BOOST_REQUIRE( rulesFile.Write( "sentinel rules" ) );
    rulesFile.Close();

    BOOST_CHECK_EQUAL( sendCopy( copyPcb.GetFullPath(), true, true ).status(), kiapi::common::AS_OK );
    BOOST_CHECK_NE( readFile( copyPro.GetFullPath() ), wxS( "sentinel project" ) );
    BOOST_CHECK_NE( readFile( copyRules.GetFullPath() ), wxS( "sentinel rules" ) );

    // Without overwrite, existing project/rules beside a new board target are left alone
    wxFileName keepPcb( dir, "keep_existing.kicad_pcb" );
    wxFileName keepPro( dir, "keep_existing.kicad_pro" );
    wxFileName keepRules( dir, "keep_existing.kicad_dru" );

    wxFFile keepProFile( keepPro.GetFullPath(), "wb" );
    BOOST_REQUIRE( keepProFile.Write( "keep sentinel project" ) );
    keepProFile.Close();

    wxFFile keepRulesFile( keepRules.GetFullPath(), "wb" );
    BOOST_REQUIRE( keepRulesFile.Write( "keep sentinel rules" ) );
    keepRulesFile.Close();

    BOOST_CHECK_EQUAL( sendCopy( keepPcb.GetFullPath(), true, false ).status(), kiapi::common::AS_OK );
    BOOST_CHECK( keepPcb.FileExists() );
    BOOST_CHECK_EQUAL( readFile( keepPro.GetFullPath() ), wxS( "keep sentinel project" ) );
    BOOST_CHECK_EQUAL( readFile( keepRules.GetFullPath() ), wxS( "keep sentinel rules" ) );

    // Without include_project, neither project nor rules may be written beside the copied board
    wxFileName noProjectPcb( dir, "no_project.kicad_pcb" );
    wxFileName noProjectPro( dir, "no_project.kicad_pro" );
    wxFileName noProjectRules( dir, "no_project.kicad_dru" );

    BOOST_CHECK_EQUAL( sendCopy( noProjectPcb.GetFullPath(), false, true ).status(), kiapi::common::AS_OK );
    BOOST_CHECK( noProjectPcb.FileExists() );
    BOOST_CHECK( !noProjectPro.FileExists() );
    BOOST_CHECK( !noProjectRules.FileExists() );
}


BOOST_FIXTURE_TEST_CASE( SaveDocumentAsRejectsBadRequests, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    wxString sourcePath = wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() ) + wxS( "api_kitchen_sink.kicad_pcb" );

    KI_TEST::SCOPED_TEMP_DIR tempDir( "kicad_api_e2e_saveas_reject" );

    kiapi::common::types::DocumentSpecifier document;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( sourcePath, &document ),
                           "OpenDocument failed: " + Client().LastError() );

    kiapi::common::ApiResponse response;

    // An empty path is invalid
    kiapi::common::commands::SaveDocumentAs emptyPath;
    emptyPath.mutable_document()->CopyFrom( document );
    BOOST_CHECK( Client().SendCommand( emptyPath, &response ) );
    BOOST_CHECK( response.status().status() == kiapi::common::AS_BAD_REQUEST );
    BOOST_CHECK( wxString( response.status().error_message() ).Contains( wxS( "path is required" ) ) );

    // A stale document specifier is rejected by validation before any file is written
    kiapi::common::commands::SaveDocumentAs staleDoc;
    staleDoc.mutable_document()->CopyFrom( document );
    staleDoc.mutable_document()->set_board_filename( "no_such_board.kicad_pcb" );
    staleDoc.set_path( tempDir.ChildPathStr( "never_written" ).ToStdString() );
    BOOST_CHECK( Client().SendCommand( staleDoc, &response ) );
    BOOST_CHECK( response.status().status() == kiapi::common::AS_BAD_REQUEST );

    BOOST_CHECK( !wxFileName( tempDir.ChildPathStr( "never_written.kicad_pcb" ) ).FileExists() );

    Client().CloseAllDocuments();
}


BOOST_FIXTURE_TEST_CASE( SaveDocumentAsSwitchesProject, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    wxString sourcePath = wxString::FromUTF8( KI_TEST::GetPcbnewTestDataDir() ) + wxS( "api_kitchen_sink.kicad_pcb" );

    KI_TEST::SCOPED_TEMP_DIR tempDir( "kicad_api_e2e_saveas_project" );

    kiapi::common::types::DocumentSpecifier document;

    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( sourcePath, &document ),
                           "OpenDocument failed: " + Client().LastError() );

    // Save into a new subdirectory: the document and its project move there
    wxString subdir = tempDir.CreateChildDirStr( "subdir" );

    kiapi::common::commands::SaveDocumentAs saveAs;
    saveAs.mutable_document()->CopyFrom( document );
    saveAs.set_path( ( subdir + wxS( "/moved" ) ).ToStdString() );

    kiapi::common::ApiResponse response;
    BOOST_REQUIRE_MESSAGE( Client().SendCommand( saveAs, &response ),
                           "SaveDocumentAs failed to send: " + Client().LastError() );
    BOOST_REQUIRE( response.status().status() == kiapi::common::AS_OK );

    BOOST_CHECK( wxFileName( subdir + wxS( "/moved.kicad_pcb" ) ).FileExists() );
    BOOST_CHECK( wxFileName( subdir + wxS( "/moved.kicad_pro" ) ).FileExists() );

    // The project must have switched
    kiapi::common::types::DocumentSpecifier otherBoard;
    BOOST_REQUIRE_MESSAGE( !Client().OpenDocument( sourcePath, &otherBoard ),
                           "Opening a board from the old project directory should have failed" );
    BOOST_CHECK( Client().LastError().Contains( wxS( "already open" ) ) );

    Client().CloseAllDocuments();
}


BOOST_FIXTURE_TEST_CASE( AnnotationRoundTrip, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    KI_TEST::SCOPED_TEMP_DIR tempDir( "kicad_api_annotation" );

    const wxString sourceDir = wxString::FromUTF8( KI_TEST::GetTestDataRootDir() ) + wxS( "cli/basic_test/" );

    const wxString fixtureFiles[] = { wxS( "basic_test.kicad_pro" ),
                                      wxS( "basic_test.kicad_sch" ),
                                      wxS( "basic_test.kicad_pcb" ) };

    for( const wxString& name : fixtureFiles )
    {
        wxFileName destination( tempDir.PathStr(), name );
        BOOST_REQUIRE( wxCopyFile( sourceDir + name, destination.GetFullPath(), true ) );
    }

    wxFileName schFile( tempDir.PathStr(), wxS( "basic_test.kicad_sch" ) );
    wxFileName pcbFile( tempDir.PathStr(), wxS( "basic_test.kicad_pcb" ) );

    kiapi::common::types::DocumentSpecifier schematic;
    kiapi::common::types::DocumentSpecifier board;

    BOOST_REQUIRE_MESSAGE(
            Client().OpenDocument( schFile.GetFullPath(), kiapi::common::types::DOCTYPE_SCHEMATIC, &schematic ),
            "OpenDocument(schematic) failed: " + Client().LastError() );
    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( pcbFile.GetFullPath(), kiapi::common::types::DOCTYPE_PCB, &board ),
                           "OpenDocument(board) failed: " + Client().LastError() );

    kiapi::common::ApiResponse response;

    kiapi::common::commands::UpdateBoardFromSchematic forward;
    *forward.mutable_board() = board;
    *forward.mutable_schematic() = schematic;
    forward.mutable_settings()->set_match_mode( kiapi::common::commands::AMM_UUID );

    forward.mutable_settings()->set_dry_run( true );
    BOOST_REQUIRE_MESSAGE( Client().SendCommand( forward, &response ),
                           "forward dry run failed to send: " + Client().LastError() );
    BOOST_REQUIRE_EQUAL( response.status().status(), kiapi::common::AS_OK );

    kiapi::common::commands::ForwardAnnotationResponse forwardResponse;
    BOOST_REQUIRE( response.message().UnpackTo( &forwardResponse ) );
    BOOST_CHECK( !forwardResponse.report().empty() );

    forward.mutable_settings()->set_dry_run( false );
    BOOST_REQUIRE_MESSAGE( Client().SendCommand( forward, &response ),
                           "forward failed to send: " + Client().LastError() );
    BOOST_REQUIRE_EQUAL( response.status().status(), kiapi::common::AS_OK );

    kiapi::common::commands::GetItems getFootprints;
    *getFootprints.mutable_header()->mutable_document() = board;
    getFootprints.add_types( kiapi::common::types::KOT_PCB_FOOTPRINT );
    BOOST_REQUIRE( Client().SendCommand( getFootprints, &response ) );
    BOOST_REQUIRE_EQUAL( response.status().status(), kiapi::common::AS_OK );

    kiapi::common::commands::GetItemsResponse footprintItems;
    BOOST_REQUIRE( response.message().UnpackTo( &footprintItems ) );
    BOOST_REQUIRE_GT( footprintItems.items_size(), 0 );

    kiapi::board::types::FootprintInstance footprint;
    BOOST_REQUIRE( footprintItems.items( 0 ).UnpackTo( &footprint ) );

    const std::string footprintRef = footprint.reference_field().text().text().text();
    BOOST_REQUIRE( !footprintRef.empty() );

    footprint.mutable_value_field()->mutable_text()->mutable_text()->set_text( "CHANGED" );

    kiapi::common::commands::UpdateItems updateFootprint;
    *updateFootprint.mutable_header()->mutable_document() = board;
    BOOST_REQUIRE( updateFootprint.add_items()->PackFrom( footprint ) );
    BOOST_REQUIRE( Client().SendCommand( updateFootprint, &response ) );
    BOOST_REQUIRE_EQUAL( response.status().status(), kiapi::common::AS_OK );

    kiapi::common::commands::UpdateItemsResponse updateResponse;
    BOOST_REQUIRE( response.message().UnpackTo( &updateResponse ) );
    BOOST_REQUIRE_EQUAL( updateResponse.updated_items_size(), 1 );
    BOOST_CHECK_EQUAL( updateResponse.updated_items( 0 ).status().code(), kiapi::common::commands::ISC_OK );

    auto footprintValue = [&]() -> std::string
    {
        kiapi::common::commands::GetItems request;
        *request.mutable_header()->mutable_document() = board;
        request.add_types( kiapi::common::types::KOT_PCB_FOOTPRINT );

        kiapi::common::ApiResponse reply;
        BOOST_REQUIRE( Client().SendCommand( request, &reply ) );

        kiapi::common::commands::GetItemsResponse items;
        BOOST_REQUIRE( reply.message().UnpackTo( &items ) );

        for( const google::protobuf::Any& any : items.items() )
        {
            kiapi::board::types::FootprintInstance candidate;

            if( any.UnpackTo( &candidate ) && candidate.reference_field().text().text().text() == footprintRef )
            {
                return candidate.value_field().text().text().text();
            }
        }

        return {};
    };

    auto schematicValue = [&]() -> std::string
    {
        kiapi::common::commands::GetItems request;
        *request.mutable_header()->mutable_document() = schematic;
        request.add_types( kiapi::common::types::KOT_SCH_SYMBOL );

        kiapi::common::ApiResponse reply;
        BOOST_REQUIRE( Client().SendCommand( request, &reply ) );

        kiapi::common::commands::GetItemsResponse items;
        BOOST_REQUIRE( reply.message().UnpackTo( &items ) );

        for( const google::protobuf::Any& any : items.items() )
        {
            kiapi::schematic::types::SchematicSymbolInstance candidate;

            if( any.UnpackTo( &candidate ) && candidate.reference_field().text().text() == footprintRef )
            {
                return candidate.value_field().text().text();
            }
        }

        return {};
    };

    BOOST_CHECK_NE( schematicValue(), "CHANGED" );

    kiapi::common::commands::UpdateSchematicFromBoard back;
    *back.mutable_schematic() = schematic;
    *back.mutable_board() = board;
    back.mutable_settings()->set_reference_mode( kiapi::common::commands::BARM_UPDATE_REFERENCES );
    back.mutable_settings()->set_update_values( true );

    back.mutable_settings()->set_dry_run( true );
    BOOST_REQUIRE_MESSAGE( Client().SendCommand( back, &response ),
                           "back dry run failed to send: " + Client().LastError() );
    BOOST_REQUIRE_EQUAL( response.status().status(), kiapi::common::AS_OK );

    kiapi::common::commands::BackAnnotationResponse backResponse;
    BOOST_REQUIRE( response.message().UnpackTo( &backResponse ) );
    BOOST_CHECK_GT( backResponse.change_count(), 0 );
    BOOST_CHECK_NE( schematicValue(), "CHANGED" );

    back.mutable_settings()->set_dry_run( false );
    BOOST_REQUIRE_MESSAGE( Client().SendCommand( back, &response ), "back failed to send: " + Client().LastError() );
    BOOST_REQUIRE_EQUAL( response.status().status(), kiapi::common::AS_OK );
    BOOST_CHECK_EQUAL( schematicValue(), "CHANGED" );

    BOOST_REQUIRE( Client().SaveDocument( board ) );
    BOOST_REQUIRE( Client().SaveDocument( schematic ) );
    BOOST_REQUIRE( Client().CloseAllDocuments() );

    BOOST_REQUIRE_MESSAGE(
            Client().OpenDocument( schFile.GetFullPath(), kiapi::common::types::DOCTYPE_SCHEMATIC, &schematic ),
            "reopen schematic failed: " + Client().LastError() );
    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( pcbFile.GetFullPath(), kiapi::common::types::DOCTYPE_PCB, &board ),
                           "reopen board failed: " + Client().LastError() );

    BOOST_CHECK_EQUAL( schematicValue(), "CHANGED" );
    BOOST_CHECK_EQUAL( footprintValue(), "CHANGED" );

    kiapi::internal::GenerateNetlistRequest internalRequest;
    *internalRequest.mutable_document() = board;
    BOOST_REQUIRE( Client().SendCommand( internalRequest, &response ) );
    BOOST_CHECK_EQUAL( response.status().status(), kiapi::common::AS_UNHANDLED );
}

BOOST_FIXTURE_TEST_CASE( LibraryTableEntries, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    TEMP_KITCHEN_SINK_COPY copy;
    wxString                error;
    BOOST_REQUIRE_MESSAGE( copy.Create( &error ), error );
    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( copy.BoardPath() ), Client().LastError() );

    using namespace kiapi::common::commands;
    using namespace kiapi::common::types;

    auto sendCommand = [&]( const auto& aRequest ) -> kiapi::common::ApiResponse
    {
        kiapi::common::ApiResponse reply;
        BOOST_REQUIRE_MESSAGE( Client().SendCommand( aRequest, &reply ), Client().LastError() );
        return reply;
    };

    auto sendTableCommand = [&]( const auto& aRequest ) -> LibraryCommandStatus
    {
        kiapi::common::ApiResponse reply = sendCommand( aRequest );
        BOOST_REQUIRE_EQUAL( reply.status().status(), kiapi::common::AS_OK );

        LibraryCommandStatus status;
        BOOST_REQUIRE( reply.message().UnpackTo( &status ) );
        return status;
    };

    auto getTable = [&]( LibraryType aType, LibraryTableScope aScope ) -> LibraryTableResponse
    {
        GetLibraryTable request;
        request.set_type( aType );
        request.set_scope( aScope );

        kiapi::common::ApiResponse reply = sendCommand( request );
        BOOST_REQUIRE_EQUAL( reply.status().status(), kiapi::common::AS_OK );

        LibraryTableResponse response;
        BOOST_REQUIRE( reply.message().UnpackTo( &response ) );
        return response;
    };

    LibraryTableResponse table = getTable( LT_FOOTPRINT, LTS_PROJECT );
    BOOST_CHECK( table.table().valid() );
    BOOST_CHECK( table.table().path().ends_with( "fp-lib-table" ) );
    BOOST_CHECK_EQUAL( table.rows_size(), 0 );

    LibraryTableEntry entry;
    entry.set_nickname( "ApiTestLib" );
    entry.set_uri( "${KIPRJMOD}/ApiTestLib.pretty" );
    entry.set_type( LT_FOOTPRINT );
    entry.set_scope( LTS_PROJECT );
    entry.set_description( "Created by API test" );

    AddLibraryTableEntry add;
    *add.mutable_entry() = entry;
    add.set_scope( LTS_PROJECT );
    BOOST_CHECK_EQUAL( sendTableCommand( add ).code(), LibraryCommandStatus::LCS_OK );

    table = getTable( LT_FOOTPRINT, LTS_PROJECT );
    BOOST_REQUIRE_EQUAL( table.rows_size(), 1 );
    BOOST_CHECK_EQUAL( table.rows( 0 ).nickname(), "ApiTestLib" );
    BOOST_CHECK_EQUAL( table.rows( 0 ).uri(), "${KIPRJMOD}/ApiTestLib.pretty" );
    BOOST_CHECK_EQUAL( table.rows( 0 ).description(), "Created by API test" );
    BOOST_CHECK_EQUAL( table.rows( 0 ).plugin_type(), "KiCad" );
    BOOST_CHECK_EQUAL( table.rows( 0 ).scope(), LTS_PROJECT );

    BOOST_CHECK_EQUAL( sendTableCommand( add ).code(), LibraryCommandStatus::LCS_ALREADY_EXISTS );

    LibraryTableEntry updated = entry;
    updated.set_description( "Updated description" );
    updated.set_disabled( true );
    updated.set_hidden( true );
    ( *updated.mutable_options() )["key"] = "value";

    UpdateLibraryTableEntry update;
    *update.mutable_entry() = updated;
    update.set_scope( LTS_PROJECT );
    BOOST_CHECK_EQUAL( sendTableCommand( update ).code(), LibraryCommandStatus::LCS_OK );

    table = getTable( LT_FOOTPRINT, LTS_PROJECT );
    BOOST_REQUIRE_EQUAL( table.rows_size(), 1 );
    BOOST_CHECK_EQUAL( table.rows( 0 ).description(), "Updated description" );
    BOOST_CHECK( table.rows( 0 ).disabled() );
    BOOST_CHECK( table.rows( 0 ).hidden() );
    BOOST_CHECK_EQUAL( table.rows( 0 ).options().at( "key" ), "value" );
    BOOST_CHECK_EQUAL( table.rows( 0 ).plugin_type(), "KiCad" );

    wxFileName tableFile( wxString::FromUTF8( table.table().path() ) );
    BOOST_CHECK( tableFile.FileExists() );

    LibraryTableEntry unknown = entry;
    unknown.set_nickname( "MissingLib" );

    UpdateLibraryTableEntry updateUnknown;
    *updateUnknown.mutable_entry() = unknown;
    updateUnknown.set_scope( LTS_PROJECT );
    BOOST_CHECK_EQUAL( sendTableCommand( updateUnknown ).code(), LibraryCommandStatus::LCS_NOT_FOUND );

    AddLibraryTableEntry addBoth = add;
    addBoth.set_scope( LTS_BOTH );
    BOOST_CHECK_EQUAL( sendCommand( addBoth ).status().status(), kiapi::common::AS_BAD_REQUEST );

    DeleteLibraryTableEntry del;
    del.set_type( LT_FOOTPRINT );
    del.set_nickname( "ApiTestLib" );
    del.set_scope( LTS_PROJECT );
    BOOST_CHECK_EQUAL( sendTableCommand( del ).code(), LibraryCommandStatus::LCS_OK );

    table = getTable( LT_FOOTPRINT, LTS_PROJECT );
    BOOST_CHECK_EQUAL( table.rows_size(), 0 );
    BOOST_CHECK_EQUAL( sendTableCommand( del ).code(), LibraryCommandStatus::LCS_NOT_FOUND );
}


BOOST_FIXTURE_TEST_CASE( CreateLibraryCreatesDirectory, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    TEMP_KITCHEN_SINK_COPY copy;
    wxString                error;
    BOOST_REQUIRE_MESSAGE( copy.Create( &error ), error );
    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( copy.BoardPath() ), Client().LastError() );

    using namespace kiapi::common::commands;
    using namespace kiapi::common::types;

    auto sendCommand = [&]( const auto& aRequest ) -> kiapi::common::ApiResponse
    {
        kiapi::common::ApiResponse reply;
        BOOST_REQUIRE_MESSAGE( Client().SendCommand( aRequest, &reply ), Client().LastError() );
        return reply;
    };

    auto commandStatus = [&]( const auto& aRequest ) -> LibraryCommandStatus
    {
        kiapi::common::ApiResponse reply = sendCommand( aRequest );
        BOOST_REQUIRE_EQUAL( reply.status().status(), kiapi::common::AS_OK );

        LibraryCommandStatus status;
        BOOST_REQUIRE( reply.message().UnpackTo( &status ) );
        return status;
    };

    // Loading libraries registers the footprint adapter that CreateLibrary needs
    LoadAllLibraries loadAll;
    loadAll.add_type( LT_FOOTPRINT );
    BOOST_REQUIRE_EQUAL( commandStatus( loadAll ).code(), LibraryCommandStatus::LCS_OK );

    LibraryTableEntry entry;
    entry.set_nickname( "ApiCreateLib" );
    entry.set_uri( "${KIPRJMOD}/ApiCreateLib.pretty" );
    entry.set_type( LT_FOOTPRINT );
    entry.set_scope( LTS_PROJECT );

    AddLibraryTableEntry add;
    *add.mutable_entry() = entry;
    add.set_scope( LTS_PROJECT );
    BOOST_REQUIRE_EQUAL( commandStatus( add ).code(), LibraryCommandStatus::LCS_OK );

    wxFileName boardFile( copy.BoardPath() );
    wxFileName libDir( boardFile.GetPath() + wxFileName::GetPathSeparator() + "ApiCreateLib.pretty", wxEmptyString );
    BOOST_REQUIRE( !libDir.DirExists() );

    CreateLibrary create;
    create.set_type( LT_FOOTPRINT );
    create.set_scope( LTS_PROJECT );
    create.set_nickname( "ApiCreateLib" );
    BOOST_CHECK_EQUAL( commandStatus( create ).code(), LibraryCommandStatus::LCS_OK );
    BOOST_CHECK( libDir.DirExists() );

    // Cannot create an existing library
    BOOST_CHECK_EQUAL( commandStatus( create ).code(), LibraryCommandStatus::LCS_ERROR );

    CreateLibrary createUnknown = create;
    createUnknown.set_nickname( "NoSuchLib" );
    BOOST_CHECK_EQUAL( commandStatus( createUnknown ).code(), LibraryCommandStatus::LCS_NOT_FOUND );

    CreateLibrary createOther = create;
    createOther.set_nickname( "ApiCreateLib2" );
    BOOST_CHECK_EQUAL( commandStatus( createOther ).code(), LibraryCommandStatus::LCS_NOT_FOUND );
}


BOOST_FIXTURE_TEST_CASE( CreateLibraryDocuments, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    TEMP_KITCHEN_SINK_COPY copy;
    wxString                error;
    BOOST_REQUIRE_MESSAGE( copy.Create( &error ), error );
    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( copy.BoardPath() ), Client().LastError() );

    using kiapi::common::commands::AddLibraryTableEntry;
    using kiapi::common::commands::CreateLibrary;
    using kiapi::common::commands::GetOpenDocuments;
    using kiapi::common::commands::GetOpenDocumentsResponse;
    using kiapi::common::commands::LoadAllLibraries;
    using kiapi::common::types::DocumentType;
    using kiapi::common::types::LibraryCommandStatus;
    using kiapi::common::types::LibraryTableEntry;
    using kiapi::common::types::LT_FOOTPRINT;
    using kiapi::common::types::LT_SYMBOL;
    using kiapi::common::types::LTS_PROJECT;

    auto commandStatus = [&]( const auto& aRequest ) -> LibraryCommandStatus
    {
        kiapi::common::ApiResponse reply;
        BOOST_REQUIRE_MESSAGE( Client().SendCommand( aRequest, &reply ), Client().LastError() );
        BOOST_REQUIRE_EQUAL( reply.status().status(), kiapi::common::AS_OK );

        LibraryCommandStatus status;
        BOOST_REQUIRE( reply.message().UnpackTo( &status ) );
        return status;
    };

    auto addAndCreateLibrary = [&]( kiapi::common::types::LibraryType aType,
                                    const wxString& aNickname, const wxString& aUri )
    {
        LibraryTableEntry entry;
        entry.set_nickname( aNickname.ToStdString() );
        entry.set_uri( aUri.ToStdString() );
        entry.set_type( aType );
        entry.set_scope( LTS_PROJECT );

        AddLibraryTableEntry add;
        *add.mutable_entry() = entry;
        add.set_scope( LTS_PROJECT );
        BOOST_REQUIRE_EQUAL( commandStatus( add ).code(), LibraryCommandStatus::LCS_OK );

        CreateLibrary create;
        create.set_type( aType );
        create.set_scope( LTS_PROJECT );
        create.set_nickname( aNickname.ToStdString() );
        BOOST_REQUIRE_EQUAL( commandStatus( create ).code(), LibraryCommandStatus::LCS_OK );
    };

    LoadAllLibraries loadAll;
    loadAll.add_type( LT_FOOTPRINT );
    loadAll.add_type( LT_SYMBOL );
    BOOST_REQUIRE_EQUAL( commandStatus( loadAll ).code(), LibraryCommandStatus::LCS_OK );

    addAndCreateLibrary( LT_FOOTPRINT, "ApiFpDocLib", "${KIPRJMOD}/ApiFpDocLib.pretty" );
    addAndCreateLibrary( LT_SYMBOL, "ApiSymDocLib", "${KIPRJMOD}/ApiSymDocLib.kicad_sym" );

    kiapi::common::types::DocumentSpecifier document;

    kiapi::common::types::LibraryIdentifier fpId;
    fpId.set_library_nickname( "ApiFpDocLib" );
    fpId.set_entry_name( "NewFp" );

    BOOST_REQUIRE_MESSAGE( Client().CreateLibraryDocument( fpId, kiapi::common::types::DOCTYPE_FOOTPRINT,
                                                          &document ),
                           "CreateDocument footprint failed: " + Client().LastError() );
    BOOST_CHECK_EQUAL( document.type(), kiapi::common::types::DOCTYPE_FOOTPRINT );
    BOOST_CHECK_EQUAL( document.lib_id().library_nickname(), "ApiFpDocLib" );
    BOOST_CHECK_EQUAL( document.lib_id().entry_name(), "NewFp" );

    kiapi::common::ApiResponse response;
    GetOpenDocuments getOpen;
    getOpen.set_type( kiapi::common::types::DOCTYPE_FOOTPRINT );
    BOOST_REQUIRE( Client().SendCommand( getOpen, &response ) );
    GetOpenDocumentsResponse openDocs;
    BOOST_REQUIRE( response.message().UnpackTo( &openDocs ) );
    BOOST_REQUIRE_EQUAL( openDocs.documents_size(), 1 );
    BOOST_CHECK_EQUAL( openDocs.documents( 0 ).lib_id().library_nickname(), "ApiFpDocLib" );
    BOOST_CHECK_EQUAL( openDocs.documents( 0 ).lib_id().entry_name(), "NewFp" );

    kiapi::common::types::DocumentSpecifier symbolDoc;
    kiapi::common::types::LibraryIdentifier symId;
    symId.set_library_nickname( "ApiSymDocLib" );
    symId.set_entry_name( "NewSym" );
    BOOST_REQUIRE_MESSAGE( Client().CreateLibraryDocument( symId, kiapi::common::types::DOCTYPE_SYMBOL,
                                                          &symbolDoc ),
                           "CreateDocument symbol failed: " + Client().LastError() );
    BOOST_CHECK_EQUAL( symbolDoc.type(), kiapi::common::types::DOCTYPE_SYMBOL );
    BOOST_CHECK_EQUAL( symbolDoc.lib_id().library_nickname(), "ApiSymDocLib" );
    BOOST_CHECK_EQUAL( symbolDoc.lib_id().entry_name(), "NewSym" );

    // Unknown library
    kiapi::common::types::DocumentSpecifier badDoc;
    kiapi::common::types::LibraryIdentifier noSuch;
    noSuch.set_library_nickname( "NoSuchLib" );
    noSuch.set_entry_name( "Thing" );
    BOOST_CHECK( !Client().CreateLibraryDocument( noSuch, kiapi::common::types::DOCTYPE_FOOTPRINT, &badDoc ) );
    BOOST_CHECK( Client().LastError().Contains( wxS( "Library not found" ) ) );

    // Library items cannot be created through the file path field
    kiapi::common::commands::CreateDocument pathRequest;
    pathRequest.set_type( kiapi::common::types::DOCTYPE_FOOTPRINT );
    pathRequest.set_path( "ApiFpDocLib:Another" );
    kiapi::common::ApiResponse pathReply;
    BOOST_REQUIRE( Client().SendCommand( pathRequest, &pathReply ) );
    BOOST_CHECK_EQUAL( pathReply.status().status(), kiapi::common::AS_BAD_REQUEST );
    BOOST_CHECK( pathReply.status().error_message().find( "library_id" ) != std::string::npos );

    kiapi::common::commands::OpenDocument openPath;
    openPath.set_type( kiapi::common::types::DOCTYPE_FOOTPRINT );
    openPath.set_path( "ApiFpDocLib:NewFp" );
    kiapi::common::ApiResponse openReply;
    BOOST_REQUIRE( Client().SendCommand( openPath, &openReply ) );
    BOOST_CHECK_EQUAL( openReply.status().status(), kiapi::common::AS_BAD_REQUEST );
    BOOST_CHECK( openReply.status().error_message().find( "library_id" ) != std::string::npos );

    // Incomplete library_id
    kiapi::common::types::LibraryIdentifier emptyEntry;
    emptyEntry.set_library_nickname( "ApiFpDocLib" );
    BOOST_CHECK( !Client().CreateLibraryDocument( emptyEntry, kiapi::common::types::DOCTYPE_FOOTPRINT, &badDoc ) );
    BOOST_CHECK_MESSAGE( Client().LastError().Contains( wxS( "library_id" ) ),
                         Client().LastError() );

    // Library row exists but its on-disk library was never created
    LibraryTableEntry missing;
    missing.set_nickname( "ApiMissingLib" );
    missing.set_uri( "${KIPRJMOD}/ApiMissingLib.pretty" );
    missing.set_type( LT_FOOTPRINT );
    missing.set_scope( LTS_PROJECT );
    AddLibraryTableEntry addMissing;
    *addMissing.mutable_entry() = missing;
    addMissing.set_scope( LTS_PROJECT );
    BOOST_REQUIRE_EQUAL( commandStatus( addMissing ).code(), LibraryCommandStatus::LCS_OK );

    kiapi::common::types::LibraryIdentifier missingId;
    missingId.set_library_nickname( "ApiMissingLib" );
    missingId.set_entry_name( "Thing" );
    BOOST_CHECK( !Client().CreateLibraryDocument( missingId, kiapi::common::types::DOCTYPE_FOOTPRINT, &badDoc ) );
    BOOST_CHECK( Client().LastError().Contains( wxS( "not writable" ) ) );

    // With no project open, creation is still attempted (global libraries only):
    // the project-scoped library added above must no longer resolve.
    BOOST_REQUIRE( Client().CloseAllDocuments() );
    kiapi::common::types::LibraryIdentifier projectOnly;
    projectOnly.set_library_nickname( "ApiFpDocLib" );
    projectOnly.set_entry_name( "Another" );
    BOOST_CHECK( !Client().CreateLibraryDocument( projectOnly, kiapi::common::types::DOCTYPE_FOOTPRINT, &badDoc ) );
    BOOST_CHECK( Client().LastError().Contains( wxS( "Library not found" ) ) );
}


BOOST_FIXTURE_TEST_CASE( SaveNewLibraryItems, API_SERVER_E2E_FIXTURE )
{
    BOOST_REQUIRE_MESSAGE( Start(), LastError() );

    TEMP_KITCHEN_SINK_COPY copy;
    wxString               error;
    BOOST_REQUIRE_MESSAGE( copy.Create( &error ), error );
    BOOST_REQUIRE_MESSAGE( Client().OpenDocument( copy.BoardPath() ), Client().LastError() );

    wxFileName boardFile( copy.BoardPath() );

    using kiapi::common::commands::AddLibraryTableEntry;
    using kiapi::common::commands::CreateItems;
    using kiapi::common::commands::CreateItemsResponse;
    using kiapi::common::commands::CreateLibrary;
    using kiapi::common::commands::GetItems;
    using kiapi::common::commands::GetItemsResponse;
    using kiapi::common::commands::LoadAllLibraries;
    using kiapi::common::types::LibraryCommandStatus;
    using kiapi::common::types::LibraryTableEntry;
    using kiapi::common::types::LT_FOOTPRINT;
    using kiapi::common::types::LT_SYMBOL;
    using kiapi::common::types::LTS_PROJECT;

    auto send = [&]( const auto& aRequest ) -> kiapi::common::ApiResponse
    {
        kiapi::common::ApiResponse reply;
        BOOST_REQUIRE_MESSAGE( Client().SendCommand( aRequest, &reply ), Client().LastError() );
        BOOST_REQUIRE_EQUAL( reply.status().status(), kiapi::common::AS_OK );
        return reply;
    };

    auto commandStatus = [&]( const auto& aRequest ) -> LibraryCommandStatus
    {
        kiapi::common::ApiResponse reply = send( aRequest );
        LibraryCommandStatus       status;
        BOOST_REQUIRE( reply.message().UnpackTo( &status ) );
        return status;
    };

    auto addAndCreateLibrary =
            [&]( kiapi::common::types::LibraryType aType, const wxString& aNickname, const wxString& aUri )
    {
        LibraryTableEntry entry;
        entry.set_nickname( aNickname.ToStdString() );
        entry.set_uri( aUri.ToStdString() );
        entry.set_type( aType );
        entry.set_scope( LTS_PROJECT );

        AddLibraryTableEntry add;
        *add.mutable_entry() = entry;
        add.set_scope( LTS_PROJECT );
        BOOST_REQUIRE_EQUAL( commandStatus( add ).code(), LibraryCommandStatus::LCS_OK );

        CreateLibrary create;
        create.set_type( aType );
        create.set_scope( LTS_PROJECT );
        create.set_nickname( aNickname.ToStdString() );
        BOOST_REQUIRE_EQUAL( commandStatus( create ).code(), LibraryCommandStatus::LCS_OK );
    };

    LoadAllLibraries loadAll;
    loadAll.add_type( LT_FOOTPRINT );
    loadAll.add_type( LT_SYMBOL );
    BOOST_REQUIRE_EQUAL( commandStatus( loadAll ).code(), LibraryCommandStatus::LCS_OK );

    addAndCreateLibrary( LT_FOOTPRINT, "ApiSaveFpLib", "${KIPRJMOD}/ApiSaveFpLib.pretty" );
    addAndCreateLibrary( LT_SYMBOL, "ApiSaveSymLib", "${KIPRJMOD}/ApiSaveSymLib.kicad_sym" );

    // Footprint: create document, add a text item, save, reopen, read back
    {
        kiapi::common::types::LibraryIdentifier fpId;
        fpId.set_library_nickname( "ApiSaveFpLib" );
        fpId.set_entry_name( "SavedFp" );

        kiapi::common::types::DocumentSpecifier fpDoc;
        BOOST_REQUIRE_MESSAGE( Client().CreateLibraryDocument( fpId, kiapi::common::types::DOCTYPE_FOOTPRINT, &fpDoc ),
                               Client().LastError() );

        kiapi::board::types::BoardText text;
        const KIID                     textId;
        text.mutable_id()->set_value( textId.AsStdString() );
        text.mutable_text()->set_text( "ApiFootprintText" );
        text.mutable_text()->mutable_position()->set_x_nm( 1000000 );
        text.mutable_text()->mutable_position()->set_y_nm( 2000000 );
        text.set_layer( kiapi::board::types::BL_F_SilkS );

        CreateItems create;
        *create.mutable_header()->mutable_document() = fpDoc;
        BOOST_REQUIRE( create.add_items()->PackFrom( text ) );

        kiapi::common::ApiResponse reply = send( create );
        CreateItemsResponse        createResponse;
        BOOST_REQUIRE( reply.message().UnpackTo( &createResponse ) );
        BOOST_REQUIRE_EQUAL( createResponse.created_items_size(), 1 );
        BOOST_REQUIRE_EQUAL( createResponse.created_items( 0 ).status().code(), kiapi::common::commands::ISC_OK );

        BOOST_REQUIRE_MESSAGE( Client().SaveDocument( fpDoc ), "footprint save failed: " + Client().LastError() );

        wxFileName fpFile( boardFile.GetPath() + wxFileName::GetPathSeparator() + "ApiSaveFpLib.pretty"
                           + wxFileName::GetPathSeparator() + "SavedFp.kicad_mod" );
        BOOST_CHECK( fpFile.FileExists() );

        kiapi::common::types::DocumentSpecifier reopened;
        BOOST_REQUIRE_MESSAGE( Client().OpenLibraryDocument( fpId, kiapi::common::types::DOCTYPE_FOOTPRINT, &reopened ),
                               "footprint reopen failed: " + Client().LastError() );

        GetItems get;
        *get.mutable_header()->mutable_document() = reopened;
        get.add_types( kiapi::common::types::KOT_PCB_TEXT );
        reply = send( get );
        GetItemsResponse items;
        BOOST_REQUIRE( reply.message().UnpackTo( &items ) );
        BOOST_REQUIRE_EQUAL( items.status(), kiapi::common::types::IRS_OK );
        BOOST_REQUIRE_EQUAL( items.items_size(), 1 );

        kiapi::board::types::BoardText saved;
        BOOST_REQUIRE( items.items( 0 ).UnpackTo( &saved ) );
        BOOST_CHECK_EQUAL( saved.text().text(), "ApiFootprintText" );
        BOOST_CHECK_EQUAL( saved.id().value(), textId.AsStdString() );
    }

    // Symbol: create document, add a text item, save, reopen, read back
    {
        kiapi::common::types::LibraryIdentifier symId;
        symId.set_library_nickname( "ApiSaveSymLib" );
        symId.set_entry_name( "SavedSym" );

        kiapi::common::types::DocumentSpecifier symDoc;
        BOOST_REQUIRE_MESSAGE( Client().CreateLibraryDocument( symId, kiapi::common::types::DOCTYPE_SYMBOL, &symDoc ),
                               Client().LastError() );

        kiapi::schematic::types::SchematicText text;
        const KIID                             textId;
        text.mutable_id()->set_value( textId.AsStdString() );
        text.mutable_text()->set_text( "ApiSymbolText" );
        text.mutable_text()->mutable_position()->set_x_nm( 1000000 );
        text.mutable_text()->mutable_position()->set_y_nm( 2000000 );

        CreateItems create;
        *create.mutable_header()->mutable_document() = symDoc;
        BOOST_REQUIRE( create.add_items()->PackFrom( text ) );

        kiapi::common::ApiResponse reply = send( create );
        CreateItemsResponse        createResponse;
        BOOST_REQUIRE( reply.message().UnpackTo( &createResponse ) );
        BOOST_REQUIRE_EQUAL( createResponse.created_items_size(), 1 );
        BOOST_REQUIRE_EQUAL( createResponse.created_items( 0 ).status().code(), kiapi::common::commands::ISC_OK );

        BOOST_REQUIRE_MESSAGE( Client().SaveDocument( symDoc ), "symbol save failed: " + Client().LastError() );

        wxFileName symFile( boardFile.GetPath() + wxFileName::GetPathSeparator() + "ApiSaveSymLib.kicad_sym" );
        BOOST_CHECK( symFile.FileExists() );

        kiapi::common::types::DocumentSpecifier reopened;
        BOOST_REQUIRE_MESSAGE( Client().OpenLibraryDocument( symId, kiapi::common::types::DOCTYPE_SYMBOL, &reopened ),
                               "symbol reopen failed: " + Client().LastError() );

        GetItems get;
        *get.mutable_header()->mutable_document() = reopened;
        get.add_types( kiapi::common::types::KOT_SCH_TEXT );
        reply = send( get );
        GetItemsResponse items;
        BOOST_REQUIRE( reply.message().UnpackTo( &items ) );
        BOOST_REQUIRE_EQUAL( items.status(), kiapi::common::types::IRS_OK );
        BOOST_REQUIRE_EQUAL( items.items_size(), 1 );

        kiapi::schematic::types::SchematicText saved;
        BOOST_REQUIRE( items.items( 0 ).UnpackTo( &saved ) );
        BOOST_CHECK_EQUAL( saved.text().text(), "ApiSymbolText" );
        BOOST_CHECK_EQUAL( saved.id().value(), textId.AsStdString() );
    }
}


BOOST_AUTO_TEST_SUITE_END()

