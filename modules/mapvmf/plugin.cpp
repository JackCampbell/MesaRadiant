/*
   Copyright (C) 2001-2006, William Joseph.
   All Rights Reserved.

   This file is part of GtkRadiant.

   GtkRadiant is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2 of the License, or
   (at your option) any later version.

   GtkRadiant is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with GtkRadiant; if not, write to the Free Software
   Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "plugin.h"

#include "iscriplib.h"
#include "ibrush.h"
#include "ipatch.h"
#include "ifiletypes.h"
#include "ieclass.h"
#include "qerplugin.h"
#include "eclasslib.h"
#include "ientity.h"
#include "layers.h"
#include "script/scripttokeniser.h"
#include "stream/stringstream.h"

#include "scenelib.h"
#include "string/string.h"
#include "stringio.h"
#include "generic/constant.h"

#include "modulesystem/singletonmodule.h"

#include "imap.h"
#include "nameable.h"
#include "math/vector.h"

#include <kvpp/kvpp.h>

#include <format>
#include <functional>
#include <sstream>
#include <map>
#include <set>
#include <algorithm>
#include <vector>

// highest VMF side id read or written: new faces get ids above it, so "sides" lists keep pointing at the faces they named
static int g_maxSideId = 0;

// KeyValues text of an element's children, quoted, blocks nested
static void vmf_appendText( const kvpp::KV1ElementReadable<>& elem, std::string& text ){
	for ( const auto& child : elem ) {
		if ( child.getChildCount() > 0 ) {
			text += std::format( "\"{}\"\n{{\n", child.getKey() );
			vmf_appendText( child, text );
			text += "}\n";
		}
		else {
			text += std::format( "\"{}\" \"{}\"\n", child.getKey(), child.getValue() );
		}
	}
}
// one element (key and block) as KeyValues text
static std::string vmf_text( const kvpp::KV1ElementReadable<>& elem ){
	std::string text = std::format( "\"{}\"\n{{\n", elem.getKey() );
	vmf_appendText( elem, text );
	return text + "}\n";
}
// what a side has beyond what radiant's brush keeps: dispinfo, smoothing_groups...; with the plane, to move dispinfo's
// startposition along when the brush is moved
static std::string vmf_sideExtra( const kvpp::KV1ElementReadable<>& side ){
	std::string text;
	for ( const auto& child : side ) {
		const auto key = child.getKey();
		for ( const char* known : { "id", "plane", "material", "uaxis", "vaxis", "rotation", "lightmapscale" } )
			if ( string_equal_nocase( std::string( key ).c_str(), known ) )
				goto next;
		if ( child.getChildCount() > 0 )
			text += vmf_text( child );
		else
			text += std::format( "\"{}\" \"{}\"\n", key, child.getValue() );
	next:;
	}
	if ( side.hasChild( "dispinfo" ) )
		text = std::format( "\"plane\" \"{}\"\n", side["plane"].getValue() ) + text;
	return text;
}
// copies a read element's children under a written one
static void vmf_copy( const kvpp::KV1ElementReadable<>& from, kvpp::KV1ElementWritable<std::string>& to ){
	for ( const auto& child : from ) {
		auto& copy = to.addChild( child.getKey(), child.getValue() );
		vmf_copy( child, copy );
	}
}
// an object's editor{} block as KeyValues text without the visgroupid that becomes its layer: the rest (other visgroups,
// Hammer group, color, comments...) is written back; sets the layer
static std::string vmf_editorKept( const kvpp::KV1ElementReadable<>& editor, Layer*& layer, const std::function<Layer*( int32_t )>& fromId ){
	std::string text = "\"editor\"\n{\n";
	for ( const auto& child : editor ) {
		if ( !layer && string_equal_nocase( std::string( child.getKey() ).c_str(), "visgroupid" ) && ( layer = fromId( child.getValue<int32_t>() ) ) )
			continue;
		text += std::format( "\"{}\" \"{}\"\n", child.getKey(), child.getValue() );
	}
	return text + "}\n";
}
// visgroup ids written in the map being saved
static std::set<int> g_visgroupIds;
// writes back what the node kept (vmf_editorKept, blocks): editor{} gets the node's layer as its visgroup and keeps
// the other visgroups still written; a shown node is shown in its visgroups. Nodes without one get one when in a visgroup
static void vmf_writeKept( const scene::Node& node, kvpp::KV1ElementWritable<std::string>& parent, bool withEditor = true ){
	const int layerId = node.m_layer ? node.m_layer->m_mapId : 0;
	const bool shown = !node.excluded( scene::Node::eHidden );
	const auto writeEditor = [&]( const kvpp::KV1ElementReadable<>* kept ){
		auto& editor = parent.addChild( "editor" );
		if ( layerId > 0 )
			editor.addChild( "visgroupid", layerId );
		bool shownKeys = false;
		if ( kept ) {
			for ( const auto& child : *kept ) {
				const std::string key( child.getKey() );
				if ( string_equal_nocase( key.c_str(), "visgroupid" ) ) {
					const int id = child.getValue<int32_t>();
					if ( id != layerId && g_visgroupIds.contains( id ) )
						editor.addChild( "visgroupid", id );
				}
				else if ( shown && ( string_equal_nocase( key.c_str(), "visgroupshown" ) || string_equal_nocase( key.c_str(), "visgroupautoshown" ) ) ) {
					editor.addChild( key, 1 );
					shownKeys = true;
				}
				else {
					editor.addChild( key, child.getValue() );
				}
			}
		}
		if ( !shownKeys && ( !kept || !kept->hasChild( "visgroupshown" ) ) ) {
			editor.addChild( "visgroupshown", 1 );
			editor.addChild( "visgroupautoshown", 1 );
		}
	};
	bool editorWritten = false;
	if ( !node.m_mapFormatData.empty() ) {
		const kvpp::KV1 kept( node.m_mapFormatData );
		for ( const auto& block : kept ) {
			if ( string_equal_nocase( std::string( block.getKey() ).c_str(), "editor" ) ) {
				writeEditor( &block );
				editorWritten = true;
			}
			else {
				vmf_copy( block, parent.addChild( block.getKey(), block.getValue() ) );
			}
		}
	}
	if ( !editorWritten && withEditor && layerId > 0 )
		writeEditor( nullptr );
}
// a VMF side plane, "(x y z) (x y z) (x y z)"
static bool vmf_plane( const char* text, Vector3 p[3] ){
	return sscanf( text, " (%f %f %f) (%f %f %f) (%f %f %f)", &p[0][0], &p[0][1], &p[0][2], &p[1][0], &p[1][1], &p[1][2], &p[2][0], &p[2][1], &p[2][2] ) == 9;
}
// writes a side's kept data (vmf_sideExtra) after its plane: dispinfo's startposition, the corner vbsp starts the
// displacement at, moves with the plane points from where they were read to where they are now
// ponytail: follows the 3 plane points (exact for moves and rotations); faces whose plane points get recomputed
// (clipper, vertex editing) can start at another corner, then storing the start corner on the face is the fix
static void vmf_writeSideExtra( const char* extra, const Vector3 plane[3], kvpp::KV1ElementWritable<std::string>& side ){
	const kvpp::KV1 kv( extra );
	if ( !kv.hasChild( "smoothing_groups" ) )
		side["smoothing_groups"] = 0;
	Vector3 was[3];
	// unmoved: kept as read (mapping it anyway leaves float noise like -3.6e-12 in startposition)
	const bool moved = kv.hasChild( "plane" ) && vmf_plane( std::string( kv["plane"].getValue() ).c_str(), was )
		&& !( vector3_equal_epsilon( was[0], plane[0], 1e-3f ) && vector3_equal_epsilon( was[1], plane[1], 1e-3f ) && vector3_equal_epsilon( was[2], plane[2], 1e-3f ) );
	for ( const auto& child : kv ) {
		if ( string_equal_nocase( std::string( child.getKey() ).c_str(), "plane" ) )
			continue;
		auto& copy = side.addChild( child.getKey(), child.getValue() );
		vmf_copy( child, copy );
		if ( moved && string_equal_nocase( std::string( child.getKey() ).c_str(), "dispinfo" ) && child.hasChild( "startposition" ) ) {
			const PlanePointsMap map( was, plane );
			Vector3 start;
			if ( !map.valid() || sscanf( std::string( child["startposition"].getValue() ).c_str(), " [%f %f %f]", &start[0], &start[1], &start[2] ) != 3 )
				continue;
			start = map.point( start );
			for ( int k = 0; k < 3; ++k )
				start[k] = std::round( start[k] * 1000 ) / 1000 + 0.f; // + 0: no "-0"
			copy["startposition"] = std::format( "[{} {} {}]", start[0], start[1], start[2] );
			if ( !map.turns() )
				continue;
			// the displacement's world space vectors turn with the brush, as Hammer turns them; their lengths are kept,
			// files have normals that aren't unit long
			for ( const char* field : { "normals", "offsets", "offset_normals" } ) {
				if ( !child.hasChild( field ) )
					continue;
				for ( const auto& row : child[field] ) {
					std::string text;
					std::istringstream in{ std::string( row.getValue() ) };
					for ( Vector3 v; in >> v[0] >> v[1] >> v[2]; ) {
						v = map.vector( v );
						text += std::format( "{}{} {} {}", text.empty() ? "" : " ", v[0], v[1], v[2] );
					}
					copy[field][row.getKey()] = text;
				}
			}
		}
	}
}

// copied from plugins/mapq3/parse.cpp; file local: mapq3's class of the same name would otherwise replace its inline
// functions at load time
namespace {
class LayersParser
{
	Layers& m_layers;
	std::vector<Layer::iterator> m_layersVec; // vector to access layers by index
	std::map<int32_t, Layer*> m_visgroupidMap;
	int m_currentLayer = LAYERIDX0;
public:
	LayersParser( scene::Node& root ) : m_layers( *Node_getLayers( root ) ){
	}
	void construct_tree(){
		{
			auto& list = m_layers.m_children;

#if 0
			if( list.size() > 1 ) // something was parsed, remove default inserted layer
				list.pop_front();
#endif

			m_layersVec.reserve( list.size() );
			for( auto it = list.begin(); it != list.end(); ++it )
				m_layersVec.push_back( it );
			// check safety // note possible circular reference is not checked
			if( std::ranges::find( list, LAYERIDXPARENT, &Layer::m_parentIndex ) == list.cend() ){
				globalErrorStream() << "No layers in the root\n";
				list.front().m_parentIndex = LAYERIDXPARENT;
			}
		}
		for( auto it : m_layersVec ){
			// check safety
			if( it->m_parentIndex < LAYERIDXPARENT || it->m_parentIndex >= static_cast<int>( m_layersVec.size() ) ){
				globalErrorStream() << it->m_parentIndex << " parent layer index out of bounds\n";
				it->m_parentIndex = LAYERIDXPARENT;
			}
			if( it->m_parentIndex > LAYERIDXPARENT && m_layersVec[ it->m_parentIndex ] == it ){
				globalErrorStream() << it->m_parentIndex << " parent layer index self reference\n";
				it->m_parentIndex = LAYERIDXPARENT;
			}
			// link & reference parent
			Layer& parent = it->m_parentIndex == LAYERIDXPARENT? m_layers : *m_layersVec[ it->m_parentIndex ];
			parent.m_children.splice( parent.m_children.cend(), m_layers.m_children, it );
			it->m_parent = &parent;
		}

		m_layers.m_currentLayer = &m_layers.m_children.front();
	}
	// visgroups nest: a layer's parent index is its parent's place in the flat list construct_tree() links
	bool read_layers( const kvpp::KV1ElementReadable<std::string_view>& visgroups, int parentIndex = LAYERIDXPARENT ){
		for ( const auto& visgroup : visgroups ) {
			if ( !string_equal_nocase( std::string( visgroup.getKey() ).c_str(), "visgroup" ) )
				continue;
			auto& layer = m_layers.m_children.emplace_back( std::string( visgroup["name"].getValue() ).c_str(), nullptr );
			layer.m_parentIndex = parentIndex;
			sscanf( std::string( visgroup["color"].getValue() ).c_str(), "%d %d %d", &layer.m_color[ 0 ], &layer.m_color[ 1 ], &layer.m_color[ 2 ] );
			layer.m_mapId = visgroup["visgroupid"].getValue<int32_t>();
			m_visgroupidMap[layer.m_mapId] = &layer;
			read_layers( visgroup, static_cast<int>( m_layers.m_children.size() ) - 1 );
		}
		return true;
	}
	Layer* from_visgroupid(int32_t visgroupid) {
		const auto it = m_visgroupidMap.find( visgroupid );
		return it == m_visgroupidMap.end() ? nullptr : it->second;
	}
	Layer* getCurrentLayer(){
		return m_layersVec[ m_currentLayer ].operator->();
	}
	Layer* getFirstlayer(){
		return &m_layers.m_children.front();
	}
};
} // namespace

inline MapImporter* Node_getMapImporter( scene::Node& node ){
	return NodeTypeCast<MapImporter>::cast( node );
}

inline MapExporter* Node_getMapExporter( scene::Node& node ){
	return NodeTypeCast<MapExporter>::cast( node );
}

NodeSmartReference g_nullNode( NewNullNode() );

class MapDependencies :
	public GlobalRadiantModuleRef,
	public GlobalBrushModuleRef,
	public GlobalPatchModuleRef,
	public GlobalFiletypesModuleRef,
	public GlobalScripLibModuleRef,
	public GlobalEntityClassManagerModuleRef,
	public GlobalSceneGraphModuleRef
{
public:
	MapDependencies() :
		GlobalBrushModuleRef( GlobalRadiant().getRequiredGameDescriptionKeyValue( "brushtypes" ) ),
		GlobalPatchModuleRef( GlobalRadiant().getRequiredGameDescriptionKeyValue( "patchtypes" ) ),
		GlobalEntityClassManagerModuleRef( GlobalRadiant().getRequiredGameDescriptionKeyValue( "entityclass" ) ){
	}
};

class MapVMFAPI final : public TypeSystemRef, public MapFormat
{
public:
	typedef MapFormat Type;
	STRING_CONSTANT( Name, "mapvmf" );

	MapVMFAPI(){
		GlobalFiletypesModule::getTable().addType( Type::Name, Name, filetype_t( "vmf maps", "*.vmf" ) );
		GlobalFiletypesModule::getTable().addType( Type::Name, Name, filetype_t( "vmf region", "*.reg" ) );
	}
	MapFormat* getTable(){
		return this;
	}
	void readGraph( scene::Node& root, TextInputStream& inputStream, EntityCreator& entityTable ) const override {

		int mapversion = 0;
		char buffer[2048];
		size_t len = 0;
		std::string kv1Data = "";

		// FIXME: should this be hardcoded?
		GlobalBrushCreator().toggleFormat(eBrushTypeValveSource);

		while ( ( len = inputStream.read(buffer, sizeof(buffer)) ) > 0 ) {
			kv1Data.append(buffer, len);
		}

		kvpp::KV1 kv1(kv1Data);

		LayersParser layersParser( root );

		const std::function<Layer*( int32_t )> fromId = [&]( int32_t id ){ return layersParser.from_visgroupid( id ); };
		// Hammer hides an object of a hidden visgroup by its editor{} visgroupshown (or visgroupautoshown) "0"
		const auto editorHidden = []( const kvpp::KV1ElementReadable<>& editor ){
			for ( const char* key : { "visgroupshown", "visgroupautoshown" } )
				if ( editor.hasChild( key ) && editor[key].getValue() == "0" )
					return true;
			return false;
		};
		// one solid: its sides go through radiant's Valve 220 brush importer
		const auto readSolid = [&]( const kvpp::KV1ElementReadable<>& e, scene::Node& entity, bool hidden ){
			// Hammer saves its cordon walls into the map while cordoning, marked cordonsolid, and drops them when reading
			if ( e.hasChild( "editor" ) && e["editor"].hasChild( "cordonsolid" ) && e["editor"]["cordonsolid"].getValue() == "1" )
				return;
			scene::Node& solid( GlobalBrushCreator().createBrush() );
			solid.m_layer = nullptr;
			std::vector<int> sideIds;
			std::vector<std::string> sideExtras;
			for ( const auto& solidelem : e ) {
				if (string_equal_nocase(solidelem.getKey().data(), "side")) {
					sideIds.push_back( solidelem["id"] ? solidelem["id"].getValue<int>() : 0 );
					g_maxSideId = std::max( g_maxSideId, sideIds.back() );
					sideExtras.push_back( vmf_sideExtra( solidelem ) );

					float uvaxis[2][4] = { { 1, 0, 0, 0 }, { 0, -1, 0, 0 } };
					float scale[2] = { 0.25f, 0.25f };
					auto uaxis = solidelem["uaxis"];
					auto vaxis = solidelem["vaxis"];
					sscanf(uaxis.getValue().data(), "[%f %f %f %f] %f", &uvaxis[0][0], &uvaxis[0][1], &uvaxis[0][2], &uvaxis[0][3], &scale[0]);
					sscanf(vaxis.getValue().data(), "[%f %f %f %f] %f", &uvaxis[1][0], &uvaxis[1][1], &uvaxis[1][2], &uvaxis[1][3], &scale[1]);

					// quoted: material names can have spaces ("DECALS/NO PARKING")
					std::string faceData = std::format("{} \"{}\" [{} {} {} {}] [{} {} {} {}] {} {} {} {}\n}}\n",
						solidelem["plane"].getValue(), solidelem["material"].getValue(),
						uvaxis[0][0], uvaxis[0][1], uvaxis[0][2], uvaxis[0][3],
						uvaxis[1][0], uvaxis[1][1], uvaxis[1][2], uvaxis[1][3],
						solidelem["rotation"] ? solidelem["rotation"].getValue() : "0", // Hammer's defaults when a hand-written side leaves them out
						scale[0], scale[1],
						solidelem["lightmapscale"] ? solidelem["lightmapscale"].getValue() : "16"
					);

					MapImporter* importer = Node_getMapImporter( solid );
					StringInputStream istream( faceData );
					importer->importTokens( NewScriptTokeniser( istream ) );
				}  else if (string_equal_nocase(solidelem.getKey().data(), "editor")) {
					solid.m_mapFormatData += vmf_editorKept( solidelem, solid.m_layer, fromId );
					hidden |= editorHidden( solidelem );
				}
			}
			GlobalBrushCreator().Brush_setFaceIds( solid, sideIds.data(), sideIds.size() );
			std::vector<const char*> extras;
			for ( const std::string& extra : sideExtras )
				extras.push_back( extra.c_str() );
			GlobalBrushCreator().Brush_setFaceExtras( solid, extras.data(), extras.size() );
			if ( !solid.m_layer ) {
				solid.m_layer = layersParser.getFirstlayer();
			}
			if ( hidden ) // hidden in Hammer (by its Hide command or a hidden visgroup): hidden here too, written back in hidden{}
				solid.enable( scene::Node::eHidden );
			NodeSmartReference solidnode( solid );
			if ( !Node_getTraversable( entity ) ) {
				globalWarningStream() << "FIXME: bad solid data in " << Node_getEntity( entity )->getClassName() << '\n';
			} else {
				Node_getTraversable( entity )->insert( solidnode );
			}
		};
		// world or entity; hidden{} blocks hold hidden ones, and hidden solids inside visible ones
		const auto readEntity = [&]( const kvpp::KV1ElementReadable<>& elem, bool hidden ){
			const auto isSolid = []( const kvpp::KV1ElementReadable<>& e ){
				return string_equal_nocase( e.getKey().data(), "solid" ) && e.hasChild( "side" );
			};
			bool hasSolids = false;
			EntityClass* entityClass = NULL;
			for ( const auto& e : elem ) {
				if ( isSolid( e ) )
					hasSolids = true;
				else if ( string_equal_nocase( e.getKey().data(), "hidden" ) )
					for ( const auto& h : e )
						hasSolids |= isSolid( h );
			}
			for ( const auto& e : elem ) {
				if (string_equal_nocase(e.getKey().data(), "classname")) {
					entityClass = GlobalEntityClassManager().findOrInsert( e.getValue().data(), hasSolids );
				}
			}
			if ( !entityClass ) {
				globalWarningStream() << "no classname in entity" << '\n';
				return;
			}
			scene::Node& entity( entityTable.createEntity( entityClass ) );
			entity.m_layer = nullptr;
			for ( const auto& e : elem ) {
				if (string_equal_nocase(e.getKey().data(), "id")) {
					// FIXME: do we need to keep track of this?
				} else if (string_equal_nocase(e.getKey().data(), "solid")) {
					if ( !e.hasChild("side") ) {
						Node_getEntity( entity )->setKeyValue( e.getKey().data(), e.getValue().data() );
						continue;
					}
					readSolid( e, entity, hidden );
				} else if (string_equal_nocase(e.getKey().data(), "hidden")) {
					for ( const auto& h : e )
						if ( isSolid( h ) )
							readSolid( h, entity, true );
				} else if (string_equal_nocase(e.getKey().data(), "editor")) {
					entity.m_mapFormatData += vmf_editorKept( e, entity.m_layer, fromId );
					hidden |= editorHidden( e ) && !hasSolids; // a brush entity's own flag: its solids carry theirs
				} else if ( e.getChildCount() > 0 && !string_equal_nocase( e.getKey().data(), "connections" ) ) {
					entity.m_mapFormatData += vmf_text( e ); // blocks the editor doesn't use (world's Hammer group{}s): written back
				} else if (string_equal_nocase(e.getKey().data(), "connections")) {
					for ( const auto& connection : e ) {
						Node_getEntity( entity )->addOutput( connection.getKey().data(), connection.getValue().data() );
					}
				} else {
					if (hasSolids && string_equal_nocase(e.getKey().data(), "origin")) {
						// do nothing
					} else {
						Node_getEntity( entity )->setKeyValue( e.getKey().data(), e.getValue().data() );
					}
				}
			}
			if ( !entity.m_layer ) {
				entity.m_layer = layersParser.getFirstlayer();
			}
			if ( hidden )
				entity.enable( scene::Node::eHidden );
			NodeSmartReference node( entity );
			Node_getTraversable( root )->insert( node );
		};

		std::string cordons;
		for ( auto& elem : kv1 ) {
			auto key = elem.getKey();
			if (string_equal_nocase(key.data(), "versioninfo")) {
				for ( const auto& e : elem ) {
					if (string_equal_nocase(e.getKey().data(), "mapversion")) {
						mapversion = e.getValue<int>();
					}
				}
			} else if (string_equal_nocase(key.data(), "cameras")) {
				// FIXME: do we care about any of this?
			} else if (string_equal_nocase(key.data(), "cordon") || string_equal_nocase(key.data(), "cordons")) {
				cordons += vmf_text( elem ); // the editor doesn't use them: written back as read
			} else if (string_equal_nocase(key.data(), "visgroups")) {
				layersParser.read_layers( elem );
			} else if (string_equal_nocase(key.data(), "world") || string_equal_nocase(key.data(), "entity")) {
				readEntity( elem, false );
			} else if (string_equal_nocase(key.data(), "hidden")) {
				for ( const auto& e : elem )
					if ( string_equal_nocase( e.getKey().data(), "entity" ) )
						readEntity( e, true );
			}
		}
		if ( Layers* layers = Node_getLayers( root ) )
			layers->m_mapFormatData = cordons;
		// the version is the edited map's: not set by maps read as func_instance models, or pasted
		if ( const Nameable* nameable = NodeTypeCast<Nameable>::cast( root ); nameable && string_equal_suffix( GlobalRadiant().getMapName(), nameable->name() ) )
			GlobalRadiant().Map_setVersion( mapversion );
		layersParser.construct_tree();
	}
	class MapVMFWriteKeyValue : public Entity::Visitor
	{
		int64_t& m_childID;
		kvpp::KV1ElementWritable<std::string>& m_element;
	public:
		MapVMFWriteKeyValue( kvpp::KV1ElementWritable<std::string>& element, int64_t& childID ) : m_childID( childID ), m_element( element ) {
			m_element["id"] = m_childID++;
		}
		void visit( const char* key, const char* value ) override {
			m_element[key] = value;
		}
	};
	// the FGD defaults of keys the entity lacks, once each: a class lists a key again for each base that declares it
template<typename Writer>
static void vmf_writeDefaults( Entity& entity, Writer& writer ){
	const char *write_default_keyvalues = GlobalRadiant().getGameDescriptionKeyValue( "write_default_keyvalues" );
	if ( !write_default_keyvalues || !string_equal( write_default_keyvalues, "1" ) )
		return;
	std::set<std::string> written;
	for ( const auto& [ key, attr ] : entity.getEntityClass().m_attributes ) {
		std::string lower = key.c_str();
		std::transform( lower.begin(), lower.end(), lower.begin(), ::tolower );
		if ( !entity.hasKeyValue( key.c_str() ) && written.insert( lower ).second )
			writer.addChild( key.c_str(), attr.m_value.c_str() );
	}
}

class MapVMFWriteOutput : public Entity::OutputVisitor
	{
		kvpp::KV1ElementWritable<std::string>& m_element;
	public:
		MapVMFWriteOutput( kvpp::KV1ElementWritable<std::string>& element ) : m_element( element ) {
		}
		void visit( EntityOutput* output ) override {
			m_element["connections"].addChild( output->key(), output->value() );
		}
	};
	class MapVMFWalker : public scene::Traversable::Walker
	{
		mutable int64_t m_childID; // global element index, seems to be shared between entities and solids
		mutable std::set<int> m_sideIds; // side ids written so far
		mutable int64_t m_childIndex;
		mutable bool m_entityHidden = false; // the entity being written went in a hidden{} block
		int64_t m_worldIndex;
		kvpp::KV1Writer<std::string>& m_writer;
	public:
		MapVMFWalker( kvpp::KV1Writer<std::string>& writer, int64_t worldIndex ) : m_childID( 1 ), m_childIndex( worldIndex ), m_worldIndex( worldIndex ), m_writer( writer ) {
		}
		class MapVMFTokenWriter : public TokenWriter
		{
			std::vector<std::string> m_lines;
		public:
			MapVMFTokenWriter() {
				m_lines.push_back("");
			}
			virtual void release() {
			}
			virtual void nextLine() {
				m_lines.push_back("");
			}
			virtual void writeToken( const char* token ) {
				m_lines.back().append( std::format( "{} ", token ) );
			}
			virtual void writeString( const char* string ) {
				m_lines.back().append( std::format( "\"{}\" ", string ) );
			}
			virtual void writeInteger( int i ) {
				m_lines.back().append( std::format( "{} ", i ) );
			}
			virtual void writeUnsigned( std::size_t i ) {
				m_lines.back().append( std::format( "{} ", i ) );
			}
			virtual void writeFloat( double f ) {
				m_lines.back().append( std::format( "{} ", f ) );
			}
			void forEachLine( kvpp::KV1ElementWritable<std::string>& solid, std::function<void(std::string& line, kvpp::KV1ElementWritable<std::string>& side)> func ) {
				for ( auto line : m_lines ) {
					if ( line[0] == '(' ) {
						func( line, solid.addChild("side") );
					}
				}
			}
		};
		void writeSolid( scene::Node& node, kvpp::KV1ElementWritable<std::string>& solid ) const {
			solid["id"] = m_childID++;

			MapExporter* exporter = Node_getMapExporter( node );

			// since VMFs are a different beast from MAP files, we need to use Radiant's normal exporter and then do our own thing with it
			// FIXME: this sucks and could surely be done better.
			MapVMFTokenWriter writer;
			exporter->exportTokens( writer );

			// side ids: keep the ones read from the file; new faces and copies of a face already written get fresh ones
			std::vector<int> ids, exported;
			std::vector<std::string> extras; // per exported face
			GlobalBrushCreator().Brush_forEachFace( node, makeCallback( [&]( const _QERFaceData& face ){
				int id = face.id;
				if ( face.contributes ) {
					if ( id <= 0 || !m_sideIds.insert( id ).second ) {
						id = ++g_maxSideId;
						m_sideIds.insert( id );
					}
					exported.push_back( id );
					extras.push_back( face.extra );
				}
				ids.push_back( id );
			} ) );
			GlobalBrushCreator().Brush_setFaceIds( node, ids.data(), ids.size() ); // same ids on the next save
			std::size_t sideIndex = 0;
			writer.forEachLine( solid, [&]( std::string& line, kvpp::KV1ElementWritable<std::string>& side ){
				double points[3][3];
				double uaxis[4];
				double vaxis[4];
				double rotation;
				double scale[2];
				double lightmapscale;
				// the material is what is between the third point and the texture axes: it can have spaces
				std::size_t materialStart = 0;
				for ( int i = 0; i < 3; ++i )
					materialStart = line.find( ')', materialStart ) + 1;
				const std::size_t materialEnd = line.find( " [ ", materialStart );
				std::string material = line.substr( materialStart, materialEnd - materialStart );
				material.erase( 0, material.find_first_not_of( ' ' ) );
				material.erase( material.find_last_not_of( ' ' ) + 1 );
				sscanf(line.c_str(), "( %lf %lf %lf ) ( %lf %lf %lf ) ( %lf %lf %lf )",
					&points[0][0], &points[0][1], &points[0][2], &points[1][0], &points[1][1], &points[1][2], &points[2][0], &points[2][1], &points[2][2] );
				sscanf(line.c_str() + materialEnd, " [ %lf %lf %lf %lf ] [ %lf %lf %lf %lf ] %lf %lf %lf %lf",
					&uaxis[0], &uaxis[1], &uaxis[2], &uaxis[3], &vaxis[0], &vaxis[1], &vaxis[2], &vaxis[3], &rotation, &scale[0], &scale[1],
					&lightmapscale
				);
				const std::size_t k = sideIndex++;
				side["id"] = k < exported.size() ? exported[k] : ++g_maxSideId;
				side["plane"] = std::format( "({} {} {}) ({} {} {}) ({} {} {})", points[0][0], points[0][1], points[0][2], points[1][0], points[1][1], points[1][2], points[2][0], points[2][1], points[2][2] );
				side["material"] = material;
				side["uaxis"] = std::format( "[{} {} {} {}] {}", uaxis[0], uaxis[1], uaxis[2], uaxis[3], scale[0] );
				side["vaxis"] = std::format( "[{} {} {} {}] {}", vaxis[0], vaxis[1], vaxis[2], vaxis[3], scale[1] );
				side["rotation"] = std::format( "{}", rotation );
				side["lightmapscale"] = std::format( "{}", lightmapscale );
				const Vector3 plane[3] = { Vector3( points[0][0], points[0][1], points[0][2] ), Vector3( points[1][0], points[1][1], points[1][2] ), Vector3( points[2][0], points[2][1], points[2][2] ) };
				vmf_writeSideExtra( k < extras.size() ? extras[k].c_str() : "", plane, side );
			});
			vmf_writeKept( node, solid );
		}
		virtual bool pre( scene::Node& node ) const {
			Entity* entity = Node_getEntity( node );
			if ( entity ) {
				if ( string_equal( entity->getClassName(), "worldspawn" ) ) {
					MapVMFWriteKeyValue visitor( m_writer["world"], m_childID );
					entity->forEachKeyValue( visitor );
					MapVMFWriteOutput outputVisitor( m_writer["world"] );
					entity->forEachOutput( outputVisitor );
					vmf_writeDefaults( *entity, m_writer["world"] );
					vmf_writeKept( node, m_writer["world"], false );
					m_childIndex = m_worldIndex;
					m_entityHidden = false;
				} else {
					m_entityHidden = node.excluded( scene::Node::eHidden ); // hidden entities go in a top level hidden{}, as Hammer writes them
					auto& child = m_entityHidden ? m_writer.addChild("hidden").addChild("entity") : m_writer.addChild("entity");
					MapVMFWriteKeyValue visitor( child, m_childID );
					entity->forEachKeyValue( visitor );
					MapVMFWriteOutput outputVisitor( child );
					entity->forEachOutput( outputVisitor );
					vmf_writeDefaults( *entity, child );
					vmf_writeKept( node, child );
					m_childIndex = m_writer.getChildCount() - 1;
					// a func_instance: its map is shown under it, not part of this map
					if ( entity->getEntityClass().instance )
						return false;
				}
			} else if ( Node_isBrush( node ) ) {
				auto& top = m_writer[m_childIndex];
				auto& entity = m_entityHidden ? top["entity"] : top;
				// hidden solids go in their entity's hidden{}, a hidden entity's too, as Hammer writes them
				writeSolid( node, ( node.excluded( scene::Node::eHidden ) ? entity["hidden"] : entity ).addChild("solid") );
			}

			return true;
		}
	};
	void writeGraph( scene::Node& root, GraphTraversalFunc traverse, TextOutputStream& outputStream ) const override {

		// FIXME: should this be hardcoded?
		GlobalBrushCreator().toggleFormat(eBrushTypeValveSource);

		kvpp::KV1Writer writer;

		// make up some shit
		writer["versioninfo"]["editorextension"] = "wiferadiant"; // strata checks this
		writer["versioninfo"]["editorversion"] = RADIANT_VERSION;
		writer["versioninfo"]["editorbuild"] = RADIANT_GIT_REVISION;
		writer["versioninfo"]["mapversion"] = GlobalRadiant().Map_getVersion();
		writer["versioninfo"]["formatversion"] = 100; // not sure what this corresponds to
		writer["versioninfo"]["prefab"] = 0; // FIXME: make configurable

		// visgroups: the layer tree; layers keep the ids they were read with, new ones get unused ids. The default layer
		// (objects in no visgroup) isn't one: its sublayers go where it is
		g_visgroupIds.clear();
		if ( Layers* layers = Node_getLayers( root ) ) {
			Layer* defaultLayer = layers->m_children.empty() ? nullptr : &layers->m_children.front();
			if ( defaultLayer && ( defaultLayer->m_mapId != 0 || !string_equal( defaultLayer->m_name.c_str(), "Default Layer" ) ) )
				defaultLayer = nullptr;
			std::vector<Layer*> unnumbered;
			layers->forEach( [&]( Layer& layer ){
				if ( &layer != defaultLayer && ( layer.m_mapId <= 0 || !g_visgroupIds.insert( layer.m_mapId ).second ) )
					unnumbered.push_back( &layer );
			} );
			for ( Layer* layer : unnumbered ) {
				layer->m_mapId = g_visgroupIds.empty() ? 1 : *g_visgroupIds.rbegin() + 1;
				g_visgroupIds.insert( layer->m_mapId );
			}
			std::function<void( Layer&, kvpp::KV1ElementWritable<std::string>& )> writeLayers = [&]( Layer& layer, kvpp::KV1ElementWritable<std::string>& parent ){
				for ( Layer& child : layer.m_children ) {
					if ( &child == defaultLayer ) {
						writeLayers( child, parent );
						continue;
					}
					auto& visgroup = parent.addChild( "visgroup" );
					visgroup["name"] = child.m_name.c_str();
					visgroup["visgroupid"] = child.m_mapId;
					visgroup["color"] = std::format( "{} {} {}", child.m_color[0], child.m_color[1], child.m_color[2] );
					writeLayers( child, visgroup );
				}
			};
			writeLayers( *layers, writer["visgroups"] );
		}

		// ids given in the editor (overlay "sides" picks) can be above the highest one read: new faces go above them all
		struct MaxSideId : scene::Traversable::Walker {
			bool pre( scene::Node& node ) const override {
				if ( Node_isBrush( node ) )
					GlobalBrushCreator().Brush_forEachFace( node, makeCallback( []( const _QERFaceData& face ){ g_maxSideId = std::max( g_maxSideId, face.id ); } ) );
				return true;
			}
		};
		traverse( root, MaxSideId() );

		// traverse tree
		traverse(root, MapVMFWalker( writer, writer.getChildCount() ));

		// extra garbage
		writer["cameras"]["activecamera"] = -1; // shrug
		// cordons as read; radiant's region isn't written
		const Layers* layers = Node_getLayers( root );
		if ( layers && !layers->m_mapFormatData.empty() ) {
			const kvpp::KV1 cordons( layers->m_mapFormatData );
			for ( const auto& cordon : cordons )
				vmf_copy( cordon, writer.addChild( cordon.getKey(), cordon.getValue() ) );
		}
		else {
			writer["cordons"]["active"] = 0;
		}

		// bake and write
		auto baked = writer.bake();
		outputStream.write(baked.c_str(), baked.length());
	}
};

typedef SingletonModule<MapVMFAPI, MapDependencies> MapVMFModule;

MapVMFModule g_MapVMFModule;


extern "C" void RADIANT_DLLEXPORT Radiant_RegisterModules( ModuleServer& server ){
	initialiseModule( server );

	g_MapVMFModule.selfRegister();
}
