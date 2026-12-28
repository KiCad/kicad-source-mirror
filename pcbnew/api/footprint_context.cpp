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

#include <api/footprint_context.h>

#include <footprint.h>
#include <footprint_edit_frame.h>
#include <footprint_library_adapter.h>
#include <project_pcb.h>
#include <widgets/mdw_member_index.h>


class FOOTPRINT_EDIT_FRAME_CONTEXT : public FOOTPRINT_CONTEXT
{
public:
    explicit FOOTPRINT_EDIT_FRAME_CONTEXT( FOOTPRINT_EDIT_FRAME* aFrame ) :
            m_frame( aFrame )
    {
    }

    BOARD* GetBoard() const override
    {
        return m_frame->GetBoard();
    }

    PROJECT& Prj() const override
    {
        return m_frame->Prj();
    }

    TOOL_MANAGER* GetToolManager() const override
    {
        return m_frame->GetToolManager();
    }

    KIWAY* GetKiway() const override
    {
        return &m_frame->Kiway();
    }

    bool CanAcceptApiCommands() const override
    {
        return m_frame->CanAcceptApiCommands();
    }

    LIB_ID GetLoadedFPID() const override
    {
        return m_frame->GetLoadedFPID();
    }

    bool IsContentModified() const override
    {
        return m_frame->IsContentModified();
    }

    void SetContentModified( bool aModified = true ) override
    {
        if( aModified )
        {
            if( m_frame->GetScreen() )
                m_frame->GetScreen()->SetContentModified( true );
        }
        else
        {
            m_frame->ClearModify();
        }
    }

    bool SaveFootprint( FOOTPRINT* aFootprint ) override
    {
        MDW_SILENT_SAVE silent;
        return m_frame->SaveFootprint( aFootprint );
    }

    bool SaveFootprintInLibrary( FOOTPRINT* aFootprint, const wxString& aLibraryName,
                                 bool aOverwrite = true ) override
    {
        if( !aOverwrite )
        {
            PROJECT* project = &m_frame->Prj();
            FOOTPRINT_LIBRARY_ADAPTER* adapter = PROJECT_PCB::FootprintLibAdapter( project );

            if( adapter->FootprintExists( aLibraryName,
                                          aFootprint->GetFPID().GetUniStringLibItemName() ) )
            {
                return false;
            }
        }

        MDW_SILENT_SAVE silent;
        return m_frame->SaveFootprintInLibrary( aFootprint, aLibraryName );
    }

private:
    FOOTPRINT_EDIT_FRAME* m_frame;
};


std::shared_ptr<FOOTPRINT_CONTEXT> CreateFootprintFrameContext( FOOTPRINT_EDIT_FRAME* aFrame )
{
    return std::make_shared<FOOTPRINT_EDIT_FRAME_CONTEXT>( aFrame );
}
