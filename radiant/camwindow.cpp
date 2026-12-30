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
// Camera Window
//
// Leonardo Zide (leo@lokigames.com)
//

#include "displacement.h"
#include "entity.h"
#include "imodel.h"
#include <QTimer>
#include <map>
#include <QPointer>
#include <QSlider>
#include <QLabel>
#include <QHBoxLayout>
#include <QGridLayout>
#include <deque>
#include <functional>
#include <QCursor>
#include <QInputDialog>
#include <QElapsedTimer>
#include "camwindow.h"
#include "ientity.h"

#include "debugging/debugging.h"

#include "iscenegraph.h"
#include "irender.h"
#include "igl.h"
#include "icamera.h"
#include "cullable.h"
#include "renderable.h"
#include "preferencesystem.h"

#include "signal/signal.h"
#include "scenelib.h"
#include "render.h"
#include "math/frustum.h"

#include "gtkutil/widget.h"
#include "gtkutil/glwidget.h"
#include "gtkutil/xorrectangle.h"
#include "gtkutil/cursor.h"
#include "gtkutil/fbo.h"
#include "gtkmisc.h"
#include "selection.h"
#include "mainframe.h"
#include "preferences.h"
#include "commands.h"
#include "xywindow.h"
#include "windowobservers.h"
#include "renderstate.h"
#include "ishaders.h"
#include "map.h"

#include "timer.h"

#include <QOpenGLWidget>

#include <QApplication>

// https://stackoverflow.com/questions/42566421/how-to-queue-lambda-function-into-qts-event-loop/42566867#42566867
template <typename Fun> void postCall( QObject * obj, Fun && fun ) {
	// qDebug() << __FUNCTION__;
	struct Event : public QEvent {
		using F = typename std::decay<Fun>::type;
		F fun;
		Event( F && fun ) : QEvent( QEvent::None ), fun( std::move( fun ) ) {}
		Event( const F & fun ) : QEvent( QEvent::None ), fun( fun ) {}
		~Event() { fun(); }
	};
	QCoreApplication::postEvent(
			obj->thread() ? obj : qApp, new Event( std::forward<Fun>( fun ) ) );
}

class IdleDraw2 : public QObject
{
	Callback<void()> m_redraw;
	std::vector<Callback<void()>> m_funcs;
	Callback<void()> m_loopFunc;
	bool m_running{};
	bool m_queued{};
	bool m_redrawDo{};

	void invoke(){
		if( !m_running ){
			m_running = true;
			for( auto& f : m_funcs )
				f();
			m_funcs.clear();
			m_loopFunc();
			if( m_redrawDo )
				m_redraw();
		}
		else
			globalWarningStream() << "invoke() during m_running\n";

		m_running = false;
		m_queued = false;
		m_redrawDo = false;

		doLoop();
	}
public:
	IdleDraw2( const Callback<void()>& redrawCallback ) : m_redraw( redrawCallback ){}
	void queueDraw( const Callback<void()>& func, bool redrawDo ){
		if( !m_running ){
			if( std::ranges::find( m_funcs, func ) == m_funcs.cend() ){
				m_funcs.push_back( func );
				// globalOutputStream() << m_funcs.size() << " m_funcs.size()\n";
			}
			m_redrawDo |= redrawDo;
			if( !m_queued ){
				m_queued = true;
				postCall( this, [this](){ invoke(); } );
			}
		}
		else
			globalWarningStream() << "queueDraw() during m_running\n";
	}
	void startLoop( const Callback<void()>& func ){
		m_loopFunc = func;
		doLoop();
	}
	void doLoop(){
		if( m_loopFunc != Callback<void()>() )
			queueDraw( Callback<void()>(), true );
	}
	void breakLoop(){
		m_loopFunc = {};
	}
};


Signal0 g_cameraMoved_callbacks;

void AddCameraMovedCallback( const SignalHandler& handler ){
	g_cameraMoved_callbacks.connectLast( handler );
}

void CameraMovedNotify(){
	g_cameraMoved_callbacks();
}


struct camwindow_globals_private_t
{
	int m_nMoveSpeed = 500;
	int m_q3MoveSpeed = 500;   // Q3Radiant drive: units a second at full deflection, and while D/C are held
	float m_q3TurnSpeed = 90;  // Q3Radiant drive: degrees a second at full deflection, and while A/Z are held
	int m_time_toMaxSpeed = 200;
	int m_nScrollMoveSpeed = 100;
	bool m_bZoomToPointer = true;
	float m_strafeSpeed = 1;
	float m_angleSpeed = 3;
	bool m_bCamInverseMouse = false;
	bool m_bQ3Mouse = false; // Q3Radiant: holding the right button drives the camera by the cursor's offset from the centre
	bool m_bCamDiscrete = true;
	bool m_bCubicClipping = false;
	int m_strafeMode = 3;
	bool m_bFaceWire = true;
	bool m_bOutlineModels = false;
	bool m_bRenderFog = false; // the map's env_fog_controller fogs the 3D view
	bool m_bShowFps = true; // frames per second in the top right corner
	bool m_bRenderSkybox = true; // tools/toolsskybox faces show the worldspawn's skyname // "Glow selection": selected model entities outlined, not overlaid
	bool m_bFaceFill = true;
	int m_MSAA = 8;
	bool m_bShowWorkzone = true;
	bool m_bShowSize = true;
};

camwindow_globals_private_t g_camwindow_globals_private;


const Matrix4 g_opengl2radiant(
	 0, 0,-1, 0,
	-1, 0, 0, 0,
	 0, 1, 0, 0,
	 0, 0, 0, 1
	);

const Matrix4 g_radiant2opengl(
	 0,-1, 0, 0,
	 0, 0, 1, 0,
	-1, 0, 0, 0,
	 0, 0, 0, 1
	);

struct camera_t;
void Camera_mouseMove( camera_t& camera, int x, int y, const QMouseEvent& event );

struct MotionDeltaValues {
	int x;
	int y;
	MouseMoveEventStorage mouseMoveEvent;
	MotionDeltaValues( int x_, int y_, const QMouseEvent& mouseMoveEvent_ ) :
		x( x_ ), y( y_ ), mouseMoveEvent( mouseMoveEvent_ ) {
	}
};

enum camera_draw_mode
{
	cd_wire = 0,
	cd_solid = 1,
	cd_texture = 2,
	cd_texture_plus_wire = 3,
	cd_lighting = 4
};
const int camera_draw_mode_count = 5;

struct camera_t
{
	int width, height;

	Vector3 origin;
	Vector3 angles;

	Vector3 color; // background

	Vector3 forward, right; // move matrix (TTimo: used to have up but it was not updated)
	Vector3 vup, vpn, vright; // view matrix (taken from the modelview matrix)

	Matrix4 projection;
	Matrix4 modelview;

	bool m_strafe; // true when in strafemode toggled by the ctrl-key
	bool m_strafe_forward; // true when in strafemode by ctrl-key and shift is pressed for forward strafing
	bool m_strafe_forward_invert; //silly option to invert forward strafing to support old fegs
	bool m_orbit = false;
	Vector3 m_orbit_center;
	Vector3 m_orbit_initial_pos;
	int m_orbit_offset = 0;
	int m_focus_offset = 0;

	unsigned int movementflags; // movement flags
	Timer m_keycontrol_timer;
	float m_keymove_speed_current;


	static float fieldOfView;
	static const float near_z;

	DeferredMotionDelta2 m_mouseMove;

	View* m_view;
	Callback<void()> m_update;
	IdleDraw2 m_idleDraw;

	Callback<void(const MotionDeltaValues&)> m_update_motion_freemove;

	static camera_draw_mode draw_mode;

	camera_t( View* view, const Callback<void()>& update, const Callback<void(const MotionDeltaValues&)>& update_motion_freemove ) :
		width( 0 ),
		height( 0 ),
		origin( 0, 0, 0 ),
		angles( 0, 0, 0 ),
		color( 0, 0, 0 ),
		movementflags( 0 ),
		m_keymove_speed_current( 0 ),
		m_mouseMove( [this]( int x, int y, const QMouseEvent& event ){ Camera_mouseMove( *this, x, y, event ); } ),
		m_view( view ),
		m_update( update ),
		m_idleDraw( update ),
		m_update_motion_freemove( update_motion_freemove ){
	}
};

float camera_t::fieldOfView = 100.0f;
const float camera_t::near_z = 1;
camera_draw_mode camera_t::draw_mode = cd_texture;

inline Matrix4 projection_for_camera( float near_z, float far_z, float fieldOfView, int width, int height ){
	float half_width = near_z * tan( degrees_to_radians( fieldOfView * 0.5 ) );
	const bool swap = height > width;
	if( swap )
		std::swap( width, height );
	float half_height = half_width * ( static_cast<float>( height ) / static_cast<float>( width ) );
	if( swap )
		std::swap( half_width, half_height );

	return matrix4_frustum(
	           -half_width,
	           half_width,
	           -half_height,
	           half_height,
	           near_z,
	           far_z
	       );
}

float Camera_getFarClipPlane( camera_t& camera ){
	return ( g_camwindow_globals_private.m_bCubicClipping )
	       ? pow( 2.0, ( g_camwindow_globals.m_nCubicScale + 7 ) / 2.0 )
	       : ( ( g_MaxWorldCoord - g_MinWorldCoord ) * sqrt( 3 ) );
}

void Camera_updateProjection( camera_t& camera ){
	float farClip = Camera_getFarClipPlane( camera );
	//~near_z = farClip / 4096.0f
	camera.projection = projection_for_camera( camera_t::near_z, farClip, camera_t::fieldOfView, camera.width, camera.height );

	camera.m_view->Construct( camera.projection, camera.modelview, camera.width, camera.height );
}

void Camera_updateVectors( camera_t& camera ){
	for ( int i = 0; i < 3; ++i )
	{
		camera.vright[i] = camera.modelview[( i << 2 ) + 0];
		camera.vup[i] = camera.modelview[( i << 2 ) + 1];
		camera.vpn[i] = camera.modelview[( i << 2 ) + 2];
	}
}

void Camera_updateModelview( camera_t& camera ){
	camera.modelview = g_matrix4_identity;

	// roll, pitch, yaw
	Vector3 radiant_eulerXYZ( 0, -camera.angles[CAMERA_PITCH], camera.angles[CAMERA_YAW] );

	matrix4_translate_by_vec3( camera.modelview, camera.origin );
	matrix4_rotate_by_euler_xyz_degrees( camera.modelview, radiant_eulerXYZ );
	matrix4_multiply_by_matrix4( camera.modelview, g_radiant2opengl );
	matrix4_affine_invert( camera.modelview );

	Camera_updateVectors( camera );

	camera.m_view->Construct( camera.projection, camera.modelview, camera.width, camera.height );
}


void Camera_Move_updateAxes( camera_t& camera ){
	double ya = degrees_to_radians( camera.angles[CAMERA_YAW] );

	// the movement matrix is kept 2d
	camera.forward[0] = cos( ya );
	camera.forward[1] = sin( ya );
	camera.forward[2] = 0;
	camera.right[0] = camera.forward[1];
	camera.right[1] = -camera.forward[0];
}

void Camera_Freemove_updateAxes( camera_t& camera ){
	camera.right = camera.vright;
	camera.forward = vector3_negated( camera.vpn );
}

const Vector3& Camera_getOrigin( camera_t& camera ){
	return camera.origin;
}

void Camera_setOrigin( camera_t& camera, const Vector3& origin ){
	camera.origin = origin;
	Camera_updateModelview( camera );
	camera.m_update();
	CameraMovedNotify();
}

const Vector3& Camera_getAngles( camera_t& camera ){
	return camera.angles;
}

void Camera_setAngles( camera_t& camera, const Vector3& angles ){
	camera.angles = angles;
	Camera_updateModelview( camera );
	camera.m_update();
	CameraMovedNotify();
}


// Q3Radiant's right-button drive (its Cam_MouseControl): the cursor above / below the centre moves forward / back, left /
// right of it turns, faster the further out; called on a timer while the button is held. pitch / lift: -1, 0, 1 for the
// look up/down and move up/down keys held meanwhile. strafe (Ctrl held, as Q3Radiant's Ctrl+right button): left / right
// of the centre slides sideways, above / below it rises / sinks, without turning
void Camera_Q3MouseControl( camera_t& camera, float x, float y, int pitch, int lift, bool strafe ){
	float xf = ( x - camera.width / 2.f ) / ( camera.width / 2.f );
	const float yf = ( y - camera.height / 2.f ) / ( camera.height / 2.f );
	if ( strafe ) {
		const auto dead = []( float f ){ return f < 0 ? std::min( f + 0.1f, 0.f ) : std::max( f - 0.1f, 0.f ); };
		const float dt = 0.016f;
		Camera_Move_updateAxes( camera );
		camera.origin += camera.right * ( dead( xf ) * dt * g_camwindow_globals_private.m_q3MoveSpeed );
		camera.origin[2] -= dead( yf ) * dt * g_camwindow_globals_private.m_q3MoveSpeed; // above the centre: up
		xf = 0; // no turning; the keys below still act
	}
	xf *= 1.0f - std::fabs( yf );
	xf = xf < 0 ? std::min( xf + 0.1f, 0.f ) : std::max( xf - 0.1f, 0.f ); // a dead zone around the centre line
	const float dt = 0.016f; // the timer's tick: full deflection is the Q3 move speed in units and the Q3 turn speed in degrees a second
	camera.angles[CAMERA_YAW] -= xf * dt * g_camwindow_globals_private.m_q3TurnSpeed;
	Camera_Move_updateAxes( camera ); // forward along the new yaw, kept level as in Q3Radiant (was left from before)
	if ( !strafe )
		camera.origin -= camera.forward * ( yf * dt * g_camwindow_globals_private.m_q3MoveSpeed ); // above the centre: forward
	camera.angles[CAMERA_PITCH] = std::clamp( camera.angles[CAMERA_PITCH] + pitch * dt * g_camwindow_globals_private.m_q3TurnSpeed, -90.f, 90.f );
	camera.origin[2] += lift * dt * g_camwindow_globals_private.m_q3MoveSpeed;
	Camera_updateModelview( camera );
	camera.m_update();
	CameraMovedNotify();
}

void Camera_FreeMove( camera_t& camera, int dx, int dy ){
	// free strafe mode, toggled by the ctrl key with optional shift for forward movement
	if ( camera.m_strafe ) {
		const float speed = g_camwindow_globals_private.m_strafeSpeed;
		camera.origin -= camera.vright * speed * dx;
		if ( camera.m_strafe_forward )
			camera.origin += camera.vpn * speed * dy * ( camera.m_strafe_forward_invert ? 1 : -1 );
		else
			camera.origin += camera.vup * speed * dy;
	}
	else // free rotation
	{
		const float dtime = 0.0333333f;
		Vector3 angles0( camera.angles );

		if ( g_camwindow_globals_private.m_bCamInverseMouse ) {
			camera.angles[CAMERA_PITCH] -= dy * dtime * g_camwindow_globals_private.m_angleSpeed;
		}
		else{
			camera.angles[CAMERA_PITCH] += dy * dtime * g_camwindow_globals_private.m_angleSpeed;
		}

		camera.angles[CAMERA_YAW] += dx * dtime * g_camwindow_globals_private.m_angleSpeed;

		camera.angles[CAMERA_PITCH] = std::clamp( camera.angles[CAMERA_PITCH], -90.f, 90.f );

		if ( camera.angles[CAMERA_YAW] >= 360 ) {
			camera.angles[CAMERA_YAW] -= 360;
		}
		else if ( camera.angles[CAMERA_YAW] <= 0 ) {
			camera.angles[CAMERA_YAW] += 360;
		}

		if( camera.m_orbit ){
#if 0
			const Vector3 radangles( euler_degrees_to_radians( camera.angles ) );
			const Vector3 viewdir( cos( radangles[1] ) * cos( radangles[0] ),
			                       sin( radangles[1] ) * cos( radangles[0] ),
			                       sin( radangles[0] )
			                     );
			const float len = vector3_length( camera.origin - camera.m_orbit_center );
			camera.origin = camera.m_orbit_center - viewdir * len;
#else
			Matrix4 rot0 = matrix4_rotation_for_euler_xyz_degrees( Vector3( 0, -angles0[CAMERA_PITCH], angles0[CAMERA_YAW] ) );
			matrix4_affine_invert( rot0 );
			Matrix4 rot1 = matrix4_rotation_for_euler_xyz_degrees( Vector3( 0, -camera.angles[CAMERA_PITCH], camera.angles[CAMERA_YAW] ) );
			matrix4_multiply_by_matrix4( rot1, rot0 );

			Matrix4 mat = matrix4_translation_for_vec3( camera.m_orbit_center );
			matrix4_multiply_by_matrix4( mat, rot1 );
			matrix4_translate_by_vec3( mat, -camera.m_orbit_center );

			camera.origin = matrix4_transformed_point( mat, camera.origin );
#endif
		}
	}

	Camera_updateModelview( camera );
	Camera_Freemove_updateAxes( camera );
}


void Camera_mouseMove( camera_t& camera, int x, int y, const QMouseEvent& event ){
	//globalOutputStream() << "mousemove... ";
	Camera_FreeMove( camera, -x, -y );
	camera.m_update_motion_freemove( MotionDeltaValues( x, y, event ) );
	CameraMovedNotify();
}

const unsigned int MOVE_NONE = 0;
const unsigned int MOVE_FORWARD = 1 << 0;
const unsigned int MOVE_BACK = 1 << 1;
const unsigned int MOVE_ROTRIGHT = 1 << 2;
const unsigned int MOVE_ROTLEFT = 1 << 3;
const unsigned int MOVE_STRAFERIGHT = 1 << 4;
const unsigned int MOVE_STRAFELEFT = 1 << 5;
const unsigned int MOVE_UP = 1 << 6;
const unsigned int MOVE_DOWN = 1 << 7;
const unsigned int MOVE_PITCHUP = 1 << 8;
const unsigned int MOVE_PITCHDOWN = 1 << 9;
const unsigned int MOVE_FOCUS = 1 << 10;
const unsigned int MOVE_ALL = MOVE_FORWARD | MOVE_BACK | MOVE_ROTRIGHT | MOVE_ROTLEFT | MOVE_STRAFERIGHT | MOVE_STRAFELEFT | MOVE_UP | MOVE_DOWN | MOVE_PITCHUP | MOVE_PITCHDOWN | MOVE_FOCUS;

Vector3 Camera_getFocusPos( camera_t& camera );

void Cam_KeyControl( camera_t& camera, float dtime ){
	// Update angles
	const float dangle = 25.f * dtime * g_camwindow_globals_private.m_angleSpeed;
	if ( camera.movementflags & MOVE_ROTLEFT ) {
		camera.angles[CAMERA_YAW] += dangle;
	}
	if ( camera.movementflags & MOVE_ROTRIGHT ) {
		camera.angles[CAMERA_YAW] -= dangle;
	}
	if ( camera.movementflags & MOVE_PITCHUP ) {
		camera.angles[CAMERA_PITCH] = std::min( camera.angles[CAMERA_PITCH] + dangle, 90.f );
	}
	if ( camera.movementflags & MOVE_PITCHDOWN ) {
		camera.angles[CAMERA_PITCH] = std::max( camera.angles[CAMERA_PITCH] - dangle, -90.f );
	}

	Camera_updateModelview( camera );
	Camera_Freemove_updateAxes( camera );

	if( g_camwindow_globals_private.m_time_toMaxSpeed == 0 ){
		camera.m_keymove_speed_current = g_camwindow_globals_private.m_nMoveSpeed;
	}
	else{ /* accelerate */
		camera.m_keymove_speed_current = std::min( camera.m_keymove_speed_current
		                                           + g_camwindow_globals_private.m_nMoveSpeed * dtime
		                                           / g_camwindow_globals_private.m_time_toMaxSpeed * 1000,
		                                           static_cast<float>( g_camwindow_globals_private.m_nMoveSpeed ) );
	}
	const float dpos = dtime * camera.m_keymove_speed_current;
	// Update position
	if ( camera.movementflags & MOVE_FORWARD ) {
		camera.origin += camera.forward * dpos;
	}
	if ( camera.movementflags & MOVE_BACK ) {
		camera.origin -= camera.forward * dpos;
	}
	if ( camera.movementflags & MOVE_STRAFERIGHT ) {
		camera.origin += camera.right * dpos;
	}
	if ( camera.movementflags & MOVE_STRAFELEFT ) {
		camera.origin -= camera.right * dpos;
	}
	if ( camera.movementflags & MOVE_UP ) {
		camera.origin += g_vector3_axis_z * dpos;
	}
	if ( camera.movementflags & MOVE_DOWN ) {
		camera.origin -= g_vector3_axis_z * dpos;
	}
	if ( camera.movementflags & MOVE_FOCUS ) {
		camera.origin = Camera_getFocusPos( camera );
	}

	Camera_updateModelview( camera );
}

void Camera_keyMove( camera_t& camera ){
	//globalOutputStream() << "keymove... ";
	float time_seconds = camera.m_keycontrol_timer.elapsed_sec();
	if( time_seconds == 0 ) /* some reasonable move at the very start */
		time_seconds = 0.008f;
	camera.m_keycontrol_timer.start();

	Cam_KeyControl( camera, time_seconds );

	CameraMovedNotify();
}

void Camera_setMovementFlags( camera_t& camera, unsigned int mask ){
	if ( ( ~camera.movementflags & mask ) != 0 && camera.movementflags == 0 ) {
		camera.m_idleDraw.startLoop( ReferenceCaller<camera_t, void(), Camera_keyMove>( camera ) );
		camera.m_keycontrol_timer.start();
		camera.m_keymove_speed_current = 0;
	}
	camera.movementflags |= mask;
}
void Camera_clearMovementFlags( camera_t& camera, unsigned int mask ){
	if ( ( camera.movementflags & ~mask ) == 0 && camera.movementflags != 0 ) {
		camera.m_idleDraw.breakLoop();
	}
	camera.movementflags &= ~mask;
}

void Camera_MoveForward_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_FORWARD );
}
void Camera_MoveForward_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_FORWARD );
}
void Camera_MoveBack_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_BACK );
}
void Camera_MoveBack_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_BACK );
}

void Camera_MoveLeft_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_STRAFELEFT );
}
void Camera_MoveLeft_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_STRAFELEFT );
}
void Camera_MoveRight_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_STRAFERIGHT );
}
void Camera_MoveRight_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_STRAFERIGHT );
}

void Camera_MoveUp_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_UP );
}
void Camera_MoveUp_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_UP );
}
void Camera_MoveDown_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_DOWN );
}
void Camera_MoveDown_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_DOWN );
}

void Camera_RotateLeft_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_ROTLEFT );
}
void Camera_RotateLeft_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_ROTLEFT );
}
void Camera_RotateRight_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_ROTRIGHT );
}
void Camera_RotateRight_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_ROTRIGHT );
}

void Camera_PitchUp_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_PITCHUP );
}
void Camera_PitchUp_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_PITCHUP );
}
void Camera_PitchDown_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_PITCHDOWN );
}
void Camera_PitchDown_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_PITCHDOWN );
}

void Camera_Focus_KeyDown( camera_t& camera ){
	Camera_setMovementFlags( camera, MOVE_FOCUS );
	camera.m_focus_offset = 0;
}
void Camera_Focus_KeyUp( camera_t& camera ){
	Camera_clearMovementFlags( camera, MOVE_FOCUS );
	camera.m_focus_offset = 0;
}

typedef ReferenceCaller<camera_t, void(), &Camera_MoveForward_KeyDown> FreeMoveCameraMoveForwardKeyDownCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveForward_KeyUp> FreeMoveCameraMoveForwardKeyUpCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveBack_KeyDown> FreeMoveCameraMoveBackKeyDownCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveBack_KeyUp> FreeMoveCameraMoveBackKeyUpCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveLeft_KeyDown> FreeMoveCameraMoveLeftKeyDownCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveLeft_KeyUp> FreeMoveCameraMoveLeftKeyUpCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveRight_KeyDown> FreeMoveCameraMoveRightKeyDownCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveRight_KeyUp> FreeMoveCameraMoveRightKeyUpCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveUp_KeyDown> FreeMoveCameraMoveUpKeyDownCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveUp_KeyUp> FreeMoveCameraMoveUpKeyUpCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveDown_KeyDown> FreeMoveCameraMoveDownKeyDownCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_MoveDown_KeyUp> FreeMoveCameraMoveDownKeyUpCaller;

typedef ReferenceCaller<camera_t, void(), &Camera_Focus_KeyDown> FreeMoveCameraFocusKeyDownCaller;
typedef ReferenceCaller<camera_t, void(), &Camera_Focus_KeyUp> FreeMoveCameraFocusKeyUpCaller;

#define SPEED_MOVE 32
#define SPEED_TURN 22.5
#define CAM_MIN_SPEED 50
#define CAM_MAX_SPEED 9999
#define CAM_SPEED_STEP 250

void Camera_MoveForward_Discrete( camera_t& camera ){
	Camera_Move_updateAxes( camera );
	Camera_setOrigin( camera, vector3_added( Camera_getOrigin( camera ), vector3_scaled( camera.forward, SPEED_MOVE ) ) );
}
void Camera_MoveBack_Discrete( camera_t& camera ){
	Camera_Move_updateAxes( camera );
	Camera_setOrigin( camera, vector3_added( Camera_getOrigin( camera ), vector3_scaled( camera.forward, -SPEED_MOVE ) ) );
}

void Camera_MoveUp_Discrete( camera_t& camera ){
	Vector3 origin( Camera_getOrigin( camera ) );
	origin[2] += SPEED_MOVE;
	Camera_setOrigin( camera, origin );
}
void Camera_MoveDown_Discrete( camera_t& camera ){
	Vector3 origin( Camera_getOrigin( camera ) );
	origin[2] -= SPEED_MOVE;
	Camera_setOrigin( camera, origin );
}

void Camera_MoveLeft_Discrete( camera_t& camera ){
	Camera_Move_updateAxes( camera );
	Camera_setOrigin( camera, vector3_added( Camera_getOrigin( camera ), vector3_scaled( camera.right, -SPEED_MOVE ) ) );
}
void Camera_MoveRight_Discrete( camera_t& camera ){
	Camera_Move_updateAxes( camera );
	Camera_setOrigin( camera, vector3_added( Camera_getOrigin( camera ), vector3_scaled( camera.right, SPEED_MOVE ) ) );
}

void Camera_RotateLeft_Discrete( camera_t& camera ){
	Vector3 angles( Camera_getAngles( camera ) );
	angles[CAMERA_YAW] += SPEED_TURN;
	Camera_setAngles( camera, angles );
}
void Camera_RotateRight_Discrete( camera_t& camera ){
	Vector3 angles( Camera_getAngles( camera ) );
	angles[CAMERA_YAW] -= SPEED_TURN;
	Camera_setAngles( camera, angles );
}

void Camera_PitchUp_Discrete( camera_t& camera ){
	Vector3 angles( Camera_getAngles( camera ) );
	angles[CAMERA_PITCH] += SPEED_TURN;
	if ( angles[CAMERA_PITCH] > 90 ) {
		angles[CAMERA_PITCH] = 90;
	}
	Camera_setAngles( camera, angles );
}
void Camera_PitchDown_Discrete( camera_t& camera ){
	Vector3 angles( Camera_getAngles( camera ) );
	angles[CAMERA_PITCH] -= SPEED_TURN;
	if ( angles[CAMERA_PITCH] < -90 ) {
		angles[CAMERA_PITCH] = -90;
	}
	Camera_setAngles( camera, angles );
}


class RadiantCameraView : public CameraView
{
	camera_t& m_camera;
	View* m_view;
	Callback<void()> m_update;
public:
	RadiantCameraView( camera_t& camera, View* view, const Callback<void()>& update ) : m_camera( camera ), m_view( view ), m_update( update ){
	}
	void update(){
		m_view->Construct( m_camera.projection, m_camera.modelview, m_camera.width, m_camera.height );
		m_update();
	}
	void setModelview( const Matrix4& modelview ) override {
		m_camera.modelview = modelview;
		matrix4_multiply_by_matrix4( m_camera.modelview, g_radiant2opengl );
		matrix4_affine_invert( m_camera.modelview );
		Camera_updateVectors( m_camera );
		update();
	}
	void setFieldOfView( float fieldOfView ) override {
		float farClip = Camera_getFarClipPlane( m_camera );
		m_camera.projection = projection_for_camera( camera_t::near_z, farClip, fieldOfView, m_camera.width, m_camera.height );
		update();
	}
};


static void Camera_motionDelta( int x, int y, const QMouseEvent *event, camera_t& cam ){
	cam.m_mouseMove.motion_delta( x, y, event );
	cam.m_idleDraw.queueDraw( DeferredMotionDelta2::InvokeCaller( cam.m_mouseMove ), true );

	cam.m_orbit = ( event->modifiers() & Qt::KeyboardModifier::AltModifier ) && ( event->buttons() & Qt::MouseButton::RightButton );
	if( cam.m_orbit ){
		cam.m_strafe = false;
		return;
	}

	cam.m_strafe_forward_invert = false;

	switch ( g_camwindow_globals_private.m_strafeMode )
	{
	case 0:
		cam.m_strafe = false;
		break;
	case 1:
		cam.m_strafe = ( event->modifiers() & Qt::KeyboardModifier::ControlModifier ) || ( event->buttons() & Qt::MouseButton::RightButton );
		cam.m_strafe_forward = false;
		break;
	case 2:
		cam.m_strafe = ( event->modifiers() & Qt::KeyboardModifier::ControlModifier ) || ( event->buttons() & Qt::MouseButton::RightButton );
		cam.m_strafe_forward = true;
		break;
	case 4:
		cam.m_strafe_forward_invert = true; // fall through
	default: /* 3 & 4 */
		cam.m_strafe = ( event->modifiers() & Qt::KeyboardModifier::ControlModifier ) || ( event->buttons() & Qt::MouseButton::RightButton ) || ( event->modifiers() & Qt::KeyboardModifier::ShiftModifier );
		cam.m_strafe_forward = ( event->modifiers() & Qt::KeyboardModifier::ShiftModifier ) != 0;
		break;
	}

	if( ( event->buttons() & Qt::MouseButton::LeftButton ) != 0 && g_camwindow_globals_private.m_strafeMode != 0 ){
		cam.m_strafe = true;
		cam.m_strafe_forward = false;
	}
}

#include "stream/stringstream.h"

class CamDrawSize
{
	Vector3 _extents;
	RenderTextLabel m_labels[3];
public:
	CamDrawSize() : _extents( -99.9f, -99.9f, -99.9f ){
	}
	void render( Renderer& renderer, Shader* shader, const View& view ){
		const AABB bounds = GlobalSelectionSystem().getBoundsSelected();
		if( bounds.extents.x() != 0 || bounds.extents.y() != 0 || bounds.extents.z() != 0 ){
			renderer.SetState( shader, Renderer::eFullMaterials );

			Vector4 points[3] = { Vector4( bounds.origin - g_vector3_axes[1] * bounds.extents - g_vector3_axes[2] * bounds.extents, 1 ),
			                      Vector4( bounds.origin - g_vector3_axes[0] * bounds.extents - g_vector3_axes[2] * bounds.extents, 1 ),
			                      Vector4( bounds.origin - g_vector3_axes[0] * bounds.extents - g_vector3_axes[1] * bounds.extents, 1 ),
			                    };
			for( std::size_t i = 0; i < 3; ++i ){
				matrix4_transform_vector4( view.GetViewMatrix(), points[i] );
				points[i].x() /= points[i].w();
				points[i].y() /= points[i].w();
//				points[i].z() /= points[i].w();
				matrix4_transform_vector4( view.GetViewport(), points[i] );
			}

			for( std::size_t i = 0; i < 3; ++i ){
				if( points[i].w() > 0.005f ){
					updateTex( i, bounds.extents[i] );
					m_labels[i].screenPos = points[i].vec3().vec2();
					renderer.addRenderable( m_labels[i], g_matrix4_identity );
				}
			}
		}
	}
private:
	const Vector3 getColor( const std::size_t i ) const {
		switch ( i )
		{
		case 0:
			return Vector3( g_colour_x.r, g_colour_x.g, g_colour_x.b ) / 255.f;
		case 1:
			return Vector3( g_colour_y.r, g_colour_y.g, g_colour_y.b ) / 255.f;
		default:
			return Vector3( g_colour_z.r, 178, g_colour_z.b ) / 255.f; //hack to make default blue visible better
		}
	}
	void updateTex( const std::size_t i, const float extent ){
		if( extent != _extents[i] ){
			_extents[i] = extent;
			m_labels[i].texFree();
			m_labels[i].texAlloc( StringStream<16>( extent * 2 ), getColor( i ) );
		}
	}
};

#include "grid.h"
class RenderableCamWorkzone : public OpenGLRenderable
{
	mutable std::array<Vector3, 9999> m_verticesarr[3];
	mutable std::array<GLboolean, 9999> m_edgearr[3];
	mutable std::array<Colour4b, 9999> m_colorarr0[3];
	mutable std::array<Colour4b, 9999> m_colorarr1[3];
public:
	void render( RenderStateFlags state ) const override {
		gl().glEnableClientState( GL_EDGE_FLAG_ARRAY );

		const AABB bounds = GlobalSelectionSystem().getBoundsSelected();

		for( std::size_t i = 0; i < 3; ++i ){
			const std::size_t i2 = ( i + 1 ) % 3;
			const std::size_t i3 = ( i + 2 ) % 3;
//			const Vector3 normal = g_vector3_axes[i];
			const float offset = 1024;
			std::vector<Vector3> points;
			points.reserve( 4 );
			points.push_back( bounds.origin + g_vector3_axes[i2] * bounds.extents + g_vector3_axes[i3] * bounds.extents );
			if( bounds.extents[i2] != 0 ){
				points.push_back( bounds.origin - g_vector3_axes[i2] * bounds.extents + g_vector3_axes[i3] * bounds.extents );
			}
			if( bounds.extents[i3] != 0 ){
				points.push_back( bounds.origin + g_vector3_axes[i2] * bounds.extents - g_vector3_axes[i3] * bounds.extents );
				if( bounds.extents[i2] != 0 ){
					points.push_back( bounds.origin - g_vector3_axes[i2] * bounds.extents - g_vector3_axes[i3] * bounds.extents );
				}
			}

			float grid = GetGridSize();
			std::size_t approx_count = ( std::max( 0.f, bounds.extents[i] ) + offset ) * 4 / grid + 8;
			if( approx_count > m_verticesarr->size() ){ // prevent overlow
				approx_count = m_verticesarr->size();
				grid = ( std::max( 0.f, bounds.extents[i] ) + offset ) * 4 / ( approx_count - 8 ); // adjust grid accordingly
				grid = std::exp2( std::ceil( std::log2( grid ) ) ); // round to next PoT
			}

			auto& verticesarr( m_verticesarr[i] );
			auto& edgearr( m_edgearr[i] );
			auto& colorarr0( m_colorarr0[i] );
			auto& colorarr1( m_colorarr1[i] );

			float coord = float_snapped( bounds.origin[i] - std::max( 0.f, bounds.extents[i] ) - offset, grid );
//			const float coord_end = float_snapped( bounds.origin[i] + std::max( 0.f, bounds.extents[i] ) + offset, grid ) + 0.1f;
			const bool start0 = float_snapped( coord, grid * 2 ) == coord;
			std::size_t count = 0;

			for( ; count < approx_count - 4; count += 4 ){
				verticesarr[count][i] =
				verticesarr[count + 1][i] = coord;
				const float alpha = std::clamp( ( offset + bounds.extents[i] - std::fabs( coord - bounds.origin[i] ) ) / offset, 0.f, 1.f );
				colorarr0[count] = colorarr0[count + 1] = Colour4b( 255, 0, 0, alpha * 255 );
				colorarr1[count] = colorarr1[count + 1] = Colour4b( 255, 255, 255, alpha * 255 );
				coord += grid;
				verticesarr[count + 2][i] =
				verticesarr[count + 3][i] = coord;
				const float alpha2 = std::clamp( ( offset + bounds.extents[i] - std::fabs( coord - bounds.origin[i] ) ) / offset, 0.f, 1.f );
				colorarr0[count + 2] = colorarr0[count + 3] = Colour4b( 255, 0, 0, alpha2 * 255 );
				colorarr1[count + 2] = colorarr1[count + 3] = Colour4b( 255, 255, 255, alpha2 * 255 );
				coord += grid;
				edgearr[count] =
				edgearr[count + 2] = GL_FALSE;
				edgearr[count + 1] =
				edgearr[count + 3] = GL_TRUE;
			}

			if( points.size() == 1 ){
				points.push_back( points[0] + g_vector3_axes[i2] * 8 );
				for( std::size_t k = 0; k < count; k += 4 ){
					edgearr[k + 1] = GL_FALSE;
				}
			}

			gl().glVertexPointer( 3, GL_FLOAT, sizeof( Vector3 ), verticesarr.data()->data() );
			gl().glEdgeFlagPointer( sizeof( GLboolean ), edgearr.data() );
			for( std::vector<Vector3>::const_iterator j = points.begin(); j != points.end(); ++++j ){
				const std::vector<Vector3>::const_iterator jj = j + 1;
				for( std::size_t k = 0; k < count; k += 4 ){
					verticesarr[k][i2] = ( *j )[i2];
					verticesarr[k][i3] = ( *j )[i3];
					verticesarr[k + 1][i2] = ( *jj )[i2];
					verticesarr[k + 1][i3] = ( *jj )[i3];
					verticesarr[k + 2][i2] = ( *jj )[i2];
					verticesarr[k + 2][i3] = ( *jj )[i3];
					verticesarr[k + 3][i2] = ( *j )[i2];
					verticesarr[k + 3][i3] = ( *j )[i3];
				}

				gl().glPolygonOffset( -2, 2 );
				gl().glColorPointer( 4, GL_UNSIGNED_BYTE, sizeof( Colour4b ), colorarr0.data() );
				gl().glDrawArrays( GL_QUADS, start0? 0 : 2, GLsizei( count - ( start0? 4 : 2 ) ) );

				gl().glPolygonOffset( 1, -1 );
				gl().glColorPointer( 4, GL_UNSIGNED_BYTE, sizeof( Colour4b ), colorarr1.data() );
				gl().glDrawArrays( GL_QUADS, start0? 2 : 0, GLsizei( count - ( start0? 2 : 4 ) ) );
				gl().glPolygonOffset( -1, 1 ); // restore default
			}
		}

		gl().glDisableClientState( GL_EDGE_FLAG_ARRAY );
	}

	void render( Renderer& renderer, Shader* shader ) const {
		renderer.SetState( shader, Renderer::eFullMaterials );
		renderer.addRenderable( *this, g_matrix4_identity );
	}
};





class CamWnd
{
	View m_view;
	camera_t m_Camera;
	RadiantCameraView m_cameraview;
#if 0
	int m_PositionDragCursorX;
	int m_PositionDragCursorY;
#endif

	static Shader* m_state_select0;
	static Shader* m_state_select1;
	static Shader* m_state_outline;
	static Shader* m_state_gamedepth;
	static Shader* m_state_wire;
	static Shader* m_state_facewire;
	static Shader* m_state_workzone;
	static Shader* m_state_text;

	FreezePointer m_freezePointer;

	CamDrawSize m_draw_size;
	RenderableCamWorkzone m_draw_workzone;

public:
	QWidget* m_gl_widget;
	QWidget* m_parent;

	SelectionSystemWindowObserver* m_window_observer;
	XORRectangle m_XORRectangle;
	rect_t m_XORRect;

	DeferredDraw m_deferredDraw;
	DeferredMotion2 m_deferred_motion;

	Timer m_render_time;

	CamWnd();
	~CamWnd();

	bool m_drawing;
	void queue_draw(){
		//ASSERT_MESSAGE( !m_drawing, "CamWnd::queue_draw(): called while draw is already in progress" );
		if ( m_drawing ) {
			return;
		}
		//globalOutputStream() << "queue... ";
		m_deferredDraw.draw();
	}
	void draw();

	static void captureStates(){
		m_state_text = GlobalShaderCache().capture( "$TEXT" );
		m_state_workzone = GlobalShaderCache().capture( "$CAM_WORKZONE" );
		m_state_facewire = GlobalShaderCache().capture( "$CAM_FACEWIRE" );
		m_state_wire = GlobalShaderCache().capture( "$CAM_WIRE" );
		m_state_select0 = GlobalShaderCache().capture( "$CAM_OVERLAY" );
		m_state_select1 = GlobalShaderCache().capture( "$CAM_HIGHLIGHT" );
		m_state_outline = GlobalShaderCache().capture( "$CAM_OUTLINE" );
		m_state_gamedepth = GlobalShaderCache().capture( "$GAME_DEPTH" );
	}
	static void releaseStates(){
		GlobalShaderCache().release( "$GAME_DEPTH" );
		GlobalShaderCache().release( "$CAM_OUTLINE" );
		GlobalShaderCache().release( "$CAM_HIGHLIGHT" );
		GlobalShaderCache().release( "$CAM_OVERLAY" );
		GlobalShaderCache().release( "$CAM_WIRE" );
		GlobalShaderCache().release( "$CAM_FACEWIRE" );
		GlobalShaderCache().release( "$CAM_WORKZONE" );
		GlobalShaderCache().release( "$TEXT" );
	}

	camera_t& getCamera(){
		return m_Camera;
	}

	void BenchMark();
	void Cam_ChangeFloor( bool up );

	void DisableFreeMove();
	void EnableFreeMove();
	bool m_bFreeMove;
	bool m_bFreeMove_entering;

	CameraView& getCameraView(){
		return m_cameraview;
	}

	Timer m_rightClickTimer;
	float m_rightClickMove;

	void selection_motion_freemove( const MotionDeltaValues& delta );

	bool m_drawRequired{}; // whether complete redraw is required, or just overlay update is enough
private:
	void Cam_Draw();
};

Shader* CamWnd::m_state_select0 = 0;
Shader* CamWnd::m_state_select1 = 0;
Shader* CamWnd::m_state_outline = 0;
Shader* CamWnd::m_state_gamedepth = 0;
Shader* CamWnd::m_state_wire = 0;
Shader* CamWnd::m_state_facewire = 0;
Shader* CamWnd::m_state_workzone = 0;
Shader* CamWnd::m_state_text = 0;

CamWnd* NewCamWnd(){
	return new CamWnd;
}
void DeleteCamWnd( CamWnd* camwnd ){
	delete camwnd;
}

void CamWnd_constructStatic(){
	CamWnd::captureStates();
}

void CamWnd_destroyStatic(){
	CamWnd::releaseStates();
}

void CamWnd_reconstructStatic(){
	CamWnd_destroyStatic();
	CamWnd_constructStatic();
}

static CamWnd* g_camwnd = 0;

void GlobalCamera_setCamWnd( CamWnd& camwnd ){
	g_camwnd = &camwnd;
}


QWidget* CamWnd_getWidget( CamWnd& camwnd ){
	return camwnd.m_gl_widget;
}

ToggleShown g_camera_shown( true );

void CamWnd_Shown_Construct( QWidget* parent ){
	g_camera_shown.connect( parent );
}

void CamWnd_setParent( CamWnd& camwnd, QWidget* parent ){
	camwnd.m_parent = parent;
}

void CamWnd_Update( CamWnd& camwnd ){
	camwnd.m_drawRequired = true;
	camwnd.queue_draw();
}



camwindow_globals_t g_camwindow_globals;

const Vector3& Camera_getOrigin( CamWnd& camwnd ){
	return Camera_getOrigin( camwnd.getCamera() );
}

void Camera_setOrigin( CamWnd& camwnd, const Vector3& origin ){
	Camera_setOrigin( camwnd.getCamera(), origin );
}

const Vector3& Camera_getAngles( CamWnd& camwnd ){
	return Camera_getAngles( camwnd.getCamera() );
}

void Camera_setAngles( CamWnd& camwnd, const Vector3& angles ){
	Camera_setAngles( camwnd.getCamera(), angles );
}

const Vector3& Camera_getViewVector( CamWnd& camwnd ){
	return camwnd.getCamera().vpn;
}


// =============================================================================
// CamWnd class

void context_menu_show(){
	if( g_pParentWnd->ActiveXY() ){
		g_pParentWnd->ActiveXY()->OnContextMenu();
		g_bCamEntityMenu = true;
	}
}

/* GDK_2BUTTON_PRESS doesn't always work in this case, so... */
/* with Qt freezepointer interrupts internal doubleclick timer, so use custom one */
inline bool context_menu_try( const CamWnd& camwnd ){
	//globalOutputStream() << camwnd->m_rightClickTimer.elapsed_msec() << '\n';
	return camwnd.m_rightClickTimer.elapsed_msec() < 250;
	//doesn't work if cam redraw > 200msec (3x click works): gtk_widget_queue_draw proceeds after timer.start()
}

void camera_orbit_init( camera_t& cam, Vector2 xy ){
	xy.x() = ( ( 2.0f * xy.x() ) / cam.width ) - 1.0f; // window_to_normalised_device
	xy.y() = ( ( 2.0f * ( cam.height - 1 - xy.y() ) ) / cam.height ) - 1.0f;

	const Vector2 epsilon( 8.f / cam.width, 8.f / cam.height ); //device epsilon

	Scene_Intersect( *cam.m_view, xy, epsilon, cam.m_orbit_center );

	cam.m_orbit_initial_pos = cam.origin;
	cam.m_orbit_offset = 0;
	cam.m_orbit = true;
}

inline bool ORBIT_EVENT( const QMouseEvent& event ){
	return event.button() == Qt::MouseButton::RightButton && modifiers_for_state( event.modifiers() ) == c_modifierAlt;
}
inline bool M2_EVENT( const QMouseEvent& event ){
	return event.button() == Qt::MouseButton::RightButton && modifiers_for_state( event.modifiers() ) == c_modifierNone;
}

static void enable_freelook_button_press( const QMouseEvent& event, CamWnd& camwnd ){
	const bool m2    = M2_EVENT( event );
	const bool m2alt = ORBIT_EVENT( event );
	if ( m2 || m2alt ) {
		camwnd.m_bFreeMove_entering = true;
		if( m2 && context_menu_try( camwnd ) ){
			context_menu_show();
		}
		else{
			if( m2alt )
				camera_orbit_init( camwnd.getCamera(), Vector2( event.position().x(), event.position().y() ) );
			camwnd.EnableFreeMove();
			camwnd.m_rightClickTimer.start();
			camwnd.m_rightClickMove = 0;
		}
	}
}

static void disable_freelook_button_press( const QMouseEvent& event, CamWnd& camwnd ){
	const bool m2    = M2_EVENT( event );
	const bool m2alt = ORBIT_EVENT( event );
	if ( m2 || m2alt ) {
		camwnd.m_bFreeMove_entering = false;
		if( m2 && context_menu_try( camwnd ) ){
			camwnd.DisableFreeMove();
			context_menu_show();
		}
		else{
			if( m2alt )
				camera_orbit_init( camwnd.getCamera(), Vector2( event.position().x(), event.position().y() ) );
			camwnd.m_rightClickTimer.start();
			camwnd.m_rightClickMove = 0;
		}
	}
}

static void disable_freelook_button_release( const QMouseEvent& event, CamWnd& camwnd ){
	const bool m2    = M2_EVENT( event );
	const bool m2alt = ORBIT_EVENT( event );
	if ( m2 || m2alt ) {
		camwnd.getCamera().m_orbit = false;
		if( ( ( camwnd.m_rightClickTimer.elapsed_msec() < 300 && camwnd.m_rightClickMove < 56 ) == !camwnd.m_bFreeMove_entering ) ){
			camwnd.DisableFreeMove();
		}
	}
}


void camwnd_update_xor_rectangle( CamWnd& self, rect_t area ){
	self.m_XORRect = area;
	self.queue_draw();
 }


static void selection_button_press( const QMouseEvent& event, WindowObserver* observer ){
	if( !ORBIT_EVENT( event ) )
		observer->onMouseDown( WindowVector( event.position().x(), event.position().y() ), button_for_button( event.button() ), modifiers_for_state( event.modifiers() ) );
}

static void selection_button_release( const QMouseEvent& event, WindowObserver* observer ){
	observer->onMouseUp( WindowVector( event.position().x(), event.position().y() ), button_for_button( event.button() ), modifiers_for_state( event.modifiers() ) );
}

void selection_motion( const QMouseEvent& event, WindowObserver* observer ){
	//globalOutputStream() << "motion... ";
	observer->onMouseMotion( WindowVector( event.position().x(), event.position().y() ), modifiers_for_state( event.modifiers() ) );
}

inline WindowVector windowvector_for_widget_centre( const QWidget* widget ){
	const QPoint center = widget->rect().center();
	return WindowVector( center.x(), center.y() ) * widget->devicePixelRatioF();
}

static void selection_button_press_freemove( QWidget* widget, const QMouseEvent& event, WindowObserver* observer ){
	if( !ORBIT_EVENT( event ) )
		observer->onMouseDown( windowvector_for_widget_centre( widget ), button_for_button( event.button() ), modifiers_for_state( event.modifiers() ) );
}

static void selection_button_release_freemove( QWidget* widget, const QMouseEvent& event, WindowObserver* observer ){
	observer->onMouseUp( windowvector_for_widget_centre( widget ), button_for_button( event.button() ), modifiers_for_state( event.modifiers() ) );
}

void CamWnd::selection_motion_freemove( const MotionDeltaValues& delta ){
	m_rightClickMove += sqrt( delta.x * delta.x + delta.y * delta.y );
	m_window_observer->incMouseMove( WindowVector( delta.x, delta.y ) );
	m_window_observer->onMouseMotion( windowvector_for_widget_centre( m_gl_widget ), modifiers_for_state( delta.mouseMoveEvent.m_mouseMoveEventKeyboardModifiers ) );
}
typedef MemberCaller<CamWnd, void(const MotionDeltaValues&), &CamWnd::selection_motion_freemove> CamWnd_selection_motion_freemove;


void camera_orbit_scroll( camera_t& camera ){
	Vector3 viewvector = vector3_normalised( camera.m_orbit_center - Camera_getOrigin( camera ) );
	if( vector3_dot( viewvector, -camera.vpn ) < 0 )
		vector3_negate( viewvector );
	float offset = vector3_length( camera.m_orbit_center - camera.m_orbit_initial_pos );
	const int off = camera.m_orbit_offset;
	if( off < 0 || off > 16 ){
		offset -= offset * off / 8 * pow( 2.0f, ( off < 0 ? -off : off - 16 ) / 8.f );
	}
	else if( off == 8 ){
		offset = std::min( 8.f, offset / 16.f ); //prevent zero offset, resulting in NAN viewvector in the next scroll step
	}
	else{
		offset -= offset * off / 8;
	}
	Camera_setOrigin( camera, camera.m_orbit_center - viewvector * offset );
}

/*
two alt solutions:
		const Matrix4 screen2world = matrix4_affine_inverse( cam.m_view->GetViewMatrix() );
		Vector3 normalized;
		normalized[0] = ( ( 2.0f * x ) / cam.width ) - 1.0f; // window_to_normalised_device
		normalized[1] = ( ( 2.0f * ( cam.height - 1 - y ) ) / cam.height ) - 1.0f;
		normalized[2] = 1.f;
		normalized = vector4_projected( matrix4_transformed_vector4( screen2world, Vector4( normalized, 1 ) ) );

		const Matrix4 screen2world = matrix4_full_inverse( cam.m_view->GetViewMatrix() );
		Vector3 normalized;
		normalized[0] = ( ( 2.0f * x ) / cam.width ) - 1.0f; // window_to_normalised_device
		normalized[1] = ( ( 2.0f * ( cam.height - 1 - y ) ) / cam.height ) - 1.0f;
		normalized[2] = -1;
		normalized = vector4_projected( matrix4_transformed_vector4( screen2world, Vector4( normalized, 1 ) ) );
*/
static void camera_zoom( CamWnd& camwnd, float x, float y, float step ){
	const camera_t& cam = camwnd.getCamera();
	if( camwnd.m_bFreeMove || !g_camwindow_globals_private.m_bZoomToPointer ){
		Camera_setOrigin( camwnd, Camera_getOrigin( camwnd ) + cam.forward * step );
	}
	else{
		//const Matrix4 screen2world = matrix4_affine_inverse( matrix4_multiplied_by_matrix4( cam.projection, cam.modelview ) );
		const Matrix4 screen2world = matrix4_affine_inverse( cam.m_view->GetViewMatrix() );

		Vector3 normalized;

		normalized[0] = 2.f * x / cam.width - 1.f;
		normalized[1] = 2.f * y / cam.height - 1.f;
		normalized[1] *= -1;
		normalized[2] = 0;

		normalized *= ( camera_t::near_z * 2.f );
			//globalOutputStream() << normalized << " normalized    ";
		matrix4_transform_point( screen2world, normalized );
			//globalOutputStream() << normalized << '\n';
		const Vector3 norm = vector3_normalised( normalized - Camera_getOrigin( camwnd ) );
			//globalOutputStream() << normalized - Camera_getOrigin( *camwnd ) << "  normalized - Camera_getOrigin( *camwnd )\n";
			//globalOutputStream() << norm << "  norm\n";
		Camera_setOrigin( camwnd, Camera_getOrigin( camwnd ) + norm * step );
	}
}

static void wheelmove_scroll( const QWheelEvent& event, CamWnd& camwnd ){
	camera_t& cam = camwnd.getCamera();

	const int angleDelta = ( std::abs( event.angleDelta().y() ) > std::abs( event.angleDelta().x() ) ) // normal y() goes to x() with ALT pressed
	                      ? event.angleDelta().y()
						  : event.angleDelta().x();

	if ( angleDelta > 0 ) {
		if ( cam.movementflags & MOVE_FOCUS ) {
			++cam.m_focus_offset;
			return;
		}
		else if( cam.m_orbit ){
			++cam.m_orbit_offset;
			camera_orbit_scroll( cam );
			return;
		}

		Camera_Freemove_updateAxes( cam );
		camera_zoom( camwnd, event.position().x(), event.position().y(), g_camwindow_globals_private.m_nScrollMoveSpeed );
	}
	else if ( angleDelta < 0 ) {
		if ( cam.movementflags & MOVE_FOCUS ) {
			--cam.m_focus_offset;
			return;
		}
		else if( cam.m_orbit ){
			--cam.m_orbit_offset;
			camera_orbit_scroll( cam );
			return;
		}

		Camera_Freemove_updateAxes( cam );
		camera_zoom( camwnd, event.position().x(), event.position().y(), -g_camwindow_globals_private.m_nScrollMoveSpeed );
	}
}

void KeyEvent_connect( const char* name ){
	const KeyEvent& keyEvent = GlobalKeyEvents_find( name );
	keydown_accelerators_add( keyEvent.m_accelerator, keyEvent.m_keyDown );
	keyup_accelerators_add( keyEvent.m_accelerator, keyEvent.m_keyUp );
}

void KeyEvent_disconnect( const char* name ){
	const KeyEvent& keyEvent = GlobalKeyEvents_find( name );
	keydown_accelerators_remove( keyEvent.m_accelerator );
	keyup_accelerators_remove( keyEvent.m_accelerator );
}

void CamWnd_registerCommands( CamWnd& camwnd ){
	GlobalKeyEvents_insert( "CameraForward",
	                        ReferenceCaller<camera_t, void(), Camera_MoveForward_KeyDown>( camwnd.getCamera() ),
	                        ReferenceCaller<camera_t, void(), Camera_MoveForward_KeyUp>( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraBack",
	                        ReferenceCaller<camera_t, void(), Camera_MoveBack_KeyDown>( camwnd.getCamera() ),
	                        ReferenceCaller<camera_t, void(), Camera_MoveBack_KeyUp>( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraLeft",
	                        ReferenceCaller<camera_t, void(), Camera_RotateLeft_KeyDown>( camwnd.getCamera() ),
	                        ReferenceCaller<camera_t, void(), Camera_RotateLeft_KeyUp>( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraRight",
	                        ReferenceCaller<camera_t, void(), Camera_RotateRight_KeyDown>( camwnd.getCamera() ),
	                        ReferenceCaller<camera_t, void(), Camera_RotateRight_KeyUp>( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraStrafeRight",
	                        ReferenceCaller<camera_t, void(), Camera_MoveRight_KeyDown>( camwnd.getCamera() ),
	                        ReferenceCaller<camera_t, void(), Camera_MoveRight_KeyUp>( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraStrafeLeft",
	                        ReferenceCaller<camera_t, void(), Camera_MoveLeft_KeyDown>( camwnd.getCamera() ),
	                        ReferenceCaller<camera_t, void(), Camera_MoveLeft_KeyUp>( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraUp",
	                        ReferenceCaller<camera_t, void(), Camera_MoveUp_KeyDown>( camwnd.getCamera() ),
	                        ReferenceCaller<camera_t, void(), Camera_MoveUp_KeyUp>( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraDown",
	                        ReferenceCaller<camera_t, void(), Camera_MoveDown_KeyDown>( camwnd.getCamera() ),
	                        ReferenceCaller<camera_t, void(), Camera_MoveDown_KeyUp>( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraAngleUp",
	                        ReferenceCaller<camera_t, void(), Camera_PitchUp_KeyDown>( camwnd.getCamera() ),
	                        ReferenceCaller<camera_t, void(), Camera_PitchUp_KeyUp>( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraAngleDown",
	                        ReferenceCaller<camera_t, void(), Camera_PitchDown_KeyDown>( camwnd.getCamera() ),
	                        ReferenceCaller<camera_t, void(), Camera_PitchDown_KeyUp>( camwnd.getCamera() )
	                      );

	GlobalKeyEvents_insert( "CameraFreeMoveForward",
	                        FreeMoveCameraMoveForwardKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraMoveForwardKeyUpCaller( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraFreeMoveBack",
	                        FreeMoveCameraMoveBackKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraMoveBackKeyUpCaller( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraFreeMoveLeft",
	                        FreeMoveCameraMoveLeftKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraMoveLeftKeyUpCaller( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraFreeMoveRight",
	                        FreeMoveCameraMoveRightKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraMoveRightKeyUpCaller( camwnd.getCamera() )
	                      );

	GlobalKeyEvents_insert( "CameraFreeMoveForward2",
	                        FreeMoveCameraMoveForwardKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraMoveForwardKeyUpCaller( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraFreeMoveBack2",
	                        FreeMoveCameraMoveBackKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraMoveBackKeyUpCaller( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraFreeMoveLeft2",
	                        FreeMoveCameraMoveLeftKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraMoveLeftKeyUpCaller( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraFreeMoveRight2",
	                        FreeMoveCameraMoveRightKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraMoveRightKeyUpCaller( camwnd.getCamera() )
	                      );

	GlobalKeyEvents_insert( "CameraFreeMoveUp",
	                        FreeMoveCameraMoveUpKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraMoveUpKeyUpCaller( camwnd.getCamera() )
	                      );
	GlobalKeyEvents_insert( "CameraFreeMoveDown",
	                        FreeMoveCameraMoveDownKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraMoveDownKeyUpCaller( camwnd.getCamera() )
	                      );

	GlobalKeyEvents_insert( "CameraFreeFocus",
	                        FreeMoveCameraFocusKeyDownCaller( camwnd.getCamera() ),
	                        FreeMoveCameraFocusKeyUpCaller( camwnd.getCamera() )
	                      );

	GlobalCommands_insert( "CameraForward", ReferenceCaller<camera_t, void(), Camera_MoveForward_Discrete>( camwnd.getCamera() ) );
	GlobalCommands_insert( "CameraBack", ReferenceCaller<camera_t, void(), Camera_MoveBack_Discrete>( camwnd.getCamera() ) );
	GlobalCommands_insert( "CameraLeft", ReferenceCaller<camera_t, void(), Camera_RotateLeft_Discrete>( camwnd.getCamera() ) );
	GlobalCommands_insert( "CameraRight", ReferenceCaller<camera_t, void(), Camera_RotateRight_Discrete>( camwnd.getCamera() ) );
	GlobalCommands_insert( "CameraStrafeRight", ReferenceCaller<camera_t, void(), Camera_MoveRight_Discrete>( camwnd.getCamera() ) );
	GlobalCommands_insert( "CameraStrafeLeft", ReferenceCaller<camera_t, void(), Camera_MoveLeft_Discrete>( camwnd.getCamera() ) );

	GlobalCommands_insert( "CameraUp", ReferenceCaller<camera_t, void(), Camera_MoveUp_Discrete>( camwnd.getCamera() ) );
	GlobalCommands_insert( "CameraDown", ReferenceCaller<camera_t, void(), Camera_MoveDown_Discrete>( camwnd.getCamera() ) );
	GlobalCommands_insert( "CameraAngleUp", ReferenceCaller<camera_t, void(), Camera_PitchUp_Discrete>( camwnd.getCamera() ) );
	GlobalCommands_insert( "CameraAngleDown", ReferenceCaller<camera_t, void(), Camera_PitchDown_Discrete>( camwnd.getCamera() ) );
}

void CamWnd_Move_Enable( CamWnd& camwnd ){
	KeyEvent_connect( "CameraForward" );
	KeyEvent_connect( "CameraBack" );
	KeyEvent_connect( "CameraLeft" );
	KeyEvent_connect( "CameraRight" );
	KeyEvent_connect( "CameraStrafeRight" );
	KeyEvent_connect( "CameraStrafeLeft" );
	KeyEvent_connect( "CameraUp" );
	KeyEvent_connect( "CameraDown" );
	KeyEvent_connect( "CameraAngleUp" );
	KeyEvent_connect( "CameraAngleDown" );
}

void CamWnd_Move_Disable( CamWnd& camwnd ){
	KeyEvent_disconnect( "CameraForward" );
	KeyEvent_disconnect( "CameraBack" );
	KeyEvent_disconnect( "CameraLeft" );
	KeyEvent_disconnect( "CameraRight" );
	KeyEvent_disconnect( "CameraStrafeRight" );
	KeyEvent_disconnect( "CameraStrafeLeft" );
	KeyEvent_disconnect( "CameraUp" );
	KeyEvent_disconnect( "CameraDown" );
	KeyEvent_disconnect( "CameraAngleUp" );
	KeyEvent_disconnect( "CameraAngleDown" );
}

void CamWnd_Move_Discrete_Enable( CamWnd& camwnd ){
	command_connect_accelerator( "CameraForward" );
	command_connect_accelerator( "CameraBack" );
	command_connect_accelerator( "CameraLeft" );
	command_connect_accelerator( "CameraRight" );
	command_connect_accelerator( "CameraStrafeRight" );
	command_connect_accelerator( "CameraStrafeLeft" );
	command_connect_accelerator( "CameraUp" );
	command_connect_accelerator( "CameraDown" );
	command_connect_accelerator( "CameraAngleUp" );
	command_connect_accelerator( "CameraAngleDown" );
}

void CamWnd_Move_Discrete_Disable( CamWnd& camwnd ){
	command_disconnect_accelerator( "CameraForward" );
	command_disconnect_accelerator( "CameraBack" );
	command_disconnect_accelerator( "CameraLeft" );
	command_disconnect_accelerator( "CameraRight" );
	command_disconnect_accelerator( "CameraStrafeRight" );
	command_disconnect_accelerator( "CameraStrafeLeft" );
	command_disconnect_accelerator( "CameraUp" );
	command_disconnect_accelerator( "CameraDown" );
	command_disconnect_accelerator( "CameraAngleUp" );
	command_disconnect_accelerator( "CameraAngleDown" );
}

void CamWnd_Move_Discrete_Import( CamWnd& camwnd, bool value ){
	if ( g_camwindow_globals_private.m_bCamDiscrete ) {
		CamWnd_Move_Discrete_Disable( camwnd );
	}
	else
	{
		CamWnd_Move_Disable( camwnd );
	}

	g_camwindow_globals_private.m_bCamDiscrete = value;

	if ( g_camwindow_globals_private.m_bCamDiscrete ) {
		CamWnd_Move_Discrete_Enable( camwnd );
	}
	else
	{
		CamWnd_Move_Enable( camwnd );
	}
}

// Q3Radiant keys, with the Q3Radiant mouse: A/Z look up/down, D/C move up/down, strafe on , and . (Delete and
// Clear Selection keep Backspace/Delete and Escape); off: back to the built-in keys
// ponytail: off resets these keys to the built-in ones, not to keys the user set in the shortcut editor
void CamWnd_Add_Handlers_Move( CamWnd& camwnd );
void CamWnd_Remove_Handlers_Move( CamWnd& camwnd );
static void CamWnd_setQ3Keys( CamWnd& camwnd, bool on ){
	const std::pair<const char*, QKeySequence> keys[] = {
		{ "CameraAngleUp", QKeySequence( Qt::Key_A ) }, { "CameraAngleDown", QKeySequence( Qt::Key_Z ) },
		{ "CameraUp", QKeySequence( Qt::Key_D ) }, { "CameraDown", QKeySequence( Qt::Key_C ) },
		{ "CameraStrafeLeft", QKeySequence( Qt::Key_Comma ) }, { "CameraStrafeRight", QKeySequence( Qt::Key_Period ) },
		{ "DeleteSelection", QKeySequence() }, { "UnSelectSelection", QKeySequence() } };
	if ( !camwnd.m_bFreeMove )
		CamWnd_Remove_Handlers_Move( camwnd );
	command_disconnect_accelerator( "DeleteSelection" );
	command_disconnect_accelerator( "UnSelectSelection" );
	for ( const auto& [name, key] : keys )
		GlobalShortcuts_setKey( name, on ? &key : nullptr );
	if ( !camwnd.m_bFreeMove )
		CamWnd_Add_Handlers_Move( camwnd );
	command_connect_accelerator( "DeleteSelection" );
	command_connect_accelerator( "UnSelectSelection" );
}

void CamWnd_Q3_Import( bool value ){
	if ( g_camwnd != 0 && value != g_camwindow_globals_private.m_bQ3Mouse )
		CamWnd_setQ3Keys( *g_camwnd, value );
	g_camwindow_globals_private.m_bQ3Mouse = value;
}

bool CamWnd_q3Controls(){
	return g_camwindow_globals_private.m_bQ3Mouse;
}

void CamWnd_Move_Discrete_Import( bool value ){
	if ( g_camwnd != 0 ) {
		CamWnd_Move_Discrete_Import( *g_camwnd, value );
	}
	else
	{
		g_camwindow_globals_private.m_bCamDiscrete = value;
	}
}



void CamWnd_Add_Handlers_Move( CamWnd& camwnd ){
	if ( g_camwindow_globals_private.m_bCamDiscrete ) {
		CamWnd_Move_Discrete_Enable( camwnd );
	}
	else
	{
		CamWnd_Move_Enable( camwnd );
	}
}

void CamWnd_Remove_Handlers_Move( CamWnd& camwnd ){
	if ( g_camwindow_globals_private.m_bCamDiscrete ) {
		CamWnd_Move_Discrete_Disable( camwnd );
	}
	else
	{
		CamWnd_Move_Disable( camwnd );
	}
}

void CamWnd_Add_Handlers_FreeMove( CamWnd& camwnd ){
	KeyEvent_connect( "CameraFreeMoveForward" );
	KeyEvent_connect( "CameraFreeMoveBack" );
	KeyEvent_connect( "CameraFreeMoveLeft" );
	KeyEvent_connect( "CameraFreeMoveRight" );

	KeyEvent_connect( "CameraFreeMoveForward2" );
	KeyEvent_connect( "CameraFreeMoveBack2" );
	KeyEvent_connect( "CameraFreeMoveLeft2" );
	KeyEvent_connect( "CameraFreeMoveRight2" );

	KeyEvent_connect( "CameraFreeMoveUp" );
	KeyEvent_connect( "CameraFreeMoveDown" );

	KeyEvent_connect( "CameraFreeFocus" );
}

void CamWnd_Remove_Handlers_FreeMove( CamWnd& camwnd ){
	KeyEvent_disconnect( "CameraFreeMoveForward" );
	KeyEvent_disconnect( "CameraFreeMoveBack" );
	KeyEvent_disconnect( "CameraFreeMoveLeft" );
	KeyEvent_disconnect( "CameraFreeMoveRight" );

	KeyEvent_disconnect( "CameraFreeMoveForward2" );
	KeyEvent_disconnect( "CameraFreeMoveBack2" );
	KeyEvent_disconnect( "CameraFreeMoveLeft2" );
	KeyEvent_disconnect( "CameraFreeMoveRight2" );

	KeyEvent_disconnect( "CameraFreeMoveUp" );
	KeyEvent_disconnect( "CameraFreeMoveDown" );

	KeyEvent_disconnect( "CameraFreeFocus" );
}

static std::function<void( Entity* )> g_camEntityPick;
static bool g_camEntityPicked = false; // its mouse up isn't the view's either
static std::function<void( const Vector3& )> g_camPointPick;
void CamWnd_pickPoint( std::function<void( const Vector3& )> pick ){
	g_camPointPick = std::move( pick );
}
void CamWnd_pickEntity( std::function<void( Entity* )> pick ){
	g_camEntityPick = std::move( pick );
}

class CamGLWidget : public QOpenGLWidget
{
	CamWnd& m_camwnd;
	FBO *m_fbo{};
	qreal m_scale;
public:
	QTimer m_q3Drive; // Q3Radiant mouse: ticks while the right button is held
	std::set<int> m_q3Held; // the camera keys held while driving (q3Key): the drive applies them every tick
	// 1 look up, 2 look down, 3 move up, 4 move down: the key as bound now (A/Z, D/C with the Q3Radiant controls), else 0
	static int q3Key( const QKeyEvent* event ){
		const QKeySequence key( event->keyCombination() );
		int i = 0;
		for ( const char* name : { "CameraAngleUp", "CameraAngleDown", "CameraUp", "CameraDown" } ) {
			++i;
			if ( const QKeySequence& bound = GlobalShortcuts_insert( name ); !bound.isEmpty() && bound == key )
				return i;
		}
		return 0;
	}
	CamGLWidget( CamWnd& camwnd ) : QOpenGLWidget(), m_camwnd( camwnd ) {
		setMouseTracking( true );
		m_q3Drive.setInterval( 16 );
		QObject::connect( &m_q3Drive, &QTimer::timeout, [this]{
			const QPointF p = mapFromGlobal( QCursor::pos() ) * m_scale;
			Camera_Q3MouseControl( m_camwnd.getCamera(), p.x(), p.y(), m_q3Held.count( 1 ) - m_q3Held.count( 2 ), m_q3Held.count( 3 ) - m_q3Held.count( 4 ),
			                       modifiers_for_state( QApplication::queryKeyboardModifiers() ) == c_modifierControl ); // Ctrl now: strafe
		} );
	}
	// while driving, the camera keys come here (not to their one-step shortcuts) and act every tick with the drive
	bool event( QEvent *event ) override {
		if ( m_q3Drive.isActive() && ( event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease ) ) {
			const auto *key = static_cast<QKeyEvent*>( event );
			if ( const int action = q3Key( key ) ) {
				if ( event->type() != QEvent::KeyRelease )
					m_q3Held.insert( action );
				else if ( !key->isAutoRepeat() )
					m_q3Held.erase( action );
				event->accept();
				return true;
			}
		}
		return QOpenGLWidget::event( event );
	}

	~CamGLWidget() override {
		delete m_fbo;
		glwidget_context_destroyed();
	}

protected:
	void initializeGL() override
	{
		glwidget_context_created( *this );
	}
	void resizeGL( int w, int h ) override
	{
		m_scale = devicePixelRatioF();
		m_camwnd.getCamera().width = float_to_integer( w * m_scale );
		m_camwnd.getCamera().height = float_to_integer( h * m_scale );
		Camera_updateProjection( m_camwnd.getCamera() );
		m_camwnd.m_window_observer->onSizeChanged( m_camwnd.getCamera().width, m_camwnd.getCamera().height );

		m_camwnd.m_drawRequired = true;

		delete m_fbo;
		m_fbo = new FBO( m_camwnd.getCamera().width, m_camwnd.getCamera().height, true, g_camwindow_globals_private.m_MSAA );
	}
	void paintGL() override
	{
		// moved to a screen with another pixel ratio (Retina 2, a plain monitor 1): Qt does not call resizeGL for it, and
		// the old ratio would scale the mouse (a dragged brush ran ahead of the cursor) and the view
		if ( devicePixelRatioF() != m_scale )
			resizeGL( width(), height() );
		if( m_fbo->m_samples != g_camwindow_globals_private.m_MSAA ){
			delete m_fbo;
			m_fbo = new FBO( m_camwnd.getCamera().width, m_camwnd.getCamera().height, true, g_camwindow_globals_private.m_MSAA );
		}

		if ( Map_Valid( g_map ) && ScreenUpdates_Enabled() && m_fbo->bind() ) {
			if( m_camwnd.m_drawRequired ){
				m_camwnd.m_drawRequired = false;
				m_camwnd.draw();
			}
			m_fbo->blit();
			m_fbo->release();
			m_camwnd.m_XORRectangle.render( m_camwnd.m_XORRect, m_camwnd.getCamera().width, m_camwnd.getCamera().height );
			GlobalOpenGL_debugAssertNoErrors();
		}
	}

	void mousePressEvent( QMouseEvent *event ) override {
		if ( !m_camwnd.m_bFreeMove && g_camPointPick && event->button() == Qt::LeftButton ) {
			setFocus();
			const auto e = scaledEvent( event );
			const camera_t& camera = m_camwnd.getCamera();
			std::optional<Vector3> Camera_surfacePoint( const View& view, int width, int height, float x, float y ); // entity.cpp
			g_camEntityPicked = true;
			if ( const auto point = Camera_surfacePoint( *camera.m_view, camera.width, camera.height, e.position().x(), e.position().y() ) )
				std::exchange( g_camPointPick, nullptr )( *point );
			else
				globalWarningStream() << "Pick: nothing under the cursor\n";
			return;
		}
		if ( !m_camwnd.m_bFreeMove && g_camEntityPick && event->button() == Qt::LeftButton ) {
			setFocus();
			const auto e = scaledEvent( event );
			const camera_t& camera = m_camwnd.getCamera();
			Entity* Scene_pickNamedEntity( const View& view, float x, float y, int width, int height ); // selection.cpp
			const auto pick = std::exchange( g_camEntityPick, nullptr );
			g_camEntityPicked = true;
			pick( Scene_pickNamedEntity( *camera.m_view, e.position().x(), e.position().y(), camera.width, camera.height ) );
			return;
		}
		if ( !m_camwnd.m_bFreeMove && EntityPlace_active() && event->button() == Qt::LeftButton ) {
			setFocus();
			const auto e = scaledEvent( event );
			const camera_t& camera = m_camwnd.getCamera();
			EntityPlace_click( *camera.m_view, camera.width, camera.height, e.position().x(), e.position().y() );
			return;
		}
		// displacement painting takes the left and right buttons
		if ( !m_camwnd.m_bFreeMove && DispPaint_active() && ( event->button() == Qt::LeftButton || event->button() == Qt::RightButton ) ) {
			setFocus();
			const auto e = scaledEvent( event );
			const camera_t& camera = m_camwnd.getCamera();
			DispPaint_begin( *camera.m_view, camera.width, camera.height, e.position().x(), e.position().y(), event->button() == Qt::LeftButton );
			return;
		}
		if ( !m_camwnd.m_bFreeMove && g_camwindow_globals_private.m_bQ3Mouse && event->button() == Qt::RightButton
		  && ( modifiers_for_state( event->modifiers() ) == c_modifierNone || modifiers_for_state( event->modifiers() ) == c_modifierControl ) ) {
			setFocus();
			m_q3Drive.start();
			return;
		}
		if( !m_camwnd.m_bFreeMove ){
			setFocus();
			selection_button_press( scaledEvent( event ), m_camwnd.m_window_observer );
			enable_freelook_button_press( scaledEvent( event ), m_camwnd );
		}
		else{
			selection_button_press_freemove( this, scaledEvent( event ), m_camwnd.m_window_observer );
			disable_freelook_button_press( scaledEvent( event ), m_camwnd );
		}
	}
	void mouseMoveEvent( QMouseEvent *event ) override {
		if ( DispPaint_painting() ) {
			const auto e = scaledEvent( event );
			const camera_t& camera = m_camwnd.getCamera();
			DispPaint_drag( *camera.m_view, camera.width, camera.height, e.position().x(), e.position().y() );
			return;
		}
		if( !m_camwnd.m_bFreeMove ){
			m_camwnd.m_deferred_motion.motion( scaledEvent( event ) );
			m_camwnd.getCamera().m_idleDraw.queueDraw( DeferredMotion2::InvokeCaller( m_camwnd.m_deferred_motion ), false );
		}
		else{
			;
		}
	}
	void mouseReleaseEvent( QMouseEvent *event ) override {
		if ( std::exchange( g_camEntityPicked, false ) )
			return; // the pick's click
		if ( event->button() == Qt::RightButton && m_q3Drive.isActive() ) {
			m_q3Drive.stop();
			m_q3Held.clear();
			return;
		}
		if ( DispPaint_painting() ) {
			DispPaint_end();
			return;
		}
		if( !m_camwnd.m_bFreeMove ){
			selection_button_release( scaledEvent( event ), m_camwnd.m_window_observer );
		}
		else{
			selection_button_release_freemove( this, scaledEvent( event ), m_camwnd.m_window_observer );
			disable_freelook_button_release( scaledEvent( event ), m_camwnd );
		}
	}
	void wheelEvent( QWheelEvent *event ) override {
		setFocus();
		if( !m_camwnd.m_parent->isActiveWindow() ){
			m_camwnd.m_parent->activateWindow();
			m_camwnd.m_parent->raise();
		}
		wheelmove_scroll( scaledEvent( event ), m_camwnd );
	}
private:
	QMouseEvent scaledEvent( const QMouseEvent *event ) const {
		return QMouseEvent( event->type(), event->position() * m_scale, event->scenePosition() * m_scale, event->globalPosition() * m_scale, event->button(), event->buttons(), event->modifiers() );
	}
	QWheelEvent scaledEvent( const QWheelEvent *event ) const {
		return QWheelEvent( event->position() * m_scale, event->globalPosition() * m_scale, event->pixelDelta(), event->angleDelta(), event->buttons(), event->modifiers(), event->phase(), false );
	}
};

static void ScriptedSequences_update();
static void ScriptedSequences_selectionChanged( const Selectable& );
static void AnimateModels_update();
CamWnd::CamWnd() :
	m_view( true ),
	m_Camera( &m_view, ReferenceCaller<CamWnd, void(), CamWnd_Update>( *this ), CamWnd_selection_motion_freemove( *this ) ),
	m_cameraview( m_Camera, &m_view, ReferenceCaller<CamWnd, void(), CamWnd_Update>( *this ) ),
	m_gl_widget( new CamGLWidget( *this ) ),
	m_window_observer( NewWindowObserver() ),
	m_deferredDraw( WidgetQueueDrawCaller( *m_gl_widget ) ),
	m_deferred_motion( [this]( const QMouseEvent& event ){ selection_motion( event, m_window_observer ); } ),
	m_drawing( false )
{
	m_bFreeMove = false;

	GlobalWindowObservers_add( m_window_observer );
	GlobalWindowObservers_connectWidget( m_gl_widget );

	m_window_observer->setRectangleDrawCallback( ReferenceCaller<CamWnd, void(rect_t), camwnd_update_xor_rectangle>( *this ) );
	m_window_observer->setView( m_view );

	Map_addValidCallback( g_map, DeferredDrawOnMapValidChangedCaller( m_deferredDraw ) ); //. correct would be m_drawRequired = true here

	CamWnd_registerCommands( *this );

	CamWnd_Add_Handlers_Move( *this );
	if ( g_camwindow_globals_private.m_bQ3Mouse )
		CamWnd_setQ3Keys( *this, true );

	AddSceneChangeCallback( ReferenceCaller<CamWnd, void(), CamWnd_Update>( *this ) );
	static auto scripted = ( AnimateModels_update(), // a saved "Animate Models" plays from the start
	                         AddSceneChangeCallback( FreeCaller<void(), ScriptedSequences_update>() ),
	                         GlobalSelectionSystem().addSelectionChangeCallback( FreeCaller<void(const Selectable&), ScriptedSequences_selectionChanged>() ), 1 );
	(void)scripted;
}

CamWnd::~CamWnd(){
	if ( m_bFreeMove ) {
		DisableFreeMove();
	}

	CamWnd_Remove_Handlers_Move( *this );

	m_window_observer->release();
}

class FloorHeightWalker : public scene::Graph::Walker
{
	Vector3 m_current;
public:
	mutable float m_bestUp;
	mutable float m_bestDown;
	mutable float m_bottom;
	FloorHeightWalker( const Vector3& current ) :
		m_current( current ), m_bestUp( g_MaxWorldCoord ), m_bestDown( g_MinWorldCoord ), m_bottom( g_MaxWorldCoord ){
	}
	bool pre( const scene::Path& path, scene::Instance& instance ) const override {
		if( !path.top().get().visible() )
			return false;
		if ( !path.top().get().isRoot() && !node_is_group( path.top() ) ) {
			const AABB& aabb = instance.worldAABB();
			if( instance.isSelected() || ( m_current.x() > aabb.origin.x() - aabb.extents.x()
			                               && m_current.x() < aabb.origin.x() + aabb.extents.x()
			                               && m_current.y() > aabb.origin.y() - aabb.extents.y()
			                               && m_current.y() < aabb.origin.y() + aabb.extents.y() ) ){
				const float floorHeight = aabb.origin.z() + aabb.extents.z() + 32.f;
				if ( floorHeight > m_current.z() + 0.1f && floorHeight < m_bestUp ) /* 0.1f epsilon to prevent jam at (close?) coords */
					m_bestUp = floorHeight;
				if ( floorHeight < m_current.z() - 0.1f && floorHeight > m_bestDown )
					m_bestDown = floorHeight;
				const float bottom = aabb.origin.z() - aabb.extents.z() - 16.f;
				if( m_bottom > bottom )
					m_bottom = bottom;
			}
		}
		return true;
	}
};

void CamWnd::Cam_ChangeFloor( bool up ){
	FloorHeightWalker walker( m_Camera.origin );
	GlobalSceneGraph().traverse( walker );
	float current = m_Camera.origin.z();

	if ( up ){
		if( walker.m_bottom != g_MaxWorldCoord && walker.m_bottom > current )
			current = walker.m_bottom;
		else if( walker.m_bestUp != g_MaxWorldCoord )
			current = walker.m_bestUp;
	}
	else{
		if ( walker.m_bestDown != g_MinWorldCoord )
			current = walker.m_bestDown;
		else if( walker.m_bottom != g_MaxWorldCoord && walker.m_bottom < current )
			current = walker.m_bottom;
	}

	if( m_Camera.origin.z() != current ){
		m_Camera.origin.z() = current;
		Camera_updateModelview( getCamera() );
		CamWnd_Update( *this );
		CameraMovedNotify();
	}
}


void CamWnd::EnableFreeMove(){
	//globalOutputStream() << "EnableFreeMove\n";

	ASSERT_MESSAGE( !m_bFreeMove, "EnableFreeMove: free-move was already enabled" );
	m_bFreeMove = true;
	Camera_clearMovementFlags( getCamera(), MOVE_ALL );

	CamWnd_Remove_Handlers_Move( *this );
	CamWnd_Add_Handlers_FreeMove( *this );

	m_gl_widget->setFocus();
	m_freezePointer.freeze_pointer( m_gl_widget,
		[this]( int x, int y, const QMouseEvent *event ){
			Camera_motionDelta( x, y, event, m_Camera );
		},
		[this](){
			DisableFreeMove(); // if there's an OS-level focus out of the application then we can release the camera cursor grab
		} );

	CamWnd_Update( *this );
}

void CamWnd::DisableFreeMove(){
	//globalOutputStream() << "DisableFreeMove\n";

	ASSERT_MESSAGE( m_bFreeMove, "DisableFreeMove: free-move was not enabled" );
	m_bFreeMove = false;
	Camera_clearMovementFlags( getCamera(), MOVE_ALL );

	CamWnd_Remove_Handlers_FreeMove( *this );
	CamWnd_Add_Handlers_Move( *this );

	m_freezePointer.unfreeze_pointer( true );

	CamWnd_Update( *this );
}


#include "renderer.h"
#include "brush.h"
#include "bmsgame.h"
#include "lightpreview.h"

class CamRenderer : public Renderer
{
	struct state_type
	{
		state_type() : m_highlight( 0 ), m_state( 0 ), m_lights( 0 ){
		}
		unsigned int m_highlight;
		Shader* m_state;
		const LightList* m_lights;
	};

	std::vector<state_type> m_state_stack;
	RenderStateFlags m_globalstate;
	Shader* m_state_facewire;
	Shader* m_state_wire;
	Shader* m_state_select0;
	Shader* m_state_select1;
	Shader* m_state_outline;
	const Vector3& m_viewer;
	std::vector<BmsRenderFace>* m_gameFaces = nullptr; // Game Renderer: brush faces go to the game, drawn here for depth only
	Shader* m_gameDepth = nullptr;

public:
	CamRenderer( RenderStateFlags globalstate, Shader* facewire, Shader* wire, Shader* select0, Shader* select1, Shader* outline, const Vector3& viewer ) :
		m_globalstate( globalstate ),
		m_state_facewire( facewire ),
		m_state_wire( wire ),
		m_state_select0( select0 ),
		m_state_select1( select1 ),
		m_state_outline( outline ),
		m_viewer( viewer ){
		ASSERT_NOTNULL( select0 );
	//	ASSERT_NOTNULL( select1 );
		m_state_stack.push_back( state_type() );
	}
	void collectGameFaces( std::vector<BmsRenderFace>* faces, Shader* depth ){
		m_gameFaces = faces;
		m_gameDepth = depth;
	}

	void SetState( Shader* state, EStyle style ) override {
		ASSERT_NOTNULL( state );
		if ( style == eFullMaterials ) {
			m_state_stack.back().m_state = state;
		}
	}
	EStyle getStyle() const override {
		return eFullMaterials;
	}
	void PushState() override {
		m_state_stack.push_back( m_state_stack.back() );
	}
	void PopState() override {
		ASSERT_MESSAGE( !m_state_stack.empty(), "popping empty stack" );
		m_state_stack.pop_back();
	}
	void Highlight( EHighlightMode mode, bool bEnable = true ) override {
		( bEnable )
		? m_state_stack.back().m_highlight |= mode
		: m_state_stack.back().m_highlight &= ~mode;
	}
	void setLights( const LightList& lights ) override {
		m_state_stack.back().m_lights = &lights;
	}
	void addRenderable( const OpenGLRenderable& renderable, const Matrix4& world ) override {
		const bool outlined = m_state_outline && m_state_stack.back().m_highlight & eOutline && m_state_stack.back().m_highlight & ePrimitive;
		if ( outlined ) {
			m_state_outline->addRenderable( renderable, world, m_state_stack.back().m_lights );
		}
		else if ( m_state_stack.back().m_highlight & ePrimitive ) {
			m_state_select0->addRenderable( renderable, world, m_state_stack.back().m_lights );
		}
		else if ( m_state_wire && m_state_stack.back().m_highlight & ePrimitiveWire ) {
			m_state_wire->addRenderable( renderable, world, m_state_stack.back().m_lights );
		}
		if ( m_state_select1 && !outlined && m_state_stack.back().m_highlight & eFace ) {
			m_state_select1->addRenderable( renderable, world, m_state_stack.back().m_lights );
		}
		if ( m_state_facewire && m_state_stack.back().m_highlight & eFaceWire ) {
			m_state_facewire->addRenderable( renderable, world, m_state_stack.back().m_lights );
		}

		extern bool g_materialsPlaying; // selected: its moving materials play (renderstate.cpp)
		g_materialsPlaying = ( m_state_stack.back().m_highlight & ( ePrimitive | eFace ) ) != 0;
		const Face* face = m_gameFaces ? dynamic_cast<const Face*>( &renderable ) : nullptr;
		if ( face && !face->isDisplacement() && face->getWinding().numpoints >= 3 ) {
			BmsRenderFace& out = m_gameFaces->emplace_back();
			out.material = face->GetShader();
			const Vector3& normal = face->plane3().normal();
			std::copy_n( &normal[0], 3, out.normal );
			for ( const WindingVertex& v : face->getWinding() ) {
				const Vector3 p = matrix4_transformed_point( world, Vector3( v.vertex ) );
				out.vertices.insert( out.vertices.end(), { p[0], p[1], p[2], v.texcoord[0], v.texcoord[1] } );
			}
			m_gameDepth->addRenderable( renderable, world, m_state_stack.back().m_lights );
		}
		else
			m_state_stack.back().m_state->addRenderable( renderable, world, m_state_stack.back().m_lights );
		g_materialsPlaying = false;
	}

	void render( const Matrix4& modelview, const Matrix4& projection ){
		GlobalShaderCache().render( m_globalstate, modelview, projection, m_viewer );
	}
};

/*
   ==============
   Cam_Draw
   ==============
 */
/*
void ShowStatsToggle(){
	g_camwindow_globals_private.m_showStats ^= 1;
}

void ShowStatsExport( const BoolImportCallback& importer ){
	importer( g_camwindow_globals_private.m_showStats );
}

FreeCaller<void(const BoolImportCallback&), ShowStatsExport> g_show_stats_caller;
BoolExportCallback g_show_stats_callback( g_show_stats_caller );
ToggleItem g_show_stats( g_show_stats_callback );
*/
ToggleItem g_show_stats( BoolExportCaller( g_camwindow_globals.m_showStats ) );
// 3D view playback of the models' default sequences, as Hammer's "Animate Models"
// ponytail: poses every animated model in the map on each tick (CPU skinning); visible ones only if big maps lag
bool g_animateModels = false;
ToggleItem g_animate_models_item{ BoolExportCaller( g_animateModels ) };
// with Animate Models only the models within this of the camera play (the selected ones always do); the range shrinks
// while the frames run under 30 FPS and grows back to it above 50, as Render Light's light count does
int g_animationRange = 2048;
static float g_animationScale = 1;
static float g_animationTickMs = 0; // the last tick's posing, which the frame's own time doesn't see
static void Animation_adapt( float frameMs ){
	const float ms = frameMs + g_animationTickMs;
	if ( ms > 1000.f / 30 )
		g_animationScale = std::max( g_animationScale * 0.75f, 0.05f );
	else if ( ms < 1000.f / 50 )
		g_animationScale = std::min( g_animationScale * 1.1f, 1.f );
}
static bool Animation_inRange( const scene::Instance& instance );
static std::size_t Scene_animateModels( float time ){	///< returns the number of models playing
	class Walker : public scene::Graph::Walker
	{
		float m_time;
	public:
		mutable std::size_t m_playing = 0;
		Walker( float time ) : m_time( time ){
		}
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( ModelAnimated* animated = InstanceTypeCast<ModelAnimated>::cast( instance ) ) {
				// the model instance sits under its entity's instance, which is the one selected
				const bool selected = instance.parent() != nullptr && Instance_isSelected( *instance.parent() );
				const bool play = selected || ( g_animateModels && m_time >= 0 && Animation_inRange( instance ) );
				animated->animate( play ? m_time : -1 );
				m_playing += play;
			}
			return true;
		}
	};
	Walker walker( time );
	GlobalSceneGraph().traverse( walker );
	return walker.m_playing;
}
static bool Animation_inRange( const scene::Instance& instance ){
	if ( g_camwnd == nullptr )
		return true;
	const AABB& box = instance.worldAABB();
	const Vector3& eye = Camera_getOrigin( *g_camwnd );
	float d2 = 0; // the camera to the model's box
	for ( int i = 0; i < 3; ++i )
		if ( const float d = std::fabs( eye[i] - box.origin[i] ) - box.extents[i]; d > 0 )
			d2 += d * d;
	const float range = g_animationRange * g_animationScale;
	return d2 <= range * range;
}
static void AnimateModels_update(){
	static QTimer* timer = nullptr;
	static QElapsedTimer clock;
	if ( timer == nullptr ) {
		timer = new QTimer( MainFrame_getWindow() );
		QObject::connect( timer, &QTimer::timeout, []{
			static std::size_t playing = 0;
			// the selected entities' models always play; nothing selected and nothing playing: skip the scene walk
			if ( !g_animateModels && playing == 0 && GlobalSelectionSystem().countSelected() == 0 )
				return;
			QElapsedTimer tick;
			tick.start();
			const std::size_t was = std::exchange( playing, Scene_animateModels( clock.elapsed() / 1000.f ) );
			g_animationTickMs = tick.nsecsElapsed() / 1e6f;
			if ( g_camwnd != nullptr && ( playing != 0 || was != 0 ) ) // nothing selected: no redraw
				CamWnd_Update( *g_camwnd );
		} );
	}
	g_animate_models_item.update();
	if ( !timer->isActive() ) { // always on: the selected models play
		clock.start();
		timer->start( 40 );
	}
	if ( !g_animateModels ) {
		Scene_animateModels( -1 ); // unselected ones stop at once
		UpdateAllWindows();
	}
}
void AnimateModelsToggle(){
	g_animateModels ^= 1;
	AnimateModels_update();
}

// scripted_sequence: its actor (m_iszEntity, a targetname or classname) waits in m_iszIdle's first frame when the script
// has "Start on Spawn" (16); while the script is selected the actor plays m_iszIdle, m_iszEntry then m_iszPlay, looping
// ponytail: exact names only (no '*' wildcards); the actor animates in place, it does not walk to the script
static bool Scene_scriptedSequences( float time ){	///< returns whether a selected script is playing
	struct Script { std::string idle, entry, play; bool spawn, selected; };
	std::multimap<std::string, Script> scripts;
	const auto lower = []( std::string text ){ for ( char& c : text ) c = std::tolower( static_cast<unsigned char>( c ) ); return text; };
	Scene_forEachEntity( [&]( scene::Instance& instance ){
		const Entity* entity = Node_getEntity( instance.path().top() );
		if ( entity == nullptr || !string_equal_nocase( entity->getClassName(), "scripted_sequence" ) || string_empty( entity->getKeyValue( "m_iszEntity" ) ) )
			return;
		const bool spawn = ( atoi( entity->getKeyValue( "spawnflags" ) ) & 16 ) != 0, selected = Instance_isSelected( instance );
		if ( spawn || selected )
			scripts.emplace( lower( entity->getKeyValue( "m_iszEntity" ) ),
			                 Script{ entity->getKeyValue( "m_iszIdle" ), entity->getKeyValue( "m_iszEntry" ), entity->getKeyValue( "m_iszPlay" ), spawn, selected } );
	} );

	static std::map<ModelAnimated*, std::pair<int, float>> posed; // what this pass set, so others' previews are left alone
	bool playing = false;
	class Walker : public scene::Graph::Walker
	{
	public:
		const std::function<void( ModelAnimated&, const Entity& )> f;
		Walker( std::function<void( ModelAnimated&, const Entity& )> f ) : f( std::move( f ) ){}
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( ModelAnimated* animated = InstanceTypeCast<ModelAnimated>::cast( instance ); animated != nullptr && path.size() > 2 )
				if ( const Entity* entity = Node_getEntity( path.parent() ) )
					f( *animated, *entity );
			return true;
		}
	};
	GlobalSceneGraph().traverse( Walker( [&]( ModelAnimated& model, const Entity& entity ){
		const Script* script = nullptr;
		for ( const char* key : { entity.getKeyValue( "targetname" ), entity.getClassName() } )
			if ( !string_empty( key ) )
				for ( auto [ i, end ] = scripts.equal_range( lower( key ) ); i != end; ++i )
					if ( script == nullptr || ( i->second.selected && !script->selected ) )
						script = &i->second;

		std::pair<int, float> pose( -1, 0.f );
		if ( script != nullptr ) {
			const auto names = model.sequences();
			const auto index = [&]( const std::string& name ){
				for ( std::size_t i = 0; i < names.size(); ++i )
					if ( !name.empty() && string_equal_nocase( names[i].c_str(), name.c_str() ) )
						return int( i );
				return -1;
			};
			if ( script->selected ) {
				std::vector<std::pair<int, float>> chain; // sequence, duration
				for ( const std::string* name : { &script->idle, &script->entry, &script->play } )
					if ( const int i = index( *name ); i >= 0 && model.sequenceDuration( i ) > 0 )
						chain.emplace_back( i, model.sequenceDuration( i ) );
				float total = 0;
				for ( const auto& [ i, d ] : chain )
					total += d;
				if ( total > 0 ) {
					float t = std::fmod( time, total );
					for ( const auto& [ i, d ] : chain ) {
						if ( t <= d ) {
							pose = { i, t };
							break;
						}
						t -= d;
					}
					playing = true;
				}
			}
			else
				pose = { index( script->idle ), 0.f };
		}

		if ( const auto it = posed.find( &model ); pose.first < 0 ) {
			if ( it != posed.end() ) {
				model.setPreviewPose( -1, 0 );
				posed.erase( it );
			}
		}
		else if ( it == posed.end() || it->second != pose ) {
			model.setPreviewPose( pose.first, pose.second );
			posed[&model] = pose;
		}
	} ) );
	return playing;
}

static void ScriptedSequences_update(){
	static QPointer<QTimer> timer; // gone with the main window at quit, while the map unloads
	static bool created = false;
	static QElapsedTimer clock;
	static bool queued = false;
	if ( !created ) {
		created = true;
		timer = new QTimer( MainFrame_getWindow() );
		QObject::connect( timer, &QTimer::timeout, []{
			if ( !Scene_scriptedSequences( clock.elapsed() / 1000.f ) )
				timer->stop();
			UpdateAllWindows();
		} );
	}
	if ( timer == nullptr || std::exchange( queued, true ) )
		return;
	QTimer::singleShot( 0, []{ // once per burst of scene/selection changes
		queued = false;
		if ( timer == nullptr )
			return;
		if ( Scene_scriptedSequences( timer->isActive() ? clock.elapsed() / 1000.f : 0 ) ) {
			if ( !timer->isActive() ) {
				clock.start();
				timer->start( 40 );
			}
		}
		else
			timer->stop();
		UpdateAllWindows();
	} );
}
static void ScriptedSequences_selectionChanged( const Selectable& ){
	static const bool started = ( AnimateModels_update(), true ); // starts the selected models' playback timer, once
	(void)started;
	ScriptedSequences_update();
	void ChoreoScenes_selectionChanged(); // choreowindow.cpp
	ChoreoScenes_selectionChanged();
}
ToggleItem g_render_skybox_item{ BoolExportCaller( g_camwindow_globals_private.m_bRenderSkybox ) };
static void RenderSkybox_set( bool value ){
	g_camwindow_globals_private.m_bRenderSkybox = value;
	g_render_skybox_item.update();
	if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}
static void ShowFps_set( bool value ){
	g_camwindow_globals_private.m_bShowFps = value;
	if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}
static void RenderSkyboxToggle(){
	RenderSkybox_set( !g_camwindow_globals_private.m_bRenderSkybox );
}
ToggleItem g_render_fog_item{ BoolExportCaller( g_camwindow_globals_private.m_bRenderFog ) };
static void RenderFog_set( bool value ){
	g_camwindow_globals_private.m_bRenderFog = value;
	g_render_fog_item.update();
	if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}
static void RenderFogToggle(){
	RenderFog_set( !g_camwindow_globals_private.m_bRenderFog );
}
bool g_renderMaterials = false; // renderstate.cpp: every moving material (scrolling, animated, conveyors) plays, not only selected
ToggleItem g_render_materials_item{ BoolExportCaller( g_renderMaterials ) };
static void RenderMaterials_set( bool value ){
	g_renderMaterials = value;
	g_render_materials_item.update();
	if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}
static void RenderMaterialsToggle(){
	RenderMaterials_set( !g_renderMaterials );
}
bool g_renderWater = false; // renderstate.cpp: every water surface drawn as in game (refraction, fog, sky), not only selected or in Game View
ToggleItem g_render_water_item{ BoolExportCaller( g_renderWater ) };
static void RenderWater_set( bool value ){
	g_renderWater = value;
	g_render_water_item.update();
	if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}
static void RenderWaterToggle(){
	RenderWater_set( !g_renderWater );
}

// View > Camera > Compiled Lighting: the lightmaps vrad baked into the map's last compile (the .bsp beside the map
// file, else in <game>/maps), read by the game's vrad_dll.so (bmsgame.cpp) and laid over the 3D view's faces;
// read again when the .bsp changes. Faces moved since that compile show the old light where they were.
// ponytail: world faces only (brush entities and static props unlit), light style 0, no bump directions
#include "bmsgame.h"
#include "os/path.h"
#include <sys/stat.h>
bool g_renderLightmaps = false;
ToggleItem g_render_lightmaps_item{ BoolExportCaller( g_renderLightmaps ) };
static void RenderLightmaps_set( bool value ){
	g_renderLightmaps = value;
	g_render_lightmaps_item.update();
	if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}
static void RenderLightmapsToggle(){
	RenderLightmaps_set( !g_renderLightmaps );
}
static struct
{
	std::string path;
	std::int64_t mtime = 0;
	BmsLightmaps data;
	GLuint texture = 0, buffer = 0;
	bool checked = false, uploaded = false;
} g_lightmaps;
static std::int64_t Lightmaps_mtime( const std::string& path ){
	struct stat st;
	return stat( path.c_str(), &st ) == 0 ? std::int64_t( st.st_mtimespec.tv_sec ) * 1000000000 + st.st_mtimespec.tv_nsec : 0;
}
// the map's last compile (the newest of the .bsp beside it and the copy in the mod's maps/), read again when it changes;
// nullptr while there is none
static const BmsLightmaps* Compiled_data(){
	// the newest of the compile's .bsp and the copy in maps/
	const char* mapName = Map_Name( g_map );
	std::string path;
	std::int64_t mtime = 0;
	const std::string base( mapName, path_get_filename_base_end( mapName ) );
	for ( std::string candidate : { base + ".bsp", std::string( EnginePath_get() ) + gamename_get() + "/maps/" + path_get_filename_start( base.c_str() ) + ".bsp" } )
		if ( const std::int64_t time = Lightmaps_mtime( candidate ); time > mtime ) {
			path = candidate;
			mtime = time;
		}
	if ( !g_lightmaps.checked || path != g_lightmaps.path || mtime != g_lightmaps.mtime ) {
		g_lightmaps.checked = true;
		g_lightmaps.path = path;
		g_lightmaps.mtime = mtime;
		g_lightmaps.uploaded = false;
		g_lightmaps.data = {};
		if ( path.empty() )
			globalWarningStream() << "Compiled Lighting: " << path_get_filename_start( mapName ) << " has not been compiled (no .bsp)\n";
		else if ( !BmsGame_load( EnginePath_get() ) || !BmsGame_loadLightmaps( path.c_str(), g_lightmaps.data ) )
			globalErrorStream() << "Compiled Lighting: " << BmsGame_error();
		else {
			const BmsLightmaps& d = g_lightmaps.data;
			globalOutputStream() << "Compiled Lighting: " << d.faces << " faces' " << ( d.hdr ? "HDR" : "LDR" )
			                     << " lightmaps from " << path.c_str() << " (vrad_dll.so)\n";
			globalOutputStream() << "Compiled map: " << Unsigned( d.lights.size() ) << " lights, " << Unsigned( d.ambient.size() ) << " ambient samples, "
			                     << d.clusters << " visibility clusters, " << Unsigned( d.occluders.size() ) << " occluder polygons, "
			                     << Unsigned( d.cubemaps.size() ) << " cubemaps\n";
		}
		if ( !path.empty() && Lightmaps_mtime( mapName ) > mtime ) // the lighting is the last compile's: lights and props moved since show where they were
			globalWarningStream() << "Compiled Lighting: " << path_get_filename_start( mapName ) << " was saved after its .bsp was compiled: the lighting may be out of date (recompile with Build)\n";
	}
	return g_lightmaps.data.vertices.empty() ? nullptr : &g_lightmaps.data;
}
// View > Camera > Compiled Map: what the last compile's .bsp holds besides the lightmaps
bool g_compiledLights = false, g_compiledSamples = false, g_compiledAmbient = false, g_compiledVisibility = false, g_compiledOccluders = false;
ToggleItem g_compiled_lights_item{ BoolExportCaller( g_compiledLights ) };
ToggleItem g_compiled_samples_item{ BoolExportCaller( g_compiledSamples ) };
ToggleItem g_compiled_ambient_item{ BoolExportCaller( g_compiledAmbient ) };
ToggleItem g_compiled_visibility_item{ BoolExportCaller( g_compiledVisibility ) };
ToggleItem g_compiled_occluders_item{ BoolExportCaller( g_compiledOccluders ) };
template<bool* value, ToggleItem* item>
void Compiled_toggle(){
	*value = !*value;
	item->update();
	if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}

// Compiled Visibility: what vvis's PVS hides from the camera's cluster, and what a func_occluder's polygons cover, isn't
// drawn; a camera outside the compiled world (in a wall, the void) sees everything
// ponytail: a whole box hidden behind one occluder polygon only (the engine also joins neighbouring ones); things put in
// the void since the compile are hidden with it
class CompiledView final : public VolumeTest
{
	const VolumeTest& m_view;
	const BmsLightmaps& m_data;
	const int m_cluster;
	bool hidden( const AABB& box ) const {
		const float mins[3] = { box.origin.x() - box.extents.x() - 1, box.origin.y() - box.extents.y() - 1, box.origin.z() - box.extents.z() - 1 };
		const float maxs[3] = { box.origin.x() + box.extents.x() + 1, box.origin.y() + box.extents.y() + 1, box.origin.z() + box.extents.z() + 1 };
		if ( m_cluster >= 0 && !m_data.forLeaves( mins, maxs, [&]( const BmsLightmaps::Leaf& leaf ){ return leaf.cluster >= 0 && m_data.sees( m_cluster, leaf.cluster ); } ) )
			return true;
		const Vector3& eye = m_view.getViewer();
		for ( const BmsLightmaps::Occluder& o : m_data.occluders ) {
			const Vector3 n( o.normal[0], o.normal[1], o.normal[2] );
			const float side = vector3_dot( n, eye ) - o.dist; // the box all on the other side of the polygon's plane
			if ( std::fabs( side ) < 1 )
				continue;
			bool behind = true;
			for ( int c = 0; c < 8 && behind; ++c ) {
				const Vector3 corner( c & 1 ? maxs[0] : mins[0], c & 2 ? maxs[1] : mins[1], c & 4 ? maxs[2] : mins[2] );
				behind = ( vector3_dot( n, corner ) - o.dist ) * side < 0;
			}
			// and inside the pyramid from the eye through the polygon's edges
			const std::size_t count = o.points.size() / 3;
			Vector3 middle( 0, 0, 0 );
			for ( std::size_t i = 0; i < count; ++i )
				middle += Vector3( o.points[i * 3], o.points[i * 3 + 1], o.points[i * 3 + 2] ) / float( count );
			for ( std::size_t i = 0; i < count && behind; ++i ) {
				const Vector3 a( o.points[i * 3], o.points[i * 3 + 1], o.points[i * 3 + 2] );
				const std::size_t j = ( i + 1 ) % count;
				const Vector3 b( o.points[j * 3], o.points[j * 3 + 1], o.points[j * 3 + 2] );
				const Vector3 edge = vector3_cross( a - eye, b - eye );
				const float inside = vector3_dot( edge, middle - eye );
				for ( int c = 0; c < 8 && behind; ++c ) {
					const Vector3 corner( c & 1 ? maxs[0] : mins[0], c & 2 ? maxs[1] : mins[1], c & 4 ? maxs[2] : mins[2] );
					behind = vector3_dot( edge, corner - eye ) * inside > 0;
				}
			}
			if ( behind )
				return true;
		}
		return false;
	}
public:
	CompiledView( const VolumeTest& view, const BmsLightmaps& data, int cluster ) : m_view( view ), m_data( data ), m_cluster( cluster ){
	}
	bool TestPoint( const Vector3& point ) const override { return m_view.TestPoint( point ); }
	bool TestLine( const Segment& segment ) const override { return m_view.TestLine( segment ); }
	bool TestPlane( const Plane3& plane ) const override { return m_view.TestPlane( plane ); }
	bool TestPlane( const Plane3& plane, const Matrix4& localToWorld ) const override { return m_view.TestPlane( plane, localToWorld ); }
	VolumeIntersectionValue TestAABB( const AABB& aabb ) const override {
		const VolumeIntersectionValue result = m_view.TestAABB( aabb );
		return result == c_volumeOutside || !hidden( aabb ) ? result : c_volumeOutside;
	}
	VolumeIntersectionValue TestAABB( const AABB& aabb, const Matrix4& localToWorld ) const override {
		const VolumeIntersectionValue result = m_view.TestAABB( aabb, localToWorld );
		return result == c_volumeOutside || !hidden( aabb_for_oriented_aabb_safe( aabb, localToWorld ) ) ? result : c_volumeOutside;
	}
	bool fill() const override { return m_view.fill(); }
	const Matrix4& GetViewport() const override { return m_view.GetViewport(); }
	const Matrix4& GetProjection() const override { return m_view.GetProjection(); }
	const Matrix4& GetModelview() const override { return m_view.GetModelview(); }
	const Matrix4& GetViewMatrix() const override { return m_view.GetViewMatrix(); }
	const Vector3& getViewer() const override { return m_view.getViewer(); }
	const Vector3& getViewDir() const override { return m_view.getViewDir(); }
};

// the first frame of a map: everything in it drawn, nothing culled, so the materials, decals, sprites and textures that
// load when first drawn load while the map loads, not as the camera turns to them
class WarmUpView final : public VolumeTest
{
	const VolumeTest& m_view;
public:
	WarmUpView( const VolumeTest& view ) : m_view( view ){
	}
	bool TestPoint( const Vector3& point ) const override { return true; }
	bool TestLine( const Segment& segment ) const override { return true; }
	bool TestPlane( const Plane3& plane ) const override { return true; }
	bool TestPlane( const Plane3& plane, const Matrix4& localToWorld ) const override { return true; }
	VolumeIntersectionValue TestAABB( const AABB& aabb ) const override { return c_volumePartial; }
	VolumeIntersectionValue TestAABB( const AABB& aabb, const Matrix4& localToWorld ) const override { return c_volumePartial; }
	bool fill() const override { return m_view.fill(); }
	const Matrix4& GetViewport() const override { return m_view.GetViewport(); }
	const Matrix4& GetProjection() const override { return m_view.GetProjection(); }
	const Matrix4& GetModelview() const override { return m_view.GetModelview(); }
	const Matrix4& GetViewMatrix() const override { return m_view.GetViewMatrix(); }
	const Vector3& getViewer() const override { return m_view.getViewer(); }
	const Vector3& getViewDir() const override { return m_view.getViewDir(); }
};
static bool WarmUp_needed(){
	static const scene::Node* root = nullptr;
	static std::string name;
	if ( &GlobalSceneGraph().root() == root && name == Map_Name( g_map ) )
		return false;
	root = &GlobalSceneGraph().root();
	name = Map_Name( g_map );
	return true;
}

// Compiled Lights: vrad's world lights (where the compile put them, instances' too) in their colour, a spot's aim as a
// line; Ambient Samples: each leaf's ambient cube, its six sides in their light; Occluders: func_occluder's polygons
static void Compiled_drawOverlays( const BmsLightmaps& data, const Vector3& viewer ){
	gl().glUseProgram( 0 );
	gl().glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
	gl().glDisable( GL_POLYGON_STIPPLE );
	gl().glDisable( GL_ALPHA_TEST );
	gl().glDisable( GL_POLYGON_OFFSET_FILL );
	gl().glDisable( GL_TEXTURE_2D );
	gl().glDisable( GL_LIGHTING );
	gl().glDisable( GL_FOG );
	gl().glDisable( GL_CULL_FACE );
	gl().glDisable( GL_BLEND );
	gl().glEnable( GL_DEPTH_TEST );
	gl().glDepthFunc( GL_LEQUAL );
	gl().glDepthMask( GL_TRUE );
	gl().glDisableClientState( GL_VERTEX_ARRAY );
	gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );
	gl().glDisableClientState( GL_COLOR_ARRAY );
	gl().glDisableClientState( GL_NORMAL_ARRAY );
	const auto screen = []( const float* rgb, float scale ){ // linear light -> a visible colour
		const float top = std::max( { rgb[0], rgb[1], rgb[2], 1e-6f } ) * scale;
		gl().glColor3f( std::pow( std::min( rgb[0] / top, 1.f ), 1 / 2.2f ), std::pow( std::min( rgb[1] / top, 1.f ), 1 / 2.2f ), std::pow( std::min( rgb[2] / top, 1.f ), 1 / 2.2f ) );
	};
	if ( g_compiledLights ) {
		gl().glLineWidth( 2 );
		gl().glBegin( GL_LINES );
		for ( const BmsLightmaps::Light& l : data.lights ) {
			if ( l.type == 3 || l.type == 5 ) // the sun and the sky's ambient: no place
				continue;
			screen( l.colour, 1 );
			const float r = l.type == 0 ? 4 : 8; // emit_surface: a light texture's patch
			for ( int axis = 0; axis < 3; ++axis ) {
				float a[3] = { l.origin[0], l.origin[1], l.origin[2] }, b[3] = { l.origin[0], l.origin[1], l.origin[2] };
				a[axis] -= r;
				b[axis] += r;
				gl().glVertex3fv( a );
				gl().glVertex3fv( b );
			}
			if ( l.type == 2 ) {
				gl().glVertex3fv( l.origin );
				gl().glVertex3f( l.origin[0] + l.direction[0] * 48, l.origin[1] + l.direction[1] * 48, l.origin[2] + l.direction[2] * 48 );
			}
		}
		gl().glEnd();
		gl().glLineWidth( 1 );
	}
	if ( g_compiledSamples ) {
		// the nearer 4096 units; an 8 unit cube each, its sides in the light coming from that way, all on one scale: c / ( c + k ),
		// k the samples' median side (a typical side shows half bright; their light spans decades)
		std::vector<float> sides;
		for ( const BmsLightmaps::AmbientSample& a : data.ambient )
			for ( const auto& side : a.cube )
				sides.push_back( std::max( { side[0], side[1], side[2] } ) );
		std::nth_element( sides.begin(), sides.begin() + sides.size() / 2, sides.end() );
		const float k = std::max( sides.empty() ? 0.f : sides[sides.size() / 2], 1e-12f );
		const auto tone = [k]( float c ){ return std::pow( c / ( c + k ), 1 / 2.2f ); };
		gl().glBegin( GL_QUADS );
		for ( const BmsLightmaps::AmbientSample& a : data.ambient ) {
			const Vector3 o( a.origin[0], a.origin[1], a.origin[2] );
			if ( vector3_length_squared( o - viewer ) > 4096.f * 4096.f )
				continue;
			for ( int side = 0; side < 6; ++side ) {
				const int axis = side / 2;
				const float sign = side & 1 ? -1.f : 1.f;
				gl().glColor3f( tone( a.cube[side][0] ), tone( a.cube[side][1] ), tone( a.cube[side][2] ) );
				for ( int corner = 0; corner < 4; ++corner ) {
					float p[3];
					p[axis] = a.origin[axis] + sign * 4;
					p[( axis + 1 ) % 3] = a.origin[( axis + 1 ) % 3] + ( corner == 1 || corner == 2 ? 4 : -4 );
					p[( axis + 2 ) % 3] = a.origin[( axis + 2 ) % 3] + ( corner >= 2 ? 4 : -4 );
					gl().glVertex3fv( p );
				}
			}
		}
		gl().glEnd();
	}
	if ( g_compiledOccluders ) {
		gl().glEnable( GL_BLEND );
		gl().glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		gl().glDepthMask( GL_FALSE );
		for ( const BmsLightmaps::Occluder& o : data.occluders ) {
			gl().glColor4f( 1, 0, 1, 0.25f );
			gl().glBegin( GL_POLYGON );
			for ( std::size_t i = 0; i < o.points.size(); i += 3 )
				gl().glVertex3fv( &o.points[i] );
			gl().glEnd();
			gl().glColor4f( 1, 0, 1, 1 );
			gl().glBegin( GL_LINE_LOOP );
			for ( std::size_t i = 0; i < o.points.size(); i += 3 )
				gl().glVertex3fv( &o.points[i] );
			gl().glEnd();
		}
		gl().glDepthMask( GL_TRUE );
		gl().glDisable( GL_BLEND );
	}
	gl().glColor4f( 1, 1, 1, 1 );
}

// Render Light with Compiled Ambient: the ambient term from the ambient cubes nearest the camera, not light_environment's
static void Compiled_prepareAmbient( const BmsLightmaps* data, const Vector3& viewer ){
	LightPreview& lp = g_lightPreview;
	lp.ambientSamples.clear();
	if ( data == nullptr || !g_compiledAmbient )
		return;
	std::vector<std::pair<float, const BmsLightmaps::AmbientSample*>> near;
	for ( const BmsLightmaps::AmbientSample& a : data->ambient )
		near.emplace_back( vector3_length_squared( Vector3( a.origin[0], a.origin[1], a.origin[2] ) - viewer ), &a );
	const std::size_t keep = std::min( near.size(), LightPreview::maxAmbient );
	std::partial_sort( near.begin(), near.begin() + keep, near.end(), []( const auto& a, const auto& b ){ return a.first < b.first; } );
	for ( std::size_t i = 0; i < keep; ++i ) {
		const BmsLightmaps::AmbientSample& a = *near[i].second;
		LightPreview::Ambient sample;
		sample.origin = Vector3( a.origin[0], a.origin[1], a.origin[2] );
		for ( int side = 0; side < 6; ++side )
			sample.cube[side] = Vector3( a.cube[side][0], a.cube[side][1], a.cube[side][2] );
		lp.ambientSamples.push_back( sample );
	}
}

static std::vector<int> g_visibleLitFaces; // Compiled Visibility: the lightmapped faces the camera's cluster sees ( -1: all )
static void Lightmaps_draw(){
	if ( Compiled_data() == nullptr )
		return;
	if ( !g_lightmaps.uploaded ) {
		if ( g_lightmaps.texture == 0 )
			gl().glGenTextures( 1, &g_lightmaps.texture );
		gl().glBindTexture( GL_TEXTURE_2D, g_lightmaps.texture );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		gl().glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, g_lightmaps.data.width, g_lightmaps.data.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_lightmaps.data.rgba.data() );
		if ( g_lightmaps.buffer == 0 )
			gl().glGenBuffers( 1, &g_lightmaps.buffer );
		gl().glBindBuffer( GL_ARRAY_BUFFER, g_lightmaps.buffer );
		gl().glBufferData( GL_ARRAY_BUFFER, g_lightmaps.data.vertices.size() * sizeof( float ), g_lightmaps.data.vertices.data(), GL_STATIC_DRAW );
		gl().glBindBuffer( GL_ARRAY_BUFFER, 0 );
		g_lightmaps.uploaded = true;
	}
	// the faces already drawn, times twice the lightmap (the game's overbright), where the drawn depth is
	gl().glUseProgram( 0 );
	gl().glActiveTexture( GL_TEXTURE0 );
	gl().glClientActiveTexture( GL_TEXTURE0 );
	gl().glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
	gl().glDisable( GL_LIGHTING );
	gl().glDisable( GL_FOG );
	gl().glDisable( GL_CULL_FACE );
	gl().glDisable( GL_ALPHA_TEST );
	gl().glDisable( GL_POLYGON_STIPPLE );
	gl().glEnable( GL_TEXTURE_2D );
	gl().glBindTexture( GL_TEXTURE_2D, g_lightmaps.texture );
	gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE );
	gl().glEnable( GL_DEPTH_TEST );
	gl().glDepthFunc( GL_LEQUAL );
	gl().glDepthMask( GL_FALSE );
	gl().glEnable( GL_POLYGON_OFFSET_FILL );
	gl().glPolygonOffset( -1, -4 );
	gl().glEnable( GL_BLEND );
	gl().glBlendFunc( GL_DST_COLOR, GL_SRC_COLOR );
	gl().glColor4f( 1, 1, 1, 1 );
	gl().glDisableClientState( GL_COLOR_ARRAY );
	gl().glDisableClientState( GL_NORMAL_ARRAY );
	gl().glEnableClientState( GL_VERTEX_ARRAY );
	gl().glEnableClientState( GL_TEXTURE_COORD_ARRAY );
	gl().glBindBuffer( GL_ARRAY_BUFFER, g_lightmaps.buffer );
	gl().glVertexPointer( 3, GL_FLOAT, 5 * sizeof( float ), nullptr );
	gl().glTexCoordPointer( 2, GL_FLOAT, 5 * sizeof( float ), reinterpret_cast<const void*>( 3 * sizeof( float ) ) );
	if ( !g_visibleLitFaces.empty() && g_visibleLitFaces.front() == -1 )
		gl().glDrawArrays( GL_TRIANGLES, 0, GLsizei( g_lightmaps.data.vertices.size() / 5 ) );
	else
		for ( const int face : g_visibleLitFaces ) {
			const BmsLightmaps::LitFace& f = g_lightmaps.data.litFaces[face];
			gl().glDrawArrays( GL_TRIANGLES, f.firstVertex, f.vertexCount );
		}
	gl().glBindBuffer( GL_ARRAY_BUFFER, 0 );
	gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );
	gl().glDisable( GL_POLYGON_OFFSET_FILL );
	gl().glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
	gl().glDisable( GL_BLEND );
	gl().glDisable( GL_TEXTURE_2D );
	gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
	gl().glDepthMask( GL_TRUE );
}

// View > Camera > Game Renderer: the brush faces drawn by the game's own renderer (materialsystem.so with
// shaderapimetal.so, bmsgame.cpp) and laid behind the editor's drawing; the faces still write the depth here, so
// selection, handles, models and entities sit in front of or behind them as before
// ponytail: brush faces only (displacements, models, sprites, overlays still the editor's), no lightmaps (white)
bool g_gameRenderer = false;
ToggleItem g_game_renderer_item{ BoolExportCaller( g_gameRenderer ) };
static void GameRenderer_set( bool value ){
	g_gameRenderer = value;
	g_game_renderer_item.update();
	if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}
static void GameRendererToggle(){
	GameRenderer_set( !g_gameRenderer );
}
// set up from the event loop once asked for, not inside a paint; the editor draws alone until then
static bool GameRenderer_ready(){
	static bool asked = false;
	if ( !BmsRender_ready() && !asked ) {
		asked = true;
		QTimer::singleShot( 0, [](){
			extern bool BmsGame_mountGame();
			if ( !BmsGame_mountGame() || !BmsRender_init() ) {
				globalErrorStream() << "Game Renderer: " << BmsGame_error();
				GameRenderer_set( false );
			}
			else if ( g_camwnd != nullptr )
				CamWnd_Update( *g_camwnd );
		} );
	}
	return BmsRender_ready();
}
static bool GameRenderer_draw( int width, int height, const Matrix4& modelview, const Matrix4& projection, const Vector3& clear,
                               const std::vector<BmsRenderFace>& faces ){
	static std::vector<std::uint8_t> rgba;
	static GLuint texture = 0;
	int w = width, h = height;
	if ( !BmsRender_frame( w, h, reinterpret_cast<const float*>( &modelview ),
	                                               reinterpret_cast<const float*>( &projection ), &clear[0], faces, rgba ) ) {
		globalErrorStream() << "Game Renderer: " << BmsGame_error();
		return false;
	}
	if ( texture == 0 )
		gl().glGenTextures( 1, &texture );
	gl().glUseProgram( 0 );
	gl().glActiveTexture( GL_TEXTURE0 );
	gl().glBindTexture( GL_TEXTURE_2D, texture );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	gl().glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data() );
	gl().glMatrixMode( GL_PROJECTION );
	gl().glPushMatrix();
	gl().glLoadIdentity();
	gl().glMatrixMode( GL_MODELVIEW );
	gl().glPushMatrix();
	gl().glLoadIdentity();
	gl().glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
	gl().glDisable( GL_LIGHTING );
	gl().glDisable( GL_FOG );
	gl().glDisable( GL_CULL_FACE );
	gl().glDisable( GL_BLEND );
	gl().glDisable( GL_DEPTH_TEST );
	gl().glDepthMask( GL_FALSE );
	gl().glEnable( GL_TEXTURE_2D );
	gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE );
	const float quad[] = { -1, -1, 0, 1, 1, -1, 1, 1, 1, 1, 1, 0, -1, 1, 0, 0 }; // its top row first
	gl().glBindBuffer( GL_ARRAY_BUFFER, 0 );
	gl().glDisableClientState( GL_COLOR_ARRAY );
	gl().glDisableClientState( GL_NORMAL_ARRAY );
	gl().glEnableClientState( GL_VERTEX_ARRAY );
	gl().glEnableClientState( GL_TEXTURE_COORD_ARRAY );
	gl().glVertexPointer( 2, GL_FLOAT, 4 * sizeof( float ), quad );
	gl().glTexCoordPointer( 2, GL_FLOAT, 4 * sizeof( float ), quad + 2 );
	gl().glDrawArrays( GL_QUADS, 0, 4 );
	gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );
	gl().glDisable( GL_TEXTURE_2D );
	gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
	gl().glBindTexture( GL_TEXTURE_2D, 0 );
	gl().glDepthMask( GL_TRUE );
	gl().glEnable( GL_DEPTH_TEST );
	gl().glMatrixMode( GL_PROJECTION );
	gl().glPopMatrix();
	gl().glMatrixMode( GL_MODELVIEW );
	gl().glPopMatrix();
	return true;
}
// the env_fog_controller the game fogs the map with: an enabled one, the master (spawnflags 1) first
// Render Light: the map's lights as vrad reads them (utils/vrad/lightmap.cpp ParseLightGeneric, ParseLightSpot,
// SetLightFalloffParams; public/map_utils.cpp SetupLightNormalFromProps), gathered again when the scene changes
bool g_renderLight = false;
int g_lightRange = 4096; // Render Light: only the lights within this of the camera
ToggleItem g_render_light_item{ BoolExportCaller( g_renderLight ) };
static void RenderLight_set( bool value ){
	g_renderLight = value;
	g_render_light_item.update();
	if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}
static void RenderLightToggle(){
	RenderLight_set( !g_renderLight );
}
static Vector3 Light_colour( const char* value, Vector3 fallback ){ // "r g b [brightness]" -> linear, brightness / 255
	float c[4] = { 0, 0, 0, 0 };
	const int n = std::sscanf( value, "%f %f %f %f", &c[0], &c[1], &c[2], &c[3] );
	if ( n < 1 )
		return fallback;
	if ( n < 3 )
		c[1] = c[2] = c[0];
	Vector3 linear( std::pow( c[0] / 255.f, 2.2f ), std::pow( c[1] / 255.f, 2.2f ), std::pow( c[2] / 255.f, 2.2f ) );
	return n == 4 ? linear * ( c[3] / 255.f ) : linear;
}
static Vector3 Light_direction( Entity& entity ){
	Vector3 angles( 0, 0, 0 );
	string_parse_vector3( entity.getKeyValue( "angles" ), angles );
	float angle = string_read_float( entity.getKeyValue( "angle" ) ), pitch = string_read_float( entity.getKeyValue( "pitch" ) );
	if ( angle == -1 )
		return Vector3( 0, 0, 1 );
	if ( angle == -2 )
		return Vector3( 0, 0, -1 );
	if ( angle == 0 )
		angle = angles[1];
	if ( pitch == 0 )
		pitch = angles[0];
	const float y = degrees_to_radians( angle ), p = degrees_to_radians( pitch );
	return Vector3( std::cos( y ) * std::cos( p ), std::sin( y ) * std::cos( p ), std::sin( p ) );
}
// every entity, those in func_instances' maps too (vbsp merges them into the map), with what places its keys in the
// world: its parent's transform (a func_instance's origin and angles; identity at the top)
class InstanceEntityWalker : public scene::Graph::Walker
{
	const std::function<void( scene::Instance&, Entity&, const Matrix4& )>& m_visit;
public:
	InstanceEntityWalker( const std::function<void( scene::Instance&, Entity&, const Matrix4& )>& visit ) : m_visit( visit ){
	}
	bool pre( const scene::Path& path, scene::Instance& instance ) const override {
		Entity* entity = Node_getEntity( path.top() );
		if ( entity == nullptr )
			return true;
		m_visit( instance, *entity, instance.parent() != nullptr ? instance.parent()->localToWorld() : g_matrix4_identity );
		return entity->getEntityClass().instance; // a func_instance: on into its map
	}
};
static void Lights_gather( std::vector<PreviewLight>& lights, LightPreview& sky ){
	lights.clear();
	sky.sunColour = sky.ambient = Vector3( 0, 0, 0 );
	const std::function<void( scene::Instance&, Entity&, const Matrix4& )> visit = [&]( scene::Instance& instance, Entity& entityRef, const Matrix4& toWorld ){
		Entity* entity = &entityRef;
		const char* classname = entity->getClassName();
		const bool spot = string_equal( classname, "light_spot" );
		if ( string_equal( classname, "light_environment" ) ) {
			sky.sunDirection = vector3_normalised( matrix4_transformed_direction( toWorld, Light_direction( *entity ) ) );
			sky.sunColour = Light_colour( entity->getKeyValue( "_light" ), Vector3( 0, 0, 0 ) );
			sky.ambient = Light_colour( entity->getKeyValue( "_ambient" ), sky.sunColour * 0.5f );
			return;
		}
		if ( ( !spot && !string_equal( classname, "light" ) ) || ( atoi( entity->getKeyValue( "spawnflags" ) ) & 1 ) != 0 ) // 1: initially dark
			return;
		PreviewLight l;
		string_parse_vector3( entity->getKeyValue( "origin" ), l.origin );
		l.origin = matrix4_transformed_point( toWorld, l.origin );
		l.colour = Light_colour( entity->getKeyValue( "_light" ), Vector3( 1, 1, 1 ) );
		if ( const float d50 = string_read_float( entity->getKeyValue( "_fifty_percent_distance" ) ); d50 > 0 ) {
			// 1 / f: f( 0 ) = 1, f( d50 ) = 2, f( d0 ) = 256 (vrad's SolveInverseQuadraticMonotonic, without its monotonic fix)
			float d0 = string_read_float( entity->getKeyValue( "_zero_percent_distance" ) );
			if ( d0 < d50 )
				d0 = 2 * d50;
			const float det = d50 * d0 * d0 - d0 * d50 * d50;
			l.constant = 1;
			l.quadratic = ( d50 * 255 - d0 * 1 ) / det;
			l.linear = ( 1 - l.quadratic * d50 * d50 ) / d50;
		}
		else {
			l.constant = std::max( string_read_float( entity->getKeyValue( "_constant_attn" ) ), 0.f );
			l.linear = std::max( string_read_float( entity->getKeyValue( "_linear_attn" ) ), 0.f );
			l.quadratic = std::max( string_read_float( entity->getKeyValue( "_quadratic_attn" ) ), 0.f );
			if ( l.constant + l.linear + l.quadratic < 1e-4f )
				l.constant = 1;
			l.colour *= l.constant + 100 * l.linear + 100 * 100 * l.quadratic; // as bright at 100 units whatever the falloff
			l.radius = string_read_float( entity->getKeyValue( "_distance" ) );
		}
		if ( spot ) {
			float inner = string_read_float( entity->getKeyValue( "_inner_cone" ) ), outer = string_read_float( entity->getKeyValue( "_cone" ) );
			if ( inner == 0 )
				inner = 10;
			if ( outer < inner )
				outer = inner;
			if ( !( inner == 180 && outer == 180 ) ) {
				l.direction = vector3_normalised( matrix4_transformed_direction( toWorld, Light_direction( *entity ) ) );
				l.inner = std::cos( degrees_to_radians( std::min( inner, 90.f ) ) );
				l.outer = std::cos( degrees_to_radians( std::min( outer, 90.f ) ) );
				l.exponent = string_read_float( entity->getKeyValue( "_exponent" ) );
			}
		}
		lights.push_back( l );
	};
	GlobalSceneGraph().traverse( InstanceEntityWalker( visit ) );
}
static bool g_lightsDirty = true, g_shadowsDirty = true;
static void Lights_changed(){
	g_lightsDirty = g_shadowsDirty = true;
}
// Render Light's sun shadows (needs Render Light on)
bool g_renderShadows = false;
ToggleItem g_render_shadows_item{ BoolExportCaller( g_renderShadows ) };
static void RenderLight_set( bool value );
static void RenderShadows_set( bool value ){
	g_renderShadows = value;
	g_shadowsDirty = true;
	g_render_shadows_item.update();
	if ( value && !g_renderLight )
		RenderLight_set( true ); // shadows are of Render Light's sun
	else if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}
static void RenderShadowsToggle(){
	RenderShadows_set( !g_renderShadows );
}
// what casts the sun's shadow in vrad: the world's and func_detail's brushes (displacements on them too), brush entities
// with vrad_brush_cast_shadows, prop_static models without disableshadows, all of these in func_instances' maps too (vbsp
// merges them); the shadow pass (renderstate.cpp) then drops
// tools, translucent and sky surfaces
class ShadowCasters : public scene::Graph::Walker
{
	Renderer& m_renderer;
	const VolumeTest& m_volume;
public:
	ShadowCasters( Renderer& renderer, const VolumeTest& volume ) : m_renderer( renderer ), m_volume( volume ){
	}
	bool pre( const scene::Path& path, scene::Instance& instance ) const override {
		if ( !path.top().get().visible() )
			return false;
		if ( const Entity* entity = Node_getEntity( path.top() ) ) {
			const char* name = entity->getClassName();
			return string_equal( name, "worldspawn" ) || string_equal( name, "func_detail" ) || entity->getEntityClass().instance // its map's casters too
			    || string_equal( entity->getKeyValue( "vrad_brush_cast_shadows" ), "1" )
			    || ( string_equal( name, "prop_static" ) && !string_equal( entity->getKeyValue( "disableshadows" ), "1" ) );
		}
		m_renderer.PushState();
		if ( Renderable* renderable = Instance_getRenderable( instance ) )
			renderable->renderSolid( m_renderer, m_volume );
		m_renderer.PopState();
		return true;
	}
};
// the sun's shadow map: a square around the camera ( Render light range ) seen from the sun, drawn again only when the
// scene changes, the sun turns or the camera leaves the middle of it
// ponytail: models' animation doesn't move their shadow; a fixed 4096 map (2 units a texel at the default range)
static void Shadows_prepare( const Vector3& viewer, Shader* select0, int width, int height ){
	LightPreview& lp = g_lightPreview;
	static bool valid = false;
	static Vector3 center( 1e9f, 1e9f, 1e9f ), sun( 0, 0, 0 );
	static float range = 0;
	if ( !g_renderShadows || vector3_length_squared( lp.sunColour ) == 0 ) {
		lp.shadows = false;
		return;
	}
	const int size = 4096;
	const float R = std::max( float( g_lightRange ), 1024.f ), far = 4 * R; // depth clamp keeps the casters beyond it
	const Vector3 d = vector3_normalised( lp.sunDirection );
	Vector3 off = viewer - center;
	off -= d * vector3_dot( off, d );
	if ( g_shadowsDirty || !vector3_equal_epsilon( sun, d, 1e-4f ) || range != R || vector3_length( off ) > R / 4 ) {
		g_shadowsDirty = false;
		sun = d;
		range = R;
		center = Vector3( std::round( viewer.x() / 256 ) * 256, std::round( viewer.y() / 256 ) * 256, std::round( viewer.z() / 256 ) * 256 );
		// looking along the sun's rays from far behind the square's middle
		const Vector3 r = vector3_normalised( vector3_cross( d, std::fabs( d.z() ) < 0.99f ? Vector3( 0, 0, 1 ) : Vector3( 1, 0, 0 ) ) );
		const Vector3 u = vector3_cross( r, d );
		const Vector3 eye = center - d * ( far / 2 );
		const Matrix4 modelview( r.x(), u.x(), -d.x(), 0,
		                         r.y(), u.y(), -d.y(), 0,
		                         r.z(), u.z(), -d.z(), 0,
		                         -vector3_dot( r, eye ), -vector3_dot( u, eye ), vector3_dot( d, eye ), 1 );
		const Matrix4 projection( 1 / R, 0, 0, 0, 0, 1 / R, 0, 0, 0, 0, -2 / far, 0, 0, 0, -1, 1 );
		lp.sunViewProj = matrix4_multiplied_by_matrix4( projection, modelview );
		lp.shadowTexel = 1.f / size;
		lp.shadowBias = ( 2 * R / size ) / far; // a texel's worth of depth
		lp.shadowNormal = 1.5f * ( 2 * R / size );
		valid = LightShadow_begin( size );
		if ( valid ) {
			View view( true );
			view.Construct( projection, modelview, size, size );
			CamRenderer renderer( RENDER_DEPTHTEST | RENDER_DEPTHWRITE | RENDER_FILL | RENDER_TEXTURE | RENDER_ALPHATEST, 0, 0, select0, 0, 0, center );
			GlobalSceneGraph().traverse( ShadowCasters( renderer, view ) );
			renderer.render( modelview, projection );
			LightShadow_end();
			gl().glViewport( 0, 0, width, height );
		}
	}
	lp.shadows = valid;
}
// before the camera draws: the lights nearest to it, as many as the budget (Lights_adapt) allows
static void Lights_prepare( const Vector3& viewer ){
	static std::vector<PreviewLight> all;
	static const bool hooked = ( AddSceneChangeCallback( FreeCaller<void(), Lights_changed>() ), true );
	(void)hooked;
	if ( g_lightsDirty ) {
		Lights_gather( all, g_lightPreview );
		g_lightsDirty = false;
	}
	g_lightPreview.lights.clear();
	const float range2 = float( g_lightRange ) * g_lightRange;
	for ( const PreviewLight& l : all )
		if ( vector3_length_squared( l.origin - viewer ) <= range2 )
			g_lightPreview.lights.push_back( l );
	g_lightPreview.total = all.size();
	const std::size_t keep = std::min( g_lightPreview.budget, LightPreview::max );
	if ( g_lightPreview.lights.size() > keep ) {
		std::partial_sort( g_lightPreview.lights.begin(), g_lightPreview.lights.begin() + keep, g_lightPreview.lights.end(),
		                   [&]( const PreviewLight& a, const PreviewLight& b ){
		                       return vector3_length_squared( a.origin - viewer ) < vector3_length_squared( b.origin - viewer ); } );
		g_lightPreview.lights.resize( keep );
	}
}
// after a frame with Render Light: below 30 FPS light fewer (the nearest) lights, back up while it runs well under it
// ponytail: fixed 30 FPS target and a 4-light floor; a Preferences value if it needs tuning per machine
static void Lights_adapt( float frameMs ){
	std::size_t& budget = g_lightPreview.budget;
	if ( frameMs > 1000.f / 30 && budget > 4 )
		budget = std::max<std::size_t>( 4, budget * 3 / 4 );
	else if ( frameMs < 1000.f / 50 && budget < LightPreview::max )
		budget = std::min( budget + 2, LightPreview::max );
}

static Entity* Map_fogController(){
	class Find : public scene::Graph::Walker
	{
	public:
		mutable Entity* found = nullptr;
		mutable bool master = false;
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( path.size() == 2 ) { // the map's entities, not their brushes
				if ( Entity* entity = Node_getEntity( path.top() ); entity != nullptr && !master
				  && string_equal( entity->getClassName(), "env_fog_controller" ) && !string_equal( entity->getKeyValue( "fogenable" ), "0" ) ) {
					const bool isMaster = ( atoi( entity->getKeyValue( "spawnflags" ) ) & 1 ) != 0;
					if ( found == nullptr || isMaster ) {
						found = entity;
						master = isMaster;
					}
				}
				return false;
			}
			return true;
		}
	} find;
	GlobalSceneGraph().traverse( find );
	return find.found;
}
void fieldOfViewImport( float value );
// View > Camera > Field of View...: the 3D view's horizontal angle, as the preference sets it
static void Camera_fieldOfViewDialog(){
	bool ok = false;
	const int value = QInputDialog::getInt( MainFrame_getWindow(), "Field of View", "3D view horizontal field of view (degrees):",
	                                        int( camera_t::fieldOfView ), 30, 170, 5, &ok );
	if ( ok ) {
		fieldOfViewImport( value );
		if ( g_camwnd != nullptr )
			CamWnd_Update( *g_camwnd );
	}
}
extern ToggleItem g_show_workzone3d;
// the red/white lines from the selection along the axes ("3D workzone")
static void ShowWorkzone3d_set( bool value ){
	g_camwindow_globals_private.m_bShowWorkzone = value;
	g_show_workzone3d.update();
	if ( g_camwnd != nullptr )
		CamWnd_Update( *g_camwnd );
}
static void AnimateModels_set( bool value ){
	g_animateModels = value;
	AnimateModels_update();
}
void ShowStatsToggle(){
	g_camwindow_globals.m_showStats ^= 1;
	g_show_stats.update();
	UpdateAllWindows();
}

ToggleItem g_show_workzone3d( BoolExportCaller( g_camwindow_globals_private.m_bShowWorkzone ) );
void ShowWorkzone3dToggle(){
	g_camwindow_globals_private.m_bShowWorkzone ^= 1;
	g_show_workzone3d.update();
	if ( g_camwnd != 0 ) {
		CamWnd_Update( *g_camwnd );
	}
}

ToggleItem g_show_size3d( BoolExportCaller( g_camwindow_globals_private.m_bShowSize ) );
void ShowSize3dToggle(){
	g_camwindow_globals_private.m_bShowSize ^= 1;
	g_show_size3d.update();
	if ( g_camwnd != 0 ) {
		CamWnd_Update( *g_camwnd );
	}
}

void CamWnd::Cam_Draw(){
//		globalOutputStream() << "Cam_Draw()\n";

	gl().glViewport( 0, 0, m_Camera.width, m_Camera.height );
#if 0
	GLint viewprt[4];
	gl().glGetIntegerv( GL_VIEWPORT, viewprt );
#endif

	// enable depth buffer writes
	gl().glDepthMask( GL_TRUE );
	gl().glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );

	Vector3 clearColour( 0, 0, 0 );
	if ( m_Camera.draw_mode != cd_lighting ) {
		clearColour = g_camwindow_globals.color_cameraback;
	}

	// the sky the toolsskybox faces show follows worldspawn's skyname
	{
		static CopiedString drawnSky;
		const char* sky = "";
		if ( g_camwindow_globals_private.m_bRenderSkybox )
			if ( scene::Node* world = Map_GetWorldspawn( g_map ) )
				if ( Entity* entity = Node_getEntity( *world ) )
					sky = entity->getKeyValue( "skyname" );
		if ( !string_equal( sky, drawnSky.c_str() ) ) {
			drawnSky = sky;
			GlobalShaderSystem().setSourceSky( sky );
			ShaderCache_refreshSky();
		}
	}
	// a selected env_fog_controller's fog over the 3D view, else with View > Camera > Render Fog the map's
	bool fog = false;
	Vector3 fogColour( 0, 0, 0 );
	float fogStart = 0, fogEnd = 0, fogDensity = 1, fogFarZ = 0;
	Entity* fogEntity = nullptr;
	if ( m_Camera.draw_mode != cd_wire ) {
		if ( GlobalSelectionSystem().countSelected() != 0 )
			if ( Entity* entity = Node_getEntity( GlobalSelectionSystem().ultimateSelected().path().top() ) )
				if ( string_equal( entity->getClassName(), "env_fog_controller" ) )
					fogEntity = entity;
		if ( fogEntity == nullptr && g_camwindow_globals_private.m_bRenderFog )
			fogEntity = Map_fogController();
	}
	if ( Entity* entity = fogEntity ) {
		fog = true;
		Vector3 colour( 255, 255, 255 );
		string_parse_vector3( entity->getKeyValue( "fogcolor" ), colour );
		fogColour = colour / 255.f;
		string_parse_float( entity->getKeyValue( "fogstart" ), fogStart );
		string_parse_float( entity->getKeyValue( "fogend" ), fogEnd );
		// as the game's fog: linear from fogstart to fogend, no denser than fogmaxdensity, everything past farz (> 0) gone
		// into the fog colour (renderstate.cpp's fog pass); BMS has no height fog
		string_parse_float( entity->getKeyValue( "fogmaxdensity" ), fogDensity );
		fogDensity = std::clamp( fogDensity, 0.f, 1.f );
		string_parse_float( entity->getKeyValue( "farz" ), fogFarZ );
		clearColour = fogColour;
	}

	gl().glClearColor( clearColour[0], clearColour[1], clearColour[2], 0 );
	gl().glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );

	extern void Renderer_ResetStats();
	Renderer_ResetStats();
	extern void Cull_ResetStats();
	Cull_ResetStats();

	gl().glMatrixMode( GL_PROJECTION );
	gl().glLoadMatrixf( reinterpret_cast<const float*>( &m_Camera.projection ) );

	gl().glMatrixMode( GL_MODELVIEW );
	gl().glLoadMatrixf( reinterpret_cast<const float*>( &m_Camera.modelview ) );


	// one directional light source directly behind the viewer
	{
		GLfloat inverse_cam_dir[4], ambient[4], diffuse[4]; //, material[4];

		ambient[0] = ambient[1] = ambient[2] = 0.4f;
		ambient[3] = 1;
		diffuse[0] = diffuse[1] = diffuse[2] = 0.4f;
		diffuse[3] = 1;
		//material[0] = material[1] = material[2] = 0.8f;
		//material[3] = 1;

		inverse_cam_dir[0] = m_Camera.vpn[0];
		inverse_cam_dir[1] = m_Camera.vpn[1];
		inverse_cam_dir[2] = m_Camera.vpn[2];
		inverse_cam_dir[3] = 0;

		gl().glLightfv( GL_LIGHT0, GL_POSITION, inverse_cam_dir );

		gl().glLightfv( GL_LIGHT0, GL_AMBIENT, ambient );
		gl().glLightfv( GL_LIGHT0, GL_DIFFUSE, diffuse );

		gl().glEnable( GL_LIGHT0 );
	}


	unsigned int globalstate = RENDER_DEPTHTEST
	                         | RENDER_COLOURWRITE
							 | RENDER_DEPTHWRITE
							 | RENDER_ALPHATEST
							 | RENDER_BLEND
							 | RENDER_CULLFACE
							 | RENDER_COLOURARRAY
							 | RENDER_OFFSETLINE
							 | RENDER_FOG
							 | RENDER_COLOURCHANGE;
	switch ( m_Camera.draw_mode )
	{
	case cd_wire:
		break;
	case cd_solid:
		globalstate |= RENDER_FILL
		            | RENDER_LIGHTING
		            | RENDER_SMOOTH
		            | RENDER_SCALED;
		break;
	case cd_texture:
	case cd_texture_plus_wire:
		globalstate |= RENDER_FILL
		            | RENDER_LIGHTING
		            | RENDER_TEXTURE
		            | RENDER_SMOOTH
		            | RENDER_SCALED
		            | RENDER_PROGRAM;
		break;
	case cd_lighting:
		globalstate |= RENDER_FILL
		            | RENDER_LIGHTING
		            | RENDER_TEXTURE
		            | RENDER_SMOOTH
		            | RENDER_SCALED
		            | RENDER_BUMP
		            | RENDER_PROGRAM
		            | RENDER_SCREEN;
		break;
	default:
		globalstate = 0;
		break;
	}

//	if ( !g_xywindow_globals.m_bNoStipple ) {
		globalstate |= RENDER_LINESTIPPLE | RENDER_POLYGONSTIPPLE;
//	}

	// Render Light: its lights, and the sun's shadow map drawn before the camera's renderables are gathered
	if ( g_renderLight ) {
		Lights_prepare( m_Camera.origin );
		if ( m_Camera.draw_mode != cd_wire && m_Camera.draw_mode != cd_solid )
			Shadows_prepare( m_Camera.origin, m_state_select0, m_Camera.width, m_Camera.height );
		else
			g_lightPreview.shadows = false;
		gl().glMatrixMode( GL_PROJECTION );
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &m_Camera.projection ) );
		gl().glMatrixMode( GL_MODELVIEW );
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &m_Camera.modelview ) );
	}

	{
		CamRenderer renderer( globalstate,
		                      g_camwindow_globals_private.m_bFaceWire ? m_state_facewire : 0,
		                      m_Camera.draw_mode == cd_texture_plus_wire ? m_state_wire : 0,
		                      m_state_select0,
		                      g_camwindow_globals_private.m_bFaceFill ? m_state_select1 : 0,
		                      g_camwindow_globals_private.m_bOutlineModels ? m_state_outline : 0,
		                      m_view.getViewer() );
		const bool gameRenderer = g_gameRenderer && m_Camera.draw_mode != cd_wire && m_Camera.draw_mode != cd_solid && GameRenderer_ready();
		// the last compile, read when something shows it
		const BmsLightmaps* compiled = g_renderLightmaps || g_compiledLights || g_compiledSamples || g_compiledAmbient || g_compiledVisibility
		                            || g_compiledOccluders || gameRenderer ? Compiled_data() : nullptr;
		int cluster = -1;
		if ( compiled != nullptr && g_compiledVisibility ) {
			const float eye[3] = { m_view.getViewer().x(), m_view.getViewer().y(), m_view.getViewer().z() };
			if ( const int leaf = compiled->leafAt( eye ); leaf >= 0 && leaf < int( compiled->leaves.size() ) )
				cluster = compiled->leaves[leaf].cluster;
		}
		g_visibleLitFaces.assign( 1, -1 );
		if ( cluster >= 0 ) {
			g_visibleLitFaces.clear();
			for ( std::size_t f = 0; f < compiled->litFaces.size(); ++f )
				for ( const int c : compiled->litFaces[f].clusters )
					if ( compiled->sees( cluster, c ) ) {
						g_visibleLitFaces.push_back( int( f ) );
						break;
					}
		}
		Compiled_prepareAmbient( g_renderLight ? compiled : nullptr, m_view.getViewer() );
		std::vector<BmsRenderFace> gameFaces;
		if ( gameRenderer )
			renderer.collectGameFaces( &gameFaces, m_state_gamedepth );

		if ( gameRenderer && compiled != nullptr ) {
			if ( const int found = BmsRender_setCompiled( g_lightmaps.path, compiled->cubemaps ); found >= 0 )
				globalOutputStream() << "Game Renderer: " << found << " of " << Unsigned( compiled->cubemaps.size() + 1 ) << " cubemaps (with cubemapdefault) from "
				                     << g_lightmaps.path.c_str() << '\n';
		}
		else if ( gameRenderer )
			BmsRender_setCompiled( std::string(), {} );
		if ( WarmUp_needed() ) {
			QElapsedTimer timer;
			timer.start();
			GlobalEntityCreator().setWarmUp( true );
			Scene_Render( renderer, WarmUpView( m_view ) );
			GlobalEntityCreator().setWarmUp( false );
			globalOutputStream() << "Camera: the map's materials loaded (" << int( timer.elapsed() ) << " ms)\n";
		}
		else if ( compiled != nullptr && g_compiledVisibility )
			Scene_Render( renderer, CompiledView( m_view, *compiled, cluster ) );
		else
			Scene_Render( renderer, m_view );
		if ( gameRenderer && !GameRenderer_draw( m_Camera.width, m_Camera.height, m_Camera.modelview, m_Camera.projection,
		                                         Vector3( clearColour[0], clearColour[1], clearColour[2] ), gameFaces ) )
			GameRenderer_set( false ); // its faces are only in the depth pass this time

		if( g_camwindow_globals_private.m_bShowWorkzone && GlobalSelectionSystem().countSelected() != 0 && GlobalSelectionSystem().ManipulatorMode() != SelectionSystem::eUV ){
			m_draw_workzone.render( renderer, m_state_workzone );
		}

		if( g_camwindow_globals_private.m_bShowSize && GlobalSelectionSystem().countSelected() != 0 ){
			m_draw_size.render( renderer, m_state_text, m_view );
		}

		ShaderCache_setFog( fog, fogColour, fogStart, fogEnd, fogDensity, std::max( fogFarZ, 0.f ) );
		g_lightPreview.on = g_renderLight;
		renderer.render( m_Camera.modelview, m_Camera.projection );
		g_lightPreview.on = false;
		ShaderCache_setFog( false );
	}

	if ( g_renderLightmaps && m_Camera.draw_mode != cd_wire && m_Camera.draw_mode != cd_lighting )
		Lightmaps_draw();
	if ( ( g_compiledLights || g_compiledSamples || g_compiledOccluders ) && m_Camera.draw_mode != cd_lighting )
		if ( const BmsLightmaps* compiled = Compiled_data() )
			Compiled_drawOverlays( *compiled, m_view.getViewer() );

	// prepare for 2d stuff
	gl().glColor4f( 1, 1, 1, 1 );
	gl().glDisable( GL_BLEND );
	gl().glMatrixMode( GL_PROJECTION );
	gl().glLoadIdentity();
	gl().glOrtho( 0, m_Camera.width, 0, m_Camera.height, -100, 100 );
	gl().glScalef( 1, -1, 1 );
	gl().glTranslatef( 0, -m_Camera.height, 0 );
	gl().glMatrixMode( GL_MODELVIEW );
	gl().glLoadIdentity();

	gl().glClientActiveTexture( GL_TEXTURE0 );
	gl().glActiveTexture( GL_TEXTURE0 );

	gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );
	gl().glDisableClientState( GL_NORMAL_ARRAY );
	gl().glDisableClientState( GL_COLOR_ARRAY );

	gl().glDisable( GL_TEXTURE_2D );
	gl().glDisable( GL_LIGHTING );
	gl().glDisable( GL_COLOR_MATERIAL );
	gl().glDisable( GL_DEPTH_TEST );
	gl().glLineWidth( 1 );

	// draw the crosshair
	if ( m_bFreeMove ) {
		 // .5 coords for exact pixel rendering
		const Vector2 cent( ( m_Camera.width + 1 ) / 2 + .5f, ( m_Camera.height + 1 ) / 2 + .5f );
		constexpr float a = 6.5, b = 2.5;
		for( float f : { 0.f, 1.f } )
		{
			gl().glColor3f( f, f, f );
			const Vector2 verts[]{
				cent + Vector2(  0,  a ) - Vector2( f, f ),
				cent + Vector2(  0,  b ) - Vector2( f, f ),
				cent + Vector2(  0, -a ) - Vector2( f, f ),
				cent + Vector2(  0, -b ) - Vector2( f, f ),
				cent + Vector2(  a,  0 ) - Vector2( f, f ),
				cent + Vector2(  b,  0 ) - Vector2( f, f ),
				cent + Vector2( -a,  0 ) - Vector2( f, f ),
				cent + Vector2( -b,  0 ) - Vector2( f, f ) };
			gl().glVertexPointer( 2, GL_FLOAT, sizeof( *verts ), verts->data() );
			gl().glDrawArrays( GL_LINES, 0, std::size( verts ) );
		}
	}

	if ( g_camwindow_globals.m_showStats ) {
		gl().glRasterPos3f( 1, m_Camera.height, 0 );
		extern const char* Renderer_GetStats( int frame2frame );
		GlobalOpenGL().drawString( Renderer_GetStats( m_render_time.elapsed_msec() ) );
		m_render_time.start();

		gl().glRasterPos3f( 1, m_Camera.height - GlobalOpenGL().m_font->getPixelHeight(), 0 );
		extern const char* Cull_GetStats();
		GlobalOpenGL().drawString( Cull_GetStats() );
	}

	if ( g_camwindow_globals_private.m_bShowFps ) {
		// the view redraws on change only, so frames per second would read 0 while idle: show what a frame costs instead
		extern QElapsedTimer g_camFrame;
		gl().glFinish(); // count the GPU's part too, not only issuing the commands
		static float smoothed = 0;
		const float frameMs = g_camFrame.isValid() ? g_camFrame.nsecsElapsed() / 1e6f : 0;
		// the last 30 seconds' frames (drawn ones: the view redraws on change only) for their average, min and max
		static QElapsedTimer clock;
		static std::deque<std::pair<qint64, float>> recent;
		if ( !clock.isValid() )
			clock.start();
		const qint64 now = clock.elapsed();
		if ( frameMs > 0 && frameMs < 500 ) { // a stall (textures and models loading on the first frames) is not the drawing's cost
			smoothed = smoothed == 0 ? frameMs : smoothed * 0.8f + frameMs * 0.2f;
			recent.emplace_back( now, std::max( frameMs, 0.1f ) );
		}
		while ( !recent.empty() && now - recent.front().first > 30000 )
			recent.pop_front();
		float sum = 0, lo = 1e9f, hi = 0; // frame times: the slowest frame is the min FPS
		for ( const auto& [ t, f ] : recent ) {
			sum += f;
			lo = std::min( lo, f );
			hi = std::max( hi, f );
		}
		const float ms = std::max( smoothed, 0.1f );
		auto text = recent.empty()
		            ? StringStream<160>( int( 1000 / ms ), " FPS  ", FloatFormat( ms, 0, 1 ), " ms" )
		            : StringStream<160>( int( 1000 / ms ), " FPS  ", FloatFormat( ms, 0, 1 ), " ms   30s: avg ",
		                                 int( 1000 * recent.size() / sum ), "  min ", int( 1000 / hi ), "  max ", int( 1000 / lo ) );
		if ( g_renderLight )
			text << "   lights " << Unsigned( g_lightPreview.lights.size() ) << "/" << Unsigned( g_lightPreview.total );
		// ponytail: width guessed from the font height (no measuring call in GLFont)
		const float x = m_Camera.width - string_length( text.c_str() ) * GlobalOpenGL().m_font->getPixelHeight() * 0.42f - 8;
		const float y = GlobalOpenGL().m_font->getPixelAscent() + 6;
		gl().glColor3f( 0, 0, 0 );
		gl().glRasterPos3f( x + 1, y + 1, 0 );
		GlobalOpenGL().drawString( text.c_str() );
		gl().glColor3f( 0.89f, 0.69f, 0.17f );
		gl().glRasterPos3f( x, y, 0 );
		GlobalOpenGL().drawString( text.c_str() );
	}

	// bind back to the default texture so that we don't have problems
	// elsewhere using/modifying texture maps between contexts
	gl().glBindTexture( GL_TEXTURE_2D, 0 );
}

QElapsedTimer g_camFrame; // started before each frame; the FPS overlay reads it at the frame's end
void CamWnd::draw(){
	m_drawing = true;
	// selected env_steam / env_beam effects move: redraw while the entity module says they play
	static QTimer* effectsTimer = nullptr;
	if ( effectsTimer == nullptr ) {
		effectsTimer = new QTimer( MainFrame_getWindow() );
		QObject::connect( effectsTimer, &QTimer::timeout, []{
			extern bool g_texturesAnimated;
			// moving materials (water, conveyors) play with Animate Models on, else on the selected brushes and models only:
			// the last render drew one playing
			if ( g_camwnd != nullptr && ( GlobalEntityCreator().effectsPlaying() || g_texturesAnimated ) )
				CamWnd_Update( *g_camwnd );
		} );
		effectsTimer->start( 40 );
	}

	//globalOutputStream() << "draw...\n";
	GlobalOpenGL_debugAssertNoErrors();
	g_camFrame.start();
	Cam_Draw();
	GlobalOpenGL_debugAssertNoErrors();
	if ( g_renderLight || g_animateModels ) {
		gl().glFinish();
		if ( const float ms = g_camFrame.nsecsElapsed() / 1e6f; ms < 500 ) { // not a loading stall
			if ( g_renderLight )
				Lights_adapt( ms );
			if ( g_animateModels )
				Animation_adapt( ms );
		}
	}

	m_drawing = false;
}

void CamWnd::BenchMark(){
	Timer timer;
	timer.start();
	for ( int i = 0; i < 100; ++i )
	{
		Vector3 angles;
		angles[CAMERA_ROLL] = 0;
		angles[CAMERA_PITCH] = 0;
		angles[CAMERA_YAW] = i * ( 360.0 / 100.0 );
		Camera_setAngles( *this, angles );
	}
	globalOutputStream() << timer.elapsed_msec() << " milliseconds\n";
}


void GlobalCamera_ResetAngles(){
	CamWnd& camwnd = *g_camwnd;
	Vector3 angles;
	angles[CAMERA_ROLL] = angles[CAMERA_PITCH] = 0;
	angles[CAMERA_YAW] = 22.5 * floor( ( Camera_getAngles( camwnd )[CAMERA_YAW] + 11 ) / 22.5 );
	Camera_setAngles( camwnd, angles );
}

#include "select.h"

Vector3 Camera_getFocusPos( camera_t& camera ){
	const Vector3 camorigin( Camera_getOrigin( camera ) );
	const AABB aabb( aabb_for_minmax( Select_getWorkZone().d_work_min, Select_getWorkZone().d_work_max ) );
	const View& view = *( camera.m_view );
#if 0
	Vector3 angles( Camera_getAngles( camera ) );
	Vector3 radangles( degrees_to_radians( angles[0] ), degrees_to_radians( angles[1] ), degrees_to_radians( angles[2] ) );
	Vector3 viewvector;
	viewvector[0] = cos( radangles[1] ) * cos( radangles[0] );
	viewvector[1] = sin( radangles[1] ) * cos( radangles[0] );
	viewvector[2] = sin( radangles[0] );
#elif 0
	const Vector3 viewvector( view.getViewDir() );
#elif 1
	const Vector3 viewvector( -camera.vpn );
#endif

	const Plane3 frustumPlanes[4] = {
		plane3_translated( view.getFrustum().left,   aabb.origin - camorigin ),
		plane3_translated( view.getFrustum().right,  aabb.origin - camorigin ),
		plane3_translated( view.getFrustum().top,    aabb.origin - camorigin ),
		plane3_translated( view.getFrustum().bottom, aabb.origin - camorigin ),
	};
	float offset = 64.0f;

	const std::array<Vector3, 8> corners = aabb_corners( aabb );

	for ( const Plane3& plane : frustumPlanes ){
		for ( const Vector3& corner : corners ){
			const Ray ray( aabb.origin, -viewvector );
			//Plane3 newplane( plane.normal(), vector3_dot( plane.normal(), corner - plane.normal() * 16.0f ) );
			const Plane3 newplane( plane.normal(), vector3_dot( plane.normal(), corner ) );
			const float d = vector3_dot( ray.direction, newplane.normal() );
			if( d != 0 ){
				const float s = vector3_dot( newplane.normal() * newplane.dist() - ray.origin, newplane.normal() ) / d;
				offset = std::max( offset, s );
			}
		}
	}

	const int off = camera.m_focus_offset;
	if( off < 0 || off > 16 ){
		offset -= offset * off / 8 * pow( 2.0f, ( off < 0 ? -off : off - 16 ) / 8.f );
	}
	else{
		offset -= offset * off / 8;
	}
	return ( aabb.origin - viewvector * offset );
}

void GlobalCamera_FocusOnSelected(){
	Camera_setOrigin( *g_camwnd, Camera_getFocusPos( g_camwnd->getCamera() ) );
}

void Camera_ChangeFloorUp(){
	CamWnd& camwnd = *g_camwnd;
	camwnd.Cam_ChangeFloor( true );
}

void Camera_ChangeFloorDown(){
	CamWnd& camwnd = *g_camwnd;
	camwnd.Cam_ChangeFloor( false );
}

static QPointer<QSlider> g_farClipSlider; // the Preferences slider, kept in step with Ctrl+[ / Ctrl+]
static void Camera_setCubicScale( int scale ){
	g_camwindow_globals.m_nCubicScale = std::clamp( scale, 1, 23 );
	if ( g_farClipSlider ) {
		const QSignalBlocker blocker( g_farClipSlider );
		g_farClipSlider->setValue( g_camwindow_globals.m_nCubicScale );
	}
	if ( g_camwnd != nullptr ) {
		Camera_updateProjection( g_camwnd->getCamera() );
		CamWnd_Update( *g_camwnd );
	}
	GridStatus_changed();
}

void Camera_CubeIn(){
	Camera_setCubicScale( g_camwindow_globals.m_nCubicScale - 1 );
}

void Camera_CubeOut(){
	Camera_setCubicScale( g_camwindow_globals.m_nCubicScale + 1 );
}

bool Camera_GetFarClip(){
	return g_camwindow_globals_private.m_bCubicClipping;
}

ToggleItem g_getfarclip_item( BoolExportCaller( g_camwindow_globals_private.m_bCubicClipping ) );

void Camera_SetFarClip( bool value ){
	CamWnd& camwnd = *g_camwnd;
	g_camwindow_globals_private.m_bCubicClipping = value;
	g_getfarclip_item.update();
	Camera_updateProjection( camwnd.getCamera() );
	CamWnd_Update( camwnd );
}

void Camera_ToggleFarClip(){
	Camera_SetFarClip( !Camera_GetFarClip() );
}


bool Camera_GetFaceFill(){
	return g_camwindow_globals_private.m_bFaceFill;
}

ToggleItem g_getfacefill_item( BoolExportCaller( g_camwindow_globals_private.m_bFaceFill ) );

void Camera_SetFaceFill( bool value ){
	CamWnd& camwnd = *g_camwnd;
	g_camwindow_globals_private.m_bFaceFill = value;
	g_getfacefill_item.update();
	Camera_updateProjection( camwnd.getCamera() );
	CamWnd_Update( camwnd );
}

void Camera_ToggleFaceFill(){
	Camera_SetFaceFill( !Camera_GetFaceFill() );
}

void CamWnd_constructToolbar( QToolBar* toolbar ){
	toolbar_append_toggle_button( toolbar, "Cubic clip the camera view", "view_cubicclipping.png", "ToggleCubicClip" );
}

void CamWnd_registerShortcuts(){
	if ( g_pGameDescription->mGameType == "doom3" ) {
		command_connect_accelerator( "TogglePreview" );
	}

	command_connect_accelerator( "CameraModeNext" );
	command_connect_accelerator( "CameraModePrev" );

	command_connect_accelerator( "CameraSpeedInc" );
	command_connect_accelerator( "CameraSpeedDec" );
}


void GlobalCamera_Benchmark(){
	CamWnd& camwnd = *g_camwnd;
	camwnd.BenchMark();
}

void GlobalCamera_Update(){
	CamWnd& camwnd = *g_camwnd;
	CamWnd_Update( camwnd );
}

camera_draw_mode CamWnd_GetMode(){
	return camera_t::draw_mode;
}
void CamWnd_SetMode( camera_draw_mode mode ){
	// workaround cd_lighting not being correctly applied on start (fixme?)
	camera_t::draw_mode = ( g_camwnd == 0 && mode == cd_lighting )? cd_texture : mode;

	ShaderCache_setBumpEnabled( camera_t::draw_mode == cd_lighting );
	if ( g_camwnd != 0 ) {
		CamWnd_Update( *g_camwnd );
	}
}

void CamWnd_TogglePreview(){
	// gametype must be doom3 for this function to work
	// if the gametype is not doom3 something is wrong with the
	// global command list or somebody else calls this function.
	ASSERT_MESSAGE( g_pGameDescription->mGameType == "doom3", "CamWnd_TogglePreview called although mGameType is not doom3 compatible" );

	// switch between textured and lighting mode
	CamWnd_SetMode( ( CamWnd_GetMode() == cd_lighting ) ? cd_texture : cd_lighting );
}


CameraModel* g_camera_model = 0;

void CamWnd_LookThroughCamera( CamWnd& camwnd ){
	if ( g_camera_model != 0 ) {
		CamWnd_Add_Handlers_Move( camwnd );
		g_camera_model->setCameraView( 0, Callback<void()>() );
		g_camera_model = 0;
		Camera_updateModelview( camwnd.getCamera() );
		Camera_updateProjection( camwnd.getCamera() );
		CamWnd_Update( camwnd );
	}
}

inline CameraModel* Instance_getCameraModel( scene::Instance& instance ){
	return InstanceTypeCast<CameraModel>::cast( instance );
}

void CamWnd_LookThroughSelected( CamWnd& camwnd ){
	if ( g_camera_model != 0 ) {
		CamWnd_LookThroughCamera( camwnd );
	}

	if ( GlobalSelectionSystem().countSelected() != 0 ) {
		scene::Instance& instance = GlobalSelectionSystem().ultimateSelected();
		CameraModel* cameraModel = Instance_getCameraModel( instance );
		if ( cameraModel != 0 ) {
			CamWnd_Remove_Handlers_Move( camwnd );
			g_camera_model = cameraModel;
			g_camera_model->setCameraView( &camwnd.getCameraView(), ReferenceCaller<CamWnd, void(), CamWnd_LookThroughCamera>( camwnd ) );
		}
	}
}

void GlobalCamera_LookThroughSelected(){
	CamWnd_LookThroughSelected( *g_camwnd );
}

void GlobalCamera_LookThroughCamera(){
	CamWnd_LookThroughCamera( *g_camwnd );
}


void RenderModeImport( int value ){
	CamWnd_SetMode( static_cast<camera_draw_mode>( ( value < 0 || value >= camera_draw_mode_count )? cd_texture : value ) );
}
typedef FreeCaller<void(int), RenderModeImport> RenderModeImportCaller;

void RenderModeExport( const IntImportCallback& importer ){
	importer( CamWnd_GetMode() );
}
typedef FreeCaller<void(const IntImportCallback&), RenderModeExport> RenderModeExportCaller;

void CameraModeNext(){
	const int count = camera_draw_mode_count - ( g_pGameDescription->mGameType == "doom3"? 0 : 1 );
	CamWnd_SetMode( static_cast<camera_draw_mode>( ( CamWnd_GetMode() + 1 ) % count ) );
}
void CameraModePrev(){
	const int count = camera_draw_mode_count - ( g_pGameDescription->mGameType == "doom3"? 0 : 1 );
	CamWnd_SetMode( static_cast<camera_draw_mode>( ( CamWnd_GetMode() + count - 1 ) % count ) );
}

void CamMSAAImport( int value ){
	g_camwindow_globals_private.m_MSAA = value ? 1 << value : value;
}
typedef FreeCaller<void(int), CamMSAAImport> MSAAImportCaller;

void CamMSAAExport( const IntImportCallback& importer ){
	if( g_camwindow_globals_private.m_MSAA <= 0 ){
		importer( 0 );
	}
	else{
		int exponent = 1;
		while( !( ( g_camwindow_globals_private.m_MSAA >> exponent ) & 1 ) ){
			++exponent;
		}
		importer( exponent );
	}
}
typedef FreeCaller<void(const IntImportCallback&), CamMSAAExport> MSAAExportCaller;

void fieldOfViewImport( float value ){
	camera_t::fieldOfView = value;
	if( g_camwnd ){
		Camera_updateProjection( g_camwnd->getCamera() );
	}
}
typedef FreeCaller<void(float), fieldOfViewImport> fieldOfViewImportCaller;

void Camera_constructPreferences( PreferencesPage& page ){
	page.appendSpinner( "Movement Speed", g_camwindow_globals_private.m_nMoveSpeed, 1, CAM_MAX_SPEED );
	page.appendSpinner( "Time to Max Speed", g_camwindow_globals_private.m_time_toMaxSpeed, 0, 5000 );
	page.appendSpinner( "Scroll Move Speed", g_camwindow_globals_private.m_nScrollMoveSpeed, 0, 999 );
	page.appendSpinner( "Strafe Speed", g_camwindow_globals_private.m_strafeSpeed, 0.1, 10 );
	page.appendSpinner( "Mouse Sensitivity", g_camwindow_globals_private.m_angleSpeed, 0.1, 30 );
	page.appendCheckBox( "", "Invert mouse vertical axis", g_camwindow_globals_private.m_bCamInverseMouse );
	page.appendCheckBox( "", "Q3Radiant controls (hold the right button to drive; A/Z look up/down, D/C move up/down,\n"
	                         ", and . strafe; Space clones a grid step right and down)",
	                     FreeCaller<void(bool), CamWnd_Q3_Import>(), BoolExportCaller( g_camwindow_globals_private.m_bQ3Mouse ) );
	page.appendSpinner( "Q3Radiant move speed (units/s)", g_camwindow_globals_private.m_q3MoveSpeed, 10, 9999 );
	page.appendSpinner( "Q3Radiant turn speed (degrees/s)", g_camwindow_globals_private.m_q3TurnSpeed, 5, 720 );
	page.appendCheckBox( "", "Zoom to Mouse pointer", g_camwindow_globals_private.m_bZoomToPointer );
	page.appendCheckBox(
	    "", "Discrete movement",
	    FreeCaller<void(bool), CamWnd_Move_Discrete_Import>(),
	    BoolExportCaller( g_camwindow_globals_private.m_bCamDiscrete )
	);
	page.appendCheckBox(
	    "", "Enable far-clip plane",
	    FreeCaller<void(bool), Camera_SetFarClip>(),
	    BoolExportCaller( g_camwindow_globals_private.m_bCubicClipping )
	);
	{	// the far-clip distance, live: the camera follows the slider (Ctrl+[ / Ctrl+] step it too)
		auto *slider = new QSlider( Qt::Orientation::Horizontal );
		g_farClipSlider = slider;
		slider->setRange( 1, 23 );
		slider->setPageStep( 2 );
		slider->setValue( g_camwindow_globals.m_nCubicScale );
		auto *label = new QLabel;
		label->setMinimumWidth( label->fontMetrics().horizontalAdvance( "32768 units" ) );
		const auto show = [label]( int v ){ label->setText( QString::number( int( std::pow( 2.0, ( v + 7 ) / 2.0 ) ) ) + " units" ); };
		show( slider->value() );
		QObject::connect( slider, &QSlider::valueChanged, [show]( int v ){
			show( v );
			Camera_setCubicScale( v );
		} );
		auto *box = new QHBoxLayout;
		box->addWidget( slider, 1 );
		box->addWidget( label );
		const int row = page.grid()->rowCount();
		page.grid()->addWidget( new QLabel( "Far-clip distance" ), row, 0 );
		page.grid()->addLayout( box, row, 1 );
	}
	// a range in units on a slider, 64 a step
	const auto rangeSlider = [&page]( const char* title, int& value, auto changed ){
		auto *slider = new QSlider( Qt::Orientation::Horizontal );
		slider->setRange( 1, 256 );
		slider->setValue( std::clamp( value / 64, 1, 256 ) );
		auto *label = new QLabel;
		label->setMinimumWidth( label->fontMetrics().horizontalAdvance( "16384 units" ) );
		const auto show = [label]( int v ){ label->setText( QString::number( v * 64 ) + " units" ); };
		show( slider->value() );
		QObject::connect( slider, &QSlider::valueChanged, [show, &value, changed]( int v ){
			show( v );
			value = v * 64;
			changed();
		} );
		auto *box = new QHBoxLayout;
		box->addWidget( slider, 1 );
		box->addWidget( label );
		const int row = page.grid()->rowCount();
		page.grid()->addWidget( new QLabel( title ), row, 0 );
		page.grid()->addLayout( box, row, 1 );
	};
	rangeSlider( "Render light range", g_lightRange, []{ if ( g_camwnd != nullptr ) CamWnd_Update( *g_camwnd ); } );
	rangeSlider( "Animation range", g_animationRange, []{ g_animationScale = 1; } );
	page.appendCheckBox(
	    "", "Colorize selection",
	    BoolImportCaller( g_camwindow_globals_private.m_bFaceFill ),
	    BoolExportCaller( g_camwindow_globals_private.m_bFaceFill )
	);
	page.appendCheckBox( "", "Render light (the map's light, light_spot and light_environment)", FreeCaller<void(bool), RenderLight_set>(), BoolExportCaller( g_renderLight ) );
	page.appendCheckBox( "", "Render shadows (the light_environment sun's, with Render light)", FreeCaller<void(bool), RenderShadows_set>(), BoolExportCaller( g_renderShadows ) );
	page.appendCheckBox( "", "Render materials (all moving materials play; else selected ones only)", FreeCaller<void(bool), RenderMaterials_set>(), BoolExportCaller( g_renderMaterials ) );
	page.appendCheckBox( "", "Render water (all water as in game; else selected water or Game View only)", FreeCaller<void(bool), RenderWater_set>(), BoolExportCaller( g_renderWater ) );
	page.appendCheckBox( "", "Game Renderer (brush faces drawn by the game's materialsystem.so)", FreeCaller<void(bool), GameRenderer_set>(), BoolExportCaller( g_gameRenderer ) );
	page.appendCheckBox( "", "Render fog (the map's env_fog_controller)", FreeCaller<void(bool), RenderFog_set>(), BoolExportCaller( g_camwindow_globals_private.m_bRenderFog ) );
	page.appendCheckBox( "", "Show FPS (top right corner of the camera)", FreeCaller<void(bool), ShowFps_set>(), BoolExportCaller( g_camwindow_globals_private.m_bShowFps ) );
	page.appendCheckBox( "", "Render skybox (toolsskybox shows the map's skyname)", FreeCaller<void(bool), RenderSkybox_set>(), BoolExportCaller( g_camwindow_globals_private.m_bRenderSkybox ) );
	page.appendCheckBox( "", "Selection guide lines (red/white lines along the axes)", FreeCaller<void(bool), ShowWorkzone3d_set>(), BoolExportCaller( g_camwindow_globals_private.m_bShowWorkzone ) );
	page.appendCheckBox( "", "Animate models", FreeCaller<void(bool), AnimateModels_set>(), BoolExportCaller( g_animateModels ) );
	page.appendCheckBox(
	    "", "Glow selection (outline selected models)",
	    BoolImportCaller( g_camwindow_globals_private.m_bOutlineModels ),
	    BoolExportCaller( g_camwindow_globals_private.m_bOutlineModels )
	);
	page.appendCheckBox(
	    "", "Selected faces wire",
	    BoolImportCaller( g_camwindow_globals_private.m_bFaceWire ),
	    BoolExportCaller( g_camwindow_globals_private.m_bFaceWire )
	);

	const char* render_modes[]{ "Wireframe", "Flatshade", "Textured", "Textured+Wire", "Lighting" };
	page.appendCombo(
	    "Render Mode",
	    StringArrayRange( render_modes, std::size( render_modes ) - ( g_pGameDescription->mGameType == "doom3"? 0 : 1 ) ),
	    IntImportCallback( RenderModeImportCaller() ),
	    IntExportCallback( RenderModeExportCaller() )
	);

	{
		const char* samples[] = { "0", "2", "4", "8", "16", "32" };

		page.appendCombo(
		    "MSAA",
		    StringArrayRange( samples ),
		    IntImportCallback( MSAAImportCaller() ),
		    IntExportCallback( MSAAExportCaller() )
		);
	}

	const char* strafe_mode[] = { "None", "Up", "Forward", "Both", "Both Inverted" };

	page.appendCombo(
	    "Strafe Mode",
	    g_camwindow_globals_private.m_strafeMode,
	    StringArrayRange( strafe_mode )
	);

	page.appendSpinner( "Field Of View", 1.0, 175.0,
	                    FloatImportCallback( fieldOfViewImportCaller() ),
	                    FloatExportCallback( FloatExportCaller( camera_t::fieldOfView ) ),
	                    0
	                  );
}
void Camera_constructPage( PreferenceGroup& group ){
	PreferencesPage page( group.createPage( "Camera", "Camera View Preferences" ) );
	Camera_constructPreferences( page );
}
void Camera_registerPreferencesPage(){
	PreferencesDialog_addSettingsPage( makeCallbackF( Camera_constructPage ) );
}

#include "preferencesystem.h"
#include "stringio.h"
#include "dialog.h"

typedef FreeCaller<void(bool), CamWnd_Move_Discrete_Import> CamWndMoveDiscreteImportCaller;

void CameraSpeed_increase(){
	g_camwindow_globals_private.m_nMoveSpeed = std::min( g_camwindow_globals_private.m_nMoveSpeed + CAM_SPEED_STEP, CAM_MAX_SPEED );
	globalOutputStream() << " ++Camera Move Speed: ";
	globalWarningStream() << g_camwindow_globals_private.m_nMoveSpeed << '\n';
}

void CameraSpeed_decrease(){
	g_camwindow_globals_private.m_nMoveSpeed = std::max( g_camwindow_globals_private.m_nMoveSpeed - CAM_SPEED_STEP, CAM_MIN_SPEED );
	globalOutputStream() << " --Camera Move Speed: ";
	globalWarningStream() << g_camwindow_globals_private.m_nMoveSpeed << '\n';
}

/// \brief Initialisation for things that have the same lifespan as this module.
void CamWnd_Construct(){
	GlobalCommands_insert( "CenterView", makeCallbackF( GlobalCamera_ResetAngles ), QKeySequence( "End" ) );
	GlobalCommands_insert( "CameraFocusOnSelected", makeCallbackF( GlobalCamera_FocusOnSelected ), QKeySequence( "Tab" ) );

	GlobalToggles_insert( "CameraFarClip", makeCallbackF( Camera_ToggleFarClip ), ToggleItem::AddCallbackCaller( g_getfarclip_item ) );
	GlobalToggles_insert( "ToggleCubicClip", makeCallbackF( Camera_ToggleFarClip ), ToggleItem::AddCallbackCaller( g_getfarclip_item ), QKeySequence( "Ctrl+\\" ) );
	GlobalToggles_insert( "ToggleFaceFill", makeCallbackF( Camera_ToggleFaceFill ), ToggleItem::AddCallbackCaller( g_getfacefill_item ) );
	GlobalCommands_insert( "CubicClipZoomIn", makeCallbackF( Camera_CubeIn ), QKeySequence( "Ctrl+[" ) );
	GlobalCommands_insert( "CubicClipZoomOut", makeCallbackF( Camera_CubeOut ), QKeySequence( "Ctrl+]" ) );

	GlobalCommands_insert( "UpFloor", makeCallbackF( Camera_ChangeFloorUp ), QKeySequence( "PgUp" ) );
	GlobalCommands_insert( "DownFloor", makeCallbackF( Camera_ChangeFloorDown ), QKeySequence( "PgDown" ) );

	GlobalToggles_insert( "ToggleCamera", ToggleShown::ToggleCaller( g_camera_shown ), ToggleItem::AddCallbackCaller( g_camera_shown.m_item ), QKeySequence( "Ctrl+Shift+C" ) );
//	GlobalCommands_insert( "LookThroughSelected", makeCallbackF( GlobalCamera_LookThroughSelected ) );
//	GlobalCommands_insert( "LookThroughCamera", makeCallbackF( GlobalCamera_LookThroughCamera ) );

	if ( g_pGameDescription->mGameType == "doom3" ) {
		GlobalCommands_insert( "TogglePreview", makeCallbackF( CamWnd_TogglePreview ), QKeySequence( "F3" ) );
	}

	GlobalCommands_insert( "CameraModeNext", makeCallbackF( CameraModeNext ), QKeySequence( "Shift+]" ) );
	GlobalCommands_insert( "CameraModePrev", makeCallbackF( CameraModePrev ), QKeySequence( "Shift+[" ) );

	GlobalCommands_insert( "CameraSpeedInc", makeCallbackF( CameraSpeed_increase ), QKeySequence( Qt::ShiftModifier | Qt::KeypadModifier, Qt::Key_Plus ) );
	GlobalCommands_insert( "CameraSpeedDec", makeCallbackF( CameraSpeed_decrease ), QKeySequence( Qt::ShiftModifier | Qt::KeypadModifier, Qt::Key_Minus ) );

	GlobalShortcuts_insert( "CameraForward", QKeySequence( "Up" ) );
	GlobalShortcuts_insert( "CameraBack", QKeySequence( "Down" ) );
	GlobalShortcuts_insert( "CameraLeft", QKeySequence( "Left" ) );
	GlobalShortcuts_insert( "CameraRight", QKeySequence( "Right" ) );
	GlobalShortcuts_insert( "CameraStrafeRight", QKeySequence( "D" ) );
	GlobalShortcuts_insert( "CameraStrafeLeft", QKeySequence( "A" ) );

	GlobalShortcuts_insert( "CameraUp" );
	GlobalShortcuts_insert( "CameraDown" );
	GlobalShortcuts_insert( "CameraAngleUp" );
	GlobalShortcuts_insert( "CameraAngleDown" );

	GlobalShortcuts_insert( "CameraFreeMoveForward", QKeySequence( "W" ) );
	GlobalShortcuts_insert( "CameraFreeMoveBack", QKeySequence( "S" ) );
	GlobalShortcuts_insert( "CameraFreeMoveLeft", QKeySequence( "A" ) );
	GlobalShortcuts_insert( "CameraFreeMoveRight", QKeySequence( "D" ) );

	GlobalShortcuts_insert( "CameraFreeMoveForward2", QKeySequence( "Up" ) );
	GlobalShortcuts_insert( "CameraFreeMoveBack2", QKeySequence( "Down" ) );
	GlobalShortcuts_insert( "CameraFreeMoveLeft2", QKeySequence( "Left" ) );
	GlobalShortcuts_insert( "CameraFreeMoveRight2", QKeySequence( "Right" ) );

	GlobalShortcuts_insert( "CameraFreeMoveUp" );
	GlobalShortcuts_insert( "CameraFreeMoveDown" );

	GlobalShortcuts_insert( "CameraFreeFocus", QKeySequence( "Tab" ) );

	GlobalToggles_insert( "ShowStats", makeCallbackF( ShowStatsToggle ), ToggleItem::AddCallbackCaller( g_show_stats ) );
	GlobalToggles_insert( "AnimateModels", makeCallbackF( AnimateModelsToggle ), ToggleItem::AddCallbackCaller( g_animate_models_item ) );
	GlobalToggles_insert( "RenderSkybox", makeCallbackF( RenderSkyboxToggle ), ToggleItem::AddCallbackCaller( g_render_skybox_item ) );
	GlobalToggles_insert( "RenderFog", makeCallbackF( RenderFogToggle ), ToggleItem::AddCallbackCaller( g_render_fog_item ) );
	GlobalToggles_insert( "RenderLight", makeCallbackF( RenderLightToggle ), ToggleItem::AddCallbackCaller( g_render_light_item ) );
	GlobalToggles_insert( "RenderShadows", makeCallbackF( RenderShadowsToggle ), ToggleItem::AddCallbackCaller( g_render_shadows_item ) );
	GlobalToggles_insert( "RenderMaterials", makeCallbackF( RenderMaterialsToggle ), ToggleItem::AddCallbackCaller( g_render_materials_item ) );
	GlobalToggles_insert( "RenderWater", makeCallbackF( RenderWaterToggle ), ToggleItem::AddCallbackCaller( g_render_water_item ) );
	GlobalToggles_insert( "GameRenderer", makeCallbackF( GameRendererToggle ), ToggleItem::AddCallbackCaller( g_game_renderer_item ) );
	GlobalToggles_insert( "RenderLightmaps", makeCallbackF( RenderLightmapsToggle ), ToggleItem::AddCallbackCaller( g_render_lightmaps_item ) );
	GlobalToggles_insert( "CompiledLights", makeCallbackF( Compiled_toggle<&g_compiledLights, &g_compiled_lights_item> ), ToggleItem::AddCallbackCaller( g_compiled_lights_item ) );
	GlobalToggles_insert( "CompiledAmbientSamples", makeCallbackF( Compiled_toggle<&g_compiledSamples, &g_compiled_samples_item> ), ToggleItem::AddCallbackCaller( g_compiled_samples_item ) );
	GlobalToggles_insert( "CompiledAmbient", makeCallbackF( Compiled_toggle<&g_compiledAmbient, &g_compiled_ambient_item> ), ToggleItem::AddCallbackCaller( g_compiled_ambient_item ) );
	GlobalToggles_insert( "CompiledVisibility", makeCallbackF( Compiled_toggle<&g_compiledVisibility, &g_compiled_visibility_item> ), ToggleItem::AddCallbackCaller( g_compiled_visibility_item ) );
	GlobalToggles_insert( "CompiledOccluders", makeCallbackF( Compiled_toggle<&g_compiledOccluders, &g_compiled_occluders_item> ), ToggleItem::AddCallbackCaller( g_compiled_occluders_item ) );
	GlobalCommands_insert( "CameraFieldOfView", makeCallbackF( Camera_fieldOfViewDialog ) );
	GlobalToggles_insert( "ShowWorkzone3d", makeCallbackF( ShowWorkzone3dToggle ), ToggleItem::AddCallbackCaller( g_show_workzone3d ) );
	GlobalToggles_insert( "ShowSize3d", makeCallbackF( ShowSize3dToggle ), ToggleItem::AddCallbackCaller( g_show_size3d ) );

	GlobalPreferenceSystem().registerPreference( "ShowStats", BoolImportStringCaller( g_camwindow_globals.m_showStats ), BoolExportStringCaller( g_camwindow_globals.m_showStats ) );
	GlobalPreferenceSystem().registerPreference( "ShowWorkzone3d", BoolImportStringCaller( g_camwindow_globals_private.m_bShowWorkzone ), BoolExportStringCaller( g_camwindow_globals_private.m_bShowWorkzone ) );
	GlobalPreferenceSystem().registerPreference( "ShowSize3d", BoolImportStringCaller( g_camwindow_globals_private.m_bShowSize ), BoolExportStringCaller( g_camwindow_globals_private.m_bShowSize ) );
	GlobalPreferenceSystem().registerPreference( "CamMoveSpeed", IntImportStringCaller( g_camwindow_globals_private.m_nMoveSpeed ), IntExportStringCaller( g_camwindow_globals_private.m_nMoveSpeed ) );
	GlobalPreferenceSystem().registerPreference( "CamMoveTimeToMaxSpeed", IntImportStringCaller( g_camwindow_globals_private.m_time_toMaxSpeed ), IntExportStringCaller( g_camwindow_globals_private.m_time_toMaxSpeed ) );
	GlobalPreferenceSystem().registerPreference( "ScrollMoveSpeed", IntImportStringCaller( g_camwindow_globals_private.m_nScrollMoveSpeed ), IntExportStringCaller( g_camwindow_globals_private.m_nScrollMoveSpeed ) );
	GlobalPreferenceSystem().registerPreference( "CamStrafeSpeed", FloatImportStringCaller( g_camwindow_globals_private.m_strafeSpeed ), FloatExportStringCaller( g_camwindow_globals_private.m_strafeSpeed ) );
	GlobalPreferenceSystem().registerPreference( "Sensitivity", FloatImportStringCaller( g_camwindow_globals_private.m_angleSpeed ), FloatExportStringCaller( g_camwindow_globals_private.m_angleSpeed ) );
	GlobalPreferenceSystem().registerPreference( "CamInverseMouse", BoolImportStringCaller( g_camwindow_globals_private.m_bCamInverseMouse ), BoolExportStringCaller( g_camwindow_globals_private.m_bCamInverseMouse ) );
	GlobalPreferenceSystem().registerPreference( "CamQ3MoveSpeed", IntImportStringCaller( g_camwindow_globals_private.m_q3MoveSpeed ), IntExportStringCaller( g_camwindow_globals_private.m_q3MoveSpeed ) );
	GlobalPreferenceSystem().registerPreference( "CamQ3TurnSpeed", FloatImportStringCaller( g_camwindow_globals_private.m_q3TurnSpeed ), FloatExportStringCaller( g_camwindow_globals_private.m_q3TurnSpeed ) );
	GlobalPreferenceSystem().registerPreference( "CamQ3Mouse", makeBoolStringImportCallback( FreeCaller<void(bool), CamWnd_Q3_Import>() ), BoolExportStringCaller( g_camwindow_globals_private.m_bQ3Mouse ) );
	GlobalPreferenceSystem().registerPreference( "CamDiscrete", makeBoolStringImportCallback( CamWndMoveDiscreteImportCaller() ), BoolExportStringCaller( g_camwindow_globals_private.m_bCamDiscrete ) );
	GlobalPreferenceSystem().registerPreference( "CubicClipping", BoolImportStringCaller( g_camwindow_globals_private.m_bCubicClipping ), BoolExportStringCaller( g_camwindow_globals_private.m_bCubicClipping ) );
	GlobalPreferenceSystem().registerPreference( "CubicScale", IntImportStringCaller( g_camwindow_globals.m_nCubicScale ), IntExportStringCaller( g_camwindow_globals.m_nCubicScale ) );
	GlobalPreferenceSystem().registerPreference( "ColorCameraBackground", Vector3ImportStringCaller( g_camwindow_globals.color_cameraback ), Vector3ExportStringCaller( g_camwindow_globals.color_cameraback ) );
	GlobalPreferenceSystem().registerPreference( "ColorCameraSelection", Vector3ImportStringCaller( g_camwindow_globals.color_selbrushes3d ), Vector3ExportStringCaller( g_camwindow_globals.color_selbrushes3d ) );
	GlobalPreferenceSystem().registerPreference( "CameraRenderMode", makeIntStringImportCallback( RenderModeImportCaller() ), makeIntStringExportCallback( RenderModeExportCaller() ) );
	GlobalPreferenceSystem().registerPreference( "CameraMSAA", IntImportStringCaller( g_camwindow_globals_private.m_MSAA ), IntExportStringCaller( g_camwindow_globals_private.m_MSAA ) );
	GlobalPreferenceSystem().registerPreference( "StrafeMode", IntImportStringCaller( g_camwindow_globals_private.m_strafeMode ), IntExportStringCaller( g_camwindow_globals_private.m_strafeMode ) );
	GlobalPreferenceSystem().registerPreference( "CameraFaceWire", BoolImportStringCaller( g_camwindow_globals_private.m_bFaceWire ), BoolExportStringCaller( g_camwindow_globals_private.m_bFaceWire ) );
	GlobalPreferenceSystem().registerPreference( "CameraAnimateModels", BoolImportStringCaller( g_animateModels ), BoolExportStringCaller( g_animateModels ) );
	GlobalPreferenceSystem().registerPreference( "CameraLightRange", IntImportStringCaller( g_lightRange ), IntExportStringCaller( g_lightRange ) );
	GlobalPreferenceSystem().registerPreference( "CameraAnimationRange", IntImportStringCaller( g_animationRange ), IntExportStringCaller( g_animationRange ) );
	GlobalPreferenceSystem().registerPreference( "CameraRenderLight", BoolImportStringCaller( g_renderLight ), BoolExportStringCaller( g_renderLight ) );
	GlobalPreferenceSystem().registerPreference( "CameraRenderShadows", BoolImportStringCaller( g_renderShadows ), BoolExportStringCaller( g_renderShadows ) );
	GlobalPreferenceSystem().registerPreference( "CameraRenderMaterials", BoolImportStringCaller( g_renderMaterials ), BoolExportStringCaller( g_renderMaterials ) );
	GlobalPreferenceSystem().registerPreference( "CameraRenderWater", BoolImportStringCaller( g_renderWater ), BoolExportStringCaller( g_renderWater ) );
	GlobalPreferenceSystem().registerPreference( "CameraGameRenderer", BoolImportStringCaller( g_gameRenderer ), BoolExportStringCaller( g_gameRenderer ) );
	GlobalPreferenceSystem().registerPreference( "CameraRenderLightmaps", BoolImportStringCaller( g_renderLightmaps ), BoolExportStringCaller( g_renderLightmaps ) );
	GlobalPreferenceSystem().registerPreference( "CameraCompiledLights", BoolImportStringCaller( g_compiledLights ), BoolExportStringCaller( g_compiledLights ) );
	GlobalPreferenceSystem().registerPreference( "CameraCompiledAmbientSamples", BoolImportStringCaller( g_compiledSamples ), BoolExportStringCaller( g_compiledSamples ) );
	GlobalPreferenceSystem().registerPreference( "CameraCompiledAmbient", BoolImportStringCaller( g_compiledAmbient ), BoolExportStringCaller( g_compiledAmbient ) );
	GlobalPreferenceSystem().registerPreference( "CameraCompiledVisibility", BoolImportStringCaller( g_compiledVisibility ), BoolExportStringCaller( g_compiledVisibility ) );
	GlobalPreferenceSystem().registerPreference( "CameraCompiledOccluders", BoolImportStringCaller( g_compiledOccluders ), BoolExportStringCaller( g_compiledOccluders ) );
	GlobalPreferenceSystem().registerPreference( "CameraRenderFog", BoolImportStringCaller( g_camwindow_globals_private.m_bRenderFog ), BoolExportStringCaller( g_camwindow_globals_private.m_bRenderFog ) );
	GlobalPreferenceSystem().registerPreference( "CameraShowFps", BoolImportStringCaller( g_camwindow_globals_private.m_bShowFps ), BoolExportStringCaller( g_camwindow_globals_private.m_bShowFps ) );
	GlobalPreferenceSystem().registerPreference( "CameraRenderSkybox", BoolImportStringCaller( g_camwindow_globals_private.m_bRenderSkybox ), BoolExportStringCaller( g_camwindow_globals_private.m_bRenderSkybox ) );
	GlobalPreferenceSystem().registerPreference( "CameraOutlineModels", BoolImportStringCaller( g_camwindow_globals_private.m_bOutlineModels ), BoolExportStringCaller( g_camwindow_globals_private.m_bOutlineModels ) );
	GlobalPreferenceSystem().registerPreference( "CameraFaceFill", BoolImportStringCaller( g_camwindow_globals_private.m_bFaceFill ), BoolExportStringCaller( g_camwindow_globals_private.m_bFaceFill ) );
	GlobalPreferenceSystem().registerPreference( "3DZoomInToPointer", BoolImportStringCaller( g_camwindow_globals_private.m_bZoomToPointer ), BoolExportStringCaller( g_camwindow_globals_private.m_bZoomToPointer ) );
	GlobalPreferenceSystem().registerPreference( "fieldOfView", FloatImportStringCaller( camera_t::fieldOfView ), FloatExportStringCaller( camera_t::fieldOfView ) );
	//.  HACK: always show camera from start to have at least one ogl viewport shown = ogl initialized; otherwise loading map = loading textures = crash
//	GlobalPreferenceSystem().registerPreference( "CamVIS", makeBoolStringImportCallback( ToggleShownImportBoolCaller( g_camera_shown ) ), makeBoolStringExportCallback( ToggleShownExportBoolCaller( g_camera_shown ) ) );

	CamWnd_constructStatic();

	Camera_registerPreferencesPage();
}
void CamWnd_Destroy(){
	CamWnd_destroyStatic();
}
