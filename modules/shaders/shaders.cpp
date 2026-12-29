/*
   Copyright (c) 2001, Loki software, inc.
   All rights reserved.

   Redistribution and use in source and binary forms, with or without modification,
   are permitted provided that the following conditions are met:

   Redistributions of source code must retain the above copyright notice, this list
   of conditions and the following disclaimer.

   Redistributions in binary form must reproduce the above copyright notice, this
   list of conditions and the following disclaimer in the documentation and/or
   other materials provided with the distribution.

   Neither the name of Loki software nor the names of its contributors may be used
   to endorse or promote products derived from this software without specific prior
   written permission.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS''
   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
   DISCLAIMED. IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE FOR ANY
   DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
   (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
   LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
   ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
   (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
   SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

//
// Shaders Manager Plugin
//
// Leonardo Zide (leo@lokigames.com)
//

#include "shaders.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <array>
#include <list>
#include <format>
#include <optional>
#include <sstream>
#include <cstring>
#include <algorithm>
#include <span>
#include <cstdio>

#include "ifilesystem.h"
#include "ishaders.h"
#include "iscriplib.h"
#include "itextures.h"
#include "qerplugin.h"
#include "irender.h"

#include "debugging/debugging.h"
#include "string/pooledstring.h"
#include "math/vector.h"
#include "generic/callback.h"
#include "generic/referencecounted.h"
#include "stream/memstream.h"
#include "stream/stringstream.h"
#include "stream/textfilestream.h"
#include "os/path.h"
#include "os/dir.h"
#include "os/file.h"
#include "stringio.h"
#include "shaderlib.h"
#include "texturelib.h"
#include "commandlib.h"
#include "moduleobservers.h"
#include "archivelib.h"
#include "imagelib.h"

#include <kvpp/kvpp.h>
#include <vtfpp/vtfpp.h>
#include "math/pi.h"
#include <chrono>

const char* g_shadersExtension = "";
const char* g_shadersDirectory = "";
bool g_enableDefaultShaders = true;
ShaderLanguage g_shaderLanguage = SHADERLANGUAGE_QUAKE3;
bool g_useShaderList = true;
_QERPlugImageTable* g_bitmapModule = 0;
const char* g_texturePrefix = "";

void ActiveShaders_IteratorBegin();
bool ActiveShaders_IteratorAtEnd();
IShader *ActiveShaders_IteratorCurrent();
void ActiveShaders_IteratorIncrement();
Callback<void()> g_ActiveShadersChangedNotify;

void FreeShaders();
void LoadShaderFile( const char *filename );

/*!
   NOTE TTimo: there is an important distinction between SHADER_NOT_FOUND and SHADER_NOTEX:
   SHADER_NOT_FOUND means we didn't find the raw texture or the shader for this
   SHADER_NOTEX means we recognize this as a shader script, but we are missing the texture to represent it
   this was in the initial design of the shader code since early GtkRadiant alpha, and got sort of foxed in 1.2 and put back in
 */

Image* loadBitmap( void* environment, const char* name ){
	DirectoryArchiveFile file( name, name );
	if ( !file.failed() ) {
		return g_bitmapModule->loadImage( file );
	}
	return 0;
}

inline byte* getPixel( byte* pixels, int width, int height, int x, int y ){
	return pixels + ( ( ( ( ( y + height ) % height ) * width ) + ( ( x + width ) % width ) ) * 4 );
}

class KernelElement
{
public:
	int x, y;
	float w;
};

Image& convertHeightmapToNormalmap( Image& heightmap, float scale ){
	int w = heightmap.getWidth();
	int h = heightmap.getHeight();

	Image& normalmap = *( new RGBAImage( heightmap.getWidth(), heightmap.getHeight() ) );

	byte* in = heightmap.getRGBAPixels();
	byte* out = normalmap.getRGBAPixels();

#if 1
	// no filtering
	const int kernelSize = 2;
	KernelElement kernel_du[kernelSize] = {
		{-1, 0,-0.5f },
		{ 1, 0, 0.5f }
	};
	KernelElement kernel_dv[kernelSize] = {
		{ 0, 1, 0.5f },
		{ 0,-1,-0.5f }
	};
#else
	// 3x3 Prewitt
	const int kernelSize = 6;
	KernelElement kernel_du[kernelSize] = {
		{-1, 1,-1 },
		{-1, 0,-1 },
		{-1,-1,-1 },
		{ 1, 1, 1 },
		{ 1, 0, 1 },
		{ 1,-1, 1 }
	};
	KernelElement kernel_dv[kernelSize] = {
		{-1, 1, 1 },
		{ 0, 1, 1 },
		{ 1, 1, 1 },
		{-1,-1,-1 },
		{ 0,-1,-1 },
		{ 1,-1,-1 }
	};
#endif

	int x, y = 0;
	while ( y < h )
	{
		x = 0;
		while ( x < w )
		{
			float du = 0;
			for ( KernelElement* i = kernel_du; i != kernel_du + kernelSize; ++i )
			{
				du += ( getPixel( in, w, h, x + ( *i ).x, y + ( *i ).y )[0] / 255.0 ) * ( *i ).w;
			}
			float dv = 0;
			for ( KernelElement* i = kernel_dv; i != kernel_dv + kernelSize; ++i )
			{
				dv += ( getPixel( in, w, h, x + ( *i ).x, y + ( *i ).y )[0] / 255.0 ) * ( *i ).w;
			}

			float nx = -du * scale;
			float ny = -dv * scale;
			float nz = 1;

			// Normalize
			float norm = 1.0 / sqrt( nx * nx + ny * ny + nz * nz );
			out[0] = float_to_integer( ( ( nx * norm ) + 1 ) * 127.5 );
			out[1] = float_to_integer( ( ( ny * norm ) + 1 ) * 127.5 );
			out[2] = float_to_integer( ( ( nz * norm ) + 1 ) * 127.5 );
			out[3] = 255;

			x++;
			out += 4;
		}

		y++;
	}

	return normalmap;
}

Image* loadHeightmap( void* environment, const char* name ){
	Image* heightmap = GlobalTexturesCache().loadImage( name );
	if ( heightmap != 0 ) {
		Image& normalmap = convertHeightmapToNormalmap( *heightmap, *reinterpret_cast<float*>( environment ) );
		heightmap->release();
		return &normalmap;
	}
	return 0;
}


Image* loadSpecial( void* environment, const char* name ){
	if ( *name == '_' ) { // special image
		Image* image = loadBitmap( environment, StringStream( GlobalRadiant().getAppPath(), "bitmaps/", name + 1, ".png" ) );
		if ( image != 0 ) {
			return image;
		}
	}
	return GlobalTexturesCache().loadImage( name );
}

class ShaderPoolContext
{
};
typedef Static<StringPool, ShaderPoolContext> ShaderPool;
typedef PooledString<ShaderPool> ShaderString;
typedef ShaderString ShaderVariable;
typedef ShaderString ShaderValue;
typedef CopiedString TextureExpression;
static CopiedString g_sourceSky; // the map's skyname, for tools/toolsskybox

// clean a texture name to the qtexture_t name format we use internally
// NOTE: case sensitivity: the engine is case sensitive. we store the shader name with case information and save with case
// information as well. but we assume there won't be any case conflict and so when doing lookups based on shader name,
// we compare as case insensitive. That is Radiant is case insensitive, but knows that the engine is case sensitive.
//++timo FIXME: we need to put code somewhere to detect when two shaders that are case insensitive equal are present
template<typename StringType>
void parseTextureName( StringType& name, const char* token ){
	name = StringStream<64>( PathCleaned( PathExtensionless( token ) ) ).c_str(); // remove extension
}

bool Tokeniser_parseTextureName( Tokeniser& tokeniser, TextureExpression& name ){
	const char* token = tokeniser.getToken();
	if ( token == 0 ) {
		Tokeniser_unexpectedError( tokeniser, token, "#texture-name" );
		return false;
	}
	parseTextureName( name, token );
	return true;
}

bool Tokeniser_parseShaderName( Tokeniser& tokeniser, CopiedString& name ){
	const char* token = tokeniser.getToken();
	if ( token == 0 ) {
		Tokeniser_unexpectedError( tokeniser, token, "#shader-name" );
		return false;
	}
	parseTextureName( name, token );
	return true;
}

bool Tokeniser_parseString( Tokeniser& tokeniser, ShaderString& string ){
	const char* token = tokeniser.getToken();
	if ( token == 0 ) {
		Tokeniser_unexpectedError( tokeniser, token, "#string" );
		return false;
	}
	string = token;
	return true;
}



typedef std::list<ShaderVariable> ShaderParameters;
typedef std::list<ShaderVariable> ShaderArguments;

typedef std::pair<ShaderVariable, ShaderVariable> BlendFuncExpression;

class ShaderTemplate
{
	std::size_t m_refcount;
	CopiedString m_Name;
	CopiedString m_hotSpotDefName;
public:

	ShaderParameters m_params;

	TextureExpression m_textureName;
	TextureExpression m_skyBox;
	TextureExpression m_diffuse;
	TextureExpression m_bump;
	ShaderValue m_heightmapScale;
	TextureExpression m_specular;
	TextureExpression m_lightFalloffImage;

	int m_nFlags;
	float m_fTrans;
	float m_tint[3] = { 1, 1, 1 }; // Source water: its $fogcolor
	float m_baseTint[3] = { 1, 1, 1 }; // m_tint before $color / $color2: what proxies driving those multiply
	float m_decalScale = 1;
	enum { eBlendAlpha, eBlendAdd, eBlendAddAlpha, eBlendModulate2x } m_vmtBlend = eBlendAlpha; // with QER_TRANS: $additive (+$translucent), DecalModulate
	float m_subrect[4] = { 0, 0, 0, 0 }; // Subrect $Pos, $Size; width 0 when not one
	CopiedString m_blendLayers[4]; // $basetexture..$basetexture4 of a Source blend material, when it has $basetexture2
	float m_blendLum[4][5] = { { 0, 1, 0, 1, 1 }, { 0, 1, 0, 1, 1 }, { 0, 1, 0, 1, 1 }, { 0, 1, 0, 1, 1 } }; // see getBlendLuminance
	float m_blendScales[4][2] = { { 1, 1 }, { 1, 1 }, { 1, 1 }, { 1, 1 } };
	bool m_multiBlend = false;
	// Source: $basetexturetransform (2x3, u' = m0 u + m2 v + m4), a TextureScroll proxy on it, AnimatedTexture's frame rate,
	// $detail; the VMT facts getMaterialInfo answers
	float m_texTransform[6] = { 1, 0, 0, 1, 0, 0 };
	bool m_hasTexTransform = false;
	float m_scroll[3] = { 0, 0, 0 }; // rate, angle (degrees), scale; rate 0: no scroll
	float m_frameRate = 0;
	bool m_waterShade = false; // Source water: its $normalmap drawn as lit ripples (animated, scrolled), not as the purple map
	// a proxy chain ending in TextureTransform on $basetexturetransform (LinearRamp, Sine, Add... into $translate, $angle)
	// and / or in $color, $color2, $alpha
	struct Proxy { std::string type, result; std::map<std::string, std::string> params; };
	std::vector<Proxy> m_proxies;
	bool m_proxyTransform = false, m_proxyColour = false;
	std::map<std::string, std::array<float, 4>> m_vars; // the material's $variables, as written ({} colours as 0-1)
	CopiedString m_selfIllumMask; // $selfillummask
	CopiedString m_detail;
	float m_detailScale[2] = { 4, 4 };
	int m_detailBake = 0; // $detailblendmode 4 or 9: m_detail baked into the base texture (loadVtfDetailBlend), no detail pass
	float m_detailBlendFactor = 1;
	std::map<std::string, std::string> m_info;

// alphafunc stuff
	IShader::EAlphaFunc m_AlphaFunc;
	float m_AlphaRef;
// cull stuff
	IShader::ECull m_Cull;

	ShaderTemplate() :
		m_refcount( 0 ){
		m_nFlags = 0;
		m_fTrans = 1;
	}

	void IncRef(){
		++m_refcount;
	}
	void DecRef(){
		ASSERT_MESSAGE( m_refcount != 0, "shader reference-count going below zero" );
		if ( --m_refcount == 0 ) {
			delete this;
		}
	}

	std::size_t refcount(){
		return m_refcount;
	}
	void assignKeepingRefcount( const ShaderTemplate& other ){ // the shaders using this one see the other's values
		const std::size_t refcount = m_refcount;
		*this = other;
		m_refcount = refcount;
	}

	const char* getName() const {
		return m_Name.c_str();
	}
	void setName( const char* name ){
		m_Name = name;
	}

	const char* getHotSpotDefName() const {
		return m_hotSpotDefName.c_str();
	}
	void setHotSpotDefName( const char* name ){
		m_hotSpotDefName = name;
	}
// -----------------------------------------

	bool parseDoom3( Tokeniser& tokeniser );
	bool parseQuake3( Tokeniser& tokeniser );
	bool parseTemplate( Tokeniser& tokeniser );


	void CreateDefault( const char *name ){
		if ( g_enableDefaultShaders ) {
			m_textureName = name;
		}
		else
		{
			m_textureName = "";
		}
		setName( name );
	}


	class MapLayerTemplate
	{
		TextureExpression m_texture;
		BlendFuncExpression m_blendFunc;
		bool m_clampToBorder;
		ShaderValue m_alphaTest;
	public:
		MapLayerTemplate( const TextureExpression& texture, const BlendFuncExpression& blendFunc, bool clampToBorder, const ShaderValue& alphaTest ) :
			m_texture( texture ),
			m_blendFunc( blendFunc ),
			m_clampToBorder( false ),
			m_alphaTest( alphaTest ){
		}
		const TextureExpression& texture() const {
			return m_texture;
		}
		const BlendFuncExpression& blendFunc() const {
			return m_blendFunc;
		}
		bool clampToBorder() const {
			return m_clampToBorder;
		}
		const ShaderValue& alphaTest() const {
			return m_alphaTest;
		}
	};
	typedef std::vector<MapLayerTemplate> MapLayers;
	MapLayers m_layers;
};


bool Doom3Shader_parseHeightmap( Tokeniser& tokeniser, TextureExpression& bump, ShaderValue& heightmapScale ){
	RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, "(" ) );
	RETURN_FALSE_IF_FAIL( Tokeniser_parseTextureName( tokeniser, bump ) );
	RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, "," ) );
	RETURN_FALSE_IF_FAIL( Tokeniser_parseString( tokeniser, heightmapScale ) );
	RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, ")" ) );
	return true;
}

bool Doom3Shader_parseAddnormals( Tokeniser& tokeniser, TextureExpression& bump ){
	RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, "(" ) );
	RETURN_FALSE_IF_FAIL( Tokeniser_parseTextureName( tokeniser, bump ) );
	RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, "," ) );
	RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, "heightmap" ) );
	TextureExpression heightmapName;
	ShaderValue heightmapScale;
	RETURN_FALSE_IF_FAIL( Doom3Shader_parseHeightmap( tokeniser, heightmapName, heightmapScale ) );
	RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, ")" ) );
	return true;
}

bool Doom3Shader_parseBumpmap( Tokeniser& tokeniser, TextureExpression& bump, ShaderValue& heightmapScale ){
	const char* token = tokeniser.getToken();
	if ( token == 0 ) {
		Tokeniser_unexpectedError( tokeniser, token, "#bumpmap" );
		return false;
	}
	if ( string_equal( token, "heightmap" ) ) {
		RETURN_FALSE_IF_FAIL( Doom3Shader_parseHeightmap( tokeniser, bump, heightmapScale ) );
	}
	else if ( string_equal( token, "addnormals" ) ) {
		RETURN_FALSE_IF_FAIL( Doom3Shader_parseAddnormals( tokeniser, bump ) );
	}
	else
	{
		parseTextureName( bump, token );
	}
	return true;
}

enum LayerTypeId
{
	LAYER_NONE,
	LAYER_BLEND,
	LAYER_DIFFUSEMAP,
	LAYER_BUMPMAP,
	LAYER_SPECULARMAP
};

class LayerTemplate
{
public:
	LayerTypeId m_type;
	TextureExpression m_texture;
	BlendFuncExpression m_blendFunc;
	bool m_clampToBorder;
	ShaderValue m_alphaTest;
	ShaderValue m_heightmapScale;

	LayerTemplate() : m_type( LAYER_NONE ), m_blendFunc( "GL_ONE", "GL_ZERO" ), m_clampToBorder( false ), m_alphaTest( "-1" ), m_heightmapScale( "0" ){
	}
};

bool parseShaderParameters( Tokeniser& tokeniser, ShaderParameters& params ){
	Tokeniser_parseToken( tokeniser, "(" );
	for (;; )
	{
		const char* param = tokeniser.getToken();
		if ( string_equal( param, ")" ) ) {
			break;
		}
		params.push_back( param );
		const char* comma = tokeniser.getToken();
		if ( string_equal( comma, ")" ) ) {
			break;
		}
		if ( !string_equal( comma, "," ) ) {
			Tokeniser_unexpectedError( tokeniser, comma, "," );
			return false;
		}
	}
	return true;
}

bool ShaderTemplate::parseTemplate( Tokeniser& tokeniser ){
	m_Name = tokeniser.getToken();
	if ( !parseShaderParameters( tokeniser, m_params ) ) {
		globalErrorStream() << "shader template: " << Quoted( m_Name ) << ": parameter parse failed\n";
		return false;
	}

	return parseDoom3( tokeniser );
}

bool ShaderTemplate::parseDoom3( Tokeniser& tokeniser ){
	LayerTemplate currentLayer;
	bool isFog = false;

	// we need to read until we hit a balanced }
	int depth = 0;
	for (;; )
	{
		tokeniser.nextLine();
		const char* token = tokeniser.getToken();

		if ( token == 0 ) {
			return false;
		}

		if ( string_equal( token, "{" ) ) {
			++depth;
			continue;
		}
		else if ( string_equal( token, "}" ) ) {
			--depth;
			if ( depth < 0 ) { // error
				return false;
			}
			if ( depth == 0 ) { // end of shader
				break;
			}
			if ( depth == 1 ) { // end of layer
				if ( currentLayer.m_type == LAYER_DIFFUSEMAP ) {
					m_diffuse = currentLayer.m_texture;
				}
				else if ( currentLayer.m_type == LAYER_BUMPMAP ) {
					m_bump = currentLayer.m_texture;
				}
				else if ( currentLayer.m_type == LAYER_SPECULARMAP ) {
					m_specular = currentLayer.m_texture;
				}
				else if ( !currentLayer.m_texture.empty() ) {
					m_layers.push_back( MapLayerTemplate(
					                        currentLayer.m_texture.c_str(),
					                        currentLayer.m_blendFunc,
					                        currentLayer.m_clampToBorder,
					                        currentLayer.m_alphaTest
					                    ) );
				}
				currentLayer.m_type = LAYER_NONE;
				currentLayer.m_texture = "";
			}
			continue;
		}

		if ( depth == 2 ) { // in layer
			if ( string_equal_nocase( token, "blend" ) ) {
				const char* blend = tokeniser.getToken();

				if ( blend == 0 ) {
					Tokeniser_unexpectedError( tokeniser, blend, "#blend" );
					return false;
				}

				if ( string_equal_nocase( blend, "diffusemap" ) ) {
					currentLayer.m_type = LAYER_DIFFUSEMAP;
				}
				else if ( string_equal_nocase( blend, "bumpmap" ) ) {
					currentLayer.m_type = LAYER_BUMPMAP;
				}
				else if ( string_equal_nocase( blend, "specularmap" ) ) {
					currentLayer.m_type = LAYER_SPECULARMAP;
				}
				else
				{
					currentLayer.m_blendFunc.first = blend;

					const char* comma = tokeniser.getToken();

					if ( comma == 0 ) {
						Tokeniser_unexpectedError( tokeniser, comma, "#comma" );
						return false;
					}

					if ( string_equal( comma, "," ) ) {
						RETURN_FALSE_IF_FAIL( Tokeniser_parseString( tokeniser, currentLayer.m_blendFunc.second ) );
					}
					else
					{
						currentLayer.m_blendFunc.second = "";
						tokeniser.ungetToken();
					}
				}
			}
			else if ( string_equal_nocase( token, "map" ) ) {
				if ( currentLayer.m_type == LAYER_BUMPMAP ) {
					RETURN_FALSE_IF_FAIL( Doom3Shader_parseBumpmap( tokeniser, currentLayer.m_texture, currentLayer.m_heightmapScale ) );
				}
				else
				{
					const char* map = tokeniser.getToken();

					if ( map == 0 ) {
						Tokeniser_unexpectedError( tokeniser, map, "#map" );
						return false;
					}

					if ( string_equal( map, "makealpha" ) ) {
						RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, "(" ) );
						const char* texture = tokeniser.getToken();
						if ( texture == 0 ) {
							Tokeniser_unexpectedError( tokeniser, texture, "#texture" );
							return false;
						}
						currentLayer.m_texture = texture;
						RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, ")" ) );
					}
					else
					{
						parseTextureName( currentLayer.m_texture, map );
					}
				}
			}
			else if ( string_equal_nocase( token, "zeroclamp" ) ) {
				currentLayer.m_clampToBorder = true;
			}
#if 0
			else if ( string_equal_nocase( token, "alphaTest" ) ) {
				Tokeniser_getFloat( tokeniser, currentLayer.m_alphaTest );
			}
#endif
		}
		else if ( depth == 1 ) {
			if ( string_equal_nocase( token, "qer_editorimage" ) ) {
				RETURN_FALSE_IF_FAIL( Tokeniser_parseTextureName( tokeniser, m_textureName ) );
			}
			else if ( string_equal_nocase( token, "qer_rectanglemap" ) ) {
				RETURN_FALSE_IF_FAIL( Tokeniser_parseTextureName( tokeniser, m_hotSpotDefName ) );
			}
			else if ( string_equal_nocase( token, "qer_trans" ) ) {
				m_fTrans = string_read_float( tokeniser.getToken() );
				m_nFlags |= QER_TRANS;
			}
			else if ( string_equal_nocase( token, "translucent" ) ) {
				m_fTrans = 1;
				m_nFlags |= QER_TRANS;
			}
			else if ( string_equal( token, "DECAL_MACRO" ) ) {
				m_fTrans = 1;
				m_nFlags |= QER_TRANS;
			}
			else if ( string_equal_nocase( token, "bumpmap" ) ) {
				RETURN_FALSE_IF_FAIL( Doom3Shader_parseBumpmap( tokeniser, m_bump, m_heightmapScale ) );
			}
			else if ( string_equal_nocase( token, "diffusemap" ) ) {
				RETURN_FALSE_IF_FAIL( Tokeniser_parseTextureName( tokeniser, m_diffuse ) );
			}
			else if ( string_equal_nocase( token, "specularmap" ) ) {
				RETURN_FALSE_IF_FAIL( Tokeniser_parseTextureName( tokeniser, m_specular ) );
			}
			else if ( string_equal_nocase( token, "twosided" ) ) {
				m_Cull = IShader::eCullNone;
				m_nFlags |= QER_CULL;
			}
			else if ( string_equal_nocase( token, "nodraw" ) ) {
				m_nFlags |= QER_NODRAW;
			}
			else if ( string_equal_nocase( token, "nonsolid" ) ) {
				m_nFlags |= QER_NONSOLID;
			}
			else if ( string_equal_nocase( token, "liquid" ) ) {
				m_nFlags |= QER_LIQUID;
			}
			else if ( string_equal_nocase( token, "areaportal" ) ) {
				m_nFlags |= QER_AREAPORTAL;
			}
			else if ( string_equal_nocase( token, "playerclip" )
			       || string_equal_nocase( token, "monsterclip" )
			       || string_equal_nocase( token, "ikclip" )
			       || string_equal_nocase( token, "moveableclip" ) ) {
				m_nFlags |= QER_CLIP;
			}
			if ( string_equal_nocase( token, "fogLight" ) ) {
				isFog = true;
			}
			else if ( !isFog && string_equal_nocase( token, "lightFalloffImage" ) ) {
				const char* lightFalloffImage = tokeniser.getToken();
				if ( lightFalloffImage == 0 ) {
					Tokeniser_unexpectedError( tokeniser, lightFalloffImage, "#lightFalloffImage" );
					return false;
				}
				if ( string_equal_nocase( lightFalloffImage, "makeintensity" ) ) {
					RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, "(" ) );
					TextureExpression name;
					RETURN_FALSE_IF_FAIL( Tokeniser_parseTextureName( tokeniser, name ) );
					m_lightFalloffImage = name;
					RETURN_FALSE_IF_FAIL( Tokeniser_parseToken( tokeniser, ")" ) );
				}
				else
				{
					m_lightFalloffImage = lightFalloffImage;
				}
			}
		}
	}

	if ( m_textureName.empty() ) {
		m_textureName = m_diffuse;
	}

	return true;
}

typedef SmartPointer<ShaderTemplate> ShaderTemplatePointer;
typedef std::map<CopiedString, ShaderTemplatePointer> ShaderTemplateMap;

ShaderTemplateMap g_shaders;
ShaderTemplateMap g_shaderTemplates;

ShaderTemplate* findTemplate( const char* name ){
	ShaderTemplateMap::iterator i = g_shaderTemplates.find( name );
	if ( i != g_shaderTemplates.end() ) {
		return ( *i ).second.get();
	}
	return 0;
}

class ShaderDefinition
{
public:
	ShaderDefinition( ShaderTemplate* shaderTemplate, const ShaderArguments& args, const char* filename )
		: shaderTemplate( shaderTemplate ), args( args ), filename( filename ){
	}
	ShaderTemplate* shaderTemplate;
	ShaderArguments args;
	const char* filename;
};

typedef std::map<CopiedString, ShaderDefinition, shader_less_t> ShaderDefinitionMap;

ShaderDefinitionMap g_shaderDefinitions;

bool parseTemplateInstance( Tokeniser& tokeniser, const char* filename ){
	CopiedString name;
	RETURN_FALSE_IF_FAIL( Tokeniser_parseShaderName( tokeniser, name ) );
	const char* templateName = tokeniser.getToken();
	ShaderTemplate* shaderTemplate = findTemplate( templateName );
	if ( shaderTemplate == 0 ) {
		globalErrorStream() << "shader instance: " << Quoted( name ) << ": shader template not found: " << Quoted( templateName ) << '\n';
	}

	ShaderArguments args;
	if ( !parseShaderParameters( tokeniser, args ) ) {
		globalErrorStream() << "shader instance: " << Quoted( name ) << ": argument parse failed\n";
		return false;
	}

	if ( shaderTemplate != 0 ) {
		if ( !g_shaderDefinitions.insert( ShaderDefinitionMap::value_type( name, ShaderDefinition( shaderTemplate, args, filename ) ) ).second ) {
			globalErrorStream() << "shader instance: " << Quoted( name ) << ": already exists, second definition ignored\n";
		}
	}
	return true;
}


const char* evaluateShaderValue( const char* value, const ShaderParameters& params, const ShaderArguments& args ){
	ShaderArguments::const_iterator j = args.begin();
	for ( ShaderParameters::const_iterator i = params.begin(); i != params.end(); ++i, ++j )
	{
		const char* other = ( *i ).c_str();
		if ( string_equal( value, other ) ) {
			return ( *j ).c_str();
		}
	}
	return value;
}

///\todo BlendFunc parsing
BlendFunc evaluateBlendFunc( const BlendFuncExpression& blendFunc, const ShaderParameters& params, const ShaderArguments& args ){
	return BlendFunc( BLEND_ONE, BLEND_ZERO );
}

qtexture_t* evaluateTexture( const TextureExpression& texture, const ShaderParameters& params, const ShaderArguments& args, const LoadImageCallback& loader = GlobalTexturesCache().defaultLoader() ){
	StringOutputStream result( 64 );
	const char* expression = texture.c_str();
	const char* end = expression + string_length( expression );
	if ( !string_empty( expression ) ) {
		for (;; )
		{
			const char* best = end;
			const char* bestParam = 0;
			const char* bestArg = 0;
			ShaderArguments::const_iterator j = args.begin();
			for ( ShaderParameters::const_iterator i = params.begin(); i != params.end(); ++i, ++j )
			{
				const char* found = strstr( expression, ( *i ).c_str() );
				if ( found != 0 && found < best ) {
					best = found;
					bestParam = ( *i ).c_str();
					bestArg = ( *j ).c_str();
				}
			}
			if ( best != end ) {
				result << StringRange( expression, best );
				result << PathCleaned( bestArg );
				expression = best + string_length( bestParam );
			}
			else
			{
				break;
			}
		}
		result << expression;
	}
	return GlobalTexturesCache().capture( loader, result );
}

HotSpotDef* evaluateHotSpotDef( const char *textureName, const char *hotSpotDefName ){
	ArchiveFile* f = nullptr;
	if ( hotSpotDefName && !string_empty( hotSpotDefName ) ) {
		f = GlobalFileSystem().openFile( hotSpotDefName );
	}

	if ( !f ) {
		f = GlobalFileSystem().openFile( StringStream( PathCleaned( PathExtensionless( textureName ) ), ".rect" ) );
	}

	if ( !f ) {
		return nullptr;
	}

	ScopedArchiveBuffer buffer(*f);
	std::string_view kv1Data((char *)buffer.buffer, (char *)buffer.buffer + buffer.length);
	kvpp::KV1 kv1(kv1Data);
	f->release();

	std::vector<HotSpotDef::Rect> rects;

	for ( auto& child : kv1[0] ) {
		if ( !child["min"] || !child["max"] ) {
			globalErrorStream() << "rectanglemap " << Quoted( f->getName() ) << " has bad rectangle definition" << '\n';
			return nullptr;
		}
		HotSpotDef::Rect rect{};
		char *ptr = NULL;
		rect.mins.x = std::strtoul(child["min"].getValue().data(), &ptr, 10);
		rect.mins.y = std::strtoul(ptr, &ptr, 10);
		rect.maxs.x = std::strtoul(child["max"].getValue().data(), &ptr, 10);
		rect.maxs.y = std::strtoul(ptr, &ptr, 10);
		if ( child["rotate"] && child["rotate"].getValue<bool>() ) {
			rect.flags |= static_cast<uint8_t>(HotSpotDef::Rect::Flags::EnableRotation);
		}
		if ( child["reflect"] && child["reflect"].getValue<bool>() ) {
			rect.flags |= static_cast<uint8_t>(HotSpotDef::Rect::Flags::EnableReflection);
		}
		if ( child["tile"] && child["tile"].getValue<bool>() ) {
			rect.flags |= static_cast<uint8_t>(HotSpotDef::Rect::Flags::EnableTiling);
		}
		if ( child["alt"] && child["alt"].getValue<bool>() ) {
			rect.flags |= static_cast<uint8_t>(HotSpotDef::Rect::Flags::AltGroup);
		}
		rects.push_back(rect);
	}

	if ( rects.empty() ) {
		globalErrorStream() << "rectanglemap " << Quoted( f->getName() ) << " has no rectangle definitions" << '\n';
		return nullptr;
	}

	HotSpotDef* hotspotDef = new HotSpotDef;

	hotspotDef->rects.assign(rects.begin(), rects.end());

	return hotspotDef;
}

float evaluateFloat( const ShaderValue& value, const ShaderParameters& params, const ShaderArguments& args ){
	const char* result = evaluateShaderValue( value.c_str(), params, args );
	float f;
	if ( !string_parse_float( result, f ) ) {
		globalErrorStream() << "parsing float value failed: " << Quoted( result ) << '\n';
		return 1;
	}
	return f;
}

BlendFactor evaluateBlendFactor( const ShaderValue& value, const ShaderParameters& params, const ShaderArguments& args ){
	const char* result = evaluateShaderValue( value.c_str(), params, args );

	if ( string_equal_nocase( result, "gl_zero" ) ) {
		return BLEND_ZERO;
	}
	if ( string_equal_nocase( result, "gl_one" ) ) {
		return BLEND_ONE;
	}
	if ( string_equal_nocase( result, "gl_src_color" ) ) {
		return BLEND_SRC_COLOUR;
	}
	if ( string_equal_nocase( result, "gl_one_minus_src_color" ) ) {
		return BLEND_ONE_MINUS_SRC_COLOUR;
	}
	if ( string_equal_nocase( result, "gl_src_alpha" ) ) {
		return BLEND_SRC_ALPHA;
	}
	if ( string_equal_nocase( result, "gl_one_minus_src_alpha" ) ) {
		return BLEND_ONE_MINUS_SRC_ALPHA;
	}
	if ( string_equal_nocase( result, "gl_dst_color" ) ) {
		return BLEND_DST_COLOUR;
	}
	if ( string_equal_nocase( result, "gl_one_minus_dst_color" ) ) {
		return BLEND_ONE_MINUS_DST_COLOUR;
	}
	if ( string_equal_nocase( result, "gl_dst_alpha" ) ) {
		return BLEND_DST_ALPHA;
	}
	if ( string_equal_nocase( result, "gl_one_minus_dst_alpha" ) ) {
		return BLEND_ONE_MINUS_DST_ALPHA;
	}
	if ( string_equal_nocase( result, "gl_src_alpha_saturate" ) ) {
		return BLEND_SRC_ALPHA_SATURATE;
	}

	globalErrorStream() << "parsing blend-factor value failed: " << Quoted( result ) << '\n';
	return BLEND_ZERO;
}

static Image* loadVtfWaterShade( void* environment, const char* name );
static Image* loadVtfSelfIllum( void* environment, const char* name );
static Image* loadVtfFrame( void* environment, const char* name );
static Image* loadVtfDetailBlend( void* environment, const char* name );

class CShader final : public IShader
{
	std::size_t m_refcount;

	const ShaderTemplate& m_template;
	const ShaderArguments& m_args;
	const char* m_filename;
// name is shader-name, otherwise texture-name (if not a real shader)
	CopiedString m_Name;

	qtexture_t* m_pTexture;
	qtexture_t* m_pSkyBox;
	CopiedString m_skyName; // the skyname m_pSkyBox was loaded for
	qtexture_t* m_notfound;
	qtexture_t* m_pDiffuse;
	float m_heightmapScale;
	qtexture_t* m_pBump;
	qtexture_t* m_pSpecular;
	qtexture_t* m_pLightFalloffImage;
	BlendFunc m_blendFunc;
	HotSpotDef* m_hotSpotDef;

	bool m_bInUse;


public:
	static bool m_lightingEnabled;
	float m_tintScale[3] = { 1, 1, 1 }; ///< a "<material>|tint r g b" variant: an entity's rendercolor on its model

	CShader( const ShaderDefinition& definition ) :
		m_refcount( 0 ),
		m_template( *definition.shaderTemplate ),
		m_args( definition.args ),
		m_filename( definition.filename ),
		m_blendFunc( definition.shaderTemplate->m_vmtBlend == ShaderTemplate::eBlendAdd ? BlendFunc( BLEND_ONE, BLEND_ONE )
		           : definition.shaderTemplate->m_vmtBlend == ShaderTemplate::eBlendAddAlpha ? BlendFunc( BLEND_SRC_ALPHA, BLEND_ONE )
		           : definition.shaderTemplate->m_vmtBlend == ShaderTemplate::eBlendModulate2x ? BlendFunc( BLEND_DST_COLOUR, BLEND_SRC_COLOUR ) // dst * src * 2
		           : BlendFunc( BLEND_SRC_ALPHA, BLEND_ONE_MINUS_SRC_ALPHA ) ),
		m_bInUse( false ){
		m_pTexture = 0;
		m_pSkyBox = 0;
		m_pDiffuse = 0;
		m_pBump = 0;
		m_pSpecular = 0;
		m_hotSpotDef = 0;

		m_notfound = 0;

		realise();
	}
	~CShader(){
		unrealise();

		ASSERT_MESSAGE( m_refcount == 0, "deleting active shader" );
	}

// IShaders implementation -----------------
	void IncRef() override {
		++m_refcount;
	}
	void DecRef() override {
		ASSERT_MESSAGE( m_refcount != 0, "shader reference-count going below zero" );
		if ( --m_refcount == 0 ) {
			delete this;
		}
	}

	std::size_t refcount(){
		return m_refcount;
	}

// get/set the qtexture_t* Radiant uses to represent this shader object
	qtexture_t* getTexture() const override {
		return m_pTexture;
	}
	qtexture_t* getSkyBox() override {
		if ( string_equal( m_template.m_skyBox.c_str(), "*sourcesky" ) ) { // follows the map's skyname
			if ( !string_equal( m_skyName.c_str(), g_sourceSky.c_str() ) ) {
				if ( m_pSkyBox != nullptr )
					GlobalTexturesCache().release( m_pSkyBox );
				m_pSkyBox = nullptr;
				m_skyName = g_sourceSky;
			}
			if ( m_pSkyBox == nullptr && !g_sourceSky.empty() )
				m_pSkyBox = GlobalTexturesCache().capture( LoadImageCallback( 0, GlobalTexturesCache().defaultLoader().m_func, true ),
				                                           StringStream<128>( "materials/skybox/", g_sourceSky ) );
			return m_pSkyBox;
		}
		/* load skybox if only used */
		if( m_pSkyBox == nullptr && !m_template.m_skyBox.empty() )
			m_pSkyBox = GlobalTexturesCache().capture( LoadImageCallback( 0, GlobalTexturesCache().defaultLoader().m_func, true ), m_template.m_skyBox.c_str() );

		return m_pSkyBox;
	}
	qtexture_t* getDiffuse() const override {
		return m_pDiffuse;
	}
	qtexture_t* getBump() const override {
		return m_pBump;
	}
	qtexture_t* getSpecular() const override {
		return m_pSpecular;
	}
// get shader name
	const char* getName() const override {
		return m_Name.c_str();
	}
	bool IsInUse() const override {
		return m_bInUse;
	}
	void SetInUse( bool bInUse ) override {
		m_bInUse = bInUse;
		g_ActiveShadersChangedNotify();
	}
// get the shader flags
	int getFlags() const override {
		return m_template.m_nFlags;
	}
// get the transparency value
	float getTrans() const override {
		return m_template.m_fTrans;
	}
	void getTint( float tint[3] ) const override {
		for ( int i = 0; i < 3; ++i )
			tint[i] = m_template.m_tint[i] * m_tintScale[i];
	}
	bool getSubrect( float rect[4] ) const override {
		if ( m_template.m_subrect[2] <= 0 || m_template.m_subrect[3] <= 0 )
			return false;
		std::copy_n( m_template.m_subrect, 4, rect );
		return true;
	}
	float getDecalScale() const override {
		return m_template.m_decalScale;
	}
	mutable qtexture_t* m_blendTextures[4] = {};
	qtexture_t* getBlendLayer( std::size_t layer, float scale[2] ) const override {
		if ( layer >= 4 || m_template.m_blendLayers[layer].empty() )
			return nullptr;
		if ( scale != nullptr ) {
			scale[0] = m_template.m_blendScales[layer][0];
			scale[1] = m_template.m_blendScales[layer][1];
		}
		if ( m_blendTextures[layer] == nullptr ) // loaded when first drawn, released with the shader's textures
			m_blendTextures[layer] = GlobalTexturesCache().capture( m_template.m_blendLayers[layer].c_str() );
		return m_blendTextures[layer];
	}
	bool isMultiBlend() const override {
		return m_template.m_multiBlend;
	}
	void getBlendLuminance( std::size_t layer, float params[5] ) const override {
		std::copy_n( m_template.m_blendLum[std::min<std::size_t>( layer, 3 )], 5, params );
	}
	// Source's material proxies, run in order: the $variables they leave; TextureTransform on $basetexturetransform into
	// t (2x3, as m_texTransform)
	std::map<std::string, std::array<float, 4>> runProxies( float time, float t[6] ) const {
		auto vars = m_template.m_vars;
		const auto input = [&]( const std::string& name ) -> std::array<float, 4> {
			if ( name.empty() || name[0] != '$' ) {
				const float f = std::atof( name.c_str() );
				return { f, f, f, f };
			}
			const auto bracket = name.find( '[' );
			const auto& v = vars[name.substr( 0, bracket )];
			if ( bracket == std::string::npos )
				return v;
			const float f = v[std::clamp( std::atoi( name.c_str() + bracket + 1 ), 0, 3 )];
			return { f, f, f, f };
		};
		const auto param = [&]( const ShaderTemplate::Proxy& p, const char* key, const char* fallback ){
			const auto found = p.params.find( key );
			return input( found == p.params.end() ? fallback : found->second );
		};
		for ( const auto& p : m_template.m_proxies ) {
			std::array<float, 4> r{}, x = param( p, "srcvar1", "0" ), y = param( p, "srcvar2", "0" );
			if ( p.type == "texturetransform" ) {
				if ( p.result != "$basetexturetransform" )
					continue;
				const auto cn = param( p, "centervar", "0.5" ), sc = param( p, "scalevar", "1" ), tr = param( p, "translatevar", "0" );
				const float angle = param( p, "rotatevar", "0" )[0] * c_pi / 180, cs = std::cos( angle ), sn = std::sin( angle );
				t[0] = cs * sc[0]; t[1] = sn * sc[0]; t[2] = -sn * sc[1]; t[3] = cs * sc[1];
				t[4] = cn[0] + tr[0] - ( t[0] * cn[0] + t[2] * cn[1] );
				t[5] = cn[1] + tr[1] - ( t[1] * cn[0] + t[3] * cn[1] );
				continue;
			}
			for ( int i = 0; i < 4; ++i ) {
				if ( p.type == "linearramp" )
					r[i] = param( p, "initialvalue", "0" )[i] + param( p, "rate", "1" )[i] * time;
				else if ( p.type == "sine" ) {
					const float lo = param( p, "sinemin", "0" )[i], hi = param( p, "sinemax", "1" )[i], period = param( p, "sineperiod", "1" )[i];
					r[i] = lo + ( hi - lo ) * ( std::sin( 2 * c_pi * ( time - param( p, "timeoffset", "0" )[i] ) / ( period == 0 ? 1 : period ) ) * .5f + .5f );
				}
				else if ( p.type == "add" ) r[i] = x[i] + y[i];
				else if ( p.type == "subtract" ) r[i] = x[i] - y[i];
				else if ( p.type == "multiply" ) r[i] = x[i] * y[i];
				else if ( p.type == "divide" ) r[i] = y[i] == 0 ? 0 : x[i] / y[i];
				else if ( p.type == "equals" ) r[i] = x[i];
				else if ( p.type == "clamp" ) r[i] = std::clamp( x[i], param( p, "min", "0" )[i], std::max( param( p, "min", "0" )[i], param( p, "max", "1" )[i] ) );
				else if ( p.type == "lessorequal" ) r[i] = param( p, x[i] <= y[i] ? "lessequalvar" : "greatervar", "0" )[i];
				else if ( p.type == "uniformnoise" ) r[i] = ( param( p, "minval", "0" )[i] + param( p, "maxval", "1" )[i] ) / 2; // ponytail: its mean, steady
				else r = vars[p.result.substr( 0, p.result.find( '[' ) )]; // ponytail: other proxies leave their result as written
			}
			const auto bracket = p.result.find( '[' );
			auto& out = vars[p.result.substr( 0, bracket )];
			if ( bracket == std::string::npos )
				out = r;
			else
				out[std::clamp( std::atoi( p.result.c_str() + bracket + 1 ), 0, 3 )] = r[0];
		}
		return vars;
	}
	bool getTexMatrix( float time, float m[16], bool& animated ) const override {
		float t[6];
		std::copy_n( m_template.m_texTransform, 6, t );
		animated = m_template.m_scroll[0] != 0 || !m_template.m_proxies.empty();
		if ( m_template.m_proxyTransform )
			runProxies( time, t );
		else if ( m_template.m_scroll[0] != 0 ) { // TextureScroll replaces the transform: scale, then slide along the angle, wrapped to one tile
			const float angle = m_template.m_scroll[1] * c_pi / 180;
			t[0] = t[3] = m_template.m_scroll[2];
			t[1] = t[2] = 0;
			t[4] = std::fmod( m_template.m_scroll[0] * std::cos( angle ) * time, 1.f );
			t[5] = std::fmod( m_template.m_scroll[0] * std::sin( angle ) * time, 1.f );
		}
		else if ( !m_template.m_hasTexTransform && !animated )
			return false;
		std::fill_n( m, 16, 0.f );
		m[0] = t[0]; m[1] = t[1]; m[4] = t[2]; m[5] = t[3]; m[12] = t[4]; m[13] = t[5]; m[10] = m[15] = 1;
		return true;
	}
	bool getColour( float time, float colour[4] ) const override {
		if ( !m_template.m_proxyColour )
			return false;
		float t[6];
		const auto vars = runProxies( time, t );
		const auto var = [&]( const char* name, int i, float fallback ){
			const auto found = vars.find( name );
			return found == vars.end() ? fallback : found->second[i];
		};
		for ( int i = 0; i < 3; ++i )
			colour[i] = m_template.m_baseTint[i] * m_tintScale[i] * std::clamp( var( "$color", i, 1 ), 0.f, 4.f ) * std::clamp( var( "$color2", i, 1 ), 0.f, 4.f );
		colour[3] = std::clamp( var( "$alpha", 0, m_template.m_fTrans ), 0.f, 1.f );
		return true;
	}
	mutable qtexture_t* m_selfIllum = nullptr;
	qtexture_t* getSelfIllum() const override {
		if ( m_selfIllum == nullptr && !m_template.m_selfIllumMask.empty() ) // loaded when first drawn
			m_selfIllum = GlobalTexturesCache().capture( LoadImageCallback( const_cast<char*>( m_template.m_selfIllumMask.c_str() ), loadVtfSelfIllum ), m_template.m_textureName.c_str() );
		return m_selfIllum;
	}
	mutable std::vector<qtexture_t*> m_frames; // AnimatedTexture: every frame of the base VTF, loaded when first drawn
	mutable bool m_framesLoaded = false;
	qtexture_t* getFrame( float time ) const override;
	mutable qtexture_t* m_detailTexture = nullptr;
	mutable qtexture_t* m_normalMap = nullptr;
	qtexture_t* getNormalMap() const override {
		if ( m_normalMap == nullptr && m_template.m_waterShade ) // loaded when first drawn
			m_normalMap = GlobalTexturesCache().capture( LoadImageCallback( nullptr, loadVtfFrame ), m_template.m_textureName.c_str() );
		return m_normalMap;
	}
	qtexture_t* getDetail( float scale[2] ) const override {
		if ( m_template.m_detail.empty() || m_template.m_detailBake != 0 )
			return nullptr;
		scale[0] = m_template.m_detailScale[0];
		scale[1] = m_template.m_detailScale[1];
		if ( m_detailTexture == nullptr )
			m_detailTexture = GlobalTexturesCache().capture( m_template.m_detail.c_str() );
		return m_detailTexture;
	}
	const char* getMaterialInfo( const char* key ) const override {
		const auto found = m_template.m_info.find( key );
		return found == m_template.m_info.end() ? "" : found->second.c_str();
	}
// test if it's a true shader, or a default shader created to wrap around a texture
	bool IsDefault() const override {
		return string_empty( m_filename );
	}
// get the alphaFunc
	void getAlphaFunc( EAlphaFunc *func, float *ref ) override {
		*func = m_template.m_AlphaFunc;
		*ref = m_template.m_AlphaRef;
	};
	BlendFunc getBlendFunc() const override {
		return m_blendFunc;
	}
// get the cull type
	ECull getCull() override {
		return m_template.m_Cull;
	};
// get shader file name (ie the file where this one is defined)
	const char* getShaderFileName() const override {
		return m_filename;
	}
// -----------------------------------------

	void realise(){
		m_pTexture = m_template.m_waterShade
		           ? GlobalTexturesCache().capture( LoadImageCallback( nullptr, loadVtfWaterShade ), m_template.m_textureName.c_str() )
		           : m_template.m_detailBake != 0
		           ? GlobalTexturesCache().capture( LoadImageCallback( const_cast<ShaderTemplate*>( &m_template ), loadVtfDetailBlend ), m_template.m_textureName.c_str() )
		           : evaluateTexture( m_template.m_textureName, m_template.m_params, m_args );

		if ( m_pTexture->texture_number == 0 ) {
			m_notfound = m_pTexture;

			const auto name = StringStream( GlobalRadiant().getAppPath(), "bitmaps/",
				( string_equal( m_template.getName(), "nomodel" )? "nomodel.png"
				: IsDefault() ? "notex.png"
				: "shadernotex.png" ) );
			m_pTexture = GlobalTexturesCache().capture( LoadImageCallback( 0, loadBitmap ), name );
		}

		m_hotSpotDef = evaluateHotSpotDef( m_template.m_textureName.c_str(), m_template.getHotSpotDefName() );

		realiseLighting();
	}

	void unrealise(){
		GlobalTexturesCache().release( m_pTexture );

		for ( auto*& texture : m_blendTextures )
			if ( texture != nullptr )
				GlobalTexturesCache().release( std::exchange( texture, nullptr ) );
		for ( auto* texture : m_frames )
			GlobalTexturesCache().release( texture );
		m_frames.clear();
		m_framesLoaded = false;
		if ( m_detailTexture != nullptr )
			GlobalTexturesCache().release( std::exchange( m_detailTexture, nullptr ) );
		if ( m_normalMap != nullptr )
			GlobalTexturesCache().release( std::exchange( m_normalMap, nullptr ) );
		if ( m_selfIllum != nullptr )
			GlobalTexturesCache().release( std::exchange( m_selfIllum, nullptr ) );

		if ( m_notfound != 0 ) {
			GlobalTexturesCache().release( m_notfound );
		}

		if ( m_pSkyBox != 0 ) {
			GlobalTexturesCache().release( m_pSkyBox );
		}

		if ( m_hotSpotDef != 0 ) {
			delete m_hotSpotDef;
		}

		unrealiseLighting();
	}

	void realiseLighting(){
		if ( m_lightingEnabled ) {
			LoadImageCallback loader = GlobalTexturesCache().defaultLoader();
			if ( !string_empty( m_template.m_heightmapScale.c_str() ) ) {
				m_heightmapScale = evaluateFloat( m_template.m_heightmapScale, m_template.m_params, m_args );
				loader = LoadImageCallback( &m_heightmapScale, loadHeightmap );
			}
			m_pDiffuse = evaluateTexture( m_template.m_diffuse, m_template.m_params, m_args );
			m_pBump = evaluateTexture( m_template.m_bump, m_template.m_params, m_args, loader );
			m_pSpecular = evaluateTexture( m_template.m_specular, m_template.m_params, m_args );
			m_pLightFalloffImage = evaluateTexture( m_template.m_lightFalloffImage, m_template.m_params, m_args );

			for ( const auto& layer : m_template.m_layers )
			{
				m_layers.push_back( evaluateLayer( layer, m_template.m_params, m_args ) );
			}

			if ( m_layers.size() == 1 ) {
				const BlendFuncExpression& blendFunc = m_template.m_layers.front().blendFunc();
				if ( !string_empty( blendFunc.second.c_str() ) ) {
					m_blendFunc = BlendFunc(
					                  evaluateBlendFactor( blendFunc.first.c_str(), m_template.m_params, m_args ),
					                  evaluateBlendFactor( blendFunc.second.c_str(), m_template.m_params, m_args )
					              );
				}
				else
				{
					const char* blend = evaluateShaderValue( blendFunc.first.c_str(), m_template.m_params, m_args );

					if ( string_equal_nocase( blend, "add" ) ) {
						m_blendFunc = BlendFunc( BLEND_ONE, BLEND_ONE );
					}
					else if ( string_equal_nocase( blend, "filter" ) ) {
						m_blendFunc = BlendFunc( BLEND_DST_COLOUR, BLEND_ZERO );
					}
					else if ( string_equal_nocase( blend, "blend" ) ) {
						m_blendFunc = BlendFunc( BLEND_SRC_ALPHA, BLEND_ONE_MINUS_SRC_ALPHA );
					}
					else
					{
						globalErrorStream() << "parsing blend value failed: " << Quoted( blend ) << '\n';
					}
				}
			}
		}
	}

	void unrealiseLighting(){
		if ( m_lightingEnabled ) {
			GlobalTexturesCache().release( m_pDiffuse );
			GlobalTexturesCache().release( m_pBump );
			GlobalTexturesCache().release( m_pSpecular );

			GlobalTexturesCache().release( m_pLightFalloffImage );

			for ( auto& layer : m_layers )
			{
				GlobalTexturesCache().release( layer.texture() );
			}
			m_layers.clear();

			m_blendFunc = BlendFunc( BLEND_SRC_ALPHA, BLEND_ONE_MINUS_SRC_ALPHA );
		}
	}

// set shader name
	void setName( const char* name ){
		m_Name = name;
	}

	class MapLayer final : public ShaderLayer
	{
		qtexture_t* m_texture;
		BlendFunc m_blendFunc;
		bool m_clampToBorder;
		float m_alphaTest;
	public:
		MapLayer( qtexture_t* texture, BlendFunc blendFunc, bool clampToBorder, float alphaTest ) :
			m_texture( texture ),
			m_blendFunc( blendFunc ),
			m_clampToBorder( false ),
			m_alphaTest( alphaTest ){
		}
		qtexture_t* texture() const override {
			return m_texture;
		}
		BlendFunc blendFunc() const override {
			return m_blendFunc;
		}
		bool clampToBorder() const override {
			return m_clampToBorder;
		}
		float alphaTest() const override {
			return m_alphaTest;
		}
	};

	static MapLayer evaluateLayer( const ShaderTemplate::MapLayerTemplate& layerTemplate, const ShaderParameters& params, const ShaderArguments& args ){
		return MapLayer(
		           evaluateTexture( layerTemplate.texture(), params, args ),
		           evaluateBlendFunc( layerTemplate.blendFunc(), params, args ),
		           layerTemplate.clampToBorder(),
		           evaluateFloat( layerTemplate.alphaTest(), params, args )
		       );
	}

	typedef std::vector<MapLayer> MapLayers;
	MapLayers m_layers;

	const ShaderLayer* firstLayer() const override {
		if ( m_layers.empty() ) {
			return 0;
		}
		return &m_layers.front();
	}
	void forEachLayer( const ShaderLayerCallback& callback ) const override {
		for ( const auto& layer : m_layers )
		{
			callback( layer );
		}
	}

	qtexture_t* lightFalloffImage() const override {
		if ( !m_template.m_lightFalloffImage.empty() ) {
			return m_pLightFalloffImage;
		}
		return 0;
	}

	const HotSpotDef* getHotSpotDef() const override {
		return m_hotSpotDef;
	}
};

bool CShader::m_lightingEnabled = false;

typedef SmartPointer<CShader> ShaderPointer;
typedef std::map<CopiedString, ShaderPointer, shader_less_t> shaders_t;

shaders_t g_ActiveShaders;

static shaders_t::iterator g_ActiveShadersIterator;

void ActiveShaders_IteratorBegin(){
	g_ActiveShadersIterator = g_ActiveShaders.begin();
}

bool ActiveShaders_IteratorAtEnd(){
	return g_ActiveShadersIterator == g_ActiveShaders.end();
}

IShader *ActiveShaders_IteratorCurrent(){
	return static_cast<CShader*>( g_ActiveShadersIterator->second );
}

void ActiveShaders_IteratorIncrement(){
	++g_ActiveShadersIterator;
}

void debug_check_shaders( shaders_t& shaders ){
	for ( const auto& [ name, shader ] : shaders )
	{
		ASSERT_MESSAGE( shader->refcount() == 1, "orphan shader still referenced" );
	}
}

// will free all GL binded qtextures and shaders
// NOTE: doesn't make much sense out of Radiant exit or called during a reload
void FreeShaders(){
	// reload shaders
	// empty the actives shaders list
	debug_check_shaders( g_ActiveShaders );
	g_ActiveShaders.clear();
	g_shaders.clear();
	g_shaderTemplates.clear();
	g_shaderDefinitions.clear();
	g_ActiveShadersChangedNotify();
}

bool ShaderTemplate::parseQuake3( Tokeniser& tokeniser ){
	// name of the qtexture_t we'll use to represent this shader (this one has the "textures\" before)
	m_textureName = m_Name;

	if (g_shaderLanguage == SHADERLANGUAGE_FTEQW) {
		tokeniser.ungetToken();
	}

	tokeniser.nextLine();

	// we need to read until we hit a balanced }
	int depth = 0;
	for (;; )
	{
		tokeniser.nextLine();
		const char* token = tokeniser.getToken();

		if ( token == 0 ) {
			return false;
		}

		if ( string_equal( token, "{" ) ) {
			++depth;
			continue;
		}
		else if ( string_equal( token, "}" ) ) {
			--depth;
			if ( depth < 0 ) { // underflow
				return false;
			}
			if ( depth == 0 ) { // end of shader
				break;
			}

			continue;
		}

		if ( depth == 1 ) {
			if ( string_equal_nocase( token, "qer_nocarve" ) ) {
				m_nFlags |= QER_NOCARVE;
			}
			else if ( string_equal_nocase( token, "qer_trans" ) ) {
				RETURN_FALSE_IF_FAIL( Tokeniser_getFloat( tokeniser, m_fTrans ) );
				m_nFlags |= QER_TRANS;
			}
			else if ( string_equal_nocase( token, "qer_editorimage" ) ) {
				RETURN_FALSE_IF_FAIL( Tokeniser_parseTextureName( tokeniser, m_textureName ) );
			}
			else if ( string_equal_nocase( token, "diffusemap" ) && m_textureName.empty() ) {
				RETURN_FALSE_IF_FAIL( Tokeniser_parseTextureName( tokeniser, m_textureName ) );
			}
			else if ( string_equal_nocase( token, "qer_rectanglemap" ) ) {
				RETURN_FALSE_IF_FAIL( Tokeniser_parseTextureName( tokeniser, m_hotSpotDefName ) );
			}
			else if ( string_equal_nocase( token, "qer_alphafunc" ) ) {
				const char* alphafunc = tokeniser.getToken();

				if ( alphafunc == 0 ) {
					Tokeniser_unexpectedError( tokeniser, alphafunc, "#alphafunc" );
					return false;
				}

				if ( string_equal_nocase( alphafunc, "equal" ) ) {
					m_AlphaFunc = IShader::eEqual;
				}
				else if ( string_equal_nocase( alphafunc, "greater" ) ) {
					m_AlphaFunc = IShader::eGreater;
				}
				else if ( string_equal_nocase( alphafunc, "less" ) ) {
					m_AlphaFunc = IShader::eLess;
				}
				else if ( string_equal_nocase( alphafunc, "gequal" ) ) {
					m_AlphaFunc = IShader::eGEqual;
				}
				else if ( string_equal_nocase( alphafunc, "lequal" ) ) {
					m_AlphaFunc = IShader::eLEqual;
				}
				else
				{
					m_AlphaFunc = IShader::eAlways;
				}

				m_nFlags |= QER_ALPHATEST;

				RETURN_FALSE_IF_FAIL( Tokeniser_getFloat( tokeniser, m_AlphaRef ) );
			}
			else if ( string_equal_nocase( token, "skyparms" ) ) {
				const char* sky = tokeniser.getToken();

				if ( sky == 0 ) {
					Tokeniser_unexpectedError( tokeniser, sky, "#skyparms" );
					return false;
				}

				if( !string_equal( sky, "-" ) ){
					m_skyBox = sky;
				}

				m_nFlags |= QER_SKY;
			}
			else if ( string_equal_nocase( token, "cull" ) ) {
				const char* cull = tokeniser.getToken();

				if ( cull == 0 ) {
					Tokeniser_unexpectedError( tokeniser, cull, "#cull" );
					return false;
				}

				if ( string_equal_nocase( cull, "none" )
				  || string_equal_nocase( cull, "twosided" )
				  || string_equal_nocase( cull, "disable" ) ) {
					m_Cull = IShader::eCullNone;
				}
				else if ( string_equal_nocase( cull, "back" )
				       || string_equal_nocase( cull, "backside" )
				       || string_equal_nocase( cull, "backsided" ) ) {
					m_Cull = IShader::eCullBack;
				}
				else
				{
					m_Cull = IShader::eCullBack;
				}

				m_nFlags |= QER_CULL;
			}
			else if ( string_equal_nocase( token, "surfaceparm" ) ) {
				const char* surfaceparm = tokeniser.getToken();

				if ( surfaceparm == 0 ) {
					Tokeniser_unexpectedError( tokeniser, surfaceparm, "#surfaceparm" );
					return false;
				}

				if ( string_equal_nocase( surfaceparm, "fog" ) ) {
					m_nFlags |= QER_FOG;
					m_nFlags |= QER_TRANS;
					if ( m_fTrans == 1 ) { // has not been explicitly set by qer_trans
						m_fTrans = 0.35f;
					}
				}
				else if ( string_equal_nocase( surfaceparm, "nodraw" ) ) {
					m_nFlags |= QER_NODRAW;
				}
				else if ( string_equal_nocase( surfaceparm, "nonsolid" ) ) {
					m_nFlags |= QER_NONSOLID;
				}
				else if ( string_equal_nocase( surfaceparm, "water" ) ||
				          string_equal_nocase( surfaceparm, "lava" ) ||
				          string_equal_nocase( surfaceparm, "slime") ){
					m_nFlags |= QER_LIQUID;
				}
				else if ( string_equal_nocase( surfaceparm, "areaportal" ) ) {
					m_nFlags |= QER_AREAPORTAL;
				}
				else if ( string_equal_nocase( surfaceparm, "playerclip" ) ) {
					m_nFlags |= QER_CLIP;
				}
				else if ( string_equal_nocase( surfaceparm, "botclip" ) ) {
					m_nFlags |= QER_BOTCLIP;
				}
			}
		}
	}

	return true;
}

class Layer
{
public:
	LayerTypeId m_type;
	TextureExpression m_texture;
	BlendFunc m_blendFunc;
	bool m_clampToBorder;
	float m_alphaTest;
	float m_heightmapScale;

	Layer() : m_type( LAYER_NONE ), m_blendFunc( BLEND_ONE, BLEND_ZERO ), m_clampToBorder( false ), m_alphaTest( -1 ), m_heightmapScale( 0 ){
	}
};

std::list<CopiedString> g_shaderFilenames;

void ParseShaderFile( Tokeniser& tokeniser, const char* filename ){
	g_shaderFilenames.push_back( filename );
	filename = g_shaderFilenames.back().c_str();
	tokeniser.nextLine();
	for (;; )
	{
		const char* token = tokeniser.getToken();

		if ( token == 0 ) {
			break;
		}

		if ( string_equal( token, "table" ) ) {
			if ( tokeniser.getToken() == 0 ) {
				Tokeniser_unexpectedError( tokeniser, 0, "#table-name" );
				return;
			}
			if ( !Tokeniser_parseToken( tokeniser, "{" ) ) {
				return;
			}
			for (;; )
			{
				const char* option = tokeniser.getToken();
				if ( string_equal( option, "{" ) ) {
					for (;; )
					{
						const char* value = tokeniser.getToken();
						if ( string_equal( value, "}" ) ) {
							break;
						}
					}

					if ( !Tokeniser_parseToken( tokeniser, "}" ) ) {
						return;
					}
					break;
				}
			}
		}
		else
		{
			if ( string_equal( token, "guide" ) ) {
				parseTemplateInstance( tokeniser, filename );
			} else {
				CopiedString name;
				if (g_shaderLanguage == SHADERLANGUAGE_FTEQW) {
					parseTextureName(name, filename);
				} else {
					if ( !string_equal( token, "material" )
					  && !string_equal( token, "particle" )
					  && !string_equal( token, "skin" ) ) {
						tokeniser.ungetToken();
					}
					// first token should be the path + name.. (from base)
					if ( !Tokeniser_parseShaderName( tokeniser, name ) ) {
					}
				}

				ShaderTemplatePointer shaderTemplate( new ShaderTemplate() );
				shaderTemplate->setName( name.c_str() );

				g_shaders.insert( ShaderTemplateMap::value_type( shaderTemplate->getName(), shaderTemplate ) );

				bool result = false;
				switch (g_shaderLanguage) {
					case SHADERLANGUAGE_FTEQW:
					case SHADERLANGUAGE_QUAKE3:
						result = shaderTemplate->parseQuake3(tokeniser);
						break;
					case SHADERLANGUAGE_QUAKE4:
					case SHADERLANGUAGE_DOOM3:
						result = shaderTemplate->parseDoom3(tokeniser);
						break;
					case SHADERLANGUAGE_SOURCE:
						// not parsed here
						break;
				}

				if ( result ) {
					// do we already have this shader?
					if ( !g_shaderDefinitions.insert( ShaderDefinitionMap::value_type( shaderTemplate->getName(), ShaderDefinition( shaderTemplate.get(), ShaderArguments(), filename ) ) ).second ) {
#ifdef _DEBUG
						globalWarningStream() << "WARNING: shader " << shaderTemplate->getName() << " is already in memory, definition in " << filename << " ignored.\n";
#endif
					}
				}
				else
				{
					globalErrorStream() << "Error parsing shader " << shaderTemplate->getName() << '\n';
					return;
				}
			}
		}
	}
}

void parseGuideFile( Tokeniser& tokeniser, const char* filename ){
	tokeniser.nextLine();
	for (;; )
	{
		const char* token = tokeniser.getToken();

		if ( token == 0 ) {
			break;
		}

		if ( string_equal( token, "guide" ) ) {
			// first token should be the path + name.. (from base)
			ShaderTemplatePointer shaderTemplate( new ShaderTemplate );
			shaderTemplate->parseTemplate( tokeniser );
			if ( !g_shaderTemplates.insert( ShaderTemplateMap::value_type( shaderTemplate->getName(), shaderTemplate ) ).second ) {
				globalErrorStream() << "guide " << Quoted( shaderTemplate->getName() ) << ": already defined, second definition ignored\n";
			}
		}
		else if ( string_equal( token, "inlineGuide" ) ) {
			// skip entire inlineGuide definition
			std::size_t depth = 0;
			for (;; )
			{
				tokeniser.nextLine();
				token = tokeniser.getToken();
				if ( string_equal( token, "{" ) ) {
					++depth;
				}
				else if ( string_equal( token, "}" ) ) {
					if ( --depth == 0 ) {
						break;
					}
				}
			}
		}
	}
}

// texture name as the engine finds it: no extension, forward slashes, lower case, no leading slash
static std::string vmt_textureName( std::string_view value ){
	std::string name = string_to_lowercase( StringStream<64>( PathCleaned( PathExtensionless( std::string( value ).c_str() ) ) ).c_str() );
	name.erase( 0, name.find_first_not_of( '/' ) );
	return name;
}

// one frame of a VTF; the loader's environment is the frame number
static Image* loadVtfFrame( void* environment, const char* name ){
	ArchiveFile* file = GlobalFileSystem().openFile( StringStream<128>( name, ".vtf" ) );
	if ( file == nullptr )
		return nullptr;
	std::optional<vtfpp::VTF> vtf;
	{
		ScopedArchiveBuffer buffer( *file );
		vtf.emplace( std::span<const std::byte>( reinterpret_cast<const std::byte*>( buffer.buffer ), buffer.length ) );
	}
	file->release();
	const auto frame = static_cast<uint16_t>( reinterpret_cast<std::uintptr_t>( environment ) );
	if ( !vtf->hasImageData() || frame >= vtf->getFrameCount() )
		return nullptr;
	const auto data = vtf->getImageDataAsRGBA8888( 0, frame );
	if ( data.size() != std::size_t( vtf->getWidth() ) * vtf->getHeight() * 4 )
		return nullptr;
	auto* image = new RGBAImage( vtf->getWidth(), vtf->getHeight() );
	std::memcpy( image->getRGBAPixels(), data.data(), data.size() );
	return image;
}

// a water normal map frame as the light on its ripples: grey, brighter where they face the light, a glint where they
// mirror it; the fog colour tints it
static Image* loadVtfWaterShade( void* environment, const char* name ){
	Image* image = loadVtfFrame( environment, name );
	if ( image == nullptr )
		return nullptr;
	const Vector3 light = vector3_normalised( Vector3( -0.35f, -0.45f, 0.82f ) ), half = vector3_normalised( light + Vector3( 0, 0, 1 ) );
	byte* p = image->getRGBAPixels();
	for ( std::size_t i = 0, n = std::size_t( image->getWidth() ) * image->getHeight(); i < n; ++i, p += 4 ) {
		const Vector3 normal = vector3_normalised( Vector3( p[0] / 127.5f - 1, p[1] / 127.5f - 1, std::max( p[2] / 127.5f - 1, 0.05f ) ) );
		const float diffuse = std::clamp( float( 0.6f + 1.8f * ( vector3_dot( normal, light ) - light.z() ) ), 0.2f, 1.f );
		const float glint = 0.5f * std::pow( std::max( float( vector3_dot( normal, half ) ), 0.f ), 60.f );
		p[0] = p[1] = p[2] = byte( std::clamp( ( diffuse + glint ) * 255, 0.f, 255.f ) );
		p[3] = 255;
	}
	return image;
}

// $selfillum with $selfillummask: the base texture, its alpha the mask's brightness (sampled to the base's size); the
// environment is the mask's name
static Image* loadVtfSelfIllum( void* environment, const char* name ){
	Image* image = loadVtfFrame( nullptr, name );
	Image* mask = loadVtfFrame( nullptr, static_cast<const char*>( environment ) );
	if ( image != nullptr && mask != nullptr ) {
		const std::size_t w = image->getWidth(), h = image->getHeight(), mw = mask->getWidth(), mh = mask->getHeight();
		byte* p = image->getRGBAPixels();
		const byte* m = mask->getRGBAPixels();
		for ( std::size_t y = 0; y < h; ++y )
			for ( std::size_t x = 0; x < w; ++x ) {
				const byte* q = m + ( y * mh / h * mw + x * mw / w ) * 4;
				p[( y * w + x ) * 4 + 3] = byte( ( q[0] + q[1] + q[2] ) / 3 );
			}
	}
	if ( mask != nullptr )
		mask->release();
	return image;
}

// $detailblendmode 4 / 9 baked into the base as Source's TextureCombine does them, the detail's uv the base's times
// $detailscale: 4 (base over detail) lerps the base toward the detail by factor * ( 1 - base alpha ) and takes the
// detail's alpha; 9 masks the base alpha: lerp( a, a * detail alpha, factor ). The environment is the ShaderTemplate
// ponytail: at the base's resolution (a finer detail is averaged down, up to 4x4 texels a base texel) and for frame 0 of
// an animated base; a $detailscale that isn't whole seams at the base's tile edges
static Image* loadVtfDetailBlend( void* environment, const char* name ){
	const ShaderTemplate& shader = *static_cast<const ShaderTemplate*>( environment );
	Image* image = loadVtfFrame( nullptr, name );
	Image* detail = loadVtfFrame( nullptr, shader.m_detail.c_str() );
	if ( image != nullptr && detail != nullptr ) {
		const std::size_t w = image->getWidth(), h = image->getHeight(), dw = detail->getWidth(), dh = detail->getHeight();
		const float fx = dw * std::abs( shader.m_detailScale[0] ) / w, fy = dh * std::abs( shader.m_detailScale[1] ) / h; // detail texels a base texel
		const int kx = std::clamp( int( std::ceil( fx ) ), 1, 4 ), ky = std::clamp( int( std::ceil( fy ) ), 1, 4 );
		const float factor = shader.m_detailBlendFactor;
		byte* p = image->getRGBAPixels();
		const byte* d = detail->getRGBAPixels();
		for ( std::size_t y = 0; y < h; ++y )
			for ( std::size_t x = 0; x < w; ++x, p += 4 ) {
				float c[4] = { 0, 0, 0, 0 };
				for ( int j = 0; j < ky; ++j )
					for ( int i = 0; i < kx; ++i ) {
						const byte* q = d + ( std::size_t( ( y + ( j + .5f ) / ky ) * fy ) % dh * dw + std::size_t( ( x + ( i + .5f ) / kx ) * fx ) % dw ) * 4;
						for ( int k = 0; k < 4; ++k )
							c[k] += q[k] / ( 255.f * kx * ky );
					}
				const float a = p[3] / 255.f;
				if ( shader.m_detailBake == 4 ) {
					const float f = factor * ( 1 - a );
					for ( int k = 0; k < 3; ++k )
						p[k] = byte( std::clamp( p[k] + f * ( c[k] * 255 - p[k] ), 0.f, 255.f ) );
					p[3] = byte( c[3] * 255 );
				}
				else
					p[3] = byte( std::clamp( ( a + factor * ( a * c[3] - a ) ) * 255, 0.f, 255.f ) );
			}
	}
	if ( detail != nullptr )
		detail->release();
	return image;
}

qtexture_t* CShader::getFrame( float time ) const {
	// AnimatedTexture's animatedtextureframerate (m_frameRate); sprites/ play their frames as env_sprite's default
	// framerate does
	// ponytail: 10 fps for every sprite: an env_sprite's own framerate key can't reach its material (getFrame has no
	// entity; the entity module would have to ask for a per-rate material variant, as "|tint" is for rendercolor)
	const float rate = m_template.m_frameRate > 0 ? m_template.m_frameRate
	                 : string_equal_prefix_nocase( m_template.m_textureName.c_str(), StringStream<64>( g_texturePrefix, "sprites/" ) ) ? 10.f : 0.f;
	if ( rate <= 0 )
		return nullptr;
	if ( !m_framesLoaded ) {
		m_framesLoaded = true;
		uint16_t count = 0;
		if ( ArchiveFile* file = GlobalFileSystem().openFile( StringStream<128>( m_template.m_textureName.c_str(), ".vtf" ) ) ) {
			{
				ScopedArchiveBuffer buffer( *file );
				count = vtfpp::VTF( std::span<const std::byte>( reinterpret_cast<const std::byte*>( buffer.buffer ), buffer.length ), true ).getFrameCount();
			}
			file->release();
		}
		for ( uint16_t i = 0; count > 1 && i < count; ++i )
			m_frames.push_back( GlobalTexturesCache().capture( LoadImageCallback( reinterpret_cast<void*>( std::uintptr_t( i ) ), m_template.m_waterShade ? loadVtfWaterShade : loadVtfFrame ), m_template.m_textureName.c_str() ) );
	}
	if ( m_frames.empty() )
		return nullptr;
	return m_frames[std::size_t( std::max( 0.f, time ) * rate ) % m_frames.size()];
}

// textures a material may be shown with, best first: the editor texture, the base textures (sky ones too),
// those of a $material it refers to (subrect decals), then any other texture key (water, refract...)
template<typename Element>
static void vmt_textureCandidates( const Element& root, int depth, std::vector<std::string>& out ){
	for ( const char* key : { "%tooltexture", "$basetexture", "$hdrcompressedtexture", "$hdrbasetexture", "$basetexture2" } )
		if ( auto& e = root[key]; e && !e.getValue().empty() )
			out.push_back( vmt_textureName( e.getValue() ) );
	if ( auto& material = root["$material"]; material && depth < 2 ) {
		if ( ArchiveFile* file = GlobalFileSystem().openFile( std::format( "materials/{}.vmt", vmt_textureName( material.getValue() ) ).c_str() ) ) {
			ScopedArchiveBuffer buffer( *file );
			kvpp::KV1 kv1( std::string_view( (char*)buffer.buffer, (char*)buffer.buffer + buffer.length ) );
			if ( kv1.getChildCount() > 0 )
				vmt_textureCandidates( kv1[0], depth + 1, out );
			file->release();
		}
	}
	for ( const auto& child : root ) {
		if ( child.getChildCount() > 0 )
			vmt_textureCandidates( child, depth, out ); // fallback blocks like "LightmappedGeneric_DX9"
		else if ( child.getKey().starts_with( '$' ) && !child.getValue().empty() )
			out.push_back( vmt_textureName( child.getValue() ) );
	}
}

void ParseSourceShaderFile( ArchiveFile* file, const char* filename ){
	g_shaderFilenames.push_back( filename );
	filename = g_shaderFilenames.back().c_str();

	ScopedArchiveBuffer buffer(*file);

	std::string_view kv1Data((char *)buffer.buffer, (char *)buffer.buffer + buffer.length);

	kvpp::KV1 kv1(kv1Data);

	auto& vmtBaseTexture = kv1[0]["$basetexture"];
	auto shaderName = StringStream<64>( PathCleaned( PathExtensionless( filename ) ) );

	// show the first texture that exists; with none the material is still defined and shows as missing its image
	std::vector<std::string> candidates;
	vmt_textureCandidates( kv1[0], 0, candidates );
	std::string waterNormal;
	if ( sourcepp::string::iequals( kv1[0].getKey(), "water" ) ) {
		candidates.insert( candidates.begin(), "dev/water" ); // what the DX70 fallbacks show, tinted below
		if ( auto& normal = kv1[0]["$normalmap"]; normal && !normal.getValue().empty() ) // its ripples, shaded (loadVtfWaterShade)
			candidates.insert( candidates.begin(), waterNormal = vmt_textureName( normal.getValue() ) );
	}
	std::string baseTextureName;
	for ( const auto& candidate : candidates ) {
		if ( !string_equal_prefix( candidate.c_str(), "_rt_" )
		  && !string_empty( GlobalFileSystem().findFile( std::format( "{}{}.vtf", g_texturePrefix, candidate ).c_str() ) ) ) {
			baseTextureName = candidate;
			break;
		}
	}
	if ( baseTextureName.empty() )
		baseTextureName = candidates.empty() ? std::string( shaderName.c_str() ) : candidates.front();
	auto baseTextureNameCleaned = StringStream<64>( PathCleaned( PathExtensionless( baseTextureName.c_str() ) ) );

	ShaderTemplatePointer shaderTemplate( new ShaderTemplate() );
	shaderTemplate->setName( string_to_lowercase(shaderName.c_str()) );
	shaderTemplate->m_waterShade = !waterNormal.empty() && baseTextureName == waterNormal;

	g_shaders.insert( ShaderTemplateMap::value_type( shaderTemplate->getName(), shaderTemplate ) );

	shaderTemplate->m_textureName = std::format("{}{}", g_texturePrefix, string_to_lowercase(baseTextureNameCleaned.c_str()));
	if ( string_equal_suffix( shaderTemplate->getName(), "tools/toolsskybox" ) || string_equal_suffix( shaderTemplate->getName(), "tools/toolsskybox2d" ) )
		shaderTemplate->m_skyBox = "*sourcesky"; // the map's skyname, as the game draws it

	// a Subrect decal is the $Pos/$Size piece of the sheet its $Material names, and that sheet has the blend keys
	std::string sheetText;
	std::optional<kvpp::KV1<std::string_view>> sheet;
	if ( sourcepp::string::iequals( kv1[0].getKey(), "subrect" ) ) {
		if ( auto& material = kv1[0]["$material"] )
			if ( ArchiveFile* sheetFile = GlobalFileSystem().openFile( std::format( "materials/{}.vmt", vmt_textureName( material.getValue() ) ).c_str() ) ) {
				ScopedArchiveBuffer sheetBuffer( *sheetFile );
				sheetText.assign( reinterpret_cast<const char*>( sheetBuffer.buffer ), sheetBuffer.length );
				sheetFile->release();
				sheet.emplace( sheetText );
				if ( sheet->getChildCount() == 0 )
					sheet.reset();
			}
		auto& pos = kv1[0]["$pos"];
		auto& size = kv1[0]["$size"];
		if ( pos && size ) {
			float* r = shaderTemplate->m_subrect;
			if ( std::sscanf( std::string( pos.getValue() ).c_str(), "%f %f", &r[0], &r[1] ) != 2
			  || std::sscanf( std::string( size.getValue() ).c_str(), "%f %f", &r[2], &r[3] ) != 2 )
				std::fill_n( r, 4, 0.f );
		}
	}
	const auto vmtValue = [&]( const char* key ) -> std::optional<std::string> {
		if ( auto& e = kv1[0][key] )
			return std::string( e.getValue() );
		if ( sheet )
			if ( auto& e = ( *sheet )[0][key] )
				return std::string( e.getValue() );
		return std::nullopt;
	};
	const auto vmtOn = [&]( const char* key ){
		const auto v = vmtValue( key );
		return v && ( sourcepp::string::iequals( *v, "true" ) || std::atof( v->c_str() ) != 0 );
	};
	const std::string_view vmtShader = sheet ? ( *sheet )[0].getKey() : kv1[0].getKey();

	if ( vmtOn( "$alphatest" ) )  {
		const auto ref = vmtValue( "$alphatestreference" );
		shaderTemplate->m_AlphaFunc = IShader::eGEqual;
		shaderTemplate->m_AlphaRef = ref ? std::atof( ref->c_str() ) : 0.5;
		shaderTemplate->m_nFlags |= QER_ALPHATEST;
	} else if ( vmtOn( "$additive" ) ) { // black adds nothing: textures without alpha (light casts, glows, shore waves)
		// with $translucent / $vertexalpha the alpha is the shape (smoke sprites): src * alpha + dst
		shaderTemplate->m_vmtBlend = vmtOn( "$translucent" ) || vmtOn( "$vertexalpha" ) ? ShaderTemplate::eBlendAddAlpha : ShaderTemplate::eBlendAdd;
		shaderTemplate->m_nFlags |= QER_TRANS;
	} else if ( vmtOn( "$addself" ) ) { // SpriteCard fire and glows: the alpha-shaped texture adds to what's behind
		shaderTemplate->m_vmtBlend = ShaderTemplate::eBlendAddAlpha;
		shaderTemplate->m_nFlags |= QER_TRANS;
	} else if ( vmtValue( "$alpha" ) || vmtOn( "$translucent" ) || vmtOn( "$vertexalpha" ) ) {
		const auto alpha = vmtValue( "$alpha" );
		shaderTemplate->m_fTrans = alpha ? std::atof( alpha->c_str() ) : 1;
		shaderTemplate->m_nFlags |= QER_TRANS;
	} else if ( sourcepp::string::iequals( vmtShader, "decalmodulate" ) ) {
		// result = surface * texture * 2: mid grey leaves the surface as it is; the texture alpha cuts the shape out, as
		// the game's DecalModulate alpha-tests it (> 0) rather than fading by it
		shaderTemplate->m_vmtBlend = ShaderTemplate::eBlendModulate2x;
		shaderTemplate->m_AlphaFunc = IShader::eGreater;
		shaderTemplate->m_AlphaRef = 0;
		shaderTemplate->m_nFlags |= QER_TRANS | QER_ALPHATEST;
	} else if ( sourcepp::string::iequals( vmtShader, "spritecard" ) ) { // particles blend by their texture alpha
		shaderTemplate->m_nFlags |= QER_TRANS;
	} else if ( sourcepp::string::iequals( vmtShader, "sprite" ) ) {
		// editor sprites (env_cubemap, info_target...) rely on the texture alpha without $translucent
		shaderTemplate->m_AlphaFunc = IShader::eGEqual;
		shaderTemplate->m_AlphaRef = 0.5;
		shaderTemplate->m_nFlags |= QER_ALPHATEST;
	}

	// a colour key, "[r g b]" floats or "{r g b}" bytes, as 0-1 floats
	const auto vmtColour = [&]( const char* key, float c[3] ){
		const auto text = vmtValue( key );
		if ( !text || text->find_first_of( "{[" ) == std::string::npos
		  || std::sscanf( text->c_str() + text->find_first_of( "{[" ) + 1, "%f %f %f", &c[0], &c[1], &c[2] ) != 3 )
			return false;
		if ( text->find( '{' ) != std::string::npos )
			for ( int i = 0; i < 3; ++i )
				c[i] /= 255;
		return true;
	};

	// water: its $normalmap shaded as ripples (loadVtfWaterShade, scrolled by its TextureScroll on $bumptransform) in the
	// $fogcolor, as opaque as $fogstart / $fogend make the fog over a typical depth; the renderer blends it toward
	// getMaterialInfo( "reflection" ), $reflecttint times a light grey, by a Fresnel term (as Source's water_ps2x does).
	// With a $refracttexture and GLSL the renderer draws it per pixel instead (WaterProgram): the view behind refracted,
	// the sky reflected, from "refraction", "reflecttint" and "fogrange"
	// ponytail: without those, 64 units of water stand for the depth under each pixel, a light grey for what it mirrors
	if ( sourcepp::string::iequals( vmtShader, "water" ) ) {
		float fog[3] = { 0.3f, 0.45f, 0.6f }, reflect[3] = { 1, 1, 1 }, refract[3] = { 1, 1, 1 };
		vmtColour( "$fogcolor", fog );
		vmtColour( "$reflecttint", reflect );
		vmtColour( "$refracttint", refract );
		shaderTemplate->m_info["reflecttint"] = std::format( "{} {} {}", reflect[0], reflect[1], reflect[2] );
		if ( vmtValue( "$refracttexture" ) )
			shaderTemplate->m_info["refraction"] = std::format( "{} {} {} {}", refract[0], refract[1], refract[2], std::atof( vmtValue( "$refractamount" ).value_or( "0" ).c_str() ) );
		std::copy_n( fog, 3, shaderTemplate->m_tint );
		const float start = std::atof( vmtValue( "$fogstart" ).value_or( "0" ).c_str() ), end = std::atof( vmtValue( "$fogend" ).value_or( "0" ).c_str() );
		shaderTemplate->m_info["fogrange"] = std::format( "{} {}", start, end );
		shaderTemplate->m_fTrans = end > start ? std::clamp( ( 64 - start ) / ( end - start ), 0.6f, 1.f ) : 1; // at least 0.6: shallow water stays visible to edit
		shaderTemplate->m_info["reflection"] = std::format( "{} {} {}", 0.75f * reflect[0], 0.75f * reflect[1], 0.75f * reflect[2] );
		shaderTemplate->m_nFlags |= QER_TRANS;
	}

	if ( auto& scale = kv1[0]["$decalscale"] ) {
		shaderTemplate->m_decalScale = scale.getValue<float>();
	}

	// $color / $color2: the texture times this
	std::copy_n( shaderTemplate->m_tint, 3, shaderTemplate->m_baseTint );
	for ( const char* key : { "$color", "$color2" } )
		if ( float c[3]; vmtColour( key, c ) )
			for ( int i = 0; i < 3; ++i )
				shaderTemplate->m_tint[i] *= std::clamp( c[i], 0.f, 4.f );

	// $selfillum's mask (getSelfIllum), else the base alpha
	if ( const auto mask = vmtValue( "$selfillummask" ); mask && vmtOn( "$selfillum" ) )
		shaderTemplate->m_selfIllumMask = std::format( "{}{}", g_texturePrefix, vmt_textureName( *mask ) ).c_str();

	// $basetexturetransform "center .5 .5 scale 1 1 rotate 0 translate 0 0": p' = R S ( p - center ) + center + translate
	if ( const auto transform = vmtValue( "$basetexturetransform" ) ) {
		float cx = .5f, cy = .5f, sx = 1, sy = 1, rotate = 0, tx = 0, ty = 0;
		std::string lower = *transform;
		std::transform( lower.begin(), lower.end(), lower.begin(), ::tolower );
		std::istringstream in( lower );
		for ( std::string word; in >> word; ) {
			if ( word == "center" ) in >> cx >> cy;
			else if ( word == "scale" ) in >> sx >> sy;
			else if ( word == "rotate" ) in >> rotate;
			else if ( word == "translate" ) in >> tx >> ty;
		}
		const float angle = rotate * c_pi / 180, cs = std::cos( angle ), sn = std::sin( angle );
		float* m = shaderTemplate->m_texTransform;
		m[0] = cs * sx; m[1] = sn * sx; m[2] = -sn * sy; m[3] = cs * sy;
		m[4] = cx + tx - ( m[0] * cx + m[2] * cy );
		m[5] = cy + ty - ( m[1] * cx + m[3] * cy );
		shaderTemplate->m_hasTexTransform = !( m[0] == 1 && m[1] == 0 && m[2] == 0 && m[3] == 1 && m[4] == 0 && m[5] == 0 );
	}

	// proxies: TextureScroll on the base transform, AnimatedTexture on the base texture, chains into TextureTransform and
	// into $color / $color2 / $alpha (run each frame the material is drawn moving, getTexMatrix / getColour)
	if ( auto& proxies = kv1[0]["proxies"] ) {
		const auto lower = []( std::string_view text ){ std::string out( text ); std::ranges::transform( out, out.begin(), ::tolower ); return out; };
		for ( const auto& proxy : proxies.getChildren() ) {
			ShaderTemplate::Proxy p{ lower( proxy.getKey() ), "", {} };
			for ( const auto& param : proxy.getChildren() )
				p.params[lower( param.getKey() )] = lower( param.getValue() );
			p.result = p.params["resultvar"];
			shaderTemplate->m_proxies.push_back( std::move( p ) );
		}
		auto& list = shaderTemplate->m_proxies;
		const auto writes = [&]( const char* var ){
			return std::ranges::any_of( list, [&]( const auto& p ){ return p.result.substr( 0, p.result.find( '[' ) ) == var; } );
		};
		shaderTemplate->m_proxyTransform = std::ranges::any_of( list, []( const auto& p ){ return p.type == "texturetransform" && p.result == "$basetexturetransform"; } );
		// only when every proxy is one runProxies runs (or leaves no colour behind): a game-only one (PlayerProximity,
		// EntityRandom...) would leave its input as written, often 0, and black the material out or hide it
		static const std::set<std::string> run{ "texturetransform", "linearramp", "sine", "add", "subtract", "multiply", "divide", "equals", "clamp",
		                                        "lessorequal", "uniformnoise", "texturescroll", "animatedtexture", "waterlod" };
		shaderTemplate->m_proxyColour = ( writes( "$color" ) || writes( "$color2" ) || writes( "$alpha" ) )
		                             && std::ranges::all_of( list, []( const auto& p ){ return run.contains( p.type ); } );
		if ( shaderTemplate->m_proxyColour && writes( "$alpha" ) && ( shaderTemplate->m_nFlags & ( QER_TRANS | QER_ALPHATEST ) ) == 0 )
			shaderTemplate->m_nFlags |= QER_TRANS; // a moving $alpha below 1 makes the game draw it translucent
		if ( !shaderTemplate->m_proxyTransform && !shaderTemplate->m_proxyColour )
			list.clear();
		else
			for ( const auto& e : kv1[0].getChildren() )
				if ( e.getKey().starts_with( '$' ) ) {
					std::array<float, 4> v{};
					const std::string text( e.getValue() );
					const int n = std::sscanf( text.c_str() + std::min( text.find_first_not_of( " [{" ), text.size() ), "%f %f %f %f", &v[0], &v[1], &v[2], &v[3] );
					for ( int i = std::max( n, 1 ); i < 4 && n == 1; ++i )
						v[i] = v[0];
					if ( text.find( '{' ) != std::string::npos )
						for ( float& f : v )
							f /= 255;
					shaderTemplate->m_vars[lower( e.getKey() )] = v;
				}
	}
	if ( auto& proxies = kv1[0]["proxies"] )
		for ( const auto& proxy : proxies.getChildren() ) {
			const auto value = [&]( const char* key ) -> std::string {
				auto& e = proxy[key];
				return e ? std::string( e.getValue() ) : std::string();
			};
			if ( sourcepp::string::iequals( proxy.getKey(), "texturescroll" ) && sourcepp::string::iequals( value( "texturescrollvar" ), "$basetexturetransform" ) ) {
				shaderTemplate->m_scroll[0] = std::atof( value( "texturescrollrate" ).c_str() );
				shaderTemplate->m_scroll[1] = std::atof( value( "texturescrollangle" ).c_str() );
				const std::string scale = value( "texturescale" );
				shaderTemplate->m_scroll[2] = scale.empty() ? 1 : std::atof( scale.c_str() );
			}
			if ( sourcepp::string::iequals( proxy.getKey(), "animatedtexture" ) && sourcepp::string::iequals( value( "animatedtexturevar" ), shaderTemplate->m_waterShade ? "$normalmap" : "$basetexture" ) ) {
				const std::string rate = value( "animatedtextureframerate" );
				shaderTemplate->m_frameRate = rate.empty() ? 15 : std::max( 0.0, std::atof( rate.c_str() ) ); // the proxy's default: 15 fps
			}
			if ( shaderTemplate->m_waterShade && sourcepp::string::iequals( proxy.getKey(), "texturescroll" ) && sourcepp::string::iequals( value( "texturescrollvar" ), "$bumptransform" ) ) {
				shaderTemplate->m_scroll[0] = std::atof( value( "texturescrollrate" ).c_str() );
				shaderTemplate->m_scroll[1] = std::atof( value( "texturescrollangle" ).c_str() );
				shaderTemplate->m_scroll[2] = 1;
			}
		}

	// $detail: drawn over the base, its uv the base uv times $detailscale, by $detailblendfactor; $detailblendmode
	// 0 modulate 2x, 1 / 5 add, 2 / 3 blend over, 8 multiply (the renderer's detail pass); 4 and 9 need the base alpha,
	// which a pass over the drawn base hasn't: baked into the base texture (loadVtfDetailBlend)
	// ponytail: 3 also fades by the detail's alpha; 6 adds without its threshold band; 7 (two patterns picked by the base
	// alpha) and the ssbump 10 / 11 modulate 2x by the detail's rgb
	if ( const auto detail = vmtValue( "$detail" ) ) {
		if ( const int mode = std::atoi( vmtValue( "$detailblendmode" ).value_or( "0" ).c_str() ); mode == 4 || mode == 9 ) {
			shaderTemplate->m_detailBake = mode;
			shaderTemplate->m_detailBlendFactor = std::clamp( float( std::atof( vmtValue( "$detailblendfactor" ).value_or( "1" ).c_str() ) ), 0.f, 1.f );
		}
		shaderTemplate->m_detail = std::format( "{}{}", g_texturePrefix, string_to_lowercase( StringStream<64>( PathCleaned( PathExtensionless( vmt_textureName( *detail ).c_str() ) ) ).c_str() ) ).c_str();
		if ( const auto scale = vmtValue( "$detailscale" ) ) {
			float s[2];
			const int n = std::sscanf( scale->c_str() + std::min( scale->find_first_not_of( " [{" ), scale->size() ), "%f %f", &s[0], &s[1] );
			if ( n >= 1 ) {
				shaderTemplate->m_detailScale[0] = s[0];
				shaderTemplate->m_detailScale[1] = n == 2 ? s[1] : s[0];
			}
		}
	}

	std::string shaderKey( vmtShader );
	std::transform( shaderKey.begin(), shaderKey.end(), shaderKey.begin(), ::tolower );
	shaderTemplate->m_info["shader"] = shaderKey;
	for ( const char* key : { "%keywords", "$surfaceprop", "$selfillum", "$detailblendmode", "$detailblendfactor" } )
		if ( const auto value = vmtValue( key ) )
			shaderTemplate->m_info[key] = *value;

	// displacement blends: the layers by name (the editor shows %tooltexture, a blend draws the layers themselves)
	if ( kv1[0]["$basetexture2"] && vmtBaseTexture ) {
		for ( int layer = 0; layer < 4; ++layer ) {
			const std::string key = layer == 0 ? "$basetexture" : "$basetexture" + std::to_string( layer + 1 );
			if ( !kv1[0][key] )
				break;
			const std::string name( kv1[0][key].getValue() );
			shaderTemplate->m_blendLayers[layer] = std::format( "{}{}", g_texturePrefix,
				string_to_lowercase( StringStream<64>( PathCleaned( PathExtensionless( name.c_str() ) ) ).c_str() ) ).c_str();
			const std::string n = std::to_string( layer + 1 );
			int field = 0;
			for ( const std::string& key : { "$texture" + n + "_lumstart", "$texture" + n + "_lumend", "$texture" + n + "_blendstart",
			                                 "$texture" + n + "_blendend", "$lumblendfactor" + n } ) {
				if ( auto& value = kv1[0][key] )
					shaderTemplate->m_blendLum[layer][field] = std::clamp( float( std::atof( std::string( value.getValue() ).c_str() ) ), 0.f, 1.f );
				++field;
			}
			if ( auto& uvscale = kv1[0]["$texture" + std::to_string( layer + 1 ) + "_uvscale"] ) {
				float s[2];
				if ( sscanf( std::string( uvscale.getValue() ).c_str(), " [%f %f]", &s[0], &s[1] ) == 2 )
					std::copy_n( s, 2, shaderTemplate->m_blendScales[layer] );
			}
		}
		shaderTemplate->m_multiBlend = sourcepp::string::iequals( kv1[0].getKey(), "lightmapped_4wayblend" );
	}

	if ( kv1[0]["%compiledetail"] ) {
		shaderTemplate->m_nFlags |= QER_NOCARVE;
	}

	if ( kv1[0]["%compileclip"] || kv1[0]["%compilenpcclip"] || kv1[0]["%playerclip"] ) {
		shaderTemplate->m_nFlags |= QER_CLIP;
	}

	if ( kv1[0]["%compilesky"] || kv1[0]["%compile2dsky"] ) {
		shaderTemplate->m_nFlags |= QER_SKY;
	}

	if ( kv1[0]["%compilefog"] ) {
		shaderTemplate->m_nFlags |= QER_FOG;
	}

	if ( kv1[0]["%compilewater"] ) {
		shaderTemplate->m_nFlags |= QER_LIQUID;
	}

	if ( kv1[0]["%compilenodraw"] || kv1[0]["%compileskip"] ) {
		shaderTemplate->m_nFlags |= QER_NODRAW;
	}

	if ( kv1[0]["$nocull"] ) {
		shaderTemplate->m_Cull = IShader::eCullNone;
		shaderTemplate->m_nFlags |= QER_CULL;
	}

	if ( kv1[0]["%rectanglemap"] ) {
		std::string hotSpotDefName = std::format("{}{}.rect", g_shadersDirectory, kv1[0]["%rectanglemap"].getValue());
		shaderTemplate->setHotSpotDefName(hotSpotDefName.c_str());
	}

	g_shaderDefinitions.insert( ShaderDefinitionMap::value_type( shaderTemplate->getName(), ShaderDefinition( shaderTemplate.get(), ShaderArguments(), filename ) ) );
}

void LoadShaderFile( const char* filename ){
	// we do something totally different with source vmts
	if (g_shaderLanguage == SHADERLANGUAGE_SOURCE) {
		ArchiveFile* f = GlobalFileSystem().openFile( filename );
		ParseSourceShaderFile( f, filename );
		f->release();
		return;
	}

	ArchiveTextFile* file = GlobalFileSystem().openTextFile( filename );

	if ( file != 0 ) {
		globalOutputStream() << "Parsing shaderfile " << filename << '\n';

		Tokeniser& tokeniser = GlobalScriptLibrary().m_pfnNewScriptTokeniser( file->getInputStream() );

		ParseShaderFile( tokeniser, filename );

		tokeniser.release();
		file->release();
	}
	else
	{
		globalWarningStream() << "Unable to read shaderfile " << filename << '\n';
	}
}

void loadGuideFile( const char* filename ){
	const auto fullname = StringStream( "guides/", filename );
	ArchiveTextFile* file = GlobalFileSystem().openTextFile( fullname );

	if ( file != 0 ) {
		globalOutputStream() << "Parsing guide file " << fullname << '\n';

		Tokeniser& tokeniser = GlobalScriptLibrary().m_pfnNewScriptTokeniser( file->getInputStream() );

		parseGuideFile( tokeniser, fullname );

		tokeniser.release();
		file->release();
	}
	else
	{
		globalWarningStream() << "Unable to read guide file " << fullname << '\n';
	}
}

CShader* Try_Shader_ForName( const char* name ){
	{
		shaders_t::iterator i = g_ActiveShaders.find( name );
		if ( i != g_ActiveShaders.end() ) {
			return ( *i ).second;
		}
	}
	// active shader was not found

	// "<material>|tint r g b": the material tinted (a model entity's rendercolor), its own shader on the same definition
	if ( const char* tint = strstr( name, "|tint " ) ) {
		const std::string base( name, tint );
		Try_Shader_ForName( base.c_str() ); // makes its definition
		ShaderDefinitionMap::iterator i = g_shaderDefinitions.find( base.c_str() );
		if ( i != g_shaderDefinitions.end() ) {
			ShaderPointer pShader( new CShader( ( *i ).second ) );
			std::sscanf( tint + 6, "%f %f %f", &pShader->m_tintScale[0], &pShader->m_tintScale[1], &pShader->m_tintScale[2] );
			pShader->setName( name );
			g_ActiveShaders.insert( shaders_t::value_type( name, pShader ) );
			g_ActiveShadersChangedNotify();
			return pShader;
		}
	}

	// find matching shader definition
	ShaderDefinitionMap::iterator i = g_shaderDefinitions.find( name );
	if ( i == g_shaderDefinitions.end() ) {
		// shader definition was not found

		// create new shader definition from default shader template
		ShaderTemplatePointer shaderTemplate( new ShaderTemplate() );
		shaderTemplate->CreateDefault( name );
		g_shaderTemplates.insert( ShaderTemplateMap::value_type( shaderTemplate->getName(), shaderTemplate ) );

		i = g_shaderDefinitions.insert( ShaderDefinitionMap::value_type( name, ShaderDefinition( shaderTemplate.get(), ShaderArguments(), "" ) ) ).first;
	}

	// create shader from existing definition
	ShaderPointer pShader( new CShader( ( *i ).second ) );
	pShader->setName( name );
	g_ActiveShaders.insert( shaders_t::value_type( name, pShader ) );
	g_ActiveShadersChangedNotify();
	return pShader;
}

IShader *Shader_ForName( const char *name ){
	ASSERT_NOTNULL( name );

	IShader *pShader = Try_Shader_ForName( name );
	pShader->IncRef();
	return pShader;
}




// the list of scripts/*.shader files we need to work with
// those are listed in shaderlist file
std::vector<CopiedString> l_shaderfiles;

/*
   ==================
   DumpUnreferencedShaders
   useful function: dumps the list of .shader files that are not referenced to the console
   ==================
 */
void IfFound_dumpUnreferencedShader( bool& bFound, const char* filename ){
	bool listed = false;

	for ( const CopiedString& sh : l_shaderfiles )
	{
		if ( !strcmp( sh.c_str(), filename ) ) {
			listed = true;
			break;
		}
	}

	if ( !listed ) {
		if ( !bFound ) {
			bFound = true;
			globalOutputStream() << "Following shader files are not referenced in any shaderlist.txt:\n";
		}
		globalOutputStream() << '\t' << filename << '\n';
	}
}
typedef ReferenceCaller<bool, void(const char*), IfFound_dumpUnreferencedShader> IfFoundDumpUnreferencedShaderCaller;

void DumpUnreferencedShaders(){
	bool bFound = false;
	GlobalFileSystem().forEachFile( g_shadersDirectory, g_shadersExtension, IfFoundDumpUnreferencedShaderCaller( bFound ) );
}

void ShaderList_addShaderFile( const char* dirstring ){
	bool found = false;

	for ( const CopiedString& sh : l_shaderfiles )
	{
		if ( string_equal_nocase( dirstring, sh.c_str() ) ) {
			found = true;
			globalOutputStream() << "duplicate entry " << Quoted( sh ) << " in shaderlist.txt\n";
			break;
		}
	}

	if ( !found ) {
		l_shaderfiles.emplace_back( dirstring );
	}
}

/*
   ==================
   BuildShaderList
   build a CStringList of shader names
   ==================
 */
void BuildShaderList( TextInputStream& shaderlist ){
	Tokeniser& tokeniser = GlobalScriptLibrary().m_pfnNewSimpleTokeniser( shaderlist );
	StringOutputStream shaderFile( 64 );
	for( const char* token; tokeniser.nextLine(), token = tokeniser.getToken(); )
	{
		// each token should be a shader filename
		shaderFile( token );
		if( !path_extension_is( token, g_shadersExtension ) )
			shaderFile << '.' << g_shadersExtension;

		ShaderList_addShaderFile( shaderFile );
	}
	tokeniser.release();
}

void ShaderList_addFromArchive( const char *archivename ){
	const char *shaderpath = GlobalRadiant().getGameDescriptionKeyValue( "shaderpath" );
	if ( string_empty( shaderpath ) ) {
		return;
	}

	Archive *archive = GlobalFileSystem().getArchive( archivename, false );
	if ( archive ) {
		ArchiveTextFile *file = archive->openTextFile( StringStream<64>( DirectoryCleaned( shaderpath ), "shaderlist.txt" ) );
		if ( file ) {
			globalOutputStream() << "Found shaderlist.txt in " << archivename << '\n';
			BuildShaderList( file->getInputStream() );
			file->release();
		}
	}
}

#include "stream/filestream.h"

bool shaderlist_findOrInstall( const char* enginePath, const char* toolsPath, const char* shaderPath, const char* gamename ){
	const auto absShaderList = StringStream( enginePath, gamename, '/', shaderPath, "shaderlist.txt" );
	if ( file_exists( absShaderList ) ) {
		return true;
	}
	{
		const auto directory = StringStream( enginePath, gamename, '/', shaderPath );
		if ( !file_exists( directory ) && !Q_mkdir( directory ) ) {
			return false;
		}
	}
	{
		const auto defaultShaderList = StringStream( toolsPath, gamename, '/', "default_shaderlist.txt" );
		if ( file_exists( defaultShaderList ) ) {
			return file_copy( defaultShaderList, absShaderList );
		}
	}
	return false;
}

void Shaders_Load(){
	if ( g_shaderLanguage == SHADERLANGUAGE_QUAKE4 ) {
		GlobalFileSystem().forEachFile( "guides/", "guide", makeCallbackF( loadGuideFile ), 0 );
	}

	const char* shaderPath = GlobalRadiant().getGameDescriptionKeyValue( "shaderpath" );
	if ( !string_empty( shaderPath ) ) {
		const auto path = StringStream<64>( DirectoryCleaned( shaderPath ) );

		if ( g_useShaderList ) {
			// preload shader files that have been listed in shaderlist.txt
			const char* basegame = GlobalRadiant().getRequiredGameDescriptionKeyValue( "basegame" );
			const char* gamename = GlobalRadiant().getGameName();
			const char* enginePath = GlobalRadiant().getEnginePath();
			const char* toolsPath = GlobalRadiant().getGameToolsPath();

			bool isMod = !string_equal( basegame, gamename );

			if ( !isMod || !shaderlist_findOrInstall( enginePath, toolsPath, path, gamename ) ) {
				gamename = basegame;
				shaderlist_findOrInstall( enginePath, toolsPath, path, gamename );
			}

			GlobalFileSystem().forEachArchive( makeCallbackF( ShaderList_addFromArchive ), false, true );
			if( !l_shaderfiles.empty() ){
				DumpUnreferencedShaders();
			}
			else{
				globalOutputStream() << "No shaderlist.txt found: loading all shaders\n";
				GlobalFileSystem().forEachFile( path, g_shadersExtension, makeCallbackF( ShaderList_addShaderFile ), 99 );
			}
		}
		else
		{
			GlobalFileSystem().forEachFile( path, g_shadersExtension, makeCallbackF( ShaderList_addShaderFile ), 99 );
		}

		StringOutputStream shadername( 256 );
		for( const CopiedString& sh : l_shaderfiles )
		{
			LoadShaderFile( shadername( path, sh ) );
		}
	}

	//StringPool_analyse( ShaderPool::instance() );
}

void Shaders_Free(){
	FreeShaders();
	l_shaderfiles.clear();
	g_shaderFilenames.clear();
}

ModuleObservers g_observers;

std::size_t g_shaders_unrealised = 1; // wait until filesystem and is realised before loading anything
bool Shaders_realised(){
	return g_shaders_unrealised == 0;
}
void Shaders_Realise(){
	if ( --g_shaders_unrealised == 0 ) {
		Shaders_Load();
		g_observers.realise();
	}
}
void Shaders_Unrealise(){
	if ( ++g_shaders_unrealised == 1 ) {
		g_observers.unrealise();
		Shaders_Free();
	}
}

void Shaders_Refresh(){
	Shaders_Unrealise();
	Shaders_Realise();
}

// one Source material read again: its active shaders (and "|tint" variants) let go of their textures, its template takes
// the file's new values in place (they hold references to it), and they load again; a new file just becomes a definition.
// ponytail: blend mode ($additive...) is fixed at a shader's construction, so a changed one shows after a full refresh
void Shaders_Reload( const char* name ){
	if ( g_shaderLanguage != SHADERLANGUAGE_SOURCE )
		return;
	const auto filename = StringStream( name, ".vmt" );
	ArchiveFile* file = GlobalFileSystem().openFile( filename );
	if ( file == nullptr )
		return;
	const CopiedString key = string_to_lowercase( StringStream<64>( PathCleaned( name ) ).c_str() );
	std::vector<CShader*> users;
	for ( const auto& [ shaderName, shader ] : g_ActiveShaders )
		if ( string_equal_nocase( shaderName.c_str(), key.c_str() ) || string_equal_prefix_nocase( shaderName.c_str(), StringStream( key.c_str(), "|tint " ) ) ) {
			shader->unrealise();
			users.push_back( shader );
		}
	std::optional<ShaderTemplatePointer> old;
	if ( auto i = g_shaders.find( key ); i != g_shaders.end() ) {
		old.emplace( i->second );
		g_shaders.erase( i );
	}
	ParseSourceShaderFile( file, filename ); // its definition, when there is one, keeps pointing at the old template
	file->release();
	if ( old ) {
		if ( auto i = g_shaders.find( key ); i != g_shaders.end() ) {
			( *old )->assignKeepingRefcount( *i->second );
			i->second = *old;
		}
		else
			g_shaders.insert( ShaderTemplateMap::value_type( key, *old ) );
	}
	for ( CShader* shader : users )
		shader->realise();
	g_ActiveShadersChangedNotify();
}

class Quake3ShaderSystem : public ShaderSystem, public ModuleObserver
{
public:
	void realise() override {
		Shaders_Realise();
	}
	void unrealise() override {
		Shaders_Unrealise();
	}
	void refresh() override {
		Shaders_Refresh();
	}
	void reloadShader( const char* name ) override {
		Shaders_Reload( name );
	}
	void setSourceSky( const char* name ) override {
		g_sourceSky = name;
	}

	IShader* getShaderForName( const char* name ) override {
		return Shader_ForName( name );
	}

	void foreachShaderName( const ShaderNameCallback& callback ) override {
		for ( const auto& [ name, shader ] : g_shaderDefinitions )
		{
			callback( name.c_str() );
		}
	}

	void beginActiveShadersIterator() override {
		ActiveShaders_IteratorBegin();
	}
	bool endActiveShadersIterator() override {
		return ActiveShaders_IteratorAtEnd();
	}
	IShader* dereferenceActiveShadersIterator() override {
		return ActiveShaders_IteratorCurrent();
	}
	void incrementActiveShadersIterator() override {
		ActiveShaders_IteratorIncrement();
	}
	void setActiveShadersChangedNotify( const Callback<void()>& notify ) override {
		g_ActiveShadersChangedNotify = notify;
	}

	void attach( ModuleObserver& observer ) override {
		g_observers.attach( observer );
	}
	void detach( ModuleObserver& observer ) override {
		g_observers.detach( observer );
	}

	void setLightingEnabled( bool enabled ) override {
		if ( CShader::m_lightingEnabled != enabled ) {
			for ( const auto& [ name, shader ] : g_ActiveShaders )
			{
				shader->unrealiseLighting();
			}
			CShader::m_lightingEnabled = enabled;
			for ( const auto& [ name, shader ] : g_ActiveShaders )
			{
				shader->realiseLighting();
			}
		}
	}

	const char* getTexturePrefix() const override {
		return g_texturePrefix;
	}
};

Quake3ShaderSystem g_Quake3ShaderSystem;

ShaderSystem& GetShaderSystem(){
	return g_Quake3ShaderSystem;
}

void Shaders_Construct(){
	GlobalFileSystem().attach( g_Quake3ShaderSystem );
}
void Shaders_Destroy(){
	GlobalFileSystem().detach( g_Quake3ShaderSystem );

	if ( Shaders_realised() ) {
		Shaders_Free();
	}
}
