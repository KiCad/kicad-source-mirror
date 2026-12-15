/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2018 jean-pierre.charras jp.charras at wanadoo.fr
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

#pragma once

#include <optional>

#include <wx/bitmap.h>
#include <wx/image.h>

#include <core/mirror.h>
#include <kiid.h>
#include <math/box2.h>
#include <gal/color4d.h>

class LINE_READER;
class PLOTTER;


/**
 * This class handle bitmap images in KiCad.
 *
 * It is not intended to be used alone, but inside another class so all methods are protected
 * or private.  It is used in #SCH_BITMAP class, #DS_DRAW_ITEM_BITMAP, and possibly others in
 * the future.
 *
 * @warning Not all plotters are able to plot a bitmap.  Mainly GERBER plotters cannot.
 */
class BITMAP_BASE
{
public:
    BITMAP_BASE( const VECTOR2I& pos = VECTOR2I( 0, 0 ) );

    BITMAP_BASE( const BITMAP_BASE& aSchBitmap );

    ~BITMAP_BASE()
    {
        delete m_bitmap;
        delete m_image;
        delete m_originalImage;
    }

    /*
     * Accessors:
     */
    double GetPixelSizeIu() const { return m_pixelSizeIu; }
    void SetPixelSizeIu( double aPixSize ) { m_pixelSizeIu = aPixSize; }

    wxImage* GetImageData() { return m_image; }
    const wxImage* GetImageData() const { return m_image; }

    const wxImage* GetOriginalImageData() const { return m_originalImage; }

    double GetScale() const { return m_scale; }
    void SetScale( double aScale ) { m_scale = aScale; }

    KIID GetImageID() const { return m_imageId; }

    /**
     * Copy aItem image to this object and update #m_bitmap.
     */
    void ImportData( BITMAP_BASE& aItem );

    /**
     * This scaling factor depends on #m_pixelSizeIu and #m_scale.
     *
     * #m_pixelSizeIu gives the scaling factor between a pixel size and the internal units.
     * #m_scale is an user dependent value, and gives the "zoom" value.
     *  - #m_scale = 1.0 = original size of bitmap.
     *  - #m_scale < 1.0 = the bitmap is drawn smaller than its original size.
     *  - #m_scale > 1.0 = the bitmap is drawn bigger than its original size.
     *
     * @return The scaling factor from pixel size to actual draw size.
     */
    double GetScalingFactor() const
    {
        return m_pixelSizeIu * m_scale;
    }

    /**
     * @return the actual size (in user units, not in pixels) of the image
     */
    VECTOR2I GetSize() const;

    /**
     * @return the size in pixels of the image
     */
    VECTOR2I GetSizePixels() const
    {
        if( m_image )
            return VECTOR2I( m_image->GetWidth(), m_image->GetHeight() );
        else
            return VECTOR2I( 0, 0 );
    }

    /**
     * @return the bitmap definition in ppi, the default is 300 ppi.
     */
    int GetPPI() const
    {
        return m_ppi;
    }

    /**
     * Recompute the PPI the way it was computed before the pixels/cm truncation fix.
     *
     * Used only to migrate the stored image scale of pre-fix designs.  Returns the same
     * value as GetPPI() whenever the embedded resolution has no fractional pixels/cm.
     *
     * @return the PPI a pre-fix KiCad would have derived from the embedded image.
     */
    int GetLegacyPPI() const;

    /**
     * Return the orthogonal, bounding box of this object for display purposes.
     *
     * This box should be an enclosing perimeter for visible components of this object,
     * and the units should be in the pcb or schematic coordinate system.  It is OK to
     * overestimate the size by a few counts.
     */
    const BOX2I GetBoundingBox() const;

    void DrawBitmap( wxDC* aDC, const VECTOR2I& aPos,
                     const KIGFX::COLOR4D& aBackgroundColor = KIGFX::COLOR4D::UNSPECIFIED ) const;

    /**
     * Reads and stores in memory an image file.
     *
     * Initialize the bitmap format used to draw this item.  Supported images formats are
     * format supported by wxImage if all handlers are loaded.  By default, .png, .jpeg
     * are always loaded.
     *
     * @param aFullFilename The full filename of the image file to read.
     * @return  true if success reading else false.
     */
    bool ReadImageFile( const wxString& aFullFilename );

    /**
     * Reads and stores in memory an image file.
     *
     * Initialize the bitmap format used to draw this item.
     *
     * Supported images formats are format supported by wxImage if all handlers are loaded.
     * By default, .png, .jpeg are always loaded.
     *
     * @param aInStream an input stream containing the file data.
     * @return true if success reading else false.
     */
    bool ReadImageFile( wxInputStream& aInStream );

    /**
     * Reads and stores in memory an image file.
     *
     * Initialize the bitmap format used to draw this item.
     *
     * Supported images formats are format supported by wxImage if all handlers are loaded.
     * By default, .png, .jpeg are always loaded.
     *
     * @param aBuf a memory buffer containing the file data.
     * @return true if success reading else false.
     */
    bool ReadImageFile( wxMemoryBuffer& aBuf );

    /**
     * Set the image from an existing wxImage.
     */
    bool SetImage( const wxImage& aImage );

    /**
     * Show finished pixels in place of the image, without disturbing the scale or the
     * resolution.
     *
     * Used for a temporary view, such as a conversion preview. Any rotation or mirroring
     * already in the image is taken as final. Calling this again replaces the view;
     * EndPreviewImage() puts the real image back.
     */
    void BeginPreviewImage( const wxImage& aImage );

    /**
     * Put back the image a preview stood in for, and do nothing if none is showing.
     */
    void EndPreviewImage();

    /**
     * Write the bitmap data to \a aOutStream.
     *
     * This writes binary data, not hexadecimal strings
     *
     * @param aOutStream The output stream to write to.
     * @return true if success writing else false.
     */
    bool SaveImageData( wxOutputStream& aOutStream ) const;

    /**
     * Load an image data saved by #SaveImageData.
     *
     * The file format must be png format in hexadecimal.
     *
     * @param aLine the #LINE_READER used to read the data file.
     * @param aErrorMsg Description of the error if an error occurs while loading the
     *                  png bitmap data.
     * @return true if the bitmap loaded successfully.
     */
    bool LoadLegacyData( LINE_READER& aLine, wxString& aErrorMsg );

    /**
     * Mirror image vertically (i.e. relative to its horizontal X axis ) or horizontally (i.e
     * relative to its vertical Y axis).
     * @param aFlipDirection the direction to flip the image.
     */
    void Mirror( FLIP_DIRECTION aFlipDirection );

    /**
     * Rotate image CW or CCW.
     *
     * @param aRotateCCW true to rotate CCW or false to rotate CW.
     */
    void Rotate( bool aRotateCCW );

    void ConvertToGreyscale();

    /**
     * Invert the colours of the image (e.g. white becomes black).
     *
     * The alpha channel is not modified.
     */
    void InvertColors();

    /**
     * Convert \a aColour to transparent in the image, proportionally to the 'distance'
     * of each pixel from \a aColour.
     *
     * Pixels matching \a aColour exactly become fully transparent. Pixels further
     * away from it keep proportionally more opacity. The alpha channel is added
     * if the image does not have one.
     */
    void ConvertColourToAlpha( const wxColour& aColour );

    bool IsMirroredX() const { return m_isMirroredX; }
    bool IsMirroredY() const { return m_isMirroredY; }
    EDA_ANGLE Rotation() const { return m_rotation; }

    /**
     * Plot bitmap on plotter.
     *
     * If the plotter does not support bitmaps, plot a
     *
     * @param aPlotter the plotter to use.
     * @param aPos the position of the center of the bitmap.
     * @param aDefaultColor the color used to plot the rectangle when bitmap is not supported.
     * @param aDefaultPensize the pen size used to plot the rectangle when bitmap is not supported.
     */
    void PlotImage( PLOTTER* aPlotter, const VECTOR2I& aPos,
                    const KIGFX::COLOR4D& aDefaultColor, int aDefaultPensize ) const;

    /**
     * Return the bitmap type (png, jpeg, etc.)
     */
    wxBitmapType GetImageType() const { return m_imageType; }

    /**
     * Set the bitmap type (png, jpeg, etc.)
     */
    void SetImageType( wxBitmapType aType ) { m_imageType = aType; }

private:
    /**
     * Resets the image data buffer using the current image data.
     */
    void updateImageDataBuffer();

    /**
     * Detach #m_imageData before it changes.
     *
     * Copies share the encoded buffer, so changing it in place would change every copy.
     */
    void dropImageData() { m_imageData = wxMemoryBuffer(); }

    /**
     * Rebuild the internal bitmap used to draw/plot image.
     *
     * This must be called after a #m_image change.
     *
     * @param aResetID is used to reset the cache ID used for OpenGL rendering.
     */
    void rebuildBitmap( bool aResetID = true );

    /**
     * Ensure the cached wxBitmap is up-to-date with the current wxImage.
     * Rebuilds the bitmap if it has been invalidated by a transform operation.
     */
    void ensureBitmapUpToDate() const;

    void updatePPI();

    /**
     * Mirror the wxImage pixel data in-place without allocating a new image.
     */
    static void mirrorImageInPlace( wxImage& aImage, FLIP_DIRECTION aFlipDirection );

    /**
     * Invert the colour of every pixel of the wxImage in-place without allocating a new image.
     *
     * The alpha channel is not modified.
     */
    static void invertImageInPlace( wxImage& aImage );

    double    m_scale;              ///< The scaling factor of the bitmap
                                    ///< with #m_pixelSizeIu, controls the actual draw size.
    mutable wxMemoryBuffer m_imageData; ///< Cached encoded image data (PNG/JPEG).
    wxBitmapType   m_imageType;     ///< The image type (png, jpeg, etc.).

    /// Everything a preview image stands in for, kept so it can be put back exactly.
    struct PREVIEW_SAVE
    {
        wxImage   m_image;
        wxImage   m_originalImage;
        KIID      m_imageId;
        EDA_ANGLE m_rotation;
        bool      m_isMirroredX;
        bool      m_isMirroredY;
    };

    std::optional<PREVIEW_SAVE> m_previewSave; ///< Set only while a preview is showing.

    wxImage*  m_image;              ///< The raw, uncompressed image data.
    wxImage*  m_originalImage;      ///< Raw image data, not transformed by rotate/mirror.
    mutable wxBitmap* m_bitmap;     ///< The bitmap used to draw/plot image.
    mutable bool      m_bitmapDirty;///< True when m_bitmap needs rebuilding from m_image.
    double    m_pixelSizeIu;        ///< The scaling factor of the bitmap to convert the bitmap
                                    ///< size (in pixels) to internal KiCad units.  This usually
                                    ///< does not change.
    int       m_ppi;                ///< The bitmap definition. The default is 300PPI.
    KIID      m_imageId;
    bool      m_isMirroredX;        // Used for OpenGL rendering only
    bool      m_isMirroredY;        // Used for OpenGL rendering only
    EDA_ANGLE m_rotation;           // Used for OpenGL rendering only
};
