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
 * STEP models for the simple solids a board file can describe in place of a model of its own.
 *
 * Importers meet bodies that KiCad cannot draw any other way, a sphere for instance. Lengths
 * and outlines arrive in KiCad internal units and board coordinates; the conversion to
 * millimetres and the flip of the y axis that model space wants happen here.
 */

/**
 * Build a model of an outline pushed straight up.
 *
 * @param aOutline outline of the body with any holes it has, around the body's own origin.
 * @param aBottomZ where the body starts, measured from the board.
 * @param aTopZ where the body ends.
 * @param aColor surface colour of the body.
 * @param aStepData receives the STEP file contents.
 * @param aError receives what the geometry kernel said, when it is the kernel that refused.
 * @return true when a model was built.
 */
bool BuildExtrudedStepModel( const SHAPE_POLY_SET& aOutline, int aBottomZ, int aTopZ, const KIGFX::COLOR4D& aColor,
                             std::vector<char>& aStepData, wxString* aError = nullptr );

/**
 * Build a model of a cylinder standing on its base.
 *
 * @see BuildExtrudedStepModel for the shared parameters.
 */
bool BuildCylinderStepModel( int aRadius, int aBottomZ, int aTopZ, const KIGFX::COLOR4D& aColor,
                             std::vector<char>& aStepData, wxString* aError = nullptr );

/**
 * Build a model of a sphere, centred @p aCentreZ above the board.
 *
 * @see BuildExtrudedStepModel for the shared parameters.
 */
bool BuildSphereStepModel( int aRadius, int aCentreZ, const KIGFX::COLOR4D& aColor, std::vector<char>& aStepData,
                           wxString* aError = nullptr );
