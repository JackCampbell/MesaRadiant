#pragma once

// MesaRadiant: Source studio models (.mdl 44-49, .vvd 4, .vtx 7), the parts the editor draws and animates.
// Layouts as the engine's public/studio.h and public/optimize.h; little-endian, offsets bounds-checked.
// Bone animation data is not read here: sourcemdl.cpp walks those chains itself (they live in .ani files too).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace studio
{
using Quat = std::array<float, 4>; // x y z w
using Mat34 = std::array<std::array<float, 4>, 3>;

constexpr int FLAG_VERT_ANIM_FIXED_POINT_SCALE = 0x200000;

enum FlexOp {
	FLEX_OP_CONST = 1, FLEX_OP_FETCH1, FLEX_OP_FETCH2, FLEX_OP_ADD, FLEX_OP_SUB, FLEX_OP_MUL, FLEX_OP_DIV, FLEX_OP_NEG,
	FLEX_OP_EXP, FLEX_OP_OPEN, FLEX_OP_CLOSE, FLEX_OP_COMMA, FLEX_OP_MAX, FLEX_OP_MIN, FLEX_OP_2WAY_0, FLEX_OP_2WAY_1,
	FLEX_OP_NWAY, FLEX_OP_COMBO, FLEX_OP_DOMINATE, FLEX_OP_DME_LOWER_EYELID, FLEX_OP_DME_UPPER_EYELID,
};

struct Bone {
	std::string name;
	int parent;
	std::array<float, 3> position, rotationEuler, positionScale, rotationScale;
	Quat rotationQuat;
	Mat34 poseToBone;
};
struct VertAnim { uint16_t index; uint8_t speed, side; int16_t delta[3]; };
struct Flex { int flexDescIndex, flexPair; float target0, target1, target2, target3; std::vector<VertAnim> vertAnims; };
struct Mesh {
	int material, verticesOffset;
	std::vector<Flex> flexes;
	std::vector<uint32_t> indices; // LOD 0 triangles into the .vvd vertices, from the .vtx
};
struct SubModel { std::string name; int verticesCount, verticesOffset; std::vector<Mesh> meshes; };
struct BodyPart { std::string name; std::vector<SubModel> models; };
struct Section { int animBlock, animIndex; };
struct Animation { float fps; int frameCount, animBlock, animIndex, sectionFrames; std::vector<Section> sections; };
struct Sequence { std::string label, activityName; int flags; std::vector<int16_t> animIndices; };
struct Attachment { std::string name; int bone; Mat34 localMatrix; };
struct FlexController { std::string name; float min, max; };
struct FlexRuleOp { int op; union { int index; float value; } d; };
struct FlexRule { int flex; std::vector<FlexRuleOp> ops; };
struct Vertex { float weight[3]; int8_t bones[3]; uint8_t boneCount; float position[3], normal[3], uv[2]; };

class Model
{
	const std::byte* m_data = nullptr;
	std::size_t m_size = 0;
	bool m_ok = true;
	template<typename T> T get( std::size_t at ){
		T v{};
		if ( at + sizeof( T ) <= m_size )
			std::memcpy( &v, m_data + at, sizeof( T ) );
		else
			m_ok = false;
		return v;
	}
	int32_t i32( std::size_t at ){ return get<int32_t>( at ); }
	float f32( std::size_t at ){ return get<float>( at ); }
	std::string str( std::size_t at ){
		if ( at >= m_size )
			return m_ok = false, std::string();
		const void* end = std::memchr( m_data + at, 0, m_size - at );
		return end ? std::string( reinterpret_cast<const char*>( m_data + at ), static_cast<const char*>( end ) ) : std::string();
	}
	std::string rel( std::size_t base, std::size_t field ){ // a string at an offset from its struct
		const int32_t offset = i32( base + field );
		return offset != 0 ? str( base + offset ) : std::string();
	}
	template<std::size_t N> std::array<float, N> floats( std::size_t at ){
		std::array<float, N> v;
		for ( std::size_t i = 0; i < N; ++i )
			v[i] = f32( at + i * 4 );
		return v;
	}
	Mat34 mat34( std::size_t at ){
		Mat34 m;
		for ( int r = 0; r < 3; ++r )
			m[r] = floats<4>( at + r * 16 );
		return m;
	}
	// a count from the file, capped so a broken one cannot ask for more than the file holds
	int count( std::size_t at, std::size_t itemSize ){
		const int32_t n = i32( at );
		return n > 0 && std::size_t( n ) * itemSize <= m_size ? n : 0;
	}
public:
	int version = 0, checksum = 0, flags = 0;
	std::vector<Bone> bones;
	std::vector<BodyPart> bodyParts;
	std::vector<std::string> materials, materialDirectories, flexDescs, includeModels;
	std::vector<std::vector<int16_t>> skins;
	std::vector<Attachment> attachments;
	std::vector<Animation> animations;
	std::vector<Sequence> sequences;
	std::vector<FlexController> flexControllers;
	std::vector<FlexRule> flexRules;
	std::string animationBlocksName;
	std::vector<int> animationBlocks; // each block's start in the .ani file

	bool open( const std::byte* data, std::size_t size ){
		m_data = data, m_size = size, m_ok = true;
		if ( size < 408 || std::memcmp( data, "IDST", 4 ) != 0 )
			return false;
		version = i32( 4 ), checksum = i32( 8 ), flags = i32( 152 );
		if ( version < 44 || version > 49 )
			return false;
		for ( int i = 0, n = count( 156, 216 ), at = i32( 160 ); i < n; ++i ) {
			const std::size_t b = std::size_t( at ) + i * 216;
			bones.push_back( { rel( b, 0 ), i32( b + 4 ), floats<3>( b + 32 ), floats<3>( b + 60 ), floats<3>( b + 72 ), floats<3>( b + 84 ), floats<4>( b + 44 ), mat34( b + 96 ) } );
		}
		for ( int i = 0, n = count( 180, 100 ), at = i32( 184 ); i < n; ++i ) {
			const std::size_t a = std::size_t( at ) + i * 100;
			Animation& anim = animations.emplace_back( Animation{ f32( a + 8 ), i32( a + 16 ), i32( a + 52 ), i32( a + 56 ), i32( a + 84 ), {} } );
			if ( const int sectionIndex = i32( a + 80 ); sectionIndex != 0 && anim.sectionFrames > 0 && anim.frameCount >= 0 )
				for ( int s = 0; s < anim.frameCount / anim.sectionFrames + 2; ++s ) // the count is not stored; studiomdl writes this many
					anim.sections.push_back( { i32( a + sectionIndex + s * 8 ), i32( a + sectionIndex + s * 8 + 4 ) } );
		}
		for ( int i = 0, n = count( 188, 212 ), at = i32( 192 ); i < n; ++i ) {
			const std::size_t s = std::size_t( at ) + i * 212;
			Sequence& seq = sequences.emplace_back( Sequence{ rel( s, 4 ), rel( s, 8 ), i32( s + 12 ), {} } );
			const int animIndexIndex = i32( s + 60 ), g0 = i32( s + 68 ), g1 = i32( s + 72 );
			if ( animIndexIndex != 0 && g0 > 0 && g1 > 0 && std::size_t( g0 ) * g1 * 2 <= size )
				for ( int k = 0; k < g0 * g1; ++k )
					seq.animIndices.push_back( get<int16_t>( s + animIndexIndex + k * 2 ) );
		}
		for ( int i = 0, n = count( 204, 64 ), at = i32( 208 ); i < n; ++i )
			materials.push_back( rel( std::size_t( at ) + i * 64, 0 ) );
		for ( int i = 0, n = count( 212, 4 ), at = i32( 216 ); i < n; ++i )
			materialDirectories.push_back( str( i32( std::size_t( at ) + i * 4 ) ) );
		for ( int f = 0, refs = count( 220, 2 ), families = count( 224, 2 ), at = i32( 228 ); f < families; ++f ) {
			auto& family = skins.emplace_back();
			for ( int r = 0; r < refs; ++r )
				family.push_back( get<int16_t>( std::size_t( at ) + ( std::size_t( f ) * refs + r ) * 2 ) );
		}
		for ( int i = 0, n = count( 232, 16 ), at = i32( 236 ); i < n; ++i ) {
			const std::size_t bp = std::size_t( at ) + i * 16;
			BodyPart& part = bodyParts.emplace_back( BodyPart{ rel( bp, 0 ), {} } );
			for ( int j = 0, models = count( bp + 4, 148 ), modelIndex = i32( bp + 12 ); j < models; ++j ) {
				const std::size_t m = bp + modelIndex + j * 148;
				const std::string name = str( m );
				SubModel& model = part.models.emplace_back( SubModel{ name.substr( 0, 64 ), i32( m + 80 ), i32( m + 84 ), {} } );
				for ( int k = 0, meshes = count( m + 72, 116 ), meshIndex = i32( m + 76 ); k < meshes; ++k ) {
					const std::size_t me = m + meshIndex + k * 116;
					Mesh& mesh = model.meshes.emplace_back( Mesh{ i32( me ), i32( me + 12 ), {}, {} } );
					for ( int l = 0, flexes = count( me + 16, 60 ), flexIndex = i32( me + 20 ); l < flexes; ++l ) {
						const std::size_t fl = me + flexIndex + l * 60;
						Flex& flex = mesh.flexes.emplace_back( Flex{ i32( fl ), i32( fl + 28 ), f32( fl + 4 ), f32( fl + 8 ), f32( fl + 12 ), f32( fl + 16 ), {} } );
						const int verts = count( fl + 20, 16 ), vertIndex = i32( fl + 24 );
						const std::size_t stride = get<uint8_t>( fl + 32 ) == 1 ? 18 : 16; // wrinkle deltas carry one more short
						if ( vertIndex != 0 )
							for ( int v = 0; v < verts; ++v ) {
								const std::size_t va = fl + vertIndex + v * stride;
								flex.vertAnims.push_back( { get<uint16_t>( va ), get<uint8_t>( va + 2 ), get<uint8_t>( va + 3 ),
								                            { get<int16_t>( va + 4 ), get<int16_t>( va + 6 ), get<int16_t>( va + 8 ) } } );
							}
					}
				}
			}
		}
		for ( int i = 0, n = count( 240, 92 ), at = i32( 244 ); i < n; ++i ) {
			const std::size_t a = std::size_t( at ) + i * 92;
			attachments.push_back( { rel( a, 0 ), i32( a + 8 ), mat34( a + 12 ) } );
		}
		for ( int i = 0, n = count( 260, 4 ), at = i32( 264 ); i < n; ++i )
			flexDescs.push_back( rel( std::size_t( at ) + i * 4, 0 ) );
		for ( int i = 0, n = count( 268, 20 ), at = i32( 272 ); i < n; ++i ) {
			const std::size_t c = std::size_t( at ) + i * 20;
			flexControllers.push_back( { rel( c, 4 ), f32( c + 12 ), f32( c + 16 ) } );
		}
		for ( int i = 0, n = count( 276, 12 ), at = i32( 280 ); i < n; ++i ) {
			const std::size_t r = std::size_t( at ) + i * 12;
			FlexRule& rule = flexRules.emplace_back( FlexRule{ i32( r ), {} } );
			for ( int k = 0, ops = count( r + 4, 8 ), opIndex = i32( r + 8 ); k < ops; ++k ) {
				FlexRuleOp op{ i32( r + opIndex + k * 8 ), {} };
				op.d.index = i32( r + opIndex + k * 8 + 4 );
				rule.ops.push_back( op );
			}
		}
		for ( int i = 0, n = count( 336, 8 ), at = i32( 340 ); i < n; ++i )
			includeModels.push_back( rel( std::size_t( at ) + i * 8, 4 ) );
		if ( const int nameIndex = i32( 348 ); nameIndex != 0 )
			animationBlocksName = str( nameIndex );
		for ( int i = 0, n = count( 352, 8 ), at = i32( 356 ); i < n; ++i )
			animationBlocks.push_back( i32( std::size_t( at ) + i * 8 ) );
		return m_ok;
	}

	// the .vtx: each mesh's LOD 0 triangles (the first strip group format optimize.h describes: no topology indices)
	bool openVtx( const std::byte* data, std::size_t size ){
		m_data = data, m_size = size, m_ok = true;
		if ( size < 36 || i32( 0 ) != 7 || i32( 16 ) != checksum )
			return false;
		const int parts = count( 28, 8 ), partOffset = i32( 32 );
		for ( int i = 0; i < parts && std::size_t( i ) < bodyParts.size(); ++i ) {
			const std::size_t bp = std::size_t( partOffset ) + i * 8;
			const int models = count( bp, 8 ), modelOffset = i32( bp + 4 );
			for ( int j = 0; j < models && std::size_t( j ) < bodyParts[i].models.size(); ++j ) {
				SubModel& model = bodyParts[i].models[j];
				const std::size_t m = bp + modelOffset + j * 8;
				if ( count( m, 12 ) < 1 )
					continue;
				const std::size_t lod = m + i32( m + 4 ); // LOD 0
				const int meshes = count( lod, 9 ), meshOffset = i32( lod + 4 );
				for ( int k = 0; k < meshes && std::size_t( k ) < model.meshes.size(); ++k ) {
					Mesh& mesh = model.meshes[k];
					const std::size_t me = lod + meshOffset + k * 9;
					const int groups = count( me, 25 ), groupOffset = i32( me + 4 );
					for ( int g = 0; g < groups; ++g ) {
						const std::size_t sg = me + groupOffset + g * 25;
						const int verts = count( sg, 9 ), vertOffset = i32( sg + 4 ), indices = count( sg + 8, 2 ), indexOffset = i32( sg + 12 );
						const int strips = count( sg + 16, 27 ), stripOffset = i32( sg + 20 );
						const bool intIds = get<uint8_t>( sg + 24 ) & 0x10; // STRIPGROUP_USES_INT_VERTEX_ID: Vertex_t, else OriginalVertex_t
						const std::size_t vertSize = intIds ? 11 : 9;
						const auto vertex = [&]( int strip, int i ){
							const int index = get<uint16_t>( sg + indexOffset + std::size_t( strip + i ) * 2 );
							if ( strip + i >= indices || index >= verts ) {
								m_ok = false;
								return 0u;
							}
							const std::size_t v = sg + vertOffset + index * vertSize + 4;
							return uint32_t( intIds ? uint32_t( i32( v ) ) : get<uint16_t>( v ) ) + mesh.verticesOffset + model.verticesOffset / 48;
						};
						for ( int s = 0; s < strips; ++s ) {
							const std::size_t st = sg + stripOffset + s * 27;
							const int n = i32( st ), first = i32( st + 4 );
							const auto add = [&]( int a, int b, int c ){
								mesh.indices.insert( mesh.indices.end(), { vertex( first, a ), vertex( first, b ), vertex( first, c ) } );
							};
							if ( get<uint8_t>( st + 18 ) & 1 ) // STRIP_IS_TRILIST; reversed winding
								for ( int t = 0; t + 2 < n; t += 3 )
									add( t, t + 2, t + 1 );
							else // tristrip
								for ( int t = 0; t + 2 < n; ++t )
									t & 1 ? add( t, t + 2, t + 1 ) : add( t + 1, t + 2, t );
						}
					}
				}
			}
		}
		return m_ok;
	}

	// the .vvd: LOD 0's vertices (the fixup table puts them in mesh order)
	bool openVvd( const std::byte* data, std::size_t size, std::vector<Vertex>& out ){
		m_data = data, m_size = size, m_ok = true;
		if ( size < 64 || std::memcmp( data, "IDSV", 4 ) != 0 || i32( 4 ) != 4 || i32( 8 ) != checksum )
			return false;
		const int lod0 = count( 16, 48 ), fixups = count( 48, 12 ), fixupStart = i32( 52 ), vertexStart = i32( 56 );
		const auto read = [&]( int i ){
			const std::size_t v = std::size_t( vertexStart ) + std::size_t( i ) * 48;
			Vertex vertex{};
			if ( v + 48 <= m_size )
				std::memcpy( &vertex, m_data + v, 48 );
			if ( v + 48 > m_size )
				m_ok = false;
			out.push_back( vertex );
		};
		if ( fixups == 0 )
			for ( int i = 0; i < lod0; ++i )
				read( i );
		for ( int f = 0; f < fixups; ++f ) // every fixup is used by LOD 0
			for ( int i = 0, from = i32( fixupStart + f * 12 + 4 ), n = i32( fixupStart + f * 12 + 8 ); i < n && m_ok; ++i )
				read( from + i );
		return m_ok;
	}
};
static_assert( sizeof( Vertex ) == 48 && offsetof( Vertex, position ) == 16 && offsetof( Vertex, uv ) == 40 );
}
