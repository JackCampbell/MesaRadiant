/*
   Copyright (C) 1999-2006 Id Software, Inc. and contributors.
   For a list of contributors, see the accompanying CONTRIBUTORS file.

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

#include "brush.h"
#include "signal/signal.h"

Signal0 g_brushTextureChangedCallbacks;

void Brush_addTextureChangedCallback( const SignalHandler& handler ){
	g_brushTextureChangedCallbacks.connectLast( handler );
}

void Brush_textureChanged(){
	g_brushTextureChangedCallbacks();
}

QuantiseFunc Face::m_quantise;
EBrushType Face::m_type;
EBrushType FacePlane::m_type;
bool g_brush_texturelock_enabled = false;
bool g_brush_textureVertexlock_enabled = false;

EBrushType Brush::m_type;
double Brush::m_maxWorldCoord = 0;
Shader* Brush::m_state_point;
Shader* Brush::m_state_deeppoint;
Shader* BrushClipPlane::m_state = 0;
Shader* BrushInstance::m_state_selpoint;
Counter* BrushInstance::m_counter = 0;

FaceInstanceSet g_SelectedFaceInstances;


struct SListNode
{
	SListNode* m_next;
};

class ProximalVertex
{
public:
	const SListNode* m_vertices;

	ProximalVertex( const SListNode* next )
		: m_vertices( next ){
	}

	bool operator<( const ProximalVertex& other ) const {
		if ( !( operator==( other ) ) ) {
			return m_vertices < other.m_vertices;
		}
		return false;
	}
	bool operator==( const ProximalVertex& other ) const {
		const SListNode* v = m_vertices;
		std::size_t DEBUG_LOOP = 0;
		do
		{
			if ( v == other.m_vertices ) {
				return true;
			}
			v = v->m_next;
			//ASSERT_MESSAGE DEBUG_LOOP < c_brush_maxFaces, "infinite loop" );
			if ( !( DEBUG_LOOP < c_brush_maxFaces ) ) {
				break;
			}
			++DEBUG_LOOP;
		}
		while ( v != m_vertices );
		return false;
	}
};

typedef Array<SListNode> ProximalVertexArray;
std::size_t ProximalVertexArray_index( const ProximalVertexArray& array, const ProximalVertex& vertex ){
	return vertex.m_vertices - array.data();
}



inline bool Brush_isBounded( const Brush& brush ){
	return std::ranges::all_of( brush, &Face::is_bounded );
}

void Brush::buildBRep(){
	m_BRep_evaluation = true;

	bool degenerate = buildWindings();

	std::size_t faces_size = 0;
	std::size_t faceVerticesCount = 0;
	for ( const auto& face : m_faces )
	{
		if ( face->contributes() ) {
			++faces_size;
		}
		faceVerticesCount += face->getWinding().numpoints;
	}

	if ( degenerate || faces_size < 4 || faceVerticesCount != ( faceVerticesCount >> 1 ) << 1 ) { // sum of vertices for each face of a valid polyhedron is always even
		m_uniqueVertexPoints.resize( 0 );

		vertex_clear();
		edge_clear();

		m_edge_indices.resize( 0 );
		m_edge_faces.resize( 0 );

		m_faceCentroidPoints.resize( 0 );
		m_uniqueEdgePoints.resize( 0 );
		m_uniqueVertexPoints.resize( 0 );

		for ( auto& face : m_faces )
		{
			face->getWinding().resize( 0 );
		}
	}
	else
	{
		{
			typedef std::vector<FaceVertexId> FaceVertices;
			FaceVertices faceVertices;
			faceVertices.reserve( faceVerticesCount );

			{
				for ( std::size_t i = 0; i != m_faces.size(); ++i )
				{
					for ( std::size_t j = 0; j < m_faces[i]->getWinding().numpoints; ++j )
					{
						faceVertices.push_back( FaceVertexId( i, j ) );
					}
				}
			}

			IndexBuffer uniqueEdgeIndices;
			typedef VertexBuffer<ProximalVertex> UniqueEdges;
			UniqueEdges uniqueEdges;

			uniqueEdgeIndices.reserve( faceVertices.size() );
			uniqueEdges.reserve( faceVertices.size() );

			{
				ProximalVertexArray edgePairs;
				edgePairs.resize( faceVertices.size() );

				{
					for ( std::size_t i = 0; i < faceVertices.size(); ++i )
					{
						edgePairs[i].m_next = edgePairs.data() + absoluteIndex( next_edge( m_faces, faceVertices[i] ) );
					}
				}

				{
					UniqueVertexBuffer<ProximalVertex> inserter( uniqueEdges );
					for ( const auto& node : edgePairs )
					{
						uniqueEdgeIndices.insert( inserter.insert( ProximalVertex( &node ) ) );
					}
				}

				{
					edge_clear();
					m_select_edges.reserve( uniqueEdges.size() );
					for ( const auto& v : uniqueEdges )
					{
						edge_push_back( faceVertices[ProximalVertexArray_index( edgePairs, v )] );
					}
				}

				{
					m_edge_faces.resize( uniqueEdges.size() );
					for ( std::size_t i = 0; i < uniqueEdges.size(); ++i )
					{
						FaceVertexId faceVertex = faceVertices[ProximalVertexArray_index( edgePairs, uniqueEdges[i] )];
						m_edge_faces[i] = EdgeFaces( faceVertex.getFace(), m_faces[faceVertex.getFace()]->getWinding()[faceVertex.getVertex()].adjacent );
					}
				}

				{
					m_uniqueEdgePoints.resize( uniqueEdges.size() );
					for ( std::size_t i = 0; i < uniqueEdges.size(); ++i )
					{
						FaceVertexId faceVertex = faceVertices[ProximalVertexArray_index( edgePairs, uniqueEdges[i] )];

						const Winding& w = m_faces[faceVertex.getFace()]->getWinding();
						Vector3 edge = vector3_mid( w[faceVertex.getVertex()].vertex, w[Winding_next( w, faceVertex.getVertex() )].vertex );
						m_uniqueEdgePoints[i] = pointvertex_for_windingpoint( edge, colour_vertex );
					}
				}
			}


			IndexBuffer uniqueVertexIndices;
			typedef VertexBuffer<ProximalVertex> UniqueVertices;
			UniqueVertices uniqueVertices;

			uniqueVertexIndices.reserve( faceVertices.size() );
			uniqueVertices.reserve( faceVertices.size() );

			{
				ProximalVertexArray vertexRings;
				vertexRings.resize( faceVertices.size() );

				{
					for ( std::size_t i = 0; i < faceVertices.size(); ++i )
					{
						vertexRings[i].m_next = vertexRings.data() + absoluteIndex( next_vertex( m_faces, faceVertices[i] ) );
					}
				}

				{
					UniqueVertexBuffer<ProximalVertex> inserter( uniqueVertices );
					for ( auto& node : vertexRings )
					{
						uniqueVertexIndices.insert( inserter.insert( ProximalVertex( &node ) ) );
					}
				}

				{
					vertex_clear();
					m_select_vertices.reserve( uniqueVertices.size() );
					for ( const auto& v : uniqueVertices )
					{
						vertex_push_back( faceVertices[ProximalVertexArray_index( vertexRings, v )] );
					}
				}

				{
					m_uniqueVertexPoints.resize( uniqueVertices.size() );
					for ( std::size_t i = 0; i < uniqueVertices.size(); ++i )
					{
						FaceVertexId faceVertex = faceVertices[ProximalVertexArray_index( vertexRings, uniqueVertices[i] )];

						const Winding& winding = m_faces[faceVertex.getFace()]->getWinding();
						m_uniqueVertexPoints[i] = depthtested_pointvertex_for_windingpoint( winding[faceVertex.getVertex()].vertex, colour_vertex );
					}
				}
			}

			if ( ( uniqueVertices.size() + faces_size ) - uniqueEdges.size() != 2 ) {
				globalErrorStream() << "Final B-Rep: inconsistent vertex count\n";
			}

#if BRUSH_CONNECTIVITY_DEBUG
			if ( ( uniqueVertices.size() + faces_size ) - uniqueEdges.size() != 2 ) {
				for ( Faces::iterator i = m_faces.begin(); i != m_faces.end(); ++i )
				{
					std::size_t faceIndex = std::distance( m_faces.begin(), i );

					if ( !( *i )->contributes() ) {
						globalOutputStream() << "face: " << faceIndex << " does not contribute\n";
					}

					Winding_printConnectivity( ( *i )->getWinding() );
				}
			}
#endif

			// edge-index list for wireframe rendering
			{
				m_edge_indices.resize( uniqueEdgeIndices.size() );

				for ( std::size_t i = 0, count = 0; i < m_faces.size(); ++i )
				{
					const Winding& winding = m_faces[i]->getWinding();
					for ( std::size_t j = 0; j < winding.numpoints; ++j )
					{
						const RenderIndex edge_index = uniqueEdgeIndices[count + j];

						m_edge_indices[edge_index].first = uniqueVertexIndices[count + j];
						m_edge_indices[edge_index].second = uniqueVertexIndices[count + Winding_next( winding, j )];
					}
					count += winding.numpoints;
				}
			}
		}

		{
			m_faceCentroidPoints.resize( m_faces.size() );
			for ( std::size_t i = 0; i < m_faces.size(); ++i )
			{
				m_faces[i]->construct_centroid();
				m_faceCentroidPoints[i] = pointvertex_for_windingpoint( m_faces[i]->centroid(), colour_vertex );
			}
		}

		if( m_vertexModeOn ){
			for ( auto *observer : m_observers )
				observer->vertex_select();
		}
	}
	m_BRep_evaluation = false;
}


class FaceFilterWrapper final : public Filter
{
	bool m_active;
	bool m_invert;
	FaceFilter& m_filter;
public:
	FaceFilterWrapper( FaceFilter& filter, bool invert ) :
		m_active( false ), // suppress uninitialized warning
		m_invert( invert ),
		m_filter( filter ){
	}
	void setActive( bool active ) override {
		m_active = active;
	}
	bool active(){
		return m_active;
	}
	bool filter( const Face& face ){
		return m_invert ^ m_filter.filter( face );
	}
};


typedef std::list<FaceFilterWrapper> FaceFilters;
FaceFilters g_faceFilters;

void add_face_filter( FaceFilter& filter, int mask, bool invert ){
	g_faceFilters.push_back( FaceFilterWrapper( filter, invert ) );
	GlobalFilterSystem().addFilter( g_faceFilters.back(), mask );
}

bool face_filtered( Face& face ){
	return std::ranges::any_of( g_faceFilters, [&face]( FaceFilterWrapper& f ){ return f.active() && f.filter( face ); } );
}


class BrushFilterWrapper final : public Filter
{
	bool m_active;
	bool m_invert;
	BrushFilter& m_filter;
public:
	BrushFilterWrapper( BrushFilter& filter, bool invert ) :
		m_active( false ), // suppress uninitialized warning
		m_invert( invert ),
		m_filter( filter ){
	}
	void setActive( bool active ) override {
		m_active = active;
	}
	bool active(){
		return m_active;
	}
	bool filter( const Brush& brush ){
		return m_invert ^ m_filter.filter( brush );
	}
};


typedef std::list<BrushFilterWrapper> BrushFilters;
BrushFilters g_brushFilters;

void add_brush_filter( BrushFilter& filter, int mask, bool invert ){
	g_brushFilters.push_back( BrushFilterWrapper( filter, invert ) );
	GlobalFilterSystem().addFilter( g_brushFilters.back(), mask );
}

bool brush_filtered( Brush& brush ){
	return std::ranges::any_of( g_brushFilters, [&brush]( BrushFilterWrapper& f ){ return f.active() && f.filter( brush ); } );
}


class VertexModePlane
{
public:
	Plane3 m_plane;
	const Face* m_face;
	const Brush::VertexModeVertex* const m_v[3];
	bool m_transformed;
	VertexModePlane( const Plane3& plane, const Face* face,
	                 const Brush::VertexModeVertex* v1, const Brush::VertexModeVertex* v2, const Brush::VertexModeVertex* v3,
	                 bool transformed ) : m_plane( plane ), m_face( face ), m_v{ v1, v2, v3 }, m_transformed( transformed ){
	}
};

class VertexModePlanes
{
	typedef std::vector<VertexModePlane> Planes;
	Planes m_planes;
public:
	typedef Planes::const_iterator const_iterator;
	typedef Planes::iterator iterator;
	void push_back( const VertexModePlane& plane ){
		m_planes.push_back( plane );
	}
	iterator find( const Plane3& plane ){
		return std::ranges::find_if( m_planes, [&plane]( const VertexModePlane& pla ){ return plane3_equal( plane, pla.m_plane ); } );
	}
	const_iterator begin() const {
		return m_planes.begin();
	}
	const_iterator end() const {
		return m_planes.end();
	}
	iterator begin() {
		return m_planes.begin();
	}
	iterator end() {
		return m_planes.end();
	}
	std::size_t size() const {
		return m_planes.size();
	}
};

const Face* vertex_mode_find_common_face( const Brush::VertexModeVertex& v1, const Brush::VertexModeVertex& v2, const Brush::VertexModeVertex& v3 ){
	for( const Face* face : v1.m_faces ){
		if( std::ranges::find( v2.m_faces, face ) != v2.m_faces.end()
		 && std::ranges::find( v3.m_faces, face ) != v3.m_faces.end() ){
			return face;
		}
	}
	return nullptr;
}

#include "quickhull/QuickHull.hpp"
void Brush::vertexModeBuildHull( bool allTransformed /*= false*/ ){
	quickhull::QuickHull<double> quickhull;
	std::vector<quickhull::Vector3<double>> pointCloud;
	pointCloud.reserve( m_vertexModeVertices.size() );
	for( auto& i : m_vertexModeVertices ){
		pointCloud.push_back( quickhull::Vector3<double>( i.m_vertexTransformed.x(),
		                                                  i.m_vertexTransformed.y(),
		                                                  i.m_vertexTransformed.z() ) );
	}
	auto hull = quickhull.getConvexHull( pointCloud, true, true );
	const auto& indexBuffer = hull.getIndexBuffer();
	const size_t triangleCount = indexBuffer.size() / 3;
	VertexModePlanes vertexModePlanes;
	for( size_t i = 0; i < triangleCount; ++i ) {
		const Brush::VertexModeVertex* v[3];
		bool transformed = allTransformed;
		for( size_t j = 0; j < 3; ++j ){
			v[j] = &m_vertexModeVertices[indexBuffer[i * 3 + j]];
			transformed |= v[j]->m_selected;
		}
		const Plane3 plane = plane3_for_points( v[0]->m_vertexTransformed, v[1]->m_vertexTransformed, v[2]->m_vertexTransformed );
		if( plane3_valid( plane ) ){
			VertexModePlanes::iterator it = vertexModePlanes.find( plane );
			if( it == vertexModePlanes.end() ){ //not found, add new plane
				const Face* face = vertex_mode_find_common_face( *v[0], *v[1], *v[2] );
				if( !face ){ //no common face, use some
					face = v[0]->m_faces[0];
					transformed = true;
				}
				if( vector3_dot( plane.normal(), face->getPlane().plane3().normal() ) < 0 ){ //likely reversed plane
					transformed = true;
				}
				vertexModePlanes.push_back( VertexModePlane( plane, face, v[0], v[1], v[2], transformed ) );
			}
			else{
				it->m_transformed |= transformed;
			}
		}
	}

	if( vertexModePlanes.size() >= 4 ){ //avoid obvious transform to degenerate
		const bool isdetail = isDetail();
		clear();
		for( const auto& i : vertexModePlanes ){
			const Face& face = *i.m_face;
			if( i.m_transformed ){
				TextureProjection projection( face.getTexdef().m_projection );
				if( g_brush_textureVertexlock_enabled ){
					Matrix4 local2tex;
					Texdef_Construct_local2tex( face.getTexdef().m_projection, face.getShader().width(), face.getShader().height(), face.getPlane().plane3().normal(), local2tex );
					const DoubleVector3 st[3]{ matrix4_transformed_point( local2tex, i.m_v[0]->m_vertex ),
					                           matrix4_transformed_point( local2tex, i.m_v[1]->m_vertex ),
					                           matrix4_transformed_point( local2tex, i.m_v[2]->m_vertex ) };
					const PlanePoints points{ i.m_v[0]->m_vertexTransformed, i.m_v[1]->m_vertexTransformed, i.m_v[2]->m_vertexTransformed };
					Texdef_from_ST( projection, points, st, face.getShader().width(), face.getShader().height() );
				}
				Face* newFace = addPlane( i.m_v[0]->m_vertexTransformed, i.m_v[1]->m_vertexTransformed, i.m_v[2]->m_vertexTransformed, face.GetShader(), TextureProjection() );
				if( newFace ){
					newFace->getTexdef().m_projection = projection; //set TextureProjection later, addPlane() resets Valve220 basis
					newFace->revertTexdef();
					newFace->setDetail( isdetail );
				}
			}
			else{
				addFace( face );
			}
		}
	}
}


void Brush::vertexModeTransform( const Matrix4& matrix ){
	for( auto& i : m_vertexModeVertices )
		if( i.m_selected )
			i.m_vertexTransformed = matrix4_transformed_point( matrix, i.m_vertex );
	vertexModeBuildHull();
}
void Brush::vertexModeSnap( const float snap, bool all ){
	for( auto& i : m_vertexModeVertices )
		if( all || i.m_selected )
			vector3_snap( i.m_vertexTransformed, snap );
	vertexModeBuildHull( all );
}

#include "grid.h"
void BrushInstance::transformComponents( const Matrix4& matrix ){
	auto transform = [this]( const Matrix4& matrix ){
		for ( auto& fi : m_faceInstances )
			fi.transformComponents( matrix );
	};

	transform( matrix );

	const Vector3 translation = matrix4_get_translation_vec3( matrix );
	if( translation != g_vector3_identity ){ //has translation
		Matrix4 ma( matrix );
		Vector3& tra = ma.t().vec3();
		tra = g_vector3_identity;
		if( g_matrix4_identity == ma ){ //only translation
			for ( const auto& fi : m_faceInstances ){
				if( fi.isSelected() ){ //has faces selected
					if( !m_brush.contributes() ){ //do binary search of worthy transform
						for( std::size_t axis = 0; axis < 3; ++axis ){
							const float grid = translation[axis] < 0? -GetGridSize() : GetGridSize();
							int maxI = static_cast<int>( translation[axis] / grid + .5f );
							int minI = 0;
							while( maxI > minI ){
								const int curI = minI + ( maxI - minI + 1 ) / 2;
								tra[axis] = curI * grid;
								m_brush.revertTransform();
								transform( ma );
								if( m_brush.contributes() ){
									minI = curI;
								}
								else{
									maxI = curI - 1;
								}
							}
							tra[axis] = minI * grid;
						}
						m_brush.revertTransform();
						transform( ma );
					}
					break;
				}
			}
		}
	}
}


#include "displacement.h"
#include "ishaders.h"

// the displacement's surface (vbsp's CCoreDispInfo::GenerateDispSurf), built again when the face, its texture or the
// dispinfo change
const Face::DispMesh* Face::displacementMesh() const {
	if ( m_winding.numpoints != 4 || !isDisplacement() )
		return nullptr;
	// while a mirror drags, the stored plane points still have the order from before the swap
	const PlanePoints& now = m_planeTransformed.planePoints();
	const PlanePoints planepts = m_planeTransformed.m_reversed ? PlanePoints{ now[2], now[1], now[0] } : now;
	DispMesh& d = m_disp;
	bool same = d.extra == m_extra.c_str() && d.size == std::strlen( m_extra.c_str() );
	if ( same && d.generation != g_dispGeneration )
		same = d.text == m_extra.c_str();
	for ( std::size_t k = 0; k < 4 && same; ++k )
		same = d.corners[k] == m_winding[k].vertex && d.texcoords[k] == m_winding[k].texcoord && ( k == 3 || d.plane[k] == planepts[k] );
	if ( same ) {
		d.generation = g_dispGeneration;
		return d.valid ? &d : nullptr;
	}

	d = DispMesh{ m_extra.c_str(), std::strlen( m_extra.c_str() ), g_dispGeneration, m_extra.c_str() };
	for ( std::size_t k = 0; k < 4; ++k ) {
		d.corners[k] = m_winding[k].vertex;
		d.texcoords[k] = m_winding[k].texcoord;
		if ( k < 3 )
			d.plane[k] = planepts[k];
	}
	DispInfo disp;
	if ( !Disp_read( m_extra.c_str(), planepts.data(), disp ) )
		return nullptr;
	const Vector3 normal = m_planeTransformed.plane3().normal();
	Vector3 c[4];
	int index[4];
	if ( !Disp_corners( d.corners, 4, normal, disp.start, c, index ) )
		return nullptr;
	Vector2 t[4];
	for ( int k = 0; k < 4; ++k )
		t[k] = d.texcoords[index[k]];

	const int n = disp.size();
	d.points.resize( n * n );
	d.st.resize( n * n );
	for ( int k = 0; k < n * n; ++k ) {
		d.points[k] = Disp_vertex( disp, Disp_base( c, n, k ), normal, k );
		const float u = float( k / n ) / ( n - 1 ), v = float( k % n ) / ( n - 1 );
		d.st[k] = ( t[0] + ( t[1] - t[0] ) * u ) * ( 1 - v ) + ( t[3] + ( t[2] - t[3] ) * u ) * v;
	}
	// lighting normals from the grid: across the columns by across the rows faces the front
	d.normals.resize( n * n );
	for ( int i = 0; i < n; ++i )
		for ( int j = 0; j < n; ++j ) {
			const auto p = [&]( int a, int b ){ return d.points[std::clamp( a, 0, n - 1 ) * n + std::clamp( b, 0, n - 1 )]; };
			const Vector3 g = vector3_cross( p( i, j + 1 ) - p( i, j - 1 ), p( i + 1, j ) - p( i - 1, j ) );
			d.normals[i * n + j] = vector3_length( g ) > 0 ? vector3_normalised( g ) : normal;
		}
	// Disp_triangles winds like the corners, clockwise from the front; turned to Radiant's front if it winds the other way
	Disp_triangles( n, d.indices );
	const bool radiantClockwise = vector3_dot( vector3_cross( Vector3( d.corners[1] - d.corners[0] ), Vector3( d.corners[2] - d.corners[1] ) ), normal ) < 0;
	if ( !radiantClockwise )
		for ( std::size_t k = 0; k < d.indices.size(); k += 3 )
			std::swap( d.indices[k + 1], d.indices[k + 2] );
	for ( std::size_t k = 0; k < d.indices.size(); k += 3 )
		d.lines.insert( d.lines.end(), { d.indices[k], d.indices[k + 1], d.indices[k + 1], d.indices[k + 2], d.indices[k + 2], d.indices[k] } );
	// blend layers: 4-way multiblend's y z w, or alphas for a two texture blend
	d.multiblend = disp.multiblend;
	if ( disp.multiblend )
		for ( int layer = 0; layer < 3; ++layer ) {
			d.layers[layer].resize( n * n );
			for ( int k = 0; k < n * n; ++k )
				d.layers[layer][k] = std::clamp( disp.blend[k][layer + 1], 0.f, 1.f );
		}
	d.layers[0].resize( n * n );
	if ( !disp.multiblend )
		for ( int k = 0; k < n * n; ++k )
			d.layers[0][k] = std::clamp( disp.alphas[k] / 255, 0.f, 1.f );
	d.valid = true;
	return &d;
}

bool Face::renderDisplacement( RenderStateFlags state ) const {
	const DispMesh* mesh = displacementMesh();
	if ( mesh == nullptr )
		return false;
	const DispMesh& d = *mesh;
	gl().glVertexPointer( 3, GL_FLOAT, sizeof( Vector3 ), d.points.data() );
	if ( state & RENDER_BUMP ) {
		gl().glNormalPointer( GL_FLOAT, sizeof( Vector3 ), d.normals.data() );
		gl().glVertexAttribPointer( c_attr_TexCoord0, 2, GL_FLOAT, 0, sizeof( Vector2 ), d.st.data() );
		const Vector3 tangent = m_winding[0].tangent, bitangent = m_winding[0].bitangent;
		gl().glVertexAttrib3f( c_attr_Tangent, tangent[0], tangent[1], tangent[2] );
		gl().glVertexAttrib3f( c_attr_Binormal, bitangent[0], bitangent[1], bitangent[2] );
		gl().glDrawElements( GL_TRIANGLES, GLsizei( d.indices.size() ), GL_UNSIGNED_INT, d.indices.data() );
		return true;
	}
	if ( state & RENDER_LIGHTING )
		gl().glNormalPointer( GL_FLOAT, sizeof( Vector3 ), d.normals.data() );
	if ( state & RENDER_TEXTURE )
		gl().glTexCoordPointer( 2, GL_FLOAT, sizeof( Vector2 ), d.st.data() );

	IShader* shader = ( state & RENDER_TEXTURE ) && ( state & RENDER_FILL ) ? QERApp_Shader_ForName( m_shader.getShader() ) : nullptr;
	qtexture_t* first = shader != nullptr ? shader->getBlendLayer( 0 ) : nullptr;
	if ( first == nullptr || shader->getBlendLayer( 1 ) == nullptr ) {
		gl().glDrawElements( GL_TRIANGLES, GLsizei( d.indices.size() ), GL_UNSIGNED_INT, d.indices.data() );
		if ( shader != nullptr )
			shader->DecRef();
		return true;
	}
	// a blend: the first layer, then each over it by its per vertex amount (4-way: y z w in turn, else alphas)
	// 4-way: as Lightmapped_4WayBlend's BlendFactor, the layers' luminance taken in
	// Two texture blends (WorldVertexTransition) match the game: the vertex alpha is interpolated per pixel ($blendmodulatetexture
	// isn't applied). ponytail: 4-way's luminance term is per vertex with each layer's average colour; Lightmapped_4WayBlend
	// takes each texel's, through a smoothstep, which this fixed-function pass can't (needs a GLSL program in renderstate.cpp)
	GLint texture, envMode, matrixMode, blendSrc, blendDst, depthFunc;
	GLboolean blend, depthMask;
	GLfloat colour[4];
	gl().glGetIntegerv( GL_TEXTURE_BINDING_2D, &texture );
	gl().glGetTexEnviv( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &envMode );
	gl().glGetIntegerv( GL_MATRIX_MODE, &matrixMode );
	gl().glGetIntegerv( GL_BLEND_SRC, &blendSrc );
	gl().glGetIntegerv( GL_BLEND_DST, &blendDst );
	gl().glGetIntegerv( GL_DEPTH_FUNC, &depthFunc );
	gl().glGetBooleanv( GL_DEPTH_WRITEMASK, &depthMask );
	gl().glGetFloatv( GL_CURRENT_COLOR, colour );
	blend = gl().glIsEnabled( GL_BLEND );

	gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
	gl().glMatrixMode( GL_TEXTURE );
	const auto drawLayer = [&]( qtexture_t* layerTexture, const float scale[2] ){
		gl().glBindTexture( GL_TEXTURE_2D, layerTexture->texture_number );
		gl().glPushMatrix();
		gl().glScalef( scale[0], scale[1], 1 );
		gl().glDrawElements( GL_TRIANGLES, GLsizei( d.indices.size() ), GL_UNSIGNED_INT, d.indices.data() );
		gl().glPopMatrix();
	};
	float scale[2] = { 1, 1 };
	shader->getBlendLayer( 0, scale );
	gl().glColor4f( colour[0], colour[1], colour[2], 1 );
	drawLayer( first, scale );

	gl().glEnable( GL_BLEND );
	gl().glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
	gl().glDepthFunc( GL_LEQUAL );
	gl().glDepthMask( GL_FALSE );
	gl().glEnableClientState( GL_COLOR_ARRAY );
	std::vector<Vector4> colours( d.points.size() );
	// smoothstep'ed luminance of each layer's average colour; the luminance below a layer follows the blend
	float lum[4] = { 0, 0, 0, 0 };
	float params[4][5];
	for ( int layer = 0; layer < 4; ++layer ) {
		shader->getBlendLuminance( layer, params[layer] );
		if ( qtexture_t* t = shader->getBlendLayer( layer ) ) {
			const float l = t->color[0] * 0.2125f + t->color[1] * 0.7154f + t->color[2] * 0.0721f;
			const float a = params[layer][0], b = params[layer][1];
			const float x = b > a ? std::clamp( ( l - a ) / ( b - a ), 0.f, 1.f ) : float( l >= a );
			lum[layer] = x * x * ( 3 - 2 * x );
		}
	}
	const auto smooth = []( float a, float b, float x ){
		x = b > a ? std::clamp( ( x - a ) / ( b - a ), 0.f, 1.f ) : float( x >= a );
		return x * x * ( 3 - 2 * x );
	};
	std::vector<float> below( d.points.size(), lum[0] );
	for ( int layer = 0; layer < ( d.multiblend ? 3 : 1 ); ++layer ) {
		qtexture_t* layerTexture = shader->getBlendLayer( layer + 1, scale );
		if ( layerTexture == nullptr || std::ranges::all_of( d.layers[layer], []( float a ){ return a <= 0; } ) )
			continue;
		const float* p = params[layer + 1];
		for ( std::size_t k = 0; k < colours.size(); ++k ) {
			float a = d.layers[layer][k];
			if ( d.multiblend ) {
				const float l = ( 1 - below[k] ) + ( lum[layer + 1] - ( 1 - below[k] ) ) * p[4];
				a = smooth( p[2], p[3], a * l + a );
				below[k] += ( lum[layer + 1] - below[k] ) * a;
			}
			colours[k] = Vector4( colour[0], colour[1], colour[2], a );
		}
		gl().glColorPointer( 4, GL_FLOAT, sizeof( Vector4 ), colours.data() );
		drawLayer( layerTexture, scale );
	}
	gl().glDisableClientState( GL_COLOR_ARRAY );
	gl().glColor4fv( colour );
	gl().glDepthMask( depthMask );
	gl().glDepthFunc( depthFunc );
	gl().glBlendFunc( blendSrc, blendDst );
	if ( !blend )
		gl().glDisable( GL_BLEND );
	gl().glMatrixMode( matrixMode );
	gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, envMode );
	gl().glBindTexture( GL_TEXTURE_2D, texture );
	shader->DecRef();
	return true;
}

void Face::renderDisplacementWire() const {
	if ( const DispMesh* mesh = displacementMesh() ) {
		gl().glVertexPointer( 3, GL_FLOAT, sizeof( Vector3 ), mesh->points.data() );
		gl().glDrawElements( GL_LINES, GLsizei( mesh->lines.size() ), GL_UNSIGNED_INT, mesh->lines.data() );
	}
}
