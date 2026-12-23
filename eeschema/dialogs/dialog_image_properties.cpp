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

#include <dialogs/dialog_image_properties.h>
#include <dialogs/panel_image_editor.h>

#include <sch_edit_frame.h>
#include <sch_bitmap.h>
#include <sch_commit.h>


DIALOG_IMAGE_PROPERTIES::DIALOG_IMAGE_PROPERTIES( SCH_EDIT_FRAME* aParent, SCH_BITMAP& aBitmap ) :
        DIALOG_IMAGE_PROPERTIES_BASE( aParent ),
        m_frame( aParent ),
        m_bitmap( aBitmap ),
        m_posX( aParent, m_XPosLabel, m_ModPositionX, m_XPosUnit ),
        m_posY( aParent, m_YPosLabel, m_ModPositionY, m_YPosUnit ),
        m_rotation( aParent, m_RotationLabel, m_ModRotation, m_RotationUnit ),
        m_width( aParent, m_WidthLabel, m_ModWidth, m_WidthUnit ),
        m_height( aParent, m_HeightLabel, m_ModHeight, m_HeightUnit )
{
    // Create the image editor page
    const REFERENCE_IMAGE& refImage = aBitmap.GetReferenceImage();
    m_imageEditor = new PANEL_IMAGE_EDITOR( aParent, this, refImage.GetImage() );

    m_imageSizer->Add( m_imageEditor, 1, wxEXPAND | wxALL, 5 );

    m_posX.SetCoordType( ORIGIN_TRANSFORMS::ABS_X_COORD );
    m_posY.SetCoordType( ORIGIN_TRANSFORMS::ABS_Y_COORD );
    m_rotation.SetUnits( EDA_UNITS::DEGREES );

    m_ModWidth->Bind( wxEVT_TEXT, &DIALOG_IMAGE_PROPERTIES::onWidthChanged, this );
    m_ModHeight->Bind( wxEVT_TEXT, &DIALOG_IMAGE_PROPERTIES::onHeightChanged, this );
    m_imageEditor->GetScaleCtrl()->Bind( wxEVT_TEXT, &DIALOG_IMAGE_PROPERTIES::onScaleChanged, this );

    SetupStandardButtons();

    finishDialogSettings();
}


bool DIALOG_IMAGE_PROPERTIES::TransferDataToWindow()
{
    m_posX.SetValue( m_bitmap.GetPosition().x );
    m_posY.SetValue( m_bitmap.GetPosition().y );
    m_rotation.SetAngleValue( m_bitmap.GetReferenceImage().GetOrientation() );

    // A UNIT_BINDER only reads wxTextEntry and wxStaticText controls, so a spin control would
    // silently report 0.
    m_ModOpacity->SetValue( m_bitmap.GetReferenceImage().GetOpacity() );

    if( !m_imageEditor->TransferDataToWindow() )
        return false;

    VECTOR2I size = m_imageEditor->GetImageSize();
    m_width.ChangeValue( size.x );
    m_height.ChangeValue( size.y );

    return true;
}


bool DIALOG_IMAGE_PROPERTIES::TransferDataFromWindow()
{
    REFERENCE_IMAGE& refImage = m_bitmap.GetReferenceImage();

    if( m_imageEditor->TransferDataFromWindow() )
    {
        SCH_COMMIT commit( m_frame );

        // Save old image in undo list if not already in edit
        if( m_bitmap.GetEditFlags() == 0 )
            commit.Modify( &m_bitmap, m_frame->GetScreen() );

        // Update our bitmap from the editor
        m_imageEditor->TransferToImage( refImage.MutableImage() );

        m_bitmap.SetPosition( VECTOR2I( m_posX.GetIntValue(), m_posY.GetIntValue() ) );
        refImage.SetOrientation( m_rotation.GetAngleValue() );
        refImage.SetOpacity( m_ModOpacity->GetValue() );

        if( !commit.Empty() )
            commit.Push( _( "Image Properties" ) );

        return true;
    }

    return false;
}


void DIALOG_IMAGE_PROPERTIES::onWidthChanged( wxCommandEvent& aEvent )
{
    double newWidth = m_width.GetDoubleValue();

    if( newWidth <= 0 )
        return;

    VECTOR2I size = m_imageEditor->GetImageSize();

    if( size.x > 0 )
    {
        m_imageEditor->SetScale( m_imageEditor->GetScale() * newWidth / size.x );
        m_height.ChangeDoubleValue( m_imageEditor->GetImageSize().y );
    }
}


void DIALOG_IMAGE_PROPERTIES::onHeightChanged( wxCommandEvent& aEvent )
{
    double newHeight = m_height.GetDoubleValue();

    if( newHeight <= 0 )
        return;

    VECTOR2I size = m_imageEditor->GetImageSize();

    if( size.y > 0 )
    {
        m_imageEditor->SetScale( m_imageEditor->GetScale() * newHeight / size.y );
        m_width.ChangeDoubleValue( m_imageEditor->GetImageSize().x );
    }
}


void DIALOG_IMAGE_PROPERTIES::onScaleChanged( wxCommandEvent& aEvent )
{
    double scale = m_imageEditor->GetScale();

    if( scale <= 0 )
        return;

    // SetScale() would rewrite the scale field and send the caret back to its start on every
    // keystroke.
    m_imageEditor->UpdateImageScale( scale );

    VECTOR2I size = m_imageEditor->GetImageSize();
    m_width.ChangeDoubleValue( size.x );
    m_height.ChangeDoubleValue( size.y );
}
