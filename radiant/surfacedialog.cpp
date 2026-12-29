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

//
// Surface Dialog
//
// Leonardo Zide (leo@lokigames.com)
//

#include "surfacedialog.h"

#include "debugging/debugging.h"

#include "iscenegraph.h"
#include "itexdef.h"
#include "iundo.h"
#include "iselection.h"

#include <QTimer>
#include <QGridLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QToolButton>
#include <QGroupBox>
#include <QCheckBox>
#include <QGuiApplication>

#include "signal/isignal.h"
#include "math/vector.h"
#include "texturelib.h"
#include "shaderlib.h"
#include "stringio.h"
#include "os/path.h"

#include "gtkutil/idledraw.h"
#include "gtkutil/dialog.h"
#include "gtkutil/entry.h"
#include "gtkutil/nonmodal.h"
#include "gtkutil/guisettings.h"
#include "gtkutil/spinbox.h"
#include "map.h"
#include "select.h"
#include "patchmanip.h"
#include "brushmanip.h"
#include "patchdialog.h"
#include "preferences.h"
#include "brush_primit.h"
#include "xywindow.h"
#include "mainframe.h"
#include "dialog.h"
#include "brush.h"
#include "patch.h"
#include "commands.h"
#include "stream/stringstream.h"
#include "grid.h"
#include "textureentry.h"
#include "igl.h"
#include "gtkutil/glwidget.h"
#include "gtkutil/fbo.h"
#include <QOpenGLWidget>
#include <QMouseEvent>
#include <QSplitter>
#include <memory>

void SurfaceInspector_dragShift( bool start, float du, float dv, bool end );
// scale and turn around a pivot (the average of these winding points), relative to the press; the pivot stays put
void SurfaceInspector_uvEdit( bool start, float sx, float sy, float dRotate, const std::vector<int>& pivot, bool snap, bool end );
// Alt+drag a corner: it goes to these texcoords, the other two pins stay; the face's texture axes solved from the three (skew allowed)
void SurfaceInspector_uvPin( bool start, int corner, const Vector2& to, const int pins[2], bool end );
bool g_uvPreviewSnap = true; // the preview's drag lands the shift on multiples of the shift step (the arrows' increment)

// the face the preview shows: the last selected face, or a whole brush's first face that isn't a tool texture
static Face* UVPreview_face(){
	Face* face = nullptr;
	if ( !g_SelectedFaceInstances.empty() )
		face = &g_SelectedFaceInstances.last().getFace();
	else
		Scene_ForEachSelectedBrush_ForEachFace( GlobalSceneGraph(), [&face]( Face& f ){
			const auto tool = []( const Face& x ){ return string_equal_prefix_nocase( shader_get_textureName( x.GetShader() ), "tools/" ); };
			if ( f.contributes() && ( face == nullptr || ( tool( *face ) && !tool( f ) ) ) )
				face = &f;
		} );
	return face != nullptr && face->getWinding().numpoints > 2 ? face : nullptr;
}

// the current face in texture space: its texture tiled, the 0..1 tile edges, and the face's outline with its corners.
// Drag inside: move the texture. Drag a corner: scale, the corner follows the mouse (Shift: both axes alike);
// drag an edge: scale across it. Cmd/Ctrl+drag: turn. Click a corner or an edge: it becomes the pivot of scaling and turning
// (click inside: the face's centre again). Double-click an edge: turn the texture square to it. One undo step per drag.
class UVPreview : public QOpenGLWidget
{
	FBO* m_fbo{};
	int m_width = 1, m_height = 1;
	float m_texelsPerPixel[2] = { 0, 0 }; // last paint's: a drag's pixels to shift
	float m_view[4] = { 0, 1, 0, 1 };     // last paint's u0 u1 v0 v1; kept while scaling or turning, so the corners follow the mouse
	std::vector<Vector2> m_tc;            // last paint's winding texcoords
	const Face* m_face = nullptr;
	std::vector<int> m_pivot;             // winding points; empty: all (the centre)
	bool m_zoomed = false;                // the wheel's view: m_half around the face's centre plus m_offset, so it follows a moved face
	Vector2 m_centre{ 0, 0 }, m_offset{ 0, 0 }, m_half{ 1, 1 };
	enum Grab { eNone, eInside, eVertex, eEdge } m_hover = eNone, m_grab = eNone;
	int m_hoverIndex = -1, m_grabIndex = -1;
	enum Mode { eIdle, eMove, eScale, eTurn, ePan, ePin } m_mode = eIdle;
	int m_pins[2] = { -1, -1 };
	bool m_uniform = false, m_dragged = false;
	QPoint m_dragFrom;
	Vector2 m_pressPivot, m_pressHandle; // texcoords at the press

	QPointF toPx( const Vector2& t ) const {
		return QPointF( ( t.x() - m_view[0] ) / ( m_view[1] - m_view[0] ) * width(), ( t.y() - m_view[2] ) / ( m_view[3] - m_view[2] ) * height() );
	}
	Vector2 toTex( const QPointF& p ) const {
		return Vector2( m_view[0] + p.x() / std::max( width(), 1 ) * ( m_view[1] - m_view[0] ), m_view[2] + p.y() / std::max( height(), 1 ) * ( m_view[3] - m_view[2] ) );
	}
	Vector2 pivotTex( const std::vector<int>& pivot ) const {
		Vector2 sum( 0, 0 );
		const std::size_t n = pivot.empty() ? m_tc.size() : pivot.size();
		for ( std::size_t i = 0; i < n; ++i )
			sum += m_tc[pivot.empty() ? i : pivot[i]];
		return sum / float( n );
	}
	void hitTest( const QPointF& at, Grab& grab, int& index ) const {
		grab = eNone, index = -1;
		if ( m_tc.size() < 3 )
			return;
		float best = 7 * 7;
		for ( std::size_t i = 0; i < m_tc.size(); ++i ) {
			const QPointF d = toPx( m_tc[i] ) - at;
			if ( const float d2 = d.x() * d.x() + d.y() * d.y(); d2 < best )
				best = d2, grab = eVertex, index = i;
		}
		if ( grab == eVertex )
			return;
		best = 5;
		for ( std::size_t i = 0; i < m_tc.size(); ++i ) {
			const QPointF a = toPx( m_tc[i] ), b = toPx( m_tc[( i + 1 ) % m_tc.size()] ), ab = b - a, ap = at - a;
			const double len2 = QPointF::dotProduct( ab, ab );
			const double t = len2 > 0 ? std::clamp( QPointF::dotProduct( ap, ab ) / len2, 0.0, 1.0 ) : 0;
			const QPointF d = a + ab * t - at;
			if ( const float dist = std::sqrt( d.x() * d.x() + d.y() * d.y() ); dist < best )
				best = dist, grab = eEdge, index = i;
		}
		if ( grab == eNone )
			grab = eInside;
	}
	std::vector<int> grabbed() const {
		return m_grab == eVertex ? std::vector<int>{ m_grabIndex } : std::vector<int>{ m_grabIndex, int( ( m_grabIndex + 1 ) % m_tc.size() ) };
	}
	// the pivot a corner or an edge scales about: the chosen pivot, unless it is the grabbed one; then the point farthest from it
	std::vector<int> scalePivot() const {
		const std::vector<int> mine = grabbed();
		if ( !m_pivot.empty() && m_pivot != mine )
			return m_pivot;
		const QPointF from = toPx( pivotTex( mine ) );
		int far = 0;
		double farD = -1;
		for ( std::size_t i = 0; i < m_tc.size(); ++i ) {
			const QPointF d = toPx( m_tc[i] ) - from;
			if ( const double d2 = d.x() * d.x() + d.y() * d.y(); d2 > farD )
				farD = d2, far = i;
		}
		return { far };
	}
	void setHoverCursor( Grab grab, int index ){
		if ( grab == eVertex )
			setCursor( Qt::SizeFDiagCursor );
		else if ( grab == eEdge ) {
			const QPointF d = toPx( m_tc[( index + 1 ) % m_tc.size()] ) - toPx( m_tc[index] );
			setCursor( std::fabs( d.x() ) > std::fabs( d.y() ) ? Qt::SizeVerCursor : Qt::SizeHorCursor );
		}
		else
			setCursor( grab == eInside ? Qt::SizeAllCursor : Qt::ArrowCursor );
	}
protected:
	void mousePressEvent( QMouseEvent* event ) override {
		if ( event->button() == Qt::RightButton && m_mode == eIdle && !m_tc.empty() ) { // right-drag: pan the view
			m_mode = ePan;
			m_dragFrom = event->position().toPoint();
			m_half = Vector2( ( m_view[1] - m_view[0] ) / 2, ( m_view[3] - m_view[2] ) / 2 );
			m_pressPivot = Vector2( m_view[0] + m_half.x(), m_view[2] + m_half.y() ); // the view's centre at the press
			setCursor( Qt::ClosedHandCursor );
			return;
		}
		if ( event->button() != Qt::LeftButton || m_texelsPerPixel[0] == 0 || m_tc.size() < 3 || m_mode != eIdle )
			return;
		m_dragFrom = event->position().toPoint();
		m_dragged = false;
		hitTest( event->position(), m_grab, m_grabIndex );
		m_uniform = event->modifiers().testFlag( Qt::ShiftModifier );
		if ( event->modifiers().testFlag( Qt::AltModifier ) && m_grab == eVertex ) { // pin: this corner moves, its two neighbours stay
			m_mode = ePin;
			const int n = m_tc.size();
			m_pins[0] = ( m_grabIndex + n - 1 ) % n, m_pins[1] = ( m_grabIndex + 1 ) % n;
			if ( m_pivot.size() == 1 && m_pivot[0] != m_grabIndex && m_pivot[0] != m_pins[1] ) // a chosen pivot corner stays instead of the first
				m_pins[0] = m_pivot[0];
			SurfaceInspector_uvPin( true, m_grabIndex, m_tc[m_grabIndex], m_pins, false );
		}
		else if ( event->modifiers().testFlag( Qt::ControlModifier ) ) {
			m_mode = eTurn;
			m_pressPivot = pivotTex( m_pivot );
			SurfaceInspector_uvEdit( true, 1, 1, 0, m_pivot, false, false );
		}
		else if ( m_grab == eVertex || m_grab == eEdge || m_uniform ) {
			m_mode = eScale;
			const std::vector<int> pivot = m_grab == eInside ? m_pivot : scalePivot();
			m_pressPivot = pivotTex( pivot );
			m_pressHandle = m_grab == eInside ? toTex( event->position() ) : pivotTex( grabbed() );
			SurfaceInspector_uvEdit( true, 1, 1, 0, pivot, false, false );
		}
		else {
			m_mode = eMove;
			SurfaceInspector_dragShift( true, 0, 0, false );
		}
	}
	void mouseMoveEvent( QMouseEvent* event ) override {
		const QPointF at = event->position();
		if ( m_mode == eIdle ) {
			Grab grab;
			int index;
			hitTest( at, grab, index );
			if ( grab != m_hover || index != m_hoverIndex ) {
				m_hover = grab, m_hoverIndex = index;
				setHoverCursor( grab, index );
				update();
			}
			return;
		}
		const QPoint delta = at.toPoint() - m_dragFrom;
		if ( m_mode == ePan ) { // the texture follows the mouse
			const Vector2 mid( m_pressPivot.x() - delta.x() * 2 * m_half.x() / std::max( width(), 1 ), m_pressPivot.y() - delta.y() * 2 * m_half.y() / std::max( height(), 1 ) );
			m_zoomed = true;
			m_offset = mid - m_centre;
			return update();
		}
		if ( !m_dragged && delta.manhattanLength() < 3 )
			return;
		m_dragged = true;
		if ( m_mode == ePin )
			return SurfaceInspector_uvPin( false, m_grabIndex, toTex( at ), m_pins, false );
		if ( m_mode == eMove ) // the face stays, the texture follows the mouse: its texcoords there go the other way
			return SurfaceInspector_dragShift( false, -delta.x() * m_texelsPerPixel[0], -delta.y() * m_texelsPerPixel[1], false );
		if ( m_mode == eTurn ) { // the turn around the pivot since the press, in degrees
			const QPointF c = toPx( m_pressPivot ), a = QPointF( m_dragFrom ) - c, b = at - c;
			return SurfaceInspector_uvEdit( false, 1, 1, float( radians_to_degrees( std::atan2( a.x() * b.y() - a.y() * b.x(), a.x() * b.x() + a.y() * b.y() ) ) ), {}, g_uvPreviewSnap, false );
		}
		// scale: the handle's texcoords go where the mouse is; the texture's scale goes the other way (more texture on the face: smaller)
		const Vector2 to = toTex( at ), from = m_pressHandle - m_pressPivot, now = to - m_pressPivot;
		const auto factor = []( float f ){ return std::max( f, 0.02f ); }; // no flip through the pivot
		float sx = 1, sy = 1;
		if ( m_grab == eInside ) // Shift+drag inside: up is bigger, doubling every 150 pixels
			sx = sy = std::exp2( delta.y() / 150.f );
		else if ( m_uniform || m_grab == eVertex ) {
			const QPointF f = toPx( m_pressHandle ) - toPx( m_pressPivot ), n = at - toPx( m_pressPivot );
			const double f2 = QPointF::dotProduct( f, f );
			if ( m_uniform && f2 > 1 )
				sx = sy = 1 / factor( QPointF::dotProduct( n, f ) / f2 );
			else {
				if ( std::fabs( from.x() ) > 1e-4f ) sx = 1 / factor( now.x() / from.x() );
				if ( std::fabs( from.y() ) > 1e-4f ) sy = 1 / factor( now.y() / from.y() );
			}
		}
		else { // an edge: across it only
			const QPointF e = toPx( m_tc[( m_grabIndex + 1 ) % m_tc.size()] ) - toPx( m_tc[m_grabIndex] );
			if ( std::fabs( e.x() ) > std::fabs( e.y() ) ) { if ( std::fabs( from.y() ) > 1e-4f ) sy = 1 / factor( now.y() / from.y() ); }
			else if ( std::fabs( from.x() ) > 1e-4f ) sx = 1 / factor( now.x() / from.x() );
		}
		SurfaceInspector_uvEdit( false, sx, sy, 0, {}, g_uvPreviewSnap, false );
	}
	void mouseReleaseEvent( QMouseEvent* event ) override {
		if ( event->button() == Qt::RightButton && m_mode == ePan ) {
			m_mode = eIdle;
			return setHoverCursor( m_hover, m_hoverIndex );
		}
		if ( event->button() != Qt::LeftButton || m_mode == eIdle || m_mode == ePan )
			return;
		if ( m_mode == eMove )
			SurfaceInspector_dragShift( false, 0, 0, true );
		else if ( m_mode == ePin )
			SurfaceInspector_uvPin( false, 0, {}, m_pins, true );
		else
			SurfaceInspector_uvEdit( false, 1, 1, 0, {}, false, true );
		if ( !m_dragged && m_mode != eTurn ) { // a click: a corner or an edge becomes the pivot, inside: the centre
			m_pivot = m_grab == eVertex || m_grab == eEdge ? grabbed() : std::vector<int>{};
		}
		m_mode = eIdle;
		update();
	}
	void mouseDoubleClickEvent( QMouseEvent* event ) override {
		Grab grab;
		int index;
		hitTest( event->position(), grab, index );
		if ( grab != eEdge && grab != eVertex ) { // inside or out: back to the whole face
			m_zoomed = false;
			return update();
		}
		if ( grab != eEdge || m_face == nullptr )
			return;
		// the edge in world units along the texture axes (texels times scale: the turn is in the face's plane, so unequal scales
		// would skew a texel angle); turn by its angle one way, keep whichever way left it level
		const auto edge = [this, index](){
			const Winding& w = m_face->getWinding();
			const auto& a = w[index].texcoord, & b = w[( index + 1 ) % w.numpoints].texcoord;
			TextureProjection p;
			m_face->GetTexdef( p );
			return Vector2( ( b[0] - a[0] ) * m_face->getShader().width() * p.m_texdef.scale[0], ( b[1] - a[1] ) * m_face->getShader().height() * p.m_texdef.scale[1] );
		};
		const Vector2 e = edge();
		const float angle = radians_to_degrees( std::atan2( e.y(), e.x() ) );
		const std::vector<int> pivot{ index, int( ( index + 1 ) % m_tc.size() ) };
		SurfaceInspector_uvEdit( true, 1, 1, 0, pivot, false, false );
		SurfaceInspector_uvEdit( false, 1, 1, angle, {}, false, false );
		if ( std::fabs( edge().y() ) > std::fabs( e.y() ) * 0.01f + 1e-3f )
			SurfaceInspector_uvEdit( false, 1, 1, -angle, {}, false, false );
		SurfaceInspector_uvEdit( false, 1, 1, 0, {}, false, true );
		m_pivot = pivot;
		m_mode = eIdle;
	}
	void wheelEvent( QWheelEvent* event ) override { // zoom about the point under the mouse
		event->accept();
		if ( m_tc.empty() || m_mode != eIdle )
			return;
		const Vector2 c = toTex( event->position() );
		const float f = std::pow( 1.0015f, -float( event->angleDelta().y() ) );
		const float halfU = std::clamp( ( m_view[1] - m_view[0] ) / 2 * f, 0.005f, 64.f ), halfV = halfU * ( m_view[3] - m_view[2] ) / ( m_view[1] - m_view[0] );
		const float k = halfU / ( ( m_view[1] - m_view[0] ) / 2 );
		const Vector2 mid( c.x() + ( ( m_view[0] + m_view[1] ) / 2 - c.x() ) * k, c.y() + ( ( m_view[2] + m_view[3] ) / 2 - c.y() ) * k );
		m_zoomed = true;
		m_half = Vector2( halfU, halfV );
		m_offset = mid - m_centre;
		update();
	}
	void leaveEvent( QEvent* ) override {
		m_hover = eNone, m_hoverIndex = -1;
		update();
	}
public:
	UVPreview(){
		setMouseTracking( true );
	}
	~UVPreview() override {
		delete m_fbo;
		glwidget_context_destroyed();
	}
protected:
	void initializeGL() override {
		glwidget_context_created( *this );
	}
	void resizeGL( int w, int h ) override {
		m_width = std::max( 1, int( w * devicePixelRatioF() ) );
		m_height = std::max( 1, int( h * devicePixelRatioF() ) );
		delete m_fbo;
		m_fbo = new FBO( m_width, m_height, false, 0 );
	}
	void paintGL() override {
		if ( !ScreenUpdates_Enabled() || !m_fbo->bind() )
			return;
		gl().glViewport( 0, 0, m_width, m_height );
		gl().glClearColor( 0.15f, 0.15f, 0.15f, 0 );
		gl().glClear( GL_COLOR_BUFFER_BIT );
		const Face* face = UVPreview_face();
		if ( face != m_face || ( face != nullptr && face->getWinding().numpoints != m_tc.size() ) )
			m_pivot.clear(), m_zoomed = false; // another face: the centre again, the whole face
		m_face = face;
		m_tc.clear();
		if ( face != nullptr ) {
			const Winding& winding = face->getWinding();
			for ( std::size_t i = 0; i < winding.numpoints; ++i )
				m_tc.emplace_back( winding[i].texcoord[0], winding[i].texcoord[1] );
			if ( m_mode != eScale && m_mode != eTurn && m_mode != ePin ) {
				Vector2 mins( 1e9f, 1e9f ), maxs( -1e9f, -1e9f );
				for ( const Vector2& t : m_tc )
					for ( int k = 0; k < 2; ++k ) {
						mins[k] = std::min( mins[k], t[k] );
						maxs[k] = std::max( maxs[k], t[k] );
					}
				// the face plus a margin, square texels: the shorter side grows
				Vector2 centre( ( mins[0] + maxs[0] ) / 2, ( mins[1] + maxs[1] ) / 2 );
				const float texAspect = float( face->getShader().width() ) / float( std::max<std::size_t>( face->getShader().height(), 1 ) );
				float halfU = std::max( ( maxs[0] - mins[0] ) * 0.6f, 0.05f ), halfV = std::max( ( maxs[1] - mins[1] ) * 0.6f, 0.05f );
				const float viewAspect = float( m_width ) / m_height;
				if ( halfU * texAspect / halfV < viewAspect )
					halfU = halfV * viewAspect / texAspect;
				else
					halfV = halfU * texAspect / viewAspect;
				m_centre = centre;
				if ( m_zoomed ) // its width kept, its height from the widget's shape: resizing never stretches it
					centre += m_offset, halfU = m_half.x(), halfV = halfU * texAspect / viewAspect, m_half.y() = halfV;
				m_view[0] = centre[0] - halfU, m_view[1] = centre[0] + halfU, m_view[2] = centre[1] - halfV, m_view[3] = centre[1] + halfV;
			}
			const float u0 = m_view[0], u1 = m_view[1], v0 = m_view[2], v1 = m_view[3];
			m_texelsPerPixel[0] = ( u1 - u0 ) * face->getShader().width() / std::max( width(), 1 );
			m_texelsPerPixel[1] = ( v1 - v0 ) * face->getShader().height() / std::max( height(), 1 );

			gl().glMatrixMode( GL_PROJECTION );
			gl().glLoadIdentity();
			gl().glOrtho( u0, u1, v1, v0, -1, 1 ); // v grows downward, as the texture's rows
			gl().glMatrixMode( GL_MODELVIEW );
			gl().glLoadIdentity();
			gl().glDisable( GL_DEPTH_TEST );
			gl().glDisable( GL_CULL_FACE );
			gl().glDisable( GL_LIGHTING );
			gl().glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );

			gl().glEnable( GL_TEXTURE_2D );
			gl().glBindTexture( GL_TEXTURE_2D, face->getShader().state()->getTexture().texture_number );
			gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT );
			gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT );
			gl().glColor4f( 1, 1, 1, 1 );
			gl().glBegin( GL_QUADS );
			gl().glTexCoord2f( u0, v0 ); gl().glVertex2f( u0, v0 );
			gl().glTexCoord2f( u1, v0 ); gl().glVertex2f( u1, v0 );
			gl().glTexCoord2f( u1, v1 ); gl().glVertex2f( u1, v1 );
			gl().glTexCoord2f( u0, v1 ); gl().glVertex2f( u0, v1 );
			gl().glEnd();
			gl().glDisable( GL_TEXTURE_2D );
			gl().glBindTexture( GL_TEXTURE_2D, 0 );

			gl().glEnable( GL_BLEND );
			gl().glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
			gl().glColor4f( 0, 0, 0, 0.35f ); // tile edges
			gl().glBegin( GL_LINES );
			for ( float u = std::floor( u0 ); u <= u1; ++u ) { gl().glVertex2f( u, v0 ); gl().glVertex2f( u, v1 ); }
			for ( float v = std::floor( v0 ); v <= v1; ++v ) { gl().glVertex2f( u0, v ); gl().glVertex2f( u1, v ); }
			gl().glEnd();
			if ( g_uvPreviewSnap ) { // the pins' snap grid: the shift step, when it divides a tile into a readable few
				const float du = g_si_globals.shift[0] / face->getShader().width(), dv = g_si_globals.shift[1] / face->getShader().height();
				if ( du > 0 && dv > 0 && ( u1 - u0 ) / du < 200 && ( v1 - v0 ) / dv < 200 ) {
					gl().glColor4f( 0, 0, 0, 0.15f );
					gl().glBegin( GL_LINES );
					for ( float u = std::floor( u0 / du ) * du; u <= u1; u += du ) { gl().glVertex2f( u, v0 ); gl().glVertex2f( u, v1 ); }
					for ( float v = std::floor( v0 / dv ) * dv; v <= v1; v += dv ) { gl().glVertex2f( u0, v ); gl().glVertex2f( u1, v ); }
					gl().glEnd();
				}
			}
			gl().glDisable( GL_BLEND );
			const float dpr = devicePixelRatioF();
			gl().glLineWidth( 2 * dpr );
			gl().glColor4f( 1, 0.8f, 0, 1 ); // the face
			gl().glBegin( GL_LINE_LOOP );
			for ( const Vector2& t : m_tc )
				gl().glVertex2f( t.x(), t.y() );
			gl().glEnd();
			const int active = m_mode == eIdle ? ( m_hover == eEdge ? m_hoverIndex : -1 ) : ( m_grab == eEdge ? m_grabIndex : -1 );
			const bool pivotEdge = m_pivot.size() == 2;
			for ( int i = 0; i < int( m_tc.size() ); ++i ) // the hovered or grabbed edge, and the pivot edge
				if ( i == active || ( pivotEdge && i == m_pivot[0] ) ) {
					gl().glLineWidth( 4 * dpr );
					gl().glColor4f( i == active ? 1.f : 0.2f, i == active ? 1.f : 0.9f, i == active ? 1.f : 1.f, 1 );
					gl().glBegin( GL_LINES );
					gl().glVertex2f( m_tc[i].x(), m_tc[i].y() );
					gl().glVertex2f( m_tc[( i + 1 ) % m_tc.size()].x(), m_tc[( i + 1 ) % m_tc.size()].y() );
					gl().glEnd();
				}
			gl().glPointSize( 7 * dpr ); // the corners: white, hovered/grabbed bigger, the pivot corner cyan
			gl().glBegin( GL_POINTS );
			const int hot = m_mode == eIdle ? ( m_hover == eVertex ? m_hoverIndex : -1 ) : ( m_grab == eVertex ? m_grabIndex : -1 );
			for ( int i = 0; i < int( m_tc.size() ); ++i )
				if ( i != hot ) {
					const bool isPivot = ( m_pivot.size() == 1 && m_pivot[0] == i ) || ( m_mode == ePin && ( m_pins[0] == i || m_pins[1] == i ) );
					gl().glColor4f( isPivot ? 0.2f : 1.f, isPivot ? 0.9f : 1.f, 1, 1 );
					gl().glVertex2f( m_tc[i].x(), m_tc[i].y() );
				}
			gl().glEnd();
			if ( hot >= 0 ) {
				gl().glPointSize( 11 * dpr );
				gl().glColor4f( 1, 0.3f, 0.2f, 1 );
				gl().glBegin( GL_POINTS );
				gl().glVertex2f( m_tc[hot].x(), m_tc[hot].y() );
				gl().glEnd();
			}
			{ // the pivot: a small cross
				const Vector2 p = pivotTex( m_pivot );
				const float du = 6 * ( u1 - u0 ) / std::max( width(), 1 ), dv = 6 * ( v1 - v0 ) / std::max( height(), 1 );
				gl().glLineWidth( 2 * dpr );
				gl().glColor4f( 0.2f, 0.9f, 1, 1 );
				gl().glBegin( GL_LINES );
				gl().glVertex2f( p.x() - du, p.y() ); gl().glVertex2f( p.x() + du, p.y() );
				gl().glVertex2f( p.x(), p.y() - dv ); gl().glVertex2f( p.x(), p.y() + dv );
				gl().glEnd();
			}
			gl().glPointSize( 1 );
			gl().glLineWidth( 1 );
			gl().glColor4f( 1, 1, 1, 1 );
		}
		m_fbo->blit();
		m_fbo->release();
	}
};


class Increment
{
	float& m_f;
public:
	QDoubleSpinBox* m_spin;
	QLineEdit* m_entry;
	Increment( float& f ) : m_f( f ), m_spin( 0 ), m_entry( 0 ){
	}
	void cancel(){
		entry_set_float( m_entry, m_f );
	}
	typedef MemberCaller<Increment, void(), &Increment::cancel> CancelCaller;
	void apply(){
		m_f = entry_get_float( m_entry );
		m_spin->setSingleStep( m_f );
	}
	typedef MemberCaller<Increment, void(), &Increment::apply> ApplyCaller;
};

void SurfaceInspector_GridChange();

class SurfaceInspector : public Dialog
{
	void BuildDialog() override;

	NonModalEntry *m_textureEntry;
	QLabel *m_materialInfo = nullptr; // Source: the material's shader and $surfaceprop
	UVPreview *m_uvPreview{};
	QLineEdit *m_uAxis{}, *m_vAxis{}; // the UV matrix (Valve220)

	IdleDraw m_idleDraw;

	QCheckBox* m_surfaceFlags[32];
	QCheckBox* m_contentFlags[32];

	NonModalEntry *m_valueEntry;
public:

// Dialog Data
	float m_fitHorizontal;
	float m_fitVertical;

	Increment m_hshiftIncrement;
	Increment m_vshiftIncrement;
	Increment m_hscaleIncrement;
	Increment m_vscaleIncrement;
	Increment m_rotateIncrement;
	Increment m_lightmapscaleIncrement;

	SurfaceInspector() :
		m_idleDraw( UpdateCaller( *this ) ),
		m_hshiftIncrement( g_si_globals.shift[0] ),
		m_vshiftIncrement( g_si_globals.shift[1] ),
		m_hscaleIncrement( g_si_globals.scale[0] ),
		m_vscaleIncrement( g_si_globals.scale[1] ),
		m_rotateIncrement( g_si_globals.rotate ),
		m_lightmapscaleIncrement( g_si_globals.lightmapscale ){
		m_fitVertical = 1;
		m_fitHorizontal = 1;
	}

	void constructWindow( QWidget* main_window ){
		Create( main_window );
		AddGridChangeCallback( FreeCaller<void(), SurfaceInspector_GridChange>() );
	}
	void destroyWindow(){
		Destroy();
	}
	bool visible() const {
		return GetWidget()->isVisible();
	}
	void queueDraw(){
		if ( visible() ) {
			m_idleDraw.queueDraw();
		}
	}

	void Update();
	typedef MemberCaller<SurfaceInspector, void(), &SurfaceInspector::Update> UpdateCaller;
	void ApplyShader();
	typedef MemberCaller<SurfaceInspector, void(), &SurfaceInspector::ApplyShader> ApplyShaderCaller;

//void ApplyTexdef();
//typedef MemberCaller<SurfaceInspector, void(), &SurfaceInspector::ApplyTexdef> ApplyTexdefCaller;
	void ApplyTexdef_HShift();
	typedef MemberCaller<SurfaceInspector, void(), &SurfaceInspector::ApplyTexdef_HShift> ApplyTexdef_HShiftCaller;
	void ApplyTexdef_VShift();
	typedef MemberCaller<SurfaceInspector, void(), &SurfaceInspector::ApplyTexdef_VShift> ApplyTexdef_VShiftCaller;
	void ApplyTexdef_HScale();
	typedef MemberCaller<SurfaceInspector, void(), &SurfaceInspector::ApplyTexdef_HScale> ApplyTexdef_HScaleCaller;
	void ApplyTexdef_VScale();
	typedef MemberCaller<SurfaceInspector, void(), &SurfaceInspector::ApplyTexdef_VScale> ApplyTexdef_VScaleCaller;
	void ApplyTexdef_Rotation();
	typedef MemberCaller<SurfaceInspector, void(), &SurfaceInspector::ApplyTexdef_Rotation> ApplyTexdef_RotationCaller;
	void ApplyTexdef_LightmapScale();
	typedef MemberCaller<SurfaceInspector, void(), &SurfaceInspector::ApplyTexdef_LightmapScale> ApplyTexdef_LightmapScaleCaller;

	void ApplyFlags();
	typedef MemberCaller<SurfaceInspector, void(), &SurfaceInspector::ApplyFlags> ApplyFlagsCaller;
};

namespace
{
SurfaceInspector* g_SurfaceInspector;

inline SurfaceInspector& getSurfaceInspector(){
	ASSERT_NOTNULL( g_SurfaceInspector );
	return *g_SurfaceInspector;
}
}

void SurfaceInspector_constructWindow( QWidget* main_window ){
	getSurfaceInspector().constructWindow( main_window );
}
void SurfaceInspector_destroyWindow(){
	getSurfaceInspector().destroyWindow();
}

void SurfaceInspector_queueDraw(){
	getSurfaceInspector().queueDraw();
}

namespace
{
CopiedString g_selectedShader;
TextureProjection g_selectedTexdef;
ContentsFlagsValue g_selectedFlags;
}

void SurfaceInspector_SetSelectedShader( const char* shader ){
	g_selectedShader = shader;
	SurfaceInspector_queueDraw();
}

void SurfaceInspector_SetSelectedTexdef( const TextureProjection& projection ){
	g_selectedTexdef = projection;
	SurfaceInspector_queueDraw();
}

void SurfaceInspector_SetSelectedFlags( const ContentsFlagsValue& flags ){
	g_selectedFlags = flags;
	SurfaceInspector_queueDraw();
}

static bool s_texture_selection_dirty = false;
static bool s_patch_mode = false;

void SurfaceInspector_updateSelection(){
	s_texture_selection_dirty = true;
	SurfaceInspector_queueDraw();
}

void SelectedFaces_copyTexture();
// as Q3Radiant: selecting a face (Ctrl / Shift+Ctrl click) makes its material and surface values the current ones
// (Textures panel, and what Shift+Ctrl+middle click paints); once per batch of selection changes
void SurfaceInspector_SelectionChanged( const Selectable& selectable ){
	SurfaceInspector_updateSelection();
	static bool queued = false;
	if ( selectable.isSelected() && !g_SelectedFaceInstances.empty() && !std::exchange( queued, true ) )
		QTimer::singleShot( 0, []{
			queued = false;
			SelectedFaces_copyTexture();
		} );
}

void SurfaceInspector_SetCurrent_FromSelected(){
	if ( s_texture_selection_dirty == true ) {
		s_texture_selection_dirty = false;
		if ( !g_SelectedFaceInstances.empty() ) {
			s_patch_mode = false;
			TextureProjection projection;
//This *may* be the point before it fucks up... Let's see!
//Yep, there was a call to removeScale in there...
			Scene_BrushGetTexdef_Component_Selected( GlobalSceneGraph(), projection );

			SurfaceInspector_SetSelectedTexdef( projection );

			CopiedString name;
			Scene_BrushGetShader_Component_Selected( GlobalSceneGraph(), name );
			if ( !name.empty() ) {
				SurfaceInspector_SetSelectedShader( name.c_str() );
			}

			ContentsFlagsValue flags;
			Scene_BrushGetFlags_Component_Selected( GlobalSceneGraph(), flags );
			SurfaceInspector_SetSelectedFlags( flags );
		}
		else
		{
			TextureProjection projection;
			CopiedString name;
			s_patch_mode = false;
			if( !Scene_BrushGetShaderTexdef_Selected( GlobalSceneGraph(), name, projection ) )
				if( Scene_PatchGetShaderTexdef_Selected( GlobalSceneGraph(), name, projection ) )
					s_patch_mode = true;
			SurfaceInspector_SetSelectedTexdef( projection );
			if ( !name.empty() ) {
				SurfaceInspector_SetSelectedShader( name.c_str() );
			}

			ContentsFlagsValue flags( 0, 0, 0, false );
			Scene_BrushGetFlags_Selected( GlobalSceneGraph(), flags );
			SurfaceInspector_SetSelectedFlags( flags );
		}
	}
}

const char* SurfaceInspector_GetSelectedShader(){
	SurfaceInspector_SetCurrent_FromSelected();
	return g_selectedShader.c_str();
}

const TextureProjection& SurfaceInspector_GetSelectedTexdef(){
	SurfaceInspector_SetCurrent_FromSelected();
	return g_selectedTexdef;
}

const ContentsFlagsValue& SurfaceInspector_GetSelectedFlags(){
	SurfaceInspector_SetCurrent_FromSelected();
	return g_selectedFlags;
}



/*
   ===================================================

   SURFACE INSPECTOR

   ===================================================
 */

si_globals_t g_si_globals;


// make the shift increments match the grid settings
// the objective being that the shift+arrows shortcuts move the texture by the corresponding grid size
// this depends on a scale value if you have selected a particular texture on which you want it to work:
// we move the textures in pixels, not world units. (i.e. increment values are in pixel)
// depending on the texture scale it doesn't take the same amount of pixels to move of GetGridSize()
// increment * scale = gridsize
// hscale and vscale are optional parameters, if they are zero they will be set to the default scale
// NOTE: the default scale depends if you are using BP mode or regular.
// For regular it's 0.5f (128 pixels cover 64 world units), for BP it's simply 1.0f
// see fenris #2810
void DoSnapTToGrid( float hscale, float vscale ){
	g_si_globals.shift[0] = float_to_integer( GetGridSize() / hscale );
	g_si_globals.shift[1] = float_to_integer( GetGridSize() / vscale );
	getSurfaceInspector().queueDraw();
}

void SurfaceInspector_GridChange(){
	if ( g_si_globals.m_bSnapTToGrid ) {
		DoSnapTToGrid( Texdef_getDefaultTextureScale(), Texdef_getDefaultTextureScale() );
	}
}

// make the shift increments match the grid settings
// the objective being that the shift+arrows shortcuts move the texture by the corresponding grid size
// this depends on the current texture scale used?
// we move the textures in pixels, not world units. (i.e. increment values are in pixel)
// depending on the texture scale it doesn't take the same amount of pixels to move of GetGridSize()
// increment * scale = gridsize
static void OnBtnMatchGrid(){
	const float hscale = getSurfaceInspector().m_hscaleIncrement.m_spin->value();
	const float vscale = getSurfaceInspector().m_vscaleIncrement.m_spin->value();

	if ( hscale == 0 || vscale == 0 ) {
		globalErrorStream() << "ERROR: unexpected scale == 0.0f\n";
		return;
	}

	DoSnapTToGrid( hscale, vscale );
}

// DoSurface will always try to show the surface inspector
// or update it because something new has been selected
// Shamus: It does get called when the SI is hidden, but not when you select something new. ;-)
void DoSurface(){
	getSurfaceInspector().Update();
	//getSurfaceInspector().importData(); //happens in .ShowDlg() anyway
	getSurfaceInspector().ShowDlg();
}

void SurfaceInspector_toggleShown(){
	if ( getSurfaceInspector().visible() ) {
		getSurfaceInspector().HideDlg();
	}
	else
	{
		DoSurface();
	}
}

#include "camwindow.h"

enum EProjectTexture
{
	eProjectAxial = 0,
	eProjectOrtho = 1,
	eProjectCam = 2,
	eProjectFace = 3,
};

void SurfaceInspector_ProjectTexture( EProjectTexture type, bool isGuiClick ){
	if ( g_bp_globals.m_texdefTypeId == TEXDEFTYPEID_QUAKE )
		globalWarningStream() << "function doesn't work for *brushes*, having Axial Projection type\n"; //works for patches

	texdef_t texdef;
	if( isGuiClick ){ //gui buttons
		getSurfaceInspector().exportData();
		texdef.shift[0] = getSurfaceInspector().m_hshiftIncrement.m_spin->value();
		texdef.shift[1] = getSurfaceInspector().m_vshiftIncrement.m_spin->value();
		texdef.scale[0] = getSurfaceInspector().m_hscaleIncrement.m_spin->value();
		texdef.scale[1] = getSurfaceInspector().m_vscaleIncrement.m_spin->value();
		texdef.rotate = getSurfaceInspector().m_rotateIncrement.m_spin->value();
		if ( string_equal( g_pGameDescription->getKeyValue( "no_lightmapscale" ), "0" ) ) {
			texdef.lightmapscale = getSurfaceInspector().m_lightmapscaleIncrement.m_spin->value();
		}
	}
	else{ //bind
		texdef.scale[0] = texdef.scale[1] = Texdef_getDefaultTextureScale();
	}

	const auto str = StringStream<32>( "textureProject", ( type == eProjectAxial? "Axial" : type == eProjectOrtho? "Ortho" : type == eProjectFace? "Face" : "Cam" ) );
	UndoableCommand undo( str );

	Vector3 direction;

	switch ( type )
	{
	case eProjectAxial:
		return Select_ProjectTexture( texdef, 0 );
	case eProjectFace:
		if ( GlobalSelectionSystem().Mode() != SelectionSystem::eComponent )
			Scene_BrushProjectTextureFace_Selected( GlobalSceneGraph(), texdef, false );
		return Scene_BrushProjectTextureFace_Selected( GlobalSceneGraph(), texdef, true );
	case eProjectOrtho:
		direction = g_vector3_axes[GlobalXYWnd_getCurrentViewType()];
		break;
	case eProjectCam:
		//direction = -g_pParentWnd->GetCamWnd()->getCamera().vpn;
		direction = -Camera_getViewVector( *g_pParentWnd->GetCamWnd() );
		break;
	}

	Select_ProjectTexture( texdef, &direction );
}

void SurfaceInspector_ProjectTexture_eProjectAxial(){
	SurfaceInspector_ProjectTexture( eProjectAxial, false );
}
void SurfaceInspector_ProjectTexture_eProjectOrtho(){
	SurfaceInspector_ProjectTexture( eProjectOrtho, false );
}
void SurfaceInspector_ProjectTexture_eProjectCam(){
	SurfaceInspector_ProjectTexture( eProjectCam, false );
}
void SurfaceInspector_ProjectTexture_eProjectFace(){
	SurfaceInspector_ProjectTexture( eProjectFace, false );
}

void SurfaceInspector_ResetTexture(){
	UndoableCommand undo( "textureReset/Cap" );
	TextureProjection projection;
	TexDef_Construct_Default( projection );

	Select_SetTexdef( projection, false, true );
	Scene_PatchCapTexture_Selected( GlobalSceneGraph() );
}

void SurfaceInspector_InvertTextureHorizontally(){
	UndoableCommand undo( "textureInvertHorizontally" );
	const float shift = -getSurfaceInspector().m_hshiftIncrement.m_spin->value();
	const float scale = -getSurfaceInspector().m_hscaleIncrement.m_spin->value();
	Select_SetTexdef( &shift, 0, &scale, 0, 0, 0 );
	Scene_PatchFlipTexture_Selected( GlobalSceneGraph(), 0 );
}
void SurfaceInspector_InvertTextureVertically(){
	UndoableCommand undo( "textureInvertVertically" );
	const float shift = -getSurfaceInspector().m_vshiftIncrement.m_spin->value();
	const float scale = -getSurfaceInspector().m_vscaleIncrement.m_spin->value();
	Select_SetTexdef( 0, &shift, 0, &scale, 0, 0 );
	Scene_PatchFlipTexture_Selected( GlobalSceneGraph(), 1 );
}


void SurfaceInspector_FitTexture(){
	auto keyboardModifiers = QGuiApplication::keyboardModifiers();
	if (keyboardModifiers & Qt::ShiftModifier) {
		UndoableCommand undo( "textureAutoFitHotSpot" );
		getSurfaceInspector().exportData();
		Select_FitTextureHotspot( keyboardModifiers & Qt::AltModifier );
	} else {
		UndoableCommand undo( "textureAutoFit" );
		getSurfaceInspector().exportData();
		Select_FitTexture( getSurfaceInspector().m_fitHorizontal, getSurfaceInspector().m_fitVertical );
	}
}

void SurfaceInspector_FaceFitWidth(){
	UndoableCommand undo( "textureAutoFitWidth" );
	getSurfaceInspector().exportData();
	Select_FitTexture( getSurfaceInspector().m_fitHorizontal, 0 );
}

void SurfaceInspector_FaceFitHeight(){
	UndoableCommand undo( "textureAutoFitHeight" );
	getSurfaceInspector().exportData();
	Select_FitTexture( 0, getSurfaceInspector().m_fitVertical );
}

void SurfaceInspector_FaceFitWidthOnly(){
	UndoableCommand undo( "textureAutoFitWidthOnly" );
	getSurfaceInspector().exportData();
	Select_FitTexture( getSurfaceInspector().m_fitHorizontal, 0, true );
}

void SurfaceInspector_FaceFitHeightOnly(){
	UndoableCommand undo( "textureAutoFitHeightOnly" );
	getSurfaceInspector().exportData();
	Select_FitTexture( 0, getSurfaceInspector().m_fitVertical, true );
}

class : public QObject
{
protected:
	bool eventFilter( QObject *obj, QEvent *event ) override {
		if( event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick ){
			auto *mouseEvent = static_cast<QMouseEvent *>( event );
			if( mouseEvent->button() == Qt::MouseButton::RightButton ){
				SurfaceInspector_FaceFitWidthOnly();
				return true;
			}
		}
		return QObject::eventFilter( obj, event ); // standard event processing
	}
}
OnBtnFaceFitWidthOnly;

class : public QObject
{
protected:
	bool eventFilter( QObject *obj, QEvent *event ) override {
		if( event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick ){
			auto *mouseEvent = static_cast<QMouseEvent *>( event );
			if( mouseEvent->button() == Qt::MouseButton::RightButton ){
				SurfaceInspector_FaceFitHeightOnly();
				return true;
			}
		}
		return QObject::eventFilter( obj, event ); // standard event processing
	}
}
OnBtnFaceFitHeightOnly;

static void OnBtnUnsetFlags(){
	UndoableCommand undo( "flagsUnSetSelected" );
	Select_SetFlags( ContentsFlagsValue( 0, 0, 0, false ) );
}


typedef const char* FlagName;

const FlagName surfaceflagNamesDefault[32] = {
	"surf1",
	"surf2",
	"surf3",
	"surf4",
	"surf5",
	"surf6",
	"surf7",
	"surf8",
	"surf9",
	"surf10",
	"surf11",
	"surf12",
	"surf13",
	"surf14",
	"surf15",
	"surf16",
	"surf17",
	"surf18",
	"surf19",
	"surf20",
	"surf21",
	"surf22",
	"surf23",
	"surf24",
	"surf25",
	"surf26",
	"surf27",
	"surf28",
	"surf29",
	"surf30",
	"surf31",
	"surf32"
};

const FlagName contentflagNamesDefault[32] = {
	"cont1",
	"cont2",
	"cont3",
	"cont4",
	"cont5",
	"cont6",
	"cont7",
	"cont8",
	"cont9",
	"cont10",
	"cont11",
	"cont12",
	"cont13",
	"cont14",
	"cont15",
	"cont16",
	"cont17",
	"cont18",
	"cont19",
	"cont20",
	"cont21",
	"cont22",
	"cont23",
	"cont24",
	"cont25",
	"cont26",
	"cont27",
	"cont28",
	"cont29",
	"cont30",
	"cont31",
	"cont32"
};

const char* getSurfaceFlagName( std::size_t bit ){
	const char* value = g_pGameDescription->getKeyValue( surfaceflagNamesDefault[bit] );
	if ( string_empty( value ) ) {
		return surfaceflagNamesDefault[bit];
	}
	return value;
}

const char* getContentFlagName( std::size_t bit ){
	const char* value = g_pGameDescription->getKeyValue( contentflagNamesDefault[bit] );
	if ( string_empty( value ) ) {
		return contentflagNamesDefault[bit];
	}
	return value;
}

class : public QObject
{
protected:
	bool eventFilter( QObject *obj, QEvent *event ) override {
		// QEvent::KeyPress & return true: override QDialog keyPressEvent also
		if( event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress ) {
			auto *keyEvent = static_cast<QKeyEvent *>( event );
			if( keyEvent->key() == Qt::Key_Return
			 || keyEvent->key() == Qt::Key_Enter
			 || keyEvent->key() == Qt::Key_Escape
			 || keyEvent->key() == Qt::Key_Tab
			 || ( ( keyEvent->modifiers() == Qt::KeyboardModifier::NoModifier
			     || keyEvent->modifiers() == Qt::KeyboardModifier::KeypadModifier ) // do not filter editor's shortcuts with modifiers
			  && ( keyEvent->key() == Qt::Key_Up
			    || keyEvent->key() == Qt::Key_Down
			    || keyEvent->key() == Qt::Key_PageUp
			    || keyEvent->key() == Qt::Key_PageDown ) )
			){
				if ( keyEvent->key() == Qt::Key_Escape && event->type() == QEvent::KeyPress )
					static_cast<QWidget*>( obj )->hide(); // Escape closes the inspector
				event->accept();
				return true;
			}
		}
		// clear focus widget while showing to keep global shortcuts working
#ifdef WIN32
		else if( event->type() == QEvent::Show ) {
#else
		else if( event->type() == QEvent::WindowActivate ) { // fixme hack hack: events order varies in OSes, QEvent::Show doesn't work in Linux
		// QEvent::WindowActivate seems preferable for usability, but allows QLineEdit content selection w/o focusing it in WIN32
#endif
			QTimer::singleShot( 0, [obj](){
				if( static_cast<QWidget*>( obj )->focusWidget() != nullptr )
					static_cast<QWidget*>( obj )->focusWidget()->clearFocus();
			} );
		}
		return QObject::eventFilter( obj, event ); // standard event processing
	}
}
g_pressedKeysFilter;

// =============================================================================
// SurfaceInspector class

void SurfaceInspector::BuildDialog(){
	GetWidget()->setWindowTitle( "Surface Inspector" );

	g_guiSettings.addWindow( GetWidget(), "SurfaceInspector/geometry", 99, 99 );

	GetWidget()->installEventFilter( &g_pressedKeysFilter );

//.	window_connect_focus_in_clear_focus_widget( window );

	{
		auto *split = new QSplitter( Qt::Horizontal );
		( new QHBoxLayout( GetWidget() ) )->addWidget( split );
		auto *left = new QWidget, *right = new QWidget;
		split->addWidget( left );
		split->addWidget( right );
		split->setStretchFactor( 0, 0 );
		split->setStretchFactor( 1, 1 );
		split->setChildrenCollapsible( false );
		g_guiSettings.addSplitter( split, "SurfaceInspector/split", { 360, 360 } );
		auto *vbox = new QVBoxLayout( left );
		vbox->setContentsMargins( 0, 0, 0, 0 );
		auto *previewBox = new QVBoxLayout( right );
		previewBox->setContentsMargins( 0, 0, 0, 0 );
		{
			auto *form = new QFormLayout;
			vbox->addLayout( form );
			{
				m_textureEntry = new NonModalEntry( ApplyShaderCaller( *this ), UpdateCaller( *this ) );
				GlobalTextureEntryCompletion::instance().connect( m_textureEntry );
				form->addRow( "Texture", m_textureEntry );
				form->addRow( "Material", m_materialInfo = new QLabel );
			}
			{
				m_uvPreview = new UVPreview;
				m_uvPreview->setMinimumSize( 240, 160 );
				previewBox->addWidget( m_uvPreview, 1 );
				m_uvPreview->setToolTip( "Drag inside: move the texture\nDrag a corner: scale it, the corner follows (Shift: both axes alike)\nDrag an edge: scale across it\n"
				                         "Shift+drag inside: scale (up: bigger)\nCmd/Ctrl+drag: turn it\nClick a corner or an edge: scale and turn about it (inside: the centre)\n"
				                         "Double-click an edge: turn the texture square to it\n"
				                         "Alt+drag a corner: pin it on the texture, its neighbours stay (a picked corner stays instead of one); skews if it must\n"
				                         "Wheel: zoom at the mouse; right-drag: pan; double-click inside: the whole face again" );
				auto *snap = new QCheckBox( "Snap the drag to the shift / rotate step" );
				snap->setChecked( g_uvPreviewSnap );
				QObject::connect( snap, &QCheckBox::toggled, []( bool on ){ g_uvPreviewSnap = on; } );
				previewBox->addWidget( snap );
				// the face's texture axes as the VMF has them (Valve220): set exactly, on every selected face
				if ( g_bp_globals.m_texdefTypeId == TEXDEFTYPEID_VALVE ) {
					m_uAxis = new QLineEdit;
					m_vAxis = new QLineEdit;
					const QString tip( "[x y z shift] scale, as the VMF's uaxis / vaxis.\nEnter: set it on the selected faces (Ctrl+Shift+click in the camera)" );
					m_uAxis->setToolTip( tip );
					m_vAxis->setToolTip( tip );
					const auto apply = [this](){
						float u[5], v[5];
						if ( std::sscanf( m_uAxis->text().toLatin1().constData(), " [ %f %f %f %f ] %f", &u[0], &u[1], &u[2], &u[3], &u[4] ) != 5
						  || std::sscanf( m_vAxis->text().toLatin1().constData(), " [ %f %f %f %f ] %f", &v[0], &v[1], &v[2], &v[3], &v[4] ) != 5
						  || u[4] == 0 || v[4] == 0 ) {
							globalWarningStream() << "UV matrix: write it as [x y z shift] scale, scale not 0\n";
							return Update();
						}
						if ( vector3_length( vector3_cross( Vector3( u[0], u[1], u[2] ), Vector3( v[0], v[1], v[2] ) ) ) < 1e-3f ) {
							globalWarningStream() << "UV matrix: the U and V axes are parallel (or zero): the texture would be a line\n";
							return Update();
						}
						// faces only: one matrix for every face of a whole brush would smear the texture on all but one
						if ( g_SelectedFaceInstances.empty() ) {
							globalWarningStream() << "UV matrix: select the faces it is for (Ctrl+Shift+click in the camera)\n";
							return Update();
						}
						UndoableCommand undo( "textureProjectionSetSelected -uvMatrix" );
						Scene_BrushSetUVMatrix_Selected( GlobalSceneGraph(), u, v, true );
					};
					QObject::connect( m_uAxis, &QLineEdit::returnPressed, apply );
					QObject::connect( m_vAxis, &QLineEdit::returnPressed, apply );
					form->addRow( "U axis", m_uAxis );
					form->addRow( "V axis", m_vAxis );
				}
			}
		}
		{
			auto *grid = new QGridLayout; // 5 x 5
			vbox->addLayout( grid );

			struct GridRowAdder
			{
				QGridLayout * const m_grid;
				const int m_colLabel;
				const int m_colField;
				int m_row = 0;
				void addRow( QWidget *label, QWidget *field ){
					m_grid->addWidget( label, m_row, m_colLabel );
					m_grid->addWidget( field, m_row, m_colField );
					++m_row;
				}
				void addRow( const char *label, QWidget *field ){
					addRow( new QLabel( label ), field );
				}
			};

			{
				GridRowAdder adder{ grid, 0, 2 };
				adder.m_grid->setColumnStretch( adder.m_colField, 1 );
				{
					auto *spin = new NonModalSpinner( -8192, 8192, 0, 2, 2 );
					spin->setCallbacks( ApplyTexdef_HShiftCaller( *this ), UpdateCaller( *this ) );
					m_hshiftIncrement.m_spin = spin;
					adder.addRow( new SpinBoxLabel( "Horizontal shift", spin ), spin );
				}
				{
					auto *spin = new NonModalSpinner( -8192, 8192, 0, 2, 2 );
					spin->setCallbacks( ApplyTexdef_VShiftCaller( *this ), UpdateCaller( *this ) );
					m_vshiftIncrement.m_spin = spin;
					adder.addRow( new SpinBoxLabel( "Vertical shift", spin ), spin );
				}
				{
					auto *spin = new NonModalSpinner( -8192, 8192, .5, 5, .5 );
					spin->setCallbacks( ApplyTexdef_HScaleCaller( *this ), UpdateCaller( *this ) );
					m_hscaleIncrement.m_spin = spin;
					adder.addRow( new SpinBoxLabel( "Horizontal stretch", spin ), spin );

					auto *b = new QToolButton;
					adder.m_grid->addWidget( b, adder.m_row - 1, adder.m_colLabel + 1 );
					b->setText( "-" );
					QObject::connect( b, &QAbstractButton::clicked, SurfaceInspector_InvertTextureHorizontally );
				}
				{
					auto *spin = new NonModalSpinner( -8192, 8192, .5, 5, .5 );
					spin->setCallbacks( ApplyTexdef_VScaleCaller( *this ), UpdateCaller( *this ) );
					m_vscaleIncrement.m_spin = spin;
					adder.addRow( new SpinBoxLabel( "Vertical stretch", spin ), spin );

					auto *b = new QToolButton;
					adder.m_grid->addWidget( b, adder.m_row - 1, adder.m_colLabel + 1 );
					b->setText( "-" );
					QObject::connect( b, &QAbstractButton::clicked, SurfaceInspector_InvertTextureVertically );
				}
				{
					auto *spin = new NonModalSpinner( -360, 360, 0, 2, 45, true );
					spin->setCallbacks( ApplyTexdef_RotationCaller( *this ), UpdateCaller( *this ) );
					m_rotateIncrement.m_spin = spin;
					adder.addRow( new SpinBoxLabel( "Rotate", spin ), spin );
				}
				if ( string_equal( g_pGameDescription->getKeyValue( "no_lightmapscale" ), "0" ) )
				{
					auto *spin = new NonModalSpinner( 1, 8192, 16, 0, 4 ); // world units per luxel: vbsp needs 1 or more
					spin->setCallbacks( ApplyTexdef_LightmapScaleCaller( *this ), UpdateCaller( *this ) );
					spin->setToolTip( "Lightmap grid: world units per lightmap pixel (luxel). Smaller is sharper shadows, bigger is cheaper. Default 16" );
					m_lightmapscaleIncrement.m_spin = spin;
					adder.addRow( new SpinBoxLabel( "Lightmap Scale", spin ), spin );
				}
			}
			{
				GridRowAdder adder{ grid, 3, 4 };
				{
					auto *entry = new NonModalEntry( Increment::ApplyCaller( m_hshiftIncrement ), Increment::CancelCaller( m_hshiftIncrement ) );
					m_hshiftIncrement.m_entry = entry;
					adder.addRow( "Step", entry );
				}
				{
					auto *entry = new NonModalEntry( Increment::ApplyCaller( m_vshiftIncrement ), Increment::CancelCaller( m_vshiftIncrement ) );
					m_vshiftIncrement.m_entry = entry;
					adder.addRow( "Step", entry );
				}
				{
					auto *entry = new NonModalEntry( Increment::ApplyCaller( m_hscaleIncrement ), Increment::CancelCaller( m_hscaleIncrement ) );
					m_hscaleIncrement.m_entry = entry;
					adder.addRow( "Step", entry );
				}
				{
					auto *entry = new NonModalEntry( Increment::ApplyCaller( m_vscaleIncrement ), Increment::CancelCaller( m_vscaleIncrement ) );
					m_vscaleIncrement.m_entry = entry;
					adder.addRow( "Step", entry );
				}
				{
					auto *entry = new NonModalEntry( Increment::ApplyCaller( m_rotateIncrement ), Increment::CancelCaller( m_rotateIncrement ) );
					m_rotateIncrement.m_entry = entry;
					adder.addRow( "Step", entry );
				}
				if ( string_equal( g_pGameDescription->getKeyValue( "no_lightmapscale" ), "0" ) )
				{
					auto *entry = new NonModalEntry( Increment::ApplyCaller( m_lightmapscaleIncrement ), Increment::CancelCaller( m_lightmapscaleIncrement ) );
					m_lightmapscaleIncrement.m_entry = entry;
					adder.addRow( "Step", entry );
				}
			}
		}
		{
			// match grid button
			auto *b = new QPushButton( "Match Grid" );
			b->setMinimumWidth( 10 );
			vbox->addWidget( b, 0, Qt::AlignmentFlag::AlignRight );
			QObject::connect( b, &QAbstractButton::clicked, OnBtnMatchGrid );
		}

		{
			auto *frame = new QGroupBox( "Texturing" );
			vbox->addWidget( frame );
			auto *grid = new QGridLayout( frame ); // 4 x 4
			{
				auto *b = new QPushButton( "Width" );
				b->setMinimumWidth( 10 );
				b->setToolTip( "Fit texture width, scale height\nRightClick: fit width, keep height" );
				grid->addWidget( b, 0, 2 );
				QObject::connect( b, &QAbstractButton::clicked, SurfaceInspector_FaceFitWidth );
				b->installEventFilter( &OnBtnFaceFitWidthOnly );
			}
			{
				auto *b = new QPushButton( "Height" );
				b->setMinimumWidth( 10 );
				b->setToolTip( "Fit texture height, scale width\nRightClick: fit height, keep width" );
				grid->addWidget( b, 0, 3 );
				QObject::connect( b, &QAbstractButton::clicked, SurfaceInspector_FaceFitHeight );
				b->installEventFilter( &OnBtnFaceFitHeightOnly );
			}
			{
				auto *b = new QPushButton( "Reset" );
				b->setMinimumWidth( 10 );
				grid->addWidget( b, 1, 0 );
				QObject::connect( b, &QAbstractButton::clicked, SurfaceInspector_ResetTexture );
			}
			{
				auto *b = new QPushButton( "Fit" );
				b->setMinimumWidth( 10 );
				grid->addWidget( b, 1, 1 );
				QObject::connect( b, &QAbstractButton::clicked, SurfaceInspector_FitTexture );
			}
			{
				auto *spin = new DoubleSpinBox( 0, 1 << 9, 1, 3, 1 );
				grid->addWidget( spin, 1, 2 );
				AddDialogData( *spin, m_fitHorizontal );
			}
			{
				auto *spin = new DoubleSpinBox( 0, 1 << 9, 1, 3, 1 );
				grid->addWidget( spin, 1, 3 );
				AddDialogData( *spin, m_fitVertical );
			}
			{
				grid->addWidget( new QLabel( "Project:" ), 2, 0 );
			}
			{
				auto *b = new QPushButton( "Axial" );
				b->setMinimumWidth( 10 );
				b->setToolTip( "Axial projection (along nearest axis)" );
				grid->addWidget( b, 2, 1 );
				QObject::connect( b, &QAbstractButton::clicked, [](){ SurfaceInspector_ProjectTexture( eProjectAxial, true ); } );
			}
			{
				auto *b = new QPushButton( "Ortho" );
				b->setMinimumWidth( 10 );
				b->setToolTip( "Project along active ortho view" );
				grid->addWidget( b, 2, 2 );
				QObject::connect( b, &QAbstractButton::clicked, [](){ SurfaceInspector_ProjectTexture( eProjectOrtho, true ); } );
			}
			{
				auto *b = new QPushButton( "Cam" );
				b->setMinimumWidth( 10 );
				b->setToolTip( "Project along camera view direction" );
				grid->addWidget( b, 2, 3 );
				QObject::connect( b, &QAbstractButton::clicked, [](){ SurfaceInspector_ProjectTexture( eProjectCam, true ); } );
			}
			{
				auto *b = new QPushButton( "Face" );
				b->setMinimumWidth( 10 );
				b->setToolTip( "Align to face: each face along its own normal, the texture flat on it (no skew on sloped faces)" );
				grid->addWidget( b, 3, 3 );
				QObject::connect( b, &QAbstractButton::clicked, [](){ SurfaceInspector_ProjectTexture( eProjectFace, true ); } );
			}
			{
				grid->addWidget( new QLabel( "Patch:" ), 3, 0 );
			}
			{
				auto *b = new QPushButton( "Natural" );
				b->setMinimumWidth( 10 );
				grid->addWidget( b, 3, 1 );
				QObject::connect( b, &QAbstractButton::clicked, Patch_NaturalTexture );
			}

			if ( string_equal( g_pGameDescription->getKeyValue( "no_patch_tesselation" ), "0" ) ){
				grid->addWidget( patch_tesselation_create(), 4, 1, 1, 3 ); // row 3 has the Face button
			}
		}
		if ( !string_empty( g_pGameDescription->getKeyValue( "si_flags" ) ) )
		{
			{
				auto *frame = new QGroupBox( "Surface Flags" );
				frame->setCheckable( true );
				frame->setChecked( false );
				vbox->addWidget( frame );

				auto *box = new QVBoxLayout( frame );
				box->setContentsMargins( 0, 0, 0, 0 );
				auto *container = new QWidget;
				box->addWidget( container );
				auto *grid = new QGridLayout( container );

				// QObject::connect( frame, &QGroupBox::clicked, container, &QWidget::setVisible );
				QObject::connect( frame, &QGroupBox::clicked, [container, wnd = GetWidget()]( bool checked ){
					container->setVisible( checked );
					QTimer::singleShot( 0, [wnd](){ wnd->adjustSize(); wnd->resize( 99, 99 ); } );
				} );
				container->setVisible( false );
				{
					QCheckBox** p = m_surfaceFlags;

					for ( int c = 0; c != 4; ++c )
					{
						for ( int r = 0; r != 8; ++r )
						{
							auto *check = new QCheckBox( getSurfaceFlagName( c * 8 + r ) );
							grid->addWidget( check, r, c );
							*p++ = check;
							QObject::connect( check, &QAbstractButton::clicked, ApplyFlagsCaller( *this ) );
						}
					}
				}
			}
			{
				auto *frame = new QGroupBox( "Content Flags" );
				frame->setCheckable( true );
				frame->setChecked( false );
				vbox->addWidget( frame );

				auto *box = new QVBoxLayout( frame );
				box->setContentsMargins( 0, 0, 0, 0 );
				auto *container = new QWidget;
				box->addWidget( container );
				auto *grid = new QGridLayout( container );

				QObject::connect( frame, &QGroupBox::clicked, [container, wnd = GetWidget()]( bool checked ){
					container->setVisible( checked );
					QTimer::singleShot( 0, [wnd](){ wnd->adjustSize(); wnd->resize( 99, 99 ); } );
				} );
				container->setVisible( false );
				{
					QCheckBox** p = m_contentFlags;

					for ( int c = 0; c != 4; ++c )
					{
						for ( int r = 0; r != 8; ++r )
						{
							auto *check = new QCheckBox( getContentFlagName( c * 8 + r ) );
							grid->addWidget( check, r, c );
							*p++ = check;
							QObject::connect( check, &QAbstractButton::clicked, ApplyFlagsCaller( *this ) );
						}
					}
					// not allowed to modify detail flag using Surface Inspector
					m_contentFlags[BRUSH_DETAIL_FLAG]->setEnabled( false );
				}
			}
			{
				auto *frame = new QGroupBox( "Value" );
				vbox->addWidget( frame );
				{
					{
						m_valueEntry = new NonModalEntry( ApplyFlagsCaller( *this ), UpdateCaller( *this ) );
					}
					{
						auto *b = new QPushButton( "Unset" );
						b->setToolTip( "Unset flags" );
						QObject::connect( b, &QAbstractButton::clicked, OnBtnUnsetFlags );

						auto *form = new QFormLayout( frame );
						form->addRow( m_valueEntry, b );
					}
				}
			}
		}
		vbox->addStretch( 1 );
		left->setMinimumWidth( left->sizeHint().width() ); // the controls never squeezed: the preview gives way
	}
}

/*
   ==============
   Update

   Set the fields to the current texdef (i.e. map/texdef -> dialog widgets)
   if faces selected (instead of brushes) -> will read this face texdef, else current texdef
   if only patches selected, will read the patch texdef
   ===============
 */

void SurfaceInspector::Update(){
	const char * name = SurfaceInspector_GetSelectedShader();
	if ( m_uvPreview != nullptr )
		m_uvPreview->update();

	if ( shader_is_texture( name ) ) {
		m_textureEntry->setText( shader_get_textureName( name ) );
	}
	else
	{
		m_textureEntry->clear();
	}
	if ( m_materialInfo != nullptr ) {
		IShader* shader = GlobalShaderSystem().getShaderForName( name );
		const char* surface = shader->getMaterialInfo( "$surfaceprop" );
		m_materialInfo->setText( QString( shader->getMaterialInfo( "shader" ) ) + ( string_empty( surface ) ? "" : QString( "  ·  surface: " ) + surface ) );
		shader->DecRef();
	}

	if ( m_uAxis != nullptr && !s_patch_mode ) {
		const TextureProjection& p = SurfaceInspector_GetSelectedTexdef();
		const auto axis = []( const Vector3& a, float shift, float scale ){
			const auto n = []( float x ){ return QString::number( std::fabs( x ) < 1e-5f ? 0.f : x, 'g', 6 ); }; // no 1e-07 noise
			return QString( "[%1 %2 %3 %4] %5" ).arg( n( a.x() ), n( a.y() ), n( a.z() ), n( shift ), n( scale ) );
		};
		if ( !m_uAxis->hasFocus() )
			m_uAxis->setText( axis( p.m_basis_s, p.m_texdef.shift[0], p.m_texdef.scale[0] ) );
		if ( !m_vAxis->hasFocus() )
			m_vAxis->setText( axis( p.m_basis_t, p.m_texdef.shift[1], p.m_texdef.scale[1] ) );
	}

	texdef_t shiftScaleRotate;
	if( s_patch_mode )
		ShiftScaleRotate_fromPatch( shiftScaleRotate, SurfaceInspector_GetSelectedTexdef() );
	else
		ShiftScaleRotate_fromFace( shiftScaleRotate, SurfaceInspector_GetSelectedTexdef() );

	{
		m_hshiftIncrement.m_spin->setValue( shiftScaleRotate.shift[0] );
		m_hshiftIncrement.m_spin->setSingleStep( g_si_globals.shift[0] );
		entry_set_float( m_hshiftIncrement.m_entry, g_si_globals.shift[0] );
	}

	{
		m_vshiftIncrement.m_spin->setValue( shiftScaleRotate.shift[1] );
		m_vshiftIncrement.m_spin->setSingleStep( g_si_globals.shift[1] );
		entry_set_float( m_vshiftIncrement.m_entry, g_si_globals.shift[1] );
	}

	{
		m_hscaleIncrement.m_spin->setValue( shiftScaleRotate.scale[0] );
		m_hscaleIncrement.m_spin->setSingleStep( g_si_globals.scale[0] );
		entry_set_float( m_hscaleIncrement.m_entry, g_si_globals.scale[0] );
	}

	{
		m_vscaleIncrement.m_spin->setValue( shiftScaleRotate.scale[1] );
		m_vscaleIncrement.m_spin->setSingleStep( g_si_globals.scale[1] );
		entry_set_float( m_vscaleIncrement.m_entry, g_si_globals.scale[1] );
	}

	{
		m_rotateIncrement.m_spin->setValue( shiftScaleRotate.rotate );
		m_rotateIncrement.m_spin->setSingleStep( g_si_globals.rotate );
		entry_set_float( m_rotateIncrement.m_entry, g_si_globals.rotate );
	}

	if ( string_equal( g_pGameDescription->getKeyValue( "no_lightmapscale" ), "0" ) )
	{
		m_lightmapscaleIncrement.m_spin->setValue( shiftScaleRotate.lightmapscale );
		m_lightmapscaleIncrement.m_spin->setSingleStep( g_si_globals.lightmapscale );
		entry_set_float( m_lightmapscaleIncrement.m_entry, g_si_globals.lightmapscale );
	}

	patch_tesselation_update();

	if ( !string_empty( g_pGameDescription->getKeyValue( "si_flags" ) ) ) {
		ContentsFlagsValue flags( SurfaceInspector_GetSelectedFlags() );

		entry_set_int( m_valueEntry, flags.m_value );

		for ( QCheckBox** p = m_surfaceFlags; p != m_surfaceFlags + 32; ++p )
		{
			( *p )->setChecked( flags.m_surfaceFlags & ( 1 << ( p - m_surfaceFlags ) ) );
		}

		for ( QCheckBox** p = m_contentFlags; p != m_contentFlags + 32; ++p )
		{
			( *p )->setChecked( flags.m_contentFlags & ( 1 << ( p - m_contentFlags ) ) );
		}
	}
}

/*
   ==============
   Apply

   Reads the fields to get the current texdef (i.e. widgets -> MAP)
   in brush primitive mode, grab the fake shift scale rot and compute a new texture matrix
   ===============
 */
void SurfaceInspector::ApplyShader(){
	const auto name = StringStream<64>( GlobalTexturePrefix_get(), PathCleaned( m_textureEntry->text().toLatin1().constData() ) );

	// TTimo: detect and refuse invalid texture names (at least the ones with spaces)
	if ( !texdef_name_valid( name ) ) {
		globalErrorStream() << "invalid texture name " << SingleQuoted( name ) << '\n';
		SurfaceInspector_queueDraw();
		return;
	}

	UndoableCommand undo( "textureNameSetSelected" );
	Select_SetShader( name );
}
#if 0
void SurfaceInspector::ApplyTexdef(){
	texdef_t shiftScaleRotate;

	shiftScaleRotate.shift[0] = m_hshiftIncrement.m_spin->value();
	shiftScaleRotate.shift[1] = m_vshiftIncrement.m_spin->value();
	shiftScaleRotate.scale[0] = m_hscaleIncrement.m_spin->value();
	shiftScaleRotate.scale[1] = m_vscaleIncrement.m_spin->value();
	shiftScaleRotate.rotate = m_rotateIncrement.m_spin->value();

	TextureProjection projection;
	ShiftScaleRotate_toFace( shiftScaleRotate, projection );

	UndoableCommand undo( "textureProjectionSetSelected" );
	Select_SetTexdef( projection );
}
#endif
// the UV preview's drag: shifts from where it started, as the shift fields would, one undo step
void SurfaceInspector_dragShift( bool start, float du, float dv, bool end ){
	static std::unique_ptr<UndoableCommand> undo;
	static float from[2];
	SurfaceInspector& inspector = getSurfaceInspector();
	if ( start ) {
		from[0] = inspector.m_hshiftIncrement.m_spin->value();
		from[1] = inspector.m_vshiftIncrement.m_spin->value();
		undo = std::make_unique<UndoableCommand>( "textureProjectionSetSelected -shiftDrag" );
		return;
	}
	if ( end ) {
		undo.reset();
		return;
	}
	if ( !undo )
		return;
	float h = from[0] + du, v = from[1] + dv;
	if ( g_uvPreviewSnap ) {
		if ( g_si_globals.shift[0] > 0 )
			h = std::round( h / g_si_globals.shift[0] ) * g_si_globals.shift[0];
		if ( g_si_globals.shift[1] > 0 )
			v = std::round( v / g_si_globals.shift[1] ) * g_si_globals.shift[1];
	}
	Select_SetTexdef( &h, &v, 0, 0, 0, 0 );
	Patch_SetTexdef( &h, &v, 0, 0, 0, 0 );
	SurfaceInspector_queueDraw();
}

// the UV preview's Alt+corner drag: three corners' texcoords (the dragged one at the mouse, two pinned where they were) give the
// face's texture axes exactly: texel = dot( P, A ) + shift on the face's plane, A in the plane; then A = axis / scale.
// Only the preview's face: other selected faces would need their own three corners
void SurfaceInspector_uvPin( bool start, int corner, const Vector2& to, const int pins[2], bool end ){
	static std::unique_ptr<UndoableCommand> undo;
	static Vector2 pinned[2];
	Face* face = UVPreview_face();
	if ( start ) {
		undo.reset();
		if ( face == nullptr || g_bp_globals.m_texdefTypeId != TEXDEFTYPEID_VALVE )
			return globalWarningStream() << "UV pin: a brush face, Valve 220 texturing\n", void();
		const Winding& w = face->getWinding();
		for ( int k = 0; k < 2; ++k )
			pinned[k] = Vector2( w[pins[k]].texcoord[0], w[pins[k]].texcoord[1] );
		undo = std::make_unique<UndoableCommand>( "textureProjectionSetSelected -uvPin" );
		return;
	}
	if ( end ) {
		undo.reset();
		return;
	}
	if ( !undo || face == nullptr )
		return;
	const Winding& w = face->getWinding();
	const float W = face->getShader().width(), H = face->getShader().height();
	Vector2 target = to;
	if ( g_uvPreviewSnap ) { // the corner on the shift step's grid, in texels
		if ( g_si_globals.shift[0] > 0 ) target.x() = std::round( target.x() * W / g_si_globals.shift[0] ) * g_si_globals.shift[0] / W;
		if ( g_si_globals.shift[1] > 0 ) target.y() = std::round( target.y() * H / g_si_globals.shift[1] ) * g_si_globals.shift[1] / H;
	}
	const Vector3 n = face->plane3().normal();
	Vector3 e1 = vector3_normalised( vector3_cross( n, std::fabs( n.z() ) < 0.9f ? Vector3( 0, 0, 1 ) : Vector3( 1, 0, 0 ) ) );
	const Vector3 e2 = vector3_cross( n, e1 );
	const Vector3 P[3] = { w[corner].vertex, w[pins[0]].vertex, w[pins[1]].vertex };
	const Vector2 T[3] = { target, pinned[0], pinned[1] };
	// [x y 1] [a b c]^T = texel, three rows: Cramer
	double m[3][3];
	for ( int i = 0; i < 3; ++i )
		m[i][0] = vector3_dot( P[i], e1 ), m[i][1] = vector3_dot( P[i], e2 ), m[i][2] = 1;
	const auto det3 = []( const double a[3][3] ){
		return a[0][0] * ( a[1][1] * a[2][2] - a[1][2] * a[2][1] ) - a[0][1] * ( a[1][0] * a[2][2] - a[1][2] * a[2][0] ) + a[0][2] * ( a[1][0] * a[2][1] - a[1][1] * a[2][0] );
	};
	const double d = det3( m );
	if ( std::fabs( d ) < 1e-6 )
		return; // the three corners on a line
	double abc[2][3];
	for ( int axis = 0; axis < 2; ++axis )
		for ( int col = 0; col < 3; ++col ) {
			double mm[3][3];
			for ( int i = 0; i < 3; ++i )
				for ( int j = 0; j < 3; ++j )
					mm[i][j] = j == col ? T[i][axis] * ( axis == 0 ? W : H ) : m[i][j];
			abc[axis][col] = det3( mm ) / d;
		}
	TextureProjection p;
	face->GetTexdef( p );
	Vector3* basis[2] = { &p.m_basis_s, &p.m_basis_t };
	for ( int axis = 0; axis < 2; ++axis ) {
		const Vector3 A = e1 * float( abc[axis][0] ) + e2 * float( abc[axis][1] );
		const float len = vector3_length( A );
		if ( len < 1e-6f )
			return; // the face squashed to a line on the texture
		*basis[axis] = A / len;
		p.m_texdef.scale[axis] = 1 / len;
		p.m_texdef.shift[axis] = float( abc[axis][2] ); // texcoord = ( dot( P, axis ) / scale + shift ) / size, both axes (Texdef_basisForNormal)
	}
	p.m_texdef.rotate = 0; // the axes say it all
	face->SetTexdef( p );
	SurfaceInspector_queueDraw();
}

// the UV preview's corner, edge and turn drags: scale and rotation from the press's, then the shift so the pivot stays where it was.
// ponytail: the pivot is the preview face's; other selected faces get the same values, so theirs may move; patches are left alone
void SurfaceInspector_uvEdit( bool start, float sx, float sy, float dRotate, const std::vector<int>& pivot, bool snap, bool end ){
	static std::unique_ptr<UndoableCommand> undo;
	static float scale0[2], rotate0;
	static std::vector<int> pivotAt;
	static Vector2 target;
	const Face* face = UVPreview_face();
	const auto pivotTex = [&face](){
		const Winding& w = face->getWinding();
		Vector2 sum( 0, 0 );
		const std::size_t n = pivotAt.empty() ? w.numpoints : pivotAt.size();
		for ( std::size_t i = 0; i < n; ++i ) {
			const auto& t = w[pivotAt.empty() ? i : std::min<std::size_t>( pivotAt[i], w.numpoints - 1 )].texcoord;
			sum += Vector2( t[0], t[1] );
		}
		return sum / float( n );
	};
	if ( start ) {
		undo.reset();
		if ( face == nullptr )
			return;
		TextureProjection p;
		face->GetTexdef( p );
		scale0[0] = p.m_texdef.scale[0], scale0[1] = p.m_texdef.scale[1], rotate0 = p.m_texdef.rotate;
		pivotAt = pivot;
		target = pivotTex();
		undo = std::make_unique<UndoableCommand>( "textureProjectionSetSelected -uvEdit" );
		return;
	}
	if ( end ) {
		undo.reset();
		return;
	}
	if ( !undo || face == nullptr )
		return;
	// snap: what changed lands on round values: scales on 1/16 (1/256 below that), the turn on the rotate step (or 15 degrees),
	// and the pivot's shift on whole texels; what didn't change is left as it was
	const auto roundScale = [snap]( float x ){
		if ( !snap )
			return std::round( x * 10000 ) / 10000;
		const float r = std::round( x * 16 ) / 16;
		return r != 0 ? r : std::round( x * 256 ) / 256;
	};
	float h = sx != 1 ? roundScale( scale0[0] * sx ) : scale0[0], v = sy != 1 ? roundScale( scale0[1] * sy ) : scale0[1], r = rotate0 + dRotate;
	if ( h == 0 || v == 0 )
		return;
	if ( snap && dRotate != 0 ) {
		const float step = g_si_globals.rotate > 0 ? g_si_globals.rotate : 15;
		r = std::round( r / step ) * step;
	}
	r = std::fmod( r + 360, 360 );
	Select_SetTexdef( 0, 0, &h, &v, &r, 0 );
	// back to the pivot: texcoord = ... + shift / size
	const Vector2 now = pivotTex();
	TextureProjection p;
	face->GetTexdef( p );
	float su = p.m_texdef.shift[0] + ( target.x() - now.x() ) * face->getShader().width();
	float sv = p.m_texdef.shift[1] + ( target.y() - now.y() ) * face->getShader().height();
	if ( snap )
		su = std::round( su ), sv = std::round( sv );
	Select_SetTexdef( &su, &sv, 0, 0, 0, 0 );
	SurfaceInspector_queueDraw();
}

void SurfaceInspector::ApplyTexdef_HShift(){
	const float value = m_hshiftIncrement.m_spin->value();
	const auto command = StringStream<64>( "textureProjectionSetSelected -hShift ", value );
	UndoableCommand undo( command );
	Select_SetTexdef( &value, 0, 0, 0, 0, 0 );
	Patch_SetTexdef( &value, 0, 0, 0, 0, 0 );
}

void SurfaceInspector::ApplyTexdef_VShift(){
	const float value = m_vshiftIncrement.m_spin->value();
	const auto command = StringStream<64>( "textureProjectionSetSelected -vShift ", value );
	UndoableCommand undo( command );
	Select_SetTexdef( 0, &value, 0, 0, 0, 0 );
	Patch_SetTexdef( 0, &value, 0, 0, 0, 0 );
}

void SurfaceInspector::ApplyTexdef_HScale(){
	const float value = m_hscaleIncrement.m_spin->value();
	const auto command = StringStream<64>( "textureProjectionSetSelected -hScale ", value );
	UndoableCommand undo( command );
	Select_SetTexdef( 0, 0, &value, 0, 0, 0 );
	Patch_SetTexdef( 0, 0, &value, 0, 0, 0 );
}

void SurfaceInspector::ApplyTexdef_VScale(){
	const float value = m_vscaleIncrement.m_spin->value();
	const auto command = StringStream<64>( "textureProjectionSetSelected -vScale ", value );
	UndoableCommand undo( command );
	Select_SetTexdef( 0, 0, 0, &value, 0, 0 );
	Patch_SetTexdef( 0, 0, 0, &value, 0, 0 );
}

void SurfaceInspector::ApplyTexdef_Rotation(){
	const float value = m_rotateIncrement.m_spin->value();
	const auto command = StringStream<64>( "textureProjectionSetSelected -rotation ", float_to_integer( value * 100.f ) / 100.f );
	UndoableCommand undo( command );
	Select_SetTexdef( 0, 0, 0, 0, &value, 0 );
	Patch_SetTexdef( 0, 0, 0, 0, &value, 0 );
}

void SurfaceInspector::ApplyTexdef_LightmapScale(){
	const float value = m_lightmapscaleIncrement.m_spin->value();
	const auto command = StringStream<64>( "textureProjectionSetSelected -lightmapscale ", value );
	UndoableCommand undo( command );
	Select_SetTexdef( 0, 0, 0, 0, 0, &value );
	Patch_SetTexdef( 0, 0, 0, 0, 0, &value );
}

void SurfaceInspector::ApplyFlags(){
	unsigned int surfaceflags = 0;
	for ( QCheckBox** p = m_surfaceFlags; p != m_surfaceFlags + 32; ++p )
	{
		if ( ( *p )->isChecked() ) {
			surfaceflags |= ( 1 << ( p - m_surfaceFlags ) );
		}
	}

	unsigned int contentflags = 0;
	for ( QCheckBox** p = m_contentFlags; p != m_contentFlags + 32; ++p )
	{
		if ( ( *p )->isChecked() ) {
			contentflags |= ( 1 << ( p - m_contentFlags ) );
		}
	}

	int value = entry_get_int( m_valueEntry );

	UndoableCommand undo( "flagsSetSelected" );
	Select_SetFlags( ContentsFlagsValue( surfaceflags, contentflags, value, true ) );
}



enum EPasteMode{
	ePasteNone,
	ePasteValues,
	ePasteSeamless,
	ePasteProject,
};

// as Q3Radiant: Ctrl+Shift+middle click puts the copied (middle click) face's material and its surface values on the face
EPasteMode pastemode_for_modifiers( bool shift, bool ctrl ){
	if( shift )
		return ctrl? ePasteValues : ePasteProject;
	else if( ctrl )
		return ePasteSeamless;
	return ePasteNone;
}
bool pastemode_if_setShader( EPasteMode mode, bool alt ){
	return ( mode == ePasteNone ) || !alt;
}


class PatchData
{
	size_t m_width = 0;
	size_t m_height = 0;
	typedef Array<PatchControl> PatchControlArray;
	PatchControlArray m_ctrl;
public:
	void copy( const Patch& patch ){
		m_width = patch.getWidth();
		m_height = patch.getHeight();
		m_ctrl = patch.getControlPoints();
	}
	size_t getWidth() const {
		return m_width;
	}
	size_t getHeight() const {
		return m_height;
	}
	const PatchControl& ctrlAt( size_t row, size_t col ) const {
		return m_ctrl[row * m_width + col];
	}
	const PatchControl *data() const {
		return m_ctrl.data();
	}
};

class FaceTexture
{
public:
	TextureProjection m_projection; //BP part is removeScale()'d
	ContentsFlagsValue m_flags;

	Plane3 m_plane;
	Winding m_winding;
	std::size_t m_width;
	std::size_t m_height;

	PatchData m_patch;

	float m_light;
	Vector3 m_colour;

	enum ePasteSource{
		eBrush,
		ePatch
	} m_pasteSource;

	FaceTexture() : m_plane( 0, 0, 1, 0 ), m_width( 64 ), m_height( 64 ), m_light( 300 ), m_colour( 1, 1, 1 ), m_pasteSource( eBrush ) {
		m_projection.m_basis_s = Vector3( 0.7071067811865, 0.7071067811865, 0 );
		m_projection.m_basis_t = Vector3( -0.4082482904639, 0.4082482904639, -0.4082482904639 * 2.0 );
	}
};

FaceTexture g_faceTextureClipboard;

void FaceTextureClipboard_setDefault(){
	g_faceTextureClipboard.m_flags = ContentsFlagsValue( 0, 0, 0, false );
	g_faceTextureClipboard.m_projection.m_texdef = texdef_t();
	g_faceTextureClipboard.m_projection.m_brushprimit_texdef = brushprimit_texdef_t();
	TexDef_Construct_Default( g_faceTextureClipboard.m_projection );
}

void TextureClipboard_textureSelected( const char* shader ){
	FaceTextureClipboard_setDefault();
}


class PatchEdgeIter
{
public:
	enum Type
	{
		eRowForward, // iterate inside a row
		eRowBack,
		eColForward, // iterate inside a column
		eColBack
	};
private:
	const PatchControl* const m_ctrl;
	const int m_width;
	const int m_height;
	const Type m_type;
	int m_row;
	int m_col;
	const PatchControl& ctrlAt( size_t row, size_t col ) const {
		return m_ctrl[row * m_width + col];
	}
public:
	PatchEdgeIter( const PatchData& patch, Type type, int rowOrCol ) :
		m_ctrl( patch.data() ),
		m_width( patch.getWidth() ),
		m_height( patch.getHeight() ),
		m_type( type ),
		m_row( type == eColForward? 0 : type == eColBack? patch.getHeight() - 1 : rowOrCol ),
		m_col( type == eRowForward? 0 : type == eRowBack? patch.getWidth() - 1 : rowOrCol ) {
	}
	PatchEdgeIter( const PatchEdgeIter& other ) = default;
	PatchEdgeIter( const PatchEdgeIter& other, Type type ) :
		m_ctrl( other.m_ctrl ),
		m_width( other.m_width ),
		m_height( other.m_height ),
		m_type( type ),
		m_row( other.m_row ),
		m_col( other.m_col ) {
	}
	const PatchControl& operator*() const {
		return ctrlAt( m_row, m_col );
	}
	operator bool() const {
		return m_row >= 0 && m_row < m_height && m_col >= 0 && m_col < m_width;
	}
	void operator++(){
		operator+=( 1 );
	}
	void operator+=( size_t inc ){
		switch ( m_type )
		{
		case eRowForward:
			m_col += inc;
			break;
		case eRowBack:
			m_col -= inc;
			break;
		case eColForward:
			m_row += inc;
			break;
		case eColBack:
			m_row -= inc;
			break;
		}
	}
	PatchEdgeIter operator+( size_t inc ) const {
		PatchEdgeIter it( *this );
		it += inc;
		return it;
	}
	PatchEdgeIter getCrossIter() const {
		switch ( m_type )
		{
		case eRowForward:
			return PatchEdgeIter( *this, eColBack );
		case eRowBack:
			return PatchEdgeIter( *this, eColForward );
		case eColForward:
			return PatchEdgeIter( *this, eRowForward );
		case eColBack:
			return PatchEdgeIter( *this, eRowBack );
		}
		// should never get here, but fixes a warning
		// same as m_type == eRowForward
		return PatchEdgeIter( *this, eColBack );
	}
};

// returns 0 or 3 CW points
static std::vector<const PatchControl*> Patch_getClosestTriangle( const PatchData& patch, const Winding& w, const Plane3& plane ){
	/*
	// height = 3
	col  0  1  2  3  4
	    10 11 12 13 14  // row 2
	     5  6  7  8  9  // row 1
	     0  1  2  3  4  // row 0 // width = 5
	*/

	const auto triangle_ok = []( const PatchControl& p0, const PatchControl& p1, const PatchControl& p2 ){
		return vector3_length_squared( vector3_cross( p1.m_vertex - p0.m_vertex, p2.m_vertex - p0.m_vertex ) ) > 1;
	};

	const double eps = .25;

	std::vector<const PatchControl*> ret;

	const auto find_triangle = [&ret, &patch, triangle_ok, eps]( const auto& check_func ){
		for( const auto& iter : {
			PatchEdgeIter( patch, PatchEdgeIter::eRowBack, 0 ),
			PatchEdgeIter( patch, PatchEdgeIter::eRowForward, patch.getHeight() - 1 ),
			PatchEdgeIter( patch, PatchEdgeIter::eColBack, patch.getWidth() - 1 ),
			PatchEdgeIter( patch, PatchEdgeIter::eColForward, 0 ) } )
		{
			for( PatchEdgeIter i0 = iter; i0; i0 += 2 ){
				const PatchControl& p0 = *i0;
				if( check_func( p0 ) ){
					for( PatchEdgeIter i1 = i0 + size_t{ 2 }; i1; i1 += 2 ){
						const PatchControl& p1 = *i1;
						if( check_func( p1 )
						 && vector3_length_squared( p1.m_vertex - p0.m_vertex ) > eps ){
							for( PatchEdgeIter i2 = i0.getCrossIter() + size_t{ 1 }, i22 = i1.getCrossIter() + size_t{ 1 }; i2 && i22; ++i2, ++i22 ){
								for( const PatchControl& p2 : { *i2, *i22 } ){
									if( triangle_ok( p0, p1, p2 ) ){
										ret = { &p0, &p1, &p2 };
										return;
									}
								}
							}
						}
					}
				}
			}
		}
	};

	/* try patchControls-on-edge */
	for ( std::size_t i = w.numpoints - 1, j = 0; j < w.numpoints && ret.empty(); i = j, ++j )
	{
		const auto line_close = [eps, line = Line( w[i].vertex, w[j].vertex )]( const PatchControl& p ){
			return vector3_length_squared( line_closest_point( line, p.m_vertex ) - p.m_vertex ) < eps;
		};
		find_triangle( line_close );
	}

	/* try patchControls-on-edgeLine */
	for ( std::size_t i = w.numpoints - 1, j = 0; j < w.numpoints && ret.empty(); i = j, ++j )
	{
		const auto ray_close = [eps, ray = ray_for_points( w[i].vertex, w[j].vertex )]( const PatchControl& p ){
			return ray_squared_distance_to_point( ray, p.m_vertex ) < eps;
		};
		find_triangle( ray_close );
	}

	/* try patchControls-on-facePlane */
	if( ret.empty() ){
		const auto plane_close = [eps, plane]( const PatchControl& p ){
			return std::pow( plane3_distance_to_point( plane, p.m_vertex ), 2 ) < eps;
		};
		find_triangle( plane_close );
	}

	return ret;
}


void Face_getTexture( Face& face, CopiedString& shader, FaceTexture& clipboard ){
	shader = face.GetShader();

	face.GetTexdef( clipboard.m_projection );
	clipboard.m_flags = face.getShader().m_flags;

	clipboard.m_plane = face.getPlane().plane3();
	clipboard.m_winding = face.getWinding();
	clipboard.m_width = face.getShader().width();
	clipboard.m_height = face.getShader().height();

	clipboard.m_colour = face.getShader().state()->getTexture().color;

	clipboard.m_pasteSource = FaceTexture::eBrush;
}
typedef Function<void(Face&, CopiedString&, FaceTexture&), Face_getTexture> FaceGetTexture;

void Face_setTexture( Face& face, const char* shader, const FaceTexture& clipboard, EPasteMode mode, bool setShader ){
	if( setShader ){
		face.SetShader( shader );
		face.SetFlags( clipboard.m_flags );
	}
	if( mode == ePasteValues ){
		face.SetTexdef( clipboard.m_projection, false );
	}
	else if( mode == ePasteProject ){
		face.ProjectTexture( clipboard.m_projection, clipboard.m_plane.normal() );
	}
	else if( mode == ePasteSeamless ){
		if( clipboard.m_pasteSource == FaceTexture::eBrush ){
			DoubleRay line = plane3_intersect_plane3( clipboard.m_plane, face.getPlane().plane3() );
			if( vector3_length_squared( line.direction ) <= 1e-10 ){
				face.ProjectTexture( clipboard.m_projection, clipboard.m_plane.normal() );
				return;
			}

			const Quaternion rotation = quaternion_for_unit_vectors( clipboard.m_plane.normal(), face.getPlane().plane3().normal() );
//			globalOutputStream() << "rotation: " << rotation.x() << ' ' << rotation.y() << ' ' << rotation.z() << ' ' << rotation.w() << ' ' << '\n';
			Matrix4 transform = g_matrix4_identity;
			matrix4_pivoted_rotate_by_quaternion( transform, rotation, line.origin );

			TextureProjection proj = clipboard.m_projection;
			proj.m_brushprimit_texdef.addScale( clipboard.m_width, clipboard.m_height );
			Texdef_transformLocked( proj, clipboard.m_width, clipboard.m_height, clipboard.m_plane, transform, line.origin );
			proj.m_brushprimit_texdef.removeScale( clipboard.m_width, clipboard.m_height );

			face.SetTexdef( proj );

			CopiedString dummy;
			Face_getTexture( face, dummy, g_faceTextureClipboard );
		}
		else if( clipboard.m_pasteSource == FaceTexture::ePatch ){
			const auto pc = Patch_getClosestTriangle( clipboard.m_patch, face.getWinding(), face.getPlane().plane3() );
			// todo in patch->brush, brush->patch shall we apply texture, if alignment part fails?
			if( pc.empty() )
				return;
			PlanePoints vertices{ pc[0]->m_vertex, pc[1]->m_vertex, pc[2]->m_vertex };
			const DoubleVector3 sts[3]{ DoubleVector3( pc[0]->m_texcoord, 0 ),
		                                DoubleVector3( pc[1]->m_texcoord, 0 ),
		                                DoubleVector3( pc[2]->m_texcoord, 0 ) };
			{ // rotate patch points to face plane
				const Plane3 plane = plane3_for_points( vertices );
				const DoubleRay line = plane3_intersect_plane3( face.getPlane().plane3(), plane );
				if( vector3_length_squared( line.direction ) > 1e-10 ){
					const Quaternion rotation = quaternion_for_unit_vectors( plane.normal(), face.getPlane().plane3().normal() );
					Matrix4 rot( g_matrix4_identity );
					matrix4_pivoted_rotate_by_quaternion( rot, rotation, line.origin );
					for( auto& v : vertices )
						matrix4_transform_point( rot, v );
				}
			}
			TextureProjection proj;
			Texdef_from_ST( proj, vertices, sts, clipboard.m_width, clipboard.m_height );
			proj.m_brushprimit_texdef.removeScale( clipboard.m_width, clipboard.m_height );
			face.SetTexdef( proj );

			CopiedString dummy;
			Face_getTexture( face, dummy, g_faceTextureClipboard );
		}
	}
}
typedef Function<void(Face&, const char*, const FaceTexture&, EPasteMode, bool), Face_setTexture> FaceSetTexture;


void Patch_getTexture( Patch& patch, CopiedString& shader, FaceTexture& clipboard ){
	shader = patch.GetShader();
	FaceTextureClipboard_setDefault();

	clipboard.m_width = patch.getShader()->getTexture().width;
	clipboard.m_height = patch.getShader()->getTexture().height;

	clipboard.m_colour = patch.getShader()->getTexture().color;

	clipboard.m_patch.copy( patch );

	clipboard.m_pasteSource = FaceTexture::ePatch;
}
typedef Function<void(Patch&, CopiedString&, FaceTexture&), Patch_getTexture> PatchGetTexture;

void Patch_setTexture( Patch& patch, const char* shader, const FaceTexture& clipboard, EPasteMode mode, bool setShader ){
	if( setShader )
		patch.SetShader( shader );
	if( mode == ePasteProject )
		patch.ProjectTexture( clipboard.m_projection, clipboard.m_plane.normal() );
	else if( mode == ePasteSeamless ){
		PatchData patchData;
		patchData.copy( patch );
		const auto pc = Patch_getClosestTriangle( patchData, clipboard.m_winding, clipboard.m_plane );

		if( pc.empty() )
			return;

		PlanePoints vertices{ pc[0]->m_vertex, pc[1]->m_vertex, pc[2]->m_vertex };
		const DoubleVector3 sts[3]{ DoubleVector3( pc[0]->m_texcoord, 0 ),
		                            DoubleVector3( pc[1]->m_texcoord, 0 ),
		                            DoubleVector3( pc[2]->m_texcoord, 0 ) };
		Matrix4 local2tex0; // face tex projection
		{
			TextureProjection proj0( clipboard.m_projection );
			proj0.m_brushprimit_texdef.addScale( clipboard.m_width, clipboard.m_height );
			Texdef_Construct_local2tex( proj0, clipboard.m_width, clipboard.m_height, clipboard.m_plane.normal(), local2tex0 );
		}

		{ // rotate patch points to face plane
			const Plane3 plane = plane3_for_points( vertices );
			const DoubleRay line = plane3_intersect_plane3( clipboard.m_plane, plane );
			if( vector3_length_squared( line.direction ) > 1e-10 ){
				const Quaternion rotation = quaternion_for_unit_vectors( plane.normal(), clipboard.m_plane.normal() );
				Matrix4 rot( g_matrix4_identity );
				matrix4_pivoted_rotate_by_quaternion( rot, rotation, line.origin );
				for( auto& v : vertices )
					matrix4_transform_point( rot, v );
			}
		}

		Matrix4 local2tex; // patch BP tex projection
		Texdef_Construct_local2tex_from_ST( vertices, sts, local2tex );
		Matrix4 tex2local = matrix4_affine_inverse( local2tex );
		tex2local.t().vec3() += tex2local.z().vec3() * clipboard.m_plane.dist(); // adjust t() so that st->world points get to the plane

		const Matrix4 mat = matrix4_multiplied_by_matrix4( local2tex0, tex2local ); // unproject st->world, project to new st
		patch.undoSave();
		for( auto& p : patch ){
			p.m_texcoord = matrix4_transformed_point( mat, Vector3( p.m_texcoord, 0 ) ).vec2();
		}
		patch.controlPointsChanged();
		Patch_textureChanged();

		// Patch_getTexture
		g_faceTextureClipboard.m_width = patch.getShader()->getTexture().width;
		g_faceTextureClipboard.m_height = patch.getShader()->getTexture().height;
		g_faceTextureClipboard.m_colour = patch.getShader()->getTexture().color;
		g_faceTextureClipboard.m_patch.copy( patch );
		g_faceTextureClipboard.m_pasteSource = FaceTexture::ePatch;
	}
}
typedef Function<void(Patch&, const char*, const FaceTexture&, EPasteMode, bool), Patch_setTexture> PatchSetTexture;

#include "ientity.h"
void Light_getTexture( Entity& entity, CopiedString& shader, FaceTexture& clipboard ){
	string_parse_vector3( entity.getKeyValue( "_color" ), clipboard.m_colour );
	if( !string_parse_float( entity.getKeyValue( "_light" ), clipboard.m_light ) )
		string_parse_float( entity.getKeyValue( "light" ), clipboard.m_light );

	shader = TextureBrowser_GetSelectedShader(); // preserve shader
}
typedef Function<void(Entity&, CopiedString&, FaceTexture&), Light_getTexture> LightGetTexture;

void Light_setTexture( Entity& entity, const char* shader, const FaceTexture& clipboard, EPasteMode mode, bool setShader ){
	if( mode == ePasteSeamless || mode == ePasteProject ){
		char value[64];
		snprintf( value, sizeof(value), "%g %g %g", clipboard.m_colour[0], clipboard.m_colour[1], clipboard.m_colour[2] );
		entity.setKeyValue( "_color", value );
	}
	if( mode == ePasteValues || mode == ePasteProject ){
		/* copypaste of write_intensity() from entity plugin */
		char value[64];
		snprintf( value, sizeof(value), "%g", clipboard.m_light );
		if( entity.hasKeyValue( "_light" ) ) //primaryIntensity //if set
			entity.setKeyValue( "_light", value );
		else //secondaryIntensity
			entity.setKeyValue( "light", value ); //otherwise default to "light", which is understood by both q3 and q1
	}
}
typedef Function<void(Entity&, const char*, const FaceTexture&, EPasteMode, bool), Light_setTexture> LightSetTexture;


typedef Callback<void(CopiedString&, FaceTexture&)> GetTextureCallback;
typedef Callback<void(const char*, const FaceTexture&, EPasteMode, bool)> SetTextureCallback;

struct Texturable
{
	GetTextureCallback getTexture;
	SetTextureCallback setTexture;
};


void Face_getClosest( Face& face, SelectionTest& test, SelectionIntersection& bestIntersection, Texturable& texturable ){
	if ( face.isFiltered() ) {
		return;
	}
	SelectionIntersection intersection;
	face.testSelect( test, intersection );
	if ( intersection.valid()
	  && SelectionIntersection_closer( intersection, bestIntersection ) ) {
		bestIntersection = intersection;
		texturable.setTexture = makeCallback( FaceSetTexture(), face );
		texturable.getTexture = makeCallback( FaceGetTexture(), face );
	}
}


class OccludeSelector : public Selector
{
	SelectionIntersection& m_bestIntersection;
	bool& m_occluded;
public:
	OccludeSelector( SelectionIntersection& bestIntersection, bool& occluded ) : m_bestIntersection( bestIntersection ), m_occluded( occluded ){
		m_occluded = false;
	}
	void pushSelectable( Selectable& selectable ) override {
	}
	void popSelectable() override {
	}
	void addIntersection( const SelectionIntersection& intersection ) override {
		if ( SelectionIntersection_closer( intersection, m_bestIntersection ) ) {
			m_bestIntersection = intersection;
			m_occluded = true;
		}
	}
};

class BrushGetClosestFaceVisibleWalker : public scene::Graph::Walker
{
	SelectionTest& m_test;
	Texturable& m_texturable;
	mutable SelectionIntersection m_bestIntersection;
public:
	BrushGetClosestFaceVisibleWalker( SelectionTest& test, Texturable& texturable ) : m_test( test ), m_texturable( texturable ){
	}
	bool pre( const scene::Path& path, scene::Instance& instance ) const override {
		if ( !path.top().get().visible() )
			return false;
		BrushInstance* brush = Instance_getBrush( instance );
		if ( brush != 0 ) {
			m_test.BeginMesh( brush->localToWorld() );

			for ( const auto& face : brush->getBrush() )
			{
				Face_getClosest( *face, m_test, m_bestIntersection, m_texturable );
			}
		}
		else
		{
			SelectionTestable* selectionTestable = Instance_getSelectionTestable( instance );
			if ( selectionTestable ) {
				bool occluded;
				OccludeSelector selector( m_bestIntersection, occluded );
				selectionTestable->testSelect( selector, m_test );
				if ( occluded ) {
					Patch* patch = Node_getPatch( path.top() );
					if ( patch != 0 ) {
						m_texturable.setTexture = makeCallback( PatchSetTexture(), *patch );
						m_texturable.getTexture = makeCallback( PatchGetTexture(), *patch );
						return true;
					}
					Entity* entity = Node_getEntity( path.top() );
					if( entity != 0 && string_equal_n( entity->getClassName(), "light", 5 ) ){
						m_texturable.setTexture = makeCallback( LightSetTexture(), *entity );
						m_texturable.getTexture = makeCallback( LightGetTexture(), *entity );
					}
					else{
						m_texturable = Texturable();
					}
				}
			}
		}
		return true;
	}
};

Texturable Scene_getClosestTexturable( scene::Graph& graph, SelectionTest& test ){
	Texturable texturable;
	graph.traverse( BrushGetClosestFaceVisibleWalker( test, texturable ) );
	return texturable;
}

bool Scene_getClosestTexture( scene::Graph& graph, SelectionTest& test, CopiedString& shader, FaceTexture& clipboard ){
	Texturable texturable = Scene_getClosestTexturable( graph, test );
	if ( texturable.getTexture != GetTextureCallback() ) {
		texturable.getTexture( shader, clipboard );
		return true;
	}
	return false;
}

void Scene_setClosestTexture( scene::Graph& graph, SelectionTest& test, const char* shader, const FaceTexture& clipboard, EPasteMode mode, bool setShader ){
	Texturable texturable = Scene_getClosestTexturable( graph, test );
	if ( texturable.setTexture != SetTextureCallback() ) {
		texturable.setTexture( shader, clipboard, mode, setShader );
	}
}

void TextureBrowser_SetSelectedShader( const char* shader );
const char* TextureBrowser_GetSelectedShader();

void Scene_copyClosestTexture( SelectionTest& test ){
	CopiedString shader;
	if ( Scene_getClosestTexture( GlobalSceneGraph(), test, shader, g_faceTextureClipboard ) ) {
		TextureBrowser_SetSelectedShader( shader.c_str() );
	}
}

const char* Scene_applyClosestTexture_getUndoName( bool shift, bool ctrl, bool alt ){
	const EPasteMode mode = pastemode_for_modifiers( shift, ctrl );
	const bool setShader = pastemode_if_setShader( mode, alt );
	switch ( mode )
	{
	default: //case ePasteNone:
		return "paintTexture";
	case ePasteValues:
		return setShader? "paintTexture,Values,LightPower" : "paintTexDefValues";
	case ePasteSeamless:
		return setShader? "paintTextureSeamless,LightColor" : "paintTexDefValuesSeamless";
	case ePasteProject:
		return setShader? "projectTexture,LightColor&Power" : "projectTexDefValues";
	}
}

void Scene_applyClosestTexture( SelectionTest& test, bool shift, bool ctrl, bool alt, bool texturize_selected = false ){
//	UndoableCommand command( "facePaintTexture" );

	const EPasteMode mode = pastemode_for_modifiers( shift, ctrl );
	const bool setShader = pastemode_if_setShader( mode, alt );

	// nothing copied yet (the selected material is just the "materials/" prefix): never paint an empty name
	if ( setShader && string_empty( shader_get_textureName( TextureBrowser_GetSelectedShader() ) ) ) {
		globalWarningStream() << "Paint: no material yet; middle click a face (or pick one in Textures) first\n";
		return;
	}

	// Q3Radiant's Shift+Ctrl+middle click (ePasteValues) paints only the face under the click, not the selection too
	if( texturize_selected && mode != ePasteValues ){
		if( setShader && mode != ePasteSeamless )
			Select_SetShader( TextureBrowser_GetSelectedShader() );
		if( mode == ePasteValues )
			Select_SetTexdef( g_faceTextureClipboard.m_projection, false, false );
		else if( mode == ePasteProject )
			Select_ProjectTexture( g_faceTextureClipboard.m_projection, g_faceTextureClipboard.m_plane.normal() );
	}

	Scene_setClosestTexture( GlobalSceneGraph(), test, TextureBrowser_GetSelectedShader(), g_faceTextureClipboard, mode, setShader );

	SceneChangeNotify();
}





void SelectedFaces_copyTexture(){
	if ( !g_SelectedFaceInstances.empty() ) {
		Face& face = g_SelectedFaceInstances.last().getFace();
		face.GetTexdef( g_faceTextureClipboard.m_projection );
		g_faceTextureClipboard.m_flags = face.getShader().m_flags;

		TextureBrowser_SetSelectedShader( face.getShader().getShader() );
	}
}

void FaceInstance_pasteTexture( FaceInstance& faceInstance ){
	faceInstance.getFace().SetTexdef( g_faceTextureClipboard.m_projection );
	faceInstance.getFace().SetShader( TextureBrowser_GetSelectedShader() );
	faceInstance.getFace().SetFlags( g_faceTextureClipboard.m_flags );
	SceneChangeNotify();
}

bool SelectedFaces_empty(){
	return g_SelectedFaceInstances.empty();
}

void SelectedFaces_pasteTexture(){
	UndoableCommand command( "facePasteTexture" );
	g_SelectedFaceInstances.foreach( FaceInstance_pasteTexture );
}



void SurfaceInspector_constructPreferences( PreferencesPage& page ){
	page.appendCheckBox( "", "Surface Inspector Increments Match Grid", g_si_globals.m_bSnapTToGrid );
}
void SurfaceInspector_constructPage( PreferenceGroup& group ){
	PreferencesPage page( group.createPage( "Surface Inspector", "Surface Inspector Preferences" ) );
	SurfaceInspector_constructPreferences( page );
}
void SurfaceInspector_registerPreferencesPage(){
	PreferencesDialog_addSettingsPage( makeCallbackF( SurfaceInspector_constructPage ) );
}

void SurfaceInspector_registerCommands(){
	GlobalCommands_insert( "TextureReset/Cap", makeCallbackF( SurfaceInspector_ResetTexture ), QKeySequence( "Shift+N" ) );
	GlobalCommands_insert( "FitTexture", makeCallbackF( SurfaceInspector_FitTexture ), QKeySequence( "Ctrl+F" ) );
	GlobalCommands_insert( "FitTextureWidth", makeCallbackF( SurfaceInspector_FaceFitWidth ) );
	GlobalCommands_insert( "FitTextureHeight", makeCallbackF( SurfaceInspector_FaceFitHeight ) );
	GlobalCommands_insert( "FitTextureWidthOnly", makeCallbackF( SurfaceInspector_FaceFitWidthOnly ) );
	GlobalCommands_insert( "FitTextureHeightOnly", makeCallbackF( SurfaceInspector_FaceFitHeightOnly ) );
	GlobalCommands_insert( "TextureProjectAxial", makeCallbackF( SurfaceInspector_ProjectTexture_eProjectAxial ) );
	GlobalCommands_insert( "TextureProjectFace", makeCallbackF( SurfaceInspector_ProjectTexture_eProjectFace ) );
	GlobalCommands_insert( "TextureProjectOrtho", makeCallbackF( SurfaceInspector_ProjectTexture_eProjectOrtho ) );
	GlobalCommands_insert( "TextureProjectCam", makeCallbackF( SurfaceInspector_ProjectTexture_eProjectCam ) );
	GlobalCommands_insert( "SurfaceInspector", makeCallbackF( SurfaceInspector_toggleShown ), QKeySequence( "S" ) );

//	GlobalCommands_insert( "FaceCopyTexture", makeCallbackF( SelectedFaces_copyTexture ) );
//	GlobalCommands_insert( "FacePasteTexture", makeCallbackF( SelectedFaces_pasteTexture ) );
}


#include "preferencesystem.h"


void SurfaceInspector_Construct(){
	g_SurfaceInspector = new SurfaceInspector;

	SurfaceInspector_registerCommands();

	FaceTextureClipboard_setDefault();

	GlobalPreferenceSystem().registerPreference( "SI_SurfaceTexdef_Scale1", FloatImportStringCaller( g_si_globals.scale[0] ), FloatExportStringCaller( g_si_globals.scale[0] ) );
	GlobalPreferenceSystem().registerPreference( "SI_SurfaceTexdef_Scale2", FloatImportStringCaller( g_si_globals.scale[1] ), FloatExportStringCaller( g_si_globals.scale[1] ) );
	GlobalPreferenceSystem().registerPreference( "SI_SurfaceTexdef_Shift1", FloatImportStringCaller( g_si_globals.shift[0] ), FloatExportStringCaller( g_si_globals.shift[0] ) );
	GlobalPreferenceSystem().registerPreference( "SI_SurfaceTexdef_Shift2", FloatImportStringCaller( g_si_globals.shift[1] ), FloatExportStringCaller( g_si_globals.shift[1] ) );
	GlobalPreferenceSystem().registerPreference( "SI_SurfaceTexdef_Rotate", FloatImportStringCaller( g_si_globals.rotate ), FloatExportStringCaller( g_si_globals.rotate ) );
	GlobalPreferenceSystem().registerPreference( "SnapTToGrid", BoolImportStringCaller( g_si_globals.m_bSnapTToGrid ), BoolExportStringCaller( g_si_globals.m_bSnapTToGrid ) );
	GlobalPreferenceSystem().registerPreference( "SurfaceInspectorPreviewSnap", BoolImportStringCaller( g_uvPreviewSnap ), BoolExportStringCaller( g_uvPreviewSnap ) );

	typedef FreeCaller<void(const Selectable&), SurfaceInspector_SelectionChanged> SurfaceInspectorSelectionChangedCaller;
	GlobalSelectionSystem().addSelectionChangeCallback( SurfaceInspectorSelectionChangedCaller() );
	typedef FreeCaller<void(), SurfaceInspector_updateSelection> SurfaceInspectorUpdateSelectionCaller;
	Brush_addTextureChangedCallback( SurfaceInspectorUpdateSelectionCaller() );
	Patch_addTextureChangedCallback( SurfaceInspectorUpdateSelectionCaller() );

	SurfaceInspector_registerPreferencesPage();
}
void SurfaceInspector_Destroy(){
	delete g_SurfaceInspector;
}

