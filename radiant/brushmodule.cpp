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

#include "brushmodule.h"

#include "qerplugin.h"

#include "brushnode.h"
#include "brushmanip.h"

#include "preferencesystem.h"
#include "stringio.h"

#include "map.h"
#include "qe3.h"
#include "displacement.h"
#include "mainframe.h"
#include "preferences.h"

#include "clippertool.h"
#include "select.h"
#include "commands.h"
#include <QLineEdit>
#include <QToolButton>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QComboBox>
#include <QCheckBox>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QRegularExpression>
#include <QFontDatabase>
#include <QSplitter>
#include <QTabWidget>
#include <QListWidget>
#include "ireference.h"
#include "ishaders.h"
#include <set>
#include "os/path.h"
#include "kvtext.h"
#include <map>
#include <algorithm>
#include <functional>

// the Paint Trigger / Paint Nodraw tools: every face of the selected brushes gets this material (no "materials/")
CopiedString g_paintTrigger( "tools/toolstrigger" ), g_paintNodraw( "tools/toolsnodraw" );
static void Paint_selected( const CopiedString& material ){
	Select_SetShader_Undo( ( std::string( "materials/" ) + material.c_str() ).c_str() );
}


// Export Selected as Model: the selected brushes as a studiomdl source (reference SMD, collision SMD, QC); with a studiomdl
// set (a native one, or a Windows studiomdl.exe run through Wine) compiled to an MDL in the game
// tools/ faces (nodraw, clip...) are left out of the visible model and kept in the collision; a brush with a displacement
// gives its displacement surface, as the game draws it
// ponytail: one bone, flat normals on brush faces; a displacement's collision is hulled with its brush
CopiedString g_studiomdlPath;
CopiedString g_vtexPath; ///< empty: the game's bin/vtex (the Material Editor's image import)
// the tools as set in Preferences > Paths, else the game's own bin/ ones when they are there
std::string StudiomdlPath_get(){
	if ( !string_empty( g_studiomdlPath.c_str() ) )
		return g_studiomdlPath.c_str();
	const std::string own = std::string( EnginePath_get() ) + "bin/studiomdl";
	return QFileInfo::exists( own.c_str() ) ? own : std::string();
}
CopiedString g_vbspPath, g_vvisPath, g_vradPath; ///< empty: the game's bin/vbsp, bin/vvis, bin/vrad (the build menu)
std::string CompileToolPath_get( const CopiedString& path, const char* name ){
	return !string_empty( path.c_str() ) ? std::string( path.c_str() ) : std::string( EnginePath_get() ) + "bin/" + name;
}
std::string VtexPath_get(){
	return !string_empty( g_vtexPath.c_str() ) ? std::string( g_vtexPath.c_str() ) : std::string( EnginePath_get() ) + "bin/vtex";
}
void RefreshShader( const char* name ); // texwindow.cpp
QPixmap MaterialThumbnail( const char* material ); // choreowindow.cpp
void MaterialEditor_dialog( const char* material, const char* newText ); // choreowindow.cpp
QWidget* ModelPathPreview_create( std::function<std::string()> path ); // particlewindow.cpp
void Console_ToggleShow(); // mainframe.cpp
QPlainTextEdit* CodeEdit_create( bool vmt ); // choreowindow.cpp: QC colours and completion
namespace
{
struct SmdTriangle
{
	std::string material;
	DoubleVector3 v[3];
	Vector2 uv[3];
	Vector3 normal;
	int brush;
	bool tool;	///< a tools/ material: collision only
};
// the selected brushes, and the brushes of selected brush entities (func_detail...)
std::vector<Brush*> SelectedBrushes(){
	std::vector<Brush*> brushes;
	const std::function<void( scene::Instance& )> each = [&]( scene::Instance& instance ){
		if ( BrushInstance* brush = Instance_getBrush( instance ) )
			brushes.push_back( &brush->getBrush() );
		else if ( scene::Traversable* children = Node_getTraversable( instance.path().top() ) ) {
			class Walker : public scene::Traversable::Walker
			{
				std::vector<Brush*>& m_brushes;
			public:
				Walker( std::vector<Brush*>& brushes ) : m_brushes( brushes ){}
				bool pre( scene::Node& node ) const override {
					if ( Brush* brush = Node_getBrush( node ) )
						m_brushes.push_back( brush );
					return true;
				}
			};
			children->traverse( Walker( brushes ) );
		}
	};
	class Selected : public SelectionSystem::Visitor
	{
		const std::function<void( scene::Instance& )>& m_each;
	public:
		Selected( const std::function<void( scene::Instance& )>& each ) : m_each( each ){}
		void visit( scene::Instance& instance ) const override { m_each( instance ); }
	};
	GlobalSelectionSystem().foreachSelected( Selected( each ) );
	std::sort( brushes.begin(), brushes.end() );
	brushes.erase( std::unique( brushes.begin(), brushes.end() ), brushes.end() );
	return brushes;
}
std::vector<SmdTriangle> SmdTriangles_selected(){
	std::vector<SmdTriangle> triangles;
	int brushIndex = 0;
	for ( Brush* brush : SelectedBrushes() ) {
		const int index = brushIndex++;
		bool displaced = false;
		Brush_forEachFace( *brush, [&]( Face& face ){ displaced |= face.contributes() && face.displacementMesh() != nullptr; } );
		Brush_forEachFace( *brush, [&]( Face& face ){
			if ( !face.contributes() )
				return;
			std::string material = face.GetShader();
			if ( string_equal_prefix_nocase( material.c_str(), "materials/" ) )
				material.erase( 0, 10 );
			const bool tool = string_equal_prefix_nocase( material.c_str(), "tools/" );
			const Vector3 normal = face.getPlane().plane3().normal();
			if ( const Face::DispMesh* mesh = face.displacementMesh() ) {
				// its triangles wind as Radiant's faces: turned to counter-clockwise
				for ( std::size_t i = 0; i + 2 < mesh->indices.size(); i += 3 ) {
					SmdTriangle& t = triangles.emplace_back();
					t.material = material, t.brush = index, t.tool = tool;
					const unsigned int corner[3] = { mesh->indices[i], mesh->indices[i + 2], mesh->indices[i + 1] };
					for ( int k = 0; k < 3; ++k )
						t.v[k] = mesh->points[corner[k]], t.uv[k] = Vector2( mesh->st[corner[k]].x(), 1 - mesh->st[corner[k]].y() );
					t.normal = vector3_normalised( vector3_cross( Vector3( t.v[1] - t.v[0] ), Vector3( t.v[2] - t.v[0] ) ) );
				}
				return;
			}
			const Winding& w = face.getWinding();
			// counter-clockwise from the front, as OBJ and SMD sources are; radiant's windings go the other way
			for ( std::size_t i = 1; i + 1 < w.numpoints; ++i ) {
				const std::size_t corner[3] = { 0, w.numpoints - i, w.numpoints - i - 1 };
				SmdTriangle& t = triangles.emplace_back();
				// the game draws only a displaced brush's displacement: its other faces are collision only
				t.material = material, t.normal = normal, t.brush = index, t.tool = tool || displaced;
				for ( int k = 0; k < 3; ++k )
					t.v[k] = w[corner[k]].vertex, t.uv[k] = Vector2( w[corner[k]].texcoord.x(), 1 - w[corner[k]].texcoord.y() );
			}
		} );
	}
	return triangles;
}
// a VertexLitGeneric copy of a brush material for the model: its textures and surface kept, a patch's included material read
std::string ModelMaterial_text( const std::string& material ){
	static const char* const keep[] = { "$basetexture", "$bumpmap", "$normalmap", "$surfaceprop", "$translucent", "$alphatest", "$alphatestreference",
	                                    "$nocull", "$envmap", "$envmapmask", "$envmaptint", "$basealphaenvmapmask", "$normalmapalphaenvmapmask", "$color", "$detail", "$detailscale" };
	std::map<std::string, std::string> values;
	std::string file = "materials/" + material + ".vmt";
	for ( int depth = 0; depth < 3 && !file.empty(); ++depth ) {
		const auto tokens = KeyValues_tokenize( VFS_readText( file.c_str() ) );
		file.clear();
		for ( std::size_t i = 0; i + 1 < tokens.size(); ++i ) {
			std::string key = tokens[i];
			std::transform( key.begin(), key.end(), key.begin(), ::tolower );
			if ( key == "include" )
				file = tokens[i + 1];
			for ( const char* name : keep )
				if ( key == name && !values.count( key ) && tokens[i + 1] != "{" )
					values[key] = tokens[i + 1];
		}
	}
	std::string out = "\"VertexLitGeneric\"\n{\n";
	for ( const auto& [ key, value ] : values )
		out += "\t\"" + key + "\" \"" + value + "\"\n";
	return out + "}\n";
}
std::string Smd_write( const std::vector<SmdTriangle>& triangles, const DoubleVector3& origin, bool collision ){
	std::string out = "version 1\nnodes\n0 \"root\" -1\nend\nskeleton\ntime 0\n0 0 0 0 0 0 0\nend\ntriangles\n";
	char line[256];
	for ( const SmdTriangle& t : triangles ) {
		if ( t.tool && !collision )
			continue;
		const std::string material = collision ? std::string( "phy" ) : path_get_filename_start( t.material.c_str() );
		out += material + "\n";
		for ( int k = 0; k < 3; ++k ) {
			const DoubleVector3 v = t.v[k] - origin;
			// collision: one normal for all and the brush's number as the uv, so a brush's corners weld (studiomdl finds each
			// brush as a convex piece) and touching brushes' don't
			const Vector3 n = collision ? Vector3( 0, 0, 1 ) : t.normal;
			const Vector2 uv = collision ? Vector2( float( t.brush ), 0 ) : t.uv[k];
			snprintf( line, sizeof( line ), "0 %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f\n", v.x(), v.y(), v.z(), n.x(), n.y(), n.z(), uv.x(), uv.y() );
			out += line;
		}
	}
	return out + "end\n";
}
void ExportModel_dialog(){
	const std::vector<SmdTriangle> triangles = SmdTriangles_selected();
	if ( triangles.empty() ) {
		globalWarningStream() << "Export Selected as Model: select brushes first\n";
		return;
	}
	const QString gameDir = QString( EnginePath_get() ) + gamename_get();
	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( "Export Selected to MDL" );
	dialog.resize( 1200, 680 );
	auto *form = new QFormLayout;
	auto *name = new QLineEdit( "props_custom/brush_model" );
	name->setToolTip( "Under models/: the .mdl's path without the extension" );
	auto *folder = new QLineEdit;
	auto *folderBrowse = new QPushButton( "..." );
	auto *folderRow = new QHBoxLayout;
	folderRow->addWidget( folder, 1 );
	folderRow->addWidget( folderBrowse );
	auto *origin = new QComboBox;
	origin->addItems( { "Bottom centre of the selection", "Centre of the selection", "World origin (0 0 0)" } );
	auto *staticProp = new QCheckBox( "$staticprop (for prop_static)" );
	staticProp->setChecked( true );
	auto *collision = new QCheckBox( "Collision model (each brush a convex piece)" );
	collision->setChecked( true );
	auto *materials = new QCheckBox( "Write model materials: VertexLitGeneric copies into materials/models/<model>/" );
	materials->setChecked( true );
	auto *compile = new QCheckBox( "Compile the MDL into the game after writing the sources" );
	form->addRow( "Model (models/...)", name );
	form->addRow( "Source folder", folderRow );
	form->addRow( "Origin", origin );
	form->addRow( "", staticProp );
	form->addRow( "", collision );
	form->addRow( "", materials );
	form->addRow( "", compile );
	auto *outer = new QVBoxLayout( &dialog );
	auto *splitter = new QSplitter;
	auto *left = new QWidget;
	auto *vbox = new QVBoxLayout( left );
	vbox->setContentsMargins( 0, 0, 0, 0 );
	splitter->addWidget( left );
	outer->addWidget( splitter, 1 );
	vbox->addLayout( form );
	auto *note = new QLabel( QString( "%1 triangles from the selected brushes; tools/ faces go to the collision only. Brush materials "
	                                  "(LightmappedGeneric) are not lit on models: keep \"Write model materials\" on for the game." ).arg( triangles.size() ) );
	note->setWordWrap( true );
	vbox->addWidget( note );
	// studiomdl's mesh limits (65536 indices per source: "too many indices"); its collision takes up to 256 convex pieces
	std::size_t visible = 0;
	int pieces = 0;
	for ( const SmdTriangle& t : triangles )
		visible += !t.tool, pieces = std::max( pieces, t.brush + 1 );
	if ( visible * 3 > 65536 || pieces > 256 ) {
		auto *warning = new QLabel( QString( "<b>Too big for one model:</b> %1 visible triangles (studiomdl takes about 21 000) and %2 brushes "
		                                     "(its collision takes 256 pieces). Select a part of it." ).arg( visible ).arg( pieces ) );
		warning->setWordWrap( true );
		vbox->addWidget( warning );
	}
	const auto log = []( const QString& text ){ // the export's report goes to the Console
		for ( const QString& line : text.split( '\n', Qt::SkipEmptyParts ) )
			globalOutputStream() << "Export Selected as Model: " << line.trimmed().toLocal8Bit().constData() << '\n';
	};
	// the QC as Export writes it, here to read and edit before exporting (as the Material Editor's VMT)
	auto *qcEdit = CodeEdit_create( false );
	auto *qcRow = new QHBoxLayout;
	auto *qcNote = new QLabel;
	auto *qcReset = new QPushButton( "Reset" );
	qcReset->setToolTip( "Make the QC again from the options, dropping the edits" );
	qcRow->addWidget( qcNote, 1 );
	qcRow->addWidget( qcReset );
	vbox->addWidget( new QLabel( "<b>QC</b>" ) );
	vbox->addWidget( qcEdit, 1 );
	vbox->addLayout( qcRow );
	// what the export made: the compiled model, its sources (modelsrc) and its materials (materials/models/<model>/)
	std::string previewPath; // the .mdl shown, once it exists
	auto *right = new QSplitter( Qt::Vertical );
	auto *modelLabel = new QLabel;
	auto *modelBox = new QWidget;
	auto *modelLayout = new QVBoxLayout( modelBox );
	modelLayout->setContentsMargins( 0, 0, 0, 0 );
	modelLayout->addWidget( modelLabel );
	modelLayout->addWidget( ModelPathPreview_create( [&previewPath]{ return previewPath; } ), 1 );
	right->addWidget( modelBox );
	auto *tabs = new QTabWidget;
	auto *sourcePage = new QSplitter( Qt::Vertical );
	auto *sourceList = new QListWidget;
	auto *sourceText = new QPlainTextEdit;
	sourceText->setReadOnly( true );
	sourceText->setFont( QFontDatabase::systemFont( QFontDatabase::FixedFont ) );
	sourcePage->addWidget( sourceList );
	sourcePage->addWidget( sourceText );
	auto *materialList = new QListWidget;
	materialList->setViewMode( QListView::IconMode );
	materialList->setIconSize( QSize( 72, 72 ) );
	materialList->setGridSize( QSize( 100, 104 ) );
	materialList->setResizeMode( QListView::Adjust );
	materialList->setMovement( QListView::Static );
	materialList->setWordWrap( true );
	materialList->setToolTip( "The model's materials. Double-click: edit in the Material Editor." );
	tabs->addTab( sourcePage, "Source" );
	tabs->addTab( materialList, "Material" );
	right->addWidget( tabs );
	right->setSizes( { 340, 300 } );
	splitter->addWidget( right );
	splitter->setSizes( { 620, 580 } );
	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Close );
	auto *exportButton = buttons->addButton( "Export", QDialogButtonBox::AcceptRole );
	exportButton->setAutoDefault( false ); // Return in a text field does not export
	exportButton->setDefault( false );
	buttons->button( QDialogButtonBox::Close )->setAutoDefault( false );
	outer->addWidget( buttons );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );

	const auto modelName = [=]{ return name->text().trimmed().replace( '\\', '/' ).remove( QRegularExpression( "\\.mdl$", QRegularExpression::CaseInsensitiveOption ) ); };
	const auto refreshFiles = [&]{
		const QString model = modelName();
		const QString mdl = "models/" + model + ".mdl";
		previewPath = QFileInfo::exists( gameDir + "/" + mdl ) ? mdl.toStdString() : std::string();
		modelLabel->setText( previewPath.empty() ? "<i>" + mdl + " not compiled yet</i>" : "<b>" + mdl + "</b>" );
		const QString current = sourceList->currentItem() != nullptr ? sourceList->currentItem()->text() : QString();
		sourceList->clear();
		for ( const QFileInfo& file : QDir( folder->text().trimmed() ).entryInfoList( { "*.qc", "*.smd", "*.txt" }, QDir::Files, QDir::Name ) ) {
			auto *item = new QListWidgetItem( file.fileName(), sourceList );
			item->setData( Qt::UserRole, file.filePath() );
			item->setToolTip( file.filePath() );
			if ( file.fileName() == current )
				sourceList->setCurrentItem( item );
		}
		if ( sourceList->currentItem() == nullptr )
			sourceText->clear();
		materialList->clear();
		const QString materialDir = "models/" + model + "/";
		for ( const QFileInfo& file : QDir( gameDir + "/materials/" + materialDir ).entryInfoList( { "*.vmt" }, QDir::Files, QDir::Name ) ) {
			const QString material = materialDir + file.completeBaseName();
			const QPixmap thumb = MaterialThumbnail( material.toUtf8().constData() );
			auto *item = new QListWidgetItem( thumb.isNull() ? QIcon() : QIcon( thumb.scaled( 72, 72, Qt::KeepAspectRatio, Qt::SmoothTransformation ) ), file.completeBaseName(), materialList );
			item->setData( Qt::UserRole, material );
			item->setToolTip( "materials/" + material + ".vmt" );
		}
	};
	QObject::connect( sourceList, &QListWidget::currentItemChanged, [&]( QListWidgetItem* item ){
		if ( item == nullptr )
			return;
		QFile file( item->data( Qt::UserRole ).toString() );
		sourceText->setPlainText( file.open( QIODevice::ReadOnly ) ? QString::fromUtf8( file.read( 256 * 1024 ) ) : QString() );
	} );
	QObject::connect( materialList, &QListWidget::itemDoubleClicked, [&]( QListWidgetItem* item ){
		MaterialEditor_dialog( item->data( Qt::UserRole ).toString().toUtf8().constData(), "" );
		refreshFiles();
	} );
	const auto defaultFolder = [=]{ return gameDir + "/modelsrc/" + name->text().trimmed(); };
	folder->setText( defaultFolder() );
	QObject::connect( name, &QLineEdit::textEdited, [=]{ folder->setText( defaultFolder() ); } );
	QObject::connect( folder, &QLineEdit::textChanged, refreshFiles );
	refreshFiles();
	// the QC as Export will write it: made from the options until edited here, then kept as typed (Reset makes it again)
	const auto makeQc = [&]{
		const std::string model = modelName().toStdString(), base = QFileInfo( modelName() ).fileName().toStdString();
		std::set<std::string> materialDirs;
		for ( const SmdTriangle& t : triangles )
			if ( !t.tool ) {
				const std::size_t slash = t.material.rfind( '/' );
				materialDirs.insert( slash == std::string::npos ? "" : t.material.substr( 0, slash + 1 ) );
			}
		if ( materials->isChecked() ) // the copies, found by their names under the model's own folder
			materialDirs = { "models/" + model + "/" };
		std::string qc = "$modelname \"" + model + ".mdl\"\n";
		for ( const std::string& materialDir : materialDirs )
			qc += "$cdmaterials \"" + materialDir + "\"\n";
		if ( staticProp->isChecked() )
			qc += "$staticprop\n";
		qc += "$surfaceprop \"default\"\n$body \"body\" \"" + base + ".smd\"\n$sequence \"idle\" \"" + base + ".smd\"\n";
		if ( collision->isChecked() )
			qc += "$collisionmodel \"" + base + "_phys.smd\"\n{\n\t$concave\n\t$maxconvexpieces 256\n}\n";
		return qc;
	};
	const auto makeQcText = [&]( bool force ){
		if ( !force && qcEdit->document()->isModified() )
			return;
		qcEdit->setPlainText( QString::fromStdString( makeQc() ) );
		qcEdit->document()->setModified( false );
		qcNote->setText( "<i>Made from the options; edit it to change what Export writes.</i>" );
	};
	makeQcText( true );
	QObject::connect( qcEdit, &QPlainTextEdit::modificationChanged, [&]( bool edited ){
		if ( edited )
			qcNote->setText( "<b>Edited:</b> Export writes it as it is; the options no longer change it." );
	} );
	QObject::connect( qcReset, &QPushButton::clicked, [&]{ makeQcText( true ); } );
	QObject::connect( name, &QLineEdit::textChanged, [&]{ makeQcText( false ); } );
	for ( QCheckBox* option : { staticProp, collision, materials } )
		QObject::connect( option, &QCheckBox::toggled, [&]{ makeQcText( false ); } );
	QObject::connect( folderBrowse, &QPushButton::clicked, [&]{
		const QString picked = QFileDialog::getExistingDirectory( &dialog, "Source folder", folder->text() );
		if ( !picked.isEmpty() )
			folder->setText( picked );
	} );
	// studiomdl is set in Preferences > Paths (a native one, or studiomdl.exe run with Wine)
	const QString studiomdl = QString::fromStdString( StudiomdlPath_get() );
	compile->setEnabled( !studiomdl.isEmpty() );
	compile->setToolTip( studiomdl.isEmpty() ? "Set studiomdl in Preferences > Paths" : "studiomdl: " + studiomdl );

	QProcess process;
	const auto output = [&]( const QByteArray& bytes ){ // in the dialog and the Console
		const QString text = QString::fromLocal8Bit( bytes ).trimmed();
		for ( const QString& line : text.split( '\n', Qt::SkipEmptyParts ) )
			globalOutputStream() << "studiomdl: " << line.trimmed().toLocal8Bit().constData() << '\n';
	};
	QObject::connect( &process, &QProcess::readyReadStandardOutput, [&]{ output( process.readAllStandardOutput() ); } );
	QObject::connect( &process, &QProcess::readyReadStandardError, [&]{ output( process.readAllStandardError() ); } );
	QObject::connect( &process, &QProcess::finished, [&]( int code ){
		log( code == 0 ? "studiomdl finished: models/" + name->text().trimmed() + ".mdl" : QString( "studiomdl failed (exit code %1)" ).arg( code ) );
		if ( code == 0 ) { // the preview (and any entity using it) reads the new model
			const std::string mdl = "models/" + modelName().toStdString() + ".mdl";
			GlobalReferenceCache().capture( mdl.c_str() )->refresh();
			GlobalReferenceCache().release( mdl.c_str() );
		}
		refreshFiles();
		globalOutputStream() << "Export Selected as Model: studiomdl exit code " << code << '\n';
		exportButton->setEnabled( true );
	} );
	QObject::connect( exportButton, &QPushButton::clicked, [&]{
		const QString model = modelName();
		if ( model.isEmpty() || folder->text().trimmed().isEmpty() )
			return;
		// the origin the model is built around
		DoubleVector3 mins( 1e9, 1e9, 1e9 ), maxs( -1e9, -1e9, -1e9 );
		for ( const SmdTriangle& t : triangles )
			for ( const DoubleVector3& v : t.v )
				for ( int a = 0; a < 3; ++a )
					mins[a] = std::min( mins[a], v[a] ), maxs[a] = std::max( maxs[a], v[a] );
		DoubleVector3 centre = ( mins + maxs ) * 0.5;
		if ( origin->currentIndex() == 0 )
			centre.z() = mins.z();
		else if ( origin->currentIndex() == 2 )
			centre = DoubleVector3( 0, 0, 0 );
		const QString base = QFileInfo( model ).fileName(), dir = folder->text().trimmed();
		QDir().mkpath( dir );
		const auto write = [&]( const QString& file, const std::string& text ){
			QFile out( dir + "/" + file );
			if ( !out.open( QIODevice::WriteOnly | QIODevice::Truncate ) ) {
				log( "Could not write " + out.fileName() );
				return false;
			}
			out.write( text.c_str() );
			log( "Wrote " + out.fileName() );
			return true;
		};
		std::set<std::string> used;
		for ( const SmdTriangle& t : triangles )
			if ( !t.tool )
				used.insert( t.material );
		if ( materials->isChecked() ) { // the copies, found by their names under the model's own folder
			const std::string folder = "materials/models/" + model.toStdString() + "/";
			for ( const std::string& material : used ) {
				const QString path = gameDir + "/" + ( folder + path_get_filename_start( material.c_str() ) + ".vmt" ).c_str();
				QDir().mkpath( QFileInfo( path ).path() );
				QFile out( path );
				if ( out.open( QIODevice::WriteOnly | QIODevice::Truncate ) ) {
					out.write( ModelMaterial_text( material ).c_str() );
					log( "Wrote " + path );
				}
				else
					log( "Could not write " + path );
			}
			for ( const std::string& material : used ) // only these read again: the compiled model shows them
				GlobalShaderSystem().reloadShader( ( "materials/models/" + model.toStdString() + "/" + path_get_filename_start( material.c_str() ) ).c_str() );
			if ( !used.empty() )
				RefreshShader( ( "models/" + model.toStdString() + "/" + path_get_filename_start( used.begin()->c_str() ) ).c_str() );
		}
		const std::string qc = qcEdit->toPlainText().toStdString(); // as shown in the QC tab, edits included
		if ( !write( base + ".smd", Smd_write( triangles, centre, false ) )
		  || ( collision->isChecked() && !write( base + "_phys.smd", Smd_write( triangles, centre, true ) ) )
		  || !write( base + ".qc", qc ) )
			return;
		globalOutputStream() << "Export Selected as Model: wrote " << dir.toUtf8().constData() << "/" << base.toUtf8().constData() << ".qc\n";
		refreshFiles();
		if ( !compile->isChecked() )
			return;
		// a Windows studiomdl through Wine, its paths as Wine's Z: drive
		QString program = studiomdl, qcPath = dir + "/" + base + ".qc", game = gameDir;
		QStringList arguments;
		if ( program.endsWith( ".exe", Qt::CaseInsensitive ) ) {
			QString wine = QStandardPaths::findExecutable( "wine" );
			if ( wine.isEmpty() )
				wine = QStandardPaths::findExecutable( "wine", { "/opt/homebrew/bin", "/usr/local/bin" } );
			if ( wine.isEmpty() ) {
				log( "studiomdl.exe needs Wine, which was not found" );
				return;
			}
			const auto windows = []( QString path ){ return "Z:" + path.replace( '/', '\\' ); };
			arguments << program;
			program = wine, qcPath = windows( qcPath ), game = windows( game );
		}
		arguments << "-game" << game << "-nop4" << "-verbose" << qcPath;
		log( "> " + program + " " + arguments.join( ' ' ) );
		exportButton->setEnabled( false );
		Console_ToggleShow(); // studiomdl's report shows as it comes
		process.start( program, arguments );
		if ( !process.waitForStarted( 5000 ) ) {
			log( "Could not start " + program );
			exportButton->setEnabled( true );
		}
	} );
	dialog.exec();
	if ( process.state() != QProcess::NotRunning ) {
		process.kill();
		process.waitForFinished( 2000 );
	}
}
}

bool g_multipleBrushTypes = false;
EBrushType g_brushTypes[3];
int g_brushType;
bool g_brush_always_caulk = false;

bool getTextureLockEnabled(){
	return g_brush_texturelock_enabled;
}

const char* getTexdefTypeIdLabel(){
	return g_bp_globals.m_texdefTypeId == TEXDEFTYPEID_QUAKE ? "AP"
	     : g_bp_globals.m_texdefTypeId == TEXDEFTYPEID_BRUSHPRIMITIVES ? "BP"
	     : "220";
}

const char* BrushType_getName( EBrushType type ){
	switch ( type )
	{
	case eBrushTypeQuake:
	case eBrushTypeQuake2:
	case eBrushTypeQuake3:
		return "Axial Projection";
	case eBrushTypeQuake2BP:
	case eBrushTypeQuake3BP:
		return "Brush Primitives";
	case eBrushTypeQuake2Valve220:
	case eBrushTypeQuake3Valve220:
	case eBrushTypeValve220:
		return "Valve 220";
	case eBrushTypeValveSource:
		return "Valve Source";
	case eBrushTypeDoom3:
		return "Doom3";
	case eBrushTypeQuake4:
		return "Quake4";
	default:
		return "unknown";
	}
}

void Face_importSnapPlanes( bool value ){
	Face::m_quantise = value ? quantiseInteger : quantiseFloating;
}

void Face_exportSnapPlanes( const BoolImportCallback& importer ){
	importer( Face::m_quantise == quantiseInteger );
}

void Brush_constructPreferences( PreferencesPage& page ){
	page.appendSpinner(
		"Default texture scale",
		g_texdef_default_scale,
		0.0625,
		64,
		4
	);
	if ( g_multipleBrushTypes ) {
		const char* names[] = { BrushType_getName( g_brushTypes[0] ), BrushType_getName( g_brushTypes[1] ), BrushType_getName( g_brushTypes[2] ) };
		page.appendCombo(
		    "New map Brush Type",
		    g_brushType,
		    StringArrayRange( names )
		);
	}
	// d1223m
	page.appendCheckBox( "",
	                     "Always use caulk for new brushes",
	                     g_brush_always_caulk
	                   );
	page.appendCheckBox(
	    "Dangerous!", "Snap plane points to integer grid (may break brushes)",
	    makeCallbackF( Face_importSnapPlanes ),
	    makeCallbackF( Face_exportSnapPlanes )
	);
}
// a material row: its name, editable, and the Material Browser as picker
static void Paint_appendMaterialRow( PreferencesPage& page, const char* label, CopiedString& material ){
	std::string MaterialPicker_dialog( const char* key, const char* current ); // choreowindow.cpp
	const int row = page.grid()->rowCount();
	page.grid()->addWidget( new QLabel( label ), row, 0 );
	auto *hbox = new QHBoxLayout;
	auto *edit = new QLineEdit( material.c_str() );
	auto *pick = new QToolButton;
	pick->setText( "..." );
	pick->setToolTip( "Pick from the Material Browser" );
	hbox->addWidget( edit, 1 );
	hbox->addWidget( pick );
	page.grid()->addLayout( hbox, row, 1 );
	QObject::connect( edit, &QLineEdit::textChanged, [&material]( const QString& text ){ material = text.trimmed().toLatin1().constData(); } );
	QObject::connect( pick, &QToolButton::clicked, [edit, label](){
		const std::string picked = MaterialPicker_dialog( label, edit->text().toLatin1().constData() );
		if ( !picked.empty() )
			edit->setText( picked.c_str() );
	} );
}
void Brush_constructPage( PreferenceGroup& group ){
	PreferencesPage page( group.createPage( "Brush", "Brush Settings" ) );
	Brush_constructPreferences( page );
	Paint_appendMaterialRow( page, "Paint Trigger material", g_paintTrigger );
	Paint_appendMaterialRow( page, "Paint Nodraw material", g_paintNodraw );
}
void Brush_registerPreferencesPage(){
	PreferencesDialog_addSettingsPage( makeCallbackF( Brush_constructPage ) );
}

void Brush_toggleFormat( EBrushType type ){
	if( g_multipleBrushTypes ){
		Brush::destroyStatic();
		Brush::constructStatic( type );
	}
}

void Brush_unlatchPreferences(){
	if( g_multipleBrushTypes )
		Brush_toggleFormat( g_brushTypes[g_brushType] );
}

void Brush_Construct( EBrushType type ){
	if ( g_multipleBrushTypes ) {
		for ( int i = 0; i < 3; ++i ){
			if( g_brushTypes[i] == type ){
				g_brushType = i;
				break;
			}
		}
		GlobalPreferenceSystem().registerPreference(
		    "BrushType",
		    IntImportStringCaller( g_brushType ),
		    IntExportStringCaller( g_brushType )
		);
		type = g_brushTypes[g_brushType];
	}
	// d1223m
	GlobalPreferenceSystem().registerPreference(
	    "BrushAlwaysCaulk",
	    BoolImportStringCaller( g_brush_always_caulk ),
	    BoolExportStringCaller( g_brush_always_caulk ) );

	GlobalPreferenceSystem().registerPreference( "PaintTriggerMaterial", CopiedStringImportStringCaller( g_paintTrigger ), CopiedStringExportStringCaller( g_paintTrigger ) );
	GlobalPreferenceSystem().registerPreference( "PaintNodrawMaterial", CopiedStringImportStringCaller( g_paintNodraw ), CopiedStringExportStringCaller( g_paintNodraw ) );
	GlobalPreferenceSystem().registerPreference( "StudiomdlPath", CopiedStringImportStringCaller( g_studiomdlPath ), CopiedStringExportStringCaller( g_studiomdlPath ) );
	GlobalPreferenceSystem().registerPreference( "VtexPath", CopiedStringImportStringCaller( g_vtexPath ), CopiedStringExportStringCaller( g_vtexPath ) );
	GlobalPreferenceSystem().registerPreference( "VbspPath", CopiedStringImportStringCaller( g_vbspPath ), CopiedStringExportStringCaller( g_vbspPath ) );
	GlobalPreferenceSystem().registerPreference( "VvisPath", CopiedStringImportStringCaller( g_vvisPath ), CopiedStringExportStringCaller( g_vvisPath ) );
	GlobalPreferenceSystem().registerPreference( "VradPath", CopiedStringImportStringCaller( g_vradPath ), CopiedStringExportStringCaller( g_vradPath ) );
	GlobalCommands_insert( "ExportSelectedModel", makeCallbackF( ExportModel_dialog ) );
	GlobalCommands_insert( "PaintTrigger", makeCallbackF( +[](){ Paint_selected( g_paintTrigger ); } ) );
	GlobalCommands_insert( "PaintNodraw", makeCallbackF( +[](){ Paint_selected( g_paintNodraw ); } ) );

	Brush_registerCommands();
	void Groups_registerCommands();
	Groups_registerCommands();
	Displacement_registerCommands();
	Brush_registerPreferencesPage();

	BrushFilters_construct();

	BrushClipPlane::constructStatic();
	BrushInstance::constructStatic();
	Brush::constructStatic( type );
	Face::m_quantise = quantiseFloating;

	Brush::m_maxWorldCoord = g_MaxWorldCoord;
	BrushInstance::m_counter = &g_brushCount;

	g_texdef_default_scale = 0.5f;
	const char* value = g_pGameDescription->getKeyValue( "default_scale" );
	if ( !string_empty( value ) ) {
		const float scale = atof( value );
		if ( scale != 0 ) {
			g_texdef_default_scale = scale;
		}
		else
		{
			globalErrorStream() << "error parsing \"default_scale\" attribute\n";
		}
	}

	g_texdef_default_lightmapscale = 16;
	value = g_pGameDescription->getKeyValue( "default_lightmapscale" );
	if ( !string_empty( value ) ) {
		const float scale = atof( value );
		if ( scale != 0 ) {
			g_texdef_default_lightmapscale = scale;
		}
		else
		{
			globalErrorStream() << "error parsing \"default_lightmapscale\" attribute\n";
		}
	}

	GlobalPreferenceSystem().registerPreference( "TextureLock", BoolImportStringCaller( g_brush_texturelock_enabled ), BoolExportStringCaller( g_brush_texturelock_enabled ) );
	GlobalPreferenceSystem().registerPreference( "TextureVertexLock", BoolImportStringCaller( g_brush_textureVertexlock_enabled ), BoolExportStringCaller( g_brush_textureVertexlock_enabled ) );
	GlobalPreferenceSystem().registerPreference( "BrushSnapPlanes", makeBoolStringImportCallback( FreeCaller<void(bool), Face_importSnapPlanes>() ), makeBoolStringExportCallback( FreeCaller<void(const BoolImportCallback&), Face_exportSnapPlanes>() ) );
	GlobalPreferenceSystem().registerPreference( "TexdefDefaultScale", FloatImportStringCaller( g_texdef_default_scale ), FloatExportStringCaller( g_texdef_default_scale ) );
	GlobalPreferenceSystem().registerPreference( "TexdefDefaultLightmapScale", FloatImportStringCaller( g_texdef_default_lightmapscale ), FloatExportStringCaller( g_texdef_default_lightmapscale ) );

	GridStatus_getTextureLockEnabled = getTextureLockEnabled;
	GridStatus_getTexdefTypeIdLabel = getTexdefTypeIdLabel;
	g_texture_lock_status_changed = makeCallbackF( GridStatus_changed );

	Clipper_Construct();
}

void Brush_Destroy(){
	Clipper_Destroy();

	Brush::m_maxWorldCoord = 0;
	BrushInstance::m_counter = 0;

	Brush::destroyStatic();
	BrushInstance::destroyStatic();
	BrushClipPlane::destroyStatic();
}

void Brush_clipperColourChanged(){
	BrushClipPlane::destroyStatic();
	BrushClipPlane::constructStatic();
}

void BrushFaceData_fromFace( const BrushFaceDataCallback& callback, Face& face ){
	_QERFaceData faceData;
	faceData.m_p0 = face.getPlane().planePoints()[0];
	faceData.m_p1 = face.getPlane().planePoints()[1];
	faceData.m_p2 = face.getPlane().planePoints()[2];
	faceData.m_shader = face.GetShader();
	faceData.m_texdef = face.getTexdef().m_projection.m_texdef;
	faceData.contents = face.getShader().m_flags.m_contentFlags;
	faceData.flags = face.getShader().m_flags.m_surfaceFlags;
	faceData.value = face.getShader().m_flags.m_value;
	faceData.id = face.m_id;
	faceData.extra = face.m_extra.c_str();
	faceData.contributes = face.contributes();
	callback( faceData );
}
typedef ConstReferenceCaller<BrushFaceDataCallback, void(Face&), BrushFaceData_fromFace> BrushFaceDataFromFaceCaller;
typedef Callback<void(Face&)> FaceCallback;

class Quake3BrushCreator : public BrushCreator
{
public:
	scene::Node& createBrush() override {
		return ( new BrushNode )->node();
	}
	EBrushType getFormat() const override {
		return Brush::m_type;
	}
	void toggleFormat( EBrushType type ) const override {
		Brush_toggleFormat( type );
	}
	void Brush_forEachFace( scene::Node& brush, const BrushFaceDataCallback& callback ) override {
		::Brush_forEachFace( *Node_getBrush( brush ), FaceCallback( BrushFaceDataFromFaceCaller( callback ) ) );
	}
	bool Brush_addFace( scene::Node& brush, const _QERFaceData& faceData ) override {
		Node_getBrush( brush )->undoSave();
		return Node_getBrush( brush )->addPlane( faceData.m_p0, faceData.m_p1, faceData.m_p2, faceData.m_shader, TextureProjection( faceData.m_texdef, brushprimit_texdef_t(), Vector3( 0, 0, 0 ), Vector3( 0, 0, 0 ) ) ) != 0;
	}
	void Brush_setFaceExtras( scene::Node& brush, const char* const* extras, std::size_t count ) override {
		std::size_t i = 0;
		for ( const auto& face : *Node_getBrush( brush ) )
			if ( i < count )
				face->m_extra = extras[i++];
		Node_getBrush( brush )->displacementsChanged();
	}
	int nextFaceId() override {
		return Scene_nextFaceId();
	}
	void Brush_faceWinding( scene::Node& brush, std::size_t index, std::vector<Vector3>& points, std::vector<Vector2>& uvs ) override {
		std::size_t i = 0;
		for ( const auto& face : *Node_getBrush( brush ) )
			if ( i++ == index )
				for ( const auto& corner : face->getWinding() ) {
					points.push_back( corner.vertex );
					uvs.push_back( corner.texcoord );
				}
	}
	bool Brush_faceDisplacement( scene::Node& brush, std::size_t index, std::vector<Vector3>& triangles ) override {
		std::size_t i = 0;
		for ( const auto& face : *Node_getBrush( brush ) )
			if ( i++ == index ) {
				const Face::DispMesh* mesh = face->displacementMesh();
				if ( mesh == nullptr )
					return false;
				for ( const unsigned int k : mesh->indices )
					triangles.push_back( mesh->points[k] );
				return true;
			}
		return false;
	}
	void Brush_setFaceIds( scene::Node& brush, const int* ids, std::size_t count ) override {
		std::size_t i = 0;
		for ( const auto& face : *Node_getBrush( brush ) )
			if ( i < count )
				face->m_id = ids[i++];
	}
};

Quake3BrushCreator g_Quake3BrushCreator;

BrushCreator& GetBrushCreator(){
	return g_Quake3BrushCreator;
}

#include "modulesystem/singletonmodule.h"
#include "modulesystem/moduleregistry.h"


class BrushDependencies :
	public GlobalRadiantModuleRef,
	public GlobalSceneGraphModuleRef,
	public GlobalShaderCacheModuleRef,
	public GlobalSelectionModuleRef,
	public GlobalOpenGLModuleRef,
	public GlobalUndoModuleRef,
	public GlobalFilterModuleRef
{
};

class BrushDoom3API : public TypeSystemRef
{
	BrushCreator* m_brushdoom3;
public:
	typedef BrushCreator Type;
	STRING_CONSTANT( Name, "doom3" );

	BrushDoom3API(){
		Brush_Construct( eBrushTypeDoom3 );

		m_brushdoom3 = &GetBrushCreator();
	}
	~BrushDoom3API(){
		Brush_Destroy();
	}
	BrushCreator* getTable(){
		return m_brushdoom3;
	}
};

typedef SingletonModule<BrushDoom3API, BrushDependencies> BrushDoom3Module;
typedef Static<BrushDoom3Module> StaticBrushDoom3Module;
StaticRegisterModule staticRegisterBrushDoom3( StaticBrushDoom3Module::instance() );


class BrushQuake4API : public TypeSystemRef
{
	BrushCreator* m_brushquake4;
public:
	typedef BrushCreator Type;
	STRING_CONSTANT( Name, "quake4" );

	BrushQuake4API(){
		Brush_Construct( eBrushTypeQuake4 );

		m_brushquake4 = &GetBrushCreator();
	}
	~BrushQuake4API(){
		Brush_Destroy();
	}
	BrushCreator* getTable(){
		return m_brushquake4;
	}
};

typedef SingletonModule<BrushQuake4API, BrushDependencies> BrushQuake4Module;
typedef Static<BrushQuake4Module> StaticBrushQuake4Module;
StaticRegisterModule staticRegisterBrushQuake4( StaticBrushQuake4Module::instance() );


class BrushQuake3API : public TypeSystemRef
{
	BrushCreator* m_brushquake3;
public:
	typedef BrushCreator Type;
	STRING_CONSTANT( Name, "quake3" );

	BrushQuake3API(){
		g_multipleBrushTypes = true;
		g_brushTypes[0] = eBrushTypeQuake3;
		g_brushTypes[1] = eBrushTypeQuake3BP;
		g_brushTypes[2] = eBrushTypeQuake3Valve220;

		Brush_Construct( eBrushTypeQuake3BP );

		m_brushquake3 = &GetBrushCreator();
	}
	~BrushQuake3API(){
		Brush_Destroy();
	}
	BrushCreator* getTable(){
		return m_brushquake3;
	}
};

typedef SingletonModule<BrushQuake3API, BrushDependencies> BrushQuake3Module;
typedef Static<BrushQuake3Module> StaticBrushQuake3Module;
StaticRegisterModule staticRegisterBrushQuake3( StaticBrushQuake3Module::instance() );


class BrushQuake2API : public TypeSystemRef
{
	BrushCreator* m_brushquake2;
public:
	typedef BrushCreator Type;
	STRING_CONSTANT( Name, "quake2" );

	BrushQuake2API(){
		g_multipleBrushTypes = true;
		g_brushTypes[0] = eBrushTypeQuake2;
		g_brushTypes[1] = eBrushTypeQuake2BP;
		g_brushTypes[2] = eBrushTypeQuake2Valve220;

		Brush_Construct( eBrushTypeQuake2 );

		m_brushquake2 = &GetBrushCreator();
	}
	~BrushQuake2API(){
		Brush_Destroy();
	}
	BrushCreator* getTable(){
		return m_brushquake2;
	}
};

typedef SingletonModule<BrushQuake2API, BrushDependencies> BrushQuake2Module;
typedef Static<BrushQuake2Module> StaticBrushQuake2Module;
StaticRegisterModule staticRegisterBrushQuake2( StaticBrushQuake2Module::instance() );


class BrushQuake1API : public TypeSystemRef
{
	BrushCreator* m_brushquake1;
public:
	typedef BrushCreator Type;
	STRING_CONSTANT( Name, "quake" );

	BrushQuake1API(){
		g_multipleBrushTypes = true;
		g_brushTypes[0] = eBrushTypeQuake;
		g_brushTypes[1] = eBrushTypeQuake3BP;
		g_brushTypes[2] = eBrushTypeValve220;

		Brush_Construct( eBrushTypeQuake );

		m_brushquake1 = &GetBrushCreator();
	}
	~BrushQuake1API(){
		Brush_Destroy();
	}
	BrushCreator* getTable(){
		return m_brushquake1;
	}
};

typedef SingletonModule<BrushQuake1API, BrushDependencies> BrushQuake1Module;
typedef Static<BrushQuake1Module> StaticBrushQuake1Module;
StaticRegisterModule staticRegisterBrushQuake1( StaticBrushQuake1Module::instance() );


class BrushHalfLifeAPI : public TypeSystemRef
{
	BrushCreator* m_brushhalflife;
public:
	typedef BrushCreator Type;
	STRING_CONSTANT( Name, "halflife" );

	BrushHalfLifeAPI(){
		Brush_Construct( eBrushTypeValve220 );

		m_brushhalflife = &GetBrushCreator();
	}
	~BrushHalfLifeAPI(){
		Brush_Destroy();
	}
	BrushCreator* getTable(){
		return m_brushhalflife;
	}
};

typedef SingletonModule<BrushHalfLifeAPI, BrushDependencies> BrushHalfLifeModule;
typedef Static<BrushHalfLifeModule> StaticBrushHalfLifeModule;
StaticRegisterModule staticRegisterBrushHalfLife( StaticBrushHalfLifeModule::instance() );


class BrushSourceAPI : public TypeSystemRef
{
	BrushCreator* m_brushsource;
public:
	typedef BrushCreator Type;
	STRING_CONSTANT( Name, "source" );

	BrushSourceAPI(){
		Brush_Construct( eBrushTypeValveSource );

		m_brushsource = &GetBrushCreator();
	}
	~BrushSourceAPI(){
		Brush_Destroy();
	}
	BrushCreator* getTable(){
		return m_brushsource;
	}
};

typedef SingletonModule<BrushSourceAPI, BrushDependencies> BrushSourceModule;
typedef Static<BrushSourceModule> StaticBrushSourceModule;
StaticRegisterModule staticRegisterBrushSource( StaticBrushSourceModule::instance() );
