/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2019 CERN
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

#ifndef PICKER_TOOL_H
#define PICKER_TOOL_H

#include <optional>
#include <gal/cursors.h>
#include <math/vector2d.h>
#include <tool/tool_interactive.h>

class EDA_DRAW_FRAME;


class PICKER_TOOL_BASE
{
public:
    /// Event handler types.
    typedef std::function<bool(const VECTOR2D&)> CLICK_HANDLER;
    typedef std::function<void(const VECTOR2D&)> MOTION_HANDLER;
    typedef std::function<void(void)> CANCEL_HANDLER;
    typedef std::function<void(const int&)> FINALIZE_HANDLER;

    /// Called once a rubber-band drag has left its result in the selection.
    typedef std::function<bool(void)> AREA_HANDLER;

    enum pickerEndState
    {
        WAIT_CANCEL,
        CLICK_CANCEL,
        END_ACTIVATE,
        EVT_CANCEL,
        EXCEPTION_CANCEL
    };

    PICKER_TOOL_BASE() :
            m_frame( nullptr ),
            m_snap( false ),
            m_modifiers( 0 )
    {
        reset();
    }

    virtual ~PICKER_TOOL_BASE() = default;

    inline void SetCursor( KICURSOR aCursor ) { m_cursor = aCursor; }

    inline void SetSnapping( bool aSnap ) { m_snap = aSnap; }

    void ClearHandlers()
    {
        m_clickHandler.reset();
        m_motionHandler.reset();
        m_areaHandler.reset();
        m_cancelHandler.reset();
        m_finalizeHandler.reset();
    }

    /**
     * Set a handler for mouse click event.
     *
     * The handler may decide to receive further click by returning true.
     */
    inline void SetClickHandler( CLICK_HANDLER aHandler )
    {
        wxASSERT( !m_clickHandler );
        m_clickHandler = aHandler;
    }

    /**
     * Set a handler for mouse motion.
     *
     * This is used for roll-over highlighting.
     */
    inline void SetMotionHandler( MOTION_HANDLER aHandler )
    {
        wxASSERT( !m_motionHandler );
        m_motionHandler = aHandler;
    }

    /**
     * Set a handler for a rubber-band drag.  The picker otherwise swallows it.
     *
     * The drag runs the selection tool's own area loop, so the selection already holds what the
     * box caught.  Return true to stay armed, as with the click handler.
     */
    inline void SetAreaHandler( AREA_HANDLER aHandler )
    {
        wxASSERT( !m_areaHandler );
        m_areaHandler = aHandler;
    }

    /**
     * Set a handler for cancel events (ESC or context-menu Cancel).
     */
    inline void SetCancelHandler( CANCEL_HANDLER aHandler )
    {
        wxASSERT( !m_cancelHandler );
        m_cancelHandler = aHandler;
    }

    /**
     * Set a handler for the finalize event.
     *
     * Takes the state of the exit from the main loop.
     */
    inline void SetFinalizeHandler( FINALIZE_HANDLER aHandler )
    {
        wxASSERT( !m_finalizeHandler );
        m_finalizeHandler = aHandler;
    }

    int CurrentModifiers() const { return m_modifiers; }

protected:
    /// Reinitializes tool to its initial state.
    virtual void reset();

    EDA_DRAW_FRAME* m_frame;
    KICURSOR        m_cursor;
    bool            m_snap;
    int             m_modifiers;

    std::optional<CLICK_HANDLER>    m_clickHandler;
    std::optional<MOTION_HANDLER>   m_motionHandler;
    std::optional<AREA_HANDLER>     m_areaHandler;
    std::optional<CANCEL_HANDLER>   m_cancelHandler;
    std::optional<FINALIZE_HANDLER> m_finalizeHandler;

    std::optional<VECTOR2D>         m_picked;
};


class PICKER_TOOL : public TOOL_INTERACTIVE, public PICKER_TOOL_BASE
{
public:
    PICKER_TOOL();

    PICKER_TOOL( const std::string& aName );

    virtual ~PICKER_TOOL() = default;

    /// @copydoc TOOL_INTERACTIVE::Init()
    bool Init() override;

    /// @copydoc TOOL_INTERACTIVE::Reset()
    void Reset( RESET_REASON aReason ) override { }

    /**
     * Pick where the left button went down, even if the pointer moves far enough to start a drag.
     *
     * Without this a drag is ignored.
     */
    void SetPickAtPress( bool aPickAtPress ) { m_pickAtPress = aPickAtPress; }

    /// Main event loop.
    int Main( const TOOL_EVENT& aEvent );

protected:
    /// @copydoc PICKER_TOOL_BASE::reset()
    void reset() override;

    /// Applies the requested VIEW_CONTROLS settings.
    void setControls();

    /// @copydoc TOOL_INTERACTIVE::setTransitions();
    void setTransitions() override;

    bool m_pickAtPress = false;
};

#endif /* PICKER_TOOL_H */
