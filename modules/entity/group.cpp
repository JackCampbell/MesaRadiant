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
///\brief Represents any entity which does not have a fixed size specified in its entity-definition (except misc_model).
///
/// This entity behaves as a group, i.e. it contains brushes.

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

#include "targetable.h"
#include "origin.h"
#include "angles.h"
#include "scale.h"
#include "filters.h"
#include "namedentity.h"
#include "keyobservers.h"
#include "namekeys.h"

#include "entity.h"
#include "materialsurface.h"
#include "texturelib.h"
#include "ibrush.h"
#include <functional>
#include <map>

/// The "origin" key directly controls the entity's local-to-parent transform.

const char EXCLUDE_NAME[] = "worldspawn";

extern bool g_entityGameView;
class Group
{
	EntityKeyValues m_entity;
	KeyObserverMap m_keyObservers;
	MatrixTransform m_transform;
	TraversableNodeSet m_traverse;

	ClassnameFilter m_filter;
	NamedEntity m_named;
	NameKeys m_nameKeys;

	OriginKey m_originKey;
	Vector3 m_origin;

	mutable Vector3 m_name_origin;
	RenderableNamedEntity m_renderName;

	AnglesKey m_anglesKey;
	RenderableArrow m_arrow;
	bool m_anglesDraw;
	void updateAnglesDraw(){
		const EntityClass& eclass = m_entity.getEntityClass();
		m_anglesDraw = EntityClass_showsAngle( eclass ) || ( eclass.m_attributes.empty() && ( m_entity.hasKeyValue( "angle" ) || m_entity.hasKeyValue( "angles" ) ) );
		SceneChangeNotify();
	}
	typedef MemberCaller<Group, void(), &Group::updateAnglesDraw> UpdateAnglesDrawCaller;

	Callback<void()> m_transformChanged;
	Callback<void()> m_evaluateTransform;

	// func_water_analog (Black Mesa): its brush is all nodraw, the game draws "WaterMaterial" on its top
	mutable MaterialSurface m_water;
	void waterMaterialChanged( const char* value ){
		m_water.materialChanged( value );
		SceneChangeNotify();
	}
	typedef MemberCaller<Group, void(const char*), &Group::waterMaterialChanged> WaterMaterialChangedCaller;
	// the up-facing faces of the visible child brushes, built each frame (few faces)
	void renderWater( Renderer& renderer ) const {
		Shader* shader = m_water.shader();
		if ( shader == nullptr )
			return;
		const qtexture_t& texture = shader->getTexture();
		const float scale = 0.25f; // hammer's default texture scale
		const float tw = std::max( 1.f, float( texture.width ) ) * scale, th = std::max( 1.f, float( texture.height ) ) * scale;
		m_water.m_polygons.clear();
		struct Walker final : scene::Traversable::Walker {
			std::function<void( scene::Node& )> visit;
			bool pre( scene::Node& node ) const override {
				if ( Node_isBrush( node ) && node.visible() )
					visit( node );
				return false;
			}
		} walker;
		walker.visit = [&]( scene::Node& brush ){
			std::vector<Plane3> planes;
			GlobalBrushCreator().Brush_forEachFace( brush, makeCallback( [&]( const _QERFaceData& face ){
				planes.push_back( plane3_for_points( Vector3( face.m_p0 ), Vector3( face.m_p1 ), Vector3( face.m_p2 ) ) );
			} ) );
			for ( std::size_t i = 0; i < planes.size(); ++i ) {
				const Vector3 normal = planes[i].normal();
				if ( normal.z() < 0.7f )
					continue;
				Vector3 s, t;
				faceAxes( normal, s, t );
				const Vector3 centre = normal * ( planes[i].dist() + 0.1f ); // just above the nodraw face
				const float big = 65536;
				std::vector<Vector3> points{ centre - ( s + t ) * big, centre + ( s - t ) * big, centre + ( s + t ) * big, centre - ( s - t ) * big };
				for ( std::size_t j = 0; j < planes.size() && points.size() > 2; ++j )
					if ( j != i )
						points = polygon_clipped( points, planes[j] );
				if ( points.size() < 3 )
					continue;
				MaterialSurface::Polygon& polygon = m_water.m_polygons.emplace_back();
				polygon.normal = normal;
				for ( const Vector3& point : points )
					polygon.uvs.emplace_back( vector3_dot( point, s ) / tw, vector3_dot( point, t ) / th );
				polygon.points = std::move( points );
			}
		};
		const_cast<TraversableNodeSet&>( m_traverse ).traverse( walker );
		m_water.draw( renderer );
	}

	// func_conveyor_bms while selected: its faces' materials slide along "direction" at "speed" units a second, drawn
	// over the faces the direction lies in
	mutable std::map<std::string, MaterialSurface> m_conveyor;
	void renderConveyor( Renderer& renderer ) const {
		Vector3 angles( 0, 0, 0 );
		string_parse_vector3( m_entity.getKeyValue( "direction" ), angles );
		const float p = degrees_to_radians( angles.x() ), y = degrees_to_radians( angles.y() );
		const Vector3 dir( std::cos( p ) * std::cos( y ), std::cos( p ) * std::sin( y ), -std::sin( p ) );
		float speed = 150;
		string_parse_float( m_entity.getKeyValue( "speed" ), speed );
		const float shift = speed * entity_effectTime();
		for ( auto& [name, surface] : m_conveyor )
			surface.m_polygons.clear();
		struct Walker final : scene::Traversable::Walker {
			std::function<void( scene::Node& )> visit;
			bool pre( scene::Node& node ) const override {
				if ( Node_isBrush( node ) && node.visible() )
					visit( node );
				return false;
			}
		} walker;
		walker.visit = [&]( scene::Node& brush ){
			std::vector<Plane3> planes;
			std::vector<std::string> shaders;
			GlobalBrushCreator().Brush_forEachFace( brush, makeCallback( [&]( const _QERFaceData& face ){
				planes.push_back( plane3_for_points( Vector3( face.m_p0 ), Vector3( face.m_p1 ), Vector3( face.m_p2 ) ) );
				shaders.push_back( face.m_shader );
			} ) );
			for ( std::size_t i = 0; i < planes.size(); ++i ) {
				const Vector3 normal = planes[i].normal();
				const Vector3 along = dir - normal * vector3_dot( dir, normal );
				if ( vector3_length( along ) < 0.5f || string_equal_prefix_nocase( shaders[i].c_str(), "materials/tools/" ) )
					continue; // the direction goes through this face: nothing slides on it
				const Vector3 u = vector3_normalised( along );
				std::string material = shaders[i];
				if ( string_equal_prefix_nocase( material.c_str(), "materials/" ) )
					material.erase( 0, 10 );
				MaterialSurface& surface = m_conveyor[material];
				if ( string_empty( surface.name() ) ) {
					surface.m_onFace = true;
					surface.materialChanged( material.c_str() );
				}
				const Shader* shader = surface.shader();
				if ( shader == nullptr )
					continue;
				// the face's own texture layout, slid back along the direction: its uv change per unit of `u`
				std::vector<Vector3> points;
				std::vector<Vector2> uvs;
				GlobalBrushCreator().Brush_faceWinding( brush, i, points, uvs );
				if ( points.size() < 3 )
					continue;
				if ( vector3_dot( vector3_cross( points[1] - points[0], points[2] - points[0] ), normal ) > 0 ) { // wound as the surface expects (s x t = -normal)
					std::reverse( points.begin(), points.end() );
					std::reverse( uvs.begin(), uvs.end() );
				}
				const Vector3 e1 = points[1] - points[0], e2 = points[2] - points[0];
				const float a = vector3_dot( e1, e1 ), b = vector3_dot( e1, e2 ), c = vector3_dot( e2, e2 ), det = a * c - b * b;
				if ( std::fabs( det ) < 1e-6f )
					continue;
				const float pu = vector3_dot( u, e1 ), qu = vector3_dot( u, e2 );
				const float alpha = ( pu * c - qu * b ) / det, beta = ( qu * a - pu * b ) / det; // u = alpha e1 + beta e2
				const Vector2 perUnit( alpha * ( uvs[1].x() - uvs[0].x() ) + beta * ( uvs[2].x() - uvs[0].x() ),
				                       alpha * ( uvs[1].y() - uvs[0].y() ) + beta * ( uvs[2].y() - uvs[0].y() ) );
				MaterialSurface::Polygon& polygon = surface.m_polygons.emplace_back();
				polygon.normal = normal;
				for ( const Vector2& uv : uvs )
					polygon.uvs.emplace_back( uv.x() - perUnit.x() * shift, uv.y() - perUnit.y() * shift );
				polygon.points = std::move( points );
			}
		};
		const_cast<TraversableNodeSet&>( m_traverse ).traverse( walker );
		for ( const auto& [name, surface] : m_conveyor )
			surface.draw( renderer );
		g_effectLastDrawn = entity_effectTime(); // keeps the camera redrawing
	}

	// env_embers while selected, as C_Embers (c_effects.cpp): "density" particle/fire sparks a second born in the brush
	// volume, thrown along "angles" at "speed" plus up to speed/8 each way, slowing 1 unit/s; radius 1 -> 0, alpha 1 -> 0,
	// rendercolor times 0.75..1 darkening to black over "lifetime" seconds
	// ponytail: the game's per-frame sideways wander (+-0.025 of the heading a tick) is left out
	mutable MaterialSurface m_embers;
	void renderEmbers( Renderer& renderer, const VolumeTest& volume, const AABB& bounds ) const {
		if ( !aabb_valid( bounds ) )
			return;
		if ( string_empty( m_embers.name() ) ) {
			m_embers.m_tinted = true;
			m_embers.materialChanged( "particle/fire" );
		}
		m_embers.m_polygons.clear();
		Vector3 angles( 0, 0, 0 ), colour( 255, 255, 255 );
		string_parse_vector3( m_entity.getKeyValue( "angles" ), angles );
		string_parse_vector3( m_entity.getKeyValue( "rendercolor" ), colour );
		const float p = degrees_to_radians( angles.x() ), y = degrees_to_radians( angles.y() );
		const Vector3 dir( std::cos( p ) * std::cos( y ), std::cos( p ) * std::sin( y ), -std::sin( p ) );
		float density = 50, life = 4, speed = 32;
		string_parse_float( m_entity.getKeyValue( "density" ), density );
		string_parse_float( m_entity.getKeyValue( "lifetime" ), life );
		string_parse_float( m_entity.getKeyValue( "speed" ), speed );
		life = std::max( 0.1f, life );
		const int count = std::clamp( int( density * life ), 1, 300 );
		const float time = entity_effectTime();
		const auto random01 = []( unsigned k ){
			k = ( k ^ 61 ) ^ ( k >> 16 ); k *= 9; k ^= k >> 4; k *= 0x27d4eb2d; k ^= k >> 15;
			return ( k & 0xffffff ) / float( 0x1000000 );
		};
		for ( int k = 0; k < count; ++k ) {
			const float t = time + life * k / count;
			const float age = std::fmod( t, life ), f = age / life;
			const unsigned seed = unsigned( k ) * 7919 + unsigned( t / life ) * 104729;
			const Vector3 start = bounds.origin + Vector3( random01( seed ) * 2 - 1, random01( seed + 1 ) * 2 - 1, random01( seed + 2 ) * 2 - 1 ) * bounds.extents;
			const Vector3 v = dir * speed + Vector3( random01( seed + 3 ) * 2 - 1, random01( seed + 4 ) * 2 - 1, random01( seed + 5 ) * 2 - 1 ) * ( speed / 8 );
			const float v0 = std::max( 0.001f, float( vector3_length( v ) ) ), travel = std::max( 0.f, v0 * age - 0.5f * age * age );
			const float ramp = ( 0.75f + 0.25f * random01( seed + 6 ) ) * ( 1 - f ) / 255;
			const Vector4 c( colour.x() * ramp, colour.y() * ramp, colour.z() * ramp, 1 - f );
			surface_addSprite( m_embers, start + v * ( travel / v0 ), 1 - f, volume.getViewer(), c );
		}
		m_embers.draw( renderer );
		g_effectLastDrawn = entity_effectTime();
	}

	void construct(){
		m_keyObservers.insert( "classname", ClassnameFilter::ClassnameChangedCaller( m_filter ) );
		m_keyObservers.insert( Static<KeyIsName>::instance().m_nameKey, NamedEntity::IdentifierChangedCaller( m_named ) );
		m_keyObservers.insert( "origin", OriginKey::OriginChangedCaller( m_originKey ) );
		m_keyObservers.insert( "angle", m_anglesKey.getGroupAngleChangedCallback() );
		m_keyObservers.insert( "angles", m_anglesKey.getAnglesChangedCallback() );
		m_keyObservers.insert( "WaterMaterial", WaterMaterialChangedCaller( *this ) );
		updateAnglesDraw();
	}

public:
	Group( EntityClass* eclass, scene::Node& node, const Callback<void()>& transformChanged, const Callback<void()>& evaluateTransform ) :
		m_entity( eclass ),
		m_filter( m_entity, node ),
		m_named( m_entity ),
		m_nameKeys( m_entity ),
		m_originKey( OriginChangedCaller( *this ) ),
		m_origin( ORIGINKEY_IDENTITY ),
		m_name_origin( g_vector3_identity ),
		m_renderName( m_named, m_name_origin, EXCLUDE_NAME ),
		m_anglesKey( UpdateAnglesDrawCaller( *this ), m_entity ),
		m_arrow( m_name_origin, m_anglesKey.m_angles ),
		m_transformChanged( transformChanged ),
		m_evaluateTransform( evaluateTransform ){
		construct();
	}
	Group( const Group& other, scene::Node& node, const Callback<void()>& transformChanged, const Callback<void()>& evaluateTransform ) :
		m_entity( other.m_entity ),
		m_filter( m_entity, node ),
		m_named( m_entity ),
		m_nameKeys( m_entity ),
		m_originKey( OriginChangedCaller( *this ) ),
		m_origin( ORIGINKEY_IDENTITY ),
		m_name_origin( g_vector3_identity ),
		m_renderName( m_named, m_name_origin, EXCLUDE_NAME ),
		m_anglesKey( UpdateAnglesDrawCaller( *this ), m_entity ),
		m_arrow( m_name_origin, m_anglesKey.m_angles ),
		m_transformChanged( transformChanged ),
		m_evaluateTransform( evaluateTransform ){
		construct();
	}

	InstanceCounter m_instanceCounter;
	void instanceAttach( const scene::Path& path ){
		if ( ++m_instanceCounter.m_count == 1 ) {
			m_filter.instanceAttach();
			m_entity.instanceAttach( path_find_mapfile( path.begin(), path.end() ) );
			m_traverse.instanceAttach( path_find_mapfile( path.begin(), path.end() ) );
			m_entity.attach( m_keyObservers );
		}
	}
	void instanceDetach( const scene::Path& path ){
		if ( --m_instanceCounter.m_count == 0 ) {
			m_entity.detach( m_keyObservers );
			m_traverse.instanceDetach( path_find_mapfile( path.begin(), path.end() ) );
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
		return m_traverse;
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

	void attach( scene::Traversable::Observer* observer ){
		m_traverse.attach( observer );
	}
	void detach( scene::Traversable::Observer* observer ){
		m_traverse.detach( observer );
	}

	void renderSolid( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld, bool selected, bool childSelected, const AABB& childBounds ) const {
		if ( !string_empty( m_water.name() ) )
			renderWater( renderer );
		if ( ( selected || childSelected ) && volume.fill() && string_equal_nocase( m_entity.getClassName(), "func_conveyor_bms" ) )
			renderConveyor( renderer );
		if ( ( selected || childSelected ) && volume.fill() && string_equal_nocase( m_entity.getClassName(), "env_embers" ) )
			renderEmbers( renderer, volume, childBounds );
		if ( m_renderName.excluded_not() ) {
			// place name in the middle of the "children cloud"
			m_name_origin = extents_valid( childBounds.extents.x() )? childBounds.origin : localToWorld.t().vec3();

			if ( selected || childSelected || entity_namesShown() )
				m_renderName.render( renderer, volume, g_matrix4_identity, selected, childSelected );
			if ( m_anglesDraw && g_showAngles && !g_entityGameView ) {
				if( selected || childSelected ){
					renderer.PushState();
					renderer.Highlight( Renderer::ePrimitive );
					renderer.SetState( m_entity.getEntityClass().m_state_fill, Renderer::eFullMaterials );
					renderer.addRenderable( m_arrow, g_matrix4_identity );
					renderer.PopState();
				}
				else{
					renderer.SetState( m_entity.getEntityClass().m_state_fill, Renderer::eFullMaterials );
					renderer.addRenderable( m_arrow, g_matrix4_identity );
				}
			}
		}
	}

	void renderWireframe( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld, bool selected, bool childSelected, const AABB& childBounds ) const {
		renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eWireframeOnly );
		// don't draw the name for worldspawn
//		if ( !strcmp( m_entity.getEntityClass().name(), "worldspawn" ) ) {
//			return;
//		}
		if ( m_renderName.excluded_not() ) {
			// place name in the middle of the "children cloud"
			m_name_origin = extents_valid( childBounds.extents.x() )? childBounds.origin : localToWorld.t().vec3();

			if ( selected || childSelected || ( entity_namesShown() && aabb_fits_view( childBounds, volume.GetModelview(), volume.GetViewport(), g_showNamesRatio ) ) )
				m_renderName.render( renderer, volume, g_matrix4_identity, selected, childSelected );
			if ( m_anglesDraw && g_showAngles && !g_entityGameView ) {
				if( selected || childSelected ){
					renderer.PushState();
					renderer.Highlight( Renderer::ePrimitive );
					renderer.addRenderable( m_arrow, g_matrix4_identity );
					renderer.PopState();
				}
				else{
					renderer.addRenderable( m_arrow, g_matrix4_identity );
				}
			}
		}
	}

	void updateTransform(){
		m_transform.localToParent() = g_matrix4_identity;
		matrix4_translate_by_vec3( m_transform.localToParent(), m_origin );
		m_transformChanged();
	}
	typedef MemberCaller<Group, void(), &Group::updateTransform> UpdateTransformCaller;
	void originChanged(){
		m_origin = m_originKey.m_origin;
		updateTransform();
	}
	typedef MemberCaller<Group, void(), &Group::originChanged> OriginChangedCaller;

	void translate( const Vector3& translation ){
		m_origin = origin_translated( m_origin, translation );
	}

	void revertTransform(){
		m_origin = m_originKey.m_origin;
	}
	void freezeTransform(){
		m_originKey.m_origin = m_origin;
		m_originKey.write( &m_entity );
	}
	void transformChanged(){
		revertTransform();
		m_evaluateTransform();
		updateTransform();
	}
	typedef MemberCaller<Group, void(), &Group::transformChanged> TransformChangedCaller;
};

#if 0
class TransformableSetTranslation
{
	Translation m_value;
public:
	TransformableSetTranslation( const Translation& value ) : m_value( value ){
	}
	void operator()( Transformable& transformable ) const {
		transformable.setTranslation( m_value );
	}
};

class TransformableSetRotation
{
	Rotation m_value;
public:
	TransformableSetRotation( const Rotation& value ) : m_value( value ){
	}
	void operator()( Transformable& transformable ) const {
		transformable.setRotation( m_value );
	}
};

class TransformableSetScale
{
	Scale m_value;
public:
	TransformableSetScale( const Scale& value ) : m_value( value ){
	}
	void operator()( Transformable& transformable ) const {
		transformable.setScale( m_value );
	}
};

class TransformableSetType
{
	TransformModifierType m_value;
public:
	TransformableSetType( const TransformModifierType& value ) : m_value( value ){
	}
	void operator()( Transformable& transformable ) const {
		transformable.setType( m_value );
	}
};

class TransformableFreezeTransform
{
	TransformModifierType m_value;
public:
	void operator()( Transformable& transformable ) const {
		transformable.freezeTransform();
	}
};

template<typename Functor>
inline void Scene_forEachChildTransformable( const Functor& functor, const scene::Path& path ){
	GlobalSceneGraph().traverse_subgraph( ChildInstanceWalker< InstanceApply<Transformable, Functor> >( functor ), path );
}
#endif

class GroupInstance :
	public TargetableInstance,
	public TransformModifier,
#if 0
	public Transformable,
#endif
	public Renderable
{
	class TypeCasts
	{
		InstanceTypeCastTable m_casts;
	public:
		TypeCasts(){
			m_casts = TargetableInstance::StaticTypeCasts::instance().get();
			InstanceStaticCast<GroupInstance, Renderable>::install( m_casts );
#if 0
			InstanceStaticCast<GroupInstance, Transformable>::install( m_casts );
#endif
		}
		InstanceTypeCastTable& get(){
			return m_casts;
		}
	};

	Group& m_contained;
public:
	typedef LazyStatic<TypeCasts> StaticTypeCasts;

	GroupInstance( const scene::Path& path, scene::Instance* parent, Group& group ) :
		TargetableInstance( path, parent, this, StaticTypeCasts::instance().get(), group.getEntity(), *this ),
		TransformModifier( Group::TransformChangedCaller( group ), ApplyTransformCaller( *this ) ),
		m_contained( group ){
		m_contained.instanceAttach( Instance::path() );
		StaticRenderableConnectionLines::instance().attach( *this );
	}
	~GroupInstance(){
		StaticRenderableConnectionLines::instance().detach( *this );
		m_contained.instanceDetach( Instance::path() );
	}
	void renderSolid( Renderer& renderer, const VolumeTest& volume ) const override {
		m_contained.renderSolid( renderer, volume, Instance::localToWorld(), getSelectable().isSelected(), Instance::childSelected(), Instance::childBounds() );
	}
	void renderWireframe( Renderer& renderer, const VolumeTest& volume ) const override {
		m_contained.renderWireframe( renderer, volume, Instance::localToWorld(), getSelectable().isSelected(), Instance::childSelected(), Instance::childBounds() );
	}

	STRING_CONSTANT( Name, "GroupInstance" );

#if 0
	void setType( TransformModifierType type ){
		Scene_forEachChildTransformable( TransformableSetType( type ), Instance::path() );
	}
	void setTranslation( const Translation& value ){
		Scene_forEachChildTransformable( TransformableSetTranslation( value ), Instance::path() );
	}
	void setRotation( const Rotation& value ){
		Scene_forEachChildTransformable( TransformableSetRotation( value ), Instance::path() );
	}
	void setScale( const Scale& value ){
		Scene_forEachChildTransformable( TransformableSetScale( value ), Instance::path() );
	}
	void freezeTransform(){
		Scene_forEachChildTransformable( TransformableFreezeTransform(), Instance::path() );
	}

	void evaluateTransform(){
	}
#endif

	void evaluateTransform(){
		if ( getType() == TRANSFORM_PRIMITIVE ) {
			m_contained.translate( getTranslation() );
		}
	}
	void applyTransform(){
		m_contained.revertTransform();
		evaluateTransform();
		m_contained.freezeTransform();
	}
	typedef MemberCaller<GroupInstance, void(), &GroupInstance::applyTransform> ApplyTransformCaller;
};

class GroupNode final :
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
			NodeStaticCast<GroupNode, scene::Instantiable>::install( m_casts );
			NodeStaticCast<GroupNode, scene::Cloneable>::install( m_casts );
			NodeContainedCast<GroupNode, scene::Traversable>::install( m_casts );
			NodeContainedCast<GroupNode, TransformNode>::install( m_casts );
			NodeContainedCast<GroupNode, Entity>::install( m_casts );
			NodeContainedCast<GroupNode, Nameable>::install( m_casts );
			NodeContainedCast<GroupNode, Namespaced>::install( m_casts );
		}
		NodeTypeCastTable& get(){
			return m_casts;
		}
	};


	scene::Node m_node;
	InstanceSet m_instances;
	Group m_contained;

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

	GroupNode( EntityClass* eclass ) :
		m_node( this, this, StaticTypeCasts::instance().get(), nullptr ),
		m_contained( eclass, m_node, InstanceSet::TransformChangedCaller( m_instances ), InstanceSetEvaluateTransform<GroupInstance>::Caller( m_instances ) ){
		construct();
	}
	GroupNode( const GroupNode& other ) :
		scene::Node::Symbiot( other ),
		scene::Instantiable( other ),
		scene::Cloneable( other ),
		scene::Traversable::Observer( other ),
		m_node( this, this, StaticTypeCasts::instance().get(), nullptr ),
		m_contained( other.m_contained, m_node, InstanceSet::TransformChangedCaller( m_instances ), InstanceSetEvaluateTransform<GroupInstance>::Caller( m_instances ) ){
		construct();
	}
	~GroupNode(){
		destroy();
	}

	void release() override {
		delete this;
	}
	scene::Node& node(){
		return m_node;
	}

	scene::Node& clone() const override {
		return ( new GroupNode( *this ) )->node();
	}

	void insert( scene::Node& child ) override {
		m_instances.insert( child );
	}
	void erase( scene::Node& child ) override {
		m_instances.erase( child );
	}

	scene::Instance* create( const scene::Path& path, scene::Instance* parent ) override {
		return new GroupInstance( path, parent, m_contained );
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

scene::Node& New_Group( EntityClass* eclass ){
	return ( new GroupNode( eclass ) )->node();
}
