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

#include "panel_setup_drill_chart.h"

#include <board.h>
#include <board_design_settings.h>
#include <pcb_edit_frame.h>
#include <tool/tool_manager.h>
#include <tools/pcb_actions.h>
#include <widgets/paged_dialog.h>
#include <widgets/ui_common.h>


PANEL_SETUP_DRILL_CHART::PANEL_SETUP_DRILL_CHART( wxWindow* aParentWindow, PCB_EDIT_FRAME* aFrame ) :
        PANEL_SETUP_DRILL_CHART_BASE( aParentWindow ),
        m_frame( aFrame ),
        m_symbolSize( aFrame, m_symbolSizeLabel, m_symbolSizeCtrl, m_symbolSizeUnits ),
        m_symbolWidth( aFrame, m_symbolWidthLabel, m_symbolWidthCtrl, m_symbolWidthUnits ),
        m_platedPlus( aFrame, nullptr, m_platedPlusCtrl, m_platedTolUnits ),
        m_platedMinus( aFrame, nullptr, m_platedMinusCtrl, nullptr ),
        m_nonPlatedPlus( aFrame, nullptr, m_nonPlatedPlusCtrl, m_nonPlatedTolUnits ),
        m_nonPlatedMinus( aFrame, nullptr, m_nonPlatedMinusCtrl, nullptr )
{
    int widestMark = 0;

    for( const wxString& choice : m_markPolicyCtrl->GetStrings() )
        widestMark = std::max( widestMark, KIUI::GetTextSize( choice, m_markPolicyCtrl ).x );

    widestMark += m_markPolicyCtrl->FromDIP( 34 );
    m_markPolicyCtrl->SetMinSize( wxSize( std::max( widestMark, m_markPolicyCtrl->GetBestSize().x ), -1 ) );
}


std::array<std::pair<DRILL_GROUP_KEY, wxCheckBox*>, 8> PANEL_SETUP_DRILL_CHART::groupByBoxes()
{
    return { { { DRILL_GROUP_KEY::SIZE_GRP, m_groupBySize },
               { DRILL_GROUP_KEY::SLOT, m_groupBySlot },
               { DRILL_GROUP_KEY::PLATING, m_groupByPlating },
               { DRILL_GROUP_KEY::SPAN, m_groupBySpan },
               { DRILL_GROUP_KEY::OPERATION, m_groupByOperation },
               { DRILL_GROUP_KEY::HOLE_FUNCTION, m_groupByHoleFunction },
               { DRILL_GROUP_KEY::PROTECTION, m_groupByProtection },
               { DRILL_GROUP_KEY::POST_MACHINING, m_groupByPostMachining } } };
}


void PANEL_SETUP_DRILL_CHART::loadSettings( const BOARD_DESIGN_SETTINGS& aSettings )
{
    const DRILL_SYMBOL_PROFILE& profile = aSettings.GetDrillSymbolProfile();

    for( const auto& [key, box] : groupByBoxes() )
        box->SetValue( profile.IsGroupedBy( key ) );

    m_markPolicyCtrl->SetSelection( static_cast<int>( profile.GetMarkPolicy() ) );
    m_symbolSize.SetValue( profile.GetSymbolSize() );
    m_symbolWidth.SetValue( profile.GetSymbolWidth() );
    m_freezeAssignments->SetValue( profile.GetFreezeAssignments() );

    showTolerance( profile.GetPlatedTolerance(), m_platedPlus, m_platedMinus );
    showTolerance( profile.GetNonPlatedTolerance(), m_nonPlatedPlus, m_nonPlatedMinus );
}


void PANEL_SETUP_DRILL_CHART::showTolerance( const std::optional<DRILL_TOLERANCE>& aTol, UNIT_BINDER& aPlus,
                                             UNIT_BINDER& aMinus )
{
    // An unset class shows empty fields, since a typed zero means the same
    if( aTol )
    {
        aPlus.SetValue( aTol->m_Plus );
        aMinus.SetValue( aTol->m_Minus );
    }
    else
    {
        aPlus.SetValue( wxString() );
        aMinus.SetValue( wxString() );
    }
}


void PANEL_SETUP_DRILL_CHART::onApplyIpc6012( wxCommandEvent& aEvent )
{
    // Fills the fields only, so the board changes when the page is accepted
    DRILL_SYMBOL_PROFILE preset;
    preset.ApplyIpc6012Class2();

    showTolerance( preset.GetPlatedTolerance(), m_platedPlus, m_platedMinus );
    showTolerance( preset.GetNonPlatedTolerance(), m_nonPlatedPlus, m_nonPlatedMinus );
}


bool PANEL_SETUP_DRILL_CHART::TransferDataToWindow()
{
    loadSettings( m_frame->GetBoard()->GetDesignSettings() );

    return true;
}


bool PANEL_SETUP_DRILL_CHART::TransferDataFromWindow()
{
    BOARD_DESIGN_SETTINGS& bds = m_frame->GetBoard()->GetDesignSettings();
    DRILL_SYMBOL_PROFILE&  profile = bds.GetDrillSymbolProfile();

    for( const auto& [key, box] : groupByBoxes() )
        profile.SetGroupedBy( key, box->GetValue() );

    profile.SetMarkPolicy( static_cast<DRILL_MARK_POLICY>( m_markPolicyCtrl->GetSelection() ) );
    profile.SetSymbolSize( m_symbolSize.GetIntValue() );
    profile.SetSymbolWidth( m_symbolWidth.GetIntValue() );
    profile.SetFreezeAssignments( m_freezeAssignments->GetValue() );

    profile.SetPlatedTolerance( DRILL_TOLERANCE::FromEntry( m_platedPlus.GetIntValue(), m_platedMinus.GetIntValue() ) );
    profile.SetNonPlatedTolerance(
            DRILL_TOLERANCE::FromEntry( m_nonPlatedPlus.GetIntValue(), m_nonPlatedMinus.GetIntValue() ) );

    // Grouping drives both the chart rows and the symbols, so every cached answer keyed on
    // the profile has to be given a reason to notice

    m_frame->GetBoard()->BumpDrillModelGeneration();

    return true;
}


void PANEL_SETUP_DRILL_CHART::ImportSettingsFrom( BOARD* aBoard )
{
    loadSettings( aBoard->GetDesignSettings() );
}



void PANEL_SETUP_DRILL_CHART::onEditGroups( wxCommandEvent& aEvent )
{
    PAGED_DIALOG* dialog = PAGED_DIALOG::GetDialog( this );

    if( !dialog )
        return;

    // Through the OK button, not EndModal, so every other page still gets its
    // TransferDataFromWindow
    wxCommandEvent okEvent( wxEVT_BUTTON, wxID_OK );
    dialog->GetEventHandler()->ProcessEvent( okEvent );

    // A page that refused to validate leaves the dialog open, and the user is still editing
    if( dialog->IsShown() )
        return;

    m_frame->GetToolManager()->PostAction( PCB_ACTIONS::showDrillGroups );
}
