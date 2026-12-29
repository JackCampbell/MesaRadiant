// The sound previews' mixing math (soundwindow.cpp): Source's distance gain and the stereo pan from a listener, and
// voices resampled by their pitch and mixed into a stereo buffer. No Qt or editor state: the audio thread runs it.

#pragma once

#include "math/vector.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <utility>
#include <vector>

// where sounds are heard from: the 3D view's camera; known false: no camera, everything flat
struct SoundListener
{
	Vector3 origin{ 0, 0, 0 };
	float yaw = 0;	///< radians
	bool known = false;
};

// a sound at origin heard by the listener: Source's distance gain for its soundlevel (sound_shared.cpp
// SND_GetGainFromMult, snd_refdb 60 at snd_refdist 36, foliage loss, the gain compression near 1) and how far right
// of the listener it is, -1..1 (the stereo crossfade); soundlevel 0 plays everywhere: full, centred
inline std::pair<float, float> spatialize( const SoundListener& listener, const Vector3& origin, float soundlevel ){
	if ( !listener.known || soundlevel <= 0 )
		return { 1, 0 };
	const Vector3 to = origin - listener.origin;
	const float distance = vector3_length( to );
	const float relative = distance * std::pow( 10.f, ( 60 - soundlevel ) / 20 ) / 36 * std::pow( 10.f, 4 * distance / 1200 / 20 );
	float gain = relative > 0.1f ? 1 / relative : 10;
	if ( gain > 0.5f ) {
		const float power = soundlevel > 90 ? 2.5f + ( int( soundlevel ) - 90 ) * ( 0.8f - 2.5f ) / 50 : 2.5f;
		gain = 1 - 1 / ( -1 / ( std::pow( 0.5f, power ) * ( 0.5f - 1 ) ) * std::pow( gain, power ) );
	}
	if ( gain < 0.01f )
		gain = std::max( 0.01f * ( 2 - relative * 0.01f ), 0.001f );
	const float right = distance > 1 ? ( to.x() * std::sin( listener.yaw ) - to.y() * std::cos( listener.yaw ) ) / distance : 0;
	return { gain, right };
}

struct SoundVoice
{
	std::vector<float> samples;	///< -1..1, channels interleaved
	int channels = 1;
	double step = 1;	///< its frames per output frame: its rate * pitch / the output's
	float volume = 1, soundlevel = 0;
	std::optional<Vector3> origin;	///< where it sounds from; none: flat
	bool loop = false;
	double at = 0;	///< the frame reached
	float left = -1, right = -1;	///< the gains it was last mixed with; -1: none yet
};

// adds frames of the voice into out (stereo, interleaved), linearly resampled; its gain and pan from the listener now,
// ramped over the buffer from the last ones (no clicks while the camera moves); a mono voice is panned, a stereo one
// (its first two channels) only attenuated. false: it has ended
inline bool mixVoice( SoundVoice& voice, float* out, std::size_t frames, const SoundListener& listener ){
	const std::size_t length = voice.samples.size() / std::max( voice.channels, 1 );
	if ( length == 0 )
		return false;
	const auto [ gain, pan ] = voice.origin ? spatialize( listener, *voice.origin, voice.soundlevel ) : std::pair( 1.f, 0.f );
	const bool mono = voice.channels == 1;
	const float left = voice.volume * gain * ( mono ? std::min( 1 - pan, 1.f ) : 1 ), right = voice.volume * gain * ( mono ? std::min( 1 + pan, 1.f ) : 1 );
	if ( voice.left < 0 )
		voice.left = left, voice.right = right;
	for ( std::size_t f = 0; f < frames; ++f ) {
		if ( voice.at >= length ) {
			if ( !voice.loop )
				return false;
			voice.at = std::fmod( voice.at, double( length ) );
		}
		const std::size_t i = std::size_t( voice.at ), next = i + 1 < length ? i + 1 : voice.loop ? 0 : i;
		const float t = float( voice.at - i ), ramp = float( f + 1 ) / frames;
		for ( int c = 0; c < 2; ++c ) {
			const int channel = std::min( c, voice.channels - 1 );
			const float a = voice.samples[i * voice.channels + channel], b = voice.samples[next * voice.channels + channel];
			const float from = c == 0 ? voice.left : voice.right, to = c == 0 ? left : right;
			out[2 * f + c] += ( a + ( b - a ) * t ) * ( from + ( to - from ) * ramp );
		}
		voice.at += voice.step;
	}
	voice.left = left, voice.right = right;
	return true;
}

// out (frames stereo) is the voices mixed, clipped to -1..1; those that ended are dropped
// ponytail: a hard clip, a limiter if many loud voices together distort
inline void mixVoices( std::map<int, SoundVoice>& voices, float* out, std::size_t frames, const SoundListener& listener ){
	std::fill_n( out, frames * 2, 0.f );
	std::erase_if( voices, [&]( auto& voice ){ return !mixVoice( voice.second, out, frames, listener ); } );
	for ( std::size_t i = 0; i < frames * 2; ++i )
		out[i] = std::clamp( out[i], -1.f, 1.f );
}

// the audio output: c_soundRate Hz stereo float buffers, fill(context, out, frames) writing each on the output's own
// thread (macOS AudioQueue); false: none (elsewhere than macOS, or no device). Stop returns once fill isn't running
constexpr int c_soundRate = 44100;
bool SoundOutput_start( void ( *fill )( void* context, float* out, std::size_t frames ), void* context );
void SoundOutput_stop();
