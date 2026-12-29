#pragma once

// text files of the game's filesystem read whole, and KeyValues-style text (soundscripts, character manifest, .vcd)
// as a flat token list: quoted or bare words and braces, // comments skipped

#include "ifilesystem.h"
#include "iarchive.h"
#include "idatastream.h"
#include <cctype>
#include <string>
#include <vector>

inline std::string VFS_readText( const char* path ){
	std::string text;
	if ( ArchiveTextFile* file = GlobalFileSystem().openTextFile( path ) ) {
		char buffer[4096];
		for ( std::size_t size; ( size = file->getInputStream().read( buffer, sizeof( buffer ) ) ) != 0; )
			text.append( buffer, size );
		file->release();
	}
	return text;
}

inline std::vector<std::string> KeyValues_tokenize( const std::string& text ){
	std::vector<std::string> tokens;
	for ( std::size_t i = 0; i < text.size(); ) {
		const char c = text[i];
		if ( isspace( static_cast<unsigned char>( c ) ) )
			++i;
		else if ( c == '/' && i + 1 < text.size() && text[i + 1] == '/' )
			i = text.find( '\n', i ) == std::string::npos ? text.size() : text.find( '\n', i );
		else if ( c == '{' || c == '}' )
			tokens.emplace_back( 1, c ), ++i;
		else if ( c == '"' ) {
			const std::size_t end = text.find( '"', i + 1 );
			tokens.push_back( text.substr( i + 1, ( end == std::string::npos ? text.size() : end ) - i - 1 ) );
			i = end == std::string::npos ? text.size() : end + 1;
		}
		else {
			const std::size_t end = text.find_first_of( " \t\r\n{}\"", i );
			tokens.push_back( text.substr( i, ( end == std::string::npos ? text.size() : end ) - i ) );
			i = end == std::string::npos ? text.size() : end;
		}
	}
	return tokens;
}
