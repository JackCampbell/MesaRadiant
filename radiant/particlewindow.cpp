// Particles panel: every Source particle system (particles/*.pcf) by name, the chosen one playing in a preview,
// and a button that writes it into the selected entities' effect_name.

#include "ientity.h"
#include "irender.h"
#include "renderable.h"
#include "iundo.h"
#include "igl.h"
#include "view.h"
#include "math/matrix.h"
#include "math/frustum.h"
#include "gtkutil/glwidget.h"
#include "gtkutil/fbo.h"
#include "entity.h"
#include "mainframe.h"
#include "renderer.h"
#include "iscenegraph.h"
#include <functional>
#include <map>
#include <set>
#include <QToolTip>
#include <QPainter>
#include <QDialog>
#include <QWidget>
#include <QVBoxLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSplitter>
#include <QDialogButtonBox>
#include <QOpenGLWidget>
#include <QTimer>
#include <QElapsedTimer>
#include <QMouseEvent>
#include <QContextMenuEvent>
#include <QWheelEvent>

namespace
{
class ParticleRenderer : public Renderer
{
	std::vector<Shader*> m_states{ nullptr };
public:
	void SetState( Shader* state, EStyle style ) override {
		if ( style == eFullMaterials )
			m_states.back() = state;
	}
	EStyle getStyle() const override { return eFullMaterials; }
	void PushState() override { m_states.push_back( m_states.back() ); }
	void PopState() override { m_states.pop_back(); }
	void Highlight( EHighlightMode mode, bool bEnable = true ) override {}
	void addRenderable( const OpenGLRenderable& renderable, const Matrix4& localToWorld ) override {
		if ( m_states.back() != nullptr ) // wireframe-only things (names, boxes) aren't drawn
			m_states.back()->addRenderable( renderable, localToWorld );
	}
};

// draws into the renderer, growing mins/maxs by what it drew; time is seconds since play()
using PreviewDraw = std::function<void( Renderer& renderer, const View& view, float time, Vector3& mins, Vector3& maxs )>;

// a small 3D view of whatever draw() renders: the camera fits it, drag turns round it, the wheel zooms
class Preview : public QOpenGLWidget
{
	FBO* m_fbo{};
	int m_width = 1, m_height = 1;
	QElapsedTimer m_clock;
	Vector3 m_mins, m_maxs;         // every sprite since the system was chosen (or only the last frame's): the camera fits these
	bool m_latest = false;          // fit what the last frame drew, not all it ever drew: a model being swapped
	Vector3 m_target{ 0, 0, 0 };
	float m_distance = 256, m_zoom = 1, m_yaw = 90, m_pitch = -20;
	Vector3 m_pan{ 0, 0, 0 };	///< moved by a right or middle drag; the fit's centre stays where it was
	bool m_panned = false;	///< panned: no more fitting until a double click resets the view
	bool m_head = false;	///< fit the top of what is drawn (a character's face), not all of it
	QPointF m_drag;
	Qt::MouseButton m_button = Qt::NoButton;
	PreviewDraw m_draw;
public:
	Preview(){
		auto* timer = new QTimer( this ); // redraw while shown and playing
		QObject::connect( timer, &QTimer::timeout, [this](){
			if ( isVisible() && m_draw )
				update();
		} );
		timer->start( 40 );
	}
	void setHead( bool head ){ // the face, from the front; off: the whole, from the side
		m_head = head;
		m_panned = false;
		m_pan = Vector3( 0, 0, 0 );
		m_zoom = 1;
		m_yaw = head ? 180 : 90;
		m_pitch = head ? -5 : -20;
		update();
	}
	void play( PreviewDraw draw, bool latest = false ){
		m_draw = std::move( draw );
		m_latest = latest;
		m_clock.restart();
		m_mins = Vector3( 1e9f, 1e9f, 1e9f );
		m_maxs = Vector3( -1e9f, -1e9f, -1e9f );
	}
	~Preview() override {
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
		m_fbo = new FBO( m_width, m_height, true, 0 );
	}
	void paintGL() override {
		if ( !ScreenUpdates_Enabled() || !m_fbo->bind() )
			return;
		gl().glViewport( 0, 0, m_width, m_height );
		gl().glDepthMask( GL_TRUE );
		gl().glClearColor( 0.15f, 0.15f, 0.15f, 0 );
		gl().glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );

		if ( m_draw ) {
			// ease toward the bounds seen so far
			if ( m_mins.x() <= m_maxs.x() && !m_panned ) {
				Vector3 centre = ( m_mins + m_maxs ) * 0.5f;
				float radius = vector3_length( m_maxs - m_mins ) * 0.5f;
				if ( m_head ) { // a human's face: the top tenth of its height, brow to chin
					const float height = m_maxs.z() - m_mins.z();
					centre = Vector3( centre.x(), centre.y(), m_maxs.z() - height * 0.085f );
					radius = height * 0.075f;
				}
				m_target += ( centre - m_target ) * 0.1f;
				m_distance += ( radius * 1.4f + 32 - m_distance ) * 0.1f;
			}
			const float pitch = m_pitch; // a little down until dragged
			const Vector3 dir( std::cos( degrees_to_radians( pitch ) ) * std::cos( degrees_to_radians( m_yaw ) ),
			                   std::cos( degrees_to_radians( pitch ) ) * std::sin( degrees_to_radians( m_yaw ) ),
			                   std::sin( degrees_to_radians( pitch ) ) );
			const Vector3 origin = m_target + m_pan - dir * ( m_distance * m_zoom );
			m_right = vector3_normalised( vector3_cross( dir, Vector3( 0, 0, 1 ) ) ); // the screen's right and up, for panning
			m_up = vector3_cross( m_right, dir );

			Matrix4 modelview = g_matrix4_identity; // as the 3D view builds its own
			matrix4_translate_by_vec3( modelview, origin );
			matrix4_rotate_by_euler_xyz_degrees( modelview, Vector3( 0, -pitch, m_yaw ) );
			matrix4_multiply_by_matrix4( modelview, Matrix4( 0, -1, 0, 0,  0, 0, 1, 0,  -1, 0, 0, 0,  0, 0, 0, 1 ) );
			matrix4_affine_invert( modelview );
			const float half = std::tan( degrees_to_radians( 45.f ) ), aspect = float( m_height ) / m_width;
			const Matrix4 projection = matrix4_frustum( -half, half, -half * aspect, half * aspect, 1, 65536 );

			View view( true );
			view.Construct( projection, modelview, m_width, m_height );
			gl().glMatrixMode( GL_PROJECTION );
			gl().glLoadMatrixf( reinterpret_cast<const float*>( &projection ) );
			gl().glMatrixMode( GL_MODELVIEW );
			gl().glLoadMatrixf( reinterpret_cast<const float*>( &modelview ) );

			ParticleRenderer renderer;
			if ( m_latest ) {
				m_mins = Vector3( 1e9f, 1e9f, 1e9f );
				m_maxs = Vector3( -1e9f, -1e9f, -1e9f );
			}
			m_draw( renderer, view, m_clock.elapsed() / 1000.f, m_mins, m_maxs );
			GlobalShaderCache().render( RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_ALPHATEST | RENDER_BLEND
			                            | RENDER_CULLFACE | RENDER_COLOURARRAY | RENDER_COLOURCHANGE | RENDER_FILL | RENDER_TEXTURE,
			                            modelview, projection, view.getViewer() );

			gl().glColor4f( 1, 1, 1, 1 ); // leave the shared context as the other views expect it
			gl().glDisable( GL_BLEND );
			gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );
			gl().glDisableClientState( GL_COLOR_ARRAY );
			gl().glDisable( GL_TEXTURE_2D );
			gl().glDisable( GL_DEPTH_TEST );
			gl().glBindTexture( GL_TEXTURE_2D, 0 );
		}
		m_fbo->blit();
		m_fbo->release();
	}
	Vector3 m_right{ 0, 1, 0 }, m_up{ 0, 0, 1 };
	void mousePressEvent( QMouseEvent* event ) override {
		m_drag = event->position();
		m_button = event->button();
	}
	// left drag turns round the target (sideways) and tilts (up and down); right or middle drag pans
	void mouseMoveEvent( QMouseEvent* event ) override {
		const QPointF delta = event->position() - m_drag;
		m_drag = event->position();
		if ( m_button == Qt::LeftButton ) {
			m_yaw -= float( delta.x() ) * 0.5f;
			m_pitch = std::clamp( m_pitch - float( delta.y() ) * 0.5f, -89.f, 89.f );
		}
		else if ( m_button == Qt::RightButton || m_button == Qt::MiddleButton ) {
			// a pixel moves the target as far as a pixel spans at its distance (the view is 90 degrees wide)
			const float perPixel = 2 * m_distance * m_zoom / std::max( 1, width() );
			m_pan += m_up * ( float( delta.y() ) * perPixel ) - m_right * ( float( delta.x() ) * perPixel );
			m_panned = true;
		}
	}
	void mouseReleaseEvent( QMouseEvent* ) override {
		m_button = Qt::NoButton;
	}
	void mouseDoubleClickEvent( QMouseEvent* ) override { // the view as it opened: fitted again
		m_yaw = 90, m_pitch = -20, m_zoom = 1;
		m_pan = Vector3( 0, 0, 0 );
		m_panned = false;
	}
	void contextMenuEvent( QContextMenuEvent* event ) override { // the right button pans here
		event->accept();
	}
	void wheelEvent( QWheelEvent* event ) override {
		m_zoom *= event->angleDelta().y() > 0 ? 0.8f : 1.25f;
	}
};

class ParticleBrowser : public QWidget
{
	QLineEdit* m_filter = new QLineEdit;
	QListWidget* m_list = new QListWidget;
	Preview* m_preview = new Preview;
	std::string m_name;
	bool m_filled = false;
public:
	QListWidget* list() const {
		return m_list;
	}
	ParticleBrowser( bool picker = false ){
		auto* vbox = new QVBoxLayout( this );
		vbox->setContentsMargins( 0, 0, 0, 0 );
		m_filter->setPlaceholderText( "Filter" );
		m_filter->setClearButtonEnabled( true );
		vbox->addWidget( m_filter );
		auto* splitter = new QSplitter( Qt::Vertical );
		splitter->addWidget( m_list );
		splitter->addWidget( m_preview );
		splitter->setStretchFactor( 1, 1 );
		vbox->addWidget( splitter, 1 );
		auto* assign = new QPushButton( "Set effect_name of selected entities" );
		vbox->addWidget( assign );
		assign->setVisible( !picker );

		QObject::connect( m_filter, &QLineEdit::textChanged, [this]( const QString& text ){
			for ( int i = 0; i < m_list->count(); ++i )
				m_list->item( i )->setHidden( !m_list->item( i )->text().contains( text, Qt::CaseInsensitive ) );
		} );
		QObject::connect( m_list, &QListWidget::currentTextChanged, [this]( const QString& name ){
			m_name = name.toStdString();
			m_preview->play( [name = m_name]( Renderer& renderer, const View& view, float time, Vector3& mins, Vector3& maxs ){
				GlobalEntityCreator().renderParticleSystem( renderer, name.c_str(), view.getViewer(), time, mins, maxs );
			} );
		} );
		QObject::connect( m_list, &QListWidget::itemDoubleClicked, assign, &QPushButton::click );
		QObject::connect( assign, &QPushButton::clicked, [this](){
			if ( m_name.empty() || GlobalSelectionSystem().countSelected() == 0 )
				return;
			UndoableCommand undo( "entitySetEffectName" );
			Scene_EntitySetKeyValue_Selected( "effect_name", m_name.c_str() );
		} );
	}
protected:
	void showEvent( QShowEvent* event ) override {
		if ( !m_filled ) { // reading every .pcf takes a moment: only once the panel is first opened
			m_filled = true;
			QStringList names;
			GlobalEntityCreator().forEachParticleSystem( [&names]( const char* name ){ if ( *name ) names << name; } );
			names.sort( Qt::CaseInsensitive );
			m_list->addItems( names );
		}
		QWidget::showEvent( event );
	}
};
}

QWidget* ParticleBrowser_constructWindow( QWidget* toplevel ){
	return new ParticleBrowser;
}

void ParticleBrowser_dialog(){
	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( "Particle Browser" );
	dialog.resize( 420, 640 );
	( new QVBoxLayout( &dialog ) )->addWidget( new ParticleBrowser );
	dialog.exec();
}

// pick a particle system name: "" on Cancel
std::string ParticlePicker_dialog( const char* current ){
	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( "Particle Browser" );
	dialog.resize( 420, 640 );
	auto *vbox = new QVBoxLayout( &dialog );
	auto *browser = new ParticleBrowser( true );
	vbox->addWidget( browser, 1 );
	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
	vbox->addWidget( buttons );
	QObject::connect( buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
	QObject::connect( browser->list(), &QListWidget::itemDoubleClicked, &dialog, &QDialog::accept );
	QTimer::singleShot( 0, [browser, name = QString( current )](){ // the list fills when shown
		const auto found = browser->list()->findItems( name, Qt::MatchFixedString );
		if ( !found.isEmpty() )
			browser->list()->setCurrentItem( found.front() );
	} );
	if ( dialog.exec() != QDialog::Accepted || browser->list()->currentItem() == nullptr )
		return "";
	return browser->list()->currentItem()->text().toStdString();
}

// the selected entity as the 3D view draws it, in a preview: what Model Properties changes shows there
QWidget* ModelPreview_create( std::function<scene::Path()> pathNow ){
	auto* preview = new Preview;
	preview->play( [pathNow = std::move( pathNow )]( Renderer& renderer, const View& view, float, Vector3& mins, Vector3& maxs ){
		const scene::Path path = pathNow();
		if ( path.empty() )
			return;
		scene::Instance* instance = GlobalSceneGraph().find( path );
		if ( instance == nullptr )
			return;
		class Walker : public scene::Graph::Walker
		{
			Renderer& m_renderer;
			const View& m_view;
		public:
			Walker( Renderer& renderer, const View& view ) : m_renderer( renderer ), m_view( view ){
			}
			bool pre( const scene::Path& path, scene::Instance& instance ) const override {
				if ( Renderable* renderable = Instance_getRenderable( instance ) )
					renderable->renderSolid( m_renderer, m_view );
				return true;
			}
		};
		GlobalSceneGraph().traverse_subgraph( Walker( renderer, view ), path );
		const AABB& bounds = instance->worldAABB();
		for ( int i = 0; i < 3; ++i ) {
			mins[i] = std::min( mins[i], bounds.origin[i] - bounds.extents[i] );
			maxs[i] = std::max( maxs[i], bounds.origin[i] + bounds.extents[i] );
		}
	}, true );
	preview->setMinimumSize( 320, 240 );
	return preview;
}
void Preview_setHead( QWidget* preview, bool head ){
	if ( auto* p = dynamic_cast<Preview*>( preview ) )
		p->setHead( head );
}
QWidget* ModelPreview_create( const scene::Path& path ){
	return ModelPreview_create( [path]{ return path; } );
}

// a model by its path, as the Models panel loads it (no entity: no skin or body groups), path read each frame
bool ModelPreview_drawModel( const char* path, Renderer& renderer, const VolumeTest& view, Vector3& mins, Vector3& maxs ); // modelwindow.cpp
QWidget* ModelPathPreview_create( std::function<std::string()> path ){
	auto* preview = new Preview;
	preview->play( [path = std::move( path )]( Renderer& renderer, const View& view, float, Vector3& mins, Vector3& maxs ){
		const std::string model = path();
		if ( !model.empty() )
			ModelPreview_drawModel( model.c_str(), renderer, view, mins, maxs );
	}, true );
	preview->setMinimumSize( 320, 240 );
	return preview;
}

// the entity class picker's grid, as the Models panel: each class's model live in its cell (drag turns the one under the
// mouse, the wheel scrolls), else its sprite or colour; a click picks, a double click accepts
// ponytail: no scroll bar, the wheel only
bool ModelPreview_drawModel( const char* path, Renderer& renderer, const VolumeTest& view, Vector3& mins, Vector3& maxs ); // modelwindow.cpp
struct ClassGridItem { QString name; std::string model; QPixmap icon; QString tip; };
namespace
{
class ClassGrid final : public QOpenGLWidget
{
	static constexpr int c_cellW = 180, c_cellH = 180, c_label = 22;
	std::vector<ClassGridItem> m_items;
	std::vector<int> m_shown; // the items the filter leaves, in order
	int m_current;
	std::function<void()> m_activated;
	FBO* m_fbo{};
	int m_width = 1, m_height = 1;
	float m_scroll = 0;
	std::map<int, float> m_yaws; // each item's turn, 135 until dragged
	int m_dragged = -1;
	QPointF m_press, m_drag;
	bool m_moved = false, m_scrollToCurrent = true;
	std::set<std::string> m_requested; // models asked for: a few new ones a frame, the rest next frames
	std::map<std::string, std::pair<Vector3, Vector3>> m_bounds;
	int columns() const { return std::max( 1, width() / c_cellW ); }
	int rows() const { return ( int( m_shown.size() ) + columns() - 1 ) / columns(); }
	void clampScroll(){ m_scroll = std::clamp( m_scroll, 0.f, std::max( 0.f, float( rows() * c_cellH - height() ) ) ); }
	int itemAt( QPointF pos ) const {
		const int col = int( pos.x() ) / c_cellW, row = int( pos.y() + m_scroll ) / c_cellH;
		const int k = row * columns() + col;
		return col < columns() && k >= 0 && k < int( m_shown.size() ) ? m_shown[k] : -1;
	}
public:
	ClassGrid( std::vector<ClassGridItem>&& items, int current, std::function<void()> activated )
		: m_items( std::move( items ) ), m_current( current ), m_activated( std::move( activated ) ){
		setFilter( {} );
		setMouseTracking( false );
		setFocusPolicy( Qt::StrongFocus );
	}
	~ClassGrid() override {
		makeCurrent();
		delete m_fbo;
		glwidget_context_destroyed();
	}
	int current() const { return m_current; }
	void setFilter( const QString& text ){
		m_shown.clear();
		for ( int i = 0; i < int( m_items.size() ); ++i )
			if ( m_items[i].name.contains( text, Qt::CaseInsensitive ) )
				m_shown.push_back( i );
		m_scroll = 0;
		m_scrollToCurrent = true;
		update();
	}
protected:
	void initializeGL() override {
		glwidget_context_created( *this );
	}
	void resizeGL( int w, int h ) override {
		m_width = std::max( 1, int( w * devicePixelRatioF() ) );
		m_height = std::max( 1, int( h * devicePixelRatioF() ) );
		delete m_fbo;
		m_fbo = new FBO( m_width, m_height, true, 0 );
	}
	void paintGL() override {
		if ( m_scrollToCurrent ) { // the picked class in sight
			m_scrollToCurrent = false;
			if ( const auto k = std::find( m_shown.begin(), m_shown.end(), m_current ); k != m_shown.end() )
				m_scroll = float( int( k - m_shown.begin() ) / columns() * c_cellH - height() / 2 + c_cellH / 2 );
		}
		clampScroll();
		if ( !ScreenUpdates_Enabled() || !m_fbo->bind() )
			return;
		const float dpr = devicePixelRatioF();
		gl().glViewport( 0, 0, m_width, m_height );
		gl().glDepthMask( GL_TRUE );
		gl().glClearColor( 0.15f, 0.15f, 0.15f, 0 );
		gl().glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );
		int loads = 0;
		bool more = false;
		const int cols = columns();
		for ( int k = 0; k < int( m_shown.size() ); ++k ) {
			const ClassGridItem& item = m_items[m_shown[k]];
			const float x = float( k % cols * c_cellW ), y = float( k / cols * c_cellH ) - m_scroll;
			if ( item.model.empty() || y + c_cellH < 0 || y > height() )
				continue;
			if ( !m_requested.contains( item.model ) ) {
				if ( loads++ >= 3 ) {
					more = true;
					continue;
				}
				m_requested.insert( item.model );
			}
			class Bounds final : public Renderer // a dry run for the camera
			{
			public:
				void SetState( Shader*, EStyle ) override {}
				EStyle getStyle() const override { return eFullMaterials; }
				void PushState() override {}
				void PopState() override {}
				void Highlight( EHighlightMode, bool ) override {}
				void addRenderable( const OpenGLRenderable&, const Matrix4& ) override {}
			};
			auto found = m_bounds.find( item.model );
			if ( found == m_bounds.end() ) {
				Bounds bounds;
				View view( true );
				Vector3 mins( 1e9f, 1e9f, 1e9f ), maxs( -1e9f, -1e9f, -1e9f );
				const bool loaded = ModelPreview_drawModel( item.model.c_str(), bounds, view, mins, maxs );
				found = m_bounds.emplace( item.model, loaded ? std::pair( mins, maxs ) : std::pair( Vector3( 1, 1, 1 ), Vector3( -1, -1, -1 ) ) ).first;
			}
			const auto [ mins, maxs ] = found->second;
			if ( mins.x() > maxs.x() ) // didn't load
				continue;
			const int vx = int( x * dpr ), vw = int( c_cellW * dpr ), vh = int( ( c_cellH - c_label ) * dpr );
			const int vy = m_height - int( ( y + c_cellH - c_label ) * dpr );
			gl().glViewport( vx, vy, vw, vh );
			const float yaw = m_yaws.contains( m_shown[k] ) ? m_yaws.at( m_shown[k] ) : 135.f;
			const Vector3 centre = ( mins + maxs ) * 0.5f;
			const float radius = vector3_length( maxs - mins ) * 0.5f, distance = radius * 1.25f + 4;
			const float pitch = -20;
			const Vector3 dir( std::cos( degrees_to_radians( pitch ) ) * std::cos( degrees_to_radians( yaw ) ),
			                   std::cos( degrees_to_radians( pitch ) ) * std::sin( degrees_to_radians( yaw ) ),
			                   std::sin( degrees_to_radians( pitch ) ) );
			Matrix4 modelview = g_matrix4_identity;
			matrix4_translate_by_vec3( modelview, centre - dir * distance );
			matrix4_rotate_by_euler_xyz_degrees( modelview, Vector3( 0, -pitch, yaw ) );
			matrix4_multiply_by_matrix4( modelview, Matrix4( 0, -1, 0, 0,  0, 0, 1, 0,  -1, 0, 0, 0,  0, 0, 0, 1 ) );
			matrix4_affine_invert( modelview );
			const float half = std::tan( degrees_to_radians( 45.f ) ), aspect = float( vh ) / vw;
			const Matrix4 projection = matrix4_frustum( -half, half, -half * aspect, half * aspect, 1, 65536 );
			View view( true );
			view.Construct( projection, modelview, vw, vh );
			gl().glMatrixMode( GL_PROJECTION );
			gl().glLoadMatrixf( reinterpret_cast<const float*>( &projection ) );
			gl().glMatrixMode( GL_MODELVIEW );
			gl().glLoadMatrixf( reinterpret_cast<const float*>( &modelview ) );
			ParticleRenderer renderer;
			Vector3 mn( 1e9f, 1e9f, 1e9f ), mx( -1e9f, -1e9f, -1e9f );
			ModelPreview_drawModel( item.model.c_str(), renderer, view, mn, mx );
			GlobalShaderCache().render( RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_ALPHATEST | RENDER_BLEND
			                            | RENDER_CULLFACE | RENDER_COLOURARRAY | RENDER_COLOURCHANGE | RENDER_FILL | RENDER_TEXTURE,
			                            modelview, projection, view.getViewer() );
		}
		gl().glColor4f( 1, 1, 1, 1 ); // leave the shared context as the other views expect it
		gl().glDisable( GL_BLEND );
		gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );
		gl().glDisableClientState( GL_COLOR_ARRAY );
		gl().glDisable( GL_TEXTURE_2D );
		gl().glDisable( GL_DEPTH_TEST );
		gl().glBindTexture( GL_TEXTURE_2D, 0 );
		gl().glViewport( 0, 0, m_width, m_height );
		gl().glDisable( GL_ALPHA_TEST ); // the 3D states' alpha test would drop QPainter's glyphs
		gl().glDisable( GL_CULL_FACE );
		gl().glDepthMask( GL_TRUE );
		m_fbo->blit();
		m_fbo->release();

		QPainter painter( this ); // names, sprites, the picked cell
		for ( int k = 0; k < int( m_shown.size() ); ++k ) {
			const ClassGridItem& item = m_items[m_shown[k]];
			const QRect cell( k % cols * c_cellW, k / cols * c_cellH - int( m_scroll ), c_cellW, c_cellH );
			if ( cell.bottom() < 0 || cell.top() > height() )
				continue;
			const auto bounds = m_bounds.find( item.model );
			if ( item.model.empty() || ( bounds != m_bounds.end() && bounds->second.first.x() > bounds->second.second.x() ) )
				painter.drawPixmap( QRect( cell.center().x() - 48, cell.top() + ( c_cellH - c_label - 96 ) / 2, 96, 96 ), item.icon );
			painter.setPen( Qt::white );
			painter.drawText( cell.adjusted( 4, c_cellH - c_label, -4, 0 ), Qt::AlignCenter, painter.fontMetrics().elidedText( item.name, Qt::ElideMiddle, c_cellW - 8 ) );
			if ( m_shown[k] == m_current ) {
				painter.setPen( QPen( QColor( 227, 114, 38 ), 2 ) );
				painter.drawRect( cell.adjusted( 2, 2, -2, -2 ) );
			}
		}
		painter.end();
		if ( more )
			QTimer::singleShot( 0, this, [this]{ update(); } );
	}
	void mousePressEvent( QMouseEvent* event ) override {
		m_press = m_drag = event->position();
		m_moved = false;
		m_dragged = itemAt( event->position() );
	}
	void mouseMoveEvent( QMouseEvent* event ) override { // drag turns the model it started on
		if ( ( event->position() - m_press ).manhattanLength() > 4 )
			m_moved = true;
		if ( m_dragged >= 0 )
			m_yaws.try_emplace( m_dragged, 135.f ).first->second -= float( event->position().x() - m_drag.x() ) * 0.5f;
		m_drag = event->position();
		update();
	}
	void mouseReleaseEvent( QMouseEvent* event ) override {
		if ( !m_moved && event->button() == Qt::LeftButton )
			if ( const int i = itemAt( event->position() ); i >= 0 ) {
				m_current = i;
				update();
			}
	}
	void mouseDoubleClickEvent( QMouseEvent* event ) override {
		if ( const int i = itemAt( event->position() ); i >= 0 ) {
			m_current = i;
			m_activated();
		}
	}
	void wheelEvent( QWheelEvent* event ) override {
		m_scroll -= float( event->angleDelta().y() );
		update();
	}
	bool event( QEvent* event ) override {
		if ( event->type() == QEvent::ToolTip ) {
			auto* help = static_cast<QHelpEvent*>( event );
			const int i = itemAt( help->pos() );
			if ( i >= 0 )
				QToolTip::showText( help->globalPos(), m_items[i].tip.left( 600 ), this );
			else
				QToolTip::hideText();
			return true;
		}
		return QOpenGLWidget::event( event );
	}
};
}
QWidget* ClassGrid_create( std::vector<ClassGridItem>&& items, int current, std::function<void()> activated ){
	return new ClassGrid( std::move( items ), current, std::move( activated ) );
}
void ClassGrid_setFilter( QWidget* grid, const QString& text ){
	static_cast<ClassGrid*>( grid )->setFilter( text );
}
int ClassGrid_current( QWidget* grid ){
	return static_cast<ClassGrid*>( grid )->current();
}
