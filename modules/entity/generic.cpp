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
///\brief Represents any entity which has a fixed size specified in its entity-definition and does not display a model (e.g. info_player_start).
///
/// This entity displays an axis-aligned bounding box of the size and colour specified in its entity-definition.
/// The "origin" key directly controls the entity's local-to-parent transform.
/// An arrow is drawn to visualise the "angle" key.

#include "cullable.h"
#include "renderable.h"
#include "editable.h"

#include "math/frustum.h"
#include "selectionlib.h"
#include "instancelib.h"
#include "transformlib.h"
#include "entitylib.h"
#include "render.h"
#include "eclasslib.h"
#include "math/line.h"

#include "targetable.h"
#include "keyhandles.h"
#include "origin.h"
#include "angles.h"
#include "filters.h"
#include "namedentity.h"
#include "keyobservers.h"
#include "namekeys.h"
#include "rotation.h"

#include "entity.h"
#include "ishaders.h"


inline void read_aabb( AABB& aabb, const EntityClass& eclass ){
	aabb = aabb_for_minmax( eclass.mins, eclass.maxs );
}


class GenericEntity :
	public Cullable,
	public Bounded,
	public Snappable
{
	EntityKeyValues m_entity;
	KeyObserverMap m_keyObservers;
	MatrixTransform m_transform;

	OriginKey m_originKey;
	Vector3 m_origin;
	AnglesKey m_anglesKey;
	Vector3 m_angles;

	ClassnameFilter m_filter;
	NamedEntity m_named;
	NameKeys m_nameKeys;

	AABB m_aabb_local;

	RenderableArrow m_arrow;
	RenderableSolidAABB m_aabb_solid;
	RenderableSpriteAABB m_aabb_sprite;
	Shader* m_spriteShader = nullptr;
	RenderableWireframeAABB m_aabb_wire;
	RenderableNamedEntity m_renderName;

	Callback<void()> m_transformChanged;
	Callback<void()> m_evaluateTransform;

	// env_sprite: its "model" sprite (sprites/glow.spr is materials/sprites/glow.vmt)
	mutable MaterialSurface m_sprite;
	void spriteChanged( const char* value ){
		std::string name( value );
		if ( const auto dot = name.rfind( '.' ); dot != std::string::npos && name.find( '/', dot ) == std::string::npos )
			name.erase( dot );
		m_sprite.materialChanged( name.c_str() );
	}
	typedef MemberCaller<GenericEntity, void(const char*), &GenericEntity::spriteChanged> SpriteChangedCaller;
	float keyFloat( const char* key, float fallback ) const {
		float value = fallback;
		string_parse_float( m_entity.getKeyValue( key ), value );
		return value;
	}
	// the sprite facing the camera, "scale" times its texture's size, tinted by rendercolor and faded by renderamt
	// env_spritetrail's spritename and env_sun's material, which have no editor icon: their sprite as the icon, icon-sized
	const char* m_spriteIconKey = nullptr;
	// env_sprite's frame by its own clock (CSprite::Animate): "frame" plus "framerate" frames a second, while selected or in
	// Game View; the material's frame bound around the draw, as the renderer binds its own
	// ponytail: the frame comes from the shader's frames at its sprites/ rate of 10 a second, scaled; a material with its
	// own AnimatedTexture rate, or outside sprites/, plays as the renderer plays it
	struct SpriteFrame final : public OpenGLRenderable
	{
		const MaterialSurface& surface;
		float time = -1; // the shader's clock for the frame, < 0: the renderer's own
		SpriteFrame( const MaterialSurface& surface ) : surface( surface ){}
		void render( RenderStateFlags state ) const override {
			IShader* material = time >= 0 ? GlobalShaderSystem().getShaderForName( surface.name() ) : nullptr;
			qtexture_t* frame = material != nullptr ? material->getFrame( time ) : nullptr;
			if ( material != nullptr )
				material->DecRef(); // the sprite's render state keeps a reference
			if ( frame == nullptr ) {
				surface.render( state );
				return;
			}
			GLint active = 0, bound = 0;
			gl().glGetIntegerv( GL_ACTIVE_TEXTURE, &active );
			gl().glActiveTexture( GL_TEXTURE0 );
			gl().glGetIntegerv( GL_TEXTURE_BINDING_2D, &bound );
			gl().glBindTexture( GL_TEXTURE_2D, frame->texture_number );
			surface.render( state );
			gl().glBindTexture( GL_TEXTURE_2D, bound );
			gl().glActiveTexture( active );
		}
	};
	mutable SpriteFrame m_spriteFrame{ m_sprite };
	// rendermode Glow (3) and World Space Glow (9) fade past 1200 units, by (1200 / distance)^2 on colour and alpha, and
	// Glow keeps its size on screen, scale times distance / 200 (c_sprite.cpp's StandardGlowBlend); renderfx 14 (No
	// Dissipation) does neither
	// ponytail: glows are depth tested; the game draws them over everything, faded by an occlusion query
	bool renderSprite( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld, bool selected ) const {
		if ( ( !m_entity.getEntityClass().sprite_is && m_spriteIconKey == nullptr ) || !volume.fill() || m_sprite.shader() == nullptr )
			return false;
		const qtexture_t& texture = m_sprite.shader()->getTexture();
		const float scale = m_spriteIconKey != nullptr ? 16.f / std::max( 1.f, float( std::max( texture.width, texture.height ) ) )
		                  : keyFloat( "scale", 1 ) > 0 ? keyFloat( "scale", 1 ) : 1;
		Vector3 colour( 255, 255, 255 );
		string_parse_vector3( m_entity.getKeyValue( "rendercolor" ), colour );
		m_sprite.m_tinted = true;
		const int rendermode = int( keyFloat( "rendermode", 0 ) );
		m_sprite.m_additive = rendermode == 3 || rendermode == 5 || rendermode == 9 // Glow, Additive, World Space Glow
		                   || string_equal_nocase( m_entity.getClassName(), "env_sun" );
		const Vector3 centre = vector4_to_vector3( localToWorld.t() );
		float radius = 0.5f * std::max( float( std::max( texture.width, texture.height ) ), 1.f ) * scale;
		Vector4 tint( colour / 255.f, std::clamp( keyFloat( "renderamt", 255 ), 0.f, 255.f ) / 255.f );
		if ( ( rendermode == 3 || rendermode == 9 ) && m_spriteIconKey == nullptr && int( keyFloat( "renderfx", 0 ) ) != 14 ) {
			const float distance = std::max( 1.f, float( vector3_length( volume.getViewer() - centre ) ) );
			tint *= std::min( 1.f, 1200 * 1200 / ( distance * distance ) );
			if ( rendermode == 3 )
				radius *= distance / 200;
		}
		m_sprite.m_polygons.clear();
		surface_addSprite( m_sprite, centre, radius, volume.getViewer(), tint );
		const bool animated = m_spriteIconKey == nullptr && ( selected || g_entityGameView ) && keyFloat( "framerate", 10 ) > 0;
		m_spriteFrame.time = m_spriteIconKey != nullptr ? -1 // the shader's 10 frames a second: frame + framerate * seconds
		                   : ( keyFloat( "frame", 0 ) + ( animated ? keyFloat( "framerate", 10 ) * entity_effectTime() : 0 ) ) / 10 + 0.001f;
		if ( animated )
			g_effectLastDrawn = entity_effectTime(); // the camera keeps redrawing
		renderer.PushState();
		renderer.SetState( m_sprite.shader(), Renderer::eFullMaterials );
		renderer.addRenderable( m_spriteFrame, g_matrix4_identity );
		renderer.PopState();
		return true;
	}

	void construct(){
		read_aabb( m_aabb_local, m_entity.getEntityClass() );
		if ( m_entity.getEntityClass().sprite_is )
			m_keyObservers.insert( "model", SpriteChangedCaller( *this ) );
		else if ( m_entity.getEntityClass().m_spritepath.empty() ) {
			if ( string_equal_nocase( m_entity.getClassName(), "env_spritetrail" ) )
				m_spriteIconKey = "spritename";
			else if ( string_equal_nocase( m_entity.getClassName(), "env_sun" ) )
				m_spriteIconKey = "material";
			if ( m_spriteIconKey != nullptr )
				m_keyObservers.insert( m_spriteIconKey, SpriteChangedCaller( *this ) );
		}
		if ( !m_entity.getEntityClass().m_spritepath.empty() )
			m_spriteShader = GlobalShaderCache().capture( m_entity.getEntityClass().m_spritepath.c_str() );

		m_keyObservers.insert( "classname", ClassnameFilter::ClassnameChangedCaller( m_filter ) );
		m_keyObservers.insert( Static<KeyIsName>::instance().m_nameKey, NamedEntity::IdentifierChangedCaller( m_named ) );
		if( m_entity.getEntityClass().has_direction_key )
			m_keyObservers.insert( "angle", m_anglesKey.getGroupAngleChangedCallback() );
		else
			m_keyObservers.insert( "angle", m_anglesKey.getAngleChangedCallback() );
		m_keyObservers.insert( "angles", m_anglesKey.getAnglesChangedCallback() );
		m_keyObservers.insert( "origin", OriginKey::OriginChangedCaller( m_originKey ) );
	}

// vc 2k5 compiler fix
#if _MSC_VER >= 1400
public:
#endif

	void updateTransform(){
		m_transform.localToParent() = g_matrix4_identity;
		matrix4_translate_by_vec3( m_transform.localToParent(), m_origin );
		m_transformChanged();
	}
	typedef MemberCaller<GenericEntity, void(), &GenericEntity::updateTransform> UpdateTransformCaller;
	void originChanged(){
		m_origin = m_originKey.m_origin;
		updateTransform();
	}
	typedef MemberCaller<GenericEntity, void(), &GenericEntity::originChanged> OriginChangedCaller;
	void anglesChanged(){
		m_angles = m_anglesKey.m_angles;
		updateTransform();
	}
	typedef MemberCaller<GenericEntity, void(), &GenericEntity::anglesChanged> AnglesChangedCaller;
public:

	GenericEntity( EntityClass* eclass, scene::Node& node, const Callback<void()>& transformChanged, const Callback<void()>& evaluateTransform ) :
		m_entity( eclass ),
		m_originKey( OriginChangedCaller( *this ) ),
		m_origin( ORIGINKEY_IDENTITY ),
		m_anglesKey( AnglesChangedCaller( *this ), m_entity ),
		m_angles( ANGLESKEY_IDENTITY ),
		m_filter( m_entity, node ),
		m_named( m_entity ),
		m_nameKeys( m_entity ),
		m_arrow( m_aabb_local.origin, m_angles ),
		m_aabb_solid( m_aabb_local ),
		m_aabb_sprite( m_aabb_local ),
		m_aabb_wire( m_aabb_local ),
		m_renderName( m_named, g_vector3_identity ),
		m_transformChanged( transformChanged ),
		m_evaluateTransform( evaluateTransform ){
		construct();
	}
	GenericEntity( const GenericEntity& other, scene::Node& node, const Callback<void()>& transformChanged, const Callback<void()>& evaluateTransform ) :
		m_entity( other.m_entity ),
		m_originKey( OriginChangedCaller( *this ) ),
		m_origin( ORIGINKEY_IDENTITY ),
		m_anglesKey( AnglesChangedCaller( *this ), m_entity ),
		m_angles( ANGLESKEY_IDENTITY ),
		m_filter( m_entity, node ),
		m_named( m_entity ),
		m_nameKeys( m_entity ),
		m_arrow( m_aabb_local.origin, m_angles ),
		m_aabb_solid( m_aabb_local ),
		m_aabb_sprite( m_aabb_local ),
		m_aabb_wire( m_aabb_local ),
		m_renderName( m_named, g_vector3_identity ),
		m_transformChanged( transformChanged ),
		m_evaluateTransform( evaluateTransform ){
		construct();
	}

	~GenericEntity(){
		if ( m_spriteShader )
			GlobalShaderCache().release( m_entity.getEntityClass().m_spritepath.c_str() );
	}

	InstanceCounter m_instanceCounter;
	void instanceAttach( const scene::Path& path ){
		if ( ++m_instanceCounter.m_count == 1 ) {
			m_filter.instanceAttach();
			m_entity.instanceAttach( path_find_mapfile( path.begin(), path.end() ) );
			m_entity.attach( m_keyObservers );
		}
	}
	void instanceDetach( const scene::Path& path ){
		if ( --m_instanceCounter.m_count == 0 ) {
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

	Namespaced& getNamespaced(){
		return m_nameKeys;
	}
	Nameable& getNameable(){
		return m_named;
	}
	TransformNode& getTransformNode(){
		return m_transform;
	}

	const AABB& localAABB() const override {
		return m_aabb_local;
	}

	VolumeIntersectionValue intersectVolume( const VolumeTest& volume, const Matrix4& localToWorld ) const override {
		return volume.TestAABB( localAABB(), localToWorld );
	}

	void renderArrow( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld ) const {
		extern bool g_entityGameView;
		if ( g_showAngles && !g_entityGameView && EntityClass_showsAngle( m_entity.getEntityClass() ) ) {
			renderer.addRenderable( m_arrow, localToWorld );
		}
	}
	// func_useableladder (Hammer's sweptplayerhull): a player hull at each end, point0 and point1, swept between them
	// The points are world positions: moving the entity carries them along; vertex mode drags them.
	// ponytail: a rotation of the entity leaves them where they are
	mutable RenderablePointVector m_ladder{ GL_LINES };
	std::vector<Vector3> ladderPoints() const { // point0, point1: none unless both are set; moved along while dragged
		Vector3 ends[2];
		if ( !string_equal_nocase( m_entity.getClassName(), "func_useableladder" )
		  || !string_parse_vector3( m_entity.getKeyValue( "point0" ), ends[0] ) || !string_parse_vector3( m_entity.getKeyValue( "point1" ), ends[1] ) )
			return {};
		const Vector3 moved = m_origin - m_originKey.m_origin;
		return { ends[0] + moved, ends[1] + moved };
	}
	void writeLadder( const std::vector<Vector3>& ends ){
		for ( std::size_t i = 0; i < ends.size() && i < 2; ++i )
			m_entity.setKeyValue( i == 0 ? "point0" : "point1", StringStream<64>( ends[i].x(), ' ', ends[i].y(), ' ', ends[i].z() ) );
	}
	void renderLadder( Renderer& renderer, const std::vector<Vector3>& ends ) const {
		extern bool g_entityGameView;
		if ( ends.size() != 2 || g_entityGameView )
			return;
		m_ladder.clear();
		const auto corner = [&]( const Vector3& end, int i ){
			return PointVertex( vertex3f_for_vector3( end + Vector3( i & 1 ? 16 : -16, i & 2 ? 16 : -16, i & 4 ? 72 : 0 ) ) );
		};
		for ( int i = 0; i < 8; ++i )
			for ( const int bit : { 1, 2, 4 } )
				if ( !( i & bit ) )
					for ( const Vector3& end : ends ) { // the hull's 12 edges at each end
						m_ladder.push_back( corner( end, i ) );
						m_ladder.push_back( corner( end, i | bit ) );
					}
		for ( int i = 0; i < 8; ++i ) { // and the sweep between them
			m_ladder.push_back( corner( ends[0], i ) );
			m_ladder.push_back( corner( ends[1], i ) );
		}
		renderer.PushState(); // the wire state: lines have no normals for the lit fill state
		renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eWireframeOnly );
		renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eFullMaterials );
		renderer.addRenderable( m_ladder, g_matrix4_identity );
		renderer.PopState();
	}
	void renderSolid( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld, bool selected ) const {
		if ( renderSprite( renderer, volume, localToWorld, selected ) ) {
			renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eFullMaterials ); // for the arrow
		}
		else if ( m_spriteShader ) {
			renderer.SetState( m_spriteShader, Renderer::eFullMaterials );
			renderer.addRenderable( m_aabb_sprite, localToWorld );
		}
		else {
			renderer.SetState( m_entity.getEntityClass().m_state_fill, Renderer::eFullMaterials );
			renderer.addRenderable( m_aabb_solid, localToWorld );
		}
		renderArrow( renderer, volume, localToWorld );
		if ( entity_namesShown() || selected ) {
			m_renderName.render( renderer, volume, localToWorld, selected );
		}
	}
	void renderWireframe( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld, bool selected ) const {
		renderer.SetState( m_entity.getEntityClass().m_state_wire, Renderer::eWireframeOnly );
		renderer.addRenderable( m_aabb_wire, localToWorld );
		renderArrow( renderer, volume, localToWorld );
		if ( selected || ( entity_namesShown() && aabb_fits_view( m_aabb_local, volume.GetModelview(), volume.GetViewport(), g_showNamesRatio ) ) ) {
			m_renderName.render( renderer, volume, localToWorld, selected );
		}
	}


	void testSelect( Selector& selector, SelectionTest& test, const Matrix4& localToWorld ){
		test.BeginMesh( localToWorld );

		SelectionIntersection best;
		aabb_testselect( m_aabb_local, test, best );
		if ( best.valid() ) {
			selector.addIntersection( best );
		}
	}

	void translate( const Vector3& translation ){
		m_origin = origin_translated( m_origin, translation );
	}
	void rotate( const Quaternion& rotation ){
		m_angles = angles_rotated( m_angles, rotation );
	}
	void snapto( float snap ) override {
		m_originKey.m_origin = origin_snapped( m_originKey.m_origin, snap );
		m_originKey.write( &m_entity );
	}
	void revertTransform(){
		m_origin = m_originKey.m_origin;
		m_angles = m_anglesKey.m_angles;
	}
	void freezeTransform(){
		if ( m_origin != m_originKey.m_origin )
			if ( const std::vector<Vector3> ends = ladderPoints(); !ends.empty() )
				writeLadder( ends );
		m_originKey.m_origin = m_origin;
		m_originKey.write( &m_entity );
		if( m_anglesKey.m_angles != m_angles ){
			m_anglesKey.m_angles = m_angles;
			m_anglesKey.write( &m_entity );
		}
	}
	void transformChanged(){
		revertTransform();
		m_evaluateTransform();
		updateTransform();
	}
	typedef MemberCaller<GenericEntity, void(), &GenericEntity::transformChanged> TransformChangedCaller;
};

class GenericEntityInstance :
	public TargetableInstance,
	public TransformModifier,
	public Renderable,
	public SelectionTestable,
	public ComponentSelectionTestable,
	public ComponentEditable
{
	class TypeCasts
	{
		InstanceTypeCastTable m_casts;
	public:
		TypeCasts(){
			m_casts = TargetableInstance::StaticTypeCasts::instance().get();
			InstanceContainedCast<GenericEntityInstance, Bounded>::install( m_casts );
			InstanceContainedCast<GenericEntityInstance, Cullable>::install( m_casts );
			InstanceStaticCast<GenericEntityInstance, Renderable>::install( m_casts );
			InstanceStaticCast<GenericEntityInstance, SelectionTestable>::install( m_casts );
			InstanceStaticCast<GenericEntityInstance, Transformable>::install( m_casts );
			InstanceStaticCast<GenericEntityInstance, ComponentSelectionTestable>::install( m_casts );
			InstanceStaticCast<GenericEntityInstance, ComponentEditable>::install( m_casts );
			InstanceIdentityCast<GenericEntityInstance>::install( m_casts );
		}
		InstanceTypeCastTable& get(){
			return m_casts;
		}
	};

	GenericEntity& m_contained;
	mutable AABB m_bounds;
	KeyHandles m_handles{ SelectedChangedComponentCaller( *this ) }; // func_useableladder's point0, point1
public:
	void selectedChangedComponent( const Selectable& selectable ){
		GlobalSelectionSystem().getObserver( SelectionSystem::eComponent )( selectable );
		GlobalSelectionSystem().onComponentSelection( *this, selectable );
	}
	typedef MemberCaller<GenericEntityInstance, void(const Selectable&), &GenericEntityInstance::selectedChangedComponent> SelectedChangedComponentCaller;

	bool isSelectedComponents() const override {
		return m_handles.isSelected();
	}
	void setSelectedComponents( bool select, SelectionSystem::EComponentMode mode ) override {
		m_handles.setSelected( select, mode );
	}
	void testSelectComponents( Selector& selector, SelectionTest& test, SelectionSystem::EComponentMode mode ) override {
		m_handles.testSelect( selector, test, mode, m_contained.ladderPoints() );
	}
	void gatherComponentsHighlight( std::vector<std::vector<Vector3>>& polygons, SelectionIntersection& intersection, SelectionTest& test, SelectionSystem::EComponentMode mode ) const override {
		m_handles.gatherHighlight( polygons, intersection, test, mode, m_contained.ladderPoints() );
	}
	const AABB& getSelectedComponentsBounds() const override {
		return m_handles.selectedBounds( m_contained.ladderPoints() );
	}
	void gatherSelectedComponents( const Vector3Callback& callback ) const override {
		m_handles.gatherSelected( callback, m_contained.ladderPoints() );
	}
	void renderComponents( Renderer& renderer, const VolumeTest& volume ) const override {
		const std::vector<Vector3> points = m_contained.ladderPoints();
		m_handles.render( renderer, m_handles.shown( points ) );
	}

	typedef LazyStatic<TypeCasts> StaticTypeCasts;

	Bounded& get( NullType<Bounded> ){
		return m_contained;
	}
	Cullable& get( NullType<Cullable> ){
		return m_contained;
	}

	STRING_CONSTANT( Name, "GenericEntityInstance" );

	GenericEntityInstance( const scene::Path& path, scene::Instance* parent, GenericEntity& contained ) :
		TargetableInstance( path, parent, this, StaticTypeCasts::instance().get(), contained.getEntity(), *this ),
		TransformModifier( GenericEntity::TransformChangedCaller( contained ), ApplyTransformCaller( *this ) ),
		m_contained( contained ){
		m_contained.instanceAttach( Instance::path() );

		StaticRenderableConnectionLines::instance().attach( *this );
	}
	~GenericEntityInstance(){
		StaticRenderableConnectionLines::instance().detach( *this );

		m_contained.instanceDetach( Instance::path() );
	}

	void renderSolid( Renderer& renderer, const VolumeTest& volume ) const override {
		m_contained.renderSolid( renderer, volume, Instance::localToWorld(), getSelectable().isSelected() );
		renderLadder( renderer );
	}
	void renderWireframe( Renderer& renderer, const VolumeTest& volume ) const override {
		m_contained.renderWireframe( renderer, volume, Instance::localToWorld(), getSelectable().isSelected() );
		renderLadder( renderer );
	}
	void renderLadder( Renderer& renderer ) const {
		const std::vector<Vector3> points = m_contained.ladderPoints();
		if ( !points.empty() )
			m_contained.renderLadder( renderer, m_handles.shown( points ) );
	}

	void testSelect( Selector& selector, SelectionTest& test ) override {
		m_contained.testSelect( selector, test, Instance::localToWorld() );
	}

	void evaluateTransform(){
		if ( getType() == TRANSFORM_PRIMITIVE ) {
			m_contained.translate( getTranslation() );
			if( getRotation() != c_quaternion_identity ){
				m_contained.rotate( getRotation() );
			}
			m_handles.revert();
		}
		else // vertex mode: a ladder point
			m_handles.edit( calculateTransform(), m_contained.ladderPoints() );
	}
	void applyTransform(){
		m_contained.revertTransform();
		evaluateTransform();
		m_contained.freezeTransform();
		std::vector<Vector3> edited;
		if ( m_handles.takeEdit( edited ) )
			m_contained.writeLadder( edited );
	}
	typedef MemberCaller<GenericEntityInstance, void(), &GenericEntityInstance::applyTransform> ApplyTransformCaller;
};

class GenericEntityNode final :
	public scene::Node::Symbiot,
	public scene::Instantiable,
	public scene::Cloneable
{
	class TypeCasts
	{
		NodeTypeCastTable m_casts;
	public:
		TypeCasts(){
			NodeStaticCast<GenericEntityNode, scene::Instantiable>::install( m_casts );
			NodeStaticCast<GenericEntityNode, scene::Cloneable>::install( m_casts );
			NodeContainedCast<GenericEntityNode, Snappable>::install( m_casts );
			NodeContainedCast<GenericEntityNode, TransformNode>::install( m_casts );
			NodeContainedCast<GenericEntityNode, Entity>::install( m_casts );
			NodeContainedCast<GenericEntityNode, Nameable>::install( m_casts );
			NodeContainedCast<GenericEntityNode, Namespaced>::install( m_casts );
		}
		NodeTypeCastTable& get(){
			return m_casts;
		}
	};


	InstanceSet m_instances;

	scene::Node m_node;
	GenericEntity m_contained;

public:
	typedef LazyStatic<TypeCasts> StaticTypeCasts;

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

	GenericEntityNode( EntityClass* eclass ) :
		m_node( this, this, StaticTypeCasts::instance().get(), GlobalSceneGraph().currentLayer() ),
		m_contained( eclass, m_node, InstanceSet::TransformChangedCaller( m_instances ), InstanceSetEvaluateTransform<GenericEntityInstance>::Caller( m_instances ) ){
	}
	GenericEntityNode( const GenericEntityNode& other ) :
		scene::Node::Symbiot( other ),
		scene::Instantiable( other ),
		scene::Cloneable( other ),
		m_node( this, this, StaticTypeCasts::instance().get(), other.m_node.m_layer ),
		m_contained( other.m_contained, m_node, InstanceSet::TransformChangedCaller( m_instances ), InstanceSetEvaluateTransform<GenericEntityInstance>::Caller( m_instances ) ){
	}
	void release() override {
		delete this;
	}
	scene::Node& node(){
		return m_node;
	}

	scene::Node& clone() const override {
		return ( new GenericEntityNode( *this ) )->node();
	}

	scene::Instance* create( const scene::Path& path, scene::Instance* parent ) override {
		return new GenericEntityInstance( path, parent, m_contained );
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

scene::Node& New_GenericEntity( EntityClass* eclass ){
	return ( new GenericEntityNode( eclass ) )->node();
}
