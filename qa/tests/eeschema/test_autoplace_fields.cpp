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

/**
 * @file
 * Test suite for autoplace fields functionality.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>
#include "eeschema_test_utils.h"

#include <sch_symbol.h>
#include <sch_field.h>
#include <sch_item.h>
#include <geometry/eda_angle.h>
#include <font/font.h>
#include <schematic.h>
#include <eeschema_settings.h>
#include <kiface_base.h>
#include <settings/settings_manager.h>
#include <scoped_set_reset.h>


class TEST_AUTOPLACE_FIELDS_FIXTURE : public KI_TEST::SCHEMATIC_TEST_FIXTURE
{
public:
    SCH_SYMBOL* GetSymbolByRef( const wxString& aRef )
    {
        if( !m_schematic )
            return nullptr;

        SCH_SCREEN* screen = m_schematic->RootScreen();

        if( !screen )
            return nullptr;

        for( SCH_ITEM* item : screen->Items().OfType( SCH_SYMBOL_T ) )
        {
            SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

            if( symbol && symbol->GetRef( &m_schematic->Hierarchy()[0], false ) == aRef )
                return symbol;
        }

        return nullptr;
    }

    void LoadVariantsProject()
    {
        wxFileName fn( KI_TEST::GetEeschemaTestDataDir(), wxS( "variants" ),
                       FILEEXT::KiCadSchematicFileExtension );
        fn.AppendDir( wxS( "variants" ) );
        LoadSchematic( fn.GetFullPath() );
    }
};


// Flip as the drawn text box shows it; only meaningful for text with a measurable size
static bool measuredHorizFlip( const SCH_FIELD& aField )
{
    VECTOR2I centre = aField.GetBoundingBox().Centre();
    VECTOR2I pos = aField.GetPosition();
    bool     extendsBack = aField.GetDrawRotation().IsVertical() ? centre.y > pos.y : centre.x < pos.x;

    return aField.GetHorizJustify() == GR_TEXT_H_ALIGN_LEFT ? extendsBack : !extendsBack;
}


static bool measuredVertFlip( const SCH_FIELD& aField )
{
    VECTOR2I centre = aField.GetBoundingBox().Centre();
    VECTOR2I pos = aField.GetPosition();
    bool     extendsBack = aField.GetDrawRotation().IsVertical() ? centre.x < pos.x : centre.y < pos.y;

    return aField.GetVertJustify() == GR_TEXT_V_ALIGN_TOP ? extendsBack : !extendsBack;
}


BOOST_FIXTURE_TEST_SUITE( AutoplaceFields, TEST_AUTOPLACE_FIELDS_FIXTURE )


/**
 * Test that field bounding boxes for rotated symbols have correct dimensions.
 * This is a regression test for issue #16538.
 *
 * The bug was that when computing field bounding boxes for autoplace, the code
 * set field text angle to ANGLE_VERTICAL for 90/270 degree rotated symbols.
 * However, GetBoundingBox() applies BOTH the field angle AND the symbol transform,
 * resulting in 180-degree effective rotation (field angle + symbol transform).
 * This caused the bounding box dimensions to be incorrect.
 *
 * The fix sets field text angle to ANGLE_HORIZONTAL, so that GetBoundingBox()
 * applies only the symbol transform (90 degrees), giving correct dimensions
 * for vertical text display.
 */
BOOST_AUTO_TEST_CASE( RotatedSymbolFieldBoundingBox )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "issue16538" ) );
    fn.SetName( wxS( "issue16538" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );

    SCH_SYMBOL* symbol = GetSymbolByRef( wxS( "C1" ) );
    BOOST_REQUIRE( symbol );

    // Verify the symbol is rotated 90 degrees (y1 != 0)
    TRANSFORM transform = symbol->GetTransform();
    BOOST_CHECK( transform.y1 != 0 );

    // Get the reference field
    SCH_FIELD* refField = symbol->GetField( FIELD_T::REFERENCE );
    BOOST_REQUIRE( refField );

    // Set the field to horizontal angle (as the fix does)
    refField->SetTextAngle( ANGLE_HORIZONTAL );

    // Get the bounding box after setting horizontal angle
    BOX2I bbox = refField->GetBoundingBox();

    // For a 90-degree rotated symbol with horizontal field angle:
    // The bounding box should be tall and narrow (text displays vertically)
    // Height should be greater than width for short text like "C1"
    BOOST_CHECK_MESSAGE( bbox.GetHeight() > bbox.GetWidth(),
                         wxString::Format( "Expected vertical bounding box (height > width) "
                                           "for rotated symbol. Got width=%lld, height=%lld",
                                           static_cast<long long>( bbox.GetWidth() ),
                                           static_cast<long long>( bbox.GetHeight() ) ) );
}


/**
 * Test that GetDrawRotation returns correct visual orientation.
 */
BOOST_AUTO_TEST_CASE( FieldDrawRotationForRotatedSymbol )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "issue16538" ) );
    fn.SetName( wxS( "issue16538" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );

    SCH_SYMBOL* symbol = GetSymbolByRef( wxS( "C1" ) );
    BOOST_REQUIRE( symbol );

    SCH_FIELD* refField = symbol->GetField( FIELD_T::REFERENCE );
    BOOST_REQUIRE( refField );

    // Set field to horizontal angle (as the fix does for autoplace)
    refField->SetTextAngle( ANGLE_HORIZONTAL );

    // For a 90-degree rotated symbol with horizontal field angle,
    // GetDrawRotation should return vertical (the visual orientation)
    EDA_ANGLE drawRotation = refField->GetDrawRotation();
    BOOST_CHECK_MESSAGE( drawRotation.IsVertical(),
                         wxString::Format( "Expected vertical draw rotation for 90-degree "
                                           "rotated symbol with horizontal field angle. "
                                           "Got %f degrees", drawRotation.AsDegrees() ) );
}


/**
 * Regression test for issue #22927.
 *
 * The autoplacer must set field angles so that GetDrawRotation() returns HORIZONTAL
 * for all symbol orientations. For 90/270-degree rotated symbols, the stored angle
 * should be VERTICAL (counteracting the symbol's transform).
 */
BOOST_AUTO_TEST_CASE( RotatedSymbolFieldAngleForHorizontalDisplay )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "issue16538" ) );
    fn.SetName( wxS( "issue16538" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );

    // C1 is a 90-degree rotated capacitor (y1 != 0)
    SCH_SYMBOL* rotatedSymbol = GetSymbolByRef( wxS( "C1" ) );
    BOOST_REQUIRE( rotatedSymbol );
    BOOST_REQUIRE( rotatedSymbol->GetTransform().y1 != 0 );

    SCH_FIELD* refField = rotatedSymbol->GetField( FIELD_T::REFERENCE );
    BOOST_REQUIRE( refField );

    // Simulate what the autoplacer should do for rotated symbols
    refField->SetTextAngle( ANGLE_VERTICAL );

    EDA_ANGLE drawRotation = refField->GetDrawRotation();
    BOOST_CHECK_MESSAGE( drawRotation.IsHorizontal(),
                         wxString::Format( wxS( "Rotated symbol with VERTICAL field angle "
                                                "should display horizontally. Got %f degrees" ),
                                           drawRotation.AsDegrees() ) );

    // R1 is a non-rotated resistor (y1 == 0)
    SCH_SYMBOL* normalSymbol = GetSymbolByRef( wxS( "R1" ) );
    BOOST_REQUIRE( normalSymbol );
    BOOST_REQUIRE( normalSymbol->GetTransform().y1 == 0 );

    refField = normalSymbol->GetField( FIELD_T::REFERENCE );
    BOOST_REQUIRE( refField );

    // For non-rotated symbols, HORIZONTAL field angle should stay horizontal
    refField->SetTextAngle( ANGLE_HORIZONTAL );

    drawRotation = refField->GetDrawRotation();
    BOOST_CHECK_MESSAGE( drawRotation.IsHorizontal(),
                         wxString::Format( wxS( "Non-rotated symbol with HORIZONTAL field angle "
                                                "should display horizontally. Got %f degrees" ),
                                           drawRotation.AsDegrees() ) );
}


/**
 * Verify that HORIZONTAL and VERTICAL field angles produce different bbox shapes on a
 * 90-degree rotated symbol. HORIZONTAL field angle + 90-degree symbol transform results
 * in a visually vertical bbox. VERTICAL field angle + 90-degree transform produces a
 * 180-degree net rotation, giving dimensions matching horizontal display.
 */
BOOST_AUTO_TEST_CASE( RotatedSymbolBBoxAngleEffects )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "issue16538" ) );
    fn.SetName( wxS( "issue16538" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );

    SCH_SYMBOL* symbol = GetSymbolByRef( wxS( "C1" ) );
    BOOST_REQUIRE( symbol );

    SCH_FIELD* refField = symbol->GetField( FIELD_T::REFERENCE );
    BOOST_REQUIRE( refField );

    // HORIZONTAL angle + 90-degree symbol transform = 90-degree visual rotation.
    // For short text like "C1", this produces a tall, narrow bbox.
    refField->SetTextAngle( ANGLE_HORIZONTAL );
    BOX2I hBox = refField->GetBoundingBox();

    // VERTICAL angle + 90-degree symbol transform = 180-degree net rotation.
    // After Normalize() the dimensions match horizontal display (wider than tall).
    refField->SetTextAngle( ANGLE_VERTICAL );
    BOX2I vBox = refField->GetBoundingBox();

    BOOST_CHECK_MESSAGE( hBox.GetHeight() > hBox.GetWidth(),
                         wxString::Format( wxS( "HORIZONTAL angle bbox should be taller than "
                                                "wide. Got width=%lld, height=%lld" ),
                                           static_cast<long long>( hBox.GetWidth() ),
                                           static_cast<long long>( hBox.GetHeight() ) ) );

    BOOST_CHECK_MESSAGE( vBox.GetWidth() > vBox.GetHeight(),
                         wxString::Format( wxS( "VERTICAL angle bbox should be wider than "
                                                "tall. Got width=%lld, height=%lld" ),
                                           static_cast<long long>( vBox.GetWidth() ),
                                           static_cast<long long>( vBox.GetHeight() ) ) );

    refField->SetTextAngle( ANGLE_VERTICAL );
}


/**
 * Regression test for issue #23032.
 *
 * The autoplacer uses the display angle (VERTICAL for 90/270, HORIZONTAL for 0/180) when
 * computing field bounding boxes for sizing. This ensures consistent field spacing
 * regardless of symbol rotation. Using HORIZONTAL for all orientations (the previous bug)
 * produced swapped width/height for 90/270 symbols, causing wrong vertical spacing.
 */
BOOST_AUTO_TEST_CASE( RotatedSymbolFieldSizingDimensions )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "issue16538" ) );
    fn.SetName( wxS( "issue16538" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );

    // R1 is a non-rotated resistor, C1 is a 90-degree rotated capacitor
    SCH_SYMBOL* normalSymbol = GetSymbolByRef( wxS( "R1" ) );
    BOOST_REQUIRE( normalSymbol );
    BOOST_REQUIRE( normalSymbol->GetTransform().y1 == 0 );

    SCH_SYMBOL* rotatedSymbol = GetSymbolByRef( wxS( "C1" ) );
    BOOST_REQUIRE( rotatedSymbol );
    BOOST_REQUIRE( rotatedSymbol->GetTransform().y1 != 0 );

    SCH_FIELD* normalRef = normalSymbol->GetField( FIELD_T::REFERENCE );
    SCH_FIELD* rotatedRef = rotatedSymbol->GetField( FIELD_T::REFERENCE );
    BOOST_REQUIRE( normalRef && rotatedRef );

    // For the non-rotated symbol, display angle = HORIZONTAL
    normalRef->SetTextAngle( ANGLE_HORIZONTAL );
    BOX2I normalBBox = normalRef->GetBoundingBox();

    // For the 90-degree rotated symbol, display angle = VERTICAL.
    // VERTICAL + 90-degree symbol transform = 180 net rotation, which preserves
    // the native text dimensions (width > height for short text).
    rotatedRef->SetTextAngle( ANGLE_VERTICAL );
    BOX2I rotatedBBox = rotatedRef->GetBoundingBox();

    // Both should produce bboxes where width > height (horizontal text dimensions).
    // The normal symbol trivially gets this from HORIZONTAL angle + identity transform.
    // The rotated symbol gets this from VERTICAL + 90-degree transform = 180 net rotation.
    BOOST_CHECK_MESSAGE( normalBBox.GetWidth() > normalBBox.GetHeight(),
                         wxString::Format( wxS( "Normal symbol with HORIZONTAL angle should have "
                                                "width > height. Got width=%lld, height=%lld" ),
                                           static_cast<long long>( normalBBox.GetWidth() ),
                                           static_cast<long long>( normalBBox.GetHeight() ) ) );

    BOOST_CHECK_MESSAGE( rotatedBBox.GetWidth() > rotatedBBox.GetHeight(),
                         wxString::Format( wxS( "Rotated symbol with VERTICAL angle should have "
                                                "width > height (native dims). Got width=%lld, "
                                                "height=%lld" ),
                                           static_cast<long long>( rotatedBBox.GetWidth() ),
                                           static_cast<long long>( rotatedBBox.GetHeight() ) ) );

    // The height (used for vertical spacing) should be comparable between the two.
    // Both represent the text height for horizontal display.
    int normalH = normalBBox.GetHeight();
    int rotatedH = rotatedBBox.GetHeight();
    double heightRatio = static_cast<double>( std::max( normalH, rotatedH ) )
                       / static_cast<double>( std::max( 1, std::min( normalH, rotatedH ) ) );

    BOOST_CHECK_MESSAGE( heightRatio < 2.0,
                         wxString::Format( wxS( "Field height ratio should be < 2.0. "
                                                "Normal=%d, Rotated=%d, Ratio=%.2f" ),
                                           normalH, rotatedH, heightRatio ) );

    // Verify that using HORIZONTAL angle on the rotated symbol would produce wrong
    // dimensions (height > width, swapped). This is what the bug looked like.
    rotatedRef->SetTextAngle( ANGLE_HORIZONTAL );
    BOX2I wrongBBox = rotatedRef->GetBoundingBox();

    BOOST_CHECK_MESSAGE( wrongBBox.GetHeight() > wrongBBox.GetWidth(),
                         wxString::Format( wxS( "HORIZONTAL angle on rotated symbol should swap "
                                                "dims (height > width). Got width=%lld, "
                                                "height=%lld" ),
                                           static_cast<long long>( wrongBBox.GetWidth() ),
                                           static_cast<long long>( wrongBBox.GetHeight() ) ) );

    // Restore
    rotatedRef->SetTextAngle( ANGLE_VERTICAL );
}


BOOST_AUTO_TEST_CASE( EffectiveJustifyRoundTripFromCenter )
{
    wxFileName fn;
    fn.SetPath( KI_TEST::GetEeschemaTestDataDir() );
    fn.AppendDir( wxS( "issue16538" ) );
    fn.SetName( wxS( "issue16538" ) );
    fn.SetExt( FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );

    SCH_SYMBOL* symbol = GetSymbolByRef( wxS( "R1" ) );
    BOOST_REQUIRE( symbol );

    SCH_FIELD* field = symbol->GetField( FIELD_T::REFERENCE );
    BOOST_REQUIRE( field );

    symbol->SetOrientation( SYM_ORIENT_0 + SYM_MIRROR_Y );

    field->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
    BOOST_REQUIRE( field->IsHorizJustifyFlipped() );

    for( GR_TEXT_H_ALIGN_T justify : { GR_TEXT_H_ALIGN_LEFT, GR_TEXT_H_ALIGN_CENTER, GR_TEXT_H_ALIGN_RIGHT } )
    {
        field->SetHorizJustify( GR_TEXT_H_ALIGN_CENTER );
        field->SetEffectiveHorizJustify( justify );

        BOOST_CHECK_MESSAGE( field->GetEffectiveHorizJustify() == justify,
                             wxString::Format( wxS( "Horizontal justification %d set from center "
                                                    "reads back as %d" ),
                                               static_cast<int>( justify ),
                                               static_cast<int>( field->GetEffectiveHorizJustify() ) ) );
    }

    symbol->SetOrientation( SYM_ORIENT_0 + SYM_MIRROR_X );

    field->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
    BOOST_REQUIRE( field->IsVertJustifyFlipped() );

    for( GR_TEXT_V_ALIGN_T justify : { GR_TEXT_V_ALIGN_TOP, GR_TEXT_V_ALIGN_CENTER, GR_TEXT_V_ALIGN_BOTTOM } )
    {
        field->SetVertJustify( GR_TEXT_V_ALIGN_CENTER );
        field->SetEffectiveVertJustify( justify );

        BOOST_CHECK_MESSAGE( field->GetEffectiveVertJustify() == justify,
                             wxString::Format( wxS( "Vertical justification %d set from center "
                                                    "reads back as %d" ),
                                               static_cast<int>( justify ),
                                               static_cast<int>( field->GetEffectiveVertJustify() ) ) );
    }
}


BOOST_AUTO_TEST_CASE( JustifyFlipMatchesDrawnText )
{
    LoadVariantsProject();

    SCH_SYMBOL* symbol = GetSymbolByRef( wxS( "R2" ) );
    BOOST_REQUIRE( symbol );

    SCH_FIELD* field = symbol->GetField( FIELD_T::REFERENCE );
    BOOST_REQUIRE( field && !field->GetShownText( FOR_CANVAS ).IsEmpty() );

    int cases = 0;
    int flipped = 0;

    for( int orient : { SYM_ORIENT_0, SYM_ORIENT_90, SYM_ORIENT_180, SYM_ORIENT_270 } )
    {
        for( int mirror : { 0, static_cast<int>( SYM_MIRROR_Y ) } )
        {
            for( const EDA_ANGLE& angle : { ANGLE_HORIZONTAL, ANGLE_VERTICAL } )
            {
                for( bool mirroredText : { false, true } )
                {
                    for( bool farSide : { false, true } )
                    {
                        symbol->SetOrientation( orient + mirror );
                        field->SetTextAngle( angle );
                        field->SetMirrored( mirroredText );
                        field->SetHorizJustify( farSide ? GR_TEXT_H_ALIGN_RIGHT : GR_TEXT_H_ALIGN_LEFT );
                        field->SetVertJustify( farSide ? GR_TEXT_V_ALIGN_BOTTOM : GR_TEXT_V_ALIGN_TOP );

                        wxString what = wxString::Format( wxS( "orient %d mirror %d angle %.0f mirrored %d far %d" ),
                                                          orient, mirror, angle.AsDegrees(), mirroredText, farSide );

                        BOOST_CHECK_MESSAGE( field->IsHorizJustifyFlipped() == measuredHorizFlip( *field ),
                                             "H flip differs from drawn text: " + what );
                        BOOST_CHECK_MESSAGE( field->IsVertJustifyFlipped() == measuredVertFlip( *field ),
                                             "V flip differs from drawn text: " + what );

                        cases += 2;
                        flipped += field->IsHorizJustifyFlipped() + field->IsVertJustifyFlipped();
                    }
                }
            }
        }
    }

    BOOST_CHECK( flipped > 0 && flipped < cases );
}


BOOST_AUTO_TEST_CASE( JustifyFlipIgnoresBlankVariantText )
{
    LoadVariantsProject();

    wxFileName fontFile( KI_TEST::GetTestDataRootDir() );
    fontFile.RemoveLastDir();
    fontFile.AppendDir( wxS( "resources" ) );
    fontFile.AppendDir( wxS( "fonts" ) );
    fontFile.SetFullName( wxS( "NotoSans-Regular.ttf" ) );

    std::vector<wxString> fontFiles = { fontFile.GetFullPath() };
    KIFONT::FONT*         font = KIFONT::FONT::GetFont( wxS( "Noto Sans" ), false, false, &fontFiles );

    // Empty text measures 0x0 only in an outline font
    BOOST_REQUIRE( font && font->IsOutline() );

    // Rotated 180, so both justifications are flipped
    SCH_SYMBOL* symbol = GetSymbolByRef( wxS( "J1" ) );
    BOOST_REQUIRE( symbol );

    SCH_FIELD* field = symbol->GetField( FIELD_T::VALUE );
    BOOST_REQUIRE( field );

    field->SetFont( font );
    field->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
    field->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
    BOOST_REQUIRE( field->IsHorizJustifyFlipped() && field->IsVertJustifyFlipped() );

    const SCH_SHEET_PATH path = m_schematic->Hierarchy()[0];
    m_schematic->SetCurrentSheet( path );
    m_schematic->SetCurrentVariant( wxS( "Variant 1" ) );
    symbol->SetFieldText( field->GetName(), wxEmptyString, &path, wxS( "Variant 1" ) );
    BOOST_REQUIRE( field->GetShownText( FOR_CANVAS ).IsEmpty() );

    field->SetEffectiveHorizJustify( GR_TEXT_H_ALIGN_LEFT );
    field->SetEffectiveVertJustify( GR_TEXT_V_ALIGN_TOP );

    BOOST_CHECK_EQUAL( static_cast<int>( field->GetHorizJustify() ), static_cast<int>( GR_TEXT_H_ALIGN_RIGHT ) );
    BOOST_CHECK_EQUAL( static_cast<int>( field->GetVertJustify() ), static_cast<int>( GR_TEXT_V_ALIGN_BOTTOM ) );
}


// The 74LS04 units were autoplaced against their own pins, so placing them again must not move a field
BOOST_AUTO_TEST_CASE( MultiUnitAutoplaceUsesOwnUnitPins )
{
    struct RESTORE_SETTINGS
    {
        APP_SETTINGS_BASE* m_settings;
        ~RESTORE_SETTINGS() { Kiface().InitSettings( m_settings ); }
    } restore{ Kiface().KifaceSettings() };

    EESCHEMA_SETTINGS* settings = GetAppSettings<EESCHEMA_SETTINGS>( "eeschema" );
    BOOST_REQUIRE( settings );

    SCOPED_SET_RESET<bool> alignToGrid( settings->m_AutoplaceFields.align_to_grid, true );
    SCOPED_SET_RESET<bool> allowRejustify( settings->m_AutoplaceFields.allow_rejustify, true );
    Kiface().InitSettings( settings );

    LoadSchematic( wxFileName( KI_TEST::GetEeschemaTestDataDir(), wxS( "issue12814_1" ),
                               FILEEXT::KiCadSchematicFileExtension ) );

    SCH_SCREEN*           screen = m_schematic->RootScreen();
    const SCH_SHEET_PATH  path = m_schematic->Hierarchy()[0];
    int                   units = 0;

    for( SCH_ITEM* item : screen->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

        if( symbol->GetRef( &path, false ) != wxS( "U1" ) )
            continue;

        BOOST_TEST_CONTEXT( "U1 unit " << symbol->GetUnit() )
        {
            BOOST_REQUIRE( symbol->GetFieldsAutoplaced() == AUTOPLACE_AUTO );

            VECTOR2I refPos = symbol->GetField( FIELD_T::REFERENCE )->GetPosition();
            VECTOR2I valuePos = symbol->GetField( FIELD_T::VALUE )->GetPosition();

            symbol->AutoplaceFields( screen, AUTOPLACE_AUTO );

            BOOST_CHECK_EQUAL( symbol->GetField( FIELD_T::REFERENCE )->GetPosition(), refPos );
            BOOST_CHECK_EQUAL( symbol->GetField( FIELD_T::VALUE )->GetPosition(), valuePos );
        }

        units++;
    }

    BOOST_CHECK_EQUAL( units, 7 );
}


BOOST_AUTO_TEST_SUITE_END()
