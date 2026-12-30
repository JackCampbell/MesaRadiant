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

#include "renderstate.h"
#include "iselection.h"
#include <chrono>

#include "debugging/debugging.h"

#include "ishaders.h"
#include "irender.h"
#include "itextures.h"
#include "igl.h"
#include "iglrender.h"
#include "renderable.h"
#include "qerplugin.h"

#include <set>
#include <vector>
#include <list>
#include <map>

#include "math/matrix.h"
#include "math/aabb.h"
#include "generic/callback.h"
#include "texturelib.h"
#include "string/string.h"
#include "container/hashfunc.h"
#include "container/cache.h"
#include "generic/reference.h"
#include "moduleobservers.h"
#include "stream/filestream.h"
#include "stream/stringstream.h"
#include "os/file.h"
#include "preferences.h"

#include "xywindow.h"
#include "camwindow.h"

#include "files.h"



#define DEBUG_RENDER 0

inline void debug_string( const char* string ){
#if ( DEBUG_RENDER )
	globalOutputStream() << string << '\n';
#endif
}

inline void debug_int( const char* comment, int i ){
#if ( DEBUG_RENDER )
	globalOutputStream() << comment << ' ' << i << '\n';
#endif
}

inline void debug_colour( const char* comment ){
#if ( DEBUG_RENDER )
	Vector4 v;
	gl().glGetFloatv( GL_CURRENT_COLOR, reinterpret_cast<float*>( &v ) );
	globalOutputStream() << comment << " colour: "
	                     << v[0] << ' '
	                     << v[1] << ' '
	                     << v[2] << ' '
	                     << v[3];
	if ( gl().glIsEnabled( GL_COLOR_ARRAY ) ) {
		globalOutputStream() << " ARRAY";
	}
	if ( gl().glIsEnabled( GL_COLOR_MATERIAL ) ) {
		globalOutputStream() << " MATERIAL";
	}
	globalOutputStream() << '\n';
#endif
}

#include "timer.h"

StringOutputStream g_renderer_stats;
std::size_t g_count_prims;
std::size_t g_count_states;
std::size_t g_count_transforms;
Timer g_timer;

inline void count_prim(){
	++g_count_prims;
}

inline void count_state(){
	++g_count_states;
}

inline void count_transform(){
	++g_count_transforms;
}

void Renderer_ResetStats(){
	g_count_prims = 0;
	g_count_states = 0;
	g_count_transforms = 0;
	g_timer.start();
}

const char* Renderer_GetStats( int frame2frame ){
	return g_renderer_stats(
		"prims: ", g_count_prims,
		" | states: ", g_count_states,
		" | transforms: ", g_count_transforms,
		" | msec: ", g_timer.elapsed_msec(),
		" | f2f: ", frame2frame
	);
}


void printShaderLog( GLuint shader ){
	GLint log_length = 0;
	gl().glGetShaderiv( shader, GL_INFO_LOG_LENGTH, &log_length );

	Array<char> log( log_length );
	gl().glGetShaderInfoLog( shader, log_length, &log_length, log.data() );

	globalErrorStream() << StringRange( log.begin(), log_length ) << '\n';
}

void printProgramLog( GLuint program ){
	GLint log_length = 0;
	gl().glGetProgramiv( program, GL_INFO_LOG_LENGTH, &log_length );

	Array<char> log( log_length );
	gl().glGetProgramInfoLog( program, log_length, &log_length, log.data() );

	globalErrorStream() << StringRange( log.begin(), log_length ) << '\n';
}

void createShader( GLuint program, const char* filename, GLenum type ){
	GLuint shader = gl().glCreateShader( type );
	GlobalOpenGL_debugAssertNoErrors();

	// load shader
	{
		QFile *file = Radiant_OpenFileRead(filename);

		ASSERT_MESSAGE( file, "failed to open " << Quoted( filename ) );

		QByteArray buffer = file->readAll();

		const GLchar* string = (const GLchar*)buffer.data();
		GLint length = GLint( file->size() );
		gl().glShaderSource( shader, 1, &string, &length );

		Radiant_CloseFile(file);
	}

	// compile shader
	{
		gl().glCompileShader( shader );

		GLint compiled = 0;
		gl().glGetShaderiv( shader, GL_COMPILE_STATUS, &compiled );

		if ( !compiled ) {
			printShaderLog( shader );
		}

		ASSERT_MESSAGE( compiled, "shader compile failed: " << Quoted( filename ) );
	}

	// attach shader
	gl().glAttachShader( program, shader );

	gl().glDeleteShader( shader );

	GlobalOpenGL_debugAssertNoErrors();
}

void GLSLProgram_link( GLuint program ){
	gl().glLinkProgram( program );

	GLint linked = false;
	gl().glGetProgramiv( program, GL_LINK_STATUS, &linked );

	if ( !linked ) {
		printProgramLog( program );
	}

	ASSERT_MESSAGE( linked, "program link failed" );
}

bool g_bumpGLSLPass_enabled = false;
bool g_depthfillPass_enabled = false;

class GLSLBumpProgram : public GLProgram
{
public:
	GLuint m_program;
	qtexture_t* m_light_attenuation_xy;
	qtexture_t* m_light_attenuation_z;
	GLint u_view_origin;
	GLint u_light_origin;
	GLint u_light_color;
	GLint u_bump_scale;
	GLint u_specular_exponent;

	GLSLBumpProgram() : m_program( 0 ), m_light_attenuation_xy( 0 ), m_light_attenuation_z( 0 ){
	}

	void create(){
		// create program
		m_program = gl().glCreateProgram();

		// create shader
		{
			createShader( m_program, "gl/lighting_DBS_omni_vp.glsl", GL_VERTEX_SHADER );
			createShader( m_program, "gl/lighting_DBS_omni_fp.glsl", GL_FRAGMENT_SHADER );
		}

		GLSLProgram_link( m_program );

		gl().glUseProgram( m_program );

		gl().glBindAttribLocation( m_program, c_attr_TexCoord0, "attr_TexCoord0" );
		gl().glBindAttribLocation( m_program, c_attr_Tangent, "attr_Tangent" );
		gl().glBindAttribLocation( m_program, c_attr_Binormal, "attr_Binormal" );

		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_diffusemap" ), 0 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_bumpmap" ), 1 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_specularmap" ), 2 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_attenuationmap_xy" ), 3 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_attenuationmap_z" ), 4 );

		u_view_origin = gl().glGetUniformLocation( m_program, "u_view_origin" );
		u_light_origin = gl().glGetUniformLocation( m_program, "u_light_origin" );
		u_light_color = gl().glGetUniformLocation( m_program, "u_light_color" );
		u_bump_scale = gl().glGetUniformLocation( m_program, "u_bump_scale" );
		u_specular_exponent = gl().glGetUniformLocation( m_program, "u_specular_exponent" );

		gl().glUseProgram( 0 );

		GlobalOpenGL_debugAssertNoErrors();
	}

	void destroy(){
		gl().glDeleteProgram( m_program );
		m_program = 0;
	}

	void enable() override {
		gl().glUseProgram( m_program );

		gl().glEnableVertexAttribArray( c_attr_TexCoord0 );
		gl().glEnableVertexAttribArray( c_attr_Tangent );
		gl().glEnableVertexAttribArray( c_attr_Binormal );

		GlobalOpenGL_debugAssertNoErrors();

		debug_string( "enable bump" );
		g_bumpGLSLPass_enabled = true;
	}

	void disable() override {
		gl().glUseProgram( 0 );

		gl().glDisableVertexAttribArray( c_attr_TexCoord0 );
		gl().glDisableVertexAttribArray( c_attr_Tangent );
		gl().glDisableVertexAttribArray( c_attr_Binormal );

		GlobalOpenGL_debugAssertNoErrors();

		debug_string( "disable bump" );
		g_bumpGLSLPass_enabled = false;
	}

	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
		Matrix4 world2local( localToWorld );
		matrix4_affine_invert( world2local );

		Vector3 localLight( origin );
		matrix4_transform_point( world2local, localLight );

		Vector3 localViewer( viewer );
		matrix4_transform_point( world2local, localViewer );

		Matrix4 local2light( world2light );
		matrix4_multiply_by_matrix4( local2light, localToWorld ); // local->world->light

		gl().glUniform3f( u_view_origin, localViewer.x(), localViewer.y(), localViewer.z() );
		gl().glUniform3f( u_light_origin, localLight.x(), localLight.y(), localLight.z() );
		gl().glUniform3f( u_light_color, colour.x(), colour.y(), colour.z() );
		gl().glUniform1f( u_bump_scale, 1.f );
		gl().glUniform1f( u_specular_exponent, 32.f );

		gl().glActiveTexture( GL_TEXTURE3 );
		gl().glClientActiveTexture( GL_TEXTURE3 );

		gl().glMatrixMode( GL_TEXTURE );
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &local2light ) );
		gl().glMatrixMode( GL_MODELVIEW );

		GlobalOpenGL_debugAssertNoErrors();
	}
};

GLSLBumpProgram g_bumpGLSL;


class GLSLDepthFillProgram : public GLProgram
{
public:
	GLuint m_program;

	void create(){
		// create program
		m_program = gl().glCreateProgram();

		// create shader
		{
			createShader( m_program, "gl/zfill_vp.glsl", GL_VERTEX_SHADER );
			createShader( m_program, "gl/zfill_fp.glsl", GL_FRAGMENT_SHADER );
		}

		GLSLProgram_link( m_program );

		GlobalOpenGL_debugAssertNoErrors();
	}

	void destroy(){
		gl().glDeleteProgram( m_program );
		m_program = 0;
	}
	void enable() override {
		gl().glUseProgram( m_program );
		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "enable depthfill" );
		g_depthfillPass_enabled = true;
	}
	void disable() override {
		gl().glUseProgram( 0 );
		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "disable depthfill" );
		g_depthfillPass_enabled = false;
	}
	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
	}
};

GLSLDepthFillProgram g_depthFillGLSL;


class GLSLSkyboxProgram : public GLProgram
{
public:
	GLuint m_program;
	GLint u_view_origin;

	GLSLSkyboxProgram() : m_program( 0 ){
	}

	void create(){
		// create program
		m_program = gl().glCreateProgram();

		// create shader
		{
			createShader( m_program, "gl/skybox_vp.glsl", GL_VERTEX_SHADER );
			createShader( m_program, "gl/skybox_fp.glsl", GL_FRAGMENT_SHADER );
		}

		GLSLProgram_link( m_program );

		gl().glUseProgram( m_program );

		u_view_origin = gl().glGetUniformLocation( m_program, "u_view_origin" );

		gl().glUseProgram( 0 );

		GlobalOpenGL_debugAssertNoErrors();
	}

	void destroy(){
		gl().glDeleteProgram( m_program );
		m_program = 0;
	}

	void enable() override {
		gl().glUseProgram( m_program );

		GlobalOpenGL_debugAssertNoErrors();

		debug_string( "enable skybox" );
	}

	void disable() override {
		gl().glUseProgram( 0 );

		GlobalOpenGL_debugAssertNoErrors();

		debug_string( "disable skybox" );
	}

	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
		gl().glUniform3f( u_view_origin, viewer.x(), viewer.y(), viewer.z() );

		GlobalOpenGL_debugAssertNoErrors();
	}
};

GLSLSkyboxProgram g_skyboxGLSL;



bool g_vertexArray_enabled = false;
bool g_normalArray_enabled = false;
bool g_texcoordArray_enabled = false;
bool g_colorArray_enabled = false;

inline bool OpenGLState_less( const OpenGLState& self, const OpenGLState& other ){
	//! Sort by sort-order override.
	if ( self.m_sort != other.m_sort ) {
		return self.m_sort < other.m_sort;
	}
	//! Sort by texture handle.
	if ( self.m_texture != other.m_texture ) {
		return self.m_texture < other.m_texture;
	}
	if ( self.m_texture1 != other.m_texture1 ) {
		return self.m_texture1 < other.m_texture1;
	}
	if ( self.m_texture2 != other.m_texture2 ) {
		return self.m_texture2 < other.m_texture2;
	}
	if ( self.m_texture3 != other.m_texture3 ) {
		return self.m_texture3 < other.m_texture3;
	}
	if ( self.m_texture4 != other.m_texture4 ) {
		return self.m_texture4 < other.m_texture4;
	}
	if ( self.m_texture5 != other.m_texture5 ) {
		return self.m_texture5 < other.m_texture5;
	}
	if ( self.m_texture6 != other.m_texture6 ) {
		return self.m_texture6 < other.m_texture6;
	}
	if ( self.m_texture7 != other.m_texture7 ) {
		return self.m_texture7 < other.m_texture7;
	}
	if ( self.m_textureSkyBox != other.m_textureSkyBox ) {
		return self.m_textureSkyBox < other.m_textureSkyBox;
	}
	//! Sort by state bit-vector.
	if ( self.m_state != other.m_state ) {
		return self.m_state < other.m_state;
	}
	//! Comparing address makes sure states are never equal.
	return &self < &other;
}

void OpenGLState_constructDefault( OpenGLState& state ){
	state.m_state = RENDER_DEFAULT;

	state.m_texture = 0;
	state.m_texture1 = 0;
	state.m_texture2 = 0;
	state.m_texture3 = 0;
	state.m_texture4 = 0;
	state.m_texture5 = 0;
	state.m_texture6 = 0;
	state.m_texture7 = 0;
	state.m_textureSkyBox = 0;

	state.m_colour[0] = 1;
	state.m_colour[1] = 1;
	state.m_colour[2] = 1;
	state.m_colour[3] = 1;

	state.m_depthfunc = GL_LESS;

	state.m_blend_src = GL_SRC_ALPHA;
	state.m_blend_dst = GL_ONE_MINUS_SRC_ALPHA;

	state.m_alphafunc = GL_ALWAYS;
	state.m_alpharef = 0;

	state.m_linewidth = 1;
	state.m_pointsize = 1;

	state.m_linestipple_factor = 1;
	state.m_linestipple_pattern = 0xaaaa;

	state.m_fog = OpenGLFogState();
}




// the renderable being added is selected (the 3D view's CamRenderer sets it): its moving materials play
bool g_materialsPlaying = false;
GLuint g_waterFresnel = 0; // Water_fresnelTexture

/// \brief A container of Renderable references.
/// May contain the same Renderable multiple times, with different transforms.
class OpenGLStateBucket
{
public:
	struct RenderTransform
	{
		const Matrix4* m_transform;
		const OpenGLRenderable *m_renderable;
		const RendererLight* m_light;
		bool m_playing = g_materialsPlaying;

		RenderTransform( const OpenGLRenderable& renderable, const Matrix4& transform, const RendererLight* light )
			: m_transform( &transform ), m_renderable( &renderable ), m_light( light ){
		}
	};

	typedef std::vector<RenderTransform> Renderables;

private:

	OpenGLState m_state;
	Renderables m_renderables;

public:
	void addRenderable( const OpenGLRenderable& renderable, const Matrix4& modelview, const RendererLight* light = 0 ){
		m_renderables.push_back( RenderTransform( renderable, modelview, light ) );
	}

	OpenGLState& state(){
		return m_state;
	}

	void render( OpenGLState& current, unsigned int globalstate, const Vector3& viewer );
};

#define LIGHT_SHADER_DEBUG 0

#if LIGHT_SHADER_DEBUG
typedef std::vector<Shader*> LightDebugShaders;
LightDebugShaders g_lightDebugShaders;
#endif

class OpenGLStateLess
{
public:
	bool operator()( const OpenGLState& self, const OpenGLState& other ) const {
		return OpenGLState_less( self, other );
	}
};

typedef ConstReference<OpenGLState> OpenGLStateReference;
typedef std::map<OpenGLStateReference, OpenGLStateBucket*, OpenGLStateLess> OpenGLStates;
OpenGLStates g_state_sorted;

class OpenGLStateBucketAdd
{
	OpenGLStateBucket& m_bucket;
	const OpenGLRenderable& m_renderable;
	const Matrix4& m_modelview;
public:
	using func = void(const RendererLight&);

	OpenGLStateBucketAdd( OpenGLStateBucket& bucket, const OpenGLRenderable& renderable, const Matrix4& modelview ) :
		m_bucket( bucket ), m_renderable( renderable ), m_modelview( modelview ){
	}
	void operator()( const RendererLight& light ){
		m_bucket.addRenderable( m_renderable, m_modelview, &light );
	}
};

class CountLights
{
	std::size_t m_count;
public:
	using func = void(RendererLight&);

	CountLights() : m_count( 0 ){
	}
	void operator()( const RendererLight& light ){
		++m_count;
	}
	std::size_t count() const {
		return m_count;
	}
};

class OpenGLShader final : public Shader
{
	typedef std::list<OpenGLStateBucket*> Passes;
	Passes m_passes;
	IShader* m_shader;
	std::size_t m_used;
	ModuleObservers m_observers;
public:
	OpenGLShader() : m_shader( 0 ), m_used( 0 ){
	}
	~OpenGLShader() = default;
	void construct( const char* name );
	void destroy(){
		if ( m_shader ) {
			m_shader->DecRef();
		}
		m_shader = 0;

		for ( auto *bucket : m_passes )
		{
			delete bucket;
		}
		m_passes.clear();
	}
	void addRenderable( const OpenGLRenderable& renderable, const Matrix4& modelview, const LightList* lights ) override {
		for ( auto *bucket : m_passes )
		{
#if LIGHT_SHADER_DEBUG
			if ( ( bucket->state().m_state & RENDER_BUMP ) != 0 ) {
				if ( lights != 0 ) {
					CountLights counter;
					lights->forEachLight( makeCallback( counter ) );
					globalOutputStream() << "count = " << counter.count() << '\n';
					for ( std::size_t i = 0; i < counter.count(); ++i )
					{
						g_lightDebugShaders[counter.count()]->addRenderable( renderable, modelview );
					}
				}
			}
			else
#else
			if ( ( bucket->state().m_state & RENDER_BUMP ) != 0 ) {
				if ( lights != 0 ) {
					OpenGLStateBucketAdd add( *bucket, renderable, modelview );
					lights->forEachLight( makeCallback( add ) );
				}
			}
			else
#endif
			{
				bucket->addRenderable( renderable, modelview );
			}
		}
	}
	void incrementUsed() override {
		if ( ++m_used == 1 && m_shader != 0 ) {
			m_shader->SetInUse( true );
		}
	}
	void decrementUsed() override {
		if ( --m_used == 0 && m_shader != 0 ) {
			m_shader->SetInUse( false );
		}
	}
	bool realised() const {
		return m_shader != 0;
	}
	void attach( ModuleObserver& observer ) override {
		if ( realised() ) {
			observer.realise();
		}
		m_observers.attach( observer );
	}
	void detach( ModuleObserver& observer ) override {
		if ( realised() ) {
			observer.unrealise();
		}
		m_observers.detach( observer );
	}
	void realise( const CopiedString& name ){
		construct( name.c_str() );

		if ( m_used != 0 && m_shader != 0 ) {
			m_shader->SetInUse( true );
		}

		for ( auto *bucket : m_passes )
		{
			g_state_sorted.insert( OpenGLStates::value_type( OpenGLStateReference( bucket->state() ), bucket ) );
		}

		m_observers.realise();
	}
	void unrealise(){
		m_observers.unrealise();

		for ( auto *bucket : m_passes )
		{
			g_state_sorted.erase( OpenGLStateReference( bucket->state() ) );
		}

		destroy();
	}
	qtexture_t& getTexture() const override {
		ASSERT_NOTNULL( m_shader );
		return *m_shader->getTexture();
	}
	unsigned int getFlags() const override {
		ASSERT_NOTNULL( m_shader );
		return m_shader->getFlags();
	}
	IShader& getShader() const {
		ASSERT_NOTNULL( m_shader );
		return *m_shader;
	}
	OpenGLState& appendDefaultPass(){
		m_passes.push_back( new OpenGLStateBucket );
		OpenGLState& state = m_passes.back()->state();
		OpenGLState_constructDefault( state );
		return state;
	}
};


inline bool lightEnabled( const RendererLight& light, const LightCullable& cullable ){
	return cullable.testLight( light );
}

typedef std::set<RendererLight*> RendererLights;

#define DEBUG_LIGHT_SYNC 0

class LinearLightList : public LightList
{
	LightCullable& m_cullable;
	RendererLights& m_allLights;
	Callback<void()> m_evaluateChanged;

	typedef std::list<RendererLight*> Lights;
	mutable Lights m_lights;
	mutable bool m_lightsChanged;
public:
	LinearLightList( LightCullable& cullable, RendererLights& lights, const Callback<void()>& evaluateChanged ) :
		m_cullable( cullable ), m_allLights( lights ), m_evaluateChanged( evaluateChanged ){
		m_lightsChanged = true;
	}
	void evaluateLights() const override {
		m_evaluateChanged();
		if ( m_lightsChanged ) {
			m_lightsChanged = false;

			m_lights.clear();
			m_cullable.clearLights();
			for ( auto *light : m_allLights )
			{
				if ( lightEnabled( *light, m_cullable ) ) {
					m_lights.push_back( light );
					m_cullable.insertLight( *light );
				}
			}
		}
#if ( DEBUG_LIGHT_SYNC )
		else
		{
			Lights lights;
			for ( auto *light : m_allLights )
			{
				if ( lightEnabled( *light, m_cullable ) ) {
					lights.push_back( light );
				}
			}
			ASSERT_MESSAGE(
			    !std::lexicographical_compare( lights.begin(), lights.end(), m_lights.begin(), m_lights.end() )
			    && !std::lexicographical_compare( m_lights.begin(), m_lights.end(), lights.begin(), lights.end() ),
			    "lights out of sync"
			);
		}
#endif
	}
	void forEachLight( const RendererLightCallback& callback ) const override {
		evaluateLights();

		for ( const auto *light : m_lights )
		{
			callback( *light );
		}
	}
	void lightsChanged() const override {
		m_lightsChanged = true;
	}
};

struct FogPreview
{
	bool enabled = false;
	Vector4 colour;
	float start = 0, end = 0, maxDensity = 1, farZ = 0;
} g_fogPreview;
unsigned g_fogPreviewFrame = 0;

#include <QOpenGLExtraFunctions>
#include <QOpenGLContext>
// a GLSL program of these sources; 0 if it doesn't compile or link (the log goes to the console)
static GLuint GLSL_build( const char* vertex, const char* fragment ){
	const auto compile = []( GLenum type, const char* source ) -> GLuint {
		const GLuint shader = gl().glCreateShader( type );
		gl().glShaderSource( shader, 1, &source, nullptr );
		gl().glCompileShader( shader );
		GLint ok = 0;
		gl().glGetShaderiv( shader, GL_COMPILE_STATUS, &ok );
		if ( !ok )
			printShaderLog( shader );
		return ok ? shader : 0;
	};
	const GLuint vp = compile( GL_VERTEX_SHADER, vertex ), fp = compile( GL_FRAGMENT_SHADER, fragment );
	if ( vp == 0 || fp == 0 )
		return 0;
	const GLuint program = gl().glCreateProgram();
	gl().glAttachShader( program, vp );
	gl().glAttachShader( program, fp );
	gl().glDeleteShader( vp );
	gl().glDeleteShader( fp );
	gl().glLinkProgram( program );
	GLint linked = 0;
	gl().glGetProgramiv( program, GL_LINK_STATUS, &linked );
	if ( !linked )
		printProgramLog( program );
	return linked ? program : 0;
}

// the view's depth or colour copied into a texture of ours by a blit: the view multisamples, which glCopyTexSubImage2D
// can't read, and the blit needs the view's own format, found by trying the likely ones
class ScreenCopy
{
	std::vector<GLenum> m_formats;
	GLenum m_attachment;
	GLuint m_texture = 0, m_fbo = 0;
	std::size_t m_formatIndex = 0;
	GLenum m_format = 0;
	GLint m_size[2] = { 0, 0 };
	bool m_failed = false;
public:
	ScreenCopy( std::initializer_list<GLenum> formats, GLenum attachment ) : m_formats( formats ), m_attachment( attachment ){
	}
	GLuint texture() const {
		return m_texture;
	}
	// copies the viewport, bound on the active texture unit; false: no format matched (from then on too)
	bool copy( const GLint viewport[4] ){
		if ( m_failed )
			return false;
		const bool depth = m_attachment == GL_DEPTH_ATTACHMENT;
		if ( m_texture == 0 )
			gl().glGenTextures( 1, &m_texture );
		gl().glBindTexture( GL_TEXTURE_2D, m_texture );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, depth ? GL_NEAREST : GL_LINEAR );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, depth ? GL_NEAREST : GL_LINEAR );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		gl().glTexParameteri( GL_TEXTURE_2D, 0x884C /* GL_TEXTURE_COMPARE_MODE */, GL_NONE );
		QOpenGLExtraFunctions& fx = *QOpenGLContext::currentContext()->extraFunctions();
		GLint viewFbo = 0;
		gl().glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &viewFbo );
		if ( m_fbo == 0 )
			fx.glGenFramebuffers( 1, &m_fbo );
		bool copied = false;
		for ( std::size_t tries = 0; tries < m_formats.size() && !copied; ++tries ) {
			if ( m_size[0] != viewport[2] || m_size[1] != viewport[3] || m_format != m_formats[m_formatIndex] ) {
				m_format = m_formats[m_formatIndex];
				m_size[0] = viewport[2], m_size[1] = viewport[3];
				gl().glTexImage2D( GL_TEXTURE_2D, 0, m_format, m_size[0], m_size[1], 0,
				                   !depth ? GL_RGBA : m_format == 0x88F0 ? 0x84F9 /* GL_DEPTH_STENCIL */ : GL_DEPTH_COMPONENT,
				                   !depth ? GL_UNSIGNED_BYTE : m_format == 0x88F0 ? 0x84FA /* GL_UNSIGNED_INT_24_8 */ : GL_FLOAT, nullptr );
				fx.glBindFramebuffer( GL_FRAMEBUFFER, m_fbo );
				fx.glFramebufferTexture2D( GL_FRAMEBUFFER, m_attachment, GL_TEXTURE_2D, m_texture, 0 );
				gl().glDrawBuffer( depth ? GL_NONE : m_attachment );
				gl().glReadBuffer( depth ? GL_NONE : m_attachment );
			}
			fx.glBindFramebuffer( GL_READ_FRAMEBUFFER, viewFbo );
			fx.glBindFramebuffer( GL_DRAW_FRAMEBUFFER, m_fbo );
			fx.glBlitFramebuffer( viewport[0], viewport[1], viewport[0] + viewport[2], viewport[1] + viewport[3],
			                      0, 0, viewport[2], viewport[3], depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT, GL_NEAREST );
			copied = gl().glGetError() == GL_NO_ERROR;
			if ( !copied )
				m_formatIndex = ( m_formatIndex + 1 ) % m_formats.size();
		}
		fx.glBindFramebuffer( GL_FRAMEBUFFER, viewFbo );
		m_failed = !copied;
		return copied;
	}
};
constexpr std::initializer_list<GLenum> c_depthFormats = { 0x8CAC /* 32F */, 0x81A7 /* 32 */, 0x88F0 /* 24_8 */, 0x81A6 /* 24 */ };

// the fog preview per pixel: after the frame its depth buffer is read back and the fog blended over by each pixel's
// depth as Source's range fog has it: min( maxdensity, ( depth - start ) / ( end - start ) ), full past farz; GL's own
// fog, per vertex on macOS, only if this can't be built
class FogPass
{
	GLuint m_program = 0;
	ScreenCopy m_depth{ c_depthFormats, GL_DEPTH_ATTACHMENT };
	GLint u_colour = -1, u_range = -1, u_viewport = -1, u_density = -1;
	bool m_failed = false;
	bool build(){
		m_program = GLSL_build( "void main(){ gl_Position = gl_Vertex; }",
			"uniform sampler2D u_depth; uniform vec3 u_colour; uniform vec2 u_range; uniform vec2 u_density; uniform vec4 u_viewport;\n"
			"void main(){\n"
			"  vec2 uv = ( gl_FragCoord.xy - u_viewport.xy ) / u_viewport.zw;\n"
			"  float d = texture2D( u_depth, uv ).r;\n"
			"  if ( d >= 1.0 ) discard;\n" // nothing drawn there: the clear colour, already the fog's
			"  vec4 p = gl_ProjectionMatrixInverse * vec4( uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0 );\n"
			"  float depth = -p.z / p.w;\n" // along the view, as the game's projected z
			"  float fog = clamp( min( u_density.x, ( depth - u_range.x ) / max( u_range.y - u_range.x, 1.0 ) ), 0.0, 1.0 );\n"
			"  gl_FragColor = vec4( u_colour, u_density.y > 0.0 && depth > u_density.y ? 1.0 : fog );\n"
			"}\n" );
		if ( m_program == 0 )
			return false;
		u_colour = gl().glGetUniformLocation( m_program, "u_colour" );
		u_range = gl().glGetUniformLocation( m_program, "u_range" );
		u_viewport = gl().glGetUniformLocation( m_program, "u_viewport" );
		u_density = gl().glGetUniformLocation( m_program, "u_density" );
		return true;
	}
public:
	bool usable(){
		if ( m_program == 0 && !m_failed )
			m_failed = !build();
		return !m_failed;
	}
	void draw( const Vector4& colour, float start, float end, float maxDensity, float farZ ){
		if ( !usable() )
			return;
		GLint viewport[4];
		gl().glGetIntegerv( GL_VIEWPORT, viewport );
		gl().glPushAttrib( GL_ALL_ATTRIB_BITS );
		gl().glActiveTexture( GL_TEXTURE0 );
		if ( !m_depth.copy( viewport ) ) { // GL's own fog from the next frame on
			m_failed = true;
			gl().glPopAttrib();
			return;
		}
		gl().glDisable( GL_DEPTH_TEST );
		gl().glDepthMask( GL_FALSE );
		gl().glDisable( GL_CULL_FACE );
		gl().glDisable( GL_FOG );
		gl().glDisable( GL_ALPHA_TEST );
		gl().glEnable( GL_BLEND );
		gl().glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		gl().glUseProgram( m_program );
		gl().glUniform3f( u_colour, colour.x(), colour.y(), colour.z() );
		gl().glUniform2f( u_range, start, end );
		gl().glUniform2f( u_density, maxDensity, farZ );
		gl().glUniform4f( u_viewport, viewport[0], viewport[1], viewport[2], viewport[3] );
		gl().glBegin( GL_QUADS );
		gl().glVertex2f( -1, -1 );
		gl().glVertex2f( 1, -1 );
		gl().glVertex2f( 1, 1 );
		gl().glVertex2f( -1, 1 );
		gl().glEnd();
		gl().glUseProgram( 0 );
		gl().glPopAttrib();
		GlobalOpenGL_debugAssertNoErrors();
	}
} g_fogPass;

// Source water per pixel, its base pass's program (OpenGLShader::construct): the view drawn so far (copied when the
// frame's first water is drawn) refracted by its $normalmap times $refractamount and tinted by $refracttint, fogged to its
// $fogcolor (times the ripples' shade, unit 0) by the depth of water under the pixel; over that the map's sky
// (tools/toolsskybox's cube) mirrored about the rippled normal, times $reflecttint, by Source's Fresnel term
// ponytail: the sky only, no planar mirror of the scene (Source renders the view reflected about the water for that); the
// normal map's frame 0 while an animated one's shade plays; a failed screen copy leaves the plain tinted ripples, without
// the Fresnel pass, from then on
class WaterProgram final : public GLProgram
{
	GLuint m_program = 0, m_sky = 0;
	ScreenCopy m_colour{ { 0x8058 /* RGBA8 */, 0x8051 /* RGB8 */, 0x8C43 /* SRGB8_ALPHA8 */ }, GL_COLOR_ATTACHMENT0 };
	ScreenCopy m_depth{ c_depthFormats, GL_DEPTH_ATTACHMENT };
	bool m_failed = false, m_copied = false, m_hasDepth = false, m_on = false;
	GLint u_viewport = -1, u_viewer = -1, u_refraction = -1, u_reflection = -1, u_fog = -1, u_has = -1;
	bool build(){
		m_program = GLSL_build(
			"varying vec3 v_world, v_eye;\n"
			"void main(){\n"
			"  v_world = gl_Vertex.xyz;\n" // brush faces are in world space
			"  v_eye = ( gl_ModelViewMatrix * gl_Vertex ).xyz;\n"
			"  gl_TexCoord[0] = gl_TextureMatrix[0] * gl_MultiTexCoord0;\n"
			"  gl_FrontColor = gl_Color;\n"
			"  gl_Position = ftransform();\n"
			"}\n",
			"uniform sampler2D u_shade, u_normal, u_screen, u_depth; uniform samplerCube u_sky;\n"
			"uniform vec4 u_viewport, u_refraction; uniform vec3 u_viewer, u_reflection; uniform vec2 u_fog, u_has;\n"
			"varying vec3 v_world, v_eye;\n"
			"void main(){\n"
			"  vec2 uv = gl_TexCoord[0].xy;\n"
			"  vec3 n = texture2D( u_normal, uv ).xyz * 2.0 - 1.0;\n"
			// the face's frame from the screen derivatives: its normal toward the eye, its tangents along its uv
			"  vec3 dp1 = dFdx( v_world ), dp2 = dFdy( v_world );\n"
			"  vec2 duv1 = dFdx( uv ), duv2 = dFdy( uv );\n"
			"  vec3 V = normalize( u_viewer - v_world );\n"
			"  vec3 N = normalize( cross( dp1, dp2 ) );\n"
			"  if ( dot( N, V ) < 0.0 ) N = -N;\n"
			"  vec3 t = cross( dp2, N ) * duv1.x + cross( N, dp1 ) * duv2.x, b = cross( dp2, N ) * duv1.y + cross( N, dp1 ) * duv2.y;\n"
			"  float s = inversesqrt( max( max( dot( t, t ), dot( b, b ) ), 1e-20 ) );\n"
			"  vec3 R = normalize( ( t * n.x + b * n.y ) * s + N * n.z );\n"
			// the water under the pixel: the depth behind it less the surface's, along the view ray; 64 units unknown
			"  vec2 screen = ( gl_FragCoord.xy - u_viewport.xy ) / u_viewport.zw;\n"
			"  float depth = 64.0;\n"
			"  if ( u_has.x > 0.0 ) {\n"
			"    float d = texture2D( u_depth, screen ).r;\n"
			"    vec4 p = gl_ProjectionMatrixInverse * vec4( screen * 2.0 - 1.0, d * 2.0 - 1.0, 1.0 );\n"
			"    depth = d >= 1.0 ? 1e6 : ( v_eye.z - p.z / p.w ) * length( v_eye ) / -v_eye.z;\n"
			"  }\n"
			"  float fog = clamp( ( depth - u_fog.x ) / max( u_fog.y - u_fog.x, 0.001 ), 0.0, 1.0 );\n"
			"  vec3 refraction = texture2D( u_screen, screen + n.xy * u_refraction.w * fog ).rgb * u_refraction.rgb;\n"
			// at least a third fog: clear shallow water stays visible to edit
			"  refraction = mix( refraction, gl_Color.rgb * texture2D( u_shade, uv ).rgb, max( fog, 0.35 ) );\n"
			"  vec3 r = reflect( -V, R );\n"
			"  vec3 reflection = u_reflection * ( u_has.y > 0.0 ? textureCube( u_sky, vec3( -r.y, r.z, r.x ) ).rgb : vec3( 0.75 ) );\n"
			"  float fresnel = pow( 1.0 - clamp( dot( V, R ), 0.0, 1.0 ), 5.0 ) * clamp( ( fog - 0.05 ) * 20.0, 0.0, 1.0 );\n"
			"  gl_FragColor = vec4( mix( refraction, reflection, fresnel ), 1.0 );\n"
			"}\n" );
		if ( m_program == 0 )
			return false;
		gl().glUseProgram( m_program );
		const char* samplers[] = { "u_shade", "u_normal", "", "", "", "u_screen", "u_depth", "u_sky" }; // by unit
		for ( GLint unit = 0; unit < 8; ++unit )
			if ( *samplers[unit] != '\0' )
				gl().glUniform1i( gl().glGetUniformLocation( m_program, samplers[unit] ), unit );
		gl().glUseProgram( 0 );
		u_viewport = gl().glGetUniformLocation( m_program, "u_viewport" );
		u_viewer = gl().glGetUniformLocation( m_program, "u_viewer" );
		u_refraction = gl().glGetUniformLocation( m_program, "u_refraction" );
		u_reflection = gl().glGetUniformLocation( m_program, "u_reflection" );
		u_fog = gl().glGetUniformLocation( m_program, "u_fog" );
		u_has = gl().glGetUniformLocation( m_program, "u_has" );
		return true;
	}
	// units 5-7 are the screen copies' and the sky's while on; no state uses them, they're left empty for the next
	static void bindExtra( GLuint screen, GLuint depth, GLuint sky ){
		gl().glActiveTexture( GL_TEXTURE5 );
		gl().glBindTexture( GL_TEXTURE_2D, screen );
		gl().glActiveTexture( GL_TEXTURE6 );
		gl().glBindTexture( GL_TEXTURE_2D, depth );
		gl().glActiveTexture( GL_TEXTURE7 );
		gl().glBindTexture( GL_TEXTURE_CUBE_MAP, sky );
		gl().glActiveTexture( GL_TEXTURE0 );
	}
public:
	bool usable(){
		if ( m_program == 0 && !m_failed )
			m_failed = !build();
		return !m_failed;
	}
	// a new frame: the view is copied again for its first water
	void frame(){
		m_copied = false;
		m_sky = 0;
	}
	// the sky faces' cube, what the water reflects (their states sort before it)
	void sky( GLuint cube ){
		if ( cube != 0 )
			m_sky = cube;
	}
	void enable() override {
		if ( m_failed )
			return;
		GLint viewport[4];
		gl().glGetIntegerv( GL_VIEWPORT, viewport );
		if ( !m_copied ) {
			m_copied = true;
			gl().glActiveTexture( GL_TEXTURE5 );
			m_failed = !m_colour.copy( viewport );
			gl().glActiveTexture( GL_TEXTURE6 );
			m_hasDepth = !m_failed && m_depth.copy( viewport );
			if ( m_failed ) {
				bindExtra( 0, 0, 0 );
				return;
			}
		}
		bindExtra( m_colour.texture(), m_hasDepth ? m_depth.texture() : 0, m_sky );
		gl().glUseProgram( m_program );
		gl().glUniform4f( u_viewport, viewport[0], viewport[1], viewport[2], viewport[3] );
		gl().glUniform2f( u_has, m_hasDepth, m_sky != 0 );
		m_on = true;
		GlobalOpenGL_debugAssertNoErrors();
	}
	void disable() override {
		if ( !m_on )
			return;
		gl().glUseProgram( 0 );
		bindExtra( 0, 0, 0 );
		m_on = false;
		GlobalOpenGL_debugAssertNoErrors();
	}
	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
	}
	// the water material's own (OpenGLStateBucket::render, after its state is applied)
	void setMaterial( const IShader& shader, const Vector3& viewer ){
		if ( !m_on )
			return;
		float refraction[4] = { 1, 1, 1, 0 }, reflection[3] = { 1, 1, 1 }, fog[2] = { 0, 0 };
		std::sscanf( shader.getMaterialInfo( "refraction" ), "%f %f %f %f", &refraction[0], &refraction[1], &refraction[2], &refraction[3] );
		std::sscanf( shader.getMaterialInfo( "reflecttint" ), "%f %f %f", &reflection[0], &reflection[1], &reflection[2] );
		std::sscanf( shader.getMaterialInfo( "fogrange" ), "%f %f", &fog[0], &fog[1] );
		gl().glUniform4fv( u_refraction, 1, refraction );
		gl().glUniform3fv( u_reflection, 1, reflection );
		gl().glUniform2fv( u_fog, 1, fog );
		gl().glUniform3f( u_viewer, viewer.x(), viewer.y(), viewer.z() );
	}
} g_waterProgram;

#include "lightpreview.h"
LightPreview g_lightPreview;
static Matrix4 g_frameModelview = g_matrix4_identity; // the view of the frame being drawn: the lights go to eye space with it

// "Render Light": textured surfaces lit per pixel by the map's lights (g_lightPreview) as vrad sums them, its result
// brought from linear to the screen's gamma
// shadows: the sun's only, from its shadow map (LightShadow_begin; camwindow.cpp draws the casters into it)
// ponytail: light and light_spot cast no shadows (they'd need a cube map each); $detail and fog drop on the lit surfaces
static GLuint g_shadowTexture = 0, g_shadowFbo = 0;
static int g_shadowSize = 0;
static GLint g_shadowViewFbo = 0;
bool g_shadowPass = false; // the buckets draw only what casts the sun's shadow, depth only
bool LightShadow_begin( int size ){
	static bool failed = false;
	if ( failed )
		return false;
	QOpenGLExtraFunctions& fx = *QOpenGLContext::currentContext()->extraFunctions();
	gl().glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &g_shadowViewFbo );
	if ( g_shadowSize != size ) {
		if ( g_shadowTexture == 0 )
			gl().glGenTextures( 1, &g_shadowTexture );
		if ( g_shadowFbo == 0 )
			fx.glGenFramebuffers( 1, &g_shadowFbo );
		gl().glBindTexture( GL_TEXTURE_2D, g_shadowTexture );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		gl().glTexParameteri( GL_TEXTURE_2D, 0x884C /* GL_TEXTURE_COMPARE_MODE */, GL_NONE );
		fx.glBindFramebuffer( GL_FRAMEBUFFER, g_shadowFbo );
		bool complete = false;
		for ( const GLenum format : c_depthFormats ) { // the first one the driver takes
			if ( format == 0x88F0 )
				continue;
			gl().glTexImage2D( GL_TEXTURE_2D, 0, format, size, size, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr );
			fx.glFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g_shadowTexture, 0 );
			gl().glDrawBuffer( GL_NONE );
			gl().glReadBuffer( GL_NONE );
			if ( ( complete = gl().glGetError() == GL_NO_ERROR && fx.glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE ) )
				break;
		}
		gl().glBindTexture( GL_TEXTURE_2D, 0 );
		if ( !complete ) {
			fx.glBindFramebuffer( GL_FRAMEBUFFER, g_shadowViewFbo );
			globalWarningStream() << "Render Light: no shadow map (the driver takes no depth texture to draw into)\n";
			return !( failed = true );
		}
		g_shadowSize = size;
	}
	fx.glBindFramebuffer( GL_FRAMEBUFFER, g_shadowFbo );
	gl().glViewport( 0, 0, size, size );
	gl().glDepthMask( GL_TRUE );
	gl().glClear( GL_DEPTH_BUFFER_BIT );
	gl().glColorMask( GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE );
	gl().glEnable( GL_POLYGON_OFFSET_FILL ); // a little further from the sun: no stripes of self shadow
	gl().glPolygonOffset( 2, 4 );
	gl().glEnable( 0x864F /* GL_DEPTH_CLAMP */ ); // casters nearer the sun than the map's near plane still cast
	g_shadowPass = true;
	return true;
}
void LightShadow_end(){
	g_shadowPass = false;
	gl().glDisable( 0x864F /* GL_DEPTH_CLAMP */ );
	gl().glDisable( GL_POLYGON_OFFSET_FILL );
	gl().glPolygonOffset( -1, 1 );
	gl().glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	QOpenGLContext::currentContext()->extraFunctions()->glBindFramebuffer( GL_FRAMEBUFFER, g_shadowViewFbo );
}

class LightPreviewProgram final : public GLProgram
{
	GLuint m_program = 0;
	bool m_failed = false;
	GLint u_count = -1, u_pos = -1, u_col = -1, u_dir = -1, u_att = -1, u_cone = -1, u_sunDir = -1, u_sunCol = -1, u_ambient = -1;
	GLint u_shadowOn = -1, u_shadowMatrix = -1, u_shadowBias = -1, u_shadowTexel = -1, u_shadowNormal = -1;
	GLint u_ambCount = -1, u_ambPos = -1, u_ambCube = -1, u_eyeToWorld = -1;
	bool build(){
		m_program = GLSL_build(
			"varying vec3 v_eye, v_normal;\n"
			"void main(){\n"
			"  v_eye = ( gl_ModelViewMatrix * gl_Vertex ).xyz;\n"
			"  v_normal = gl_NormalMatrix * gl_Normal;\n"
			"  gl_TexCoord[0] = gl_TextureMatrix[0] * gl_MultiTexCoord0;\n"
			"  gl_FrontColor = gl_Color;\n"
			"  gl_Position = ftransform();\n"
			"}\n",
			"#define MAX 32\n"
			"uniform sampler2D u_texture; uniform int u_count;\n"
			"uniform vec4 u_pos[MAX], u_col[MAX], u_dir[MAX], u_att[MAX];\n" // pos.xyz; col.rgb radius; dir.xyz exponent; att c l q
			"uniform vec2 u_cone[MAX];\n" // inner, outer cosines; -2: a point light
			"uniform vec3 u_sunDir, u_sunCol, u_ambient;\n"
			"uniform sampler2D u_shadow; uniform mat4 u_shadowMatrix; uniform float u_shadowOn, u_shadowBias, u_shadowTexel, u_shadowNormal;\n"
			"#define AMB 16\n"
			"uniform int u_ambCount; uniform vec3 u_ambPos[AMB], u_ambCube[AMB * 6]; uniform mat3 u_eyeToWorld;\n" // vrad's ambient cubes, eye space
			"varying vec3 v_eye, v_normal;\n"
			"vec3 ambientAt( vec3 n ){\n" // the cubes as the engine reads one (the normal's squares weigh its 3 sides), nearer ones weighing more
			"  if ( u_ambCount == 0 ) return u_ambient;\n"
			"  vec3 w = u_eyeToWorld * n, w2 = w * w, sum = vec3( 0.0 ); float total = 0.0;\n"
			"  for ( int i = 0; i < AMB; ++i ) {\n"
			"    if ( i >= u_ambCount ) break;\n"
			"    vec3 d = u_ambPos[i] - v_eye; float k = 1.0 / ( dot( d, d ) + 256.0 ); k *= k;\n"
			"    sum += k * ( w2.x * u_ambCube[i * 6 + ( w.x >= 0.0 ? 0 : 1 )] + w2.y * u_ambCube[i * 6 + ( w.y >= 0.0 ? 2 : 3 )] + w2.z * u_ambCube[i * 6 + ( w.z >= 0.0 ? 4 : 5 )] );\n"
			"    total += k;\n"
			"  }\n"
			"  return sum / total;\n"
			"}\n"
			"float sunLit( vec3 n ){\n" // the share of 4 shadow map samples around this point the sun reaches; 1 outside the map
			"  if ( u_shadowOn < 0.5 ) return 1.0;\n"
			"  vec4 s = u_shadowMatrix * vec4( v_eye + n * u_shadowNormal, 1.0 );\n"
			"  if ( s.x < 0.0 || s.y < 0.0 || s.x > 1.0 || s.y > 1.0 || s.z > 1.0 ) return 1.0;\n"
			"  float lit = 0.0, z = s.z - u_shadowBias, h = u_shadowTexel * 0.5;\n"
			"  lit += z <= texture2D( u_shadow, s.xy + vec2( -h, -h ) ).r ? 1.0 : 0.0;\n"
			"  lit += z <= texture2D( u_shadow, s.xy + vec2(  h, -h ) ).r ? 1.0 : 0.0;\n"
			"  lit += z <= texture2D( u_shadow, s.xy + vec2( -h,  h ) ).r ? 1.0 : 0.0;\n"
			"  lit += z <= texture2D( u_shadow, s.xy + vec2(  h,  h ) ).r ? 1.0 : 0.0;\n"
			"  return lit * 0.25;\n"
			"}\n"
			"void main(){\n"
			"  vec3 n = normalize( v_normal );\n"
			"  float sun = max( dot( n, -u_sunDir ), 0.0 );\n"
			"  vec3 light = ambientAt( n ) + u_sunCol * ( sun > 0.0 ? sun * sunLit( n ) : 0.0 );\n"
			"  for ( int i = 0; i < MAX; ++i ) {\n"
			"    if ( i >= u_count ) break;\n"
			"    vec3 l = u_pos[i].xyz - v_eye; float d = length( l ); l /= d;\n"
			"    if ( u_col[i].w > 0.0 && d > u_col[i].w ) continue;\n"
			"    float k = max( dot( n, l ), 0.0 ) / max( u_att[i].x + d * ( u_att[i].y + d * u_att[i].z ), 0.001 );\n"
			"    if ( u_cone[i].x > -1.5 ) {\n"
			"      float c = dot( -l, u_dir[i].xyz );\n"
			"      if ( c < u_cone[i].y ) continue;\n"
			"      if ( c < u_cone[i].x ) {\n"
			"        float m = ( c - u_cone[i].y ) / max( u_cone[i].x - u_cone[i].y, 0.0001 );\n"
			"        k *= ( u_dir[i].w != 0.0 && u_dir[i].w != 1.0 ) ? pow( m, u_dir[i].w ) : m;\n"
			"      }\n"
			"    }\n"
			"    light += u_col[i].rgb * k;\n"
			"  }\n"
			"  vec4 t = texture2D( u_texture, gl_TexCoord[0].xy ) * gl_Color;\n"
			"  gl_FragColor = vec4( t.rgb * pow( light, vec3( 1.0 / 2.2 ) ), t.a );\n"
			"}\n" );
		if ( m_program == 0 )
			return false;
		gl().glUseProgram( m_program );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_texture" ), 0 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_shadow" ), 1 );
		u_shadowOn = gl().glGetUniformLocation( m_program, "u_shadowOn" );
		u_shadowMatrix = gl().glGetUniformLocation( m_program, "u_shadowMatrix" );
		u_shadowBias = gl().glGetUniformLocation( m_program, "u_shadowBias" );
		u_shadowTexel = gl().glGetUniformLocation( m_program, "u_shadowTexel" );
		u_shadowNormal = gl().glGetUniformLocation( m_program, "u_shadowNormal" );
		u_count = gl().glGetUniformLocation( m_program, "u_count" );
		u_pos = gl().glGetUniformLocation( m_program, "u_pos" );
		u_col = gl().glGetUniformLocation( m_program, "u_col" );
		u_dir = gl().glGetUniformLocation( m_program, "u_dir" );
		u_att = gl().glGetUniformLocation( m_program, "u_att" );
		u_cone = gl().glGetUniformLocation( m_program, "u_cone" );
		u_sunDir = gl().glGetUniformLocation( m_program, "u_sunDir" );
		u_sunCol = gl().glGetUniformLocation( m_program, "u_sunCol" );
		u_ambient = gl().glGetUniformLocation( m_program, "u_ambient" );
		u_ambCount = gl().glGetUniformLocation( m_program, "u_ambCount" );
		u_ambPos = gl().glGetUniformLocation( m_program, "u_ambPos" );
		u_ambCube = gl().glGetUniformLocation( m_program, "u_ambCube" );
		u_eyeToWorld = gl().glGetUniformLocation( m_program, "u_eyeToWorld" );
		gl().glUseProgram( 0 );
		return true;
	}
public:
	bool usable(){
		if ( m_program == 0 && !m_failed )
			m_failed = !build();
		return !m_failed;
	}
	void enable() override {
		if ( !usable() )
			return;
		gl().glUseProgram( m_program );
		const LightPreview& lp = g_lightPreview;
		const std::size_t count = std::min( lp.lights.size(), LightPreview::max );
		float pos[LightPreview::max * 4], col[LightPreview::max * 4], dir[LightPreview::max * 4], att[LightPreview::max * 4], cone[LightPreview::max * 2];
		for ( std::size_t i = 0; i < count; ++i ) {
			const PreviewLight& l = lp.lights[i];
			const Vector3 p = matrix4_transformed_point( g_frameModelview, l.origin );
			const Vector3 d = vector3_normalised( matrix4_transformed_direction( g_frameModelview, l.direction ) );
			const float v[4][4] = { { p.x(), p.y(), p.z(), 1 }, { l.colour.x(), l.colour.y(), l.colour.z(), l.radius },
			                        { d.x(), d.y(), d.z(), l.exponent }, { l.constant, l.linear, l.quadratic, 0 } };
			std::copy_n( v[0], 4, pos + i * 4 );
			std::copy_n( v[1], 4, col + i * 4 );
			std::copy_n( v[2], 4, dir + i * 4 );
			std::copy_n( v[3], 4, att + i * 4 );
			cone[i * 2] = l.inner;
			cone[i * 2 + 1] = l.outer;
		}
		gl().glUniform1i( u_count, int( count ) );
		if ( count != 0 ) {
			gl().glUniform4fv( u_pos, count, pos );
			gl().glUniform4fv( u_col, count, col );
			gl().glUniform4fv( u_dir, count, dir );
			gl().glUniform4fv( u_att, count, att );
			gl().glUniform2fv( u_cone, count, cone );
		}
		const Vector3 sun = vector3_normalised( matrix4_transformed_direction( g_frameModelview, lp.sunDirection ) );
		gl().glUniform3f( u_sunDir, sun.x(), sun.y(), sun.z() );
		gl().glUniform3f( u_sunCol, lp.sunColour.x(), lp.sunColour.y(), lp.sunColour.z() );
		gl().glUniform3f( u_ambient, lp.ambient.x(), lp.ambient.y(), lp.ambient.z() );
		{
			const std::size_t n = std::min( lp.ambientSamples.size(), LightPreview::maxAmbient );
			float pos[LightPreview::maxAmbient * 3], cube[LightPreview::maxAmbient * 18];
			for ( std::size_t i = 0; i < n; ++i ) {
				const Vector3 p = matrix4_transformed_point( g_frameModelview, lp.ambientSamples[i].origin );
				std::copy_n( &p.x(), 3, pos + i * 3 );
				for ( int side = 0; side < 6; ++side )
					std::copy_n( &lp.ambientSamples[i].cube[side].x(), 3, cube + i * 18 + side * 3 );
			}
			gl().glUniform1i( u_ambCount, int( n ) );
			if ( n != 0 ) {
				gl().glUniform3fv( u_ambPos, n, pos );
				gl().glUniform3fv( u_ambCube, n * 6, cube );
				const Matrix4& m = g_frameModelview; // a rotation: its transpose turns eye directions back to the world's
				const float toWorld[9] = { m.xx(), m.yx(), m.zx(), m.xy(), m.yy(), m.zy(), m.xz(), m.yz(), m.zz() };
				gl().glUniformMatrix3fv( u_eyeToWorld, 1, GL_FALSE, toWorld );
			}
		}
		gl().glUniform1f( u_shadowOn, lp.shadows ? 1.f : 0.f );
		if ( lp.shadows ) { // eye space -> the sun's map: 0..1 texture coordinates and depth
			const Matrix4 bias( 0.5f, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0, 0.5f, 0, 0.5f, 0.5f, 0.5f, 1 );
			const Matrix4 m = matrix4_multiplied_by_matrix4( matrix4_multiplied_by_matrix4( bias, lp.sunViewProj ), matrix4_full_inverse( g_frameModelview ) );
			gl().glUniformMatrix4fv( u_shadowMatrix, 1, GL_FALSE, reinterpret_cast<const float*>( &m ) );
			gl().glUniform1f( u_shadowBias, lp.shadowBias );
			gl().glUniform1f( u_shadowTexel, lp.shadowTexel );
			gl().glUniform1f( u_shadowNormal, lp.shadowNormal );
			gl().glActiveTexture( GL_TEXTURE1 );
			gl().glBindTexture( GL_TEXTURE_2D, g_shadowTexture );
			gl().glActiveTexture( GL_TEXTURE0 );
		}
		GlobalOpenGL_debugAssertNoErrors();
	}
	void disable() override {
		gl().glUseProgram( 0 );
	}
	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
	}
} g_lightPreviewProgram;

void ShaderCache_setFog( bool enabled, const Vector3& colour, float start, float end, float maxDensity, float farZ ){
	g_fogPreview = FogPreview{ enabled, Vector4( colour, 1 ), start, end, maxDensity, farZ };
}

inline void setFogState( const OpenGLFogState& state ){
	gl().glFogi( GL_FOG_MODE, state.mode );
	gl().glFogf( GL_FOG_DENSITY, state.density );
	gl().glFogf( GL_FOG_START, state.start );
	gl().glFogf( GL_FOG_END, state.end );
	gl().glFogi( GL_FOG_INDEX, state.index );
	gl().glFogfv( GL_FOG_COLOR, vector4_to_array( state.colour ) );
}

#define DEBUG_SHADERS 0
void OpenGLState_apply( const OpenGLState& self, OpenGLState& current, unsigned int globalstate );

// scrolling / animated Source materials move on the selected brushes and models (g_materialsPlaying), on all of them
// while View > Camera > Animate Models is on; the rest show their start (frame 0)
extern bool g_animateModels;
extern bool g_renderMaterials; // camwindow.cpp: "Render Material", every moving material plays
bool g_texturesAnimated = false; // the last render drew one moving: the camera keeps redrawing
static float Render_textureTime( bool playing ){
	static const auto start = std::chrono::steady_clock::now();
	return playing ? std::chrono::duration<float>( std::chrono::steady_clock::now() - start ).count() : 0;
}

inline void setTextureState( GLint& current, const GLint& texture, GLenum textureUnit );

// a moving material (current.m_texShader, OpenGLState_apply has set the pass up) playing or at its start: its frame on
// unit 0, its texture matrix and its proxy-driven colour
static void Material_play( OpenGLState& current, bool playing ){
	const float time = Render_textureTime( playing );
	if ( qtexture_t* frame = current.m_texShader->getFrame( time ) ) {
		setTextureState( current.m_texture, frame->texture_number, GL_TEXTURE0 );
		g_texturesAnimated |= playing;
	}
	float m[16];
	bool animated = false;
	if ( current.m_texShader->getTexMatrix( time, m, animated ) ) {
		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glMatrixMode( GL_TEXTURE );
		gl().glLoadMatrixf( m );
		gl().glMatrixMode( GL_MODELVIEW );
	}
	g_texturesAnimated |= animated && playing;
	float c[4];
	if ( ( current.m_state & RENDER_TEXTURE ) != 0 && current.m_texShader->getColour( time, c ) ) {
		gl().glColor4fv( c );
		current.m_tint = Vector3( c[0], c[1], c[2] ); // what's set: the next pass sets its own
		current.m_colour[3] = c[3];
	}
}

class OpenGLShaderCache final : public ShaderCache, public TexturesCacheObserver, public ModuleObserver
{
	class CreateOpenGLShader
	{
		OpenGLShaderCache* m_cache;
	public:
		explicit CreateOpenGLShader( OpenGLShaderCache* cache = 0 )
			: m_cache( cache ){
		}
		OpenGLShader* construct( const CopiedString& name ){
			auto *shader = new OpenGLShader;
			if ( m_cache->realised() ) {
				shader->realise( name );
			}
			return shader;
		}
		void destroy( OpenGLShader* shader ){
			if ( m_cache->realised() ) {
				shader->unrealise();
			}
			delete shader;
		}
	};

	typedef HashedCache<CopiedString, OpenGLShader, HashString, std::equal_to<CopiedString>, CreateOpenGLShader> Shaders;
	Shaders m_shaders;
	std::size_t m_unrealised;

	bool m_lightingEnabled;

public:
	OpenGLShaderCache() :
		m_shaders( CreateOpenGLShader( this ) ),
		m_unrealised( 3 ), // wait until shaders, gl-context and textures are realised before creating any render-states
		m_lightingEnabled( true ),
		m_lightsChanged( true ),
		m_traverseRenderablesMutex( false ){
	}
	~OpenGLShaderCache(){
		for ( auto& shader : m_shaders )
		{
			globalOutputStream() << "leaked shader: " << Quoted( shader.key ) << '\n';
		}
	}
	Shader* capture( const char* name ) override {
		ASSERT_MESSAGE( name[0] == '$'
		                || *name == '['
		                || *name == '<'
		                || *name == '('
		                || *name == '{'
		                || strchr( name, '\\' ) == 0, "shader name contains invalid characters: " << Quoted( name ) );
#if DEBUG_SHADERS
		globalOutputStream() << "shaders capture: " << Quoted( name ) << '\n';
#endif
		return m_shaders.capture( name ).get();
	}
	void release( const char *name ) override {
#if DEBUG_SHADERS
		globalOutputStream() << "shaders release: " << Quoted( name ) << '\n';
#endif
		m_shaders.release( name );
	}
	void render( RenderStateFlags globalstate, const Matrix4& modelview, const Matrix4& projection, const Vector3& viewer ) override {
		g_frameModelview = modelview;
		gl().glMatrixMode( GL_PROJECTION );
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &projection ) );
#if 0
		//qglGetFloatv( GL_PROJECTION_MATRIX, reinterpret_cast<float*>( &projection ) );
#endif

		gl().glMatrixMode( GL_MODELVIEW );
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &modelview ) );
#if 0
		//qglGetFloatv( GL_MODELVIEW_MATRIX, reinterpret_cast<float*>( &modelview ) );
#endif

		ASSERT_MESSAGE( realised(), "render states are not realised" );

		// global settings that are not set in renderstates
		gl().glFrontFace( GL_CW );
		gl().glCullFace( GL_BACK );
		gl().glPolygonOffset( -1, 1 );
		{
			const GLubyte pattern[132] = {
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55
			};
			gl().glPolygonStipple( pattern );
		}
		gl().glEnableClientState( GL_VERTEX_ARRAY );
		g_vertexArray_enabled = true;
		gl().glColorMaterial( GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE );

		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glClientActiveTexture( GL_TEXTURE0 );

		gl().glUseProgram( 0 );
		gl().glDisableVertexAttribArray( c_attr_TexCoord0 );
		gl().glDisableVertexAttribArray( c_attr_Tangent );
		gl().glDisableVertexAttribArray( c_attr_Binormal );

		if ( globalstate & RENDER_TEXTURE ) {
			gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT );
			gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT );
		}

		OpenGLState current;
		OpenGLState_constructDefault( current );
		current.m_sort = OpenGLState::eSortFirst;

		// default renderstate settings
		gl().glLineStipple( current.m_linestipple_factor, current.m_linestipple_pattern );
		gl().glPolygonMode( GL_FRONT_AND_BACK, GL_LINE );
		gl().glDisable( GL_LIGHTING );
		gl().glDisable( GL_TEXTURE_2D );
		gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );
		g_texcoordArray_enabled = false;
		gl().glDisableClientState( GL_COLOR_ARRAY );
		g_colorArray_enabled = false;
		gl().glDisableClientState( GL_NORMAL_ARRAY );
		g_normalArray_enabled = false;
		gl().glDisable( GL_BLEND );
		gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
		gl().glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		gl().glDisable( GL_CULL_FACE );
		gl().glShadeModel( GL_FLAT );
		gl().glDisable( GL_DEPTH_TEST );
		gl().glDepthMask( GL_FALSE );
		gl().glDisable( GL_ALPHA_TEST );
		gl().glDisable( GL_LINE_STIPPLE );
		gl().glDisable( GL_POLYGON_STIPPLE );
		gl().glDisable( GL_POLYGON_OFFSET_LINE );

		gl().glBindTexture( GL_TEXTURE_2D, 0 );
		gl().glColor4f( 1, 1, 1, 1 );
		gl().glDepthFunc( GL_LESS );
		gl().glAlphaFunc( GL_ALWAYS, 0 );
		gl().glLineWidth( 1 );
		gl().glPointSize( 1 );

		gl().glHint( GL_FOG_HINT, GL_NICEST );
		gl().glDisable( GL_FOG );
		setFogState( OpenGLFogState() );
		if ( g_fogPreview.enabled && !g_fogPass.usable() ) { // no state asks for fog: it stays on for the whole render
			++g_fogPreviewFrame; // the passes set the colour again
			gl().glEnable( GL_FOG );
			gl().glFogi( GL_FOG_MODE, GL_LINEAR );
			// ponytail: GL's linear fog has no ceiling or far plane: past start + maxdensity * ( end - start ) it thickens on
			gl().glFogf( GL_FOG_START, g_fogPreview.start );
			gl().glFogf( GL_FOG_END, g_fogPreview.end );
			gl().glFogfv( GL_FOG_COLOR, vector4_to_array( g_fogPreview.colour ) );
		}

		GlobalOpenGL_debugAssertNoErrors();

		debug_string( "begin rendering" );
		g_texturesAnimated = false;
		g_waterProgram.frame();
		const auto resetState = [&]{
			OpenGLState reset = current; /* reset some states */
			reset.m_state = current.m_state & ~RENDER_TEXT; /* popmatrix after RENDER_TEXT */
			reset.m_program = nullptr; /* disable shader */
			reset.m_texShader = nullptr; /* identity texture matrix */
			OpenGLState_apply( reset, current, globalstate );
		};
		// the per pixel fog goes over the scene before the selection, overlay and text passes; the sky faces are drawn
		// after it, clear as the game's 2D sky is
		std::vector<OpenGLStateBucket*> skies;
		bool fogged = !g_fogPreview.enabled;
		const auto fog = [&]{
			resetState();
			g_fogPass.draw( g_fogPreview.colour, g_fogPreview.start, g_fogPreview.end, g_fogPreview.maxDensity, g_fogPreview.farZ );
			for ( OpenGLStateBucket* bucket : skies )
				bucket->render( current, globalstate, viewer );
			fogged = true;
		};
		for ( auto& [ state, bucket ] : g_state_sorted )
		{
			if ( !fogged && bucket->state().m_sort >= OpenGLState::eSortHighlight )
				fog();
			if ( bucket->state().m_program == &g_skyboxGLSL )
				g_waterProgram.sky( bucket->state().m_textureSkyBox );
			if ( !fogged && bucket->state().m_program == &g_skyboxGLSL )
				skies.push_back( bucket );
			else
				bucket->render( current, globalstate, viewer );
		}
		if ( !fogged )
			fog();
		resetState();
		debug_string( "end rendering" );
	}
	void realise() override {
		if ( --m_unrealised == 0 ) {
			if ( lightingEnabled() ) {
				g_bumpGLSL.create();
				g_depthFillGLSL.create();
			}

			g_skyboxGLSL.create();

			for ( auto& shader : m_shaders )
			{
				if ( !shader.value.empty() ) {
					shader.value->realise( shader.key );
				}
			}
		}
	}
	void unrealise() override {
		if ( ++m_unrealised == 1 ) {
			for ( auto& shader : m_shaders )
			{
				if ( !shader.value.empty() ) {
					shader.value->unrealise();
				}
			}
			if ( GlobalOpenGL().contextValid && lightingEnabled() ) {
				g_bumpGLSL.destroy();
				g_depthFillGLSL.destroy();
			}
			if( GlobalOpenGL().contextValid )
				g_skyboxGLSL.destroy();
			if ( GlobalOpenGL().contextValid && g_waterFresnel != 0 )
				gl().glDeleteTextures( 1, &g_waterFresnel );
			g_waterFresnel = 0;
		}
	}
	bool realised(){
		return m_unrealised == 0;
	}
	void refreshSky(){
		if ( !realised() )
			return;
		for ( auto& shader : m_shaders )
			if ( !shader.value.empty() && strstr( shader.key.c_str(), "tools/toolsskybox" ) != nullptr ) {
				shader.value->unrealise();
				shader.value->realise( shader.key );
			}
	}


	bool lightingEnabled() const {
		return m_lightingEnabled;
	}
	void extensionsInitialised(){
		setLightingEnabled( m_lightingEnabled );
	}
	void setLightingEnabled( bool enabled ){
		if ( m_lightingEnabled != enabled ) {
			unrealise();
			GlobalShaderSystem().setLightingEnabled( enabled );

			m_lightingEnabled = enabled;

			realise();
		}
	}

// light culling

	RendererLights m_lights;
	bool m_lightsChanged;
	typedef std::map<LightCullable*, LinearLightList> LightLists;
	LightLists m_lightLists;

	const LightList& attach( LightCullable& cullable ) override {
		return ( *m_lightLists.insert( LightLists::value_type( &cullable, LinearLightList( cullable, m_lights, EvaluateChangedCaller( *this ) ) ) ).first ).second;
	}
	void detach( LightCullable& cullable ) override {
		m_lightLists.erase( &cullable );
	}
	void changed( LightCullable& cullable ) override {
		LightLists::iterator i = m_lightLists.find( &cullable );
		ASSERT_MESSAGE( i != m_lightLists.end(), "cullable not attached" );
		( *i ).second.lightsChanged();
	}
	void attach( RendererLight& light ) override {
		const bool inserted = m_lights.insert( &light ).second;
		ASSERT_MESSAGE( inserted, "light could not be attached" );
		changed( light );
	}
	void detach( RendererLight& light ) override {
		const bool erased = m_lights.erase( &light );
		ASSERT_MESSAGE( erased, "light could not be detached" );
		changed( light );
	}
	void changed( RendererLight& light ) override {
		m_lightsChanged = true;
	}
	void evaluateChanged(){
		if ( m_lightsChanged ) {
			m_lightsChanged = false;
			for ( auto& [ cullable, lightList ] : m_lightLists )
			{
				lightList.lightsChanged();
			}
		}
	}
	typedef MemberCaller<OpenGLShaderCache, void(), &OpenGLShaderCache::evaluateChanged> EvaluateChangedCaller;

	typedef std::set<const Renderable*> Renderables;
	Renderables m_renderables;
	mutable bool m_traverseRenderablesMutex;

// renderables
	void attachRenderable( const Renderable& renderable ) override {
		ASSERT_MESSAGE( !m_traverseRenderablesMutex, "attaching renderable during traversal" );
		const bool inserted = m_renderables.insert( &renderable ).second;
		ASSERT_MESSAGE( inserted, "renderable could not be attached" );
	}
	void detachRenderable( const Renderable& renderable ) override {
		ASSERT_MESSAGE( !m_traverseRenderablesMutex, "detaching renderable during traversal" );
		const bool erased = m_renderables.erase( &renderable );
		ASSERT_MESSAGE( erased, "renderable could not be detached" );
	}
	void forEachRenderable( const RenderableCallback& callback ) const override {
		ASSERT_MESSAGE( !m_traverseRenderablesMutex, "for-each during traversal" );
		m_traverseRenderablesMutex = true;
		for ( const auto *rend : m_renderables )
		{
			callback( *rend );
		}
		m_traverseRenderablesMutex = false;
	}
};

static OpenGLShaderCache* g_ShaderCache;

void ShaderCache_refreshSky(){
	g_ShaderCache->refreshSky();
}

void ShaderCache_extensionsInitialised(){
	g_ShaderCache->extensionsInitialised();
}

void ShaderCache_setBumpEnabled( bool enabled ){
	g_ShaderCache->setLightingEnabled( enabled );
}


Vector3 g_DebugShaderColours[256];
Shader* g_defaultPointLight = 0;

void ShaderCache_Construct(){
	g_ShaderCache = new OpenGLShaderCache;
	GlobalTexturesCache().attach( *g_ShaderCache );
	GlobalShaderSystem().attach( *g_ShaderCache );

	if ( g_pGameDescription->mGameType == "doom3" ) {
		g_defaultPointLight = g_ShaderCache->capture( "lights/defaultPointLight" );
		//Shader* overbright =
		g_ShaderCache->capture( "$OVERBRIGHT" );

#if LIGHT_SHADER_DEBUG
		for ( std::size_t i = 0; i < 256; ++i )
		{
			g_DebugShaderColours[i] = Vector3( i / 256.0, i / 256.0, i / 256.0 );
		}

		g_DebugShaderColours[0] = Vector3( 1, 0, 0 );
		g_DebugShaderColours[1] = Vector3( 1, 0.5, 0 );
		g_DebugShaderColours[2] = Vector3( 1, 1, 0 );
		g_DebugShaderColours[3] = Vector3( 0.5, 1, 0 );
		g_DebugShaderColours[4] = Vector3( 0, 1, 0 );
		g_DebugShaderColours[5] = Vector3( 0, 1, 0.5 );
		g_DebugShaderColours[6] = Vector3( 0, 1, 1 );
		g_DebugShaderColours[7] = Vector3( 0, 0.5, 1 );
		g_DebugShaderColours[8] = Vector3( 0, 0, 1 );
		g_DebugShaderColours[9] = Vector3( 0.5, 0, 1 );
		g_DebugShaderColours[10] = Vector3( 1, 0, 1 );
		g_DebugShaderColours[11] = Vector3( 1, 0, 0.5 );

		g_lightDebugShaders.reserve( 256 );
		StringOutputStream buffer( 256 );
		for ( std::size_t i = 0; i < 256; ++i )
		{
			g_lightDebugShaders.push_back( g_ShaderCache->capture( buffer( '(', g_DebugShaderColours[i].x(), ' ', g_DebugShaderColours[i].y(), ' ', g_DebugShaderColours[i].z(), ')' ) ) );
		}
#endif
	}
}

void ShaderCache_Destroy(){
	if ( g_pGameDescription->mGameType == "doom3" ) {
		g_ShaderCache->release( "lights/defaultPointLight" );
		g_ShaderCache->release( "$OVERBRIGHT" );
		g_defaultPointLight = 0;

#if LIGHT_SHADER_DEBUG
		g_lightDebugShaders.clear();
		StringOutputStream buffer( 256 );
		for ( std::size_t i = 0; i < 256; ++i )
		{
			g_ShaderCache->release( buffer( '(', g_DebugShaderColours[i].x(), ' ', g_DebugShaderColours[i].y(), ' ', g_DebugShaderColours[i].z(), ')' ) );
		}
#endif
	}

	GlobalShaderSystem().detach( *g_ShaderCache );
	GlobalTexturesCache().detach( *g_ShaderCache );
	delete g_ShaderCache;
}

ShaderCache* GetShaderCache(){
	return g_ShaderCache;
}

inline void setTextureState( GLint& current, const GLint& texture, GLenum textureUnit ){
	if ( texture != current ) {
		gl().glActiveTexture( textureUnit );
		gl().glClientActiveTexture( textureUnit );
		gl().glBindTexture( GL_TEXTURE_2D, texture );
		GlobalOpenGL_debugAssertNoErrors();
		current = texture;
	}
}

inline void setTextureState( GLint& current, const GLint& texture ){
	if ( texture != current ) {
		gl().glBindTexture( GL_TEXTURE_2D, texture );
		GlobalOpenGL_debugAssertNoErrors();
		current = texture;
	}
}

inline void setState( unsigned int state, unsigned int delta, unsigned int flag, GLenum glflag ){
	if ( delta & state & flag ) {
		gl().glEnable( glflag );
		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & flag ) {
		gl().glDisable( glflag );
		GlobalOpenGL_debugAssertNoErrors();
	}
}

void OpenGLState_apply( const OpenGLState& self, OpenGLState& current, unsigned int globalstate ){
	debug_int( "sort", int( self.m_sort ) );
	debug_int( "texture", self.m_texture );
	debug_int( "state", self.m_state );
	debug_int( "address", int( std::size_t( &self ) ) );

	count_state();

	if ( self.m_state & RENDER_OVERRIDE ) {
		globalstate |= RENDER_FILL;
	}
	if ( self.m_state & RENDER_TEXT ) {
		globalstate |= RENDER_TEXTURE | RENDER_BLEND | RENDER_FILL | RENDER_TEXT;
	}
	globalstate |= RENDER_CULLFRONT;

	const unsigned int state = self.m_state & globalstate;
	const unsigned int delta = state ^ current.m_state;

	GlobalOpenGL_debugAssertNoErrors();

	if ( delta & state & RENDER_TEXT ) {
		gl().glMatrixMode( GL_PROJECTION );
		gl().glPushMatrix();
		gl().glLoadIdentity();
		GLint viewprt[4];
		gl().glGetIntegerv( GL_VIEWPORT, viewprt );
		//globalOutputStream() << viewprt[2] << ' ' << viewprt[3] << '\n';
		gl().glOrtho( 0, viewprt[2], 0, viewprt[3], -100, 100 );
		gl().glTranslated( double( viewprt[2] ) / 2.0, double( viewprt[3] ) / 2.0, 0 );
		gl().glMatrixMode( GL_MODELVIEW );
		gl().glPushMatrix();
		gl().glLoadIdentity();

		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_TEXT ) {
		gl().glMatrixMode( GL_PROJECTION );
		gl().glPopMatrix();
		gl().glMatrixMode( GL_MODELVIEW );
		gl().glPopMatrix();

		GlobalOpenGL_debugAssertNoErrors();
	}

	GLProgram* program = ( state & RENDER_PROGRAM ) != 0 ? self.m_program : 0;

	if ( program != current.m_program ) {
		if ( current.m_program != 0 ) {
			current.m_program->disable();
//why?			gl().glColor4fv( vector4_to_array( current.m_colour ) );
			debug_colour( "cleaning program" );
		}

		current.m_program = program;

		if ( current.m_program != 0 ) {
			current.m_program->enable();
		}
	}

	if ( delta & state & RENDER_FILL ) {
		//qglPolygonMode ( GL_BACK, GL_LINE );
		//qglPolygonMode ( GL_FRONT, GL_FILL );
		gl().glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_FILL ) {
		gl().glPolygonMode( GL_FRONT_AND_BACK, GL_LINE );
		GlobalOpenGL_debugAssertNoErrors();
	}

	setState( state, delta, RENDER_OFFSETLINE, GL_POLYGON_OFFSET_LINE );

	if ( delta & state & RENDER_LIGHTING ) {
		gl().glEnable( GL_LIGHTING );
		gl().glEnable( GL_COLOR_MATERIAL );
		gl().glEnable( GL_RESCALE_NORMAL );
		gl().glEnableClientState( GL_NORMAL_ARRAY );
		GlobalOpenGL_debugAssertNoErrors();
		g_normalArray_enabled = true;
	}
	else if ( delta & ~state & RENDER_LIGHTING ) {
		gl().glDisable( GL_LIGHTING );
		gl().glDisable( GL_COLOR_MATERIAL );
		gl().glDisable( GL_RESCALE_NORMAL );
		gl().glDisableClientState( GL_NORMAL_ARRAY );
		GlobalOpenGL_debugAssertNoErrors();
		g_normalArray_enabled = false;
	}

	if ( delta & state & RENDER_TEXTURE ) {
		GlobalOpenGL_debugAssertNoErrors();

		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glClientActiveTexture( GL_TEXTURE0 );

		gl().glEnable( GL_TEXTURE_2D );

		gl().glColor4f( self.m_tint[0], self.m_tint[1], self.m_tint[2], self.m_colour[3] );
		debug_colour( "setting texture" );

		gl().glEnableClientState( GL_TEXTURE_COORD_ARRAY );
		GlobalOpenGL_debugAssertNoErrors();
		g_texcoordArray_enabled = true;
	}
	else if ( delta & ~state & RENDER_TEXTURE ) {
		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glClientActiveTexture( GL_TEXTURE0 );

		gl().glDisable( GL_TEXTURE_2D );
		gl().glBindTexture( GL_TEXTURE_2D, 0 );
		gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );

		GlobalOpenGL_debugAssertNoErrors();
		g_texcoordArray_enabled = false;
	}

	if ( delta & state & RENDER_BLEND ) {
// FIXME: some .TGA are buggy, have a completely empty alpha channel
// if such brushes are rendered in this loop they would be totally transparent with GL_MODULATE
// so I decided using GL_DECAL instead
// if an empty-alpha-channel or nearly-empty texture is used. It will be blank-transparent.
// this could get better if you can get glTexEnviv (GL_TEXTURE_ENV, to work .. patches are welcome

		gl().glEnable( GL_BLEND );
		gl().glActiveTexture( GL_TEXTURE0 );
//		gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL );
//		gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE ); //uses actual alpha channel, = invis, if qer_trans + empty alpha channel
		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_BLEND ) {
		gl().glDisable( GL_BLEND );
		gl().glActiveTexture( GL_TEXTURE0 );
//		gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
		GlobalOpenGL_debugAssertNoErrors();
	}

	setState( state, delta, RENDER_CULLFACE, GL_CULL_FACE );
	if ( delta & RENDER_CULLFRONT ) {
		gl().glCullFace( ( state & RENDER_CULLFRONT ) ? GL_FRONT : GL_BACK );
	}

	if ( delta & state & RENDER_SMOOTH ) {
		gl().glShadeModel( GL_SMOOTH );
		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_SMOOTH ) {
		gl().glShadeModel( GL_FLAT );
		GlobalOpenGL_debugAssertNoErrors();
	}

	setState( state, delta, RENDER_SCALED, GL_NORMALIZE ); // not GL_RESCALE_NORMAL

	setState( state, delta, RENDER_DEPTHTEST, GL_DEPTH_TEST );

	if ( delta & state & RENDER_DEPTHWRITE ) {
		gl().glDepthMask( GL_TRUE );

#if DEBUG_RENDER
		GLboolean depthEnabled;
		gl().glGetBooleanv( GL_DEPTH_WRITEMASK, &depthEnabled );
		ASSERT_MESSAGE( depthEnabled, "failed to set depth buffer mask bit" );
#endif
		debug_string( "enabled depth-buffer writing" );

		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_DEPTHWRITE ) {
		gl().glDepthMask( GL_FALSE );

#if DEBUG_RENDER
		GLboolean depthEnabled;
		gl().glGetBooleanv( GL_DEPTH_WRITEMASK, &depthEnabled );
		ASSERT_MESSAGE( !depthEnabled, "failed to set depth buffer mask bit" );
#endif
		debug_string( "disabled depth-buffer writing" );

		GlobalOpenGL_debugAssertNoErrors();
	}

	if ( delta & state & RENDER_COLOURWRITE ) {
		gl().glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_COLOURWRITE ) {
		gl().glColorMask( GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE );
		GlobalOpenGL_debugAssertNoErrors();
	}

	setState( state, delta, RENDER_ALPHATEST, GL_ALPHA_TEST );

	if ( delta & state & RENDER_COLOURARRAY ) {
		gl().glEnableClientState( GL_COLOR_ARRAY );
		GlobalOpenGL_debugAssertNoErrors();
		debug_colour( "enabling color_array" );
		g_colorArray_enabled = true;
	}
	else if ( delta & ~state & RENDER_COLOURARRAY ) {
		gl().glDisableClientState( GL_COLOR_ARRAY );
		gl().glColor4fv( vector4_to_array( self.m_colour ) );
		debug_colour( "cleaning color_array" );
		GlobalOpenGL_debugAssertNoErrors();
		g_colorArray_enabled = false;
	}

	if ( delta & ~state & RENDER_COLOURCHANGE ) {
		gl().glColor4fv( vector4_to_array( self.m_colour ) );
		GlobalOpenGL_debugAssertNoErrors();
	}

	setState( state, delta, RENDER_LINESTIPPLE, GL_LINE_STIPPLE );

	setState( state, delta, RENDER_POLYGONSTIPPLE, GL_POLYGON_STIPPLE );

	setState( state, delta, RENDER_FOG, GL_FOG );

	if ( ( state & RENDER_FOG ) != 0 ) {
		setFogState( self.m_fog );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_fog = self.m_fog;
	}

	if ( state & RENDER_DEPTHTEST && self.m_depthfunc != current.m_depthfunc ) {
		gl().glDepthFunc( self.m_depthfunc );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_depthfunc = self.m_depthfunc;
	}

	if ( state & RENDER_LINESTIPPLE
	     && ( self.m_linestipple_factor != current.m_linestipple_factor
	          || self.m_linestipple_pattern != current.m_linestipple_pattern ) ) {
		gl().glLineStipple( self.m_linestipple_factor, self.m_linestipple_pattern );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_linestipple_factor = self.m_linestipple_factor;
		current.m_linestipple_pattern = self.m_linestipple_pattern;
	}


	if ( state & RENDER_ALPHATEST
	     && ( self.m_alphafunc != current.m_alphafunc
	          || self.m_alpharef != current.m_alpharef ) ) {
		gl().glAlphaFunc( self.m_alphafunc, self.m_alpharef );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_alphafunc = self.m_alphafunc;
		current.m_alpharef = self.m_alpharef;
	}

	{
		GLint texture0 = 0;
		GLint texture1 = 0;
		GLint texture2 = 0;
		GLint texture3 = 0;
		GLint texture4 = 0;
		GLint texture5 = 0;
		GLint texture6 = 0;
		GLint texture7 = 0;
		//if( state & RENDER_TEXTURE ) != 0)
		{
			texture0 = self.m_texture; // a moving material's frame: Material_play
			texture1 = self.m_texture1;
			texture2 = self.m_texture2;
			texture3 = self.m_texture3;
			texture4 = self.m_texture4;
			texture5 = self.m_texture5;
			texture6 = self.m_texture6;
			texture7 = self.m_texture7;
		}

		{
			setTextureState( current.m_texture, texture0, GL_TEXTURE0 );
			setTextureState( current.m_texture1, texture1, GL_TEXTURE1 );
			setTextureState( current.m_texture2, texture2, GL_TEXTURE2 );
			setTextureState( current.m_texture3, texture3, GL_TEXTURE3 );
			setTextureState( current.m_texture4, texture4, GL_TEXTURE4 );
			setTextureState( current.m_texture5, texture5, GL_TEXTURE5 );
			setTextureState( current.m_texture6, texture6, GL_TEXTURE6 );
			setTextureState( current.m_texture7, texture7, GL_TEXTURE7 );
			gl().glActiveTexture( GL_TEXTURE0 );
			gl().glClientActiveTexture( GL_TEXTURE0 ); // the renderables' texcoord arrays are unit 0's
		}
	}


	// Source materials: $detailscale here, $basetexturetransform / TextureScroll in Material_play; everything else draws
	// with an identity texture matrix
	if ( self.m_texShader != nullptr || current.m_texShader != nullptr ) {
		float m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
		bool set = false;
		if ( self.m_texShader != nullptr && self.m_texDetail ) {
			float scale[2];
			set = self.m_texShader->getDetail( scale ) != nullptr;
			m[0] = scale[0];
			m[5] = scale[1];
		}
		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glMatrixMode( GL_TEXTURE );
		if ( set )
			gl().glLoadMatrixf( m );
		else
			gl().glLoadIdentity();
		gl().glMatrixMode( GL_MODELVIEW );
		if ( self.m_texDetail && self.m_blend_src == GL_DST_COLOR ) { // $detail by its factor: Cf (1 - d) + Cc d, Cc 1 when multiplying
			const GLfloat c = self.m_blend_dst == GL_ZERO ? 1 : 1 - self.m_colour[0], env[4] = { c, c, c, 1 };
			gl().glTexEnvfv( GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, env );
			gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND );
		}
		else if ( current.m_texDetail )
			gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
		current.m_texShader = self.m_texShader;
		current.m_texDetail = self.m_texDetail;
	}

	if( current.m_textureSkyBox != self.m_textureSkyBox ){
		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glClientActiveTexture( GL_TEXTURE0 );
		gl().glBindTexture( GL_TEXTURE_CUBE_MAP, self.m_textureSkyBox );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_textureSkyBox = self.m_textureSkyBox;
	}

	if ( state & RENDER_TEXTURE && ( self.m_colour[3] != current.m_colour[3] || self.m_tint != current.m_tint ) ) {
		debug_colour( "setting alpha" );
		gl().glColor4f( self.m_tint[0], self.m_tint[1], self.m_tint[2], self.m_colour[3] );
		GlobalOpenGL_debugAssertNoErrors();
	}

	if ( !( state & RENDER_TEXTURE )
	     && self.m_colour != current.m_colour ) {
		gl().glColor4fv( vector4_to_array( self.m_colour ) );
		debug_colour( "setting non-texture" );
		GlobalOpenGL_debugAssertNoErrors();
	}
	current.m_colour = self.m_colour;
	current.m_tint = self.m_tint;

	if ( state & RENDER_BLEND
	     && ( self.m_blend_src != current.m_blend_src || self.m_blend_dst != current.m_blend_dst ) ) {
		gl().glBlendFunc( self.m_blend_src, self.m_blend_dst );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_blend_src = self.m_blend_src;
		current.m_blend_dst = self.m_blend_dst;
	}

	// the fog preview fades each pass to what leaves the colour under it alone: a blend that multiplies it fogs to
	// white (modulate) or mid grey (2x, a $detail pass), one that adds to it to black; the rest to the fog's colour
	if ( g_fogPreview.enabled ) {
		Vector4 fogColour = g_fogPreview.colour;
		if ( state & RENDER_BLEND ) {
			const GLenum src = self.m_blend_src, dst = self.m_blend_dst;
			if ( src == GL_DST_COLOR && dst == GL_SRC_COLOR )
				fogColour = Vector4( 0.5f, 0.5f, 0.5f, 1 );
			else if ( ( src == GL_DST_COLOR && dst == GL_ZERO ) || ( src == GL_ZERO && dst == GL_SRC_COLOR ) )
				fogColour = Vector4( 1, 1, 1, 1 );
			else if ( dst == GL_ONE )
				fogColour = Vector4( 0, 0, 0, 1 );
		}
		static Vector4 fogSet( -1, -1, -1, -1 );
		static unsigned frame = 0;
		if ( frame != g_fogPreviewFrame || fogColour != fogSet ) {
			gl().glFogfv( GL_FOG_COLOR, vector4_to_array( fogColour ) );
			fogSet = fogColour;
			frame = g_fogPreviewFrame;
		}
	}

	if ( !( state & RENDER_FILL )
	     && self.m_linewidth != current.m_linewidth ) {
		gl().glLineWidth( self.m_linewidth );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_linewidth = self.m_linewidth;
	}

	if ( !( state & RENDER_FILL )
	     && self.m_pointsize != current.m_pointsize ) {
		gl().glPointSize( self.m_pointsize );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_pointsize = self.m_pointsize;
	}

	current.m_state = state;

	if ( self.m_texShader != nullptr && !self.m_texDetail ) // Renderables_flush plays the selected ones
		Material_play( current, g_animateModels || g_renderMaterials );

	GlobalOpenGL_debugAssertNoErrors();
}

void Renderables_flush( OpenGLStateBucket::Renderables& renderables, OpenGLState& current, unsigned int globalstate, const Vector3& viewer ){
	const Matrix4* transform = 0;
	gl().glPushMatrix();

	if ( current.m_program != 0 && current.m_textureSkyBox != 0 && globalstate & RENDER_PROGRAM ) {
		current.m_program->setParameters( viewer, g_matrix4_identity, g_vector3_identity, g_vector3_identity, g_matrix4_identity );
	}

	const bool moving = current.m_texShader != nullptr && !current.m_texDetail && !g_animateModels && !g_renderMaterials;
	bool playing = false; // as OpenGLState_apply left it
	for ( const auto& rend : renderables )
	{
		if ( moving && rend.m_playing != playing )
			Material_play( current, playing = rend.m_playing );
		//qglLoadMatrixf( i->m_transform );
		if ( !transform || ( transform != rend.m_transform && !matrix4_affine_equal( *transform, *rend.m_transform ) ) ) {
			count_transform();
			transform = rend.m_transform;
			gl().glPopMatrix();
			gl().glPushMatrix();
			gl().glMultMatrixf( reinterpret_cast<const float*>( transform ) );
			gl().glFrontFace( ( ( current.m_state & RENDER_CULLFACE ) != 0 && matrix4_handedness( *transform ) == MATRIX4_RIGHTHANDED ) ? GL_CW : GL_CCW );
		}

		count_prim();

		if ( current.m_program != 0 && rend.m_light != 0 ) {
			const IShader& lightShader = static_cast<OpenGLShader*>( rend.m_light->getShader() )->getShader();
			if ( lightShader.firstLayer() != 0 ) {
				GLuint attenuation_xy = lightShader.firstLayer()->texture()->texture_number;
				GLuint attenuation_z = lightShader.lightFalloffImage() != 0
				                       ? lightShader.lightFalloffImage()->texture_number
				                       : static_cast<OpenGLShader*>( g_defaultPointLight )->getShader().lightFalloffImage()->texture_number;

				setTextureState( current.m_texture3, attenuation_xy, GL_TEXTURE3 );
				gl().glActiveTexture( GL_TEXTURE3 );
				gl().glBindTexture( GL_TEXTURE_2D, attenuation_xy );
				gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER );
				gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER );

				setTextureState( current.m_texture4, attenuation_z, GL_TEXTURE4 );
				gl().glActiveTexture( GL_TEXTURE4 );
				gl().glBindTexture( GL_TEXTURE_2D, attenuation_z );
				gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER );
				gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );


				AABB lightBounds( rend.m_light->aabb() );

				Matrix4 world2light( g_matrix4_identity );

				if ( rend.m_light->isProjected() ) {
					world2light = rend.m_light->projection();
					matrix4_multiply_by_matrix4( world2light, matrix4_transposed( rend.m_light->rotation() ) );
					matrix4_translate_by_vec3( world2light, vector3_negated( lightBounds.origin ) ); // world->lightBounds
				}
				if ( !rend.m_light->isProjected() ) {
					matrix4_translate_by_vec3( world2light, Vector3( 0.5f, 0.5f, 0.5f ) );
					matrix4_scale_by_vec3( world2light, Vector3( 0.5f, 0.5f, 0.5f ) );
					matrix4_scale_by_vec3( world2light, Vector3( 1.0f / lightBounds.extents.x(), 1.0f / lightBounds.extents.y(), 1.0f / lightBounds.extents.z() ) );
					matrix4_multiply_by_matrix4( world2light, matrix4_transposed( rend.m_light->rotation() ) );
					matrix4_translate_by_vec3( world2light, vector3_negated( lightBounds.origin ) ); // world->lightBounds
				}

				current.m_program->setParameters( viewer, *rend.m_transform, lightBounds.origin + rend.m_light->offset(), rend.m_light->colour(), world2light );
				debug_string( "set lightBounds parameters" );
			}
		}

		rend.m_renderable->render( current.m_state );
	}
	gl().glPopMatrix();
	renderables.clear();
}

// Source water's Fresnel pass (OpenGLShader::construct): its texture1, on unit 1 sphere-mapped over the ripples of unit 0;
// white, its alpha pow( 1 - N.V, 5 ) as water_ps2x's, the sphere map's radius being sin( view to normal angle ) / 2 at
// the view's centre
// ponytail: per vertex from the eye-space reflection vector, which a sphere map measures from the view axis: off by half
// a vertex's angle from that axis, and a large face interpolates it between its corners; a GLSL pass would be exact
static GLuint Water_fresnelTexture(){
	if ( g_waterFresnel == 0 ) {
		constexpr int size = 64;
		std::vector<GLubyte> pixels( size * size * 4, 255 );
		for ( int y = 0; y < size; ++y )
			for ( int x = 0; x < size; ++x ) {
				const float s = ( x + .5f ) / size - .5f, t = ( y + .5f ) / size - .5f;
				const float sine = std::min( 2 * std::sqrt( s * s + t * t ), 1.f );
				pixels[( y * size + x ) * 4 + 3] = GLubyte( 255 * std::pow( 1 - std::sqrt( 1 - sine * sine ), 5.f ) );
			}
		gl().glGenTextures( 1, &g_waterFresnel );
		gl().glBindTexture( GL_TEXTURE_2D, g_waterFresnel );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		gl().glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		gl().glBindTexture( GL_TEXTURE_2D, 0 );
	}
	return g_waterFresnel;
}
// turns unit 1's sphere map on / off around the Fresnel pass's renderables; false: not that pass
static bool Water_fresnel( const OpenGLState& state, unsigned int globalstate, bool on ){
	if ( g_waterFresnel == 0 || state.m_texture1 != GLint( g_waterFresnel ) || ( state.m_state & globalstate & RENDER_TEXTURE ) == 0 )
		return false;
	if ( ( state.m_state & globalstate & RENDER_LIGHTING ) != 0 ) // on for the normals only
		on ? gl().glDisable( GL_LIGHTING ) : gl().glEnable( GL_LIGHTING );
	gl().glActiveTexture( GL_TEXTURE1 );
	if ( on ) {
		gl().glTexGeni( GL_S, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP );
		gl().glTexGeni( GL_T, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP );
		gl().glEnable( GL_TEXTURE_GEN_S );
		gl().glEnable( GL_TEXTURE_GEN_T );
		gl().glEnable( GL_TEXTURE_2D );
	}
	else {
		gl().glDisable( GL_TEXTURE_GEN_S );
		gl().glDisable( GL_TEXTURE_GEN_T );
		gl().glDisable( GL_TEXTURE_2D );
	}
	gl().glActiveTexture( GL_TEXTURE0 );
	return true;
}

void OpenGLStateBucket::render( OpenGLState& current, unsigned int globalstate, const Vector3& viewer ){
	if ( ( globalstate & m_state.m_state & RENDER_SCREEN ) != 0 ) {
		OpenGLState_apply( m_state, current, globalstate );
		debug_colour( "screen fill" );

		gl().glMatrixMode( GL_PROJECTION );
		gl().glPushMatrix();
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &g_matrix4_identity ) );

		gl().glMatrixMode( GL_MODELVIEW );
		gl().glPushMatrix();
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &g_matrix4_identity ) );

		gl().glBegin( GL_QUADS );
		gl().glVertex3f( -1, -1, 0 );
		gl().glVertex3f( 1, -1, 0 );
		gl().glVertex3f( 1, 1, 0 );
		gl().glVertex3f( -1, 1, 0 );
		gl().glEnd();

		gl().glMatrixMode( GL_PROJECTION );
		gl().glPopMatrix();

		gl().glMatrixMode( GL_MODELVIEW );
		gl().glPopMatrix();
	}
	else if ( !m_renderables.empty() ) {
		if ( g_shadowPass ) { // the sun's shadow map: opaque material surfaces (no tools but nodraw, glass, sky, water, editor models)
			const char* name = m_state.m_texShader != nullptr ? m_state.m_texShader->getName() : "";
			if ( string_equal_prefix_nocase( name, "materials/" ) )
				name += 10;
			const bool tool = string_equal_prefix_nocase( name, "tools/" ) && !string_equal_prefix_nocase( name, "tools/toolsnodraw" )
			               && !string_equal_prefix_nocase( name, "tools/toolsblack" );
			if ( m_state.m_program == nullptr && !m_state.m_editorOnly && m_state.m_sort <= OpenGLState::eSortFullbright && !tool
			  && ( m_state.m_state & ( RENDER_TEXTURE | RENDER_FILL ) ) == ( RENDER_TEXTURE | RENDER_FILL ) ) {
				OpenGLState_apply( m_state, current, globalstate );
				Renderables_flush( m_renderables, current, globalstate, viewer );
			}
			m_renderables.clear();
			return;
		}
		// the costly water (screen copy, refraction, reflection) only for selected water, in Game View or with Render Water;
		// the rest plain
		extern bool GameView_active(); // filters.cpp
		extern bool g_renderWater; // camwindow.cpp
		if ( m_state.m_program == &g_waterProgram && !GameView_active() && !g_renderWater ) {
			Renderables game, plain;
			for ( const RenderTransform& r : m_renderables )
				( r.m_playing ? game : plain ).push_back( r );
			if ( !plain.empty() ) {
				OpenGLState state = m_state;
				state.m_program = nullptr;
				OpenGLState_apply( state, current, globalstate );
				Renderables_flush( plain, current, globalstate, viewer );
			}
			if ( game.empty() ) {
				m_renderables.clear();
				return;
			}
			m_renderables.swap( game );
		}
		// Render Light: the camera's textured, shaded surfaces (no program of their own) lit by the map's lights
		if ( g_lightPreview.on && m_state.m_program == nullptr && ( globalstate & RENDER_PROGRAM ) != 0
		  && ( m_state.m_state & ( RENDER_TEXTURE | RENDER_FILL | RENDER_LIGHTING ) ) == ( RENDER_TEXTURE | RENDER_FILL | RENDER_LIGHTING )
		  && ( globalstate & RENDER_TEXTURE ) != 0 && !m_state.m_editorOnly && g_lightPreviewProgram.usable() ) {
			OpenGLState state = m_state;
			state.m_program = &g_lightPreviewProgram;
			state.m_state |= RENDER_PROGRAM;
			OpenGLState_apply( state, current, globalstate );
			Renderables_flush( m_renderables, current, globalstate, viewer );
			return;
		}
		OpenGLState_apply( m_state, current, globalstate );
		if ( current.m_program == &g_waterProgram )
			g_waterProgram.setMaterial( *m_state.m_texShader, viewer );
		const bool fresnel = Water_fresnel( m_state, globalstate, true );
		Renderables_flush( m_renderables, current, globalstate, viewer );
		if ( fresnel )
			Water_fresnel( m_state, globalstate, false );
	}
}


class OpenGLStateMap : public OpenGLStateLibrary
{
	typedef std::map<CopiedString, OpenGLState> States;
	States m_states;
public:
	~OpenGLStateMap(){
		ASSERT_MESSAGE( m_states.empty(), "OpenGLStateMap::~OpenGLStateMap: not empty" );
	}

	typedef States::iterator iterator;
	iterator begin(){
		return m_states.begin();
	}
	iterator end(){
		return m_states.end();
	}

	void getDefaultState( OpenGLState& state ) const override {
		OpenGLState_constructDefault( state );
	}

	void insert( const char* name, const OpenGLState& state ) override {
		bool inserted = m_states.insert( States::value_type( name, state ) ).second;
		ASSERT_MESSAGE( inserted, "OpenGLStateMap::insert: " << name << " already exists" );
	}
	void erase( const char* name ) override {
		std::size_t count = m_states.erase( name );
		ASSERT_MESSAGE( count == 1, "OpenGLStateMap::erase: " << name << " does not exist" );
	}

	iterator find( const char* name ){
		return m_states.find( name );
	}
};

OpenGLStateMap* g_openglStates = 0;

inline GLenum convertBlendFactor( BlendFactor factor ){
	switch ( factor )
	{
	case BLEND_ZERO:
		return GL_ZERO;
	case BLEND_ONE:
		return GL_ONE;
	case BLEND_SRC_COLOUR:
		return GL_SRC_COLOR;
	case BLEND_ONE_MINUS_SRC_COLOUR:
		return GL_ONE_MINUS_SRC_COLOR;
	case BLEND_SRC_ALPHA:
		return GL_SRC_ALPHA;
	case BLEND_ONE_MINUS_SRC_ALPHA:
		return GL_ONE_MINUS_SRC_ALPHA;
	case BLEND_DST_COLOUR:
		return GL_DST_COLOR;
	case BLEND_ONE_MINUS_DST_COLOUR:
		return GL_ONE_MINUS_DST_COLOR;
	case BLEND_DST_ALPHA:
		return GL_DST_ALPHA;
	case BLEND_ONE_MINUS_DST_ALPHA:
		return GL_ONE_MINUS_DST_ALPHA;
	case BLEND_SRC_ALPHA_SATURATE:
		return GL_SRC_ALPHA_SATURATE;
	}
	return GL_ZERO;
}

/// \todo Define special-case shaders in a data file.
void OpenGLShader::construct( const char* name ){
	struct EditorOnly { // the editor's own models and sprites (models/editor, editor/): Render Light leaves them unlit
		OpenGLShader& shader;
		const char* name;
		~EditorOnly(){
			const char* n = string_equal_prefix_nocase( name, "materials/" ) ? name + 10 : name;
			if ( string_equal_prefix_nocase( n, "models/editor/" ) || string_equal_prefix_nocase( n, "editor/" ) )
				for ( auto *bucket : shader.m_passes )
					bucket->state().m_editorOnly = true;
		}
	} editorOnly{ *this, name };
	OpenGLState& state = appendDefaultPass();
	switch ( name[0] )
	{
	case '{':	//add
		sscanf( name, "{%g %g %g}", &state.m_colour[0], &state.m_colour[1], &state.m_colour[2] );
		state.m_colour[3] = 1;
		state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_BLEND | RENDER_FILL | RENDER_COLOURWRITE /*| RENDER_DEPTHWRITE */| RENDER_LIGHTING;
		state.m_blend_src = GL_ONE;
		state.m_blend_dst = GL_ONE;
//		state.m_blend_src = GL_DST_COLOR;
//		state.m_blend_dst = GL_SRC_COLOR;
//		state.m_blend_src = GL_DST_COLOR;
//		state.m_blend_dst = GL_ONE;
		state.m_sort = OpenGLState::eSortTranslucent;
		break;

	case '(':	//fill
		sscanf( name, "(%g %g %g)", &state.m_colour[0], &state.m_colour[1], &state.m_colour[2] );
		state.m_colour[3] = 1;
		state.m_state = RENDER_FILL | RENDER_LIGHTING | RENDER_DEPTHTEST | RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
		state.m_sort = OpenGLState::eSortFullbright;
		break;

	case '[':	//blend
		sscanf( name, "[%g %g %g]", &state.m_colour[0], &state.m_colour[1], &state.m_colour[2] );
		state.m_colour[3] = 0.5f;
		state.m_state = RENDER_FILL | RENDER_LIGHTING | RENDER_DEPTHTEST | RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_BLEND;
		state.m_sort = OpenGLState::eSortTranslucent;
		break;

	case '<':	//wire
		sscanf( name, "<%g %g %g>", &state.m_colour[0], &state.m_colour[1], &state.m_colour[2] );
		state.m_colour[3] = 1;
		state.m_state = RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
		state.m_sort = OpenGLState::eSortFullbright;
		state.m_depthfunc = GL_LESS;
		state.m_linewidth = 1;
		state.m_pointsize = 1;
		break;

	case '$':
		{
			OpenGLStateMap::iterator i = g_openglStates->find( name );
			if ( i != g_openglStates->end() ) {
				state = ( *i ).second;
				break;
			}
		}
		if ( string_equal( name + 1, "TEXT" ) ) {
			state.m_state = RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_FILL | RENDER_TEXTURE | RENDER_BLEND | RENDER_TEXT;
			state.m_sort = OpenGLState::eSortText;
		}
		else if ( string_equal( name + 1, "POINT" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortControlFirst;
			state.m_pointsize = 6;
		}
		else if ( string_equal( name + 1, "DEEPPOINT" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortControlFirst;
			state.m_pointsize = 6;

			OpenGLState& hiddenLine = appendDefaultPass(); // glBeginQuery glEndQuery
			hiddenLine.m_state = RENDER_DEPTHTEST;
			hiddenLine.m_sort = OpenGLState::eSortControlFirst - 1;
			hiddenLine.m_pointsize = 6;
			hiddenLine.m_depthfunc = GL_LEQUAL;
		}
		else if ( string_equal( name + 1, "SELPOINT" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortControlFirst + 1;
			state.m_pointsize = 4;
		}
		else if ( string_equal( name + 1, "BIGPOINT" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortGUI1 + 1;
			state.m_pointsize = 6;
		}
		else if ( string_equal( name + 1, "PIVOT" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHTEST | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortGUI1;
			state.m_linewidth = 2;
			state.m_depthfunc = GL_LEQUAL;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHTEST | RENDER_LINESTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortGUI0;
			hiddenLine.m_linewidth = 2;
			hiddenLine.m_depthfunc = GL_GREATER;
		}
		else if ( string_equal( name + 1, "BLENDLINE" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_BLEND;
			state.m_sort = OpenGLState::eSortGUI0 - 1;
			state.m_linewidth = 1;
		}
		else if ( string_equal( name + 1, "LATTICE" ) ) {
			state.m_colour = Vector4( 1, 0.5, 0, 1 );
			state.m_state = RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortControlFirst;
		}
		else if ( string_equal( name + 1, "WIREFRAME" ) ) {
			state.m_state = RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortFullbright;
		}
		else if ( string_equal( name + 1, "CAM_HIGHLIGHT" ) ) {
			state.m_colour = Vector4( g_camwindow_globals.color_selbrushes3d, 0.3f );
			state.m_state = RENDER_FILL | RENDER_DEPTHTEST | RENDER_CULLFACE | RENDER_BLEND | RENDER_COLOURWRITE/* | RENDER_DEPTHWRITE*/;
			state.m_sort = OpenGLState::eSortHighlight;
			state.m_depthfunc = GL_LEQUAL;
		}
		else if ( string_equal( name + 1, "CAM_OUTLINE" ) ) {
			// thick lines of the back faces: the front faces hide them inside, past the silhouette they show
			state.m_colour = Vector4( g_camwindow_globals.color_selbrushes3d, 1 );
			state.m_state = RENDER_CULLFACE | RENDER_CULLFRONT | RENDER_DEPTHTEST | RENDER_COLOURWRITE;
			state.m_sort = OpenGLState::eSortOverlayFirst + 1;
			state.m_linewidth = 4;
			state.m_depthfunc = GL_LEQUAL;

			// first the front faces into the depth buffer only: translucent models write no depth of their own
			OpenGLState& depth = appendDefaultPass();
			depth.m_state = RENDER_FILL | RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_DEPTHWRITE;
			depth.m_sort = OpenGLState::eSortOverlayFirst;
			depth.m_depthfunc = GL_LEQUAL;
		}
		else if ( string_equal( name + 1, "CAM_OVERLAY" ) ) {
#if 0
			state.m_state = RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortOverlayFirst;
#else
			state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_OFFSETLINE;
			state.m_sort = OpenGLState::eSortOverlayFirst + 1;
			state.m_depthfunc = GL_LEQUAL;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_colour = Vector4( 0.75, 0.75, 0.75, 1 );
			hiddenLine.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_OFFSETLINE | RENDER_LINESTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortOverlayFirst;
			hiddenLine.m_depthfunc = GL_GREATER;
			hiddenLine.m_linestipple_factor = 2;
#endif
		}
		else if ( string_equal( name + 1, "CAM_WIRE" ) ) {
			state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE;// | RENDER_OFFSETLINE;
			state.m_colour = Vector4( 0.75, 0.75, 0.75, 1 );
			state.m_linewidth = 0.5;
			state.m_sort = OpenGLState::eSortOverlayFirst + 1;
			state.m_depthfunc = GL_LEQUAL;
		}
		else if ( string_equal( name + 1, "CAM_FACEWIRE" ) ) {
			state.m_colour = Vector4( g_camwindow_globals.color_selbrushes3d, 1 );
			state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_OFFSETLINE;
			state.m_sort = OpenGLState::eSortOverlayFirst + 2;
			state.m_depthfunc = GL_LEQUAL;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_colour = Vector4( g_camwindow_globals.color_selbrushes3d, 1 );
			hiddenLine.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_OFFSETLINE | RENDER_LINESTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortOverlayFirst + 1;
			hiddenLine.m_depthfunc = GL_GREATER;
			hiddenLine.m_linestipple_factor = 2;
		}
		else if ( string_equal( name + 1, "CAM_WORKZONE" ) ) {
			state.m_state = RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_BLEND | RENDER_COLOURARRAY | RENDER_OFFSETLINE | RENDER_SMOOTH;
			state.m_sort = OpenGLState::eSortOverlayFirst + 3;
			state.m_depthfunc = GL_LEQUAL;
		}
		else if ( string_equal( name + 1, "XY_OVERLAY" ) ) {
			state.m_colour = Vector4( g_xywindow_globals.color_selbrushes, 1 );
			state.m_state = RENDER_COLOURWRITE | RENDER_LINESTIPPLE;
			state.m_sort = OpenGLState::eSortOverlayFirst;
			state.m_linewidth = 2;
			state.m_linestipple_factor = 3;
		}
		else if ( string_equal( name + 1, "DEBUG_CLIPPED" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortLast;
		}
		else if ( string_equal( name + 1, "GAME_DEPTH" ) ) { // Game Renderer: the faces the game drew, their depth only
			// the colour kept by blending (the state system's start assumes colour writes are off, so no mask is set)
			state.m_state = RENDER_FILL | RENDER_DEPTHTEST | RENDER_DEPTHWRITE | RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_BLEND;
			state.m_blend_src = GL_ZERO;
			state.m_blend_dst = GL_ONE;
			state.m_sort = OpenGLState::eSortFirst;
		}
		else if ( string_equal( name + 1, "POINTFILE" ) ) {
			state.m_colour = Vector4( 1, 0, 0, 1 );
			state.m_state = RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortFullbright;
			state.m_linewidth = 4;
		}
#if 0
		else if ( string_equal( name + 1, "LIGHT_SPHERE" ) ) {
			state.m_colour = Vector4( .15f * .95f, .15f * .95f, .15f * .95f, 1 );
			state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_BLEND | RENDER_FILL | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_blend_src = GL_ONE;
			state.m_blend_dst = GL_ONE;
			state.m_sort = OpenGLState::eSortTranslucent;
		}
		else if ( string_equal( name + 1, "Q3MAP2_LIGHT_SPHERE" ) ) {
			state.m_colour = Vector4( .05f, .05f, .05f, 1 );
			state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_BLEND | RENDER_FILL;
			state.m_blend_src = GL_ONE;
			state.m_blend_dst = GL_ONE;
			state.m_sort = OpenGLState::eSortTranslucent;
		}
#endif // 0
		else if ( string_equal( name + 1, "PLANE_WIRE_OVERLAY" ) ) {
			state.m_colour = Vector4( 1, 1, 0, 1 );
			state.m_state = RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST | RENDER_OFFSETLINE;
			state.m_sort = OpenGLState::eSortGUI1;
			state.m_depthfunc = GL_LEQUAL;
			state.m_linewidth = 2;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_colour = state.m_colour;
			hiddenLine.m_state = RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST | RENDER_LINESTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortGUI0;
			hiddenLine.m_depthfunc = GL_GREATER;
			hiddenLine.m_linestipple_factor = 2;
		}
		else if ( string_equal( name + 1, "WIRE_OVERLAY" ) ) {
#if 0
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST;
			state.m_sort = OpenGLState::eSortOverlayFirst;
#else
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST;
			state.m_sort = OpenGLState::eSortGUI1;
			state.m_depthfunc = GL_LEQUAL;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST | RENDER_LINESTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortGUI0;
			hiddenLine.m_depthfunc = GL_GREATER;
#endif
		}
		else if ( string_equal( name + 1, "FLATSHADE_OVERLAY" ) ) {
			state.m_state = RENDER_CULLFACE | RENDER_LIGHTING | RENDER_SMOOTH | RENDER_SCALED | RENDER_COLOURARRAY | RENDER_FILL | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST | RENDER_OVERRIDE;
			state.m_sort = OpenGLState::eSortGUI1;
			state.m_depthfunc = GL_LEQUAL;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_state = RENDER_CULLFACE | RENDER_LIGHTING | RENDER_SMOOTH | RENDER_SCALED | RENDER_COLOURARRAY | RENDER_FILL | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST | RENDER_OVERRIDE | RENDER_POLYGONSTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortGUI0;
			hiddenLine.m_depthfunc = GL_GREATER;
		}
		else if ( string_equal( name + 1, "CLIPPER_OVERLAY" ) ) {
			state.m_colour = Vector4( g_xywindow_globals.color_clipper, 1 );
			state.m_state = RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_FILL | RENDER_POLYGONSTIPPLE;
			state.m_sort = OpenGLState::eSortOverlayFirst;
		}
		else if ( string_equal( name + 1, "OVERBRIGHT" ) ) {
			const float lightScale = 2;
			state.m_colour = Vector4( Vector3( lightScale * 0.5f ), 0.5 );
			state.m_state = RENDER_FILL | RENDER_BLEND | RENDER_COLOURWRITE | RENDER_SCREEN;
			state.m_sort = OpenGLState::eSortOverbrighten;
			state.m_blend_src = GL_DST_COLOR;
			state.m_blend_dst = GL_SRC_COLOR;
		}
		else
		{
			// default to something recognisable.. =)
			ERROR_MESSAGE( "hardcoded renderstate not found" );
			state.m_colour = Vector4( 1, 0, 1, 1 );
			state.m_state = RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortFirst;
		}
		break;
	default:
		// construction from IShader
		m_shader = QERApp_Shader_ForName( name );

		if ( g_ShaderCache->lightingEnabled() && m_shader->getBump() != 0 && m_shader->getBump()->texture_number != 0 ) { // is a bump shader
			state.m_state = RENDER_FILL | RENDER_CULLFACE | RENDER_TEXTURE | RENDER_DEPTHTEST | RENDER_DEPTHWRITE | RENDER_COLOURWRITE | RENDER_PROGRAM;
			state.m_colour = Vector4( 0, 0, 0, 1 );
			state.m_sort = OpenGLState::eSortOpaque;

			state.m_program = &g_depthFillGLSL;

			OpenGLState& bumpPass = appendDefaultPass();
			bumpPass.m_texture = m_shader->getDiffuse()->texture_number;
			bumpPass.m_texture1 = m_shader->getBump()->texture_number;
			bumpPass.m_texture2 = m_shader->getSpecular()->texture_number;

			bumpPass.m_state = RENDER_BLEND | RENDER_FILL | RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_SMOOTH | RENDER_BUMP | RENDER_PROGRAM | RENDER_LIGHTING;

			bumpPass.m_program = &g_bumpGLSL;

			bumpPass.m_depthfunc = GL_LEQUAL;
			bumpPass.m_sort = OpenGLState::eSortMultiFirst;
			bumpPass.m_blend_src = GL_ONE;
			bumpPass.m_blend_dst = GL_ONE;
		}
		else if( m_shader->getSkyBox() != nullptr && m_shader->getSkyBox()->texture_number != 0 )
		{
			state.m_texture = m_shader->getTexture()->texture_number;
			state.m_textureSkyBox = m_shader->getSkyBox()->texture_number;

			state.m_state = RENDER_FILL | RENDER_CULLFACE | RENDER_TEXTURE | RENDER_DEPTHTEST | RENDER_DEPTHWRITE | RENDER_COLOURWRITE | RENDER_PROGRAM;
			state.m_colour = Vector4( m_shader->getTexture()->color, 1 );
			state.m_sort = OpenGLState::eSortFullbright;

			state.m_program = &g_skyboxGLSL;
		}
		else
		{
			state.m_texture = m_shader->getTexture()->texture_number;

			state.m_state = RENDER_FILL | RENDER_TEXTURE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_LIGHTING | RENDER_SMOOTH;
			if ( ( m_shader->getFlags() & QER_CULL ) != 0 ) {
				if ( m_shader->getCull() == IShader::eCullBack ) {
					state.m_state |= RENDER_CULLFACE;
				}
			}
			else
			{
				state.m_state |= RENDER_CULLFACE;
			}
			if ( ( m_shader->getFlags() & QER_ALPHATEST ) != 0 ) {
				state.m_state |= RENDER_ALPHATEST;
				IShader::EAlphaFunc alphafunc;
				m_shader->getAlphaFunc( &alphafunc, &state.m_alpharef );
				switch ( alphafunc )
				{
				case IShader::eAlways:
					state.m_alphafunc = GL_ALWAYS;
					break;
				case IShader::eEqual:
					state.m_alphafunc = GL_EQUAL;
					break;
				case IShader::eLess:
					state.m_alphafunc = GL_LESS;
					break;
				case IShader::eGreater:
					state.m_alphafunc = GL_GREATER;
					break;
				case IShader::eLEqual:
					state.m_alphafunc = GL_LEQUAL;
					break;
				case IShader::eGEqual:
					state.m_alphafunc = GL_GEQUAL;
					break;
				}
			}
			state.m_colour = Vector4( m_shader->getTexture()->color, 1 );
			m_shader->getTint( vector3_to_array( state.m_tint ) );
			{
				float m[16];
				bool animated;
				if ( m_shader->getTexMatrix( 0, m, animated ) || m_shader->getFrame( 0 ) != nullptr )
					state.m_texShader = m_shader;
			}
			if ( string_equal( m_shader->getMaterialInfo( "$selfillum" ), "1" ) ) { // glows where the base alpha (or $selfillummask) is: unshaded texture over the lit face, by its alpha
				if ( ( m_shader->getFlags() & ( QER_TRANS | QER_ALPHATEST ) ) != 0 )
					state.m_state &= ~RENDER_LIGHTING; // the alpha is see-through here: the whole face glows
				else {
					// ponytail: an AnimatedTexture base glows by its frames' own alpha, the mask goes with frame 0 only
					OpenGLState& pass = appendDefaultPass();
					qtexture_t* masked = m_shader->getSelfIllum();
					pass.m_texture = masked != nullptr && masked->texture_number != 0 ? masked->texture_number : state.m_texture;
					pass.m_state = RENDER_FILL | RENDER_TEXTURE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_BLEND | ( state.m_state & RENDER_CULLFACE );
					pass.m_colour = Vector4( 1, 1, 1, 1 );
					pass.m_sort = OpenGLState::eSortTranslucent;
					pass.m_depthfunc = GL_LEQUAL;
					pass.m_blend_src = GL_SRC_ALPHA;
					pass.m_blend_dst = GL_ONE_MINUS_SRC_ALPHA;
					pass.m_texShader = state.m_texShader;
				}
			}
			float detailScale[2];
			if ( ( m_shader->getFlags() & QER_TRANS ) == 0 )
				if ( qtexture_t* detail = m_shader->getDetail( detailScale ); detail != nullptr && detail->texture_number != 0 ) {
					OpenGLState& pass = appendDefaultPass(); // modulate 2x over the drawn base: mid grey changes nothing
					pass.m_texture = detail->texture_number;
					pass.m_state = RENDER_FILL | RENDER_TEXTURE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_BLEND | ( state.m_state & RENDER_CULLFACE );
					const char* factorText = m_shader->getMaterialInfo( "$detailblendfactor" );
					const float factor = std::clamp( string_empty( factorText ) ? 1.f : float( atof( factorText ) ), 0.f, 1.f );
					// the texture env blends the detail with the pass's colour (see OpenGLState_apply): Cf (1 - d) + (1 - Cf) d
					pass.m_colour = Vector4( 0.5f * ( 1 - factor ), 0.5f * ( 1 - factor ), 0.5f * ( 1 - factor ), 1 );
					pass.m_sort = OpenGLState::eSortTranslucent; // after every opaque base
					pass.m_depthfunc = GL_LEQUAL;
					pass.m_blend_src = GL_DST_COLOR;
					pass.m_blend_dst = GL_SRC_COLOR;
					switch ( atoi( m_shader->getMaterialInfo( "$detailblendmode" ) ) ) { // see the VMT loader for 4, 6, 7, 9-11
					case 1: // base + detail * factor
					case 5: // the same after lighting, as this pass is
					case 6:
						pass.m_colour = Vector4( 1, 1, 1, 1 ); // Cf 1: plain modulate
						pass.m_tint = Vector3( factor, factor, factor );
						pass.m_blend_src = GL_ONE;
						pass.m_blend_dst = GL_ONE;
						break;
					case 2: // detail over the base by factor * its alpha
					case 3: // fade to the detail by factor
						pass.m_colour = Vector4( 1, 1, 1, factor );
						pass.m_blend_src = GL_SRC_ALPHA;
						pass.m_blend_dst = GL_ONE_MINUS_SRC_ALPHA;
						break;
					case 8: // base * lerp( 1, detail, factor )
						pass.m_colour = Vector4( 1 - factor, 1 - factor, 1 - factor, 1 );
						pass.m_blend_src = GL_DST_COLOR;
						pass.m_blend_dst = GL_ZERO;
						break;
					}
					if ( pass.m_blend_src == GL_DST_COLOR ) // the texture env's Cf: a textured state's glColor is its m_tint (OpenGLState_apply), not m_colour
						pass.m_tint = Vector3( pass.m_colour[0], pass.m_colour[1], pass.m_colour[2] );
					pass.m_texShader = m_shader;
					pass.m_texDetail = true;
				}

			if ( ( m_shader->getFlags() & QER_TRANS ) != 0 ) {
				state.m_state |= RENDER_BLEND;
				state.m_colour[3] = m_shader->getTrans();
				state.m_sort = OpenGLState::eSortTranslucent;
				BlendFunc blendFunc = m_shader->getBlendFunc();
				state.m_blend_src = convertBlendFactor( blendFunc.m_src );
				state.m_blend_dst = convertBlendFactor( blendFunc.m_dst );
				state.m_depthfunc = GL_LEQUAL;
				if ( state.m_blend_src == GL_DST_COLOR && state.m_blend_dst == GL_SRC_COLOR )
					state.m_state &= ~RENDER_LIGHTING; // modulate 2x: unlit 50% grey must leave what's under it alone
				// Source water, unlit (its ripples carry their light): its fog colour, then toward its reflection colour
				// by a Fresnel term (Water_fresnel); the same ripples and texture, so it sorts right after the water. With
				// a $refracttexture and GLSL, WaterProgram draws all that per pixel instead, refraction and sky included
				Vector3 reflection;
				if ( string_equal( m_shader->getMaterialInfo( "shader" ), "water" )
				  && std::sscanf( m_shader->getMaterialInfo( "reflection" ), "%f %f %f", &reflection[0], &reflection[1], &reflection[2] ) == 3 ) {
					state.m_state &= ~RENDER_LIGHTING;
					qtexture_t* normal = m_shader->getNormalMap();
					if ( !string_empty( m_shader->getMaterialInfo( "refraction" ) ) && normal != nullptr && normal->texture_number != 0 && g_waterProgram.usable() ) {
						// per pixel (WaterProgram), its normal map on unit 1; its material for the program's setMaterial
						state.m_texture1 = normal->texture_number;
						state.m_state |= RENDER_PROGRAM;
						state.m_program = &g_waterProgram;
						state.m_texShader = m_shader;
					}
					else {
						OpenGLState& pass = appendDefaultPass();
						pass.m_texture = state.m_texture;
						pass.m_texture1 = Water_fresnelTexture();
						pass.m_texShader = state.m_texShader;
						pass.m_tint = reflection;
						pass.m_colour = Vector4( 1, 1, 1, 1 );
						// lit for the faces' normals, which the sphere map needs: Water_fresnel turns the light itself off
						pass.m_state = RENDER_FILL | RENDER_TEXTURE | RENDER_LIGHTING | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_BLEND | ( state.m_state & RENDER_CULLFACE );
						pass.m_sort = OpenGLState::eSortTranslucent;
						pass.m_depthfunc = GL_LEQUAL;
						pass.m_blend_src = GL_SRC_ALPHA;
						pass.m_blend_dst = GL_ONE_MINUS_SRC_ALPHA;
					}
				}
//				if ( state.m_blend_src == GL_SRC_ALPHA || state.m_blend_dst == GL_SRC_ALPHA ) {
//					state.m_state |= RENDER_DEPTHWRITE;
//				}
			}
			else
			{
				state.m_state |= RENDER_DEPTHWRITE;
				state.m_sort = OpenGLState::eSortFullbright;
			}
		}
	}
}


#include "modulesystem/singletonmodule.h"
#include "modulesystem/moduleregistry.h"

class OpenGLStateLibraryAPI
{
	OpenGLStateMap m_stateMap;
public:
	typedef OpenGLStateLibrary Type;
	STRING_CONSTANT( Name, "*" );

	OpenGLStateLibraryAPI(){
		g_openglStates = &m_stateMap;
	}
	~OpenGLStateLibraryAPI(){
		g_openglStates = 0;
	}
	OpenGLStateLibrary* getTable(){
		return &m_stateMap;
	}
};

typedef SingletonModule<OpenGLStateLibraryAPI> OpenGLStateLibraryModule;
typedef Static<OpenGLStateLibraryModule> StaticOpenGLStateLibraryModule;
StaticRegisterModule staticRegisterOpenGLStateLibrary( StaticOpenGLStateLibraryModule::instance() );

class ShaderCacheDependencies : public GlobalShadersModuleRef, public GlobalTexturesModuleRef, public GlobalOpenGLStateLibraryModuleRef
{
public:
	ShaderCacheDependencies() :
		GlobalShadersModuleRef( GlobalRadiant().getRequiredGameDescriptionKeyValue( "shaders" ) ){
	}
};

class ShaderCacheAPI
{
	ShaderCache* m_shaderCache;
public:
	typedef ShaderCache Type;
	STRING_CONSTANT( Name, "*" );

	ShaderCacheAPI(){
		ShaderCache_Construct();

		m_shaderCache = GetShaderCache();
	}
	~ShaderCacheAPI(){
		ShaderCache_Destroy();
	}
	ShaderCache* getTable(){
		return m_shaderCache;
	}
};

typedef SingletonModule<ShaderCacheAPI, ShaderCacheDependencies> ShaderCacheModule;
typedef Static<ShaderCacheModule> StaticShaderCacheModule;
StaticRegisterModule staticRegisterShaderCache( StaticShaderCacheModule::instance() );
