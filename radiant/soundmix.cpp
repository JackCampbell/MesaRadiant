// the sound previews' audio output (soundmix.h): one AudioQueue on macOS, its own header kept away from the editor's
// (MacTypes' Handle); none elsewhere: the previews play through ffplay there (soundwindow.cpp)

#include "soundmix.h"

#ifdef __APPLE__
#include <AudioToolbox/AudioQueue.h>
#include <atomic>

namespace
{
constexpr int c_frames = 1024;	///< 23 ms a buffer
AudioQueueRef g_queue = nullptr;
AudioQueueBufferRef g_buffers[3]{};
std::atomic<bool> g_running = false;
void ( *g_fill )( void*, float*, std::size_t ) = nullptr;
void* g_context = nullptr;

void fill( void*, AudioQueueRef queue, AudioQueueBufferRef buffer ){
	if ( !g_running )
		return;
	g_fill( g_context, static_cast<float*>( buffer->mAudioData ), c_frames );
	buffer->mAudioDataByteSize = c_frames * 2 * sizeof( float );
	AudioQueueEnqueueBuffer( queue, buffer, 0, nullptr );
}
}

bool SoundOutput_start( void ( *fill_ )( void* context, float* out, std::size_t frames ), void* context ){
	if ( g_running )
		return true;
	if ( g_queue == nullptr ) {
		AudioStreamBasicDescription format{};
		format.mSampleRate = c_soundRate;
		format.mFormatID = kAudioFormatLinearPCM;
		format.mFormatFlags = kLinearPCMFormatFlagIsFloat | kLinearPCMFormatFlagIsPacked;
		format.mBytesPerPacket = format.mBytesPerFrame = 2 * sizeof( float );
		format.mFramesPerPacket = 1;
		format.mChannelsPerFrame = 2;
		format.mBitsPerChannel = 32;
		if ( AudioQueueNewOutput( &format, fill, nullptr, nullptr, nullptr, 0, &g_queue ) != noErr ) {
			g_queue = nullptr;
			return false;
		}
		for ( auto& buffer : g_buffers )
			AudioQueueAllocateBuffer( g_queue, c_frames * 2 * sizeof( float ), &buffer );
	}
	g_fill = fill_;
	g_context = context;
	g_running = true;
	for ( AudioQueueBufferRef buffer : g_buffers ) // primed, then refilled by the queue as each is played
		fill( nullptr, g_queue, buffer );
	if ( AudioQueueStart( g_queue, nullptr ) != noErr ) {
		SoundOutput_stop();
		return false;
	}
	return true;
}

void SoundOutput_stop(){
	if ( !g_running )
		return;
	g_running = false;
	AudioQueueStop( g_queue, true ); // immediate: returns once its thread is out of fill
}
#else
bool SoundOutput_start( void ( * )( void*, float*, std::size_t ), void* ){
	return false;
}
void SoundOutput_stop(){
}
#endif
