// Hammer's groups: objects whose VMF editor{} block has the same "groupid", with a group{} block in the world.
// Group / Ungroup the selection; picking one member selects the group (Edit > Ignore Groups picks single objects).
// The ids live in the nodes' kept map data (scene::Node::m_mapFormatData), so the VMF writer keeps them.
// ponytail: groups are flat (no group in a group), a duplicate stays in its group, and an undo step keeps every
// object's kept text (about 100 bytes each), not only what changed.

#include "commands.h"
#include "gtkmisc.h"
#include "map.h"
#include "ientity.h"
#include "iselection.h"
#include "iundo.h"
#include "mapfile.h"
#include "scenelib.h"
#include "gtkutil/widget.h"
#include "dialog.h"

#include <QMenu>
#include <QTimer>
#include <QToolBar>
#include <map>
#include <set>
#include <vector>
#include <string>

namespace
{
// the editor{} block of the kept text: [begin of its keys, end), npos when it has none
std::pair<std::size_t, std::size_t> editorBlock( const std::string& text ){
	const std::size_t at = text.find( "\"editor\"\n{\n" );
	if ( at == std::string::npos )
		return { std::string::npos, std::string::npos };
	const std::size_t begin = at + 11;
	return { begin, text.find( "}\n", begin ) };
}

int Node_groupId( const scene::Node& node ){
	const auto [ begin, end ] = editorBlock( node.m_mapFormatData );
	if ( begin == std::string::npos || end == std::string::npos )
		return 0;
	const std::size_t key = node.m_mapFormatData.find( "\"groupid\" \"", begin );
	return key < end ? std::atoi( node.m_mapFormatData.c_str() + key + 11 ) : 0;
}

void Node_setGroupId( scene::Node& node, int id ){
	std::string& text = node.m_mapFormatData;
	auto [ begin, end ] = editorBlock( text );
	if ( begin == std::string::npos || end == std::string::npos ) {
		if ( id > 0 )
			text += "\"editor\"\n{\n\"groupid\" \"" + std::to_string( id ) + "\"\n}\n";
		return;
	}
	for ( std::size_t key; ( key = text.find( "\"groupid\" \"", begin ) ) < end; ) {
		const std::size_t line = text.find( '\n', key ) + 1;
		end -= line - key;
		text.erase( key, line - key );
	}
	if ( id > 0 )
		text.insert( begin, "\"groupid\" \"" + std::to_string( id ) + "\"\n" );
}

bool isWorldspawn( const scene::Node& node ){
	const Entity* entity = Node_getEntity( const_cast<scene::Node&>( node ) );
	return entity != nullptr && string_equal( entity->getClassName(), "worldspawn" );
}

// what carries an object's group: a world brush or a point entity itself; a brush entity's brush, its entity
scene::Node* groupCarrier( const scene::Path& path ){
	if ( path.size() == 3 && !isWorldspawn( path.parent() ) )
		return &path.parent().get();
	if ( path.size() == 2 && isWorldspawn( path.top() ) )
		return nullptr;
	return path.size() >= 2 ? &path.top().get() : nullptr;
}

// an undo step for Group / Ungroup: the kept text of every object that has some, and of those about to change
class GroupsUndo final : public Undoable
{
	struct Memento final : public UndoMemento
	{
		std::vector<std::pair<NodeSmartReference, std::string>> m_texts;
		void release() override {
			delete this;
		}
	};
	UndoObserver* m_observer = nullptr;
	std::set<scene::Node*> m_changing;
public:
	UndoMemento* exportState() const override {
		auto *memento = new Memento;
		std::set<scene::Node*> nodes = m_changing;
		class Walker : public scene::Graph::Walker
		{
			std::set<scene::Node*>& m_nodes;
		public:
			Walker( std::set<scene::Node*>& nodes ) : m_nodes( nodes ){
			}
			bool pre( const scene::Path& path, scene::Instance& instance ) const override {
				if ( !path.top().get().m_mapFormatData.empty() )
					m_nodes.insert( &path.top().get() );
				return path.size() < 3;
			}
		};
		GlobalSceneGraph().traverse( Walker( nodes ) );
		for ( scene::Node* node : nodes )
			memento->m_texts.emplace_back( NodeSmartReference( *node ), node->m_mapFormatData );
		return memento;
	}
	void importState( const UndoMemento* state ) override {
		undoSave(); // the state undo leaves is what redo brings back
		for ( const auto& [ node, text ] : static_cast<const Memento*>( state )->m_texts )
			node.get().m_mapFormatData = text;
	}
	void attach(){ // before any command: the undo system marks its observers when a command starts
		m_observer = GlobalUndoSystem().observer( this );
	}
	// before the nodes change, inside an UndoableCommand
	void save( const std::set<scene::Node*>& changing ){
		m_changing = changing;
		undoSave();
		m_changing.clear();
	}
	void undoSave(){
		if ( MapFile* map = Node_getMapFile( GlobalSceneGraph().root() ) )
			map->changed();
		m_observer->save( this );
	}
} g_groupsUndo;

bool g_ignoreGroups = false;
bool g_applying = false;
std::map<int, bool> g_pending; // group: selected

// selects or deselects the whole groups a pick touched
void Groups_apply(){
	const std::map<int, bool> pending = std::move( g_pending );
	g_pending.clear();
	g_applying = true;
	class Walker : public scene::Graph::Walker
	{
		const std::map<int, bool>& m_pending;
	public:
		Walker( const std::map<int, bool>& pending ) : m_pending( pending ){
		}
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( path.size() < 2 )
				return true;
			if ( path.top().get().visible() )
				if ( scene::Node* carrier = groupCarrier( path ) )
					if ( const auto it = m_pending.find( Node_groupId( *carrier ) ); it != m_pending.end() && Instance_isSelected( instance ) != it->second )
						Instance_setSelected( instance, it->second );
			return path.size() < 3;
		}
	};
	GlobalSceneGraph().traverse( Walker( pending ) );
	g_applying = false;
}

std::set<int> groupIds( bool withWorld = true ){ // the groups objects have, and those of the world's group{} blocks
	std::set<int> ids;
	class Walker : public scene::Graph::Walker
	{
		std::set<int>& m_ids;
	public:
		Walker( std::set<int>& ids ) : m_ids( ids ){
		}
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( const int id = Node_groupId( path.top() ); id > 0 )
				m_ids.insert( id );
			return path.size() < 3;
		}
	};
	GlobalSceneGraph().traverse( Walker( ids ) );
	if ( const scene::Node* world = Map_FindWorldspawn( g_map ); world != nullptr && withWorld )
		for ( std::size_t at = 0; ( at = world->m_mapFormatData.find( "\"group\"\n{\n\"id\" \"", at ) ) != std::string::npos; at += 16 )
			ids.insert( std::atoi( world->m_mapFormatData.c_str() + at + 16 ) );
	return ids;
}

void World_removeGroup( int id ){
	scene::Node* world = Map_FindWorldspawn( g_map );
	if ( world == nullptr )
		return;
	std::string& text = world->m_mapFormatData;
	const std::size_t at = text.find( "\"group\"\n{\n\"id\" \"" + std::to_string( id ) + "\"\n" );
	if ( at == std::string::npos )
		return;
	int depth = 0;
	for ( std::size_t i = text.find( '{', at ); i < text.size(); ++i )
		if ( text[i] == '{' )
			++depth;
		else if ( text[i] == '}' && --depth == 0 ) {
			text.erase( at, i + 2 - at );
			return;
		}
}

// the selection's group carriers
std::set<scene::Node*> selectedCarriers(){
	std::set<scene::Node*> carriers;
	class Visitor : public SelectionSystem::Visitor
	{
		std::set<scene::Node*>& m_carriers;
	public:
		Visitor( std::set<scene::Node*>& carriers ) : m_carriers( carriers ){
		}
		void visit( scene::Instance& instance ) const override {
			if ( scene::Node* carrier = groupCarrier( instance.path() ) )
				m_carriers.insert( carrier );
		}
	};
	GlobalSelectionSystem().foreachSelected( Visitor( carriers ) );
	return carriers;
}

void Selection_group(){
	const std::set<scene::Node*> carriers = selectedCarriers();
	scene::Node* world = Map_FindWorldspawn( g_map );
	if ( carriers.size() < 2 || world == nullptr ) {
		globalWarningStream() << "Group: select two or more objects\n";
		return;
	}
	UndoableCommand undo( "groupSelection" );
	std::set<scene::Node*> changing = carriers;
	changing.insert( world );
	g_groupsUndo.save( changing );
	const std::set<int> ids = groupIds();
	const int id = std::max( 1000000, ids.empty() ? 0 : *ids.rbegin() + 1 ); // above the writer's object ids
	std::set<int> old;
	for ( scene::Node* carrier : carriers ) {
		old.insert( Node_groupId( *carrier ) );
		Node_setGroupId( *carrier, id );
	}
	const std::set<int> still = groupIds( false );
	for ( const int gone : old )
		if ( gone > 0 && !still.contains( gone ) )
			World_removeGroup( gone );
	const int r = 64 + id * 97 % 192, g = 64 + id * 57 % 192, b = 64 + id * 31 % 192; // Hammer gives each group a colour
	world->m_mapFormatData += "\"group\"\n{\n\"id\" \"" + std::to_string( id ) + "\"\n\"editor\"\n{\n\"color\" \"" + std::to_string( r ) + " "
	                        + std::to_string( g ) + " " + std::to_string( b ) + "\"\n\"visgroupshown\" \"1\"\n\"visgroupautoshown\" \"1\"\n}\n}\n";
	globalOutputStream() << "Grouped " << int( carriers.size() ) << " objects (group " << id << ")\n";
}

void Selection_ungroup(){
	std::set<scene::Node*> grouped;
	for ( scene::Node* carrier : selectedCarriers() )
		if ( Node_groupId( *carrier ) > 0 )
			grouped.insert( carrier );
	if ( grouped.empty() ) {
		globalWarningStream() << "Ungroup: nothing selected is in a group\n";
		return;
	}
	UndoableCommand undo( "ungroupSelection" );
	std::set<scene::Node*> changing = grouped;
	if ( scene::Node* world = Map_FindWorldspawn( g_map ) )
		changing.insert( world );
	g_groupsUndo.save( changing );
	std::set<int> old;
	for ( scene::Node* carrier : grouped ) {
		old.insert( Node_groupId( *carrier ) );
		Node_setGroupId( *carrier, 0 );
	}
	const std::set<int> still = groupIds( false );
	for ( const int id : old )
		if ( !still.contains( id ) )
			World_removeGroup( id );
	globalOutputStream() << "Ungrouped " << int( old.size() ) << " group(s)\n";
}

ToggleItem g_ignoreGroups_item{ BoolExportCaller( g_ignoreGroups ) };
}

// the selection system's: a pick of a grouped object takes its group along, once the pick is done
void Groups_selectionChanged( scene::Instance& instance, bool selected ){
	if ( g_applying || g_ignoreGroups || instance.path().size() < 2 )
		return;
	const scene::Node* carrier = groupCarrier( instance.path() );
	const int id = carrier != nullptr ? Node_groupId( *carrier ) : 0;
	if ( id <= 0 )
		return;
	if ( g_pending.empty() )
		QTimer::singleShot( 0, Groups_apply );
	g_pending[id] = selected;
}

void Groups_registerCommands(){
	g_groupsUndo.attach();
	GlobalCommands_insert( "GroupSelection", makeCallbackF( Selection_group ), QKeySequence( "Ctrl+Alt+G" ) );
	GlobalCommands_insert( "UngroupSelection", makeCallbackF( Selection_ungroup ), QKeySequence( "Ctrl+Alt+U" ) );
	GlobalToggles_insert( "IgnoreGroups", makeCallbackF( +[](){ g_ignoreGroups = !g_ignoreGroups; g_ignoreGroups_item.update(); } ),
	                      ToggleItem::AddCallbackCaller( g_ignoreGroups_item ), QKeySequence( "Ctrl+Alt+W" ) );
}

void Groups_constructMenu( QMenu* menu ){
	create_menu_item_with_mnemonic( menu, "&Group", "GroupSelection" );
	create_menu_item_with_mnemonic( menu, "&Ungroup", "UngroupSelection" );
	create_check_menu_item_with_mnemonic( menu, "&Ignore Groups", "IgnoreGroups" );
}

void Groups_constructToolbar( QToolBar* toolbar ){
	toolbar_append_button( toolbar, "Group: the selected objects become one group (Ctrl+Alt+G)", "group.png", "GroupSelection" );
	toolbar_append_button( toolbar, "Ungroup: the selected groups fall apart (Ctrl+Alt+U)", "ungroup.png", "UngroupSelection" );
}
