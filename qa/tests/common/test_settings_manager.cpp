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

/**
 * @file test_settings_manager.cpp
 * Tests for SETTINGS_MANAGER lifecycle behavior.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <settings/app_settings.h>
#include <settings/color_settings.h>
#include <settings/common_settings.h>
#include <settings/json_settings.h>
#include <settings/parameters.h>
#include <settings/settings_manager.h>

#include <env_vars.h>
#include <pgm_base.h>
#include <qa_utils/env_var_utils.h>

#include <json_common.h>
#include <kiway.h>
#include <lockfile.h>
#include <project.h>

#include <wx/filename.h>
#include <wx/utils.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;


struct SETTINGS_MANAGER_FIXTURE
{
    SETTINGS_MANAGER_FIXTURE() :
            m_tempDir( fs::temp_directory_path() / "kicad_settings_manager_test" )
    {
        std::error_code ec;
        fs::remove_all( m_tempDir, ec );

        // Throwing overload so an unusable scratch directory fails setup loudly
        fs::create_directories( m_tempDir );
    }

    ~SETTINGS_MANAGER_FIXTURE()
    {
        std::error_code ec;
        fs::remove_all( m_tempDir, ec );
    }

    wxString Path( const std::string& aName ) const
    {
        return wxString( ( m_tempDir / aName ).string() );
    }

    fs::path m_tempDir;
};


BOOST_FIXTURE_TEST_SUITE( SettingsManager, SETTINGS_MANAGER_FIXTURE )


// An incomplete color theme (missing keys added by a newer build) must not be rewritten merely
// to inject default colors when the user made no change, mirroring the .kicad_pro guarantee.
//
// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24402
BOOST_AUTO_TEST_CASE( ColorThemeNotRewrittenWhenUnchanged )
{
    // Canonical theme written with KiCad's own writer so the reload round-trip is clean.
    {
        COLOR_SETTINGS seed( Path( "theme" ), true );
        seed.SaveToFile( wxEmptyString, true );
    }

    fs::path themePath = m_tempDir / "theme.json";

    auto readFile = []( const fs::path& aPath )
    {
        std::ifstream in( aPath );
        std::stringstream buffer;
        buffer << in.rdbuf();
        return buffer.str();
    };

    // Drop a whole colored section so the file mimics a theme saved before those colors existed.
    // Their in-memory values load as defaults, so a no-op load must not resurrect them.
    {
        nlohmann::json js = nlohmann::json::parse( readFile( themePath ) );
        BOOST_REQUIRE( js.contains( "gerbview" ) );
        js.erase( "gerbview" );

        std::ofstream out( themePath );
        out << std::setw( 2 ) << js << std::endl;
        out.close();
    }

    std::string before = readFile( themePath );

    COLOR_SETTINGS cfg( Path( "theme" ), true );
    cfg.LoadFromFile();

    BOOST_CHECK( !cfg.SaveToFile( wxEmptyString ) );
    BOOST_CHECK_EQUAL( before, readFile( themePath ) );
}


// https://gitlab.com/kicad/code/kicad/-/issues/22772
// The third-party path is a user-entered value, so it may reference another variable. It has to
// be resolved before the colors directory under it is scanned.
BOOST_AUTO_TEST_CASE( ThirdPartyColorsFoundThroughNestedEnvVar )
{
    fs::path colorsDir = m_tempDir / "3rdparty" / "colors";
    fs::create_directories( colorsDir );

    {
        COLOR_SETTINGS seed( wxString( ( colorsDir / "qa_nested_theme" ).string() ), true );
        seed.SetName( wxS( "QA Nested Theme" ) );
        seed.SaveToFile( wxEmptyString, true );
    }

    SETTINGS_MANAGER& manager = Pgm().GetSettingsManager();
    bool              found = false;

    wxSetEnv( wxS( "KICAD_QA_3RD_PARTY_ROOT" ), wxString( m_tempDir.string() ) );

    {
        KI_TEST::SCOPED_PGM_ENV_VAR thirdParty( ENV_VAR::GetVersionedEnvVarName( wxS( "3RD_PARTY" ) ),
                                                wxS( "${KICAD_QA_3RD_PARTY_ROOT}/3rdparty" ) );

        manager.ReloadColorSettings();

        for( COLOR_SETTINGS* settings : manager.GetColorSettingsList() )
        {
            if( settings->GetName() == wxS( "QA Nested Theme" ) )
                found = true;
        }
    }

    wxUnsetEnv( wxS( "KICAD_QA_3RD_PARTY_ROOT" ) );

    // Leave the shared manager holding the themes the rest of the tests expect
    manager.ReloadColorSettings();

    BOOST_CHECK_MESSAGE( found, "no theme was loaded from the resolved third-party path" );
}


// History compare joins a native temp dir with "/" and then looked the project up by that spelling
BOOST_AUTO_TEST_CASE( GetProjectMatchesAnySpellingOfTheLoadedPath )
{
    wxString projectPath = Path( "spelling.kicad_pro" );

    {
        std::ofstream out( projectPath.ToStdString() );
        out << R"({"meta": {"filename": "spelling.kicad_pro", "version": 3}})";
    }

    SETTINGS_MANAGER mgr;
    BOOST_REQUIRE( mgr.LoadProject( projectPath, false ) );

    // A doubled separator is a second spelling on every platform, not only on Windows
    PROJECT* project = mgr.GetProject( wxString( m_tempDir.string() ) + wxS( "//spelling.kicad_pro" ) );

    BOOST_REQUIRE( project );
    BOOST_CHECK_EQUAL( project->GetProjectFullName(), projectPath );
}


class TEST_KIWAY : public KIWAY
{
public:
    TEST_KIWAY( SETTINGS_MANAGER& aManager ) :
            KIWAY( KFCTL_STANDALONE ),
            m_manager( aManager )
    {
    }

    void ProjectChanged() override
    {
        m_notified = true;
        m_lockHeldWhenNotified = m_manager.Prj().GetProjectLock() != nullptr;
    }

    bool Notified() const { return m_notified; }
    bool LockHeldWhenNotified() const { return m_lockHeldWhenNotified; }

private:
    SETTINGS_MANAGER& m_manager;
    bool              m_notified = false;
    bool              m_lockHeldWhenNotified = false;
};


BOOST_AUTO_TEST_CASE( ProjectOwnsItsLockBeforeTheChangeIsAnnounced )
{
    fs::path pro = m_tempDir / "unversioned.kicad_pro";

    {
        std::ofstream out( pro.string() );
        out << "{}";
    }

    wxString projectPath = wxString( pro.string() );

    SETTINGS_MANAGER mgr;
    TEST_KIWAY       kiway( mgr );

    mgr.SetKiway( &kiway );
    mgr.LoadProject( projectPath );

    PROJECT* project = mgr.GetProject( projectPath );
    BOOST_REQUIRE( project );
    BOOST_REQUIRE( kiway.Notified() );

    BOOST_CHECK_MESSAGE( kiway.LockHeldWhenNotified(), "The project must own its lock before the change is announced" );

    BOOST_CHECK( project->GetProjectLock() != nullptr );

    wxFileName lockFn( projectPath );
    lockFn.SetName( FILEEXT::LockFilePrefix + lockFn.GetName() );
    lockFn.SetExt( lockFn.GetExt() + '.' + FILEEXT::LockFileExtension );
    BOOST_CHECK( wxFileName::FileExists( lockFn.GetFullPath() ) );
}


// An override the user granted is applied by the load itself, so the lock file is never released
// and recreated in between
BOOST_AUTO_TEST_CASE( GrantedOverrideTakesForeignProjectLockOnLoad )
{
    fs::path pro = m_tempDir / "overridden.kicad_pro";

    {
        std::ofstream out( pro.string() );
        out << R"({"meta": {"filename": "overridden.kicad_pro", "version": 3}})";
    }

    wxString projectPath = wxString( pro.string() );

    wxFileName lockFn( projectPath );
    lockFn.SetName( FILEEXT::LockFilePrefix + lockFn.GetName() );
    lockFn.SetExt( lockFn.GetExt() + '.' + FILEEXT::LockFileExtension );

    {
        std::ofstream lck( lockFn.GetFullPath().ToStdString() );
        lck << R"({"username":"someone-else","hostname":"another-host"})";
    }

    SETTINGS_MANAGER mgr;
    BOOST_REQUIRE( mgr.LoadProject( projectPath, true, true ) );

    PROJECT* project = mgr.GetProject( projectPath );
    BOOST_REQUIRE( project );

    BOOST_CHECK( !project->IsReadOnly() );
    BOOST_REQUIRE( project->GetProjectLock() != nullptr );
    BOOST_CHECK( project->GetProjectLock()->Valid() );

    std::ifstream in( lockFn.GetFullPath().ToStdString() );
    BOOST_CHECK_EQUAL( nlohmann::json::parse( in ).value( "username", std::string() ),
                       std::string( wxGetUserId().mb_str() ) );
}


BOOST_AUTO_TEST_SUITE_END()


BOOST_AUTO_TEST_SUITE( AppSettings )


// The JSON path is a compatibility contract: renaming it silently drops every toolbar group
// selection already remembered in a user's config.  Both halves are action names, never the
// group's translated display name, so the keys survive a UI language change.
BOOST_AUTO_TEST_CASE( ToolbarGroupSelectionsRoundTrip )
{
    APP_SETTINGS_BASE cfg( "test_app_settings", 0 );

    cfg.m_ToolbarGroupSelections[wxS( "eeschema.InteractiveDrawing.placeLabel" )] =
            wxS( "eeschema.InteractiveDrawing.placeGlobalLabel" );
    cfg.Store();

    BOOST_CHECK( cfg.Contains( "appearance.toolbar_group_selections" ) );

    cfg.m_ToolbarGroupSelections.clear();
    cfg.Load();

    BOOST_CHECK_EQUAL( cfg.m_ToolbarGroupSelections[wxS( "eeschema.InteractiveDrawing.placeLabel" )],
                       wxS( "eeschema.InteractiveDrawing.placeGlobalLabel" ) );
}


BOOST_AUTO_TEST_SUITE_END()
