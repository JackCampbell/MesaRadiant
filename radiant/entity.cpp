/*
   Copyright (C) 1999-2006 Id Software, Inc. and contributors.
   For a list of contributors, see the accompanying CONTRIBUTORS file.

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

#include "entity.h"
#include <string>
bool ResponseContext_dialog( const char* current, std::string& result ); // choreowindow.cpp
#include <set>

#include "ientity.h"
#include "iselection.h"
#include "imodel.h"
#include "ifilesystem.h"
#include "iundo.h"

#include "eclasslib.h"
#include "scenelib.h"
#include "os/path.h"
#include "os/file.h"
#include "stream/stringstream.h"
#include "stringio.h"

#include "gtkutil/filechooser.h"
#include "gtkutil/widget.h"
#include "gtkmisc.h"
#include "select.h"
#include "map.h"
#include "preferences.h"
#include "gtkdlgs.h"
#include "mainframe.h"
#include "qe3.h"
#include "commands.h"

#include "brushmanip.h"
#include "patchmanip.h"
#include "filterbar.h"
#include "filters.h"
#include "texwindow.h"
#include "texturelib.h"
#include "ishaders.h"
#include "displacement.h"
#include "gtkutil/toolbar.h"

#include <QDialog>
#include <QFormLayout>
#include <QComboBox>
#include <QCheckBox>
#include <QListWidget>
#include <QDialogButtonBox>
#include <QLabel>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QHBoxLayout>
#include <QTimer>
#include <QSlider>
#include <QColorDialog>
#include <QPainter>
#include <QLinearGradient>


struct entity_globals_t
{
	Vector3 color_entity = Vector3( 1 );
};

entity_globals_t g_entity_globals;

class EntitySetKeyValueSelected : public scene::Graph::Walker
{
	const char* m_key;
	const char* m_value;
public:
	EntitySetKeyValueSelected( const char* key, const char* value )
		: m_key( key ), m_value( value ){
	}
	bool pre( const scene::Path& path, scene::Instance& instance ) const override {
		return true;
	}
	void post( const scene::Path& path, scene::Instance& instance ) const override {
		Entity* entity = Node_getEntity( path.top() );
		if ( entity != 0
		     && ( instance.childSelected() || Instance_isSelected( instance ) ) ) {
			entity->setKeyValue( m_key, m_value );
		}
	}
};

class EntitySetClassnameSelected : public scene::Graph::Walker
{
	const char* m_classname;
	scene::Node* m_world;
	const bool m_2world;
public:
	EntitySetClassnameSelected( const char* classname )
		: m_classname( classname ), m_world( Map_FindWorldspawn( g_map ) ), m_2world( m_world && string_equal( m_classname, "worldspawn" ) ){
	}
	bool pre( const scene::Path& path, scene::Instance& instance ) const override {
		return true;
	}
	void post( const scene::Path& path, scene::Instance& instance ) const override {
		Entity* entity = Node_getEntity( path.top() );
		if ( entity != 0 && ( instance.childSelected() || Instance_isSelected( instance ) ) ) {
			if( path.top().get_pointer() == m_world ){ /* do not want to convert whole worldspawn entity */
				if( instance.childSelected() && !m_2world ){ /* create an entity from world brushes instead */
					EntityClass* entityClass = GlobalEntityClassManager().findOrInsert( m_classname, true );
					if( entityClass->fixedsize )
						return;

					//is important to have retexturing here; if doing in the end, undo doesn't succeed; //don't do this extra now, as it requires retexturing, working for subgraph
//					if ( string_compare_nocase_n( m_classname, "trigger_", 8 ) == 0 ){
//						Scene_PatchSetShader_Selected( GlobalSceneGraph(), GetCommonShader( "trigger" ).c_str() );
//						Scene_BrushSetShader_Selected( GlobalSceneGraph(), GetCommonShader( "trigger" ).c_str() );
//					}

					NodeSmartReference node( GlobalEntityCreator().createEntity( entityClass ) );
					Node_getTraversable( GlobalSceneGraph().root() )->insert( node );

					scene::Path entitypath( makeReference( GlobalSceneGraph().root() ) );
					entitypath.push( makeReference( node.get() ) );
					scene::Instance& entityInstance = findInstance( entitypath );

					if ( g_pGameDescription->mGameType == "doom3" ) {
						Node_getEntity( node )->setKeyValue( "model", Node_getEntity( node )->getKeyValue( "name" ) );
					}

					//Scene_parentSelectedBrushesToEntity( GlobalSceneGraph(), node );
					Scene_parentSubgraphSelectedBrushesToEntity( GlobalSceneGraph(), node, path );
					Scene_forEachChildSelectable( SelectableSetSelected( true ), entityInstance.path() );
				}
				return;
			}
			else if( m_2world ){ /* ungroupSelectedEntities */ //condition is skipped with world = 0, so code next to this may create multiple worldspawns; todo handle this very special case?
				if( node_is_group( path.top() ) ){
					parentBrushes( path.top(), *m_world );
					Path_deleteTop( path );
				}
				return;
			}

			EntityClass* eclass = GlobalEntityClassManager().findOrInsert( m_classname, node_is_group( path.top() ) );
			NodeSmartReference node( GlobalEntityCreator().createEntity( eclass ) );

			if( entity->isContainer() && eclass->fixedsize ){ /* group entity to point one */
				char value[64];
				snprintf( value, sizeof(value), "%g %g %g", instance.worldAABB().origin[0], instance.worldAABB().origin[1], instance.worldAABB().origin[2] );
				entity->setKeyValue( "origin", value );
			}

			EntityCopyingVisitor visitor( *Node_getEntity( node ) );
//		entity->forEachKeyValue( visitor );

			NodeSmartReference child( path.top().get() );
			NodeSmartReference parent( path.parent().get() );
//		Node_getTraversable( parent )->erase( child );
			if ( Node_getTraversable( child ) != 0 && node_is_group( node ) ) { /* group entity to group one */
				parentBrushes( child, node );
			}
			Node_getTraversable( parent )->insert( node );

			entity->forEachKeyValue( visitor ); /* must do this after inserting node, otherwise problem: targeted + having model + not loaded b4 new entities aren't selectable normally + rendered only while 0 0 0 is rendered */

			if( !entity->isContainer() && !eclass->fixedsize ){ /* point entity to group one */
				AABB bounds( g_vector3_identity, Vector3( 16, 16, 16 ) );
				if ( !string_parse_vector3( entity->getKeyValue( "origin" ), bounds.origin ) ) {
					bounds.origin = g_vector3_identity;
				}
				Brush_ConstructPlacehoderCuboid( node.get(), bounds );
				Node_getEntity( node )->setKeyValue( "origin", "" );
			}

			Node_getTraversable( parent )->erase( child );
		}
	}
};

void Scene_EntitySetKeyValue_Selected( const char* key, const char* value ){
	GlobalSceneGraph().traverse( EntitySetKeyValueSelected( key, value ) );
	SceneChangeNotify(); // a key only the views read (worldspawn skyname, fog...) changes no node: redraw them anyway
}

void Scene_EntitySetClassname_Selected( const char* classname ){
	if ( GlobalSelectionSystem().countSelected() > 0 ) {
		StringOutputStream command( 64 );
		if( string_equal( classname, "worldspawn" ) )
			command << "ungroupSelectedEntities";
		else
			command << "entitySetClass -class " << classname;
		UndoableCommand undo( command );
		GlobalSceneGraph().traverse( EntitySetClassnameSelected( classname ) );
	}
}

void Entity_ungroup(){
	Scene_EntitySetClassname_Selected( "worldspawn" );
}

#if 0
void Entity_ungroupSelected(){
	if ( GlobalSelectionSystem().countSelected() < 1 ) {
		return;
	}

	UndoableCommand undo( "ungroupSelectedEntities" );

	scene::Instance &instance = GlobalSelectionSystem().ultimateSelected();
	scene::Path path = instance.path();

	scene::Node& world = Map_FindOrInsertWorldspawn( g_map );

	if ( !Node_isEntity( path.top() ) && path.size() > 1 ) {
		path.pop();
	}

	if ( Node_isEntity( path.top() )
	  && node_is_group( path.top() ) ) {
		if ( &world != path.top().get_pointer() ) {
			parentBrushes( path.top(), world );
			Path_deleteTop( path );
		}
	}
}
#endif

#if 0
class EntityFindSelected : public scene::Graph::Walker
{
public:
	mutable const scene::Path *groupPath;
	mutable scene::Instance *groupInstance;
	EntityFindSelected() : groupPath( 0 ), groupInstance( 0 ){
	}
	bool pre( const scene::Path& path, scene::Instance& instance ) const {
		return true;
	}
	void post( const scene::Path& path, scene::Instance& instance ) const {
		Entity* entity = Node_getEntity( path.top() );
		if ( entity != 0
		  && Instance_isSelected( instance )
		  && node_is_group( path.top() )
		  && !groupPath ) {
			groupPath = &path;
			groupInstance = &instance;
		}
	}
};

class EntityGroupSelected : public scene::Graph::Walker
{
	NodeSmartReference group, worldspawn;
//typedef std::pair<NodeSmartReference, NodeSmartReference> DeletionPair;
//Stack<DeletionPair> deleteme;
public:
	EntityGroupSelected( const scene::Path &p ) : group( p.top().get() ), worldspawn( Map_FindOrInsertWorldspawn( g_map ) ){
	}
	bool pre( const scene::Path& path, scene::Instance& instance ) const {
		return true;
	}
	void post( const scene::Path& path, scene::Instance& instance ) const {
		if ( Instance_isSelected( instance ) ) {
			Entity* entity = Node_getEntity( path.top() );
			if ( entity == 0 && Node_isPrimitive( path.top() ) ) {
				NodeSmartReference child( path.top().get() );
				NodeSmartReference parent( path.parent().get() );

				if ( path.size() >= 3 && parent != worldspawn ) {
					NodeSmartReference parentparent( path[path.size() - 3].get() );

					Node_getTraversable( parent )->erase( child );
					Node_getTraversable( group )->insert( child );

					if ( Node_getTraversable( parent )->empty() ) {
						//deleteme.push( DeletionPair( parentparent, parent ) );
						Node_getTraversable( parentparent )->erase( parent );
					}
				}
				else
				{
					Node_getTraversable( parent )->erase( child );
					Node_getTraversable( group )->insert( child );
				}
			}
		}
	}
};
/// moves selected primitives to entity, whose entityNode is selected or to worldspawn, if none
void Entity_moveSelectedPrimitives(){
	if ( GlobalSelectionSystem().countSelected() < 1 ) {
		return;
	}

	UndoableCommand undo( "reGroupSelectedEntities" );

	scene::Path world_path( makeReference( GlobalSceneGraph().root() ) );
	world_path.push( makeReference( Map_FindOrInsertWorldspawn( g_map ) ) );

	EntityFindSelected fse;
	GlobalSceneGraph().traverse( fse );
	if ( fse.groupPath ) {
		GlobalSceneGraph().traverse( EntityGroupSelected( *fse.groupPath ) );
	}
	else
	{
		GlobalSceneGraph().traverse( EntityGroupSelected( world_path ) );
	}
}
#else
/// moves selected primitives to entity, which is or its primitive is ultimateSelected() or firstSelected()
void Entity_moveSelectedPrimitives( bool toLast ){
	if ( GlobalSelectionSystem().countSelected() < 2 ) {
		globalErrorStream() << "Source and target entity primitives should be selected!\n";
		return;
	}

	const scene::Path& path = toLast? GlobalSelectionSystem().ultimateSelected().path() : GlobalSelectionSystem().firstSelected().path();
	scene::Node& node = ( !Node_isEntity( path.top() ) && path.size() > 1 )? path.parent() : path.top();

	if ( Node_isEntity( node ) && node_is_group( node ) ) {
		const auto command = StringStream<64>( "movePrimitivesToEntity ", Quoted( Node_getEntity( node )->getClassName() ) );
		UndoableCommand undo( command );
		Scene_parentSelectedBrushesToEntity( GlobalSceneGraph(), node );
	}
}
void Entity_moveSelectedPrimitivesToLast(){
	Entity_moveSelectedPrimitives( true );
}
void Entity_moveSelectedPrimitivesToFirst(){
	Entity_moveSelectedPrimitives( false );
}
#endif



void Entity_connectSelected(){
	if ( GlobalSelectionSystem().countSelected() == 2 ) {
		GlobalEntityCreator().connectEntities(
		    GlobalSelectionSystem().penultimateSelected().path(),
		    GlobalSelectionSystem().ultimateSelected().path(),
		    0
		);
	}
	else
	{
		globalErrorStream() << "entityConnectSelected: exactly two instances must be selected\n";
	}
}

void Entity_killconnectSelected(){
	if ( GlobalSelectionSystem().countSelected() == 2 ) {
		GlobalEntityCreator().connectEntities(
		    GlobalSelectionSystem().penultimateSelected().path(),
		    GlobalSelectionSystem().ultimateSelected().path(),
		    1
		);
	}
	else
	{
		globalErrorStream() << "entityKillConnectSelected: exactly two instances must be selected\n";
	}
}

AABB Doom3Light_getBounds( const AABB& workzone ){
	AABB aabb( workzone );

	Vector3 defaultRadius( 300, 300, 300 );
	if ( !string_parse_vector3( EntityClass_valueForKey( *GlobalEntityClassManager().findOrInsert( "light", false ), "light_radius" ), defaultRadius ) ) {
		globalErrorStream() << "Doom3Light_getBounds: failed to parse default light radius\n";
	}

	if ( aabb.extents[0] == 0 ) {
		aabb.extents[0] = defaultRadius[0];
	}
	if ( aabb.extents[1] == 0 ) {
		aabb.extents[1] = defaultRadius[1];
	}
	if ( aabb.extents[2] == 0 ) {
		aabb.extents[2] = defaultRadius[2];
	}

	if ( aabb_valid( aabb ) ) {
		return aabb;
	}
	return AABB( Vector3( 0, 0, 0 ), Vector3( 64, 64, 64 ) );
}


int g_iLastLightIntensity = 300;

static CopiedString g_lastEntityClass; // the class last created, for the Place Entity tool
void Entity_createFromSelection( const char* name, const Vector3& origin ){
	if ( !string_equal( name, "worldspawn" ) )
		g_lastEntityClass = name;
#if 0
	if ( string_equal_nocase( name, "worldspawn" ) ) {
		qt_MessageBox( MainFrame_getWindow(), "Can't create an entity with worldspawn.", "info" );
		return;
	}
#else
	if ( string_equal( name, "worldspawn" ) ) {
		// only process if worldspawn is present
		// Map_FindOrInsertWorldspawn( g_map ) ) would be no action (since worldspawn insertion deselects everything)
		if( scene::Node* world_node = Map_FindWorldspawn( g_map ) ){
			UndoableCommand undo( "ungroupSelectedPrimitives" );
			Scene_parentSelectedBrushesToEntity( GlobalSceneGraph(), *world_node );
			return;
		}
	}
#endif

	const auto command = StringStream<64>( "entityCreate -class ", name );
	UndoableCommand undo( command );

	EntityClass* entityClass = GlobalEntityClassManager().findOrInsert( name, true );

	const bool isModel = entityClass->miscmodel_is
	                     || ( GlobalSelectionSystem().countSelected() == 0 && classname_equal( name, "func_static" ) && g_pGameDescription->mGameType == "doom3" );

	const bool brushesSelected = Scene_countSelectedBrushes( GlobalSceneGraph() ) != 0;

	//is important to have retexturing here; if doing in the end, undo doesn't succeed;
	if ( string_compare_nocase_n( name, "trigger_", 8 ) == 0 && brushesSelected && !entityClass->fixedsize ){
		//const char* shader = GetCommonShader( "trigger" ).c_str();
		Scene_PatchSetShader_Selected( GlobalSceneGraph(), GetCommonShader( "trigger" ).c_str() );
		Scene_BrushSetShader_Selected( GlobalSceneGraph(), GetCommonShader( "trigger" ).c_str() );
	}

	if ( !( entityClass->fixedsize || isModel ) && !brushesSelected ) {
		globalErrorStream() << "failed to create a group entity - no brushes are selected\n";
		return;
	}

	AABB workzone( aabb_for_minmax( Select_getWorkZone().d_work_min, Select_getWorkZone().d_work_max ) );


	NodeSmartReference node( GlobalEntityCreator().createEntity( entityClass ) );

	Node_getTraversable( GlobalSceneGraph().root() )->insert( node );

	scene::Path entitypath( makeReference( GlobalSceneGraph().root() ) );
	entitypath.push( makeReference( node.get() ) );
	scene::Instance& instance = findInstance( entitypath );

	Entity* entity = Node_getEntity( node );

	if ( entityClass->fixedsize || ( isModel && !brushesSelected ) ) {
		//Select_Delete();

		Transformable* transform = Instance_getTransformable( instance );
		if ( transform != 0 ) {
			transform->setType( TRANSFORM_PRIMITIVE );
			transform->setTranslation( origin );
			transform->freezeTransform();
		}

		GlobalSelectionSystem().setSelectedAll( false );

		Instance_setSelected( instance, true );
	}
	else
	{
		if ( g_pGameDescription->mGameType == "doom3" ) {
			entity->setKeyValue( "model", entity->getKeyValue( "name" ) );
		}

		Scene_parentSelectedBrushesToEntity( GlobalSceneGraph(), node );
		Scene_forEachChildSelectable( SelectableSetSelected( true ), instance.path() );
	}

	// tweaking: when right click dropping a light entity, ask for light value in a custom dialog box
	// see SF bug 105383

	if ( g_pGameDescription->mGameType == "hl" || g_pGameDescription->mGameType == "source" ) {
		// FIXME - Hydra: really we need a combined light AND color dialog for halflife.
		if ( string_equal_nocase( name, "light" )
		  || string_equal_nocase( name, "light_environment" )
		  || string_equal_nocase( name, "light_spot" ) ) {
			int intensity = g_iLastLightIntensity;

			if ( DoLightIntensityDlg( &intensity ) ) {
				g_iLastLightIntensity = intensity;
				char buf[30];
				snprintf( buf, sizeof(buf), "255 255 255 %d", intensity );
				entity->setKeyValue( "_light", buf );
			}
		}
	}
	else if ( string_equal_nocase( name, "light" ) ) {
		if ( g_pGameDescription->mGameType != "doom3" ) {
			int intensity = g_iLastLightIntensity;

			if ( DoLightIntensityDlg( &intensity ) ) {
				g_iLastLightIntensity = intensity;
				char buf[10];
				snprintf( buf, sizeof(buf), "%d", intensity );
				entity->setKeyValue( "light", buf );
			}
		}
		else if ( brushesSelected ) { // use workzone to set light position/size for doom3 lights, if there are brushes selected
			const AABB bounds( Doom3Light_getBounds( workzone ) );
			entity->setKeyValue( "origin", StringStream<64>( bounds.origin[0], ' ', bounds.origin[1], ' ', bounds.origin[2] ) );
			entity->setKeyValue( "light_radius", StringStream<64>( bounds.extents[0], ' ', bounds.extents[1], ' ', bounds.extents[2] ) );
		}
	}

	if ( entityClass->instance ) { // func_instance: a .vmf from the game's mapsrc/, not a model
		const char* browse_instance( QWidget* parent, const char* filepath ); // entityinspector.cpp
		if ( const char* file = browse_instance( MainFrame_getWindow(), "" ) )
			entity->setKeyValue( entityClass->miscmodel_key(), file );
	}
	else if ( isModel && string_empty( EntityClass_valueForKey( *entityClass, entityClass->miscmodel_key() ) ) ) { // handle set default model key value : no dialog needed
		bool ModelPicker_dialog( const char* key, const char* current, std::string& picked ); // choreowindow.cpp
		std::string picked; // the Model Browser, previewed on the new (selected) entity; a file dialog when the game has no .mdl
		if ( ModelPicker_dialog( entityClass->miscmodel_key(), "", picked ) ) {
			if ( !picked.empty() )
				entity->setKeyValue( entityClass->miscmodel_key(), picked.c_str() );
		}
		else if ( const char* model = misc_model_dialog( MainFrame_getWindow() ) ) {
			entity->setKeyValue( entityClass->miscmodel_key(), model );
		}
	}
}

void Entity_ungroupSelectedPrimitives(){
	Entity_createFromSelection( "worldspawn", g_vector3_identity );
}


/* scale color so that at least one component is at 1.0F */
void NormalizeColor( Vector3& color ){
	const auto max = vector3_max_component( color );
	if ( max == 0 )
		color = Vector3( 1, 1, 1 );
	else
		color /= max;
}

void Entity_normalizeColor(){
	if ( GlobalSelectionSystem().countSelected() != 0 ) {
		const scene::Path& path = GlobalSelectionSystem().ultimateSelected().path();
		Entity* entity = Node_getEntity( path.top() );

		if( entity == 0 && path.size() == 3 ){
			entity = Node_getEntity( path.parent() );
		}

		if ( entity != 0 ) {
			const char* strColor = entity->getKeyValue( "_color" );
			if ( !string_empty( strColor ) ) {
				Vector3 rgb;
				if ( string_parse_vector3( strColor, rgb ) ) {
					g_entity_globals.color_entity = rgb;
					NormalizeColor( g_entity_globals.color_entity );

					char buffer[128];
					snprintf( buffer, sizeof(buffer), "%g %g %g", g_entity_globals.color_entity[0],
					                             g_entity_globals.color_entity[1],
					                             g_entity_globals.color_entity[2] );

					const auto command = StringStream<64>( "entityNormalizeColour ", buffer );
					UndoableCommand undo( command );
					Scene_EntitySetKeyValue_Selected( "_color", buffer );
				}
			}
		}
	}
}

void Entity_setColour(){
	if ( GlobalSelectionSystem().countSelected() != 0 ) {
		const scene::Path& path = GlobalSelectionSystem().ultimateSelected().path();
		Entity* entity = Node_getEntity( path.top() );

		if( entity == 0 && path.size() == 3 ){
			entity = Node_getEntity( path.parent() );
		}

		if ( entity != 0 ) {
			const char* strColor = entity->getKeyValue( "_color" );
			if ( !string_empty( strColor ) ) {
				Vector3 rgb;
				if ( string_parse_vector3( strColor, rgb ) ) {
					g_entity_globals.color_entity = rgb;
				}
			}
			if ( color_dialog( MainFrame_getWindow(), g_entity_globals.color_entity ) ) {
				char buffer[128];
				snprintf( buffer, sizeof(buffer), "%g %g %g", g_entity_globals.color_entity[0],
				                             g_entity_globals.color_entity[1],
				                             g_entity_globals.color_entity[2] );

				const auto command = StringStream<64>( "entitySetColour ", buffer );
				UndoableCommand undo( command );
				Scene_EntitySetKeyValue_Selected( "_color", buffer );
			}
		}
	}
}

const char* misc_model_dialog( QWidget* parent, const char* filepath ){
	StringOutputStream buffer( 256 );

	if( !string_empty( filepath ) ){
		const char* root = GlobalFileSystem().findFile( filepath );
		if( !string_empty( root ) && file_is_directory( root ) )
			buffer << root << filepath;
	}
	if( buffer.empty() ){
		buffer << g_qeglobals.m_userGamePath << "models/";

		if ( !file_readable( buffer ) ) {
			// just go to fsmain
			buffer( g_qeglobals.m_userGamePath );
		}
	}

	const char *filename = file_dialog( parent, true, "Choose Model", buffer, ModelLoader::Name );
	if ( filename != 0 ) {
		// use VFS to get the correct relative path
		const char* relative = path_make_relative( filename, GlobalFileSystem().findRoot( filename ) );
		if ( relative == filename ) {
			globalWarningStream() << "WARNING: could not extract the relative path, using full path instead\n";
		}
		return relative;
	}
	return 0;
}

void Entity_reloadDefinitions(){
	if( ConfirmModified( "Reload Entity Definitions" ) ){
		GlobalEntityClassManager().unrealise();
		GlobalEntityClassManager().realise();
	}
}

/*
void LightRadiiImport( EntityCreator& self, bool value ){
	self.setLightRadii( value );
}
typedef ReferenceCaller<EntityCreator, void(bool), LightRadiiImport> LightRadiiImportCaller;

void LightRadiiExport( EntityCreator& self, const BoolImportCallback& importer ){
	importer( self.getLightRadii() );
}
typedef ReferenceCaller<EntityCreator, void(const BoolImportCallback&), LightRadiiExport> LightRadiiExportCaller;

void Entity_constructPreferences( PreferencesPage& page ){
	page.appendCheckBox(
		"Show", "Light Radii",
		LightRadiiImportCaller( GlobalEntityCreator() ),
		LightRadiiExportCaller( GlobalEntityCreator() )
		);
}
*/
void ShowNamesDistImport( EntityCreator& self, int value ){
	self.setShowNamesDist( value );
	UpdateAllWindows();
}
typedef ReferenceCaller<EntityCreator, void(int), ShowNamesDistImport> ShowNamesDistImportCaller;

void ShowNamesDistExport( EntityCreator& self, const IntImportCallback& importer ){
	importer( self.getShowNamesDist() );
}
typedef ReferenceCaller<EntityCreator, void(const IntImportCallback&), ShowNamesDistExport> ShowNamesDistExportCaller;


void ShowNamesRatioImport( EntityCreator& self, int value ){
	self.setShowNamesRatio( value );
	UpdateAllWindows();
}
typedef ReferenceCaller<EntityCreator, void(int), ShowNamesRatioImport> ShowNamesRatioImportCaller;

void ShowNamesRatioExport( EntityCreator& self, const IntImportCallback& importer ){
	importer( self.getShowNamesRatio() );
}
typedef ReferenceCaller<EntityCreator, void(const IntImportCallback&), ShowNamesRatioExport> ShowNamesRatioExportCaller;


void ShowTargetNamesImport( EntityCreator& self, bool value ){
	if( self.getShowTargetNames() != value )
		PreferencesDialog_restartRequired( "Entity Names = Targetnames" ); // technically map reloading or entities recreation do update too, as it's not LatchedValue
	self.setShowTargetNames( value );
}
typedef ReferenceCaller<EntityCreator, void(bool), ShowTargetNamesImport> ShowTargetNamesImportCaller;

void ShowTargetNamesExport( EntityCreator& self, const BoolImportCallback& importer ){
	importer( self.getShowTargetNames() );
}
typedef ReferenceCaller<EntityCreator, void(const BoolImportCallback&), ShowTargetNamesExport> ShowTargetNamesExportCaller;


void Entity_constructPreferences( PreferencesPage& page ){
	page.appendSpinner(	"Names Display Distance (3D)", 0, 200500,
	                    IntImportCallback( ShowNamesDistImportCaller( GlobalEntityCreator() ) ),
	                    IntExportCallback( ShowNamesDistExportCaller( GlobalEntityCreator() ) )
	                  );
	page.appendSpinner(	"Names Display Ratio (2D)", 0, 100500,
	                    IntImportCallback( ShowNamesRatioImportCaller( GlobalEntityCreator() ) ),
	                    IntExportCallback( ShowNamesRatioExportCaller( GlobalEntityCreator() ) )
	                  );
	page.appendCheckBox( "Entity Names", "= Targetnames",
	                     BoolImportCallback( ShowTargetNamesImportCaller( GlobalEntityCreator() ) ),
	                     BoolExportCallback( ShowTargetNamesExportCaller( GlobalEntityCreator() ) ) );
	extern bool g_entityInspector_propertyGrid; // entityinspector.cpp
	void EntityInspector_setPropertyGrid( bool on );
	page.appendCheckBox( "Entity Inspector", "Property Grid",
	                     makeCallbackF( EntityInspector_setPropertyGrid ),
	                     BoolExportCallback( makeCallbackF( +[]( const BoolImportCallback& importer ){ importer( g_entityInspector_propertyGrid ); } ) ) );
}
void Entity_constructPage( PreferenceGroup& group ){
	PreferencesPage page( group.createPage( "Entities", "Entity Display Preferences" ) );
	Entity_constructPreferences( page );
}
void Entity_registerPreferencesPage(){
	PreferencesDialog_addDisplayPage( makeCallbackF( Entity_constructPage ) );
}


void ShowLightRadiiExport( const BoolImportCallback& importer ){
	importer( GlobalEntityCreator().getLightRadii() );
}
typedef FreeCaller<void(const BoolImportCallback&), ShowLightRadiiExport> ShowLightRadiiExportCaller;
ShowLightRadiiExportCaller g_show_lightradii_caller;
ToggleItem g_show_lightradii_item( g_show_lightradii_caller );
void ToggleShowLightRadii(){
	GlobalEntityCreator().setLightRadii( !GlobalEntityCreator().getLightRadii() );
	g_show_lightradii_item.update();
	UpdateAllWindows();
}

extern bool g_animateModels;

// the model of the selected entity: the first model instance under it
static ModelAnimated* Entity_selectedModel( Entity*& entity ){
	entity = nullptr;
	if ( GlobalSelectionSystem().countSelected() == 0 )
		return nullptr;
	scene::Instance& selected = GlobalSelectionSystem().ultimateSelected();
	entity = Node_getEntity( selected.path().top() );
	if ( entity == nullptr )
		return nullptr;
	class Walker : public scene::Graph::Walker
	{
		ModelAnimated*& m_model;
	public:
		Walker( ModelAnimated*& model ) : m_model( model ){
		}
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( m_model == nullptr )
				m_model = InstanceTypeCast<ModelAnimated>::cast( instance );
			return m_model == nullptr;
		}
	};
	ModelAnimated* model = nullptr;
	GlobalSceneGraph().traverse_subgraph( Walker( model ), selected.path() );
	return model;
}

static void Entity_setKeyValueUndoable( const char* key, const char* value ){
	UndoableCommand undo( StringStream( "entitySetKeyValue -key ", Quoted( key ), " -value ", Quoted( value ) ) );
	Scene_EntitySetKeyValue_Selected( key, value );
}

// like Hammer's model tab: skin, sequence and body groups of the selected entity's model, applied as picked
void Entity_modelProperties(){
	Entity* entity;
	ModelAnimated* model = Entity_selectedModel( entity );
	if ( model == nullptr ) {
		globalWarningStream() << "Model Properties: select an entity with a model\n";
		return;
	}
	auto& eclass = const_cast<EntityClass&>( entity->getEntityClass() );
	const auto has = [&]( const char* key ){ return EntityClass_findAttribute( eclass, key ) != nullptr; };
	const auto keyInt = [&]( const char* key ){ int value = 0; string_parse_int( entity->getKeyValue( key ), value ); return value; };

	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( "Model Properties" );
	auto *form = new QFormLayout( &dialog );
	form->addRow( new QLabel( entity->getKeyValue( "model" ) ) );
	QWidget* ModelPreview_create( const scene::Path& path );
	form->addRow( ModelPreview_create( GlobalSelectionSystem().ultimateSelected().path() ) );

	auto *skin = new QComboBox;
	for ( int i = 0; i < model->skinCount(); ++i )
		skin->addItem( QString::number( i ) );
	skin->setCurrentIndex( std::clamp( keyInt( "skin" ), 0, skin->count() - 1 ) );
	skin->setEnabled( skin->count() > 1 );
	form->addRow( "Skin", skin );
	QObject::connect( skin, &QComboBox::currentIndexChanged, [&]( int index ){
		Entity_setKeyValueUndoable( "skin", std::to_string( index ).c_str() );
	} );

	if ( has( "modelscale" ) ) { // Studiomodel: prop_dynamic, prop_physics, NPCs
		auto *scale = new QDoubleSpinBox;
		scale->setRange( 0.01, 100 );
		scale->setDecimals( 3 );
		scale->setLocale( QLocale::c() ); // "1.5" as the key has it, not the system's "1,5"
		scale->setSingleStep( 0.1 );
		float value = 1;
		string_parse_float( entity->getKeyValue( "modelscale" ), value );
		scale->setValue( value > 0 ? value : 1 );
		form->addRow( "Model scale", scale );
		QObject::connect( scale, &QDoubleSpinBox::valueChanged, []( double value ){
			Entity_setKeyValueUndoable( "modelscale", StringStream<32>( float( value ) ) );
		} );
	}
	if ( has( "rendercolor" ) ) { // the model tinted by it
		Vector3 rgb( 255, 255, 255 );
		string_parse_vector3( entity->getKeyValue( "rendercolor" ), rgb );
		auto *colourButton = new QPushButton;
		const auto show = [colourButton]( const QColor& colour ){
			colourButton->setText( QString( "%1 %2 %3" ).arg( colour.red() ).arg( colour.green() ).arg( colour.blue() ) );
			colourButton->setStyleSheet( QString( "background-color: %1; color: %2" ).arg( colour.name(), colour.lightness() > 128 ? "black" : "white" ) );
		};
		show( QColor( int( rgb[0] ), int( rgb[1] ), int( rgb[2] ) ) );
		form->addRow( "Render color", colourButton );
		QObject::connect( colourButton, &QPushButton::clicked, [&dialog, colourButton, show](){
			const QStringList parts = colourButton->text().split( ' ' );
			const QColor picked = QColorDialog::getColor( QColor( parts.value( 0 ).toInt(), parts.value( 1 ).toInt(), parts.value( 2 ).toInt() ), &dialog, "Render Color" );
			if ( !picked.isValid() )
				return;
			show( picked );
			Entity_setKeyValueUndoable( "rendercolor", StringStream<32>( picked.red(), ' ', picked.green(), ' ', picked.blue() ) );
			SceneChangeNotify();
		} );
	}

	// prop_dynamic names its sequence ("DefaultAnim"), the rest number it ("sequence")
	const auto sequences = model->sequences();
	const bool byName = has( "DefaultAnim" ) || !has( "sequence" );
	auto *sequence = new QComboBox;
	sequence->setMaxVisibleItems( 30 );
	int current = byName ? -1 : keyInt( "sequence" );
	for ( std::size_t i = 0; i < sequences.size(); ++i ) {
		sequence->addItem( sequences[i].c_str() );
		if ( byName && string_equal_nocase( sequences[i].c_str(), entity->getKeyValue( "DefaultAnim" ) ) )
			current = int( i );
	}
	if ( current < 0 )
		current = model->currentSequence(); // no key: the one the model shows by default
	sequence->setCurrentIndex( current < int( sequences.size() ) ? current : -1 );
	sequence->setEnabled( !sequences.empty() );
	form->addRow( byName ? "Default animation" : "Sequence", sequence );
	QObject::connect( sequence, &QComboBox::currentIndexChanged, [&]( int index ){
		if ( index >= 0 )
			Entity_setKeyValueUndoable( byName ? "DefaultAnim" : "sequence", byName ? sequences[index].c_str() : std::to_string( index ).c_str() );
	} );

	// the sequence's frames: the slider poses the preview (and the 3D view) on one, Play steps through them
	auto *frameRow = new QHBoxLayout;
	auto *frameSlider = new QSlider( Qt::Horizontal );
	auto *frameLabel = new QLabel;
	auto *play = new QPushButton( "Play" );
	play->setCheckable( true );
	frameLabel->setMinimumWidth( 150 );
	frameRow->addWidget( frameSlider, 1 );
	frameRow->addWidget( frameLabel );
	frameRow->addWidget( play );
	form->addRow( "Frame", frameRow );
	const auto showFrame = [=]( int frame ){
		const int index = sequence->currentIndex();
		const int frames = index >= 0 ? model->sequenceFrames( index ) : 1;
		const float duration = index >= 0 ? model->sequenceDuration( index ) : 0;
		const float fps = duration > 0 ? frames / duration : 0;
		frameLabel->setText( QString( "%1 / %2  (%3 fps)" ).arg( frame ).arg( frames - 1 ).arg( fps, 0, 'f', 0 ) );
		if ( index >= 0 && fps > 0 ) {
			model->setPreviewPose( index, frame / fps );
			SceneChangeNotify();
		}
	};
	const auto sequenceFrames = [=]{
		const int index = sequence->currentIndex();
		frameSlider->setRange( 0, ( index >= 0 ? model->sequenceFrames( index ) : 1 ) - 1 );
		frameSlider->setValue( 0 );
		showFrame( 0 );
	};
	sequenceFrames();
	QObject::connect( sequence, &QComboBox::currentIndexChanged, sequenceFrames );
	QObject::connect( frameSlider, &QSlider::valueChanged, showFrame );
	auto *player = new QTimer( &dialog );
	QObject::connect( player, &QTimer::timeout, [=]{
		frameSlider->setValue( frameSlider->value() < frameSlider->maximum() ? frameSlider->value() + 1 : 0 );
	} );
	QObject::connect( play, &QPushButton::toggled, [=]( bool on ){
		const int index = sequence->currentIndex();
		const float duration = index >= 0 ? model->sequenceDuration( index ) : 0;
		const int frames = index >= 0 ? model->sequenceFrames( index ) : 1;
		if ( on && duration > 0 )
			player->start( std::max( 10, int( 1000 * duration / frames ) ) );
		else
			player->stop();
		play->setText( player->isActive() ? "Stop" : "Play" );
	} );

	auto *animate = new QCheckBox( "Animate models in the 3D view" );
	animate->setChecked( g_animateModels );
	form->addRow( animate );
	QObject::connect( animate, &QCheckBox::toggled, []( bool on ){
		if ( on != g_animateModels )
			GlobalToggles_find( "AnimateModels" ).m_command.m_callback();
	} );

	// "body" = sum of each group's choice * the product of the earlier groups' counts
	const auto groups = model->bodyGroups();
	const char *bodyKey = has( "SetBodyGroup" ) && !has( "body" ) ? "SetBodyGroup" : "body";
	const int body = keyInt( bodyKey );
	std::vector<QComboBox*> choices;
	for ( int g = 0, base = 1; g < int( groups.size() ); base *= std::max( groups[g].second, 1 ), ++g ) {
		auto *choice = choices.emplace_back( new QComboBox );
		for ( int i = 0; i < groups[g].second; ++i )
			choice->addItem( QString::number( i ) );
		choice->setCurrentIndex( body / base % std::max( groups[g].second, 1 ) );
		choice->setEnabled( groups[g].second > 1 );
		form->addRow( StringStream( "Body: ", groups[g].first.c_str() ).c_str(), choice );
	}
	for ( auto *choice : choices )
		QObject::connect( choice, &QComboBox::currentIndexChanged, [&](){
			int value = 0;
			for ( int g = 0, base = 1; g < int( groups.size() ); base *= std::max( groups[g].second, 1 ), ++g )
				value += choices[g]->currentIndex() * base;
			Entity_setKeyValueUndoable( bodyKey, std::to_string( value ).c_str() );
		} );

	// attachments: the clicked one's axes (x red, y green, z blue) show on the model; the collision model in orange
	auto *attachments = new QListWidget;
	for ( const auto& name : model->attachments() )
		attachments->addItem( name.c_str() );
	attachments->setMaximumHeight( 110 );
	attachments->setEnabled( attachments->count() != 0 );
	form->addRow( QString( "Attachments (%1)" ).arg( attachments->count() ), attachments );
	auto *collision = new QCheckBox( "Show collision model" );
	collision->setEnabled( model->hasCollision() );
	if ( !model->hasCollision() )
		collision->setText( "Show collision model (no .phy)" );
	form->addRow( collision );
	const auto helpers = [=]{
		model->setPreviewHelpers( attachments->currentRow(), collision->isChecked() );
		SceneChangeNotify();
	};
	QObject::connect( attachments, &QListWidget::currentRowChanged, helpers );
	QObject::connect( collision, &QCheckBox::toggled, helpers );

	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Close );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
	form->addRow( buttons );
	dialog.exec();
	player->stop();
	model->setPreviewHelpers( -1, false );
	model->setPreviewPose( -1, 0 ); // back to the entity's pose
	SceneChangeNotify();
}

// env_fog_controller's keys, applied as changed; the 3D view shows the fog while the controller is selected
void Entity_fogSettings(){
	Entity* entity = GlobalSelectionSystem().countSelected() != 0 ? Node_getEntity( GlobalSelectionSystem().ultimateSelected().path().top() ) : nullptr;
	if ( entity == nullptr || !string_equal( entity->getClassName(), "env_fog_controller" ) ) {
		globalWarningStream() << "Fog Settings: select an env_fog_controller\n";
		return;
	}
	const auto keyFloat = [&]( const char* key, float fallback ){ float value = fallback; string_parse_float( entity->getKeyValue( key ), value ); return value; };

	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( "Fog Settings" );
	auto *form = new QFormLayout( &dialog );

	auto *enable = new QCheckBox( "Fog enabled" );
	enable->setChecked( keyFloat( "fogenable", 0 ) != 0 );
	form->addRow( enable );
	QObject::connect( enable, &QCheckBox::toggled, []( bool on ){ Entity_setKeyValueUndoable( "fogenable", on ? "1" : "0" ); } );

	Vector3 rgb( 255, 255, 255 );
	string_parse_vector3( entity->getKeyValue( "fogcolor" ), rgb );
	QColor colour{ int( rgb[0] ), int( rgb[1] ), int( rgb[2] ) };
	auto *colourButton = new QPushButton;
	form->addRow( "Color", colourButton );

	const auto spin = [&]( const char* label, const char* key, float fallback, double max, double step ){
		auto *box = new QDoubleSpinBox;
		box->setRange( key == std::string( "fogmaxdensity" ) ? 0 : -1, max );
		box->setSingleStep( step );
		box->setDecimals( step < 1 ? 2 : 0 );
		box->setValue( keyFloat( key, fallback ) );
		form->addRow( label, box );
		return box;
	};
	auto *start = spin( "Start distance", "fogstart", 500, 1e6, 16 );
	auto *end = spin( "End distance", "fogend", 2000, 1e6, 16 );
	auto *density = spin( "Max density", "fogmaxdensity", 1, 1, 0.05 );

	// how thick the fog gets with distance: clear on the left, fogmaxdensity at fogend
	auto *ramp = new QLabel;
	ramp->setMinimumSize( 300, 40 );
	form->addRow( "Preview", ramp );
	const auto drawRamp = [=]{
		QPixmap pixmap( 300, 40 );
		pixmap.fill( QColor( 90, 90, 90 ) );
		QPainter painter( &pixmap );
		const double far = std::max( end->value() * 1.25, 1.0 );
		QLinearGradient gradient( 0, 0, 300, 0 );
		QColor clear = colour, full = colour;
		clear.setAlphaF( 0 );
		full.setAlphaF( std::clamp( density->value(), 0.0, 1.0 ) );
		gradient.setColorAt( 0, clear );
		gradient.setColorAt( std::clamp( start->value() / far, 0.0, 1.0 ), clear );
		gradient.setColorAt( std::clamp( end->value() / far, 0.0, 1.0 ), full );
		gradient.setColorAt( 1, full );
		painter.fillRect( pixmap.rect(), gradient );
		painter.setPen( Qt::white );
		painter.drawText( pixmap.rect().adjusted( 4, 0, -4, 0 ), Qt::AlignVCenter | Qt::AlignLeft, "0" );
		painter.drawText( pixmap.rect().adjusted( 4, 0, -4, 0 ), Qt::AlignVCenter | Qt::AlignRight, QString::number( int( far ) ) );
		ramp->setPixmap( pixmap );
		colourButton->setStyleSheet( QString( "background-color: %1" ).arg( colour.name() ) );
	};
	drawRamp();

	QObject::connect( colourButton, &QPushButton::clicked, [&](){
		const QColor picked = QColorDialog::getColor( colour, &dialog, "Fog Color" );
		if ( !picked.isValid() )
			return;
		colour = picked;
		Entity_setKeyValueUndoable( "fogcolor", StringStream<32>( colour.red(), ' ', colour.green(), ' ', colour.blue() ) );
		drawRamp();
	} );
	for ( auto [ box, key ] : { std::pair{ start, "fogstart" }, std::pair{ end, "fogend" }, std::pair{ density, "fogmaxdensity" } } )
		QObject::connect( box, &QDoubleSpinBox::valueChanged, [&, key]( double value ){
			Entity_setKeyValueUndoable( key, StringStream<32>( value ) );
			drawRamp();
		} );

	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Close );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
	form->addRow( buttons );
	dialog.exec();
}

inline bool game_has_killConnect(){
	return g_pGameDescription->mGameType == "nexuiz"
	    || g_pGameDescription->mGameType == "xonotic"
	    || g_pGameDescription->mGameType == "q1";
}

void Entity_constructMenu( QMenu* menu ){
	create_menu_item_with_mnemonic( menu, "&Connect Entities", "EntitiesConnect" );
	if ( game_has_killConnect() ) {
		create_menu_item_with_mnemonic( menu, "&KillConnect Entities", "EntitiesKillConnect" );
	}
	create_menu_item_with_mnemonic( menu, "&Move Primitives to Entity", "EntityMovePrimitivesToLast" );
	create_menu_item_with_mnemonic( menu, "&Select Color...", "EntityColorSet" );
	create_menu_item_with_mnemonic( menu, "&Normalize Color", "EntityColorNormalize" );
	create_menu_item_with_mnemonic( menu, "&Response Context...", "EntityResponseContext" );
	void Physics_constructMenu( QMenu* menu );
	Physics_constructMenu( menu );
	menu->addSeparator();
	create_menu_item_with_mnemonic( menu, "Reload Entity Definitions", "EntityReloadDefinitions" );
}

// toolbar Decal / Overlay / Entity: while on, a left click in the 3D view puts one on the brush under the cursor:
// a decal or overlay with the texture browser's material (info_overlay then fits itself to that face), or an entity
// of the class chosen in the entity inspector (else the class last created), resting on the surface
// stays on until its button (or Shift+E for entities) is pressed again, or Escape
// Rope / Path: each click adds the next link of a chain, named <classname>_<n> and linked from the one before it:
// a move_rope then keyframe_ropes (NextKey), or path_corners (target); a new chain starts when the tool is turned on
static const char g_placeEntityClass[] = "*entity", g_placeRopeClass[] = "*rope", g_placePathClass[] = "*path";
static const char* g_placeClass = nullptr;
static bool g_placeDecal = false, g_placeOverlay = false, g_placeEntity = false, g_placeRope = false, g_placePath = false;
static ToggleItem g_placeDecal_item{ BoolExportCaller( g_placeDecal ) };
static ToggleItem g_placeOverlay_item{ BoolExportCaller( g_placeOverlay ) };
static ToggleItem g_placeEntity_item{ BoolExportCaller( g_placeEntity ) };
static ToggleItem g_placeRope_item{ BoolExportCaller( g_placeRope ) };
static ToggleItem g_placePath_item{ BoolExportCaller( g_placePath ) };
static std::string g_chainLast; // targetname of the chain's last link

static void EntityPlace_set( const char* classname ){
	g_placeClass = g_placeClass == classname ? nullptr : classname;
	g_placeDecal = g_placeClass != nullptr && string_equal( g_placeClass, "infodecal" );
	g_placeOverlay = g_placeClass != nullptr && string_equal( g_placeClass, "info_overlay" );
	g_placeEntity = g_placeClass == g_placeEntityClass;
	g_placeRope = g_placeClass == g_placeRopeClass;
	g_placePath = g_placeClass == g_placePathClass;
	g_chainLast.clear();
	g_placeDecal_item.update();
	g_placeOverlay_item.update();
	g_placeEntity_item.update();
	g_placeRope_item.update();
	g_placePath_item.update();
}

bool EntityPlace_active(){
	return g_placeClass != nullptr;
}

bool EntityPlace_cancel(){
	if ( g_placeClass == nullptr )
		return false;
	EntityPlace_set( g_placeClass );
	return true;
}

#include "entityinspector.h"
static void EntityPlace_entity( const Vector3& hit, const Plane3& plane ){
	EntityClass* eclass = EntityInspector_chosenClass();
	if ( eclass == nullptr || !eclass->fixedsize ) {
		if ( !g_lastEntityClass.empty() ) {
			EntityClass* last = GlobalEntityClassManager().findOrInsert( g_lastEntityClass.c_str(), true );
			if ( last->fixedsize )
				eclass = last;
		}
	}
	if ( eclass == nullptr || !eclass->fixedsize ) {
		globalWarningStream() << "Place Entity: choose a point entity class in the entity inspector's class list\n";
		return;
	}
	// rests on the surface: models stand on their origin, others on their box
	Vector3 origin = hit;
	if ( eclass->m_modelpath.empty() && !eclass->miscmodel_is ) {
		float lowest = 0;
		for ( int k = 0; k < 8; ++k ) {
			const Vector3 corner( ( k & 1 ) ? eclass->maxs.x() : eclass->mins.x(),
			                      ( k & 2 ) ? eclass->maxs.y() : eclass->mins.y(),
			                      ( k & 4 ) ? eclass->maxs.z() : eclass->mins.z() );
			lowest = std::min( lowest, float( vector3_dot( corner, plane.normal() ) ) );
		}
		origin = hit - plane.normal() * lowest;
	}
	UndoableCommand undo( StringStream<64>( "entityPlace -class ", eclass->name() ) );
	GlobalSelectionSystem().setSelectedAll( false );
	Entity_createFromSelection( eclass->name(), origin );
}

std::optional<Vector3> Scene_pickModel( const View& view, float x, float y, int width, int height ); // selection.cpp

// the chain tools' next link at hit: a rope end on the surface, a path_corner resting on it
static void EntityPlace_chain( const Vector3& hit, const Plane3& plane ){
	Entity* last = nullptr; // gone (undone): a new chain
	if ( !g_chainLast.empty() )
		Scene_forEachEntity( [&]( scene::Instance& instance ){
			if ( Entity* entity = Node_getEntity( instance.path().top() ); entity != nullptr && string_equal_nocase( entity->getKeyValue( "targetname" ), g_chainLast.c_str() ) )
				last = entity;
		} );
	const bool rope = g_placeClass == g_placeRopeClass;
	const char* classname = !rope ? "path_corner" : last != nullptr ? "keyframe_rope" : "move_rope";
	Vector3 origin = hit;
	if ( !rope ) {
		const EntityClass* eclass = GlobalEntityClassManager().findOrInsert( classname, true );
		float lowest = 0;
		for ( int k = 0; k < 8; ++k )
			lowest = std::min( lowest, float( vector3_dot( Vector3( ( k & 1 ) ? eclass->maxs.x() : eclass->mins.x(),
			                                                        ( k & 2 ) ? eclass->maxs.y() : eclass->mins.y(),
			                                                        ( k & 4 ) ? eclass->maxs.z() : eclass->mins.z() ), plane.normal() ) ) );
		origin = hit - plane.normal() * lowest;
	}
	std::set<std::string> used;
	Scene_forEachEntity( [&]( scene::Instance& instance ){
		if ( const Entity* entity = Node_getEntity( instance.path().top() ) )
			used.insert( QString( entity->getKeyValue( "targetname" ) ).toLower().toStdString() );
	} );
	int n = 1;
	while ( used.contains( std::string( classname ) + "_" + std::to_string( n ) ) )
		++n;
	const std::string name = std::string( classname ) + "_" + std::to_string( n );
	UndoableCommand undo( StringStream<64>( "entityPlace -class ", classname ) );
	GlobalSelectionSystem().setSelectedAll( false );
	Entity_createFromSelection( classname, origin );
	Scene_EntitySetKeyValue_Selected( "targetname", name.c_str() );
	if ( last != nullptr )
		last->setKeyValue( rope ? "NextKey" : "target", name.c_str() );
	g_chainLast = name;
}

// the nearest brush or model point under a 3D view click
std::optional<Vector3> Camera_surfacePoint( const View& view, int width, int height, float x, float y ){
	Vector3 origin, dir, hit;
	Plane3 plane;
	if ( !Camera_ray( view, width, height, x, y, origin, dir ) )
		return {};
	const bool onBrush = Scene_raycastBrushes( origin, dir, hit, plane, nullptr );
	if ( const auto model = Scene_pickModel( view, x, y, width, height ); model && ( !onBrush || vector3_length( *model - origin ) < vector3_length( hit - origin ) ) )
		return *model;
	if ( onBrush )
		return hit;
	return {};
}

void EntityPlace_click( const View& view, int width, int height, float x, float y ){
	Vector3 origin, dir, hit;
	Plane3 plane;
	const char* tool = g_placeClass == g_placeEntityClass ? "Place Entity" : g_placeClass == g_placeRopeClass ? "Rope Track" : g_placeClass == g_placePathClass ? "Path Track" : g_placeClass;
	if ( !Camera_ray( view, width, height, x, y, origin, dir ) )
		return;
	Face* face = nullptr;
	const bool onSurface = Scene_raycastBrushes( origin, dir, hit, plane, &face );
	if ( g_placeClass == g_placeEntityClass ) { // entities may also stand on models, on the hit triangle
		if ( !onSurface ) {
			globalWarningStream() << tool << ": nothing under the cursor\n";
			return;
		}
		EntityPlace_entity( hit, plane );
		return;
	}
	if ( g_placeClass == g_placeRopeClass || g_placeClass == g_placePathClass ) {
		if ( !onSurface ) {
			globalWarningStream() << tool << ": nothing under the cursor\n";
			return;
		}
		EntityPlace_chain( hit, plane );
		return;
	}
	if ( face == nullptr ) { // decals and overlays only stick to brushes; a model in front blocks them, as in Hammer
		globalWarningStream() << tool << ( onSurface ? ": a model is under the cursor\n" : ": no brush under the cursor\n" );
		return;
	}
	const char* selected = TextureBrowser_GetSelectedShader();
	const char* shader = string_equal_prefix_nocase( selected, "materials/" ) ? selected + 10 : selected;
	if ( string_empty( shader ) ) {
		globalWarningStream() << g_placeClass << ": select a material in the texture browser first\n";
		return;
	}
	UndoableCommand undo( StringStream<64>( "entityPlace -class ", g_placeClass ) );
	GlobalSelectionSystem().setSelectedAll( false );
	Entity_createFromSelection( g_placeClass, hit );
	Scene_EntitySetKeyValue_Selected( string_equal( g_placeClass, "infodecal" ) ? "texture" : "material", shader );
	if ( string_equal( g_placeClass, "info_overlay" ) ) { // Hammer's Handles_Init: a quarter of the texture's size
		IShader* material = GlobalShaderSystem().getShaderForName( selected );
		const qtexture_t* texture = material->getTexture();
		const float w = std::max( 1, int( texture->width ) ) / 8.f, h = std::max( 1, int( texture->height ) ) / 8.f;
		material->DecRef();
		Scene_EntitySetKeyValue_Selected( "uv0", StringStream<64>( -w, ' ', -h, " 0" ) );
		Scene_EntitySetKeyValue_Selected( "uv1", StringStream<64>( -w, ' ', h, " 0" ) );
		Scene_EntitySetKeyValue_Selected( "uv2", StringStream<64>( w, ' ', h, " 0" ) );
		Scene_EntitySetKeyValue_Selected( "uv3", StringStream<64>( w, ' ', -h, " 0" ) );
	}
}

void Entity_constructToolbar( QToolBar* toolbar ){
	toolbar_append_toggle_button( toolbar, "Place Decal (click a surface in the 3D view)", "place_decal.png", "PlaceDecal" );
	toolbar_append_toggle_button( toolbar, "Place Overlay (click a surface in the 3D view)", "place_overlay.png", "PlaceOverlay" );
	toolbar_append_toggle_button( toolbar, "Place Entity (Shift+E; click a surface in the 3D view, class from the entity inspector)", "place_entity.png", "PlaceEntity" );
	toolbar_append_toggle_button( toolbar, "Rope Track (click surfaces in the 3D view: a move_rope, then keyframe_ropes linked by NextKey; Escape ends)", "place_rope.png", "PlaceRope" );
	toolbar_append_toggle_button( toolbar, "Path Track (click surfaces in the 3D view: path_corners linked by target; Escape ends)", "place_path.png", "PlacePath" );
	toolbar_append_button( toolbar, "Drop to Floor", "drop_floor.png", "DropToFloor" );
	toolbar_append_separator( toolbar );
	toolbar_append_button( toolbar, "Paint Trigger: the selected brushes get the trigger material (Preferences > Brush)", "paint_trigger.png", "PaintTrigger" );
	toolbar_append_button( toolbar, "Paint Nodraw: the selected brushes get the nodraw material (Preferences > Brush)", "paint_nodraw.png", "PaintNodraw" );
}

void Entity_registerShortcuts(){
	command_connect_accelerator( "EntityMovePrimitivesToFirst" );
	command_connect_accelerator( "EntityUngroup" );
	command_connect_accelerator( "EntityUngroupPrimitives" );
}



#include "preferencesystem.h"
#include "stringio.h"

void Entity_Construct(){
	GlobalEntityCreator().setClassFilter( CustomFilters_matchClass );
	GlobalCommands_insert( "EntityColorSet", makeCallbackF( Entity_setColour ), QKeySequence( "K" ) );
	GlobalCommands_insert( "EntityColorNormalize", makeCallbackF( Entity_normalizeColor ) );
	GlobalToggles_insert( "PlaceDecal", makeCallbackF( +[]{ EntityPlace_set( "infodecal" ); } ), ToggleItem::AddCallbackCaller( g_placeDecal_item ) );
	GlobalToggles_insert( "PlaceOverlay", makeCallbackF( +[]{ EntityPlace_set( "info_overlay" ); } ), ToggleItem::AddCallbackCaller( g_placeOverlay_item ) );
	GlobalToggles_insert( "PlaceEntity", makeCallbackF( +[]{ EntityPlace_set( g_placeEntityClass ); } ), ToggleItem::AddCallbackCaller( g_placeEntity_item ), QKeySequence( "Shift+E" ) );
	GlobalToggles_insert( "PlaceRope", makeCallbackF( +[]{ EntityPlace_set( g_placeRopeClass ); } ), ToggleItem::AddCallbackCaller( g_placeRope_item ) );
	GlobalToggles_insert( "PlacePath", makeCallbackF( +[]{ EntityPlace_set( g_placePathClass ); } ), ToggleItem::AddCallbackCaller( g_placePath_item ) );
	GlobalCommands_insert( "EntitiesConnect", makeCallbackF( Entity_connectSelected ), QKeySequence( "Ctrl+K" ) );
	if ( game_has_killConnect() )
		GlobalCommands_insert( "EntitiesKillConnect", makeCallbackF( Entity_killconnectSelected ), QKeySequence( "Shift+K" ) );
	GlobalCommands_insert( "EntityMovePrimitivesToLast", makeCallbackF( Entity_moveSelectedPrimitivesToLast ), QKeySequence( "Ctrl+M" ) );
	GlobalCommands_insert( "EntityMovePrimitivesToFirst", makeCallbackF( Entity_moveSelectedPrimitivesToFirst ) );
	GlobalCommands_insert( "EntityUngroup", makeCallbackF( Entity_ungroup ), QKeySequence( "Alt+U" ) );
	GlobalCommands_insert( "EntityUngroupPrimitives", makeCallbackF( Entity_ungroupSelectedPrimitives ) );
	GlobalCommands_insert( "EntityReloadDefinitions", makeCallbackF( Entity_reloadDefinitions ) );
	GlobalCommands_insert( "EntityModelProperties", makeCallbackF( Entity_modelProperties ) );
	void Physics_registerCommands();
	Physics_registerCommands();
	GlobalCommands_insert( "EntityResponseContext", makeCallbackF( +[](){
		// the selected entity's ResponseContext in the dialog; OK sets it on every selected entity
		std::string current, result;
		if ( GlobalSelectionSystem().countSelected() != 0 )
			if ( Entity* entity = Node_getEntity( GlobalSelectionSystem().ultimateSelected().path().top() ) )
				current = entity->getKeyValue( "ResponseContext" );
		if ( !ResponseContext_dialog( current.c_str(), result ) )
			return;
		if ( GlobalSelectionSystem().countSelected() == 0 ) {
			globalOutputStream() << "Response Context: " << result.c_str() << " (no entity selected to set it on)\n";
			return;
		}
		UndoableCommand undo( "entitySetResponseContext" );
		Scene_EntitySetKeyValue_Selected( "ResponseContext", result.c_str() );
	} ) );
	GlobalCommands_insert( "EntityFogSettings", makeCallbackF( Entity_fogSettings ) );
	void ParticleBrowser_dialog();
	GlobalCommands_insert( "ParticleBrowser", makeCallbackF( ParticleBrowser_dialog ) );
	void SoundBrowser_dialog();
	GlobalCommands_insert( "SoundBrowser", makeCallbackF( SoundBrowser_dialog ) );
	void CharacterManifest_dialog();
	void ChoreoScene_dialog();
	GlobalCommands_insert( "CharacterManifest", makeCallbackF( CharacterManifest_dialog ) );
	GlobalCommands_insert( "ChoreoScene", makeCallbackF( ChoreoScene_dialog ) );

	GlobalToggles_insert( "ShowLightRadiuses", makeCallbackF( ToggleShowLightRadii ), ToggleItem::AddCallbackCaller( g_show_lightradii_item ) );

	GlobalPreferenceSystem().registerPreference( "EntitySelectedColor", Vector3ImportStringCaller( g_entity_globals.color_entity ), Vector3ExportStringCaller( g_entity_globals.color_entity ) );
	GlobalPreferenceSystem().registerPreference( "LastLightIntensity", IntImportStringCaller( g_iLastLightIntensity ), IntExportStringCaller( g_iLastLightIntensity ) );

	Entity_registerPreferencesPage();
}

void Entity_Destroy(){
}
