/*
   Copyright (C) 2001-2006, William Joseph.
   All Rights Reserved.

   This file is part of GtkRadiant.

   GtkRadiant is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2 of the License, or
   (at your option) any later version.

   GtkRadiant is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with GtkRadiant; if not, write to the Free Software
   Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 */

#pragma once

#include "math/vector.h"

void ShaderCache_setBumpEnabled( bool enabled );
void ShaderCache_extensionsInitialised();
// tools/toolsskybox shaders rebuilt: after the sky they draw changed
void ShaderCache_refreshSky();
// Source's fog over the next renders (the 3D view's env_fog_controller preview): linear from start to end, no denser than
// maxDensity, full past farZ (0: no far plane); enabled false turns it off
void ShaderCache_setFog( bool enabled, const Vector3& colour = Vector3( 0, 0, 0 ), float start = 0, float end = 0, float maxDensity = 1, float farZ = 0 );
