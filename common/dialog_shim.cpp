/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2012 SoftPLC Corporation, Dick Hollenbeck <dick@softplc.com>
 * Copyright (C) 2023 CERN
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

#include "dialog_shim.h"

#include <app_monitor.h>
#include <settings/common_settings.h>
#include <settings/common_settings_internals.h>
#include <core/ignore.h>
#include <kiway_player.h>
#include <kiway.h>
#include <pgm_base.h>
#include <project/project_local_settings.h>
#include <scoped_set_reset.h>
#include <property_holder.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>
#include <kiplatform/ui.h>
#include <widgets/text_ctrl_eval.h>
#include <widgets/unit_binder.h>

#include <wx/display.h>
#include <wx/evtloop.h>
#include <wx/app.h>
#include <wx/event.h>
#include <wx/grid.h>
#include <widgets/wx_grid.h>
#include <wx/propgrid/propgrid.h>
#include <wx/checklst.h>
#include <wx/dataview.h>
#include <wx/bmpbuttn.h>
#include <wx/textctrl.h>
#include <wx/stc/stc.h>
#include <wx/combobox.h>
#include <wx/odcombo.h>
#include <wx/choice.h>
#include <wx/checkbox.h>
#include <wx/spinctrl.h>
#include <wx/splitter.h>
#include <wx/radiobox.h>
#include <wx/radiobut.h>
#include <wx/datectrl.h>
#if wxUSE_TIMEPICKCTRL
#include <wx/timectrl.h>
#endif
#include <wx/variant.h>
#include <wx/weakref.h>

#include <algorithm>
#include <functional>
#include <nlohmann/json.hpp>
#include <utility>

#include "widgets/wx_dirpickerctrl.h"

BEGIN_EVENT_TABLE(DIALOG_SHIM, wxDialog)
    EVT_CHAR_HOOK( DIALOG_SHIM::OnCharHook )
    EVT_ACTIVATE( DIALOG_SHIM::OnActivate )
END_EVENT_TABLE()


/**
 * Strip parenthetical suffixes from dialog titles to create stable persistence keys.
 *
 * Dialog titles like "Choose Symbol (1234 items loaded)" would otherwise create unique
 * keys for each item count, flooding the settings file with duplicate entries.
 */
static std::string getDialogKeyFromTitle( const wxString& aTitle )
{
    std::string title = aTitle.ToStdString();
    size_t parenPos = title.rfind( '(' );

    if( parenPos != std::string::npos && parenPos > 0 )
    {
        size_t end = parenPos;

        while( end > 0 && title[end - 1] == ' ' )
            end--;

        return title.substr( 0, end );
    }

    return title;
}


std::string DIALOG_SHIM::GetPersistenceKey() const
{
    return m_hash_key.empty() ? getDialogKeyFromTitle( GetTitle() ) : m_hash_key;
}


/**
 * Return true when the given window is a compound date/time picker whose internal
 * children should be opaque to the dialog-wide state save/load and undo/redo helpers.
 *
 * On wxGTK these controls are implemented as a wxComboCtrl + wxTextCtrl + popup
 * wxCalendarCtrl. The inner text control reports as a wxTextEntry, so enumerating
 * children causes the persisted state to clobber the picker's value on the next
 * open and turns user edits into spurious undo entries.
 */
static bool isCompoundDateTimePicker( const wxWindow* aWin )
{
#if wxUSE_DATEPICKCTRL
    if( dynamic_cast<const wxDatePickerCtrl*>( aWin ) != nullptr )
        return true;
#endif

#if wxUSE_TIMEPICKCTRL
    if( dynamic_cast<const wxTimePickerCtrl*>( aWin ) != nullptr )
        return true;
#endif

    return false;
}


DIALOG_SHIM::DIALOG_SHIM( wxWindow* aParent, wxWindowID id, const wxString& title, const wxPoint& pos,
                          const wxSize& size, long style, const wxString& name ) :
        wxDialog( aParent, id, title, pos, size, style, name ),
        KIWAY_HOLDER( nullptr, KIWAY_HOLDER::DIALOG ),
        m_units( EDA_UNITS::MM ),
        m_useCalculatedSize( false ),
        m_firstPaintEvent( true ),
        m_initialFocusTarget( nullptr ),
        m_isClosing( false ),
        m_qmodal_loop( nullptr ),
        m_qmodal_showing( false ),
        m_qmodal_parent( nullptr ),
        m_qmodal_parent_activate_bound( false ),
        m_qmodal_parent_disabler( nullptr ),
        m_parentFrame( nullptr ),
        m_centreDirection( 0 ),
        m_userPositioned( false ),
        m_userResized( false ),
        m_handlingUndoRedo( false ),
        m_childReleased( false )
{
    KIWAY_HOLDER* kiwayHolder = nullptr;
    m_initialSize = size;

    if( aParent )
    {
        kiwayHolder = dynamic_cast<KIWAY_HOLDER*>( aParent );

        while( !kiwayHolder && aParent->GetParent() )
        {
            aParent = aParent->GetParent();
            kiwayHolder = dynamic_cast<KIWAY_HOLDER*>( aParent );
        }
    }

    // Inherit units from parent
    if( kiwayHolder && kiwayHolder->GetType() == KIWAY_HOLDER::FRAME )
        m_units = static_cast<EDA_BASE_FRAME*>( kiwayHolder )->GetUserUnits();
    else if( kiwayHolder && kiwayHolder->GetType() == KIWAY_HOLDER::DIALOG )
        m_units = static_cast<DIALOG_SHIM*>( kiwayHolder )->GetUserUnits();

    // Don't mouse-warp after a dialog run from the context menu
    if( kiwayHolder && kiwayHolder->GetType() == KIWAY_HOLDER::FRAME )
    {
        m_parentFrame = static_cast<EDA_BASE_FRAME*>( kiwayHolder );
        TOOL_MANAGER* toolMgr = m_parentFrame->GetToolManager();

        if( toolMgr && toolMgr->IsContextMenuActive() )
            toolMgr->VetoContextMenuMouseWarp();
    }

    // Set up the message bus
    if( kiwayHolder )
        SetKiway( this, &kiwayHolder->Kiway() );

    if( HasKiway() )
        Kiway().SetBlockingDialog( this );

    Bind( wxEVT_CLOSE_WINDOW, &DIALOG_SHIM::OnCloseWindow, this );
    Bind( wxEVT_BUTTON, &DIALOG_SHIM::OnButton, this );
    Bind( wxEVT_SIZE, &DIALOG_SHIM::OnSize, this );
    Bind( wxEVT_MOVE, &DIALOG_SHIM::OnMove, this );
    Bind( wxEVT_INIT_DIALOG, &DIALOG_SHIM::onInitDialog, this );

#ifdef __WINDOWS__
    // On Windows, the app top windows can be brought to the foreground (at least temporarily)
    // in certain circumstances such as when calling an external tool in Eeschema BOM generation.
    // So set the parent frame (if exists) to top window to avoid this annoying behavior.
    if( kiwayHolder && kiwayHolder->GetType() == KIWAY_HOLDER::FRAME )
        Pgm().App().SetTopWindow( (EDA_BASE_FRAME*) kiwayHolder );
#endif

    Bind( wxEVT_PAINT, &DIALOG_SHIM::OnPaint, this );

    wxString msg = wxString::Format( "Opening dialog %s", GetTitle() );
    APP_MONITOR::AddNavigationBreadcrumb( msg, "dialog.open" );
}


DIALOG_SHIM::~DIALOG_SHIM()
{
    m_isClosing = true;

    unbindParentActivate();

    Unbind( wxEVT_CLOSE_WINDOW, &DIALOG_SHIM::OnCloseWindow, this );
    Unbind( wxEVT_BUTTON, &DIALOG_SHIM::OnButton, this );
    Unbind( wxEVT_PAINT, &DIALOG_SHIM::OnPaint, this );
    Unbind( wxEVT_SIZE, &DIALOG_SHIM::OnSize, this );
    Unbind( wxEVT_MOVE, &DIALOG_SHIM::OnMove, this );
    Unbind( wxEVT_INIT_DIALOG, &DIALOG_SHIM::onInitDialog, this );

    std::function<void( wxWindowList& )> clearOptOuts =
            [&]( wxWindowList& children )
                {
                    for( wxWindow* child : children )
                    {
                        delete PROPERTY_HOLDER::SafeCast( child->GetClientData() );
                        child->SetClientData( nullptr );
                        clearOptOuts( child->GetChildren() );
                    }
                };

    delete PROPERTY_HOLDER::SafeCast( GetClientData() );
    SetClientData( nullptr );
    clearOptOuts( GetChildren() );

    std::function<void( wxWindowList& )> disconnectFocusHandlers =
        [&]( wxWindowList& children )
            {
                for( wxWindow* child : children )
                {
                    if( isCompoundDateTimePicker( child ) )
                        continue;

                    if( wxTextCtrl* textCtrl = dynamic_cast<wxTextCtrl*>( child ) )
                    {
                        textCtrl->Disconnect( wxEVT_SET_FOCUS, wxFocusEventHandler( DIALOG_SHIM::onChildSetFocus ),
                                              nullptr, this );
                    }
                    else if( wxStyledTextCtrl* scintilla = dynamic_cast<wxStyledTextCtrl*>( child ) )
                    {
                        scintilla->Disconnect( wxEVT_SET_FOCUS, wxFocusEventHandler( DIALOG_SHIM::onChildSetFocus ),
                                               nullptr, this );
                    }
                    else
                    {
                        disconnectFocusHandlers( child->GetChildren() );
                    }
                }
            };

    disconnectFocusHandlers( GetChildren() );

    std::function<void( wxWindowList& )> disconnectUndoRedoHandlers =
            [&]( wxWindowList& children )
            {
                for( wxWindow* child : children )
                {
                    if( m_currentValues.contains( child ) )
                        child->Unbind( wxEVT_DESTROY, &DIALOG_SHIM::onTrackedControlDestroyed, this );

                    if( isCompoundDateTimePicker( child ) )
                        continue;

                    if( wxTextCtrl* textCtrl = dynamic_cast<wxTextCtrl*>( child ) )
                    {
                        textCtrl->Unbind( wxEVT_TEXT, &DIALOG_SHIM::onCommandEvent, this );
                    }
                    else if( wxStyledTextCtrl* scintilla = dynamic_cast<wxStyledTextCtrl*>( child ) )
                    {
                        scintilla->Unbind( wxEVT_STC_CHANGE, &DIALOG_SHIM::onStyledTextChanged, this );
                    }
                    else if( wxComboBox* combo = dynamic_cast<wxComboBox*>( child ) )
                    {
                        combo->Unbind( wxEVT_TEXT, &DIALOG_SHIM::onCommandEvent, this );
                        combo->Unbind( wxEVT_COMBOBOX, &DIALOG_SHIM::onCommandEvent, this );
                    }
                    else if( wxChoice* choice = dynamic_cast<wxChoice*>( child ) )
                    {
                        choice->Unbind( wxEVT_CHOICE, &DIALOG_SHIM::onCommandEvent, this );
                    }
                    else if( wxCheckBox* check = dynamic_cast<wxCheckBox*>( child ) )
                    {
                        check->Unbind( wxEVT_CHECKBOX, &DIALOG_SHIM::onCommandEvent, this );
                    }
                    else if( wxSpinCtrl* spin = dynamic_cast<wxSpinCtrl*>( child ) )
                    {
                        spin->Unbind( wxEVT_SPINCTRL, &DIALOG_SHIM::onSpinEvent, this );
                        spin->Unbind( wxEVT_TEXT, &DIALOG_SHIM::onCommandEvent, this );
                    }
                    else if( wxSpinCtrlDouble* spinD = dynamic_cast<wxSpinCtrlDouble*>( child ) )
                    {
                        spinD->Unbind( wxEVT_SPINCTRLDOUBLE, &DIALOG_SHIM::onSpinDoubleEvent, this );
                        spinD->Unbind( wxEVT_TEXT, &DIALOG_SHIM::onCommandEvent, this );
                    }
                    else if( wxRadioButton* radio = dynamic_cast<wxRadioButton*>( child ) )
                    {
                        radio->Unbind( wxEVT_RADIOBUTTON, &DIALOG_SHIM::onCommandEvent, this );
                    }
                    else if( wxRadioBox* radioBox = dynamic_cast<wxRadioBox*>( child ) )
                    {
                        radioBox->Unbind( wxEVT_RADIOBOX, &DIALOG_SHIM::onCommandEvent, this );
                    }
                    else if( wxGrid* grid = dynamic_cast<wxGrid*>( child ) )
                    {
                        grid->Unbind( wxEVT_GRID_CELL_CHANGED, &DIALOG_SHIM::onGridCellChanged, this );
                    }
                    else if( wxPropertyGrid* propGrid = dynamic_cast<wxPropertyGrid*>( child ) )
                    {
                        propGrid->Unbind( wxEVT_PG_CHANGED, &DIALOG_SHIM::onPropertyGridChanged, this );
                    }
                    else if( wxCheckListBox* checkList = dynamic_cast<wxCheckListBox*>( child ) )
                    {
                        checkList->Unbind( wxEVT_CHECKLISTBOX, &DIALOG_SHIM::onCommandEvent, this );
                    }
                    else if( wxDataViewListCtrl* dataList = dynamic_cast<wxDataViewListCtrl*>( child ) )
                    {
                        dataList->Unbind( wxEVT_DATAVIEW_ITEM_VALUE_CHANGED, &DIALOG_SHIM::onDataViewListChanged, this );
                    }
                    else
                    {
                        disconnectUndoRedoHandlers( child->GetChildren() );
                    }
                }
            };

    disconnectUndoRedoHandlers( GetChildren() );

    // The child controls (and the UNIT_BINDERs that live alongside them) outlive this dialog's
    // member teardown, so sever their back-references now while m_unitBinders is still valid.
    for( const auto& [window, binder] : m_unitBinders )
        binder->DetachFromDialogShim();

    // if the dialog is quasi-modal, this will end its event loop
    if( IsQuasiModal() )
        EndQuasiModal( wxID_CANCEL );

    if( HasKiway() )
        Kiway().SetBlockingDialog( nullptr );

    delete m_qmodal_parent_disabler;
}


void DIALOG_SHIM::onInitDialog( wxInitDialogEvent& aEvent )
{
#ifdef __WXMAC__
    CallAfter(
            [this]
            {
                if( wxSizer* sz = GetSizer() )
                    sz->Layout();
            } );
#endif

    LoadControlState();
    aEvent.Skip();
}


void DIALOG_SHIM::finishDialogSettings()
{
    // must be called from the constructor of derived classes,
    // when all widgets are initialized, and therefore their size fixed

    // SetSizeHints fixes the minimal size of sizers in the dialog
    // (SetSizeHints calls Fit(), so no need to call it)
    GetSizer()->SetSizeHints( this );

    // A base class Centre() ran before the derived class finished its layout
    if( m_centreDirection )
        DoCentre( m_centreDirection );
}


void DIALOG_SHIM::DoCentre( int aDir )
{
    m_centreDirection = aDir ? aDir : wxBOTH;
    wxDialog::DoCentre( aDir );
}


wxRect ClampRectToDisplay( const wxRect& aRect, const wxRect& aClientArea )
{
    wxRect rect = aRect;

    // A window can never be larger than the display that holds it.
    rect.width = std::min( rect.width, aClientArea.width );
    rect.height = std::min( rect.height, aClientArea.height );

    rect.x = std::clamp( rect.x, aClientArea.x, aClientArea.GetRight() - rect.width + 1 );
    rect.y = std::clamp( rect.y, aClientArea.y, aClientArea.GetBottom() - rect.height + 1 );

    return rect;
}


void DIALOG_SHIM::clampToWorkArea()
{
    // A dialog not yet mapped onto a monitor reports no display, so fall back to the parent's
    // monitor rather than blindly clamping against display zero on a multi-head setup.
    int displayIdx = wxDisplay::GetFromWindow( this );

    if( displayIdx == wxNOT_FOUND && m_parent )
        displayIdx = wxDisplay::GetFromWindow( m_parent );

    if( displayIdx == wxNOT_FOUND )
        displayIdx = 0;

    wxRect clientArea = wxDisplay( (unsigned int) displayIdx ).GetClientArea();

    if( clientArea.width <= 0 || clientArea.height <= 0 )
        return;

    // The minimum size must shrink first, otherwise SetSize() below cannot honour a cap that
    // is smaller than a stale minimum restored from a larger monitor.
    wxSize minSize = GetMinSize();
    wxSize clampedMin( std::min( minSize.x, clientArea.width ),
                       std::min( minSize.y, clientArea.height ) );

    if( clampedMin != minSize )
        SetMinSize( clampedMin );

    // Cap the size to the work area and pull the whole dialog back on-screen. Geometry restored
    // from a different (possibly higher-DPI) monitor can otherwise land off-screen or oversized.
    wxRect current( GetPosition(), GetSize() );
    wxRect clamped = ClampRectToDisplay( current, clientArea );

    if( clamped != current )
        SetSize( clamped.x, clamped.y, clamped.width, clamped.height, 0 );
}


void DIALOG_SHIM::setSizeInDU( int x, int y )
{
    wxSize sz( x, y );
    SetSize( ConvertDialogToPixels( sz ) );
}


int DIALOG_SHIM::horizPixelsFromDU( int x ) const
{
    wxSize sz( x, 0 );
    return ConvertDialogToPixels( sz ).x;
}


int DIALOG_SHIM::vertPixelsFromDU( int y ) const
{
    wxSize sz( 0, y );
    return ConvertDialogToPixels( sz ).y;
}


// our hashtable is an implementation secret, don't need or want it in a header file
#include <hashtables.h>
#include <typeinfo>
#include <grid_tricks.h>


void DIALOG_SHIM::SetPosition( const wxPoint& aNewPosition )
{
    wxDialog::SetPosition( aNewPosition );
}


void DIALOG_SHIM::focusParentCanvas( bool aDeferUntilFrameActive )
{
    // A dialog can be hidden while its parent frame is part way through its own destructor,
    // where the frame's overrides are gone and GetToolCanvas() is pure again.
    if( m_parentFrame && m_parentFrame->IsBeingDeleted() )
        return;

    wxWindow* toolCanvas = m_parentFrame ? m_parentFrame->GetToolCanvas() : nullptr;
    wxWindow* target = toolCanvas ? toolCanvas : m_parent;

    if( !target )
        return;

    KIPLATFORM::UI::SetFocusWhenActive( target );

    if( !aDeferUntilFrameActive || !toolCanvas )
        return;

#ifdef __WXGTK__
    // A quasi-modal dialog is still the active top-level window when its nested event loop exits,
    // so the SetFocus() above is undone when the dialog is destroyed and GTK restores the frame's
    // previously-focused widget. Re-assert focus once the event loop has settled, otherwise
    // keyboard events keep routing to the stale owner until the mouse re-enters the canvas.
    EDA_BASE_FRAME* frame = m_parentFrame;

    frame->CallAfter(
            [frame]()
            {
                // Skip if another dialog grabbed the activation in the meantime, otherwise we
                // would raise the frame from behind a chained modal dialog.
                if( !KIPLATFORM::UI::IsWindowActive( frame ) )
                    return;

                if( wxWindow* canvas = frame->GetToolCanvas() )
                    canvas->SetFocus();
            } );
#endif
}


void DIALOG_SHIM::Raise()
{
    if( !KIPLATFORM::UI::ActivateWithoutPresenting( this ) )
        wxDialog::Raise();
}


bool DIALOG_SHIM::Show( bool show )
{
    bool ret;

    if( show )
    {
        KIPLATFORM::UI::StabilizeWindowPosition( this );

#ifndef __WINDOWS__
        Raise(); // Needed on OS X and some other window managers (i.e. Unity)
#endif
        ret = wxDialog::Show( show );

        wxRect      savedDialogRect;
        wxSize      savedClientSize;
        std::string key = GetPersistenceKey();

        if( COMMON_SETTINGS* settings = Pgm().GetCommonSettings() )
        {
            auto dlgIt = settings->CsInternals().m_dialogControlValues.find( key );

            if( dlgIt != settings->CsInternals().m_dialogControlValues.end() )
            {
                auto geoIt = dlgIt->second.find( "__geometry" );

                if( geoIt != dlgIt->second.end() && geoIt->second.is_object() )
                {
                    const nlohmann::json& g = geoIt->second;
                    savedDialogRect.SetPosition( wxPoint( g.value( "x", 0 ), g.value( "y", 0 ) ) );
                    savedDialogRect.SetSize( wxSize( g.value( "w", 500 ), g.value( "h", 300 ) ) );
                    savedClientSize = wxSize( g.value( "cw", 0 ), g.value( "ch", 0 ) );
                }
            }
        }

        if( savedDialogRect.GetSize().x != 0 && savedDialogRect.GetSize().y != 0 )
        {
            // Convert saved DIP size to logical pixels for the current monitor
            wxSize restoredSize = FromDIP( savedDialogRect.GetSize() );

            if( m_useCalculatedSize || ( GetWindowStyleFlag() & wxRESIZE_BORDER ) == 0 )
            {
                SetSize( savedDialogRect.GetPosition().x, savedDialogRect.GetPosition().y,
                         wxDialog::GetSize().x, wxDialog::GetSize().y, 0 );
            }
            else
            {
                // GTK may not know the decorations of a process's first window yet, so a frame size
                // restored there lands as the client size and the dialog grows on every open
                if( savedClientSize.x > 0 && savedClientSize.y > 0 )
                {
                    Move( savedDialogRect.GetPosition() );

                    wxSize restoredClient = FromDIP( savedClientSize );
                    SetClientSize( std::max( wxDialog::GetClientSize().x, restoredClient.x ),
                                   std::max( wxDialog::GetClientSize().y, restoredClient.y ) );
                }
                else
                {
                    SetSize( savedDialogRect.GetPosition().x, savedDialogRect.GetPosition().y,
                             std::max( wxDialog::GetSize().x, restoredSize.x ),
                             std::max( wxDialog::GetSize().y, restoredSize.y ), 0 );
                }

                // Reset minimum size so the user can resize the dialog smaller than
                // the saved size. We must clear the current minimum and invalidate
                // the cached best size so GetBestSize() returns the true sizer
                // minimum rather than being constrained by the restored size.
                SetMinSize( wxDefaultSize );
                InvalidateBestSize();
                SetMinSize( GetBestSize() );
            }

#ifdef __WXMAC__
            if( m_parent != nullptr )
            {
                if( wxDisplay::GetFromPoint( m_parent->GetPosition() )
                    != wxDisplay::GetFromPoint( savedDialogRect.GetPosition() ) )
                {
                    Centre();
                }
            }
#endif

            ReloadSashPositions();
        }
        else if( m_initialSize != wxDefaultSize )
        {
            SetSize( m_initialSize );
            Centre();

            ReloadSashPositions();
        }

        // Re-center if the title bar would land on no display. Testing a point inside the title
        // bar (not the window corner) ignores the negative border offset of maximized windows.
        wxPoint grabPoint = GetPosition();
        grabPoint.x += GetSize().x / 2;
        grabPoint.y += FromDIP( 15 );

        if( wxDisplay::GetFromPoint( grabPoint ) == wxNOT_FOUND )
            Centre();

        m_userPositioned = false;
        m_userResized = false;

        // Cap size and pull the dialog back on-screen here, after the minimum has been
        // (re)established above, so the clamp is not overwritten.
        clampToWorkArea();
    }
    else
    {

#ifdef __WXMAC__
        if ( m_eventLoop )
            m_eventLoop->Exit( GetReturnCode() );   // Needed for APP-MODAL dlgs on OSX
#endif

        // Controls settle on the focus loss that hiding sends, but the restorable position needs a mapped window
        std::optional<wxPoint> position;

        if( IsShown() )
            position = KIPLATFORM::UI::GetRestorablePosition( this );

        ret = wxDialog::Show( show );

        SaveControlState( position );
        focusParentCanvas();
    }

    return ret;
}


void DIALOG_SHIM::resetSize()
{
    if( COMMON_SETTINGS* settings = Pgm().GetCommonSettings() )
    {
        std::string key = GetPersistenceKey();

        auto dlgIt = settings->CsInternals().m_dialogControlValues.find( key );

        if( dlgIt == settings->CsInternals().m_dialogControlValues.end() )
            return;

        dlgIt->second.erase( "__geometry" );
    }
}


void DIALOG_SHIM::OnSize( wxSizeEvent& aEvent )
{
    m_userResized = true;
    aEvent.Skip();
}


void DIALOG_SHIM::OnMove( wxMoveEvent& aEvent )
{
    m_userPositioned = true;

#ifdef __WXMAC__
    if( m_parent )
    {
        int parentDisplay = wxDisplay::GetFromWindow( m_parent );
        int myDisplay = wxDisplay::GetFromWindow( this );

        if( parentDisplay != wxNOT_FOUND && myDisplay != wxNOT_FOUND )
        {
            if( myDisplay != parentDisplay && !m_childReleased )
            {
                // Moving to different monitor - release child relationship
                KIPLATFORM::UI::ReleaseChildWindow( this );
                m_childReleased = true;
            }
            else if( myDisplay == parentDisplay && m_childReleased )
            {
                // Back on same monitor - restore child relationship
                KIPLATFORM::UI::ReparentModal( this );
                m_childReleased = false;
            }
        }
    }
#endif

    aEvent.Skip();
}


bool DIALOG_SHIM::Enable( bool enable )
{
    // so we can do logging of this state change:
    return wxDialog::Enable( enable );
}


std::string DIALOG_SHIM::generateKey( const wxWindow* aWin ) const
{
    auto getSiblingIndex =
            []( const wxWindow* parent, const wxWindow* child )
            {
                wxString childClass = child->GetClassInfo()->GetClassName();
                int      index = 0;

                for( const wxWindow* sibling : parent->GetChildren() )
                {
                    if( sibling->GetClassInfo()->GetClassName() != childClass )
                        continue;

                    if( sibling == child )
                        break;

                    index++;
                }

                return index;
            };

    auto makeKey =
            [&]( const wxWindow* window )
            {
                std::string key = wxString( window->GetClassInfo()->GetClassName() ).ToStdString();

                if( window->GetParent() )
                    key += "_" + std::to_string( getSiblingIndex( window->GetParent(), window ) );

                return key;
            };

    std::string key = makeKey( aWin );

    for( const wxWindow* parent = aWin->GetParent(); parent && parent != this; parent = parent->GetParent() )
        key = makeKey( parent ) + key;

    return key;
}


void DIALOG_SHIM::SaveControlState( const std::optional<wxPoint>& aPosition )
{
    COMMON_SETTINGS* settings = Pgm().GetCommonSettings();

    if( !settings )
        return;

    std::string dialogKey = GetPersistenceKey();

    std::map<std::string, nlohmann::json>& dlgMap = settings->CsInternals().m_dialogControlValues[ dialogKey ];

    // A hidden GTK dialog reports its frame origin, which static gravity would restore off by the decorations
    if( aPosition || IsShown() )
    {
        wxPoint pos = aPosition ? *aPosition : KIPLATFORM::UI::GetRestorablePosition( this );
        wxSize  dipSize = ToDIP( GetSize() );
        wxSize  dipClientSize = ToDIP( GetClientSize() );
        nlohmann::json geom;
        geom[ "x" ] = pos.x;
        geom[ "y" ] = pos.y;
        geom[ "w" ] = dipSize.x;
        geom[ "h" ] = dipSize.y;
        geom[ "cw" ] = dipClientSize.x;
        geom[ "ch" ] = dipClientSize.y;
        dlgMap[ "__geometry" ] = geom;
    }

    std::function<void( wxWindow* )> saveFn =
            [&]( wxWindow* win )
            {
                if( PROPERTY_HOLDER* props = PROPERTY_HOLDER::SafeCast( win->GetClientData() ) )
                {
                    if( !props->GetPropertyOr( "persist", false ) )
                        return;
                }

                if( isCompoundDateTimePicker( win ) )
                    return;

                std::string key = generateKey( win );

                if( !key.empty() )
                {
                    UNIT_BINDER* binder = m_unitBinders.contains( win ) ? m_unitBinders[ win ] : nullptr;
                    wxString     formula = binder ? binder->GetFormula() : wxString();

                    if( binder && !binder->UnitsInvariant() )
                    {
                        // The value survives a change of units while the expression does not, so
                        // the value is always stored and the expression rides along with it.
                        if( formula.IsEmpty() )
                        {
                            dlgMap[ key ] = binder->GetValue();
                        }
                        else
                        {
                            nlohmann::json state;
                            state[ "value" ] = binder->GetValue();
                            state[ "formula" ] = formula;
                            dlgMap[ key ] = state;
                        }
                    }
                    else if( !formula.IsEmpty() )
                    {
                        dlgMap[ key ] = formula;
                    }
                    else if( TEXT_CTRL_EVAL* evalCtrl = binder ? nullptr : dynamic_cast<TEXT_CTRL_EVAL*>( win ) )
                    {
                        dlgMap[ key ] = evalCtrl->GetFormula();
                    }
                    else if( wxComboBox* combo = dynamic_cast<wxComboBox*>( win ) )
                    {
                        dlgMap[ key ] = combo->GetValue();
                    }
                    else if( wxOwnerDrawnComboBox* od_combo = dynamic_cast<wxOwnerDrawnComboBox*>( win ) )
                    {
                        dlgMap[ key ] = od_combo->GetSelection();
                    }
                    else if( wxSpinCtrl* spin = dynamic_cast<wxSpinCtrl*>( win ) )
                    {
                        dlgMap[ key ] = spin->GetValue();
                    }
                    else if( wxSpinCtrlDouble* spinDouble = dynamic_cast<wxSpinCtrlDouble*>( win ) )
                    {
                        dlgMap[ key ] = spinDouble->GetValue();
                    }
                    else if( wxTextEntry* textEntry = dynamic_cast<wxTextEntry*>( win ) )
                    {
                        dlgMap[ key ] = textEntry->GetValue();
                    }
                    else if( WX_DIRPICKERCTRL* dirPicker = dynamic_cast<WX_DIRPICKERCTRL*>( win ) )
                    {
                        dlgMap[ key ] = dirPicker->GetPath();
                    }
                    else if( wxChoice* choice = dynamic_cast<wxChoice*>( win ) )
                    {
                        dlgMap[ key ] = choice->GetSelection();
                    }
                    else if( wxCheckBox* check = dynamic_cast<wxCheckBox*>( win ) )
                    {
                        dlgMap[ key ] = check->GetValue();
                    }
                    else if( wxRadioButton* radio = dynamic_cast<wxRadioButton*>( win ) )
                    {
                        dlgMap[ key ] = radio->GetValue();
                    }
                    else if( wxRadioBox* radioBox = dynamic_cast<wxRadioBox*>( win ) )
                    {
                        dlgMap[ key ] = radioBox->GetSelection();
                    }
                    else if( wxSplitterWindow* splitter = dynamic_cast<wxSplitterWindow*>( win ) )
                    {
                        // An unsplit sash is meaningless, so keep the one saved while split
                        if( splitter->IsSplit() )
                            dlgMap[ key ] = splitter->GetSashPosition();
                    }
                    else if( wxScrolledWindow* scrolled = dynamic_cast<wxScrolledWindow*>( win ) )
                    {
                        dlgMap[ key ] = scrolled->GetScrollPos( wxVERTICAL );
                    }
                    else if( wxNotebook* notebook = dynamic_cast<wxNotebook*>( win ) )
                    {
                        int index = notebook->GetSelection();

                        if( index >= 0 && index < (int) notebook->GetPageCount() )
                            dlgMap[ key ] = notebook->GetPageText( notebook->GetSelection() );
                    }
                    else if( wxAuiNotebook* auiNotebook = dynamic_cast<wxAuiNotebook*>( win ) )
                    {
                        int index = auiNotebook->GetSelection();

                        if( index >= 0 && index < (int) auiNotebook->GetPageCount() )
                            dlgMap[ key ] = auiNotebook->GetPageText( auiNotebook->GetSelection() );
                    }
                    else if( WX_GRID* grid = dynamic_cast<WX_GRID*>( win ) )
                    {
                        dlgMap[ key ] = grid->GetShownColumnsAsString();
                    }
                }

                for( wxWindow* child : win->GetChildren() )
                    saveFn( child );
            };

    if( PROPERTY_HOLDER* props = PROPERTY_HOLDER::SafeCast( GetClientData() ) )
    {
        if( !props->GetPropertyOr( "persist", false ) )
            return;
    }

    for( wxWindow* child : GetChildren() )
        saveFn( child );
}


void DIALOG_SHIM::LoadControlState()
{
    COMMON_SETTINGS* settings = Pgm().GetCommonSettings();

    if( !settings )
        return;

    std::string dialogKey = GetPersistenceKey();
    auto        dlgIt = settings->CsInternals().m_dialogControlValues.find( dialogKey );

    if( dlgIt == settings->CsInternals().m_dialogControlValues.end() )
        return;

    const std::map<std::string, nlohmann::json>& dlgMap = dlgIt->second;

    std::function<void( wxWindow* )> loadFn =
            [&]( wxWindow* win )
            {
                if( PROPERTY_HOLDER* props = PROPERTY_HOLDER::SafeCast( win->GetClientData() ) )
                {
                    if( !props->GetPropertyOr( "persist", false ) )
                        return;
                }

                if( isCompoundDateTimePicker( win ) )
                    return;

                std::string key = generateKey( win );

                if( !key.empty() )
                {
                    auto it = dlgMap.find( key );

                    if( it != dlgMap.end() )
                    {
                        const nlohmann::json& j = it->second;

                        if( m_unitBinders.contains( win ) )
                        {
                            UNIT_BINDER* binder = m_unitBinders[ win ];

                            if( j.is_number_integer() )
                            {
                                binder->ChangeValue( j.get<int>() );
                            }
                            else if( j.is_object() && j.contains( "value" ) && j[ "value" ].is_number_integer() )
                            {
                                wxString formula;

                                if( j.contains( "formula" ) && j[ "formula" ].is_string() )
                                    formula = wxString::FromUTF8( j[ "formula" ].get<std::string>().c_str() );

                                binder->RestoreValue( j[ "value" ].get<int>(), formula );
                            }
                            else if( j.is_string() )
                            {
                                wxString text = wxString::FromUTF8( j.get<std::string>().c_str() );

                                if( !binder->RestoreFormula( text ) )
                                {
                                    if( wxTextEntry* textEntry = dynamic_cast<wxTextEntry*>( win ) )
                                        textEntry->ChangeValue( text );
                                }
                            }
                        }
                        else if( TEXT_CTRL_EVAL* evalCtrl = dynamic_cast<TEXT_CTRL_EVAL*>( win ) )
                        {
                            if( j.is_string() )
                            {
                                wxString text = wxString::FromUTF8( j.get<std::string>().c_str() );

                                if( !evalCtrl->RestoreFormula( text ) )
                                    evalCtrl->ChangeValue( text );
                            }
                        }
                        else if( wxComboBox* combo = dynamic_cast<wxComboBox*>( win ) )
                        {
                            if( j.is_string() )
                                combo->SetValue( wxString::FromUTF8( j.get<std::string>().c_str() ) );
                        }
                        else if( wxOwnerDrawnComboBox* od_combo = dynamic_cast<wxOwnerDrawnComboBox*>( win ) )
                        {
                            if( j.is_number_integer() )
                            {
                                int index = j.get<int>();

                                if( index >= 0 && index < (int) od_combo->GetCount() )
                                    od_combo->SetSelection( index );
                            }
                        }
                        else if( wxSpinCtrl* spin = dynamic_cast<wxSpinCtrl*>( win ) )
                        {
                            if( j.is_number_integer() )
                                spin->SetValue( j.get<int>() );
                        }
                        else if( wxSpinCtrlDouble* spinDouble = dynamic_cast<wxSpinCtrlDouble*>( win ) )
                        {
                            if( j.is_number() )
                                spinDouble->SetValue( j.get<double>() );
                        }
                        else if( wxTextEntry* textEntry = dynamic_cast<wxTextEntry*>( win ) )
                        {
                            if( j.is_string() )
                                textEntry->ChangeValue( wxString::FromUTF8( j.get<std::string>().c_str() ) );
                        }
                        else if( WX_DIRPICKERCTRL* dirPicker = dynamic_cast<WX_DIRPICKERCTRL*>( win ) )
                        {
                            if( j.is_string() )
                                dirPicker->SetPath( wxString::FromUTF8( j.get<std::string>().c_str() ) );
                        }
                        else if( wxChoice* choice = dynamic_cast<wxChoice*>( win ) )
                        {
                            if( j.is_number_integer() )
                            {
                                int index = j.get<int>();

                                if( index >= 0 && index < (int) choice->GetCount() )
                                    choice->SetSelection( index );
                            }
                        }
                        else if( wxCheckBox* check = dynamic_cast<wxCheckBox*>( win ) )
                        {
                            if( j.is_boolean() )
                                check->SetValue( j.get<bool>() );
                        }
                        else if( wxRadioButton* radio = dynamic_cast<wxRadioButton*>( win ) )
                        {
                            if( j.is_boolean() )
                            {
                                // Only set active radio buttons.  Let wxWidgets handle unsetting the inactive
                                // ones.  This prevents all from being unset, which trips up wxWidgets in some
                                // cases.
                                if( j.get<bool>() )
                                    radio->SetValue( true );
                            }
                        }
                        else if( wxRadioBox* radioBox = dynamic_cast<wxRadioBox*>( win ) )
                        {
                            if( j.is_number_integer() )
                            {
                                int index = j.get<int>();

                                if( index >= 0 && index < (int) radioBox->GetCount() )
                                    radioBox->SetSelection( index );
                            }
                        }
                        else if( wxSplitterWindow* splitter = dynamic_cast<wxSplitterWindow*>( win ) )
                        {
                            if( j.is_number_integer() )
                                splitter->SetSashPosition( j.get<int>() );
                        }
                        else if( wxScrolledWindow* scrolled = dynamic_cast<wxScrolledWindow*>( win ) )
                        {
                            if( j.is_number_integer() )
                                scrolled->SetScrollPos( wxVERTICAL, j.get<int>() );
                        }
                        else if( wxNotebook* notebook = dynamic_cast<wxNotebook*>( win ) )
                        {
                            if( j.is_string() )
                            {
                                wxString pageTitle = wxString::FromUTF8( j.get<std::string>().c_str() );

                                for( int page = 0; page < (int) notebook->GetPageCount(); ++page )
                                {
                                    if( notebook->GetPageText( page ) == pageTitle )
                                        notebook->ChangeSelection( page );
                                }
                            }
                        }
                        else if( wxAuiNotebook* auiNotebook = dynamic_cast<wxAuiNotebook*>( win ) )
                        {
                            if( j.is_string() )
                            {
                                wxString pageTitle = wxString::FromUTF8( j.get<std::string>().c_str() );

                                for( int page = 0; page < (int) auiNotebook->GetPageCount(); ++page )
                                {
                                    if( auiNotebook->GetPageText( page ) == pageTitle )
                                        auiNotebook->ChangeSelection( page );
                                }
                            }
                        }
                        else if( WX_GRID* grid = dynamic_cast<WX_GRID*>( win ) )
                        {
                            if( j.is_string() )
                                grid->ShowHideColumns( wxString::FromUTF8( j.get<std::string>().c_str() ) );
                        }
                    }
                }

                for( wxWindow* child : win->GetChildren() )
                    loadFn( child );
            };

    if( PROPERTY_HOLDER* props = PROPERTY_HOLDER::SafeCast( GetClientData() ) )
    {
        if( !props->GetPropertyOr( "persist", false ) )
            return;
    }

    for( wxWindow* child : GetChildren() )
        loadFn( child );
}


void DIALOG_SHIM::ReloadSashPositions()
{
    COMMON_SETTINGS* settings = Pgm().GetCommonSettings();

    if( !settings )
        return;

    std::string dialogKey = m_hash_key.empty() ? getDialogKeyFromTitle( GetTitle() ) : m_hash_key;
    auto        dlgIt = settings->CsInternals().m_dialogControlValues.find( dialogKey );

    if( dlgIt == settings->CsInternals().m_dialogControlValues.end() )
        return;

    const std::map<std::string, nlohmann::json>& dlgMap = dlgIt->second;

    std::function<void( wxWindow* )> loadFn =
            [&]( wxWindow* win )
            {
                if( PROPERTY_HOLDER* props = PROPERTY_HOLDER::SafeCast( win->GetClientData() ) )
                {
                    if( !props->GetPropertyOr( "persist", false ) )
                        return;
                }

                std::string key = generateKey( win );

                if( !key.empty() )
                {
                    auto it = dlgMap.find( key );

                    if( it != dlgMap.end() )
                    {
                        const nlohmann::json& j = it->second;

                        if( wxSplitterWindow* splitter = dynamic_cast<wxSplitterWindow*>( win ) )
                        {
                            if( j.is_number_integer() )
                                splitter->SetSashPosition( j.get<int>() );
                        }
                    }
                }

                for( wxWindow* child : win->GetChildren() )
                    loadFn( child );
            };

    if( PROPERTY_HOLDER* props = PROPERTY_HOLDER::SafeCast( GetClientData() ) )
    {
        if( !props->GetPropertyOr( "persist", false ) )
            return;
    }

    for( wxWindow* child : GetChildren() )
        loadFn( child );
}


void DIALOG_SHIM::OptOut( wxWindow* aWindow )
{
    PROPERTY_HOLDER* props = new PROPERTY_HOLDER();
    props->SetProperty( "persist", false );
    aWindow->SetClientData( props );

    if( aWindow == this )
    {
        COMMON_SETTINGS* settings = Pgm().GetCommonSettings();

        if( settings )
        {
            std::string dialogKey = GetPersistenceKey();
            auto        dlgIt = settings->CsInternals().m_dialogControlValues.find( dialogKey );

            if( dlgIt != settings->CsInternals().m_dialogControlValues.end() )
            {
                std::erase_if( dlgIt->second,
                               []( const auto& aEntry )
                               {
                                   return aEntry.first != "__geometry";
                               } );
            }
        }
    }
}


void DIALOG_SHIM::ExcludeFromControlUndoRedo( wxWindow* aWindow )
{
    m_noControlUndoRedo.insert( aWindow );
}


void DIALOG_SHIM::ResetEscapeText( wxTextCtrl* aCtrl )
{
    m_beforeEditValues[aCtrl] = aCtrl->GetValue();
}


void DIALOG_SHIM::RegisterUnitBinder( UNIT_BINDER* aUnitBinder, wxWindow* aWindow )
{
    m_unitBinders[ aWindow ] = aUnitBinder;
}


void DIALOG_SHIM::UnregisterUnitBinder( UNIT_BINDER* aUnitBinder )
{
    // Erase by binder identity rather than window key, so that a stale entry whose window has
    // already been reused by a newer binder is left untouched.
    std::erase_if( m_unitBinders,
                   [aUnitBinder]( const auto& aEntry )
                   {
                       return aEntry.second == aUnitBinder;
                   } );
}


// Recursive descent doing a SelectAll() in wxTextCtrls.
// MacOS User Interface Guidelines state that when tabbing to a text control all its
// text should be selected.  Since wxWidgets fails to implement this, we do it here.
void DIALOG_SHIM::SelectAllInTextCtrls( wxWindowList& children )
{
    for( wxWindow* child : children )
    {
        if( isCompoundDateTimePicker( child ) )
            continue;

        if( wxTextCtrl* textCtrl = dynamic_cast<wxTextCtrl*>( child ) )
        {
            m_beforeEditValues[ textCtrl ] = textCtrl->GetValue();
            textCtrl->Connect( wxEVT_SET_FOCUS, wxFocusEventHandler( DIALOG_SHIM::onChildSetFocus ),
                               nullptr, this );

            // We don't currently run this on GTK because some window managers don't hide the
            // selection in non-active controls, and other window managers do the selection
            // automatically anyway.
#if defined( __WXMAC__ ) || defined( __WXMSW__ )
            if( !textCtrl->GetStringSelection().IsEmpty() )
            {
                // Respect an existing selection
            }
            else if( textCtrl->IsEditable() )
            {
                textCtrl->SelectAll();
            }
#else
            ignore_unused( textCtrl );
#endif
        }
        else if( wxStyledTextCtrl* scintilla = dynamic_cast<wxStyledTextCtrl*>( child ) )
        {
            m_beforeEditValues[ scintilla ] = scintilla->GetText();
            scintilla->Connect( wxEVT_SET_FOCUS,
                                wxFocusEventHandler( DIALOG_SHIM::onChildSetFocus ),
                                nullptr, this );

            if( !scintilla->GetSelectedText().IsEmpty() )
            {
                // Respect an existing selection
            }
            else if( scintilla->GetMarginWidth( 0 ) > 0 )
            {
                // Don't select-all in Custom Rules, etc.
            }
            else if( scintilla->IsEditable() )
            {
                scintilla->SelectAll();
            }
        }
#ifdef __WXMAC__
        // Temp hack for square (looking) buttons on OSX.  Will likely be made redundant
        // by the image store....
        else if( dynamic_cast<wxBitmapButton*>( child ) != nullptr )
        {
            wxSize minSize( 29, 27 );
            wxRect rect = child->GetRect();

            child->ConvertDialogToPixels( minSize );

            rect.Inflate( std::max( 0, minSize.x - rect.GetWidth() ),
                          std::max( 0, minSize.y - rect.GetHeight() ) );

            child->SetMinSize( rect.GetSize() );
            child->SetSize( rect );
        }
#endif
        else
        {
            SelectAllInTextCtrls( child->GetChildren() );
        }
    }
}


void DIALOG_SHIM::registerUndoRedoHandlers( wxWindowList& children )
{
    for( wxWindow* child : children )
    {
        if( m_noControlUndoRedo.count( child ) || m_currentValues.contains( child ) )
            continue;

        if( isCompoundDateTimePicker( child ) )
            continue;

        if( wxTextCtrl* textCtrl = dynamic_cast<wxTextCtrl*>( child ) )
        {
            textCtrl->Bind( wxEVT_TEXT, &DIALOG_SHIM::onCommandEvent, this );
            m_currentValues[ textCtrl ] = textCtrl->GetValue();
        }
        else if( wxStyledTextCtrl* scintilla = dynamic_cast<wxStyledTextCtrl*>( child ) )
        {
            scintilla->Bind( wxEVT_STC_CHANGE, &DIALOG_SHIM::onStyledTextChanged, this );
            m_currentValues[ scintilla ] = scintilla->GetText();
        }
        else if( wxComboBox* combo = dynamic_cast<wxComboBox*>( child ) )
        {
            combo->Bind( wxEVT_TEXT, &DIALOG_SHIM::onCommandEvent, this );
            combo->Bind( wxEVT_COMBOBOX, &DIALOG_SHIM::onCommandEvent, this );
            m_currentValues[ combo ] = combo->GetValue();
        }
        else if( wxChoice* choice = dynamic_cast<wxChoice*>( child ) )
        {
            choice->Bind( wxEVT_CHOICE, &DIALOG_SHIM::onCommandEvent, this );
            m_currentValues[ choice ] = static_cast<long>( choice->GetSelection() );
        }
        else if( wxCheckBox* check = dynamic_cast<wxCheckBox*>( child ) )
        {
            check->Bind( wxEVT_CHECKBOX, &DIALOG_SHIM::onCommandEvent, this );
            m_currentValues[ check ] = check->GetValue();
        }
        else if( wxSpinCtrl* spin = dynamic_cast<wxSpinCtrl*>( child ) )
        {
            spin->Bind( wxEVT_SPINCTRL, &DIALOG_SHIM::onSpinEvent, this );
            spin->Bind( wxEVT_TEXT, &DIALOG_SHIM::onCommandEvent, this );
            m_currentValues[ spin ] = static_cast<long>( spin->GetValue() );
        }
        else if( wxSpinCtrlDouble* spinD = dynamic_cast<wxSpinCtrlDouble*>( child ) )
        {
            spinD->Bind( wxEVT_SPINCTRLDOUBLE, &DIALOG_SHIM::onSpinDoubleEvent, this );
            spinD->Bind( wxEVT_TEXT, &DIALOG_SHIM::onCommandEvent, this );
            m_currentValues[ spinD ] = spinD->GetValue();
        }
        else if( wxRadioButton* radio = dynamic_cast<wxRadioButton*>( child ) )
        {
            radio->Bind( wxEVT_RADIOBUTTON, &DIALOG_SHIM::onCommandEvent, this );
            m_currentValues[ radio ] = radio->GetValue();
        }
        else if( wxRadioBox* radioBox = dynamic_cast<wxRadioBox*>( child ) )
        {
            radioBox->Bind( wxEVT_RADIOBOX, &DIALOG_SHIM::onCommandEvent, this );
            m_currentValues[ radioBox ] = static_cast<long>( radioBox->GetSelection() );
        }
        else if( wxGrid* grid = dynamic_cast<wxGrid*>( child ) )
        {
            grid->Bind( wxEVT_GRID_CELL_CHANGED, &DIALOG_SHIM::onGridCellChanged, this );
            m_currentValues[ grid ] = getControlValue( grid );
        }
        else if( wxPropertyGrid* propGrid = dynamic_cast<wxPropertyGrid*>( child ) )
        {
            propGrid->Bind( wxEVT_PG_CHANGED, &DIALOG_SHIM::onPropertyGridChanged, this );
            m_currentValues[ propGrid ] = getControlValue( propGrid );
        }
        else if( wxCheckListBox* checkList = dynamic_cast<wxCheckListBox*>( child ) )
        {
            checkList->Bind( wxEVT_CHECKLISTBOX, &DIALOG_SHIM::onCommandEvent, this );
            m_currentValues[ checkList ] = getControlValue( checkList );
        }
        else if( wxDataViewListCtrl* dataList = dynamic_cast<wxDataViewListCtrl*>( child ) )
        {
            dataList->Bind( wxEVT_DATAVIEW_ITEM_VALUE_CHANGED, &DIALOG_SHIM::onDataViewListChanged, this );
            m_currentValues[ dataList ] = getControlValue( dataList );
        }
        else
        {
            registerUndoRedoHandlers( child->GetChildren() );
        }

        if( m_currentValues.contains( child ) )
            child->Bind( wxEVT_DESTROY, &DIALOG_SHIM::onTrackedControlDestroyed, this );
    }
}


void DIALOG_SHIM::recordControlChange( wxWindow* aCtrl )
{
    // If we are in an event handler that generates lots of events (e.g. cutting
    // a range of cells in a grid), we want to coalesce all of those events into a
    // single undo commit.
    //
    // So what we'll do is collect all of the controls that have changes,
    // and enqueue a single call to flushPendingControlChanges() to be called after the
    // current event handler (which is calling this function) has finished.

    const auto [it, inserted] = m_controlsWithPendingChanges.insert( aCtrl );

    if( !inserted )
        return;

    if( m_controlsWithPendingChanges.size() == 1 )
        CallAfter( &DIALOG_SHIM::flushPendingControlChanges );
}


void DIALOG_SHIM::flushPendingControlChanges()
{
    // Note this still produces an undo/redo entry per control,
    // even if changed within a control are combined.
    // If an event causes a multi-control change, the user will
    // still have to hit undo multiple times to get back to the
    // original state.`
    for( wxWindow* const ctrl : m_controlsWithPendingChanges )
        RecordControlChanges( { ctrl } );

    m_controlsWithPendingChanges.clear();
}


void DIALOG_SHIM::RecordControlChanges( std::initializer_list<wxWindow*> aControls )
{
    const unsigned id = ++m_lastUndoStepId;

    for( wxWindow* const ctrl : aControls )
    {
        // Controls are only tracked once the dialog has been painted
        if( !m_currentValues.contains( ctrl ) )
            continue;

        wxVariant before = m_currentValues[ctrl];
        wxVariant after = getControlValue( ctrl );

        if( before != after )
        {
            m_undoStack.push_back( { ctrl, before, after, id } );
            m_redoStack.clear();
            m_currentValues[ctrl] = after;
        }
    }
}


void DIALOG_SHIM::onCommandEvent( wxCommandEvent& aEvent )
{
    if( !m_handlingUndoRedo )
        recordControlChange( static_cast<wxWindow*>( aEvent.GetEventObject() ) );

    aEvent.Skip();
}


void DIALOG_SHIM::onSpinEvent( wxSpinEvent& aEvent )
{
    if( !m_handlingUndoRedo )
        recordControlChange( static_cast<wxWindow*>( aEvent.GetEventObject() ) );

    aEvent.Skip();
}


void DIALOG_SHIM::onSpinDoubleEvent( wxSpinDoubleEvent& aEvent )
{
    if( !m_handlingUndoRedo )
        recordControlChange( static_cast<wxWindow*>( aEvent.GetEventObject() ) );

    aEvent.Skip();
}


void DIALOG_SHIM::onStyledTextChanged( wxStyledTextEvent& aEvent )
{
    if( !m_handlingUndoRedo )
        recordControlChange( static_cast<wxWindow*>( aEvent.GetEventObject() ) );

    aEvent.Skip();
}


void DIALOG_SHIM::onGridCellChanged( wxGridEvent& aEvent )
{
    if( !m_handlingUndoRedo )
        recordControlChange( static_cast<wxWindow*>( aEvent.GetEventObject() ) );

    aEvent.Skip();
}

void DIALOG_SHIM::onPropertyGridChanged( wxPropertyGridEvent& aEvent )
{
    if( !m_handlingUndoRedo )
        recordControlChange( static_cast<wxWindow*>( aEvent.GetEventObject() ) );

    aEvent.Skip();
}

void DIALOG_SHIM::onDataViewListChanged( wxDataViewEvent& aEvent )
{
    if( !m_handlingUndoRedo )
        recordControlChange( static_cast<wxWindow*>( aEvent.GetEventObject() ) );

    aEvent.Skip();
}


void DIALOG_SHIM::forgetControlHistory( wxWindow* aCtrl )
{
    auto targets = [aCtrl]( const UNDO_STEP& aStep )
    {
        return aStep.ctrl == aCtrl;
    };

    m_controlsWithPendingChanges.erase( aCtrl );
    std::erase_if( m_undoStack, targets );
    std::erase_if( m_redoStack, targets );
}


void DIALOG_SHIM::ResetControlHistory( wxWindow* aCtrl )
{
    forgetControlHistory( aCtrl );

    if( auto it = m_currentValues.find( aCtrl ); it != m_currentValues.end() )
        it->second = getControlValue( aCtrl );
}


void DIALOG_SHIM::onTrackedControlDestroyed( wxWindowDestroyEvent& aEvent )
{
    // A page can rebuild its controls, and a new one may reuse the address
    m_currentValues.erase( aEvent.GetWindow() );
    forgetControlHistory( aEvent.GetWindow() );
    aEvent.Skip();
}


wxVariant DIALOG_SHIM::getControlValue( wxWindow* aCtrl )
{
    if( wxTextCtrl* textCtrl = dynamic_cast<wxTextCtrl*>( aCtrl ) )
        return wxVariant( textCtrl->GetValue() );
    else if( wxStyledTextCtrl* scintilla = dynamic_cast<wxStyledTextCtrl*>( aCtrl ) )
        return wxVariant( scintilla->GetText() );
    else if( wxComboBox* combo = dynamic_cast<wxComboBox*>( aCtrl ) )
        return wxVariant( combo->GetValue() );
    else if( wxChoice* choice = dynamic_cast<wxChoice*>( aCtrl ) )
        return wxVariant( (long) choice->GetSelection() );
    else if( wxCheckBox* check = dynamic_cast<wxCheckBox*>( aCtrl ) )
        return wxVariant( check->GetValue() );
    else if( wxSpinCtrl* spin = dynamic_cast<wxSpinCtrl*>( aCtrl ) )
        return wxVariant( (long) spin->GetValue() );
    else if( wxSpinCtrlDouble* spinD = dynamic_cast<wxSpinCtrlDouble*>( aCtrl ) )
        return wxVariant( spinD->GetValue() );
    else if( wxRadioButton* radio = dynamic_cast<wxRadioButton*>( aCtrl ) )
        return wxVariant( radio->GetValue() );
    else if( wxRadioBox* radioBox = dynamic_cast<wxRadioBox*>( aCtrl ) )
        return wxVariant( (long) radioBox->GetSelection() );
    else if( wxGrid* grid = dynamic_cast<wxGrid*>( aCtrl ) )
    {
        // Tables with regroupable/sortable rows serialize by identity instead of row position.
        if( auto* table = dynamic_cast<WX_GRID_TABLE_BASE*>( grid->GetTable() );
            table && table->HasUndoStateSerialization() )
        {
            return wxVariant( table->SerializeUndoState() );
        }

        nlohmann::json j = nlohmann::json::array();
        int rows = grid->GetNumberRows();
        int cols = grid->GetNumberCols();

        for( int r = 0; r < rows; ++r )
        {
            nlohmann::json row = nlohmann::json::array();

            for( int c = 0; c < cols; ++c )
                row.push_back( std::string( grid->GetCellValue( r, c ).ToUTF8() ) );

            j.push_back( row );
        }

        return wxVariant( wxString( j.dump() ) );
    }
    else if( wxPropertyGrid* propGrid = dynamic_cast<wxPropertyGrid*>( aCtrl ) )
    {
        nlohmann::json j;

        for( wxPropertyGridIterator it = propGrid->GetIterator(); !it.AtEnd(); ++it )
        {
            wxPGProperty* prop = *it;
            j[ prop->GetName().ToStdString() ] = prop->GetValueAsString().ToStdString();
        }

        return wxVariant( wxString( j.dump() ) );
    }
    else if( wxCheckListBox* checkList = dynamic_cast<wxCheckListBox*>( aCtrl ) )
    {
        nlohmann::json j = nlohmann::json::array();
        unsigned int count = checkList->GetCount();

        for( unsigned int i = 0; i < count; ++i )
        {
            if( checkList->IsChecked( i ) )
                j.push_back( i );
        }

        return wxVariant( wxString( j.dump() ) );
    }
    else if( wxDataViewListCtrl* dataList = dynamic_cast<wxDataViewListCtrl*>( aCtrl ) )
    {
        nlohmann::json j = nlohmann::json::array();
        unsigned int rows = dataList->GetItemCount();
        unsigned int cols = dataList->GetColumnCount();

        for( unsigned int r = 0; r < rows; ++r )
        {
            nlohmann::json row = nlohmann::json::array();

            for( unsigned int c = 0; c < cols; ++c )
            {
                wxVariant val;
                dataList->GetValue( val, r, c );
                row.push_back( std::string( val.GetString().ToUTF8() ) );
            }

            j.push_back( row );
        }

        return wxVariant( wxString( j.dump() ) );
    }
    else
        return wxVariant();
}


void DIALOG_SHIM::setControlValue( wxWindow* aCtrl, const wxVariant& aValue )
{
    if( wxTextCtrl* textCtrl = dynamic_cast<wxTextCtrl*>( aCtrl ) )
        textCtrl->SetValue( aValue.GetString() );
    else if( wxStyledTextCtrl* scintilla = dynamic_cast<wxStyledTextCtrl*>( aCtrl ) )
        scintilla->SetText( aValue.GetString() );
    else if( wxComboBox* combo = dynamic_cast<wxComboBox*>( aCtrl ) )
        combo->SetValue( aValue.GetString() );
    else if( wxChoice* choice = dynamic_cast<wxChoice*>( aCtrl ) )
        choice->SetSelection( (int) aValue.GetLong() );
    else if( wxCheckBox* check = dynamic_cast<wxCheckBox*>( aCtrl ) )
        check->SetValue( aValue.GetBool() );
    else if( wxSpinCtrl* spin = dynamic_cast<wxSpinCtrl*>( aCtrl ) )
        spin->SetValue( (int) aValue.GetLong() );
    else if( wxSpinCtrlDouble* spinD = dynamic_cast<wxSpinCtrlDouble*>( aCtrl ) )
        spinD->SetValue( aValue.GetDouble() );
    else if( wxRadioButton* radio = dynamic_cast<wxRadioButton*>( aCtrl ) )
        radio->SetValue( aValue.GetBool() );
    else if( wxRadioBox* radioBox = dynamic_cast<wxRadioBox*>( aCtrl ) )
        radioBox->SetSelection( (int) aValue.GetLong() );
    else if( wxGrid* grid = dynamic_cast<wxGrid*>( aCtrl ) )
    {
        if( auto* table = dynamic_cast<WX_GRID_TABLE_BASE*>( grid->GetTable() );
            table && table->HasUndoStateSerialization() )
        {
            table->RestoreUndoState( aValue.GetString() );
            return;
        }

        nlohmann::json j = nlohmann::json::parse( aValue.GetString().ToStdString(), nullptr, false );

        if( j.is_array() )
        {
            int rows = std::min( (int) j.size(), grid->GetNumberRows() );

            std::vector<std::pair<int, int>> changedCells;

            for( int r = 0; r < rows; ++r )
            {
                nlohmann::json row = j[r];
                int cols = std::min( (int) row.size(), grid->GetNumberCols() );

                for( int c = 0; c < cols; ++c )
                {
                    wxString value = wxString( row[c].get<std::string>() );

                    if( grid->GetCellValue( r, c ) != value )
                    {
                        grid->SetCellValue( r, c, value );
                        changedCells.emplace_back( r, c );
                    }
                }
            }

            for( const auto& [row, col] : changedCells )
            {
                wxGridEvent evt( grid->GetId(), wxEVT_GRID_CELL_CHANGED, grid, row, col );
                evt.SetString( grid->GetCellValue( row, col ) );
                grid->GetEventHandler()->ProcessEvent( evt );
            }
        }
    }
    else if( wxPropertyGrid* propGrid = dynamic_cast<wxPropertyGrid*>( aCtrl ) )
    {
        nlohmann::json j = nlohmann::json::parse( aValue.GetString().ToStdString(), nullptr, false );

        if( j.is_object() )
        {
            for( auto it = j.begin(); it != j.end(); ++it )
                propGrid->SetPropertyValue( wxString( it.key() ), wxString( it.value().get<std::string>() ) );
        }
    }
    else if( wxCheckListBox* checkList = dynamic_cast<wxCheckListBox*>( aCtrl ) )
    {
        nlohmann::json j = nlohmann::json::parse( aValue.GetString().ToStdString(), nullptr, false );

        if( j.is_array() )
        {
            unsigned int count = checkList->GetCount();

            for( unsigned int i = 0; i < count; ++i )
                checkList->Check( i, false );

            for( auto& idx : j )
            {
                unsigned int i = idx.get<unsigned int>();

                if( i < count )
                    checkList->Check( i, true );
            }
        }
    }
    else if( wxDataViewListCtrl* dataList = dynamic_cast<wxDataViewListCtrl*>( aCtrl ) )
    {
        nlohmann::json j = nlohmann::json::parse( aValue.GetString().ToStdString(), nullptr, false );

        if( j.is_array() )
        {
            unsigned int rows = std::min( static_cast<unsigned int>( j.size() ),
                                          static_cast<unsigned int>( dataList->GetItemCount() ) );

            for( unsigned int r = 0; r < rows; ++r )
            {
                nlohmann::json row = j[r];
                unsigned int cols = std::min( (unsigned int) row.size(), dataList->GetColumnCount() );

                for( unsigned int c = 0; c < cols; ++c )
                {
                    wxVariant val( wxString( row[c].get<std::string>() ) );
                    dataList->SetValue( val, r, c );
                }
            }
        }
    }
}


void DIALOG_SHIM::doUndo()
{
    flushPendingControlChanges();

    if( m_undoStack.empty() )
        return;

    // Showing the control can change pages, which can record a step or clear the history
    unsigned id = m_undoStack.back().id;

    if( !showHistoryControl( m_undoStack.back().ctrl ) || m_undoStack.empty() || m_undoStack.back().id != id )
        return;

    m_handlingUndoRedo = true;

    while( !m_undoStack.empty() && m_undoStack.back().id == id )
    {
        UNDO_STEP step = m_undoStack.back();
        m_undoStack.pop_back();
        setControlValue( step.ctrl, step.before );
        m_currentValues[ step.ctrl ] = step.before;
        m_redoStack.push_back( step );
    }

    m_handlingUndoRedo = false;
}


void DIALOG_SHIM::doRedo()
{
    flushPendingControlChanges();

    if( m_redoStack.empty() )
        return;

    unsigned id = m_redoStack.back().id;

    if( !showHistoryControl( m_redoStack.back().ctrl ) || m_redoStack.empty() || m_redoStack.back().id != id )
        return;

    m_handlingUndoRedo = true;

    while( !m_redoStack.empty() && m_redoStack.back().id == id )
    {
        UNDO_STEP step = m_redoStack.back();
        m_redoStack.pop_back();
        setControlValue( step.ctrl, step.after );
        m_currentValues[ step.ctrl ] = step.after;
        m_undoStack.push_back( step );
    }

    m_handlingUndoRedo = false;
}


void DIALOG_SHIM::OnPaint( wxPaintEvent &event )
{
    if( m_firstPaintEvent )
    {
        KIPLATFORM::UI::FixupCancelButtonCmdKeyCollision( this );

        SelectAllInTextCtrls( GetChildren() );
        registerUndoRedoHandlers( GetChildren() );

        forceInitialFocus();

        m_firstPaintEvent = false;
    }

    event.Skip();
}


void DIALOG_SHIM::forceInitialFocus()
{
    // Skip targets that can't take focus (e.g. hidden on a notebook page) so ESC still works
    if( m_initialFocusTarget && m_initialFocusTarget->IsShownOnScreen()
            && m_initialFocusTarget->CanAcceptFocus() )
    {
        KIPLATFORM::UI::ForceFocus( m_initialFocusTarget );
    }
    else
    {
        KIPLATFORM::UI::ForceFocus( this );
    }
}


void DIALOG_SHIM::OnActivate( wxActivateEvent& aEvent )
{
    // Null FindFocus() means focus landed on a non-wx element (WM title bar, GTK tab strip)
    // where ESC never reaches OnCharHook; defer via CallAfter since GTK reports null transiently
    if( aEvent.GetActive() && !m_firstPaintEvent )
    {
        wxWeakRef<DIALOG_SHIM> self( this );

        CallAfter(
                [self]()
                {
                    DIALOG_SHIM* dlg = self;

                    if( dlg && KIPLATFORM::UI::IsWindowActive( dlg )
                            && wxWindow::FindFocus() == nullptr )
                    {
                        dlg->forceInitialFocus();
                    }
                } );
    }

    aEvent.Skip();
}


void DIALOG_SHIM::OnModify()
{
    if( !GetTitle().StartsWith( wxS( "*" ) ) )
        SetTitle( wxS( "*" ) + GetTitle() );
}


void DIALOG_SHIM::ClearModify()
{
    if( GetTitle().StartsWith( wxS( "*" ) ) )
        SetTitle( GetTitle().AfterFirst( '*' ) );
}

int DIALOG_SHIM::ShowModal()
{
    KIPLATFORM::UI::StabilizeWindowPosition( this );

    // Apple in its infinite wisdom will raise a disabled window before even passing
    // us the event, so we have no way to stop it.  Instead, we must set an order on
    // the windows so that the modal will be pushed in front of the disabled
    // window when it is raised.
    KIPLATFORM::UI::ReparentModal( this );

    // Call the base class ShowModal() method
    return wxDialog::ShowModal();
}

/*
    QuasiModal Mode Explained:

    The gtk calls in wxDialog::ShowModal() cause event routing problems if that
    modal dialog then tries to use KIWAY_PLAYER::ShowModal().  The latter shows up
    and mostly works but does not respond to the window decoration close button.
    There is no way to get around this without reversing the gtk calls temporarily.

    There are also issues with the Scintilla text editor putting up autocomplete
    popups, which appear behind the dialog window if QuasiModal is not used.

    QuasiModal mode is our own almost modal mode which disables only the parent
    of the DIALOG_SHIM, leaving other frames operable and while staying captured in the
    nested event loop.  This avoids the gtk calls and leaves event routing pure
    and sufficient to operate the KIWAY_PLAYER::ShowModal() properly.  When using
    ShowQuasiModal() you have to use EndQuasiModal() in your dialogs and not
    EndModal().  There is also IsQuasiModal() but its value can only be true
    when the nested event loop is active.  Do not mix the modal and quasi-modal
    functions.  Use one set or the other.

    You might find this behavior preferable over a pure modal mode, and it was said
    that only the Mac has this natively, but now other platforms have something
    similar.  You CAN use it anywhere for any dialog.  But you MUST use it when
    you want to use KIWAY_PLAYER::ShowModal() from a dialog event.
*/

int DIALOG_SHIM::ShowQuasiModal()
{
    NULLER raii_nuller( (void*&) m_qmodal_loop );

    // release the mouse if it's currently captured as the window having it
    // will be disabled when this dialog is shown -- but will still keep the
    // capture making it impossible to do anything in the modal dialog itself
    if( wxWindow* win = wxWindow::GetCapture() )
        win->ReleaseMouse();

    // Get the optimal parent
    wxWindow* parent = GetParentForModalDialog( GetParent(), GetWindowStyle() );

    wxASSERT_MSG( !m_qmodal_parent_disabler, wxT( "Caller using ShowQuasiModal() twice on same window?" ) );

    // quasi-modal: disable only my "optimal" parent
    m_qmodal_parent_disabler = new WINDOW_DISABLER( parent );

    // When alt-tabbing away from KiCad and back, the OS may activate the disabled parent
    // window instead of this quasi-modal dialog. Listen for that activation so we can
    // redirect focus back to the dialog, preventing the "stuck" state where the user can
    // see the disabled parent but can't reach the dialog to dismiss it.
    m_qmodal_parent = parent;
    bindParentActivate();

    // Apple in its infinite wisdom will raise a disabled window before even passing
    // us the event, so we have no way to stop it.  Instead, we must set an order on
    // the windows so that the quasi-modal will be pushed in front of the disabled
    // window when it is raised.
    KIPLATFORM::UI::ReparentModal( this );

    Show( true );

    m_qmodal_showing = true;

    wxGUIEventLoop event_loop;

    m_qmodal_loop = &event_loop;

    event_loop.Run();

    m_qmodal_showing = false;

    unbindParentActivate();

    focusParentCanvas( true );

    return GetReturnCode();
}


void DIALOG_SHIM::PrepareForModalSubDialog()
{
    if( m_qmodal_parent_disabler )
        m_qmodal_parent_disabler->SuspendForTrueModal();

    // The parent is re-enabled while a true-modal child runs, so the activation redirect must
    // stand down to avoid raising this dialog on top of that child.
    unbindParentActivate( false );
}


void DIALOG_SHIM::CleanupAfterModalSubDialog()
{
    if( m_qmodal_parent_disabler )
        m_qmodal_parent_disabler->ResumeAfterTrueModal();

    bindParentActivate();
}


void DIALOG_SHIM::EndQuasiModal( int retCode )
{
    // Hook up validator and transfer data from controls handling so quasi-modal dialogs
    // handle validation in the same way as other dialogs.
    if( ( retCode == wxID_OK ) && ( !Validate() || !TransferDataFromWindow() ) )
        return;

    SetReturnCode( retCode );

    if( !IsQuasiModal() )
    {
        wxFAIL_MSG( wxT( "Either DIALOG_SHIM::EndQuasiModal was called twice, or ShowQuasiModal wasn't called" ) );
        return;
    }

    TearDownQuasiModal();

    if( m_qmodal_loop )
    {
        if( m_qmodal_loop->IsRunning() )
            m_qmodal_loop->Exit( 0 );
        else
            m_qmodal_loop->ScheduleExit( 0 );
    }

    unbindParentActivate();

    delete m_qmodal_parent_disabler;
    m_qmodal_parent_disabler = nullptr;

    Show( false );
}


void DIALOG_SHIM::OnCloseWindow( wxCloseEvent& aEvent )
{
    wxString msg = wxString::Format( "Closing dialog %s", GetTitle() );
    APP_MONITOR::AddNavigationBreadcrumb( msg, "dialog.close" );

    SaveControlState();

    if( IsQuasiModal() )
    {
        EndQuasiModal( wxID_CANCEL );
        return;
    }

    // This is mandatory to allow wxDialogBase::OnCloseWindow() to be called.
    aEvent.Skip();
}


void DIALOG_SHIM::OnButton( wxCommandEvent& aEvent )
{
    const int id = aEvent.GetId();

    if( IsQuasiModal() )
    {
        if( id == GetAffirmativeId() )
        {
            EndQuasiModal( id );
        }
        else if( id == wxID_APPLY )
        {
            // Dialogs that provide Apply buttons should make sure data is valid before
            // allowing a transfer, as there is no other way to indicate failure
            // (i.e. the dialog can't refuse to close as it might with OK, because it
            // isn't closing anyway)
            if( Validate() )
                ignore_unused( TransferDataFromWindow() );
        }
        else if( id == wxID_CANCEL )
        {
            EndQuasiModal( wxID_CANCEL );
        }
        else // not a standard button
        {
            aEvent.Skip();
        }

        return;
    }

    // This is mandatory to allow wxDialogBase::OnButton() to be called.
    aEvent.Skip();
}


void DIALOG_SHIM::onChildSetFocus( wxFocusEvent& aEvent )
{
    // When setting focus to a text control reset the before-edit value.

    if( !m_isClosing )
    {
        if( wxTextCtrl* textCtrl = dynamic_cast<wxTextCtrl*>( aEvent.GetEventObject() ) )
            m_beforeEditValues[ textCtrl ] = textCtrl->GetValue();
        else if( wxStyledTextCtrl* scintilla = dynamic_cast<wxStyledTextCtrl*>( aEvent.GetEventObject() ) )
            m_beforeEditValues[ scintilla ] = scintilla->GetText();
    }

    aEvent.Skip();
}


void DIALOG_SHIM::onParentActivate( wxActivateEvent& aEvent )
{
    // When alt-tabbing back to KiCad, the OS may activate the disabled parent window instead
    // of the quasi-modal dialog. When that happens, raise the dialog and give it focus so the
    // user isn't stuck staring at a disabled window with no way to reach the dialog.
    if( aEvent.GetActive() && m_qmodal_showing && !m_isClosing )
    {
        Raise();
        SetFocus();
    }

    aEvent.Skip();
}


void DIALOG_SHIM::bindParentActivate()
{
    if( m_qmodal_parent && !m_qmodal_parent_activate_bound )
    {
        m_qmodal_parent->Bind( wxEVT_ACTIVATE, &DIALOG_SHIM::onParentActivate, this );
        m_qmodal_parent_activate_bound = true;
    }
}


void DIALOG_SHIM::unbindParentActivate( bool aForget )
{
    if( m_qmodal_parent && m_qmodal_parent_activate_bound )
    {
        m_qmodal_parent->Unbind( wxEVT_ACTIVATE, &DIALOG_SHIM::onParentActivate, this );
        m_qmodal_parent_activate_bound = false;
    }

    if( aForget )
        m_qmodal_parent = nullptr;
}


void DIALOG_SHIM::OnCharHook( wxKeyEvent& aEvt )
{
    int key = aEvt.GetKeyCode();
    int mods = 0;

    if( aEvt.ControlDown() )
        mods |= MD_CTRL;
    if( aEvt.ShiftDown() )
        mods |= MD_SHIFT;
    if( aEvt.AltDown() )
        mods |= MD_ALT;

    int hotkey = key | mods;

    // Check for standard undo/redo hotkeys
    if( hotkey == (MD_CTRL + 'Z') )
    {
        doUndo();
        return;
    }
    else if( hotkey == (MD_CTRL + MD_SHIFT + 'Z') || hotkey == (MD_CTRL + 'Y') )
    {
        doRedo();
        return;
    }

    if( aEvt.GetKeyCode() == 'U' && aEvt.GetModifiers() == wxMOD_CONTROL )
    {
        if( m_parentFrame )
        {
            m_parentFrame->ToggleUserUnits();
            return;
        }
    }
    // shift-return (Mac default) or Ctrl-Return (GTK) for new line input
    else if( ( aEvt.GetKeyCode() == WXK_RETURN || aEvt.GetKeyCode() == WXK_NUMPAD_ENTER ) && aEvt.ShiftDown() )
    {
        wxObject* eventSource = aEvt.GetEventObject();

        if( wxTextCtrl* textCtrl = dynamic_cast<wxTextCtrl*>( eventSource ) )
        {
            // If the text control is not multi-line, we want to close the dialog
            if( !textCtrl->IsMultiLine() )
            {
                wxPostEvent( this, wxCommandEvent( wxEVT_COMMAND_BUTTON_CLICKED, wxID_OK ) );
                return;
            }

#if defined( __WXMAC__ ) || defined( __WXMSW__ )
            wxString eol = "\r\n";
#else
            wxString eol = "\n";
#endif

            long pos = textCtrl->GetInsertionPoint();
            textCtrl->WriteText( eol );
            textCtrl->SetInsertionPoint( pos + eol.length() );
            return;
        }
        else if( wxStyledTextCtrl* scintilla = dynamic_cast<wxStyledTextCtrl*>( eventSource ) )
        {
            wxString eol = "\n";

            switch( scintilla->GetEOLMode() )
            {
            case wxSTC_EOL_CRLF: eol = "\r\n"; break;
            case wxSTC_EOL_CR:   eol = "\r";   break;
            case wxSTC_EOL_LF:   eol = "\n";   break;
            }

            long pos = scintilla->GetCurrentPos();
            scintilla->InsertText( pos, eol );
            scintilla->GotoPos( pos + eol.length() );
            return;
        }
        return;
    }
    // command-return (Mac default) or Ctrl-Return (GTK) for OK
    else if( ( aEvt.GetKeyCode() == WXK_RETURN || aEvt.GetKeyCode() == WXK_NUMPAD_ENTER ) && aEvt.ControlDown() )
    {
        wxPostEvent( this, wxCommandEvent( wxEVT_COMMAND_BUTTON_CLICKED, wxID_OK ) );
        return;
    }
    else if( aEvt.GetKeyCode() == WXK_TAB && !aEvt.ControlDown() )
    {
        wxWindow* currentWindow = wxWindow::FindFocus();
        int       currentIdx = -1;
        int       delta = aEvt.ShiftDown() ? -1 : 1;

        auto advance =
                [&]( int& idx )
                {
                    // Wrap-around modulus
                    int size = (int) m_tabOrder.size();
                    idx = ( ( idx + delta ) % size + size ) % size;
                };

        for( size_t i = 0; i < m_tabOrder.size(); ++i )
        {
            // Check for exact match or if currentWindow is a child of the control
            // (e.g., the text entry inside a wxComboBox)
            if( m_tabOrder[i] == currentWindow
                || ( currentWindow && m_tabOrder[i]->IsDescendant( currentWindow ) ) )
            {
                currentIdx = (int) i;
                break;
            }
        }

        if( currentIdx >= 0 )
        {
            advance( currentIdx );

            // Skip hidden or disabled controls
            int startIdx = currentIdx;

            while( !m_tabOrder[currentIdx]->IsShown() || !m_tabOrder[currentIdx]->IsEnabled() )
            {
                advance( currentIdx );

                if( currentIdx == startIdx )
                    break;  // Avoid infinite loop if all controls are hidden
            }

            //todo: We don't currently have non-textentry dialog boxes but this will break if
            // we add them.
#ifdef __APPLE__
            while( dynamic_cast<wxTextEntry*>( m_tabOrder[ currentIdx ] ) == nullptr )
                advance( currentIdx );
#endif

            m_tabOrder[ currentIdx ]->SetFocus();
            return;
        }
    }
    else if( aEvt.GetKeyCode() == WXK_ESCAPE )
    {
        wxObject* eventSource = aEvt.GetEventObject();

        if( wxTextCtrl* textCtrl = dynamic_cast<wxTextCtrl*>( eventSource ) )
        {
            // First escape after an edit cancels edit
            if( textCtrl->GetValue() != m_beforeEditValues[ textCtrl ] )
            {
                textCtrl->SetValue( m_beforeEditValues[ textCtrl ] );
                textCtrl->SelectAll();
                return;
            }
        }
        else if( wxStyledTextCtrl* scintilla = dynamic_cast<wxStyledTextCtrl*>( eventSource ) )
        {
            // First escape after an edit cancels edit
            if( scintilla->GetText() != m_beforeEditValues[ scintilla ] )
            {
                scintilla->SetText( m_beforeEditValues[ scintilla ] );
                scintilla->SelectAll();
                return;
            }
        }
    }

    aEvt.Skip();
}


static void recursiveDescent( wxSizer* aSizer, std::map<int, wxString>& aLabels )
{
    wxStdDialogButtonSizer* sdbSizer = dynamic_cast<wxStdDialogButtonSizer*>( aSizer );

    auto setupButton =
            [&]( wxButton* aButton )
            {
                if( aLabels.count( aButton->GetId() ) > 0 )
                {
                    aButton->SetLabel( aLabels[ aButton->GetId() ] );
                }
                else
                {
                    // wxWidgets has an uneven track record when the language is changed on
                    // the fly so we set them even when they don't appear in the label map
                    switch( aButton->GetId() )
                    {
                    case wxID_OK:           aButton->SetLabel( _( "&OK" ) );     break;
                    case wxID_CANCEL:       aButton->SetLabel( _( "&Cancel" ) ); break;
                    case wxID_YES:          aButton->SetLabel( _( "&Yes" ) );    break;
                    case wxID_NO:           aButton->SetLabel( _( "&No" ) );     break;
                    case wxID_APPLY:        aButton->SetLabel( _( "&Apply" ) );  break;
                    case wxID_SAVE:         aButton->SetLabel( _( "&Save" ) );   break;
                    case wxID_HELP:         aButton->SetLabel( _( "&Help" ) );   break;
                    case wxID_CONTEXT_HELP: aButton->SetLabel( _( "&Help" ) );   break;
                    }
                }
            };

    if( sdbSizer )
    {
        if( sdbSizer->GetAffirmativeButton() )
            setupButton( sdbSizer->GetAffirmativeButton() );

        if( sdbSizer->GetApplyButton() )
            setupButton( sdbSizer->GetApplyButton() );

        if( sdbSizer->GetNegativeButton() )
            setupButton( sdbSizer->GetNegativeButton() );

        if( sdbSizer->GetCancelButton() )
            setupButton( sdbSizer->GetCancelButton() );

        if( sdbSizer->GetHelpButton() )
            setupButton( sdbSizer->GetHelpButton() );

        sdbSizer->Layout();

        if( sdbSizer->GetAffirmativeButton() )
            sdbSizer->GetAffirmativeButton()->SetDefault();
    }

    for( wxSizerItem* item : aSizer->GetChildren() )
    {
        if( item->GetSizer() )
            recursiveDescent( item->GetSizer(), aLabels );
    }
}


void DIALOG_SHIM::SetupStandardButtons( std::map<int, wxString> aLabels )
{
    recursiveDescent( GetSizer(), aLabels );
}


void DIALOG_SHIM::EndDialogShim( int aReturnCode )
{
    if( IsQuasiModal() )
        EndQuasiModal( aReturnCode );
    else
        EndDialog( aReturnCode );       // Call the default handler for modal and mode-less dialogs.
}
