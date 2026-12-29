#pragma once

// MesaRadiant: binary DMX (encoding "binary" 1 and 2: Black Mesa's .pcf particle files). Layout, as the engine
// writes it: a text header line ended by a NUL; (v2) a string table: int16 count, NUL-ended strings; int32 element
// count, each element's type (v2: int16 string index, v1: string), name (string) and 16-byte id; then each
// element's attributes: int32 count, each a name (as the type), a type byte and its value. Elements are referred
// to by int32 index (-1 none, -2 an external id string follows). Little-endian.

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace dmx
{
struct Ref { int32_t index; };
using Vector3 = std::array<float, 3>;
using Color = std::array<uint8_t, 4>; // r g b a
// the values the editor reads; other types are skipped
using Value = std::variant<std::monostate, int32_t, float, bool, std::string, Vector3, Color, Ref, std::vector<Ref>>;

struct Element
{
	std::string type, name;
	std::vector<std::pair<std::string, Value>> attributes;
	// the attribute of that name (case ignored), nullptr when it has none
	const Value* get( std::string_view key ) const {
		for ( const auto& [ name, value ] : attributes )
			if ( name.size() == key.size() && std::equal( name.begin(), name.end(), key.begin(), []( char a, char b ){ return ( a | 32 ) == ( b | 32 ); } ) )
				return &value;
		return nullptr;
	}
};

// false when it is not a binary DMX of version 1 or 2, or is cut short
inline bool read( const std::byte* data, std::size_t size, std::vector<Element>& elements ){
	const auto* p = reinterpret_cast<const char*>( data );
	std::size_t at = 0;
	bool ok = true;
	const auto take = [&]( void* out, std::size_t n ){
		if ( at + n > size )
			return ok = false;
		std::memcpy( out, p + at, n );
		at += n;
		return true;
	};
	const auto i32 = [&]{ int32_t v = 0; take( &v, 4 ); return v; };
	const auto i16 = [&]{ uint16_t v = 0; take( &v, 2 ); return v; };
	const auto str = [&]{
		const void* end = std::memchr( p + at, 0, at < size ? size - at : 0 );
		if ( end == nullptr ) {
			ok = false;
			return std::string();
		}
		std::string s( p + at, static_cast<const char*>( end ) );
		at += s.size() + 1;
		return s;
	};
	const std::string header = str();
	int version = 0;
	if ( !ok || std::sscanf( header.c_str(), "<!-- dmx encoding binary %d", &version ) != 1 || version < 1 || version > 2 )
		return false;
	std::vector<std::string> strings;
	if ( version >= 2 )
		for ( int n = i16(); n-- > 0 && ok; )
			strings.push_back( str() );
	const auto symbol = [&]{
		if ( version < 2 )
			return str();
		const uint16_t i = i16();
		return i < strings.size() ? strings[i] : ( ok = false, std::string() );
	};
	const int32_t count = i32();
	if ( !ok || count < 0 || std::size_t( count ) > size )
		return false;
	elements.resize( count );
	for ( auto& e : elements ) {
		e.type = symbol(), e.name = str();
		at += 16; // the id
	}
	const auto ref = [&]{
		Ref r{ i32() };
		if ( r.index == -2 )
			str(), r.index = -1;
		return r;
	};
	for ( auto& e : elements ) {
		for ( int32_t n = i32(); n-- > 0 && ok; ) {
			std::string name = symbol();
			uint8_t type = 0;
			take( &type, 1 );
			Value value;
			const auto skipArray = [&]( std::size_t bytes ){ const int32_t k = i32(); at += std::size_t( std::max( k, 0 ) ) * bytes; };
			switch ( type ) {
			case 1: value = ref(); break; // element
			case 2: value = i32(); break; // int
			case 3: { float f; take( &f, 4 ); value = f; break; }
			case 4: { uint8_t b = 0; take( &b, 1 ); value = b != 0; break; }
			case 5: value = str(); break; // string
			case 6: at += std::size_t( std::max( i32(), 0 ) ); break; // void: bytes
			case 7: at += 16; break; // object id
			case 8: { Color c; take( c.data(), 4 ); value = c; break; }
			case 9: at += 8; break; // vector2
			case 10: { Vector3 v; take( v.data(), 12 ); value = v; break; }
			case 11: at += 16; break; // vector4
			case 12: at += 12; break; // qangle
			case 13: at += 16; break; // quaternion
			case 14: at += 64; break; // matrix
			case 15: { std::vector<Ref> list( std::max( i32(), 0 ) ); for ( auto& r : list ) r = ref(); value = std::move( list ); break; }
			case 16: case 17: skipArray( 4 ); break; // int, float arrays
			case 18: skipArray( 1 ); break; // bool array
			case 19: for ( int32_t k = i32(); k-- > 0 && ok; ) str(); break; // string array
			case 20: for ( int32_t k = i32(); k-- > 0 && ok; ) at += std::size_t( std::max( i32(), 0 ) ); break; // void array
			case 21: skipArray( 16 ); break; // object ids
			case 22: skipArray( 4 ); break; // colours
			case 23: skipArray( 8 ); break; // vector2s
			case 24: skipArray( 12 ); break; // vector3s
			case 25: skipArray( 16 ); break; // vector4s
			case 26: skipArray( 12 ); break; // qangles
			case 27: skipArray( 16 ); break; // quaternions
			case 28: skipArray( 64 ); break; // matrices
			default: return false;
			}
			if ( at > size )
				ok = false;
			e.attributes.emplace_back( std::move( name ), std::move( value ) );
		}
		if ( !ok )
			return false;
	}
	return ok;
}
}
