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

///\file
///\brief Represents any entity which has a fixed size specified in its entity-definition and displays a model (e.g. ammo_bfg).
///
/// This entity displays the model specified in its entity-definition.
/// The "origin" and "angle" keys directly control the entity's local-to-parent transform.
/// The "rotation" key directly controls the entity's local-to-parent transform for Doom3 only.

#include "eclassmodel.h"
#include "curve.h"

#include "cullable.h"
#include "renderable.h"
#include "editable.h"

#include "selectionlib.h"
#include "instancelib.h"
#include "transformlib.h"
#include "traverselib.h"
#include "entitylib.h"
#include "render.h"
#include "eclasslib.h"
#include "pivot.h"

#include "targetable.h"
#include "origin.h"
#include "angles.h"
#include "rotation.h"
#include "model.h"
#include "filters.h"
#include "namedentity.h"
#include "keyobservers.h"
#include "namekeys.h"
#include "modelskinkey.h"

#include "entity.h"
#include "ibrush.h"
#include "ishaders.h"
#include "iscenegraph.h"
#include "iundo.h"
#include "iselection.h"
#include "texturelib.h"
#include "math/plane.h"

#include "materialsurface.h"
#include "charactermanifest.h"
#include "ieclass.h"

// an FGD class by name, without adding unknown ones
inline const EntityClass* EntityClass_find( const char* name ){
	class Finder : public EntityClassVisitor
	{
		const char* m_name;
	public:
		const EntityClass* m_found = nullptr;
		Finder( const char* name ) : m_name( name ){
		}
		void visit( EntityClass* eclass ) override {
			if ( m_found == nullptr && string_equal_nocase( eclass->name(), m_name ) )
				m_found = eclass;
		}
	} finder( name );
	if ( !string_empty( name ) )
		GlobalEntityClassManager().forEach( finder );
	return finder.m_found;
}
#include <functional>
#include <set>
#include <sstream>

// the brush face whose plane is nearest to a point, among brushes the point is inside of or on (within reach)
struct NearestFace
{
	bool found = false;
	Plane3 plane;
	scene::Node* brush = nullptr;
	std::size_t index = 0;     // in brush face order
	std::vector<int> ids;      // the brush's face ids, to give the face one if it has none
};
// the map (or instance map) a path is in: its nearest root
inline const scene::Node* path_root( const scene::Path& path ){
	for ( auto i = path.end(); i != path.begin(); ) {
		--i;
		if ( i->get().isRoot() )
			return &i->get();
	}
	return nullptr;
}
// each brush of root's map whose bounds meet area, in that map's own coordinates, once: an instance's overlays and
// decals lie on its own brushes, in its coordinates, however many func_instances show it
inline void forEachBrushNear( const scene::Node* root, const AABB& area, const std::function<void( scene::Node& )>& visit ){
	struct Walker final : scene::Graph::Walker {
		const scene::Node* root;
		const AABB& area;
		const std::function<void( scene::Node& )>& visit;
		mutable std::set<const scene::Node*> seen;
		Walker( const scene::Node* root, const AABB& area, const std::function<void( scene::Node& )>& visit ) : root( root ), area( area ), visit( visit ){}
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( !Node_isBrush( path.top() ) )
				return true;
			if ( path_root( path ) == root && seen.insert( &path.top().get() ).second )
				if ( const Bounded* bounded = Instance_getBounded( instance ); bounded != nullptr && aabb_intersects_aabb( bounded->localAABB(), area ) )
					visit( path.top() );
			return false;
		}
	};
	GlobalSceneGraph().traverse( Walker( root, area, visit ) );
}
inline NearestFace nearestFace( const scene::Node* root, const Vector3& origin, float reach ){
	NearestFace result;
	float best = reach;
	const AABB area( AABB( origin, Vector3( reach, reach, reach ) ) );
	const auto visit = [&]( scene::Node& brush ){
		std::vector<Plane3> planes;
		std::vector<int> ids;
		const auto addPlane = [&]( const _QERFaceData& face ){
			planes.push_back( plane3_for_points( Vector3( face.m_p0 ), Vector3( face.m_p1 ), Vector3( face.m_p2 ) ) );
			ids.push_back( face.id );
		};
		GlobalBrushCreator().Brush_forEachFace( brush, makeCallback( addPlane ) );
		for ( std::size_t i = 0; i < planes.size(); ++i ) {
			const Plane3& plane = planes[i];
			const float distance = plane3_distance_to_point( plane, origin );
			if ( std::fabs( distance ) >= best )
				continue;
			// over the face: not beyond any other face of the brush
			if ( std::all_of( planes.begin(), planes.end(), [&]( const Plane3& other ){
				return &other == &plane || plane3_distance_to_point( other, origin ) < 1;
			} ) ) {
				best = std::fabs( distance );
				result = NearestFace{ true, plane, &brush, i, ids };
			}
		}
	};
	forEachBrushNear( root, area, visit );
	return result;
}
// infodecal: its "texture" material on every brush face within 4 units of it, clipped to the face, as the engine
// places static decals (so it wraps corners); tool faces (nodraw, trigger, clip...) are not drawn in game and skipped
// Refitted when brushes near it change (see Fitted). Faces hidden by touching brushes get it too, unseen inside them:
// Hammer's CMapDecal::CanDecalSolid does the same (vbsp drops such faces, so the game never draws it there)
class DecalSurface
{
	mutable MaterialSurface m_surface;
	mutable bool m_dirty = true;
	mutable bool m_justPlaced = false;
public:
	const scene::Node* root = nullptr; // the map it is in
	DecalSurface(){
		m_surface.m_onFace = true;
	}
	void textureChanged( const char* value ){
		m_surface.materialChanged( value );
		m_dirty = true;
	}
	typedef MemberCaller<DecalSurface, void(const char*), &DecalSurface::textureChanged> TextureChangedCaller;
	void moved(){
		m_dirty = true;
	}
	void place( const Vector3& origin ) const {
		m_dirty = false;
		m_surface.m_polygons.clear();
		Shader* shader = m_surface.shader();
		if ( shader == nullptr )
			return;
		const qtexture_t& texture = shader->getTexture();
		IShader* material = GlobalShaderSystem().getShaderForName( m_surface.name() );
		const float scale = material != nullptr ? material->getDecalScale() : 1;
		float rect[4] = { 0, 0, float( texture.width ), float( texture.height ) }; // Subrect: a piece of the texture
		if ( material != nullptr ) {
			material->getSubrect( rect );
			material->DecRef();
		}
		const float width = rect[2] * scale * 0.5f, height = rect[3] * scale * 0.5f;
		const auto sheetUV = [&]( float u, float v ){
			return texture.width > 0 && texture.height > 0
			       ? Vector2( ( rect[0] + u * rect[2] ) / texture.width, ( rect[1] + v * rect[3] ) / texture.height )
			       : Vector2( u, v );
		};
		const float reach = std::max( width, height ) * 1.5f + 4; // covers the decal's corners

		const AABB area( AABB( origin, Vector3( reach, reach, reach ) ) );
		const auto visit = [&]( scene::Node& brush ){
			std::vector<Plane3> planes;
			std::vector<bool> tool;
			const auto addPlane = [&]( const _QERFaceData& face ){
				planes.push_back( plane3_for_points( Vector3( face.m_p0 ), Vector3( face.m_p1 ), Vector3( face.m_p2 ) ) );
				tool.push_back( string_equal_nocase_n( face.m_shader, "materials/tools/", 16 ) );
			};
			GlobalBrushCreator().Brush_forEachFace( brush, makeCallback( addPlane ) );
			for ( std::size_t i = 0; i < planes.size(); ++i ) {
				const float distance = plane3_distance_to_point( planes[i], origin );
				if ( tool[i] || std::fabs( distance ) >= 4 )
					continue;
				const Vector3 normal = planes[i].normal();
				Vector3 s, t;
				faceAxes( normal, s, t );
				s *= width;
				t *= height;
				const Vector3 centre = origin - normal * ( distance - 0.1f ); // just off the face
				// top-left, top-right, bottom-right, bottom-left
				std::vector<Vector3> points{ centre - s - t, centre + s - t, centre + s + t, centre - s + t };
				for ( std::size_t j = 0; j < planes.size() && points.size() > 2; ++j )
					if ( j != i )
						points = polygon_clipped( points, planes[j] );
				if ( points.size() < 3 )
					continue;
				MaterialSurface::Polygon& polygon = m_surface.m_polygons.emplace_back();
				polygon.normal = normal;
				for ( const Vector3& point : points ) {
					polygon.uvs.push_back( sheetUV( 0.5f + vector3_dot( point - centre, s ) / ( 2 * vector3_length_squared( s ) ),
					                                0.5f + vector3_dot( point - centre, t ) / ( 2 * vector3_length_squared( t ) ) ) );
				}
				polygon.points = std::move( points );
			}
		};
		forEachBrushNear( root, area, visit );
		m_justPlaced = true;
	}
	bool takeJustPlaced() const {
		return std::exchange( m_justPlaced, false );
	}
	// where it is drawn, so it is not culled while its origin is off screen
	void extendBounds( AABB& bounds, const Vector3& origin ) const {
		for ( const MaterialSurface::Polygon& polygon : m_surface.m_polygons )
			for ( const Vector3& point : polygon.points )
				aabb_extend_by_point_safe( bounds, point - origin );
	}
	void render( Renderer& renderer, const Vector3& origin, const Matrix4& rootTransform ) const {
		if ( m_dirty )
			place( origin );
		m_surface.draw( renderer, rootTransform );
	}
};

// the weights of a, b, c giving p (2D)
inline Vector3 barycentric( const Vector2& p, const Vector2& a, const Vector2& b, const Vector2& c ){
	const float area = ( b.x() - a.x() ) * ( c.y() - a.y() ) - ( c.x() - a.x() ) * ( b.y() - a.y() );
	if ( std::fabs( area ) < 1e-6f )
		return Vector3( 1, 0, 0 );
	const float wb = ( ( p.x() - a.x() ) * ( c.y() - a.y() ) - ( c.x() - a.x() ) * ( p.y() - a.y() ) ) / area;
	const float wc = ( ( b.x() - a.x() ) * ( p.y() - a.y() ) - ( p.x() - a.x() ) * ( b.y() - a.y() ) ) / area;
	return Vector3( 1 - wb - wc, wb, wc );
}

// info_overlay: vbsp's quad, BasisOrigin + uvN.x * BasisU + uvN.y * BasisV, textured StartU..EndU / StartV..EndV,
// projected along BasisNormal onto its "sides" faces and clipped to them, a displacement's onto its terrain, as vbsp does;
// while moved or vertex-edited (and when no side is found) the plain quad is drawn.
// Moving or rotating the entity moves the Basis keys along, as Hammer does
// Refitted when brushes near it change (see Fitted)
class OverlaySurface
{
	const EntityKeyValues& m_entity;
public:
	const scene::Node* root = nullptr; // the map it is in
private:
	mutable MaterialSurface m_surface;
	mutable bool m_dirty = true;
	mutable bool m_valid = false;
	mutable Vector3 m_basis[4]; // origin, u, v, normal as the keys have them
	mutable Vector3 m_keyCorners[4]; // the quad the keys describe
	mutable Vector2 m_uv[4];
	mutable int m_cornerKey[4]; // uvN key of each corner
	mutable Vector3 m_editCorners[4]; // corners being dragged in vertex mode
	mutable bool m_editing = false;
	mutable Vector3 m_corners[4]; // drawn: the key (or dragged) corners moved by the current transform
	enum class Projection { Unknown, Projected, Quad };
	mutable Projection m_projection = Projection::Unknown;
	mutable bool m_justProjected = false; // projected since the bounds were last given: they must be asked again

	Vector3 vectorKey( const char* key ) const {
		Vector3 v( 0, 0, 0 );
		string_parse_vector3( m_entity.getKeyValue( key ), v );
		return v;
	}
	float floatKey( const char* key, float fallback ) const {
		float f = fallback;
		string_parse_float( m_entity.getKeyValue( key ), f );
		return f;
	}
	void read() const {
		m_dirty = false;
		m_basis[0] = vectorKey( "BasisOrigin" );
		m_basis[1] = vectorKey( "BasisU" );
		m_basis[2] = vectorKey( "BasisV" );
		m_basis[3] = vectorKey( "BasisNormal" );
		const float u0 = floatKey( "StartU", 0 ), u1 = floatKey( "EndU", 1 );
		const float v0 = floatKey( "StartV", 0 ), v1 = floatKey( "EndV", 1 );
		const Vector2 uv[4] = { { u0, v0 }, { u0, v1 }, { u1, v1 }, { u1, v0 } };
		// uv0..uv3 go clockwise seen from the front when BasisU x BasisV = BasisNormal; else draw them backwards
		const bool mirrored = vector3_dot( vector3_cross( m_basis[1], m_basis[2] ), m_basis[3] ) < 0;
		for ( int i = 0; i < 4; ++i ) {
			const int k = mirrored ? 3 - i : i;
			const Vector3 point = vectorKey( StringStream<8>( "uv", k ) );
			m_keyCorners[i] = m_basis[0] + m_basis[1] * point.x() + m_basis[2] * point.y() + m_basis[3] * 0.1f; // just off the face
			m_uv[i] = uv[k];
			m_cornerKey[i] = k;
		}
		m_valid = vector3_length_squared( m_basis[3] ) > 0;
		m_projection = Projection::Unknown;
	}
	Vector2 basis2d( const Vector3& point ) const {
		return Vector2( vector3_dot( point - m_basis[0], m_basis[1] ), vector3_dot( point - m_basis[0], m_basis[2] ) );
	}
	// fills m_surface with the quad on the "sides" faces; false when none of them is found
	bool project() const {
		std::set<int> sides;
		{
			std::istringstream stream( m_entity.getKeyValue( "sides" ) );
			for ( int id; stream >> id; )
				sides.insert( id );
		}
		if ( sides.empty() )
			return false;
		const Vector3 normal = vector3_normalised( m_basis[3] );
		// the quad's two triangles, in the basis plane: 2D points and texture coordinates
		Vector2 quad[4];
		for ( int i = 0; i < 4; ++i )
			quad[i] = basis2d( m_keyCorners[i] );
		const int triangles[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
		AABB bounds;
		for ( const Vector3& corner : m_keyCorners )
			aabb_extend_by_point_safe( bounds, corner );
		bounds.extents += Vector3( 512, 512, 512 ); // a displacement's base face may lie far from its terrain

		std::vector<MaterialSurface::Polygon> polygons;
		const auto addPolygon = [&]( std::vector<Vector3>&& points, const Vector3& faceNormal, int t, const std::function<Vector3( const Vector3& )>& lift ){
			if ( points.size() < 3 )
				return;
			MaterialSurface::Polygon& polygon = polygons.emplace_back();
			polygon.normal = faceNormal;
			const int* k = triangles[t];
			for ( const Vector3& point : points ) {
				const Vector3 w = barycentric( basis2d( point ), quad[k[0]], quad[k[1]], quad[k[2]] );
				polygon.uvs.push_back( m_uv[k[0]] * w.x() + m_uv[k[1]] * w.y() + m_uv[k[2]] * w.z() );
				polygon.points.push_back( lift( point ) + faceNormal * 0.1f ); // just off the face
			}
			polygon_face( polygon.points, polygon.uvs, faceNormal );
		};

		const AABB area( bounds );
		const auto visit = [&]( scene::Node& brush ){
			std::vector<Plane3> planes;
			std::vector<int> ids;
			const auto addPlane = [&]( const _QERFaceData& face ){
				planes.push_back( plane3_for_points( Vector3( face.m_p0 ), Vector3( face.m_p1 ), Vector3( face.m_p2 ) ) );
				ids.push_back( face.id );
			};
			GlobalBrushCreator().Brush_forEachFace( brush, makeCallback( addPlane ) );
			for ( std::size_t i = 0; i < planes.size(); ++i ) {
				if ( sides.count( ids[i] ) == 0 )
					continue;
				std::vector<Vector3> mesh;
				if ( GlobalBrushCreator().Brush_faceDisplacement( brush, i, mesh ) ) {
					// each terrain triangle takes the part of the quad over it, clipped in the basis plane
					for ( std::size_t m = 0; m + 2 < mesh.size(); m += 3 ) {
						const Vector2 m2[3] = { basis2d( mesh[m] ), basis2d( mesh[m + 1] ), basis2d( mesh[m + 2] ) };
						Vector3 faceNormal = vector3_cross( mesh[m + 1] - mesh[m], mesh[m + 2] - mesh[m] );
						if ( vector3_length( faceNormal ) < 1e-4f )
							continue;
						faceNormal = vector3_normalised( faceNormal );
						if ( vector3_dot( faceNormal, normal ) < 0 )
							faceNormal = vector3_negated( faceNormal );
						for ( int t = 0; t < 2; ++t ) {
							std::vector<Vector3> points;
							for ( const int k : triangles[t] )
								points.push_back( Vector3( quad[k].x(), quad[k].y(), 0 ) );
							for ( int e = 0; e < 3 && points.size() > 2; ++e ) { // inside each edge of the terrain triangle
								const Vector2 a = m2[e], b = m2[( e + 1 ) % 3], c = m2[( e + 2 ) % 3];
								Vector3 edgeNormal( b.y() - a.y(), a.x() - b.x(), 0 );
								if ( vector3_length( edgeNormal ) < 1e-6f )
									break;
								edgeNormal = vector3_normalised( edgeNormal );
								Plane3 edge( edgeNormal, vector3_dot( edgeNormal, Vector3( a.x(), a.y(), 0 ) ) );
								if ( plane3_distance_to_point( edge, Vector3( c.x(), c.y(), 0 ) ) > 0 )
									edge = Plane3( vector3_negated( edgeNormal ), -edge.dist() );
								points = polygon_clipped( points, edge );
							}
							// points are basis 2D (x, y, 0) here: lift each onto the terrain triangle
							for ( Vector3& point : points )
								point = m_basis[0] + m_basis[1] * point.x() + m_basis[2] * point.y();
							addPolygon( std::move( points ), faceNormal, t, [&]( const Vector3& point ){
								const Vector3 w = barycentric( basis2d( point ), m2[0], m2[1], m2[2] );
								return mesh[m] * w.x() + mesh[m + 1] * w.y() + mesh[m + 2] * w.z();
							} );
						}
					}
					continue;
				}
				const Plane3& plane = planes[i];
				const float along = vector3_dot( plane.normal(), normal );
				if ( std::fabs( along ) < 0.01f ) // the face is edge-on to the overlay
					continue;
				for ( int t = 0; t < 2; ++t ) {
					std::vector<Vector3> points;
					for ( const int k : triangles[t] ) {
						const Vector3 point = m_basis[0] + m_basis[1] * quad[k].x() + m_basis[2] * quad[k].y();
						points.push_back( point - normal * ( plane3_distance_to_point( plane, point ) / along ) );
					}
					for ( std::size_t j = 0; j < planes.size() && points.size() > 2; ++j )
						if ( j != i )
							points = polygon_clipped( points, planes[j] );
					addPolygon( std::move( points ), plane.normal(), t, []( const Vector3& point ){ return point; } );
				}
			}
		};
		forEachBrushNear( root, area, visit );
		if ( polygons.empty() )
			return false;
		m_surface.m_polygons = std::move( polygons );
		return true;
	}
public:
	OverlaySurface( const EntityKeyValues& entity ) : m_entity( entity ){
		m_surface.m_onFace = true;
	}
	void materialChanged( const char* value ){
		m_surface.materialChanged( value );
	}
	typedef MemberCaller<OverlaySurface, void(const char*), &OverlaySurface::materialChanged> MaterialChangedCaller;
	void keyChanged( const char* ){
		m_dirty = true;
	}
	typedef MemberCaller<OverlaySurface, void(const char*), &OverlaySurface::keyChanged> KeyChangedCaller;
	static constexpr const char* c_keys[] = { "BasisOrigin", "BasisU", "BasisV", "BasisNormal", "uv0", "uv1", "uv2", "uv3", "StartU", "EndU", "StartV", "EndV" };

	// the keys' quad moved from the entity's saved origin to its current transform
	// the drawn quad's corners, or nullptr when the keys give none
	// fit: project it onto the faces it lists; not while bounds are evaluated, the scene walk that needs would ask
	// those faces' (and maybe its own parents') bounds from inside that evaluation
	const Vector3* place( const Vector3& savedOrigin, const Vector3& origin, const Matrix4& rotation, bool fit = true ) const {
		if ( m_dirty )
			read();
		const Vector3* corners = m_editing ? m_editCorners : m_keyCorners;
		for ( int i = 0; i < 4; ++i )
			m_corners[i] = origin + matrix4_transformed_direction( rotation, corners[i] - savedOrigin );
		if ( !m_valid ) {
			m_surface.m_polygons.clear();
			return nullptr;
		}
		const bool moving = m_editing || origin != savedOrigin || rotation != g_matrix4_identity;
		if ( !moving ) {
			if ( m_projection == Projection::Unknown && !fit )
				return m_corners;
			if ( m_projection == Projection::Unknown ) {
				m_projection = project() ? Projection::Projected : Projection::Quad;
				m_justProjected = m_projection == Projection::Projected;
			}
			if ( m_projection == Projection::Projected )
				return m_corners;
		}
		else if ( m_projection == Projection::Projected ) {
			m_projection = Projection::Unknown; // the quad replaces it while moving
		}
		m_surface.m_polygons.resize( 1 );
		MaterialSurface::Polygon& polygon = m_surface.m_polygons[0];
		polygon.normal = matrix4_transformed_direction( rotation, m_basis[3] );
		polygon.points.assign( m_corners, m_corners + 4 );
		polygon.uvs.assign( m_uv, m_uv + 4 );
		return m_corners;
	}
	void render( Renderer& renderer, const Vector3& savedOrigin, const Vector3& origin, const Matrix4& rotation, const Matrix4& rootTransform ) const {
		place( savedOrigin, origin, rotation );
		m_surface.draw( renderer, rootTransform );
	}
	bool takeJustProjected() const {
		return std::exchange( m_justProjected, false );
	}
	// where it is drawn: on a displacement the terrain lies off the keys' flat quad, as far as the terrain rises
	void extendBounds( AABB& bounds, const Vector3& origin ) const {
		if ( m_projection == Projection::Projected )
			for ( const MaterialSurface::Polygon& polygon : m_surface.m_polygons )
				for ( const Vector3& point : polygon.points )
					aabb_extend_by_point_safe( bounds, point - origin );
	}
	// its border as drawn, for the selected overlay: the drawn polygons' edges along the quad's edges
	// (inner edges between faces and terrain triangles left out); the quad itself while moving or unprojected
	void outline( RenderablePointVector& lines ) const {
		lines.clear();
		const auto add = [&lines]( const Vector3& a, const Vector3& b ){
			lines.push_back( PointVertex( vertex3f_for_vector3( a ) ) );
			lines.push_back( PointVertex( vertex3f_for_vector3( b ) ) );
		};
		const bool moving = m_editing || m_corners[0] != m_keyCorners[0];
		if ( m_projection != Projection::Projected || moving ) {
			for ( int i = 0; i < 4; ++i )
				add( m_corners[i], m_corners[( i + 1 ) % 4] );
			return;
		}
		Vector2 quad[4];
		for ( int i = 0; i < 4; ++i )
			quad[i] = basis2d( m_keyCorners[i] );
		const auto onEdge = [&]( const Vector2& p ){
			std::vector<int> edges;
			for ( int i = 0; i < 4; ++i ) {
				const Vector2 a = quad[i], b = quad[( i + 1 ) % 4];
				const Vector2 d = b - a;
				const float length = vector2_length( d );
				if ( length > 0 && std::fabs( ( p.x() - a.x() ) * d.y() - ( p.y() - a.y() ) * d.x() ) / length < 0.25f )
					edges.push_back( i );
			}
			return edges;
		};
		for ( const MaterialSurface::Polygon& polygon : m_surface.m_polygons )
			for ( std::size_t k = 0; k < polygon.points.size(); ++k ) {
				const Vector3& a = polygon.points[k];
				const Vector3& b = polygon.points[( k + 1 ) % polygon.points.size()];
				const std::vector<int> ea = onEdge( basis2d( a ) ), eb = onEdge( basis2d( b ) );
				if ( std::any_of( ea.begin(), ea.end(), [&]( int e ){ return std::find( eb.begin(), eb.end(), e ) != eb.end(); } ) )
					add( a, b );
			}
	}
	bool hasBasis() const {
		if ( m_dirty )
			read();
		return m_valid;
	}
	// vertex mode: the selected corners moved by a transform, until it is committed or reverted
	void editCorners( const Matrix4& transform, const bool selected[4] ) const {
		if ( m_dirty )
			read();
		for ( int i = 0; i < 4; ++i )
			m_editCorners[i] = selected[i] ? matrix4_transformed_point( transform, m_keyCorners[i] ) : m_keyCorners[i];
		m_editing = true;
	}
	void revertEdit(){
		m_editing = false;
	}
	// writes the dragged corners into uv0..uv3, in the overlay's plane
	void writeEdit( EntityKeyValues& entity ){
		if ( !m_editing )
			return;
		m_editing = false;
		const Vector3 corners[4] = { m_editCorners[0], m_editCorners[1], m_editCorners[2], m_editCorners[3] };
		const int keys[4] = { m_cornerKey[0], m_cornerKey[1], m_cornerKey[2], m_cornerKey[3] };
		const Vector3 origin = m_basis[0], u = m_basis[1], v = m_basis[2];
		for ( int i = 0; i < 4; ++i ) { // setKeyValue rereads the keys: work from the copies
			const Vector3 offset = corners[i] - origin;
			entity.setKeyValue( StringStream<8>( "uv", keys[i] ),
			                    StringStream<64>( vector3_dot( offset, u ) / vector3_length_squared( u ), ' ',
			                                      vector3_dot( offset, v ) / vector3_length_squared( v ), " 0" ) );
		}
	}
	// a new overlay (no Basis keys yet) onto the nearest face, as Hammer places one; gives the point on the face
	// 32 units square: the Place Overlay tool then sizes it to its material
	static bool fit( const scene::Node* root, EntityKeyValues& entity, const Vector3& origin, Vector3& onFace ){
		NearestFace face = nearestFace( root, origin, 16 );
		if ( !face.found )
			return false;
		const Vector3 normal = face.plane.normal();
		// Hammer's Basis_BuildAxes: U starts on x (y when the face is mostly along x), V = N x U, U = V x N (U x V = N)
		const Vector3 a( std::fabs( normal.x() ), std::fabs( normal.y() ), std::fabs( normal.z() ) );
		const Vector3 v = vector3_normalised( vector3_cross( normal, a.x() >= a.y() && a.x() >= a.z() ? Vector3( 0, 1, 0 ) : Vector3( 1, 0, 0 ) ) );
		const Vector3 u = vector3_normalised( vector3_cross( v, normal ) );
		onFace = origin - normal * plane3_distance_to_point( face.plane, origin );
		int& id = face.ids[face.index];
		if ( id <= 0 ) {
			id = GlobalBrushCreator().nextFaceId();
			GlobalBrushCreator().Brush_setFaceIds( *face.brush, face.ids.data(), face.ids.size() );
		}
		const auto put = [&entity]( const char* key, const Vector3& v ){
			entity.setKeyValue( key, StringStream<64>( v.x(), ' ', v.y(), ' ', v.z() ) );
		};
		put( "BasisOrigin", onFace );
		put( "BasisU", u );
		put( "BasisV", v );
		put( "BasisNormal", normal );
		entity.setKeyValue( "uv0", "-16 -16 0" );
		entity.setKeyValue( "uv1", "-16 16 0" );
		entity.setKeyValue( "uv2", "16 16 0" );
		entity.setKeyValue( "uv3", "16 -16 0" );
		// Hammer's Material_TexCoordInit: the texture flips when BasisU and BasisV's largest components differ in sign
		const auto largest = []( const Vector3& v ){
			const int i = std::fabs( v.x() ) >= std::fabs( v.y() ) && std::fabs( v.x() ) >= std::fabs( v.z() ) ? 0 : std::fabs( v.y() ) >= std::fabs( v.z() ) ? 1 : 2;
			return v[i] >= 0;
		};
		const bool flip = largest( u ) != largest( v );
		entity.setKeyValue( "StartU", flip ? "1" : "0" );
		entity.setKeyValue( "EndU", flip ? "0" : "1" );
		entity.setKeyValue( "StartV", flip ? "0" : "1" );
		entity.setKeyValue( "EndV", flip ? "1" : "0" );
		entity.setKeyValue( "sides", StringStream<16>( id ) );
		return true;
	}
	// writes the Basis keys for a committed move/rotation
	void write( EntityKeyValues& entity, const Vector3& savedOrigin, const Vector3& origin, const Matrix4& rotation ) const {
		if ( m_dirty )
			read();
		const auto put = [&entity]( const char* key, const Vector3& v ){
			entity.setKeyValue( key, StringStream<64>( v.x(), ' ', v.y(), ' ', v.z() ) );
		};
		put( "BasisOrigin", origin + matrix4_transformed_direction( rotation, m_basis[0] - savedOrigin ) );
		put( "BasisU", matrix4_transformed_direction( rotation, m_basis[1] ) );
		put( "BasisV", matrix4_transformed_direction( rotation, m_basis[2] ) );
		put( "BasisNormal", matrix4_transformed_direction( rotation, m_basis[3] ) );
	}
};

inline void read_aabb( AABB& aabb, const EntityClass& eclass ){
	aabb = aabb_for_minmax( eclass.mins, eclass.maxs );
}

// infodecal and info_overlay lie on brush faces: when brushes change they fit themselves again, on their next draw.
// Changed brushes are the selected ones (moved, resized, vertex-edited: their bounds change), where they were
// and where they are; an undo or redo refits all of them
class Fitted
{
public:
	virtual AABB fitArea() const = 0;
	virtual void refit() = 0;
};
std::set<Fitted*> g_fitted;
AABB g_fittedSelection; // the selected brushes' bounds when last seen
void Fitted_refit( const AABB& area ){ // an invalid area: all
	for ( Fitted* fitted : g_fitted )
		if ( !aabb_valid( area ) || aabb_intersects_aabb( fitted->fitArea(), area ) )
			fitted->refit();
}
void Fitted_sceneChanged(){
	std::size_t brushes = 0, patches = 0, entities = 0;
	GlobalSelectionSystem().countSelectedStuff( brushes, patches, entities );
	if ( brushes == 0 ) {
		g_fittedSelection = AABB();
		return;
	}
	const AABB now = GlobalSelectionSystem().getBoundsSelected();
	if ( aabb_valid( g_fittedSelection ) && now.origin == g_fittedSelection.origin && now.extents == g_fittedSelection.extents )
		return;
	AABB area = now;
	aabb_extend_by_aabb_safe( area, g_fittedSelection );
	g_fittedSelection = now;
	area.extents += Vector3( 16, 16, 16 );
	Fitted_refit( area );
}
class FittedUndoTracker : public UndoTracker
{
public:
	void clear() override {}
	void begin() override {}
	void undo() override { Fitted_refit( AABB() ); }
	void redo() override { Fitted_refit( AABB() ); }
} g_fittedUndoTracker;
void Fitted_construct(){
	AddSceneChangeCallback( FreeCaller<void(), Fitted_sceneChanged>() );
	GlobalUndoSystem().trackerAttach( g_fittedUndoTracker );
}
void Fitted_destroy(){
	GlobalUndoSystem().trackerDetach( g_fittedUndoTracker );
}

class EclassModel :
	public Snappable,
	public Fitted
{
	MatrixTransform m_transform;
	EntityKeyValues m_entity;
	KeyObserverMap m_keyObservers;

	OriginKey m_originKey;
	Vector3 m_origin;
	AnglesKey m_anglesKey;
	Vector3 m_angles;
	RotationKey m_rotationKey;
	Float9 m_rotation;
	SingletonModel m_model;

	ClassnameFilter m_filter;
	NamedEntity m_named;
	NameKeys m_nameKeys;
	RenderablePivot m_renderOrigin;
	RenderableNamedEntity m_renderName;
	ModelSkinKey m_skin;
	DecalSurface m_decal;
	OverlaySurface m_overlay;
	Matrix4 m_overlayRotation = g_matrix4_identity; // rotation being dragged, applied to the Basis keys on commit
	mutable AABB m_overlayBounds;

	AABB m_aabb_local;
	RenderableWireframeAABB m_aabb_wire;
	Matrix4 m_translation;

	Callback<void()> m_transformChanged;
	Callback<void()> m_evaluateTransform;

	// Black Mesa: an NPC named after a character_manifest.txt character wears that character's model;
	// an npc_maker shows a copy of what it spawns: its NPCType's model, dressed by the manifest for NPCTargetname
	CopiedString m_modelPath;
	bool maker() const {
		return EntityClass_findAttribute( const_cast<EntityClass&>( m_entity.getEntityClass() ), "NPCType" ) != nullptr;
	}
	const char* modelPath() const {
		if ( maker() ) {
			const char* type = m_entity.getKeyValue( "NPCType" );
			const ManifestCharacter* character = CharacterManifest_forEntity( type, m_entity.getKeyValue( "NPCTargetname" ), "" );
			if ( character != nullptr && !character->model.empty() )
				return character->model.c_str();
			const EntityClass* npc = EntityClass_find( type );
			return npc != nullptr ? npc->modelpath() : "";
		}
		const ManifestCharacter* character = CharacterManifest_forEntity( m_entity.getClassName(), m_entity.getKeyValue( "targetname" ), "" );
		return character != nullptr && !character->model.empty() ? character->model.c_str() : m_entity.getEntityClass().modelpath();
	}
	// the maker's icon, and its NPCs' squad above the copy
	Shader* m_spriteShader = nullptr;
	// light_spot / light_dynamic: their inner (bright) and outer (fading) cones, drawn while selected
	static constexpr const char* c_innerConeShader = "<1 1 0.6>";
	static constexpr const char* c_outerConeShader = "<1 0.55 0>";
	Shader* m_innerConeShader = nullptr;

	Shader* m_outerConeShader = nullptr;
	// info_overlay: its border, drawn while selected
	static constexpr const char* c_overlayLineShader = "<1 0.55 0>";
	Shader* m_overlayLineShader = nullptr;
	mutable RenderablePointVector m_overlayOutline{ GL_LINES };
	mutable RenderablePointVector m_innerCone{ GL_LINES }, m_outerCone{ GL_LINES };
	bool lightCone() const {
		return m_entity.getEntityClass().lightprop_is || string_equal_nocase( m_entity.getClassName(), "light_dynamic" ) || spotlight();
	}
	// point_spotlight: its beam, SpotlightWidth wide all along SpotlightLength (point_spotlight.cpp: the end width is the
	// start's at full length), in its rendercolor
	bool spotlight() const {
		return string_equal_nocase( m_entity.getClassName(), "point_spotlight" );
	}
	static void buildBeam( RenderablePointVector& lines, float length, float radius ){
		lines.clear();
		const auto at = [&]( float d, int i ){
			const float a = float( i ) / 32 * 2 * float( c_pi );
			return PointVertex( Vertex3f( d, radius * std::cos( a ), radius * std::sin( a ) ) );
		};
		for ( const float d : { 0.f, length } )
			for ( int i = 0; i < 32; ++i ) {
				lines.push_back( at( d, i ) );
				lines.push_back( at( d, i + 1 ) );
			}
		for ( int i = 0; i < 32; i += 4 ) {
			lines.push_back( at( 0, i ) );
			lines.push_back( at( length, i ) );
		}
		lines.push_back( PointVertex( Vertex3f( 0, 0, 0 ) ) ); // the aim
		lines.push_back( PointVertex( Vertex3f( length, 0, 0 ) ) );
	}
	// a cone along the local +x (where the model faces), half angle `degrees`: a ring at each distance, spokes to the last
	static void buildCone( RenderablePointVector& lines, float degrees, const std::vector<float>& distances ){
		lines.clear();
		const float slope = std::tan( degrees_to_radians( std::clamp( degrees, 0.f, 89.f ) ) );
		const auto at = [&]( float d, int i ){
			const float a = float( i ) / 32 * 2 * float( c_pi );
			return PointVertex( Vertex3f( d, d * slope * std::cos( a ), d * slope * std::sin( a ) ) );
		};
		for ( const float d : distances )
			for ( int i = 0; i < 32; ++i ) {
				lines.push_back( at( d, i ) );
				lines.push_back( at( d, i + 1 ) );
			}
		for ( int i = 0; i < 32; i += 8 ) {
			lines.push_back( PointVertex( Vertex3f( 0, 0, 0 ) ) );
			lines.push_back( at( distances.back(), i ) );
		}
	}
	// the cone's rings' distances, nearest first
	// BMS's newLight_Spot / newLight_Dir: the engine reads them, normal Source angles (no vrad pitch), full cone angles
	bool newLight() const {
		return string_equal_prefix_nocase( m_entity.getClassName(), "newLight_" );
	}
	bool vradPitch() const {
		return m_entity.getEntityClass().lightprop_is && !newLight();
	}
	std::vector<float> lightZones() const {
		if ( float range = 0; newLight() && string_parse_float( m_entity.getKeyValue( "Range" ), range ) && range > 0 )
			return { range };
		// Hammer's zones (maplightcone.cpp): where the attenuation reaches 1/4, 1, 4 and 10 times its value at 100 units;
		// _distance, vrad's cut-off, ends it sooner
		float quadratic = 0, linear = 0, constant = 0, cutoff = 0;
		string_parse_float( m_entity.getKeyValue( "_quadratic_attn" ), quadratic );
		string_parse_float( m_entity.getKeyValue( "_linear_attn" ), linear );
		string_parse_float( m_entity.getKeyValue( "_constant_attn" ), constant );
		if ( !string_parse_float( m_entity.getKeyValue( "_distance" ), cutoff ) || cutoff <= 0 )
			string_parse_float( m_entity.getKeyValue( "distance" ), cutoff ); // light_dynamic
		if ( quadratic == 0 && linear == 0 && constant == 0 )
			constant = 1;
		const float scale = quadratic * 10000 + linear * 100 + constant;
		std::vector<float> zones;
		for ( const float k : { 0.25f, 1.f, 4.f, 10.f } ) { // solve quadratic x^2 + linear x + constant = k scale
			const float c = constant - k * scale;
			float x = -1;
			if ( quadratic == 0 ) {
				if ( linear != 0 )
					x = -c / linear;
			}
			else if ( const float det = linear * linear - 4 * quadratic * c; det > 0 )
				x = ( -linear + std::sqrt( det ) ) / ( 2 * quadratic );
			if ( x > 0 )
				zones.push_back( cutoff > 0 ? std::min( x, cutoff ) : x );
		}
		if ( zones.empty() ) // only constant attenuation: no falloff to show
			zones.push_back( cutoff > 0 ? cutoff : 256 );
		return zones;
	}
	void lightConeAngles( float& inner, float& outer ) const {
		inner = 30;
		outer = 45;
		if ( newLight() ) { // theta / phi are the full angles: FGD "hammer 45 deg = 90 in-game"
			inner = 30, outer = 60;
			string_parse_float( m_entity.getKeyValue( "theta" ), inner );
			string_parse_float( m_entity.getKeyValue( "phi" ), outer );
			inner /= 2, outer /= 2;
			return;
		}
		string_parse_float( m_entity.getKeyValue( "_inner_cone" ), inner );
		string_parse_float( m_entity.getKeyValue( "_cone" ), outer );
	}
	// a vertex mode drag of the aim and cone handles: what it would set, drawn until it is committed
	struct LightEdit
	{
		bool editing = false;
		Vector3 aim;        // world direction
		float inner, outer; // degrees
	};
	mutable LightEdit m_lightEdit;
	static Matrix4 aimRotation( const Vector3& aim, const Matrix4& localToWorld ){ // localToWorld turned to face aim
		Matrix4 m = matrix4_translation_for_vec3( localToWorld.t().vec3() );
		const float yaw = float( radians_to_degrees( std::atan2( aim.y(), aim.x() ) ) );
		const float pitch = float( radians_to_degrees( std::asin( std::clamp( float( aim.z() ), -1.f, 1.f ) ) ) );
		matrix4_multiply_by_matrix4( m, matrix4_rotation_for_euler_xyz_degrees( Vector3( 0, -pitch, yaw ) ) );
		return m;
	}
	mutable Matrix4 m_coneTransform; // the renderer keeps its address: not a local
	// the outer cone in the light's own colour, as Hammer draws it
	mutable CopiedString m_lightColourName;
	mutable Shader* m_lightColourShader = nullptr;
	Shader* lightColourShader() const {
		Vector3 colour( 255, 255, 255 );
		string_parse_vector3( m_entity.getKeyValue( spotlight() ? "rendercolor" : newLight() ? "LightColor" : "_light" ), colour );
		const float top = std::max( { colour.x(), colour.y(), colour.z(), 1.f } ); // the hue at full brightness
		char name[64];
		sprintf( name, "<%.2f %.2f %.2f>", colour.x() / top, colour.y() / top, colour.z() / top );
		if ( !string_equal( name, m_lightColourName.c_str() ) ) {
			if ( m_lightColourShader != nullptr )
				GlobalShaderCache().release( m_lightColourName.c_str() );
			m_lightColourName = name;
			m_lightColourShader = GlobalShaderCache().capture( name );
		}
		return m_lightColourShader;
	}
	// Hammer's lobe (maplightcone.cpp): how much light each angle gets, full inside the inner cone, falling to the
	// outer one by _exponent, drawn at the first zone's distance
	static void buildLobe( RenderablePointVector& lines, float inner, float outer, float exponent, float distance ){
		const auto illumination = [&]( float p ){
			if ( p <= inner )
				return 1.f;
			const float c = std::cos( degrees_to_radians( outer ) ), ci = std::cos( degrees_to_radians( inner ) );
			const float cp = std::cos( degrees_to_radians( p ) );
			return ci - c > 1e-4f ? std::pow( std::max( 0.f, ( cp - c ) / ( ci - c ) ), exponent ) : 0.f;
		};
		const auto at = [&]( float p, int i ){
			const float d = illumination( p ) * distance, r = degrees_to_radians( p ), a = float( i ) / 16 * 2 * float( c_pi );
			return PointVertex( Vertex3f( d * std::cos( r ), d * std::sin( r ) * std::cos( a ), d * std::sin( r ) * std::sin( a ) ) );
		};
		const float end = std::min( outer, 89.f );
		for ( float p = 0; p < end; p += 6 ) {
			const float next = std::min( p + 6, end );
			for ( int i = 0; i < 16; i += 2 ) { // meridians
				lines.push_back( at( p, i ) );
				lines.push_back( at( next, i ) );
			}
			for ( int i = 0; i < 16; ++i ) { // rings
				lines.push_back( at( next, i ) );
				lines.push_back( at( next, i + 1 ) );
			}
		}
	}
	void renderLightCone( Renderer& renderer, const Matrix4& transform ) const {
		if ( spotlight() ) {
			float length = 500, width = 50;
			string_parse_float( m_entity.getKeyValue( "spotlightlength" ), length );
			string_parse_float( m_entity.getKeyValue( "spotlightwidth" ), width );
			buildBeam( m_outerCone, length > 0 ? length : 500, std::clamp( width > 0 ? width : 10, 0.f, 102.3f ) / 2 ); // MAX_BEAM_WIDTH
			m_coneTransform = transform;
			renderer.PushState();
			renderer.Highlight( Renderer::ePrimitive, false );
			renderer.SetState( lightColourShader(), Renderer::eWireframeOnly );
			renderer.SetState( lightColourShader(), Renderer::eFullMaterials );
			renderer.addRenderable( m_outerCone, m_coneTransform );
			renderer.PopState();
			return;
		}
		const std::vector<float> zones = lightZones();
		float inner, outer;
		lightConeAngles( inner, outer );
		Matrix4& localToWorld = m_coneTransform;
		localToWorld = transform;
		// vrad turns a light with a target to face it
		if ( const char* target = m_entity.getKeyValue( "target" ); !m_lightEdit.editing && !string_empty( target ) )
			if ( const targetables_t* targets = getTargetables( target ); targets != nullptr && !targets->empty() )
				if ( const Vector3 dir = ( *targets->begin() )->world_origin() - transform.t().vec3(); vector3_length( dir ) > 0 )
					localToWorld = aimRotation( vector3_normalised( dir ), transform );
		if ( m_lightEdit.editing ) {
			inner = m_lightEdit.inner;
			outer = m_lightEdit.outer;
			localToWorld = aimRotation( m_lightEdit.aim, transform );
		}
		buildCone( m_innerCone, inner, { zones.back() } );
		buildCone( m_outerCone, outer, zones );
		float exponent = 1;
		if ( !newLight() && ( !string_parse_float( m_entity.getKeyValue( "_exponent" ), exponent ) || exponent <= 0 ) )
			exponent = 1;
		buildLobe( m_outerCone, inner, outer, exponent, zones[std::min<std::size_t>( 1, zones.size() - 1 )] );
		renderer.PushState();
		renderer.Highlight( Renderer::ePrimitive, false );
		for ( const auto& [shader, lines] : { std::pair( lightColourShader(), &m_outerCone ), std::pair( m_innerConeShader, &m_innerCone ) } ) {
			renderer.SetState( shader, Renderer::eWireframeOnly );
			renderer.SetState( shader, Renderer::eFullMaterials );
			renderer.addRenderable( *lines, localToWorld );
		}
		renderer.PopState();
	}
	RenderableSpriteAABB m_aabb_sprite{ m_aabb_local };
	NamedEntity m_squad{ m_entity };
	mutable Vector3 m_squadPosition{ 0, 0, 80 };
	mutable AABB m_makerBounds; // the copy's bounds in the world, boxed while selected
	RenderableWireframeAABB m_makerWire{ m_makerBounds };
	RenderableNamedEntity m_renderSquad{ m_squad, m_squadPosition, m_entity.getClassName() }; // no NPCSquadname: no label
public:
	void squadAbove( const AABB& model, const Matrix4& localToWorld ) const { // above the copy's head
		m_makerBounds = model;
		if ( aabb_valid( model ) )
			m_squadPosition = Vector3( 0, 0, model.origin.z() + model.extents.z() - localToWorld.t().z() + 8 );
	}
private:
	void manifestNameChanged( const char* ){
		if ( m_instanceCounter.m_count != 0 && !string_equal( modelPath(), m_modelPath.c_str() ) ) {
			m_modelPath = modelPath();
			m_model.modelChanged( m_modelPath.c_str() );
		}
	}
	typedef MemberCaller<EclassModel, void(const char*), &EclassModel::manifestNameChanged> ManifestNameChangedCaller;

	void construct(){
		read_aabb( m_aabb_local, m_entity.getEntityClass() );
		if ( m_entity.getEntityClass().decal_is || m_entity.getEntityClass().overlay_is )
			g_fitted.insert( this );

		default_rotation( m_rotation );

		m_keyObservers.insert( "classname", ClassnameFilter::ClassnameChangedCaller( m_filter ) );
		m_keyObservers.insert( Static<KeyIsName>::instance().m_nameKey, NamedEntity::IdentifierChangedCaller( m_named ) );
		if ( m_entity.getEntityClass().overlay_is )
			m_overlayLineShader = GlobalShaderCache().capture( c_overlayLineShader );
		if ( lightCone() ) {
			m_innerConeShader = GlobalShaderCache().capture( c_innerConeShader );
			m_outerConeShader = GlobalShaderCache().capture( c_outerConeShader );
		}
		if ( maker() ) {
			m_keyObservers.insert( "NPCType", ManifestNameChangedCaller( *this ) );
			m_keyObservers.insert( "NPCTargetname", ManifestNameChangedCaller( *this ) );
			m_keyObservers.insert( "NPCSquadname", NamedEntity::IdentifierChangedCaller( m_squad ) );
			if ( !m_entity.getEntityClass().m_spritepath.empty() )
				m_spriteShader = GlobalShaderCache().capture( m_entity.getEntityClass().m_spritepath.c_str() );
		}
		else if ( string_equal_prefix_nocase( m_entity.getClassName(), "npc_" ) )
			m_keyObservers.insert( "targetname", ManifestNameChangedCaller( *this ) );
		if ( g_gameType == eGameTypeDoom3 ) {
			m_keyObservers.insert( "angle", RotationKey::AngleChangedCaller( m_rotationKey ) );
			m_keyObservers.insert( "rotation", RotationKey::RotationChangedCaller( m_rotationKey ) );
		}
		else
		{
			if( m_entity.getEntityClass().has_direction_key )
				m_keyObservers.insert( "angle", m_anglesKey.getGroupAngleChangedCallback() );
			else
				m_keyObservers.insert( "angle", m_anglesKey.getAngleChangedCallback() );
			if( m_entity.getEntityClass().has_angles_key )
				m_keyObservers.insert( "angles", m_anglesKey.getAnglesChangedCallback() );
		}
		m_keyObservers.insert( "origin", OriginKey::OriginChangedCaller( m_originKey ) );
		if ( m_entity.getEntityClass().decal_is )
			m_keyObservers.insert( "texture", DecalSurface::TextureChangedCaller( m_decal ) );
		if ( m_entity.getEntityClass().overlay_is ) {
			m_keyObservers.insert( "material", OverlaySurface::MaterialChangedCaller( m_overlay ) );
			for ( const char* key : OverlaySurface::c_keys )
				m_keyObservers.insert( key, OverlayKeyChangedCaller( *this ) );
		}
		if ( vradPitch() )
			m_keyObservers.insert( "pitch", PitchChangedCaller( *this ) );
	}

	// lightprop (light_spot): vrad aims the light with pitch = "pitch" key, or angles[0] when that is 0,
	// and positive pitch points up, opposite to every other Source angle; the model is drawn the same way
	static float wrap180( float a ){
		a = float_mod( a, 360 );
		return a > 180 ? a - 360 : a;
	}
	void pitchChanged( const char* ){
		m_anglesKey.anglesChanged( m_entity.getKeyValue( "angles" ) ); // re-read, anglesChanged() applies the pitch
	}
	typedef MemberCaller<EclassModel, void(const char*), &EclassModel::pitchChanged> PitchChangedCaller;
	void writeAngles(){
		if ( !vradPitch() ) {
			m_anglesKey.write( &m_entity );
			return;
		}
		// keep "pitch" and angles[0] equal, both in vrad's convention, as Hammer does
		const float pitch = wrap180( -m_angles[1] );
		char value[64];
		sprintf( value, "%g", pitch );
		m_entity.setKeyValue( "pitch", value );
		sprintf( value, "%g %g %g", pitch, m_angles[2], m_angles[0] );
		m_entity.setKeyValue( "angle", "" );
		m_entity.setKeyValue( "angles", value );
	}

// vc 2k5 compiler fix
#if _MSC_VER >= 1400
public:
#endif

	void updateTransform(){
		m_translation = m_transform.localToParent() = matrix4_translation_for_vec3( m_origin );

		if ( g_gameType == eGameTypeDoom3 ) {
			matrix4_multiply_by_matrix4( m_transform.localToParent(), rotation_toMatrix( m_rotation ) );
		}
		else
		{
			matrix4_multiply_by_matrix4( m_transform.localToParent(), matrix4_rotation_for_euler_xyz_degrees( m_angles ) );
		}

		m_transformChanged();
	}
	typedef MemberCaller<EclassModel, void(), &EclassModel::updateTransform> UpdateTransformCaller;
	void overlayKeyChanged( const char* value ){
		m_overlay.keyChanged( value );
		m_transformChanged(); // its bounds follow the quad
	}
	typedef MemberCaller<EclassModel, void(const char*), &EclassModel::overlayKeyChanged> OverlayKeyChangedCaller;

	void originChanged(){
		m_origin = m_originKey.m_origin;
		m_decal.moved();
		updateTransform();
	}
	typedef MemberCaller<EclassModel, void(), &EclassModel::originChanged> OriginChangedCaller;
	void anglesChanged(){
		if ( vradPitch() ) {
			float pitch = 0;
			string_parse_float( m_entity.getKeyValue( "pitch" ), pitch );
			if ( pitch == 0 )
				pitch = m_entity.hasKeyValue( "angles" ) ? m_anglesKey.m_angles[1] : 0;
			m_anglesKey.m_angles[1] = float_mod( -pitch, 360 );
		}
		m_angles = m_anglesKey.m_angles;
		updateTransform();
	}
	typedef MemberCaller<EclassModel, void(), &EclassModel::anglesChanged> AnglesChangedCaller;
	void rotationChanged(){
		rotation_assign( m_rotation, m_rotationKey.m_rotation );
		updateTransform();
	}
	typedef MemberCaller<EclassModel, void(), &EclassModel::rotationChanged> RotationChangedCaller;

	void skinChanged(){
		scene::Node* node = m_model.getNode();
		if ( node != 0 ) {
			Node_modelSkinChanged( *node );
		}
	}
	typedef MemberCaller<EclassModel, void(), &EclassModel::skinChanged> SkinChangedCaller;

public:

	EclassModel( EntityClass* eclass, scene::Node& node, const Callback<void()>& transformChanged, const Callback<void()>& evaluateTransform ) :
		m_entity( eclass ),
		m_originKey( OriginChangedCaller( *this ) ),
		m_origin( ORIGINKEY_IDENTITY ),
		m_anglesKey( AnglesChangedCaller( *this ), m_entity ),
		m_angles( ANGLESKEY_IDENTITY ),
		m_rotationKey( RotationChangedCaller( *this ) ),
		m_filter( m_entity, node ),
		m_named( m_entity ),
		m_nameKeys( m_entity ),
		m_renderName( m_named, g_vector3_identity ),
		m_skin( SkinChangedCaller( *this ) ),
		m_overlay( m_entity ),
		m_aabb_wire( m_aabb_local ),
		m_translation( g_matrix4_identity ),
		m_transformChanged( transformChanged ),
		m_evaluateTransform( evaluateTransform ){
		construct();
	}
	EclassModel( const EclassModel& other, scene::Node& node, const Callback<void()>& transformChanged, const Callback<void()>& evaluateTransform ) :
		m_entity( other.m_entity ),
		m_originKey( OriginChangedCaller( *this ) ),
		m_origin( ORIGINKEY_IDENTITY ),
		m_anglesKey( AnglesChangedCaller( *this ), m_entity ),
		m_angles( ANGLESKEY_IDENTITY ),
		m_rotationKey( RotationChangedCaller( *this ) ),
		m_filter( m_entity, node ),
		m_named( m_entity ),
		m_nameKeys( m_entity ),
		m_renderName( m_named, g_vector3_identity ),
		m_skin( SkinChangedCaller( *this ) ),
		m_overlay( m_entity ),
		m_aabb_wire( m_aabb_local ),
		m_translation( g_matrix4_identity ),
		m_transformChanged( transformChanged ),
		m_evaluateTransform( evaluateTransform ){
		construct();
	}

	~EclassModel(){
		g_fitted.erase( this );
		if ( m_spriteShader != nullptr )
			GlobalShaderCache().release( m_entity.getEntityClass().m_spritepath.c_str() );
		if ( m_overlayLineShader != nullptr )
			GlobalShaderCache().release( c_overlayLineShader );
		if ( m_innerConeShader != nullptr ) {
			GlobalShaderCache().release( c_innerConeShader );
			GlobalShaderCache().release( c_outerConeShader );
		}
		if ( m_lightColourShader != nullptr )
			GlobalShaderCache().release( m_lightColourName.c_str() );
	}

	InstanceCounter m_instanceCounter;
	void instanceAttach( const scene::Path& path ){
		m_decal.root = m_overlay.root = path_root( path );
		if ( ++m_instanceCounter.m_count == 1 ) {
			m_filter.instanceAttach();
			m_entity.instanceAttach( path_find_mapfile( path.begin(), path.end() ) );
			m_entity.attach( m_keyObservers );
			m_modelPath = modelPath();
			m_model.modelChanged( m_modelPath.c_str() );
			m_skin.skinChanged( m_entity.getEntityClass().skin() );
		}
	}
	void instanceDetach( const scene::Path& path ){
		if ( --m_instanceCounter.m_count == 0 ) {
			m_skin.skinChanged( "" );
			m_model.modelChanged( "" );
			m_entity.detach( m_keyObservers );
			m_entity.instanceDetach( path_find_mapfile( path.begin(), path.end() ) );
			m_filter.instanceDetach();
		}
	}

	EntityKeyValues& getEntity(){
		return m_entity;
	}
	const EntityKeyValues& getEntity() const {
		return m_entity;
	}

	scene::Traversable& getTraversable(){
		return m_model.getTraversable();
	}
	Namespaced& getNamespaced(){
		return m_nameKeys;
	}
	Nameable& getNameable(){
		return m_named;
	}
	TransformNode& getTransformNode(){
		return m_transform;
	}
	ModelSkin& getModelSkin(){
		return m_skin.get();
	}

	void attach( scene::Traversable::Observer* observer ){
		m_model.attach( observer );
	}
	void detach( scene::Traversable::Observer* observer ){
		m_model.detach( observer );
	}

	// rootTransform: where the map holding it is shown, a func_instance's transform for an instance's entity
	void renderSolid( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld, bool selected, const Matrix4& rootTransform = g_matrix4_identity ) const {
		extern bool g_entityGameView;
		if ( m_spriteShader != nullptr && !g_entityGameView && renderer.getStyle() == Renderer::eFullMaterials ) {
			renderer.PushState();
			renderer.SetState( m_spriteShader, Renderer::eFullMaterials );
			renderer.addRenderable( m_aabb_sprite, localToWorld );
			renderer.PopState();
		}
		if ( maker() && !g_entityGameView ) // Game View: only the copy
			m_renderSquad.render( renderer, volume, localToWorld, selected );
		if ( m_entity.getEntityClass().decal_is && renderer.getStyle() == Renderer::eFullMaterials ) {
			renderer.PushState();
			m_decal.render( renderer, m_origin, rootTransform );
			renderer.PopState();
			if ( m_decal.takeJustPlaced() )
				m_transformChanged(); // its bounds now cover the faces it lies on
		}
		if ( m_entity.getEntityClass().overlay_is && renderer.getStyle() == Renderer::eFullMaterials ) {
			renderer.PushState();
			m_overlay.render( renderer, m_originKey.m_origin, m_origin, m_overlayRotation, rootTransform );
			renderer.PopState();
			if ( m_overlay.takeJustProjected() )
				m_transformChanged(); // its bounds now cover the terrain it lies on
		}
		if ( selected && m_overlayLineShader != nullptr && m_overlay.place( m_originKey.m_origin, m_origin, m_overlayRotation ) != nullptr ) {
			m_overlay.outline( m_overlayOutline );
			renderer.PushState();
			renderer.SetState( m_overlayLineShader, Renderer::eWireframeOnly );
			renderer.SetState( m_overlayLineShader, Renderer::eFullMaterials );
			renderer.addRenderable( m_overlayOutline, rootTransform );
			renderer.PopState();
		}
		if ( selected && m_innerConeShader != nullptr && !g_entityGameView )
			renderLightCone( renderer, localToWorld );
		if ( selected || g_showBboxes ) {
			if( selected )
				m_renderOrigin.render( renderer, volume, localToWorld );

			renderer.PushState();
			renderer.Highlight( Renderer::ePrimitive, false );
			renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eWireframeOnly );
			renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eFullMaterials );
			renderer.addRenderable( m_aabb_wire, m_translation );
			if ( selected && maker() && aabb_valid( m_makerBounds ) )
				renderer.addRenderable( m_makerWire, g_matrix4_identity );
			renderer.PopState();
		}
		renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eWireframeOnly );
		if ( selected || ( entity_namesShown() && ( volume.fill() || aabb_fits_view( m_aabb_local, volume.GetModelview(), volume.GetViewport(), g_showNamesRatio ) ) ) ) {
			m_renderName.render( renderer, volume, localToWorld, selected );
		}
	}
	void renderWireframe( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld, bool selected, const Matrix4& rootTransform = g_matrix4_identity ) const {
		renderSolid( renderer, volume, localToWorld, selected, rootTransform );
	}

	void translate( const Vector3& translation ){
		m_origin = origin_translated( m_origin, translation );
		m_decal.moved();
	}
	void rotate( const Quaternion& rotation ){
		if ( m_entity.getEntityClass().overlay_is ) { // has no angles: the rotation goes to its Basis keys
			m_overlayRotation = matrix4_multiplied_by_matrix4( matrix4_rotation_for_quaternion_quantised( rotation ), m_overlayRotation ); // as angles_rotated
			return;
		}
		if ( g_gameType == eGameTypeDoom3 ) {
			rotation_rotate( m_rotation, rotation );
		}
		else
		{
			m_angles = angles_rotated( m_angles, rotation );
			if( !m_entity.getEntityClass().has_angles_key ) // yaw angle only
				m_angles[0] = m_angles[1] = 0;
		}
	}
	void snapto( float snap ) override {
		m_originKey.m_origin = origin_snapped( m_originKey.m_origin, snap );
		m_originKey.write( &m_entity );
	}
	void revertTransform(){
		m_origin = m_originKey.m_origin;
		m_overlayRotation = g_matrix4_identity;
		m_overlay.revertEdit();
		m_lightEdit.editing = false;
		if ( g_gameType == eGameTypeDoom3 ) {
			rotation_assign( m_rotation, m_rotationKey.m_rotation );
		}
		else
		{
			m_angles = m_anglesKey.m_angles;
		}
	}
	// light_spot's vertex mode handles: the aim at the cone's end, the outer cone's rim (+y side), the inner's (+z side)
	std::vector<Vector3> lightHandles( const Matrix4& transform ) const {
		if ( m_innerConeShader == nullptr || spotlight() )
			return {};
		const float length = lightZones().back();
		float inner, outer;
		lightConeAngles( inner, outer );
		Matrix4 localToWorld = transform;
		if ( m_lightEdit.editing ) {
			inner = m_lightEdit.inner;
			outer = m_lightEdit.outer;
			localToWorld = aimRotation( m_lightEdit.aim, transform );
		}
		const auto rim = [length]( float degrees ){ return length * std::tan( degrees_to_radians( std::clamp( degrees, 0.f, 89.f ) ) ); };
		return { matrix4_transformed_point( localToWorld, Vector3( length, 0, 0 ) ),
		         matrix4_transformed_point( localToWorld, Vector3( length, rim( outer ), 0 ) ),
		         matrix4_transformed_point( localToWorld, Vector3( length, 0, rim( inner ) ) ) };
	}
	// a drag of the selected handles: the aim turns the light, a rim sets its cone's half angle around the aim
	void lightEditHandles( const Matrix4& drag, const bool selected[3], const Matrix4& transform ){
		m_lightEdit.editing = false; // handles from the keys
		if ( matrix4_equal( drag, g_matrix4_identity ) )
			return;
		const std::vector<Vector3> points = lightHandles( transform );
		const Vector3 origin = transform.t().vec3();
		const auto moved = [&]( int i ){ return selected[i] ? matrix4_transformed_point( drag, points[i] ) : points[i]; };
		LightEdit edit;
		edit.aim = vector3_normalised( moved( 0 ) - origin );
		const auto half = [&]( int i, float fallback ){
			const Vector3 v = moved( i ) - origin;
			if ( !selected[i] || vector3_length( v ) < 1e-3f )
				return fallback;
			const float cosine = std::clamp( float( vector3_dot( vector3_normalised( v ), edit.aim ) ), -1.f, 1.f );
			return std::clamp( float( radians_to_degrees( std::acos( cosine ) ) ), 1.f, 89.f );
		};
		lightConeAngles( edit.inner, edit.outer );
		edit.outer = half( 1, edit.outer );
		edit.inner = std::min( half( 2, edit.inner ), edit.outer ); // vrad: the bright cone inside the fading one
		edit.editing = true;
		m_lightEdit = edit;
	}
	// writes a committed drag: angles and pitch (vrad's up positive pitch), _cone, _inner_cone
	void writeLightEdit(){
		if ( !m_lightEdit.editing )
			return;
		const LightEdit edit = m_lightEdit;
		m_lightEdit.editing = false;
		const float yaw = float( radians_to_degrees( std::atan2( edit.aim.y(), edit.aim.x() ) ) );
		const float pitch = float( radians_to_degrees( std::asin( std::clamp( float( edit.aim.z() ), -1.f, 1.f ) ) ) );
		char value[64];
		if ( newLight() ) {
			sprintf( value, "%g %g %g", -std::round( pitch ), std::round( yaw ), m_anglesKey.m_angles[0] );
			m_entity.setKeyValue( "angles", value );
			sprintf( value, "%g", std::round( edit.outer * 2 ) );
			m_entity.setKeyValue( "phi", value );
			sprintf( value, "%g", std::round( edit.inner * 2 ) );
			m_entity.setKeyValue( "theta", value );
			return;
		}
		sprintf( value, "%g", std::round( pitch ) );
		m_entity.setKeyValue( "pitch", value );
		sprintf( value, "%g %g %g", std::round( pitch ), std::round( yaw ), m_anglesKey.m_angles[0] );
		m_entity.setKeyValue( "angles", value );
		sprintf( value, "%g", std::round( edit.outer ) );
		m_entity.setKeyValue( "_cone", value );
		sprintf( value, "%g", std::round( edit.inner ) );
		m_entity.setKeyValue( "_inner_cone", value );
	}
	void revertLightEdit(){
		m_lightEdit.editing = false;
	}
	const Vector3* overlayQuad() const {
		return m_entity.getEntityClass().overlay_is ? m_overlay.place( m_originKey.m_origin, m_origin, m_overlayRotation ) : nullptr;
	}
	void overlayEditCorners( const Matrix4& transform, const bool selected[4] ){
		m_overlay.editCorners( transform, selected );
	}
	// the overlay quad in entity space, so clicks on it reach the entity; none for other classes
	AABB fitArea() const override {
		if ( m_entity.getEntityClass().overlay_is )
			if ( AABB bounds = overlayBounds(); aabb_valid( bounds ) ) {
				bounds.origin += m_origin;
				return bounds;
			}
		return AABB( m_origin, Vector3( 128, 128, 128 ) ); // a decal: its faces lie within this
	}
	void refit() override {
		m_decal.moved();
		m_overlay.keyChanged( "" );
	}
	const AABB& overlayBounds() const {
		m_overlayBounds = AABB();
		if ( const Vector3* corners = m_entity.getEntityClass().overlay_is ? m_overlay.place( m_originKey.m_origin, m_origin, m_overlayRotation, false ) : nullptr )
			for ( int i = 0; i < 4; ++i )
				aabb_extend_by_point_safe( m_overlayBounds, corners[i] - m_origin );
		if ( m_origin == m_originKey.m_origin && m_overlayRotation == g_matrix4_identity )
			m_overlay.extendBounds( m_overlayBounds, m_origin );
		if ( m_entity.getEntityClass().decal_is )
			m_decal.extendBounds( m_overlayBounds, m_origin );
		return m_overlayBounds;
	}
	void freezeTransform(){
		if ( m_entity.getEntityClass().overlay_is ) {
			m_overlay.writeEdit( m_entity ); // vertex mode drag
			if ( !m_overlay.hasBasis() ) { // new: placed on creation or when moved onto a face
				Vector3 onFace;
				if ( OverlaySurface::fit( m_overlay.root, m_entity, m_origin, onFace ) )
					m_origin = onFace;
			}
			else if ( m_origin != m_originKey.m_origin || m_overlayRotation != g_matrix4_identity ) {
				m_overlay.write( m_entity, m_originKey.m_origin, m_origin, m_overlayRotation );
			}
			m_overlayRotation = g_matrix4_identity;
		}
		m_originKey.m_origin = m_origin;
		m_originKey.write( &m_entity );
		if ( g_gameType == eGameTypeDoom3 ) {
			rotation_assign( m_rotationKey.m_rotation, m_rotation );
			m_rotationKey.write( &m_entity );
		}
		else if( m_anglesKey.m_angles != m_angles )
		{
			m_anglesKey.m_angles = m_angles;
			writeAngles();
		}
	}
	void transformChanged(){
		revertTransform();
		m_evaluateTransform();
		updateTransform();
	}
	typedef MemberCaller<EclassModel, void(), &EclassModel::transformChanged> TransformChangedCaller;
};

class EclassModelInstance : public TargetableInstance, public TransformModifier, public Renderable, public SelectionTestable, public Bounded,
	public ComponentSelectionTestable, public ComponentEditable
{
	class TypeCasts
	{
		InstanceTypeCastTable m_casts;
	public:
		TypeCasts(){
			m_casts = TargetableInstance::StaticTypeCasts::instance().get();
			InstanceStaticCast<EclassModelInstance, Renderable>::install( m_casts );
			InstanceStaticCast<EclassModelInstance, Transformable>::install( m_casts );
			InstanceStaticCast<EclassModelInstance, SelectionTestable>::install( m_casts );
			InstanceStaticCast<EclassModelInstance, Bounded>::install( m_casts );
			InstanceStaticCast<EclassModelInstance, ComponentSelectionTestable>::install( m_casts );
			InstanceStaticCast<EclassModelInstance, ComponentEditable>::install( m_casts );
			InstanceIdentityCast<EclassModelInstance>::install( m_casts );
		}
		InstanceTypeCastTable& get(){
			return m_casts;
		}
	};

	EclassModel& m_contained;
	// info_overlay corners, dragged in vertex mode to change uv0..uv3
	ObservedSelectable m_corners[4];
	mutable AABB m_aabb_component;
	mutable RenderablePointVector m_render_corners{ GL_POINTS };
	mutable RenderablePointVector m_render_selected{ GL_POINTS };
public:
	typedef LazyStatic<TypeCasts> StaticTypeCasts;

	STRING_CONSTANT( Name, "EclassModelInstance" );

	EclassModelInstance( const scene::Path& path, scene::Instance* parent, EclassModel& contained ) :
		TargetableInstance( path, parent, this, StaticTypeCasts::instance().get(), contained.getEntity(), *this ),
		TransformModifier( EclassModel::TransformChangedCaller( contained ), ApplyTransformCaller( *this ) ),
		m_contained( contained ),
		m_corners{ ObservedSelectable( SelectedChangedComponentCaller( *this ) ), ObservedSelectable( SelectedChangedComponentCaller( *this ) ),
		           ObservedSelectable( SelectedChangedComponentCaller( *this ) ), ObservedSelectable( SelectedChangedComponentCaller( *this ) ) }{
		m_contained.instanceAttach( Instance::path() );

		StaticRenderableConnectionLines::instance().attach( *this );
	}
	~EclassModelInstance(){
		StaticRenderableConnectionLines::instance().detach( *this );

		m_contained.instanceDetach( Instance::path() );
	}
	mutable Matrix4 m_rootTransform = g_matrix4_identity; // kept: the renderer keeps its address
	const Matrix4& rootTransform() const {
		m_rootTransform = Instance::parent() != nullptr ? Instance::parent()->localToWorld() : g_matrix4_identity;
		return m_rootTransform;
	}
	void renderSolid( Renderer& renderer, const VolumeTest& volume ) const override {
		m_contained.squadAbove( Instance::childBounds(), Instance::localToWorld() );
		m_contained.renderSolid( renderer, volume, Instance::localToWorld(), getSelectable().isSelected(), rootTransform() );
	}
	void renderWireframe( Renderer& renderer, const VolumeTest& volume ) const override {
		m_contained.renderWireframe( renderer, volume, Instance::localToWorld(), getSelectable().isSelected(), rootTransform() );
	}

	const AABB& localAABB() const override {
		return m_contained.overlayBounds();
	}
	// an overlay is also picked by clicking its quad, not only its small helper model
	void testSelect( Selector& selector, SelectionTest& test ) override {
		if ( const Vector3* corners = m_contained.overlayQuad() ) {
			test.BeginMesh( g_matrix4_identity, true );
			SelectionIntersection best;
			const IndexPointer::index_type indices[] = { 0, 1, 2, 3 };
			test.TestQuads( VertexPointer( corners[0].data(), sizeof( Vector3 ) ), IndexPointer( indices, 4 ), best );
			if ( best.valid() )
				selector.addIntersection( best );
		}
	}

	void selectedChangedComponent( const Selectable& selectable ){
		GlobalSelectionSystem().getObserver( SelectionSystem::eComponent )( selectable );
		GlobalSelectionSystem().onComponentSelection( *this, selectable );
	}
	typedef MemberCaller<EclassModelInstance, void(const Selectable&), &EclassModelInstance::selectedChangedComponent> SelectedChangedComponentCaller;

	// vertex mode points: an overlay's corners, a spot light's aim and cone rims
	std::vector<Vector3> handlePoints() const {
		if ( const Vector3* corners = m_contained.overlayQuad() )
			return { corners, corners + 4 };
		return m_contained.lightHandles( Instance::localToWorld() );
	}
	bool isSelectedComponents() const override {
		return std::ranges::any_of( m_corners, []( const ObservedSelectable& corner ){ return corner.isSelected(); } );
	}
	void setSelectedComponents( bool select, SelectionSystem::EComponentMode mode ) override {
		if ( mode == SelectionSystem::eVertex )
			for ( auto& corner : m_corners )
				corner.setSelected( select );
	}
	void testSelectComponents( Selector& selector, SelectionTest& test, SelectionSystem::EComponentMode mode ) override {
		const std::vector<Vector3> corners = handlePoints();
		if ( mode != SelectionSystem::eVertex )
			return;
		test.BeginMesh( g_matrix4_identity );
		for ( std::size_t i = 0; i < corners.size(); ++i ) {
			SelectionIntersection best;
			test.TestPoint( corners[i], best );
			if ( best.valid() )
				Selector_add( selector, m_corners[i], best );
		}
	}
	void gatherComponentsHighlight( std::vector<std::vector<Vector3>>& polygons, SelectionIntersection& intersection, SelectionTest& test, SelectionSystem::EComponentMode mode ) const override {
		const std::vector<Vector3> corners = handlePoints();
		if ( mode != SelectionSystem::eVertex )
			return;
		test.BeginMesh( g_matrix4_identity );
		for ( std::size_t i = 0; i < corners.size(); ++i ) {
			SelectionIntersection best;
			test.TestPoint( corners[i], best );
			if ( SelectionIntersection_closer( best, intersection ) ) {
				intersection = best;
				polygons.clear();
				polygons.emplace_back( std::initializer_list<Vector3>( { corners[i] } ) );
			}
		}
	}
	const AABB& getSelectedComponentsBounds() const override {
		m_aabb_component = AABB();
		const std::vector<Vector3> corners = handlePoints();
		for ( std::size_t i = 0; i < corners.size(); ++i )
			if ( m_corners[i].isSelected() )
				aabb_extend_by_point_safe( m_aabb_component, corners[i] );
		return m_aabb_component;
	}
	void gatherSelectedComponents( const Vector3Callback& callback ) const override {
		const std::vector<Vector3> corners = handlePoints();
		for ( std::size_t i = 0; i < corners.size(); ++i )
			if ( m_corners[i].isSelected() )
				callback( DoubleVector3( corners[i] ) );
	}
	void renderComponents( Renderer& renderer, const VolumeTest& volume ) const override {
		const std::vector<Vector3> corners = handlePoints();
		if ( GlobalSelectionSystem().ComponentMode() != SelectionSystem::eVertex || corners.empty() )
			return;
		// the module's own captures, released at its shutdown
		Shader* const point = CurveEdit::Type::instance().m_controlsShader;
		Shader* const selected = CurveEdit::Type::instance().m_selectedShader;
		m_render_corners.clear();
		m_render_selected.clear();
		for ( std::size_t i = 0; i < corners.size(); ++i ) {
			const Vertex3f vertex( corners[i].x(), corners[i].y(), corners[i].z() );
			if ( m_corners[i].isSelected() )
				m_render_selected.push_back( PointVertex( vertex, Colour4b( 0, 0, 255, 255 ) ) );
			else
				m_render_corners.push_back( PointVertex( vertex, Colour4b( 0, 255, 0, 255 ) ) );
		}
		for ( auto [shader, points] : { std::pair{ point, &m_render_corners }, std::pair{ selected, &m_render_selected } } ) {
			if ( !points->empty() ) {
				renderer.SetState( shader, Renderer::eWireframeOnly );
				renderer.SetState( shader, Renderer::eFullMaterials );
				renderer.addRenderable( *points, g_matrix4_identity );
			}
		}
	}

	void evaluateTransform(){
		if ( getType() == TRANSFORM_PRIMITIVE ) {
			m_contained.translate( getTranslation() );
			if( getRotation() != c_quaternion_identity ){
				m_contained.rotate( getRotation() );
			}
		}
		else { // vertex mode: an info_overlay's corners, a spot light's handles
			const bool selected[4] = { m_corners[0].isSelected(), m_corners[1].isSelected(), m_corners[2].isSelected(), m_corners[3].isSelected() };
			if ( m_contained.overlayQuad() != nullptr )
				m_contained.overlayEditCorners( calculateTransform(), selected );
			else
				m_contained.lightEditHandles( calculateTransform(), selected, Instance::localToWorld() );
		}
	}
	void applyTransform(){
		m_contained.revertTransform();
		evaluateTransform();
		m_contained.freezeTransform();
		m_contained.writeLightEdit();
	}
	typedef MemberCaller<EclassModelInstance, void(), &EclassModelInstance::applyTransform> ApplyTransformCaller;
};

class EclassModelNode final :
	public scene::Node::Symbiot,
	public scene::Instantiable,
	public scene::Cloneable,
	public scene::Traversable::Observer
{
	class TypeCasts
	{
		NodeTypeCastTable m_casts;
	public:
		TypeCasts(){
			NodeStaticCast<EclassModelNode, scene::Instantiable>::install( m_casts );
			NodeStaticCast<EclassModelNode, scene::Cloneable>::install( m_casts );
			NodeContainedCast<EclassModelNode, scene::Traversable>::install( m_casts );
			NodeContainedCast<EclassModelNode, Snappable>::install( m_casts );
			NodeContainedCast<EclassModelNode, TransformNode>::install( m_casts );
			NodeContainedCast<EclassModelNode, Entity>::install( m_casts );
			NodeContainedCast<EclassModelNode, Nameable>::install( m_casts );
			NodeContainedCast<EclassModelNode, Namespaced>::install( m_casts );
			NodeContainedCast<EclassModelNode, ModelSkin>::install( m_casts );
		}
		NodeTypeCastTable& get(){
			return m_casts;
		}
	};


	scene::Node m_node;
	InstanceSet m_instances;
	EclassModel m_contained;

	void construct(){
		m_contained.attach( this );
	}
	void destroy(){
		m_contained.detach( this );
	}

public:
	typedef LazyStatic<TypeCasts> StaticTypeCasts;

	scene::Traversable& get( NullType<scene::Traversable> ){
		return m_contained.getTraversable();
	}
	Snappable& get( NullType<Snappable> ){
		return m_contained;
	}
	TransformNode& get( NullType<TransformNode> ){
		return m_contained.getTransformNode();
	}
	Entity& get( NullType<Entity> ){
		return m_contained.getEntity();
	}
	Nameable& get( NullType<Nameable> ){
		return m_contained.getNameable();
	}
	Namespaced& get( NullType<Namespaced> ){
		return m_contained.getNamespaced();
	}
	ModelSkin& get( NullType<ModelSkin> ){
		return m_contained.getModelSkin();
	}

	EclassModelNode( EntityClass* eclass ) :
		m_node( this, this, StaticTypeCasts::instance().get(), GlobalSceneGraph().currentLayer() ),
		m_contained( eclass, m_node, InstanceSet::TransformChangedCaller( m_instances ), InstanceSetEvaluateTransform<EclassModelInstance>::Caller( m_instances ) ){
		construct();
	}
	EclassModelNode( const EclassModelNode& other ) :
		scene::Node::Symbiot( other ),
		scene::Instantiable( other ),
		scene::Cloneable( other ),
		scene::Traversable::Observer( other ),
		m_node( this, this, StaticTypeCasts::instance().get(), other.m_node.m_layer ),
		m_contained( other.m_contained, m_node, InstanceSet::TransformChangedCaller( m_instances ), InstanceSetEvaluateTransform<EclassModelInstance>::Caller( m_instances ) ){
		construct();
	}
	~EclassModelNode(){
		destroy();
	}
	void release() override {
		delete this;
	}
	scene::Node& node(){
		return m_node;
	}

	void insert( scene::Node& child ) override {
		m_instances.insert( child );
	}
	void erase( scene::Node& child ) override {
		m_instances.erase( child );
	}

	scene::Node& clone() const override {
		return ( new EclassModelNode( *this ) )->node();
	}

	scene::Instance* create( const scene::Path& path, scene::Instance* parent ) override {
		return new EclassModelInstance( path, parent, m_contained );
	}
	void forEachInstance( const scene::Instantiable::Visitor& visitor ) override {
		m_instances.forEachInstance( visitor );
	}
	void insert( scene::Instantiable::Observer* observer, const scene::Path& path, scene::Instance* instance ) override {
		m_instances.insert( observer, path, instance );
	}
	scene::Instance* erase( scene::Instantiable::Observer* observer, const scene::Path& path ) override {
		return m_instances.erase( observer, path );
	}
};

scene::Node& New_EclassModel( EntityClass* eclass ){
	return ( new EclassModelNode( eclass ) )->node();
}
