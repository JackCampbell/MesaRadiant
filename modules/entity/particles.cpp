#include "particles.h"
#include "targetable.h"

#include "ifilesystem.h"
#include "stream/stringstream.h"
#include "debugging/debugging.h"
#include "iarchive.h"
#include "idatastream.h"
#include "generic/callback.h"
#include "string/string.h"
#include "math/pi.h"
#include <kvpp/DMX.h>
#include <vtfpp/VTF.h>
#include "materialsurface.h"
#include "qerplugin.h"
#include "os/path.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <string>
#include <vector>

// a particle system definition, reduced to what the preview simulates: the common emitters, initializers, operators,
// forces and constraints, the ones Black Mesa's .pcf files use most (formulas from the game's particles/builtin_*.cpp)
// Motion is solved in closed form per particle, or stepped at 30 Hz when Pull towards control point, Twist around
// axis or Collision via traces act on it.
// ponytail: ~35 of Source's operators; random force and noise use their mean or a per-particle pick, not a fresh one
// each tick; every control point is the system's origin; constraints but Collision via traces, control point lerps, ropes, Oscillate Vector,
// Position Modify Warp Random and models aren't simulated
namespace
{
struct ParticleDef
{
	std::string name; // as the .pcf spells it
	std::string material;
	Vector4 colour{ 1, 1, 1, 1 };
	float radius = 5;
	int maxParticles = 1000;
	float rate = 0;            // emit_continuously, per second
	int burst = 0;             // emit_instantaneously
	float emitStart = 0, emitDuration = 0; // emit_continuously stops after the duration when > 0
	int sequence = 0, sequenceMin = -1, sequenceMax = -1; // sprite sheet sequence; Sequence Random picks in min..max
	float animationRate = 0.1f; bool animationFps = false; // render_animated_sprites: sequence cycles per second
	float rotation = 0, rotationMin = 0, rotationMax = 0, spin = 0, spinStop = 0; // degrees; spin: deg/s
	Vector3 distBias{ 1, 1, 1 }, distBiasAbs{ 0, 0, 0 }; bool offsetLocal = false;
	float scaleBias = 0.5f; bool scaleEase = false;
	bool fadeInSeconds = false, fadeOutSeconds = false;
	float fadeInMin = 0, fadeInMax = 0, fadeOutMin = 0, fadeOutMax = 0;
	float lifeMin = 1, lifeMax = 1;
	float radiusMin = -1, radiusMax = -1; // < 0: the system's radius
	bool randomColour = false;
	Vector4 colour1, colour2;
	float alphaMin = -1, alphaMax = -1;   // < 0: the system's alpha
	float distMin = 0, distMax = 0, speedMin = 0, speedMax = 0;
	Vector3 localSpeedMin{ 0, 0, 0 }, localSpeedMax{ 0, 0, 0 }, offsetMin{ 0, 0, 0 }, offsetMax{ 0, 0, 0 };
	Vector3 gravity{ 0, 0, 0 };
	float drag = 0;
	int collision = -1;        // Collision via traces: its collision mode, -1 without
	float bounce = 0, slide = 0, collisionRadius = 1; bool collisionKills = false;
	float scaleStart = 1, scaleEnd = 1, scaleFrom = 0, scaleTo = 1;
	float startAlpha = 1, endAlpha = 1, fadeInFrom = 0, fadeInTo = 0, fadeOutFrom = 1, fadeOutTo = 1;
	Vector4 fadeColour;
	float colourFadeFrom = 0, colourFadeTo = 1;
	bool colourFadeEase = true;
	bool moves = false;        // Movement Basic: without it particles stay where they are born
	Vector3 forceMin{ 0, 0, 0 }, forceMax{ 0, 0, 0 }; // random force
	Vector3 noiseMin{ 0, 0, 0 }, noiseMax{ 0, 0, 0 }; bool noiseLocal = false; // velocity noise
	int orientation = 0;
	bool trail = false;        // render_sprite_trail
	float trailMin = 0, trailMax = 2000, trailFadeIn = 0, trailLengthMin = 0.1f, trailLengthMax = 0.1f;
	struct Oscillator
	{
		int field;             // 3 radius, 4 roll, 7 alpha
		float rateMin, rateMax, frequencyMin, frequencyMax, multiplier, phase, startMin, startMax, endMin, endMax;
		bool proportional, windowProportional;
	};
	std::vector<Oscillator> oscillators;
	std::vector<std::pair<std::string, float>> children; // name, delay
	bool fadeOutEase = true; float fadeOutBias = 0.5f;  // alpha fade out random
	bool box = false; Vector3 boxMin{ 0, 0, 0 }, boxMax{ 0, 0, 0 }; // position within box random, world axes
	float rollSpeed = 0, rollSpeedMin = 0, rollSpeedMax = 0; bool rollSpeedFlip = false, spins = false; // rotation speed random, rotation basic
	float sequenceFps = 0;     // lifetime from sequence
	float pull = 0, pullFalloff = 2, twist = 0; Vector3 twistAxis{ 0, 0, 1 }; bool twistLocal = false; // forces
	// Remap Initial Scalar and Remap Noise to Scalar: fields 1 lifetime, 3 radius, 4 roll, 5 roll speed, 7 alpha, 8 creation time
	struct Remap
	{
		bool noise;
		int input, output;
		float inMin, inMax, outMin, outMax, start, end;
		bool scaleInitial, activeRange;
	};
	std::vector<Remap> remaps;
	// the operators that write alpha, radius or colour, and the oscillators, in the .pcf's order (Oscillate: its index)
	enum class Stage { FadeIn, FadeOut, FadeInRandom, FadeOutRandom, RadiusScale, ColourFade, Oscillate };
	std::vector<std::pair<Stage, int>> stages;
};

std::map<std::string, ParticleDef> g_particleDefs;
bool g_particlesLoaded = false;

using kvpp::DMXElement;
namespace DMXValue = kvpp::DMXValue;

const DMXValue::Generic* attribute( const DMXElement& e, const char* key ){
	// not hasAttribute(): sourcepp v2026.11.1 returns it inverted
	const auto& a = e[key];
	return a.isInvalid() ? nullptr : &a.getValue();
}
float num( const DMXElement& e, const char* key, float fallback ){
	if ( const auto* v = attribute( e, key ) ) {
		if ( const auto* f = std::get_if<float>( v ) ) return *f;
		if ( const auto* i = std::get_if<int32_t>( v ) ) return float( *i );
		if ( const auto* b = std::get_if<bool>( v ) ) return *b;
		if ( const auto* u = std::get_if<uint8_t>( v ) ) return *u;
	}
	return fallback;
}
Vector3 vec( const DMXElement& e, const char* key, const Vector3& fallback ){
	if ( const auto* v = attribute( e, key ) )
		if ( const auto* f = std::get_if<DMXValue::Vector3>( v ) )
			return Vector3( ( *f )[0], ( *f )[1], ( *f )[2] );
	return fallback;
}
Vector4 colour( const DMXElement& e, const char* key, const Vector4& fallback ){
	if ( const auto* v = attribute( e, key ) )
		if ( const auto* c = std::get_if<DMXValue::Color>( v ) )
			return Vector4( c->r, c->g, c->b, c->a ) / 255.f;
	return fallback;
}
std::string lowered( std::string_view s ){
	std::string out( s );
	std::transform( out.begin(), out.end(), out.begin(), ::tolower );
	return out;
}
template<typename F>
void forEachChild( const kvpp::DMX& dmx, const DMXElement& e, const char* key, F f ){
	if ( const auto* v = attribute( e, key ) )
		if ( const auto* list = std::get_if<std::vector<DMXValue::Element>>( v ) )
			for ( const auto& ref : *list )
				if ( ref.index >= 0 && std::size_t( ref.index ) < dmx.getElementCount() )
					f( dmx[ref.index] );
}

void addOperator( ParticleDef& def, const DMXElement& op ){
	const auto* nameValue = attribute( op, "functionName" );
	const auto* nameString = nameValue != nullptr ? std::get_if<std::string>( nameValue ) : nullptr;
	if ( nameString == nullptr )
		return;
	std::string name = lowered( *nameString );
	std::replace( name.begin(), name.end(), '_', ' ' ); // older files: lifetime_random = Lifetime Random
	// older names the game renames on load (particles.cpp's s_RemapOperatorNameTable)
	static const std::map<std::string, std::string> renamed{
		{ "alpha fade", "alpha fade and decay" }, { "basic movement", "movement basic" }, { "position within sphere", "position within sphere random" },
		{ "position offset random", "position modify offset random" }, { "rotation spin", "rotation spin roll" }, { "initial velocity noise", "velocity noise" } };
	if ( const auto found = renamed.find( name ); found != renamed.end() )
		name = found->second;
	if ( name == "emit continuously" ) {
		def.rate = num( op, "emission_rate", 100 );
		def.emitStart = num( op, "emission_start_time", 0 ), def.emitDuration = num( op, "emission_duration", 0 );
	}
	else if ( name == "emit noise" )
		def.rate = 0.5f * ( num( op, "emission minimum", 0 ) + num( op, "emission maximum", 100 ) );
	else if ( name == "emit instantaneously" )
		def.burst = int( num( op, "num_to_emit", 100 ) ), def.emitStart = num( op, "emission_start_time", 0 );
	else if ( name == "sequence random" )
		def.sequenceMin = int( num( op, "sequence_min", 0 ) ), def.sequenceMax = int( num( op, "sequence_max", 0 ) );
	else if ( name == "render animated sprites" )
		def.animationRate = num( op, "animation rate", 0.1f ), def.animationFps = num( op, "use animation rate as FPS", 0 ) != 0,
		def.orientation = int( num( op, "orientation_type", 0 ) );
	else if ( name == "render sprite trail" ) {
		def.trail = true;
		def.animationRate = num( op, "animation rate", 0.1f ), def.animationFps = num( op, "use animation rate as FPS", 0 ) != 0;
		def.trailMin = num( op, "min length", 0 ), def.trailMax = num( op, "max length", 2000 ), def.trailFadeIn = num( op, "length fade in time", 0 );
	}
	else if ( name == "trail length random" )
		def.trailLengthMin = num( op, "length_min", 0.1f ), def.trailLengthMax = num( op, "length_max", 0.1f );
	else if ( name == "random force" )
		def.forceMin = vec( op, "min force", def.forceMin ), def.forceMax = vec( op, "max force", def.forceMax );
	else if ( name == "velocity noise" )
		def.noiseMin = vec( op, "output minimum", def.noiseMin ), def.noiseMax = vec( op, "output maximum", Vector3( 1, 1, 1 ) ),
		def.noiseLocal = num( op, "Apply Velocity in Local Space (0/1)", 0 ) != 0;
	else if ( name == "oscillate scalar" ) {
		const int field = int( num( op, "oscillation field", 7 ) );
		if ( field == 3 || field == 4 || field == 7 )
			def.stages.emplace_back( ParticleDef::Stage::Oscillate, int( def.oscillators.size() ) ),
			def.oscillators.push_back( { field, num( op, "oscillation rate min", 0 ), num( op, "oscillation rate max", 0 ),
				num( op, "oscillation frequency min", 1 ), num( op, "oscillation frequency max", 1 ),
				num( op, "oscillation multiplier", 2 ), num( op, "oscillation start phase", 0.5f ),
				num( op, "start time min", 0 ), num( op, "start time max", 0 ), num( op, "end time min", 1 ), num( op, "end time max", 1 ),
				num( op, "proportional 0/1", 1 ) != 0, num( op, "start/end proportional", 1 ) != 0 } );
	}
	else if ( name == "rotation random" )
		def.rotationMin = num( op, "rotation_offset_min", 0 ), def.rotationMax = num( op, "rotation_offset_max", 360 ),
		def.rotation = num( op, "rotation_initial", 0 );
	else if ( name == "rotation spin roll" )
		def.spin = num( op, "spin_rate_degrees", 0 ), def.spinStop = num( op, "spin_stop_time", 0 );
	else if ( name == "rotation speed random" )
		def.rollSpeed = num( op, "rotation_speed_constant", 0 ), def.rollSpeedMin = num( op, "rotation_speed_random_min", 0 ),
		def.rollSpeedMax = num( op, "rotation_speed_random_max", 360 ), def.rollSpeedFlip = num( op, "randomly_flip_direction", 1 ) != 0;
	else if ( name == "rotation basic" )
		def.spins = true;
	else if ( name == "lifetime from sequence" )
		def.sequenceFps = num( op, "Frames Per Second", 30 );
	else if ( name == "position within box random" )
		def.box = true, def.boxMin = vec( op, "min", def.boxMin ), def.boxMax = vec( op, "max", def.boxMax );
	else if ( name == "pull towards control point" )
		def.pull = num( op, "amount of force", 0 ), def.pullFalloff = num( op, "falloff power", 2 );
	else if ( name == "twist around axis" )
		def.twist = num( op, "amount of force", 0 ), def.twistAxis = vec( op, "twist axis", def.twistAxis ),
		def.twistLocal = num( op, "object local space axis 0/1", 0 ) != 0;
	else if ( name == "remap initial scalar" || name == "remap noise to scalar" ) {
		const bool noise = name == "remap noise to scalar";
		const int output = int( num( op, "output field", 3 ) );
		float outMin = num( op, "output minimum", 0 ), outMax = num( op, "output maximum", 1 );
		if ( output == 7 ) // alpha stays 0..1
			outMin = std::clamp( outMin, 0.f, 1.f ), outMax = std::clamp( outMax, 0.f, 1.f );
		if ( output == 1 || output == 3 || output == 4 || output == 5 || output == 7 )
			def.remaps.push_back( { noise, int( num( op, "input field", 8 ) ), output, num( op, "input minimum", 0 ), num( op, "input maximum", 1 ), outMin, outMax,
				num( op, "emitter lifetime start time (seconds)", -1 ), num( op, "emitter lifetime end time (seconds)", -1 ),
				!noise && num( op, "output is scalar of initial random range", 0 ) != 0, !noise && num( op, "only active within specified input range", 0 ) != 0 } );
	}
	else if ( name == "lifetime random" )
		def.lifeMin = num( op, "lifetime_min", 0 ), def.lifeMax = num( op, "lifetime_max", 0 );
	else if ( name == "radius random" )
		def.radiusMin = num( op, "radius_min", 1 ), def.radiusMax = num( op, "radius_max", 1 );
	else if ( name == "color random" ) {
		def.randomColour = true;
		def.colour1 = colour( op, "color1", Vector4( 1, 1, 1, 1 ) );
		def.colour2 = colour( op, "color2", Vector4( 1, 1, 1, 1 ) );
	}
	else if ( name == "alpha random" )
		def.alphaMin = num( op, "alpha_min", 255 ) / 255, def.alphaMax = num( op, "alpha_max", 255 ) / 255;
	else if ( name == "position within sphere random" ) {
		def.distMin = num( op, "distance_min", 0 ), def.distMax = num( op, "distance_max", 0 );
		def.speedMin = num( op, "speed_min", 0 ), def.speedMax = num( op, "speed_max", 0 );
		def.localSpeedMin = vec( op, "speed_in_local_coordinate_system_min", def.localSpeedMin );
		def.localSpeedMax = vec( op, "speed_in_local_coordinate_system_max", def.localSpeedMax );
		def.distBias = vec( op, "distance_bias", def.distBias ), def.distBiasAbs = vec( op, "distance_bias_absolute_value", def.distBiasAbs );
	}
	else if ( name == "velocity random" ) {
		def.speedMin = num( op, "random_speed_min", 0 ), def.speedMax = num( op, "random_speed_max", 0 );
		def.localSpeedMin = vec( op, "speed_in_local_coordinate_system_min", def.localSpeedMin );
		def.localSpeedMax = vec( op, "speed_in_local_coordinate_system_max", def.localSpeedMax );
	}
	else if ( name == "position modify offset random" )
		def.offsetMin = vec( op, "offset min", def.offsetMin ), def.offsetMax = vec( op, "offset max", def.offsetMax ),
		def.offsetLocal = num( op, "offset in local space 0/1", 0 ) != 0;
	else if ( name == "collision via traces" )
		def.collision = int( num( op, "collision mode", 0 ) ), def.bounce = num( op, "amount of bounce", 0 ), def.slide = num( op, "amount of slide", 0 ),
		def.collisionRadius = num( op, "radius scale", 1 ), def.collisionKills = num( op, "kill particle on collision", 0 ) != 0;
	else if ( name == "movement basic" )
		def.moves = true, def.gravity = vec( op, "gravity", def.gravity ), def.drag = num( op, "drag", 0 );
	else if ( name == "radius scale" ) {
		def.stages.emplace_back( ParticleDef::Stage::RadiusScale, 0 );
		def.scaleStart = num( op, "radius_start_scale", 1 ), def.scaleEnd = num( op, "radius_end_scale", 1 );
		def.scaleFrom = num( op, "start_time", 0 ), def.scaleTo = num( op, "end_time", 1 );
		def.scaleBias = num( op, "scale_bias", 0.5f ), def.scaleEase = num( op, "ease_in_and_out", 0 ) != 0;
	}
	else if ( name == "alpha fade and decay" ) {
		def.stages.emplace_back( ParticleDef::Stage::FadeIn, 0 );
		def.stages.emplace_back( ParticleDef::Stage::FadeOut, 0 );
		def.startAlpha = num( op, "start_alpha", 1 ), def.endAlpha = num( op, "end_alpha", 0 );
		def.fadeInFrom = num( op, "start_fade_in_time", 0 ), def.fadeInTo = num( op, "end_fade_in_time", 0.5f );
		def.fadeOutFrom = num( op, "start_fade_out_time", 0.5f ), def.fadeOutTo = num( op, "end_fade_out_time", 1 );
	}
	else if ( name == "alpha fade in random" )
		def.stages.emplace_back( ParticleDef::Stage::FadeInRandom, 0 ),
		def.fadeInMin = num( op, "fade in time min", 0.25f ), def.fadeInMax = num( op, "fade in time max", 0.25f ),
		def.fadeInSeconds = num( op, "proportional 0/1", 1 ) == 0;
	else if ( name == "alpha fade out random" )
		def.stages.emplace_back( ParticleDef::Stage::FadeOutRandom, 0 ),
		def.fadeOutMin = num( op, "fade out time min", 0.25f ), def.fadeOutMax = num( op, "fade out time max", 0.25f ),
		def.fadeOutSeconds = num( op, "proportional 0/1", 1 ) == 0,
		def.fadeOutEase = num( op, "ease in and out", 1 ) != 0, def.fadeOutBias = num( op, "fade bias", 0.5f );
	else if ( name == "color fade" ) {
		def.stages.emplace_back( ParticleDef::Stage::ColourFade, 0 );
		def.fadeColour = colour( op, "color_fade", Vector4( 1, 1, 1, 1 ) );
		def.colourFadeFrom = num( op, "fade_start_time", 0 ), def.colourFadeTo = num( op, "fade_end_time", 1 );
		def.colourFadeEase = num( op, "ease_in_and_out", 1 ) != 0;
	}
}

std::vector<std::byte> readFile( const char* path ){
	std::vector<std::byte> data;
	if ( ArchiveFile* file = GlobalFileSystem().openFile( path ) ) {
		data.resize( file->size() );
		data.resize( file->getInputStream().read( reinterpret_cast<InputStream::byte_type*>( data.data() ), data.size() ) );
		file->release();
	}
	return data;
}

void loadFile( const std::string& path ){
	ArchiveFile* file = GlobalFileSystem().openFile( path.c_str() );
	if ( file == nullptr )
		return;
	std::vector<std::byte> data( file->size() );
	data.resize( file->getInputStream().read( reinterpret_cast<InputStream::byte_type*>( data.data() ), data.size() ) );
	file->release();
	const kvpp::DMX dmx( data );
	if ( !dmx )
		return;
	for ( const DMXElement& e : dmx ) {
		if ( e.getType() != "DmeParticleSystemDefinition" )
			continue;
		ParticleDef def;
		def.name = e.getKey();
		if ( const auto* v = attribute( e, "material" ) )
			if ( const auto* s = std::get_if<std::string>( v ) )
				def.material = *s;
		def.colour = colour( e, "color", def.colour );
		def.radius = num( e, "radius", def.radius );
		def.maxParticles = int( num( e, "max_particles", float( def.maxParticles ) ) );
		def.sequence = int( num( e, "sequence_number", 0 ) );
		def.rotation = num( e, "rotation", 0 );
		for ( const char* list : { "emitters", "initializers", "operators", "renderers", "forces", "constraints" } )
			forEachChild( dmx, e, list, [&]( const DMXElement& op ){ addOperator( def, op ); } );
		forEachChild( dmx, e, "children", [&]( const DMXElement& child ){
			if ( const auto* v = attribute( child, "child" ) )
				if ( const auto* ref = std::get_if<DMXValue::Element>( v ) )
					if ( ref->index >= 0 && std::size_t( ref->index ) < dmx.getElementCount() )
						def.children.emplace_back( lowered( dmx[ref->index].getKey() ), num( child, "delay", 0 ) );
		} );
		g_particleDefs.emplace( lowered( e.getKey() ), std::move( def ) ); // the first file defining a name wins
	}
}

// a particles manifest's "file" entries ("!" marks one the game preloads); false without the file
bool loadManifest( const std::string& path ){
	const auto data = readFile( path.c_str() );
	if ( data.empty() )
		return false;
	const std::string text( reinterpret_cast<const char*>( data.data() ), data.size() );
	std::vector<std::string> tokens; // quoted or bare words, braces and // comments skipped
	for ( std::size_t i = 0; i < text.size(); ) {
		if ( std::isspace( static_cast<unsigned char>( text[i] ) ) || text[i] == '{' || text[i] == '}' )
			++i;
		else if ( text.compare( i, 2, "//" ) == 0 )
			i = std::min( text.find( '\n', i ), text.size() );
		else if ( text[i] == '"' ) {
			const std::size_t end = std::min( text.find( '"', i + 1 ), text.size() );
			tokens.push_back( text.substr( i + 1, end - i - 1 ) );
			i = end + 1;
		}
		else {
			const std::size_t end = std::min( text.find_first_of( " \t\r\n{}\"", i ), text.size() );
			tokens.push_back( text.substr( i, end - i ) );
			i = end;
		}
	}
	for ( std::size_t i = 0; i + 1 < tokens.size(); ++i )
		if ( lowered( tokens[i] ) == "file" ) {
			std::string file = tokens[++i];
			if ( !file.empty() && file[0] == '!' )
				file.erase( 0, 1 );
			std::replace( file.begin(), file.end(), '\\', '/' );
			loadFile( file );
		}
	return true;
}

// the game's particles: the open map's maps/<map>_particles.txt first (its systems override the game's), then
// particles/particles_manifest.txt, or every .pcf when there is none; read again when another map is opened
std::string g_particlesMap;
void load(){
	std::string map = path_get_filename_start( GlobalRadiant().getMapName() );
	map = map.substr( 0, map.rfind( '.' ) );
	if ( g_particlesLoaded && map == g_particlesMap )
		return;
	g_particlesLoaded = true;
	g_particlesMap = map;
	g_particleDefs.clear();
	const bool own = !map.empty() && loadManifest( "maps/" + map + "_particles.txt" );
	if ( !loadManifest( "particles/particles_manifest.txt" ) )
		GlobalFileSystem().forEachFile( "particles/", "pcf", makeCallbackF( +[]( const char* name ){ loadFile( std::string( "particles/" ) + name ); } ), 4 );
	globalOutputStream() << "particles: " << g_particleDefs.size() << " particle systems" << ( own ? ", with the map's own" : "" ) << "\n";
}

// a Refract material only bends what's behind it (heat haze, teleport ripples): its normal map isn't an image to draw
bool refracts( const std::string& material ){
	static std::map<std::string, bool> known;
	const auto [ found, added ] = known.try_emplace( material, false );
	if ( added ) {
		const auto vmt = readFile( StringStream<128>( "materials/", material_keyName( material.c_str() ).c_str(), ".vmt" ) );
		std::string text( reinterpret_cast<const char*>( vmt.data() ), std::min<std::size_t>( vmt.size(), 64 ) );
		std::transform( text.begin(), text.end(), text.begin(), ::tolower );
		const auto start = text.find_first_not_of( "\" \t\r\n" );
		found->second = start != std::string::npos && text.compare( start, 7, "refract" ) == 0;
	}
	return found->second;
}

// a SpriteCard material's sprite sheet: per sequence, each frame's texture rectangle (u0 v0 u1 v1) and where it ends
// in the sequence's time (0..1, by the frames' durations); empty without one
struct SheetSequence { std::vector<Vector4> frames; std::vector<float> ends; bool loop = true; float span = 0; }; // span: its frames' durations summed
using Sheet = std::vector<SheetSequence>;
const Sheet& sheetOf( const std::string& material ){
	static std::map<std::string, Sheet> sheets;
	const auto [ found, added ] = sheets.try_emplace( material );
	if ( !added )
		return found->second;
	const auto vmt = readFile( StringStream<128>( "materials/", material_keyName( material.c_str() ).c_str(), ".vmt" ) );
	std::string text( reinterpret_cast<const char*>( vmt.data() ), vmt.size() );
	std::transform( text.begin(), text.end(), text.begin(), ::tolower );
	const auto key = text.find( "$basetexture" );
	if ( key == std::string::npos )
		return found->second;
	const auto start = text.find_first_not_of( "\" \t", key + 12 );
	if ( start == std::string::npos )
		return found->second;
	std::string texture = text.substr( start, text.find_first_of( "\"\r\n", start ) - start );
	std::replace( texture.begin(), texture.end(), '\\', '/' );
	const auto vtfData = readFile( StringStream<128>( "materials/", texture.c_str(), ".vtf" ) );
	if ( vtfData.empty() )
		return found->second;
	const vtfpp::VTF vtf( vtfData ); // once per material: cached above
	if ( const auto* resource = vtf.getResource( vtfpp::Resource::TYPE_PARTICLE_SHEET_DATA ) ) {
		const vtfpp::SHT sht = resource->getDataAsParticleSheet(); // kept: a range-for over the temporary's sequences dangles
		for ( const auto& sequence : sht.getSequences() ) {
			auto& seq = found->second.emplace_back();
			seq.loop = sequence.loop;
			float total = 0;
			for ( const auto& frame : sequence.frames ) {
				seq.frames.emplace_back( frame.bounds[0].x1, frame.bounds[0].y1, frame.bounds[0].x2, frame.bounds[0].y2 );
				seq.ends.push_back( total += std::max( frame.duration, 0.f ) );
			}
			seq.span = total > 0 ? total : float( seq.frames.size() );
			for ( float& end : seq.ends ) // even timing when the sheet gives no durations
				end = total > 0 ? end / total : float( &end - seq.ends.data() + 1 ) / seq.ends.size();
			if ( seq.frames.empty() )
				found->second.pop_back();
		}
	}
	return found->second;
}

float random01( unsigned k ){
	k = ( k ^ 61 ) ^ ( k >> 16 );
	k *= 9;
	k ^= k >> 4;
	k *= 0x27d4eb2d;
	k ^= k >> 15;
	return ( k & 0xffffff ) / float( 0x1000000 );
}
float lerp( float a, float b, float t ){
	return a + ( b - a ) * t;
}
float ramp( float x, float from, float to ){ // 0 before from, 1 after to
	return to <= from ? float( x >= from ) : std::clamp( ( x - from ) / ( to - from ), 0.f, 1.f );
}
float spline( float t ){ // Source's SimpleSpline
	return t * t * ( 3 - 2 * t );
}
float bias( float t, float b ){ // Source's Bias
	return t / ( ( 1 / b - 2 ) * ( 1 - t ) + 1 );
}

int g_budget = 0;
ParticleCollision* g_collision = nullptr; // around the system being simulated, none in the browser

// the floor under x, y, bilinear between the height field's points, and its slope's normal; false over a hole or off
// the field, which then grows to reach there next time
bool floorAt( ParticleCollision& c, float x, float y, float& z, Vector3& normal ){
	const float fx = ( x - c.origin.x() + c.reach ) / c.cell, fy = ( y - c.origin.y() + c.reach ) / c.cell;
	if ( !( fx >= 0 && fy >= 0 && fx < c.size - 1 && fy < c.size - 1 ) ) {
		c.wanted = std::min( 1024.f, std::max( { c.wanted, std::fabs( x - c.origin.x() ) * 1.25f, std::fabs( y - c.origin.y() ) * 1.25f } ) );
		return false;
	}
	const int i = int( fx ), j = int( fy );
	const float* h = &c.heights[j * c.size + i];
	if ( std::min( { h[0], h[1], h[c.size], h[c.size + 1] } ) < -1e29f )
		return false;
	const float u = fx - i, v = fy - j;
	z = lerp( lerp( h[0], h[1], u ), lerp( h[c.size], h[c.size + 1], u ), v );
	normal = vector3_normalised( Vector3( -lerp( h[1] - h[0], h[c.size + 1] - h[c.size], v ) / c.cell,
	                                      -lerp( h[c.size] - h[0], h[c.size + 1] - h[1], u ) / c.cell, 1 ) );
	return true;
}

// Collision via traces: where the move a..b (a particle's tick, led by its radius) first goes into the world, as a
// fraction of it, and the surface's normal there; false when it doesn't (or starts inside)
bool collide( int mode, const Vector3& a, const Vector3& b, float& t, Vector3& normal ){
	ParticleCollision& c = *g_collision;
	if ( mode == 1 || mode == 2 ) { // planes through what traces from the control point hit, crossed from the front (CalculatePlanes)
		const auto [ found, added ] = c.planes.try_emplace( mode );
		if ( added ) {
			std::vector<EntityRay> rays;
			if ( mode == 2 ) // "initial trace down": the game's one trace goes 1000 units along -x, not down
				rays.push_back( { c.origin, Vector3( -1, 0, 0 ), 1000 } );
			else // 26 traces out to the cube's corners, edges and faces
				for ( int i = 0; i < 27; ++i )
					if ( const Vector3 v( i % 3 - 1, i / 3 % 3 - 1, i / 9 - 1 ); i != 13 )
						rays.push_back( { c.origin, vector3_normalised( v ), 1000 * float( vector3_length( v ) ) } );
			entity_raycast( rays );
			for ( const EntityRay& ray : rays )
				if ( ray.hit )
					found->second.emplace_back( ray.origin + ray.dir * ray.distance, ray.normal );
		}
		t = 2;
		for ( const auto& [ point, n ] : found->second )
			if ( const float from = vector3_dot( a - point, n ), to = vector3_dot( b - point, n ); from >= 0 && to < 0 && from / ( from - to ) < t )
				t = from / ( from - to ), normal = n;
		return t <= 1;
	}
	// modes 0 and 3 trace along each particle's path: here a height field of the floor, from rays straight down
	// ponytail: rays from the control point's height, at most 24 x 24 of them over up to 1024 units around it (89-unit
	// cells at the widest): ceilings, overhangs and ledges above the point aren't hit, walls only as a steep step
	// between two points, and a bump between a tick's ends is missed; a real trace per tick if that shows
	if ( c.heights.empty() ) {
		c.reach = c.wanted, c.size = std::clamp( int( 2 * c.reach / 16 ) + 1, 2, 24 ), c.cell = 2 * c.reach / ( c.size - 1 );
		std::vector<EntityRay> rays;
		for ( int i = 0; i < c.size * c.size; ++i )
			rays.push_back( { c.origin + Vector3( i % c.size * c.cell - c.reach, i / c.size * c.cell - c.reach, 0 ), Vector3( 0, 0, -1 ), 4096 } );
		entity_raycast( rays );
		for ( const EntityRay& ray : rays )
			c.heights.push_back( ray.hit ? ray.origin.z() - ray.distance : -1e30f );
	}
	float from, to;
	if ( !floorAt( c, a.x(), a.y(), from, normal ) || a.z() < from || !floorAt( c, b.x(), b.y(), to, normal ) || b.z() >= to )
		return false;
	float lo = 0, hi = 1; // a above, b below: where between
	for ( int i = 0; i < 10; ++i ) {
		const float mid = ( lo + hi ) / 2;
		const Vector3 m = a + ( b - a ) * mid;
		( floorAt( c, m.x(), m.y(), to, normal ) && m.z() < to ? hi : lo ) = mid;
	}
	const Vector3 m = a + ( b - a ) * hi;
	floorAt( c, m.x(), m.y(), to, normal );
	t = lo;
	return true;
}

void simulate( const ParticleDef& def, const Vector3& origin, const Vector3 axes[3], float time, unsigned seed, int depth,
               const std::function<void( const ParticleSprite& )>& sprite ){
	const Sheet& sheet = sheetOf( def.material );
	// the longest a particle lives: Lifetime Random's, a remap's onto lifetime, Lifetime From Sequence's
	float lifeMax = std::max( def.lifeMin, def.lifeMax );
	for ( const auto& m : def.remaps )
		if ( m.output == 1 )
			lifeMax = std::max( lifeMax, std::max( m.outMin, m.outMax ) * ( m.scaleInitial ? lifeMax : 1 ) );
	if ( def.sequenceFps > 0 )
		for ( const SheetSequence& seq : sheet )
			lifeMax = std::max( lifeMax, seq.span / def.sequenceFps );
	lifeMax = std::max( 0.05f, lifeMax );
	// endless emission: slot k is reborn every `period`; a burst, or emission with a duration, replays a second
	// after its last particle dies
	const bool endless = def.rate > 0 && def.emitDuration <= 0;
	const int count = std::clamp( endless ? int( def.rate * lifeMax ) + 1 : def.rate > 0 ? int( def.rate * def.emitDuration ) + 1 : def.burst,
	                              0, std::min( def.maxParticles, 150 ) );
	const float period = endless ? std::max( lifeMax, count / def.rate ) : def.emitStart + ( def.rate > 0 ? def.emitDuration : 0 ) + lifeMax + 1;
	const auto local = [&]( const Vector3& v ){ return axes[0] * v.x() + axes[1] * v.y() + axes[2] * v.z(); };
	const Vector3 twistAxis = vector3_normalised( def.twistLocal ? local( def.twistAxis ) : def.twistAxis );
	for ( int k = 0; k < count && g_budget > 0; ++k ) {
		const float t = time + ( endless ? period * k / count : 0 );
		if ( t < 0 )
			continue;
		const float age = std::fmod( t, period ) - ( endless ? 0 : def.emitStart + ( def.rate > 0 ? k / def.rate : 0 ) );
		if ( age < 0 )
			continue;
		const unsigned s = seed + unsigned( k ) * 7919 + unsigned( t / period ) * 104729;
		const auto r = [&]( unsigned i ){ return random01( s * 31 + i ); };
		// initializers: the random ones, then Lifetime From Sequence, then the remaps in their .pcf order
		const int sequence = def.sequenceMin >= 0 ? def.sequenceMin + int( r( 15 ) * ( def.sequenceMax - def.sequenceMin + 1 ) ) : def.sequence;
		const SheetSequence* seq = sheet.empty() ? nullptr : &sheet[unsigned( std::max( sequence, 0 ) ) % sheet.size()];
		float life = lerp( def.lifeMin, def.lifeMax, r( 0 ) );
		if ( def.sequenceFps > 0 && seq != nullptr )
			life = seq->span / def.sequenceFps;
		float initialRadius = def.radiusMin >= 0 ? lerp( def.radiusMin, def.radiusMax, r( 12 ) ) : def.radius;
		float initialAlpha = def.alphaMin >= 0 ? lerp( def.alphaMin, def.alphaMax, r( 14 ) ) : def.colour.w();
		float roll = degrees_to_radians( def.rotation + lerp( def.rotationMin, def.rotationMax, r( 18 ) ) );
		float rollSpeed = degrees_to_radians( def.rollSpeed + lerp( def.rollSpeedMin, def.rollSpeedMax, r( 23 ) ) ) * ( def.rollSpeedFlip && r( 24 ) < 0.5f ? -1 : 1 );
		const float born = ( endless ? time : std::fmod( t, period ) ) - age; // the system's clock at its birth (Source's creation time)
		for ( std::size_t i = 0; i < def.remaps.size(); ++i ) {
			const auto& m = def.remaps[i];
			float* out = m.output == 1 ? &life : m.output == 3 ? &initialRadius : m.output == 4 ? &roll : m.output == 5 ? &rollSpeed : &initialAlpha;
			const float unit = m.output == 4 || m.output == 5 ? degrees_to_radians( 1.f ) : 1; // roll fields are degrees in the .pcf
			if ( m.noise ) { // ponytail: a random pick in the output range, not Source's smooth noise over time and space
				*out = lerp( m.outMin, m.outMax, r( 60 + unsigned( i ) ) ) * unit;
				continue;
			}
			const float in = m.input == 8 ? born : m.input == 3 ? initialRadius : m.input == 1 ? life : m.input == 7 ? initialAlpha : born;
			if ( ( m.start != -1 && m.end != -1 && ( born < m.start || born >= m.end ) ) || ( m.activeRange && ( in < m.inMin || in > m.inMax ) ) )
				continue;
			const float v = lerp( m.outMin, m.outMax, m.inMax != m.inMin ? std::clamp( ( in - m.inMin ) / ( m.inMax - m.inMin ), 0.f, 1.f ) : float( in >= m.inMax ) ) * unit;
			*out = m.scaleInitial ? *out * v : v;
		}
		life = std::max( 0.05f, life );
		if ( age > life )
			continue;
		const float x = age / life;
		Vector3 dir( r( 1 ) * 2 - 1, r( 2 ) * 2 - 1, r( 3 ) * 2 - 1 );
		dir = vector3_length( dir ) > 0.001f ? vector3_normalised( dir ) : Vector3( 0, 0, 1 );
		for ( int i = 0; i < 3; ++i ) { // distance bias: (1 1 0) a disc, abs z a dome
			dir[i] *= def.distBias[i];
			if ( def.distBiasAbs[i] != 0 )
				dir[i] = std::fabs( dir[i] );
		}
		const Vector3 offset( lerp( def.offsetMin.x(), def.offsetMax.x(), r( 5 ) ), lerp( def.offsetMin.y(), def.offsetMax.y(), r( 6 ) ),
		                      lerp( def.offsetMin.z(), def.offsetMax.z(), r( 7 ) ) );
		const Vector3 box = def.box ? Vector3( lerp( def.boxMin.x(), def.boxMax.x(), r( 25 ) ), lerp( def.boxMin.y(), def.boxMax.y(), r( 26 ) ),
		                                       lerp( def.boxMin.z(), def.boxMax.z(), r( 27 ) ) ) : Vector3( 0, 0, 0 );
		const Vector3 start = origin + box + dir * lerp( def.distMin, def.distMax, r( 4 ) ) + ( def.offsetLocal ? local( offset ) : offset );
		const Vector3 noise( lerp( def.noiseMin.x(), def.noiseMax.x(), r( 19 ) ), lerp( def.noiseMin.y(), def.noiseMax.y(), r( 20 ) ),
		                     lerp( def.noiseMin.z(), def.noiseMax.z(), r( 21 ) ) );
		const Vector3 velocity = dir * lerp( def.speedMin, def.speedMax, r( 8 ) )
		                         + local( Vector3( lerp( def.localSpeedMin.x(), def.localSpeedMax.x(), r( 9 ) ),
		                                           -lerp( def.localSpeedMin.y(), def.localSpeedMax.y(), r( 10 ) ), // local y: the point's right
		                                           lerp( def.localSpeedMin.z(), def.localSpeedMax.z(), r( 11 ) ) ) )
		                         + ( def.noiseLocal ? local( noise ) : noise );
		// forces: gravity and random force's mean, which its per-tick pick averages to
		const Vector3 accel = def.gravity + ( def.forceMin + def.forceMax ) * 0.5f;
		// drag: the velocity loses `drag` of itself each 1/30 s; with forces that ends at a terminal velocity
		const float d = std::clamp( def.drag, 0.f, 0.99f );
		const auto motion = [&]( float age, Vector3& position, Vector3& now ){
			position = start, now = velocity;
			if ( !def.moves )
				now = Vector3( 0, 0, 0 );
			else if ( d > 0.0001f ) {
				const float decay = -std::log( 1 - d ) * 30, e = ( 1 - std::exp( -decay * age ) ) / decay;
				position = start + ( velocity - accel / decay ) * e + accel * ( age / decay );
				now = ( velocity - accel / decay ) * std::exp( -decay * age ) + accel / decay;
			}
			else {
				position = start + velocity * age + accel * ( 0.5f * age * age );
				now = velocity + accel * age;
			}
		};
		Vector3 position, now;
		const bool collides = def.collision >= 0 && g_collision != nullptr;
		if ( def.moves && ( def.pull != 0 || def.twist != 0 || collides ) ) {
			// forces that depend on where the particle is, and collisions: Movement Basic's Verlet steps at 30 Hz
			// (Pull towards control point: -amount / distance^falloff toward it; Twist around axis: amount around the axis)
			const float dt = 1.f / 30;
			Vector3 p = start, prev = start - velocity * dt;
			float stepped = 0;
			bool killed = false;
			for ( ; stepped + dt <= age && stepped < 10; stepped += dt ) {
				Vector3 a = accel;
				const Vector3 out = p - origin;
				const float length = vector3_length( out );
				if ( length > 1e-3f ) {
					if ( def.pull != 0 )
						a -= out * ( def.pull / length / std::pow( length, def.pullFalloff ) );
					Vector3 across = out / length - twistAxis * vector3_dot( out / length, twistAxis );
					if ( def.twist != 0 && vector3_length( across ) > 1e-3f )
						a += vector3_cross( vector3_normalised( across ), twistAxis ) * def.twist;
				}
				const Vector3 next = p + ( p - prev ) * ( 1 - d ) + a * ( dt * dt );
				prev = p, p = next;
				// Collision via traces (EnforceConstraint): the tick's move, led by the initial radius times radius scale, stops
				// where it goes in; then it's killed, or moves on bouncing (`amount of bounce` units a tick along the mirrored
				// direction) and sliding (that much of the move along the surface) for the rest of the tick, else it stays
				const Vector3 delta = p - prev;
				const float moved = vector3_length( delta );
				float hit;
				Vector3 normal;
				if ( collides && moved > 1e-4f && collide( def.collision, prev, p + delta * ( initialRadius * def.collisionRadius / moved ), hit, normal ) ) {
					if ( ( killed = def.collisionKills ) )
						break;
					const Vector3 bounced = ( delta / moved - normal * ( 2 * vector3_dot( delta / moved, normal ) ) ) * def.bounce
					                      + ( delta - normal * vector3_dot( delta, normal ) ) * def.slide;
					p = prev + delta * hit + bounced * ( 1 - hit );
					prev = p - bounced;
				}
			}
			if ( killed )
				continue;
			now = ( p - prev ) / dt;
			position = p + now * ( age - stepped );
		}
		else
			motion( age, position, now );
		// the operators writing alpha, radius and colour from the particle's initial value, each inside its window of the
		// life, in the .pcf's order: the one that wrote last wins (the later one where windows overlap), past its window a
		// value keeps what it last wrote; an oscillation adds up from the last write on
		float radius = initialRadius, alpha = initialAlpha, written[8] = { -1, -1, -1, -1, -1, -1, -1, -1 }; // when, as a fraction of life
		Vector4 c = def.randomColour ? Vector4( lerp( def.colour1.x(), def.colour2.x(), r( 13 ) ),
		                                        lerp( def.colour1.y(), def.colour2.y(), r( 13 ) ),
		                                        lerp( def.colour1.z(), def.colour2.z(), r( 13 ) ), 1 )
		                             : Vector4( def.colour.x(), def.colour.y(), def.colour.z(), 1 );
		const auto write = [&]( int field, float from, float to, float& value, const auto& at ){ // at(progress 0..1)
			if ( x < from || to <= from )
				return;
			const float when = std::min( x, to );
			if ( when >= written[field] )
				written[field] = when, value = at( ( when - from ) / ( to - from ) );
		};
		const float fadeIn = lerp( def.fadeInMin, def.fadeInMax, r( 16 ) ) / ( def.fadeInSeconds ? life : 1 );
		const float fadeOut = lerp( def.fadeOutMin, def.fadeOutMax, r( 17 ) ) / ( def.fadeOutSeconds ? life : 1 );
		const float fadeBias = std::clamp( def.fadeOutBias != 0 ? def.fadeOutBias : 0.5f, 0.01f, 0.99f );
		for ( const auto& [ stage, index ] : def.stages ) {
			switch ( stage )
			{
			case ParticleDef::Stage::FadeIn: // Alpha Fade and Decay: from start_alpha up to the initial alpha
				write( 7, def.fadeInFrom, def.fadeInTo, alpha, [&]( float f ){ return initialAlpha * lerp( def.startAlpha, 1, spline( f ) ); } );
				break;
			case ParticleDef::Stage::FadeOut: // and later down to end_alpha
				write( 7, def.fadeOutFrom, def.fadeOutTo, alpha, [&]( float f ){ return initialAlpha * lerp( 1, def.endAlpha, spline( f ) ); } );
				break;
			case ParticleDef::Stage::FadeInRandom:
				write( 7, 0, fadeIn, alpha, [&]( float f ){ return initialAlpha * spline( f ); } );
				break;
			case ParticleDef::Stage::FadeOutRandom:
				write( 7, 1 - fadeOut, 1, alpha, [&]( float f ){ return initialAlpha * ( 1 - ( def.fadeOutEase ? spline( f ) : bias( f, fadeBias ) ) ); } );
				break;
			case ParticleDef::Stage::RadiusScale:
				write( 3, def.scaleFrom, def.scaleTo, radius, [&]( float f ){
					return initialRadius * lerp( def.scaleStart, def.scaleEnd, def.scaleEase ? spline( f ) : bias( f, std::clamp( def.scaleBias, 0.01f, 0.99f ) ) ); } );
				break;
			case ParticleDef::Stage::ColourFade: { // writes all life long
				const float f = def.colourFadeEase ? spline( ramp( x, def.colourFadeFrom, def.colourFadeTo ) ) : ramp( x, def.colourFadeFrom, def.colourFadeTo );
				c = Vector4( lerp( c.x(), def.fadeColour.x(), f ), lerp( c.y(), def.fadeColour.y(), f ), lerp( c.z(), def.fadeColour.z(), f ), 1 );
				break;
			}
			case ParticleDef::Stage::Oscillate:
				break;
			}
		}
		// Oscillate Scalar adds rate * sin(2 pi phase) each second while inside its window, since the field's last write
		float oscillated[8] = {};
		for ( std::size_t i = 0; i < def.oscillators.size(); ++i ) {
			const auto& o = def.oscillators[i];
			const auto ro = [&]( unsigned j ){ return r( 40 + unsigned( i ) * 8 + j ); };
			const float span = o.windowProportional ? life : 1;
			const float from = std::max( { 0.f, lerp( o.startMin, o.startMax, ro( 0 ) ) * span, written[o.field] * life } ), to = std::min( age, lerp( o.endMin, o.endMax, ro( 1 ) ) * span );
			if ( to <= from )
				continue;
			const float frequency = lerp( o.frequencyMin, o.frequencyMax, ro( 2 ) ), rate = lerp( o.rateMin, o.rateMax, ro( 3 ) );
			// phase = a * tau + b, tau the particle's age; not proportional: the system's clock times the frequency
			const float a = o.proportional ? o.multiplier * frequency / life : o.multiplier * frequency;
			const float b = o.proportional ? o.phase : ( o.multiplier * ( time - age ) + o.phase ) * frequency;
			const float tau = 2 * float( c_pi );
			oscillated[o.field] += std::fabs( a ) > 1e-4f ? rate / ( tau * a ) * ( std::cos( tau * ( a * from + b ) ) - std::cos( tau * ( a * to + b ) ) )
			                                             : rate * std::sin( tau * b ) * ( to - from );
		}
		radius += oscillated[3];
		alpha = std::clamp( alpha + oscillated[7], 0.f, 1.f );
		c.w() = alpha;
		if ( radius > 0 && alpha > 0.004f && !def.material.empty() && !refracts( def.material ) ) {
			// sprite sheet: sequence_number, or Sequence Random's pick, cycling `animation rate` times a second
			// the frames last their sheet durations; a sequence that doesn't loop holds its last frame
			Vector4 uv( 0, 0, 1, 1 );
			if ( seq != nullptr ) {
				float cycle = age * def.animationRate / ( def.animationFps ? float( seq->frames.size() ) : 1.f );
				cycle = seq->loop ? cycle - std::floor( cycle ) : std::min( cycle, 1.f );
				const auto frame = std::upper_bound( seq->ends.begin(), seq->ends.end(), cycle ) - seq->ends.begin();
				uv = seq->frames[std::min( std::size_t( frame ), seq->frames.size() - 1 )];
			}
			// roll: Rotation Random's start, Rotation Spin Roll slowing to a stop at spin_stop_time of the life (the game's
			// rate is in "degrees" times 2 pi, which its own FIXME admits), Rotation Basic turning it by Rotation Speed Random
			const float stop = def.spinStop * life, spun = stop > 0 ? ( age < stop ? age - age * age / ( 2 * stop ) : stop / 2 ) : age;
			roll += degrees_to_radians( def.spin ) * 2 * float( c_pi ) * spun + ( def.spins ? rollSpeed * age : 0 ) + oscillated[4];
			// a trail runs back along the path: speed times its length (seconds of travel), clamped, growing in over
			// length fade in time; narrower than long, it thins to stay square
			Vector3 tail( 0, 0, 0 );
			if ( def.trail ) {
				const float speed = vector3_length( now );
				if ( speed < 0.001f )
					continue;
				const float grow = def.trailFadeIn > 0 && age < def.trailFadeIn ? age / def.trailFadeIn : 1;
				const float length = std::clamp( grow * speed * lerp( def.trailLengthMin, def.trailLengthMax, r( 22 ) ), def.trailMin, def.trailMax );
				if ( length <= 0 )
					continue;
				tail = now * ( -length / speed );
				radius = std::min( radius, length );
			}
			sprite( { def.material.c_str(), position, radius, c, uv, roll, tail, def.orientation, axes[2] } );
			--g_budget;
		}
	}
	if ( depth < 4 )
		for ( std::size_t i = 0; i < def.children.size(); ++i ) {
			const auto found = g_particleDefs.find( def.children[i].first );
			if ( found != g_particleDefs.end() && &found->second != &def )
				simulate( found->second, origin, axes, time - def.children[i].second, seed * 13 + unsigned( i ) + 1, depth + 1, sprite );
		}
}
} // namespace

void particle_addSprite( MaterialSurface& surface, const ParticleSprite& p, const Vector3& viewer ){
	if ( vector3_length( p.tail ) > 0 ) { // a strip from the centre back along the tail, its width turned to the viewer
		const Vector3 side = vector3_cross( p.tail, viewer - p.centre );
		if ( vector3_length( side ) < 1e-4f )
			return;
		const Vector3 s = vector3_normalised( side ) * p.radius;
		MaterialSurface::Polygon& polygon = surface.m_polygons.emplace_back();
		polygon.normal = vector3_normalised( viewer - p.centre );
		polygon.points = { p.centre - s, p.centre + s, p.centre + p.tail + s, p.centre + p.tail - s };
		polygon.uvs = { Vector2( p.uv[0], p.uv[1] ), Vector2( p.uv[2], p.uv[1] ), Vector2( p.uv[2], p.uv[3] ), Vector2( p.uv[0], p.uv[3] ) };
		polygon.colour = p.colour;
		polygon_face( polygon.points, polygon.uvs, polygon.normal );
		return;
	}
	if ( p.orientation == 1 ) { // upright, turning about z towards the viewer
		const Vector3 flat( viewer.x(), viewer.y(), p.centre.z() );
		surface_addSprite( surface, p.centre, p.radius, flat == p.centre ? viewer : flat, p.colour, p.uv, p.roll );
	}
	else if ( p.orientation >= 2 ) // lying flat across the control point's up axis: seen from that side
		surface_addSprite( surface, p.centre, p.radius, p.centre + p.normal * ( vector3_dot( viewer - p.centre, p.normal ) < 0 ? -1.f : 1.f ), p.colour, p.uv, p.roll );
	else
		surface_addSprite( surface, p.centre, p.radius, viewer, p.colour, p.uv, p.roll );
}

bool particles_simulate( const char* name, const Vector3& origin, const Vector3 axes[3], float time,
                         const std::function<void( const ParticleSprite& )>& sprite, ParticleCollision* collision ){
	load();
	const auto found = g_particleDefs.find( lowered( name ) );
	if ( found == g_particleDefs.end() )
		return false;
	g_budget = 600; // sprites per system drawn
	g_collision = collision;
	if ( collision != nullptr ) { // traced again at most 5 times a second while the system or the scene keeps changing (a drag)
		const unsigned scene = entity_sceneChangeCount();
		if ( ( collision->origin != origin || collision->scene != scene ) && std::fabs( time - collision->tracedAt ) >= 0.2f ) {
			collision->origin = origin, collision->scene = scene, collision->tracedAt = time;
			collision->planes.clear(), collision->heights.clear();
		}
		if ( collision->wanted > collision->reach ) // particles went off the height field: a wider one
			collision->heights.clear();
	}
	simulate( found->second, origin, axes, time, 1, 0, sprite );
	return true;
}

void particles_forEach( const std::function<void( const char* name )>& visit ){
	load();
	for ( const auto& [key, def] : g_particleDefs )
		visit( def.name.c_str() );
}

static std::map<std::string, MaterialSurface> g_previewSurfaces; // by material, kept for the shaders they hold

void particles_release(){
	g_previewSurfaces.clear();
}

void particles_render( Renderer& renderer, const char* name, const Vector3& viewer, float time, Vector3& mins, Vector3& maxs ){
	auto& surfaces = g_previewSurfaces;
	for ( auto& [material, surface] : surfaces )
		surface.m_polygons.clear();
	const Vector3 axes[3] = { Vector3( 1, 0, 0 ), Vector3( 0, 1, 0 ), Vector3( 0, 0, 1 ) };
	particles_simulate( name, Vector3( 0, 0, 0 ), axes, time,
		[&]( const ParticleSprite& p ){
			MaterialSurface& surface = surfaces[p.material];
			if ( string_empty( surface.name() ) ) {
				surface.m_tinted = true;
				surface.materialChanged( material_keyName( p.material ).c_str() );
			}
			particle_addSprite( surface, p, viewer );
			for ( int i = 0; i < 3; ++i ) {
				mins[i] = std::min( mins[i], p.centre[i] - p.radius );
				maxs[i] = std::max( maxs[i], p.centre[i] + p.radius );
			}
		} );
	for ( const auto& [material, surface] : surfaces )
		surface.draw( renderer );
}
