/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2013-2016 CERN
 * @author Tomasz Wlostowski <tomasz.wlostowski@cern.ch>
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

#include <set>

#include <layer_ids.h>
#include <view/view.h>
#include <board_item.h>

class PCB_DISPLAY_OPTIONS;

namespace KIGFX {

class PCB_VIEW : public VIEW
{
public:
    PCB_VIEW();
    virtual ~PCB_VIEW();

    /// @copydoc VIEW::Add()
    virtual void Add( VIEW_ITEM* aItem, int aDrawPriority = -1 ) override;

    /// @copydoc VIEW::Remove()
    virtual void Remove( VIEW_ITEM* aItem ) override;

    /// @copydoc VIEW::Update()
    virtual void Update( const VIEW_ITEM* aItem, int aUpdateFlags ) const override;

    virtual void Update( const VIEW_ITEM* aItem ) const override;

    /**
     * Return true for items that take a view layer per enabled copper layer when they are added.
     * They need KIGFX::LAYERS after the enabled layers change.
     */
    static bool DependsOnEnabledLayers( const VIEW_ITEM* aItem );

    /**
     * Sets the KIGFX::REPAINT on all items matching \a aTypes which intersect \a aStaleAreas.
     */
    void UpdateCollidingItems( const std::vector<BOX2I>& aStaleAreas,
                               std::initializer_list<KICAD_T> aTypes );

    void UpdateDisplayOptions( const PCB_DISPLAY_OPTIONS& aOptions );

    /**
     * Recolor \a aLayer and every view layer whose items take their color from it.
     */
    void UpdateBoardLayerColor( int aLayer );

    /**
     * Recolor items after the net highlight in the render settings changed. A canvas that fades
     * layers dims the items a highlight leaves out by itself, so only the nets entering or leaving
     * the highlight and the layers the canvas does not fade need new colors. Nothing is recolored
     * when the highlight did not change.
     *
     * @param aWasEnabled is whether the highlight was on before the change.
     * @param aWasNetcodes are the nets highlighted before the change.
     * @return true if every item was recolored.
     */
    bool UpdateNetHighlightColors( bool aWasEnabled, const std::set<int>& aWasNetcodes );
};

}
