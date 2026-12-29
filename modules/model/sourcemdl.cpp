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

#ifndef NO_SOURCEMDL

#include "sourcemdl.h"

#include "ifilesystem.h"
#include "imodel.h"
#include <optional>
#include <functional>

#include "imagelib.h"
#include "bytestreamutils.h"

#include "model.h"

#include "studiomodel.h"
#include <set>

static std::string findMaterialPath( const std::vector<std::string>& paths, const std::string& name ) {
	std::string material = "";
	for ( auto path : paths ) {
		std::string filename = std::format("materials/{}{}.vmt", path, name);
		for ( char& c : filename ) {
			if ( c == '\\' ) {
				c = '/';
			} else {
				c = std::tolower( c );
			}
		}
		ArchiveFile* file = GlobalFileSystem().openFile( filename.c_str() );
		if ( file ) {
			material = std::format("materials/{}{}", path, name);
			for ( char& c : material ) {
				if ( c == '\\' ) {
					c = '/';
				} else {
					c = std::tolower( c );
				}
			}
			file->release();
			break;
		}
	}
	return material;
}

// Source draws a model in the pose of its first animation's first frame: boneToWorld(frame 0) * poseToBone * vertex.
// For animated props (inbound_tram, escalator) that pose rotates the root bone, so the raw .vvd vertices face wrong.
using Mat34 = std::array<std::array<float, 4>, 3>;

static Mat34 mat34_multiplied( const Mat34& a, const Mat34& b ){
	Mat34 r{};
	for ( int i = 0; i < 3; ++i )
		for ( int j = 0; j < 4; ++j )
			r[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + ( j == 3 ? a[i][3] : 0 );
	return r;
}

// Source QuaternionMatrix; quat is x y z w
static Mat34 mat34_for_bone( const studio::Quat& q, const Vector3& p ){
	const float x = q[0], y = q[1], z = q[2], w = q[3];
	return {{
		{ 1 - 2 * y * y - 2 * z * z, 2 * x * y - 2 * w * z, 2 * x * z + 2 * w * y, p[0] },
		{ 2 * x * y + 2 * w * z, 1 - 2 * x * x - 2 * z * z, 2 * y * z - 2 * w * x, p[1] },
		{ 2 * x * z - 2 * w * y, 2 * y * z + 2 * w * x, 1 - 2 * x * x - 2 * y * y, p[2] },
	}};
}

// Source AngleQuaternion( RadianEuler ): x = roll, y = pitch, z = yaw
static studio::Quat quat_for_radian_euler( const Vector3& e ){
	const float sr = std::sin( e[0] * 0.5f ), cr = std::cos( e[0] * 0.5f );
	const float sp = std::sin( e[1] * 0.5f ), cp = std::cos( e[1] * 0.5f );
	const float sy = std::sin( e[2] * 0.5f ), cy = std::cos( e[2] * 0.5f );
	return { sr * cp * cy - cr * sp * sy, cr * sp * cy + sr * cp * sy, cr * cp * sy - sr * sp * cy, cr * cp * cy + sr * sp * sy };
}

// Source QuaternionMult, QuaternionScale and a blend toward q by w (mathlib), for layered sequences
static studio::Quat quat_mult( const studio::Quat& p, const studio::Quat& q ){
	return { p[0] * q[3] + p[3] * q[0] + p[1] * q[2] - p[2] * q[1],
	         p[1] * q[3] + p[3] * q[1] + p[2] * q[0] - p[0] * q[2],
	         p[2] * q[3] + p[3] * q[2] + p[0] * q[1] - p[1] * q[0],
	         p[3] * q[3] - p[0] * q[0] - p[1] * q[1] - p[2] * q[2] };
}
static studio::Quat quat_normalised( studio::Quat q ){
	const float l = std::sqrt( q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3] );
	if ( l > 0 )
		for ( int i = 0; i < 4; ++i )
			q[i] /= l;
	return q;
}
static studio::Quat quat_scaled( const studio::Quat& p, float t ){ // the rotation p, t of the way from none
	const float sinom = std::min( std::sqrt( p[0] * p[0] + p[1] * p[1] + p[2] * p[2] ), 1.f );
	const float sinsom = std::sin( std::asin( sinom ) * t );
	const float k = sinsom / ( sinom + 1e-7f ), r = std::sqrt( std::max( 1 - sinsom * sinsom, 0.f ) );
	return { p[0] * k, p[1] * k, p[2] * k, p[3] < 0 ? -r : r };
}
static studio::Quat quat_blended( const studio::Quat& a, studio::Quat b, float w ){ // ponytail: nlerp, not Source's slerp
	if ( a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3] < 0 )
		for ( int i = 0; i < 4; ++i )
			b[i] = -b[i];
	return quat_normalised( { a[0] + ( b[0] - a[0] ) * w, a[1] + ( b[1] - a[1] ) * w, a[2] + ( b[2] - a[2] ) * w, a[3] + ( b[3] - a[3] ) * w } );
}

// Source Vector48 is three IEEE half floats
static float half_to_float( uint16_t h ){
	const int e = ( h >> 10 ) & 0x1f, m = h & 0x3ff;
	const float v = e == 0 ? std::ldexp( float( m ), -24 )
	              : e == 31 ? ( m ? NAN : INFINITY )
	              : std::ldexp( float( m + 1024 ), e - 25 );
	return ( h & 0x8000 ) ? -v : v;
}

// mstudioanimvalue_t: a span header (valid, total) or a value
union AnimValue {
	struct { uint8_t valid, total; } num;
	int16_t value;
};

// Source Quaternion48/64: (v - half) / (half + 0.5), w from the remainder and its sign bit
static studio::Quat quat48( const uint8_t* b ){
	uint16_t x, y, zw;
	std::memcpy( &x, b, 2 ), std::memcpy( &y, b + 2, 2 ), std::memcpy( &zw, b + 4, 2 );
	const float fx = ( x - 32768.f ) / 32768.f, fy = ( y - 32768.f ) / 32768.f, fz = ( ( zw & 0x7fff ) - 16384.f ) / 16384.f;
	const float fw = std::sqrt( std::max( 0.f, 1 - fx * fx - fy * fy - fz * fz ) );
	return { fx, fy, fz, zw & 0x8000 ? -fw : fw };
}
static studio::Quat quat64( const uint8_t* b ){
	uint64_t v;
	std::memcpy( &v, b, 8 );
	const double fx = ( double( v & 0x1fffff ) - 1048576.0 ) / 1048576.5, fy = ( double( ( v >> 21 ) & 0x1fffff ) - 1048576.0 ) / 1048576.5,
	             fz = ( double( ( v >> 42 ) & 0x1fffff ) - 1048576.0 ) / 1048576.5;
	const double fw = std::sqrt( std::max( 0.0, 1 - fx * fx - fy * fy - fz * fz ) );
	return { float( fx ), float( fy ), float( fz ), float( v >> 63 ? -fw : fw ) };
}

// value at `frame` of each RLE stream concatenated into `data`;
// a span holds `valid` values for `total` frames, frames past the last valid value repeat it (Source ExtractAnimValue)
static std::vector<int16_t> rle_frameValues( const std::vector<AnimValue>& data, int frameCount, int streams, int frame ){
	std::vector<int16_t> out;
	std::size_t i = 0;
	for ( int s = 0; s < streams; ++s ) {
		int covered = 0;
		bool found = false;
		while ( covered < frameCount && i < data.size() ) {
			const auto header = data[i];
			const int count = header.num.valid == 0 ? 1 : header.num.valid;
			if ( !found && frame < covered + header.num.total ) {
				const std::size_t v = i + 1 + std::min( frame - covered, count - 1 );
				out.push_back( v < data.size() ? data[v].value : 0 );
				found = true;
			}
			i += 1 + count;
			covered += header.num.total;
			if ( header.num.total == 0 )
				break; // corrupt span, would never advance
		}
		if ( !found )
			out.push_back( 0 );
	}
	return out;
}

// one bone's data in an animation (mstudioanim_t)
struct AnimBone {
	enum { FLAG_RAW_POS = 1, FLAG_RAW_ROT = 2, FLAG_ANIM_POS = 4, FLAG_ANIM_ROT = 8, FLAG_DELTA = 16, FLAG_RAW_ROT2 = 32 };
	uint8_t bone, flags;
	std::optional<studio::Quat> staticRotation;
	std::optional<std::array<uint16_t, 3>> staticPosition;
	std::optional<std::array<int16_t, 3>> animRotationPtr, animPositionPtr;
	std::vector<AnimValue> animRotationData, animPositionData;
};
using BoneAnims = std::vector<AnimBone>;

// mstudioanim_t chain at `pos` (bone, flags, next offset, static rot/pos, value pointers to RLE streams),
// in the .mdl, a section of it or an .ani block
static BoneAnims parseAnimChain( const std::vector<std::byte>& buf, std::size_t pos, int frames ){
	using Bone = AnimBone;
	const auto read = [&]( std::size_t at, auto& value ){
		if ( at + sizeof( value ) > buf.size() )
			return false;
		std::memcpy( &value, buf.data() + at, sizeof( value ) );
		return true;
	};
	const auto readRLE = [&]( std::size_t at, std::vector<AnimValue>& out ){
		int covered = 0;
		AnimValue value;
		while ( covered < frames && read( at, value ) ) {
			at += 2;
			out.push_back( value );
			const int count = value.num.valid == 0 ? 1 : value.num.valid;
			for ( int i = 0; i < count && read( at, value ); ++i, at += 2 )
				out.push_back( value );
			if ( out[out.size() - count - 1].num.total == 0 )
				break;
			covered += out[out.size() - count - 1].num.total;
		}
	};
	BoneAnims chain;
	for ( int guard = 0; guard < 256; ++guard ) {
		uint8_t bone, flags;
		int16_t next;
		if ( !read( pos, bone ) || !read( pos + 1, flags ) || !read( pos + 2, next ) || bone == 255 )
			break;
		Bone& ba = chain.emplace_back();
		ba.bone = bone;
		ba.flags = flags;
		std::size_t at = pos + 4;
		if ( flags & Bone::FLAG_RAW_ROT2 ) {
			std::array<uint8_t, 8> q;
			if ( read( at, q ) )
				ba.staticRotation = quat64( q.data() );
			at += 8;
		}
		else if ( flags & Bone::FLAG_RAW_ROT ) {
			std::array<uint8_t, 6> q;
			if ( read( at, q ) )
				ba.staticRotation = quat48( q.data() );
			at += 6;
		}
		if ( flags & Bone::FLAG_RAW_POS ) {
			std::array<uint16_t, 3> v;
			read( at, v );
			ba.staticPosition = v;
			at += 6;
		}
		for ( const auto [ flag, ptr, data ] : { std::tuple( Bone::FLAG_ANIM_ROT, &ba.animRotationPtr, &ba.animRotationData ),
		                                         std::tuple( Bone::FLAG_ANIM_POS, &ba.animPositionPtr, &ba.animPositionData ) } ) {
			if ( !( flags & flag ) )
				continue;
			std::array<int16_t, 3> offsets;
			read( at, offsets );
			*ptr = offsets;
			for ( int c = 0; c < 3; ++c )
				if ( offsets[c] > 0 )
					readRLE( at + offsets[c], *data );
			at += 6;
		}
		if ( next == 0 )
			break;
		pos += next;
	}
	return chain;
}

// animation played by a sequence: its first blend entry
static int sequenceAnimation( const studio::Model& mdl, int sequence ){
	const auto& sequences = mdl.sequences;
	if ( sequence < 0 || std::size_t( sequence ) >= sequences.size() || sequences[sequence].animIndices.empty() )
		return mdl.animations.empty() ? -1 : 0;
	const int anim = sequences[sequence].animIndices[0];
	return anim >= 0 && std::size_t( anim ) < mdl.animations.size() ? anim : -1;
}

// one animation frame's bones into rot/pos, indexed by the base model's bones (boneMap maps the animation's to them):
// weight < 0 replaces them (delta data skipped, it isn't a pose); else delta data is added by weight, as Source's
// SlerpBones does for a delta sequence (post: q * (w * delta), else (w * delta) * q; pos + delta * w), and other data blended toward
static void poseBoneAnims( const studio::Model& animMdl, const BoneAnims& boneAnims, int rleFrames, int frame, const std::vector<int>* boneMap,
                           std::vector<studio::Quat>& rot, std::vector<Vector3>& pos, float weight = -1, bool post = false ){
	const int frameCount = std::max( rleFrames, 1 );
	frame = std::clamp( frame, 0, frameCount - 1 );
	for ( const auto& ba : boneAnims ) {
		const bool delta = ba.flags & AnimBone::FLAG_DELTA;
		if ( ba.bone >= animMdl.bones.size() || ( delta && weight < 0 ) )
			continue;
		const int t = boneMap != nullptr ? ( *boneMap )[ba.bone] : int( ba.bone );
		if ( t < 0 || std::size_t( t ) >= rot.size() )
			continue;
		const auto& bone = animMdl.bones[ba.bone]; // scales the data was encoded with
		std::optional<studio::Quat> q;
		std::optional<Vector3> p;
		if ( ba.staticRotation )
			q = ba.staticRotation;
		else if ( ba.animRotationPtr ) {
			const auto& ptr = *ba.animRotationPtr;
			const int streams = ( ptr[0] > 0 ) + ( ptr[1] > 0 ) + ( ptr[2] > 0 );
			const auto value = rle_frameValues( ba.animRotationData, frameCount, streams, frame );
			Vector3 euler = delta ? Vector3( 0, 0, 0 ) : Vector3( bone.rotationEuler[0], bone.rotationEuler[1], bone.rotationEuler[2] );
			for ( int c = 0, k = 0; c < 3; ++c )
				if ( ptr[c] > 0 && k < int( value.size() ) )
					euler[c] += value[k++] * bone.rotationScale[c];
			q = quat_for_radian_euler( euler );
		}
		if ( ba.staticPosition ) {
			const auto& v = *ba.staticPosition;
			p = Vector3( half_to_float( v[0] ), half_to_float( v[1] ), half_to_float( v[2] ) );
		}
		else if ( ba.animPositionPtr ) {
			const auto& ptr = *ba.animPositionPtr;
			const int streams = ( ptr[0] > 0 ) + ( ptr[1] > 0 ) + ( ptr[2] > 0 );
			const auto value = rle_frameValues( ba.animPositionData, frameCount, streams, frame );
			p = delta ? Vector3( 0, 0, 0 ) : Vector3( bone.position[0], bone.position[1], bone.position[2] );
			for ( int c = 0, k = 0; c < 3; ++c )
				if ( ptr[c] > 0 && k < int( value.size() ) )
					( *p )[c] += value[k++] * bone.positionScale[c];
		}
		if ( weight < 0 ) {
			if ( q ) rot[t] = *q;
			if ( p ) pos[t] = *p;
		}
		else if ( delta ) {
			if ( q ) rot[t] = quat_normalised( post ? quat_mult( rot[t], quat_scaled( *q, weight ) ) : quat_mult( quat_scaled( *q, weight ), rot[t] ) );
			if ( p ) pos[t] += *p * weight;
		}
		else {
			if ( q ) rot[t] = quat_blended( rot[t], *q, weight );
			if ( p ) pos[t] = pos[t] + ( *p - pos[t] ) * weight;
		}
	}
}

// per-bone skinning matrix of `base`: boneToWorld( animation, frame ) * poseToBone;
// the animation may come from an $includemodel file, its bones mapped to ours by name through boneMap
// merge: bones put where another model's same-named ones are (lowercase names, that model's space), the game's bone merge
static std::vector<Mat34> sourceBoneMatrices( const studio::Model& base, const studio::Model* animMdl, const BoneAnims* boneAnims, int rleFrames, int frame, const std::vector<int>* boneMap, Model* handOf = nullptr,
                                              const std::vector<std::pair<std::string, Matrix4>>* merge = nullptr,
                                              const std::function<void( std::vector<studio::Quat>&, std::vector<Vector3>& )>& layer = {},
                                              const std::function<void( std::size_t, Mat34& )>& turn = {} ){
	const auto& bones = base.bones;
	std::vector<studio::Quat> rot( bones.size() );
	std::vector<Vector3> pos( bones.size() );
	for ( std::size_t b = 0; b < bones.size(); ++b ) {
		rot[b] = bones[b].rotationQuat;
		pos[b] = Vector3( bones[b].position[0], bones[b].position[1], bones[b].position[2] );
	}
	if ( animMdl != nullptr && boneAnims != nullptr )
		poseBoneAnims( *animMdl, *boneAnims, rleFrames, frame, boneMap, rot, pos );
	if ( layer )
		layer( rot, pos );
	std::vector<Mat34> world( bones.size() ), skin( bones.size() );
	if ( handOf != nullptr )
		handOf->m_bones.clear();
	for ( std::size_t b = 0; b < bones.size(); ++b ) {
		const Mat34 local = mat34_for_bone( rot[b], pos[b] );
		const int parent = bones[b].parent;
		world[b] = parent >= 0 && std::size_t( parent ) < b ? mat34_multiplied( world[parent], local ) : local;
		if ( turn )
			turn( b, world[b] ); // before its children take it
		if ( merge != nullptr ) {
			std::string name = bones[b].name;
			std::transform( name.begin(), name.end(), name.begin(), ::tolower );
			for ( const auto& [ other, matrix ] : *merge )
				if ( other == name ) {
					for ( int i = 0; i < 3; ++i )
						for ( int j = 0; j < 4; ++j )
							world[b][i][j] = matrix[j * 4 + i];
					break;
				}
		}
		skin[b] = mat34_multiplied( world[b], bones[b].poseToBone );
		if ( handOf != nullptr ) {
			const Mat34& m = world[b];
			const Matrix4 matrix( m[0][0], m[1][0], m[2][0], 0,
			                      m[0][1], m[1][1], m[2][1], 0,
			                      m[0][2], m[1][2], m[2][2], 0,
			                      m[0][3], m[1][3], m[2][3], 1 );
			std::string name = bones[b].name;
			std::transform( name.begin(), name.end(), name.begin(), ::tolower );
			if ( name == "valvebiped.bip01_r_hand" ) {
				handOf->m_hand = matrix;
				handOf->m_hasHand = true;
			}
			handOf->m_bones.emplace_back( std::move( name ), matrix );
		}
	}
	return skin;
}

// weighted bone skinning of one vertex
static void skinVertex( const studio::Vertex& vertex, const std::vector<Mat34>& skin, Vector3& pos, Vector3& nrm ){
	pos = nrm = Vector3( 0, 0, 0 );
	float total = 0;
	for ( int k = 0; k < std::min<int>( vertex.boneCount, 3 ); ++k ) {
		const int b = vertex.bones[k];
		const float wgt = vertex.weight[k];
		if ( b < 0 || std::size_t( b ) >= skin.size() || wgt <= 0 )
			continue;
		const Mat34& m = skin[b];
		for ( int r = 0; r < 3; ++r ) {
			pos[r] += wgt * ( m[r][0] * vertex.position[0] + m[r][1] * vertex.position[1] + m[r][2] * vertex.position[2] + m[r][3] );
			nrm[r] += wgt * ( m[r][0] * vertex.normal[0] + m[r][1] * vertex.normal[1] + m[r][2] * vertex.normal[2] );
		}
		total += wgt;
	}
	if ( total <= 0 ) { // no usable weights: as stored
		pos = Vector3( vertex.position[0], vertex.position[1], vertex.position[2] );
		nrm = Vector3( vertex.normal[0], vertex.normal[1], vertex.normal[2] );
	}
	else {
		pos /= total;
		nrm = vector3_normalised( nrm );
	}
}

static void processSourceMesh( const studio::Model& mdl, const std::vector<studio::Vertex>& vertices, const studio::Mesh& mesh, const std::vector<Mat34>& skin, Model& model, std::vector<std::vector<uint32_t>>& sources) {

	if ( !mesh.indices.size() || !vertices.size() ) {
		return;
	}

	Surface& surface = model.newSurface();
	auto& source = sources.emplace_back(); // baked vertex of each surface vertex, for re-posing

	// read in geometry
	std::map<uint32_t, size_t> indicesMap;
	for ( size_t i = 0; i < mesh.indices.size(); i += 3 ) {
		bool faceOk = true;
		for ( size_t j = 2; j != (size_t)-1; j-- ) {
			if ( mesh.indices[i + j] >= vertices.size() ) {
				faceOk = false;
				break;
			}
		}
		if ( faceOk ) {
			for ( size_t j = 2; j != (size_t)-1; j-- ) {
				if ( !indicesMap.contains( mesh.indices[i + j] ) ) {
					indicesMap[mesh.indices[i + j]] = surface.vertices().size();
					auto& vertex = vertices[mesh.indices[i + j]];
					source.push_back( mesh.indices[i + j] );
					Vector3 pos, nrm;
					skinVertex( vertex, skin, pos, nrm );
					surface.vertices().push_back(
						ArbitraryMeshVertex(
							Vertex3f( pos[0], pos[1], pos[2] ),
							Normal3f( nrm[0], nrm[1], nrm[2] ),
							TexCoord2f( vertex.uv[0], vertex.uv[1] )
						)
					);
				}
				surface.indices().insert( indicesMap[mesh.indices[i + j]] );
			}
		}
	}

	// material
	bool foundShader = false;
	if ( mesh.material >= 0 && std::size_t( mesh.material ) < mdl.materials.size() ) {
		std::string material = findMaterialPath( mdl.materialDirectories, mdl.materials[mesh.material] );
		if ( material.length() > 0 ) {
			surface.setShader( material.c_str() );
			foundShader = true;
		}
	}
	if ( !foundShader ) {
		surface.setShader( "nomodel" );
	}

	// update aabb
	surface.updateAABB();
	model.updateAABB();
}

// keeps the parsed model to pose copies of the Model in any sequence/time;
// sequences are the model's own followed by those of its $includemodel files, like Source's virtual model
class SourceMDLAnimation final : public ModelAnimation
{
public:
	struct Source {
		std::shared_ptr<const studio::Model> mdl;
		std::shared_ptr<const std::vector<std::byte>> bytes; // the .mdl, for animation sections
		std::vector<int> boneMap; // empty for the model itself
		mutable std::vector<std::byte> ani; // external animation blocks, read on first use
		mutable bool aniRead = false;
		mutable std::map<std::pair<int, int>, BoneAnims> chains; // ( animation, section )
	};
private:
	struct Sequence {
		std::string label;
		std::size_t source;
		int animation;
		bool idle; // activity ACT_IDLE
		bool post; // STUDIO_POST: a delta layer applied after the base rotation
	};
	studio::Model m_mdl;
	std::vector<studio::Vertex> m_baked;
	std::vector<std::vector<uint32_t>> m_sources;
	std::vector<Source> m_animSources;
	std::vector<Sequence> m_sequences;
	// face shapes: a mesh flex moves its vertices by delta * the weight its flex description gets from the flex rules
	struct FlexVert { uint32_t vertex; float speed, side; Vector3 delta; };
	struct MeshFlex { int desc, pair; float target[4]; std::vector<FlexVert> verts; };
	std::vector<MeshFlex> m_flexes;
	static float rampFlexWeight( const MeshFlex& flex, float w ){ // Source CStudioRender::RampFlexWeight
		if ( w <= flex.target[0] || w >= flex.target[3] )
			return 0;
		if ( w < flex.target[1] )
			return ( w - flex.target[0] ) / ( flex.target[1] - flex.target[0] );
		if ( w > flex.target[2] )
			return ( flex.target[3] - w ) / ( flex.target[3] - flex.target[2] );
		return 1;
	}
	// flex description weights from controller values, Source CStudioHdr::RunFlexRules
	std::vector<float> runFlexRules( const std::vector<float>& values ) const {
		const auto& mdl = m_mdl;
		const auto src = [&]( int controller ){
			return controller >= 0 && std::size_t( controller ) < values.size() ? values[controller] : 0.f;
		};
		const auto unit = [&]( int controller, float lo, float hi ){ // the controller's value remapped from its range to lo..hi
			if ( controller < 0 || std::size_t( controller ) >= mdl.flexControllers.size() )
				return 0.f;
			const auto& c = mdl.flexControllers[controller];
			const float f = c.max != c.min ? std::clamp( ( src( controller ) - c.min ) / ( c.max - c.min ), 0.f, 1.f ) : 0.f;
			return lo + f * ( hi - lo );
		};
		std::vector<float> dest( mdl.flexDescs.size(), 0.f );
		for ( const auto& rule : mdl.flexRules ) {
			float stack[64] = {};
			int k = 0;
			for ( const auto& op : rule.ops ) {
				if ( k > 60 )
					break;
				switch ( op.op ) {
				case studio::FLEX_OP_ADD: if ( k >= 2 ) stack[k - 2] += stack[k - 1], --k; break;
				case studio::FLEX_OP_SUB: if ( k >= 2 ) stack[k - 2] -= stack[k - 1], --k; break;
				case studio::FLEX_OP_MUL: if ( k >= 2 ) stack[k - 2] *= stack[k - 1], --k; break;
				case studio::FLEX_OP_DIV: if ( k >= 2 ) stack[k - 2] = stack[k - 1] > 0.0001f ? stack[k - 2] / stack[k - 1] : 0, --k; break;
				case studio::FLEX_OP_NEG: if ( k >= 1 ) stack[k - 1] = -stack[k - 1]; break;
				case studio::FLEX_OP_MAX: if ( k >= 2 ) stack[k - 2] = std::max( stack[k - 2], stack[k - 1] ), --k; break;
				case studio::FLEX_OP_MIN: if ( k >= 2 ) stack[k - 2] = std::min( stack[k - 2], stack[k - 1] ), --k; break;
				case studio::FLEX_OP_CONST: stack[k++] = op.d.value; break;
				case studio::FLEX_OP_FETCH1: stack[k++] = src( op.d.index ); break;
				case studio::FLEX_OP_FETCH2: stack[k++] = op.d.index >= 0 && std::size_t( op.d.index ) < dest.size() ? dest[op.d.index] : 0; break;
				case studio::FLEX_OP_COMBO: {
					const int m = op.d.index, km = k - m;
					if ( m < 1 || km < 0 ) break;
					for ( int i = km + 1; i < k; ++i )
						stack[km] *= stack[i];
					k = km + 1;
					break;
				}
				case studio::FLEX_OP_DOMINATE: {
					const int m = op.d.index, km = k - m;
					if ( m < 1 || km < 1 ) break;
					float dv = stack[km];
					for ( int i = km + 1; i < k; ++i )
						dv *= stack[i];
					stack[km - 1] *= 1 - dv;
					k -= m;
					break;
				}
				case studio::FLEX_OP_2WAY_0: stack[k++] = std::clamp( -src( op.d.index ), 0.f, 1.f ); break;
				case studio::FLEX_OP_2WAY_1: stack[k++] = std::clamp( src( op.d.index ), 0.f, 1.f ); break;
				case studio::FLEX_OP_NWAY: {
					if ( k < 5 ) break;
					float v = src( int( stack[k - 1] ) );
					const float x = stack[k - 5], y = stack[k - 4], z = stack[k - 3], w = stack[k - 2];
					v = v <= x || v >= w ? 0 : v < y ? std::clamp( ( v - x ) / ( y - x ), 0.f, 1.f ) : v > z ? std::clamp( ( w - v ) / ( w - z ), 0.f, 1.f ) : 1;
					stack[k - 5] = v * src( op.d.index );
					k -= 4;
					break;
				}
				case studio::FLEX_OP_DME_LOWER_EYELID:
				case studio::FLEX_OP_DME_UPPER_EYELID: {
					if ( k < 3 ) break;
					const float closeV = unit( op.d.index, 0, 1 ), close = unit( int( stack[k - 1] ), 0, 1 );
					const float upDown = int( stack[k - 3] ) >= 0 ? unit( int( stack[k - 3] ), -1, 1 ) : 0;
					if ( op.op == studio::FLEX_OP_DME_LOWER_EYELID )
						stack[k - 3] = ( upDown > 0 ? 1 - upDown : 1 ) * ( 1 - closeV ) * close;
					else
						stack[k - 3] = ( upDown < 0 ? 1 + upDown : 1 ) * closeV * close;
					k -= 2;
					break;
				}
				default: break; // OPEN, CLOSE, COMMA, EXP
				}
			}
			if ( rule.flex >= 0 && std::size_t( rule.flex ) < dest.size() )
				dest[rule.flex] = stack[0];
		}
		return dest;
	}

	std::set<std::string> m_labels; // lowercase, a label already listed hides later ones (Source CVirtualModel::AppendSequences)
	void addSequences( std::size_t source ){
		const studio::Model& mdl = *m_animSources[source].mdl;
		for ( std::size_t i = 0; i < mdl.sequences.size(); ++i ) {
			std::string key = mdl.sequences[i].label;
			std::transform( key.begin(), key.end(), key.begin(), ::tolower );
			if ( m_labels.insert( key ).second )
				m_sequences.push_back( { mdl.sequences[i].label, source, sequenceAnimation( mdl, int( i ) ), string_equal_nocase( mdl.sequences[i].activityName.c_str(), "ACT_IDLE" ),
				                        ( int32_t( mdl.sequences[i].flags ) & 0x10 ) != 0 } );
		}
	}
public:
	SourceMDLAnimation( studio::Model&& mdl, std::shared_ptr<const std::vector<std::byte>> bytes, std::vector<studio::Vertex>&& baked, std::vector<std::vector<uint32_t>>&& sources, std::vector<Source>&& includes ) :
		m_mdl( std::move( mdl ) ), m_baked( std::move( baked ) ), m_sources( std::move( sources ) ){
		m_animSources.push_back( { std::shared_ptr<const studio::Model>( std::shared_ptr<void>(), &m_mdl ), std::move( bytes ), {} } );
		addSequences( 0 );
		// ponytail: fixed point deltas use Source's default scale; studiohdr2's own scale is not read
		const bool fixedPoint = ( m_mdl.flags & studio::FLAG_VERT_ANIM_FIXED_POINT_SCALE ) != 0;
		for ( const auto& part : m_mdl.bodyParts )
			for ( const auto& model : part.models )
				for ( const auto& mesh : model.meshes )
					for ( const auto& flex : mesh.flexes ) {
						if ( flex.vertAnims.empty() )
							continue;
						MeshFlex& f = m_flexes.emplace_back();
						f.desc = flex.flexDescIndex;
						f.pair = flex.flexPair;
						f.target[0] = flex.target0, f.target[1] = flex.target1, f.target[2] = flex.target2, f.target[3] = flex.target3;
						const auto add = [&]( const auto& a ){
							const auto value = [&]( int16_t v ){ return fixedPoint ? v / 4096.f : half_to_float( uint16_t( v ) ); };
							const uint32_t vertex = uint32_t( a.index + mesh.verticesOffset + model.verticesOffset / 48 );
							if ( vertex < m_baked.size() )
								f.verts.push_back( { vertex, a.speed / 255.f, a.side / 255.f, Vector3( value( a.delta[0] ), value( a.delta[1] ), value( a.delta[2] ) ) } );
						};
						for ( const auto& a : flex.vertAnims )
							add( a );
					}
		for ( auto& source : includes ) {
			const auto& include = source.mdl;
			std::vector<int> map( include->bones.size(), -1 );
			for ( std::size_t i = 0; i < include->bones.size(); ++i )
				for ( std::size_t j = 0; j < m_mdl.bones.size(); ++j )
					if ( string_equal_nocase( include->bones[i].name.c_str(), m_mdl.bones[j].name.c_str() ) ) {
						map[i] = int( j );
						break;
					}
			source.boneMap = std::move( map );
			m_animSources.push_back( std::move( source ) );
			addSequences( m_animSources.size() - 1 );
		}
	}
	std::size_t sequenceCount() const {
		return m_sequences.size();
	}
	std::vector<std::string> flexControllers() const override {
		std::vector<std::string> names;
		if ( !m_flexes.empty() )
			for ( const auto& controller : m_mdl.flexControllers )
				names.push_back( controller.name );
		return names;
	}
	std::vector<std::string> sequences() const override {
		std::vector<std::string> names;
		for ( const auto& sequence : m_sequences )
			names.push_back( sequence.label );
		return names;
	}
	int baseSequence() const override {
		return 0;
	}
	int defaultSequence() const override {
		for ( std::size_t i = 0; i < m_sequences.size(); ++i )
			if ( m_sequences[i].idle && m_sequences[i].animation >= 0 )
				return int( i );
		for ( std::size_t i = 0; i < m_sequences.size(); ++i )
			if ( string_equal_nocase( m_sequences[i].label.c_str(), "idle" ) && m_sequences[i].animation >= 0 )
				return int( i );
		return baseSequence();
	}
	float duration( int sequence ) const override {
		if ( sequence < 0 || std::size_t( sequence ) >= m_sequences.size() || m_sequences[sequence].animation < 0 )
			return 0;
		const auto& a = m_animSources[m_sequences[sequence].source].mdl->animations[m_sequences[sequence].animation];
		return a.fps > 0 ? a.frameCount / a.fps : 0;
	}
	int frames( int sequence ) const override {
		if ( sequence < 0 || std::size_t( sequence ) >= m_sequences.size() || m_sequences[sequence].animation < 0 )
			return 1;
		return std::max( m_animSources[m_sequences[sequence].source].mdl->animations[m_sequences[sequence].animation].frameCount, 1 );
	}
	// bone data holding `frame` of animation `a`: in the .mdl, in a section of it, or in an .ani block (Source studio.cpp)
	static const BoneAnims* bonesFor( const Source& src, int a, int frame, int& localFrame, int& rleFrames ){
		const auto& anim = src.mdl->animations[a];
		int section = -1, block = anim.animBlock, index = anim.animIndex;
		localFrame = frame;
		rleFrames = anim.frameCount;
		if ( anim.sectionFrames > 0 && !anim.sections.empty() ) {
			section = std::min( frame / anim.sectionFrames, int( anim.sections.size() ) - 1 );
			localFrame = frame - section * anim.sectionFrames;
			rleFrames = std::min( anim.sectionFrames + 1, anim.frameCount - section * anim.sectionFrames );
			block = anim.sections[section].animBlock;
			index = anim.sections[section].animIndex;
		}
		if ( section < 0 && block == 0 && index == 0 )
			return nullptr; // no data
		auto [ it, added ] = src.chains.try_emplace( { a, section } );
		if ( added ) {
			if ( block == 0 && src.bytes ) { // section inside the .mdl: relative to its mstudioanimdesc_t
				int32_t localAnimIndex = 0;
				if ( src.bytes->size() >= 188 )
					std::memcpy( &localAnimIndex, src.bytes->data() + 184, 4 ); // studiohdr_t::localanimindex
				it->second = parseAnimChain( *src.bytes, std::size_t( localAnimIndex ) + a * 100 + index, rleFrames );
			}
			else if ( block > 0 ) {
				if ( !src.aniRead ) {
					src.aniRead = true;
					std::string name = src.mdl->animationBlocksName;
					std::replace( name.begin(), name.end(), '\\', '/' );
					if ( ArchiveFile* file = GlobalFileSystem().openFile( name.c_str() ) ) {
						ScopedArchiveBuffer buffer( *file );
						src.ani.assign( reinterpret_cast<const std::byte*>( buffer.buffer ), reinterpret_cast<const std::byte*>( buffer.buffer ) + buffer.length );
						file->release();
					}
					else
						globalWarningStream() << "Source MDL: missing animation file " << name.c_str() << '\n';
				}
				if ( std::size_t( block ) < src.mdl->animationBlocks.size() )
					it->second = parseAnimChain( src.ani, std::size_t( src.mdl->animationBlocks[block] ) + index, rleFrames );
			}
		}
		return &it->second;
	}
	void poseOnBones( Model& model, const std::vector<std::pair<std::string, Matrix4>>& bones ) const override {
		skinModel( model, sourceBoneMatrices( m_mdl, nullptr, nullptr, 1, 0, nullptr, &model, &bones ), {} ); // its bones too: a ragdoll's pose
	}
	void skinModel( Model& model, const std::vector<Mat34>& skin, const std::map<uint32_t, Vector3>& flexed ) const {
		std::size_t s = 0;
		for ( Model::const_iterator i = model.begin(); i != model.end() && s < m_sources.size(); ++i, ++s ) {
			auto& vertices = ( *i )->vertices();
			const auto& source = m_sources[s];
			for ( std::size_t v = 0; v < vertices.size() && v < source.size(); ++v ) {
				Vector3 pos, nrm;
				if ( const auto it = flexed.find( source[v] ); it != flexed.end() ) {
					auto vertex = m_baked[source[v]];
					for ( int c = 0; c < 3; ++c )
						vertex.position[c] += it->second[c];
					skinVertex( vertex, skin, pos, nrm );
				}
				else
					skinVertex( m_baked[source[v]], skin, pos, nrm );
				vertices[v].vertex = Vertex3f( pos[0], pos[1], pos[2] );
				vertices[v].normal = Normal3f( nrm[0], nrm[1], nrm[2] );
			}
			( *i )->updateAABB();
		}
		model.updateAABB();
	}
	void pose( Model& model, int sequence, float time, const std::vector<float>* flex = nullptr, const PoseLayer* layer = nullptr, const std::vector<float>* delayedFlex = nullptr ) const override {
		const studio::Model* animMdl = nullptr;
		const std::vector<int>* boneMap = nullptr;
		const BoneAnims* bones = nullptr;
		int frame = 0, rleFrames = 1;
		if ( sequence >= 0 && std::size_t( sequence ) < m_sequences.size() && m_sequences[sequence].animation >= 0 ) {
			const auto& seq = m_sequences[sequence];
			const auto& source = m_animSources[seq.source];
			animMdl = source.mdl.get();
			boneMap = source.boneMap.empty() ? nullptr : &source.boneMap;
			const auto& a = animMdl->animations[seq.animation];
			if ( a.frameCount > 0 )
				frame = int( std::max( time, 0.f ) * a.fps ) % a.frameCount; // looping, nearest frame
			bones = bonesFor( source, seq.animation, frame, frame, rleFrames );
		}
		// a gesture over it: its frame's bones added (delta) or blended in by the layer's weight
		const auto layered = [&]( std::vector<studio::Quat>& rot, std::vector<Vector3>& pos ){
			if ( layer == nullptr || layer->sequence < 0 || std::size_t( layer->sequence ) >= m_sequences.size() || m_sequences[layer->sequence].animation < 0 )
				return;
			const auto& seq = m_sequences[layer->sequence];
			const auto& source = m_animSources[seq.source];
			const auto& a = source.mdl->animations[seq.animation];
			int f = a.frameCount > 0 ? int( std::max( layer->time, 0.f ) * a.fps ) % a.frameCount : 0;
			int frames = 1;
			if ( const BoneAnims* chain = bonesFor( source, seq.animation, f, f, frames ) )
				poseBoneAnims( *source.mdl, *chain, frames, f, source.boneMap.empty() ? nullptr : &source.boneMap, rot, pos, std::clamp( layer->weight, 0.f, 1.f ), seq.post );
		};
		// a look-at: the neck and head turned in model space about their own pivots, the head taking the most
		// ponytail: two bones by name (ValveBiped's), not the game's head_yaw/head_pitch pose parameters
		std::function<void( std::size_t, Mat34& )> turn;
		if ( layer != nullptr && ( layer->headYaw != 0 || layer->headPitch != 0 ) )
			turn = [&]( std::size_t b, Mat34& world ){
				std::string name = m_mdl.bones[b].name;
				std::transform( name.begin(), name.end(), name.begin(), ::tolower );
				const float share = name.ends_with( "bip01_head1" ) ? 0.65f : name.ends_with( "bip01_neck1" ) ? 0.35f : 0.f;
				if ( share == 0 )
					return;
				const float yaw = layer->headYaw * share * float( M_PI / 180 ), pitch = layer->headPitch * share * float( M_PI / 180 );
				// Rz(yaw) * Ry(pitch): pitch about the model's sideways axis, +pitch tips the forward (+x) axis down
				const float cy = std::cos( yaw ), sy = std::sin( yaw ), cp = std::cos( pitch ), sp = std::sin( pitch );
				const float r[3][3] = { { cy * cp, -sy, cy * sp }, { sy * cp, cy, sy * sp }, { -sp, 0, cp } };
				Mat34 turned = world;
				for ( int i = 0; i < 3; ++i )
					for ( int j = 0; j < 3; ++j )
						turned[i][j] = r[i][0] * world[0][j] + r[i][1] * world[1][j] + r[i][2] * world[2][j];
				world = turned; // its position (column 3) kept: turned about itself
			};
		const std::vector<Mat34> skin = sourceBoneMatrices( m_mdl, animMdl, bones, rleFrames, frame, boneMap, &model, nullptr, layered, turn );
		// face: the flexed vertices' offsets in the bind pose, skinned with them (Source R_StudioFlexVerts): a vertex
		// follows the weights by its speed and the delayed (smoothed) weights by the rest
		std::map<uint32_t, Vector3> flexed;
		if ( flex != nullptr && !m_flexes.empty() ) {
			std::vector<float> values( *flex );
			values.resize( m_mdl.flexControllers.size(), 0.f );
			for ( std::size_t c = 0; c < values.size(); ++c ) {
				const auto& controller = m_mdl.flexControllers[c];
				values[c] = std::clamp( values[c], std::min( controller.min, controller.max ), std::max( controller.min, controller.max ) );
			}
			const auto clamped = [&]( std::vector<float> values ){
				values.resize( m_mdl.flexControllers.size(), 0.f );
				for ( std::size_t c = 0; c < values.size(); ++c ) {
					const auto& controller = m_mdl.flexControllers[c];
					values[c] = std::clamp( values[c], std::min( controller.min, controller.max ), std::max( controller.min, controller.max ) );
				}
				return values;
			};
			const std::vector<float> weights = runFlexRules( values );
			const std::vector<float> delayed = delayedFlex != nullptr ? runFlexRules( clamped( *delayedFlex ) ) : weights;
			const auto weight = [&]( const std::vector<float>& from, const MeshFlex& f, int desc ){
				return rampFlexWeight( f, desc >= 0 && std::size_t( desc ) < from.size() ? from[desc] : 0 );
			};
			for ( const MeshFlex& f : m_flexes ) {
				const float w1 = weight( weights, f, f.desc ), w2 = weight( delayed, f, f.desc );
				const float w3 = f.pair != 0 ? weight( weights, f, f.pair ) : w1, w4 = f.pair != 0 ? weight( delayed, f, f.pair ) : w2;
				if ( std::fabs( w1 ) < 0.001f && std::fabs( w2 ) < 0.001f && std::fabs( w3 ) < 0.001f && std::fabs( w4 ) < 0.001f )
					continue;
				for ( const FlexVert& v : f.verts )
					flexed.try_emplace( v.vertex, 0, 0, 0 ).first->second +=
						v.delta * ( ( w1 * v.speed + ( 1 - v.speed ) * w2 ) * ( 1 - v.side ) + v.side * ( w3 * v.speed + ( 1 - v.speed ) * w4 ) );
			}
		}
		skinModel( model, skin, flexed );
	}
};

// animation data of the model's $includemodel files (only the .mdl is needed), and theirs in turn
// ponytail: each model keeps its own copy of its include files; share them by name if memory matters
static void loadIncludeModels( const studio::Model& mdl, std::vector<SourceMDLAnimation::Source>& includes, std::set<std::string>& seen ){
	for ( const auto& include : mdl.includeModels ) {
		if ( include.empty() )
			continue;
		std::string name = include; // studiomdl keeps the path as written in the .qc, '\\' too
		std::replace( name.begin(), name.end(), '\\', '/' );
		if ( !seen.insert( name ).second ) // a cycle, or included twice
			continue;
		ArchiveFile* file = GlobalFileSystem().openFile( name.c_str() );
		if ( file == nullptr ) {
			globalWarningStream() << "Source MDL: missing $includemodel " << name.c_str() << '\n';
			continue;
		}
		ScopedArchiveBuffer buffer( *file );
		const auto *data = reinterpret_cast<const std::byte*>( buffer.buffer );
		auto parsed = std::make_shared<studio::Model>();
		const bool ok = parsed->open( data, buffer.length );
		if ( ok )
			includes.push_back( { parsed, std::make_shared<const std::vector<std::byte>>( data, data + buffer.length ), {} } );
		file->release();
		if ( ok )
			loadIncludeModels( *parsed, includes, seen );
	}
}
static std::vector<SourceMDLAnimation::Source> loadIncludeModels( const studio::Model& mdl ){
	std::vector<SourceMDLAnimation::Source> includes;
	std::set<std::string> seen;
	loadIncludeModels( mdl, includes, seen );
	return includes;
}

#if !defined(MAX_PATH) && defined(PATH_MAX)
#define MAX_PATH PATH_MAX
#else
#define MAX_PATH 260
#endif

// the .phy collision model: each solid's triangles (IVP compact ledges), in inches; one solid is in model space
// (studiomdl's ConvertToWorldSpace), a jointed model's solids are in the space of the bone the text section names
static void loadSourcePhy( const char* phyFilename, const studio::Model& mdl, Model& model ){
	ArchiveFile* file = GlobalFileSystem().openFile( phyFilename );
	if ( file == nullptr )
		return;
	ScopedArchiveBuffer buffer( *file );
	file->release();
	const auto* data = reinterpret_cast<const unsigned char*>( buffer.buffer );
	const std::size_t size = buffer.length;
	const auto readInt = [&]( std::size_t at ){ int32_t v = 0; if ( at + 4 <= size ) std::memcpy( &v, data + at, 4 ); return v; };
	const auto readShort = [&]( std::size_t at ){ int16_t v = 0; if ( at + 2 <= size ) std::memcpy( &v, data + at, 2 ); return v; };
	const auto readFloat = [&]( std::size_t at ){ float v = 0; if ( at + 4 <= size ) std::memcpy( &v, data + at, 4 ); return v; };
	const int headerSize = readInt( 0 ), solidCount = readInt( 8 );
	if ( headerSize < 16 || solidCount <= 0 || solidCount > 1024 )
		return;
	std::size_t at = std::size_t( headerSize );
	for ( int solid = 0; solid < solidCount && at + 4 <= size; ++solid ) {
		const std::size_t solidSize = std::size_t( readInt( at ) );
		const std::size_t start = at + 4, end = std::min( size, start + solidSize );
		at = start + solidSize;
		const std::size_t surface = start + ( std::memcmp( data + start, "VPHY", 4 ) == 0 ? 28 : 0 ); // IVP_Compact_Surface
		const std::size_t treeRoot = surface + std::size_t( readInt( surface + 32 ) );
		auto& corners = model.m_collision.emplace_back( solidCount > 1 ? -2 : -1, std::vector<Vector3>() ).second;
		std::size_t pointsStart = std::min( end, treeRoot );
		for ( std::size_t ledge = surface + 48; ledge + 16 <= pointsStart; ) { // IVP_Compact_Ledge, then its triangles
			const std::size_t points = ledge + std::size_t( readInt( ledge ) );
			const int triangles = readShort( ledge + 12 );
			if ( points > ledge )
				pointsStart = std::min( pointsStart, points );
			for ( int t = 0; t < triangles; ++t ) {
				const std::size_t tri = ledge + 16 + std::size_t( t ) * 16;
				for ( int e = 0; e < 3; ++e ) {
					const std::size_t point = points + std::size_t( readInt( tri + 4 + e * 4 ) & 0xffff ) * 16;
					if ( point + 12 > end )
						break;
					constexpr float inches = 1 / 0.0254f; // IVP metres, y down: Source ( x, z, -y )
					corners.emplace_back( readFloat( point ) * inches, readFloat( point + 8 ) * inches, -readFloat( point + 4 ) * inches );
				}
			}
			ledge += 16 + std::size_t( std::max( triangles, 0 ) ) * 16;
		}
		corners.resize( corners.size() / 3 * 3 );
	}
	// the text section: solid { "index" "n" "name" "bone" }
	if ( solidCount > 1 && at < size ) {
		const std::string text( reinterpret_cast<const char*>( data + at ), size - at );
		const auto value = []( const std::string& block, const char* key ){
			const std::size_t k = block.find( std::string( "\"" ) + key + "\"" );
			if ( k == std::string::npos )
				return std::string();
			const std::size_t a = block.find( '"', k + std::strlen( key ) + 2 ), b = a == std::string::npos ? a : block.find( '"', a + 1 );
			return b == std::string::npos ? std::string() : block.substr( a + 1, b - a - 1 );
		};
		for ( std::size_t pos = text.find( "solid" ); pos != std::string::npos; pos = text.find( "solid", pos + 5 ) ) {
			const std::size_t close = text.find( '}', pos );
			const std::string block = text.substr( pos, close == std::string::npos ? std::string::npos : close - pos );
			const std::string index = value( block, "index" ), name = value( block, "name" );
			if ( index.empty() || name.empty() )
				continue;
			const int i = std::atoi( index.c_str() );
			if ( i < 0 || std::size_t( i ) >= model.m_collision.size() )
				continue;
			for ( std::size_t b = 0; b < mdl.bones.size(); ++b )
				if ( string_equal_nocase( mdl.bones[b].name.c_str(), name.c_str() ) )
					model.m_collision[i].first = int( b );
		}
	}
	// the ragdoll: solids' bones and the constraints' parent → child, with the child bone in the parent's bind space
	// (Source Studio_CalcBoneToBoneTransform: parent poseToBone × the child's bind position)
	if ( solidCount > 1 && at < size ) {
		const std::string text( reinterpret_cast<const char*>( data + at ), size - at );
		const auto value = []( const std::string& block, const char* key ){
			const std::size_t k = block.find( std::string( "\"" ) + key + "\"" );
			if ( k == std::string::npos )
				return -1;
			const std::size_t a = block.find( '"', k + std::strlen( key ) + 2 );
			return a == std::string::npos ? -1 : std::atoi( block.c_str() + a + 1 );
		};
		std::vector<int> boneOf( solidCount, -1 );
		for ( std::size_t i = 0; i < model.m_collision.size() && i < boneOf.size(); ++i )
			boneOf[i] = model.m_collision[i].first;
		model.m_ragdoll.resize( solidCount );
		for ( int i = 0; i < solidCount; ++i )
			if ( boneOf[i] >= 0 && std::size_t( boneOf[i] ) < mdl.bones.size() ) {
				std::string name = mdl.bones[boneOf[i]].name;
				std::transform( name.begin(), name.end(), name.begin(), ::tolower );
				model.m_ragdoll[i].bone = name;
			}
		const auto bindOrigin = [&]( int b ){ // the bone's bind-pose position: -Rᵀt of its poseToBone
			const auto& m = mdl.bones[b].poseToBone;
			return Vector3( -( m[0][0] * m[0][3] + m[1][0] * m[1][3] + m[2][0] * m[2][3] ),
			                -( m[0][1] * m[0][3] + m[1][1] * m[1][3] + m[2][1] * m[2][3] ),
			                -( m[0][2] * m[0][3] + m[1][2] * m[1][3] + m[2][2] * m[2][3] ) );
		};
		for ( std::size_t pos = text.find( "ragdollconstraint" ); pos != std::string::npos; pos = text.find( "ragdollconstraint", pos + 17 ) ) {
			const std::size_t close = text.find( '}', pos );
			const std::string block = text.substr( pos, close == std::string::npos ? std::string::npos : close - pos );
			const int parent = value( block, "parent" ), child = value( block, "child" );
			if ( parent < 0 || child < 0 || parent == child || parent >= solidCount || child >= solidCount || boneOf[parent] < 0 || boneOf[child] < 0 )
				continue;
			const auto& m = mdl.bones[boneOf[parent]].poseToBone;
			const Vector3 c = bindOrigin( boneOf[child] );
			model.m_ragdoll[child].parent = parent;
			const auto& mc = mdl.bones[boneOf[child]].poseToBone; // parent poseToBone × child boneToPose, rotations
			for ( int i = 0; i < 3; ++i )
				for ( int j = 0; j < 3; ++j )
					model.m_ragdoll[child].bindInParent[i * 3 + j] = m[i][0] * mc[j][0] + m[i][1] * mc[j][1] + m[i][2] * mc[j][2];
			model.m_ragdoll[child].originInParent = Vector3( m[0][0] * c[0] + m[0][1] * c[1] + m[0][2] * c[2] + m[0][3],
			                                                 m[1][0] * c[0] + m[1][1] * c[1] + m[1][2] * c[2] + m[1][3],
			                                                 m[2][0] * c[0] + m[2][1] * c[1] + m[2][2] * c[2] + m[2][3] );
		}
	}
	for ( auto& [ bone, corners ] : model.m_collision ) // an unnamed solid of a jointed model: the root bone's
		if ( bone == -2 )
			bone = 0;
	std::erase_if( model.m_collision, []( const auto& solid ){ return solid.second.empty(); } );
}

scene::Node& loadSourceMDL( unsigned char* mdlBuffer, int mdlBufferLength, const char* mdlFilename ) {
	auto modelNode = new ModelNode();

	std::string vtxFilename;
	std::string vvdFilename;

	// glean base filename
	bool appendExtOnly = false;
	if ( !std::strrchr( mdlFilename, '.' ) ) {
		appendExtOnly = true;
	}

	// find a vtx file
	// these suffixes are ordered in terms of priority
	const char *vtxSuffixes[4] = {
		".dx90.vtx",
		".dx80.vtx",
		".vtx",
		".sw.vtx"
	};
	ArchiveFile *vtxFile = NULL;
	for ( const auto& suffix : vtxSuffixes ) {
		if ( appendExtOnly ) {
			vtxFilename = std::format("{}{}", mdlFilename, suffix);
		} else {
			vtxFilename = mdlFilename;
			vtxFilename = vtxFilename.substr(0, vtxFilename.find_last_of('.')) + suffix;
		}
		vtxFile = GlobalFileSystem().openFile( vtxFilename.c_str() );
		if ( vtxFile ) {
			break;
		}
	}
	if ( !vtxFile ) {
		globalWarningStream() << "Source MDL: no .vtx for " << mdlFilename << '\n';
		Model_constructNull( modelNode->model() );
		return modelNode->node();
	}

	// find the vvd file
	if ( appendExtOnly ) {
		vvdFilename = std::format("{}{}", mdlFilename, ".vvd");
	} else {
		vvdFilename = mdlFilename;
		vvdFilename = vvdFilename.substr(0, vvdFilename.find_last_of('.')) + ".vvd";
	}
	ArchiveFile *vvdFile = GlobalFileSystem().openFile( vvdFilename.c_str() );
	if ( !vvdFile ) {
		globalWarningStream() << "Source MDL: no .vvd for " << mdlFilename << '\n';
		vtxFile->release();
		Model_constructNull( modelNode->model() );
		return modelNode->node();
	}

	// get data
	ScopedArchiveBuffer vtxBuffer( *vtxFile );
	ScopedArchiveBuffer vvdBuffer( *vvdFile );

	// parse data
	studio::Model mdl;
	std::vector<studio::Vertex> baked;
	const auto bytes = std::make_shared<const std::vector<std::byte>>( reinterpret_cast<const std::byte*>( mdlBuffer ), reinterpret_cast<const std::byte*>( mdlBuffer ) + mdlBufferLength );
	const bool parsed = mdl.open( bytes->data(), bytes->size() )
	                 && mdl.openVtx( reinterpret_cast<const std::byte*>( vtxBuffer.buffer ), vtxBuffer.length )
	                 && mdl.openVvd( reinterpret_cast<const std::byte*>( vvdBuffer.buffer ), vvdBuffer.length, baked );
	vtxFile->release();
	vvdFile->release();
	if ( !parsed ) {
		globalWarningStream() << "Source MDL: parse failed for " << mdlFilename << '\n';
		Model_constructNull( modelNode->model() );
		return modelNode->node();
	}
	if ( std::ranges::none_of( mdl.bodyParts, []( const auto& part ){ return std::ranges::any_of( part.models, []( const auto& m ){
			return m.verticesCount > 0 && std::ranges::any_of( m.meshes, []( const auto& mesh ){ return !mesh.indices.empty(); } ); } ); } ) ) {
		globalWarningStream() << "Source MDL: no meshes in " << mdlFilename << '\n';
		Model_constructNull( modelNode->model() );
		return modelNode->node();
	}
	// the first sequence's first frame, as the engine draws a model at rest
	const int baseAnim = sequenceAnimation( mdl, 0 );
	BoneAnims basePose;
	if ( baseAnim >= 0 && mdl.animations[baseAnim].animBlock == 0 && mdl.animations[baseAnim].animIndex != 0 && bytes->size() >= 188 ) {
		int32_t localAnimIndex = 0;
		std::memcpy( &localAnimIndex, bytes->data() + 184, 4 ); // studiohdr_t::localanimindex
		basePose = parseAnimChain( *bytes, std::size_t( localAnimIndex ) + baseAnim * 100 + mdl.animations[baseAnim].animIndex, mdl.animations[baseAnim].frameCount );
	}
	const std::vector<Mat34> skin = !basePose.empty()
	                              ? sourceBoneMatrices( mdl, &mdl, &basePose, mdl.animations[baseAnim].frameCount, 0, nullptr, &modelNode->model() )
	                              : sourceBoneMatrices( mdl, nullptr, nullptr, 1, 0, nullptr, &modelNode->model() );
	std::vector<std::vector<uint32_t>> sources;
	// every submodel is loaded, the instance draws the one its entity's "body" picks
	Model& model = modelNode->model();
	std::vector<int> surfaceMaterial; // skin slot of each surface
	for ( std::size_t p = 0; p < mdl.bodyParts.size(); ++p ) {
		const auto& bodyPart = mdl.bodyParts[p];
		model.m_bodyGroups.emplace_back( bodyPart.name, int( bodyPart.models.size() ) );
		auto& names = model.m_bodyChoiceNames.emplace_back();
		for ( const auto& submodel : bodyPart.models )
			names.push_back( submodel.name );
		for ( std::size_t m = 0; m < bodyPart.models.size(); ++m ) {
			if ( bodyPart.models[m].verticesCount == 0 )
				continue;
			for ( const auto& mesh : bodyPart.models[m].meshes ) {
				const std::size_t before = model.size();
				processSourceMesh( mdl, baked, mesh, skin, model, sources );
				if ( model.size() > before ) {
					model.m_surfaceBody.emplace_back( int( p ), int( m ) );
					surfaceMaterial.push_back( mesh.material );
				}
			}
		}
	}
	if ( std::ranges::all_of( model.m_bodyGroups, []( const auto& group ){ return group.second <= 1; } ) ) {
		model.m_bodyGroups.clear();
		model.m_bodyChoiceNames.clear();
		model.m_surfaceBody.clear();
	}
	// skin families: the material each surface's slot gets in each skin
	if ( mdl.skins.size() > 1 ) {
		for ( const auto& family : mdl.skins ) {
			auto& shaders = model.m_skinShaders.emplace_back();
			for ( const int slot : surfaceMaterial ) {
				const int material = slot >= 0 && std::size_t( slot ) < family.size() ? family[slot] : -1;
				shaders.push_back( material >= 0 && std::size_t( material ) < mdl.materials.size()
				                   ? findMaterialPath( mdl.materialDirectories, mdl.materials[material] ) : std::string() );
			}
		}
	}

	for ( const auto& a : mdl.attachments ) {
		const auto& m = a.localMatrix;
		model.m_attachments.push_back( { a.name, a.bone, Matrix4( m[0][0], m[1][0], m[2][0], 0,
		                                                          m[0][1], m[1][1], m[2][1], 0,
		                                                          m[0][2], m[1][2], m[2][2], 0,
		                                                          m[0][3], m[1][3], m[2][3], 1 ) } );
	}
	{
		std::string phy = mdlFilename;
		phy = ( phy.find_last_of( '.' ) == std::string::npos ? phy : phy.substr( 0, phy.find_last_of( '.' ) ) ) + ".phy";
		loadSourcePhy( phy.c_str(), mdl, model );
	}

	// keep the data for sequence poses only when there is something to animate
	auto includes = loadIncludeModels( mdl );
	const bool animated = !includes.empty() || mdl.sequences.size() > 1 || !mdl.flexControllers.empty() || mdl.bones.size() > 1 // bone merge
	                   || std::ranges::any_of( mdl.animations, []( const auto& a ){ return a.frameCount > 1; } );
	if ( animated ) {
		auto animation = std::make_unique<SourceMDLAnimation>( std::move( mdl ), bytes,
		                                                       std::move( baked ), std::move( sources ), std::move( includes ) );
		globalOutputStream() << "Source MDL: " << animation->sequenceCount() << " sequences in " << mdlFilename << '\n';
		modelNode->model().m_animation = std::move( animation );
		// the static pose through the same reader as playback (.ani blocks, animation sections), so selecting
		// or animating a model never jumps to another pose
		modelNode->model().m_animation->pose( modelNode->model(), 0, 0 );
	}

	return modelNode->node();
}

#endif // NO_SOURCEMDL

std::shared_ptr<const SourceWeapon> Source_weaponModel( const char* classname ){
	return Source_sharedModel( std::string( "models/weapons/w_" ) + ( classname + std::strlen( "weapon_" ) ) + ".mdl" );
}
std::shared_ptr<const SourceWeapon> Source_sharedModel( std::string name ){
	static std::map<std::string, std::weak_ptr<const SourceWeapon>> loaded;
	std::transform( name.begin(), name.end(), name.begin(), ::tolower );
	std::replace( name.begin(), name.end(), '\\', '/' );
	if ( auto weapon = loaded[name].lock() )
		return weapon;
	ArchiveFile* file = GlobalFileSystem().openFile( name.c_str() );
	if ( file == nullptr ) {
		globalWarningStream() << "Source MDL: no model " << name.c_str() << '\n';
		return {};
	}
	ScopedArchiveBuffer buffer( *file );
	scene::Node& node = loadSourceMDL( buffer.buffer, int( buffer.length ), name.c_str() );
	file->release();
	auto* modelNode = dynamic_cast<ModelNode*>( Node_getInstantiable( node ) );
	if ( modelNode == nullptr )
		return {};
	auto weapon = std::make_shared<const SourceWeapon>( SourceWeapon{ NodeSmartReference( node ), modelNode->model() } );
	loaded[name] = weapon;
	return weapon;
}
