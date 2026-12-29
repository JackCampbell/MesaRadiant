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

#include "cullable.h"
#include "renderable.h"
#include "selectable.h"
#include "modelskin.h"

#include "math/frustum.h"
#include "string/string.h"
#include "generic/static.h"
#include "stream/stringstream.h"
#include "os/path.h"
#include "scenelib.h"
#include "instancelib.h"
#include "transformlib.h"
#include "traverselib.h"
#include "render.h"
#include "imodel.h"
#include "ientity.h"
#include "eclasslib.h"
#include "stringio.h"
#include "charactermanifest.h"
#include <map>
#include <memory>

class VectorLightList : public LightList
{
	typedef std::vector<const RendererLight*> Lights;
	Lights m_lights;
public:
	void addLight( const RendererLight& light ){
		m_lights.push_back( &light );
	}
	void clear(){
		m_lights.clear();
	}
	void evaluateLights() const override {
	}
	void lightsChanged() const override {
	}
	void forEachLight( const RendererLightCallback& callback ) const override {
		for ( const auto *light : m_lights )
		{
			callback( *light );
		}
	}
};

inline VertexPointer vertexpointer_arbitrarymeshvertex( const ArbitraryMeshVertex* array ){
	return VertexPointer( VertexPointer::pointer( &array->vertex ), sizeof( ArbitraryMeshVertex ) );
}

inline void parseTextureName( CopiedString& name, const char* token ){
	name = StringStream<64>( PathCleaned( PathExtensionless( token ) ) ); // remove extension
}

// generic renderable triangle surface
class Surface final :
	public OpenGLRenderable
{
public:
	typedef VertexBuffer<ArbitraryMeshVertex> vertices_t;
	typedef IndexBuffer indices_t;
private:

	AABB m_aabb_local;
	CopiedString m_shader;
	Shader* m_state;

	vertices_t m_vertices;
	indices_t m_indices;

	void CaptureShader(){
		m_state = GlobalShaderCache().capture( m_shader.c_str() );
	}
	void ReleaseShader(){
		GlobalShaderCache().release( m_shader.c_str() );
	}

public:

	Surface()
		: m_shader( "" ), m_state( 0 ){
		CaptureShader();
	}
	~Surface(){
		ReleaseShader();
	}

	vertices_t& vertices(){
		return m_vertices;
	}
	indices_t& indices(){
		return m_indices;
	}

	void setShader( const char* name ){
		ReleaseShader();
		parseTextureName( m_shader, name );
		CaptureShader();
	}
	const char* getShader() const {
		return m_shader.c_str();
	}
	Shader* getState() const {
		return m_state;
	}
	void updateAABB(){
		m_aabb_local = AABB();
		for ( const auto& v : m_vertices )
			aabb_extend_by_point_safe( m_aabb_local, reinterpret_cast<const Vector3&>( v.vertex ) );



		for ( Surface::indices_t::iterator i = m_indices.begin(); i != m_indices.end(); i += 3 )
		{
			ArbitraryMeshVertex& a = m_vertices[*( i + 0 )];
			ArbitraryMeshVertex& b = m_vertices[*( i + 1 )];
			ArbitraryMeshVertex& c = m_vertices[*( i + 2 )];

			ArbitraryMeshTriangle_sumTangents( a, b, c );
		}

		for ( auto& v : m_vertices )
		{
			vector3_normalise( reinterpret_cast<Vector3&>( v.tangent ) );
			vector3_normalise( reinterpret_cast<Vector3&>( v.bitangent ) );
		}
	}

	void render( RenderStateFlags state ) const override {
#if 1
		if ( ( state & RENDER_BUMP ) != 0 ) {
			gl().glNormalPointer( GL_FLOAT, sizeof( ArbitraryMeshVertex ), &m_vertices.data()->normal );
			gl().glVertexAttribPointer( c_attr_TexCoord0, 2, GL_FLOAT, 0, sizeof( ArbitraryMeshVertex ), &m_vertices.data()->texcoord );
			gl().glVertexAttribPointer( c_attr_Tangent, 3, GL_FLOAT, 0, sizeof( ArbitraryMeshVertex ), &m_vertices.data()->tangent );
			gl().glVertexAttribPointer( c_attr_Binormal, 3, GL_FLOAT, 0, sizeof( ArbitraryMeshVertex ), &m_vertices.data()->bitangent );
		}
		else
		{
			gl().glNormalPointer( GL_FLOAT, sizeof( ArbitraryMeshVertex ), &m_vertices.data()->normal );
			gl().glTexCoordPointer( 2, GL_FLOAT, sizeof( ArbitraryMeshVertex ), &m_vertices.data()->texcoord );
		}
		gl().glVertexPointer( 3, GL_FLOAT, sizeof( ArbitraryMeshVertex ), &m_vertices.data()->vertex );
		gl().glDrawElements( GL_TRIANGLES, GLsizei( m_indices.size() ), RenderIndexTypeID, m_indices.data() );
#else
		gl().glBegin( GL_TRIANGLES );
		for ( unsigned int i = 0; i < m_indices.size(); ++i )
		{
			gl().glTexCoord2fv( &m_vertices[m_indices[i]].texcoord.s );
			gl().glNormal3fv( &m_vertices[m_indices[i]].normal.x );
			gl().glVertex3fv( &m_vertices[m_indices[i]].vertex.x );
		}
		gl().glEnd();
#endif

#if defined( _DEBUG ) && !defined( _DEBUG_QUICKER )
		gl().glBegin( GL_LINES );

		for ( const auto& v : m_vertices )
		{
			Vector3 normal = vector3_added( vertex3f_to_vector3( v.vertex ), vector3_scaled( normal3f_to_vector3( v.normal ), 8 ) );
			gl().glVertex3fv( vertex3f_to_array( v.vertex ) );
			gl().glVertex3fv( vector3_to_array( normal ) );
		}
		gl().glEnd();
#endif
	}

	VolumeIntersectionValue intersectVolume( const VolumeTest& test, const Matrix4& localToWorld ) const {
		return test.TestAABB( m_aabb_local, localToWorld );
	}

	const AABB& localAABB() const {
		return m_aabb_local;
	}

	void render( Renderer& renderer, const Matrix4& localToWorld, Shader* state ) const {
		renderer.SetState( state, Renderer::eFullMaterials );
		renderer.addRenderable( *this, localToWorld );
	}

	void render( Renderer& renderer, const Matrix4& localToWorld ) const {
		render( renderer, localToWorld, m_state );
	}

	void testSelect( Selector& selector, SelectionTest& test, const Matrix4& localToWorld ){
		test.BeginMesh( localToWorld, true );

		SelectionIntersection best;
		test.TestTriangles(
		    vertexpointer_arbitrarymeshvertex( m_vertices.data() ),
		    IndexPointer( m_indices.data(), IndexPointer::index_type( m_indices.size() ) ),
		    best
		);
		if ( best.valid() ) {
			selector.addIntersection( best );
		}
	}
};

class Model;

// skeletal animation of a loaded model; poses a copy with the same surfaces/vertex order
class ModelAnimation
{
public:
	virtual ~ModelAnimation() = default;
	virtual std::vector<std::string> sequences() const = 0;
	virtual int baseSequence() const = 0;	///< the pose the model was built in
	virtual int defaultSequence() const {	///< shown without a "sequence"/"DefaultAnim" key: the idle one, as Hammer shows NPCs
		return baseSequence();
	}
	virtual float duration( int sequence ) const = 0;
	virtual int frames( int sequence ) const {	///< frame count; frame f shows at f / (frames / duration) seconds
		return 1;
	}
	virtual void pose( Model& model, int sequence, float time, const std::vector<float>* flex = nullptr, const PoseLayer* layer = nullptr, const std::vector<float>* delayedFlex = nullptr ) const = 0;	///< flex: a value per flexControllers()
	virtual std::vector<std::string> flexControllers() const { return {}; }
	virtual void poseOnBones( Model& model, const std::vector<std::pair<std::string, Matrix4>>& bones ) const {}	///< bone merge: same-named bones where these are
};

// generic model node
class Model :
	public Cullable,
	public Bounded
{
	typedef std::vector<Surface*> surfaces_t;
	surfaces_t m_surfaces;
	Matrix4 m_local2world;

	AABB m_aabb_local;
	mutable std::map<int, std::unique_ptr<Model>> m_posed; // frame 0 of each sequence asked for, shared by instances
public:
	Callback<void()> m_lightsChanged;
	std::unique_ptr<ModelAnimation> m_animation;
	// Source skins and body groups ("skin", "body" keys)
	std::vector<std::vector<std::string>> m_skinShaders;	///< material of each surface in each skin, empty with a single skin
	std::vector<std::pair<std::string, int>> m_bodyGroups;	///< name, choice count
	std::vector<std::vector<std::string>> m_bodyChoiceNames;	///< each body group's submodel names
	std::vector<std::pair<int, int>> m_surfaceBody;	///< body group and choice of each surface, empty: all drawn
	// Source "ValveBiped.Bip01_R_Hand" bone in this pose: where an NPC holds its weapon, and how a weapon model is held
	Matrix4 m_hand = g_matrix4_identity;
	bool m_hasHand = false;
	std::vector<std::pair<std::string, Matrix4>> m_bones;	///< every bone in this pose, lowercase names, skeleton order: bone merge
	struct Attachment { std::string name; int bone; Matrix4 local; };
	std::vector<Attachment> m_attachments;	///< Source attachment points, on their bones
	std::vector<std::pair<int, std::vector<Vector3>>> m_collision;	///< each .phy solid: its bone (-1: model space), its triangles' corners
	// a jointed .phy (ragdoll) by solid index: its bone (lowercase name, "" when the model lacks it), its parent solid
	// (-1: the root) and where its bone sits in the parent's bone space in the bind pose (Source originParentSpace)
	struct RagdollElement { std::string bone; int parent = -1; Vector3 originInParent; std::array<float, 9> bindInParent{ 1, 0, 0, 0, 1, 0, 0, 0, 1 }; };
	std::vector<RagdollElement> m_ragdoll;

	std::unique_ptr<Model> clone() const {
		auto copy = std::make_unique<Model>();
		copy->m_local2world = m_local2world;
		copy->m_hand = m_hand;
		copy->m_hasHand = m_hasHand;
		copy->m_bones = m_bones;
		copy->m_ragdoll = m_ragdoll;
		for ( const Surface* surf : m_surfaces ) {
			Surface& s = copy->newSurface();
			s.setShader( surf->getShader() );
			s.vertices() = const_cast<Surface*>( surf )->vertices();
			s.indices() = const_cast<Surface*>( surf )->indices();
			s.updateAABB();
		}
		copy->updateAABB();
		return copy;
	}
	/// the model in frame 0 of `sequence`; this one for the base pose or an unknown sequence
	const Model& posed( int sequence ) const {
		if ( !m_animation || sequence < 0 || sequence >= int( m_animation->sequences().size() ) || sequence == m_animation->baseSequence() )
			return *this;
		auto& posed = m_posed[sequence];
		if ( !posed ) {
			posed = clone();
			m_animation->pose( *posed, sequence, 0 );
		}
		return *posed;
	}

	Model() : m_local2world(g_matrix4_identity) {

	}

	~Model(){
		for ( auto *surf : m_surfaces )
		{
			delete surf;
		}
	}

	typedef surfaces_t::const_iterator const_iterator;

	const_iterator begin() const {
		return m_surfaces.begin();
	}
	const_iterator end() const {
		return m_surfaces.end();
	}
	std::size_t size() const {
		return m_surfaces.size();
	}
	Matrix4 getLocalToWorld() const {
		return m_local2world;
	}
	void setLocalToWorld(const Matrix4& localToWorld) {
		m_local2world = localToWorld;
	}

	Surface& newSurface(){
		m_surfaces.push_back( new Surface );
		return *m_surfaces.back();
	}
	void updateAABB(){
		m_aabb_local = AABB();
		for ( const auto *surf : m_surfaces )
		{
			aabb_extend_by_aabb_safe( m_aabb_local, surf->localAABB() );
		}
	}

	VolumeIntersectionValue intersectVolume( const VolumeTest& test, const Matrix4& localToWorld ) const override {
		return test.TestAABB( m_aabb_local, localToWorld );
	}

	virtual const AABB& localAABB() const override {
		return m_aabb_local;
	}

	void testSelect( Selector& selector, SelectionTest& test, const Matrix4& localToWorld ){
		for ( auto *surf : m_surfaces )
		{
			if ( surf->intersectVolume( test.getVolume(), localToWorld ) != c_volumeOutside ) {
				surf->testSelect( selector, test, localToWorld );
			}
		}
	}
};

inline void Surface_addLight( const Surface& surface, VectorLightList& lights, const Matrix4& localToWorld, const RendererLight& light ){
	if ( light.testAABB( aabb_for_oriented_aabb( surface.localAABB(), localToWorld ) ) ) {
		lights.addLight( light );
	}
}

// a Source model drawn on an NPC's bones: its weapon world model ("weapon_mp5" -> models/weapons/w_mp5.mdl), or a
// character manifest bone merge prop (a beret); shared while any NPC uses it
struct SourceWeapon
{
	NodeSmartReference node;
	const Model& model;
};
std::shared_ptr<const SourceWeapon> Source_weaponModel( const char* classname );
std::shared_ptr<const SourceWeapon> Source_sharedModel( std::string path );

class ModelInstance :
	public scene::Instance,
	public Renderable,
	public SelectionTestable,
	public LightCullable,
	public SkinnedModel,
	public ModelAnimated
{
	class TypeCasts
	{
		InstanceTypeCastTable m_casts;
	public:
		TypeCasts(){
			InstanceContainedCast<ModelInstance, Bounded>::install( m_casts );
			InstanceContainedCast<ModelInstance, Cullable>::install( m_casts );
			InstanceStaticCast<ModelInstance, Renderable>::install( m_casts );
			InstanceStaticCast<ModelInstance, SelectionTestable>::install( m_casts );
			InstanceStaticCast<ModelInstance, SkinnedModel>::install( m_casts );
			InstanceStaticCast<ModelInstance, ModelAnimated>::install( m_casts );
		}
		InstanceTypeCastTable& get(){
			return m_casts;
		}
	};

	Model& m_model;

	const LightList* m_lightList;
	typedef Array<VectorLightList> SurfaceLightLists;
	SurfaceLightLists m_surfaceLightLists;

	class Remap
	{
	public:
		CopiedString first;
		Shader* second;
		Remap() : second( 0 ){
		}
	};
	typedef Array<Remap> SurfaceRemaps;
	SurfaceRemaps m_skins;

	std::unique_ptr<Model> m_preview; // model browser playback
	std::unique_ptr<Model> m_animated; // 3D view playback ("Animate Models")
	mutable CopiedString m_sequenceKey;
	mutable int m_sequence = -1;
	mutable const Model* m_entityPose = nullptr;
	mutable CopiedString m_skinKey;

	const Entity* parentEntity() const {
		return path().size() < 2 ? nullptr : Node_getEntity( path().parent() );
	}
	// the parent entity's rendercolor as a material suffix ("|tint r g b"), "" when white
	std::string entityTint() const {
		const Entity* entity = parentEntity();
		Vector3 colour( 255, 255, 255 );
		if ( entity == nullptr || !string_parse_vector3( entity->getKeyValue( "rendercolor" ), colour ) || colour == Vector3( 255, 255, 255 ) )
			return "";
		char tint[64];
		std::snprintf( tint, sizeof( tint ), "|tint %.3f %.3f %.3f", std::clamp( colour.x(), 0.f, 255.f ) / 255, std::clamp( colour.y(), 0.f, 255.f ) / 255, std::clamp( colour.z(), 0.f, 255.f ) / 255 );
		return tint;
	}
	// a Source "skin" or "rendercolor" key change swaps the surfaces' materials
	void updateSkin() const {
		if ( m_model.m_skinShaders.empty() && parentEntity() == nullptr && m_lookSkin < 0 )
			return;
		const std::string skin = entitySkin() + entityTint();
		if ( !string_equal( skin.c_str(), m_skinKey.c_str() ) ) {
			m_skinKey = skin.c_str();
			const_cast<ModelInstance*>( this )->skinChanged(); // ponytail: remaps rebuilt while drawing, the key has no observer here
		}
	}
	// "body" (Hammer) or "SetBodyGroup" (prop_dynamic): one choice per body group
	bool surfaceShown( std::size_t surface, int body ) const {
		if ( surface >= m_model.m_surfaceBody.size() )
			return true;
		const auto [group, choice] = m_model.m_surfaceBody[surface];
		int base = 1;
		for ( int g = 0; g < group; ++g )
			base *= std::max( m_model.m_bodyGroups[g].second, 1 );
		return ( body / base ) % std::max( m_model.m_bodyGroups[group].second, 1 ) == choice;
	}
	// Black Mesa character manifest: what dresses this NPC (its targetname) or ragdoll (its MimicName); the game's picks
	mutable CopiedString m_manifestKey;
	mutable const ManifestCharacter* m_character = nullptr;
	mutable int m_manifestRevision = -1;
	const ManifestCharacter* character() const {
		const Entity* entity = parentEntity();
		if ( entity == nullptr )
			return nullptr;
		const char* mimic = entity->getKeyValue( "MimicName" );
		const char* npcType = entity->getKeyValue( "NPCType" ); // npc_maker: its NPCs, named NPCTargetname
		const char* targetname = entity->getKeyValue( string_empty( npcType ) ? "targetname" : "NPCTargetname" );
		const char* name = string_empty( mimic ) ? targetname : mimic;
		CharacterManifest(); // read again if edited
		if ( !string_equal( name, m_manifestKey.c_str() ) || m_manifestRevision != CharacterManifest_revision() ) {
			m_manifestKey = name;
			m_manifestRevision = CharacterManifest_revision();
			m_character = CharacterManifest_forEntity( string_empty( npcType ) ? entity->getClassName() : npcType, targetname, mimic );
		}
		return m_character;
	}
	int m_lookSkin = -1, m_lookBody = -1; // a dialog's preview of a skin and body
	std::string entitySkin() const {
		if ( m_lookSkin >= 0 )
			return std::to_string( m_lookSkin );
		if ( const ManifestCharacter* character = this->character(); character != nullptr && !character->skins.empty() )
			return std::to_string( character->skins.front() );
		const Entity* entity = parentEntity();
		return entity != nullptr ? entity->getKeyValue( "skin" ) : "";
	}
	int entityBody() const {
		if ( m_lookBody >= 0 )
			return m_lookBody;
		const Entity* entity = parentEntity();
		if ( entity == nullptr )
			return 0;
		if ( const ManifestCharacter* character = this->character(); character != nullptr && !character->bodygroups.empty() ) {
			int value = 0;
			for ( int g = 0, base = 1; g < int( m_model.m_bodyGroups.size() ); base *= std::max( m_model.m_bodyGroups[g].second, 1 ), ++g ) {
				const int choice = character->bodygroup( m_model.m_bodyGroups[g].first.c_str() );
				if ( choice > 0 && choice < m_model.m_bodyGroups[g].second )
					value += choice * base;
			}
			return value;
		}
		const char* body = entity->getKeyValue( "body" );
		if ( string_empty( body ) )
			body = entity->getKeyValue( "SetBodyGroup" );
		int value = 0;
		return string_parse_int( body, value ) ? std::max( value, 0 ) : 0;
	}

	// sequence picked by the parent entity: "DefaultAnim" (sequence name) or "sequence" (index), as Hammer shows it;
	// -1: none, the model's own pose
	int entitySequence() const {
		if ( !m_model.m_animation )
			return -1;
		const Entity* entity = parentEntity();
		if ( entity == nullptr )
			return -1;
		const char* name = entity->getKeyValue( "DefaultAnim" );
		const char* key = string_empty( name ) ? entity->getKeyValue( "sequence" ) : name;
		if ( m_entityPose == nullptr || !string_equal( key, m_sequenceKey.c_str() ) ) {
			m_sequenceKey = key;
			m_sequence = string_empty( key ) ? m_model.m_animation->defaultSequence() : -1;
			if ( !string_empty( name ) ) {
				const auto names = m_model.m_animation->sequences();
				for ( std::size_t i = 0; i < names.size(); ++i )
					if ( string_equal_nocase( names[i].c_str(), name ) )
						m_sequence = int( i );
			}
			else if ( !string_empty( key ) && !string_parse_int( key, m_sequence ) )
				m_sequence = -1;
			m_entityPose = &m_model.posed( m_sequence );
		}
		return m_sequence;
	}
	// prop_ragdoll's "angleOverride" (what the game's wc_update_entity wrote: "solid,pitch yaw roll,..." in world angles,
	// the root solid at the origin): the ragdoll lies as it does in the game (CRagdollProp::InitRagdoll); bones that
	// are no solid follow theirs in the model's own pose
	mutable std::unique_ptr<Model> m_ragdollPosed;
	mutable std::string m_ragdollKey;
	const Model* ragdollPose() const {
		const Entity* entity = parentEntity();
		if ( entity == nullptr || !m_model.m_animation || m_model.m_ragdoll.empty() || string_empty( entity->getKeyValue( "angleOverride" ) ) )
			return nullptr;
		const std::string key = std::string( entity->getKeyValue( "angleOverride" ) ) + '|' + entity->getKeyValue( "angles" );
		if ( m_ragdollPosed && key == m_ragdollKey )
			return m_ragdollPosed.get();
		m_ragdollKey = key;
		// Source AngleMatrix: columns forward, left, up
		const auto angleMatrix = []( const Vector3& a, Vector3 m[3] ){
			const double p = degrees_to_radians( a[0] ), y = degrees_to_radians( a[1] ), r = degrees_to_radians( a[2] );
			const double sp = std::sin( p ), cp = std::cos( p ), sy = std::sin( y ), cy = std::cos( y ), sr = std::sin( r ), cr = std::cos( r );
			m[0] = Vector3( cp * cy, sr * sp * cy - cr * sy, cr * sp * cy + sr * sy ); // rows
			m[1] = Vector3( cp * sy, sr * sp * sy + cr * cy, cr * sp * sy - sr * cy );
			m[2] = Vector3( -sp, sr * cp, cr * cp );
		};
		Vector3 entityRows[3];
		Vector3 entityAngles( 0, 0, 0 );
		string_parse_vector3( entity->getKeyValue( "angles" ), entityAngles );
		angleMatrix( entityAngles, entityRows );
		const auto toLocal = [&]( const Vector3& v ){ // the entity's rotation undone: Eᵀ v
			return Vector3( entityRows[0][0] * v[0] + entityRows[1][0] * v[1] + entityRows[2][0] * v[2],
			                entityRows[0][1] * v[0] + entityRows[1][1] * v[1] + entityRows[2][1] * v[2],
			                entityRows[0][2] * v[0] + entityRows[1][2] * v[1] + entityRows[2][2] * v[2] );
		};
		struct Placed { bool set = false; Vector3 rows[3]; Vector3 origin; }; // world rotation, origin from the entity's
		std::vector<Placed> placed( m_model.m_ragdoll.size() );
		std::vector<std::pair<std::string, Matrix4>> bones;
		std::string text = entity->getKeyValue( "angleOverride" );
		for ( std::size_t at = 0; at < text.size(); ) {
			const std::size_t comma = text.find( ',', at ), next = comma == std::string::npos ? std::string::npos : text.find( ',', comma + 1 );
			if ( comma == std::string::npos )
				break;
			const int index = std::atoi( text.c_str() + at );
			Vector3 angles;
			const bool ok = string_parse_vector3( text.substr( comma + 1, next == std::string::npos ? std::string::npos : next - comma - 1 ).c_str(), angles );
			at = next == std::string::npos ? text.size() : next + 1;
			if ( !ok || index < 0 || std::size_t( index ) >= placed.size() || m_model.m_ragdoll[index].bone.empty() )
				continue;
			const auto& element = m_model.m_ragdoll[index];
			Placed& p = placed[index];
			angleMatrix( angles, p.rows );
			p.set = true;
			p.origin = Vector3( 0, 0, 0 );
			if ( element.parent >= 0 && std::size_t( element.parent ) < placed.size() && placed[element.parent].set ) {
				const Placed& parent = placed[element.parent];
				p.origin = parent.origin + Vector3( vector3_dot( parent.rows[0], element.originInParent ),
				                                    vector3_dot( parent.rows[1], element.originInParent ),
				                                    vector3_dot( parent.rows[2], element.originInParent ) );
			}
			// in the entity's space, as a bone matrix: columns are the rotated axes
			const Vector3 x = toLocal( Vector3( p.rows[0][0], p.rows[1][0], p.rows[2][0] ) ),
			              y = toLocal( Vector3( p.rows[0][1], p.rows[1][1], p.rows[2][1] ) ),
			              z = toLocal( Vector3( p.rows[0][2], p.rows[1][2], p.rows[2][2] ) ), o = toLocal( p.origin );
			bones.emplace_back( element.bone, Matrix4( x[0], x[1], x[2], 0, y[0], y[1], y[2], 0, z[0], z[1], z[2], 0, o[0], o[1], o[2], 1 ) );
		}
		if ( bones.empty() )
			return nullptr;
		m_ragdollPosed = m_model.clone();
		m_model.m_animation->poseOnBones( *m_ragdollPosed, bones );
		return m_ragdollPosed.get();
	}
	mutable std::unique_ptr<Model> m_faced;	///< the entity's pose with its manifest character's face
	mutable const ManifestCharacter* m_facedOf = nullptr;
	mutable int m_facedSequence = -1, m_facedRevision = -1;
	const Model& drawnModel() const {
		if ( m_preview )
			return *m_preview;
		if ( const Model* ragdoll = ragdollPose() )
			return *ragdoll;
		if ( m_animated )
			return *m_animated;
		const int sequence = entitySequence();
		if ( const ManifestCharacter* character = this->character(); character != nullptr && !character->flex.empty() && m_model.m_animation ) {
			if ( !m_faced || m_facedOf != character || m_facedSequence != sequence || m_facedRevision != CharacterManifest_revision() ) {
				const std::vector<float> flex = flexDefaults();
				m_facedRevision = CharacterManifest_revision();
				m_facedOf = character;
				m_facedSequence = sequence;
				m_faced = m_model.clone();
				m_model.m_animation->pose( *m_faced, sequence < 0 ? m_model.m_animation->baseSequence() : sequence, 0, flex.empty() ? nullptr : &flex );
			}
			return *m_faced;
		}
		if ( sequence < 0 )
			return m_model;
		return *m_entityPose;
	}
public:
	std::vector<std::string> sequences() const override {
		return m_model.m_animation ? m_model.m_animation->sequences() : std::vector<std::string>();
	}
	int skinCount() const override {
		return std::max<int>( m_model.m_skinShaders.size(), 1 );
	}
	std::vector<std::pair<std::string, int>> bodyGroups() const override {
		return m_model.m_bodyGroups;
	}
	float sequenceDuration( int sequence ) const override {
		return m_model.m_animation ? m_model.m_animation->duration( sequence ) : 0;
	}
	int currentSequence() const override {
		if ( !m_model.m_animation )
			return -1;
		const int sequence = entitySequence();
		return sequence >= 0 ? sequence : m_model.m_animation->defaultSequence();
	}
	int sequenceFrames( int sequence ) const override {
		return m_model.m_animation ? m_model.m_animation->frames( sequence ) : 1;
	}
	void animate( float time ) override {
		if ( time < 0 || !m_model.m_animation ) {
			m_animated.reset();
			return;
		}
		int sequence = entitySequence();
		if ( sequence < 0 )
			sequence = m_model.m_animation->baseSequence();
		const float duration = m_model.m_animation->duration( sequence );
		if ( sequence < 0 || duration <= 0 )
			return;
		if ( !m_animated )
			m_animated = m_model.clone();
		const std::vector<float> flex = flexDefaults();
		m_model.m_animation->pose( *m_animated, sequence, std::fmod( time, duration ), flex.empty() ? nullptr : &flex );
	}
	// Model Properties' helpers: an attachment's axes and the collision model, on the drawn pose's bones
	int m_showAttachment = -1;
	bool m_showCollision = false;
	Shader* m_helperShader = nullptr;
	mutable RenderablePointVector m_helperLines{ GL_LINES };
	std::string skinName( int skin ) const override {
		const auto& skins = m_model.m_skinShaders;
		if ( skin < 0 || skin >= int( skins.size() ) || skins.size() < 2 )
			return {};
		const auto& other = skins[skin == 0 ? 1 : 0];
		for ( std::size_t s = 0; s < skins[skin].size(); ++s )
			if ( s < other.size() && skins[skin][s] != other[s] ) {
				const std::string& path = skins[skin][s];
				return path.substr( path.find_last_of( '/' ) + 1 );
			}
		return {};
	}
	std::vector<std::string> bodyChoiceNames( std::size_t group ) const override {
		return group < m_model.m_bodyChoiceNames.size() ? m_model.m_bodyChoiceNames[group] : std::vector<std::string>();
	}
	void setPreviewLook( int skin, int body ) override {
		m_lookSkin = skin;
		m_lookBody = body;
		updateSkin();
	}
	std::vector<std::string> attachments() const override {
		std::vector<std::string> names;
		for ( const auto& a : m_model.m_attachments )
			names.push_back( a.name );
		return names;
	}
	bool hasCollision() const override {
		return !m_model.m_collision.empty();
	}
	std::vector<std::pair<std::string, std::array<float, 16>>> poseBones() const override {
		std::vector<std::pair<std::string, std::array<float, 16>>> bones;
		for ( const auto& [ name, matrix ] : drawnModel().m_bones ) {
			std::array<float, 16> m;
			for ( std::size_t i = 0; i < 16; ++i )
				m[i] = matrix[i];
			bones.emplace_back( name, m );
		}
		return bones;
	}
	std::vector<std::array<float, 12>> ragdollBind() const override {
		std::vector<std::array<float, 12>> bind;
		for ( const auto& e : m_model.m_ragdoll ) {
			const auto& r = e.bindInParent;
			bind.push_back( { r[0], r[1], r[2], float( e.originInParent.x() ), r[3], r[4], r[5], float( e.originInParent.y() ), r[6], r[7], r[8], float( e.originInParent.z() ) } );
		}
		return bind;
	}
	void setPreviewHelpers( int attachment, bool collision ) override {
		m_showAttachment = attachment;
		m_showCollision = collision;
		const bool on = attachment >= 0 || collision;
		if ( on && m_helperShader == nullptr )
			m_helperShader = GlobalShaderCache().capture( "$BLENDLINE" ); // per-vertex colour, over the model
		else if ( !on && m_helperShader != nullptr ) {
			GlobalShaderCache().release( "$BLENDLINE" );
			m_helperShader = nullptr;
		}
	}
	void renderHelpers( Renderer& renderer, const Matrix4& localToWorld, const Model& model ) const {
		if ( m_helperShader == nullptr )
			return;
		const auto boneMatrix = [&]( int bone ){
			return bone >= 0 && std::size_t( bone ) < model.m_bones.size() ? model.m_bones[bone].second : g_matrix4_identity;
		};
		m_helperLines.clear();
		if ( m_showCollision ) {
			const Colour4b orange( 255, 150, 0, 255 );
			for ( const auto& [ bone, corners ] : m_model.m_collision ) {
				const Matrix4 m = bone >= 0 ? boneMatrix( bone ) : g_matrix4_identity;
				for ( std::size_t i = 0; i + 2 < corners.size(); i += 3 )
					for ( int e = 0; e < 3; ++e ) {
						m_helperLines.push_back( PointVertex( vertex3f_for_vector3( matrix4_transformed_point( m, corners[i + e] ) ), orange ) );
						m_helperLines.push_back( PointVertex( vertex3f_for_vector3( matrix4_transformed_point( m, corners[i + ( e + 1 ) % 3] ) ), orange ) );
					}
			}
		}
		if ( m_showAttachment >= 0 && std::size_t( m_showAttachment ) < m_model.m_attachments.size() ) {
			const auto& a = m_model.m_attachments[m_showAttachment];
			const Matrix4 m = matrix4_multiplied_by_matrix4( boneMatrix( a.bone ), a.local );
			const Vector3 origin = m.t().vec3();
			const Colour4b colours[3] = { Colour4b( 255, 40, 40, 255 ), Colour4b( 40, 255, 40, 255 ), Colour4b( 60, 120, 255, 255 ) };
			const float length = std::max( 8.f, float( vector3_length( m_model.localAABB().extents ) ) * 0.25f );
			for ( int axis = 0; axis < 3; ++axis ) {
				const Vector3 dir = vector3_normalised( Vector3( m[axis * 4], m[axis * 4 + 1], m[axis * 4 + 2] ) );
				m_helperLines.push_back( PointVertex( vertex3f_for_vector3( origin ), colours[axis] ) );
				m_helperLines.push_back( PointVertex( vertex3f_for_vector3( origin + dir * length ), colours[axis] ) );
			}
		}
		if ( m_helperLines.empty() )
			return;
		renderer.PushState();
		renderer.Highlight( Renderer::ePrimitive, false );
		renderer.SetState( m_helperShader, Renderer::eWireframeOnly );
		renderer.SetState( m_helperShader, Renderer::eFullMaterials );
		renderer.addRenderable( m_helperLines, localToWorld );
		renderer.PopState();
	}
	void setPreviewPose( int sequence, float time, const std::vector<float>& flex = {}, const PoseLayer& layer = {}, const std::vector<float>& delayedFlex = {} ) override {
		if ( !m_model.m_animation || sequence < 0 ) {
			m_preview.reset();
			return;
		}
		if ( !m_preview )
			m_preview = m_model.clone();
		const std::vector<float> faced = flex.empty() ? flexDefaults() : flex;
		m_model.m_animation->pose( *m_preview, sequence, time, faced.empty() ? nullptr : &faced, layer.sequence >= 0 || layer.headYaw != 0 || layer.headPitch != 0 ? &layer : nullptr, delayedFlex.empty() ? nullptr : &delayedFlex );
	}
	std::vector<float> flexDefaults() const override {
		std::vector<float> values;
		const ManifestCharacter* character = this->character();
		if ( character == nullptr || character->flex.empty() )
			return values;
		const auto controllers = flexControllers();
		if ( controllers.empty() )
			return values;
		values.assign( controllers.size(), 0.f );
		for ( const auto& [ name, value ] : character->flex )
			for ( std::size_t c = 0; c < controllers.size(); ++c )
				if ( string_equal_nocase( controllers[c].c_str(), name.c_str() ) )
					values[c] = value;
		return values;
	}
	std::vector<std::string> flexControllers() const override {
		return m_model.m_animation ? m_model.m_animation->flexControllers() : std::vector<std::string>();
	}

	typedef LazyStatic<TypeCasts> StaticTypeCasts;

	Bounded& get( NullType<Bounded> ){
		return m_model;
	}
	Cullable& get( NullType<Cullable> ){
		return m_model;
	}

	void lightsChanged(){
		m_lightList->lightsChanged();
	}
	typedef MemberCaller<ModelInstance, void(), &ModelInstance::lightsChanged> LightsChangedCaller;

	void constructRemaps(){
		// a Source model's own skin table: the "skin" key is a number, not a .skin file; rendercolor tints the materials
		const std::string tint = entityTint();
		if ( !m_model.m_skinShaders.empty() || !tint.empty() ) {
			const std::string skinKey = entitySkin();
			m_skinKey = ( skinKey + tint ).c_str();
			int index = 0;
			if ( !string_parse_int( skinKey.c_str(), index ) || index < 0 || index >= int( m_model.m_skinShaders.size() ) )
				index = 0;
			SurfaceRemaps::iterator j = m_skins.begin();
			std::size_t s = 0;
			for ( Model::const_iterator i = m_model.begin(); i != m_model.end(); ++i, ++j, ++s )
			{
				std::string remap = index < int( m_model.m_skinShaders.size() ) && s < m_model.m_skinShaders[index].size() ? m_model.m_skinShaders[index][s] : std::string();
				if ( remap.empty() || string_equal( remap.c_str(), ( *i )->getShader() ) )
					remap = tint.empty() ? std::string() : ( *i )->getShader();
				if ( !remap.empty() ) {
					remap += tint;
					( *j ).first = remap.c_str();
					( *j ).second = GlobalShaderCache().capture( remap.c_str() );
				}
				else
				{
					( *j ).second = 0;
				}
			}
			return;
		}
		ModelSkin* skin = NodeTypeCast<ModelSkin>::cast( path().parent() );
		if ( skin != 0 && skin->realised() ) {
			SurfaceRemaps::iterator j = m_skins.begin();
			for ( Model::const_iterator i = m_model.begin(); i != m_model.end(); ++i, ++j )
			{
				const char* remap = skin->getRemap( ( *i )->getShader() );
				if ( !string_empty( remap ) ) {
					( *j ).first = remap;
					( *j ).second = GlobalShaderCache().capture( remap );
				}
				else
				{
					( *j ).second = 0;
				}
			}
			SceneChangeNotify();
		}
	}
	void destroyRemaps(){
		for ( auto& [ name, shader ] : m_skins )
		{
			if ( shader != 0 ) {
				GlobalShaderCache().release( name.c_str() );
				shader = 0;
			}
		}
	}
	void skinChanged() override {
		ASSERT_MESSAGE( m_skins.size() == m_model.size(), "ERROR" );
		destroyRemaps();
		constructRemaps();
	}

	ModelInstance( const scene::Path& path, scene::Instance* parent, Model& model ) :
		Instance( path, parent, this, StaticTypeCasts::instance().get(), model.getLocalToWorld() ),
		m_model( model ),
		m_surfaceLightLists( m_model.size() ),
		m_skins( m_model.size() ){
		m_lightList = &GlobalShaderCache().attach( *this );
		m_model.m_lightsChanged = LightsChangedCaller( *this );

		Instance::setTransformChangedCallback( LightsChangedCaller( *this ) );

		constructRemaps();
	}
	~ModelInstance(){
		setPreviewHelpers( -1, false );
		destroyRemaps();

		Instance::setTransformChangedCallback( Callback<void()>() );

		m_model.m_lightsChanged = Callback<void()>();
		GlobalShaderCache().detach( *this );
	}

	void render( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld ) const {
		SurfaceLightLists::const_iterator j = m_surfaceLightLists.begin();
		updateSkin();
		SurfaceRemaps::const_iterator k = m_skins.begin();
		const Model& model = drawnModel();
		const int body = m_model.m_surfaceBody.empty() ? 0 : entityBody();
		std::size_t s = 0;
		for ( Model::const_iterator i = model.begin(); i != model.end(); ++i, ++j, ++k, ++s )
		{
			if ( surfaceShown( s, body ) && ( *i )->intersectVolume( volume, localToWorld ) != c_volumeOutside ) {
				renderer.setLights( *j );
				( *i )->render( renderer, localToWorld, ( *k ).second != 0 ? ( *k ).second : ( *i )->getState() );
			}
		}
		renderWeapon( renderer, volume, localToWorld, model );
		renderBonemerge( renderer, volume, localToWorld, model );
		renderHelpers( renderer, localToWorld, model );
	}
	mutable const ManifestCharacter* m_bonemergeOf = nullptr;
	mutable std::vector<std::shared_ptr<const SourceWeapon>> m_bonemerge;
	mutable std::vector<Matrix4> m_bonemergeToWorld;
	mutable std::vector<std::unique_ptr<Model>> m_bonemergePosed;
	mutable std::vector<std::pair<std::string, Matrix4>> m_bonemergeBones;	///< the NPC pose they were merged on
	// the manifest's bone merge props: their bones put on the NPC's same-named ones (the game's bone merge); a prop
	// without skeleton data goes on its last bone the NPC has too
	void renderBonemerge( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld, const Model& model ) const {
		const ManifestCharacter* character = this->character();
		if ( character != m_bonemergeOf ) {
			m_bonemergeOf = character;
			m_bonemerge.clear();
			if ( character != nullptr )
				for ( const std::string& path : character->bonemerge )
					if ( auto prop = Source_sharedModel( path ) )
						m_bonemerge.push_back( std::move( prop ) );
			m_bonemergeToWorld.resize( m_bonemerge.size() ); // the renderer keeps pointers to these until it draws
			m_bonemergePosed.clear();
			m_bonemergeBones.clear();
		}
		const auto same = []( const auto& a, const auto& b ){
			return a.size() == b.size() && std::equal( a.begin(), a.end(), b.begin(), []( const auto& x, const auto& y ){
				return x.first == y.first && std::memcmp( &x.second, &y.second, sizeof( Matrix4 ) ) == 0;
			} );
		};
		if ( m_bonemergePosed.size() != m_bonemerge.size() || !same( m_bonemergeBones, model.m_bones ) ) {
			m_bonemergeBones = model.m_bones;
			m_bonemergePosed.resize( m_bonemerge.size() );
			for ( std::size_t i = 0; i < m_bonemerge.size(); ++i ) {
				const Model& prop = m_bonemerge[i]->model;
				m_bonemergePosed[i].reset();
				if ( prop.m_animation && !model.m_bones.empty() ) {
					m_bonemergePosed[i] = prop.clone();
					prop.m_animation->poseOnBones( *m_bonemergePosed[i], model.m_bones );
				}
			}
		}
		for ( std::size_t i = 0; i < m_bonemerge.size(); ++i ) {
			if ( const Model* posed = m_bonemergePosed[i].get() ) {
				if ( !m_surfaceLightLists.empty() )
					renderer.setLights( *m_surfaceLightLists.begin() );
				for ( const Surface* surface : *posed )
					if ( surface->intersectVolume( volume, localToWorld ) != c_volumeOutside )
						surface->render( renderer, localToWorld );
				continue;
			}
			const Model& prop = m_bonemerge[i]->model;
			const Matrix4* ours = nullptr;
			const Matrix4* theirs = nullptr;
			for ( const auto& [ name, matrix ] : prop.m_bones )
				for ( const auto& [ npcName, npcMatrix ] : model.m_bones )
					if ( name == npcName )
						ours = &npcMatrix, theirs = &matrix;
			if ( ours == nullptr )
				continue;
			m_bonemergeToWorld[i] = matrix4_multiplied_by_matrix4( localToWorld, matrix4_multiplied_by_matrix4( *ours, matrix4_affine_inverse( *theirs ) ) );
			const Matrix4& toWorld = m_bonemergeToWorld[i];
			if ( !m_surfaceLightLists.empty() )
				renderer.setLights( *m_surfaceLightLists.begin() );
			for ( const Surface* surface : prop )
				if ( surface->intersectVolume( volume, toWorld ) != c_volumeOutside )
					surface->render( renderer, toWorld );
		}
	}
	mutable CopiedString m_weaponKey;
	mutable std::shared_ptr<const SourceWeapon> m_weapon;
	mutable Matrix4 m_weaponToWorld;
	// the NPC's "additionalequipment" in its right hand: the weapon's hand bone put on ours, the game's bone merge
	void renderWeapon( Renderer& renderer, const VolumeTest& volume, const Matrix4& localToWorld, const Model& model ) const {
		const Entity* entity = parentEntity();
		if ( !model.m_hasHand || entity == nullptr )
			return;
		const char* weapon = entity->getKeyValue( "additionalequipment" );
		if ( !string_equal( weapon, m_weaponKey.c_str() ) ) {
			m_weaponKey = weapon;
			m_weapon = string_equal_prefix_nocase( weapon, "weapon_" ) ? Source_weaponModel( weapon ) : nullptr;
		}
		if ( !m_weapon || !m_weapon->model.m_hasHand )
			return;
		// a spawnflag named "No Weapon" (BMS marines) leaves the hands empty
		if ( const auto flags = entity->getEntityClass().flags.find( "spawnflags" ); flags != entity->getEntityClass().flags.end() ) {
			int value = 0;
			string_parse_int( entity->getKeyValue( "spawnflags" ), value );
			for ( std::size_t bit = 0; bit < flags->second.flags.size(); ++bit )
				if ( ( value & ( 1 << bit ) ) && string_equal_nocase( flags->second.flags[bit].displayName.c_str(), "No Weapon" ) )
					return;
		}
		// the renderer keeps a pointer to the matrix until it draws: not a local
		m_weaponToWorld = matrix4_multiplied_by_matrix4( localToWorld, matrix4_multiplied_by_matrix4( model.m_hand, matrix4_affine_inverse( m_weapon->model.m_hand ) ) );
		const Matrix4& toWorld = m_weaponToWorld;
		if ( !m_surfaceLightLists.empty() )
			renderer.setLights( *m_surfaceLightLists.begin() );
		for ( const Surface* surface : m_weapon->model )
			if ( surface->intersectVolume( volume, toWorld ) != c_volumeOutside )
				surface->render( renderer, toWorld );
	}

	// an editor helper (models/editor/...), which Game View hides
	bool editorHelper() const {
		const Entity* entity = parentEntity();
		if ( entity == nullptr )
			return false;
		const char* model = entity->getKeyValue( "model" );
		if ( string_empty( model ) )
			model = entity->getEntityClass().m_modelpath.c_str();
		return string_equal_prefix_nocase( model, "models/editor/" );
	}
	void renderSolid( Renderer& renderer, const VolumeTest& volume ) const override {
		extern bool g_gameView;
		if ( g_gameView && editorHelper() )
			return;
		m_lightList->evaluateLights();

		render( renderer, volume, Instance::localToWorld() );
	}
	void renderWireframe( Renderer& renderer, const VolumeTest& volume ) const override {
		renderSolid( renderer, volume );
	}

	void testSelect( Selector& selector, SelectionTest& test ) override {
		m_model.testSelect( selector, test, Instance::localToWorld() );
	}

	bool testLight( const RendererLight& light ) const override {
		return light.testAABB( worldAABB() );
	}
	void insertLight( const RendererLight& light ) override {
		const Matrix4& localToWorld = Instance::localToWorld();
		SurfaceLightLists::iterator j = m_surfaceLightLists.begin();
		for ( Model::const_iterator i = m_model.begin(); i != m_model.end(); ++i )
		{
			Surface_addLight( *( *i ), *j++, localToWorld, light );
		}
	}
	void clearLights() override {
		for ( auto& lightList : m_surfaceLightLists )
		{
			lightList.clear();
		}
	}
};

class ModelNode final : public scene::Node::Symbiot, public scene::Instantiable
{
	class TypeCasts
	{
		NodeTypeCastTable m_casts;
	public:
		TypeCasts(){
			NodeStaticCast<ModelNode, scene::Instantiable>::install( m_casts );
		}
		NodeTypeCastTable& get(){
			return m_casts;
		}
	};


	scene::Node m_node;
	InstanceSet m_instances;
	Model m_model;
public:

	typedef LazyStatic<TypeCasts> StaticTypeCasts;

	ModelNode() : m_node( this, this, StaticTypeCasts::instance().get(), nullptr ){
	}

	Model& model(){
		return m_model;
	}

	void release() override {
		delete this;
	}
	scene::Node& node(){
		return m_node;
	}

	scene::Instance* create( const scene::Path& path, scene::Instance* parent ) override {
		return new ModelInstance( path, parent, m_model );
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


inline void Surface_constructQuad( Surface& surface, const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d, const Vector3& normal ){
	surface.vertices().push_back(
	    ArbitraryMeshVertex(
	        vertex3f_for_vector3( a ),
	        normal3f_for_vector3( normal ),
	        texcoord2f_from_array( aabb_texcoord_topleft )
	    )
	);
	surface.vertices().push_back(
	    ArbitraryMeshVertex(
	        vertex3f_for_vector3( b ),
	        normal3f_for_vector3( normal ),
	        texcoord2f_from_array( aabb_texcoord_topright )
	    )
	);
	surface.vertices().push_back(
	    ArbitraryMeshVertex(
	        vertex3f_for_vector3( c ),
	        normal3f_for_vector3( normal ),
	        texcoord2f_from_array( aabb_texcoord_botright )
	    )
	);
	surface.vertices().push_back(
	    ArbitraryMeshVertex(
	        vertex3f_for_vector3( d ),
	        normal3f_for_vector3( normal ),
	        texcoord2f_from_array( aabb_texcoord_botleft )
	    )
	);
}

inline void Model_constructNull( Model& model ){
	Surface& surface = model.newSurface();

	AABB aabb( Vector3( 0, 0, 0 ), Vector3( 8, 8, 8 ) );

	const std::array<Vector3, 8> points = aabb_corners( aabb );

	surface.vertices().reserve( 24 );

	Surface_constructQuad( surface, points[2], points[1], points[5], points[6], aabb_normals[0] );
	Surface_constructQuad( surface, points[1], points[0], points[4], points[5], aabb_normals[1] );
	Surface_constructQuad( surface, points[0], points[1], points[2], points[3], aabb_normals[2] );
	Surface_constructQuad( surface, points[0], points[3], points[7], points[4], aabb_normals[3] );
	Surface_constructQuad( surface, points[3], points[2], points[6], points[7], aabb_normals[4] );
	Surface_constructQuad( surface, points[7], points[6], points[5], points[4], aabb_normals[5] );

	surface.indices().reserve( 36 );

	RenderIndex indices[36] = {
		 0,  1,  2,  0,  2,  3,
		 4,  5,  6,  4,  6,  7,
		 8,  9, 10,  8, 10, 11,
		12, 13, 14, 12, 14, 15,
		16, 17, 18, 16, 18, 19,
		20, 21, 22, 20, 22, 23,
	};

	for ( RenderIndex* i = indices; i != indices + ( sizeof( indices ) / sizeof( RenderIndex ) ); ++i )
	{
		surface.indices().insert( *i );
	}

	surface.setShader( "nomodel" );

	surface.updateAABB();

	model.updateAABB();
}
