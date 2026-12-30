/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2020 Ian McInerney <Ian.S.McInerney at ieee.org>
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

#include <kiplatform/ui.h>

#include <algorithm>
#include <deque>

#include <wx/choice.h>
#include <wx/dataview.h>
#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/nonownedwnd.h>
#include <wx/popupwin.h>
#include <wx/settings.h>
#include <wx/toplevel.h>
#include <wx/weakref.h>
#include <wx/window.h>
#include <wx/log.h>

#include <gtk/gtk.h>
#include <gdk/gdk.h>

#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#endif

#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/gdkwayland.h>
#endif

#ifdef KICAD_WAYLAND
#include "wayland-pointer-constraints-unstable-v1.h"
#endif

// Set WXTRACE=KICAD_WAYLAND to see logs
const wxString traceWayland = wxS( "KICAD_WAYLAND" );
static const wxChar traceRhi[] = wxT( "KICAD_RHI" );


bool KIPLATFORM::UI::IsDarkTheme()
{
    wxColour bg = wxSystemSettings::GetColour( wxSYS_COLOUR_WINDOW );

    // Weighted W3C formula
    double brightness = ( bg.Red() / 255.0 ) * 0.299 +
                        ( bg.Green() / 255.0 ) * 0.587 +
                        ( bg.Blue() / 255.0 ) * 0.117;

    return brightness < 0.5;
}


wxColour KIPLATFORM::UI::GetDialogBGColour()
{
    return wxSystemSettings::GetColour( wxSYS_COLOUR_BTNFACE );
}


void KIPLATFORM::UI::GetInfoBarColours( wxColour& aFgColour, wxColour& aBgColour )
{
    // The GTK3.24 way of getting the colours is to use the style context
    // Earlier GTKs should be able to use the system settings
#if( GTK_CHECK_VERSION( 3, 24, 0 ) )
    GdkRGBA*         rgba;
    GtkWidgetPath*   path = gtk_widget_path_new();
    GtkStyleContext* sc = gtk_style_context_new();

    gtk_widget_path_append_type( path, GTK_TYPE_WINDOW );
    gtk_widget_path_iter_set_object_name( path, -1, "infobar" );
    gtk_widget_path_iter_add_class( path, -1, "info" );

    gtk_style_context_set_path( sc, path );
    gtk_style_context_set_state( sc, GTK_STATE_FLAG_NORMAL );

    gtk_style_context_get( sc, GTK_STATE_FLAG_NORMAL, "background-color", &rgba, NULL );
    aBgColour = wxColour( *rgba );
    gdk_rgba_free( rgba );

    gtk_style_context_get( sc, GTK_STATE_FLAG_NORMAL, "color", &rgba, NULL );
    aFgColour = wxColour( *rgba );
    gdk_rgba_free( rgba );

    // Some GTK themes use the plain infobar style, but if they don't, the background alpha
    // is generally 0. In this case, try the revealer and box as these are used for Adwaita
    // and other themes.
    if( aBgColour.Alpha() == 0 )
    {
        gtk_widget_path_append_type( path, G_TYPE_NONE );
        gtk_widget_path_iter_set_object_name( path, -1, "revealer" );
        gtk_widget_path_append_type( path, G_TYPE_NONE );
        gtk_widget_path_iter_set_object_name( path, -1, "box" );

        gtk_style_context_set_path( sc, path );
        gtk_style_context_set_state( sc, GTK_STATE_FLAG_NORMAL );

        gtk_style_context_get( sc, GTK_STATE_FLAG_NORMAL, "background-color", &rgba, NULL );
        aBgColour = wxColour( *rgba );
        gdk_rgba_free( rgba );

        gtk_style_context_get( sc, GTK_STATE_FLAG_NORMAL, "color", &rgba, NULL );
        aFgColour = wxColour( *rgba );
        gdk_rgba_free( rgba );
    }

    gtk_widget_path_free( path );
    g_object_unref( sc );

#else
    aBgColour = wxSystemSettings::GetColour( wxSYS_COLOUR_INFOBK );
    aFgColour = wxSystemSettings::GetColour( wxSYS_COLOUR_INFOTEXT );
#endif

}


#ifdef GDK_WINDOWING_WAYLAND
// Holds widgets over a canvas whose OpenGL subsurface covers everything GTK draws in the frame
// Subsurfaces stack in the order they are mapped, so this one is remapped after the canvas
class CANVAS_OVERLAY : public wxPopupWindow
{
public:
    CANVAS_OVERLAY( wxWindow* aCanvas ) :
            wxPopupWindow( aCanvas )
    {
        // wx asks for a compositor popup, and GDK maps a popup with any other hint as a subsurface
        gtk_window_set_type_hint( GTK_WINDOW( m_widget ), GDK_WINDOW_TYPE_HINT_NORMAL );

        aCanvas->Bind( wxEVT_SIZE, &CANVAS_OVERLAY::onCanvasSize, this );
        g_signal_connect( aCanvas->GetHandle(), "map", G_CALLBACK( onCanvasMap ), this );
    }

    ~CANVAS_OVERLAY() override
    {
        GetParent()->Unbind( wxEVT_SIZE, &CANVAS_OVERLAY::onCanvasSize, this );
        g_signal_handlers_disconnect_by_data( GetParent()->GetHandle(), this );
    }

    void Raise() override
    {
        // The canvas maps its surface from a queued event, so wait for that
        CallAfter( &CANVAS_OVERLAY::remap );
    }

    bool Show( bool aShow = true ) override
    {
        if( aShow )
            follow();

        return wxPopupWindow::Show( aShow );
    }

private:
    static void onCanvasMap( GtkWidget* aWidget, gpointer aOverlay )
    {
        static_cast<CANVAS_OVERLAY*>( aOverlay )->Raise();
    }

    void onCanvasSize( wxSizeEvent& aEvent )
    {
        follow();
        aEvent.Skip();
    }

    void follow()
    {
        // There is no position to follow until the frame is mapped
        if( gtk_widget_get_mapped( GetParent()->GetHandle() ) )
            Move( GetParent()->ClientToScreen( wxPoint( 0, 0 ) ) );
    }

    void remap()
    {
        if( !IsShown() )
            return;

        Hide();
        Show();
    }
};
#endif


wxWindow* KIPLATFORM::UI::CreateCanvasOverlay( wxWindow* aCanvas )
{
#ifdef GDK_WINDOWING_WAYLAND
    if( GDK_IS_WAYLAND_DISPLAY( gdk_display_get_default() ) )
        return new CANVAS_OVERLAY( aCanvas );
#endif

    return nullptr;
}


namespace
{

// Presenting a shown window can unmap it on Wayland
// GTK knows a window shown by Raise() is visible before wx does
bool presentCanUnmap( wxWindow* aTlw )
{
#ifdef GDK_WINDOWING_WAYLAND
    GtkWidget* widget = static_cast<GtkWidget*>( aTlw->GetHandle() );

    return GDK_IS_WAYLAND_DISPLAY( gdk_display_get_default() ) && widget && gtk_widget_get_visible( widget );
#else
    return false;
#endif
}


// Holds functions until a top-level window is active, runs them in order, then deletes itself
class ACTIVATION_WAITER
{
public:
    // Every module links its own copy of this file, so the one waiter hangs off the GTK widget
    static ACTIVATION_WAITER* Find( wxTopLevelWindow* aTlw )
    {
        GtkWidget* widget = static_cast<GtkWidget*>( aTlw->GetHandle() );

        if( !widget )
            return nullptr;

        return static_cast<ACTIVATION_WAITER*>( g_object_get_data( G_OBJECT( widget ), WAITER_KEY ) );
    }

    static void Add( wxTopLevelWindow* aTlw, std::function<void()> aFunction, bool aIsFocus )
    {
        ACTIVATION_WAITER* waiter = Find( aTlw );

        if( !waiter )
            waiter = new ACTIVATION_WAITER( aTlw );

        // Only the latest focus request counts, so a window that is never activated holds one
        if( aIsFocus )
            std::erase_if( waiter->m_pending, []( const PENDING& aPending ) { return aPending.isFocus; } );

        waiter->m_pending.push_back( { std::move( aFunction ), aIsFocus } );
    }

private:
    static constexpr const char* WAITER_KEY = "kicad-activation-waiter";

    struct PENDING
    {
        std::function<void()> function;
        bool                  isFocus;
    };

    explicit ACTIVATION_WAITER( wxTopLevelWindow* aTlw ) :
            m_tlw( aTlw )
    {
        // The widget owns the waiter so it is freed even if wxEVT_DESTROY never reaches it
        g_object_set_data_full( G_OBJECT( m_tlw->GetHandle() ), WAITER_KEY, this,
                                []( gpointer aWaiter )
                                {
                                    delete static_cast<ACTIVATION_WAITER*>( aWaiter );
                                } );
        m_tlw->Bind( wxEVT_ACTIVATE, &ACTIVATION_WAITER::onActivate, this );
        m_tlw->Bind( wxEVT_DESTROY, &ACTIVATION_WAITER::onDestroy, this );
    }

    void finish()
    {
        m_tlw->Unbind( wxEVT_ACTIVATE, &ACTIVATION_WAITER::onActivate, this );
        m_tlw->Unbind( wxEVT_DESTROY, &ACTIVATION_WAITER::onDestroy, this );
        g_object_steal_data( G_OBJECT( m_tlw->GetHandle() ), WAITER_KEY );
        delete this;
    }

    void onActivate( wxActivateEvent& aEvent )
    {
        aEvent.Skip();

        if( !aEvent.GetActive() || m_drainPosted )
            return;

        m_drainPosted = true;

        // Pending events die with the window
        wxTopLevelWindow* tlw = m_tlw;
        tlw->CallAfter( [tlw]() { drain( tlw ); } );
    }

    void onDestroy( wxWindowDestroyEvent& aEvent )
    {
        aEvent.Skip();

        // Children's destroy events propagate up to the top-level window
        if( aEvent.GetEventObject() == m_tlw )
            finish();
    }

    // Requests made while draining queue behind the pending ones, so they keep their order
    static void drain( wxTopLevelWindow* aTlw )
    {
        ACTIVATION_WAITER* waiter = Find( aTlw );

        if( !waiter )
            return;

        wxWeakRef<wxTopLevelWindow> tlw( aTlw );

        while( !waiter->m_pending.empty() )
        {
            if( !KIPLATFORM::UI::IsWindowActive( aTlw ) )
            {
                waiter->m_drainPosted = false;
                return;
            }

            PENDING item = std::move( waiter->m_pending.front() );
            waiter->m_pending.pop_front();
            item.function();

            // The function may have destroyed the window and this waiter with it
            if( !tlw || tlw->IsBeingDeleted() || Find( aTlw ) != waiter )
                return;
        }

        waiter->finish();
    }

    wxTopLevelWindow*   m_tlw;
    std::deque<PENDING> m_pending;
    bool                m_drainPosted = false;
};


void runWhenActive( wxWindow* aWindow, std::function<void()> aFunction, bool aIsFocus )
{
    wxTopLevelWindow* tlw = wxDynamicCast( wxGetTopLevelParent( aWindow ), wxTopLevelWindow );

    if( tlw
        && ( ACTIVATION_WAITER::Find( tlw ) || ( presentCanUnmap( tlw ) && !KIPLATFORM::UI::IsWindowActive( tlw ) ) ) )
    {
        wxWeakRef<wxWindow> target( aWindow );

        ACTIVATION_WAITER::Add( tlw,
                                [target, function = std::move( aFunction )]()
                                {
                                    if( target && !target->IsBeingDeleted() )
                                        function();
                                },
                                aIsFocus );
    }
    else
    {
        aFunction();
    }
}

} // namespace


void KIPLATFORM::UI::RunWhenActive( wxWindow* aWindow, std::function<void()> aFunction )
{
    runWhenActive( aWindow, std::move( aFunction ), false );
}


void KIPLATFORM::UI::SetFocusWhenActive( wxWindow* aWindow )
{
    runWhenActive( aWindow, [aWindow]() { aWindow->SetFocus(); }, true );
}


bool KIPLATFORM::UI::ActivateWithoutPresenting( wxWindow* aWindow )
{
    wxWindow* tlw = wxGetTopLevelParent( aWindow );

    if( !tlw || !presentCanUnmap( tlw ) )
        return false;

    // Ask even when active since a request for another window may still be pending
    // Pass the input timestamp as gtk_window_present() does so the compositor can grant it
    if( GdkWindow* gdkWindow = gtk_widget_get_window( static_cast<GtkWidget*>( tlw->GetHandle() ) ) )
        gdk_window_focus( gdkWindow, gtk_get_current_event_time() );

    return true;
}


void KIPLATFORM::UI::ForceFocus( wxWindow* aWindow )
{
    if( ActivateWithoutPresenting( aWindow ) )
    {
        SetFocusWhenActive( aWindow );
        return;
    }

    aWindow->SetFocus();

    // On GTK, SetFocus() on a dialog may not be sufficient to receive keyboard events
    // (like ESC for closing). We need to ensure the window is presented and active.
    // Find the top-level window and present it to ensure keyboard focus.
    if( wxWindow* tlw = wxGetTopLevelParent( aWindow ) )
    {
        GtkWidget* widget = static_cast<GtkWidget*>( tlw->GetHandle() );

        if( widget && GTK_IS_WINDOW( widget ) )
            gtk_window_present( GTK_WINDOW( widget ) );
    }
}


bool KIPLATFORM::UI::IsWindowActive( wxWindow* aWindow )
{
    if( !aWindow )
        return false;

    GtkWindow* window = GTK_WINDOW( aWindow->GetHandle() );

    if( window )
        return gtk_window_is_active( window );

    // We shouldn't really ever reach this point
    return false;
}


void KIPLATFORM::UI::StabilizeWindowPosition( wxWindow* aWindow )
{
    if( !aWindow )
        return;

    GtkWidget* widget = static_cast<GtkWidget*>( aWindow->GetHandle() );

    if( widget && GTK_IS_WINDOW( widget ) )
        gtk_window_set_gravity( GTK_WINDOW( widget ), GDK_GRAVITY_STATIC );
}


wxPoint KIPLATFORM::UI::GetRestorablePosition( wxWindow* aWindow )
{
    GtkWidget* widget = static_cast<GtkWidget*>( aWindow->GetHandle() );

    if( aWindow->IsShown() && widget && GTK_IS_WINDOW( widget )
        && gtk_window_get_gravity( GTK_WINDOW( widget ) ) == GDK_GRAVITY_STATIC )
    {
        if( GdkWindow* gdkWindow = gtk_widget_get_window( widget ) )
        {
            wxPoint      origin;
            GdkRectangle frame;
            gdk_window_get_origin( gdkWindow, &origin.x, &origin.y );
            gdk_window_get_frame_extents( gdkWindow, &frame );

            // Heal a position that crept up before static gravity, so the title bar comes back on screen
            int displayIdx = wxDisplay::GetFromWindow( aWindow );

            if( displayIdx != wxNOT_FOUND )
            {
                wxRect workArea = wxDisplay( (unsigned int) displayIdx ).GetClientArea();
                origin.x += std::max( 0, workArea.x - frame.x );
                origin.y += std::max( 0, workArea.y - frame.y );
            }

            return origin;
        }
    }

    return aWindow->GetPosition();
}


static const char* const WM_CLASS_DATA_KEY = "kicad-wm-class";


// Re-assert our application id on the widget's window.  Bound to "realize" and "map" because GTK
// writes WM_CLASS from the program class when it realizes the window, so ours must be applied
// afterwards to survive; the Wayland application id additionally requires a mapped surface.  The
// id is read from the widget's object data so its lifetime is not tied to the signal closures.
static void setWindowClassHint( GtkWidget* aWidget, gpointer )
{
    const char* id = static_cast<const char*>( g_object_get_data( G_OBJECT( aWidget ),
                                                                  WM_CLASS_DATA_KEY ) );

    if( !id || !*id )
        return;

    GdkWindow* window = gtk_widget_get_window( aWidget );

    if( !window )
        return;

#ifdef GDK_WINDOWING_X11
    if( GDK_IS_X11_WINDOW( window ) )
    {
        // wxGTK sets res_class from the app display name; overwrite both WM_CLASS fields with
        // the desktop id so the window manager matches us to our installed .desktop launcher.
        if( XClassHint* hints = XAllocClassHint() )
        {
            hints->res_name  = const_cast<char*>( id );
            hints->res_class = const_cast<char*>( id );

            XSetClassHint( GDK_WINDOW_XDISPLAY( window ), GDK_WINDOW_XID( window ), hints );
            XFree( hints );
        }
    }
#endif

#if defined( GDK_WINDOWING_WAYLAND ) && GTK_CHECK_VERSION( 3, 24, 22 )
    // Covers wx < 3.3.1, which never propagates the class name to the Wayland application id.
    if( GDK_IS_WAYLAND_WINDOW( window ) && gtk_check_version( 3, 24, 22 ) == nullptr )
        gdk_wayland_window_set_application_id( window, id );
#endif
}


void KIPLATFORM::UI::SetWMClass( wxWindow* aWindow, const wxString& aClass )
{
    if( !aWindow || aClass.IsEmpty() )
        return;

    GtkWidget* widget = static_cast<GtkWidget*>( aWindow->GetHandle() );

    if( !widget )
        return;

    // Own a single copy of the id on the widget; it is freed when the widget is destroyed.  The
    // signal handlers read it back from here rather than capturing it, so repeated calls stay safe.
    g_object_set_data_full( G_OBJECT( widget ), WM_CLASS_DATA_KEY, g_strdup( aClass.utf8_str() ),
                            g_free );

    // Guard against stacking duplicate handlers if this is called more than once for a widget.
    g_signal_handlers_disconnect_by_func( widget, reinterpret_cast<void*>( setWindowClassHint ),
                                          nullptr );

    g_signal_connect_after( widget, "realize", G_CALLBACK( setWindowClassHint ), nullptr );
    g_signal_connect_after( widget, "map", G_CALLBACK( setWindowClassHint ), nullptr );

    // Apply immediately for windows already realized when this is called.
    if( gtk_widget_get_realized( widget ) )
        setWindowClassHint( widget, nullptr );
}


void KIPLATFORM::UI::MakeProgressDialogModal( wxDialog* aDialog )
{
    gtk_window_set_modal( GTK_WINDOW( aDialog->GetHandle() ), TRUE );
}


void KIPLATFORM::UI::ReparentModal( wxNonOwnedWindow* aWindow )
{
    // Not needed on this platform
}


void KIPLATFORM::UI::ReparentWindow( wxNonOwnedWindow* aWindow, wxTopLevelWindow* aParent )
{
    // Not needed on this platform (only relevant for macOS child window ordering)
}


void KIPLATFORM::UI::FixupCancelButtonCmdKeyCollision( wxWindow *aWindow )
{
    // Not needed on this platform
}


bool KIPLATFORM::UI::IsStockCursorOk( wxStockCursor aCursor )
{
    switch( aCursor )
    {
    case wxCURSOR_BULLSEYE:
    case wxCURSOR_HAND:
    case wxCURSOR_ARROW:
    case wxCURSOR_BLANK:
        return true;
    default:
        return false;
    }
}


/**
 * The following two functions are based on the "hack" contained in the attached patch at
 * https://gitlab.gnome.org/GNOME/gtk/-/issues/1910 which is supposed to speed up creation of
 * GTK choice boxes.
 *
 * The basic idea is to disable some of the event handlers on the menus for the choice box to
 * prevent them from running, which will speed up the creation of the choice box and its popup menu.
 */
static void disable_area_apply_attributes_cb( GtkWidget* pItem, gpointer userdata )
{
    // GTK needs this enormous chain to get the actual type of item that we want
    GtkMenuItem*   pMenuItem   = GTK_MENU_ITEM( pItem );
    GtkWidget*     child       = gtk_bin_get_child( GTK_BIN( pMenuItem ) );
    GtkCellView*   pCellView   = GTK_CELL_VIEW( child );
    GtkCellLayout* pCellLayout = GTK_CELL_LAYOUT( pCellView );
    GtkCellArea*   pCellArea   = gtk_cell_layout_get_area( pCellLayout );

    g_signal_handlers_block_matched( pCellArea, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, userdata );
}


void KIPLATFORM::UI::LargeChoiceBoxHack( wxChoice* aChoice )
{
    AtkObject* atkObj = gtk_combo_box_get_popup_accessible( GTK_COMBO_BOX( aChoice->m_widget ) );

    if( !atkObj || !GTK_IS_ACCESSIBLE( atkObj ) )
        return;

    GtkWidget* widget = gtk_accessible_get_widget( GTK_ACCESSIBLE( atkObj ) );

    if( !widget || !GTK_IS_MENU( widget ) )
        return;

    GtkMenu* menu = GTK_MENU( widget );

    gtk_container_foreach( GTK_CONTAINER( menu ), disable_area_apply_attributes_cb, menu );
}


void KIPLATFORM::UI::EllipsizeChoiceBox( wxChoice* aChoice )
{
    // This function is based on the code inside the function post_process_ui in
    // gtkfilechooserwidget.c
    GList* cells = gtk_cell_layout_get_cells( GTK_CELL_LAYOUT( aChoice->m_widget ) );

    if( !cells )
        return;

    GtkCellRenderer* cell = (GtkCellRenderer*) cells->data;

    if( !cell )
        return;

    g_object_set( G_OBJECT( cell ), "ellipsize", PANGO_ELLIPSIZE_END, nullptr );

    // Only the list of cells must be freed, the renderer isn't ours to free
    g_list_free( cells );
}


double KIPLATFORM::UI::GetPixelScaleFactor( const wxWindow* aWindow )
{
    double val = 1.0;

    GtkWidget* widget = static_cast<GtkWidget*>( aWindow->GetHandle() );

    if( widget && gtk_check_version( 3, 10, 0 ) == nullptr )
        val = gtk_widget_get_scale_factor( widget );

    return val;
}


double KIPLATFORM::UI::GetContentScaleFactor( const wxWindow* aWindow )
{
    // TODO: Do we need something different here?
    return GetPixelScaleFactor( aWindow );
}


double KIPLATFORM::UI::GetDisplayRefreshRate( const wxWindow* aWindow )
{
#if GTK_CHECK_VERSION( 3, 22, 0 )
    GtkWidget* widget = static_cast<GtkWidget*>( aWindow->GetHandle() );
    GdkWindow* window = widget ? gtk_widget_get_window( widget ) : nullptr;

    if( !window )
        return 0.0;

    GdkMonitor* monitor = gdk_display_get_monitor_at_window( gdk_window_get_display( window ), window );

    // GDK reports millihertz, and 0 when it does not know
    return monitor ? gdk_monitor_get_refresh_rate( monitor ) / 1000.0 : 0.0;
#else
    return 0.0;
#endif
}


wxSize KIPLATFORM::UI::GetUnobscuredSize( const wxWindow* aWindow )
{
    return wxSize( aWindow->GetSize().GetX() - wxSystemSettings::GetMetric( wxSYS_VSCROLL_X ),
                   aWindow->GetSize().GetY() - wxSystemSettings::GetMetric( wxSYS_HSCROLL_Y ) );
}


void KIPLATFORM::UI::SetOverlayScrolling( const wxWindow* aWindow, bool overlay )
{
    gtk_scrolled_window_set_overlay_scrolling( GTK_SCROLLED_WINDOW( aWindow->GetHandle() ),
                                               overlay );
}


bool KIPLATFORM::UI::AllowIconsInMenus()
{
    gboolean allowed = 1;

    g_object_get( gtk_settings_get_default(), "gtk-menu-images", &allowed, NULL );

    return !!allowed;
}


bool KIPLATFORM::UI::SupportsKeyState()
{
#ifdef GDK_WINDOWING_X11
    GdkDisplay* display = gdk_display_get_default();

    return display && GDK_IS_X11_DISPLAY( display );
#else
    return false;
#endif
}


static gboolean onChoicePopupEvent( GtkWidget* aPopup, GdkEvent* aEvent, gpointer )
{
    if( aEvent->type == GDK_KEY_PRESS
        && ( aEvent->key.keyval == GDK_KEY_Return || aEvent->key.keyval == GDK_KEY_KP_Enter )
        && ( aEvent->key.state & GDK_SHIFT_MASK ) )
    {
        GtkWidget* selected = gtk_menu_shell_get_selected_item( GTK_MENU_SHELL( aPopup ) );

        if( selected )
        {
            gtk_menu_shell_activate_item( GTK_MENU_SHELL( aPopup ), selected, TRUE );
            return TRUE;
        }
    }

    return FALSE;
}


static void onChoicePopupHidden( GtkWidget* aPopup, gpointer )
{
    g_signal_handlers_disconnect_by_func( aPopup, reinterpret_cast<gpointer>( onChoicePopupEvent ), nullptr );
    g_signal_handlers_disconnect_by_func( aPopup, reinterpret_cast<gpointer>( onChoicePopupHidden ), nullptr );
}


bool KIPLATFORM::UI::PrepareChoicePopup( wxWindow* aControl )
{
    GtkWidget* popup = gtk_grab_get_current();

    if( !GTK_IS_MENU( popup ) || gtk_menu_get_attach_widget( GTK_MENU( popup ) ) != aControl->GetHandle() )
        return false;

    g_signal_handlers_disconnect_by_func( popup, reinterpret_cast<gpointer>( onChoicePopupEvent ), nullptr );
    g_signal_handlers_disconnect_by_func( popup, reinterpret_cast<gpointer>( onChoicePopupHidden ), nullptr );
    g_signal_connect( popup, "event", G_CALLBACK( onChoicePopupEvent ), nullptr );
    g_signal_connect( popup, "hide", G_CALLBACK( onChoicePopupHidden ), nullptr );
    return true;
}


wxKeyEvent KIPLATFORM::UI::GetNativePopupDismissalEvent()
{
    wxKeyEvent key;
    GdkEvent*  event = gtk_get_current_event();

    if( event )
    {
        guint keyval = 0;

        if( gdk_event_get_keyval( event, &keyval ) )
        {
            switch( keyval )
            {
            case GDK_KEY_Return: key.m_keyCode = WXK_RETURN; break;
            case GDK_KEY_KP_Enter: key.m_keyCode = WXK_NUMPAD_ENTER; break;
            case GDK_KEY_Escape: key.m_keyCode = WXK_ESCAPE; break;
            }

            key.SetShiftDown( event->key.state & GDK_SHIFT_MASK );
            key.SetControlDown( event->key.state & GDK_CONTROL_MASK );
            key.SetAltDown( event->key.state & GDK_MOD1_MASK );
            key.SetMetaDown( event->key.state & GDK_META_MASK );
        }

        gdk_event_free( event );
    }

    return key;
}


#if defined( GDK_WINDOWING_WAYLAND ) && defined( KICAD_WAYLAND )

static bool wayland_warp_pointer( GtkWidget* aWidget, GdkDisplay* aDisplay, GdkWindow* aWindow,
                                  GdkDevice* aPtrDev, int aX, int aY );

// GDK doesn't know if we've moved the cursor using Wayland pointer constraints.
// So emulate the actual position here
static wxPoint s_warped_from;
static wxPoint s_warped_to;

wxPoint KIPLATFORM::UI::GetMousePosition()
{
    wxPoint wx_pos = wxGetMousePosition();

    if( wx_pos == s_warped_from )
    {
        wxLogTrace( traceWayland, wxS( "Faked mouse pos %d %d -> %d %d" ), wx_pos.x, wx_pos.y,
                    s_warped_to.x, s_warped_to.y );

        return s_warped_to;
    }
    else
    {
        // Mouse has moved
        s_warped_from = wxPoint();
        s_warped_to = wxPoint();
    }

    return wx_pos;
}

#endif


bool KIPLATFORM::UI::WarpPointer( wxWindow* aWindow, int aX, int aY )
{
    if( !wxGetEnv( wxT( "WAYLAND_DISPLAY" ), nullptr ) )
    {
        aWindow->WarpPointer( aX, aY );
        return true;
    }
    else
    {
        GtkWidget* widget = static_cast<GtkWidget*>( aWindow->GetHandle() );

        GdkDisplay* disp = gtk_widget_get_display( widget );
        GdkSeat*    seat = gdk_display_get_default_seat( disp );
        GdkDevice*  ptrdev = seat ? gdk_seat_get_pointer( seat ) : nullptr;

        if( !ptrdev )
            return false;

#if defined( GDK_WINDOWING_WAYLAND ) && defined( KICAD_WAYLAND )
        if( GDK_IS_WAYLAND_DISPLAY( disp ) )
        {
            wxPoint    initialPos = wxGetMousePosition();
            GdkWindow* win = aWindow->GTKGetDrawingWindow();

            if( wayland_warp_pointer( widget, disp, win, ptrdev, aX, aY ) )
            {
                s_warped_from = initialPos;
                s_warped_to = aWindow->ClientToScreen( wxPoint( aX, aY ) );

                wxLogTrace( traceWayland, wxS( "Set warped from %d %d to %d %d" ), s_warped_from.x,
                            s_warped_from.y, s_warped_to.x, s_warped_to.y );

                return true;
            }

            wxLogTrace( traceWayland, wxS( "*** Warp to %d %d failed ***" ), aX, aY );

            return false;
        }
#endif
#ifdef GDK_WINDOWING_X11
        if( GDK_IS_X11_DISPLAY( disp ) )
        {
            GdkWindow* win = gdk_device_get_window_at_position( ptrdev, nullptr, nullptr );

            if( !win )
            {
                aWindow->WarpPointer( aX, aY );
                return true;
            }

            GdkCursor* blank_cursor = gdk_cursor_new_for_display( disp, GDK_BLANK_CURSOR );
            GdkCursor* cur_cursor = gdk_window_get_cursor( win );

            if( cur_cursor )
                g_object_ref( cur_cursor );

            gdk_window_set_cursor( win, blank_cursor );
            aWindow->WarpPointer( aX, aY );
            gdk_window_set_cursor( win, cur_cursor );

            if( cur_cursor )
                g_object_unref( cur_cursor );

            if( blank_cursor )
                g_object_unref( blank_cursor );

            return true;
        }
#endif
    }

    return false;
}


void KIPLATFORM::UI::ImmControl( wxWindow* aWindow, bool aEnable )
{
}


void KIPLATFORM::UI::ImeNotifyCancelComposition( wxWindow* aWindow )
{
    wxWindowGTK* win = static_cast<wxWindowGTK*>( aWindow );
    if( win )
    {
        GtkIMContext* imContext = win->m_imContext;
        if( imContext )
        {
            gtk_im_context_focus_out( imContext );
        }
    }
}


void KIPLATFORM::UI::SetFloatLevel( wxWindow* aWindow )
{
}


void KIPLATFORM::UI::ReleaseChildWindow( wxNonOwnedWindow* aWindow )
{
    // Not needed on this platform
}


void KIPLATFORM::UI::AllowNetworkFileSystems( wxDialog* aDialog )
{
    GtkWidget* widget = static_cast<GtkWidget*>( aDialog->GetHandle() );

    if( widget && GTK_IS_FILE_CHOOSER( widget ) )
        gtk_file_chooser_set_local_only( GTK_FILE_CHOOSER( widget ), FALSE );
}


int KIPLATFORM::UI::GetColumnWidth( const wxDataViewColumn* aColumn )
{
    int requested = gtk_tree_view_column_get_fixed_width( GTK_TREE_VIEW_COLUMN( aColumn->GetGtkHandle() ) );

    // A column never given a width has no request to report
    return requested > 0 ? requested : aColumn->GetWidth();
}


void KIPLATFORM::UI::CancelPendingScroll( wxDataViewCtrl* aCtrl )
{
    if( !aCtrl )
        return;

    GtkWidget* widget = aCtrl->GtkGetTreeView();

    if( !widget || !GTK_IS_TREE_VIEW( widget ) )
        return;

    GtkTreeView* view = GTK_TREE_VIEW( widget );

    // Need a live model and rbtree for the assertions in scroll_to_cell.
    if( !gtk_tree_view_get_model( view ) )
        return;

    GtkTreeViewColumn* column = gtk_tree_view_get_column( view, 0 );

    if( !column )
        return;

    // A column-only scroll_to_cell enters GTK's deferred-scroll path, which frees
    // priv->scroll_to_path and only installs scroll_to_column.  That breaks the race
    // where validate_visible_area dereferences a stale row reference after a model
    // reset.  The deferred branch is taken when the widget is not yet allocated, when
    // alloc is pending, or when rows are invalid -- queue_resize forces the latter so
    // a steady-state widget also takes that branch and actually clears the reference.
    gtk_widget_queue_resize( widget );
    gtk_tree_view_scroll_to_cell( view, nullptr, column, FALSE, 0.0, 0.0 );
}

//
// **** Wayland hacks ahead ****
//

#if defined( GDK_WINDOWING_WAYLAND ) && defined( KICAD_WAYLAND )

static bool                               s_wl_initialized = false;
static struct wl_compositor*              s_wl_compositor = NULL;
static struct wl_subcompositor*           s_wl_subcompositor = NULL;
static struct zwp_pointer_constraints_v1* s_wl_pointer_constraints = NULL;
static struct zwp_confined_pointer_v1*    s_wl_confined_pointer = NULL;
static struct wl_region*                  s_wl_confinement_region = NULL;
static GtkWidget*                         s_wl_confined_widget = NULL;
static gulong                             s_wl_confined_unmap_id = 0;
static bool                               s_wl_locked_flag = false;

static void handle_global( void* data, struct wl_registry* registry, uint32_t name,
                           const char* interface, uint32_t version )
{
    wxLogTrace( traceWayland, "handle_global received %s name %u version %u", interface,
                (unsigned int) name, (unsigned int) version );

    if( strcmp( interface, wl_compositor_interface.name ) == 0 )
    {
        // An event newer than the client library ends the connection
        s_wl_compositor = static_cast<wl_compositor*>(
                wl_registry_bind( registry, name, &wl_compositor_interface,
                                  std::min<uint32_t>( version, wl_compositor_interface.version ) ) );
    }
    else if( strcmp( interface, wl_subcompositor_interface.name ) == 0 )
    {
        s_wl_subcompositor = static_cast<wl_subcompositor*>(
                wl_registry_bind( registry, name, &wl_subcompositor_interface, 1 ) );
    }
    else if( strcmp( interface, zwp_pointer_constraints_v1_interface.name ) == 0 )
    {
        s_wl_pointer_constraints = static_cast<zwp_pointer_constraints_v1*>( wl_registry_bind(
                registry, name, &zwp_pointer_constraints_v1_interface, version ) );
    }
}

static void handle_global_remove( void*, struct wl_registry*, uint32_t name )
{
    wxLogTrace( traceWayland, "handle_global_remove name %u", (unsigned int) name );
}

static const struct wl_registry_listener registry_listener = {
    .global = handle_global,
    .global_remove = handle_global_remove,
};

static void confined_handler( void* data, struct zwp_confined_pointer_v1* zwp_confined_pointer_v1 )
{
    wxLogTrace( traceWayland, wxS( "Pointer confined" ) );
}

static void unconfined_handler( void*                           data,
                                struct zwp_confined_pointer_v1* zwp_confined_pointer_v1 )
{
    wxLogTrace( traceWayland, wxS( "Pointer unconfined" ) );
}

static const struct zwp_confined_pointer_v1_listener confined_pointer_listener = {
    .confined = confined_handler,
    .unconfined = unconfined_handler
};

static void locked_handler( void* data, struct zwp_locked_pointer_v1* zwp_locked_pointer_v1 )
{
    s_wl_locked_flag = true;
    wxLogTrace( traceWayland, wxS( "Pointer locked" ) );
}

static void unlocked_handler( void* data, struct zwp_locked_pointer_v1* zwp_locked_pointer_v1 )
{
    wxLogTrace( traceWayland, wxS( "Pointer unlocked" ) );
}

static const struct zwp_locked_pointer_v1_listener locked_pointer_listener = {
    .locked = locked_handler,
    .unlocked = unlocked_handler
};


/**
 * Initializes `compositor`, `subcompositor` and `pointer_constraints` global variables.
 */
static void initialize_wayland( wl_display* wldisp )
{
    if( s_wl_initialized )
    {
        return;
    }

    struct wl_registry* registry = wl_display_get_registry( wldisp );
    wl_registry_add_listener( registry, &registry_listener, NULL );
    wl_display_roundtrip( wldisp );
    s_wl_initialized = true;
}


// The surface the GPU presents to, kept over its widget as a subsurface of the frame
// GDK has no native child windows on Wayland and would make one a separate toplevel window
class GPU_SUBSURFACE
{
public:
    static GPU_SUBSURFACE* Ensure( GtkWidget* aWidget )
    {
        auto* self = static_cast<GPU_SUBSURFACE*>( g_object_get_data( G_OBJECT( aWidget ), DATA_KEY ) );

        if( !self )
        {
            self = new GPU_SUBSURFACE( aWidget );
            g_object_set_data_full( G_OBJECT( aWidget ), DATA_KEY, self,
                                    []( gpointer aSelf )
                                    {
                                        delete static_cast<GPU_SUBSURFACE*>( aSelf );
                                    } );
        }

        return self;
    }

    static void Release( GtkWidget* aWidget ) { g_object_set_data( G_OBJECT( aWidget ), DATA_KEY, nullptr ); }

    // Null until the frame has a surface to attach to
    wl_surface* GetSurface()
    {
        if( !m_subsurface )
        {
            place();

            // The frame has to commit before the compositor applies the new position
            gtk_widget_queue_draw( m_widget );
        }

        return m_subsurface ? m_surface : nullptr;
    }

private:
    static constexpr char DATA_KEY[] = "kicad-gpu-subsurface";

    GPU_SUBSURFACE( GtkWidget* aWidget ) :
            m_widget( aWidget )
    {
        initialize_wayland( gdk_wayland_display_get_wl_display( gtk_widget_get_display( aWidget ) ) );

        if( !s_wl_compositor || !s_wl_subcompositor )
            return;

        m_surface = wl_compositor_create_surface( s_wl_compositor );

        // Input stays with the widget underneath
        wl_region* noInput = wl_compositor_create_region( s_wl_compositor );
        wl_surface_set_input_region( m_surface, noInput );
        wl_region_destroy( noInput );

        // GTK draws a widget whenever it moves, and commits the frame right after
        g_signal_connect( aWidget, "draw", G_CALLBACK( onDraw ), this );
        g_signal_connect( aWidget, "unmap", G_CALLBACK( onUnmap ), this );
    }

    ~GPU_SUBSURFACE()
    {
        g_signal_handlers_disconnect_by_data( m_widget, this );
        detach();

        if( m_surface )
            wl_surface_destroy( m_surface );
    }

    static gboolean onDraw( GtkWidget*, cairo_t*, gpointer aSelf )
    {
        static_cast<GPU_SUBSURFACE*>( aSelf )->place();
        return FALSE;
    }

    // GDK destroys the surface of a frame it hides
    static void onUnmap( GtkWidget*, gpointer aSelf ) { static_cast<GPU_SUBSURFACE*>( aSelf )->detach(); }

    void place()
    {
        if( !m_surface || !gtk_widget_get_mapped( m_widget ) )
            return;

        GtkWidget* toplevel = gtk_widget_get_toplevel( m_widget );

        if( !m_subsurface )
        {
            wl_surface* parent = gdk_wayland_window_get_wl_surface( gtk_widget_get_window( toplevel ) );

            if( !parent )
                return;

            m_subsurface = wl_subcompositor_get_subsurface( s_wl_subcompositor, m_surface, parent );
            wl_subsurface_set_desync( m_subsurface );

            // Below the other subsurfaces, such as the infobar overlay
            wl_subsurface_place_above( m_subsurface, parent );
        }

        int x = 0;
        int y = 0;
        gtk_widget_translate_coordinates( m_widget, toplevel, 0, 0, &x, &y );
        wl_subsurface_set_position( m_subsurface, x, y );
    }

    void detach()
    {
        if( m_subsurface )
            wl_subsurface_destroy( m_subsurface );

        m_subsurface = nullptr;
    }

    GtkWidget*     m_widget;
    wl_surface*    m_surface = nullptr;
    wl_subsurface* m_subsurface = nullptr;
};


// The protocol is optional, and a hidden window has no surface nor a touch-only seat a pointer
static bool can_constrain_pointer( wl_surface* aSurface, wl_pointer* aPointer )
{
    return s_wl_pointer_constraints && aSurface && aPointer;
}


struct zwp_locked_pointer_v1* s_wl_locked_pointer = NULL;

// Set for as long as s_wl_locked_pointer is held
static GtkWidget*     s_warp_widget = NULL;
static GdkFrameClock* s_warp_clock = NULL;
static gulong         s_after_paint_handler_id = 0;
static gulong         s_unmap_handler_id = 0;

static void end_warp_lock()
{
    zwp_locked_pointer_v1_destroy( s_wl_locked_pointer );
    s_wl_locked_pointer = NULL;

    g_signal_handler_disconnect( s_warp_clock, s_after_paint_handler_id );
    g_signal_handler_disconnect( s_warp_widget, s_unmap_handler_id );
    s_warp_widget = NULL;
    s_warp_clock = NULL;
    s_after_paint_handler_id = 0;
    s_unmap_handler_id = 0;
}


// Put the drag confinement back once the warp lock no longer holds the surface
static void restore_confinement()
{
    if( !s_wl_confinement_region || s_wl_confined_pointer || !gtk_widget_get_mapped( s_wl_confined_widget ) )
        return;

    GdkDisplay* disp = gtk_widget_get_display( s_wl_confined_widget );
    GdkSeat*    seat = gdk_display_get_default_seat( disp );
    GdkDevice*  ptrdev = seat ? gdk_seat_get_pointer( seat ) : nullptr;
    GdkWindow*  window = gtk_widget_get_window( s_wl_confined_widget );

    if( !ptrdev )
        return;

    wl_display* wldisp = gdk_wayland_display_get_wl_display( disp );
    wl_surface* wlsurf = gdk_wayland_window_get_wl_surface( window );
    wl_pointer* wlptr = gdk_wayland_device_get_wl_pointer( ptrdev );

    if( !can_constrain_pointer( wlsurf, wlptr ) )
        return;

    wxLogTrace( traceWayland, wxS( "Restoring confinement" ) );

    s_wl_confined_pointer = zwp_pointer_constraints_v1_confine_pointer(
            s_wl_pointer_constraints, wlsurf, wlptr, s_wl_confinement_region,
            ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT );

    zwp_confined_pointer_v1_add_listener( s_wl_confined_pointer, &confined_pointer_listener, NULL );

    wl_display_roundtrip( wldisp );
}


// A window hidden or destroyed before its next paint would otherwise hold the lock forever
static void on_warped_widget_unmap( GtkWidget*, gpointer )
{
    wxLogTrace( traceWayland, wxS( "unmap: dropping pending warp" ) );
    end_warp_lock();

    // The pointer never moved, so don't report the warp target as its position
    s_warped_from = wxPoint();
    s_warped_to = wxPoint();

    restore_confinement();
}


static void on_frame_clock_after_paint( GdkFrameClock*, gpointer )
{
    end_warp_lock();

    wxLogTrace( traceWayland, wxS( "after-paint: locked_pointer destroyed" ) );

    restore_confinement();
}


static bool wayland_warp_pointer( GtkWidget* aWidget, GdkDisplay* aDisplay, GdkWindow* aWindow,
                                  GdkDevice* aPtrDev, int aX, int aY )
{
    wl_display* wldisp = gdk_wayland_display_get_wl_display( aDisplay );

    initialize_wayland( wldisp );

    // Fetch after the roundtrip, which can dispatch the removal of the pointer
    wl_surface* wlsurf = gdk_wayland_window_get_wl_surface( aWindow );
    wl_pointer* wlptr = gdk_wayland_device_get_wl_pointer( aPtrDev );

    // An unmapped widget gets no further unmap to end the lock
    if( !can_constrain_pointer( wlsurf, wlptr ) || !gtk_widget_get_mapped( aWidget ) )
    {
        wxLogTrace( traceWayland, wxS( "Not warping: pointer cannot be locked" ) );
        return false;
    }

    if( s_wl_locked_pointer )
    {
        // Previous paint not done yet
        if( aWidget == s_warp_widget )
        {
            wxLogTrace( traceWayland, wxS( "Not warping: after-paint pending" ) );
            return false;
        }

        // A covered window gets no frames, so its warp must not block another window's
        end_warp_lock();
    }

    // wl_surface_commit causes an assert on GNOME, but has to be called on KDE
    // before destroying the locked pointer, so wait until GDK commits the surface.
    s_warp_widget = aWidget;
    s_warp_clock = gdk_window_get_frame_clock( aWindow );
    s_after_paint_handler_id = g_signal_connect_after(
            s_warp_clock, "after-paint", G_CALLBACK( on_frame_clock_after_paint ), NULL );
    s_unmap_handler_id = g_signal_connect( aWidget, "unmap", G_CALLBACK( on_warped_widget_unmap ), NULL );

    // temporary disable confinement to allow pointer warping
    if( s_wl_confinement_region && s_wl_confined_pointer )
    {
        zwp_confined_pointer_v1_destroy( s_wl_confined_pointer );
        s_wl_confined_pointer = NULL;
    }

    s_wl_locked_flag = false;

    s_wl_locked_pointer =
            zwp_pointer_constraints_v1_lock_pointer( s_wl_pointer_constraints, wlsurf, wlptr, NULL,
                                                     ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT );

    zwp_locked_pointer_v1_add_listener(s_wl_locked_pointer, &locked_pointer_listener, NULL);

    gint wx, wy;
    gtk_widget_translate_coordinates( aWidget, gtk_widget_get_toplevel( aWidget ), 0, 0, &wx, &wy );

    zwp_locked_pointer_v1_set_cursor_position_hint( s_wl_locked_pointer, wl_fixed_from_int( aX + wx ),
                                                    wl_fixed_from_int( aY + wy ) );

    // Don't call wl_surface_commit, wait for GDK because of an assert on GNOME.
    wl_display_roundtrip( wldisp ); // To receive "locked" event.
    gtk_widget_queue_draw( aWidget ); // Needed on some GNOME environment to trigger
                                      // the "after-paint" event handler.

    return s_wl_locked_flag;
}


// A window closed during a drag never sees the button release that ends the confinement
static void on_confined_widget_unmap( GtkWidget*, gpointer )
{
    KIPLATFORM::UI::InfiniteDragReleaseWindow();
}


bool KIPLATFORM::UI::InfiniteDragPrepareWindow( wxWindow* aWindow )
{
    wxLogTrace( traceWayland, wxS( "InfiniteDragPrepareWindow" ) );

    GtkWidget*  widget = static_cast<GtkWidget*>( aWindow->GetHandle() );
    GdkDisplay* disp = gtk_widget_get_display( widget );

    if( GDK_IS_WAYLAND_DISPLAY( disp ) )
    {
        KIPLATFORM::UI::InfiniteDragReleaseWindow();

        GdkSeat*   seat = gdk_display_get_default_seat( disp );
        GdkDevice* ptrdev = seat ? gdk_seat_get_pointer( seat ) : nullptr;
        GdkWindow* win = aWindow->GTKGetDrawingWindow();

        if( !ptrdev )
            return false;

        wl_display* wldisp = gdk_wayland_display_get_wl_display( disp );

        initialize_wayland( wldisp );

        wl_surface* wlsurf = gdk_wayland_window_get_wl_surface( win );
        wl_pointer* wlptr = gdk_wayland_device_get_wl_pointer( ptrdev );

        if( !can_constrain_pointer( wlsurf, wlptr ) || !gtk_widget_get_mapped( widget ) )
        {
            wxLogTrace( traceWayland, wxS( "Not confining: pointer cannot be constrained" ) );
            return false;
        }

        gint x, y, width, height;
        gdk_window_get_geometry( gdk_window_get_toplevel( win ), &x, &y, &width, &height );

        wxLogTrace( traceWayland, wxS( "Confine region: %d %d %d %d" ), x, y, width, height );

        s_wl_confinement_region = wl_compositor_create_region( s_wl_compositor );
        wl_region_add( s_wl_confinement_region, x, y, width, height );

        s_wl_confined_widget = widget;
        s_wl_confined_unmap_id =
                g_signal_connect( widget, "unmap", G_CALLBACK( on_confined_widget_unmap ), NULL );

        // One constraint per surface, so after-paint confines once the lock is gone
        if( s_wl_locked_pointer )
        {
            wxLogTrace( traceWayland, wxS( "Deferring confinement: warp lock pending" ) );
            return true;
        }

        s_wl_confined_pointer = zwp_pointer_constraints_v1_confine_pointer(
                s_wl_pointer_constraints, wlsurf, wlptr, s_wl_confinement_region,
                ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT );

        zwp_confined_pointer_v1_add_listener( s_wl_confined_pointer, &confined_pointer_listener,
                                              NULL );

        wl_display_roundtrip( wldisp );
    }
    else if( wxGetEnv( wxT( "WAYLAND_DISPLAY" ), nullptr ) )
    {
        // Not working under XWayland
        return false;
    }

    return true;
};


void KIPLATFORM::UI::InfiniteDragReleaseWindow()
{
    wxLogTrace( traceWayland, wxS( "InfiniteDragReleaseWindow" ) );

    if( s_wl_confined_widget )
    {
        g_signal_handler_disconnect( s_wl_confined_widget, s_wl_confined_unmap_id );
        s_wl_confined_widget = NULL;
        s_wl_confined_unmap_id = 0;
    }

    if( s_wl_confined_pointer )
    {
        zwp_confined_pointer_v1_destroy( s_wl_confined_pointer );
        s_wl_confined_pointer = NULL;
    }

    if( s_wl_confinement_region )
    {
        wl_region_destroy( s_wl_confinement_region );
        s_wl_confinement_region = NULL;
    }
};


#else // No Wayland support


bool KIPLATFORM::UI::InfiniteDragPrepareWindow( wxWindow* aWindow )
{
    // Not working under XWayland
    return !wxGetEnv( wxT( "WAYLAND_DISPLAY" ), nullptr );
};


void KIPLATFORM::UI::InfiniteDragReleaseWindow()
{
    // Not needed on X11
};


wxPoint KIPLATFORM::UI::GetMousePosition()
{
    return wxGetMousePosition();
}


#endif


void KIPLATFORM::UI::GetNativeWindowHandles( wxWindow* aWindow, void** aHandle, void** aDisplay,
                                              int* aDisplayType )
{
    *aHandle = nullptr;
    *aDisplay = nullptr;

    if( aDisplayType )
        *aDisplayType = NATIVE_DISPLAY_TYPE::DISPLAY_UNKNOWN;

    if( !aWindow )
        return;

    GtkWidget* gtkWidget = static_cast<GtkWidget*>( aWindow->GetHandle() );

    if( !gtkWidget )
        return;

    gtk_widget_realize( gtkWidget );
    GdkWindow* gdkWindow = gtk_widget_get_window( gtkWidget );

    if( !gdkWindow )
        return;

#ifdef GDK_WINDOWING_WAYLAND
    if( GDK_IS_WAYLAND_WINDOW( gdkWindow ) )
    {
#ifdef KICAD_WAYLAND
        *aHandle = GPU_SUBSURFACE::Ensure( gtkWidget )->GetSurface();
#else
        *aHandle = gdk_wayland_window_get_wl_surface( gdkWindow );
#endif
        *aDisplay = gdk_wayland_display_get_wl_display( gtk_widget_get_display( gtkWidget ) );

        if( aDisplayType )
            *aDisplayType = NATIVE_DISPLAY_TYPE::DISPLAY_WAYLAND;

        wxLogTrace( traceRhi, wxS( "GetNativeWindowHandles: Wayland widget=%p window=%p "
                                    "surface=%p display=%p" ),
                    static_cast<void*>( gtkWidget ),
                    static_cast<void*>( gdkWindow ),
                    *aHandle,
                    *aDisplay );
        return;
    }
#endif

    if( !gdk_window_ensure_native( gdkWindow ) )
    {
        wxLogTrace( traceRhi, wxS( "GetNativeWindowHandles: gdk_window_ensure_native failed "
                                    "widget=%p window=%p" ),
                    static_cast<void*>( gtkWidget ),
                    static_cast<void*>( gdkWindow ) );
        return;
    }

    if( !gdk_window_is_viewable( gdkWindow ) )
    {
        // Hide() unmaps the GDK window, and mapping it anyway would put a hidden preview canvas back
        // on screen over its replacement.
        if( !gtk_widget_get_visible( gtkWidget ) )
        {
            wxLogTrace( traceRhi, wxS( "GetNativeWindowHandles: widget hidden, skipping "
                                        "native window map widget=%p window=%p" ),
                        static_cast<void*>( gtkWidget ),
                        static_cast<void*>( gdkWindow ) );
            return;
        }

        wxLogTrace( traceRhi, wxS( "GetNativeWindowHandles: mapping native window "
                                    "widget=%p window=%p mapped=%s viewable=%s" ),
                    static_cast<void*>( gtkWidget ),
                    static_cast<void*>( gdkWindow ),
                    gtk_widget_get_mapped( gtkWidget ) ? "yes" : "no",
                    gdk_window_is_viewable( gdkWindow ) ? "yes" : "no" );

        gdk_window_show_unraised( gdkWindow );

        wxLogTrace( traceRhi, wxS( "GetNativeWindowHandles: native window map result "
                                    "window=%p viewable=%s" ),
                    static_cast<void*>( gdkWindow ),
                    gdk_window_is_viewable( gdkWindow ) ? "yes" : "no" );
    }

    GdkDisplay* gdkDisplay = gtk_widget_get_display( gtkWidget );

    // The render thread uses its own display connection and must see the window before creating a surface
    gdk_display_flush( gdkDisplay );

#ifdef GDK_WINDOWING_X11
    if( GDK_IS_X11_DISPLAY( gdkDisplay ) )
    {
        *aHandle = reinterpret_cast<void*>( GDK_WINDOW_XID( gdkWindow ) );
        *aDisplay = gdk_x11_display_get_xdisplay( gdkDisplay );

        if( aDisplayType )
            *aDisplayType = NATIVE_DISPLAY_TYPE::DISPLAY_X11;

        wxLogTrace( traceRhi, wxS( "GetNativeWindowHandles: X11 widget=%p window=%p xid=0x%lx "
                                    "display=%p" ),
                    static_cast<void*>( gtkWidget ),
                    static_cast<void*>( gdkWindow ),
                    static_cast<unsigned long>( GDK_WINDOW_XID( gdkWindow ) ),
                    *aDisplay );
        return;
    }
#endif
}


void KIPLATFORM::UI::ReleaseNativeWindowHandles( wxWindow* aWindow )
{
#if defined( GDK_WINDOWING_WAYLAND ) && defined( KICAD_WAYLAND )
    if( GtkWidget* widget = static_cast<GtkWidget*>( aWindow->GetHandle() ) )
        GPU_SUBSURFACE::Release( widget );
#endif
}


void KIPLATFORM::UI::PrepareForExternalRendering( wxWindow* aWindow )
{
    if( !aWindow )
        return;

    GtkWidget* gtkWidget = static_cast<GtkWidget*>( aWindow->GetHandle() );

    if( !gtkWidget )
    {
        wxLogTrace( traceRhi, wxS( "PrepareForExternalRendering: no GtkWidget handle" ) );
        return;
    }

    bool realized = gtk_widget_get_realized( gtkWidget );

    wxLogTrace( traceRhi, wxS( "PrepareForExternalRendering: widget=%p realized=%s" ),
                static_cast<void*>( gtkWidget ), realized ? "yes" : "no" );

    // Do not realize here. Before layout that creates a 1x1 X11 window and poisons Vulkan's surface
    // capabilities, so GetNativeWindowHandles() realizes it on the first paint instead.

    // GTK3's cairo backing surface would otherwise blit over the GPU output after every draw
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    gtk_widget_set_double_buffered( gtkWidget, FALSE );
    G_GNUC_END_IGNORE_DEPRECATIONS

    // Otherwise GTK clears to the GDK background before every draw and flashes black between presents
    gtk_widget_set_app_paintable( gtkWidget, TRUE );

    wxLogTrace( traceRhi, wxS( "PrepareForExternalRendering: double-buffering disabled, "
                                "app-paintable enabled" ) );

    // Keep areas not yet presented from showing the GTK theme. This needs a realized widget.
    if( realized )
    {
        GdkWindow* gdkWindow = gtk_widget_get_window( gtkWidget );

        if( gdkWindow )
        {
#ifdef GDK_WINDOWING_X11
            if( GDK_IS_X11_DISPLAY( gdk_display_get_default() ) )
            {
                // The X server repaints exposed regions with the BackgroundPixmap before the
                // client presents, flashing black; None leaves the previous frame in place.
                Display* xDisplay = GDK_DISPLAY_XDISPLAY( gdk_display_get_default() );
                Window   xWindow  = GDK_WINDOW_XID( gdkWindow );
                XSetWindowBackgroundPixmap( xDisplay, xWindow, None );

                wxLogTrace( traceRhi, wxS( "PrepareForExternalRendering: X11 "
                                            "BackgroundPixmap set to None" ) );
            }
            else
#endif
            {
                GdkRGBA black = { 0.0, 0.0, 0.0, 1.0 };

                G_GNUC_BEGIN_IGNORE_DEPRECATIONS
                gdk_window_set_background_rgba( gdkWindow, &black );
                G_GNUC_END_IGNORE_DEPRECATIONS

                wxLogTrace( traceRhi, wxS( "PrepareForExternalRendering: GDK background "
                                            "set to black" ) );
            }
        }
        else
        {
            wxLogTrace( traceRhi, wxS( "PrepareForExternalRendering: no GdkWindow" ) );
        }

    }

    // Children shown earlier have been painting into the window the GPU now presents to
    for( wxWindow* child : aWindow->GetChildren() )
        KeepAboveExternalRendering( child );
}


void KIPLATFORM::UI::KeepAboveExternalRendering( wxWindow* aChild )
{
#ifdef GDK_WINDOWING_X11
    if( !aChild || !aChild->GetParent() )
        return;

    GtkWidget* child = static_cast<GtkWidget*>( aChild->GetHandle() );
    GtkWidget* parent = static_cast<GtkWidget*>( aChild->GetParent()->GetHandle() );

    if( !child || !parent || !GDK_IS_X11_DISPLAY( gtk_widget_get_display( child ) ) )
        return;

    // PrepareForExternalRendering() is what turns double buffering off
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    const bool external = !gtk_widget_get_double_buffered( parent );
    G_GNUC_END_IGNORE_DEPRECATIONS

    if( !external )
        return;

    GdkWindow* window = gtk_widget_get_window( child );

    // A widget without a window of its own reports its parent's
    if( !window || window == gtk_widget_get_window( parent ) )
        return;

    if( !gdk_window_ensure_native( window ) )
        wxLogTrace( traceRhi, wxS( "KeepAboveExternalRendering: gdk_window_ensure_native failed" ) );
#endif
}


#if defined( GDK_WINDOWING_X11 ) && !wxCHECK_VERSION( 3, 3, 3 )
static void rebindRealizedWindow( GtkWidget*, wxWindow* aWindow )
{
    aWindow->GTKHandleRealized();
}
#endif


void KIPLATFORM::UI::RebindOnRealize( wxWindow* aWindow )
{
#if defined( GDK_WINDOWING_X11 ) && !wxCHECK_VERSION( 3, 3, 3 )
    GtkWidget* widget = aWindow->GetConnectWidget();

    // Only X11 binds a surface to the native window, and wx before 3.2.3 rebuilds Wayland surfaces on each call
    if( !widget || !GDK_IS_X11_DISPLAY( gtk_widget_get_display( widget ) ) )
        return;

    guint realize = g_signal_lookup( "realize", GTK_TYPE_WIDGET );

    // wx connects its own handler, keyed on the window, when the widget was unrealized at creation
    if( g_signal_handler_find( widget, GSignalMatchType( G_SIGNAL_MATCH_ID | G_SIGNAL_MATCH_DATA ), realize, 0,
                               nullptr, nullptr, aWindow ) )
    {
        return;
    }

    g_signal_connect( widget, "realize", G_CALLBACK( rebindRealizedWindow ), aWindow );
#endif
}
