// Source displacements (VMF dispinfo): reading and writing Face::m_extra, the surface, and Hammer's tools

#include "displacement.h"

#include "brush.h"
#include "ibrush.h"
#include "ishaders.h"
#include "iundo.h"
#include "iselection.h"
#include "iscenegraph.h"
#include "view.h"
#include "mainframe.h"
#include "commands.h"
#include "gtkmisc.h"
#include "stream/stringstream.h"

#include <kvpp/kvpp.h>
#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <random>
#include <set>
#include <sstream>

#include <QWidget>
#include <QGridLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QPushButton>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QLabel>
#include <QButtonGroup>
#include <QPainter>
#include <QMouseEvent>

namespace
{
std::vector<float> floats( std::string_view text ){
	std::vector<float> values;
	std::istringstream in{ std::string( text ) };
	for ( float f; in >> f; )
		values.push_back( f );
	return values;
}

// one element's children as KeyValues text, as the VMF module writes them
void appendText( const kvpp::KV1ElementReadable<>& elem, std::string& text ){
	for ( const auto& child : elem ) {
		if ( child.getChildCount() > 0 ) {
			text += std::format( "\"{}\"\n{{\n", child.getKey() );
			appendText( child, text );
			text += "}\n";
		}
		else {
			text += std::format( "\"{}\" \"{}\"\n", child.getKey(), child.getValue() );
		}
	}
}

const char* const c_known[] = { "power", "startposition", "flags", "elevation", "subdiv", "normals", "distances", "offsets",
	"offset_normals", "alphas", "triangle_tags", "allowed_verts", "multiblend", "alphablend",
	"multiblend_color_0", "multiblend_color_1", "multiblend_color_2", "multiblend_color_3" };

bool known( std::string_view key ){
	return std::ranges::any_of( c_known, [&]( const char* k ){ return sourcepp::string::iequals( key, k ); } );
}
}

bool Disp_read( const char* extra, const DoubleVector3* now, DispInfo& disp, std::string* rest ){
	if ( std::strstr( extra, "dispinfo" ) == nullptr )
		return false;
	const kvpp::KV1 kv( extra );
	if ( !kv.hasChild( "dispinfo" ) )
		return false;
	const auto& info = kv["dispinfo"];
	disp = DispInfo();
	disp.power = info["power"].getValue<int32_t>();
	if ( disp.power < 2 || disp.power > 4 )
		return false;
	if ( sscanf( std::string( info["startposition"].getValue() ).c_str(), " [%f %f %f]", &disp.start[0], &disp.start[1], &disp.start[2] ) != 3 )
		return false;
	if ( info.hasChild( "flags" ) )
		disp.flags = info["flags"].getValue<int32_t>();
	if ( info.hasChild( "elevation" ) )
		disp.elevation = std::stof( std::string( info["elevation"].getValue() ) );
	if ( info.hasChild( "subdiv" ) )
		disp.subdiv = info["subdiv"].getValue<int32_t>();
	if ( info.hasChild( "allowed_verts" ) && info["allowed_verts"].hasChild( "10" ) )
		disp.allowedVerts = info["allowed_verts"]["10"].getValue();

	const int n = disp.size();
	// "rowI" blocks of n values of `components` each
	const auto rows = [&]( const char* field, std::size_t components, int count ){
		std::vector<float> values( count * components, 0 );
		const int perRow = count / ( count == n * n ? n : n - 1 );
		if ( info.hasChild( field ) )
			for ( int i = 0; i * perRow < count; ++i ) {
				const std::string key = "row" + std::to_string( i );
				if ( info[field].hasChild( key ) ) {
					const auto row = floats( info[field][key].getValue() );
					std::copy_n( row.begin(), std::min<std::size_t>( row.size(), perRow * components ), values.begin() + i * perRow * components );
				}
			}
		return values;
	};
	const auto vectors = []( const std::vector<float>& values ){
		std::vector<Vector3> out( values.size() / 3 );
		for ( std::size_t k = 0; k < out.size(); ++k )
			out[k] = Vector3( values[k * 3], values[k * 3 + 1], values[k * 3 + 2] );
		return out;
	};
	const auto vectors4 = []( const std::vector<float>& values ){
		std::vector<Vector4> out( values.size() / 4 );
		for ( std::size_t k = 0; k < out.size(); ++k )
			out[k] = Vector4( values[k * 4], values[k * 4 + 1], values[k * 4 + 2], values[k * 4 + 3] );
		return out;
	};
	disp.normals = vectors( rows( "normals", 3, n * n ) );
	disp.distances = rows( "distances", 1, n * n );
	disp.offsets = vectors( rows( "offsets", 3, n * n ) );
	disp.offsetNormals = vectors( rows( "offset_normals", 3, n * n ) );
	disp.alphas = rows( "alphas", 1, n * n );
	const auto tags = rows( "triangle_tags", 1, ( n - 1 ) * ( n - 1 ) * 2 );
	disp.triangleTags.assign( tags.begin(), tags.end() );
	disp.multiblend = info.hasChild( "multiblend" );
	if ( disp.multiblend ) {
		disp.blend = vectors4( rows( "multiblend", 4, n * n ) );
		disp.alphaBlend = vectors4( rows( "alphablend", 4, n * n ) );
		for ( int c = 0; c < 4; ++c ) {
			const std::string field = "multiblend_color_" + std::to_string( c );
			disp.blendColours[c] = info.hasChild( field ) ? vectors( rows( field.c_str(), 3, n * n ) ) : std::vector<Vector3>( n * n, Vector3( 1, 1, 1 ) );
		}
	}
	for ( const auto& child : info )
		if ( !known( child.getKey() ) ) {
			if ( child.getChildCount() > 0 ) {
				disp.unknown += std::format( "\"{}\"\n{{\n", child.getKey() );
				appendText( child, disp.unknown );
				disp.unknown += "}\n";
			}
			else
				disp.unknown += std::format( "\"{}\" \"{}\"\n", child.getKey(), child.getValue() );
		}

	// written for the plane as read: carry the start and the vectors to where the face is now
	Vector3 was[3], is[3];
	for ( int k = 0; k < 3; ++k )
		was[k] = is[k] = now[k];
	if ( kv.hasChild( "plane" ) ) {
		std::string text( kv["plane"].getValue() );
		std::ranges::replace( text, '(', ' ' );
		std::ranges::replace( text, ')', ' ' );
		const auto p = floats( text );
		if ( p.size() == 9 )
			for ( int k = 0; k < 3; ++k )
				was[k] = Vector3( p[k * 3], p[k * 3 + 1], p[k * 3 + 2] );
	}
	const PlanePointsMap map( was, is );
	if ( !map.valid() )
		return false;
	disp.start = map.point( disp.start );
	if ( map.turns() )
		for ( auto* field : { &disp.normals, &disp.offsets, &disp.offsetNormals } )
			for ( auto& v : *field )
				v = map.vector( v );

	if ( rest != nullptr ) {
		rest->clear();
		for ( const auto& child : kv ) {
			if ( sourcepp::string::iequals( child.getKey(), "plane" ) || sourcepp::string::iequals( child.getKey(), "dispinfo" ) )
				continue;
			if ( child.getChildCount() > 0 ) {
				*rest += std::format( "\"{}\"\n{{\n", child.getKey() );
				appendText( child, *rest );
				*rest += "}\n";
			}
			else
				*rest += std::format( "\"{}\" \"{}\"\n", child.getKey(), child.getValue() );
		}
	}
	return true;
}

std::string Disp_text( const DispInfo& disp, const DoubleVector3* now, const std::string& rest ){
	const int n = disp.size();
	std::string text = std::format( "\"plane\" \"({:.10g} {:.10g} {:.10g}) ({:.10g} {:.10g} {:.10g}) ({:.10g} {:.10g} {:.10g})\"\n",
		now[0][0], now[0][1], now[0][2], now[1][0], now[1][1], now[1][2], now[2][0], now[2][1], now[2][2] );
	text += rest;
	text += "\"dispinfo\"\n{\n";
	text += std::format( "\"power\" \"{}\"\n\"startposition\" \"[{:g} {:g} {:g}]\"\n\"flags\" \"{}\"\n\"elevation\" \"{:g}\"\n\"subdiv\" \"{}\"\n",
		disp.power, std::round( disp.start[0] * 1000 ) / 1000 + 0.f, std::round( disp.start[1] * 1000 ) / 1000 + 0.f, std::round( disp.start[2] * 1000 ) / 1000 + 0.f,
		disp.flags, disp.elevation, disp.subdiv );
	const auto block = [&]( const char* field, int rowCount, int perRow, const auto& value ){
		text += std::format( "\"{}\"\n{{\n", field );
		for ( int i = 0; i < rowCount; ++i ) {
			std::string row;
			for ( int j = 0; j < perRow; ++j )
				row += ( j == 0 ? "" : " " ) + value( i * perRow + j );
			text += std::format( "\"row{}\" \"{}\"\n", i, row );
		}
		text += "}\n";
	};
	const auto vec3 = []( const std::vector<Vector3>& v ){
		return [&v]( int k ){ return std::format( "{:g} {:g} {:g}", v[k][0], v[k][1], v[k][2] ); };
	};
	const auto vec4 = []( const std::vector<Vector4>& v ){
		return [&v]( int k ){ return std::format( "{:g} {:g} {:g} {:g}", v[k][0], v[k][1], v[k][2], v[k][3] ); };
	};
	block( "normals", n, n, vec3( disp.normals ) );
	block( "distances", n, n, [&]( int k ){ return std::format( "{:g}", disp.distances[k] ); } );
	block( "offsets", n, n, vec3( disp.offsets ) );
	block( "offset_normals", n, n, vec3( disp.offsetNormals ) );
	block( "alphas", n, n, [&]( int k ){ return std::format( "{:g}", disp.alphas[k] ); } );
	block( "triangle_tags", n - 1, ( n - 1 ) * 2, [&]( int k ){ return std::to_string( disp.triangleTags[k] ); } );
	text += std::format( "\"allowed_verts\"\n{{\n\"10\" \"{}\"\n}}\n", disp.allowedVerts );
	if ( disp.multiblend ) {
		block( "multiblend", n, n, vec4( disp.blend ) );
		block( "alphablend", n, n, vec4( disp.alphaBlend ) );
		for ( int c = 0; c < 4; ++c )
			block( ( "multiblend_color_" + std::to_string( c ) ).c_str(), n, n, vec3( disp.blendColours[c] ) );
	}
	text += disp.unknown;
	text += "}\n";
	return text;
}

// a mirrored face (its plane points now = M(p2), M(p1), M(p0)): written again for it, as Hammer's DoTransform does,
// the grid transposed and the vectors mirrored; each triangle's tags go with it, their walkable and buildable bits
// are set again from the slopes before a save (Disp_refreshTags), as Hammer's CMapDisp::Create does after DoTransform
void Disp_mirror( CopiedString& extra, const PlanePoints& now ){
	// read in the stored plane's point order: point to point, in the plane the map is the mirror; along the normal it
	// keeps the face's front, which a mirror turns over, so that part is put back below
	const DoubleVector3 ordered[3] = { now[2], now[1], now[0] };
	DispInfo disp;
	std::string rest;
	if ( !Disp_read( extra.c_str(), ordered, disp, &rest ) )
		return;
	const Vector3 normal = vector3_normalised( vector3_cross( Vector3( now[2] - now[0] ), Vector3( now[1] - now[0] ) ) );
	const auto unflip = [&]( std::vector<Vector3>& field ){
		for ( auto& v : field )
			v -= normal * ( 2 * vector3_dot( v, normal ) );
	};
	unflip( disp.normals );
	unflip( disp.offsets );
	unflip( disp.offsetNormals );
	const int n = disp.size();
	const auto transpose = [n]( auto& field ){
		if ( int( field.size() ) == n * n )
			for ( int i = 0; i < n; ++i )
				for ( int j = i + 1; j < n; ++j )
					std::swap( field[i * n + j], field[j * n + i] );
	};
	transpose( disp.normals );
	transpose( disp.distances );
	transpose( disp.offsets );
	transpose( disp.offsetNormals );
	transpose( disp.alphas );
	transpose( disp.blend );
	transpose( disp.alphaBlend );
	for ( auto& colours : disp.blendColours )
		transpose( colours );
	// quad (i, j) lands on (j, i); on the even diagonals its two triangles swap
	std::vector<int> tags( disp.triangleTags.size() );
	for ( int i = 0; i + 1 < n; ++i )
		for ( int j = 0; j + 1 < n; ++j )
			for ( int t = 0; t < 2; ++t )
				tags[( j * ( n - 1 ) + i ) * 2 + ( ( i + j ) % 2 == 0 ? 1 - t : t )] = disp.triangleTags[( i * ( n - 1 ) + j ) * 2 + t];
	disp.triangleTags = std::move( tags );
	extra = Disp_text( disp, now.data(), rest ).c_str();
	++g_dispGeneration;
}

bool Disp_corners( const DoubleVector3* winding, std::size_t count, const Vector3& normal, const Vector3& start, Vector3 corners[4], int index[4] ){
	if ( count != 4 )
		return false;
	const Vector3 w[4] = { winding[0], winding[1], winding[2], winding[3] };
	const bool clockwise = vector3_dot( vector3_cross( w[1] - w[0], w[2] - w[1] ), normal ) < 0;
	const int dir = clockwise ? 1 : 3;
	int first = 0;
	for ( int k = 1; k < 4; ++k )
		if ( vector3_length( w[k] - start ) < vector3_length( w[first] - start ) )
			first = k;
	for ( int k = 0; k < 4; ++k ) {
		index[k] = ( first + k * dir ) % 4;
		corners[k] = w[index[k]];
	}
	return true;
}

Vector3 Disp_base( const Vector3 c[4], int n, int k ){
	const float u = float( k / n ) / ( n - 1 ), v = float( k % n ) / ( n - 1 );
	return ( c[0] + ( c[1] - c[0] ) * u ) * ( 1 - v ) + ( c[3] + ( c[2] - c[3] ) * u ) * v;
}

Vector3 Disp_vertex( const DispInfo& disp, const Vector3& base, const Vector3& normal, int k ){
	return base + disp.offsets[k] + disp.normals[k] * disp.distances[k] + normal * disp.elevation;
}

void Disp_setVertex( DispInfo& disp, int k, const Vector3& base, const Vector3& normal, const Vector3& point ){
	const Vector3 d = point - base - disp.offsets[k] - normal * disp.elevation;
	const float length = vector3_length( d );
	disp.distances[k] = length;
	disp.normals[k] = length > 1e-4f ? d / length : normal;
}

void Disp_triangles( int n, std::vector<unsigned int>& indices ){
	indices.clear();
	for ( int i = 0; i + 1 < n; ++i )
		for ( int j = 0; j + 1 < n; ++j ) {
			const unsigned int v00 = i * n + j, v10 = v00 + n, v01 = v00 + 1, v11 = v10 + 1;
			if ( ( i + j ) % 2 == 0 )
				indices.insert( indices.end(), { v00, v10, v11, v00, v11, v01 } );
			else
				indices.insert( indices.end(), { v00, v10, v01, v10, v11, v01 } );
		}
}

void Disp_updateTags( DispInfo& disp, const std::vector<Vector3>& points, const Vector3& normal ){
	std::vector<unsigned int> indices;
	Disp_triangles( disp.size(), indices );
	disp.triangleTags.resize( indices.size() / 3 );
	for ( std::size_t t = 0; t < disp.triangleTags.size(); ++t ) {
		// as Hammer's CMapDisp::UpdateWalkable/UpdateBuildable: the winding's normal, (c - a) x (b - a), up on a floor
		const Vector3& a = points[indices[t * 3]], & b = points[indices[t * 3 + 1]], & c = points[indices[t * 3 + 2]];
		const Vector3 n = vector3_cross( c - a, b - a );
		const float z = vector3_length( n ) > 0 ? vector3_normalised( n ).z() : 0;
		// walkable 1, buildable 8; the forced and removed bits (2 4 16 32 64) are the mapper's, kept
		disp.triangleTags[t] = ( disp.triangleTags[t] & ~9 ) | ( z >= 0.7f ? 1 : 0 ) | ( z >= 0.8f ? 8 : 0 );
	}
}


// ---------------------------------------------------------------- editing

namespace
{
extern QWidget* g_dispWindow;

// one face's displacement opened for editing
struct DispFace
{
	Face* face = nullptr;
	DispInfo disp;
	std::string rest;
	Vector3 corners[4];
	Vector3 normal;
	std::vector<Vector3> base, points;

	bool load( Face& f ){
		face = &f;
		const Winding& winding = f.getWinding();
		if ( winding.numpoints != 4 || !Disp_read( f.m_extra.c_str(), f.getPlane().planePoints().data(), disp, &rest ) )
			return false;
		const DoubleVector3 w[4] = { winding[0].vertex, winding[1].vertex, winding[2].vertex, winding[3].vertex };
		normal = f.plane3().normal();
		int index[4];
		if ( !Disp_corners( w, 4, normal, disp.start, corners, index ) )
			return false;
		base.resize( disp.count() );
		for ( int k = 0; k < disp.count(); ++k )
			base[k] = Disp_base( corners, disp.size(), k );
		update();
		return true;
	}
	void update(){
		points.resize( disp.count() );
		for ( int k = 0; k < disp.count(); ++k )
			points[k] = Disp_vertex( disp, base[k], normal, k );
	}
	void set( int k, const Vector3& point ){
		Disp_setVertex( disp, k, base[k], normal, point );
		points[k] = Disp_vertex( disp, base[k], normal, k );
	}
	void store(){
		Disp_updateTags( disp, points, normal );
		face->undoSave();
		face->m_extra = Disp_text( disp, face->getPlane().planePoints().data(), rest ).c_str();
		face->displacementChanged();
	}
	bool onBorder( int k ) const {
		const int n = disp.size(), i = k / n, j = k % n;
		return i == 0 || j == 0 || i == n - 1 || j == n - 1;
	}
};

// displacement faces to work on: the selected faces, else those of the selected brushes
std::vector<Face*> Disp_targets( bool withoutDisplacement = false ){
	std::vector<Face*> faces;
	Scene_ForEachSelectedBrushFace( GlobalSceneGraph(), [&]( Face& face ){ faces.push_back( &face ); } );
	if ( faces.empty() && !withoutDisplacement )
		Scene_ForEachSelectedBrush_ForEachFace( GlobalSceneGraph(), [&]( Face& face ){ faces.push_back( &face ); } );
	std::erase_if( faces, [&]( Face* face ){ return face->isDisplacement() == withoutDisplacement; } );
	return faces;
}

std::vector<DispFace> Disp_open( const std::vector<Face*>& faces ){
	std::vector<DispFace> out;
	for ( Face* face : faces ) {
		DispFace d;
		if ( d.load( *face ) )
			out.push_back( std::move( d ) );
	}
	return out;
}

void Disp_storeAll( std::vector<DispFace>& faces ){
	for ( auto& d : faces )
		d.store();
	++g_dispGeneration;
	SceneChangeNotify();
}

// shared border vertices follow each other: coincident ones go to their average, those along a coarser neighbour's
// edge onto that edge
void Disp_sew( std::vector<DispFace>& faces ){
	struct Ref { std::size_t face; int k; };
	const auto key = []( const Vector3& p ){
		return std::tuple( std::lround( p.x() * 8 ), std::lround( p.y() * 8 ), std::lround( p.z() * 8 ) );
	};
	std::map<std::tuple<long, long, long>, std::vector<Ref>> groups;
	for ( std::size_t f = 0; f < faces.size(); ++f )
		for ( int k = 0; k < faces[f].disp.count(); ++k )
			if ( faces[f].onBorder( k ) )
				groups[key( faces[f].base[k] )].push_back( { f, k } );
	for ( auto& [p, refs] : groups ) {
		if ( std::ranges::all_of( refs, [&]( const Ref& r ){ return r.face == refs.front().face; } ) )
			continue;
		Vector3 sum( 0, 0, 0 );
		for ( const auto& r : refs )
			sum += faces[r.face].points[r.k];
		for ( const auto& r : refs )
			faces[r.face].set( r.k, sum / float( refs.size() ) );
		// alphas, as Hammer, where every face there has the same material
		const char* material = faces[refs.front().face].face->getShader().getShader();
		if ( std::ranges::all_of( refs, [&]( const Ref& r ){ return !faces[r.face].disp.alphas.empty()
		                                                       && string_equal_nocase( faces[r.face].face->getShader().getShader(), material ); } ) ) {
			float alpha = 0;
			for ( const auto& r : refs )
				alpha += faces[r.face].disp.alphas[r.k];
			for ( const auto& r : refs )
				faces[r.face].disp.alphas[r.k] = alpha / refs.size();
		}
	}
	// t-junctions: a finer edge's in-between vertices onto the coarser edge
	for ( auto& fine : faces )
		for ( int k = 0; k < fine.disp.count(); ++k ) {
			if ( !fine.onBorder( k ) || groups[key( fine.base[k] )].size() > 1 )
				continue;
			for ( auto& coarse : faces ) {
				if ( &coarse == &fine || coarse.disp.power >= fine.disp.power )
					continue;
				const int n = coarse.disp.size();
				for ( int a = 0; a < coarse.disp.count(); ++a ) {
					const int i = a / n, j = a % n;
					for ( int b : { ( j + 1 < n ) ? a + 1 : -1, ( i + 1 < n ) ? a + n : -1 } ) {
						if ( b < 0 || !coarse.onBorder( a ) || !coarse.onBorder( b ) )
							continue;
						const Vector3 e = coarse.base[b] - coarse.base[a];
						const float t = vector3_dot( fine.base[k] - coarse.base[a], e ) / vector3_dot( e, e );
						if ( t <= 0 || t >= 1 || vector3_length( coarse.base[a] + e * t - fine.base[k] ) > 0.125f )
							continue;
						fine.set( k, coarse.points[a] + ( coarse.points[b] - coarse.points[a] ) * t );
					}
				}
			}
		}
}

// border vertices on an edge of a selected plain face go back to the flat surface, as Hammer's
// SewEdge_ResolveSolidNormal, so terrain meets the plain floor or wall beside it without a gap
void Disp_sewFlat( std::vector<DispFace>& faces ){
	std::vector<std::pair<Vector3, Vector3>> edges;
	for ( Face* face : Disp_targets( true ) ) {
		const Winding& w = face->getWinding();
		for ( std::size_t k = 0; k < w.numpoints; ++k )
			edges.emplace_back( w[k].vertex, w[( k + 1 ) % w.numpoints].vertex );
	}
	for ( auto& d : faces )
		for ( int k = 0; k < d.disp.count(); ++k ) {
			if ( !d.onBorder( k ) )
				continue;
			for ( const auto& [a, b] : edges ) {
				const Vector3 e = b - a;
				const float t = vector3_dot( d.base[k] - a, e ) / vector3_dot( e, e );
				if ( t < -1e-3f || t > 1 + 1e-3f || vector3_length( a + e * t - d.base[k] ) > 0.125f )
					continue;
				d.disp.distances[k] = 0;
				d.disp.offsets[k] = Vector3( 0, 0, 0 );
				d.disp.offsetNormals[k] = d.normal;
				if ( !d.disp.alphas.empty() )
					d.disp.alphas[k] = 0;
				d.points[k] = Disp_vertex( d.disp, d.base[k], d.normal, k );
				break;
			}
		}
}

// a displacement at another power: its surface sampled again on the finer or coarser grid (Hammer's Resample): the
// subdivision offsets and their normals, and the rest as normals and distances
void Disp_setPower( std::vector<DispFace>& faces, int power ){
	for ( auto& d : faces ) {
		if ( d.disp.power == power )
			continue;
		const int n = d.disp.size(), m = ( 1 << power ) + 1;
		// bilinear on the old grid at the new vertex k
		const auto sample = [&]( const auto& field, int k ){
			const float u = float( k / m ) / ( m - 1 ) * ( n - 1 ), v = float( k % m ) / ( m - 1 ) * ( n - 1 );
			const int i = std::min( int( u ), n - 2 ), j = std::min( int( v ), n - 2 );
			const float fu = u - i, fv = v - j;
			return ( field[i * n + j] * ( 1 - fv ) + field[i * n + j + 1] * fv ) * ( 1 - fu )
			     + ( field[( i + 1 ) * n + j] * ( 1 - fv ) + field[( i + 1 ) * n + j + 1] * fv ) * fu;
		};
		std::vector<Vector3> lift( n * n );
		for ( int k = 0; k < n * n; ++k )
			lift[k] = d.points[k] - d.base[k] - d.disp.offsets[k] - d.normal * d.disp.elevation;
		DispInfo r = d.disp;
		r.power = power;
		const int count = m * m;
		r.normals.resize( count );
		r.distances.resize( count );
		r.offsets.resize( count );
		r.offsetNormals.resize( count );
		r.alphas.resize( count );
		r.triangleTags.assign( ( m - 1 ) * ( m - 1 ) * 2, 0 );
		r.allowedVerts = DispInfo().allowedVerts;
		d.base.resize( count );
		for ( int k = 0; k < count; ++k ) {
			d.base[k] = Disp_base( d.corners, m, k );
			const Vector3 l = sample( lift, k );
			r.distances[k] = vector3_length( l );
			r.normals[k] = r.distances[k] > 1e-4f ? l / r.distances[k] : d.normal;
			r.alphas[k] = sample( d.disp.alphas, k );
			r.offsets[k] = sample( d.disp.offsets, k );
			r.offsetNormals[k] = sample( d.disp.offsetNormals, k ); // averaged, not normalised, as Hammer's SamplePoints
		}
		if ( r.multiblend ) {
			for ( auto* field : { &r.blend, &r.alphaBlend } ) {
				std::vector<Vector4> out( count );
				for ( int k = 0; k < count; ++k )
					out[k] = sample( *field, k );
				*field = std::move( out );
			}
			for ( auto& colours : r.blendColours ) {
				std::vector<Vector3> out( count );
				for ( int k = 0; k < count; ++k )
					out[k] = sample( colours, k );
				colours = std::move( out );
			}
		}
		d.disp = std::move( r );
		d.update();
	}
}

// Hammer's Subdivide (CEditDispSubdivMesh): the selected displacements' flat quads, joined where their corners meet,
// Catmull-Clark subdivided level by level; each displacement takes its grid at the level of its power, as offsets
// from its flat surface. Edges on one quad stay sharp (the outline keeps its place), shared ones go smooth.
// The offset_normals as Hammer's: a corner's is the average of its faces' normals, an edge point's the average of its
// ends' (and on a shared edge its two quads'), a centroid's its quad's; a point keeps the one it was made with
void Disp_subdivide( std::vector<DispFace>& faces ){
	if ( faces.empty() )
		return;
	std::vector<Vector3> pos, nrm;
	std::map<std::tuple<long, long, long>, int> byPlace;
	const auto pointAt = [&]( const Vector3& p ){
		const auto key = std::tuple( std::lround( p.x() * 10 ), std::lround( p.y() * 10 ), std::lround( p.z() * 10 ) );
		if ( auto it = byPlace.find( key ); it != byPlace.end() )
			return it->second;
		pos.push_back( p );
		nrm.push_back( Vector3( 0, 0, 0 ) );
		return byPlace[key] = int( pos.size() ) - 1;
	};
	const auto quadNormal = []( const Vector3& p0, const Vector3& p1, const Vector3& p2 ){ // Quad_CalcNormal
		return vector3_normalised( vector3_cross( p2 - p0, p1 - p0 ) );
	};
	// each displacement's grid of point ids, (i, j) as the vertex index i * n + j
	std::vector<std::vector<int>> grid( faces.size() );
	std::vector<int> size( faces.size(), 2 );
	int levels = 0;
	for ( std::size_t f = 0; f < faces.size(); ++f ) {
		const auto& c = faces[f].corners;
		grid[f] = { pointAt( c[0] ), pointAt( c[3] ), pointAt( c[1] ), pointAt( c[2] ) }; // (0,0) (0,1) (1,0) (1,1)
		for ( int id : grid[f] )
			nrm[id] += faces[f].normal;
		levels = std::max( levels, faces[f].disp.power );
	}
	for ( Vector3& n : nrm )
		n = vector3_normalised( n );
	const auto take = [&]( std::size_t f ){
		auto& d = faces[f];
		const int n = d.disp.size();
		for ( int k = 0; k < n * n; ++k ) {
			d.disp.offsets[k] = pos[grid[f][k]] - d.base[k];
			d.disp.offsetNormals[k] = nrm[grid[f][k]];
		}
		d.disp.subdiv = 1;
		d.update();
	};
	for ( int level = 1; level <= levels; ++level ) {
		// the quads' edges: how many quads have each, the quads' centroids
		std::map<std::pair<int, int>, std::vector<Vector3>> edgeQuads, edgeQuadNormals; // centroids, normals of the quads on it
		std::vector<std::set<std::pair<int, int>>> pointEdges( pos.size() );
		std::vector<std::vector<Vector3>> pointQuads( pos.size() );
		const auto edge = []( int a, int b ){ return std::pair( std::min( a, b ), std::max( a, b ) ); };
		for ( std::size_t f = 0; f < faces.size(); ++f ) {
			const int s = size[f];
			for ( int i = 0; i + 1 < s; ++i )
				for ( int j = 0; j + 1 < s; ++j ) {
					const int q[4] = { grid[f][i * s + j], grid[f][( i + 1 ) * s + j], grid[f][( i + 1 ) * s + j + 1], grid[f][i * s + j + 1] };
					const Vector3 centroid = ( pos[q[0]] + pos[q[1]] + pos[q[2]] + pos[q[3]] ) * 0.25f;
					const Vector3 normal = quadNormal( pos[q[0]], pos[q[1]], pos[q[2]] );
					for ( int e = 0; e < 4; ++e ) {
						const auto key = edge( q[e], q[( e + 1 ) % 4] );
						edgeQuads[key].push_back( centroid );
						edgeQuadNormals[key].push_back( normal );
						pointEdges[q[e]].insert( key );
						pointEdges[q[( e + 1 ) % 4]].insert( key );
						pointQuads[q[e]].push_back( centroid );
					}
				}
		}
		// new edge points: smooth on an edge two quads share, the middle on an outline edge
		std::map<std::pair<int, int>, Vector3> edgePoint, edgeNormal;
		for ( const auto& [key, centroids] : edgeQuads ) {
			const std::vector<Vector3>& normals = edgeQuadNormals[key];
			edgePoint[key] = centroids.size() == 2
				? ( pos[key.first] + pos[key.second] + centroids[0] + centroids[1] ) * 0.25f
				: ( pos[key.first] + pos[key.second] ) * 0.5f;
			edgeNormal[key] = vector3_normalised( centroids.size() == 2
				? nrm[key.first] + nrm[key.second] + normals[0] + normals[1]
				: nrm[key.first] + nrm[key.second] );
		}
		// new places of the old points: corner, crease or ordinary (Point_PointCorner, _PointCrease, _PointOrdinary)
		std::vector<Vector3> moved = pos;
		for ( std::size_t p = 0; p < pos.size(); ++p ) {
			const auto& edges = pointEdges[p];
			const int valence = int( edges.size() );
			int sharp = 0;
			bool neighbours = false;
			Vector3 sharpSum( 0, 0, 0 ), edgeSum( 0, 0, 0 );
			for ( const auto& key : edges ) {
				const bool isSharp = edgeQuads[key].size() < 2;
				sharp += isSharp;
				neighbours |= !isSharp;
				if ( isSharp )
					sharpSum += edgePoint[key];
				edgeSum += edgePoint[key];
			}
			if ( valence == 0 || !neighbours || sharp >= valence - 1 )
				continue;
			if ( sharp > 1 )
				moved[p] = ( pos[p] * 6 + sharpSum ) * 0.125f;
			else {
				Vector3 centroidSum( 0, 0, 0 );
				for ( const Vector3& c : pointQuads[p] )
					centroidSum += c;
				const float v = float( valence );
				moved[p] = pos[p] * ( ( v - 2 ) / v ) + edgeSum / ( v * v ) + centroidSum / ( v * v );
			}
		}
		// the finer grids: old points, edge points, centroids
		std::map<std::pair<int, int>, int> edgeId;
		const std::vector<Vector3> was = std::move( pos ); // quad centroids come from the points before this level
		pos = std::move( moved );
		for ( std::size_t f = 0; f < faces.size(); ++f ) {
			const int s = size[f], t = s * 2 - 1;
			std::vector<int> finer( t * t );
			for ( int i = 0; i < t; ++i )
				for ( int j = 0; j < t; ++j ) {
					int& id = finer[i * t + j];
					const auto old = [&]( int a, int b ){ return grid[f][a * s + b]; };
					if ( i % 2 == 0 && j % 2 == 0 )
						id = old( i / 2, j / 2 );
					else if ( i % 2 == 0 || j % 2 == 0 ) {
						const auto key = i % 2 == 0 ? edge( old( i / 2, j / 2 ), old( i / 2, j / 2 + 1 ) ) : edge( old( i / 2, j / 2 ), old( i / 2 + 1, j / 2 ) );
						if ( auto it = edgeId.find( key ); it != edgeId.end() )
							id = it->second;
						else {
							pos.push_back( edgePoint[key] );
							nrm.push_back( edgeNormal[key] );
							id = edgeId[key] = int( pos.size() ) - 1;
						}
					}
					else {
						const int a = i / 2, b = j / 2;
						pos.push_back( ( was[old( a, b )] + was[old( a + 1, b )] + was[old( a + 1, b + 1 )] + was[old( a, b + 1 )] ) * 0.25f );
						nrm.push_back( quadNormal( was[old( a, b )], was[old( a + 1, b )], was[old( a + 1, b + 1 )] ) );
						id = int( pos.size() ) - 1;
					}
				}
			grid[f] = std::move( finer );
			size[f] = t;
		}
		for ( std::size_t f = 0; f < faces.size(); ++f )
			if ( faces[f].disp.power == level )
				take( f );
	}
}

void Disp_create( int power ){
	std::vector<Face*> faces = Disp_targets( true );
	if ( faces.empty() ) // no faces selected: the top face of each selected brush, the usual terrain start
		Scene_forEachSelectedBrush( [&]( BrushInstance& brush ){
			Face* top = nullptr;
			Brush_forEachFace( brush, [&]( Face& face ){
				if ( face.contributes() && ( top == nullptr || face.plane3().normal().z() > top->plane3().normal().z() ) )
					top = &face;
			} );
			if ( top != nullptr && !top->isDisplacement() && top->plane3().normal().z() > 0.7f )
				faces.push_back( top );
		} );
	if ( faces.empty() ) {
		globalWarningStream() << "Displacement: select faces (Ctrl+Shift+click in the 3D view) or brushes to create on\n";
		return;
	}
	UndoableCommand undo( "dispCreate" );
	for ( Face* face : faces ) {
		const Winding& winding = face->getWinding();
		if ( winding.numpoints != 4 ) {
			globalWarningStream() << "Displacement: only 4 sided faces, skipped one with " << winding.numpoints << '\n';
			continue;
		}
		DispInfo disp;
		disp.power = power;
		disp.start = winding[0].vertex;
		const Vector3 normal = face->plane3().normal();
		const int count = disp.count();
		disp.normals.assign( count, normal );
		disp.distances.assign( count, 0 );
		disp.offsets.assign( count, Vector3( 0, 0, 0 ) );
		disp.offsetNormals.assign( count, normal );
		disp.alphas.assign( count, 0 );
		if ( IShader* shader = QERApp_Shader_ForName( face->getShader().getShader() ) ) {
			disp.multiblend = shader->isMultiBlend();
			shader->DecRef();
		}
		if ( disp.multiblend ) {
			disp.blend.assign( count, Vector4( 1, 0, 0, 0 ) );
			disp.alphaBlend.assign( count, Vector4( 0, 0, 0, 0 ) );
			for ( auto& colours : disp.blendColours )
				colours.assign( count, Vector3( 1, 1, 1 ) );
		}
		// the side's other keys stay
		std::string rest;
		{
			const kvpp::KV1 kv( face->m_extra.c_str() );
			for ( const auto& child : kv )
				if ( child.getChildCount() == 0 && !sourcepp::string::iequals( child.getKey(), "plane" ) )
					rest += std::format( "\"{}\" \"{}\"\n", child.getKey(), child.getValue() );
		}
		std::vector<Vector3> points;
		{
			const DoubleVector3 w[4] = { winding[0].vertex, winding[1].vertex, winding[2].vertex, winding[3].vertex };
			Vector3 c[4];
			int index[4];
			Disp_corners( w, 4, normal, disp.start, c, index );
			for ( int k = 0; k < count; ++k )
				points.push_back( Disp_base( c, disp.size(), k ) );
		}
		Disp_updateTags( disp, points, normal );
		face->undoSave();
		face->m_extra = Disp_text( disp, face->getPlane().planePoints().data(), rest ).c_str();
		face->displacementChanged();
	}
	++g_dispGeneration;
	SceneChangeNotify();
}

void Disp_destroy(){
	std::vector<Face*> faces = Disp_targets();
	if ( faces.empty() )
		return;
	UndoableCommand undo( "dispDestroy" );
	for ( Face* face : faces ) {
		DispInfo disp;
		std::string rest;
		if ( !Disp_read( face->m_extra.c_str(), face->getPlane().planePoints().data(), disp, &rest ) )
			continue;
		face->undoSave();
		face->m_extra = rest.c_str();
		face->displacementChanged();
	}
	++g_dispGeneration;
	SceneChangeNotify();
}

template<typename Edit>
void Disp_edit( const char* command, Edit edit ){
	auto faces = Disp_open( Disp_targets() );
	if ( faces.empty() ) {
		globalWarningStream() << "Displacement: select displacements first\n";
		return;
	}
	UndoableCommand undo( command );
	edit( faces );
	Disp_storeAll( faces );
}


// ---------------------------------------------------------------- painting

enum class PaintMode { None, Geometry, Alpha };
enum class Effect { RaiseLower, RaiseTo, Smooth, PushPull, Carve };
enum class Axis { Normal, X, Y, Z };

struct PaintSettings
{
	PaintMode mode = PaintMode::None;
	Effect effect = Effect::RaiseLower;
	Axis axis = Axis::Normal;
	float distance = 8;
	float radius = 64;
	float value = 255; // alpha: 0..255
	int layer = 2; // multiblend layer painted, 1..4
	bool autoSew = true;
	bool hard = false; // Hammer's hard brush: the whole amount everywhere in the radius (DoPaintOne)
	// Carve's cross section, left to right across the stroke, -1..1 of the distance; Hammer's starts as this ramp
	std::array<float, 100> profile = []{ std::array<float, 100> p; for ( int i = 0; i < 100; ++i ) p[i] = i / 100.f; return p; }();
} g_paint;

struct Stroke
{
	bool primary;
	std::vector<DispFace> faces;
	std::set<Face*> saved;
	// sculpting (Push/Pull, Carve): the surface as the stroke began, each vertex's weight so far, where it began
	std::vector<std::vector<Vector3>> start;
	std::vector<std::vector<float>> weight;
	bool begun = false;
	Vector3 centre;
	float y0 = 0;
} ;
std::unique_ptr<Stroke> g_stroke;

bool ray( const View& view, int width, int height, float x, float y, Vector3& origin, Vector3& dir ){
	const Matrix4 inverse = matrix4_full_inverse( view.GetViewMatrix() );
	const float dx = x / width * 2 - 1, dy = 1 - y / height * 2;
	const auto unproject = [&]( float z ){
		const Vector4 p = matrix4_transformed_vector4( inverse, Vector4( dx, dy, z, 1 ) );
		return Vector3( p.x(), p.y(), p.z() ) / p.w();
	};
	origin = unproject( -1 );
	dir = unproject( 1 ) - origin;
	if ( vector3_length( dir ) == 0 )
		return false;
	dir = vector3_normalised( dir );
	return true;
}

// nearest hit of the stroke's displacements, both sides
bool hit( const Vector3& origin, const Vector3& dir, Vector3& point ){
	float best = std::numeric_limits<float>::max();
	std::vector<unsigned int> indices;
	for ( const auto& d : g_stroke->faces ) {
		Disp_triangles( d.disp.size(), indices );
		for ( std::size_t t = 0; t < indices.size(); t += 3 ) {
			const Vector3& a = d.points[indices[t]], & b = d.points[indices[t + 1]], & c = d.points[indices[t + 2]];
			const Vector3 e1 = b - a, e2 = c - a, p = vector3_cross( dir, e2 );
			const float det = vector3_dot( e1, p );
			if ( std::fabs( det ) < 1e-8f )
				continue;
			const Vector3 s = origin - a;
			const float u = vector3_dot( s, p ) / det;
			if ( u < 0 || u > 1 )
				continue;
			const Vector3 q = vector3_cross( s, e1 );
			const float v = vector3_dot( dir, q ) / det;
			if ( v < 0 || u + v > 1 )
				continue;
			const float dist = vector3_dot( e2, q ) / det;
			if ( dist > 0 && dist < best ) {
				best = dist;
				point = origin + dir * dist;
			}
		}
	}
	return best != std::numeric_limits<float>::max();
}

void paintAt( const Vector3& centre ){
	const float sign = g_stroke->primary ? 1 : -1;
	// every painted vertex before this dab, for Smooth's neighbourhood across the faces
	std::vector<Vector3> all;
	for ( const auto& d : g_stroke->faces )
		all.insert( all.end(), d.points.begin(), d.points.end() );
	for ( auto& d : g_stroke->faces ) {
		const int n = d.disp.size();
		bool changed = false;
		const std::vector<Vector3> before = d.points;
		for ( int k = 0; k < d.disp.count(); ++k ) {
			const float r = vector3_length( before[k] - centre ) / g_paint.radius;
			if ( r >= 1 )
				continue;
			const float falloff = g_paint.hard ? 1 : 1 - r * r; // Hammer's soft brush: DoPaintOneOverR
			const float w = falloff * falloff; // alpha's edge
			changed = true;
			if ( g_paint.mode == PaintMode::Geometry ) {
				const Vector3 axis = g_paint.axis == Axis::Normal ? d.normal : g_paint.axis == Axis::X ? Vector3( 1, 0, 0 ) : g_paint.axis == Axis::Y ? Vector3( 0, 1, 0 ) : Vector3( 0, 0, 1 );
				const Vector3& p = before[k];
				// as Hammer's CDispPaintMgr: DoPaintOneOverR (its soft brush), DoPaintEqual, DoPaintSmoothOneOverExp
				if ( g_paint.effect == Effect::RaiseLower )
					d.set( k, p + axis * ( g_paint.distance * falloff * sign ) );
				else if ( g_paint.effect == Effect::RaiseTo ) // the flat surface, raised that far
					d.set( k, d.base[k] + axis * ( g_paint.distance * sign ) );
				else {
					// the axis distance of the vertices around, weighted 1 / e^(d²/r²); r shrinks to the brush's edge
					const float shrink = ( 1 - r * r ) * g_paint.radius, shrink2 = shrink * shrink;
					float sum = 0, weight = 0;
					for ( const Vector3& v : all ) {
						const float d2 = vector3_length_squared( v - p );
						if ( shrink2 <= 0 || d2 > shrink2 )
							continue;
						float factor = 1 / std::exp( d2 / shrink2 );
						if ( factor != 1 )
							factor /= std::max( g_paint.distance * 2, 1e-3f );
						sum += vector3_dot( v - p, axis ) * factor;
						weight += factor;
					}
					if ( weight > 0 )
						d.set( k, p + axis * ( sum / weight ) );
				}
			}
			else if ( d.disp.multiblend ) {
				// layer 1 takes the others away; 2..4 lay their texture over it
				auto& b = d.disp.blend[k];
				const float amount = g_paint.value / 255 * w * 0.25f * sign;
				if ( g_paint.layer == 1 )
					for ( int c = 1; c < 4; ++c )
						b[c] = std::clamp( b[c] - amount, 0.f, 1.f );
				else
					b[g_paint.layer - 1] = std::clamp( b[g_paint.layer - 1] + amount, 0.f, 1.f );
			}
			else {
				float& a = d.disp.alphas[k];
				if ( g_paint.effect == Effect::RaiseTo )
					a += ( ( g_stroke->primary ? g_paint.value : 0 ) - a ) * w;
				else if ( g_paint.effect == Effect::Smooth ) {
					const int i = k / n, j = k % n;
					float sum = 0;
					int count = 0;
					for ( auto [di, dj] : { std::pair{ -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } } )
						if ( i + di >= 0 && i + di < n && j + dj >= 0 && j + dj < n ) {
							sum += d.disp.alphas[( i + di ) * n + j + dj];
							++count;
						}
					a += ( sum / count - a ) * w * 0.5f;
				}
				else
					a += g_paint.value * 0.25f * w * sign;
				a = std::clamp( a, 0.f, 255.f );
			}
		}
		if ( changed && g_stroke->saved.insert( d.face ).second )
			d.face->undoSave();
	}
	if ( g_paint.mode == PaintMode::Geometry && g_paint.autoSew )
		Disp_sew( g_stroke->faces );
	for ( auto& d : g_stroke->faces )
		if ( g_stroke->saved.contains( d.face ) ) {
			Disp_updateTags( d.disp, d.points, d.normal );
			d.face->m_extra = Disp_text( d.disp, d.face->getPlane().planePoints().data(), d.rest ).c_str();
			d.face->displacementChanged();
		}
	++g_dispGeneration;
	SceneChangeNotify();
}
}

void Disp_refreshTags(){
	Scene_ForEachBrush_ForEachFace( GlobalSceneGraph(), []( Face& face ){
		DispFace d;
		if ( !face.isDisplacement() || !d.load( face ) )
			return;
		const std::vector<int> tags = d.disp.triangleTags;
		Disp_updateTags( d.disp, d.points, d.normal );
		if ( d.disp.triangleTags != tags ) {
			face.m_extra = Disp_text( d.disp, face.getPlane().planePoints().data(), d.rest ).c_str();
			face.displacementChanged();
		}
	} );
}

bool DispPaint_active(){
	return g_paint.mode != PaintMode::None && g_dispWindow != nullptr && g_dispWindow->isVisible();
}
bool DispPaint_painting(){
	return g_stroke != nullptr;
}

bool Camera_ray( const View& view, int width, int height, float x, float y, Vector3& origin, Vector3& dir ){
	return ray( view, width, height, x, y, origin, dir );
}

void DispPaint_begin( const View& view, int width, int height, float x, float y, bool primary ){
	g_stroke = std::make_unique<Stroke>();
	g_stroke->primary = primary;
	g_stroke->faces = Disp_open( Disp_targets() );
	if ( g_stroke->faces.empty() ) {
		globalWarningStream() << "Displacement: select the displacements to paint\n";
		g_stroke.reset();
		return;
	}
	GlobalUndoSystem().start();
	DispPaint_drag( view, width, height, x, y );
}

// Hammer's sculpt tools, from the surface as the stroke began: Push/Pull moves the vertices around where the stroke
// began by the mouse's travel up or down (a unit a pixel); Carve sinks a groove along the stroke's path, each step
// from the last point: a vertex beside it within the radius takes the drawn profile at its place across the stroke
// (Hammer's CSculptCarveOptions::DoPaintOperation, there in the view's plane, here across the axis), the most it ever got
void sculpt( float y, const Vector3* point ){
	auto& s = *g_stroke;
	if ( s.start.empty() ) {
		for ( const auto& d : s.faces ) {
			s.start.push_back( d.points );
			s.weight.emplace_back( d.points.size(), 0.f );
		}
		for ( auto& d : s.faces )
			if ( s.saved.insert( d.face ).second )
				d.face->undoSave();
	}
	const bool pushPull = g_paint.effect == Effect::PushPull;
	if ( !s.begun ) {
		if ( point == nullptr )
			return;
		s.begun = true;
		s.centre = *point;
		s.y0 = y;
	}
	if ( !pushPull && point == nullptr )
		return;
	const Vector3 from = s.centre, step = pushPull ? Vector3( 0, 0, 0 ) : *point - from;
	if ( !pushPull ) {
		if ( vector3_length( step ) < 1 ) // the first point, or too short a step to have a direction
			return;
		s.centre = *point;
	}
	const float amount = pushPull ? ( s.y0 - y ) : -g_paint.distance * ( s.primary ? 1 : -1 );
	for ( std::size_t f = 0; f < s.faces.size(); ++f ) {
		auto& d = s.faces[f];
		const Vector3 axis = g_paint.axis == Axis::Normal ? d.normal : g_paint.axis == Axis::X ? Vector3( 1, 0, 0 ) : g_paint.axis == Axis::Y ? Vector3( 0, 1, 0 ) : Vector3( 0, 0, 1 );
		const Vector3 flat = step - axis * vector3_dot( step, axis ); // the step across the axis
		const float length = vector3_length( flat );
		if ( !pushPull && length < 1e-3f )
			continue;
		const Vector3 ahead = pushPull ? flat : flat / length, left = vector3_cross( axis, ahead );
		for ( int k = 0; k < d.disp.count(); ++k ) {
			if ( pushPull ) {
				const float r = vector3_length( s.start[f][k] - from ) / g_paint.radius;
				s.weight[f][k] = r >= 1 ? 0 : g_paint.hard ? 1 : 1 - r * r;
			}
			else {
				const Vector3 v = s.start[f][k] - from;
				const float along = vector3_dot( v, ahead ), side = vector3_dot( v, left );
				if ( along < 0 || along > length || std::fabs( side ) > g_paint.radius )
					continue;
				const int i = std::clamp( int( ( 1 - side / g_paint.radius ) / 2 * g_paint.profile.size() ), 0, int( g_paint.profile.size() ) - 1 );
				if ( std::fabs( g_paint.profile[i] ) <= std::fabs( s.weight[f][k] ) )
					continue;
				s.weight[f][k] = g_paint.profile[i];
			}
			if ( s.weight[f][k] != 0 )
				d.set( k, s.start[f][k] + axis * ( amount * s.weight[f][k] ) );
		}
	}
	if ( g_paint.autoSew )
		Disp_sew( s.faces );
	for ( auto& d : s.faces ) {
		Disp_updateTags( d.disp, d.points, d.normal );
		d.face->m_extra = Disp_text( d.disp, d.face->getPlane().planePoints().data(), d.rest ).c_str();
		d.face->displacementChanged();
	}
	++g_dispGeneration;
	SceneChangeNotify();
}

void DispPaint_drag( const View& view, int width, int height, float x, float y ){
	if ( !g_stroke )
		return;
	Vector3 origin, dir, point;
	const bool hits = ray( view, width, height, x, y, origin, dir ) && hit( origin, dir, point );
	if ( g_paint.mode == PaintMode::Geometry && ( g_paint.effect == Effect::PushPull || g_paint.effect == Effect::Carve ) )
		sculpt( y, hits ? &point : nullptr );
	else if ( hits )
		paintAt( point );
}

void DispPaint_end(){
	if ( !g_stroke )
		return;
	GlobalUndoSystem().finish( g_paint.mode == PaintMode::Geometry ? "dispPaintGeometry" : "dispPaintAlpha" );
	g_stroke.reset();
}


// ---------------------------------------------------------------- the window

namespace
{
QWidget* g_dispWindow = nullptr;

// adds the displacement faces sharing a border with the selected ones to the face selection
void Disp_selectAdjacent(){
	const auto faces = Disp_open( Disp_targets() );
	std::set<std::tuple<long, long, long>> border;
	for ( const auto& d : faces )
		for ( int k = 0; k < d.disp.count(); ++k )
			if ( d.onBorder( k ) )
				border.insert( { std::lround( d.base[k].x() * 8 ), std::lround( d.base[k].y() * 8 ), std::lround( d.base[k].z() * 8 ) } );
	Scene_ForEachBrush_ForEachFaceInstance( GlobalSceneGraph(), [&]( FaceInstance& fi ){
		DispFace d;
		if ( !fi.getFace().isDisplacement() || !d.load( fi.getFace() ) )
			return;
		for ( const Vector3& corner : d.corners )
			if ( border.contains( { std::lround( corner.x() * 8 ), std::lround( corner.y() * 8 ), std::lround( corner.z() * 8 ) } ) ) {
				fi.setSelected( SelectionSystem::eFace, true );
				return;
			}
	} );
	SceneChangeNotify();
}

// Carve's cross section, drawn with the mouse as in Hammer's carve options: a bar per sample, left to right across the
// stroke; above the line digs (with the left button, the right one raises), up to the distance at the top
class CarveProfile final : public QWidget
{
public:
	CarveProfile(){
		setFixedSize( int( g_paint.profile.size() ) * 2, 64 );
		setToolTip( "Carve's cross section across the stroke, left to right: drag to draw it. Above the line digs (right button: raises), below the other way" );
	}
private:
	void paintEvent( QPaintEvent* ) override {
		QPainter painter( this );
		painter.fillRect( rect(), Qt::black );
		const float centre = height() / 2.f;
		for ( std::size_t i = 0; i < g_paint.profile.size(); ++i ) {
			const float v = g_paint.profile[i];
			painter.fillRect( QRectF( i * 2, centre - std::max( v, 0.f ) * centre, 2, std::fabs( v ) * centre ), v >= 0 ? Qt::green : Qt::red );
		}
	}
	void draw( const QPointF& p ){
		const int i = int( p.x() / 2 );
		if ( i < 0 || i >= int( g_paint.profile.size() ) )
			return;
		const float centre = height() / 2.f;
		g_paint.profile[i] = std::clamp( float( ( centre - p.y() ) / centre ), -1.f, 1.f );
		update();
	}
	void mousePressEvent( QMouseEvent* e ) override {
		draw( e->position() );
	}
	void mouseMoveEvent( QMouseEvent* e ) override {
		if ( e->buttons() & Qt::LeftButton )
			draw( e->position() );
	}
};

QDoubleSpinBox* spin( double min, double max, double value, int decimals = 2 ){
	auto* s = new QDoubleSpinBox;
	s->setRange( min, max );
	s->setDecimals( decimals );
	s->setValue( value );
	return s;
}

void Disp_constructWindow(){
	g_dispWindow = new QWidget( MainFrame_getWindow(), Qt::Tool | Qt::WindowTitleHint | Qt::WindowCloseButtonHint );
	g_dispWindow->setWindowTitle( "Displacement" );
	auto* layout = new QVBoxLayout( g_dispWindow );

	{ // create / destroy and the whole-surface tools
		auto* box = new QGroupBox( "Displacement" );
		auto* grid = new QGridLayout( box );
		auto* power = new QComboBox;
		power->addItems( { "2 (5x5)", "3 (9x9)", "4 (17x17)" } );
		power->setCurrentIndex( 1 );
		auto* create = new QPushButton( "Create" );
		auto* destroy = new QPushButton( "Destroy" );
		auto* setPower = new QPushButton( "Set Power" );
		setPower->setToolTip( "Gives the selected displacements this power, their surface kept" );
		grid->addWidget( new QLabel( "Power" ), 0, 0 );
		grid->addWidget( power, 0, 1 );
		grid->addWidget( create, 0, 2 );
		grid->addWidget( destroy, 0, 3 );
		grid->addWidget( setPower, 0, 4 );
		QObject::connect( setPower, &QPushButton::clicked, [power]{
			Disp_edit( "dispSetPower", [p = power->currentIndex() + 2]( auto& faces ){ Disp_setPower( faces, p ); } );
		} );
		QObject::connect( create, &QPushButton::clicked, [power]{ Disp_create( power->currentIndex() + 2 ); } );
		QObject::connect( destroy, &QPushButton::clicked, []{ Disp_destroy(); } );

		auto* sew = new QPushButton( "Sew" );
		auto* subdivide = new QPushButton( "Subdivide" );
		auto* invert = new QPushButton( "Invert Alpha" );
		auto* select = new QPushButton( "Select Adjacent" );
		grid->addWidget( sew, 1, 0 );
		grid->addWidget( subdivide, 1, 1 );
		grid->addWidget( invert, 1, 2 );
		grid->addWidget( select, 1, 3 );
		sew->setToolTip( "Joins the selected displacements' shared borders; borders on a selected plain face go flat" );
		QObject::connect( sew, &QPushButton::clicked, []{ Disp_edit( "dispSew", []( auto& faces ){ Disp_sewFlat( faces ); Disp_sew( faces ); } ); } );
		QObject::connect( subdivide, &QPushButton::clicked, []{ Disp_edit( "dispSubdivide", []( auto& faces ){ Disp_subdivide( faces ); } ); } );
		QObject::connect( invert, &QPushButton::clicked, []{
			Disp_edit( "dispInvertAlpha", []( auto& faces ){
				for ( auto& d : faces )
					for ( auto& a : d.disp.alphas )
						a = 255 - a;
			} );
		} );
		QObject::connect( select, &QPushButton::clicked, []{ Disp_selectAdjacent(); } );

		auto* noiseMin = spin( -4096, 4096, 0 );
		auto* noiseMax = spin( -4096, 4096, 8 );
		auto* noise = new QPushButton( "Noise" );
		grid->addWidget( new QLabel( "Noise min / max" ), 2, 0 );
		grid->addWidget( noiseMin, 2, 1 );
		grid->addWidget( noiseMax, 2, 2 );
		grid->addWidget( noise, 2, 3 );
		QObject::connect( noise, &QPushButton::clicked, [noiseMin, noiseMax]{
			Disp_edit( "dispNoise", [min = float( noiseMin->value() ), max = float( noiseMax->value() )]( auto& faces ){
				std::mt19937 random( std::random_device{}() );
				std::uniform_real_distribution<float> amount( std::min( min, max ), std::max( min, max ) );
				for ( auto& d : faces )
					for ( int k = 0; k < d.disp.count(); ++k )
						d.set( k, d.points[k] + d.normal * amount( random ) );
				Disp_sew( faces );
			} );
		} );

		auto* elevation = spin( -4096, 4096, 0 );
		auto* setElevation = new QPushButton( "Set Elevation" );
		auto* scale = spin( -100, 100, 1, 3 );
		auto* setScale = new QPushButton( "Scale" );
		grid->addWidget( new QLabel( "Elevation" ), 3, 0 );
		grid->addWidget( elevation, 3, 1 );
		grid->addWidget( setElevation, 3, 2, 1, 2 );
		grid->addWidget( new QLabel( "Scale distances" ), 4, 0 );
		grid->addWidget( scale, 4, 1 );
		grid->addWidget( setScale, 4, 2, 1, 2 );
		QObject::connect( setElevation, &QPushButton::clicked, [elevation]{
			Disp_edit( "dispElevation", [e = float( elevation->value() )]( auto& faces ){
				for ( auto& d : faces ) {
					d.disp.elevation = e;
					d.update();
				}
			} );
		} );
		QObject::connect( setScale, &QPushButton::clicked, [scale]{
			Disp_edit( "dispScale", [s = float( scale->value() )]( auto& faces ){
				for ( auto& d : faces ) {
					for ( auto& distance : d.disp.distances )
						distance *= s;
					d.update();
				}
			} );
		} );

		auto* noPhysics = new QCheckBox( "No Physics" );
		auto* noHull = new QCheckBox( "No Hull" );
		auto* noRay = new QCheckBox( "No Ray" );
		auto* setFlags = new QPushButton( "Set Flags" );
		grid->addWidget( noPhysics, 5, 0 );
		grid->addWidget( noHull, 5, 1 );
		grid->addWidget( noRay, 5, 2 );
		grid->addWidget( setFlags, 5, 3 );
		QObject::connect( setFlags, &QPushButton::clicked, [noPhysics, noHull, noRay]{
			const int flags = ( noPhysics->isChecked() ? 2 : 0 ) | ( noHull->isChecked() ? 4 : 0 ) | ( noRay->isChecked() ? 8 : 0 );
			Disp_edit( "dispFlags", [flags]( auto& faces ){
				for ( auto& d : faces )
					d.disp.flags = ( d.disp.flags & ~14 ) | flags; // other bits (multiblend) stay
			} );
		} );
		layout->addWidget( box );
	}

	{ // painting in the 3D view
		auto* box = new QGroupBox( "Paint (3D view: left button raises / paints, right button lowers / erases)" );
		auto* grid = new QGridLayout( box );
		auto* geometry = new QPushButton( "Paint Geometry" );
		auto* alpha = new QPushButton( "Paint Alpha" );
		for ( auto* button : { geometry, alpha } ) {
			button->setCheckable( true );
			button->setStyleSheet( "QPushButton:checked { background-color: #3a7d44; color: white; }" ); // the macOS style hardly shows it
		}
		grid->addWidget( geometry, 0, 0, 1, 2 );
		grid->addWidget( alpha, 0, 2, 1, 2 );
		const auto mode = [geometry, alpha]( QPushButton* button, PaintMode m ){
			return [=]( bool checked ){
				QPushButton* other = button == geometry ? alpha : geometry;
				if ( checked ) {
					const QSignalBlocker blocker( other );
					other->setChecked( false );
				}
				g_paint.mode = checked ? m : PaintMode::None;
			};
		};
		QObject::connect( geometry, &QPushButton::toggled, mode( geometry, PaintMode::Geometry ) );
		QObject::connect( alpha, &QPushButton::toggled, mode( alpha, PaintMode::Alpha ) );

		auto* effect = new QComboBox;
		effect->addItems( { "Raise / Lower", "Raise To", "Smooth", "Push / Pull (drag up, down)", "Carve" } );
		auto* axis = new QComboBox;
		axis->addItems( { "Face Normal", "X", "Y", "Z" } );
		grid->addWidget( new QLabel( "Effect" ), 1, 0 );
		grid->addWidget( effect, 1, 1 );
		grid->addWidget( new QLabel( "Axis" ), 1, 2 );
		grid->addWidget( axis, 1, 3 );
		auto* profile = new CarveProfile;
		auto* profileLabel = new QLabel( "Carve profile" );
		grid->addWidget( profileLabel, 5, 0 );
		grid->addWidget( profile, 5, 1, 1, 3 );
		profile->hide();
		profileLabel->hide();
		QObject::connect( effect, &QComboBox::currentIndexChanged, [profile, profileLabel]( int i ){
			g_paint.effect = Effect( i );
			profile->setVisible( g_paint.effect == Effect::Carve );
			profileLabel->setVisible( g_paint.effect == Effect::Carve );
		} );
		QObject::connect( axis, &QComboBox::currentIndexChanged, []( int i ){ g_paint.axis = Axis( i ); } );

		auto* distance = spin( 0, 4096, g_paint.distance );
		auto* radius = spin( 1, 4096, g_paint.radius );
		grid->addWidget( new QLabel( "Distance" ), 2, 0 );
		grid->addWidget( distance, 2, 1 );
		grid->addWidget( new QLabel( "Radius" ), 2, 2 );
		grid->addWidget( radius, 2, 3 );
		QObject::connect( distance, &QDoubleSpinBox::valueChanged, []( double v ){ g_paint.distance = v; } );
		QObject::connect( radius, &QDoubleSpinBox::valueChanged, []( double v ){ g_paint.radius = v; } );

		auto* value = spin( 0, 255, g_paint.value, 0 );
		auto* layer = new QComboBox;
		layer->addItems( { "1", "2", "3", "4" } );
		layer->setCurrentIndex( g_paint.layer - 1 );
		grid->addWidget( new QLabel( "Alpha value" ), 3, 0 );
		grid->addWidget( value, 3, 1 );
		grid->addWidget( new QLabel( "4-way blend layer" ), 3, 2 );
		grid->addWidget( layer, 3, 3 );
		QObject::connect( value, &QDoubleSpinBox::valueChanged, []( double v ){ g_paint.value = v; } );
		QObject::connect( layer, &QComboBox::currentIndexChanged, []( int i ){ g_paint.layer = i + 1; } );

		auto* autoSew = new QCheckBox( "Auto-sew" );
		autoSew->setChecked( g_paint.autoSew );
		grid->addWidget( autoSew, 4, 0, 1, 2 );
		auto* hard = new QCheckBox( "Hard edge" );
		hard->setToolTip( "The whole distance or alpha everywhere in the radius, as Hammer's hard brush; off: it fades to the edge" );
		grid->addWidget( hard, 4, 2, 1, 2 );
		QObject::connect( hard, &QCheckBox::toggled, []( bool on ){ g_paint.hard = on; } );
		QObject::connect( autoSew, &QCheckBox::toggled, []( bool on ){ g_paint.autoSew = on; } );
		layout->addWidget( box );
	}
}

void Disp_toggleWindow(){
	if ( g_dispWindow == nullptr )
		Disp_constructWindow();
	g_dispWindow->setVisible( !g_dispWindow->isVisible() );
	if ( g_dispWindow->isVisible() )
		g_dispWindow->raise();
}
}

void Displacement_registerCommands(){
	GlobalCommands_insert( "DisplacementInspector", makeCallbackF( Disp_toggleWindow ) );
}

void Displacement_constructMenu( QMenu* menu ){
	create_menu_item_with_mnemonic( menu, "Displacement...", "DisplacementInspector" );
}
