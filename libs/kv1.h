#pragma once

// MesaRadiant: Valve KeyValues text (VMF, VMT, gameinfo.txt...). Keys and values are quoted or bare tokens, a block
// follows a key in { }, a value may carry a [$CONDITIONAL], // starts a comment. Lookups ignore case; a missing child
// is an element that tests false. Writer elements make the child they look up when it is missing.

#include <cctype>
#include <charconv>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace kv1
{
inline bool iequals( std::string_view a, std::string_view b ){
	if ( a.size() != b.size() )
		return false;
	for ( std::size_t i = 0; i < a.size(); ++i ) {
		char x = a[i], y = b[i];
		if ( x >= 'A' && x <= 'Z' ) x += 32;
		if ( y >= 'A' && y <= 'Z' ) y += 32;
		if ( x != y )
			return false;
	}
	return true;
}

template<bool Writable>
class ElementT
{
public:
	std::string key, value, conditional;
	std::vector<ElementT> children;

	std::string_view getKey() const { return key; }
	std::string_view getValue() const { return value; }
	std::string_view getConditional() const { return conditional; }
	// the value as a number: decimal, or 0x and 8 hex digits; 0 when it is neither
	template<typename V>
	V getValue() const {
		if constexpr ( std::is_same_v<V, bool> )
			return getValue<int32_t>() != 0;
		else {
			V out{};
			const char* first = value.data();
			const char* last = first + value.size();
			if constexpr ( std::is_integral_v<V> ) {
				if ( value.size() == 10 && value.starts_with( "0x" ) )
					std::from_chars( first + 2, last, out, 16 );
				else
					std::from_chars( first, last, out );
			} else
				std::from_chars( first, last, out );
			return out;
		}
	}
	std::size_t getChildCount() const { return children.size(); }
	std::size_t getChildCount( std::string_view childKey ) const {
		std::size_t n = 0;
		for ( const auto& e : children )
			n += iequals( e.key, childKey );
		return n;
	}
	const std::vector<ElementT>& getChildren() const { return children; }
	auto begin() const { return children.begin(); }
	auto end() const { return children.end(); }
	bool hasChild( std::string_view childKey ) const { return bool( ( *this )( childKey ) ); }

	const ElementT& operator[]( unsigned int n ) const { return children.at( n ); }
	const ElementT& operator[]( std::string_view childKey ) const { return ( *this )( childKey ); }
	const ElementT& operator()( std::string_view childKey, unsigned int n = 0 ) const {
		for ( const auto& e : children )
			if ( iequals( e.key, childKey ) && n-- == 0 )
				return e;
		return invalid();
	}
	bool isInvalid() const { return this == &invalid(); }
	explicit operator bool() const { return !isInvalid(); }
	static const ElementT& invalid(){
		static const ElementT element;
		return element;
	}

	// writing
	ElementT& operator[]( unsigned int n ) requires Writable { return children.at( n ); }
	ElementT& operator[]( std::string_view childKey ) requires Writable { // the first such child, made when missing
		for ( auto& e : children )
			if ( iequals( e.key, childKey ) )
				return e;
		return addChild( childKey );
	}
	template<typename V = std::string_view>
	ElementT& addChild( std::string_view childKey, const V& childValue = {}, std::string_view childConditional = "" ) requires Writable {
		auto& e = children.emplace_back();
		e.key = childKey;
		e.setValue( childValue );
		e.conditional = childConditional;
		return e;
	}
	template<typename V>
	void setValue( const V& v ) requires Writable {
		if constexpr ( std::is_same_v<V, bool> )
			value = v ? "1" : "0";
		else if constexpr ( std::is_arithmetic_v<V> )
			value = std::format( "{}", v );
		else
			value = std::string_view( v );
	}
	template<typename V> requires ( !std::is_same_v<V, ElementT> )
	ElementT& operator=( const V& v ) requires Writable {
		setValue( v );
		return *this;
	}
	// the elements as KeyValues text: tab indents, every token quoted
	std::string bake() const {
		std::string out;
		write( out, children, 0 );
		return out;
	}

protected:
	static void write( std::string& out, const std::vector<ElementT>& elements, int indent ){
		for ( const auto& e : elements ) {
			out.append( indent, '\t' );
			out += '"', out += e.key, out += '"';
			if ( !e.value.empty() || e.children.empty() )
				out += " \"", out += e.value, out += '"';
			if ( !e.conditional.empty() )
				out += " [", out += e.conditional, out += ']';
			out += '\n';
			if ( !e.children.empty() ) {
				out.append( indent, '\t' ), out += "{\n";
				write( out, e.children, indent + 1 );
				out.append( indent, '\t' ), out += "}\n";
			}
		}
	}
	// reading
	struct Reader
	{
		std::string_view text;
		std::size_t at = 0;
		bool done() const { return at >= text.size(); }
		char peek() const { return done() ? '\0' : text[at]; }
		void skipSpace(){
			while ( !done() ) {
				if ( std::isspace( static_cast<unsigned char>( text[at] ) ) )
					++at;
				else if ( text.compare( at, 2, "//" ) == 0 )
					while ( !done() && text[at] != '\n' ) ++at;
				else
					break;
			}
		}
		std::string token( char open = '"', char close = '"' ){
			if ( peek() == open ) {
				const std::size_t start = ++at, end = text.find( close, start );
				at = end == std::string_view::npos ? text.size() : end + 1;
				return std::string( text.substr( start, ( end == std::string_view::npos ? text.size() : end ) - start ) );
			}
			const std::size_t start = at; // a bare token ends at a space, a quote or a brace
			while ( !done() && !std::isspace( static_cast<unsigned char>( text[at] ) ) && text[at] != '"' && text[at] != '{' && text[at] != '}' )
				++at;
			return std::string( text.substr( start, at - start ) );
		}
	};
	static void read( Reader& r, std::vector<ElementT>& elements ){
		while ( true ) {
			r.skipSpace();
			if ( r.done() )
				return;
			if ( r.peek() == '}' ) {
				++r.at;
				return;
			}
			auto& e = elements.emplace_back();
			e.key = r.token();
			r.skipSpace();
			if ( r.peek() != '{' && r.peek() != '}' && !r.done() ) {
				e.value = r.token();
				r.skipSpace();
			}
			if ( r.peek() == '[' ) {
				e.conditional = r.token( '[', ']' );
				r.skipSpace();
			}
			if ( r.peek() == '{' ) {
				++r.at;
				read( r, e.children );
			}
		}
	}
};

using Element = ElementT<false>;
using WritableElement = ElementT<true>;

// a KeyValues text, read
class KV1 : public Element
{
public:
	explicit KV1( std::string_view text ){
		if ( text.starts_with( "\xEF\xBB\xBF" ) )
			text.remove_prefix( 3 );
		Reader r{ text };
		read( r, children );
	}
};

// KeyValues to write: add children, then bake()
class Writer : public WritableElement
{
};
}
