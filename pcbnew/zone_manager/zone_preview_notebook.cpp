/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2023 Ethan Chien <liangtie.qian@gmail.com>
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

#include "zone_preview_notebook.h"
#include <memory>
#include <wx/debug.h>
#include <wx/event.h>
#include <wx/imaglist.h>
#include <wx/panel.h>
#include <wx/gdicmn.h>
#include <wx/string.h>
#include <wx/sizer.h>
#include <wx/dcbuffer.h>
#include <board.h>
#include <zone.h>
#include <lseq.h>
#include <gal/color4d.h>
#include <view/view.h>
#include <widgets/color_swatch.h>
#include <settings/color_settings.h>
#include <zone_manager/zone_preview_canvas.h>
#include <pcb_edit_frame.h>


enum LAYER_ICON_SIZE
{
    WIDTH = 16,
    HEIGHT = 16,

};


class ZONE_PREVIEW_NOTEBOOK_PAGE : public wxPanel
{
public:
    ZONE_PREVIEW_NOTEBOOK_PAGE( wxWindow* aParent, PCB_LAYER_ID aLayer ) :
            wxPanel( aParent ),
            m_layer( aLayer ),
            m_canvas( nullptr )
    {
        SetSizer( new wxBoxSizer( wxHORIZONTAL ) );
    }

    // Only once the page is in the notebook, as adding it reparents the page and strands an EGL surface
    void CreateCanvas( BOARD* aBoard, ZONE* aZone, GAL_DISPLAY_OPTIONS_IMPL& aOpts,
                       EDA_DRAW_PANEL_GAL::GAL_TYPE aGalType )
    {
        m_canvas = new ZONE_PREVIEW_CANVAS( aBoard, std::unique_ptr<ZONE>( aZone->Clone( m_layer ) ), m_layer, this,
                                            aOpts, aGalType );
        GetSizer()->Add( m_canvas, 1, wxEXPAND );
        Layout();
        GetSizer()->Fit( this );
    }

    void SetZone( ZONE* aZone, PCB_LAYER_ID aLayer )
    {
        m_layer = aLayer;
        m_canvas->SetZone( std::unique_ptr<ZONE>( aZone->Clone( aLayer ) ), aLayer );
    }

    PCB_LAYER_ID GetLayer() const { return m_layer; }
    ZONE_PREVIEW_CANVAS* GetCanvas() const { return m_canvas; }

private:
    PCB_LAYER_ID         m_layer;
    ZONE_PREVIEW_CANVAS* m_canvas;
};


ZONE_PREVIEW_NOTEBOOK::ZONE_PREVIEW_NOTEBOOK( wxWindow* aParent, PCB_BASE_FRAME* aPcbFrame ) :
        wxNotebook( aParent, wxID_ANY, wxDefaultPosition, wxDefaultSize ),
        m_pcbFrame( aPcbFrame ),
        m_hasSavedZoom( false ),
        m_savedScale( 1.0 ),
        m_savedCenter( 0, 0 )
{
    Bind( wxEVT_BOOKCTRL_PAGE_CHANGED, &ZONE_PREVIEW_NOTEBOOK::OnPageChanged, this );

    wxSize swatchSize( LAYER_ICON_SIZE::WIDTH, LAYER_ICON_SIZE::HEIGHT );

    wxImageList* imageList = new wxImageList( swatchSize.x, swatchSize.y );

    for( int i = 0; i < PCB_LAYER_ID::PCB_LAYER_ID_COUNT; i++ )
    {
        const KIGFX::COLOR4D color = aPcbFrame->GetColorSettings()->GetColor( i );
        wxBitmap swatch = COLOR_SWATCH::MakeBitmap( color != COLOR4D::UNSPECIFIED ? color : COLOR4D::WHITE,
                                                    COLOR4D::UNSPECIFIED,
                                                    swatchSize,
                                                    { 5, 6 },
                                                    COLOR4D::WHITE,
                                                    { 1, 2, 2, 1 } );

        imageList->Add( swatch, *wxWHITE );
    }

    AssignImageList( imageList );

    Layout();
    GetSizer()->Fit( this );
}


void ZONE_PREVIEW_NOTEBOOK::OnZoneSelectionChanged( ZONE* aZone )
{
    int preferredLayer = UNDEFINED_LAYER;

    if( GetSelection() >= 0 && GetSelection() < (int) GetPageCount() )
    {
        ZONE_PREVIEW_NOTEBOOK_PAGE* curPage =
                static_cast<ZONE_PREVIEW_NOTEBOOK_PAGE*>( GetCurrentPage() );
        preferredLayer = curPage->GetLayer();

        KIGFX::VIEW* view = curPage->GetCanvas()->GetView();

        if( view )
        {
            m_savedScale = view->GetScale();
            m_savedCenter = view->GetCenter();
            m_hasSavedZoom = true;
        }
    }

    const LSEQ layers = aZone ? aZone->GetLayerSet().UIOrder() : LSEQ();

    // Detaching a page destroys the native window under its GAL canvas but leaves the canvas
    // repainting into it, so the pages have to be destroyed outright
    {
        // The page that inherits the selection must not drive the board layer
        wxEventBlocker blocker( this, wxEVT_BOOKCTRL_PAGE_CHANGED );

        while( GetPageCount() > layers.size() )
        {
            wxWindow* surplus = GetPage( GetPageCount() - 1 );

            RemovePage( GetPageCount() - 1 );
            delete surplus;
        }
    }

    // A zone on a rescue layer has no UI order, so it yields no pages and nothing to select
    if( layers.empty() )
        return;

    BOARD*                      board = m_pcbFrame->GetBoard();
    ZONE_PREVIEW_NOTEBOOK_PAGE* preferredPage = nullptr;

    for( size_t ii = 0; ii < layers.size(); ++ii )
    {
        PCB_LAYER_ID                layer = layers[ii];
        wxString                    layerName = board->GetLayerName( layer );
        ZONE_PREVIEW_NOTEBOOK_PAGE* page = nullptr;

        // Churning GL contexts on key repeat crashes macOS, so existing canvases are reused
        if( ii < GetPageCount() )
        {
            page = static_cast<ZONE_PREVIEW_NOTEBOOK_PAGE*>( GetPage( ii ) );

            if( page->GetLayer() != layer )
            {
                SetPageText( ii, layerName );
                SetPageImage( ii, layer );
            }

            page->SetZone( aZone, layer );
        }
        else
        {
            page = new ZONE_PREVIEW_NOTEBOOK_PAGE( this, layer );

            AddPage( page, layerName, false, layer );
            page->CreateCanvas( board, aZone, m_pcbFrame->GetGalDisplayOptions(),
                                m_pcbFrame->GetCanvas()->GetBackend() );
            page->Layout();
        }

        if( m_hasSavedZoom )
            page->GetCanvas()->LockZoom( m_savedScale, m_savedCenter );
        else
            page->GetCanvas()->ZoomFitScreen();

        if( layer == preferredLayer )
            preferredPage = page;
    }

    if( !preferredPage )
        preferredPage = static_cast<ZONE_PREVIEW_NOTEBOOK_PAGE*>( GetPage( 0 ) );

    SetSelection( FindPage( preferredPage ) );

    // Reinit canvas size parameters and display
    PostSizeEvent();
}


void ZONE_PREVIEW_NOTEBOOK::OnPageChanged( wxNotebookEvent& aEvent )
{
    aEvent.Skip();

    // Reinit canvas size parameters and display
    PostSizeEvent();
}


PCB_LAYER_ID ZONE_PREVIEW_NOTEBOOK::GetCurrentLayer() const
{
    const wxWindow* page = GetCurrentPage();

    if( !page )
        return UNDEFINED_LAYER;

    return static_cast<const ZONE_PREVIEW_NOTEBOOK_PAGE*>( page )->GetLayer();
}


void ZONE_PREVIEW_NOTEBOOK::FitCanvasToScreen()
{
    for( int ii = 0; ii < (int) GetPageCount(); ++ii )
        static_cast<ZONE_PREVIEW_NOTEBOOK_PAGE*>( GetPage( ii ) )->GetCanvas()->ZoomFitScreen();
}
