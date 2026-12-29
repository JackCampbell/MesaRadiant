/*
   Copyright (C) 1999-2006 Id Software, Inc. and contributors.
   For a list of contributors, see the accompanying CONTRIBUTORS file.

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

#include <cstddef>
#include "string/stringfwd.h"
#include "generic/callback.h"
#include "math/vectorfwd.h"
#include "math/plane.h"

enum class EBrushPrefab
{
	Cuboid,
	Prism,
	Cone,
	Sphere,
	Rock,
	Icosahedron,
};

class TextureProjection;
class ContentsFlagsValue;
class texdef_t;
namespace scene
{
class Graph;
class Node;
}
void Scene_BrushConstructPrefab( scene::Graph& graph, EBrushPrefab type, std::size_t sides, bool option, const char* shader );
class AABB;
void Scene_BrushResize_Cuboid( scene::Node*& node, const AABB& bounds );
void Brush_ConstructPlacehoderCuboid( scene::Node& node, const AABB& bounds );
void Scene_BrushSetTexdef_Selected( scene::Graph& graph, const TextureProjection& projection, bool setBasis, bool resetBasis );
void Scene_BrushSetTexdef_Component_Selected( scene::Graph& graph, const TextureProjection& projection, bool setBasis, bool resetBasis );
void Scene_BrushSetTexdef_Selected( scene::Graph& graph, const float* hShift, const float* vShift, const float* hScale, const float* vScale, const float* rotation, const float* lightmapscale );
void Scene_BrushSetTexdef_Component_Selected( scene::Graph& graph, const float* hShift, const float* vShift, const float* hScale, const float* vScale, const float* rotation, const float* lightmapscale );
void Scene_BrushGetTexdef_Selected( scene::Graph& graph, TextureProjection& projection );
bool Scene_BrushGetShaderTexdef_Selected( scene::Graph& graph, CopiedString& shader, TextureProjection& projection );
void Scene_BrushGetTexdef_Component_Selected( scene::Graph& graph, TextureProjection& projection );
void Scene_BrushSetFlags_Selected( scene::Graph& graph, const ContentsFlagsValue& flags );
void Scene_BrushSetFlags_Component_Selected( scene::Graph& graph, const ContentsFlagsValue& flags );
void Scene_BrushGetFlags_Selected( scene::Graph& graph, ContentsFlagsValue& flags );
void Scene_BrushGetFlags_Component_Selected( scene::Graph& graph, ContentsFlagsValue& flags );
void Scene_BrushShiftTexdef_Selected( scene::Graph& graph, float s, float t );
void Scene_BrushShiftTexdef_Component_Selected( scene::Graph& graph, float s, float t );
void Scene_BrushScaleTexdef_Selected( scene::Graph& graph, float s, float t );
void Scene_BrushScaleTexdef_Component_Selected( scene::Graph& graph, float s, float t );
void Scene_BrushRotateTexdef_Selected( scene::Graph& graph, float angle );
void Scene_BrushRotateTexdef_Component_Selected( scene::Graph& graph, float angle );
void Scene_BrushSetShader_Selected( scene::Graph& graph, const char* name );
void Scene_BrushSetShader_Component_Selected( scene::Graph& graph, const char* name );
void Scene_BrushGetShader_Selected( scene::Graph& graph, CopiedString& shader );
void Scene_BrushGetShader_Component_Selected( scene::Graph& graph, CopiedString& shader );
void Scene_BrushFindReplaceShader( scene::Graph& graph, const char* find, const char* replace );
void Scene_BrushFindReplaceShader_Selected( scene::Graph& graph, const char* find, const char* replace );
void Scene_BrushFindReplaceShader_Component_Selected( scene::Graph& graph, const char* find, const char* replace );
void Scene_BrushSelectByShader( scene::Graph& graph, const char* name );
void Scene_BrushSelectByShader_Component( scene::Graph& graph, const char* name );
// VMF side ids, as info_overlay / env_cubemap "sides" lists them
int Scene_nextFaceId();
void Scene_SelectFacesById( const char* ids );
CopiedString Scene_SelectedFaceIds(); // gives selected faces without an id a new one
void Scene_BrushFacesSelectByShader( scene::Graph& graph, const char* name );

void Scene_BrushProjectTexture_Selected( scene::Graph& graph, const texdef_t& texdef, const Vector3* direction );
// each selected face along its own normal (Hammer's Align to Face): the texture lies flat on it, not skewed
void Scene_BrushProjectTextureFace_Selected( scene::Graph& graph, const texdef_t& texdef, bool components );
// Valve220: the selected faces' texture axes as the VMF writes them, uaxis "[x y z shift] scale" and vaxis
void Scene_BrushSetUVMatrix_Selected( scene::Graph& graph, const float u[5], const float v[5], bool components );
void Scene_BrushProjectTexture_Component_Selected( scene::Graph& graph, const texdef_t& texdef, const Vector3* direction );
void Scene_BrushProjectTexture_Selected( scene::Graph& graph, const TextureProjection& projection, const Vector3& normal );
void Scene_BrushProjectTexture_Component_Selected( scene::Graph& graph, const TextureProjection& projection, const Vector3& normal );

void Scene_BrushFitTexture_Selected( scene::Graph& graph, float s_repeat, float t_repeat, bool only_dimension );
void Scene_BrushFitTexture_Component_Selected( scene::Graph& graph, float s_repeat, float t_repeat, bool only_dimension );

void Scene_BrushFitTextureHotspot_Selected( scene::Graph& graph, bool altGroup );
void Scene_BrushFitTextureHotspot_Component_Selected( scene::Graph& graph, bool altGroup );

void Brush_constructMenu( class QMenu* menu );
bool Scene_raycastBrushes( const Vector3& origin, const Vector3& dir, Vector3& hit, Plane3& plane, class Face** hitFace );

extern Callback<void()> g_texture_lock_status_changed;

void BrushFilters_construct();
void Brush_registerCommands();
