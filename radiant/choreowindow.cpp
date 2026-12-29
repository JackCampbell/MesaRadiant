// Black Mesa characters and choreography:
// - Character Manifest: picks a scripts/character_manifest.txt block for the selected NPC (its targetname) or ragdoll
//   (its MimicName), applied live so the 3D view and the preview show it; Cancel puts the old value back
// - Choreo Scene: the game's scenes/*.vcd with their events, previewed on the map's actors (the selected
//   logic_choreographed_scene's !target1..8, or actors named in the scene): sequences played on their models,
//   speak lines through the Sound Browser's player; a button writes the scene into SceneFile

#include "iselection.h"
#include "iscenegraph.h"
#include "ientity.h"
#include "ieclass.h"
#include "imodel.h"
#include "iundo.h"
#include "scenelib.h"
#include "instancelib.h"
#include "entitylib.h"
#include "string/string.h"
#include "stream/stringstream.h"
#include "generic/callback.h"
#include "charactermanifest.h"
#include "mainframe.h"
#include "camwindow.h"
#include "ishaders.h"
#include "itextures.h"
#include "texturelib.h"
#include "igl.h"
#include "gtkutil/glwidget.h"
#include "gtkutil/fbo.h"
#include <QOpenGLWidget>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <QDialog>
#include <QDialogButtonBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QTreeWidget>
#include <QHeaderView>
#include <QPushButton>
#include <QLabel>
#include <QSlider>
#include <QTimer>
#include <QElapsedTimer>
#include <QCheckBox>
#include <QMouseEvent>
#include <QScrollBar>
#include <QPixmap>
#include <QImage>
#include <QProcess>
#include <QFile>
#include <QSplitter>
#include <QToolButton>
#include <QCompleter>
#include <QGridLayout>
#include <QScrollArea>
#include <QComboBox>
#include <QTableWidget>
#include <QTabWidget>
#include <QDoubleSpinBox>
#include <QStackedWidget>
#include <QInputDialog>
#include "eclasslib.h"
#include "preferences.h"
#include <filesystem>
#include <QRegularExpression>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QFormLayout>
#include <QPainter>
#include <QMenu>
#include <QToolTip>
#include <QWheelEvent>
#include <QKeyEvent>
#include <functional>
#include <numeric>
#include <cstring>
#include <functional>
#include <span>
#include <sourcepp/compression/LZMA.h>
#include "imagelib.h"
#include "kvtext.h"

QWidget* ModelPreview_create( const scene::Path& path );
QWidget* ModelPreview_create( std::function<scene::Path()> pathNow ); // particlewindow.cpp
bool Sound_play( QProcess& player, QString& temp, const std::string& path, const QString& voice = QString(), float volume = 1, float pitch = 1,
                 const Vector3* at = nullptr, float soundlevel = 75 );
std::map<std::string, std::string> SoundScripts_load();

namespace
{
Entity* selectedEntity( scene::Path* path = nullptr ){
	if ( GlobalSelectionSystem().countSelected() == 0 )
		return nullptr;
	scene::Instance& instance = GlobalSelectionSystem().ultimateSelected();
	if ( path != nullptr )
		*path = instance.path();
	return Node_getEntity( instance.path().top() );
}

void setKeyUndoable( Entity& entity, const char* key, const char* value ){
	UndoableCommand undo( StringStream( "entitySetKeyValue -key ", Quoted( key ), " -value ", Quoted( value ) ) );
	entity.setKeyValue( key, value );
}

// the map's entity of that targetname (case as the game: ignored)
scene::Instance* findByTargetname( const char* name ){
	class Walker : public scene::Graph::Walker
	{
		const char* m_name;
		scene::Instance*& m_found;
	public:
		Walker( const char* name, scene::Instance*& found ) : m_name( name ), m_found( found ){
		}
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( m_found != nullptr )
				return false;
			if ( path.size() == 2 )
				if ( Entity* entity = Node_getEntity( path.top() ) )
					if ( string_equal_nocase( entity->getKeyValue( "targetname" ), m_name ) )
						m_found = &instance;
			return path.size() < 2;
		}
	};
	scene::Instance* found = nullptr;
	if ( !string_empty( name ) )
		GlobalSceneGraph().traverse( Walker( name, found ) );
	return found;
}

ModelAnimated* modelUnder( const scene::Path& path ){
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
	GlobalSceneGraph().traverse_subgraph( Walker( model ), path );
	return model;
}

// how many keys (targets, parents, outputs) name it: what a rename leaves behind
int referencesTo( const char* name ){
	class Walker : public scene::Graph::Walker
	{
		const char* m_name;
		int& m_count;
	public:
		Walker( const char* name, int& count ) : m_name( name ), m_count( count ){
		}
		bool pre( const scene::Path& path, scene::Instance& instance ) const override {
			if ( path.size() == 2 )
				if ( Entity* entity = Node_getEntity( path.top() ) ) {
					class Visitor : public Entity::Visitor
					{
						const char* m_name;
						int& m_count;
					public:
						Visitor( const char* name, int& count ) : m_name( name ), m_count( count ){
						}
						void visit( const char* key, const char* value ) override {
							const std::size_t length = strlen( m_name );
							if ( !string_equal_nocase( key, "targetname" ) && string_equal_nocase_n( value, m_name, length )
							  && ( value[length] == '\0' || value[length] == ',' || value[length] == '\x1b' ) )
								++m_count;
						}
					} visitor( m_name, m_count );
					entity->forEachKeyValue( visitor );
				}
			return path.size() < 2;
		}
	};
	int count = 0;
	if ( !string_empty( name ) )
		GlobalSceneGraph().traverse( Walker( name, count ) );
	return count;
}

QString characterLabel( const ManifestCharacter& character ){
	QString label = character.name.c_str();
	if ( character.variant != 0 )
		label += QString( "  #%1" ).arg( character.variant );
	if ( !character.model.empty() )
		label += QString( "  —  " ) + character.model.c_str();
	return label;
}

QString characterDetails( const ManifestCharacter& character ){
	const auto list = []( const std::vector<int>& values ){
		QStringList out;
		for ( int value : values )
			out << QString::number( value );
		return out.join( ", " );
	};
	QString text = QString( "<b>%1</b>" ).arg( character.name.c_str() );
	if ( character.variant != 0 )
		text += QString( " — random variant %1, weight %2" ).arg( character.variant ).arg( character.weight );
	text += QString( "<br>Model: %1" ).arg( character.model.empty() ? "(the class's)" : character.model.c_str() );
	if ( !character.skins.empty() )
		text += QString( "<br>Skin: %1" ).arg( list( character.skins ) );
	for ( const auto& [ group, choices ] : character.bodygroups )
		text += QString( "<br>Body %1: %2" ).arg( group.c_str(), list( choices ) );
	for ( const std::string& prop : character.bonemerge )
		text += QString( "<br>Bone merge: %1" ).arg( prop.c_str() );
	if ( !character.flex.empty() )
		text += QString( "<br>Face: %1 flex settings" ).arg( character.flex.size() );
	text += "<br><i>Lists are the game's random picks; the editor shows the first.</i>";
	return text;
}
}

QWidget* ModelPathPreview_create( std::function<std::string()> path ); // particlewindow.cpp
enum class Preview;
void ListPicker_dialog( const char* title, const char* key, const char* current, const QStringList& items, Preview preview, std::string& picked );
namespace { const QStringList& gameFiles( const char* folder, const char* extension ); }

// the manifest can be edited here: characters changed, added (New, Duplicate), deleted; the map shows the edits while the
// dialog is open, Save writes them to the game's scripts/character_manifest.txt (over the packed one)
ModelAnimated* ModelPreview_animated( const char* path ); // modelwindow.cpp
void Preview_setHead( QWidget* preview, bool head ); // particlewindow.cpp
void CharacterManifest_dialog(){
	std::vector<ManifestCharacter> manifest = CharacterManifest(); // the working copy
	scene::Path path;
	Entity* entity = selectedEntity( &path );
	// NPCs are matched by targetname, ragdolls name it in MimicName
	const char* key = nullptr;
	if ( entity != nullptr && string_equal_prefix_nocase( entity->getClassName(), "npc_" ) )
		key = "targetname";
	else if ( entity != nullptr && EntityClass_findAttribute( const_cast<EntityClass&>( entity->getEntityClass() ), "MimicName" ) != nullptr )
		key = "MimicName";
	const CopiedString original( key != nullptr ? entity->getKeyValue( key ) : "" );
	const int references = key != nullptr && string_equal( key, "targetname" ) ? referencesTo( original.c_str() ) : 0;
	const std::string manifestFile = std::string( EnginePath_get() ) + gamename_get() + "/scripts/character_manifest.txt";

	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint | Qt::WindowMaximizeButtonHint );
	dialog.setWindowTitle( "Character Manifest" );
	dialog.resize( 1100, 720 );
	auto *vbox = new QVBoxLayout( &dialog );
	auto *splitter = new QSplitter;
	vbox->addWidget( splitter, 1 );
	auto *left = new QWidget;
	auto *leftBox = new QVBoxLayout( left );
	leftBox->setContentsMargins( 0, 0, 0, 0 );
	auto *filter = new QLineEdit;
	filter->setPlaceholderText( "Filter" );
	filter->setClearButtonEnabled( true );
	auto *list = new QListWidget;
	leftBox->addWidget( filter );
	leftBox->addWidget( list, 1 );
	auto *listButtons = new QHBoxLayout;
	auto *addButton = new QPushButton( "New" ), *duplicateButton = new QPushButton( "Duplicate" ), *deleteButton = new QPushButton( "Delete" );
	listButtons->addWidget( addButton );
	listButtons->addWidget( duplicateButton );
	listButtons->addWidget( deleteButton );
	leftBox->addLayout( listButtons );
	splitter->addWidget( left );
	auto *right = new QWidget;
	auto *rightBox = new QVBoxLayout( right );
	rightBox->setContentsMargins( 0, 0, 0, 0 );
	int row = -1;
	// the preview: the selected NPC as the map shows it (dressed), else the character's model
	QWidget* previewWidget;
	if ( entity != nullptr && modelUnder( path ) != nullptr )
		previewWidget = ModelPreview_create( path );
	else
		previewWidget = ModelPathPreview_create( [&]() -> std::string {
			if ( row < 0 || row >= int( manifest.size() ) )
				return {};
			if ( !manifest[row].model.empty() )
				return manifest[row].model;
			// a class's block without a model: the class's own (a name of a map's NPC has none to show)
			return string_equal_prefix_nocase( manifest[row].name.c_str(), "npc_" )
			     ? GlobalEntityClassManager().findOrInsert( manifest[row].name.c_str(), false )->modelpath() : "";
		} );
	auto *previewBox = new QWidget;
	auto *previewLayout = new QVBoxLayout( previewBox );
	previewLayout->setContentsMargins( 0, 0, 0, 0 );
	auto *faceView = new QCheckBox( "Face close-up" );
	faceView->setToolTip( "Look at the face from the front, to see the face (flex) values" );
	previewLayout->addWidget( previewWidget, 1 );
	previewLayout->addWidget( faceView );
	rightBox->addWidget( previewBox, 1 );
	QObject::connect( faceView, &QCheckBox::toggled, [previewWidget]( bool on ){ Preview_setHead( previewWidget, on ); } );
	// the fields come from the character's model: its skins, body groups and face controllers to tick and slide,
	// not to type; Raw has the block as text
	auto *form = new QFormLayout;
	auto *nameEdit = new QLineEdit, *modelEdit = new QLineEdit;
	nameEdit->setToolTip( "A classname (one of its random variants) or an NPC's targetname" );
	auto *weightSpin = new QDoubleSpinBox;
	weightSpin->setRange( 0, 1000 );
	weightSpin->setDecimals( 2 );
	weightSpin->setSingleStep( 0.5 );
	weightSpin->setToolTip( "A class variant's chance against the others (1: even)" );
	auto *modelRow = new QHBoxLayout;
	auto *modelPick = new QPushButton( "..." );
	modelPick->setFixedWidth( 32 );
	modelRow->addWidget( modelEdit, 1 );
	modelRow->addWidget( modelPick );
	auto *modelInfo = new QLabel;
	// skins and body group choices by name: ticked ones are the game's random picks, the clicked one shows in the preview
	auto *skinList = new QListWidget;
	skinList->setMinimumHeight( 80 );
	skinList->setToolTip( "Tick the skins the game picks from; click one to see it" );
	auto *bodyTree = new QTreeWidget;
	bodyTree->setHeaderHidden( true );
	bodyTree->setMinimumHeight( 80 );
	bodyTree->setToolTip( "Tick each group's choices the game picks from; click one to see it" );
	auto *mergeList = new QListWidget;
	mergeList->setMinimumHeight( 60 );
	auto *mergeRow = new QHBoxLayout;
	auto *mergeAdd = new QPushButton( "Add..." ), *mergeRemove = new QPushButton( "Remove" );
	mergeRow->addWidget( mergeList, 1 );
	auto *mergeButtons = new QVBoxLayout;
	mergeButtons->addWidget( mergeAdd );
	mergeButtons->addWidget( mergeRemove );
	mergeButtons->addStretch( 1 );
	mergeRow->addLayout( mergeButtons );
	auto *flexFilter = new QLineEdit;
	flexFilter->setPlaceholderText( "Filter face controllers" );
	flexFilter->setClearButtonEnabled( true );
	auto *flexTable = new QTableWidget( 0, 3 );
	flexTable->setHorizontalHeaderLabels( { "Face controller", "", "Value" } );
	flexTable->verticalHeader()->hide();
	flexTable->horizontalHeader()->setSectionResizeMode( 0, QHeaderView::ResizeToContents );
	flexTable->horizontalHeader()->setSectionResizeMode( 1, QHeaderView::Stretch );
	flexTable->horizontalHeader()->setSectionResizeMode( 2, QHeaderView::ResizeToContents );
	flexTable->setMinimumHeight( 160 );
	form->addRow( "Name", nameEdit );
	form->addRow( "Model", modelRow );
	form->addRow( "", modelInfo );
	form->addRow( "Weight", weightSpin );
	form->addRow( "Skins", skinList );
	form->addRow( "Body groups", bodyTree );
	form->addRow( "Bone merge", mergeRow );
	// the character's block as the manifest writes it, editable as text
	auto *tabs = new QTabWidget;
	auto *formPage = new QWidget;
	auto *formStack = new QVBoxLayout( formPage ); // the rows at their size, the room left below them
	formStack->addLayout( form, 1 );
	auto *formScroll = new QScrollArea;
	formScroll->setWidgetResizable( true );
	formScroll->setWidget( formPage );
	auto *rawEdit = new QPlainTextEdit;
	rawEdit->setFont( QFontDatabase::systemFont( QFontDatabase::FixedFont ) );
	auto *flexPage = new QWidget; // the face controllers: a filter over the table, the table filling the page
	auto *flexBox = new QVBoxLayout( flexPage );
	flexBox->addWidget( flexFilter );
	flexBox->addWidget( flexTable, 1 );
	tabs->addTab( formScroll, "Properties" );
	tabs->addTab( flexPage, "Flex" );
	tabs->addTab( rawEdit, "Raw" );
	for ( QWidget* grows : std::initializer_list<QWidget*>{ skinList, bodyTree, mergeList } )
		grows->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Expanding );
	auto *rightSplit = new QSplitter( Qt::Vertical ); // the preview over the fields, both given room
	rightSplit->addWidget( rightBox->takeAt( 0 )->widget() );
	rightSplit->addWidget( tabs );
	rightSplit->setStretchFactor( 1, 1 );
	rightSplit->setSizes( { 260, 460 } );
	rightBox->addWidget( rightSplit, 1 );
	splitter->addWidget( right );
	splitter->setStretchFactor( 1, 1 );
	splitter->setSizes( { 360, 740 } );

	QString note;
	if ( key == nullptr )
		note = "Select an NPC (matched by its targetname) or a ragdoll (MimicName) to dress it.";
	else if ( string_equal( key, "targetname" ) )
		note = QString( "Picking a character renames this NPC (targetname): the game dresses an NPC by its name. "
		                "Random class variants can't be picked for one NPC." )
		     + ( references != 0 ? QString( "<br><b>%1 key(s) name \"%2\" and won't follow a rename.</b>" ).arg( references ).arg( original.c_str() ) : QString() );
	else
		note = "Picking a character or a class sets this ragdoll's MimicName.";
	auto *noteLabel = new QLabel( note + " Edits show in the map at once; Save writes the manifest (its comments are not kept)." );
	noteLabel->setWordWrap( true );
	vbox->addWidget( noteLabel );
	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
	auto *saveButton = buttons->addButton( "Save Manifest", QDialogButtonBox::ActionRole );
	saveButton->setEnabled( false );
	vbox->addWidget( buttons );
	QObject::connect( buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );

	bool dirty = false;
	static int revision = 0;
	const int startRevision = revision;
	// the edits into the shared manifest; the selected entity named anew so its model and skin are read again
	const auto publish = [&]( bool edited ){
		g_pGameDescription->m_gameDescription["charactermanifest_text"] = edited ? CharacterManifest_write( manifest ).c_str() : "";
		g_pGameDescription->m_gameDescription["charactermanifest_rev"] = std::to_string( ++revision ).c_str();
		if ( key != nullptr ) {
			const CopiedString value( entity->getKeyValue( key ) );
			entity->setKeyValue( key, "" );
			entity->setKeyValue( key, value.c_str() );
		}
		SceneChangeNotify();
	};
	const auto pickable = [&]( const ManifestCharacter& character ){
		// an NPC takes a character's name; a ragdoll takes a character or a class (its first variant here)
		return key != nullptr && ( string_equal( key, "MimicName" ) || !string_equal_prefix_nocase( character.name.c_str(), "npc_" ) );
	};
	// the character's model: its own, else its class's (a classname block without one)
	const auto modelOf = [&]( const ManifestCharacter& c ) -> std::string {
		if ( !c.model.empty() )
			return c.model;
		return string_equal_prefix_nocase( c.name.c_str(), "npc_" ) ? GlobalEntityClassManager().findOrInsert( c.name.c_str(), false )->modelpath() : "";
	};
	bool loading = false;
	ModelAnimated* shown = nullptr; // the stand-in instance whose face shows the character's flex
	std::vector<std::pair<QString, QSlider*>> flexSliders;
	std::function<void()> readFields;
	// the preview's skin and body: each the clicked choice, else the first ticked, else 0
	const auto showLook = [&]{
		if ( shown == nullptr )
			return;
		const auto pick = []( QTreeWidgetItem* parent, QTreeWidgetItem* clicked ) -> int {
			if ( clicked != nullptr && clicked->parent() == parent )
				return parent->indexOfChild( clicked );
			for ( int i = 0; i < parent->childCount(); ++i )
				if ( parent->child( i )->checkState( 0 ) == Qt::Checked )
					return i;
			return 0;
		};
		int skin = skinList->currentRow();
		for ( int i = 0; skin < 0 && i < skinList->count(); ++i )
			if ( skinList->item( i )->checkState() == Qt::Checked )
				skin = i;
		int body = 0;
		const auto groups = shown->bodyGroups();
		for ( int g = 0, base = 1, t = 0; g < int( groups.size() ); base *= std::max( groups[g].second, 1 ), ++g )
			if ( groups[g].second > 1 && t < bodyTree->topLevelItemCount() )
				body += pick( bodyTree->topLevelItem( t++ ), bodyTree->currentItem() ) * base;
		shown->setPreviewLook( std::max( skin, 0 ), body );
	};
	// the face on the preview's model (a selected NPC shows it through the manifest itself)
	const auto showFace = [&]{
		if ( shown == nullptr )
			return;
		const auto controllers = shown->flexControllers();
		std::vector<float> values( controllers.size(), 0.f );
		for ( std::size_t i = 0; i < controllers.size(); ++i )
			for ( const auto& [ name, slider ] : flexSliders )
				if ( name.compare( controllers[i].c_str(), Qt::CaseInsensitive ) == 0 )
					values[i] = slider->value() / 100.f;
		shown->setPreviewPose( shown->currentSequence(), 0, values );
	};
	const auto showFields = [&]{
		const bool on = row >= 0 && row < int( manifest.size() );
		for ( QWidget* w : std::initializer_list<QWidget*>{ nameEdit, modelEdit, modelPick, weightSpin, skinList, bodyTree, mergeList, mergeAdd, mergeRemove, flexFilter, flexTable, duplicateButton, deleteButton } )
			w->setEnabled( on );
		loading = true;
		skinList->clear();
		bodyTree->clear();
		flexSliders.clear();
		flexTable->setRowCount( 0 );
		mergeList->clear();
		if ( shown != nullptr ) {
			shown->setPreviewPose( -1, 0 );
			shown->setPreviewLook( -1, -1 );
		}
		shown = nullptr;
		if ( !on ) {
			modelInfo->clear();
			loading = false;
			return;
		}
		const ManifestCharacter& c = manifest[row];
		nameEdit->setText( c.name.c_str() );
		modelEdit->setText( c.model.c_str() );
		weightSpin->setValue( c.weight );
		const std::string model = modelOf( c );
		ModelAnimated* info = model.empty() ? nullptr : ModelPreview_animated( model.c_str() );
		modelInfo->setText( info == nullptr ? "<i>No model to read the choices from: Raw edits them</i>"
		                                    : QString( "<i>%1: %2 skin(s), %3 body group(s), %4 face controller(s)</i>" ).arg( model.c_str() )
		                                      .arg( info->skinCount() ).arg( info->bodyGroups().size() ).arg( info->flexControllers().size() ) );
		const auto listed = []( const std::vector<int>& values, int v ){ return std::find( values.begin(), values.end(), v ) != values.end(); };
		// skins: the game picks one of the ticked
		const int skins = info != nullptr ? info->skinCount() : 0;
		for ( int i = 0; i < skins; ++i ) {
			const std::string name = info->skinName( i );
			auto *item = new QListWidgetItem( name.empty() ? QString( "Skin %1" ).arg( i ) : QString( "Skin %1 - %2" ).arg( i ).arg( name.c_str() ), skinList );
			item->setFlags( Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable );
			item->setCheckState( listed( c.skins, i ) ? Qt::Checked : Qt::Unchecked );
		}
		if ( skins <= 1 )
			skinList->addItem( "(the model has one skin)" );
		// body groups: each of the model's, its choices ticked (the game picks one)
		if ( info != nullptr ) {
			const auto groups = info->bodyGroups();
			for ( std::size_t g = 0; g < groups.size(); ++g ) {
				const auto& [ group, count ] = groups[g];
				if ( count <= 1 )
					continue;
				std::vector<int> choices;
				for ( const auto& [ listedGroup, values ] : c.bodygroups )
					if ( string_equal_nocase( listedGroup.c_str(), group.c_str() ) )
						choices = values;
				const auto names = info->bodyChoiceNames( g );
				auto *groupItem = new QTreeWidgetItem( bodyTree, { group.c_str() } );
				groupItem->setFlags( Qt::ItemIsEnabled );
				for ( int i = 0; i < count; ++i ) {
					const QString name = i < int( names.size() ) && !names[i].empty() ? QString( names[i].c_str() ) : QString( "(none)" );
					auto *choice = new QTreeWidgetItem( groupItem, { QString( "%1 - %2" ).arg( i ).arg( name ) } );
					choice->setFlags( Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable );
					choice->setCheckState( 0, listed( choices, i ) ? Qt::Checked : Qt::Unchecked );
				}
				groupItem->setExpanded( true );
			}
		}
		if ( bodyTree->topLevelItemCount() == 0 )
			new QTreeWidgetItem( bodyTree, { "(none to choose)" } );
		for ( const std::string& merged : c.bonemerge )
			mergeList->addItem( merged.c_str() );
		// face: every controller of the model on a slider, the character's values set
		if ( info != nullptr ) {
			for ( const std::string& controller : info->flexControllers() ) {
				float value = 0;
				for ( const auto& [ name, v ] : c.flex )
					if ( string_equal_nocase( name.c_str(), controller.c_str() ) )
						value = v;
				const int at = flexTable->rowCount();
				flexTable->insertRow( at );
				flexTable->setItem( at, 0, new QTableWidgetItem( controller.c_str() ) );
				flexTable->item( at, 0 )->setFlags( Qt::ItemIsEnabled );
				auto *slider = new QSlider( Qt::Horizontal );
				slider->setRange( 0, 100 );
				slider->setValue( int( std::lround( value * 100 ) ) );
				flexTable->setCellWidget( at, 1, slider );
				auto *number = new QTableWidgetItem( value != 0 ? QString::number( value, 'f', 2 ) : QString() );
				number->setFlags( Qt::ItemIsEnabled );
				flexTable->setItem( at, 2, number );
				flexSliders.emplace_back( controller.c_str(), slider );
				QObject::connect( slider, &QSlider::valueChanged, [number, &showFace]( int v ){
					number->setText( v != 0 ? QString::number( v / 100.f, 'f', 2 ) : QString() );
					showFace();
				} );
				QObject::connect( slider, &QSlider::sliderReleased, [&]{ readFields(); } );
				QObject::connect( slider, &QSlider::sliderPressed, [&]{ // the face is small: look at it
					if ( !faceView->isChecked() )
						faceView->setChecked( true );
				} );
				QObject::connect( slider, &QSlider::actionTriggered, [&]( int action ){ // a click or key: no release
					if ( action != QAbstractSlider::SliderMove )
						QTimer::singleShot( 0, &dialog, [&]{ readFields(); } );
				} );
			}
			for ( int i = 0; i < flexTable->rowCount(); ++i )
				flexTable->setRowHidden( i, !flexTable->item( i, 0 )->text().contains( flexFilter->text(), Qt::CaseInsensitive ) );
			// the preview's model shows the face, skin and body: the selected NPC's, else the stand-in
			shown = entity != nullptr && modelUnder( path ) != nullptr ? modelUnder( path ) : info;
			showFace();
			showLook();
		}
		loading = false;
	};
	const auto fillList = [&]( int current ){
		QSignalBlocker block( list );
		list->clear();
		for ( const ManifestCharacter& character : manifest ) {
			auto *item = new QListWidgetItem( characterLabel( character ), list );
			if ( !pickable( character ) )
				item->setForeground( list->palette().color( QPalette::Disabled, QPalette::Text ) );
		}
		for ( int i = 0; i < list->count(); ++i )
			list->item( i )->setHidden( !list->item( i )->text().contains( filter->text(), Qt::CaseInsensitive ) );
		list->setCurrentRow( current );
		block.unblock();
		row = current; // the fields follow the row without its signal (the old row's fields are already read)
		showFields();
	};
	// the fields into the character: the model's choices ticked, what it doesn't offer kept as it was
	readFields = [&]{
		if ( loading || row < 0 || row >= int( manifest.size() ) )
			return;
		const ManifestCharacter& old = manifest[row];
		ManifestCharacter c;
		c.name = nameEdit->text().trimmed().toStdString();
		if ( c.name.empty() )
			c.name = old.name;
		c.model = modelEdit->text().trimmed().replace( '\\', '/' ).toStdString();
		c.weight = float( weightSpin->value() );
		const bool skinsShown = skinList->count() > 0 && ( skinList->item( 0 )->flags() & Qt::ItemIsUserCheckable );
		if ( !skinsShown )
			c.skins = old.skins;
		for ( int i = 0; skinsShown && i < skinList->count(); ++i )
			if ( skinList->item( i )->checkState() == Qt::Checked )
				c.skins.push_back( i );
		const auto groupShown = [&]( const std::string& group ){
			for ( int t = 0; t < bodyTree->topLevelItemCount(); ++t )
				if ( bodyTree->topLevelItem( t )->childCount() > 0 && string_equal_nocase( bodyTree->topLevelItem( t )->text( 0 ).toLatin1().constData(), group.c_str() ) )
					return true;
			return false;
		};
		for ( const auto& [ group, choices ] : old.bodygroups ) // groups the model doesn't have
			if ( !groupShown( group ) )
				c.bodygroups.emplace_back( group, choices );
		for ( int t = 0; t < bodyTree->topLevelItemCount(); ++t ) {
			QTreeWidgetItem* groupItem = bodyTree->topLevelItem( t );
			std::vector<int> choices;
			for ( int i = 0; i < groupItem->childCount(); ++i )
				if ( groupItem->child( i )->checkState( 0 ) == Qt::Checked )
					choices.push_back( i );
			if ( !choices.empty() )
				c.bodygroups.emplace_back( groupItem->text( 0 ).toStdString(), choices );
		}
		for ( int i = 0; i < mergeList->count(); ++i )
			c.bonemerge.push_back( mergeList->item( i )->text().toStdString() );
		for ( const auto& [ name, value ] : old.flex ) // controllers the model doesn't have
			if ( std::none_of( flexSliders.begin(), flexSliders.end(), [&]( const auto& f ){ return f.first.compare( name.c_str(), Qt::CaseInsensitive ) == 0; } ) )
				c.flex.emplace_back( name, value );
		for ( const auto& [ name, slider ] : flexSliders )
			if ( slider->value() != 0 )
				c.flex.emplace_back( name.toStdString(), slider->value() / 100.f );
		if ( CharacterManifest_write( { c } ) == CharacterManifest_write( { old } ) )
			return; // nothing changed
		const bool newModel = modelOf( c ) != modelOf( old );
		manifest[row] = c;
		manifest = CharacterManifest_parse( CharacterManifest_write( manifest ) ); // variants counted again
		dirty = true;
		saveButton->setEnabled( true );
		{
			const QSignalBlocker block( list );
			list->item( row )->setText( characterLabel( manifest[row] ) );
		}
		publish( true );
		if ( newModel ) // another model's choices
			QTimer::singleShot( 0, &dialog, [&]{ showFields(); } );
	};
	for ( QLineEdit* edit : { nameEdit, modelEdit } )
		QObject::connect( edit, &QLineEdit::editingFinished, [&]{ readFields(); } );
	QObject::connect( weightSpin, &QDoubleSpinBox::editingFinished, [&]{ readFields(); } );
	QObject::connect( skinList, &QListWidget::itemChanged, [&]{ if ( !loading ) { readFields(); showLook(); } } );
	QObject::connect( skinList, &QListWidget::currentRowChanged, [&]{ if ( !loading ) showLook(); } );
	QObject::connect( bodyTree, &QTreeWidget::itemChanged, [&]{ if ( !loading ) { readFields(); showLook(); } } );
	QObject::connect( bodyTree, &QTreeWidget::currentItemChanged, [&]{ if ( !loading ) showLook(); } );
	QObject::connect( flexFilter, &QLineEdit::textChanged, [&]( const QString& text ){
		for ( int i = 0; i < flexTable->rowCount(); ++i )
			flexTable->setRowHidden( i, !flexTable->item( i, 0 )->text().contains( text, Qt::CaseInsensitive ) );
	} );
	QObject::connect( mergeAdd, &QPushButton::clicked, [&]{
		std::string picked;
		ListPicker_dialog( "Bone merge model", "__manifest_merge", "", gameFiles( "models/", "mdl" ), Preview( 0 ), picked );
		if ( !picked.empty() ) {
			mergeList->addItem( picked.c_str() );
			readFields();
		}
	} );
	QObject::connect( mergeRemove, &QPushButton::clicked, [&]{
		delete mergeList->currentItem();
		readFields();
	} );
	const auto blockText = [&]{ // the character's block, without the manifest's outer braces
		if ( row < 0 || row >= int( manifest.size() ) )
			return QString();
		const QString text = CharacterManifest_write( { manifest[row] } ).c_str();
		return text.mid( text.indexOf( '{' ) + 1, text.lastIndexOf( '}' ) - text.indexOf( '{' ) - 1 ).trimmed();
	};
	bool rawLoading = false;
	const auto showRaw = [&]{
		rawLoading = true;
		rawEdit->setPlainText( blockText() );
		rawLoading = false;
	};
	QTimer rawTyping;
	rawTyping.setSingleShot( true );
	QObject::connect( &rawTyping, &QTimer::timeout, [&]{
		if ( row < 0 || row >= int( manifest.size() ) )
			return;
		const auto parsed = CharacterManifest_parse( "\"character_manifest.txt\"\n{\n" + rawEdit->toPlainText().toStdString() + "\n}\n" );
		if ( parsed.size() != 1 ) {
			rawEdit->setToolTip( "Not one character's block: not applied" );
			return;
		}
		rawEdit->setToolTip( {} );
		if ( CharacterManifest_write( parsed ) == CharacterManifest_write( { manifest[row] } ) )
			return;
		manifest[row] = parsed.front();
		manifest = CharacterManifest_parse( CharacterManifest_write( manifest ) );
		dirty = true;
		saveButton->setEnabled( true );
		{
			const QSignalBlocker block( list );
			list->item( row )->setText( characterLabel( manifest[row] ) );
		}
		showFields();
		publish( true );
	} );
	QObject::connect( rawEdit, &QPlainTextEdit::textChanged, [&]{ if ( !rawLoading ) rawTyping.start( 600 ); } );
	QObject::connect( tabs, &QTabWidget::currentChanged, [&]( int page ){
		if ( page == 2 ) { // Raw
			readFields();
			showRaw();
		}
	} );
	QObject::connect( modelPick, &QPushButton::clicked, [&]{
		std::string picked;
		ListPicker_dialog( "Model", "__manifest_model", modelEdit->text().toLatin1().constData(), gameFiles( "models/", "mdl" ), Preview( 0 ), picked );
		if ( !picked.empty() ) {
			modelEdit->setText( picked.c_str() );
			readFields();
		}
	} );
	const auto insert = [&]( ManifestCharacter character ){
		readFields();
		const int at = row >= 0 ? row + 1 : int( manifest.size() );
		manifest.insert( manifest.begin() + at, std::move( character ) );
		manifest = CharacterManifest_parse( CharacterManifest_write( manifest ) );
		dirty = true;
		saveButton->setEnabled( true );
		filter->clear();
		fillList( at );
		publish( true );
		nameEdit->setFocus();
		nameEdit->selectAll();
	};
	QObject::connect( addButton, &QPushButton::clicked, [&]{
		ManifestCharacter character;
		character.name = "new_character";
		insert( character );
	} );
	QObject::connect( duplicateButton, &QPushButton::clicked, [&]{
		if ( row >= 0 )
			insert( manifest[row] );
	} );
	QObject::connect( deleteButton, &QPushButton::clicked, [&]{
		if ( row < 0 )
			return;
		manifest.erase( manifest.begin() + row );
		manifest = CharacterManifest_parse( CharacterManifest_write( manifest ) );
		dirty = true;
		saveButton->setEnabled( true );
		fillList( std::min( row, int( manifest.size() ) - 1 ) );
		publish( true );
	} );
	QObject::connect( saveButton, &QPushButton::clicked, [&]{
		readFields();
		std::error_code error;
		std::filesystem::create_directories( std::filesystem::path( manifestFile ).parent_path(), error );
		QFile file( manifestFile.c_str() );
		if ( !file.open( QIODevice::WriteOnly | QIODevice::Truncate ) ) {
			QMessageBox::warning( &dialog, "Character Manifest", QString( "Could not write " ) + manifestFile.c_str() );
			return;
		}
		file.write( CharacterManifest_write( manifest ).c_str() );
		file.close();
		globalOutputStream() << "Character Manifest: wrote " << manifestFile.c_str() << '\n';
		dirty = false;
		saveButton->setEnabled( false );
	} );
	QObject::connect( filter, &QLineEdit::textChanged, [list]( const QString& text ){
		for ( int i = 0; i < list->count(); ++i )
			list->item( i )->setHidden( !list->item( i )->text().contains( text, Qt::CaseInsensitive ) );
	} );
	QObject::connect( list, &QListWidget::currentRowChanged, [&]( int current ){
		readFields(); // the one being left
		row = current;
		showFields();
		if ( tabs->currentIndex() == 2 )
			showRaw();
		if ( row < 0 )
			return;
		if ( pickable( manifest[row] ) && !string_equal_nocase( entity->getKeyValue( key ), manifest[row].name.c_str() ) ) {
			setKeyUndoable( *entity, key, manifest[row].name.c_str() );
			SceneChangeNotify();
		}
	} );
	fillList( -1 );
	showFields();
	// the entity's own block first
	for ( std::size_t i = 0; i < manifest.size(); ++i )
		if ( !original.empty() && string_equal_nocase( manifest[i].name.c_str(), original.c_str() ) ) {
			list->setCurrentRow( int( i ) );
			break;
		}

	// unsaved edits: saved, or dropped
	QObject::connect( &dialog, &QDialog::finished, [&]{
		readFields();
		if ( dirty && QMessageBox::question( &dialog, "Character Manifest", "Save the manifest's changes?",
		                                     QMessageBox::Save | QMessageBox::Discard ) == QMessageBox::Save )
			saveButton->click();
	} );
	const bool accepted = dialog.exec() == QDialog::Accepted;
	if ( !accepted && key != nullptr && !string_equal( entity->getKeyValue( key ), original.c_str() ) )
		setKeyUndoable( *entity, key, original.c_str() );
	if ( shown != nullptr ) {
		shown->setPreviewPose( -1, 0 );
		shown->setPreviewLook( -1, -1 );
	}
	if ( revision != startRevision )
		publish( false ); // the game's file again: the saved one, or the old
}


namespace
{
QStringList* g_files;
const char* g_filesFolder;
void addFile( const char* name ){
	*g_files << QString( g_filesFolder ) + name;
}
// folder's files of that extension, "folder/name.extension", sorted; read once a game (Project Settings)
// ponytail: files added to the game while editing aren't listed
const QStringList& gameFiles( const char* folder, const char* extension ){
	static std::string game;
	static std::map<std::string, QStringList> lists;
	if ( game != std::string( EnginePath_get() ) + gamename_get() ) {
		game = std::string( EnginePath_get() ) + gamename_get();
		lists.clear();
	}
	QStringList& files = lists[std::string( folder ) + "*." + extension];
	if ( files.isEmpty() ) {
		g_files = &files;
		g_filesFolder = folder;
		GlobalFileSystem().forEachFile( folder, extension, makeCallbackF( addFile ), 99 );
		files.removeDuplicates();
		files.sort( Qt::CaseInsensitive );
	}
	return files;
}
}

// one material's texture, fitted with its aspect, over a checkerboard so alpha shows
class MaterialPreview : public QOpenGLWidget
{
	FBO* m_fbo{};
	int m_width = 1, m_height = 1;
	qtexture_t* m_sky{}; // the cube map the 3D view's sky uses
	QString m_pendingSky; // loaded in paintGL: the texture needs this widget's context, not there before it shows
	float m_yaw = 0, m_pitch = 0; // the sky preview's look direction, dragged with the mouse
	QPoint m_drag;
	void releaseSky(){
		if ( m_sky != nullptr )
			GlobalTexturesCache().release( m_sky );
		m_sky = nullptr;
	}
public:
	// materials/skybox/<name>{up,lf,ft,rt,bk,dn} laid out as an unfolded cube
	void setSky( const QString& name ){
		m_pendingSky = name;
		update();
	}
	~MaterialPreview() override {
		releaseSky();
		delete m_fbo;
		glwidget_context_destroyed();
	}
protected:
	void mousePressEvent( QMouseEvent* event ) override {
		m_drag = event->pos();
	}
	void mouseMoveEvent( QMouseEvent* event ) override {
		m_yaw -= ( event->pos().x() - m_drag.x() ) * 0.4f; // the sky follows the mouse, as if grabbed
		m_pitch = std::clamp( m_pitch - ( event->pos().y() - m_drag.y() ) * 0.4f, -89.f, 89.f );
		m_drag = event->pos();
		update();
	}
	void initializeGL() override {
		glwidget_context_created( *this );
	}
	void resizeGL( int w, int h ) override {
		m_width = std::max( 1, int( w * devicePixelRatioF() ) );
		m_height = std::max( 1, int( h * devicePixelRatioF() ) );
		delete m_fbo;
		m_fbo = new FBO( m_width, m_height, false, 0 );
	}
	void paintGL() override {
		if ( !m_fbo->bind() )
			return;
		gl().glViewport( 0, 0, m_width, m_height );
		gl().glClearColor( 0.15f, 0.15f, 0.15f, 0 );
		gl().glClear( GL_COLOR_BUFFER_BIT );
		gl().glMatrixMode( GL_PROJECTION );
		gl().glLoadIdentity();
		gl().glOrtho( 0, m_width, m_height, 0, -1, 1 );
		gl().glMatrixMode( GL_MODELVIEW );
		gl().glLoadIdentity();
		gl().glDisable( GL_DEPTH_TEST );
		gl().glDisable( GL_CULL_FACE );
		gl().glDisable( GL_LIGHTING );
		gl().glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
		if ( !m_pendingSky.isEmpty() ) {
			releaseSky();
			m_sky = GlobalTexturesCache().capture( LoadImageCallback( 0, GlobalTexturesCache().defaultLoader().m_func, true ),
			                                       ( "materials/skybox/" + m_pendingSky ).toLatin1().constData() );
			m_pendingSky.clear();
		}
		if ( m_sky != nullptr && m_sky->texture_number != 0 ) {
			// the cube seen from inside (drag to look around), and in the lower left corner unfolded looking along +x:
			// up over it, then +y, +x, -y, -x, and down under it; sampled as the 3D view's sky does
			// (skybox_fp.glsl), so the seams join as they do there
			const float cell = std::min( m_width / 4.f, m_height / 3.f ) * 0.3f;
			const float x0 = 10, y0 = m_height - 10 - 3 * cell;
			const struct { int x, y; Vector3 ( *dir )( float u, float v ); } faces[6] = {
				{ 1, 0, []( float u, float v ){ return Vector3( -v, -u, 1 ); } },  // up
				{ 0, 1, []( float u, float v ){ return Vector3( u, 1, v ); } },    // +y
				{ 1, 1, []( float u, float v ){ return Vector3( 1, -u, v ); } },   // +x
				{ 2, 1, []( float u, float v ){ return Vector3( -u, -1, v ); } },  // -y
				{ 3, 1, []( float u, float v ){ return Vector3( -1, u, v ); } },   // -x
				{ 1, 2, []( float u, float v ){ return Vector3( v, -u, -1 ); } },  // down
			};
			gl().glEnable( GL_TEXTURE_CUBE_MAP );
			gl().glBindTexture( GL_TEXTURE_CUBE_MAP, m_sky->texture_number );
			gl().glColor4f( 1, 1, 1, 1 );
			{	// inside view: 90 degrees across the narrower side; Source x forward, y left, z up -> GL -z, -x, y
				gl().glMatrixMode( GL_PROJECTION );
				gl().glPushMatrix();
				gl().glLoadIdentity();
				const float aspect = float( m_width ) / m_height, n = 0.1f;
				gl().glFrustum( -n * std::max( aspect, 1.f ), n * std::max( aspect, 1.f ), -n / std::min( aspect, 1.f ), n / std::min( aspect, 1.f ), n, 10 );
				gl().glMatrixMode( GL_MODELVIEW );
				gl().glPushMatrix();
				gl().glLoadIdentity();
				gl().glRotatef( m_pitch, 1, 0, 0 );
				gl().glRotatef( m_yaw, 0, 1, 0 );
				for ( const auto& face : faces ) {
					gl().glBegin( GL_QUADS );
					for ( const auto [ u, v ] : { std::pair( -1.f, 1.f ), std::pair( 1.f, 1.f ), std::pair( 1.f, -1.f ), std::pair( -1.f, -1.f ) } ) {
						const Vector3 d = face.dir( u, v );
						gl().glTexCoord3f( -d.y(), d.z(), d.x() );
						gl().glVertex3f( -d.y(), d.z(), -d.x() );
					}
					gl().glEnd();
				}
				gl().glPopMatrix();
				gl().glMatrixMode( GL_PROJECTION );
				gl().glPopMatrix();
				gl().glMatrixMode( GL_MODELVIEW );
			}
			for ( const auto& face : faces ) {
				const float x = x0 + face.x * cell, y = y0 + face.y * cell;
				gl().glBegin( GL_QUADS );
				for ( const auto [ u, v ] : { std::pair( -1.f, 1.f ), std::pair( 1.f, 1.f ), std::pair( 1.f, -1.f ), std::pair( -1.f, -1.f ) } ) {
					const Vector3 d = face.dir( u, v );
					gl().glTexCoord3f( -d.y(), d.z(), d.x() );
					gl().glVertex2f( x + ( u + 1 ) / 2 * cell, y + ( 1 - v ) / 2 * cell ); // v up, screen y down
				}
				gl().glEnd();
			}
			gl().glBindTexture( GL_TEXTURE_CUBE_MAP, 0 );
			gl().glDisable( GL_TEXTURE_CUBE_MAP );
		}
		m_fbo->blit();
		m_fbo->release();
	}
};

// pick one of items for the selected entity's key: the entity wears the highlighted one live (the 3D view, and a
// sky preview if asked), put back when the dialog closes. picked is "" on Cancel
enum class Preview { None, Sky };
void ListPicker_dialog( const char* title, const char* key, const char* current, const QStringList& items, Preview preview, std::string& picked ){
	scene::Path path;
	Entity* entity = selectedEntity( &path );
	const CopiedString original( entity != nullptr ? entity->getKeyValue( key ) : current );

	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( title );
	dialog.resize( 980, 640 );
	auto *vbox = new QVBoxLayout( &dialog );
	auto *splitter = new QSplitter;
	vbox->addWidget( splitter, 1 );
	auto *left = new QWidget;
	auto *leftBox = new QVBoxLayout( left );
	leftBox->setContentsMargins( 0, 0, 0, 0 );
	auto *filter = new QLineEdit;
	filter->setPlaceholderText( "Filter" );
	filter->setClearButtonEnabled( true );
	auto *list = new QListWidget;
	list->setUniformItemSizes( true );
	list->addItems( items );
	leftBox->addWidget( filter );
	leftBox->addWidget( list, 1 );
	splitter->addWidget( left );
	if ( preview == Preview::Sky ) {
		auto *materialPreview = new MaterialPreview;
		splitter->addWidget( materialPreview );
		QObject::connect( list, &QListWidget::currentTextChanged, [materialPreview]( const QString& item ){
			materialPreview->setSky( item );
		} );
	}
	splitter->setStretchFactor( splitter->count() - 1, 1 );
	splitter->setSizes( { 420, 560 } );
	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
	vbox->addWidget( buttons );
	QObject::connect( buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
	QObject::connect( list, &QListWidget::itemDoubleClicked, &dialog, &QDialog::accept );
	QObject::connect( filter, &QLineEdit::textChanged, [list]( const QString& text ){
		list->setUpdatesEnabled( false );
		for ( int i = 0; i < list->count(); ++i )
			list->item( i )->setHidden( !list->item( i )->text().contains( text, Qt::CaseInsensitive ) );
		list->setUpdatesEnabled( true );
	} );
	QObject::connect( list, &QListWidget::currentTextChanged, [&]( const QString& item ){
		if ( entity != nullptr && !item.isEmpty() ) {
			entity->setKeyValue( key, item.toLatin1().constData() ); // a preview: the inspector's apply makes the undo step
			SceneChangeNotify();
		}
	} );
	const auto found = list->findItems( QString( original.c_str() ).replace( '\\', '/' ), Qt::MatchFixedString );
	if ( !found.isEmpty() )
		list->setCurrentItem( found.front() );

	const bool ok = dialog.exec() == QDialog::Accepted && list->currentItem() != nullptr;
	picked = ok ? list->currentItem()->text().toStdString() : "";
	if ( entity != nullptr && !string_equal( entity->getKeyValue( key ), original.c_str() ) ) {
		entity->setKeyValue( key, original.c_str() );
		SceneChangeNotify();
	}
}

// a group dialog page (the Models or Textures panel) lent to a modal picker dialog, back in its tab after: its clicks
// (through hook) put the item on the selected entity's key live, a double click or OK takes it, Cancel puts the old back.
// false: the page isn't in a tab. picked is "" on Cancel
static bool PanelPicker_dialog( const char* title, QWidget* page, std::function<void( const char*, bool )>& hook, const char* key,
                                const char* current, const std::function<std::string( const char* )>& toValue, std::string& picked ){
	QTabWidget* tabs = nullptr;
	for ( QWidget* w = page != nullptr ? page->parentWidget() : nullptr; w != nullptr && tabs == nullptr; w = w->parentWidget() )
		tabs = qobject_cast<QTabWidget*>( w );
	if ( tabs == nullptr || tabs->indexOf( page ) < 0 )
		return false;
	const int tab = tabs->indexOf( page );
	const QString label = tabs->tabText( tab );
	QWidget* const shown = tabs->currentWidget();

	Entity* entity = selectedEntity();
	const CopiedString original( entity != nullptr ? entity->getKeyValue( key ) : current );
	std::string value = original.c_str();

	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint | Qt::WindowMaximizeButtonHint );
	dialog.setWindowTitle( title );
	dialog.resize( 1100, 720 );
	auto *vbox = new QVBoxLayout( &dialog );
	vbox->addWidget( page, 1 ); // out of its tab
	page->show();
	auto *bottom = new QHBoxLayout;
	auto *name = new QLabel( value.c_str() );
	name->setTextInteractionFlags( Qt::TextSelectableByMouse );
	bottom->addWidget( name, 1 );
	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
	bottom->addWidget( buttons );
	vbox->addLayout( bottom );
	QObject::connect( buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
	hook = [&]( const char* item, bool accept ){
		value = toValue( item );
		name->setText( value.c_str() );
		if ( entity != nullptr ) {
			entity->setKeyValue( key, value.c_str() ); // a preview: the caller's apply makes the undo step
			SceneChangeNotify();
		}
		if ( accept )
			dialog.accept();
	};
	const bool ok = dialog.exec() == QDialog::Accepted;
	hook = nullptr;
	tabs->insertTab( tab, page, label );
	tabs->setCurrentWidget( shown );
	picked = ok ? value : "";
	if ( entity != nullptr && !string_equal( entity->getKeyValue( key ), original.c_str() ) ) {
		entity->setKeyValue( key, original.c_str() );
		SceneChangeNotify();
	}
	return true;
}

// the Models panel as the picker, opened at the current model's folder
// false: no panel (use a file dialog); picked is "" on Cancel
extern QWidget* g_page_models;
extern std::function<void( const char*, bool )> g_modelPick;
void ModelBrowser_showFolderOf( const char* path );
bool ModelPicker_dialog( const char* key, const char* current, std::string& picked ){
	if ( g_page_models == nullptr )
		return false;
	const Entity* entity = selectedEntity();
	const CopiedString start( entity != nullptr ? entity->getKeyValue( key ) : current );
	if ( !string_empty( start.c_str() ) )
		ModelBrowser_showFolderOf( start.c_str() );
	return PanelPicker_dialog( "Model Browser", g_page_models, g_modelPick, key, current,
	                           []( const char* model ){ return std::string( model ); }, picked );
}

// worldspawn skyname: the skies in materials/skybox/ (a name per <name>up.vmt; the _hdr copies left out),
// the 3D view's toolsskybox faces wearing the highlighted one. picked is "" on Cancel
std::string SkyPicker_dialog( const char* key, const char* current ){
	QStringList skies;
	for ( QString name : gameFiles( "materials/skybox/", "vmt" ) ) {
		name = name.section( '/', -1 );
		if ( !name.endsWith( "up.vmt", Qt::CaseInsensitive ) )
			continue;
		name.chop( 6 );
		if ( !name.endsWith( "_hdr", Qt::CaseInsensitive ) )
			skies << name;
	}
	skies.removeDuplicates();
	std::string picked;
	ListPicker_dialog( "Skybox Browser", key, current, skies, Preview::Sky, picked );
	return picked;
}

// a scenes/*.vcd path, as SceneFile spells it
namespace
{
QStringList imageOnlyScenes( const QStringList& vcds );
}
std::string ChoreoScene_run( const char* pick );
// SceneFile's picker: the Choreo Scene dialog, at the current scene; "" on Close
std::string ScenePicker_dialog( const char* current ){
	return ChoreoScene_run( current );
}

// a material path without "materials/": with ".vmt" when the key's value has one (SmokeMaterial, RopeMaterial),
// seen on the entity in the 3D view. picked is "" on Cancel
// the Textures panel as the picker, opened at the current material's folder
extern QWidget* g_page_textures;
extern std::function<void( const char*, bool )> g_texturePick;
void TextureBrowser_ShowDirectoryOfShader( const char* shader );
std::string MaterialPicker_dialog( const char* key, const char* current ){
	const bool vmt = string_equal_suffix_nocase( current, ".vmt" );
	if ( !string_empty( current ) ) {
		std::string shader = std::string( "materials/" ) + current;
		if ( vmt )
			shader.resize( shader.size() - 4 );
		TextureBrowser_ShowDirectoryOfShader( shader.c_str() );
	}
	std::string picked;
	PanelPicker_dialog( "Material Browser", g_page_textures, g_texturePick, key, current, [vmt]( const char* shader ){
		std::string name = shader;
		if ( string_equal_prefix_nocase( shader, "materials/" ) )
			name.erase( 0, 10 );
		return vmt ? name + ".vmt" : name;
	}, picked );
	return picked;
}


namespace
{
struct CurveSample
{
	float t, v;	///< seconds from the event's start, 0..1
	int curve = 0;	///< Source's curve type: interpolator in << 8 | out, 0 the default (Catmull-Rom)
};
struct Curve
{
	std::vector<CurveSample> samples;
	bool edge[2]{};	///< leftedge, rightedge: their curve type and value outside the samples, when set
	int edgeCurve[2]{};
	float edgeZero[2]{};
};
struct ChoreoTrack
{
	std::string name;	///< flex controller; a combo track drives right_ and left_ ones
	bool active = true, combo = false;
	float min = 0, max = 1;
	Curve samples, balance;	///< balance: a combo track's left/right, 0.5 both
};
struct ChoreoEvent
{
	float start = 0, end = 0, distance = 0;	///< distance: a move-to's stop short of its target
	std::string actor, type, name, param, param2;
	Curve ramp;	///< event_ramp: intensity 0..1; no samples: 1
	int defaultCurve = 0;	///< flexanimations' defaultcurvetype, the ramp's samples without one
	std::vector<ChoreoTrack> tracks;	///< flexanimation
};
struct Choreo
{
	std::vector<std::string> actors;
	std::vector<ChoreoEvent> events;	///< by start time
	float duration = 0;
	void finish(){
		for ( ChoreoEvent& event : events ) {
			event.end = std::max( event.end, event.start );
			duration = std::max( duration, event.end );
		}
		std::stable_sort( events.begin(), events.end(), []( const ChoreoEvent& a, const ChoreoEvent& b ){ return a.start < b.start; } );
	}
};

// "curve_<in>_to_curve_<out>" as Source's curve type (interpolatortypes.cpp); unknown parts: the default
int curveType( const std::string& name ){
	static const char* const names[] = { "default", "catmullrom_normalize_x", "easein", "easeout", "easeinout", "bspline", "linear_interp",
	                                     "kochanek", "kochanek_early", "kochanek_late", "simple_cubic", "catmullrom", "catmullrom_normalize",
	                                     "catmullrom_tangent", "exponential_decay", "hold" };
	const auto to = name.find( "_to_curve_" );
	if ( !string_equal_prefix_nocase( name.c_str(), "curve_" ) || to == std::string::npos )
		return 0;
	const auto part = [&]( const std::string& interpolator ){
		for ( int i = 0; i < int( std::size( names ) ); ++i )
			if ( string_equal_nocase( interpolator.c_str(), names[i] ) )
				return i;
		return 0;
	};
	return part( name.substr( 6, to - 6 ) ) << 8 | part( name.substr( to + 10 ) );
}

// "t v [curve_type]" up to the closing brace; i is past the opening one; returns past the closing one
std::size_t readSamples( const std::vector<std::string>& tokens, std::size_t i, Curve& curve, int defaultCurve = 0 ){
	while ( i < tokens.size() && tokens[i] != "}" ) {
		if ( i + 1 < tokens.size() && tokens[i + 1] != "}" ) {
			CurveSample& sample = curve.samples.emplace_back( float( std::atof( tokens[i].c_str() ) ), float( std::atof( tokens[i + 1].c_str() ) ), defaultCurve );
			i += 2;
			if ( i < tokens.size() && tokens[i].starts_with( "curve_" ) )
				sample.curve = curveType( tokens[i++] );
		}
		else
			++i;
	}
	return i + 1;
}
// "leftedge|rightedge curve_type zero" at i: read into the curve, i moved past it; false: none there
bool readEdge( const std::vector<std::string>& tokens, std::size_t& i, Curve& curve ){
	if ( i + 2 >= tokens.size() || ( tokens[i] != "leftedge" && tokens[i] != "rightedge" ) )
		return false;
	const int side = tokens[i] == "rightedge";
	curve.edge[side] = true;
	curve.edgeCurve[side] = curveType( tokens[i + 1] );
	curve.edgeZero[side] = float( std::atof( tokens[i + 2].c_str() ) );
	i += 3;
	return true;
}

// a .vcd: actor "name" { channel "c" { event <type> "name" { time a b  param "x" ... } } }, scene events outside actors
Choreo parseVcd( const std::string& text ){
	Choreo choreo;
	const auto tokens = KeyValues_tokenize( text );
	const std::size_t n = tokens.size();
	std::vector<std::string> actorAt; // per open brace: the actor it is inside, "" outside any
	for ( std::size_t i = 0; i < n; ) {
		const std::string& token = tokens[i];
		const std::string actor = actorAt.empty() ? "" : actorAt.back();
		if ( token == "actor" && i + 2 < n && tokens[i + 2] == "{" ) {
			choreo.actors.push_back( tokens[i + 1] );
			actorAt.push_back( tokens[i + 1] );
			i += 3;
		}
		else if ( token == "event" && i + 3 < n && tokens[i + 3] == "{" ) {
			ChoreoEvent& event = choreo.events.emplace_back();
			event.actor = actor;
			event.type = tokens[i + 1];
			event.name = tokens[i + 2];
			i += 4;
			for ( int depth = 1; i < n && depth > 0; ) {
				const std::string& t = tokens[i];
				if ( t == "{" )
					++depth, ++i;
				else if ( t == "}" )
					--depth, ++i;
				else if ( depth == 1 && t == "time" && i + 2 < n ) {
					event.start = float( std::atof( tokens[i + 1].c_str() ) );
					event.end = float( std::atof( tokens[i + 2].c_str() ) );
					i += 3;
				}
				else if ( depth == 1 && ( t == "param" || t == "param2" ) && i + 1 < n ) {
					( t == "param" ? event.param : event.param2 ) = tokens[i + 1];
					i += 2;
				}
				else if ( depth == 1 && t == "distancetotarget" && i + 1 < n ) {
					event.distance = float( std::atof( tokens[i + 1].c_str() ) );
					i += 2;
				}
				else if ( depth == 1 && t == "event_ramp" ) {
					for ( ++i; readEdge( tokens, i, event.ramp ); )
						;
					if ( i < n && tokens[i] == "{" )
						i = readSamples( tokens, i + 1, event.ramp );
				}
				else if ( depth == 1 && t == "flexanimations" ) {
					bool useTime = false;
					for ( ++i; i < n && tokens[i] != "{"; ++i ) {
						useTime |= tokens[i] == "samples_use_time";
						if ( tokens[i].starts_with( "defaultcurvetype=" ) )
							event.defaultCurve = curveType( tokens[i].substr( 17 ) );
					}
					for ( ++i; i < n && tokens[i] != "}"; ) {
						ChoreoTrack& track = event.tracks.emplace_back();
						track.name = tokens[i++];
						while ( i < n && tokens[i] != "{" && tokens[i] != "}" ) {
							if ( readEdge( tokens, i, track.samples ) )
								continue;
							if ( tokens[i] == "disabled" )
								track.active = false;
							else if ( tokens[i] == "combo" )
								track.combo = true;
							else if ( tokens[i] == "range" && i + 2 < n ) {
								track.min = float( std::atof( tokens[i + 1].c_str() ) );
								track.max = float( std::atof( tokens[i + 2].c_str() ) );
								i += 2;
							}
							++i;
						}
						if ( i < n && tokens[i] == "{" )
							i = readSamples( tokens, i + 1, track.samples, event.defaultCurve );
						if ( track.combo && i < n && tokens[i] == "{" )
							i = readSamples( tokens, i + 1, track.balance, event.defaultCurve );
						if ( !useTime )
							for ( Curve* curve : { &track.samples, &track.balance } )
								for ( CurveSample& sample : curve->samples )
									sample.t *= std::max( event.end - event.start, 0.f );
					}
					++i;
				}
				else
					++i;
			}
		}
		else {
			if ( token == "{" )
				actorAt.push_back( actor );
			else if ( token == "}" && !actorAt.empty() )
				actorAt.pop_back();
			++i;
		}
	}
	choreo.finish();
	return choreo;
}

// scenes/scenes.image: the game's compiled scenes, LZMA'd binary .vcds by the CRC of their name, strings pooled
// (Source SceneImageFile.h, CChoreoScene::RestoreFromBinaryBuffer). Read once a session
struct SceneImage
{
	std::vector<std::byte> data;
	std::map<uint32_t, std::pair<uint32_t, uint32_t>> scenes;	///< offset and size by CRC
	uint32_t strings = 0;
	template<typename T> bool read( std::size_t at, T& value ) const {
		if ( at + sizeof( T ) > data.size() )
			return false;
		std::memcpy( &value, data.data() + at, sizeof( T ) );
		return true;
	}
	std::string string( int16_t index ) const {
		uint32_t at = 0;
		if ( index < 0 || uint32_t( index ) >= strings || !read( 20 + 4 * std::size_t( index ), at ) || at >= data.size() )
			return {};
		const char* begin = reinterpret_cast<const char*>( data.data() ) + at;
		return std::string( begin, strnlen( begin, data.size() - at ) );
	}
	static uint32_t crc( std::string name ){ // CRC-32 of the lowercase name with backslashes, as Source's CRC32_ProcessBuffer
		std::transform( name.begin(), name.end(), name.begin(), ::tolower );
		std::replace( name.begin(), name.end(), '/', '\\' );
		uint32_t c = 0xffffffff;
		for ( const unsigned char b : name ) {
			c ^= b;
			for ( int k = 0; k < 8; ++k )
				c = c & 1 ? ( c >> 1 ) ^ 0xedb88320 : c >> 1;
		}
		return ~c;
	}
	static const SceneImage& get(){
		static SceneImage image = []{
			SceneImage image;
			if ( ArchiveFile* file = GlobalFileSystem().openFile( "scenes/scenes.image" ) ) {
				ScopedArchiveBuffer buffer( *file );
				const auto* bytes = reinterpret_cast<const std::byte*>( buffer.buffer );
				image.data.assign( bytes, bytes + buffer.length );
				file->release();
			}
			int32_t version = 0, count = 0, strings = 0, entries = 0;
			if ( image.data.size() < 20 || std::memcmp( image.data.data(), "VSIF", 4 ) != 0
			  || !image.read( 4, version ) || !image.read( 8, count ) || !image.read( 12, strings ) || !image.read( 16, entries ) )
				return image;
			image.strings = uint32_t( std::max( strings, 0 ) );
			const std::size_t stride = version >= 2 ? 16 : 12;
			for ( int32_t i = 0; i < count; ++i ) {
				uint32_t crc = 0, offset = 0, size = 0;
				const std::size_t at = std::size_t( entries ) + i * stride;
				if ( image.read( at, crc ) && image.read( at + 4, offset ) && image.read( at + 8, size ) && std::size_t( offset ) + size <= image.data.size() )
					image.scenes[crc] = { offset, size };
			}
			return image;
		}();
		return image;
	}
	bool has( const std::string& path ) const {
		return scenes.contains( crc( path ) );
	}
	std::vector<std::byte> scene( const std::string& path ) const {
		const auto it = scenes.find( crc( path ) );
		if ( it == scenes.end() )
			return {};
		std::span<const std::byte> bytes( data.data() + it->second.first, it->second.second );
		if ( bytes.size() >= 4 && std::memcmp( bytes.data(), "LZMA", 4 ) == 0 ) {
			auto plain = sourcepp::compression::decompressValveLZMA( bytes );
			return plain ? std::move( *plain ) : std::vector<std::byte>();
		}
		return { bytes.begin(), bytes.end() };
	}
};

// a binary .vcd from the scene image
Choreo parseBvcd( const std::vector<std::byte>& bytes, const SceneImage& image ){
	Choreo choreo;
	std::size_t at = 0;
	bool ok = true;
	const auto get = [&]<typename T>( T value ){
		if ( at + sizeof( T ) > bytes.size() ) {
			ok = false;
			return T{};
		}
		std::memcpy( &value, bytes.data() + at, sizeof( T ) );
		at += sizeof( T );
		return value;
	};
	const auto u8 = [&]{ return get( uint8_t{} ); };
	const auto f32 = [&]{ return get( float{} ); };
	const auto str = [&]{ return image.string( get( int16_t{} ) ); };
	const auto curve = [&]( Curve& samples, bool curveType, bool shortCount ){
		const int count = shortCount ? get( int16_t{} ) : u8();
		for ( int i = 0; i < count && ok; ++i ) {
			const float t = f32(), v = u8() / 255.f;
			samples.samples.push_back( { t, v, curveType ? get( uint16_t{} ) : 0 } );
		}
	};
	static const char* const types[] = { "unspecified", "section", "expression", "lookat", "moveto", "speak", "gesture", "sequence", "face",
	                                     "firetrigger", "flexanimation", "subscene", "loop", "interrupt", "stoppoint", "permitresponses", "generic" };
	const auto event = [&]( const std::string& actor ){
		ChoreoEvent& e = choreo.events.emplace_back();
		e.actor = actor;
		const int type = int8_t( u8() );
		e.type = type >= 0 && type < int( std::size( types ) ) ? types[type] : "unspecified";
		e.name = str();
		e.start = f32();
		e.end = f32();
		e.param = str();
		e.param2 = str();
		str(); // param3
		curve( e.ramp, false, false );
		u8(); // flags
		e.distance = f32();
		for ( int n = u8(), i = 0; i < n && ok; ++i ) // relative tags
			str(), u8();
		for ( int n = u8(), i = 0; i < n && ok; ++i ) // timing tags
			str(), u8();
		for ( int kind = 0; kind < 2; ++kind ) // absolute tags
			for ( int n = u8(), i = 0; i < n && ok; ++i )
				str(), get( uint16_t{} );
		if ( e.type == "gesture" )
			f32(); // sequence duration
		if ( u8() == 1 ) // relative tag
			str(), str();
		for ( int n = u8(), i = 0; i < n && ok; ++i ) {
			ChoreoTrack& track = e.tracks.emplace_back();
			track.name = str();
			const int flags = u8();
			track.active = flags & 1;
			track.combo = flags & 2;
			track.min = f32();
			track.max = f32();
			curve( track.samples, true, true );
			if ( track.combo )
				curve( track.balance, true, true );
		}
		if ( e.type == "loop" )
			u8();
		if ( e.type == "speak" )
			u8(), str(), u8();
	};
	if ( bytes.size() < 9 || std::memcmp( bytes.data(), "bvcd", 4 ) != 0 || uint8_t( bytes[4] ) != 4 )
		return choreo;
	at = 9; // tag, version, CRC
	for ( int n = u8(), i = 0; i < n && ok; ++i )
		event( "" );
	for ( int actors = u8(), a = 0; a < actors && ok; ++a ) {
		const std::string actor = choreo.actors.emplace_back( str() );
		for ( int channels = u8(), c = 0; c < channels && ok; ++c ) {
			str();
			for ( int n = u8(), i = 0; i < n && ok; ++i )
				event( actor );
			u8(); // active
		}
		u8(); // active
	}
	if ( !ok )
		globalWarningStream() << "Choreo Scene: a compiled scene ends early\n";
	choreo.finish();
	return choreo;
}

// a scene by its path under scenes/: its .vcd, else the compiled one in scenes.image
Choreo loadScene( const std::string& name ){
	const std::string path = "scenes/" + name;
	const std::string text = VFS_readText( path.c_str() );
	if ( !text.empty() )
		return parseVcd( text );
	const SceneImage& image = SceneImage::get();
	return parseBvcd( image.scene( path ), image );
}

// scenes the map's entities name (SceneFile, scene names of logic_scene_list_manager) that have no .vcd but are in scenes.image,
// relative to scenes/: the image doesn't keep names, so these are the only ones it can be listed by
QStringList imageOnlyScenes( const QStringList& vcds ){
	QStringList names;
	const SceneImage& image = SceneImage::get();
	if ( image.scenes.empty() )
		return names;
	struct Values : Entity::Visitor
	{
		std::function<void( const char* )> m_visit;
		void visit( const char*, const char* value ) override {
			m_visit( value );
		}
	} values;
	values.m_visit = [&]( const char* value ){
		QString name( value );
		name.replace( '\\', '/' );
		if ( !name.endsWith( ".vcd", Qt::CaseInsensitive ) )
			return;
		if ( name.startsWith( "scenes/", Qt::CaseInsensitive ) )
			name = name.mid( 7 );
		if ( !vcds.contains( name, Qt::CaseInsensitive ) && !names.contains( name, Qt::CaseInsensitive )
		  && image.has( ( "scenes/" + name ).toStdString() ) )
			names << name;
	};
	Scene_forEachEntity( [&]( scene::Instance& instance ){
		if ( Entity* entity = Node_getEntity( instance.path().top() ) )
			entity->forEachKeyValue( values );
	} );
	return names;
}

// expressions/<file>.txt: $keys (controller names), then a line per expression: "name" "description" value [weight] ... "comment"
struct Expressions
{
	std::vector<std::string> keys;
	std::map<std::string, std::vector<std::pair<float, float>>> settings;	///< lowercase name: value and weight per key
};
const Expressions& expressions( std::string file ){
	static std::map<std::string, Expressions> loaded;
	std::replace( file.begin(), file.end(), '\\', '/' );
	std::transform( file.begin(), file.end(), file.begin(), ::tolower );
	if ( const auto it = loaded.find( file ); it != loaded.end() )
		return it->second;
	Expressions& e = loaded[file];
	const std::string text = VFS_readText( ( "expressions/" + file + ".txt" ).c_str() );
	bool weighted = false;
	std::size_t from = 0;
	while ( from < text.size() ) {
		std::size_t to = text.find( '\n', from );
		if ( to == std::string::npos )
			to = text.size();
		const auto tokens = KeyValues_tokenize( text.substr( from, to - from ) );
		from = to + 1;
		if ( tokens.empty() )
			continue;
		if ( tokens[0] == "$keys" )
			e.keys.assign( tokens.begin() + 1, tokens.end() );
		else if ( tokens[0] == "$hasweighting" )
			weighted = true;
		else if ( tokens[0][0] != '$' && tokens.size() >= 2 + e.keys.size() * ( weighted ? 2 : 1 ) ) {
			std::string name = tokens[0];
			std::transform( name.begin(), name.end(), name.begin(), ::tolower );
			auto& values = e.settings[name];
			for ( std::size_t k = 0; k < e.keys.size(); ++k )
				values.emplace_back( float( std::atof( tokens[2 + k * ( weighted ? 2 : 1 )].c_str() ) ),
				                     weighted ? float( std::atof( tokens[3 + k * 2].c_str() ) ) : 1.f );
		}
	}
	return e;
}

// the lip sync of a .wav: its VDAT chunk's phonemes (WORD w t0 t1 { code name t0 t1 volume ... }) and emphasis (EMPHASIS { t v ... })
struct Phoneme
{
	std::string name;
	float start, end;
};
struct LipSync
{
	std::vector<Phoneme> phonemes;
	Curve emphasis;
};
const LipSync& wavLipSync( const std::string& path ){
	static std::map<std::string, LipSync> loaded;
	if ( const auto it = loaded.find( path ); it != loaded.end() )
		return it->second;
	LipSync& lip = loaded[path];
	ArchiveFile* file = GlobalFileSystem().openFile( path.c_str() );
	if ( file == nullptr )
		return lip;
	ScopedArchiveBuffer buffer( *file );
	const std::string_view wav( reinterpret_cast<const char*>( buffer.buffer ), buffer.length );
	file->release();
	for ( std::size_t at = 12; at + 8 <= wav.size(); ) { // RIFF chunks
		uint32_t size = 0;
		std::memcpy( &size, wav.data() + at + 4, 4 );
		if ( wav.substr( at, 4 ) == "VDAT" ) {
			const auto tokens = KeyValues_tokenize( std::string( wav.substr( at + 8, std::min<std::size_t>( size, wav.size() - at - 8 ) ) ) );
			for ( std::size_t i = 0; i + 4 < tokens.size(); ++i ) {
				if ( tokens[i] == "WORD" && tokens[i + 4] == "{" )
					for ( i += 5; i + 4 < tokens.size() && tokens[i] != "}"; i += 5 )
						lip.phonemes.push_back( { tokens[i + 1], float( std::atof( tokens[i + 2].c_str() ) ), float( std::atof( tokens[i + 3].c_str() ) ) } );
				else if ( tokens[i] == "EMPHASIS" && tokens[i + 1] == "{" )
					i = readSamples( tokens, i + 2, lip.emphasis, 11 << 8 | 11 ) - 1; // plain Catmull-Rom (CSentence::GetIntensity)
			}
			break;
		}
		at += 8 + size + ( size & 1 );
	}
	return lip;
}

// one span of a curve, p2..p3 with their neighbours, at f 0..1 by Source's interpolator of that type
// (interpolatortypes.cpp Interpolator_CurveInterpolate, mathlib's splines), the value only
float interpolate( int type, CurveSample p1, CurveSample p2, CurveSample p3, CurveSample p4, float f ){
	const auto lerp = [&]( float g ){ return p2.v + ( p3.v - p2.v ) * g; };
	const float dt = p3.t - p2.t;
	if ( type == 1 || type == 7 || type == 8 || type == 9 || type == 10 || type == 0 || type > 15 ) { // Spline_Normalize: neighbours to the span's length in time
		if ( dt != 0 && p1.t != p2.t )
			p1.v = p2.v + ( p1.v - p2.v ) * dt / ( p2.t - p1.t );
		if ( dt != 0 && p4.t != p3.t )
			p4.v = p3.v + ( p4.v - p3.v ) * dt / ( p4.t - p3.t );
	}
	else if ( type == 12 ) { // the same by 2D distance
		const float length = std::hypot( dt, p3.v - p2.v ), l1 = std::hypot( p1.t - p2.t, p1.v - p2.v ), l4 = std::hypot( p4.t - p3.t, p4.v - p3.v );
		p1.v = p2.v + ( l1 > 0 ? ( p1.v - p2.v ) / l1 * length : 0 );
		p4.v = p3.v + ( l4 > 0 ? ( p4.v - p3.v ) / l4 * length : 0 );
	}
	const float a = p1.v, b = p2.v, c = p3.v, d = p4.v, f2 = f * f, f3 = f2 * f;
	switch ( type ) {
	case 2: return lerp( std::sin( float( c_pi ) * f / 2 ) ); // ease in
	case 3: return lerp( 1 - std::sin( float( c_pi ) * f / 2 + float( c_pi ) / 2 ) ); // ease out
	case 4: return lerp( 3 * f2 - 2 * f3 ); // ease in/out
	case 5: return ( f3 * ( -a + 3 * b - 3 * c + d ) + f2 * ( 3 * a - 6 * b + 3 * c ) + f * ( -3 * a + 3 * c ) + a + 4 * b + c ) / 6; // B-spline
	case 6: return lerp( f );
	case 7: case 8: case 9: { // Kochanek-Bartels: tension and continuity 0.77, bias 0, -1 (early), 1 (late)
		const float bias = type == 8 ? -1.f : type == 9 ? 1.f : 0.f, k = 1 - 0.77f;
		const float fa = k * 1.77f * ( 1 + bias ), fb = k * 0.23f * ( 1 - bias ), fc = k * 0.23f * ( 1 + bias ), fd = k * 1.77f * ( 1 - bias );
		return f3 / 2 * ( -fa * a + ( 4 + fa - fb - fc ) * b + ( -4 + fb + fc - fd ) * c + fd * d )
		     + f2 / 2 * ( 2 * fa * a + ( -6 - 2 * fa + 2 * fb + fc ) * b + ( 6 - 2 * fb - fc + fd ) * c - fd * d )
		     + f / 2 * ( -fa * a + ( fa - fb ) * b + fb * c ) + b;
	}
	case 10: return b * ( 2 * f3 - 3 * f2 + 1 ) + c * ( 3 * f2 - 2 * f3 ); // simple cubic
	case 13: return 1.5f * f2 * ( -a + 3 * b - 3 * c + d ) + f * ( 2 * a - 5 * b + 4 * c - d ) + 0.5f * ( c - a ); // the tangent, as Source has it
	case 14: return dt > 0 ? p2.v + ( 1 - std::pow( 0.001f, f ) ) * ( p3.v - p2.v ) : p2.v; // exponential decay
	case 15: return b; // hold
	default: // Catmull-Rom: 0, 1 normalized in time, 11 plain, 12 normalized in length
		return 0.5f * ( f3 * ( -a + 3 * b - 3 * c + d ) + f2 * ( 2 * a - 5 * b + 4 * c - d ) + f * ( c - a ) ) + b;
	}
}
// a curve's value at t of duration as Source evaluates it (choreoevent.cpp CFlexAnimationTrack::GetFracIntensity, and
// CCurveData::GetIntensity for a ramp: its curve types default to the event's, its end neighbours flattened): the samples
// between edges at 0 and duration, worth zero unless set; each span drawn by the out type of its start and the in type
// of its end, cross-faded when they differ; 0..1
float curveAt( const Curve& curve, float t, float duration, float zero, bool ramp = false, int defaultCurve = 0 ){
	if ( curve.samples.empty() )
		return curve.edge[0] ? curve.edgeZero[0] : zero;
	std::vector<CurveSample> s{ { 0, curve.edge[0] ? curve.edgeZero[0] : zero, curve.edge[0] ? curve.edgeCurve[0] : 0 } };
	s.insert( s.end(), curve.samples.begin(), curve.samples.end() );
	s.push_back( { duration, curve.edge[1] ? curve.edgeZero[1] : zero, curve.edge[1] ? curve.edgeCurve[1] : 0 } );
	if ( ramp )
		for ( CurveSample& sample : s )
			if ( sample.curve == 0 )
				sample.curve = defaultCurve;
	std::size_t i = 0; // the span s[i]..s[i + 1] holding t
	while ( i + 2 < s.size() && t >= s[i + 1].t )
		++i;
	CurveSample pre = s[i == 0 ? 0 : i - 1], next = s[std::min( i + 2, s.size() - 1 )];
	if ( ramp && i == 1 )
		pre.t = s[i].t;
	if ( ramp && i + 3 == s.size() )
		next.t = s[i + 1].t;
	const float dt = s[i + 1].t - s[i].t, f = dt > 0 ? std::clamp( ( t - s[i].t ) / dt, 0.f, 1.f ) : 0;
	const int early = s[i].curve & 0xff, later = s[i + 1].curve >> 8 & 0xff;
	float value;
	if ( early == 15 )
		value = s[i].v;
	else if ( later == 15 )
		value = s[i + 1].v;
	else if ( early == later )
		value = interpolate( later, pre, s[i], s[i + 1], next, f );
	else
		value = interpolate( early, pre, s[i], s[i + 1], next, f ) * ( 1 - f ) + interpolate( later, pre, s[i], s[i + 1], next, f ) * f;
	return std::clamp( value, 0.f, 1.f );
}
// an event's intensity at scene time t: its ramp, else 1
float rampAt( const ChoreoEvent& event, float t ){
	return event.ramp.samples.empty() ? 1 : curveAt( event.ramp, t - event.start, event.end - event.start, 0, true, event.defaultCurve );
}

QStringList* g_scenes;
void addScene( const char* name ){
	*g_scenes << name;
}

struct Actor
{
	std::string name;	///< as the scene names it
	std::string resolved;	///< the map's targetname it plays on
	ModelAnimated* model = nullptr;
	Entity* entity = nullptr;
	scene::Path path;	///< in the map, for the dialog's preview
	std::string origin, angles;	///< before the preview walked it (move-to)
};

// what keeps the game from playing the scene as written: one line each, "<start> <type> "<name>": <problem>";
// bad[i]: event i has one (bad.size() == events)
QStringList Choreo_problems( const Choreo& choreo, const std::vector<Actor>& actors, const std::map<std::string, std::string>& soundscripts,
                             bool bound, std::vector<bool>& bad ){
	QStringList problems;
	bad.assign( choreo.events.size(), false );
	const auto lower = []( std::string text ){
		std::transform( text.begin(), text.end(), text.begin(), ::tolower );
		return text;
	};
	std::set<std::string> scripts;
	for ( const auto& [ name, wave ] : soundscripts )
		scripts.insert( lower( name ) );
	if ( choreo.events.empty() )
		problems << "the scene has no events";
	if ( bound ) // the actors are resolved through the selected logic_choreographed_scene
		for ( const Actor& actor : actors )
			if ( actor.resolved.empty() && actor.name[0] == '!' && !string_equal_nocase( actor.name.c_str(), "!player" ) )
				problems << QString( "actor %1: not set on the scene entity (%2)" ).arg( actor.name.c_str() ).arg( actor.name.substr( 1 ).c_str() );
			else if ( actor.entity == nullptr && !actor.resolved.empty() && actor.resolved[0] != '!' )
				problems << QString( "actor %1: no entity named %2 in the map" ).arg( actor.name.c_str() ).arg( actor.resolved.c_str() );
	for ( std::size_t i = 0; i < choreo.events.size(); ++i ) {
		const ChoreoEvent& event = choreo.events[i];
		const auto problem = [&]( const QString& text ){
			problems << QString( "%1 s %2 \"%3\": %4" ).arg( event.start, 0, 'f', 2 ).arg( event.type.c_str() ).arg( event.name.c_str() ).arg( text );
			bad[i] = true;
		};
		const std::string type = lower( event.type );
		const Actor* actor = nullptr;
		for ( const Actor& a : actors )
			if ( string_equal_nocase( a.name.c_str(), event.actor.c_str() ) )
				actor = &a;
		if ( type == "speak" ) {
			if ( event.param.empty() )
				problem( "no sound" );
			else if ( !scripts.contains( lower( event.param ) ) && string_empty( GlobalFileSystem().findFile( ( "sound/" + event.param ).c_str() ) ) )
				problem( QString( "no soundscript or sound/%1" ).arg( event.param.c_str() ) );
			// a line started on the same actor stops the one still playing (one voice channel)
			for ( std::size_t j = 0; j < i; ++j ) {
				const ChoreoEvent& before = choreo.events[j];
				if ( string_equal_nocase( before.type.c_str(), "speak" ) && string_equal_nocase( before.actor.c_str(), event.actor.c_str() ) && before.end > event.start ) {
					problem( QString( "starts while \"%1\" still speaks (it is cut off)" ).arg( before.name.c_str() ) );
					break;
				}
			}
		}
		else if ( type == "gesture" || type == "sequence" ) {
			if ( event.param.empty() )
				problem( "no animation" );
			else if ( actor != nullptr && actor->model != nullptr ) {
				const auto names = actor->model->sequences();
				if ( !names.empty() && std::none_of( names.begin(), names.end(), [&]( const std::string& n ){ return string_equal_nocase( n.c_str(), event.param.c_str() ); } ) )
					problem( QString( "the actor's model has no sequence %1" ).arg( event.param.c_str() ) );
			}
		}
		else if ( ( type == "lookat" || type == "faceto" || type == "moveto" ) && event.param.empty() )
			problem( "no target" );
		if ( type != "speak" && type != "firetrigger" && type != "fireio" && type != "loop" && type != "section" && type != "stoppoint"
		     && type != "interrupt" && type != "permit_responses" && type != "subscene" && event.end <= event.start )
			problem( "no length (end at its start)" );
		if ( actor == nullptr && !event.actor.empty() )
			problem( QString( "actor %1 is not in the scene" ).arg( event.actor.c_str() ) );
	}
	return problems;
}

// a .vcd from what the dialog holds: each actor's events on one channel; what parseVcd reads, written back
// ponytail: channels merged into one, attributes the parser skips (look-at targets' settings, tags, ...) not kept
std::string curveName( int type ){
	static const char* const names[] = { "default", "catmullrom_normalize_x", "easein", "easeout", "easeinout", "bspline", "linear_interp",
	                                     "kochanek", "kochanek_early", "kochanek_late", "simple_cubic", "catmullrom", "catmullrom_normalize",
	                                     "catmullrom_tangent", "exponential_decay", "hold" };
	const auto part = []( int i ){ return std::string( names[std::clamp( i, 0, 15 )] ); };
	return "curve_" + part( type >> 8 ) + "_to_curve_" + part( type & 0xff );
}
std::string writeVcd( const Choreo& choreo ){
	const auto f = []( float v ){ char b[32]; snprintf( b, sizeof( b ), "%.6f", v ); return std::string( b ); };
	const auto q = []( const std::string& s ){ return "\"" + s + "\""; };
	const auto curve = [&]( const Curve& c, const std::string& indent ){
		std::string out;
		for ( int side = 0; side < 2; ++side )
			if ( c.edge[side] )
				out += ( side ? " rightedge " : " leftedge " ) + curveName( c.edgeCurve[side] ) + " " + f( c.edgeZero[side] );
		out += "\n" + indent + "{\n";
		for ( const CurveSample& s : c.samples )
			out += indent + "  " + f( s.t ) + " " + f( s.v ) + ( s.curve != 0 ? " " + q( curveName( s.curve ) ) : "" ) + "\n";
		return out + indent + "}\n";
	};
	const auto event = [&]( const ChoreoEvent& e, const std::string& in ){
		std::string out = in + "event " + e.type + " " + q( e.name ) + "\n" + in + "{\n";
		out += in + "  time " + f( e.start ) + " " + f( e.end ) + "\n";
		out += in + "  param " + q( e.param ) + "\n";
		if ( !e.param2.empty() )
			out += in + "  param2 " + q( e.param2 ) + "\n";
		if ( e.type == "moveto" || e.distance != 0 )
			out += in + "  distancetotarget " + f( e.distance ) + "\n";
		if ( !e.ramp.samples.empty() )
			out += in + "  event_ramp" + curve( e.ramp, in + "  " );
		if ( !e.tracks.empty() ) {
			out += in + "  flexanimations samples_use_time" + ( e.defaultCurve != 0 ? " defaultcurvetype=" + curveName( e.defaultCurve ) : "" ) + "\n" + in + "  {\n";
			for ( const ChoreoTrack& t : e.tracks ) {
				out += in + "    " + q( t.name ) + ( t.active ? "" : " disabled" ) + ( t.combo ? " combo" : "" ) + " range " + f( t.min ) + " " + f( t.max );
				out += curve( t.samples, in + "    " );
				if ( t.combo )
					out += in + "    " + curve( t.balance, in + "    " ).substr( 1 );
			}
			out += in + "  }\n";
		}
		return out + in + "}\n";
	};
	std::string out = "// Choreo version 1\n";
	std::vector<std::string> actors = choreo.actors;
	for ( const ChoreoEvent& e : choreo.events ) {
		if ( e.actor.empty() )
			out += event( e, "" );
		else if ( std::find( actors.begin(), actors.end(), e.actor ) == actors.end() )
			actors.push_back( e.actor );
	}
	for ( const std::string& actor : actors ) {
		out += "actor " + q( actor ) + "\n{\n  channel \"edited\"\n  {\n";
		for ( const ChoreoEvent& e : choreo.events )
			if ( e.actor == actor )
				out += event( e, "    " );
		out += "  }\n}\n\n";
	}
	return out + "fps 60\nsnap off\n";
}
}

ModelAnimated* ModelPreview_animated( const char* path ); // modelwindow.cpp
std::string SoundPicker_dialog( const char* current ); // soundwindow.cpp
// a scene played on the map's actors: what the Choreo Scene dialog previews, and a selected logic_choreographed_scene plays
struct ScenePlayer
{
	Choreo choreo;
	std::vector<Actor> actors;
	std::map<std::string, std::string> soundscripts;
	QProcess player;
	QString temp;

	void resetPoses(){
		for ( const Actor& actor : actors ) {
			if ( actor.model != nullptr )
				actor.model->setPreviewPose( -1, 0 );
			if ( actor.entity != nullptr ) { // where it stood: the preview's walk is not a map change
				if ( actor.origin != actor.entity->getKeyValue( "origin" ) )
					actor.entity->setKeyValue( "origin", actor.origin.c_str() );
				if ( actor.angles != actor.entity->getKeyValue( "angles" ) )
					actor.entity->setKeyValue( "angles", actor.angles.c_str() );
			}
		}
		SceneChangeNotify();
	}
	// a speak event's .wav: its parameter (else name) as a soundscript, or a .wav itself
	std::string speakWave( const ChoreoEvent& event ) const {
		std::string sound = event.param.empty() ? event.name : event.param;
		std::replace( sound.begin(), sound.end(), '\\', '/' );
		if ( string_equal_suffix_nocase( sound.c_str(), ".wav" ) || string_equal_suffix_nocase( sound.c_str(), ".mp3" ) )
			return "sound/" + sound;
		const auto wave = soundscripts.find( sound );
		return wave != soundscripts.end() && !wave->second.empty() ? "sound/" + wave->second : std::string();
	}
	// the actor's face controllers at time t as Source's C_BaseFlex: expressions and flex animation tracks blended in by
	// their intensity, a combo track's balance between its right_ and left_ controller, then the lines' phonemes added,
	// box-filtered and cross-faded into their neighbours, with the line's emphasis picking weak or strong ones
	std::vector<float> faceAt( const Actor& actor, float t ) const {
		std::vector<float> flex;
		const auto controllers = actor.model->flexControllers();
		if ( controllers.empty() )
			return flex;
		flex = actor.model->flexDefaults();
		flex.resize( controllers.size(), 0.f );
		const auto controller = [&]( const std::string& name ) -> float* {
			for ( std::size_t c = 0; c < controllers.size(); ++c )
				if ( string_equal_nocase( controllers[c].c_str(), name.c_str() ) )
					return &flex[c];
			return nullptr;
		};
		const auto set = [&]( const std::string& name, float value, float weight ){
			if ( float* f = controller( name ) )
				*f += ( value - *f ) * std::clamp( weight, 0.f, 1.f );
		};
		const auto setting = []( const Expressions& e, std::string name ) -> const std::vector<std::pair<float, float>>* {
			std::transform( name.begin(), name.end(), name.begin(), ::tolower );
			const auto it = e.settings.find( name );
			return it != e.settings.end() ? &it->second : nullptr;
		};
		const auto apply = [&]( const Expressions& e, const std::string& name, float intensity ){
			if ( const auto* values = setting( e, name ) )
				for ( std::size_t k = 0; k < e.keys.size() && k < values->size(); ++k )
					set( e.keys[k], ( *values )[k].first, ( *values )[k].second * intensity );
		};
		// a phoneme's shape added at scale: C_BaseFlex::AddViseme, ComputeBlendedSetting's emphasis cross-fade
		const auto viseme = [&]( const std::string& name, float scale, float emphasis ){
			const Expressions* classes[3] = { &expressions( "phonemes" ), &expressions( "phonemes_weak" ), &expressions( "phonemes_strong" ) };
			const std::vector<std::pair<float, float>>* shapes[3];
			for ( int i = 0; i < 3; ++i )
				shapes[i] = setting( *classes[i], name );
			if ( shapes[0] == nullptr )
				return;
			float amount[3] = { 2 * emphasis, 0, 0 };
			if ( emphasis > 0.6f && shapes[2] != nullptr ) {
				const float frac = ( 1 - emphasis ) / 0.4f;
				amount[0] = frac * 2 * 0.6f, amount[2] = 1 - frac;
			}
			else if ( emphasis < 0.4f && shapes[1] != nullptr ) {
				const float frac = ( 0.4f - emphasis ) / 0.4f;
				amount[0] = ( 1 - frac ) * 2 * 0.4f, amount[1] = frac;
			}
			else
				amount[0] = 2 * std::clamp( emphasis, 0.4f, 0.6f );
			for ( int i = 0; i < 3; ++i )
				for ( std::size_t k = 0; shapes[i] != nullptr && k < classes[i]->keys.size() && k < shapes[i]->size(); ++k )
					if ( float* f = controller( classes[i]->keys[k] ) )
						*f += amount[i] * scale * ( *shapes[i] )[k].first;
		};
		for ( const ChoreoEvent& event : choreo.events ) {
			if ( event.actor != actor.name || t < event.start || t >= event.end )
				continue;
			const float intensity = rampAt( event, t );
			if ( event.type == "expression" )
				apply( expressions( event.param ), event.param2.empty() ? event.name : event.param2, intensity );
			else if ( event.type == "flexanimation" ) {
				for ( const ChoreoTrack& track : event.tracks ) {
					if ( !track.active )
						continue;
					const float duration = event.end - event.start;
					const float zero = track.min != track.max ? -track.min / ( track.max - track.min ) : 0.f;
					float value = curveAt( track.samples, t - event.start, duration, zero );
					if ( track.min != track.max )
						value = track.min + value * ( track.max - track.min );
					if ( track.combo ) { // CFlexAnimationTrack::GetIntensity: balance over 0.5 fades right_ out, under it left_
						const float balance = curveAt( track.balance, t - event.start, duration, 0.5f );
						set( "right_" + track.name, value * ( balance > 0.5f ? ( 1 - balance ) / 0.5f : 1 ), intensity );
						set( "left_" + track.name, value * ( balance < 0.5f ? balance / 0.5f : 1 ), intensity );
					}
					else
						set( track.name, value, intensity );
				}
			}
		}
		for ( const ChoreoEvent& event : choreo.events ) { // C_BaseFlex::AddVisemesForSentence, after the scene's flex events
			if ( event.actor != actor.name || event.type != "speak" || t < event.start || t >= event.end )
				continue;
			const LipSync& lip = wavLipSync( speakWave( event ) );
			const float at = t - event.start, emphasis = curveAt( lip.emphasis, at, event.end - event.start, 0.5f );
			for ( std::size_t k = 0; k < lip.phonemes.size(); ++k ) {
				const Phoneme& phoneme = lip.phonemes[k];
				float dt = 0.08f; // phonemefilter
				if ( at > phoneme.start && at < phoneme.end && k + 1 < lip.phonemes.size() ) { // cross-fade into the next one
					const Phoneme& next = lip.phonemes[k + 1];
					dt = std::max( dt, std::min( ( next.start == phoneme.end ? next.end : next.start ) - at, phoneme.end - phoneme.start ) );
				}
				const float t1 = ( phoneme.start - at ) / dt, t2 = ( phoneme.end - at ) / dt;
				if ( t1 < 1 && t2 > 0 )
					viseme( phoneme.name, std::min( t2, 1.f ) - std::max( t1, 0.f ), emphasis );
			}
		}
		return flex;
	}
	// move-to: the actor walks from where it stood to each target in turn over the event, stopping its distancetotarget
	// short; it turns toward the way it goes as an NPC does (AI_ClampYaw at CAI_BaseNPC::MaxYawSpeed's 45 per 0.1 s),
	// ending up facing the target
	// ponytail: straight lines at the event's pace, no navigation; one turn rate for every NPC class
	void walk( const Actor& actor, float t ) const {
		Vector3 position, angles( 0, 0, 0 );
		if ( actor.entity == nullptr || !string_parse_vector3( actor.origin.c_str(), position ) )
			return;
		string_parse_vector3( actor.angles.c_str(), angles );
		bool moved = false;
		float yaw = angles.y(), goalYaw = yaw, since = 0; // turning toward goalYaw since then
		const auto turn = [&]( float until ){
			yaw += std::clamp( std::remainder( goalYaw - yaw, 360.f ), -450 * ( until - since ), 450 * ( until - since ) );
			since = until;
		};
		for ( const ChoreoEvent& event : choreo.events ) {
			if ( event.actor != actor.name || event.type != "moveto" || event.start > t )
				continue;
			scene::Instance* instance = findByTargetname( event.param.c_str() );
			Entity* target = instance != nullptr ? Node_getEntity( instance->path().top() ) : nullptr;
			Vector3 goal;
			if ( target == nullptr || !string_parse_vector3( target->getKeyValue( "origin" ), goal ) )
				continue;
			const Vector3 from = position;
			const float flat = vector3_length( Vector3( goal.x() - from.x(), goal.y() - from.y(), 0 ) );
			if ( flat <= std::max( event.distance, 1.f ) ) // there already
				continue;
			moved = true;
			turn( event.start );
			goalYaw = radians_to_degrees( std::atan2( goal.y() - from.y(), goal.x() - from.x() ) );
			const float f = event.end > event.start ? std::clamp( ( t - event.start ) / ( event.end - event.start ), 0.f, 1.f ) : 1.f;
			position = from + ( goal - from ) * ( f * ( 1 - event.distance / flat ) );
		}
		turn( t );
		const std::string origin = moved ? std::to_string( position.x() ) + " " + std::to_string( position.y() ) + " " + std::to_string( position.z() ) : actor.origin;
		const std::string facing = moved ? "0 " + std::to_string( yaw ) + " 0" : actor.angles;
		if ( origin != actor.entity->getKeyValue( "origin" ) )
			actor.entity->setKeyValue( "origin", origin.c_str() );
		if ( facing != actor.entity->getKeyValue( "angles" ) )
			actor.entity->setKeyValue( "angles", facing.c_str() );
	}
	// look-at: the head turned toward the event's target (an actor, a targetname, !player: the 3D view's camera), by its ramp;
	// as the game's head_yaw/head_pitch, limited to what a neck turns (CAI_BaseActor's ±60 yaw, ±45 pitch)
	// ponytail: an actor on the stand-in (not in the map) has no place to look from; the eyes do not follow
	void lookAt( const Actor& actor, float t, PoseLayer& layer ) const {
		Vector3 from, angles( 0, 0, 0 );
		if ( actor.entity == nullptr || !string_parse_vector3( actor.entity->getKeyValue( "origin" ), from ) )
			return;
		string_parse_vector3( actor.entity->getKeyValue( "angles" ), angles );
		from += Vector3( 0, 0, 64 ); // eye height
		for ( const ChoreoEvent& event : choreo.events ) {
			if ( event.actor != actor.name || event.type != "lookat" || t < event.start || t >= event.end )
				continue;
			const std::string& name = event.param;
			Vector3 target;
			bool found = false;
			if ( string_equal_nocase( name.c_str(), "!player" ) && g_pParentWnd != nullptr && g_pParentWnd->GetCamWnd() != nullptr )
				target = Camera_getOrigin( *g_pParentWnd->GetCamWnd() ), found = true;
			else {
				const auto other = std::find_if( actors.begin(), actors.end(), [&]( const Actor& a ){ return a.name == name && a.entity != nullptr; } );
				const std::string resolved = other != actors.end() ? other->resolved : name;
				if ( scene::Instance* instance = findByTargetname( resolved.c_str() ) )
					if ( Entity* entity = Node_getEntity( instance->path().top() ) )
						found = string_parse_vector3( entity->getKeyValue( "origin" ), target ), target += Vector3( 0, 0, other != actors.end() ? 64 : 0 );
			}
			if ( !found )
				continue;
			const Vector3 d = target - from;
			const float yaw = std::remainder( radians_to_degrees( std::atan2( d.y(), d.x() ) ) - angles.y(), 360.f );
			const float pitch = -radians_to_degrees( std::atan2( d.z(), std::sqrt( d.x() * d.x() + d.y() * d.y() ) ) );
			const float w = rampAt( event, t );
			layer.headYaw = std::clamp( yaw, -60.f, 60.f ) * w;
			layer.headPitch = std::clamp( pitch, -45.f, 45.f ) * w;
		}
	}
	// the scene's actors on the map: !target1..8 from the scene entity's target1..8, other names as targetnames
	void bind( const Entity* sceneEntity ){
		actors.clear();
		for ( const std::string& name : choreo.actors ) {
			Actor& actor = actors.emplace_back();
			actor.name = name;
			if ( string_equal_prefix_nocase( name.c_str(), "!target" ) )
				actor.resolved = sceneEntity != nullptr ? sceneEntity->getKeyValue( ( "target" + name.substr( 7 ) ).c_str() ) : "";
			else if ( name[0] != '!' )
				actor.resolved = name;
			if ( scene::Instance* instance = findByTargetname( actor.resolved.c_str() ) ) {
				actor.model = modelUnder( instance->path() );
				if ( ( actor.entity = Node_getEntity( instance->path().top() ) ) ) {
					actor.origin = actor.entity->getKeyValue( "origin" );
					actor.angles = actor.entity->getKeyValue( "angles" );
				}
				actor.path = instance->path();
			}
		}
	}
	// the actors at `to` (walking: move-to moves them, writing their origin; reset by resetPoses)
	void poseActors( float to, bool walking = true ){
		for ( const Actor& actor : actors ) {
			if ( walking )
				walk( actor, to );
			if ( actor.model == nullptr )
				continue;
			const auto names = actor.model->sequences();
			int sequence = actor.model->currentSequence();
			float at = to;
			// the sequence playing then, and a gesture over it as a layer (added if delta) faded by its ramp
			PoseLayer gesture;
			const auto named = [&]( const ChoreoEvent& event ){
				for ( std::size_t s = 0; s < names.size(); ++s )
					if ( string_equal_nocase( names[s].c_str(), ( event.param.empty() ? event.name : event.param ).c_str() ) )
						return int( s );
				return -1;
			};
			for ( const ChoreoEvent& event : choreo.events )
				if ( event.actor == actor.name && event.start <= to && to < event.end ) {
					const int s = named( event );
					if ( s < 0 )
						continue;
					if ( event.type == "sequence" )
						sequence = s, at = to - event.start;
					else if ( event.type == "gesture" )
						gesture = { s, to - event.start, std::clamp( std::min( to - event.start, event.end - to ) / 0.2f, 0.f, 1.f ) }; // ponytail: a 0.2 s fade in and out, not the event's own ramp
				}
			if ( sequence < 0 && gesture.sequence >= 0 )
				std::swap( sequence, gesture.sequence ), at = gesture.time;
			lookAt( actor, to, gesture );
			if ( sequence >= 0 ) {
				// Source's flex delay (C_BaseFlex::RunFlexDelay): weights eased toward by 0.8 per 0.033 s, sampled back in time
				// so scrubbing gives the same face; ponytail: the controllers are eased, the game eases the rules' outputs
				std::vector<float> delayed;
				float sum = 0;
				for ( int k = 0; k < 12; ++k ) {
					const float w = 0.2f * std::pow( 0.8f, float( k ) );
					const std::vector<float> f = faceAt( actor, std::max( to - k * 0.033f, 0.f ) );
					delayed.resize( f.size(), 0.f );
					for ( std::size_t i = 0; i < f.size(); ++i )
						delayed[i] += f[i] * w;
					sum += w;
				}
				for ( float& d : delayed )
					d /= sum;
				actor.model->setPreviewPose( sequence, at, faceAt( actor, to ), gesture, delayed );
			}
		}
	}
	// the speak lines starting after from, up to to, played (from < 0: none, a jump); the last one
	const ChoreoEvent* speakBetween( float from, float to ){
		const ChoreoEvent* spoken = nullptr;
		for ( const ChoreoEvent& event : choreo.events ) {
			if ( event.type == "speak" && from >= 0 && from < event.start && event.start <= to ) {
				spoken = &event;
				// from the speaker, at the event's soundlevel (param2, SNDLVL_TALKING without one: CSceneEntity's speak)
				Vector3 origin;
				const auto speaker = std::find_if( actors.begin(), actors.end(), [&]( const Actor& actor ){ return actor.name == event.actor && actor.entity != nullptr; } );
				const bool placed = speaker != actors.end() && string_parse_vector3( speaker->entity->getKeyValue( "origin" ), origin );
				const int soundlevel = std::atoi( event.param2.c_str() );
				// heard as from the speaker only when the 3D view's camera is near it: a preview is listened to, not walked to
				const bool near = placed && g_pParentWnd != nullptr && g_pParentWnd->GetCamWnd() != nullptr
				               && vector3_length( Camera_getOrigin( *g_pParentWnd->GetCamWnd() ) - origin ) < 512;
				Sound_play( player, temp, speakWave( event ), QString(), 1, 1, near ? &origin : nullptr, soundlevel != 0 ? soundlevel : 80 );
			}
		}
		return spoken;
	}
};

// a selected logic_choreographed_scene plays its SceneFile on its actors in the views, looping with a second's pause,
// its lines heard once a loop
// ponytail: the actors stay where they stand (move-to is not walked: that writes their origin); one scene at a time
namespace {
std::unique_ptr<ScenePlayer> g_selectedScene;
std::string g_selectedSceneKey; // what plays: the entity and its keys, so editing them restarts it
}
void ChoreoScenes_stop(){
	static_cast<void>( std::exchange( g_selectedSceneKey, std::string() ) );
	if ( g_selectedScene == nullptr )
		return;
	if ( g_selectedScene->player.state() != QProcess::NotRunning ) {
		g_selectedScene->player.kill();
		g_selectedScene->player.waitForFinished( 500 );
	}
	g_selectedScene->resetPoses();
	if ( !g_selectedScene->temp.isEmpty() )
		QFile::remove( g_selectedScene->temp );
	g_selectedScene.reset();
}
static void ChoreoScenes_update();
void ChoreoScenes_selectionChanged(){ // called before the selection list has the change: read once it has, once per burst
	static bool queued = false;
	if ( !std::exchange( queued, true ) )
		QTimer::singleShot( 0, []{ queued = false; ChoreoScenes_update(); } );
}
static void ChoreoScenes_update(){
	static QTimer* timer = nullptr;
	static QElapsedTimer clock;
	static float last = -1;
	const Entity* entity = GlobalSelectionSystem().countSelected() == 1 ? selectedEntity() : nullptr;
	if ( entity != nullptr && ( !string_equal_nocase( entity->getClassName(), "logic_choreographed_scene" ) || string_empty( entity->getKeyValue( "SceneFile" ) ) ) )
		entity = nullptr;
	std::string key;
	if ( entity != nullptr ) {
		key = std::to_string( reinterpret_cast<std::uintptr_t>( entity ) ) + entity->getKeyValue( "SceneFile" );
		for ( int i = 1; i <= 8; ++i )
			key += std::string( "|" ) + entity->getKeyValue( ( "target" + std::to_string( i ) ).c_str() );
	}
	if ( key == g_selectedSceneKey )
		return;
	if ( timer != nullptr )
		timer->stop();
	ChoreoScenes_stop();
	if ( entity == nullptr )
		return;
	g_selectedSceneKey = key;

	std::string file = entity->getKeyValue( "SceneFile" );
	std::replace( file.begin(), file.end(), '\\', '/' );
	if ( string_equal_prefix_nocase( file.c_str(), "scenes/" ) )
		file.erase( 0, 7 );
	auto player = std::make_unique<ScenePlayer>();
	player->choreo = loadScene( file );
	if ( player->choreo.events.empty() ) {
		globalWarningStream() << "logic_choreographed_scene: no scene " << Quoted( entity->getKeyValue( "SceneFile" ) ) << '\n';
		return;
	}
	static const auto soundscripts = SoundScripts_load();
	player->soundscripts = soundscripts;
	player->bind( entity );
	globalOutputStream() << "logic_choreographed_scene: playing " << entity->getKeyValue( "SceneFile" ) << " (" << player->choreo.duration << " s)\n";
	for ( const Actor& actor : player->actors )
		globalOutputStream() << "  " << actor.name.c_str() << ( actor.resolved.empty() || actor.resolved == actor.name ? "" : " -> " + actor.resolved ).c_str()
		                     << ( actor.model != nullptr ? ": in the map\n" : ": not found in the map\n" );
	g_selectedScene = std::move( player );

	if ( timer == nullptr ) {
		timer = new QTimer( MainFrame_getWindow() );
		QObject::connect( timer, &QTimer::timeout, []{
			if ( g_selectedScene == nullptr ) {
				timer->stop();
				return;
			}
			const float length = g_selectedScene->choreo.duration + 1;
			const float t = std::fmod( clock.elapsed() / 1000.f, length );
			if ( t < last ) // round again: its first lines too
				last = -0.001f;
			g_selectedScene->poseActors( std::min( t, g_selectedScene->choreo.duration ), false );
			g_selectedScene->speakBetween( last, t );
			last = t;
			SceneChangeNotify();
		} );
	}
	last = -0.001f;
	clock.start();
	timer->start( 40 );
}

// the scene as Faceposer shows it: per actor a row for each channel, an event a bar from its start to its end;
// bars are dragged (their ends: their times), double-clicks add (on a channel) or edit (on an event)
static const char* const c_timelineChannels[] = { "Speech", "Gestures", "Sequences", "Expressions", "Facing", "Move", "Other" };
static const char* const c_timelineTypes[] = { "speak", "gesture", "sequence", "expression", "lookat", "moveto", "firetrigger" };
static int timelineChannel( const std::string& type ){
	if ( type == "speak" ) return 0;
	if ( type == "gesture" ) return 1;
	if ( type == "sequence" ) return 2;
	if ( type == "expression" || type == "flexanimation" ) return 3;
	if ( type == "lookat" || type == "face" ) return 4;
	if ( type == "moveto" ) return 5;
	return 6;
}
class ChoreoTimeline : public QWidget
{
public:
	Choreo* choreo = nullptr;
	float time = 0;
	int selected = -1;
	std::function<void(float)> seek;	///< clicked or scrubbed to
	std::function<void(int)> select, edit, remove;
	std::function<void()> moved;	///< an event dragged to new times
	std::function<void(const std::string&, const std::string&, float)> add;	///< actor, event type, time
	ChoreoTimeline(){
		setMouseTracking( true );
		setFocusPolicy( Qt::ClickFocus );
		setToolTip( "Drag an event to move it, its ends to change its times (Shift: no 0.05 s snapping). Double-click a channel to add an event there, "
		            "an event to edit it; right-click for more. Delete removes the selected event. Cmd+scroll zooms, sideways scroll pans." );
	}
	void refresh(){
		if ( choreo == nullptr || selected >= int( choreo->events.size() ) )
			selected = -1;
		layoutRows();
		setMinimumHeight( m_height );
		update();
	}
private:
	static constexpr int c_label = 96, c_ruler = 22, c_header = 18, c_lane = 18;
	struct Row { std::string actor; int channel; int y, h; };	///< channel -1: the actor's header
	std::vector<Row> m_rows;
	std::vector<int> m_eventY;	///< per event: its lane's top
	int m_height = c_ruler;
	float m_zoom = 1, m_offset = 0;
	enum Drag { None, Scrub, Move, Left, Right } m_drag = None;
	float m_dragTime = 0, m_dragStart = 0, m_dragEnd = 0;
	bool m_dragged = false;

	float span() const { return std::max( choreo != nullptr ? choreo->duration : 0.f, 1.f ) + 0.5f; }
	float pps() const { return std::max( 1.f, float( width() - c_label - 8 ) / span() * m_zoom ); }
	int xAt( float t ) const { return c_label + int( ( t - m_offset ) * pps() ); }
	float timeAt( int x ) const { return m_offset + ( x - c_label ) / pps(); }
	void clampOffset(){ m_offset = std::clamp( m_offset, 0.f, std::max( 0.f, span() - span() / m_zoom ) ); }

	void layoutRows(){
		m_rows.clear();
		m_eventY.assign( choreo != nullptr ? choreo->events.size() : 0, -1 );
		int y = c_ruler;
		if ( choreo == nullptr ) {
			m_height = y;
			return;
		}
		std::vector<std::string> actors = choreo->actors;
		for ( const ChoreoEvent& event : choreo->events )
			if ( std::find( actors.begin(), actors.end(), event.actor ) == actors.end() )
				actors.push_back( event.actor );
		std::vector<int> order( choreo->events.size() );
		std::iota( order.begin(), order.end(), 0 );
		std::stable_sort( order.begin(), order.end(), [this]( int a, int b ){ return choreo->events[a].start < choreo->events[b].start; } );
		for ( const std::string& actor : actors ) {
			m_rows.push_back( { actor, -1, y, c_header } );
			y += c_header;
			for ( int channel = 0; channel < 7; ++channel ) {
				std::vector<float> laneEnds; // overlapping events: stacked in lanes
				for ( const int i : order ) {
					const ChoreoEvent& event = choreo->events[i];
					if ( event.actor != actor || timelineChannel( event.type ) != channel )
						continue;
					const float end = std::max( event.end, event.start + 8 / pps() );
					std::size_t lane = 0;
					while ( lane < laneEnds.size() && laneEnds[lane] > event.start + 1e-4f )
						++lane;
					if ( lane == laneEnds.size() )
						laneEnds.push_back( end );
					laneEnds[lane] = end;
					m_eventY[i] = y + 2 + int( lane ) * c_lane;
				}
				const int h = int( std::max<std::size_t>( 1, laneEnds.size() ) ) * c_lane + 4;
				m_rows.push_back( { actor, channel, y, h } );
				y += h;
			}
		}
		m_height = y + 4;
	}
	QRect bar( int i ) const {
		const ChoreoEvent& event = choreo->events[i];
		const int x0 = xAt( event.start ), x1 = xAt( event.end );
		return x1 - x0 < 6 ? QRect( x0 - 3, m_eventY[i], 7, c_lane - 3 ) : QRect( x0, m_eventY[i], x1 - x0, c_lane - 3 );
	}
	int hit( const QPoint& pos, Drag& drag ) const {
		for ( int i = int( m_eventY.size() ) - 1; i >= 0; --i ) {
			if ( m_eventY[i] < 0 )
				continue;
			const QRect r = bar( i );
			if ( !r.adjusted( -3, 0, 3, 0 ).contains( pos ) )
				continue;
			drag = r.width() < 14 ? Move : std::abs( pos.x() - r.left() ) <= 4 ? Left : std::abs( pos.x() - r.right() ) <= 4 ? Right : Move;
			return i;
		}
		return -1;
	}
	const Row* rowAt( int y ) const {
		for ( const Row& row : m_rows )
			if ( y >= row.y && y < row.y + row.h )
				return &row;
		return nullptr;
	}

protected:
	void resizeEvent( QResizeEvent* ) override { refresh(); }
	void paintEvent( QPaintEvent* ) override {
		QPainter p( this );
		p.fillRect( rect(), QColor( 40, 40, 44 ) );
		p.fillRect( 0, 0, c_label, height(), QColor( 52, 52, 58 ) );
		p.fillRect( 0, 0, width(), c_ruler, QColor( 60, 60, 66 ) );
		if ( choreo == nullptr )
			return;
		static const QColor colours[] = { { 90, 150, 225 }, { 230, 150, 60 }, { 190, 100, 210 }, { 215, 85, 85 }, { 80, 185, 120 }, { 195, 190, 80 }, { 150, 150, 150 } };
		// rows: the actor, its channels
		for ( const Row& row : m_rows ) {
			p.setPen( QColor( 70, 70, 78 ) );
			p.drawLine( 0, row.y + row.h - 1, width(), row.y + row.h - 1 );
			if ( row.channel < 0 ) {
				p.fillRect( 0, row.y, width(), row.h, QColor( 58, 66, 80 ) );
				QFont font = p.font();
				font.setBold( true );
				p.setFont( font );
				p.setPen( QColor( 120, 190, 255 ) );
				p.drawText( 6, row.y, width(), row.h, Qt::AlignVCenter, row.actor.empty() ? "(scene events: no actor)" : row.actor.c_str() );
				font.setBold( false );
				p.setFont( font );
			}
			else {
				p.setPen( QColor( 190, 190, 170 ) );
				p.drawText( 12, row.y, c_label - 14, row.h, Qt::AlignVCenter, c_timelineChannels[row.channel] );
			}
		}
		p.setClipRect( c_label, 0, width() - c_label, height() );
		// the ruler: a step 60 px or more apart
		float step = 0.05f;
		for ( const float s : { 0.05f, 0.1f, 0.25f, 0.5f, 1.f, 2.f, 5.f, 10.f, 30.f, 60.f } )
			if ( ( step = s ) * pps() >= 60 )
				break;
		for ( float t = std::floor( m_offset / step ) * step; xAt( t ) < width(); t += step ) {
			p.setPen( QColor( 64, 64, 70 ) );
			p.drawLine( xAt( t ), c_ruler, xAt( t ), height() );
			p.setPen( QColor( 210, 210, 210 ) );
			p.drawLine( xAt( t ), c_ruler - 6, xAt( t ), c_ruler );
			p.drawText( xAt( t ) + 3, 0, 60, c_ruler - 4, Qt::AlignVCenter, QString::number( t, 'f', step < 1 ? 2 : 0 ) );
		}
		p.setPen( QPen( QColor( 150, 150, 170 ), 1, Qt::DashLine ) );
		p.drawLine( xAt( choreo->duration ), c_ruler, xAt( choreo->duration ), height() );
		// the events
		for ( int i = 0; i < int( m_eventY.size() ); ++i ) {
			if ( m_eventY[i] < 0 )
				continue;
			const ChoreoEvent& event = choreo->events[i];
			const QColor colour = colours[timelineChannel( event.type )];
			const QRect r = bar( i );
			p.fillRect( r, i == selected ? colour.lighter( 135 ) : colour );
			p.setPen( i == selected ? QPen( Qt::white, 2 ) : QPen( colour.darker( 160 ) ) );
			p.drawRect( r );
			const std::string& text = event.name.empty() || event.name == "event" ? event.param : event.name;
			p.setPen( Qt::black );
			p.drawText( r.adjusted( 4, 0, 400, 0 ), Qt::AlignVCenter, text.c_str() );
		}
		// now
		p.setPen( QPen( QColor( 255, 70, 70 ), 2 ) );
		p.drawLine( xAt( time ), 0, xAt( time ), height() );
	}
	void mousePressEvent( QMouseEvent* event ) override {
		const QPoint pos = event->position().toPoint();
		if ( choreo == nullptr || pos.x() < c_label )
			return;
		Drag drag = None;
		const int i = hit( pos, drag );
		if ( event->button() == Qt::RightButton ) {
			QMenu menu( this );
			if ( i >= 0 ) {
				selected = i;
				update();
				menu.addAction( "Edit Event...", [this, i]{ if ( edit ) edit( i ); } );
				menu.addAction( "Delete Event", [this, i]{ if ( remove ) remove( i ); } );
			}
			else if ( const Row* row = rowAt( pos.y() ); row != nullptr && row->channel >= 0 ) {
				const std::string actor = row->actor, type = c_timelineTypes[row->channel];
				const float at = std::max( 0.f, std::round( timeAt( pos.x() ) / 0.05f ) * 0.05f );
				menu.addAction( QString( "Add %1 Event Here..." ).arg( type.c_str() ), [this, actor, type, at]{ if ( add ) add( actor, type, at ); } );
			}
			if ( !menu.isEmpty() )
				menu.exec( event->globalPosition().toPoint() );
			return;
		}
		if ( event->button() != Qt::LeftButton )
			return;
		m_dragged = false;
		m_dragTime = timeAt( pos.x() );
		if ( i >= 0 ) {
			selected = i;
			m_drag = drag;
			m_dragStart = choreo->events[i].start, m_dragEnd = choreo->events[i].end;
			if ( select )
				select( i );
			update();
			return;
		}
		m_drag = Scrub;
		if ( seek )
			seek( std::clamp( m_dragTime, 0.f, choreo->duration ) );
	}
	void mouseMoveEvent( QMouseEvent* event ) override {
		const QPoint pos = event->position().toPoint();
		if ( choreo == nullptr )
			return;
		if ( m_drag == None ) {
			Drag drag = None;
			setCursor( hit( pos, drag ) >= 0 && ( drag == Left || drag == Right ) ? Qt::SizeHorCursor : Qt::ArrowCursor );
			return;
		}
		if ( m_drag == Scrub ) {
			if ( seek )
				seek( std::clamp( timeAt( pos.x() ), 0.f, choreo->duration ) );
			return;
		}
		if ( selected < 0 )
			return;
		const auto snap = [event]( float t ){ return event->modifiers() & Qt::ShiftModifier ? t : std::round( t / 0.05f ) * 0.05f; };
		const float delta = timeAt( pos.x() ) - m_dragTime;
		ChoreoEvent& e = choreo->events[selected];
		if ( m_drag == Move ) {
			e.start = std::max( 0.f, snap( m_dragStart + delta ) );
			e.end = e.start + ( m_dragEnd - m_dragStart );
		}
		else if ( m_drag == Left )
			e.start = std::clamp( snap( m_dragStart + delta ), 0.f, e.end );
		else
			e.end = std::max( e.start, snap( m_dragEnd + delta ) );
		m_dragged = true;
		layoutRows();
		update();
		QToolTip::showText( event->globalPosition().toPoint(), QString( "%1 – %2 s" ).arg( e.start, 0, 'f', 2 ).arg( e.end, 0, 'f', 2 ), this );
	}
	void mouseReleaseEvent( QMouseEvent* ) override {
		const bool dragged = m_dragged;
		m_drag = None, m_dragged = false;
		if ( dragged && moved )
			moved();
	}
	void mouseDoubleClickEvent( QMouseEvent* event ) override {
		const QPoint pos = event->position().toPoint();
		if ( choreo == nullptr || pos.x() < c_label || event->button() != Qt::LeftButton )
			return;
		Drag drag = None;
		if ( const int i = hit( pos, drag ); i >= 0 ) {
			if ( edit )
				edit( i );
		}
		else if ( const Row* row = rowAt( pos.y() ); row != nullptr && row->channel >= 0 && add )
			add( row->actor, c_timelineTypes[row->channel], std::max( 0.f, std::round( timeAt( pos.x() ) / 0.05f ) * 0.05f ) );
	}
	void keyPressEvent( QKeyEvent* event ) override {
		if ( ( event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace ) && selected >= 0 && remove )
			remove( selected );
		else
			QWidget::keyPressEvent( event );
	}
	void wheelEvent( QWheelEvent* event ) override {
		const QPoint delta = event->angleDelta();
		if ( event->modifiers() & Qt::ControlModifier ) { // zoomed about the pointer
			const float at = timeAt( int( event->position().x() ) );
			m_zoom = std::clamp( m_zoom * std::pow( 1.0015f, float( delta.y() ) ), 1.f, 200.f );
			m_offset = at - ( float( event->position().x() ) - c_label ) / pps();
		}
		else if ( delta.x() != 0 )
			m_offset -= delta.x() * 0.5f / pps();
		else {
			event->ignore(); // up and down: the scroll area's
			return;
		}
		clampOffset();
		refresh();
		event->accept();
	}
};

void ChoreoScene_dialog(){
	ChoreoScene_run( nullptr );
}
// pick: SceneFile's value when the dialog picks a scene for it (its button takes the listed one), else nullptr
std::string ChoreoScene_run( const char* pick ){
	std::string picked;
	ChoreoScenes_stop(); // the dialog plays the scene itself
	scene::Path scenePath;
	Entity* sceneEntity = selectedEntity( &scenePath );
	if ( sceneEntity != nullptr && !string_equal_nocase( sceneEntity->getClassName(), "logic_choreographed_scene" ) )
		sceneEntity = nullptr;

	QStringList scenes;
	g_scenes = &scenes;
	GlobalFileSystem().forEachFile( "scenes/", "vcd", makeCallbackF( addScene ), 99 );
	scenes.removeDuplicates();
	scenes << imageOnlyScenes( scenes ); // compiled only: named by the map's entities
	scenes.sort( Qt::CaseInsensitive );
	if ( scenes.isEmpty() ) {
		globalWarningStream() << "Choreo Scene: no scenes/*.vcd in this game\n";
		return picked;
	}
	const auto soundscripts = SoundScripts_load();

	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( "Choreo Scene" );
	dialog.resize( 1100, 680 );
	auto *vbox = new QVBoxLayout( &dialog );
	auto *splitter = new QSplitter;
	vbox->addWidget( splitter, 1 );
	auto *left = new QWidget;
	auto *leftBox = new QVBoxLayout( left );
	leftBox->setContentsMargins( 0, 0, 0, 0 );
	auto *filter = new QLineEdit;
	filter->setPlaceholderText( "Filter" );
	filter->setClearButtonEnabled( true );
	auto *list = new QListWidget;
	list->addItems( scenes );
	leftBox->addWidget( filter );
	leftBox->addWidget( list, 1 );
	splitter->addWidget( left );
	auto *right = new QWidget;
	auto *rightBox = new QVBoxLayout( right );
	rightBox->setContentsMargins( 0, 0, 0, 0 );
	auto *actorsLabel = new QLabel;
	actorsLabel->setWordWrap( true );
	actorsLabel->setTextInteractionFlags( Qt::TextSelectableByMouse );
	auto *events = new QTreeWidget;
	events->setHeaderLabels( { "Start", "End", "Actor", "Event", "Name", "Parameter" } );
	events->setRootIsDecorated( false );
	events->setUniformRowHeights( true );
	events->header()->setSectionResizeMode( QHeaderView::ResizeToContents );
	rightBox->addWidget( actorsLabel );
	auto *problemsLabel = new QLabel; // what would keep the game from playing it
	problemsLabel->setWordWrap( true );
	problemsLabel->setTextInteractionFlags( Qt::TextSelectableByMouse );
	problemsLabel->setStyleSheet( "color: #ff8a65;" );
	problemsLabel->hide();
	rightBox->addWidget( problemsLabel );
	auto *eventsSplit = new QSplitter( Qt::Vertical );
	scene::Path previewPath; // the first actor found in the map
	std::string standinPath; // none in the map: the stand-in model the actors play on
	auto *previews = new QStackedWidget;
	previews->addWidget( ModelPreview_create( [&previewPath]{ return previewPath; } ) );
	previews->addWidget( ModelPathPreview_create( [&standinPath]{ return standinPath; } ) );
	auto *timeline = new ChoreoTimeline;
	auto *timelineScroll = new QScrollArea;
	timelineScroll->setWidget( timeline );
	timelineScroll->setWidgetResizable( true );
	timelineScroll->setHorizontalScrollBarPolicy( Qt::ScrollBarAlwaysOff );
	auto *eventTabs = new QTabWidget; // the events as a timeline, or as a list
	eventTabs->addTab( timelineScroll, "Timeline" );
	eventTabs->addTab( events, "List" );
	eventsSplit->addWidget( previews );
	eventsSplit->addWidget( eventTabs );
	eventsSplit->setSizes( { 300, 330 } );
	rightBox->addWidget( eventsSplit, 1 );
	auto *editRow = new QHBoxLayout;
	auto *addEvent = new QPushButton( "Add Event" ), *deleteEvent = new QPushButton( "Delete Event" );
	auto *newScene = new QPushButton( "New Scene..." ), *saveScene = new QPushButton( "Save" ); // in the bottom row; "Save*" with edits
	saveScene->setShortcut( QKeySequence::Save );
	saveScene->setToolTip( "Write the scene to scenes/<name>.vcd in the game folder (Cmd+S)" );
	editRow->addWidget( addEvent );
	editRow->addWidget( deleteEvent );
	editRow->addStretch( 1 );
	editRow->addWidget( newScene );
	rightBox->addLayout( editRow );
	auto *standinRow = new QHBoxLayout;
	auto *standin = new QLineEdit( "models/humans/scientist.mdl" );
	auto *standinPick = new QPushButton( "..." );
	standinPick->setFixedWidth( 32 );
	standinRow->addWidget( new QLabel( "Actors not in the map play on:" ) );
	standinRow->addWidget( standin, 1 );
	standinRow->addWidget( standinPick );
	rightBox->addLayout( standinRow );
	events->setEditTriggers( QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed );
	events->setToolTip( "Double-click a cell to edit it: times in seconds; Event is speak, sequence, gesture, expression, moveto, flexanimation..." );
	auto *timeRow = new QHBoxLayout;
	auto *slider = new QSlider( Qt::Horizontal );
	auto *timeLabel = new QLabel;
	timeLabel->setMinimumWidth( 120 );
	auto *play = new QPushButton( "Play" );
	play->setCheckable( true );
	timeRow->addWidget( slider, 1 );
	timeRow->addWidget( timeLabel );
	timeRow->addWidget( play );
	rightBox->addLayout( timeRow );
	auto *line = new QLabel;
	rightBox->addWidget( line );
	splitter->addWidget( right );
	splitter->setStretchFactor( 1, 1 );
	splitter->setSizes( { 340, 700 } );
	auto *note = new QLabel( "Timeline: drag an event to move it, its ends to change its times; double-click a channel to add an event there, an event to edit it; right-click for more; Cmd+scroll zooms. "
	                         "List: double-click an event's cells to edit them. Add/Delete Event, New Scene; Save Scene writes scenes/<name>.vcd into the game folder. "
	                         "Preview: sequences (else gestures) play on the actors' models, the rest of the time they idle; faces follow "
	                         "expressions, flex tracks and the lines' lip sync; look-at turns the head; move-to walks the actor to its target; speak lines are heard. "
	                         "Click an event to play it. Face (turning the body) is not shown; actors on the stand-in do not look." );
	note->setWordWrap( true );
	vbox->addWidget( note );
	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Close );
	auto *assign = buttons->addButton( pick != nullptr ? "Use This Scene" : "Set SceneFile of the selected scene entity", QDialogButtonBox::ActionRole );
	assign->setEnabled( pick != nullptr || sceneEntity != nullptr );
	buttons->addButton( saveScene, QDialogButtonBox::ActionRole );
	saveScene->setAutoDefault( false );
	vbox->addWidget( buttons );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );

	ScenePlayer playback;
	playback.soundscripts = soundscripts;
	Choreo& choreo = playback.choreo;
	timeline->choreo = &choreo;
	std::vector<Actor>& actors = playback.actors;
	QProcess& player = playback.player;
	QTimer timer;
	float time = 0;

	// the actors at `to`; speak lines starting after `from` are played (from < 0: none, a jump)
	float playUntil = -1; // playing one clicked event: stop at its end
	const auto showTime = [&]( float to, float from ){
		time = to;
		timeline->time = to;
		timeline->update();
		timeLabel->setText( QString( "%1 / %2 s" ).arg( to, 0, 'f', 2 ).arg( choreo.duration, 0, 'f', 2 ) );
		playback.poseActors( to );
		const QTreeWidgetItem* current = nullptr;
		for ( int i = 0; i < int( choreo.events.size() ); ++i )
			if ( choreo.events[i].start <= to )
				current = events->topLevelItem( i );
		if ( const ChoreoEvent* event = playback.speakBetween( from, to ) )
			line->setText( QString( "%1: %2" ).arg( event->actor.c_str(), ( event->param.empty() ? event->name : event->param ).c_str() ) );
		if ( current != nullptr ) {
			events->setCurrentItem( const_cast<QTreeWidgetItem*>( current ) );
			events->scrollToItem( current );
		}
		SceneChangeNotify();
	};
	const auto stop = [&]{
		timer.stop();
		playUntil = -1;
		play->setChecked( false );
		play->setText( "Play" );
		if ( player.state() != QProcess::NotRunning ) {
			player.kill();
			player.waitForFinished( 500 );
		}
	};
	QString sceneName;
	bool dirty = false;
	const auto checkProblems = [&]{ // listed above the events; their rows red, the problem as tooltip
		std::vector<bool> bad;
		const QStringList problems = Choreo_problems( choreo, actors, soundscripts, sceneEntity != nullptr, bad );
		problemsLabel->setText( "Problems:\n" + problems.join( '\n' ) );
		problemsLabel->setVisible( !problems.isEmpty() );
		const QSignalBlocker block( events );
		for ( int i = 0; i < events->topLevelItemCount() && i < int( bad.size() ); ++i )
			for ( int c = 0; c < events->columnCount(); ++c ) {
				events->topLevelItem( i )->setForeground( c, bad[i] ? QBrush( QColor( 0xff, 0x8a, 0x65 ) ) : QBrush() );
				events->topLevelItem( i )->setToolTip( c, bad[i] ? problems.filter( QString( "%1 s %2 \"%3\"" ).arg( choreo.events[i].start, 0, 'f', 2 ).arg( choreo.events[i].type.c_str() ).arg( choreo.events[i].name.c_str() ) ).join( '\n' ) : QString() );
			}
	};
	const auto fillTree = [&]{ // the event list and the timeline from the scene
		const QSignalBlocker block( events );
		events->clear();
		for ( const ChoreoEvent& event : choreo.events ) {
			auto *item = new QTreeWidgetItem( { QString::number( event.start, 'f', 2 ), QString::number( event.end, 'f', 2 ),
			                                    event.actor.c_str(), event.type.c_str(), event.name.c_str(), event.param.c_str() } );
			item->setFlags( item->flags() | Qt::ItemIsEditable );
			events->addTopLevelItem( item );
		}
		timeline->refresh();
	};
	const auto fill = [&]( const QString& name ){
		stop();
		playback.resetPoses();
		sceneName = name;
		const QSignalBlocker block( events );
		fillTree();
		previewPath = scene::Path();
		standinPath.clear();
		playback.bind( sceneEntity );
		QStringList found;
		for ( Actor& actor : actors ) {
			const std::string& name = actor.name;
			if ( previewPath.empty() && actor.model != nullptr )
				previewPath = actor.path;
			const bool inMap = actor.model != nullptr;
			if ( !inMap && !standin->text().trimmed().isEmpty() ) { // the stand-in, shared by all such actors
				standinPath = standin->text().trimmed().toStdString();
				actor.model = ModelPreview_animated( standinPath.c_str() );
			}
			found << QString( "%1%2: %3" ).arg( name.c_str() )
			         .arg( actor.resolved.empty() || actor.resolved == name ? QString() : QString( " → " ) + actor.resolved.c_str() )
			         .arg( inMap ? "in the map" : actor.model != nullptr ? "<i>on the stand-in</i>" : actor.resolved.empty() ? "<i>unresolved</i>" : "<i>not in the map</i>" );
		}
		previews->setCurrentIndex( previewPath.empty() ? 1 : 0 );
		actorsLabel->setText( QString( "<b>%1</b>  (%2 s)<br>%3" ).arg( name ).arg( choreo.duration, 0, 'f', 2 ).arg( found.join( "<br>" ) ) );
		line->clear();
		slider->setRange( 0, int( choreo.duration * 100 ) );
		slider->setValue( 0 );
		showTime( 0, -1 );
		checkProblems();
	};
	const auto save = [&]{
		if ( sceneName.isEmpty() )
			return;
		QString file = sceneName;
		if ( !file.endsWith( ".vcd", Qt::CaseInsensitive ) )
			file += ".vcd";
		const std::string path = std::string( EnginePath_get() ) + gamename_get() + "/scenes/" + file.toStdString();
		std::error_code error;
		std::filesystem::create_directories( std::filesystem::path( path ).parent_path(), error );
		QFile out( path.c_str() );
		if ( !out.open( QIODevice::WriteOnly | QIODevice::Truncate ) ) {
			QMessageBox::warning( &dialog, "Choreo Scene", QString( "Could not write " ) + path.c_str() );
			return;
		}
		out.write( writeVcd( choreo ).c_str() );
		globalOutputStream() << "Choreo Scene: wrote " << path.c_str() << '\n';
		dirty = false;
		saveScene->setText( "Save" );
	};
	// unsaved edits before leaving the scene: saved, or dropped
	const auto keepEdits = [&]{
		if ( dirty && QMessageBox::question( &dialog, "Choreo Scene", QString( "Save the changes to %1?" ).arg( sceneName ),
		                                     QMessageBox::Save | QMessageBox::Discard ) == QMessageBox::Save )
			save();
		dirty = false;
		saveScene->setText( "Save" );
	};
	const auto load = [&]( const QString& name ){
		keepEdits();
		choreo = loadScene( name.toUtf8().constData() );
		fill( name );
	};
	const auto edited = [&]{
		dirty = true;
		saveScene->setText( "Save*" );
		choreo.duration = 0;
		for ( const ChoreoEvent& event : choreo.events )
			choreo.duration = std::max( choreo.duration, event.end );
		slider->setRange( 0, int( choreo.duration * 100 ) );
		timeline->refresh();
		showTime( std::min( time, choreo.duration ), -1 );
		checkProblems();
	};
	QObject::connect( events, &QTreeWidget::itemChanged, [&]( QTreeWidgetItem* item, int column ){
		const int i = events->indexOfTopLevelItem( item );
		if ( i < 0 || i >= int( choreo.events.size() ) )
			return;
		ChoreoEvent& event = choreo.events[i];
		const std::string text = item->text( column ).trimmed().toStdString();
		switch ( column ) {
		case 0: event.start = std::max( 0.f, item->text( 0 ).toFloat() ); event.end = std::max( event.end, event.start ); break;
		case 1: event.end = std::max( event.start, item->text( 1 ).toFloat() ); break;
		case 2: event.actor = text; break;
		case 3: event.type = text; break;
		case 4: event.name = text; break;
		case 5: event.param = text; break;
		}
		const bool actorsChanged = column == 2 && std::find( choreo.actors.begin(), choreo.actors.end(), text ) == choreo.actors.end();
		if ( actorsChanged ) { // a new actor: found in the map again
			choreo.actors.push_back( text );
			const float at = time;
			fill( sceneName );
			showTime( at, -1 );
		}
		edited();
	} );
	// an event's form: actor, type, name, parameter (the actor's model's sequences for gestures and sequences, sounds for speak), its times
	const auto modelOf = [&]( const std::string& who ) -> ModelAnimated* {
		for ( const Actor& a : actors )
			if ( a.name == who && a.model != nullptr )
				return a.model;
		const std::string path = standin->text().trimmed().toStdString();
		return path.empty() ? nullptr : ModelPreview_animated( path.c_str() );
	};
	const auto eventForm = [&]( ChoreoEvent& event, const QString& title ){
		QDialog form( &dialog, Qt::Dialog | Qt::WindowCloseButtonHint );
		form.setWindowTitle( title );
		form.setMinimumWidth( 460 );
		auto *layout = new QFormLayout( &form );
		auto *actor = new QComboBox;
		actor->setEditable( true );
		for ( const std::string& name : choreo.actors )
			actor->addItem( name.c_str() );
		actor->setCurrentText( event.actor.c_str() );
		auto *type = new QComboBox;
		type->setEditable( true );
		type->addItems( { "speak", "sequence", "gesture", "expression", "flexanimation", "moveto", "lookat", "face", "firetrigger",
		                  "generic", "interrupt", "permit_responses", "subscene", "loop", "section", "stoppoint" } );
		type->setCurrentText( event.type.c_str() );
		auto *name = new QLineEdit( event.name.c_str() );
		auto *param = new QComboBox;
		param->setEditable( true );
		param->setInsertPolicy( QComboBox::NoInsert );
		param->setMaxVisibleItems( 24 );
		param->completer()->setFilterMode( Qt::MatchContains );
		param->completer()->setCompletionMode( QCompleter::PopupCompletion );
		auto *param2 = new QLineEdit( event.param2.c_str() );
		auto *paramPick = new QPushButton( "Sound..." );
		auto *paramRow = new QHBoxLayout;
		paramRow->addWidget( param, 1 );
		paramRow->addWidget( paramPick );
		auto *start = new QDoubleSpinBox, *end = new QDoubleSpinBox;
		for ( QDoubleSpinBox* box : { start, end } )
			box->setRange( 0, 3600 ), box->setDecimals( 2 ), box->setSingleStep( 0.1 ), box->setSuffix( " s" );
		start->setValue( event.start );
		end->setValue( event.end );
		layout->addRow( "Actor", actor );
		layout->addRow( "Event", type );
		layout->addRow( "Name", name );
		layout->addRow( "Parameter", paramRow );
		layout->addRow( "Parameter 2", param2 );
		layout->addRow( "Start", start );
		layout->addRow( "End", end );
		auto *hint = new QLabel;
		hint->setWordWrap( true );
		layout->addRow( hint );
		// the parameter's choices for the type and actor: the model's sequences, or who to look at / walk to
		const auto choices = [&]{
			const QString keep = param->currentText();
			const QSignalBlocker block( param );
			param->clear();
			const QString kind = type->currentText();
			QString note;
			if ( kind == "sequence" || kind == "gesture" ) {
				QStringList names;
				if ( ModelAnimated* model = modelOf( actor->currentText().trimmed().toStdString() ) )
					for ( const std::string& sequence : model->sequences() )
						names << sequence.c_str();
				names.sort( Qt::CaseInsensitive );
				param->addItems( names );
				note = names.isEmpty() ? " No model for this actor: set the stand-in below the timeline." : QString( " %1 sequences of the actor's model, type to filter." ).arg( names.size() );
			}
			else if ( kind == "lookat" || kind == "face" || kind == "moveto" ) {
				param->addItem( "!player" );
				for ( const std::string& who : choreo.actors )
					param->addItem( who.c_str() );
			}
			param->setCurrentText( keep );
			static const std::map<QString, const char*> text = {
				{ "speak", "Parameter: the soundscript (or .wav) spoken; Parameter 2: its soundlevel." },
				{ "sequence", "Parameter: the model's sequence played." }, { "gesture", "Parameter: the gesture sequence layered on." },
				{ "expression", "Name: the expression; Parameter: its .vfe class file." }, { "moveto", "Parameter: the target entity walked to." },
				{ "lookat", "Parameter: the entity looked at." }, { "face", "Parameter: the entity turned to." },
				{ "firetrigger", "Parameter: the trigger number fired (OnTrigger1..16)." } };
			const auto found = text.find( kind );
			hint->setText( ( found != text.end() ? found->second : "" ) + note );
			paramPick->setVisible( kind == "speak" );
		};
		param->setCurrentText( event.param.c_str() );
		choices();
		QObject::connect( type, &QComboBox::currentTextChanged, choices );
		QObject::connect( actor, &QComboBox::currentTextChanged, choices );
		// a sequence picked: the event lasts as long as it, and is named after it
		QObject::connect( param, &QComboBox::activated, [&]{
			const std::string picked = param->currentText().toStdString();
			if ( type->currentText() != "sequence" && type->currentText() != "gesture" )
				return;
			if ( ModelAnimated* model = modelOf( actor->currentText().trimmed().toStdString() ) ) {
				const auto names = model->sequences();
				if ( const auto at = std::find( names.begin(), names.end(), picked ); at != names.end() )
					end->setValue( start->value() + model->sequenceDuration( int( at - names.begin() ) ) );
			}
			if ( name->text().isEmpty() || name->text() == "event" )
				name->setText( picked.c_str() );
		} );
		QObject::connect( paramPick, &QPushButton::clicked, [&]{
			const std::string picked = SoundPicker_dialog( param->currentText().toLatin1().constData() );
			if ( !picked.empty() )
				param->setCurrentText( picked.c_str() );
		} );
		QObject::connect( start, &QDoubleSpinBox::valueChanged, [=]( double v ){ end->setMinimum( v ); } );
		auto *buttons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
		layout->addRow( buttons );
		QObject::connect( buttons, &QDialogButtonBox::accepted, &form, &QDialog::accept );
		QObject::connect( buttons, &QDialogButtonBox::rejected, &form, &QDialog::reject );
		if ( form.exec() != QDialog::Accepted )
			return false;
		event.actor = actor->currentText().trimmed().toStdString();
		event.type = type->currentText().trimmed().toStdString();
		event.name = name->text().trimmed().toStdString();
		event.param = param->currentText().trimmed().toStdString();
		event.param2 = param2->text().trimmed().toStdString();
		event.start = float( start->value() ), event.end = float( std::max( end->value(), start->value() ) );
		return true;
	};
	// an event into the scene by its start (a new actor: looked up in the map), then selected
	const auto putEvent = [&]( const ChoreoEvent& event ){
		if ( !event.actor.empty() && std::find( choreo.actors.begin(), choreo.actors.end(), event.actor ) == choreo.actors.end() )
			choreo.actors.push_back( event.actor );
		const auto at = std::upper_bound( choreo.events.begin(), choreo.events.end(), event.start, []( float t, const ChoreoEvent& e ){ return t < e.start; } );
		const int index = int( at - choreo.events.begin() );
		choreo.events.insert( at, event );
		const float now = time;
		fill( sceneName );
		edited();
		showTime( now, -1 );
		events->setCurrentItem( events->topLevelItem( index ) );
		timeline->selected = index;
		timeline->update();
	};
	const auto addAt = [&]( const std::string& who, const std::string& type, float at ){
		if ( sceneName.isEmpty() )
			return;
		ChoreoEvent event;
		event.actor = who; // empty: a scene event (section, loop, stoppoint...)
		event.type = type, event.name = "event";
		event.start = at, event.end = at + 1;
		if ( eventForm( event, "Add Event" ) )
			putEvent( event );
	};
	const auto editEvent = [&]( int i ){
		if ( i < 0 || i >= int( choreo.events.size() ) )
			return;
		ChoreoEvent event = choreo.events[i]; // its ramp and flex tracks kept
		if ( !eventForm( event, "Edit Event" ) )
			return;
		choreo.events.erase( choreo.events.begin() + i );
		putEvent( event );
	};
	const auto removeEvent = [&]( int i ){
		if ( i < 0 || i >= int( choreo.events.size() ) )
			return;
		choreo.events.erase( choreo.events.begin() + i );
		const float at = time;
		timeline->selected = -1;
		fill( sceneName );
		edited();
		showTime( std::min( at, choreo.duration ), -1 );
	};
	QObject::connect( addEvent, &QPushButton::clicked, [&]{ addAt( choreo.actors.empty() ? "!target1" : choreo.actors.front(), "speak", time ); } );
	timeline->add = addAt;
	timeline->edit = editEvent;
	timeline->remove = removeEvent;
	timeline->seek = [&]( float t ){
		stop();
		const QSignalBlocker block( slider );
		slider->setValue( int( t * 100 ) );
		showTime( t, -1 );
	};
	timeline->select = [&]( int i ){
		timeline->seek( choreo.events[i].start );
		events->setCurrentItem( events->topLevelItem( i ) );
	};
	// dragged to new times: back in start order, the dragged one still selected
	timeline->moved = [&]{
		std::vector<int> order( choreo.events.size() );
		std::iota( order.begin(), order.end(), 0 );
		std::stable_sort( order.begin(), order.end(), [&]( int a, int b ){ return choreo.events[a].start < choreo.events[b].start; } );
		std::vector<ChoreoEvent> sorted;
		for ( const int i : order )
			sorted.push_back( choreo.events[i] );
		choreo.events = std::move( sorted );
		timeline->selected = int( std::find( order.begin(), order.end(), timeline->selected ) - order.begin() );
		fillTree();
		edited();
		events->setCurrentItem( events->topLevelItem( timeline->selected ) );
	};
	QObject::connect( standinPick, &QPushButton::clicked, [&]{
		std::string picked;
		ListPicker_dialog( "Model", "__choreo_standin", standin->text().toLatin1().constData(), gameFiles( "models/", "mdl" ), Preview( 0 ), picked );
		if ( !picked.empty() ) {
			standin->setText( picked.c_str() );
			const float now = time;
			fill( sceneName );
			showTime( now, -1 );
		}
	} );
	QObject::connect( standin, &QLineEdit::editingFinished, [&]{
		const float now = time;
		fill( sceneName );
		showTime( now, -1 );
	} );
	QObject::connect( deleteEvent, &QPushButton::clicked, [&]{
		removeEvent( events->currentItem() != nullptr ? events->indexOfTopLevelItem( events->currentItem() ) : -1 );
	} );
	QObject::connect( newScene, &QPushButton::clicked, [&]{
		bool ok = false;
		QString name = QInputDialog::getText( &dialog, "New Scene", "Scene (under scenes/):", QLineEdit::Normal, "new_scene.vcd", &ok ).trimmed();
		if ( !ok || name.isEmpty() )
			return;
		name.replace( '\\', '/' );
		if ( !name.endsWith( ".vcd", Qt::CaseInsensitive ) )
			name += ".vcd";
		keepEdits();
		choreo = Choreo();
		choreo.actors.push_back( "!target1" );
		ChoreoEvent first;
		first.actor = "!target1", first.type = "speak", first.name = "line", first.end = 2;
		choreo.events.push_back( first );
		{
			const QSignalBlocker block( list );
			list->insertItem( 0, name );
			list->setCurrentRow( 0 );
		}
		fill( name );
		edited();
	} );
	QObject::connect( saveScene, &QPushButton::clicked, save );

	QObject::connect( filter, &QLineEdit::textChanged, [list]( const QString& text ){
		for ( int i = 0; i < list->count(); ++i )
			list->item( i )->setHidden( !list->item( i )->text().contains( text, Qt::CaseInsensitive ) );
	} );
	QObject::connect( list, &QListWidget::currentTextChanged, [&]( const QString& name ){
		if ( !name.isEmpty() )
			load( name );
	} );
	QObject::connect( slider, &QSlider::sliderMoved, [&]( int value ){
		showTime( value / 100.f, -1 );
	} );
	QObject::connect( &timer, &QTimer::timeout, [&]{
		const float next = time + timer.interval() / 1000.f;
		if ( next > choreo.duration || ( playUntil >= 0 && next > playUntil ) ) {
			stop();
			return;
		}
		const QSignalBlocker block( slider );
		slider->setValue( int( next * 100 ) );
		showTime( next, time );
	} );
	// a clicked event: played from its start to its end (its line heard, its face and look shown)
	QObject::connect( events, &QTreeWidget::itemClicked, [&]( QTreeWidgetItem* item ){
		const int i = events->indexOfTopLevelItem( item );
		if ( i < 0 || i >= int( choreo.events.size() ) )
			return;
		const ChoreoEvent& event = choreo.events[i];
		stop();
		timeline->selected = i;
		const QSignalBlocker block( slider );
		slider->setValue( int( event.start * 100 ) );
		showTime( event.start, -1 ); // Play then starts its line
		playUntil = std::max( event.end, event.start + 0.5f );
		play->setChecked( true );
	} );
	QObject::connect( play, &QPushButton::toggled, [&]( bool on ){
		if ( on && choreo.duration > 0 ) {
			if ( time >= choreo.duration )
				showTime( 0, -1 );
			const float from = time;
			showTime( time, from - 0.001f ); // a line starting right here
			timer.start( 33 );
			play->setText( "Stop" );
		}
		else
			stop();
	} );
	QObject::connect( assign, &QPushButton::clicked, [&]{
		if ( pick != nullptr ) { // SceneFile's picker: the inspector sets it
			if ( list->currentItem() != nullptr ) {
				picked = ( "scenes/" + list->currentItem()->text() ).toStdString();
				dialog.accept();
			}
			return;
		}
		if ( sceneEntity != nullptr && list->currentItem() != nullptr )
			setKeyUndoable( *sceneEntity, "SceneFile", ( "scenes/" + list->currentItem()->text() ).toUtf8().constData() );
	} );

	// the scene entity's own scene first (the picked key's value)
	if ( pick != nullptr || sceneEntity != nullptr ) {
		QString current = pick != nullptr ? pick : sceneEntity->getKeyValue( "SceneFile" );
		current.replace( '\\', '/' );
		if ( current.startsWith( "scenes/", Qt::CaseInsensitive ) )
			current = current.mid( 7 );
		for ( int i = 0; i < list->count(); ++i )
			if ( list->item( i )->text().compare( current, Qt::CaseInsensitive ) == 0 ) {
				list->setCurrentRow( i );
				QTimer::singleShot( 0, [list]{ list->scrollToItem( list->currentItem(), QAbstractItemView::PositionAtCenter ); } ); // once laid out
				break;
			}
	}

	dialog.exec();
	keepEdits();
	stop();
	playback.resetPoses();
	if ( !playback.temp.isEmpty() )
		QFile::remove( playback.temp );
	return picked;
}


// ResponseContext: the response system's rules (scripts/talker/response_rules.txt and its #includes) read for the
// keys a map sets; a pair's rules and their lines are listed, and heard
namespace
{
struct TalkerCriterion { std::string key, value; };
struct TalkerRule { std::string name; std::vector<std::string> criteria, responses; };
struct TalkerLine { std::string type, value; };
struct Talker
{
	std::map<std::string, TalkerCriterion> criteria;	///< by lowercase name
	std::vector<TalkerRule> rules;
	std::map<std::string, std::vector<TalkerLine>> responses;	///< by lowercase name
};

std::string talkerLower( std::string text ){
	std::transform( text.begin(), text.end(), text.begin(), []( unsigned char c ){ return std::tolower( c ); } );
	return text;
}
std::vector<std::string> talkerTokens( const std::string& text ){
	std::vector<std::string> out;
	for ( std::size_t i = 0; i < text.size(); ) {
		const char c = text[i];
		if ( std::isspace( static_cast<unsigned char>( c ) ) )
			++i;
		else if ( c == '/' && i + 1 < text.size() && text[i + 1] == '/' )
			i = std::min( text.find( '\n', i ), text.size() );
		else if ( c == '{' || c == '}' )
			out.emplace_back( 1, text[i++] );
		else if ( c == '"' ) {
			const std::size_t end = std::min( text.find( '"', i + 1 ), text.size() );
			out.push_back( text.substr( i + 1, end - i - 1 ) );
			i = end + 1;
		}
		else {
			std::size_t end = i;
			while ( end < text.size() && !std::isspace( static_cast<unsigned char>( text[end] ) ) && !std::strchr( "{}\"", text[end] ) )
				++end;
			out.push_back( text.substr( i, end - i ) );
			i = end;
		}
	}
	return out;
}
bool talkerIsLine( const std::string& type ){
	return type == "scene" || type == "speak" || type == "sentence" || type == "response";
}
void talkerParse( Talker& talker, const std::string& path, int depth = 0 ){
	const std::vector<std::string> tok = talkerTokens( VFS_readText( path.c_str() ) );
	for ( std::size_t i = 0; i < tok.size(); ) {
		const std::string word = talkerLower( tok[i++] );
		if ( word == "#include" && i < tok.size() ) {
			if ( depth < 8 )
				talkerParse( talker, "scripts/" + tok[i], depth + 1 );
			++i;
		}
		else if ( word == "criterion" && i + 2 < tok.size() ) {
			talker.criteria[talkerLower( tok[i] )] = { talkerLower( tok[i + 1] ), tok[i + 2] };
			for ( i += 3; i < tok.size(); ) {
				const std::string flag = talkerLower( tok[i] );
				if ( flag == "required" || flag == "optional" )
					++i;
				else if ( flag == "weight" )
					i += 2;
				else
					break;
			}
		}
		else if ( word == "enumeration" ) {
			while ( i < tok.size() && tok[i] != "}" )
				++i;
			++i;
		}
		else if ( word == "response" && i < tok.size() ) {
			auto& lines = talker.responses[talkerLower( tok[i++] )];
			if ( i < tok.size() && tok[i] == "{" ) {
				for ( ++i; i < tok.size() && tok[i] != "}"; ) {
					const std::string type = talkerLower( tok[i++] );
					if ( talkerIsLine( type ) && i < tok.size() )
						lines.push_back( { type, tok[i++] } );
				}
				++i;
			}
			else if ( i + 1 < tok.size() && talkerIsLine( talkerLower( tok[i] ) ) ) {
				lines.push_back( { talkerLower( tok[i] ), tok[i + 1] } );
				i += 2;
			}
		}
		else if ( word == "rule" && i < tok.size() ) {
			TalkerRule rule{ tok[i++] };
			if ( i < tok.size() && tok[i] == "{" ) {
				std::vector<std::string>* into = nullptr;
				for ( ++i; i < tok.size() && tok[i] != "}"; ) {
					const std::string w = talkerLower( tok[i++] );
					if ( w == "criteria" )
						into = &rule.criteria;
					else if ( w == "response" )
						into = &rule.responses;
					else if ( w == "matchonce" )
						into = nullptr;
					else if ( w == "applycontext" || w == "applycontexttoworld" ) {
						into = nullptr;
						++i;
					}
					else if ( into != nullptr )
						into->push_back( w );
				}
				++i;
			}
			talker.rules.push_back( std::move( rule ) );
		}
	}
}
const Talker& talker(){ // read again when the game (Project Settings) changes
	static std::string game;
	static Talker loaded;
	if ( game != std::string( EnginePath_get() ) + gamename_get() ) {
		game = std::string( EnginePath_get() ) + gamename_get();
		loaded = {};
		talkerParse( loaded, "scripts/talker/response_rules.txt" );
	}
	return loaded;
}
// a criterion's value ("1", "<=75", ">0,<150", "!=x") against a context value
bool talkerMatches( const std::string& criterion, const std::string& value ){
	if ( string_equal_nocase( criterion.c_str(), value.c_str() ) )
		return true;
	if ( criterion.empty() || !std::strchr( "<>!=", criterion[0] ) )
		return false;
	char* end;
	const double number = std::strtod( value.c_str(), &end );
	const bool numeric = !value.empty() && *end == '\0';
	for ( QString part : QString( criterion.c_str() ).split( ',' ) ) {
		part = part.trimmed();
		const int opLength = part.startsWith( "<=" ) || part.startsWith( ">=" ) || part.startsWith( "!=" ) ? 2 : part.startsWith( '<' ) || part.startsWith( '>' ) || part.startsWith( '=' ) ? 1 : 0;
		const QString op = part.left( opLength ), rhs = part.mid( opLength ).trimmed();
		if ( op == "!=" ) {
			if ( rhs.compare( value.c_str(), Qt::CaseInsensitive ) == 0 )
				return false;
			continue;
		}
		bool ok;
		const double r = rhs.toDouble( &ok );
		if ( !numeric || !ok )
			return false;
		if ( ( op == "<" && !( number < r ) ) || ( op == "<=" && !( number <= r ) ) || ( op == ">" && !( number > r ) )
		  || ( op == ">=" && !( number >= r ) ) || ( ( op == "=" || op.isEmpty() ) && number != r ) )
			return false;
	}
	return true;
}
} // namespace

void Sound_previewOnce( const char* message );

// pick the key:value pairs of a ResponseContext: the keys the rules test (not the ones the game fills: name, map, enemy...),
// each pair's rules and lines previewed. false on Cancel
bool ResponseContext_dialog( const char* current, std::string& result ){
	const Talker& rules = talker();
	static const std::set<std::string> engineKeys{ "name", "map", "concept", "classname", "enemy", "randomnum", "speed", "playerspeed",
		"distancetoplayer", "timesincecombat", "npcstate", "shotloc", "playerhealthfrac", "dangerloc", "seeplayer", "seenbyplayer",
		"followingplayer", "grenadeowner", "health", "healthfrac" };
	std::map<std::string, std::set<std::string>> keys;
	for ( const auto& [name, criterion] : rules.criteria )
		if ( !engineKeys.contains( criterion.key ) )
			keys[criterion.key].insert( criterion.value );

	// every key:value the rules test, a row each: how many rules it opens and a line of theirs
	struct Pair { std::string key, value; int rules = 0; std::string example; };
	std::vector<Pair> pairs;
	for ( const auto& [ key, values ] : keys ) {
		std::vector<std::string> plain;
		for ( const std::string& v : values )
			if ( !v.empty() && !std::strchr( "<>!=", v[0] ) )
				plain.push_back( v );
		if ( plain.empty() ) // only compared (>0): a value meeting it
			plain.push_back( "1" );
		for ( const std::string& v : plain )
			pairs.push_back( { key, v } );
	}
	for ( Pair& pair : pairs )
		for ( const TalkerRule& rule : rules.rules )
			if ( std::any_of( rule.criteria.begin(), rule.criteria.end(), [&]( const std::string& name ){
				const auto found = rules.criteria.find( name );
				return found != rules.criteria.end() && found->second.key == pair.key && talkerMatches( found->second.value, pair.value );
			} ) ) {
				++pair.rules;
				if ( pair.example.empty() )
					for ( const std::string& response : rule.responses )
						if ( const auto found = rules.responses.find( response ); found != rules.responses.end() && !found->second.empty() ) {
							pair.example = found->second.front().value;
							break;
						}
			}

	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint | Qt::WindowMaximizeButtonHint );
	dialog.setWindowTitle( "Response Context" );
	dialog.resize( 980, 680 );
	auto *vbox = new QVBoxLayout( &dialog );
	auto *rawRow = new QHBoxLayout; // the value the entity gets: the ticked rows, or typed
	rawRow->addWidget( new QLabel( "ResponseContext" ) );
	auto *raw = new QLineEdit( current );
	raw->setPlaceholderText( "Tick contexts below, or type key:value,key:value" );
	raw->setClearButtonEnabled( true );
	rawRow->addWidget( raw, 1 );
	vbox->addLayout( rawRow );
	auto *search = new QLineEdit;
	search->setPlaceholderText( "Search contexts or lines (e.g. cafe, scientist, c1a2)" );
	search->setClearButtonEnabled( true );
	vbox->addWidget( search );
	auto *splitter = new QSplitter( Qt::Vertical );
	vbox->addWidget( splitter, 1 );
	auto *list = new QTreeWidget;
	list->setRootIsDecorated( false );
	list->setHeaderLabels( { "Context", "Rules", "A line it opens" } );
	list->header()->setSectionResizeMode( 0, QHeaderView::ResizeToContents );
	list->header()->setSectionResizeMode( 1, QHeaderView::ResizeToContents );
	splitter->addWidget( list );
	auto *bottom = new QWidget; // the selected row's rules and lines
	auto *bottomBox = new QVBoxLayout( bottom );
	bottomBox->setContentsMargins( 0, 0, 0, 0 );
	auto *previewLabel = new QLabel( "Select a context to see its rules and lines" );
	auto *preview = new QTreeWidget;
	preview->setHeaderLabels( { "Rule / line", "Criteria" } );
	preview->header()->setSectionResizeMode( 0, QHeaderView::ResizeToContents );
	auto *play = new QPushButton( "Play" );
	play->setToolTip( "Hear the selected line (a rule: its first line); double click does too" );
	bottomBox->addWidget( previewLabel );
	bottomBox->addWidget( preview, 1 );
	bottomBox->addWidget( play );
	splitter->addWidget( bottom );
	splitter->setSizes( { 420, 260 } );
	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
	vbox->addWidget( buttons );
	QObject::connect( buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );

	const auto keyOf = []( QTreeWidgetItem* item ){ return item->text( 0 ).section( ':', 0, 0 ); };
	const auto addRow = [list]( const QString& key, const QString& value, int count, const QString& example, int at = -1 ){
		auto *item = new QTreeWidgetItem( { key + ":" + value, count > 0 ? QString::number( count ) : QString(), example } );
		item->setFlags( Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable );
		item->setCheckState( 0, Qt::Unchecked );
		item->setToolTip( 2, example );
		if ( at < 0 )
			list->addTopLevelItem( item );
		else
			list->insertTopLevelItem( at, item );
		return item;
	};
	for ( const Pair& pair : pairs )
		addRow( pair.key.c_str(), pair.value.c_str(), pair.rules, pair.example.c_str() );
	const auto joined = [list]{
		QStringList ticked;
		for ( int i = 0; i < list->topLevelItemCount(); ++i )
			if ( list->topLevelItem( i )->checkState( 0 ) == Qt::Checked )
				ticked << list->topLevelItem( i )->text( 0 );
		return ticked.join( ',' );
	};
	bool syncing = false;
	// the typed value onto the rows: its pairs ticked (a pair no rule tests gets a row of its own, on top), the rest not
	const auto tickFrom = [&]( const QString& text ){
		const QSignalBlocker block( list );
		std::map<QString, QString> wanted; // lowercase key -> value
		for ( const QString& pair : text.split( ',', Qt::SkipEmptyParts ) )
			if ( !pair.trimmed().isEmpty() )
				wanted[pair.section( ':', 0, 0 ).trimmed().toLower()] = pair.section( ':', 1 ).trimmed();
		for ( int i = 0; i < list->topLevelItemCount(); ++i ) {
			QTreeWidgetItem* item = list->topLevelItem( i );
			const auto found = wanted.find( keyOf( item ).toLower() );
			const bool on = found != wanted.end() && found->second.compare( item->text( 0 ).section( ':', 1 ), Qt::CaseInsensitive ) == 0;
			item->setCheckState( 0, on ? Qt::Checked : Qt::Unchecked );
			if ( on )
				wanted.erase( found );
		}
		for ( const auto& [ key, value ] : wanted )
			addRow( key, value, 0, "(no rule tests this value)", 0 )->setCheckState( 0, Qt::Checked );
	};
	// the rules with a criterion on key accepting value ("" any value), each with its responses' lines
	const auto showRules = [&rules, preview, previewLabel]( const QString& key, const QString& value, bool anyValue ){
		preview->clear();
		const std::string k = talkerLower( key.toStdString() ), v = value.toStdString();
		int count = 0;
		for ( const TalkerRule& rule : rules.rules ) {
			const bool tests = std::any_of( rule.criteria.begin(), rule.criteria.end(), [&]( const std::string& name ){
				const auto found = rules.criteria.find( name );
				return found != rules.criteria.end() && found->second.key == k && ( anyValue || talkerMatches( found->second.value, v ) );
			} );
			if ( !tests )
				continue;
			QStringList criteria;
			for ( const std::string& name : rule.criteria )
				criteria << name.c_str();
			auto *ruleItem = new QTreeWidgetItem( preview, { rule.name.c_str(), criteria.join( ' ' ) } );
			for ( const std::string& response : rule.responses )
				if ( const auto found = rules.responses.find( response ); found != rules.responses.end() )
					for ( const TalkerLine& line : found->second ) {
						auto *lineItem = new QTreeWidgetItem( ruleItem, { QString( line.value.c_str() ), line.type.c_str() } );
						lineItem->setData( 0, Qt::UserRole, line.type.c_str() );
						lineItem->setData( 0, Qt::UserRole + 1, line.value.c_str() );
					}
			++count;
		}
		previewLabel->setText( QString( "%1 rule(s) testing %2" ).arg( count ).arg( anyValue ? key : key + ":" + value ) );
		if ( count == 1 )
			preview->expandAll();
	};
	const auto playItem = [preview]( QTreeWidgetItem* item ){
		if ( item != nullptr && item->parent() == nullptr )
			item = item->childCount() > 0 ? item->child( 0 ) : nullptr;
		if ( item == nullptr )
			return;
		const std::string type = item->data( 0, Qt::UserRole ).toString().toStdString();
		std::string value = item->data( 0, Qt::UserRole + 1 ).toString().toStdString(), sound;
		std::replace( value.begin(), value.end(), '\\', '/' );
		if ( type == "speak" )
			sound = value;
		else if ( type == "sentence" ) // scripts/sentences.txt's, its words in turn
			sound = value[0] == '!' ? value : "!" + value;
		else if ( type == "scene" ) {
			if ( string_equal_prefix_nocase( value.c_str(), "scenes/" ) )
				value.erase( 0, 7 );
			for ( const ChoreoEvent& event : loadScene( value ).events )
				if ( event.type == "speak" ) {
					sound = event.param.empty() ? event.name : event.param;
					break;
				}
		}
		Sound_previewOnce( "" ); // forget the last, so the same line replays
		if ( !sound.empty() )
			Sound_previewOnce( sound.c_str() );
	};

	QObject::connect( list, &QTreeWidget::itemChanged, [&]( QTreeWidgetItem* item ){
		if ( item->checkState( 0 ) == Qt::Checked ) { // one value per key
			const QSignalBlocker block( list );
			for ( int i = 0; i < list->topLevelItemCount(); ++i )
				if ( list->topLevelItem( i ) != item && keyOf( list->topLevelItem( i ) ).compare( keyOf( item ), Qt::CaseInsensitive ) == 0 )
					list->topLevelItem( i )->setCheckState( 0, Qt::Unchecked );
		}
		syncing = true;
		raw->setText( joined() );
		syncing = false;
	} );
	QObject::connect( raw, &QLineEdit::textChanged, [&]( const QString& text ){
		if ( !syncing )
			tickFrom( text );
	} );
	QObject::connect( list, &QTreeWidget::currentItemChanged, [&]( QTreeWidgetItem* item ){
		if ( item != nullptr )
			showRules( keyOf( item ), item->text( 0 ).section( ':', 1 ), false );
	} );
	QObject::connect( search, &QLineEdit::textChanged, [list]( const QString& text ){
		for ( int i = 0; i < list->topLevelItemCount(); ++i ) {
			QTreeWidgetItem* item = list->topLevelItem( i );
			item->setHidden( !text.isEmpty() && item->checkState( 0 ) != Qt::Checked
			                 && !item->text( 0 ).contains( text, Qt::CaseInsensitive ) && !item->text( 2 ).contains( text, Qt::CaseInsensitive ) );
		}
	} );
	QObject::connect( play, &QPushButton::clicked, [preview, playItem]{ playItem( preview->currentItem() ); } );
	QObject::connect( preview, &QTreeWidget::itemDoubleClicked, [playItem]( QTreeWidgetItem* item ){ playItem( item ); } );
	tickFrom( current );
	for ( int i = list->topLevelItemCount() - 1, top = 0; i >= top; --i ) // the ticked ones first
		if ( list->topLevelItem( i )->checkState( 0 ) == Qt::Checked ) {
			list->insertTopLevelItem( 0, list->takeTopLevelItem( i ) );
			++top, ++i;
		}

	const bool ok = dialog.exec() == QDialog::Accepted;
	Sound_previewOnce( "" );
	if ( ok )
		result = raw->text().trimmed().toStdString();
	return ok;
}


// Material Editor: a material's .vmt as text beside a preview of its $basetexture (read from the game, or from a file
// just converted), and images (tga, png, jpg, psd...) converted to .vtf into the game's materials folder; Save writes
// the .vmt there (bms/materials/<name>.vmt, over any packed copy)
// ponytail: the preview shows $basetexture only, not the shader's other maps or how it lights
#include <vtfpp/vtfpp.h>
#include <QComboBox>
#include <QPlainTextEdit>
#include <QFileDialog>
#include <QMessageBox>
#include <QPainter>
#include <QRegularExpression>
#include <QFontDatabase>
#include <QDir>
#include <QFileInfo>
#include <QTreeView>
#include <filesystem>
#include "ifilesystem.h"
#include "iarchive.h"
#include "idatastream.h"
void RefreshShaders(); // texwindow.cpp
void RefreshShader( const char* name ); // texwindow.cpp
void Console_ToggleShow(); // mainframe.cpp
std::string VtexPath_get(); // brushmodule.cpp
namespace
{
std::vector<std::byte> gameFileBytes( const std::string& path ){
	std::vector<std::byte> bytes;
	if ( ArchiveFile* file = GlobalFileSystem().openFile( path.c_str() ) ) {
		bytes.resize( file->size() );
		file->getInputStream().read( reinterpret_cast<InputStream::byte_type*>( bytes.data() ), bytes.size() );
		file->release();
	}
	return bytes;
}
// an uncompressed 32-bit TGA (bottom row first), as vtex reads it
bool writeTga( const QImage& source, const QString& path ){
	const QImage image = source.convertToFormat( QImage::Format_ARGB32 ); // B G R A in memory
	QFile file( path );
	if ( image.isNull() || !file.open( QIODevice::WriteOnly ) )
		return false;
	const unsigned char header[18] = { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, (unsigned char)( image.width() & 255 ), (unsigned char)( image.width() >> 8 ),
	                                   (unsigned char)( image.height() & 255 ), (unsigned char)( image.height() >> 8 ), 32, 8 };
	file.write( reinterpret_cast<const char*>( header ), sizeof( header ) );
	for ( int y = image.height() - 1; y >= 0; --y )
		file.write( reinterpret_cast<const char*>( image.constScanLine( y ) ), image.width() * 4 );
	return true;
}
QPixmap checkerPixmap( const QImage& image ){ // over a checkerboard, so alpha shows
	QPixmap pixmap( image.size() );
	QPainter painter( &pixmap );
	for ( int y = 0; y < image.height(); y += 16 )
		for ( int x = 0; x < image.width(); x += 16 )
			painter.fillRect( x, y, 16, 16, ( ( x + y ) / 16 ) % 2 ? QColor( 90, 90, 90 ) : QColor( 60, 60, 60 ) );
	painter.drawImage( 0, 0, image );
	return pixmap;
}
QPixmap vtfPixmap( const std::vector<std::byte>& bytes, QString& info ){
	const vtfpp::VTF vtf( std::span<const std::byte>( bytes.data(), bytes.size() ) );
	if ( !vtf ) {
		info = "no texture";
		return {};
	}
	const auto rgba = vtf.getImageDataAsRGBA8888();
	const QImage image( reinterpret_cast<const uchar*>( rgba.data() ), vtf.getWidth(), vtf.getHeight(), QImage::Format_RGBA8888 );
	const auto f = vtf.getFormat();
	using F = vtfpp::ImageFormat;
	const QString formatName = f == F::DXT1 ? "DXT1" : f == F::DXT1_ONE_BIT_ALPHA ? "DXT1a" : f == F::DXT3 ? "DXT3" : f == F::DXT5 ? "DXT5"
	                         : f == F::RGBA8888 ? "RGBA8888" : f == F::BGRA8888 ? "BGRA8888" : f == F::BGR888 ? "BGR888" : f == F::RGB888 ? "RGB888"
	                         : f == F::I8 ? "I8" : f == F::IA88 ? "IA88" : QString( "format %1" ).arg( int( f ) );
	info = QString( "%1 x %2, %3" ).arg( vtf.getWidth() ).arg( vtf.getHeight() ).arg( formatName );
	return checkerPixmap( image );
}
// an image file (tga, png, jpg, psd, hdr...) as sourcepp reads it
QPixmap imagePixmap( const QString& path, QString& info ){
	QFile file( path );
	if ( !file.open( QIODevice::ReadOnly ) )
		return {};
	const QByteArray data = file.readAll();
	vtfpp::ImageFormat format;
	int width = 0, height = 0, frames = 0;
	auto pixels = vtfpp::ImageConversion::convertFileToImageData( std::span( reinterpret_cast<const std::byte*>( data.constData() ), std::size_t( data.size() ) ), format, width, height, frames );
	if ( pixels.empty() ) {
		info = "not an image sourcepp reads";
		return {};
	}
	if ( format != vtfpp::ImageFormat::RGBA8888 )
		pixels = vtfpp::ImageConversion::convertImageDataToFormat( pixels, format, vtfpp::ImageFormat::RGBA8888, width, height );
	info = QString( "%1 x %2" ).arg( width ).arg( height );
	return checkerPixmap( QImage( reinterpret_cast<const uchar*>( pixels.data() ), width, height, QImage::Format_RGBA8888 ) );
}
}

void MaterialEditor_dialog( const char* material, const char* newText ){
	const std::string name = string_equal_prefix_nocase( material, "materials/" ) ? std::string( material + 10 ) : std::string( material );
	const std::string gameDir = std::string( EnginePath_get() ) + gamename_get() + "/";
	const std::string vmtFile = gameDir + "materials/" + name + ".vmt";
	std::string text;
	if ( QFile file( vmtFile.c_str() ); file.open( QIODevice::ReadOnly ) )
		text = file.readAll().toStdString();
	else if ( const auto bytes = gameFileBytes( "materials/" + name + ".vmt" ); !bytes.empty() )
		text.assign( reinterpret_cast<const char*>( bytes.data() ), bytes.size() );
	else
		text = newText;

	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint | Qt::WindowMaximizeButtonHint );
	dialog.setWindowTitle( QString( "Material Editor - materials/%1.vmt" ).arg( name.c_str() ) );
	dialog.resize( 1200, 660 );
	auto *vbox = new QVBoxLayout( &dialog );
	auto *splitter = new QSplitter;
	vbox->addWidget( splitter, 1 );
	// this material's files: Source = its raw images (tga, jpg...) in materialsrc/<path>/<material>/, Material = the .vtf made of
	// them, where the game reads them: materials/<path>/<material>/ (vtex's materialsrc -> materials mirror)
	const QString srcDir = QString::fromStdString( gameDir + "materialsrc/" + name ) + "/";
	const QString outDir = QString::fromStdString( gameDir + "materials/" + name ) + "/";
	auto *tabs = new QTabWidget;
	auto *sourceList = new QListWidget, *vtfList = new QListWidget;
	for ( QListWidget* list : { sourceList, vtfList } ) {
		list->setViewMode( QListView::IconMode );
		list->setIconSize( QSize( 72, 72 ) );
		list->setGridSize( QSize( 100, 104 ) );
		list->setResizeMode( QListView::Adjust );
		list->setMovement( QListView::Static );
		list->setWordWrap( true );
		list->setContextMenuPolicy( Qt::CustomContextMenu );
	}
	sourceList->setToolTip( "Raw images of this material. Double-click: compile it (vtex) and use it as $basetexture. Right-click for more." );
	vtfList->setToolTip( "The .vtf files compiled from the sources. Double-click: use as $basetexture; right-click: as another map." );
	auto *sourcePage = new QWidget;
	auto *sourceBox = new QVBoxLayout( sourcePage );
	auto *sourcePath = new QLabel( "materialsrc/" + QString::fromStdString( name ) + "/" );
	sourcePath->setWordWrap( true );
	sourceBox->addWidget( sourcePath );
	sourceBox->addWidget( sourceList, 1 );
	auto *materialPage = new QWidget;
	auto *materialBox = new QVBoxLayout( materialPage );
	auto *materialPath = new QLabel( "materials/" + QString::fromStdString( name ) + "/" );
	materialPath->setWordWrap( true );
	materialBox->addWidget( materialPath );
	materialBox->addWidget( vtfList, 1 );
	tabs->addTab( sourcePage, "Source" );
	tabs->addTab( materialPage, "Material" );
	splitter->addWidget( tabs );
	const auto fileBytes = []( const QString& path ){
		std::vector<std::byte> bytes;
		if ( QFile file( path ); file.open( QIODevice::ReadOnly ) ) {
			const QByteArray data = file.readAll();
			bytes.assign( reinterpret_cast<const std::byte*>( data.constData() ), reinterpret_cast<const std::byte*>( data.constData() ) + data.size() );
		}
		return bytes;
	};
	const auto refreshFiles = [=]{
		const auto add = []( QListWidget* list, const QFileInfo& file, const QPixmap& thumb, const QString& note ){
			auto *item = new QListWidgetItem( thumb.isNull() ? QIcon() : QIcon( thumb.scaled( 72, 72, Qt::KeepAspectRatio, Qt::SmoothTransformation ) ), file.fileName(), list );
			item->setData( Qt::UserRole, file.filePath() );
			item->setToolTip( file.filePath() + "\n" + note );
		};
		sourceList->clear();
		vtfList->clear();
		for ( const QFileInfo& file : QDir( srcDir ).entryInfoList( { "*.tga", "*.png", "*.jpg", "*.jpeg", "*.bmp", "*.psd", "*.hdr", "*.gif", "*.txt" }, QDir::Files, QDir::Name ) ) {
			QString note;
			add( sourceList, file, file.suffix().toLower() == "txt" ? QPixmap() : imagePixmap( file.filePath(), note ), note );
		}
		for ( const QFileInfo& file : QDir( outDir ).entryInfoList( { "*.vtf" }, QDir::Files, QDir::Name ) ) {
			QString note;
			add( vtfList, file, vtfPixmap( fileBytes( file.filePath() ), note ), note );
		}
	};
	refreshFiles();
	QPlainTextEdit* CodeEdit_create( bool vmt ); // gtkdlgs.cpp: the text editor of shaders and gameinfo.txt
	auto *edit = CodeEdit_create( true );
	edit->setPlainText( QString::fromStdString( text ) );
	splitter->addWidget( edit );
	auto *right = new QWidget;
	auto *rightBox = new QVBoxLayout( right );
	rightBox->setContentsMargins( 0, 0, 0, 0 );
	auto *preview = new QLabel;
	preview->setAlignment( Qt::AlignCenter );
	preview->setMinimumSize( 256, 256 );
	preview->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Ignored );
	auto *info = new QLabel;
	info->setWordWrap( true );
	rightBox->addWidget( preview, 1 );
	rightBox->addWidget( info );
	auto *importRow = new QHBoxLayout;
	auto *format = new QComboBox;
	// ponytail: sourcepp is built without Compressonator (cmake/radiant_dependencies.cmake), so it writes DXT as zeros (black):
	// uncompressed formats only, 4x the size of DXT1; turn Compressonator on to offer DXT again
	format->addItems( { "BGRA8888 (with alpha)", "BGR888 (no alpha)" } );
	auto *normal = new QCheckBox( "Normal map" );
	auto *import = new QPushButton( "Add Images..." );
	// the game's own converter when it has one (bin/vtex), else sourcepp's
	const std::string vtex = VtexPath_get();
	if ( std::filesystem::exists( vtex ) ) {
		import->setText( "Add Images (vtex)..." );
		format->setEnabled( false );
		format->setToolTip( "vtex picks the format (bin/vtex); this choice is for sourcepp, used when vtex fails" );
	}
	importRow->addWidget( format, 1 );
	importRow->addWidget( normal );
	importRow->addWidget( import );
	rightBox->addLayout( importRow );
	splitter->addWidget( right );
	splitter->setSizes( { 240, 460, 420 } );
	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Save | QDialogButtonBox::Close );
	vbox->addWidget( buttons );

	QPixmap pixmap;
	const auto basetexture = [edit]{
		const auto match = QRegularExpression( "\"?\\$basetexture\"?\\s+\"?([^\"\\s]+)\"?", QRegularExpression::CaseInsensitiveOption ).match( edit->toPlainText() );
		return match.hasMatch() ? match.captured( 1 ).replace( '\\', '/' ) : QString();
	};
	const auto showPreview = [&]{
		const QString texture = basetexture();
		QString text = texture.isEmpty() ? "no $basetexture" : "";
		pixmap = {};
		if ( !texture.isEmpty() ) {
			const std::string path = "materials/" + texture.toStdString() + ".vtf";
			std::vector<std::byte> bytes;
			if ( QFile file( ( gameDir + path ).c_str() ); file.open( QIODevice::ReadOnly ) ) { // just converted: not yet seen by the file system's lists
				const QByteArray data = file.readAll();
				bytes.assign( reinterpret_cast<const std::byte*>( data.constData() ), reinterpret_cast<const std::byte*>( data.constData() ) + data.size() );
			}
			else
				bytes = gameFileBytes( path );
			pixmap = bytes.empty() ? QPixmap() : vtfPixmap( bytes, text );
			text = QString( "$basetexture %1<br>%2" ).arg( texture, bytes.empty() ? "<b>not found</b>" : text );
		}
		info->setText( text );
		preview->setPixmap( pixmap.isNull() ? QPixmap() : pixmap.scaled( preview->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation ) );
	};
	QTimer typing; // the preview follows the text once typing pauses
	typing.setSingleShot( true );
	QObject::connect( &typing, &QTimer::timeout, showPreview );
	QObject::connect( edit, &QPlainTextEdit::textChanged, [&typing]{ typing.start( 400 ); } );
	QObject::connect( splitter, &QSplitter::splitterMoved, showPreview );

	const auto setParam = [&]( const QString& param, const QString& texture ){ // replaces it, else adds it
		QString t = edit->toPlainText();
		const QRegularExpression key( "\"?\\" + param + "\"?\\s+\"?[^\"\\s]+\"?", QRegularExpression::CaseInsensitiveOption );
		const QString line = QString( "\"%1\" \"%2\"" ).arg( param, texture );
		if ( t.contains( key ) )
			t.replace( key, line );
		else if ( const int brace = t.indexOf( '{' ); brace >= 0 )
			t.insert( brace + 1, "\n\t" + line );
		else
			t = QString( "\"LightmappedGeneric\"\n{\n\t%1\n}\n" ).arg( line );
		edit->setPlainText( t );
	};
	// a source image (in srcDir) compiled by vtex (with <stem>.txt beside it: its settings, "normal 1" for a normal map) into
	// outDir/<stem>.vtf; without vtex, or when it fails, sourcepp converts it. Returns the texture's name, empty on failure
	const auto compile = [&]( const QString& source ) -> QString {
		const QString stem = QFileInfo( source ).completeBaseName();
		const QString texture = QString::fromStdString( name ) + "/" + stem;
		const std::filesystem::path vtfFile = ( outDir + stem + ".vtf" ).toStdString();
		std::error_code error;
		std::filesystem::create_directories( vtfFile.parent_path(), error );
		const QString settings = srcDir + stem + ".txt";
		if ( normal->isChecked() && !QFileInfo::exists( settings ) )
			if ( QFile file( settings ); file.open( QIODevice::WriteOnly ) )
				file.write( "normal 1\n" );
		bool converted = false;
		if ( std::filesystem::exists( vtex ) && source.endsWith( ".tga", Qt::CaseInsensitive ) ) {
			QString game = QString::fromStdString( gameDir );
			game.chop( 1 );
			QProcess process;
			process.setProcessChannelMode( QProcess::MergedChannels );
			Console_ToggleShow(); // vtex's report shows in the Console
			process.start( vtex.c_str(), { "-nopause", "-game", game, "-outdir", outDir, QFileInfo::exists( settings ) ? settings : source } );
			process.waitForFinished( 120000 );
			const QString output = QString::fromLocal8Bit( process.readAll() );
			converted = output.contains( "SUCCESS" ) && std::filesystem::exists( vtfFile );
			for ( const QString& line : output.split( '\n', Qt::SkipEmptyParts ) ) // vtex's own report, in the Console
				if ( !line.contains( "AsyncFinishAll" ) && !line.trimmed().isEmpty() )
					globalOutputStream() << "vtex: " << line.trimmed().toLocal8Bit().constData() << '\n';
			globalOutputStream() << "Material Editor: vtex " << ( converted ? "compiled " : "failed on " ) << source.toLocal8Bit().constData() << '\n';
		}
		if ( !converted ) {
			vtfpp::VTF::CreationOptions options;
			const vtfpp::ImageFormat formats[] = { vtfpp::ImageFormat::BGRA8888, vtfpp::ImageFormat::BGR888 };
			options.outputFormat = formats[format->currentIndex()];
			if ( normal->isChecked() )
				options.flags |= vtfpp::VTF::FLAG_V0_NORMAL;
			if ( !vtfpp::VTF::create( source.toStdString(), vtfFile, options ) ) {
				QMessageBox::warning( &dialog, "Material Editor", "Could not convert " + source );
				return {};
			}
		}
		globalOutputStream() << "Material Editor: wrote " << vtfFile.string().c_str() << '\n';
		return texture;
	};
	// images brought into Source (as .tga where Qt reads them, else as they are) and compiled; one image becomes $basetexture
	QObject::connect( import, &QPushButton::clicked, [&]{
		const QStringList images = QFileDialog::getOpenFileNames( &dialog, "Add Images to the Material's Source", QString(), "Images (*.tga *.png *.jpg *.jpeg *.bmp *.psd *.hdr *.gif)" );
		std::error_code error;
		std::filesystem::create_directories( srcDir.toStdString(), error );
		QString last;
		for ( const QString& image : images ) {
			const bool isTga = image.endsWith( ".tga", Qt::CaseInsensitive );
			const QImage loaded = isTga ? QImage() : QImage( image );
			const QString source = srcDir + QFileInfo( image ).completeBaseName() + "." + ( isTga || !loaded.isNull() ? QString( "tga" ) : QFileInfo( image ).suffix().toLower() );
			QFile::remove( source );
			if ( !( isTga || loaded.isNull() ? QFile::copy( image, source ) : writeTga( loaded, source ) ) ) {
				QMessageBox::warning( &dialog, "Material Editor", "Could not write " + source );
				continue;
			}
			globalOutputStream() << "Material Editor: wrote " << source.toLocal8Bit().constData() << '\n';
			last = compile( source );
		}
		if ( images.size() == 1 && !last.isEmpty() )
			setParam( "$basetexture", last );
		refreshFiles();
		tabs->setCurrentIndex( 1 );
		showPreview();
	} );
	// a click previews the file; a double-click uses it
	for ( QListWidget* list : { sourceList, vtfList } )
		QObject::connect( list, &QListWidget::currentItemChanged, [&, list]( QListWidgetItem* item ){
			if ( item == nullptr )
				return;
			const QString path = item->data( Qt::UserRole ).toString();
			QString note;
			QPixmap shown;
			if ( path.endsWith( ".vtf", Qt::CaseInsensitive ) )
				shown = vtfPixmap( fileBytes( path ), note );
			else if ( QFile file( path ); path.endsWith( ".txt", Qt::CaseInsensitive ) && file.open( QIODevice::ReadOnly ) )
				note = QString::fromUtf8( file.readAll() ).toHtmlEscaped().replace( '\n', "<br>" );
			else
				shown = imagePixmap( path, note );
			info->setText( QString( "<b>%1</b><br>%2" ).arg( QFileInfo( path ).fileName(), note ) );
			preview->setPixmap( shown.isNull() ? QPixmap() : shown.scaled( preview->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation ) );
		} );
	const auto useVtf = [&]( const QString& path, const QString& param ){
		setParam( param, QString::fromStdString( name ) + "/" + QFileInfo( path ).completeBaseName() );
		showPreview();
	};
	const auto compileSource = [&]( const QString& path ){
		if ( path.endsWith( ".txt", Qt::CaseInsensitive ) )
			return;
		if ( const QString texture = compile( path ); !texture.isEmpty() ) {
			setParam( "$basetexture", texture );
			refreshFiles();
			showPreview();
		}
	};
	QObject::connect( sourceList, &QListWidget::itemDoubleClicked, [&]( QListWidgetItem* item ){ compileSource( item->data( Qt::UserRole ).toString() ); } );
	QObject::connect( vtfList, &QListWidget::itemDoubleClicked, [&]( QListWidgetItem* item ){ useVtf( item->data( Qt::UserRole ).toString(), "$basetexture" ); } );
	QObject::connect( sourceList, &QListWidget::customContextMenuRequested, [&]( const QPoint& at ){
		QMenu menu( sourceList );
		if ( QListWidgetItem* item = sourceList->itemAt( at ) ) {
			const QString path = item->data( Qt::UserRole ).toString();
			menu.addAction( "Compile and Use as $basetexture", [&, path]{ compileSource( path ); } );
			menu.addAction( "Compile", [&, path]{ compile( path ); refreshFiles(); } );
		}
		menu.addAction( "Compile All", [&]{
			for ( const QFileInfo& file : QDir( srcDir ).entryInfoList( { "*.tga", "*.png", "*.jpg", "*.jpeg", "*.bmp", "*.psd", "*.hdr", "*.gif" }, QDir::Files ) )
				compile( file.filePath() );
			refreshFiles();
		} );
		menu.addAction( "Add Images...", [&]{ import->click(); } );
		menu.addAction( "Show in Finder", [&]{ QProcess::startDetached( "open", { QFileInfo::exists( srcDir ) ? srcDir : QString::fromStdString( gameDir ) } ); } );
		menu.exec( sourceList->mapToGlobal( at ) );
	} );
	QObject::connect( vtfList, &QListWidget::customContextMenuRequested, [&]( const QPoint& at ){
		QListWidgetItem* item = vtfList->itemAt( at );
		if ( item == nullptr )
			return;
		const QString path = item->data( Qt::UserRole ).toString();
		QMenu menu( vtfList );
		for ( const char* param : { "$basetexture", "$bumpmap", "$normalmap", "$detail", "$envmapmask", "$selfillummask", "$basetexture2" } )
			menu.addAction( QString( "Use as %1" ).arg( param ), [&, path, param]{ useVtf( path, param ); } );
		menu.exec( vtfList->mapToGlobal( at ) );
	} );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
	QObject::connect( buttons->button( QDialogButtonBox::Save ), &QPushButton::clicked, [&]{
		std::error_code error;
		std::filesystem::create_directories( std::filesystem::path( vmtFile ).parent_path(), error );
		QFile file( vmtFile.c_str() );
		if ( !file.open( QIODevice::WriteOnly | QIODevice::Truncate ) ) {
			QMessageBox::warning( &dialog, "Material Editor", QString( "Could not write " ) + vmtFile.c_str() );
			return;
		}
		file.write( edit->toPlainText().toUtf8() );
		file.close();
		edit->document()->setModified( false );
		globalOutputStream() << "Material Editor: wrote " << vmtFile.c_str() << '\n';
		RefreshShader( name.c_str() ); // only this material: the Textures panel and the views take it
	} );
	QTimer::singleShot( 0, showPreview ); // once laid out: the preview scales to its size
	dialog.exec();
}

// a material's picture, its $basetexture as the game has it (the MDL export's Material tab)
QPixmap MaterialThumbnail( const char* material ){
	const std::vector<std::byte> vmt = gameFileBytes( std::string( "materials/" ) + material + ".vmt" );
	const auto match = QRegularExpression( "\"?\\$basetexture\"?\\s+\"?([^\"\\s]+)\"?", QRegularExpression::CaseInsensitiveOption )
	                   .match( QString::fromUtf8( reinterpret_cast<const char*>( vmt.data() ), int( vmt.size() ) ) );
	if ( !match.hasMatch() )
		return {};
	QString info;
	const std::vector<std::byte> vtf = gameFileBytes( "materials/" + match.captured( 1 ).replace( '\\', '/' ).toStdString() + ".vtf" );
	return vtf.empty() ? QPixmap() : vtfPixmap( vtf, info );
}


// Entity > Physics: a ragdoll's shown bones
ModelAnimated* Physics_modelUnder( const scene::Path& path ){
	return modelUnder( path );
}
