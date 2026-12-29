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

#include "targetable.h"

typedef std::map<CopiedString, targetables_t> targetnames_t;

const char* g_targetable_nameKey = "targetname";

targetnames_t g_targetnames;

targetables_t* getTargetables( const char* targetname ){
	if ( targetname[0] == '\0' ) {
		return 0;
	}
	return &g_targetnames[targetname];
}

//Shader* RenderableTargetingEntity::m_state;

#include "ibrush.h"
#include "scenelib.h"
#include "math/plane.h"
#include "rayselect.h"
#include <functional>

// each ray's nearest brush, displacement or model (the game's world trace), one walk of the scene for all of them
void entity_raycast( std::vector<EntityRay>& rays ){
	std::deque<RaySelectionTest> tests;
	for ( const EntityRay& ray : rays )
		tests.emplace_back( ray.origin, ray.dir, ray.distance );
	struct Walker final : scene::Graph::Walker {
		std::function<void( scene::Node&, const AABB& )> visit;
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( Node_isBrush( path.top() ) )
				visit( path.top(), instance.worldAABB() );
			return true;
		}
	} walker;
	walker.visit = [&]( scene::Node& brush, const AABB& bounds ){
		std::vector<RaySelectionTest*> near;
		for ( RaySelectionTest& test : tests )
			if ( test.meets( bounds ) )
				near.push_back( &test );
		if ( near.empty() )
			return;
		std::vector<Vector3> tris; // a displacement brush is solid only on its displaced face
		std::vector<Plane3> planes;
		GlobalBrushCreator().Brush_forEachFace( brush, makeCallback( [&]( const _QERFaceData& face ){
			planes.push_back( plane3_for_points( Vector3( face.m_p0 ), Vector3( face.m_p1 ), Vector3( face.m_p2 ) ) );
		} ) );
		for ( std::size_t i = 0; i < planes.size(); ++i )
			GlobalBrushCreator().Brush_faceDisplacement( brush, i, tris );
		for ( RaySelectionTest* test : near ) {
			if ( !tris.empty() ) {
				for ( std::size_t i = 0; i + 2 < tris.size(); i += 3 )
					test->triangle( tris[i], tris[i + 1], tris[i + 2] );
				continue;
			}
			float enter = 0, exit = test->best; // along the ray, inside every face's plane
			Vector3 normal = -test->dir;        // starting inside: the way it came
			bool hit = true;
			for ( const Plane3& plane : planes ) {
				const float distance = plane3_distance_to_point( plane, test->origin ), facing = vector3_dot( plane.normal(), test->dir );
				if ( facing == 0 )
					hit &= distance <= 0;
				else if ( const float t = -distance / facing; facing > 0 )
					exit = std::min( exit, t );
				else if ( t > enter ) // entering
					enter = t, normal = plane.normal();
			}
			if ( hit && enter <= exit && enter < test->best )
				test->best = enter, test->normal = normal;
		}
	};
	GlobalSceneGraph().traverse( walker );
	Scene_raycastModels( tests, false );
	for ( std::size_t i = 0; i < rays.size(); ++i ) {
		rays[i].hit = tests[i].best < rays[i].distance;
		rays[i].distance = tests[i].best, rays[i].normal = tests[i].normal;
	}
}

// the top of the brushes, displacements and models straight below, within reach (env_fire's trace down); the origin when there is none
Vector3 entity_dropToFloor( const Vector3& origin, float reach, bool* found ){
	std::vector<EntityRay> rays{ { origin, Vector3( 0, 0, -1 ), reach } };
	entity_raycast( rays );
	if ( found != nullptr )
		*found = rays[0].hit;
	return origin - Vector3( 0, 0, rays[0].hit ? rays[0].distance : 0 );
}
