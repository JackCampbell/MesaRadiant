#pragma once

// points an entity keeps in its keys, dragged in vertex mode like an info_overlay's corners: func_useableladder's
// point0 and point1, prop_door_rotating's swing ends; its instance owns one and forwards the component calls to it

#include "scenelib.h"
#include "selectionlib.h"
#include "render.h"
#include "curve.h"
#include <vector>
#include <algorithm>

class KeyHandles
{
	static constexpr std::size_t c_max = 2;
	ObservedSelectable m_selectables[c_max];
	mutable AABB m_bounds;
	mutable RenderablePointVector m_points{ GL_POINTS }, m_selected{ GL_POINTS };
	std::vector<Vector3> m_edited;
	bool m_editing = false;
public:
	explicit KeyHandles( const SelectionChangeCallback& changed ) : m_selectables{ ObservedSelectable( changed ), ObservedSelectable( changed ) }{
	}
	bool isSelected() const {
		return std::ranges::any_of( m_selectables, []( const ObservedSelectable& s ){ return s.isSelected(); } );
	}
	void setSelected( bool select, SelectionSystem::EComponentMode mode ){
		if ( mode == SelectionSystem::eVertex )
			for ( auto& s : m_selectables )
				s.setSelected( select );
	}
	void testSelect( Selector& selector, SelectionTest& test, SelectionSystem::EComponentMode mode, const std::vector<Vector3>& points ){
		if ( mode != SelectionSystem::eVertex )
			return;
		test.BeginMesh( g_matrix4_identity );
		for ( std::size_t i = 0; i < points.size() && i < c_max; ++i ) {
			SelectionIntersection best;
			test.TestPoint( points[i], best );
			if ( best.valid() )
				Selector_add( selector, m_selectables[i], best );
		}
	}
	void gatherHighlight( std::vector<std::vector<Vector3>>& polygons, SelectionIntersection& intersection, SelectionTest& test,
	                      SelectionSystem::EComponentMode mode, const std::vector<Vector3>& points ) const {
		if ( mode != SelectionSystem::eVertex )
			return;
		test.BeginMesh( g_matrix4_identity );
		for ( const Vector3& point : points ) {
			SelectionIntersection best;
			test.TestPoint( point, best );
			if ( SelectionIntersection_closer( best, intersection ) ) {
				intersection = best;
				polygons.clear();
				polygons.emplace_back( std::initializer_list<Vector3>( { point } ) );
			}
		}
	}
	const AABB& selectedBounds( const std::vector<Vector3>& points ) const {
		m_bounds = AABB();
		for ( std::size_t i = 0; i < points.size() && i < c_max; ++i )
			if ( m_selectables[i].isSelected() )
				aabb_extend_by_point_safe( m_bounds, points[i] );
		return m_bounds;
	}
	void gatherSelected( const Vector3Callback& callback, const std::vector<Vector3>& points ) const {
		for ( std::size_t i = 0; i < points.size() && i < c_max; ++i )
			if ( m_selectables[i].isSelected() )
				callback( DoubleVector3( points[i] ) );
	}
	void render( Renderer& renderer, const std::vector<Vector3>& points ) const {
		if ( GlobalSelectionSystem().ComponentMode() != SelectionSystem::eVertex || points.empty() )
			return;
		m_points.clear();
		m_selected.clear();
		for ( std::size_t i = 0; i < points.size() && i < c_max; ++i ) {
			const Vertex3f vertex( points[i].x(), points[i].y(), points[i].z() );
			if ( m_selectables[i].isSelected() )
				m_selected.push_back( PointVertex( vertex, Colour4b( 0, 0, 255, 255 ) ) );
			else
				m_points.push_back( PointVertex( vertex, Colour4b( 0, 255, 0, 255 ) ) );
		}
		// the entity module's own captures, released at its shutdown
		for ( auto [shader, list] : { std::pair{ CurveEdit::Type::instance().m_controlsShader, &m_points },
		                              std::pair{ CurveEdit::Type::instance().m_selectedShader, &m_selected } } )
			if ( !list->empty() ) {
				renderer.SetState( shader, Renderer::eWireframeOnly );
				renderer.SetState( shader, Renderer::eFullMaterials );
				renderer.addRenderable( *list, g_matrix4_identity );
			}
	}
	// a vertex mode drag: the selected points moved by it, from where the keys put them
	void edit( const Matrix4& transform, const std::vector<Vector3>& points ){
		if ( matrix4_equal( transform, g_matrix4_identity ) ) { // the transform's reset after a drag: nothing dragged
			m_editing = false;
			return;
		}
		m_edited = points;
		for ( std::size_t i = 0; i < m_edited.size() && i < c_max; ++i )
			if ( m_selectables[i].isSelected() )
				m_edited[i] = matrix4_transformed_point( transform, points[i] );
		m_editing = true;
	}
	// the drag's points, once, for its entity to write to its keys
	bool takeEdit( std::vector<Vector3>& edited ){
		if ( !m_editing )
			return false;
		m_editing = false;
		edited = m_edited;
		return true;
	}
	// while dragged, where to draw them
	const std::vector<Vector3>& shown( const std::vector<Vector3>& points ) const {
		return m_editing ? m_edited : points;
	}
	bool editing() const {
		return m_editing;
	}
	void revert(){
		m_editing = false;
	}
};
