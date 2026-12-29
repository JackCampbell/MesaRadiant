#pragma once

// prop_door_rotating: where it swings, forward and back, drawn while selected

#include "irender.h"
#include "renderable.h"
#include "render.h"
#include "scenelib.h"
#include "entitylib.h"
#include "string/string.h"
#include "math/pi.h"
#include <cmath>
#include <utility>
#include <vector>
#include <algorithm>

// the box of an entity's model, in entity space: its child instance's
inline AABB Instance_modelBounds( const scene::Instance& instance ){
	struct Walker final : scene::Graph::Walker {
		AABB& bounds;
		std::size_t depth;
		Walker( AABB& bounds, std::size_t depth ) : bounds( bounds ), depth( depth ){}
		bool pre( const scene::Path& path, scene::Instance& child ) const override {
			if ( path.size() == depth + 1 ) {
				if ( const Bounded* bounded = Instance_getBounded( child ) )
					aabb_extend_by_aabb_safe( bounds, bounded->localAABB() );
				return false;
			}
			return true;
		}
	};
	AABB bounds;
	GlobalSceneGraph().traverse_subgraph( Walker( bounds, instance.path().size() ), instance.path() );
	return bounds;
}

class DoorSwing
{
	static constexpr const char* c_forward = "<0.2 1 0.3>";
	static constexpr const char* c_back = "<0.3 0.6 1>";
	Shader* m_forwardShader = nullptr;
	Shader* m_backShader = nullptr;
	mutable RenderablePointVector m_forward{ GL_LINES }, m_back{ GL_LINES };
public:
	explicit DoorSwing( const char* classname ){
		if ( string_equal_nocase( classname, "prop_door_rotating" ) ) {
			m_forwardShader = GlobalShaderCache().capture( c_forward );
			m_backShader = GlobalShaderCache().capture( c_back );
		}
	}
	~DoorSwing(){
		if ( m_forwardShader != nullptr ) {
			GlobalShaderCache().release( c_forward );
			GlobalShaderCache().release( c_back );
		}
	}
	DoorSwing( const DoorSwing& ) = delete;
	DoorSwing& operator=( const DoorSwing& ) = delete;
	bool enabled() const {
		return m_forwardShader != nullptr;
	}
	// as the game's CPropDoorRotating: it turns about z through its origin, `distance` degrees (0 is 90); forward is
	// -distance, back +distance, swapped when the hinge is on its left; opendir 1 only forward, 2 only back
	struct Swing {
		Vector3 mins, maxs, far; // far: the corner farthest from the hinge, in 2D
		float forward, back;     // degrees about z
		bool showForward, showBack;
	};
	static Swing swing( const EntityKeyValues& entity, const AABB& model, int dragged = 0 ){ // dragged: a handle drag's distance
		float distance = dragged;
		if ( dragged == 0 )
			string_parse_float( entity.getKeyValue( "distance" ), distance );
		distance = distance == 0 ? 90 : std::fabs( distance );
		int opendir = 0;
		string_parse_int( entity.getKeyValue( "opendir" ), opendir );
		Swing w;
		w.mins = model.origin - model.extents;
		w.maxs = model.origin + model.extents;
		w.far = vector3_length( Vector3( w.mins.x(), w.mins.y(), 0 ) ) > vector3_length( Vector3( w.maxs.x(), w.maxs.y(), 0 ) ) ? w.mins : w.maxs;
		w.forward = -distance;
		w.back = distance;
		if ( w.far.y() < 0 ) // on the entity's right (-y) the hinge is on its left
			std::swap( w.forward, w.back );
		w.showForward = opendir != 2;
		w.showBack = opendir != 1;
		return w;
	}
	static Vector3 swung( const Swing& w, float degrees ){ // the far edge on the floor, opened that far
		const float a = degrees_to_radians( degrees ), c = std::cos( a ), s = std::sin( a );
		return Vector3( w.far.x() * c - w.far.y() * s, w.far.x() * s + w.far.y() * c, w.mins.z() );
	}
	// vertex mode handles, in entity space: the far edge opened forward, then back, those opendir allows
	std::vector<Vector3> handles( const EntityKeyValues& entity, const AABB& model ) const {
		std::vector<Vector3> points;
		if ( !enabled() || !aabb_valid( model ) )
			return points;
		const Swing w = swing( entity, model );
		if ( w.showForward )
			points.push_back( swung( w, w.forward ) );
		if ( w.showBack )
			points.push_back( swung( w, w.back ) );
		return points;
	}
	// a handle dragged to `local`: the door's `distance`, the angle from closed to there, whole degrees 1..180
	static int distanceTo( const EntityKeyValues& entity, const AABB& model, const Vector3& local ){
		const Swing w = swing( entity, model );
		const float closed = std::atan2( w.far.y(), w.far.x() ), opened = std::atan2( local.y(), local.x() );
		float degrees = std::fabs( radians_to_degrees( opened - closed ) );
		if ( degrees > 180 )
			degrees = 360 - degrees;
		return std::clamp( int( std::lround( degrees ) ), 1, 180 );
	}
	void render( Renderer& renderer, const EntityKeyValues& entity, const Matrix4& localToWorld, const AABB& model, int dragged = 0 ) const {
		if ( !enabled() || !aabb_valid( model ) )
			return;
		const Swing w = swing( entity, model, dragged );
		const Vector3 mins = w.mins, maxs = w.maxs, far = w.far;
		const float forward = w.forward, back = w.back;
		const auto build = [&]( RenderablePointVector& lines, float degrees ){
			lines.clear();
			const float a = degrees_to_radians( degrees ), c = std::cos( a ), s = std::sin( a );
			const auto turned = [&]( float x, float y, float z ){ return PointVertex( Vertex3f( x * c - y * s, x * s + y * c, z ) ); };
			const float xs[4] = { mins.x(), maxs.x(), maxs.x(), mins.x() }, ys[4] = { mins.y(), mins.y(), maxs.y(), maxs.y() };
			for ( int i = 0; i < 4; ++i ) { // the door's box, opened
				const int j = ( i + 1 ) % 4;
				for ( const float z : { mins.z(), maxs.z() } ) {
					lines.push_back( turned( xs[i], ys[i], z ) );
					lines.push_back( turned( xs[j], ys[j], z ) );
				}
				lines.push_back( turned( xs[i], ys[i], mins.z() ) );
				lines.push_back( turned( xs[i], ys[i], maxs.z() ) );
			}
			const float radius = vector3_length( Vector3( far.x(), far.y(), 0 ) ), start = std::atan2( far.y(), far.x() );
			for ( int i = 0; i < 24; ++i ) // the swing of its far edge, on the floor
				for ( const int k : { i, i + 1 } ) {
					const float b = start + a * k / 24;
					lines.push_back( PointVertex( Vertex3f( radius * std::cos( b ), radius * std::sin( b ), mins.z() ) ) );
				}
		};
		renderer.PushState();
		renderer.Highlight( Renderer::ePrimitive, false );
		for ( const auto& [shader, lines, degrees, shown] : { std::tuple( m_forwardShader, &m_forward, forward, w.showForward ),
		                                                     std::tuple( m_backShader, &m_back, back, w.showBack ) } ) {
			if ( !shown )
				continue;
			build( *lines, degrees );
			renderer.SetState( shader, Renderer::eWireframeOnly );
			renderer.SetState( shader, Renderer::eFullMaterials );
			renderer.addRenderable( *lines, localToWorld );
		}
		renderer.PopState();
	}
};
