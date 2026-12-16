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

#pragma once

#include <vector>

#include <gal/color4d.h>
#include <geometry/shape_poly_set.h>
#include <wx/string.h>

/**
 * @file
 * STEP models for the solids a board file can describe in place of a model of its own.
 *
 * Importers meet bodies KiCad cannot draw any other way, a sphere for instance, and components
 * built from several solids at once. Lengths and outlines arrive in KiCad internal units and
 * board coordinates; the conversion to millimetres and the flip of the y axis that model space
 * wants happen here.
 */
struct STEP_SOLID
{
    enum class KIND
    {
        EXTRUSION,
        CYLINDER,
        SPHERE
    };

    KIND kind = KIND::EXTRUSION;

    /// Outline of an extrusion with any holes it has, around the model's own origin.
    SHAPE_POLY_SET outline;

    /// Where the solid sits, around the model's own origin. A cylinder stands on it, a sphere is
    /// centred over it, and an extrusion is anchored at it with its outline already moved there.
    VECTOR2I centre;

    /// Radius of a cylinder or a sphere.
    int radius = 0;

    /// Where the solid starts and ends above the board. A sphere is centred between them.
    int bottomZ = 0;
    int topZ = 0;

    /// How far the solid is tilted out of the board plane, in degrees, applied about x and then
    /// about y. There is no angle about z: an outline is given already turned, and a cylinder or
    /// a sphere does not notice one.
    double tiltX = 0.0;
    double tiltY = 0.0;

    /// The height the tilt turns about, over #centre. The caller decides what a solid is anchored
    /// at; a body of a board file is usually anchored where it meets the board.
    int tiltAnchorZ = 0;

    KIGFX::COLOR4D color = KIGFX::COLOR4D::UNSPECIFIED;

    /// Whether the solid stands out of the board plane, which is what gives it a tilt to apply.
    bool IsTilted() const { return tiltX != 0.0 || tiltY != 0.0; }
};


/**
 * Build a model of the solids a component is made of.
 *
 * Solids that touch are fused, so a component arrives as one body rather than as a pile of
 * parts, and each fused group keeps the colour of its largest member.
 *
 * @param aSolids the solids, in the coordinates the model is placed by.
 * @param aStepData receives the STEP file contents.
 * @param aError receives what the geometry kernel said, when it is the kernel that refused.
 * @return true when a model was built.
 */
bool BuildStepModel( const std::vector<STEP_SOLID>& aSolids, std::vector<char>& aStepData, wxString* aError = nullptr );
