#pragma once

// MesaRadiant: Valve texture files (.vtf), laid out as Black Mesa's vtf code reads them (vtf/vtf.cpp): the
// header, then (7.3+) a resource directory, and the image data from the smallest mip to the largest, each mip
// holding every frame, each frame every face. Pixels come out as RGBA8888.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace vtf
{
enum Format : int32_t // Source's ImageFormat numbers (bitmap/imageformat.h)
{
	RGBA8888 = 0, ABGR8888, RGB888, BGR888, RGB565, I8, IA88, P8, A8, RGB888_BLUESCREEN, BGR888_BLUESCREEN, ARGB8888,
	BGRA8888, DXT1, DXT3, DXT5, BGRX8888, BGR565, BGRX5551, BGRA4444, DXT1_ONEBITALPHA, BGRA5551, UV88, UVWQ8888,
	RGBA16161616F, RGBA16161616, UVLX8888, R32F, RGB323232F, RGBA32323232F,
	ATI2N = 37, ATI1N = 38,
};

constexpr uint32_t FLAG_NORMAL = 0x80, FLAG_NOMIP = 0x100, FLAG_NOLOD = 0x200, FLAG_ENVMAP = 0x4000;
constexpr uint32_t RESOURCE_IMAGE = 0x30, RESOURCE_SHEET = 0x10; // resource tags, first byte (vtf.h VTF_*RSRC*)

inline int blockBytes( Format f ){ // bytes per 4x4 block, 0 for formats stored per pixel
	return f == DXT1 || f == DXT1_ONEBITALPHA || f == ATI1N ? 8 : f == DXT3 || f == DXT5 || f == ATI2N ? 16 : 0;
}
inline int pixelBytes( Format f ){
	switch ( f ) {
	case RGBA8888: case ABGR8888: case ARGB8888: case BGRA8888: case BGRX8888: case UVWQ8888: case UVLX8888: case R32F: return 4;
	case RGB888: case BGR888: case RGB888_BLUESCREEN: case BGR888_BLUESCREEN: return 3;
	case RGB565: case BGR565: case IA88: case BGRX5551: case BGRA4444: case BGRA5551: case UV88: return 2;
	case I8: case P8: case A8: return 1;
	case RGBA16161616F: case RGBA16161616: return 8;
	case RGB323232F: return 12;
	case RGBA32323232F: return 16;
	default: return 0;
	}
}
inline std::size_t imageBytes( Format f, int w, int h, int d = 1 ){
	if ( const int block = blockBytes( f ) )
		return std::size_t( ( w + 3 ) / 4 ) * ( ( h + 3 ) / 4 ) * block * d;
	return std::size_t( w ) * h * d * pixelBytes( f );
}

namespace detail
{
inline uint16_t u16( const uint8_t* p ){ return uint16_t( p[0] | p[1] << 8 ); }
inline uint32_t u32( const uint8_t* p ){ return p[0] | p[1] << 8 | p[2] << 16 | uint32_t( p[3] ) << 24; }
inline void rgb565( uint16_t c, uint8_t* out ){
	out[0] = uint8_t( ( c >> 11 & 31 ) * 255 / 31 );
	out[1] = uint8_t( ( c >> 5 & 63 ) * 255 / 63 );
	out[2] = uint8_t( ( c & 31 ) * 255 / 31 );
}
// a BC4 (DXT5 alpha / ATI1N / ATI2N) channel block: 16 values
inline void alphaBlock( const uint8_t* b, uint8_t* values ){
	uint8_t a[8] = { b[0], b[1] };
	if ( a[0] > a[1] )
		for ( int i = 1; i < 7; ++i ) a[i + 1] = uint8_t( ( ( 7 - i ) * a[0] + i * a[1] ) / 7 );
	else {
		for ( int i = 1; i < 5; ++i ) a[i + 1] = uint8_t( ( ( 5 - i ) * a[0] + i * a[1] ) / 5 );
		a[6] = 0, a[7] = 255;
	}
	uint64_t bits = 0;
	for ( int i = 0; i < 6; ++i ) bits |= uint64_t( b[2 + i] ) << ( 8 * i );
	for ( int i = 0; i < 16; ++i ) values[i] = a[bits >> ( 3 * i ) & 7];
}
// a DXT colour block into 16 RGBA pixels
inline void colourBlock( const uint8_t* b, uint8_t* px, bool dxt1 ){
	const uint16_t c0 = u16( b ), c1 = u16( b + 2 );
	uint8_t c[4][4] = {};
	rgb565( c0, c[0] ), rgb565( c1, c[1] );
	c[0][3] = c[1][3] = c[2][3] = c[3][3] = 255;
	for ( int k = 0; k < 3; ++k ) {
		if ( c0 > c1 || !dxt1 ) {
			c[2][k] = uint8_t( ( 2 * c[0][k] + c[1][k] ) / 3 );
			c[3][k] = uint8_t( ( c[0][k] + 2 * c[1][k] ) / 3 );
		} else {
			c[2][k] = uint8_t( ( c[0][k] + c[1][k] ) / 2 );
			c[3][k] = 0;
		}
	}
	if ( dxt1 && c0 <= c1 )
		c[3][3] = 0;
	const uint32_t bits = u32( b + 4 );
	for ( int i = 0; i < 16; ++i )
		std::memcpy( px + 4 * i, c[bits >> ( 2 * i ) & 3], 4 );
}
inline float half( uint16_t h ){
	const int e = h >> 10 & 31, m = h & 1023;
	const float v = e == 0 ? std::ldexp( float( m ), -24 ) : e == 31 ? 65504.f : std::ldexp( float( m | 1024 ), e - 25 );
	return h & 0x8000 ? -v : v;
}
inline uint8_t unit( float v ){
	return uint8_t( std::clamp( v, 0.f, 1.f ) * 255.f + .5f );
}
}

// pixels of one w x h image in format f as RGBA8888 (out: w * h * 4); false for formats it doesn't know
inline bool toRGBA( Format f, const uint8_t* src, int w, int h, uint8_t* out ){
	using namespace detail;
	if ( const int block = blockBytes( f ) ) {
		uint8_t px[64], values[16], values2[16];
		for ( int by = 0; by < h; by += 4 )
			for ( int bx = 0; bx < w; bx += 4, src += block ) {
				switch ( f ) {
				case DXT1: case DXT1_ONEBITALPHA: colourBlock( src, px, true ); break;
				case DXT3:
					colourBlock( src + 8, px, false );
					for ( int i = 0; i < 16; ++i ) px[4 * i + 3] = uint8_t( ( src[i / 2] >> ( 4 * ( i & 1 ) ) & 15 ) * 17 );
					break;
				case DXT5:
					colourBlock( src + 8, px, false );
					alphaBlock( src, values );
					for ( int i = 0; i < 16; ++i ) px[4 * i + 3] = values[i];
					break;
				case ATI1N:
					alphaBlock( src, values );
					for ( int i = 0; i < 16; ++i ) px[4 * i] = px[4 * i + 1] = px[4 * i + 2] = values[i], px[4 * i + 3] = 255;
					break;
				default: { // ATI2N: two channel blocks, x and y of a normal; z rebuilt
					alphaBlock( src, values ), alphaBlock( src + 8, values2 );
					for ( int i = 0; i < 16; ++i ) {
						const float x = values[i] / 127.5f - 1, y = values2[i] / 127.5f - 1;
						px[4 * i] = values[i], px[4 * i + 1] = values2[i];
						px[4 * i + 2] = unit( std::sqrt( std::max( 0.f, 1 - x * x - y * y ) ) * .5f + .5f ), px[4 * i + 3] = 255;
					}
				}
				}
				for ( int y = 0; y < 4 && by + y < h; ++y )
					for ( int x = 0; x < 4 && bx + x < w; ++x )
						std::memcpy( out + 4 * ( std::size_t( by + y ) * w + bx + x ), px + 4 * ( 4 * y + x ), 4 );
			}
		return true;
	}
	const int size = pixelBytes( f );
	if ( size == 0 || f == P8 )
		return false;
	for ( std::size_t i = 0, n = std::size_t( w ) * h; i < n; ++i, src += size, out += 4 ) {
		const uint8_t* s = src;
		switch ( f ) {
		case RGBA8888: case UVWQ8888: case UVLX8888: std::memcpy( out, s, 4 ); break;
		case ABGR8888: out[0] = s[3], out[1] = s[2], out[2] = s[1], out[3] = s[0]; break;
		case ARGB8888: out[0] = s[1], out[1] = s[2], out[2] = s[3], out[3] = s[0]; break;
		case BGRA8888: out[0] = s[2], out[1] = s[1], out[2] = s[0], out[3] = s[3]; break;
		case BGRX8888: out[0] = s[2], out[1] = s[1], out[2] = s[0], out[3] = 255; break;
		case RGB888: out[0] = s[0], out[1] = s[1], out[2] = s[2], out[3] = 255; break;
		case BGR888: out[0] = s[2], out[1] = s[1], out[2] = s[0], out[3] = 255; break;
		case RGB888_BLUESCREEN: case BGR888_BLUESCREEN: { // pure blue is transparent
			const bool rgb = f == RGB888_BLUESCREEN;
			out[0] = s[rgb ? 0 : 2], out[1] = s[1], out[2] = s[rgb ? 2 : 0];
			out[3] = out[0] == 0 && out[1] == 0 && out[2] == 255 ? 0 : 255;
			break;
		}
		case RGB565: rgb565( u16( s ), out ), out[3] = 255; break;
		case BGR565: { uint8_t c[3]; rgb565( u16( s ), c ); out[0] = c[2], out[1] = c[1], out[2] = c[0], out[3] = 255; break; }
		case BGRX5551: case BGRA5551: {
			const uint16_t c = u16( s );
			out[0] = uint8_t( ( c >> 10 & 31 ) * 255 / 31 ), out[1] = uint8_t( ( c >> 5 & 31 ) * 255 / 31 ), out[2] = uint8_t( ( c & 31 ) * 255 / 31 );
			out[3] = f == BGRA5551 && !( c & 0x8000 ) ? 0 : 255;
			break;
		}
		case BGRA4444: {
			const uint16_t c = u16( s );
			out[0] = uint8_t( ( c >> 8 & 15 ) * 17 ), out[1] = uint8_t( ( c >> 4 & 15 ) * 17 ), out[2] = uint8_t( ( c & 15 ) * 17 ), out[3] = uint8_t( ( c >> 12 ) * 17 );
			break;
		}
		case I8: out[0] = out[1] = out[2] = s[0], out[3] = 255; break;
		case IA88: out[0] = out[1] = out[2] = s[0], out[3] = s[1]; break;
		case A8: out[0] = out[1] = out[2] = 255, out[3] = s[0]; break;
		case UV88: out[0] = s[0], out[1] = s[1], out[2] = 0, out[3] = 255; break;
		case RGBA16161616F: for ( int k = 0; k < 4; ++k ) out[k] = unit( half( u16( s + 2 * k ) ) ); break;
		case RGBA16161616: for ( int k = 0; k < 4; ++k ) out[k] = uint8_t( u16( s + 2 * k ) >> 8 ); break;
		case R32F: { float v; std::memcpy( &v, s, 4 ); out[0] = out[1] = out[2] = unit( v ), out[3] = 255; break; }
		case RGB323232F: case RGBA32323232F:
			for ( int k = 0; k < 4; ++k ) {
				float v = 1;
				if ( k < 3 || f == RGBA32323232F )
					std::memcpy( &v, s + 4 * k, 4 );
				out[k] = unit( v );
			}
			break;
		default: return false;
		}
	}
	return true;
}

class Texture
{
	const uint8_t* m_data = nullptr;
	std::size_t m_size = 0;
	std::size_t m_image = 0; // where the high-res data starts
	std::vector<std::pair<uint32_t, uint32_t>> m_resources; // tag (3 bytes) | flags << 24, offset or value
public:
	int version = 0, width = 0, height = 0, depth = 1, frames = 1, faces = 1, mips = 1;
	uint32_t flags = 0;
	Format format = RGBA8888;
	float reflectivity[3] = {};

	bool parse( const void* data, std::size_t size ){
		using namespace detail;
		m_data = static_cast<const uint8_t*>( data ), m_size = size;
		const uint8_t* h = m_data;
		if ( size < 64 || std::memcmp( h, "VTF", 4 ) != 0 || u32( h + 4 ) != 7 )
			return false;
		version = int( u32( h + 8 ) );
		const uint32_t headerSize = u32( h + 12 );
		width = u16( h + 16 ), height = u16( h + 18 ), flags = u32( h + 20 ), frames = std::max<int>( 1, u16( h + 24 ) );
		const uint16_t startFrame = u16( h + 26 );
		std::memcpy( reflectivity, h + 32, sizeof( reflectivity ) );
		format = Format( int32_t( u32( h + 52 ) ) ), mips = std::max( 1, int( h[56] ) );
		const Format lowFormat = Format( int32_t( u32( h + 57 ) ) );
		const int lowWidth = h[61], lowHeight = h[62];
		depth = version >= 2 && size >= 65 ? std::max<int>( 1, u16( h + 63 ) ) : 1;
		if ( width <= 0 || height <= 0 || ( pixelBytes( format ) == 0 && blockBytes( format ) == 0 ) )
			return false;
		if ( version >= 3 ) {
			const uint32_t count = size >= 72 ? u32( h + 68 ) : 0;
			for ( uint32_t i = 0; i < count && 80 + 8 * ( i + 1 ) <= size; ++i ) {
				const uint8_t* entry = h + 80 + 8 * i;
				m_resources.emplace_back( u32( entry ), u32( entry + 4 ) );
				if ( entry[0] == RESOURCE_IMAGE )
					m_image = u32( entry + 4 );
			}
		} else {
			m_image = headerSize + ( lowFormat >= 0 && lowWidth && lowHeight ? imageBytes( lowFormat, lowWidth, lowHeight ) : 0 );
		}
		// cubemaps: 7 faces (the last a spheremap) as the game counts them, 6 in 7.0 files and in those written without it
		faces = flags & FLAG_ENVMAP ? ( version < 1 || startFrame == 0xffff ? 6 : 7 ) : 1;
		if ( faces == 7 && m_image + dataBytes() > size )
			faces = 6;
		return m_image > 0 && m_image + dataBytes() <= size;
	}
	std::size_t dataBytes() const {
		std::size_t total = 0;
		for ( int m = 0; m < mips; ++m )
			total += mipBytes( m ) * frames * faces;
		return total;
	}
	int mipWidth( int mip ) const { return std::max( 1, width >> mip ); }
	int mipHeight( int mip ) const { return std::max( 1, height >> mip ); }
	int mipDepth( int mip ) const { return std::max( 1, depth >> mip ); }
	std::size_t mipBytes( int mip ) const {
		return imageBytes( format, mipWidth( mip ), mipHeight( mip ), mipDepth( mip ) );
	}
	// the stored pixels of one frame, face and mip (0: the largest)
	const uint8_t* image( int frame = 0, int face = 0, int mip = 0 ) const {
		if ( frame >= frames || face >= faces || mip >= mips )
			return nullptr;
		std::size_t at = m_image;
		for ( int m = mips - 1; m > mip; --m )
			at += mipBytes( m ) * frames * faces;
		at += ( std::size_t( frame ) * faces + face ) * mipBytes( mip );
		return at + mipBytes( mip ) <= m_size ? m_data + at : nullptr;
	}
	// one frame, face and mip (its first slice) as RGBA8888
	bool rgba( std::vector<uint8_t>& out, int frame = 0, int face = 0, int mip = 0 ) const {
		const uint8_t* src = image( frame, face, mip );
		if ( src == nullptr )
			return false;
		out.resize( std::size_t( mipWidth( mip ) ) * mipHeight( mip ) * 4 );
		return toRGBA( format, src, mipWidth( mip ), mipHeight( mip ), out.data() );
	}
	// a resource's data (tag: its first byte, e.g. RESOURCE_SHEET), nullptr when the file has none
	const uint8_t* resource( uint32_t tag, std::size_t& bytes ) const {
		for ( const auto& [ id, value ] : m_resources )
			if ( ( id & 0xffffff ) == tag ) {
				if ( id >> 24 & 2 ) // the value is the data itself
					return bytes = 0, nullptr;
				if ( std::size_t( value ) + 4 > m_size || value + 4 + std::size_t( detail::u32( m_data + value ) ) > m_size )
					return nullptr;
				bytes = detail::u32( m_data + value );
				return m_data + value + 4;
			}
		return nullptr;
	}
};

// a sprite sheet resource (particles/psheet.cpp): sequences of frames, each with its texture rectangle
struct SheetFrame
{
	float duration, left, top, right, bottom;
};
struct SheetSequence
{
	bool loop;
	std::vector<SheetFrame> frames;
};
inline std::vector<SheetSequence> parseSheet( const uint8_t* data, std::size_t size ){
	std::vector<SheetSequence> sequences;
	std::size_t at = 0;
	const auto next = [&]( auto& value ){
		if ( at + 4 > size )
			return false;
		std::memcpy( &value, data + at, 4 );
		at += 4;
		return true;
	};
	int32_t version = 0, count = 0;
	if ( !next( version ) || !next( count ) )
		return sequences;
	const int coords = version ? 4 : 1; // version 1 frames have 4 images (MAX_IMAGES_PER_FRAME_ON_DISK); the first is used
	for ( int32_t s = 0; s < count; ++s ) {
		int32_t number, clamp, frameCount;
		float total;
		if ( !next( number ) || !next( clamp ) || !next( frameCount ) || !next( total ) || frameCount < 0 )
			break;
		auto& sequence = sequences.emplace_back( SheetSequence{ clamp == 0, {} } );
		for ( int32_t f = 0; f < frameCount; ++f ) {
			SheetFrame frame;
			if ( !next( frame.duration ) || !next( frame.left ) || !next( frame.top ) || !next( frame.right ) || !next( frame.bottom ) )
				return sequences;
			at += std::size_t( coords - 1 ) * 16;
			sequence.frames.push_back( frame );
		}
	}
	return sequences;
}

// a 7.2 VTF of an RGBA8888 image, stored as BGRA8888 (alpha) or BGR888, with box-filtered mips
inline std::vector<uint8_t> write( const uint8_t* rgba, int width, int height, bool alpha, uint32_t flags = 0 ){
	const Format format = alpha ? BGRA8888 : BGR888;
	const int bytes = alpha ? 4 : 3;
	std::vector<std::vector<uint8_t>> levels{ std::vector<uint8_t>( rgba, rgba + std::size_t( width ) * height * 4 ) };
	for ( int w = width, h = height; ( w > 1 || h > 1 ) && !( flags & FLAG_NOMIP ); ) {
		const int nw = std::max( 1, w / 2 ), nh = std::max( 1, h / 2 );
		const auto& src = levels.back();
		std::vector<uint8_t> dst( std::size_t( nw ) * nh * 4 );
		for ( int y = 0; y < nh; ++y )
			for ( int x = 0; x < nw; ++x )
				for ( int k = 0; k < 4; ++k ) {
					int sum = 0, n = 0;
					for ( int dy = 0; dy < 2 && 2 * y + dy < h; ++dy )
						for ( int dx = 0; dx < 2 && 2 * x + dx < w; ++dx, ++n )
							sum += src[4 * ( std::size_t( 2 * y + dy ) * w + 2 * x + dx ) + k];
					dst[4 * ( std::size_t( y ) * nw + x ) + k] = uint8_t( sum / n );
				}
		levels.push_back( std::move( dst ) );
		w = nw, h = nh;
	}
	std::vector<uint8_t> out( 80, 0 );
	const auto put32 = [&]( std::size_t at, uint32_t v ){ std::memcpy( out.data() + at, &v, 4 ); };
	const auto put16 = [&]( std::size_t at, uint16_t v ){ std::memcpy( out.data() + at, &v, 2 ); };
	std::memcpy( out.data(), "VTF", 4 );
	put32( 4, 7 ), put32( 8, 2 ), put32( 12, 80 );
	put16( 16, uint16_t( width ) ), put16( 18, uint16_t( height ) ), put32( 20, flags ), put16( 24, 1 );
	float sum[3] = {};
	for ( std::size_t i = 0; i < levels[0].size(); i += 4 )
		for ( int k = 0; k < 3; ++k ) sum[k] += std::pow( levels[0][i + k] / 255.f, 2.2f );
	for ( int k = 0; k < 3; ++k ) {
		const float r = sum[k] / ( levels[0].size() / 4 );
		std::memcpy( out.data() + 32 + 4 * k, &r, 4 );
	}
	const float bump = 1;
	std::memcpy( out.data() + 48, &bump, 4 );
	put32( 52, uint32_t( format ) ), out[56] = uint8_t( levels.size() );
	put32( 57, uint32_t( -1 ) ), put16( 63, 1 ); // no low-res image; depth 1
	for ( std::size_t m = levels.size(); m-- > 0; )
		for ( std::size_t i = 0; i < levels[m].size(); i += 4 ) {
			const uint8_t* p = levels[m].data() + i;
			const uint8_t px[4] = { p[2], p[1], p[0], p[3] };
			out.insert( out.end(), px, px + bytes );
		}
	return out;
}
}
