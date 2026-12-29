#pragma once

// a world space ray cast against the triangles models give to SelectionTest::TestTriangles (prop_static etc.);
// entity boxes, overlays and sprites test quads/points and are not hit

#include "selectable.h"
#include "cullable.h"
#include "scenelib.h"
#include "ibrush.h"
#include "ientity.h"
#include "eclasslib.h"
#include "string/string.h"
#include "math/aabb.h"
#include "math/frustum.h"
#include "math/line.h"
#include <algorithm>
#include <deque>

class RaySelectionTest final : public SelectionTest
{
	class Volume final : public VolumeTest
	{
		const RaySelectionTest& m_ray;
	public:
		Volume( const RaySelectionTest& ray ) : m_ray( ray ){}
		bool TestPoint( const Vector3& ) const override { return false; }
		bool TestLine( const Segment& ) const override { return true; }
		bool TestPlane( const Plane3& ) const override { return true; }
		bool TestPlane( const Plane3&, const Matrix4& ) const override { return true; }
		VolumeIntersectionValue TestAABB( const AABB& aabb ) const override {
			return m_ray.meets( aabb ) ? c_volumePartial : c_volumeOutside;
		}
		VolumeIntersectionValue TestAABB( const AABB& aabb, const Matrix4& localToWorld ) const override {
			return TestAABB( aabb_for_oriented_aabb( aabb, localToWorld ) );
		}
		bool fill() const override { return true; }
		const Matrix4& GetViewport() const override { return g_matrix4_identity; }
		const Matrix4& GetProjection() const override { return g_matrix4_identity; }
		const Matrix4& GetModelview() const override { return g_matrix4_identity; }
		const Matrix4& GetViewMatrix() const override { return g_matrix4_identity; }
		const Vector3& getViewer() const override { return m_ray.origin; }
		const Vector3& getViewDir() const override { return m_ray.dir; }
	} m_volume{ *this };
	Matrix4 m_localToWorld = g_matrix4_identity;
public:
	const Vector3 origin, dir;
	float best;	///< ray parameter of the nearest hit; starts as the reach
	Vector3 normal{ 0, 0, 1 };	///< of the hit triangle, facing the ray

	RaySelectionTest( const Vector3& origin, const Vector3& dir, float reach ) : origin( origin ), dir( dir ), best( reach ){}

	bool meets( const AABB& aabb ) const { // slab test within [0, best]
		float enter = 0, exit = best;
		for ( int i = 0; i < 3; ++i ) {
			const float lo = aabb.origin[i] - aabb.extents[i] - origin[i], hi = aabb.origin[i] + aabb.extents[i] - origin[i];
			if ( dir[i] == 0 ) {
				if ( lo > 0 || hi < 0 )
					return false;
				continue;
			}
			const float t1 = lo / dir[i], t2 = hi / dir[i];
			enter = std::max( enter, std::min( t1, t2 ) );
			exit = std::min( exit, std::max( t1, t2 ) );
		}
		return enter <= exit;
	}
	void triangle( const Vector3& a, const Vector3& b, const Vector3& c ){ // Moller-Trumbore, two sided
		const Vector3 e1 = b - a, e2 = c - a, pv = vector3_cross( dir, e2 );
		const double det = vector3_dot( e1, pv );
		if ( std::fabs( det ) < 1e-9 )
			return;
		const Vector3 tv = origin - a;
		const double u = vector3_dot( tv, pv ) / det;
		if ( u < 0 || u > 1 )
			return;
		const Vector3 qv = vector3_cross( tv, e1 );
		const double v = vector3_dot( dir, qv ) / det, t = vector3_dot( e2, qv ) / det;
		if ( v < 0 || u + v > 1 || t < 0 || t >= best )
			return;
		best = t;
		normal = vector3_normalised( vector3_cross( e1, e2 ) );
		if ( vector3_dot( normal, dir ) > 0 )
			normal = -normal;
	}

	void BeginMesh( const Matrix4& localToWorld, bool ) override { m_localToWorld = localToWorld; }
	const VolumeTest& getVolume() const override { return m_volume; }
	const Matrix4& getScreen2world() const override { return g_matrix4_identity; }
	void TestTriangles( const VertexPointer& vertices, const IndexPointer& indices, SelectionIntersection& ) override {
		for ( IndexPointer::iterator i( indices.begin() ); i != indices.end(); i += 3 )
			triangle( matrix4_transformed_point( m_localToWorld, reinterpret_cast<const Vector3&>( vertices[*i] ) ),
			          matrix4_transformed_point( m_localToWorld, reinterpret_cast<const Vector3&>( vertices[*( i + 1 )] ) ),
			          matrix4_transformed_point( m_localToWorld, reinterpret_cast<const Vector3&>( vertices[*( i + 2 )] ) ) );
	}
	void TestPoint( const Vector3&, SelectionIntersection& ) override {}
	void TestPolygon( const VertexPointer&, std::size_t, SelectionIntersection&, const PlanePoints& ) override {}
	void TestLineLoop( const VertexPointer&, std::size_t, SelectionIntersection& ) override {}
	void TestLineStrip( const VertexPointer&, std::size_t, SelectionIntersection& ) override {}
	void TestLines( const VertexPointer&, std::size_t, SelectionIntersection& ) override {}
	void TestQuads( const VertexPointer&, const IndexPointer&, SelectionIntersection& ) override {}
	void TestQuadStrip( const VertexPointer&, const IndexPointer&, SelectionIntersection& ) override {}
};

/// each ray's nearest model triangle, one walk of the scene for all of them (a ray's best: its reach, then the hit's t)
/// editor: only visible, unselected models (the editor's tools); else all of them (the game's traces)
inline void Scene_raycastModels( std::deque<RaySelectionTest>& rays, bool editor ){
	struct Walker final : scene::Graph::Walker {
		std::deque<RaySelectionTest>& rays;
		const bool editor;
		Walker( std::deque<RaySelectionTest>& rays, bool editor ) : rays( rays ), editor( editor ){}
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( editor && !path.top().get().visible() )
				return false;
			const AABB& bounds = instance.worldAABB();
			if ( Node_isBrush( path.top() ) || std::none_of( rays.begin(), rays.end(), [&]( const RaySelectionTest& ray ){ return ray.meets( bounds ); } )
			  || ( editor && ( Instance_isSelected( instance ) || ( instance.parent() != nullptr && Instance_isSelected( *instance.parent() ) ) ) ) )
				return true;
			if ( !editor && path.size() > 1 ) // the game has no editor helper models, nor an npc_maker's preview copy
				if ( const Entity* entity = Node_getEntity( path.parent() ) ) {
					const char* model = entity->getKeyValue( "model" );
					if ( string_equal_prefix_nocase( string_empty( model ) ? entity->getEntityClass().modelpath() : model, "models/editor/" )
					  || !string_empty( entity->getKeyValue( "NPCType" ) ) )
						return true;
				}
			if ( SelectionTestable* testable = Instance_getSelectionTestable( instance ) ) {
				struct : Selector {
					void pushSelectable( Selectable& ) override {}
					void popSelectable() override {}
					void addIntersection( const SelectionIntersection& ) override {}
				} selector;
				for ( RaySelectionTest& ray : rays )
					if ( ray.meets( bounds ) )
						testable->testSelect( selector, ray );
			}
			return true;
		}
	};
	GlobalSceneGraph().traverse( Walker( rays, editor ) );
}

/// nearest model triangle along origin + dir * t, t in [0, reach); returns reach when nothing is hit
inline float Scene_raycastModels( const Vector3& origin, const Vector3& dir, float reach, Vector3& normal, bool editor ){
	std::deque<RaySelectionTest> rays;
	rays.emplace_back( origin, dir, reach );
	Scene_raycastModels( rays, editor );
	normal = rays.front().normal;
	return rays.front().best;
}
