#pragma once

// textured polygons in world space, for entities that draw a material themselves:
// infodecal, info_overlay, func_water_analog's surface, ropes, beams

#include "irender.h"
#include "renderable.h"
#include "ishaders.h"
#include "igl.h"
#include "math/plane.h"
#include "string/string.h"
#include <algorithm>
#include <vector>

// a material drawn on polygons in world space: infodecal and info_overlay
class MaterialSurface final : public OpenGLRenderable
{
	CopiedString m_name;
	mutable Shader* m_shader = nullptr; // captured at first draw, with the GL context current
public:
	struct Polygon
	{
		Vector3 normal;
		std::vector<Vector3> points; // clockwise seen from the front: radiant's front face is GL_CW
		std::vector<Vector2> uvs;
		Vector4 colour{ 1, 1, 1, 1 }; // used when the surface is tinted (beams, steam)
	};
	bool m_tinted = false;
	bool m_onFace = false; // a decal or overlay lying on a brush face: pulled toward the viewer in depth, as Hammer does
	bool m_additive = false; // added onto what's behind (glowing sprites), whatever the material's blend
	std::vector<Polygon> m_polygons;

	~MaterialSurface(){
		materialChanged( "" );
	}
	void materialChanged( const char* value ){
		if ( m_shader != nullptr )
			GlobalShaderCache().release( m_name.c_str() );
		m_shader = nullptr;
		m_name = "";
		if ( !string_empty( value ) ) {
			std::string name = std::string( "materials/" ) + value;
			std::replace( name.begin(), name.end(), '\\', '/' );
			std::transform( name.begin(), name.end(), name.begin(), ::tolower );
			m_name = name.c_str();
		}
	}
	const char* name() const {
		return m_name.c_str();
	}
	Shader* shader() const {
		if ( m_shader == nullptr && !m_name.empty() )
			m_shader = GlobalShaderCache().capture( m_name.c_str() );
		return m_shader;
	}
	void render( RenderStateFlags state ) const override {
		if ( m_onFace ) { // the 0.1 unit off the face is lost to depth precision far away
			gl().glEnable( GL_POLYGON_OFFSET_FILL );
			gl().glPolygonOffset( -1, -4 );
		}
		// additive over the material's own blend (env_sprite's rendermode decides a Sprite material's blend)
		GLint blendSrc = 0, blendDst = 0;
		GLboolean blend = false, alphaTest = false, depthWrite = true;
		if ( m_additive ) {
			blend = gl().glIsEnabled( GL_BLEND );
			alphaTest = gl().glIsEnabled( GL_ALPHA_TEST );
			gl().glGetIntegerv( GL_BLEND_SRC, &blendSrc );
			gl().glGetIntegerv( GL_BLEND_DST, &blendDst );
			gl().glGetBooleanv( GL_DEPTH_WRITEMASK, &depthWrite );
			gl().glEnable( GL_BLEND );
			gl().glDisable( GL_ALPHA_TEST );
			gl().glBlendFunc( GL_SRC_ALPHA, GL_ONE );
			gl().glDepthMask( GL_FALSE );
		}
		// the renderer caches the current colour; leave it as found or later draws take our tint
		GLfloat colour[4];
		if ( m_tinted )
			gl().glGetFloatv( GL_CURRENT_COLOR, colour );
		for ( const Polygon& polygon : m_polygons ) {
			if ( m_tinted )
				gl().glColor4fv( vector4_to_array( polygon.colour ) );
			gl().glBegin( GL_POLYGON );
			gl().glNormal3fv( vector3_to_array( polygon.normal ) );
			for ( std::size_t i = 0; i < polygon.points.size(); ++i ) {
				gl().glTexCoord2f( polygon.uvs[i].x(), polygon.uvs[i].y() );
				gl().glVertex3fv( vector3_to_array( polygon.points[i] ) );
			}
			gl().glEnd();
		}
		if ( m_tinted )
			gl().glColor4fv( colour );
		if ( m_onFace )
			gl().glDisable( GL_POLYGON_OFFSET_FILL );
		if ( m_additive ) {
			gl().glBlendFunc( blendSrc, blendDst );
			if ( !blend )
				gl().glDisable( GL_BLEND );
			if ( alphaTest )
				gl().glEnable( GL_ALPHA_TEST );
			gl().glDepthMask( depthWrite );
		}
	}
	// transform: kept by the caller, the renderer keeps its address
	void draw( Renderer& renderer, const Matrix4& transform = g_matrix4_identity ) const {
		if ( !m_polygons.empty() && shader() != nullptr ) {
			renderer.SetState( m_shader, Renderer::eFullMaterials );
			renderer.addRenderable( *this, transform );
		}
	}
};

// the part of a convex polygon on the back side of a plane (Sutherland-Hodgman)
inline std::vector<Vector3> polygon_clipped( const std::vector<Vector3>& polygon, const Plane3& plane ){
	std::vector<Vector3> clipped;
	for ( std::size_t i = 0; i < polygon.size(); ++i ) {
		const Vector3& a = polygon[i];
		const Vector3& b = polygon[( i + 1 ) % polygon.size()];
		const float da = plane3_distance_to_point( plane, a );
		const float db = plane3_distance_to_point( plane, b );
		if ( da <= 0 )
			clipped.push_back( a );
		if ( ( da < 0 && db > 0 ) || ( da > 0 && db < 0 ) )
			clipped.push_back( a + ( b - a ) * ( da / ( da - db ) ) );
	}
	return clipped;
}

// the face's texture right (s) and down (t) as seen from the front: floors/ceilings keep world x as right, walls keep world z up
inline void faceAxes( const Vector3& normal, Vector3& s, Vector3& t ){
	const Vector3 s0 = std::fabs( normal.z() ) > 0.7071f
	                   ? Vector3( 1, 0, 0 ) - normal * normal.x()
	                   : vector3_cross( normal, Vector3( 0, 0, -1 ) );
	s = vector3_normalised( s0 );
	t = vector3_cross( s, normal );
}

// a polygon facing the viewer (point it toward "normal", radiant's front is clockwise)
inline void polygon_face( std::vector<Vector3>& points, std::vector<Vector2>& uvs, const Vector3& normal ){
	if ( points.size() > 2 && vector3_dot( vector3_cross( points[1] - points[0], points[2] - points[1] ), normal ) > 0 ) {
		std::reverse( points.begin(), points.end() );
		std::reverse( uvs.begin(), uvs.end() );
	}
}

// a strip along a polyline, turned toward the viewer: ropes and beams; v runs along it, vPerUnit per world unit
inline void surface_addRibbon( MaterialSurface& surface, const std::vector<Vector3>& line, float width, const Vector3& viewer,
                               float vPerUnit, const Vector4& colour = Vector4( 1, 1, 1, 1 ) ){
	float v = 0;
	for ( std::size_t i = 0; i + 1 < line.size(); ++i ) {
		const Vector3 a = line[i], b = line[i + 1];
		const Vector3 toViewer = viewer - ( a + b ) * 0.5f;
		Vector3 side = vector3_cross( b - a, toViewer );
		if ( vector3_length( side ) == 0 )
			continue;
		side = vector3_normalised( side ) * ( width * 0.5f );
		const float v1 = v + vector3_length( b - a ) * vPerUnit;
		MaterialSurface::Polygon& polygon = surface.m_polygons.emplace_back();
		polygon.normal = vector3_normalised( toViewer );
		polygon.points = { a - side, a + side, b + side, b - side };
		polygon.uvs = { Vector2( 0, v ), Vector2( 1, v ), Vector2( 1, v1 ), Vector2( 0, v1 ) };
		polygon.colour = colour;
		polygon_face( polygon.points, polygon.uvs, polygon.normal );
		v = v1;
	}
}

// a square sprite of half size "radius" facing the viewer: particles
inline void surface_addSprite( MaterialSurface& surface, const Vector3& centre, float radius, const Vector3& viewer, const Vector4& colour,
                               const Vector4& uv = Vector4( 0, 0, 1, 1 ), float roll = 0 ){ // uv: u0 v0 u1 v1, a sprite-sheet frame
	const Vector3 toViewer = viewer - centre;
	if ( vector3_length( toViewer ) == 0 )
		return;
	const Vector3 n = vector3_normalised( toViewer );
	Vector3 right = vector3_cross( n, Vector3( 0, 0, 1 ) );
	right = vector3_length( right ) < 0.01f ? Vector3( 1, 0, 0 ) : vector3_normalised( right );
	Vector3 up = vector3_cross( right, n );
	if ( roll != 0 ) { // turned in the view plane
		const float c = std::cos( roll ), s = std::sin( roll );
		const Vector3 r0 = right;
		right = r0 * c + up * s;
		up = up * c - r0 * s;
	}
	MaterialSurface::Polygon& polygon = surface.m_polygons.emplace_back();
	polygon.normal = n;
	right *= radius;
	const Vector3 u = up * radius;
	polygon.points = { centre - right + u, centre + right + u, centre + right - u, centre - right - u };
	polygon.uvs = { Vector2( uv[0], uv[1] ), Vector2( uv[2], uv[1] ), Vector2( uv[2], uv[3] ), Vector2( uv[0], uv[3] ) };
	polygon.colour = colour;
	polygon_face( polygon.points, polygon.uvs, polygon.normal );
}

// a material key value as MaterialSurface takes it: no "materials/" folder, no .vmt/.spr extension
inline std::string material_keyName( const char* value ){
	std::string name( value );
	std::replace( name.begin(), name.end(), '\\', '/' );
	if ( name.size() > 10 && std::equal( name.begin(), name.begin() + 10, "materials/", []( char a, char b ){ return std::tolower( a ) == b; } ) )
		name.erase( 0, 10 );
	for ( const char* ext : { ".vmt", ".spr" } )
		if ( name.size() > 4 && string_equal_nocase( name.c_str() + name.size() - 4, ext ) )
			name.resize( name.size() - 4 );
	return name;
}

