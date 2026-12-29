#pragma once

// Black Mesa's scripts/character_manifest.txt: how NPCs are dressed. A block named after a classname is one of that
// class's random variants (picked by "weight" in game); a block named after a targetname dresses that NPC; ragdolls
// name either in "MimicName". Lists ("skin 0,1,2", body group choices) are the game's random picks: the editor shows
// the first.

#include "kvtext.h"
#include "qerplugin.h"
#include "string/string.h"
#include <cstdlib>
#include <map>

struct ManifestCharacter
{
	std::string name;
	int variant = 0;	///< 1-based among the blocks sharing the name, 0 when it is the only one
	std::string model;
	std::vector<int> skins;
	std::vector<std::pair<std::string, std::vector<int>>> bodygroups;
	std::vector<std::string> bonemerge;	///< models put on the matching bones (berets, cigars)
	std::vector<std::pair<std::string, float>> flex;	///< face shape: flex controller values (flex_data)
	float weight = 1;

	int bodygroup( const char* group ) const {	///< the first choice listed for the group, -1 when not listed
		for ( const auto& [ name, choices ] : bodygroups )
			if ( string_equal_nocase( name.c_str(), group ) && !choices.empty() )
				return choices.front();
		return -1;
	}
};

inline bool CharacterManifest_isList( const std::string& token ){
	return token.find_first_not_of( "0123456789,-" ) == std::string::npos && token.find_first_of( "0123456789" ) != std::string::npos;
}
inline void CharacterManifest_appendList( std::vector<int>& list, const std::string& token ){
	for ( std::size_t i = 0; i < token.size(); ) {
		const std::size_t end = std::min( token.find( ',', i ), token.size() );
		if ( end > i )
			list.push_back( std::atoi( token.substr( i, end - i ).c_str() ) );
		i = end + 1;
	}
}

inline std::vector<ManifestCharacter> CharacterManifest_parse( const std::string& text ){
	const auto tokens = KeyValues_tokenize( text );
	const std::size_t n = tokens.size();
	std::vector<ManifestCharacter> list;
	std::size_t i = 0;
	while ( i < n && tokens[i] != "{" ) // past the "character_manifest.txt" title
		++i;
	for ( ++i; i + 1 < n && tokens[i] != "}"; ) {
		if ( tokens[i + 1] != "{" ) {
			++i;
			continue;
		}
		ManifestCharacter& character = list.emplace_back();
		character.name = tokens[i];
		i += 2;
		std::string section;
		for ( int depth = 1; i < n && depth > 0; ) {
			const std::string& token = tokens[i];
			if ( token == "}" ) {
				--depth, ++i;
				continue;
			}
			if ( token == "{" ) {
				++depth, ++i;
				continue;
			}
			if ( depth == 1 ) {
				if ( i + 1 < n && tokens[i + 1] == "{" ) {
					section = token, depth = 2, i += 2;
					continue;
				}
				if ( token == "model" && i + 1 < n )
					character.model = tokens[i + 1], ++i;
				else if ( token == "weight" && i + 1 < n )
					character.weight = float( std::atof( tokens[i + 1].c_str() ) ), ++i;
				else if ( token == "skin" )
					while ( i + 1 < n && CharacterManifest_isList( tokens[i + 1] ) )
						CharacterManifest_appendList( character.skins, tokens[++i] );
			}
			else if ( depth == 2 && section == "flex_data" ) {
				if ( isalpha( static_cast<unsigned char>( token[0] ) ) && i + 1 < n )
					character.flex.emplace_back( token, float( std::atof( tokens[i + 1].c_str() ) ) ), ++i;
			}
			else if ( depth == 2 && section == "bodygroup_data" ) {
				if ( !CharacterManifest_isList( token ) )
					character.bodygroups.emplace_back( token, std::vector<int>() );
				else if ( !character.bodygroups.empty() )
					CharacterManifest_appendList( character.bodygroups.back().second, token );
			}
			else if ( depth == 2 && section == "bonemerge_data" && token != "," ) {
				character.bonemerge.push_back( token.back() == ',' ? token.substr( 0, token.size() - 1 ) : token );
			}
			++i;
		}
	}
	std::map<std::string, int> count, seen;
	const auto lower = []( std::string name ){ for ( char& c : name ) c = char( tolower( static_cast<unsigned char>( c ) ) ); return name; };
	for ( const auto& character : list )
		++count[lower( character.name )];
	for ( auto& character : list )
		if ( count[lower( character.name )] > 1 )
			character.variant = ++seen[lower( character.name )];
	return list;
}

// the file as text again (comments are not kept)
inline std::string CharacterManifest_write( const std::vector<ManifestCharacter>& list ){
	const auto numbers = []( const std::vector<int>& values ){
		std::string out;
		for ( int value : values )
			out += ( out.empty() ? "" : "," ) + std::to_string( value );
		return out;
	};
	std::string text = "\t\t\t\"character_manifest.txt\"\n{\n";
	for ( const ManifestCharacter& c : list ) {
		text += "\n\t" + c.name + "\n\t{\n";
		if ( !c.flex.empty() ) {
			text += "\t\tflex_data\n\t\t{\n";
			for ( const auto& [ name, value ] : c.flex )
				text += "\t\t\t" + name + " " + std::to_string( value ) + "\n";
			text += "\t\t}\n";
		}
		if ( !c.bodygroups.empty() ) {
			text += "\t\tbodygroup_data\n\t\t{\n";
			for ( const auto& [ group, choices ] : c.bodygroups )
				text += "\t\t\t" + group + "\t" + numbers( choices ) + "\n";
			text += "\t\t}\n";
		}
		if ( !c.bonemerge.empty() ) {
			text += "\t\tbonemerge_data\n\t\t{\n";
			for ( const std::string& model : c.bonemerge )
				text += "\t\t\t\"" + model + "\",\n";
			text += "\t\t}\n";
		}
		if ( !c.model.empty() )
			text += "\t\tmodel \"" + c.model + "\"\n";
		if ( !c.skins.empty() )
			text += "\t\tskin " + numbers( c.skins ) + "\n";
		if ( c.weight != 1 )
			text += "\t\tweight " + std::to_string( c.weight ) + "\n";
		text += "\t}\n";
	}
	return text + "}\n";
}

// the game's file, or the Character Manifest dialog's edits while it is open: those go through the game description,
// the one store the modules share ("charactermanifest_text", read again when "charactermanifest_rev" changes)
// ponytail: the game description as a shared blackboard; an interface of its own if more than this needs it
inline int& CharacterManifest_revision(){ ///< this module's reads, for caches of pointers into the list
	static int revision = 0;
	return revision;
}
inline const std::vector<ManifestCharacter>& CharacterManifest(){
	static std::vector<ManifestCharacter> list;
	static std::string rev = "\x01";
	if ( const char* now = GlobalRadiant().getGameDescriptionKeyValue( "charactermanifest_rev" ); rev != now ) {
		rev = now;
		const char* text = GlobalRadiant().getGameDescriptionKeyValue( "charactermanifest_text" );
		list = CharacterManifest_parse( !string_empty( text ) ? std::string( text ) : VFS_readText( "scripts/character_manifest.txt" ) );
		++CharacterManifest_revision();
	}
	return list;
}
inline const ManifestCharacter* CharacterManifest_find( const char* name ){	///< a class's first variant for a classname
	for ( const auto& character : CharacterManifest() )
		if ( string_equal_nocase( character.name.c_str(), name ) )
			return &character;
	return nullptr;
}
// what dresses an entity: a ragdoll's MimicName, else an NPC's targetname
inline const ManifestCharacter* CharacterManifest_forEntity( const char* classname, const char* targetname, const char* mimicName ){
	if ( !string_empty( mimicName ) )
		return CharacterManifest_find( mimicName );
	if ( string_equal_prefix_nocase( classname, "npc_" ) && !string_empty( targetname ) )
		return CharacterManifest_find( targetname );
	return nullptr;
}
