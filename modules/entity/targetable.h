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

#include <set>
#include <map>

#include "cullable.h"
#include "math/frustum.h"
#include "renderable.h"

#include "math/line.h"
#include "render.h"
#include "generic/callback.h"
#include "selectionlib.h"
#include "entitylib.h"
#include "eclasslib.h"
#include "stringio.h"
#include "materialsurface.h"
#include "particles.h"
#include <map>
#include "texturelib.h"
#include "math/pi.h"
#include "stream/stringstream.h"
#include "iscenegraph.h"
#include "signal/isignal.h"
#include <chrono>

inline float entity_effectTime(){
	static const auto start = std::chrono::steady_clock::now();
	return std::chrono::duration<float>( std::chrono::steady_clock::now() - start ).count();
}
inline float g_effectLastDrawn = -1;
extern bool g_entityGameView; // Game View: what the player sees, no editor helpers

// scene changes so far, for effects that sit on the brushes around them (env_fire's floor): a cheap "anything moved?"
inline unsigned g_entitySceneChanges = 0;
inline void entity_sceneChanged(){
	++g_entitySceneChanges;
}
inline unsigned entity_sceneChangeCount(){
	static const bool hooked = ( AddSceneChangeCallback( FreeCaller<void(), entity_sceneChanged>() ), true );
	return hooked ? g_entitySceneChanges : 0;
}

class Targetable
{
public:
	virtual const Vector3& world_position() const = 0;
	virtual Vector3 world_origin() const { return world_position(); } // the entity's origin (rope endpoints)
	virtual std::string key( const char* name ) const { return {}; } // a key of the targeted entity
};

typedef std::set<Targetable*> targetables_t;

extern const char* g_targetable_nameKey;

targetables_t* getTargetables( const char* targetname );
Vector3 entity_dropToFloor( const Vector3& origin, float reach, bool* found = nullptr );
// a ray from origin along dir (normalised); distance: its reach, then how far it went
struct EntityRay { Vector3 origin, dir; float distance; Vector3 normal{ 0, 0, 1 }; bool hit = false; };
// each ray's nearest brush, displacement or model, as the game's world trace finds it (its normal faces the ray)
void entity_raycast( std::vector<EntityRay>& rays );
bool entity_filteredBesidesGameView( Entity& entity ); // filters.h
#if 0
class EntityConnectionLine : public OpenGLRenderable
{
public:
	Vector3 start;
	Vector3 end;

	void render( RenderStateFlags state ) const {
		float s1[2], s2[2];
		Vector3 dir( vector3_subtracted( end, start ) );
		double len = vector3_length( dir );
		vector3_scale( dir, 8.0 * ( 1.0 / len ) );
		s1[0] = dir[0] - dir[1];
		s1[1] = dir[0] + dir[1];
		s2[0] = dir[0] + dir[1];
		s2[1] = -dir[0] + dir[1];

		gl().glBegin( GL_LINES );

		gl().glVertex3fv( vector3_to_array( start ) );
		gl().glVertex3fv( vector3_to_array( end ) );

		len *= 0.0625; // half / 8

		Vector3 arrow( start );
		for ( unsigned int i = 0, count = ( len < 32 ) ? 1 : static_cast<unsigned int>( len * 0.0625 ); i < count; ++i )
		{
			vector3_add( arrow, vector3_scaled( dir, ( len < 32 ) ? len : 32 ) );
			gl().glVertex3fv( vector3_to_array( arrow ) );
			gl().glVertex3f( arrow[0] + s1[0], arrow[1] + s1[1], arrow[2] + dir[2] );
			gl().glVertex3fv( vector3_to_array( arrow ) );
			gl().glVertex3f( arrow[0] + s2[0], arrow[1] + s2[1], arrow[2] + dir[2] );
		}

		gl().glEnd();
	}
};
#endif
class TargetedEntity
{
	Targetable& m_targetable;
	targetables_t* m_targets;

	void construct(){
		if ( m_targets != 0 ) {
			m_targets->insert( &m_targetable );
		}
	}
	void destroy(){
		if ( m_targets != 0 ) {
			m_targets->erase( &m_targetable );
		}
	}
public:
	TargetedEntity( Targetable& targetable )
		: m_targetable( targetable ), m_targets( getTargetables( "" ) ){
		construct();
	}
	~TargetedEntity(){
		destroy();
	}
	void targetnameChanged( const char* name ){
		destroy();
		m_targets = getTargetables( name );
		construct();
	}
	typedef MemberCaller<TargetedEntity, void(const char*), &TargetedEntity::targetnameChanged> TargetnameChangedCaller;
};


class TargetingEntity
{
	targetables_t* m_targets;
public:
	TargetingEntity() :
		m_targets( getTargetables( "" ) ){
	}
	void targetChanged( const char* target ){
		m_targets = getTargetables( target );
	}
	typedef MemberCaller<TargetingEntity, void(const char*), &TargetingEntity::targetChanged> TargetChangedCaller;

	typedef targetables_t::iterator iterator;

	iterator begin() const {
		if ( m_targets == 0 ) {
			return iterator();
		}
		return m_targets->begin();
	}
	iterator end() const {
		if ( m_targets == 0 ) {
			return iterator();
		}
		return m_targets->end();
	}
	size_t size() const {
		if ( m_targets == 0 ) {
			return 0;
		}
		return m_targets->size();
	}
	bool empty() const {
		return m_targets == 0 || m_targets->empty();
	}
};



template<typename Functor>
void TargetingEntity_forEach( const TargetingEntity& targets, const Functor& functor ){
	for ( const auto *targetable : targets )
	{
		functor( targetable->world_position() );
	}
}

typedef std::map<std::size_t, TargetingEntity> TargetingEntities;

template<typename Functor>
void TargetingEntities_forEach( const TargetingEntities& targetingEntities, const Functor& functor, bool positions = true ){
	for ( const auto& [ index, entity ] : targetingEntities )
	{
		if ( positions || index < 1000 || index == std::size_t( -1 ) ) // 1000+: env_soundscape's positionN
			TargetingEntity_forEach( entity, functor );
	}
}

class TargetLinesPushBack
{
	RenderablePointVector& m_targetLines;
	const Vector3& m_worldPosition;
	const VolumeTest& m_volume;
public:
	TargetLinesPushBack( RenderablePointVector& targetLines, const Vector3& worldPosition, const VolumeTest& volume ) :
		m_targetLines( targetLines ), m_worldPosition( worldPosition ), m_volume( volume ){
	}
	void operator()( const Vector3& worldPosition ) const {
		Vector3 dir( worldPosition - m_worldPosition );//end - start
		const double len = vector3_length( dir );
		if ( len != 0 && m_volume.TestLine( segment_for_startend( m_worldPosition, worldPosition ) ) ) {
			m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( m_worldPosition ) ) );
			m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( worldPosition ) ) );

			const Vector3 mid( ( worldPosition + m_worldPosition ) * .5f );
			//vector3_normalise( dir );
			dir *= ( 1.0 / len );
			Vector3 hack( 0.57735f, 0.57735f, 0.57735f );
			int maxI = 0;
			float max = 0;
			for ( int i = 0; i < 3; ++i ){
				if ( dir[i] < 0 ){
					hack[i] *= -1;
				}
				if ( std::fabs( dir[i] ) > max ){
					maxI = i;
					max = std::fabs( dir[i] );
				}
			}
			hack[maxI] *= -1;

			const Vector3 ort( vector3_cross( dir, hack ) );
			//vector3_normalise( ort );
			Vector3 wing1( mid - dir * 12.f + ort * 6.f );
			Vector3 wing2( wing1 - ort * 12.f );

			if( len <= 512 || len > 768 ){
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( mid ) ) );
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( wing1 ) ) );
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( mid ) ) );
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( wing2 ) ) );
			}
			if( len > 512 ){
				const Vector3 wing1_delta( mid - wing1 );
				const Vector3 wing2_delta( mid - wing2 );
				Vector3 point( m_worldPosition + dir * 256.f );
				wing1 = point - wing1_delta;
				wing2 = point - wing2_delta;
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( point ) ) );
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( wing1 ) ) );
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( point ) ) );
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( wing2 ) ) );
				point =  worldPosition - dir * 256.f;
				wing1 = point - wing1_delta;
				wing2 = point - wing2_delta;
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( point ) ) );
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( wing1 ) ) );
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( point ) ) );
				m_targetLines.push_back( PointVertex( reinterpret_cast<const Vertex3f&>( wing2 ) ) );
			}
		}
	}
};

class TargetKeys : public Entity::Observer
{
	TargetingEntities m_targetingEntities;
	Callback<void()> m_targetsChanged;

	bool readTargetKey( const char* key, std::size_t& index ){
		if ( string_equal_n( key, "target", 6 ) ) {
			index = 0;
			if ( string_empty( key + 6 ) || string_parse_size( key + 6, index ) ) {
				return true;
			}
		}
		if ( string_equal( key, "killtarget" ) ) {
			index = -1;
			return true;
		}
		if ( string_equal_nocase( key, "altpath" ) ) { // path_track's alternate path
			index = 500;
			return true;
		}
		if ( string_equal_n( key, "position", 8 ) && string_parse_size( key + 8, index ) ) { // env_soundscape's sound positions
			index += 1000;
			return true;
		}
		return false;
	}
public:
	void setTargetsChanged( const Callback<void()>& targetsChanged ){
		m_targetsChanged = targetsChanged;
	}
	void targetsChanged(){
		m_targetsChanged();
	}

	void insert( const char* key, EntityKeyValue& value ) override {
		std::size_t index;
		if ( readTargetKey( key, index ) ) {
			TargetingEntities::iterator i = m_targetingEntities.insert( TargetingEntities::value_type( index, TargetingEntity() ) ).first;
			value.attach( TargetingEntity::TargetChangedCaller( ( *i ).second ) );
			targetsChanged();
		}
	}
	void erase( const char* key, EntityKeyValue& value ) override {
		std::size_t index;
		if ( readTargetKey( key, index ) ) {
			TargetingEntities::iterator i = m_targetingEntities.find( index );
			value.detach( TargetingEntity::TargetChangedCaller( ( *i ).second ) );
			m_targetingEntities.erase( i );
			targetsChanged();
		}
	}
	const TargetingEntities& get() const {
		return m_targetingEntities;
	}
};


#if 0
class RenderableTargetingEntity
{
	TargetingEntity& m_targets;
	mutable RenderablePointVector m_target_lines;
public:
	static Shader* m_state;

	RenderableTargetingEntity( TargetingEntity& targets )
		: m_targets( targets ), m_target_lines( GL_LINES ){
	}
	void compile( const VolumeTest& volume, const Vector3& world_position ) const {
		m_target_lines.clear();
		m_target_lines.reserve( m_targets.size() * 14 );
		TargetingEntity_forEach( m_targets, TargetLinesPushBack( m_target_lines, world_position, volume ) );
	}
	void render( Renderer& renderer, const VolumeTest& volume, const Vector3& world_position ) const {
		if ( !m_targets.empty() ) {
			compile( volume, world_position );
			if ( !m_target_lines.empty() ) {
				renderer.addRenderable( m_target_lines, g_matrix4_identity );
			}
		}
	}
};
#endif
class RenderableTargetingEntities
{
	const TargetingEntities& m_targets;
	mutable RenderablePointVector m_target_lines;
public:
//static Shader* m_state;

	RenderableTargetingEntities( const TargetingEntities& targets )
		: m_targets( targets ), m_target_lines( GL_LINES ){
	}
	void compile( const VolumeTest& volume, const Vector3& world_position, bool positions ) const {
		m_target_lines.clear();
		TargetingEntities_forEach( m_targets, TargetLinesPushBack( m_target_lines, world_position, volume ), positions );
	}
	// env_soundscape's position lines only while it is selected: a map has dozens across it
	void render( Renderer& renderer, const VolumeTest& volume, const Vector3& world_position, bool selected = true ) const {
		if ( !m_targets.empty() ) {
			compile( volume, world_position, selected );
			if ( !m_target_lines.empty() ) {
				renderer.addRenderable( m_target_lines, g_matrix4_identity );
			}
		}
	}
};


class TargetableInstance :
	public SelectableInstance,
	public Targetable,
	public Entity::Observer
{
	mutable Vertex3f m_position;
	EntityKeyValues& m_entity;
	TargetKeys m_targeting;
	TargetedEntity m_targeted;
	RenderableTargetingEntities m_renderable;
	TargetingEntity m_nextKey; // keyframe_rope / move_rope: the next rope point
	TargetingEntity m_beamStart, m_beamEnd; // env_beam's LightningStart, LightningEnd
	mutable RenderablePointVector m_rope{ GL_LINES };
	mutable MaterialSurface m_ropeSurface, m_effect;
	mutable std::string m_fireSystem;
	mutable Vector3 m_fireFrom{ 1e9f, 0, 0 }, m_fireAt;
	mutable unsigned m_fireScene = 0; // entity_sceneChangeCount() when it was found
	mutable ParticleCollision m_collision; // what its particles hit
	mutable std::map<std::string, std::vector<Vector3>> m_ropes; // ropes at rest, by what they were simulated from
	mutable CopiedString m_ropeMaterial, m_effectMaterial;
	mutable std::map<std::string, MaterialSurface> m_particles; // by material
public:

	TargetableInstance(
	    const scene::Path& path,
	    scene::Instance* parent,
	    void* instance,
	    InstanceTypeCastTable& casts,
	    EntityKeyValues& entity,
	    Targetable& targetable
	) :
		SelectableInstance( path, parent, instance, casts ),
		m_entity( entity ),
		m_targeted( targetable ),
		m_renderable( m_targeting.get() ){
		m_entity.attach( *this );
		m_entity.attach( m_targeting );
		m_effect.m_tinted = true;
	}
	~TargetableInstance(){
		m_entity.detach( m_targeting );
		m_entity.detach( *this );
	}

	void setTargetsChanged( const Callback<void()>& targetsChanged ){
		m_targeting.setTargetsChanged( targetsChanged );
	}
	void targetsChanged(){
		m_targeting.targetsChanged();
	}

	void insert( const char* key, EntityKeyValue& value ) override {
		if ( string_equal( key, g_targetable_nameKey ) ) {
			value.attach( TargetedEntity::TargetnameChangedCaller( m_targeted ) );
		}
		if ( string_equal_nocase( key, "NextKey" ) ) {
			value.attach( TargetingEntity::TargetChangedCaller( m_nextKey ) );
		}
		if ( string_equal_nocase( key, "LightningStart" ) ) {
			value.attach( TargetingEntity::TargetChangedCaller( m_beamStart ) );
		}
		if ( string_equal_nocase( key, "LightningEnd" ) || string_equal_nocase( key, "LaserTarget" ) ) {
			value.attach( TargetingEntity::TargetChangedCaller( m_beamEnd ) );
		}
	}
	void erase( const char* key, EntityKeyValue& value ) override {
		if ( string_equal( key, g_targetable_nameKey ) ) {
			value.detach( TargetedEntity::TargetnameChangedCaller( m_targeted ) );
		}
		if ( string_equal_nocase( key, "NextKey" ) ) {
			value.detach( TargetingEntity::TargetChangedCaller( m_nextKey ) );
			m_nextKey.targetChanged( "" );
		}
		if ( string_equal_nocase( key, "LightningStart" ) ) {
			value.detach( TargetingEntity::TargetChangedCaller( m_beamStart ) );
			m_beamStart.targetChanged( "" );
		}
		if ( string_equal_nocase( key, "LightningEnd" ) || string_equal_nocase( key, "LaserTarget" ) ) {
			value.detach( TargetingEntity::TargetChangedCaller( m_beamEnd ) );
			m_beamEnd.targetChanged( "" );
		}
	}

	std::string key( const char* name ) const override {
		return keyValueNocase( name );
	}
	const Vector3& world_position() const override {
#if 1
		const AABB& bounds = Instance::worldAABB();
		if ( aabb_valid( bounds ) ) {
			return bounds.origin;
		}
#else
		const AABB& childBounds = Instance::childBounds();
		if ( aabb_valid( childBounds ) ) {
			return childBounds.origin;
		}
#endif
		return localToWorld().t().vec3();
	}

	Vector3 world_origin() const override {
		return localToWorld().t().vec3();
	}

	void render( Renderer& renderer, const VolumeTest& volume ) const {
		renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eWireframeOnly );
		renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eFullMaterials );
		m_renderable.render( renderer, volume, world_position(), getSelectable().isSelected() );
		renderPathTube( renderer );
		if ( getSelectable().isSelected() )
			renderHelpers( renderer, volume );
	}
	// Source keys are case-insensitive: an FGD's sphere(range) reads a map's "Range"
	std::string keyValueNocase( const char* key ) const {
		if ( const char* value = m_entity.getKeyValue( key ); !string_empty( value ) )
			return value;
		struct Find : public Entity::Visitor {
			const char* m_key;
			std::string m_value;
			void visit( const char* key, const char* value ) override {
				if ( string_equal_nocase( key, m_key ) )
					m_value = value;
			}
		} find;
		find.m_key = key;
		m_entity.forEachKeyValue( find );
		return find.m_value;
	}
	// the FGD's sphere(), line() and wirebox() helpers of a selected entity, as Hammer draws them
	mutable RenderablePointVector m_helpers{ GL_LINES };
	void renderHelpers( Renderer& renderer, const VolumeTest& volume ) const {
		const EntityClass& eclass = m_entity.getEntityClass();
		m_helpers.clear();
		const Vector3 origin = world_origin();
		for ( const CopiedString& key : eclass.m_spheres ) {
			float radius = 0;
			if ( !string_parse_float( keyValueNocase( key.c_str() ).c_str(), radius ) || radius <= 0 )
				continue;
			for ( int axis = 0; axis < 3; ++axis ) // three rings: a circle in each 2D view
				for ( int i = 0; i < 32; ++i )
					for ( const int j : { i, i + 1 } ) {
						const float a = c_2pi * j / 32;
						Vector3 p( 0, 0, 0 );
						p[( axis + 1 ) % 3] = std::cos( a ) * radius;
						p[( axis + 2 ) % 3] = std::sin( a ) * radius;
						m_helpers.push_back( PointVertex( vertex3f_for_vector3( origin + p ) ) );
					}
		}
		for ( const CopiedString& key : eclass.m_lines )
			if ( const char* name = m_entity.getKeyValue( key.c_str() ); !string_empty( name ) )
				if ( const targetables_t* targets = getTargetables( name ) )
					for ( const Targetable* target : *targets )
						TargetLinesPushBack( m_helpers, world_position(), volume )( target->world_position() );
		if ( !eclass.m_wireboxMins.empty() ) {
			Vector3 mins, maxs;
			if ( string_parse_vector3( m_entity.getKeyValue( eclass.m_wireboxMins.c_str() ), mins )
			  && string_parse_vector3( m_entity.getKeyValue( eclass.m_wireboxMaxs.c_str() ), maxs ) ) {
				const auto corner = [&]( int i ){
					return PointVertex( vertex3f_for_vector3( origin + Vector3( i & 1 ? maxs.x() : mins.x(), i & 2 ? maxs.y() : mins.y(), i & 4 ? maxs.z() : mins.z() ) ) );
				};
				for ( int i = 0; i < 8; ++i )
					for ( const int bit : { 1, 2, 4 } )
						if ( !( i & bit ) ) {
							m_helpers.push_back( corner( i ) );
							m_helpers.push_back( corner( i | bit ) );
						}
			}
		}
		if ( !m_helpers.empty() )
			renderer.addRenderable( m_helpers, g_matrix4_identity );
	}
	// path_track: Hammer's cylinder() helper, a tube from this track's radius to its next and alternate tracks' radius
	mutable RenderablePointVector m_pathTube{ GL_LINES };
	void renderPathTube( Renderer& renderer ) const {
		if ( !string_equal_nocase( m_entity.getClassName(), "path_track" ) )
			return;
		const float radius = std::max( 0.f, float( atof( keyValueNocase( "radius" ).c_str() ) ) );
		m_pathTube.clear();
		const Vector3 start = world_position(); // where its target lines start
		const auto tube = [&]( const Vector3& end, float farRadius ){
			if ( radius <= 0 && farRadius <= 0 )
				return;
			const Vector3 dir = end - start;
			if ( vector3_length( dir ) < 1 )
				return;
			const Vector3 d = vector3_normalised( dir );
			const Vector3 u = vector3_normalised( vector3_cross( d, std::fabs( d.z() ) > 0.9f ? Vector3( 1, 0, 0 ) : Vector3( 0, 0, 1 ) ) );
			const Vector3 v = vector3_cross( d, u );
			const auto at = [&]( bool far, int i ){
				const float a = c_2pi * i / 16;
				return PointVertex( vertex3f_for_vector3( ( far ? end : start ) + ( u * std::cos( a ) + v * std::sin( a ) ) * ( far ? farRadius : radius ) ) );
			};
			for ( int i = 0; i < 16; ++i ) {
				for ( const bool far : { false, true } ) { // a ring at each end
					m_pathTube.push_back( at( far, i ) );
					m_pathTube.push_back( at( far, i + 1 ) );
				}
				if ( i % 4 == 0 ) { // and four lines along it
					m_pathTube.push_back( at( false, i ) );
					m_pathTube.push_back( at( true, i ) );
				}
			}
		};
		for ( const auto& [ index, targets ] : m_targeting.get() )
			if ( index == 0 || index == 500 )
				for ( Targetable* target : targets )
					tube( target->world_position(), std::max( 0.f, float( atof( target->key( "radius" ).c_str() ) ) ) );
		if ( !m_pathTube.empty() )
			renderer.addRenderable( m_pathTube, g_matrix4_identity );
	}
	float keyFloat( const char* key, float fallback ) const {
		const char* value = m_entity.getKeyValue( key );
		return string_empty( value ) ? fallback : float( atof( value ) );
	}
	Vector4 keyColour() const { // rendercolor and renderamt
		Vector3 c( 255, 255, 255 );
		string_parse_vector3( m_entity.getKeyValue( "rendercolor" ), c );
		return Vector4( c / 255.f, keyFloat( "renderamt", 255 ) / 255.f );
	}
	void setMaterial( MaterialSurface& surface, CopiedString& current, const std::string& name ) const {
		if ( !string_equal( current.c_str(), name.c_str() ) ) {
			current = name.c_str();
			surface.materialChanged( name.c_str() );
		}
	}
	// whether the effect runs when the map starts, by what its FGD class says: a start key (start_active, InitialState,
	// StartDisabled, its default when unset) and a "Start On" spawnflag, all that it has; with none it's always on,
	// but for the one-shot env_explosion and env_splash
	bool filteredBesidesGameView() const {
		return entity_filteredBesidesGameView( m_entity );
	}
	bool startsOn() const {
		const EntityClass& eclass = m_entity.getEntityClass();
		bool known = false, on = true;
		for ( const auto& [ key, attr ] : eclass.m_attributes ) {
			const bool active = string_equal_nocase( key.c_str(), "start_active" ) || string_equal_nocase( key.c_str(), "InitialState" );
			const bool disabled = string_equal_nocase( key.c_str(), "StartDisabled" );
			if ( !active && !disabled )
				continue;
			const char* value = m_entity.getKeyValue( key.c_str() );
			const bool set = atoi( string_empty( value ) ? attr.m_value.c_str() : value ) != 0;
			known = true;
			on &= active ? set : !set;
		}
		if ( const auto flags = eclass.flags.find( "spawnflags" ); flags != eclass.flags.end() ) {
			const int spawnflags = atoi( m_entity.getKeyValue( "spawnflags" ) );
			for ( std::size_t bit = 0; bit < flags->second.flags.size(); ++bit )
				if ( string_equal_nocase( flags->second.flags[bit].displayName.c_str(), "Start On" ) ) {
					known = true;
					on &= ( spawnflags & ( 1 << bit ) ) != 0;
				}
		}
		if ( !known )
			return !string_equal_nocase( m_entity.getClassName(), "env_explosion" ) && !string_equal_nocase( m_entity.getClassName(), "env_splash" );
		return on;
	}
	const char* particleSystemName() const { // the .pcf system this entity shows, or null
		const char* classname = m_entity.getClassName();
		const char* name = string_equal_nocase( classname, "info_particle_system" ) ? m_entity.getKeyValue( "effect_name" )
		                 : string_equal_nocase( classname, "env_particle_tesla" ) ? m_entity.getKeyValue( "particletesla" )
		                 : string_equal_nocase( classname, "env_particle_beam" ) ? m_entity.getKeyValue( "particlebeam" ) : "";
		if ( string_equal_nocase( classname, "env_fire" ) && !string_equal( m_entity.getKeyValue( "firetype" ), "1" ) ) {
			// the game's choice (c_fire_smoke.cpp): one system per 36 units of firesize, "_smoke" unless spawnflag 2 (Smokeless)
			static const char* sizes[] = { "tiny", "small", "medium", "large" };
			const int size = std::clamp( int( std::atof( m_entity.getKeyValue( "firesize" ) ) / 36 ), 0, 3 );
			const bool smokeless = ( std::atoi( m_entity.getKeyValue( "spawnflags" ) ) & 2 ) != 0;
			m_fireSystem = std::string( "env_fire_" ) + sizes[size] + ( smokeless ? "" : "_smoke" );
			name = m_fireSystem.c_str();
		}
		// env_explosion: BMS's explosion is a particle system, not its fireball sprite (fx_explosion.cpp); none with No Fireball
		if ( string_equal_nocase( classname, "env_explosion" ) && !( std::atoi( m_entity.getKeyValue( "spawnflags" ) ) & 4 ) )
			name = "grenade_explosion_01";
		return string_empty( name ) ? nullptr : name;
	}
	static float effectTime(){
		return entity_effectTime();
	}
	static float random01( unsigned k ){
		k = ( k ^ 61 ) ^ ( k >> 16 );
		k *= 9;
		k ^= k >> 4;
		k *= 0x27d4eb2d;
		k ^= k >> 15;
		return ( k & 0xffffff ) / float( 0x1000000 );
	}
	static float textureHeight( const MaterialSurface& surface ){
		const Shader* shader = surface.shader();
		return shader != nullptr && shader->getTexture().height > 0 ? float( shader->getTexture().height ) : 64.f;
	}

	// a keyframe_rope / move_rope at rest, as the game's client simulates it (c_rope.cpp, rope_physics.cpp): `nodes` points
	// on springs that only pull, each (span + Slack - 100) / (nodes - 1) long, gravity 1500, 50 steps a second damped by
	// 0.98, three spring passes a step, the ends locked but for a Dangling end; run 10 s (the game hangs it 5 s and keeps
	// simulating), then Subdiv points between nodes on its Catmull-Rom spline (Barbed: the game's zigzag of t 1.5 -0.5 0.5)
	// A Collide or Dangling rope stops 2 units over the brushes below each node (the game's Collide traces each move).
	// ponytail: no wind gusts or swinging; the floor is found once per change of the rope (brushes moved later aren't
	// seen), straight down from the line between its ends, and only for Collide and Dangling ropes (others pass through,
	// as in the game)
	static std::vector<Vector3> ropeAtRest( const Vector3& start, const Vector3& end, int nodes, float slack, bool dangling,
	                                        bool floors, int subdiv, bool barbed ){
		std::vector<Vector3> pos( nodes ), prev;
		for ( int i = 0; i < nodes; ++i )
			pos[i] = start + ( end - start ) * ( float( i ) / ( nodes - 1 ) );
		prev = pos;
		const float spring = std::max( 0.f, ( float( vector3_length( end - start ) ) + slack - 100 ) / ( nodes - 1 ) );
		std::vector<float> floor( nodes, -1e30f );
		const auto simulate = [&]( int steps ){
			for ( int step = 0; step < steps; ++step ) {
				for ( int i = 0; i < nodes; ++i ) {
					const Vector3 p = pos[i];
					pos[i] += ( pos[i] - prev[i] ) * 0.98f - Vector3( 0, 0, 1500 * 0.02f * 0.02f * 0.5f );
					prev[i] = p;
				}
				for ( int pass = 0; pass < 3; ++pass ) {
					for ( int i = 0; i + 1 < nodes; ++i ) {
						Vector3 to = pos[i] - pos[i + 1];
						const float length = vector3_length( to );
						if ( length > spring && length > 0 ) {
							to *= 1 - spring / length;
							pos[i] -= to * 0.5f;
							pos[i + 1] += to * 0.5f;
						}
					}
					for ( int i = 0; i < nodes; ++i )
						pos[i].z() = std::max( pos[i].z(), floor[i] + 2 );
					pos[0] = start;
					if ( !dangling )
						pos.back() = end;
				}
			}
		};
		simulate( 500 );
		if ( floors ) { // the brushes between each sagging node and the rope's line, then let it settle on them
			bool found = false;
			for ( int i = 1; i < nodes; ++i ) {
				const float top = ( dangling ? start.z() : start.z() + ( end.z() - start.z() ) * i / ( nodes - 1 ) ) - 1;
				if ( pos[i].z() >= top )
					continue;
				bool hit;
				const Vector3 at = entity_dropToFloor( Vector3( pos[i].x(), pos[i].y(), top ), top - pos[i].z() + 2, &hit );
				if ( hit )
					floor[i] = at.z(), found = true;
			}
			if ( found )
				simulate( 250 );
		}
		std::vector<float> ts; // the game's subdivisions: (t, t^2, t^3) of each point between two nodes
		if ( barbed )
			ts = { 1.5f, -0.5f, 0.5f };
		else
			for ( int i = 0; i < std::clamp( subdiv, 0, 7 ); ++i )
				ts.push_back( float( i + 1 ) / ( std::clamp( subdiv, 0, 7 ) + 1 ) );
		std::vector<Vector3> points;
		for ( int i = 0; i < nodes; ++i ) {
			points.push_back( pos[i] );
			if ( i == nodes - 1 )
				break;
			const Vector3 &p1 = pos[std::max( i - 1, 0 )], &p2 = pos[i], &p3 = pos[i + 1], &p4 = pos[std::min( i + 2, nodes - 1 )];
			const Vector3 t3 = ( p1 * -1 + p2 * 3 + p3 * -3 + p4 ) * 0.5f, t2 = ( p1 * 2 + p2 * -5 + p3 * 4 - p4 ) * 0.5f, t1 = ( p3 - p1 ) * 0.5f;
			for ( const float t : ts )
				points.push_back( p2 + t1 * t + t2 * ( t * t ) + t3 * ( t * t * t ) );
		}
		return points;
	}
	// forward, left, up of the entity's "angles" (Source's AngleVectors, left = -right)
	void angleAxes( Vector3 axes[3] ) const {
		Vector3 angles( 0, 0, 0 );
		string_parse_vector3( m_entity.getKeyValue( "angles" ), angles );
		const float p = degrees_to_radians( angles.x() ), y = degrees_to_radians( angles.y() ), r = degrees_to_radians( angles.z() );
		const float sp = std::sin( p ), cp = std::cos( p ), sy = std::sin( y ), cy = std::cos( y ), sr = std::sin( r ), cr = std::cos( r );
		axes[0] = Vector3( cp * cy, cp * sy, -sp );
		axes[1] = Vector3( sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp );
		axes[2] = Vector3( cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp );
	}

	// Source rope from this point to its NextKey (ropeAtRest), drawn in 3D as a strip of RopeMaterial "Width" wide; env_beam's
	// line between LightningStart and LightningEnd; and, while selected, the effects of env_beam, env_steam and the rest,
	// from the game's client code
	// ponytail: the effects are redrawn continuously while selected, from closed forms of their motion
	void renderRope( Renderer& renderer, const VolumeTest& volume ) const {
		const bool solid = volume.fill();
		const Vector3 viewer = volume.getViewer();
		const char* classname = m_entity.getClassName();
		const bool laser = string_equal_nocase( classname, "env_laser" );
		const bool beam = laser || string_equal_nocase( classname, "env_beam" ), steam = string_equal_nocase( classname, "env_steam" );
		const bool smoke = string_equal_nocase( classname, "env_smokestack" );
		// sprite effects of their own (see below): which one, 0 none
		const int sprites = string_equal_nocase( classname, "env_spark" ) ? 1
		                  : string_equal_nocase( classname, "env_splash" ) ? 3 : string_equal_nocase( classname, "env_smoketrail" ) ? 4
		                  : string_equal_nocase( classname, "env_fire" ) && string_equal( m_entity.getKeyValue( "firetype" ), "1" ) ? 5 : 0;
		const char* particleSystem = particleSystemName();
		if ( m_nextKey.empty() && !beam && !steam && !smoke && sprites == 0 && particleSystem == nullptr )
			return;
		m_rope.clear();
		m_ropeSurface.m_polygons.clear();
		m_effect.m_polygons.clear();
		for ( auto& [name, surface] : m_particles )
			surface.m_polygons.clear();
		const auto line = [&]( const Vector3& a, const Vector3& b ){
			if ( g_entityGameView && m_nextKey.empty() ) // a beam's helper line; a rope's is the rope
				return;
			m_rope.push_back( PointVertex( vertex3f_for_vector3( a ) ) );
			m_rope.push_back( PointVertex( vertex3f_for_vector3( b ) ) );
		};

		if ( !m_nextKey.empty() ) {
			const Vector3 start = world_position(); // where its target lines start
			const char* material = m_entity.getKeyValue( "RopeMaterial" );
			setMaterial( m_ropeSurface, m_ropeMaterial, material_keyName( string_empty( material ) ? "cable/cable" : material ) );
			const bool textured = solid && m_ropeSurface.shader() != nullptr;
			// "TextureScale": the texture is 4 pixels per unit, more stretches it
			const float vPerUnit = 4.f / ( textureHeight( m_ropeSurface ) * std::max( 0.01f, keyFloat( "TextureScale", 1 ) ) );
			// the game's keys (rope.cpp): Type 0 10 nodes, 1 4, 2 2 (5 without the key); Slack and Subdiv as given, 0 and 2 without
			const char* type = m_entity.getKeyValue( "Type" );
			const int nodes = string_empty( type ) ? 5 : atoi( type ) == 0 ? 10 : atoi( type ) == 1 ? 4 : 2;
			const float slack = keyFloat( "Slack", 0 );
			const int subdiv = int( keyFloat( "Subdiv", 2 ) );
			const bool dangling = atoi( m_entity.getKeyValue( "Dangling" ) ) == 1, barbed = atoi( m_entity.getKeyValue( "Barbed" ) ) == 1;
			const bool floors = dangling || atoi( m_entity.getKeyValue( "Collide" ) ) == 1;
			decltype( m_ropes ) ropes;
			for ( const auto *target : m_nextKey ) {
				const Vector3 end = target->world_origin();
				if ( vector3_length( end - start ) == 0 )
					continue;
				const std::string key = StringStream<256>( start.x(), ' ', start.y(), ' ', start.z(), ' ', end.x(), ' ', end.y(), ' ', end.z(), ' ',
				                                          nodes, ' ', slack, ' ', subdiv, ' ', dangling, barbed, floors ).c_str();
				const auto found = m_ropes.find( key ); // simulated once per change
				const std::vector<Vector3>& points = ropes[key] = found != m_ropes.end() ? found->second
				                                                 : ropeAtRest( start, end, nodes, slack, dangling, floors, subdiv, barbed );
				if ( textured )
					surface_addRibbon( m_ropeSurface, points, std::max( 0.5f, keyFloat( "Width", 2 ) ), viewer, vPerUnit );
				else
					for ( std::size_t i = 0; i + 1 < points.size(); ++i )
						line( points[i], points[i + 1] );
			}
			m_ropes.swap( ropes );
		}

		// selected, or in Game View every effect in sight that is on when the map starts
		// ponytail: Game View plays those within 4096 units of the camera; a dense map's many systems cost frame time
		// in sight: a beam's whole length, not just the box at its origin
		AABB sight = Instance::worldAABB();
		if ( beam && !m_beamEnd.empty() ) {
			aabb_extend_by_point_safe( sight, laser || m_beamStart.empty() ? world_origin() : ( *m_beamStart.begin() )->world_origin() );
			aabb_extend_by_point_safe( sight, ( *m_beamEnd.begin() )->world_origin() );
		}
		extern bool g_entityWarmUp;
		const bool animate = solid && ( g_entityWarmUp || getSelectable().isSelected()
		                     || ( g_entityGameView && startsOn() && vector3_length( sight.origin - viewer ) < 4096 + vector3_length( sight.extents )
		                          && volume.TestAABB( sight ) != c_volumeOutside ) );
		bool particlesDrawn = false;
		const auto sprite = [&]( const char* material, const Vector3& centre, float radius, const Vector4& colour, float roll = 0 ){
			MaterialSurface& surface = m_particles[material];
			if ( surface.m_polygons.empty() && string_empty( surface.name() ) ) {
				surface.m_tinted = true;
				surface.m_additive = !string_equal_prefix_nocase( material, "particle/" ); // the game adds its temp-entity sprites, not smoke puffs
				surface.materialChanged( material_keyName( material ).c_str() );
			}
			surface_addSprite( surface, centre, radius, viewer, colour, Vector4( 0, 0, 1, 1 ), roll );
			particlesDrawn = true;
		};
		const auto forwardAxis = [&]{
			Vector3 angles( 0, 0, 0 );
			string_parse_vector3( m_entity.getKeyValue( "angles" ), angles );
			const float pitch = degrees_to_radians( angles.x() ), yaw = degrees_to_radians( angles.y() );
			return Vector3( std::cos( pitch ) * std::cos( yaw ), std::cos( pitch ) * std::sin( yaw ), -std::sin( pitch ) );
		};
		if ( beam ) {
			const Vector3 start = laser || m_beamStart.empty() ? world_origin() : ( *m_beamStart.begin() )->world_origin();
			if ( !m_beamEnd.empty() ) {
				const Vector3 end = ( *m_beamEnd.begin() )->world_origin();
				line( start, end );
				const float length = vector3_length( end - start );
				const char* texture = m_entity.getKeyValue( "texture" );
				setMaterial( m_effect, m_effectMaterial, material_keyName( string_empty( texture ) ? "sprites/laserbeam" : texture ) );
				if ( animate && length > 0 ) {
					// NoiseAmplitude 0..255 shakes the beam sideways, new shape 20 times a second
					const Vector3 dir = ( end - start ) / length;
					Vector3 side = vector3_cross( dir, Vector3( 0, 0, 1 ) );
					side = vector3_length( side ) < 0.01f ? Vector3( 1, 0, 0 ) : vector3_normalised( side );
					const Vector3 up = vector3_cross( side, dir );
					const float amplitude = keyFloat( "NoiseAmplitude", 0 ) * length / 200.f;
					const unsigned seed = unsigned( effectTime() * 20 ) * 977;
					const int segments = amplitude > 0 ? 24 : 1;
					std::vector<Vector3> points;
					for ( int i = 0; i <= segments; ++i ) {
						const float t = float( i ) / segments;
						const float shake = ( i == 0 || i == segments ) ? 0 : amplitude;
						points.push_back( start + ( end - start ) * t
						                  + side * ( ( random01( seed + i * 2 ) - 0.5f ) * shake )
						                  + up * ( ( random01( seed + i * 2 + 1 ) - 0.5f ) * shake ) );
					}
					// the game draws BoltWidth (env_laser: width) * 2 units wide (beamdraw.cpp); kept at least ~2 pixels so a thin
					// laser does not vanish between pixels without the game's antialiasing
					// ponytail: the pixel size assumes a 90 degree, 1000 pixel view
					const float minWidth = vector3_length( ( start + end ) * 0.5f - viewer ) * 0.003f;
					surface_addRibbon( m_effect, points, std::max( minWidth, keyFloat( laser ? "width" : "BoltWidth", 2 ) * 2 ), viewer, 1.f / 64.f, keyColour() );
					if ( const char* endSprite = m_entity.getKeyValue( "EndSprite" ); laser && !string_empty( endSprite ) )
						sprite( endSprite, end, 8, keyColour() );
				}
			}
		}
		// a stream of particles born `rate` a second and living `life` seconds: puff(age, seed) for each one alive
		const auto stream = [&]( float rate, float life, int most, const auto& puff ){
			const int count = std::clamp( int( rate * life ), 1, most );
			const float time = effectTime();
			for ( int k = 0; k < count; ++k ) {
				const float t = time + life * k / count;
				puff( std::fmod( t, life ), unsigned( k ) * 7919 + unsigned( t / life ) * 104729 );
			}
		};
		if ( steam && animate ) { // env_steam (c_steamjet.cpp)
			Vector3 axes[3];
			angleAxes( axes );
			const float speed = std::max( 1.f, keyFloat( "Speed", 120 ) ), spread = keyFloat( "SpreadSpeed", 15 );
			const float life = std::max( 0.05f, keyFloat( "JetLength", 80 ) / speed );
			const float startSize = keyFloat( "StartSize", 10 ), endSize = keyFloat( "EndSize", 25 ), rollSpeed = keyFloat( "RollSpeed", 8 );
			setMaterial( m_effect, m_effectMaterial, string_equal( m_entity.getKeyValue( "type" ), "1" ) ? "sprites/heatwave" : "particle/particle_smokegrenade" );
			const Vector4 colour = keyColour();
			const Vector3 origin = world_origin();
			stream( keyFloat( "Rate", 26 ), life, 200, [&]( float age, unsigned seed ){
				const Vector3 velocity = axes[0] * speed - axes[1] * ( ( random01( seed ) * 2 - 1 ) * spread ) + axes[2] * ( ( random01( seed + 1 ) * 2 - 1 ) * spread );
				Vector4 c = colour;
				c.w() *= std::sin( float( c_pi ) * age / life );
				// the game lerps the size by the particle's age in seconds, not its fraction of life
				surface_addSprite( m_effect, origin + velocity * age, startSize + ( endSize - startSize ) * age, viewer, c, Vector4( 0, 0, 1, 1 ),
				                   random01( seed + 2 ) * 2 * float( c_pi ) + ( random01( seed + 3 ) * 2 - 1 ) * rollSpeed * age ); // RollSpeed: radians a second
			} );
		}
		if ( smoke && animate ) {
			// env_smokestack (c_smokestack.cpp, not episodic): SmokeMaterial puffs on a BaseSpread circle, rising Speed along
			// the entity's up, SpreadSpeed sideways, the wind (WindAngle, WindSpeed) accelerating them, Twist turning them about
			// the origin, rolling up to Roll degrees a second, StartSize -> EndSize, alpha a cosine bump squared past the middle
			// ponytail: Twist turns each puff's whole offset; the game turns its position each tick but not its velocity
			Vector3 axes[3];
			angleAxes( axes );
			const float speed = std::max( 1.f, keyFloat( "Speed", 30 ) ), spread = keyFloat( "SpreadSpeed", 15 ), base = keyFloat( "BaseSpread", 20 );
			const float life = std::max( 0.05f, keyFloat( "JetLength", 180 ) / speed );
			const float startSize = keyFloat( "StartSize", 20 ), endSize = keyFloat( "EndSize", 30 ), roll = keyFloat( "Roll", 0 ), twist = keyFloat( "Twist", 0 );
			const float windYaw = degrees_to_radians( keyFloat( "WindAngle", 0 ) );
			const Vector3 wind = Vector3( std::cos( windYaw ), std::sin( windYaw ), 0 ) * keyFloat( "WindSpeed", 0 );
			const char* material = m_entity.getKeyValue( "SmokeMaterial" );
			setMaterial( m_effect, m_effectMaterial, material_keyName( string_empty( material ) ? "particle/SmokeStack" : material ) );
			const Vector4 colour = keyColour();
			const Vector3 origin = world_origin();
			stream( keyFloat( "Rate", 20 ), life, 200, [&]( float age, unsigned seed ){
				const float f = age / life, a = random01( seed ) * 2 * float( c_pi );
				const Vector3 right = -axes[1];
				const Vector3 velocity = right * ( ( random01( seed + 1 ) * 2 - 1 ) * spread ) + axes[0] * ( ( random01( seed + 2 ) * 2 - 1 ) * spread ) + axes[2] * speed;
				Vector3 offset = right * ( std::cos( a ) * base ) + axes[0] * ( std::sin( a ) * base ) + velocity * age + wind * ( 0.5f * age * age );
				if ( twist != 0 ) {
					const float turn = -degrees_to_radians( twist * age ), c = std::cos( turn ), s = std::sin( turn );
					offset = Vector3( offset.x() * c - offset.y() * s, offset.x() * s + offset.y() * c, offset.z() );
				}
				float alpha = std::cos( -float( c_pi ) + f * 2 * float( c_pi ) ) * 0.5f + 0.5f;
				if ( f > 0.5f )
					alpha *= alpha;
				surface_addSprite( m_effect, origin + offset, startSize + ( endSize - startSize ) * f, viewer, Vector4( colour.x(), colour.y(), colour.z(), colour.w() * alpha ),
				                   Vector4( 0, 0, 1, 1 ), degrees_to_radians( ( random01( seed + 3 ) * 2 - 1 ) * roll * age ) );
			} );
		}

		// the game's own sprite effects (BMS client code), looping while selected
		// ponytail: closed forms of their motion, no collisions; env_spark bursts every 0.1 + MaxDelay / 2 s, the game's mean
		// of its random interval; world lighting of the splash and smoke isn't sampled
		if ( sprites != 0 && animate ) {
			const Vector3 origin = world_origin();
			const float time = effectTime();
			// a particle thrown at v0 with gravity g and velocity damping d (1/s): where it is and how fast at age t
			const auto ballistic = []( const Vector3& v0, float g, float d, float t, Vector3& position, Vector3& velocity ){
				if ( d <= 0 ) {
					position = v0 * t - Vector3( 0, 0, 0.5f * g * t * t );
					velocity = v0 - Vector3( 0, 0, g * t );
					return;
				}
				const Vector3 fall( 0, 0, g / d ), e = ( v0 + fall ) * std::exp( -d * t );
				position = ( v0 + fall - e ) / d - fall * t;
				velocity = e - fall;
			};
			// a CTrailParticles streak (fx_sparks.cpp): from the particle forward along its velocity times length, shrinking
			// with its life, no wider than long
			const auto streak = [&]( const Vector3& at, const Vector3& velocity, float length, float width, float f, const Vector4& colour ){
				const Vector3 tail = velocity * std::max( 0.01f, length * ( 1 - f ) );
				surface_addRibbon( m_effect, { at, at + tail }, std::min( width, float( vector3_length( tail ) ) ), viewer, 1.f / 64.f, colour );
			};
			if ( sprites == 1 ) { // env_spark: FX_ElectricSpark (fx_sparks.cpp)
				const int magnitude = std::max( 1, int( keyFloat( "Magnitude", 1 ) ) ), trail = std::max( 1, int( keyFloat( "TrailLength", 1 ) ) );
				const Vector3 dirAdd = ( atoi( m_entity.getKeyValue( "spawnflags" ) ) & 512 ) ? forwardAxis() : Vector3( 0, 0, 0 ); // Directional
				const float delay = keyFloat( "MaxDelay", 0 ) > 0 ? keyFloat( "MaxDelay", 0 ) : 1, slot = 0.1f + delay * 0.5f;
				setMaterial( m_effect, m_effectMaterial, "effects/spark" );
				for ( int b = 0; b * slot < magnitude * 2.f && b < 40; ++b ) {
					const int burst = int( time / slot ) - b;
					const float age = time - burst * slot;
					if ( burst < 0 )
						break;
					const auto r = [&]( unsigned i ){ return random01( unsigned( burst ) * 7919 + i ); };
					const int big = std::min( 64, int( magnitude * magnitude * ( 2 + 2 * r( 0 ) ) ) ), small = std::min( 128, int( magnitude * ( 16 + 17 * r( 1 ) ) ) );
					for ( int k = 0; k < big + small; ++k ) {
						const auto rk = [&]( unsigned i ){ return r( 10 + k * 8 + i ); };
						const bool isBig = k < big;
						const float life = magnitude * ( isBig ? 1 + rk( 0 ) : 0.1f + 0.1f * rk( 0 ) );
						if ( age > life )
							continue;
						Vector3 dir( rk( 1 ) * 2 - 1, rk( 2 ) * 2 - 1, isBig ? 0.5f + 0.5f * rk( 3 ) : rk( 3 ) * 2 - 1 );
						dir = dir + dirAdd * ( isBig ? 2.f : 1.f );
						dir = vector3_length( dir ) > 0 ? vector3_normalised( dir ) : Vector3( 0, 0, 1 );
						Vector3 at, velocity;
						ballistic( dir * ( isBig ? 64 + 236 * rk( 4 ) : 128 + 128 * rk( 4 ) ), isBig ? 800 : 400, isBig ? 0.3f : 0, age, at, velocity );
						streak( origin + at, velocity, trail * ( isBig ? 0.02f + 0.03f * rk( 5 ) : 0.02f + 0.01f * rk( 5 ) ), isBig ? 2 + 3 * rk( 6 ) : 2 + 2 * rk( 6 ),
						        age / life, Vector4( 1, 1, 1, 1 ) );
					}
					if ( age < 0.2f ) { // the caps: a flare and a dim glow, 0.2 s
						sprite( "effects/yellowflare_noz", origin, magnitude * ( 4 + 4 * r( 2 ) ) * ( 1 - age / 0.2f ), Vector4( 1, 1, 1, 1 ) );
						const float glow = ( 32 + 32 * r( 3 ) ) / 255;
						sprite( "effects/yellowflare_noz", origin, magnitude * ( 32 + 32 * r( 4 ) ) * ( 1 - age / 0.2f ), Vector4( glow, glow, glow, glow * ( 1 - age / 0.2f ) ) );
					}
				}
			}
			else if ( sprites == 3 ) { // env_splash: FX_GunshotSplash (fx_water.cpp), every 1.5 s
				const float scale = std::min( 4.f, keyFloat( "scale", 8 ) / 8 ), age = std::fmod( time, 1.5f );
				const auto r = [&]( unsigned i ){ return random01( unsigned( time / 1.5f ) * 7919 + i ); };
				setMaterial( m_effect, m_effectMaterial, "effects/splash2" );
				for ( int k = 0; k < 16; ++k ) { // drops: streaks, gravity 800, damped 2
					const auto rk = [&]( unsigned i ){ return r( 10 + k * 8 + i ); };
					const float life = 0.25f + 0.25f * rk( 0 );
					if ( age > life )
						continue;
					Vector3 v = Vector3( rk( 1 ) * 1.6f - 0.8f, rk( 2 ) * 1.6f - 0.8f, 1 + rk( 3 ) * 1.6f - 0.8f ) * ( ( 150 + 150 * rk( 4 ) ) * scale );
					v.z() += ( 32 + 32 * rk( 5 ) ) * scale;
					Vector3 at, velocity;
					ballistic( v, 800, 2, age, at, velocity );
					const float c = 0.75f + 0.5f * rk( 6 );
					streak( origin + Vector3( ( rk( 7 ) * 16 - 8 ) * scale, ( r( 200 + k ) * 16 - 8 ) * scale, 0 ) + at, velocity, 0.025f + 0.025f * r( 300 + k ), 1 + 2 * r( 400 + k ),
					        age / life, Vector4( std::min( 1.f, c ), std::min( 1.f, c ), std::min( 1.f, c ), 1 ) );
				}
				for ( int i = 0; i < 8; ++i ) { // the gout: velocity decaying to 1/10000 in 3 s, gravity 800, gone under the surface
					const auto ri = [&]( unsigned j ){ return r( 500 + i * 8 + j ); };
					Vector3 v = vector3_normalised( Vector3( ri( 0 ) * 0.4f - 0.2f, ri( 1 ) * 0.4f - 0.2f, ri( 2 ) * 0.4f - 0.2f + 4 + 2 * ri( 3 ) ) ) * ( 50 * scale * ( 8 - i ) );
					Vector3 at, velocity;
					ballistic( v, 800, -std::log( 0.0001f ) / 3, age, at, velocity );
					const float size = 24 * scale * ( 1 - 0.5f * ( 7 - i ) / 7.f ), radius = size + size * age / 2;
					const float alpha = ( 255 - ( 255 - 32 ) * ( 7 - i ) / 7.f ) / 255 * std::clamp( 1 + at.z() / ( radius * 0.5f ), 0.f, 1.f );
					if ( at.z() > -radius * 0.5f && alpha > 0 )
						sprite( "effects/splash2", origin + at, radius, Vector4( 1, 1, 1, alpha ), degrees_to_radians( ri( 4 ) * 360 + ( ri( 5 ) * 8 - 4 ) * age * 57.3f ) );
				}
			}
			else if ( sprites == 4 ) { // env_smoketrail at rest (c_smoke_trail.cpp): puffs thrown minspeed..maxspeed plus mindirectedspeed..
				// maxdirectedspeed forward, startsize -> endsize, startcolor (+-20 %) darkening to black, opacity (+-25 %) a sine bump
				const float life = std::max( 0.1f, keyFloat( "lifetime", 5 ) );
				const float minSpeed = keyFloat( "minspeed", 2 ), maxSpeed = keyFloat( "maxspeed", 4 ), radius = keyFloat( "spawnradius", 2 );
				const float minDirected = keyFloat( "mindirectedspeed", 0 ), maxDirected = keyFloat( "maxdirectedspeed", 0 );
				const float startSize = keyFloat( "startsize", 35 ), endSize = keyFloat( "endsize", 55 ), opacity = keyFloat( "opacity", 0.5f );
				Vector3 c0( 0.5f, 0.5f, 0.5f );
				string_parse_vector3( m_entity.getKeyValue( "startcolor" ), c0 );
				if ( c0.x() > 1 || c0.y() > 1 || c0.z() > 1 ) c0 = c0 / 255.f; // the FGD writes 0..255
				const float brightest = std::max( 0.001f, std::max( c0.x(), std::max( c0.y(), c0.z() ) ) );
				const Vector3 forward = forwardAxis();
				stream( std::clamp( keyFloat( "spawnrate", 10 ), 1.f, 60.f ), life, 150, [&]( float age, unsigned seed ){
					const float f = age / life;
					const Vector3 at = Vector3( random01( seed ) * 2 - 1, random01( seed + 1 ) * 2 - 1, random01( seed + 2 ) * 2 - 1 ) * radius;
					const Vector3 velocity = Vector3( random01( seed + 3 ) * 2 - 1, random01( seed + 4 ) * 2 - 1, random01( seed + 5 ) * 2 - 1 ) * ( minSpeed + ( maxSpeed - minSpeed ) * random01( seed + 6 ) )
					                         + forward * ( minDirected + ( maxDirected - minDirected ) * random01( seed + 7 ) );
					Vector3 c = c0 + c0 / brightest * ( random01( seed + 8 ) * 0.4f - 0.2f );
					c = Vector3( std::clamp( c.x(), 0.f, 1.f ), std::clamp( c.y(), 0.f, 1.f ), std::clamp( c.z(), 0.f, 1.f ) ) * ( 1 - f );
					const float alpha = std::clamp( opacity * ( 0.75f + 0.5f * random01( seed + 9 ) ), 0.f, 1.f ) * std::sin( float( c_pi ) * f );
					sprite( random01( seed + 10 ) < 0.5f ? "particle/particle_smokegrenade" : "particle/particle_noisesphere", origin + at + velocity * age,
					        startSize + ( endSize - startSize ) * f, Vector4( c.x(), c.y(), c.z(), alpha ), degrees_to_radians( random01( seed + 11 ) * 360 ) + ( random01( seed + 12 ) * 2 - 1 ) * age );
				} );
			}
			else if ( sprites == 5 ) { // env_fire, Plasma (c_plasma.cpp): animated plasma flames and a fire_floor glow with the game's flicker
				// ponytail: the game's sprite scale is firesize itself; here firesize is the flames' height
				const float size = std::max( 8.f, keyFloat( "firesize", 64 ) );
				const float flicker = 0.1f * ( std::sin( time * 10000 ) + 0.5f * std::sin( time * 2000 ) - 0.5f * std::cos( time * 8000 ) );
				for ( int i = 0; i < 6; ++i ) { // six flames, each smaller, spread out on random headings
					const float scale = i == 0 ? 1 : 1 - i / 6.f, heading = random01( 77 + i ) * 2 * float( c_pi );
					const Vector3 out = i == 0 ? Vector3( 0, 0, 0 ) : Vector3( std::cos( heading ), std::sin( heading ), 0 ) * ( size * scale * 0.3f );
					sprite( "sprites/plasma1", origin + out + Vector3( 0, 0, size * scale * 0.45f ), size * scale * 0.5f, Vector4( 1, 1, 1, 1 ) );
				}
				sprite( "sprites/fire_floor", origin + Vector3( 0, 0, 2 ), size * 0.4f * ( 1 + flicker / 1.5f ), Vector4( 1, 1, 1, 1 ) );
			}
		}

		if ( particleSystem != nullptr && animate ) {
			// a .pcf particle system: info_particle_system's effect_name, env_particle_tesla, env_particle_beam
			Vector3 axes[3];
			angleAxes( axes );
			Vector3 origin = world_origin();
			// env_fire: the game traces 1024 units down and burns there (fire.cpp), unless spawnflag 16 (Don't drop); found
			// again when the fire or anything else in the scene changes
			const unsigned scene = entity_sceneChangeCount();
			if ( string_equal_nocase( m_entity.getClassName(), "env_fire" ) && !( std::atoi( m_entity.getKeyValue( "spawnflags" ) ) & 16 ) ) {
				if ( origin != m_fireFrom || scene != m_fireScene )
					m_fireFrom = origin, m_fireScene = scene, m_fireAt = entity_dropToFloor( origin, 1024 );
				origin = m_fireAt;
			}
			particles_simulate( particleSystem, origin, axes, effectTime(),
				[&]( const ParticleSprite& p ){
					MaterialSurface& surface = m_particles[p.material];
					if ( surface.m_polygons.empty() && string_empty( surface.name() ) ) {
						surface.m_tinted = true;
						surface.materialChanged( material_keyName( p.material ).c_str() );
					}
					particle_addSprite( surface, p, viewer );
					particlesDrawn = true;
				}, &m_collision );
		}

		if ( !m_rope.empty() ) {
			renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eWireframeOnly );
			renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eFullMaterials );
			renderer.addRenderable( m_rope, g_matrix4_identity );
		}
		m_ropeSurface.draw( renderer );
		m_effect.draw( renderer );
		for ( const auto& [name, surface] : m_particles )
			surface.draw( renderer );
		if ( ( !m_effect.m_polygons.empty() || particlesDrawn || sprites != 0 ) && animate ) // sprites: keep going through a burst's pause
			g_effectLastDrawn = effectTime(); // the camera keeps redrawing while effects play
	}

	const TargetingEntities& getTargeting() const {
		return m_targeting.get();
	}
};

#include "entity.h"

class RenderableConnectionLines : public Renderable
{
	typedef std::set<TargetableInstance*> TargetableInstances;
	TargetableInstances m_instances;
public:
	void attach( TargetableInstance& instance ){
		const bool inserted = m_instances.insert( &instance ).second;
		ASSERT_MESSAGE( inserted, "cannot attach instance" );
	}
	void detach( TargetableInstance& instance ){
		const bool erased = m_instances.erase( &instance );
		ASSERT_MESSAGE( erased, "cannot detach instance" );
	}

	void renderSolid( Renderer& renderer, const VolumeTest& volume ) const override {
		for ( const auto *instance : m_instances )
		{
			const scene::Node& node = instance->path().top().get();
			if ( node.visible() ) {
				if( g_showConnections || instance->getSelectable().isSelected() ) // a selected entity's always (env_soundscape's positions)
					instance->render( renderer, volume );
				instance->renderRope( renderer, volume );
			}
			// Game View hides effect entities (they are editor icons and models) but plays their effects
			else if ( g_entityGameView && !node.excluded( scene::Node::eHidden | scene::Node::eExcluded | scene::Node::eLayerHidden )
			       && instance->startsOn() && !instance->filteredBesidesGameView() )
				instance->renderRope( renderer, volume );
		}
	}
	void renderWireframe( Renderer& renderer, const VolumeTest& volume ) const override {
		renderSolid( renderer, volume );
	}
};

typedef Static<RenderableConnectionLines> StaticRenderableConnectionLines;
