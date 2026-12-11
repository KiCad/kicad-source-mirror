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

#ifndef __MINGW32__
// wx pins NTDDI_VERSION to Vista when it includes windows.h first, which hides these interop headers
#include <windows.h>
#include <unknwn.h>
#include <PrintManagerInterop.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <documentsource.h>
#include <documenttarget.h>
#include <printpreview.h>
#include <wincodec.h>
#include <windows.data.pdf.interop.h>
#endif

#include <printing.h>

#include <wx/print.h>
#include <wx/cmndata.h>

#ifndef __MINGW32__
#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <memory>
#include <mutex>
#include <vector>

#include <winrt/base.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Printing.h>
#include <winrt/Windows.Storage.h>

#include <wx/filename.h>
#include <wx/log.h>

namespace wdp = winrt::Windows::Data::Pdf;
namespace wf = winrt::Windows::Foundation;
namespace wgp = winrt::Windows::Graphics::Printing;

namespace
{
// Resolution for anything the driver cannot take as vectors, such as images in the schematic
constexpr float PRINT_RASTER_DPI = 600.0f;

// Preview pages are drawn at twice their on-screen size so they stay sharp on high DPI displays
constexpr float PREVIEW_OVERSAMPLE = 2.0f;

// The PDF renderer turns strokes thinner than one target pixel into hairlines that print 1/96 inch wide
constexpr float RECORD_PIXELS_PER_DIP = PRINT_RASTER_DPI / 96.0f;

// Keeps the recording target within the largest bitmap Direct2D can create
constexpr float RECORD_MAX_PIXELS = 16384.0f;


/**
 * Run @a aFunc on a fresh MTA thread and return its result, rethrowing anything it throws.
 *
 * Blocking on a WinRT async operation from the UI STA can deadlock because the completion may
 * need that same apartment, so every wait on PDF loading goes through here.
 */
template <typename FUNC>
auto runInMta( FUNC&& aFunc )
{
    return std::async( std::launch::async,
                       [&aFunc]()
                       {
                           winrt::init_apartment( winrt::apartment_type::multi_threaded );

                           struct UNINIT
                           {
                               ~UNINIT() { winrt::uninit_apartment(); }
                           } uninit;

                           return aFunc();
                       } )
            .get();
}


/**
 * Pump window messages until @a aDone returns true or the application is quitting.
 *
 * The print UI calls back into this thread, so it has to keep dispatching while the job is in
 * flight.
 */
template <typename PRED>
bool pumpUntil( PRED&& aDone )
{
    MSG msg;

    while( !aDone() )
    {
        // Completion events arrive on pool threads without a message, so poll as well
        ::MsgWaitForMultipleObjectsEx( 0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE );

        while( ::PeekMessageW( &msg, nullptr, 0, 0, PM_REMOVE ) )
        {
            if( msg.message == WM_QUIT )
            {
                ::PostQuitMessage( static_cast<int>( msg.wParam ) );
                return false;
            }

            ::TranslateMessage( &msg );
            ::DispatchMessageW( &msg );
        }
    }

    return true;
}


wgp::PrintTaskOptions taskOptions( ::IInspectable* aOptions )
{
    wf::IInspectable options;
    winrt::copy_from_abi( options, aOptions );
    return options.as<wgp::PrintTaskOptions>();
}


// Pages are recorded once as Direct2D command lists, which the print control spools to the driver
// as vector XPS and the preview plays into a bitmap
class PDF_PRINT_SOURCE : public winrt::implements<PDF_PRINT_SOURCE, wgp::IPrintDocumentSource,
                                                  IPrintDocumentPageSource, IPrintPreviewPageCollection>
{
public:
    explicit PDF_PRINT_SOURCE( const wdp::PdfDocument& aPdf ) :
            m_pdf( aPdf ),
            m_pageCount( aPdf.PageCount() ),
            m_pictures( m_pageCount )
    {
        const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;

        // WARP covers sessions without a usable GPU, such as some remote desktops
        if( FAILED( ::D3D11CreateDevice( nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0,
                                         D3D11_SDK_VERSION, m_d3dDevice.put(), nullptr, nullptr ) ) )
        {
            winrt::check_hresult( ::D3D11CreateDevice( nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, nullptr, 0,
                                                       D3D11_SDK_VERSION, m_d3dDevice.put(), nullptr, nullptr ) );
        }

        winrt::com_ptr<IDXGIDevice> dxgiDevice = m_d3dDevice.as<IDXGIDevice>();

        // The PDF renderer draws on its own pool threads
        winrt::com_ptr<ID2D1Factory1> factory;
        winrt::check_hresult( ::D2D1CreateFactory( D2D1_FACTORY_TYPE_MULTI_THREADED, factory.put() ) );
        winrt::check_hresult( factory->CreateDevice( dxgiDevice.get(), m_d2dDevice.put() ) );
        winrt::check_hresult( m_d2dDevice->CreateDeviceContext( D2D1_DEVICE_CONTEXT_OPTIONS_NONE, m_context.put() ) );
        winrt::check_hresult( ::PdfCreateRenderer( dxgiDevice.get(), m_renderer.put() ) );
        winrt::check_hresult( ::CoCreateInstance( CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                  IID_PPV_ARGS( m_wic.put() ) ) );
    }

    HRESULT STDMETHODCALLTYPE GetPreviewPageCollection( IPrintDocumentPackageTarget*  aTarget,
                                                        IPrintPreviewPageCollection** aPages ) override
    {
        try
        {
            winrt::com_ptr<IPrintPreviewDxgiPackageTarget> previewTarget;
            winrt::check_hresult( aTarget->GetPackageTarget( ID_PREVIEWPACKAGETARGET_DXGI,
                                                             IID_PPV_ARGS( previewTarget.put() ) ) );

            std::lock_guard<std::mutex> lock( m_mutex );
            m_previewTarget = previewTarget;
            *aPages = get_strong().as<IPrintPreviewPageCollection>().detach();
            return S_OK;
        }
        catch( ... )
        {
            return winrt::to_hresult();
        }
    }

    HRESULT STDMETHODCALLTYPE MakeDocument( ::IInspectable* aOptions, IPrintDocumentPackageTarget* aTarget ) override
    {
        try
        {
            wgp::PrintTaskOptions options = taskOptions( aOptions );
            std::vector<uint32_t> pages = selectedPages( options );

            std::lock_guard<std::mutex> lock( m_mutex );

            D2D1_PRINT_CONTROL_PROPERTIES props = { D2D1_PRINT_FONT_SUBSET_MODE_DEFAULT, PRINT_RASTER_DPI,
                                                    D2D1_COLOR_SPACE_SRGB };
            winrt::com_ptr<ID2D1PrintControl> control;
            winrt::check_hresult( m_d2dDevice->CreatePrintControl( m_wic.get(), aTarget, props, control.put() ) );

            for( uint32_t i = 0; i < pages.size(); ++i )
            {
                wgp::PrintPageDescription paper = options.GetPageDescription( i + 1 );
                const PICTURE&            pic = picture( pages[i] );

                winrt::com_ptr<ID2D1CommandList> sheet;
                winrt::check_hresult( m_context->CreateCommandList( sheet.put() ) );

                drawInto( sheet.get(),
                          [&]()
                          {
                              drawOnPaper( pic, paper );
                          } );

                winrt::check_hresult( sheet->Close() );

                winrt::check_hresult( control->AddPage( sheet.get(),
                                                        D2D1::SizeF( paper.PageSize.Width, paper.PageSize.Height ),
                                                        nullptr ) );
            }

            winrt::check_hresult( control->Close() );
            return S_OK;
        }
        catch( ... )
        {
            HRESULT hr = winrt::to_hresult();
            wxLogTrace( PRINTING_TRACE, "Failed to make print document: 0x%08x", static_cast<unsigned>( hr ) );
            return hr;
        }
    }

    HRESULT STDMETHODCALLTYPE Paginate( UINT32, ::IInspectable* aOptions ) override
    {
        try
        {
            wgp::PrintTaskOptions                          options = taskOptions( aOptions );
            wgp::PrintPageDescription                      paper = options.GetPageDescription( 1 );
            winrt::com_ptr<IPrintPreviewDxgiPackageTarget> target;

            {
                std::lock_guard<std::mutex> lock( m_mutex );
                m_previewPaper = paper;
                target = m_previewTarget;
            }

            if( !target )
                return E_UNEXPECTED;

            // Called unlocked because the preview target may call MakePage back on this thread
            winrt::check_hresult( target->SetJobPageCount( PageCountType::FinalPageCount, m_pageCount ) );
            winrt::check_hresult( target->InvalidatePreview() );
            return S_OK;
        }
        catch( ... )
        {
            return winrt::to_hresult();
        }
    }

    HRESULT STDMETHODCALLTYPE MakePage( UINT32 aJobPage, FLOAT aWidth, FLOAT aHeight ) override
    {
        try
        {
            uint32_t jobPage = aJobPage == JOB_PAGE_APPLICATION_DEFINED ? 1 : aJobPage;

            if( jobPage < 1 || jobPage > m_pageCount || aWidth <= 0 || aHeight <= 0 )
                return E_INVALIDARG;

            std::lock_guard<std::mutex> lock( m_mutex );

            if( !m_previewTarget || m_previewPaper.PageSize.Width <= 0 || m_previewPaper.PageSize.Height <= 0 )
                return E_UNEXPECTED;

            const PICTURE& pic = picture( jobPage - 1 );

            D3D11_TEXTURE2D_DESC desc = {};
            desc.Width = static_cast<UINT>( std::ceil( aWidth * PREVIEW_OVERSAMPLE ) );
            desc.Height = static_cast<UINT>( std::ceil( aHeight * PREVIEW_OVERSAMPLE ) );
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

            winrt::com_ptr<ID3D11Texture2D> texture;
            winrt::check_hresult( m_d3dDevice->CreateTexture2D( &desc, nullptr, texture.put() ) );
            winrt::com_ptr<IDXGISurface> surface = texture.as<IDXGISurface>();

            D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                    D2D1::PixelFormat( DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED ) );
            winrt::com_ptr<ID2D1Bitmap1> bitmap;
            winrt::check_hresult( m_context->CreateBitmapFromDxgiSurface( surface.get(), &props, bitmap.put() ) );

            wf::Size paperSize = m_previewPaper.PageSize;
            float    scale = PREVIEW_OVERSAMPLE * std::min( aWidth / paperSize.Width, aHeight / paperSize.Height );

            drawInto( bitmap.get(),
                      [&]()
                      {
                          m_context->Clear( D2D1::ColorF( D2D1::ColorF::White ) );
                          m_context->SetTransform( D2D1::Matrix3x2F::Scale( scale, scale ) );
                          drawOnPaper( pic, m_previewPaper );
                      } );

            // The preview target copies the surface on the shared D3D device, which must not race our drawing
            return m_previewTarget->DrawPage( jobPage, surface.get(), 96.0f * PREVIEW_OVERSAMPLE,
                                              96.0f * PREVIEW_OVERSAMPLE );
        }
        catch( ... )
        {
            HRESULT hr = winrt::to_hresult();
            wxLogTrace( PRINTING_TRACE, "Failed to preview page %u: 0x%08x", aJobPage, static_cast<unsigned>( hr ) );
            return hr;
        }
    }

private:
    struct PICTURE
    {
        winrt::com_ptr<ID2D1CommandList> commands;
        D2D1_SIZE_F                      size;
    };

    // The page as drawn by the PDF renderer, recorded on first use
    const PICTURE& picture( uint32_t aIndex )
    {
        PICTURE& pic = m_pictures[aIndex];

        if( pic.commands )
            return pic;

        wdp::PdfPage page = m_pdf.GetPage( aIndex );
        wf::Size     src = page.Size();
        float        scale = std::min( RECORD_PIXELS_PER_DIP,
                                       RECORD_MAX_PIXELS / std::max( { src.Width, src.Height, 1.0f } ) );

        // A command list has no pixel size for the renderer to fall back on, so it must be given one
        UINT32 width = std::max<UINT32>( 1, static_cast<UINT32>( std::lround( src.Width * scale ) ) );
        UINT32 height = std::max<UINT32>( 1, static_cast<UINT32>( std::lround( src.Height * scale ) ) );
        PDF_RENDER_PARAMS params = PdfRenderParams( D2D1::RectF( 0, 0, src.Width, src.Height ), width, height );

        winrt::com_ptr<ID2D1CommandList> commands;
        winrt::check_hresult( m_context->CreateCommandList( commands.put() ) );

        drawInto( commands.get(),
                  [&]()
                  {
                      winrt::check_hresult( m_renderer->RenderPageToDeviceContext( winrt::get_unknown( page ),
                                                                                   m_context.get(), &params ) );
                  } );

        winrt::check_hresult( commands->Close() );

        pic.commands = commands;
        pic.size = D2D1::SizeF( static_cast<float>( width ), static_cast<float>( height ) );
        return pic;
    }

    // Centre @a aPicture on the imageable area, turning it a quarter turn when its orientation differs
    // from the paper so a landscape sheet fills portrait paper instead of shrinking to half its size
    void drawOnPaper( const PICTURE& aPicture, const wgp::PrintPageDescription& aPaper )
    {
        D2D1::Matrix3x2F paperTransform;
        m_context->GetTransform( &paperTransform );

        D2D1_SIZE_F size = aPicture.size;
        wf::Rect    area = aPaper.ImageableRect;
        bool        rotate = ( size.width > size.height ) != ( area.Width > area.Height );
        float       fitW = rotate ? size.height : size.width;
        float       fitH = rotate ? size.width : size.height;
        float       scale = std::min( area.Width / fitW, area.Height / fitH );

        D2D1::Matrix3x2F place = D2D1::Matrix3x2F::Translation( -size.width / 2, -size.height / 2 )
                                 * D2D1::Matrix3x2F::Rotation( rotate ? -90.0f : 0.0f )
                                 * D2D1::Matrix3x2F::Scale( scale, scale )
                                 * D2D1::Matrix3x2F::Translation( area.X + area.Width / 2,
                                                                  area.Y + area.Height / 2 );

        m_context->SetTransform( place * paperTransform );
        m_context->DrawImage( aPicture.commands.get() );
        m_context->SetTransform( paperTransform );
    }

    // Run @a aDraw between BeginDraw and EndDraw on @a aTarget, leaving the context with no target
    template <typename DRAW>
    void drawInto( ID2D1Image* aTarget, DRAW&& aDraw )
    {
        m_context->SetTarget( aTarget );
        m_context->SetTransform( D2D1::Matrix3x2F::Identity() );
        m_context->BeginDraw();

        try
        {
            aDraw();
        }
        catch( ... )
        {
            m_context->EndDraw();
            m_context->SetTarget( nullptr );
            throw;
        }

        HRESULT hr = m_context->EndDraw();
        m_context->SetTarget( nullptr );
        winrt::check_hresult( hr );
    }

    // Zero-based PDF pages to spool, from the page selection made in the print UI
    std::vector<uint32_t> selectedPages( const wgp::PrintTaskOptions& aOptions ) const
    {
        std::vector<uint32_t> pages;

        for( const wgp::PrintPageRange& range : aOptions.CustomPageRanges() )
        {
            wxLogTrace( PRINTING_TRACE, "Selected page range %d-%d", range.FirstPageNumber(), range.LastPageNumber() );

            for( int32_t page = range.FirstPageNumber(); page <= range.LastPageNumber(); ++page )
            {
                if( page >= 1 && static_cast<uint32_t>( page ) <= m_pageCount )
                    pages.push_back( static_cast<uint32_t>( page - 1 ) );
            }
        }

        if( pages.empty() )
        {
            for( uint32_t i = 0; i < m_pageCount; ++i )
                pages.push_back( i );
        }

        return pages;
    }

    wdp::PdfDocument     m_pdf;
    uint32_t             m_pageCount;
    std::vector<PICTURE> m_pictures;

    // The print UI calls in on its own threads, and one device context is shared by all of them
    std::mutex m_mutex;

    winrt::com_ptr<ID3D11Device>                   m_d3dDevice;
    winrt::com_ptr<ID2D1Device>                    m_d2dDevice;
    winrt::com_ptr<ID2D1DeviceContext>             m_context;
    winrt::com_ptr<IPdfRendererNative>             m_renderer;
    winrt::com_ptr<IWICImagingFactory>             m_wic;
    winrt::com_ptr<IPrintPreviewDxgiPackageTarget> m_previewTarget;
    wgp::PrintPageDescription                      m_previewPaper{};
};


// Shared with the print task's Completed handler, which can outlive the printer object
struct JOB_STATE
{
    std::atomic<bool>                     done{ false };
    std::atomic<wgp::PrintTaskCompletion> completion{ wgp::PrintTaskCompletion::Abandoned };
};


class WIN_PDF_PRINTER
{
public:
    WIN_PDF_PRINTER( HWND aOwner, const wdp::PdfDocument& aPdf, const winrt::hstring& aJobName, int aCurrentPage ) :
            m_owner( aOwner ),
            m_source( winrt::make<PDF_PRINT_SOURCE>( aPdf ) ),
            m_jobName( aJobName ),
            m_currentPage( aCurrentPage ),
            m_job( std::make_shared<JOB_STATE>() )
    {
    }

    ~WIN_PDF_PRINTER() { cleanup(); }

    KIPLATFORM::PRINTING::PRINT_RESULT Run()
    {
        using KIPLATFORM::PRINTING::PRINT_RESULT;

        auto factory = winrt::get_activation_factory<wgp::PrintManager, IPrintManagerInterop>();

        winrt::check_hresult( factory->GetForWindow( m_owner, winrt::guid_of<wgp::PrintManager>(),
                                                     winrt::put_abi( m_printManager ) ) );

        std::shared_ptr<JOB_STATE> job = m_job;
        wgp::IPrintDocumentSource  source = m_source;
        winrt::hstring             jobName = m_jobName;
        bool                       offerCurrent = m_currentPage > 0;

        m_taskRequestedToken = m_printManager.PrintTaskRequested(
                [job, source, jobName, offerCurrent]( const wgp::PrintManager&,
                                                      const wgp::PrintTaskRequestedEventArgs& aArgs )
                {
                    wgp::PrintTask task = aArgs.Request().CreatePrintTask(
                            jobName,
                            [source]( const wgp::PrintTaskSourceRequestedArgs& aSourceArgs )
                            {
                                aSourceArgs.SetSource( source );
                            } );

                    wgp::PrintPageRangeOptions ranges = task.Options().PageRangeOptions();
                    ranges.AllowAllPages( true );
                    ranges.AllowCurrentPage( offerCurrent );
                    ranges.AllowCustomSetOfPages( true );
                    task.Options().DisplayedOptions().Append( wgp::StandardPrintTaskOptions::CustomPageRanges() );

                    task.Completed(
                            [job]( const wgp::PrintTask&, const wgp::PrintTaskCompletedEventArgs& aDone )
                            {
                                job->completion = aDone.Completion();
                                job->done = true;
                            } );
                } );

        wf::IAsyncOperation<bool> showOp{ nullptr };

        winrt::check_hresult( factory->ShowPrintUIForWindowAsync( m_owner, winrt::guid_of<wf::IAsyncOperation<bool>>(),
                                                                  winrt::put_abi( showOp ) ) );

        if( !pumpUntil(
                    [&]()
                    {
                        return showOp.Status() != wf::AsyncStatus::Started;
                    } ) )
            return PRINT_RESULT::CANCELLED;

        if( showOp.Status() != wf::AsyncStatus::Completed || !showOp.GetResults() )
        {
            int32_t hr = showOp.Status() == wf::AsyncStatus::Error ? int32_t( showOp.ErrorCode() ) : 0;
            wxLogTrace( PRINTING_TRACE, "Print UI was not shown, status %d hr 0x%08x", int( showOp.Status() ), hr );
            return PRINT_RESULT::FAILED_TO_PRINT;
        }

        // The print UI is modeless, so keep the owner from starting a second job underneath it
        m_reenableOwner = !::EnableWindow( m_owner, FALSE );

        // The PDF has to outlive spooling, which ends after the UI closes
        if( !pumpUntil(
                    [&]()
                    {
                        return job->done.load();
                    } ) )
            return PRINT_RESULT::CANCELLED;

        switch( job->completion.load() )
        {
        case wgp::PrintTaskCompletion::Submitted: return PRINT_RESULT::OK;
        case wgp::PrintTaskCompletion::Failed: return PRINT_RESULT::FAILED_TO_PRINT;
        default: return PRINT_RESULT::CANCELLED;
        }
    }

private:
    void cleanup()
    {
        if( m_reenableOwner )
        {
            ::EnableWindow( m_owner, TRUE );
            m_reenableOwner = false;
        }

        if( m_printManager )
            m_printManager.PrintTaskRequested( m_taskRequestedToken );

        m_printManager = nullptr;
    }

    HWND                       m_owner;
    wgp::IPrintDocumentSource  m_source;
    winrt::hstring             m_jobName;
    int                        m_currentPage;
    std::shared_ptr<JOB_STATE> m_job;

    bool               m_reenableOwner = false;
    wgp::PrintManager  m_printManager{ nullptr };
    winrt::event_token m_taskRequestedToken{};
};
} // namespace


namespace KIPLATFORM
{
namespace PRINTING
{
    PRINT_RESULT PrintPDF( const std::string& aFile, int aCurrentPage )
    {
        wxFileName     fn( wxString::FromUTF8( aFile ) );
        winrt::hstring path( fn.GetFullPath().ToStdWstring() );

        if( !fn.FileExists() )
            return PRINT_RESULT::FILE_NOT_FOUND;

        wdp::PdfDocument pdf{ nullptr };

        try
        {
            pdf = runInMta(
                    [&]()
                    {
                        auto file = winrt::Windows::Storage::StorageFile::GetFileFromPathAsync( path ).get();
                        return wdp::PdfDocument::LoadFromFileAsync( file ).get();
                    } );
        }
        catch( const winrt::hresult_error& e )
        {
            wxLogTrace( PRINTING_TRACE, "Failed to load %s: %s", aFile, winrt::to_string( e.message() ) );
            return PRINT_RESULT::FAILED_TO_LOAD;
        }

        if( !pdf || pdf.PageCount() == 0 )
            return PRINT_RESULT::FAILED_TO_LOAD;

        HWND owner = ::GetActiveWindow();

        if( !owner )
            owner = ::GetForegroundWindow();

        if( !owner )
            return PRINT_RESULT::FAILED_TO_PRINT;

        PRINT_RESULT result = PRINT_RESULT::FAILED_TO_PRINT;

        try
        {
            WIN_PDF_PRINTER printer( owner, pdf, winrt::hstring( fn.GetName().ToStdWstring() ), aCurrentPage );
            result = printer.Run();
        }
        catch( const winrt::hresult_error& e )
        {
            wxLogTrace( PRINTING_TRACE, "Print failed: %s", winrt::to_string( e.message() ) );
        }
        catch( const std::exception& e )
        {
            wxLogTrace( PRINTING_TRACE, "Print failed: %s", e.what() );
        }

        return result;
    }
} // namespace PRINTING
} // namespace KIPLATFORM

#else

namespace KIPLATFORM
{
namespace PRINTING
{
    PRINT_RESULT PrintPDF( std::string const&, int )
    {
        return PRINT_RESULT::UNSUPPORTED;
    }
} // namespace PRINTING
} // namespace KIPLATFORM

#endif

namespace KIPLATFORM
{
namespace PRINTING
{
    // Windows spools through the driver rather than a scratch file, so the wx-level filename
    // only ever holds the destination the user asked for
    void ResetPrintToFilePath( wxPrintData& )
    {
    }
} // namespace PRINTING
} // namespace KIPLATFORM
