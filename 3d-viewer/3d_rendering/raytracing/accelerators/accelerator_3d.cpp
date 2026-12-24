/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2015-2016 Mario Luzeiro <mrluzeiro@ua.pt>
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

/**
 * @file accelerator_3d.cpp
 */

#include "accelerator_3d.h"
#include "../../../3d_math.h"


ACCELERATOR_3D::ACCELERATOR_3D()
{
    m_bbox.Reset();
}


ACCELERATOR_3D::~ACCELERATOR_3D()
{
}


bool ACCELERATOR_3D::IntersectRefracted( RAY& aRay, HITINFO& aHitInfo, float aSurfaceOffset,
                                         float& aInsideLength ) const
{
    constexpr int MAX_INTERNAL_HITS = 8;

    aInsideLength = 0.0f;

    for( int i = 0;; ++i )
    {
        aHitInfo.m_tHit = std::numeric_limits<float>::infinity();

        if( !aRay.m_InsideMaterial )
            return Intersect( aRay, aHitInfo );

        if( i == MAX_INTERNAL_HITS || !Intersect( aRay, aHitInfo ) )
            return false;

        const SFVEC3F& normal = aHitInfo.m_HitNormal;

        aInsideLength += aHitInfo.m_tHit;

        if( aHitInfo.pHitObject->GetMaterial() != aRay.m_InsideMaterial || glm::dot( aRay.m_Dir, normal ) <= 0.0f )
            return true;

        SFVEC3F    dir;
        const bool leaves = Refract( aRay.m_Dir, -normal, 1.0f / AIR_OVER_GLASS_INDEX, dir );

        // Past the critical angle the ray stays inside
        if( !leaves )
            dir = glm::reflect( aRay.m_Dir, normal );

        aRay.Init( aHitInfo.m_HitPoint + dir * aSurfaceOffset, dir, leaves ? nullptr : aRay.m_InsideMaterial );
    }
}
