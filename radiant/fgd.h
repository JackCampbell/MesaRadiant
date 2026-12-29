#pragma once

// MesaRadiant: Hammer's entity definition files (.fgd):
//   @include "file.fgd"   @mapsize(-16384, 16384)   @MaterialExclusion [ "dir" ... ]   @AutoVisGroup = "x" [ ... ]
//   @PointClass base(A, B) studio("x.mdl") = classname : "description" [
//       key(type) readonly report : "Display name" : default : "description"
//       key(choices) : "Display name" : default : "description" = [ value : "name" ... ]
//       spawnflags(flags) = [ bit : "name" : on-by-default : "description" ... ]
//       input Name(type) : "description"      output Name(type) : "description"
//   ]
// Strings are quoted ("a" + "b" joins them; one may end at the line's end) or bare; // starts a comment.
// @ExtendClass adds to a class read before it; any other class of the same name replaces it.

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fgd
{
struct Entity
{
	struct ClassProperty { std::string name, arguments; };
	struct Field { std::string name, valueType; bool readonly = false, reportable = false; std::string displayName, valueDefault, description; };
	struct FieldChoices
	{
		struct Choice { std::string value, displayName; };
		std::string name; bool readonly = false, reportable = false; std::string displayName, valueDefault, description;
		std::vector<Choice> choices;
	};
	struct FieldFlags
	{
		struct Flag { uint64_t value = 0; std::string displayName; bool enabledByDefault = false; std::string description; };
		std::string name; bool readonly = false, reportable = false; std::string displayName, description;
		std::vector<Flag> flags;
	};
	struct IO { std::string name, valueType, description; };

	std::string classType;
	std::vector<ClassProperty> classProperties;
	std::string description, docsURL;
	std::vector<Field> fields;
	std::vector<FieldChoices> fieldsWithChoices;
	std::vector<FieldFlags> fieldsWithFlags;
	std::vector<IO> inputs, outputs;
};

class FGD
{
	std::unordered_map<std::string, Entity> m_entities;
	std::vector<std::string> m_materialExclusionDirs;
	std::vector<std::filesystem::path> m_seen;

	struct Reader
	{
		std::string text;
		std::size_t at = 0;
		std::filesystem::path path;

		[[noreturn]] void fail( const char* what ) const {
			const auto line = 1 + std::count( text.begin(), text.begin() + std::min( at, text.size() ), '\n' );
			throw std::runtime_error( std::string( what ) + " (" + path.filename().string() + " line " + std::to_string( line ) + ")" );
		}
		bool done() const { return at >= text.size(); }
		char peek(){
			skip();
			return done() ? '\0' : text[at];
		}
		void skip(){
			while ( !done() ) {
				if ( std::isspace( static_cast<unsigned char>( text[at] ) ) )
					++at;
				else if ( text.compare( at, 2, "//" ) == 0 )
					while ( !done() && text[at] != '\n' ) ++at;
				else
					break;
			}
		}
		bool eat( char c ){
			if ( peek() != c )
				return false;
			++at;
			return true;
		}
		void expect( char c ){
			if ( !eat( c ) )
				fail( ( std::string( "expected '" ) + c + "'" ).c_str() );
		}
		// a bare word: up to a space or one of the stop characters
		std::string word( std::string_view stop ){
			skip();
			const std::size_t start = at;
			while ( !done() && !std::isspace( static_cast<unsigned char>( text[at] ) ) && stop.find( text[at] ) == std::string_view::npos )
				++at;
			return text.substr( start, at - start );
		}
		// text up to the closing parenthesis, after an opening one
		std::string parenthesized(){
			expect( '(' );
			const std::size_t end = text.find( ')', at );
			if ( end == std::string::npos )
				fail( "missing ')'" );
			std::string inside = text.substr( at, end - at );
			at = end + 1;
			return inside;
		}
		// a quoted string (joined with +), or a bare one; empty when the next thing is punctuation
		std::string string(){
			if ( peek() != '"' )
				return peek() == ':' || peek() == '=' || peek() == '[' || peek() == ']' ? std::string() : word( ":[]=" );
			std::string out;
			do {
				++at; // the quote
				while ( !done() && text[at] != '"' && text[at] != '\n' ) {
					if ( text[at] == '\\' && at + 1 < text.size() && ( text[at + 1] == 'n' || text[at + 1] == 't' || text[at + 1] == '"' ) ) {
						out += text[at + 1] == 'n' ? '\n' : text[at + 1] == 't' ? '\t' : '"';
						at += 2;
					} else
						out += text[at++];
				}
				if ( !done() && text[at] == '"' )
					++at;
				const std::size_t before = at;
				if ( !eat( '+' ) )
					break;
				if ( peek() != '"' ) { // a + with no string after it
					at = before;
					eat( '+' );
					break;
				}
			} while ( true );
			return out;
		}
		// readonly / report after a key's type
		void modifiers( bool& readonly, bool& reportable ){
			for ( int i = 0; i < 2; ++i ) {
				const std::size_t before = at;
				const std::string w = word( ":=[]" );
				if ( w == "readonly" )
					readonly = true;
				else if ( w == "report" )
					reportable = true;
				else {
					at = before;
					return;
				}
			}
		}
	};

	static void readKey( Reader& r, Entity& entity ){
		const std::string name = r.word( "(" );
		if ( name.empty() )
			r.fail( "expected a key" );
		if ( name == "input" || name == "output" || name == "Input" || name == "Output" ) {
			auto& io = ( name[0] == 'i' || name[0] == 'I' ? entity.inputs : entity.outputs ).emplace_back();
			io.name = r.word( "(" );
			io.valueType = r.parenthesized();
			if ( r.eat( ':' ) )
				io.description = r.string();
			return;
		}
		std::string type = r.parenthesized();
		type.erase( 0, type.find_first_not_of( " \t" ) );
		type.erase( type.find_last_not_of( " \t" ) + 1 );
		const auto lower = [&]{ std::string t = type; for ( char& c : t ) c = char( std::tolower( static_cast<unsigned char>( c ) ) ); return t; }();
		if ( lower == "choices" ) {
			auto& field = entity.fieldsWithChoices.emplace_back();
			field.name = name;
			r.modifiers( field.readonly, field.reportable );
			if ( r.eat( ':' ) ) field.displayName = r.string();
			if ( r.eat( ':' ) ) field.valueDefault = r.string();
			if ( r.eat( ':' ) ) field.description = r.string();
			r.expect( '=' ), r.expect( '[' );
			while ( !r.eat( ']' ) ) {
				if ( r.done() )
					r.fail( "missing ']'" );
				auto& choice = field.choices.emplace_back();
				choice.value = r.string();
				if ( r.eat( ':' ) )
					choice.displayName = r.string();
				while ( r.eat( ':' ) ) // a description Hammer ignores
					r.string();
			}
		} else if ( lower == "flags" ) {
			auto& field = entity.fieldsWithFlags.emplace_back();
			field.name = name;
			r.modifiers( field.readonly, field.reportable );
			if ( r.eat( ':' ) ) field.displayName = r.string();
			if ( r.eat( ':' ) ) field.description = r.string();
			r.expect( '=' ), r.expect( '[' );
			while ( !r.eat( ']' ) ) {
				if ( r.done() )
					r.fail( "missing ']'" );
				auto& flag = field.flags.emplace_back();
				flag.value = std::strtoull( r.string().c_str(), nullptr, 10 );
				if ( !r.eat( ':' ) ) continue;
				flag.displayName = r.string();
				if ( !r.eat( ':' ) ) continue;
				flag.enabledByDefault = std::atoi( r.string().c_str() ) != 0;
				if ( !r.eat( ':' ) ) continue;
				flag.description = r.string();
			}
		} else {
			auto& field = entity.fields.emplace_back();
			field.name = name;
			field.valueType = type;
			r.modifiers( field.readonly, field.reportable );
			if ( r.eat( ':' ) ) field.displayName = r.string();
			if ( r.eat( ':' ) ) field.valueDefault = r.string();
			if ( r.eat( ':' ) ) field.description = r.string();
		}
	}
	// @ExtendClass: its keys added to the class, or replacing the parts it gives
	static void extend( Entity& to, const Entity& from ){
		to.classProperties = from.classProperties;
		if ( !from.description.empty() ) to.description = from.description;
		if ( !from.docsURL.empty() ) to.docsURL = from.docsURL;
		const auto merge = []( auto& list, const auto& item, auto apply ){
			const auto it = std::ranges::find_if( list, [&]( const auto& old ){ return old.name == item.name; } );
			if ( it == list.end() )
				list.push_back( item );
			else
				apply( *it );
		};
		const auto keep = []( std::string& old, const std::string& now ){ if ( !now.empty() ) old = now; };
		for ( const auto& f : from.fields )
			merge( to.fields, f, [&]( auto& o ){ o.valueType = f.valueType, o.readonly = f.readonly, o.reportable = f.reportable; keep( o.displayName, f.displayName ), keep( o.valueDefault, f.valueDefault ), keep( o.description, f.description ); } );
		for ( const auto& f : from.fieldsWithChoices )
			merge( to.fieldsWithChoices, f, [&]( auto& o ){ o.readonly = f.readonly, o.reportable = f.reportable; keep( o.displayName, f.displayName ), keep( o.valueDefault, f.valueDefault ), keep( o.description, f.description ); o.choices = f.choices; } );
		for ( const auto& f : from.fieldsWithFlags )
			merge( to.fieldsWithFlags, f, [&]( auto& o ){ o.readonly = f.readonly, o.reportable = f.reportable, o.flags = f.flags; } );
		for ( const auto& io : from.inputs )
			merge( to.inputs, io, [&]( auto& o ){ o.valueType = io.valueType; keep( o.description, io.description ); } );
		for ( const auto& io : from.outputs )
			merge( to.outputs, io, [&]( auto& o ){ o.valueType = io.valueType; keep( o.description, io.description ); } );
	}

	void read( const std::filesystem::path& path ){
		Reader r;
		r.path = path;
		{
			std::ifstream file( path, std::ios::binary );
			std::stringstream buffer;
			buffer << file.rdbuf();
			r.text = buffer.str();
		}
		if ( r.text.starts_with( "\xEF\xBB\xBF" ) )
			r.at = 3;
		while ( r.peek() != '\0' ) {
			r.expect( '@' );
			const std::string type = r.word( "(=[" );
			const auto is = [&]( const char* t ){ return type.size() == std::strlen( t ) && std::equal( type.begin(), type.end(), t, []( char a, char b ){ return std::tolower( static_cast<unsigned char>( a ) ) == std::tolower( static_cast<unsigned char>( b ) ); } ); };
			if ( is( "include" ) ) {
				const auto included = path.parent_path() / r.string();
				if ( std::ranges::find( m_seen, included ) == m_seen.end() ) {
					m_seen.push_back( included );
					if ( std::filesystem::exists( included ) )
						read( included );
				}
			} else if ( is( "version" ) || is( "mapsize" ) ) {
				r.parenthesized();
			} else if ( is( "MaterialExclusion" ) ) {
				r.expect( '[' );
				while ( !r.eat( ']' ) ) {
					if ( r.done() )
						r.fail( "missing ']'" );
					m_materialExclusionDirs.push_back( r.string() );
				}
			} else if ( is( "Main" ) || is( "AutoVisGroup" ) ) { // not used: skipped, brackets balanced
				r.expect( '=' );
				if ( r.peek() != '[' )
					r.string();
				int depth = 0;
				do {
					if ( r.done() )
						r.fail( "missing ']'" );
					if ( r.peek() == '"' )
						r.string();
					else if ( r.text[r.at] == '[' ) ++depth, ++r.at;
					else if ( r.text[r.at] == ']' ) --depth, ++r.at;
					else ++r.at;
				} while ( depth > 0 );
			} else if ( is( "BaseClass" ) || is( "PointClass" ) || is( "NPCClass" ) || is( "SolidClass" ) || is( "KeyFrameClass" )
			         || is( "MoveClass" ) || is( "FilterClass" ) || is( "ExtendClass" ) ) {
				Entity entity;
				entity.classType = type;
				while ( r.peek() != '=' ) {
					if ( r.done() )
						r.fail( "missing '='" );
					auto& property = entity.classProperties.emplace_back();
					property.name = r.word( "(=" );
					if ( r.peek() == '(' )
						property.arguments = r.parenthesized();
				}
				r.expect( '=' );
				const std::string name = r.string();
				if ( r.eat( ':' ) ) entity.description = r.string();
				if ( r.eat( ':' ) ) entity.docsURL = r.string();
				r.expect( '[' );
				while ( !r.eat( ']' ) ) {
					if ( r.done() )
						r.fail( "missing ']'" );
					readKey( r, entity );
				}
				if ( is( "ExtendClass" ) && m_entities.contains( name ) )
					extend( m_entities[name], entity );
				else
					m_entities[name] = std::move( entity );
			} else
				r.fail( ( "unknown @" + type ).c_str() );
		}
	}

public:
	// reads the file and the files it includes (beside it); throws std::runtime_error on a syntax error
	void load( const std::filesystem::path& path ){
		m_seen.push_back( path );
		read( path );
	}
	const std::unordered_map<std::string, Entity>& getEntities() const { return m_entities; }
	const std::vector<std::string>& getMaterialExclusionDirs() const { return m_materialExclusionDirs; }
};
}
