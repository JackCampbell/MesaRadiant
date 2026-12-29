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

#include "filters.h"
#include "mainframe.h"
#include "stringio.h"
#include "string/string.h"

#include "debugging/debugging.h"

#include "ifilter.h"

#include "iscenegraph.h"

#include <list>
#include <set>

#include "gtkutil/widget.h"
#include "gtkmisc.h"
#include "commands.h"
#include "preferences.h"

struct filters_globals_t
{
	std::size_t exclude = 0;
};

filters_globals_t g_filters_globals;

bool GameView_active(){ // renderstate.cpp: the full water render
	return ( g_filters_globals.exclude & EXCLUDE_GAMEVIEW ) != 0;
}

inline bool filter_active( int mask ){
	return mask == EXCLUDE_CUSTOM || ( g_filters_globals.exclude & mask ) > 0;
}

// ---- user filters (View > Filter > Filters...) ----
#include <QRegularExpression>
#include <QDialog>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QCheckBox>
#include <QTableWidget>
#include <QHeaderView>
#include <QComboBox>
#include <QPushButton>
#include <QDialogButtonBox>
#include <QLabel>
#include <QMenu>

struct CustomFilter
{
	bool on = true;
	bool material = true; // else entity classname
	QString name, pattern;
	QRegularExpression re;
};
std::vector<CustomFilter> g_customFilters;
CopiedString g_customFiltersPref; // "on|m|name|pattern;..."

static void CustomFilters_parse(){
	g_customFilters.clear();
	for ( const QString& item : QString( g_customFiltersPref.c_str() ).split( ';', Qt::SkipEmptyParts ) ) {
		const QStringList f = item.split( '|' );
		if ( f.size() != 4 )
			continue;
		auto& c = g_customFilters.emplace_back();
		c.on = f[0] == "1";
		c.material = f[1] != "c";
		c.name = f[2];
		c.pattern = f[3];
		c.re = QRegularExpression( QRegularExpression::wildcardToRegularExpression( f[3], QRegularExpression::UnanchoredWildcardConversion ).prepend( '^' ).append( '$' ),
		                           QRegularExpression::CaseInsensitiveOption );
	}
}

static bool CustomFilters_match( const char* name, bool material ){
	for ( const auto& c : g_customFilters )
		if ( c.on && c.material == material && !c.pattern.isEmpty() && c.re.match( name ).hasMatch() )
			return true;
	return false;
}
bool CustomFilters_matchMaterial( const char* shader ){
	if ( g_customFilters.empty() )
		return false;
	if ( string_equal_prefix_nocase( shader, "materials/" ) )
		shader += 10;
	return CustomFilters_match( shader, true );
}
bool CustomFilters_matchClass( const char* classname ){
	return !g_customFilters.empty() && CustomFilters_match( classname, false );
}

class FilterWrapper
{
public:
	FilterWrapper( Filter& filter, int mask ) : m_filter( filter ), m_mask( mask ){
	}
	void update(){
		m_filter.setActive( filter_active( m_mask ) );
	}
private:
	Filter& m_filter;
	int m_mask;
};

typedef std::list<FilterWrapper> Filters;
Filters g_filters;

typedef std::set<Filterable*> Filterables;
Filterables g_filterables;

void UpdateFilters(){
	for ( auto& filter : g_filters )
	{
		filter.update();
	}

	for ( auto *filterable : g_filterables )
	{
		filterable->updateFiltered();
	}
}


class BasicFilterSystem : public FilterSystem
{
public:
	void addFilter( Filter& filter, int mask ) override {
		g_filters.push_back( FilterWrapper( filter, mask ) );
		g_filters.back().update();
	}
	void registerFilterable( Filterable& filterable ) override {
		filterable.updateFiltered();
		const bool inserted = g_filterables.insert( &filterable ).second;
		ASSERT_MESSAGE( inserted, "filterable already registered" );
	}
	void unregisterFilterable( Filterable& filterable ) override {
		const bool erased = g_filterables.erase( &filterable );
		ASSERT_MESSAGE( erased, "filterable not registered" );
	}
};

BasicFilterSystem g_FilterSystem;

FilterSystem& GetFilterSystem(){
	return g_FilterSystem;
}

void PerformFiltering(){
	UpdateFilters();
	SceneChangeNotify();
}

class ToggleFilterFlag
{
	const unsigned int m_mask;
public:
	ToggleItem m_item;

	ToggleFilterFlag( unsigned int mask ) : m_mask( mask ), m_item( ActiveCaller( *this ) ){
	}
	ToggleFilterFlag( const ToggleFilterFlag& other ) : m_mask( other.m_mask ), m_item( ActiveCaller( *this ) ){
	}
	void active( const BoolImportCallback& importCallback ){
		importCallback( ( g_filters_globals.exclude & m_mask ) != 0 );
	}
	typedef MemberCaller<ToggleFilterFlag, void(const BoolImportCallback&), &ToggleFilterFlag::active> ActiveCaller;
	void toggle(){
		g_filters_globals.exclude ^= m_mask;
		m_item.update();
		PerformFiltering();
	}
	void reset(){
		g_filters_globals.exclude = 0;
		m_item.update();
		PerformFiltering();
	}
	typedef MemberCaller<ToggleFilterFlag, void(), &ToggleFilterFlag::toggle> ToggleCaller;
};


typedef std::list<ToggleFilterFlag> ToggleFilterFlags;
ToggleFilterFlags g_filter_items;

void add_filter_command( unsigned int flag, const char* command, const QKeySequence& accelerator = {} ){
	g_filter_items.push_back( ToggleFilterFlag( flag ) );
	GlobalToggles_insert( command, ToggleFilterFlag::ToggleCaller( g_filter_items.back() ), ToggleItem::AddCallbackCaller( g_filter_items.back().m_item ), accelerator );
}

void InvertFilters(){
	for ( auto& toggle : g_filter_items )
	{
		toggle.toggle();
	}
}

void ResetFilters(){
	for ( auto& toggle : g_filter_items )
	{
		toggle.reset();
	}
}

static QMenu* g_filterMenu = nullptr;
void PerformFiltering();

// built-in filters as check boxes (they mirror the Filter menu), user filters in an editable table
static void Filters_dialog(){
	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( "Filters" );
	auto *layout = new QVBoxLayout( &dialog );

	std::vector<std::pair<QAction*, QCheckBox*>> builtIn;
	if ( g_filterMenu != nullptr ) {
		auto *group = new QGroupBox( "Built-in filters (checked = hidden)" );
		auto *grid = new QGridLayout( group );
		for ( QAction* action : g_filterMenu->actions() )
			if ( action->isCheckable() ) {
				auto *box = new QCheckBox( action->text().remove( '&' ) );
				box->setChecked( action->isChecked() );
				grid->addWidget( box, int( builtIn.size() ) / 4, int( builtIn.size() ) % 4 );
				builtIn.emplace_back( action, box );
			}
		layout->addWidget( group );
	}

	auto *group = new QGroupBox( "Custom filters: * and ? wildcards; materials without \"materials/\", e.g. nature/blend* or prop_*" );
	auto *box = new QVBoxLayout( group );
	auto *table = new QTableWidget( 0, 4 );
	table->setHorizontalHeaderLabels( { "Hide", "Name", "Type", "Pattern" } );
	table->horizontalHeader()->setStretchLastSection( true );
	table->verticalHeader()->hide();
	const auto addRow = [table]( const CustomFilter& c ){
		const int row = table->rowCount();
		table->insertRow( row );
		auto *on = new QTableWidgetItem;
		on->setFlags( Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable );
		on->setCheckState( c.on ? Qt::Checked : Qt::Unchecked );
		table->setItem( row, 0, on );
		table->setItem( row, 1, new QTableWidgetItem( c.name ) );
		auto *type = new QComboBox;
		type->addItems( { "Material", "Entity class" } );
		type->setCurrentIndex( c.material ? 0 : 1 );
		table->setCellWidget( row, 2, type );
		table->setItem( row, 3, new QTableWidgetItem( c.pattern ) );
	};
	for ( const auto& c : g_customFilters )
		addRow( c );
	box->addWidget( table );
	auto *buttons = new QHBoxLayout;
	auto *add = new QPushButton( "Add" );
	auto *remove = new QPushButton( "Remove" );
	buttons->addWidget( add );
	buttons->addWidget( remove );
	buttons->addStretch();
	box->addLayout( buttons );
	QObject::connect( add, &QPushButton::clicked, [&]{
		CustomFilter c;
		c.name = "New filter";
		addRow( c );
		table->editItem( table->item( table->rowCount() - 1, 3 ) );
	} );
	QObject::connect( remove, &QPushButton::clicked, [table]{
		if ( table->currentRow() >= 0 )
			table->removeRow( table->currentRow() );
	} );
	layout->addWidget( group );

	auto *ok = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
	QObject::connect( ok, &QDialogButtonBox::accepted, &dialog, &QDialog::accept );
	QObject::connect( ok, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
	layout->addWidget( ok );
	dialog.resize( 760, 560 );

	if ( dialog.exec() != QDialog::Accepted )
		return;
	const auto clean = []( QString s ){ return s.remove( '|' ).remove( ';' ).trimmed(); };
	QStringList items;
	for ( int row = 0; row < table->rowCount(); ++row )
		items << QString( "%1|%2|%3|%4" ).arg( table->item( row, 0 )->checkState() == Qt::Checked ? "1" : "0",
		                                       static_cast<QComboBox*>( table->cellWidget( row, 2 ) )->currentIndex() == 0 ? "m" : "c",
		                                       clean( table->item( row, 1 )->text() ), clean( table->item( row, 3 )->text() ) );
	g_customFiltersPref = items.join( ';' ).toLatin1().constData();
	CustomFilters_parse();
	for ( auto [ action, check ] : builtIn ) // toggling a built-in one filters too
		if ( check->isChecked() != action->isChecked() )
			action->trigger();
	PerformFiltering();
}

void Filters_constructMenu( QMenu* menu ){
	g_filterMenu = menu;
	create_menu_item_with_mnemonic( menu, "Filters...", "FiltersDialog" );
	menu->addSeparator();
	create_check_menu_item_with_mnemonic( menu, "World", "FilterWorldBrushes" );
	create_check_menu_item_with_mnemonic( menu, "Entities", "FilterEntities" );
	if ( g_pGameDescription->mGameType == "doom3" ) {
		create_check_menu_item_with_mnemonic( menu, "Visportals", "FilterVisportals" );
	}
	else
	{
		create_check_menu_item_with_mnemonic( menu, "Areaportals", "FilterAreaportals" );
	}
	create_check_menu_item_with_mnemonic( menu, "Translucent", "FilterTranslucent" );
	if ( g_pGameDescription->mGameType != "doom3" ) {
		create_check_menu_item_with_mnemonic( menu, "Liquids", "FilterLiquids" );
	}
	create_check_menu_item_with_mnemonic( menu, "Caulk", "FilterCaulk" );
	create_check_menu_item_with_mnemonic( menu, "Nodraw", "FilterNodraw" );
	create_check_menu_item_with_mnemonic( menu, "Invisible", "FilterInvisible" );
	create_check_menu_item_with_mnemonic( menu, "Clips", "FilterClips" );
	create_check_menu_item_with_mnemonic( menu, "Paths", "FilterPaths" );
	if ( g_pGameDescription->mGameType != "doom3" ) {
		create_check_menu_item_with_mnemonic( menu, "Clusterportals", "FilterClusterportals" );
	}
	create_check_menu_item_with_mnemonic( menu, "Lights", "FilterLights" );
	create_check_menu_item_with_mnemonic( menu, "Structural", "FilterStructural" );
	if ( g_pGameDescription->mGameType != "doom3" ) {
		create_check_menu_item_with_mnemonic( menu, "Lightgrid", "FilterLightgrid" );
	}
	create_check_menu_item_with_mnemonic( menu, "Patches", "FilterPatches" );
	create_check_menu_item_with_mnemonic( menu, "Details", "FilterDetails" );
	create_check_menu_item_with_mnemonic( menu, "Hints", "FilterHintsSkips" );
	create_check_menu_item_with_mnemonic( menu, "Models", "FilterModels" );
	create_check_menu_item_with_mnemonic( menu, "Triggers", "FilterTriggers" );
	if ( g_pGameDescription->mGameType != "doom3" ) {
		create_check_menu_item_with_mnemonic( menu, "Botclips", "FilterBotClips" );
		create_check_menu_item_with_mnemonic( menu, "Decals", "FilterDecals" );
	}
	create_check_menu_item_with_mnemonic( menu, "FuncGroups", "FilterFuncGroups" );
	create_check_menu_item_with_mnemonic( menu, "Point Entities", "FilterPointEntities" );
	create_check_menu_item_with_mnemonic( menu, "Sky", "FilterSky" );
	// filter manipulation
	menu->addSeparator();
	create_menu_item_with_mnemonic( menu, "Invert filters", "InvertFilters" );
	create_menu_item_with_mnemonic( menu, "Reset filters", "ResetFilters" );
}


#include "preferencesystem.h"
#include "stringio.h"

void ConstructFilters(){
	GlobalPreferenceSystem().registerPreference( "SI_Exclude", SizeImportStringCaller( g_filters_globals.exclude ), SizeExportStringCaller( g_filters_globals.exclude ) );
	GlobalPreferenceSystem().registerPreference( "SI_CustomFilters", CopiedStringImportStringCaller( g_customFiltersPref ), CopiedStringExportStringCaller( g_customFiltersPref ) );
	CustomFilters_parse();
	GlobalCommands_insert( "FiltersDialog", makeCallbackF( Filters_dialog ) );

	GlobalCommands_insert( "InvertFilters", makeCallbackF( InvertFilters ) );
	GlobalCommands_insert( "ResetFilters", makeCallbackF( ResetFilters ) );

	add_filter_command( EXCLUDE_WORLD, "FilterWorldBrushes", QKeySequence( "Alt+1" ) );
	add_filter_command( EXCLUDE_ENT, "FilterEntities", QKeySequence( "Alt+2" ) );
	if ( g_pGameDescription->mGameType == "doom3" ) {
		add_filter_command( EXCLUDE_VISPORTALS, "FilterVisportals", QKeySequence( "Alt+3" ) );
	}
	else
	{
		add_filter_command( EXCLUDE_AREAPORTALS, "FilterAreaportals", QKeySequence( "Alt+3" ) );
	}
	add_filter_command( EXCLUDE_TRANSLUCENT, "FilterTranslucent", QKeySequence( "Alt+4" ) );
	add_filter_command( EXCLUDE_LIQUIDS, "FilterLiquids", QKeySequence( "Alt+5" ) );
	add_filter_command( EXCLUDE_CAULK, "FilterCaulk", QKeySequence( "Alt+6" ) );
	add_filter_command( EXCLUDE_NODRAW, "FilterNodraw" );
	add_filter_command( EXCLUDE_INVISIBLE, "FilterInvisible" );
	add_filter_command( EXCLUDE_CLIP, "FilterClips", QKeySequence( "Alt+7" ) );
	add_filter_command( EXCLUDE_PATHS, "FilterPaths", QKeySequence( "Alt+8" ) );
	if ( g_pGameDescription->mGameType != "doom3" ) {
		add_filter_command( EXCLUDE_CLUSTERPORTALS, "FilterClusterportals", QKeySequence( "Alt+9" ) );
	}
	add_filter_command( EXCLUDE_LIGHTS, "FilterLights", QKeySequence( "Alt+0" ) );
	add_filter_command( EXCLUDE_STRUCTURAL, "FilterStructural", QKeySequence( "Ctrl+Shift+D" ) );
	if ( g_pGameDescription->mGameType != "doom3" ) {
		add_filter_command( EXCLUDE_LIGHTGRID, "FilterLightgrid" );
	}
	add_filter_command( EXCLUDE_CURVES, "FilterPatches", QKeySequence( "Ctrl+P" ) );
	add_filter_command( EXCLUDE_DETAILS, "FilterDetails", QKeySequence( "Ctrl+D" ) );
	add_filter_command( EXCLUDE_HINTSSKIPS, "FilterHintsSkips", QKeySequence( "Ctrl+H" ) );
	add_filter_command( EXCLUDE_MODELS, "FilterModels", QKeySequence( "Shift+M" ) );
	add_filter_command( EXCLUDE_TRIGGERS, "FilterTriggers", QKeySequence( "Ctrl+Shift+T" ) );
	if ( g_pGameDescription->mGameType != "doom3" ) {
		add_filter_command( EXCLUDE_BOTCLIP, "FilterBotClips", QKeySequence( "Alt+M" ) );
		add_filter_command( EXCLUDE_DECALS, "FilterDecals", QKeySequence( "Shift+D" ) );
	}
	add_filter_command( EXCLUDE_FUNC_GROUPS, "FilterFuncGroups" );
	add_filter_command( EXCLUDE_POINT_ENT, "FilterPointEntities" );
	add_filter_command( EXCLUDE_SKY, "FilterSky" );
	add_filter_command( EXCLUDE_GAMEVIEW, "FilterGameView", QKeySequence( "Ctrl+Shift+G" ) );

	PerformFiltering();
}

void DestroyFilters(){
	g_filters.clear();
}

#include "modulesystem/singletonmodule.h"
#include "modulesystem/moduleregistry.h"

class FilterAPI
{
	FilterSystem* m_filter;
public:
	typedef FilterSystem Type;
	STRING_CONSTANT( Name, "*" );

	FilterAPI(){
		ConstructFilters();

		m_filter = &GetFilterSystem();
	}
	~FilterAPI(){
		DestroyFilters();
	}
	FilterSystem* getTable(){
		return m_filter;
	}
};

typedef SingletonModule<FilterAPI> FilterModule;
typedef Static<FilterModule> StaticFilterModule;
StaticRegisterModule staticRegisterFilter( StaticFilterModule::instance() );
