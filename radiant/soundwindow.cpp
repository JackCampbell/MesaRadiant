// Sound Browser: the game's sound files (sound/*.wav|mp3) and soundscript entries (scripts/game_sounds_manifest.txt),
// played by an in-process mixer on macOS (afplay for what it can't decode; ffplay elsewhere), and a button that writes the chosen one into the selected entities' "message" (ambient_generic).

#include "kvtext.h"
#include "iarchive.h"
#include "idatastream.h"
#include "itextstream.h"
#include "iundo.h"
#include "iselection.h"
#include "entity.h"
#include "mainframe.h"
#include "stream/stringstream.h"
#include "generic/callback.h"
#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include <QDialog>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QComboBox>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QLabel>
#include <QProcess>
#include <QDir>
#include <QFile>
#include <QTimer>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QTabWidget>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QInputDialog>
#include <QMessageBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QRegularExpression>
#include <filesystem>
#include <cctype>
#include <QRandomGenerator>
#include <QtEndian>
#include <memory>
#include <cmath>
#include <optional>
#include <mutex>
#include <QPointer>
#include "math/vector.h"
#include "soundmix.h"
#include "camwindow.h"
#include "ientity.h"
#include "scenelib.h"
#include "stringio.h"

namespace
{
// a wave's samples, -1..1, channels interleaved
struct Pcm
{
	int rate = 0, channels = 1;
	std::vector<float> samples;
};
// a PCM .wav (8 or 16 bit) read; false for anything else: ADPCM, mp3
bool pcmRead( const QByteArray& wav, Pcm& pcm ){
	if ( wav.size() < 12 || !wav.startsWith( "RIFF" ) || wav.mid( 8, 4 ) != "WAVE" )
		return false;
	int format = 0, bits = 0;
	for ( qsizetype at = 12; at + 8 <= wav.size(); ) {
		const uchar* chunk = reinterpret_cast<const uchar*>( wav.constData() ) + at;
		const quint32 size = qFromLittleEndian<quint32>( chunk + 4 );
		const qsizetype length = std::min<qsizetype>( size, wav.size() - at - 8 );
		if ( std::memcmp( chunk, "fmt ", 4 ) == 0 && length >= 16 ) {
			format = qFromLittleEndian<quint16>( chunk + 8 );
			pcm.channels = qFromLittleEndian<quint16>( chunk + 10 );
			pcm.rate = qFromLittleEndian<quint32>( chunk + 12 );
			bits = qFromLittleEndian<quint16>( chunk + 22 );
		}
		else if ( std::memcmp( chunk, "data", 4 ) == 0 ) {
			if ( format != 1 || ( bits != 8 && bits != 16 ) || pcm.channels < 1 || pcm.rate < 1 )
				return false;
			pcm.samples.resize( length / ( bits / 8 ) );
			for ( std::size_t i = 0; i < pcm.samples.size(); ++i )
				pcm.samples[i] = bits == 8 ? ( chunk[8 + i] - 128 ) / 128.f : qFromLittleEndian<qint16>( chunk + 8 + 2 * i ) / 32768.f;
			return true;
		}
		at += 8 + size + ( size & 1 );
	}
	return false;
}
// a 16 bit .wav of them
QByteArray pcmWav( const Pcm& pcm ){
	QByteArray out;
	const auto put = [&]<typename T>( T value ){
		value = qToLittleEndian( value );
		out.append( reinterpret_cast<const char*>( &value ), sizeof( T ) );
	};
	const quint32 data = quint32( pcm.samples.size() * 2 );
	out += "RIFF";
	put( quint32( 36 + data ) );
	out += "WAVEfmt ";
	put( quint32( 16 ) ), put( quint16( 1 ) ), put( quint16( pcm.channels ) ), put( quint32( pcm.rate ) );
	put( quint32( pcm.rate * pcm.channels * 2 ) ), put( quint16( pcm.channels * 2 ) ), put( quint16( 16 ) );
	out += "data";
	put( data );
	for ( const float sample : pcm.samples )
		put( qint16( std::lround( std::clamp( sample, -1.f, 1.f ) * 32767 ) ) );
	return out;
}

QByteArray soundFile( const std::string& path ){
	ArchiveFile* file = path.empty() ? nullptr : GlobalFileSystem().openFile( path.c_str() );
	if ( file == nullptr )
		return {};
	QByteArray bytes( int( file->size() ), 0 );
	file->getInputStream().read( reinterpret_cast<InputStream::byte_type*>( bytes.data() ), bytes.size() );
	file->release();
	return bytes;
}

SoundListener cameraListener(){ // GUI thread only
	CamWnd* camera = g_pParentWnd != nullptr ? g_pParentWnd->GetCamWnd() : nullptr;
	return camera == nullptr ? SoundListener{} : SoundListener{ Camera_getOrigin( *camera ), float( degrees_to_radians( Camera_getAngles( *camera )[CAMERA_YAW] ) ), true };
}

SoundVoice voiceOf( Pcm& pcm, int rate, float volume, float pitch, const Vector3* at, float soundlevel, bool loop ){ // takes pcm's samples
	return { std::move( pcm.samples ), pcm.channels, double( pcm.rate ) * pitch / rate, volume, soundlevel, at != nullptr ? std::optional( *at ) : std::nullopt, loop };
}

// the voices mixed in-process into one audio output (SoundOutput_start, macOS), each buffer's gain and pan from where the
// camera is then (read on the GUI thread every 30 ms). Callers keep a QProcess per voice: it runs a /bin/sleep while the
// voice plays, so their state() / kill() / finished stay what they were with afplay (choreowindow.cpp stops its line by
// killing it); killed, gone or restarted, the voice stops; the voice ended, it is killed
// ponytail: a sleep process per voice as that handle, a voice id once choreowindow.cpp's player is not a QProcess
class Mixer
{
	std::mutex m_lock;	///< m_voices and m_listener, mixed on the output's thread
	std::map<int, SoundVoice> m_voices;
	SoundListener m_listener;
	std::map<int, std::pair<QPointer<QProcess>, qint64>> m_handles;	///< a voice's handle and the process id it had
	int m_next = 0;
	QTimer m_timer;

	static void fill( void* self, float* out, std::size_t frames ){
		auto& mixer = *static_cast<Mixer*>( self );
		std::lock_guard lock( mixer.m_lock );
		mixVoices( mixer.m_voices, out, frames, mixer.m_listener );
	}
	void tick(){
		const SoundListener listener = cameraListener();
		{
			std::lock_guard lock( m_lock );
			m_listener = listener;
			for ( auto it = m_handles.begin(); it != m_handles.end(); ) {
				QProcess* handle = it->second.first;
				if ( handle == nullptr || handle->state() == QProcess::NotRunning || handle->processId() != it->second.second )
					m_voices.erase( it->first );
				else if ( !m_voices.contains( it->first ) )
					handle->kill();
				else {
					++it;
					continue;
				}
				it = m_handles.erase( it );
			}
			if ( !m_handles.empty() )
				return;
			m_voices.clear();
		}
		m_timer.stop(); // idle: no audio output held open; not under m_lock, the stop waits for fill
		SoundOutput_stop();
	}
public:
	Mixer(){
		QObject::connect( &m_timer, &QTimer::timeout, [this]{ tick(); } );
	}
	~Mixer(){
		SoundOutput_stop();
	}
	// pcm plays as a voice, handle running while it does; false: no audio output or no handle (pcm kept)
	bool play( QProcess& handle, Pcm& pcm, float volume, float pitch, const Vector3* at, float soundlevel, bool loop ){
		if ( !SoundOutput_start( fill, this ) )
			return false;
		m_timer.start( 30 );
		handle.start( "/bin/sleep", { "86400" } );
		if ( !handle.waitForStarted( 500 ) )
			return false;
		const int id = ++m_next;
		std::lock_guard lock( m_lock );
		for ( auto it = m_handles.begin(); it != m_handles.end(); ) // what this handle played before
			if ( it->second.first == &handle ) {
				m_voices.erase( it->first );
				it = m_handles.erase( it );
			}
			else
				++it;
		m_handles[id] = { &handle, handle.processId() };
		m_listener = cameraListener();
		m_voices[id] = voiceOf( pcm, c_soundRate, volume, pitch, at, soundlevel, loop );
		return true;
	}
};

Mixer& mixer(){
	static Mixer mixer;
	return mixer;
}

// plays a sound file's bytes (a .wav, else an .mp3). at: where it sounds from (else heard flat), soundlevel its Source
// falloff; loop: round and round until stopped. A PCM .wav is mixed here (macOS) with volume, distance gain, left/right
// pan (a mono one) and pitch (its rate: faster and higher together, as Source's pitch), the gain and pan following the
// camera. Otherwise a player process plays a temp file: a PCM .wav written with those taken as it starts, anything else
// (mp3, ADPCM) as it is, volume and gain by the player's volume; such a loop is the caller's (restarted on finished)
// ponytail: elsewhere than macOS (no SoundOutput there) FFmpeg's ffplay, the gain and pan fixed as it starts: a Qt
// Multimedia QAudioSink output in soundmix.cpp would mix there too, once Qt6::Multimedia is a dependency
bool playWave( QProcess& player, QString& temp, QByteArray bytes, bool mp3, const QString& voice, float volume, float pitch, const Vector3* at, float soundlevel, bool loop = false ){
	if ( player.state() != QProcess::NotRunning ) {
		player.kill();
		player.waitForFinished( 500 );
	}
	if ( bytes.isEmpty() )
		return false;
	Pcm pcm;
	const bool decoded = !mp3 && pcmRead( bytes, pcm );
	if ( decoded && mixer().play( player, pcm, volume, pitch, at, soundlevel, loop ) )
		return true;
	if ( decoded ) { // a voice mixed once, at its own rate
		SoundVoice once = voiceOf( pcm, pcm.rate, volume, pitch, at, soundlevel, false );
		Pcm out{ pcm.rate, 2, std::vector<float>( 2 * std::size_t( std::ceil( once.samples.size() / once.channels / once.step ) ) ) };
		mixVoice( once, out.samples.data(), out.samples.size() / 2, cameraListener() );
		bytes = pcmWav( out );
		volume = pitch = 1;
	}
	else if ( at != nullptr )
		volume *= spatialize( cameraListener(), *at, soundlevel ).first;
	temp = QDir::temp().filePath( "mesaradiant_sound" + voice + ( mp3 ? ".mp3" : ".wav" ) );
	QFile out( temp );
	if ( !out.open( QIODevice::WriteOnly ) || out.write( bytes ) != bytes.size() )
		return false;
	out.close();
#ifdef __APPLE__
	QStringList args{ temp };
	if ( volume != 1 )
		args << "-v" << QString::number( volume );
	if ( pitch != 1 ) // afplay's rate, for what isn't written here (mp3, ADPCM)
		args << "-r" << QString::number( pitch );
	player.start( "/usr/bin/afplay", args );
#else // elsewhere FFmpeg's player, when it is on the PATH; ponytail: an mp3's or ADPCM wave's pitch is not applied there
	player.start( "ffplay", { "-nodisp", "-autoexit", "-loglevel", "quiet", "-volume", QString::number( int( volume * 100 ) ), temp } );
#endif
	return true;
}
}

// plays a "sound/..." file of the game's filesystem, as playWave
bool Sound_play( QProcess& player, QString& temp, const std::string& path, const QString& voice = QString(), float volume = 1, float pitch = 1,
                 const Vector3* at = nullptr, float soundlevel = 75 ){
	return playWave( player, temp, soundFile( path ), path.ends_with( ".mp3" ), voice, volume, pitch, at, soundlevel );
}

namespace
{
// a soundscript's "soundlevel" (SNDLVL_ names, SNDLVL_<n>dB, a number) or "attenuation" (ATTN_ names, a number) as a
// soundlevel (soundflags.h, ATTN_TO_SNDLVL); a range: its start
float soundlevelOf( const std::string& key, const std::string& value ){
	static const std::pair<const char*, float> named[] = { { "SNDLVL_NONE", 0 }, { "SNDLVL_IDLE", 60 }, { "SNDLVL_TALKING", 80 },
		{ "SNDLVL_STATIC", 66 }, { "SNDLVL_NORM", 75 }, { "SNDLVL_GUNFIRE", 140 }, { "ATTN_NONE", 0 }, { "ATTN_NORM", 75 }, { "ATTN_IDLE", 60 },
		{ "ATTN_STATIC", 66 }, { "ATTN_RICOCHET", 63 }, { "ATTN_GUNFIRE", 124 } };
	for ( const auto& [ name, level ] : named )
		if ( string_equal_nocase( value.c_str(), name ) )
			return level;
	const auto digit = value.find_first_of( "0123456789." );
	if ( digit == std::string::npos )
		return 75;
	const float number = float( std::atof( value.c_str() + digit ) );
	return !string_equal_nocase( key.c_str(), "attenuation" ) ? number : number > 0 ? 50 + 20 / number : 0;
}

// a game file's text: the loose copy in the game folder (what this browser writes), else the packed one
std::string gameDiskPath( const std::string& file ){
	return std::string( EnginePath_get() ) + gamename_get() + "/" + file;
}
std::string gameText( const std::string& file ){
	QFile disk( gameDiskPath( file ).c_str() );
	if ( disk.open( QIODevice::ReadOnly ) )
		return disk.readAll().toStdString();
	return VFS_readText( file.c_str() );
}
bool gameWrite( const std::string& file, const std::string& text ){
	std::error_code error;
	std::filesystem::create_directories( std::filesystem::path( gameDiskPath( file ) ).parent_path(), error );
	QFile disk( gameDiskPath( file ).c_str() );
	if ( !disk.open( QIODevice::WriteOnly | QIODevice::Truncate ) )
		return false;
	disk.write( text.c_str() );
	globalOutputStream() << "Sound Browser: wrote " << gameDiskPath( file ).c_str() << '\n';
	return true;
}
// a soundscript file's top-level "name" { ... } block: [begin, end) from the name to past its closing brace
bool scriptBlock( const std::string& text, const std::string& name, std::size_t& begin, std::size_t& end ){
	int depth = 0;
	std::string last;
	std::size_t lastStart = 0;
	begin = std::string::npos;
	for ( std::size_t i = 0; i < text.size(); ++i ) {
		const char c = text[i];
		if ( c == '/' && i + 1 < text.size() && text[i + 1] == '/' ) {
			if ( ( i = text.find( '\n', i ) ) == std::string::npos )
				break;
		}
		else if ( c == '"' ) {
			const auto close = text.find( '"', i + 1 );
			if ( close == std::string::npos )
				break;
			last = text.substr( i + 1, close - i - 1 ), lastStart = i, i = close;
		}
		else if ( c == '{' ) {
			if ( depth++ == 0 && string_equal_nocase( last.c_str(), name.c_str() ) )
				begin = lastStart;
		}
		else if ( c == '}' ) {
			if ( --depth == 0 && begin != std::string::npos ) {
				end = i + 1;
				return true;
			}
		}
		else if ( !std::isspace( static_cast<unsigned char>( c ) ) ) {
			std::size_t j = i;
			while ( j < text.size() && !std::isspace( static_cast<unsigned char>( text[j] ) ) && text[j] != '{' && text[j] != '}' && text[j] != '"' )
				++j;
			last = text.substr( i, j - i ), lastStart = i, i = j - 1;
		}
	}
	return false;
}
// the soundscript files the manifest loads
std::vector<std::string> scriptFiles(){
	std::vector<std::string> files;
	const auto manifest = KeyValues_tokenize( gameText( "scripts/game_sounds_manifest.txt" ) );
	for ( std::size_t m = 0; m + 1 < manifest.size(); ++m )
		if ( manifest[m] == "precache_file" || manifest[m] == "preload_file" )
			files.push_back( manifest[m + 1] );
	return files;
}
const char* const c_newScriptsFile = "scripts/game_sounds_mesaradiant.txt"; // new soundscripts go here, the manifest naming it

// soundscript name -> its first wave, without the leading channel characters (^ ) * # @ etc.); its soundlevel into levels
std::map<std::string, std::string> loadSoundscripts( std::map<std::string, float>* levels = nullptr ){ // also the choreo preview's, through SoundScripts_load
	std::map<std::string, std::string> scripts;
	for ( const std::string& file : scriptFiles() ) {
		const auto tokens = KeyValues_tokenize( gameText( file ) );
		int depth = 0;
		std::string name;
		for ( std::size_t i = 0; i < tokens.size(); ++i ) {
			if ( tokens[i] == "{" ) {
				if ( depth++ == 0 && i > 0 )
					name = tokens[i - 1];
			}
			else if ( tokens[i] == "}" )
				--depth;
			else if ( depth > 0 && tokens[i] == "wave" && i + 1 < tokens.size() && scripts[name].empty() ) {
				std::string wave = tokens[i + 1];
				wave.erase( 0, wave.find_first_not_of( "^)(*#@<>!?}$" ) );
				std::replace( wave.begin(), wave.end(), '\\', '/' ); // some scripts write Windows paths
				scripts[name] = wave;
			}
			else if ( depth == 1 && levels != nullptr && i + 1 < tokens.size() && ( string_equal_nocase( tokens[i].c_str(), "soundlevel" ) || string_equal_nocase( tokens[i].c_str(), "attenuation" ) ) )
				( *levels )[name] = soundlevelOf( tokens[i], tokens[i + 1] );
		}
	}
	return scripts;
}

QStringList* g_raw;
void addRaw( const char* name ){
	*g_raw << name;
}

class SoundBrowser : public QWidget
{
	QComboBox* m_kind = new QComboBox;
	QLineEdit* m_filter = new QLineEdit;
	QListWidget* m_list = new QListWidget;
	QLabel* m_file = new QLabel;
	QProcess* m_player = new QProcess( this );
	QPlainTextEdit* m_edit = new QPlainTextEdit;	///< the selected soundscript's block, editable
	QTabWidget* m_editTabs = new QTabWidget;	///< Properties (a form) or Raw (m_edit)
	QComboBox *m_channel = new QComboBox, *m_soundlevel = new QComboBox;
	QLineEdit *m_volume = new QLineEdit, *m_pitch = new QLineEdit;
	QListWidget* m_waves = new QListWidget;
	bool m_formLoading = false;
	QLabel* m_playing = new QLabel;	///< ▶ elapsed / length while a sound plays
	QTimer m_playTimer;
	QElapsedTimer m_playClock;
	double m_playLength = 0;
	QWidget* m_scriptButtons = new QWidget;
	QPushButton* m_save = new QPushButton( "Save" );
	QPushButton* m_import = new QPushButton( "Import Sound..." );
	std::string m_editName, m_editFile;	///< the block being edited: its name and file ("" file: a new one)
	bool m_loading = false;
	std::map<std::string, std::string> m_scripts;
	QStringList m_raw;
	QString m_temp;

	std::string wavePath( const QString& item ) const { // "sound/..." to play, from either list
		if ( m_kind->currentIndex() == 0 ) {
			const auto found = m_scripts.find( item.toStdString() );
			return found == m_scripts.end() || found->second.empty() ? "" : "sound/" + found->second;
		}
		return "sound/" + item.toStdString();
	}
	void fill(){
		m_list->clear();
		if ( m_kind->currentIndex() == 0 ) {
			for ( const auto& [ name, wave ] : m_scripts )
				m_list->addItem( name.c_str() );
		}
		else
			m_list->addItems( m_raw );
		m_list->setUpdatesEnabled( false );
		const QString text = m_filter->text();
		for ( int i = 0; i < m_list->count(); ++i )
			m_list->item( i )->setHidden( !m_list->item( i )->text().contains( text, Qt::CaseInsensitive ) );
		m_list->setUpdatesEnabled( true );
	}
	// the block's keys at its top level (wave, rndwave's waves apart), from the editor's text
	struct Script { QString name; std::vector<std::pair<QString, QString>> keys; QStringList waves; };
	Script parseScript() const {
		Script script;
		const auto tokens = KeyValues_tokenize( m_edit->toPlainText().toStdString() );
		if ( tokens.size() < 2 )
			return script;
		script.name = tokens[0].c_str();
		int depth = 0;
		for ( std::size_t i = 1; i < tokens.size(); ++i ) {
			if ( tokens[i] == "{" ) {
				++depth;
				continue;
			}
			if ( tokens[i] == "}" ) {
				--depth;
				continue;
			}
			if ( i + 1 >= tokens.size() )
				break;
			if ( string_equal_nocase( tokens[i].c_str(), "wave" ) && tokens[i + 1] != "{" )
				script.waves << tokens[i + 1].c_str(), ++i;
			else if ( depth == 1 && tokens[i + 1] != "{" && !string_equal_nocase( tokens[i].c_str(), "rndwave" ) )
				script.keys.emplace_back( tokens[i].c_str(), tokens[i + 1].c_str() ), ++i;
		}
		return script;
	}
	static QString keyOf( const Script& script, const char* key ){
		for ( const auto& [ k, v ] : script.keys )
			if ( k.compare( key, Qt::CaseInsensitive ) == 0 )
				return v;
		return {};
	}
	void showForm(){ // the editor's text into the form
		const Script script = parseScript();
		m_formLoading = true;
		m_channel->setCurrentText( keyOf( script, "channel" ) );
		m_volume->setText( keyOf( script, "volume" ) );
		m_pitch->setText( keyOf( script, "pitch" ) );
		m_soundlevel->setCurrentText( keyOf( script, "soundlevel" ) );
		m_waves->clear();
		m_waves->addItems( script.waves );
		m_formLoading = false;
	}
	void formChanged(){ // the form into the editor's text: its other keys kept
		if ( m_formLoading )
			return;
		Script script = parseScript();
		if ( script.name.isEmpty() )
			return;
		const auto set = [&]( const char* key, const QString& value ){
			auto found = std::find_if( script.keys.begin(), script.keys.end(), [key]( const auto& kv ){ return kv.first.compare( key, Qt::CaseInsensitive ) == 0; } );
			if ( value.trimmed().isEmpty() ) {
				if ( found != script.keys.end() )
					script.keys.erase( found );
			}
			else if ( found != script.keys.end() )
				found->second = value.trimmed();
			else
				script.keys.emplace_back( key, value.trimmed() );
		};
		set( "channel", m_channel->currentText() );
		set( "volume", m_volume->text() );
		set( "pitch", m_pitch->text() );
		set( "soundlevel", m_soundlevel->currentText() );
		QString text = "\"" + script.name + "\"\n{\n";
		for ( const auto& [ key, value ] : script.keys )
			text += "\t\"" + key + "\"\t\t\"" + value + "\"\n";
		if ( m_waves->count() == 1 )
			text += "\t\"wave\"\t\t\"" + m_waves->item( 0 )->text() + "\"\n";
		else if ( m_waves->count() > 1 ) {
			text += "\t\"rndwave\"\n\t{\n";
			for ( int i = 0; i < m_waves->count(); ++i )
				text += "\t\t\"wave\"\t\"" + m_waves->item( i )->text() + "\"\n";
			text += "\t}\n";
		}
		m_edit->setPlainText( text + "}" ); // marks it edited
	}
	void showMode(){
		const bool scripts = m_kind->currentIndex() == 0;
		m_editTabs->setVisible( scripts );
		m_scriptButtons->setVisible( scripts );
		m_import->setVisible( !scripts );
	}
	// the selected soundscript's block into the editor
	void showScript( const QString& item ){
		m_editName.clear(), m_editFile.clear();
		std::string text;
		for ( const std::string& file : scriptFiles() ) {
			const std::string content = gameText( file );
			std::size_t begin, end;
			if ( scriptBlock( content, item.toStdString(), begin, end ) ) {
				m_editName = item.toStdString(), m_editFile = file, text = content.substr( begin, end - begin );
				break;
			}
		}
		m_loading = true;
		m_edit->setPlainText( text.c_str() );
		m_loading = false;
		m_save->setEnabled( false );
		showForm();
	}
	// a new block in the editor, saved into the MesaRadiant soundscript file
	void newScript( const QString& name, QString text ){
		m_editName = name.toStdString(), m_editFile.clear();
		m_loading = true;
		m_edit->setPlainText( text );
		m_loading = false;
		m_save->setEnabled( true );
		showForm();
	}
	void reload( const QString& select ){
		m_scripts = loadSoundscripts();
		fill();
		this->select( select );
	}
	void save( const QString& selectAfter = {} ){
		const std::string text = m_edit->toPlainText().trimmed().toStdString();
		const auto name = KeyValues_tokenize( text );
		if ( name.size() < 2 || name[1] != "{" ) {
			QMessageBox::warning( this, "Sound Browser", "A soundscript is a name and a { ... } block." );
			return;
		}
		const bool created = m_editFile.empty();
		const std::string file = created ? c_newScriptsFile : m_editFile;
		std::string content = gameText( file );
		std::size_t begin, end;
		if ( !m_editName.empty() && scriptBlock( content, m_editName, begin, end ) )
			content.replace( begin, end - begin, text );
		else
			content += ( content.empty() || content.back() == '\n' ? "\n" : "\n\n" ) + text + "\n";
		if ( !gameWrite( file, content ) ) {
			QMessageBox::warning( this, "Sound Browser", QString( "Could not write " ) + gameDiskPath( file ).c_str() );
			return;
		}
		if ( created ) { // the manifest loads the new file (first, so its scripts are the game's)
			const auto files = scriptFiles();
			if ( std::find( files.begin(), files.end(), file ) == files.end() ) {
				std::string manifest = gameText( "scripts/game_sounds_manifest.txt" );
				const auto brace = manifest.find( '{' );
				manifest.insert( brace == std::string::npos ? 0 : brace + 1, std::string( "\n\t\"precache_file\"\t\"" ) + file + "\"" );
				gameWrite( "scripts/game_sounds_manifest.txt", manifest );
			}
		}
		m_loading = true; // the list refilled: no edits to ask about
		reload( selectAfter.isEmpty() ? QString( name[0].c_str() ) : selectAfter );
		m_loading = false;
		showScript( m_list->currentItem() != nullptr ? m_list->currentItem()->text() : QString() );
	}
	void remove(){
		if ( m_editFile.empty() || QMessageBox::question( this, "Sound Browser", QString( "Delete the soundscript %1 from %2?" ).arg( m_editName.c_str(), m_editFile.c_str() ) ) != QMessageBox::Yes )
			return;
		std::string content = gameText( m_editFile );
		std::size_t begin, end;
		if ( scriptBlock( content, m_editName, begin, end ) ) {
			content.erase( begin, end - begin );
			gameWrite( m_editFile, content );
		}
		reload( "" );
	}
	// a .wav or .mp3 copied into the game's sound folder
	// ponytail: copied as it is; Source wants 16-bit PCM wav (44.1 or 22.05 kHz) or mp3, no conversion here
	void importSound(){
		const QString source = QFileDialog::getOpenFileName( this, "Import Sound", QString(), "Sounds (*.wav *.mp3)" );
		if ( source.isEmpty() )
			return;
		bool ok = false;
		QString target = QInputDialog::getText( this, "Import Sound", "Into the game's sound folder as:", QLineEdit::Normal,
		                                        "custom/" + QFileInfo( source ).fileName(), &ok ).trimmed().replace( '\\', '/' );
		if ( !ok || target.isEmpty() )
			return;
		const std::string disk = gameDiskPath( "sound/" + target.toStdString() );
		std::error_code error;
		std::filesystem::create_directories( std::filesystem::path( disk ).parent_path(), error );
		if ( QFile::exists( disk.c_str() ) && QMessageBox::question( this, "Import Sound", "Replace " + target + "?" ) != QMessageBox::Yes )
			return;
		QFile::remove( disk.c_str() );
		if ( !QFile::copy( source, disk.c_str() ) ) {
			QMessageBox::warning( this, "Import Sound", QString( "Could not write " ) + disk.c_str() );
			return;
		}
		globalOutputStream() << "Sound Browser: copied " << source.toUtf8().constData() << " to " << disk.c_str() << '\n';
		if ( !m_raw.contains( target, Qt::CaseInsensitive ) ) {
			m_raw << target;
			m_raw.sort( Qt::CaseInsensitive );
		}
		fill();
		select( target );
	}
	static QString clock( double seconds ){
		const int s = int( seconds );
		return QString( "%1:%2" ).arg( s / 60 ).arg( s % 60, 2, 10, QChar( '0' ) );
	}
	void showPlaying(){
		if ( m_player->state() == QProcess::NotRunning ) {
			m_playTimer.stop();
			m_playing->setText( "■ stopped" );
			return;
		}
		const double elapsed = m_playClock.elapsed() / 1000.0;
		m_playing->setText( "▶ " + clock( elapsed ) + ( m_playLength > 0 ? " / " + clock( m_playLength ) : QString() ) );
	}
	void stop(){
		if ( m_player->state() != QProcess::NotRunning ) {
			m_player->kill();
			m_player->waitForFinished( 500 );
		}
	}
	void play(){
		stop();
		if ( m_list->currentItem() == nullptr )
			return;
		std::string path = wavePath( m_list->currentItem()->text() );
		if ( m_kind->currentIndex() == 0 && m_save->isEnabled() ) { // edited, unsaved: its first wave
			const auto wave = QRegularExpression( "\"([^\"]+\\.(wav|mp3))\"", QRegularExpression::CaseInsensitiveOption ).match( m_edit->toPlainText() );
			if ( wave.hasMatch() )
				path = "sound/" + wave.captured( 1 ).remove( QRegularExpression( "^[\\^)(*#@<>!?}$]+" ) ).replace( '\\', '/' ).toStdString();
		}
		m_file->setText( path.c_str() );
		Pcm pcm; // its length, a PCM .wav's (an mp3's unknown)
		m_playLength = path.ends_with( ".wav" ) && pcmRead( soundFile( path ), pcm ) && pcm.channels > 0 && pcm.rate > 0
		             ? double( pcm.samples.size() ) / pcm.channels / pcm.rate : 0;
		m_playClock.start();
		m_playTimer.start( 100 );
		if ( !Sound_play( *m_player, m_temp, path ) )
			m_file->setText( StringStream( path.c_str(), " (not found)" ).c_str() );
	}
public:
	QListWidget* list() const {
		return m_list;
	}
	// a soundscript name or a raw file's path, a .wav or .mp3 one
	void select( const QString& value ){
		m_kind->setCurrentIndex( value.endsWith( ".wav", Qt::CaseInsensitive ) || value.endsWith( ".mp3", Qt::CaseInsensitive ) ? 1 : 0 );
		const auto found = m_list->findItems( QString( value ).replace( '\\', '/' ), Qt::MatchFixedString );
		if ( !found.isEmpty() )
			m_list->setCurrentItem( found.front() );
	}
	SoundBrowser( bool picker = false ){
		auto* vbox = new QVBoxLayout( this );
		m_kind->addItems( { "Sound scripts", "Raw sounds (sound/*.wav, *.mp3)" } );
		vbox->addWidget( m_kind );
		m_filter->setPlaceholderText( "Filter" );
		m_filter->setClearButtonEnabled( true );
		vbox->addWidget( m_filter );
		auto* split = new QSplitter( Qt::Vertical );
		split->addWidget( m_list );
		m_edit->setFont( QFontDatabase::systemFont( QFontDatabase::FixedFont ) );
		m_edit->setPlaceholderText( "The selected soundscript: edit it here, Save writes its file into the game folder" );
		{
			auto* page = new QWidget;
			auto* form = new QFormLayout( page );
			m_channel->setEditable( true );
			m_channel->addItems( { "", "CHAN_AUTO", "CHAN_WEAPON", "CHAN_VOICE", "CHAN_ITEM", "CHAN_BODY", "CHAN_STREAM", "CHAN_STATIC", "CHAN_VOICE2" } );
			m_soundlevel->setEditable( true );
			m_soundlevel->addItems( { "", "SNDLVL_NONE", "SNDLVL_IDLE", "SNDLVL_TALKING", "SNDLVL_STATIC", "SNDLVL_NORM", "SNDLVL_GUNFIRE",
			                          "SNDLVL_60dB", "SNDLVL_70dB", "SNDLVL_75dB", "SNDLVL_80dB", "SNDLVL_85dB", "SNDLVL_90dB", "SNDLVL_100dB", "SNDLVL_140dB" } );
			m_volume->setPlaceholderText( "1.0  (or a range: 0.8,1.0)" );
			m_pitch->setPlaceholderText( "100  (or a range: 95,105)" );
			auto* waveRow = new QHBoxLayout;
			auto* addWave = new QPushButton( "Add..." ), *removeWave = new QPushButton( "Remove" );
			waveRow->addWidget( addWave );
			waveRow->addWidget( removeWave );
			waveRow->addStretch( 1 );
			form->addRow( "channel", m_channel );
			form->addRow( "volume", m_volume );
			form->addRow( "pitch", m_pitch );
			form->addRow( "soundlevel", m_soundlevel );
			form->addRow( "waves (several: rndwave)", m_waves );
			form->addRow( "", waveRow );
			m_editTabs->addTab( page, "Properties" );
			m_editTabs->addTab( m_edit, "Raw" );
			for ( QComboBox* combo : { m_channel, m_soundlevel } )
				QObject::connect( combo, &QComboBox::currentTextChanged, [this]{ formChanged(); } );
			for ( QLineEdit* edit : { m_volume, m_pitch } )
				QObject::connect( edit, &QLineEdit::editingFinished, [this]{ formChanged(); } );
			QObject::connect( addWave, &QPushButton::clicked, [this]{
				// a raw sound, picked from this game's sound/ files (a channel character such as ^ or ) typed in front by hand)
				bool ok = false;
				const QString wave = QInputDialog::getItem( this, "Add Wave", "Sound (under sound/):", m_raw, 0, true, &ok );
				if ( ok && !wave.trimmed().isEmpty() ) {
					m_waves->addItem( wave.trimmed() );
					formChanged();
				}
			} );
			QObject::connect( removeWave, &QPushButton::clicked, [this]{
				delete m_waves->currentItem();
				formChanged();
			} );
			QObject::connect( m_editTabs, &QTabWidget::currentChanged, [this]( int page ){ if ( page == 0 ) showForm(); } );
		}
		split->addWidget( m_editTabs );
		split->setSizes( { 400, 200 } );
		vbox->addWidget( split, 1 );
		{
			auto* row = new QHBoxLayout( m_scriptButtons );
			row->setContentsMargins( 0, 0, 0, 0 );
			auto* add = new QPushButton( "New..." ), *duplicate = new QPushButton( "Duplicate" ), *del = new QPushButton( "Delete" );
			row->addWidget( add );
			row->addWidget( duplicate );
			row->addWidget( del );
			row->addStretch( 1 );
			row->addWidget( m_save );
			m_save->setEnabled( false );
			const auto askName = [this]( const QString& suggested ){
				bool ok = false;
				const QString name = QInputDialog::getText( this, "Soundscript", "Name:", QLineEdit::Normal, suggested, &ok ).trimmed();
				return ok && !name.isEmpty() && !name.contains( '"' ) ? name : QString();
			};
			QObject::connect( add, &QPushButton::clicked, [this, askName]{
				const QString name = askName( "MesaRadiant.NewSound" );
				if ( !name.isEmpty() )
					newScript( name, QString( "\"%1\"\n{\n\t\"channel\"\t\t\"CHAN_AUTO\"\n\t\"volume\"\t\t\"1.0\"\n\t\"pitch\"\t\t\"100\"\n"
					                          "\t\"soundlevel\"\t\"SNDLVL_NORM\"\n\t\"wave\"\t\t\"common/null.wav\"\n}" ).arg( name ) );
			} );
			QObject::connect( duplicate, &QPushButton::clicked, [this, askName]{
				const QString text = m_edit->toPlainText().trimmed();
				const auto tokens = KeyValues_tokenize( text.toStdString() );
				if ( tokens.size() < 2 )
					return;
				const QString name = askName( QString( tokens[0].c_str() ) + "_copy" );
				if ( !name.isEmpty() )
					newScript( name, "\"" + name + "\"" + text.mid( text.indexOf( '{' ) - 1 ) );
			} );
			QObject::connect( del, &QPushButton::clicked, [this]{ remove(); } );
			QObject::connect( m_save, &QPushButton::clicked, [this]{ save(); } );
			QObject::connect( m_edit, &QPlainTextEdit::textChanged, [this]{ if ( !m_loading ) m_save->setEnabled( true ); } );
		}
		vbox->addWidget( m_scriptButtons );
		m_file->setTextInteractionFlags( Qt::TextSelectableByMouse );
		vbox->addWidget( m_file );
		auto* buttons = new QHBoxLayout;
		auto* playButton = new QPushButton( "Play" );
		auto* stopButton = new QPushButton( "Stop" );
		auto* assign = new QPushButton( "Set message of selected entities" );
		buttons->addWidget( playButton );
		buttons->addWidget( stopButton );
		buttons->addWidget( assign );
		buttons->addWidget( m_import );
		vbox->addWidget( m_playing );
		QObject::connect( &m_playTimer, &QTimer::timeout, [this]{ showPlaying(); } );
		assign->setVisible( !picker );
		vbox->addLayout( buttons );

		m_scripts = loadSoundscripts();
		g_raw = &m_raw;
		for ( const char* extension : { "wav", "mp3" } )
			GlobalFileSystem().forEachFile( "sound/", extension, makeCallbackF( addRaw ), 99 );
		m_raw.removeDuplicates();
		m_raw.sort( Qt::CaseInsensitive );
		fill();

		showMode();
		QObject::connect( m_kind, &QComboBox::currentIndexChanged, [this](){ fill(); showMode(); } );
		QObject::connect( m_import, &QPushButton::clicked, [this]{ importSound(); } );
		QObject::connect( m_filter, &QLineEdit::textChanged, [this]( const QString& text ){
			for ( int i = 0; i < m_list->count(); ++i )
				m_list->item( i )->setHidden( !m_list->item( i )->text().contains( text, Qt::CaseInsensitive ) );
		} );
		QObject::connect( m_list, &QListWidget::itemDoubleClicked, [this](){ play(); } );
		QObject::connect( m_list, &QListWidget::currentTextChanged, [this]( const QString& item ){
			m_file->setText( wavePath( item ).c_str() );
			if ( m_kind->currentIndex() != 0 || m_loading )
				return;
			if ( m_save->isEnabled() && !m_edit->toPlainText().trimmed().isEmpty()
			  && QMessageBox::question( this, "Sound Browser", QString( "Save the changes to %1?" ).arg( m_editName.c_str() ),
			                            QMessageBox::Save | QMessageBox::Discard ) == QMessageBox::Save ) {
				save( item );
				return;
			}
			showScript( item );
		} );
		QObject::connect( playButton, &QPushButton::clicked, [this](){ play(); } );
		QObject::connect( stopButton, &QPushButton::clicked, [this](){ stop(); showPlaying(); } );
		QObject::connect( assign, &QPushButton::clicked, [this](){
			if ( m_list->currentItem() == nullptr || GlobalSelectionSystem().countSelected() == 0 )
				return;
			// soundscripts by name; raw files as the engine takes them, relative to sound/
			const std::string value = m_list->currentItem()->text().toStdString();
			UndoableCommand undo( "entitySetSound" );
			Scene_EntitySetKeyValue_Selected( "message", value.c_str() );
		} );
	}
	~SoundBrowser() override {
		stop();
		if ( !m_temp.isEmpty() )
			QFile::remove( m_temp );
	}
};
}

std::map<std::string, std::string> SoundScripts_load(){
	return loadSoundscripts();
}

// pick a sound for a key (ambient_generic's message): "" on Cancel
std::string SoundPicker_dialog( const char* current ){
	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( "Sound Browser" );
	dialog.resize( 520, 640 );
	auto *vbox = new QVBoxLayout( &dialog );
	auto *browser = new SoundBrowser( true );
	vbox->addWidget( browser, 1 );
	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
	vbox->addWidget( buttons );
	QObject::connect( buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
	browser->select( current );
	if ( dialog.exec() != QDialog::Accepted || browser->list()->currentItem() == nullptr )
		return "";
	return browser->list()->currentItem()->text().toStdString();
}

void SoundBrowser_dialog(){
	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( "Sound Browser" );
	dialog.resize( 520, 640 );
	( new QVBoxLayout( &dialog ) )->addWidget( new SoundBrowser );
	dialog.exec();
}


// Soundscapes (scripts/soundscapes_manifest.txt): what an env_soundscape plays. Its looping waves play together, looped,
// its random waves now and then, nested playsoundscape ones too. Heard while one env_soundscape is selected, and in the
// Soundscape Browser.
// Volume and pitch are applied (a range's middle). Waves with a position sound from the entity the selected env_soundscape's
// positionN names, heard from the 3D view's camera by their soundlevel (none there: not played, as in the game; no
// env_soundscape selected: flat); random ones without one from a spot around the camera, the rest flat; their gain and
// pan follow the camera as playWave's
namespace
{
struct SoundscapeEntry
{
	std::string kind;	///< playlooping, playrandom, playsoundscape
	std::vector<std::string> waves;	///< relative to sound/; a playsoundscape's name
	int position = -1;	///< the positionN entity it comes from, -1 everywhere
	float volume = 1, pitch = 1;	///< pitch as a rate, 100 = 1
	float soundlevel = 75;
};
struct Wave
{
	std::string path;
	float volume = 1, pitch = 1;
	int position = -1;
	float soundlevel = 75;
};
// "0.5" or a range "0.3,0.7": its middle
float soundscape_value( const std::string& text ){
	const auto comma = text.find( ',' );
	return comma == std::string::npos ? float( std::atof( text.c_str() ) ) : float( ( std::atof( text.c_str() ) + std::atof( text.c_str() + comma + 1 ) ) / 2 );
}
typedef std::map<std::string, std::vector<SoundscapeEntry>> Soundscapes;

std::string lower( std::string text ){
	std::transform( text.begin(), text.end(), text.begin(), ::tolower );
	return text;
}

const Soundscapes& soundscapes(){ // read once
	static const Soundscapes all = []{
		Soundscapes all;
		const auto manifest = KeyValues_tokenize( VFS_readText( "scripts/soundscapes_manifest.txt" ) );
		for ( std::size_t m = 0; m + 1 < manifest.size(); ++m ) {
			if ( manifest[m] != "file" )
				continue;
			const auto tokens = KeyValues_tokenize( VFS_readText( manifest[m + 1].c_str() ) );
			std::vector<SoundscapeEntry>* scape = nullptr;
			SoundscapeEntry* entry = nullptr;
			int depth = 0;
			for ( std::size_t i = 0; i < tokens.size(); ++i ) {
				const std::string& token = tokens[i];
				const bool hasValue = i + 1 < tokens.size() && tokens[i + 1] != "{" && tokens[i + 1] != "}";
				if ( token == "{" ) {
					if ( depth == 0 && i > 0 )
						scape = &all[lower( tokens[i - 1] )];
					else if ( depth == 1 && scape != nullptr && i > 0 )
						entry = &scape->emplace_back( SoundscapeEntry{ lower( tokens[i - 1] ) } );
					++depth;
				}
				else if ( token == "}" ) {
					if ( --depth <= 1 )
						entry = nullptr;
				}
				else if ( entry != nullptr && hasValue && ( lower( token ) == "wave" || ( entry->kind == "playsoundscape" && lower( token ) == "name" ) ) ) {
					std::string wave = tokens[++i];
					wave.erase( 0, wave.find_first_not_of( "^)(*#@<>!?}$" ) );
					std::replace( wave.begin(), wave.end(), '\\', '/' );
					entry->waves.push_back( wave );
				}
				else if ( entry != nullptr && hasValue && lower( token ) == "position" )
					entry->position = std::atoi( tokens[++i].c_str() );
				else if ( entry != nullptr && hasValue && lower( token ) == "volume" )
					entry->volume = std::clamp( soundscape_value( tokens[++i] ), 0.f, 1.f );
				else if ( entry != nullptr && hasValue && lower( token ) == "pitch" )
					entry->pitch = std::clamp( soundscape_value( tokens[++i] ) / 100, 0.25f, 4.f );
				else if ( entry != nullptr && hasValue && ( lower( token ) == "soundlevel" || lower( token ) == "attenuation" ) ) {
					entry->soundlevel = soundlevelOf( token, tokens[i + 1] );
					++i;
				}
			}
		}
		return all;
	}();
	return all;
}

// the waves heard: (looping, random) of the soundscape and those it nests
void soundscapeWaves( const std::string& name, std::vector<Wave>& looping, std::vector<Wave>& random, int depth = 0 ){
	const auto found = soundscapes().find( lower( name ) );
	if ( found == soundscapes().end() || depth > 4 )
		return;
	for ( const SoundscapeEntry& entry : found->second ) {
		if ( entry.kind == "playlooping" || entry.kind == "playrandom" )
			for ( const std::string& wave : entry.waves )
				( entry.kind == "playlooping" ? looping : random ).push_back( { wave, entry.volume, entry.pitch, entry.position, entry.soundlevel } );
		else if ( entry.kind == "playsoundscape" )
			for ( const std::string& nested : entry.waves )
				soundscapeWaves( nested, looping, random, depth + 1 );
	}
}

// the selected env_soundscape's position0..7: where the entities they name stand; false: none selected
bool soundscapePositions( std::map<int, Vector3>& positions ){
	if ( GlobalSelectionSystem().countSelected() != 1 )
		return false;
	const Entity* scape = Node_getEntity( GlobalSelectionSystem().ultimateSelected().path().top() );
	if ( scape == nullptr || !string_equal_prefix_nocase( scape->getClassName(), "env_soundscape" ) )
		return false;
	Scene_forEachEntity( [&]( scene::Instance& instance ){
		const Entity* entity = Node_getEntity( instance.path().top() );
		Vector3 origin;
		for ( int i = 0; i < 8 && entity != nullptr; ++i ) {
			const char* name = scape->getKeyValue( ( "position" + std::to_string( i ) ).c_str() );
			if ( !string_empty( name ) && string_equal_nocase( entity->getKeyValue( "targetname" ), name ) && string_parse_vector3( entity->getKeyValue( "origin" ), origin ) )
				positions[i] = origin;
		}
	} );
	return true;
}

class SoundscapePlayer
{
	struct Voice
	{
		std::unique_ptr<QProcess> process = std::make_unique<QProcess>();
		QString temp;
	};
	std::vector<std::unique_ptr<Voice>> m_loops;
	Voice m_random;
	std::vector<Wave> m_randomWaves;
	std::map<int, Vector3> m_positions;
	bool m_placed = false;	///< an env_soundscape selected: m_positions are its
	QTimer m_timer;
	std::string m_name;
	// where a wave sounds from: its position's entity; false: nowhere (no such entity)
	bool place( const Wave& wave, std::optional<Vector3>& origin ) const {
		origin.reset();
		if ( wave.position < 0 || !m_placed )
			return true;
		const auto found = m_positions.find( wave.position );
		if ( found != m_positions.end() )
			origin = found->second;
		return found != m_positions.end();
	}
public:
	void playRandom(){
		if ( !m_randomWaves.empty() && m_random.process->state() == QProcess::NotRunning ) {
			const Wave& wave = m_randomWaves[QRandomGenerator::global()->bounded( int( m_randomWaves.size() ) )];
			std::optional<Vector3> origin;
			if ( !place( wave, origin ) )
				return;
			CamWnd* camera = g_pParentWnd != nullptr ? g_pParentWnd->GetCamWnd() : nullptr;
			if ( wave.position < 0 && camera != nullptr ) { // C_SoundscapeSystem::GenerateRandomSoundPosition: 36 units around the listener
				const double angle = QRandomGenerator::global()->generateDouble() * c_2pi;
				origin = Camera_getOrigin( *camera ) + Vector3( std::cos( angle ), std::sin( angle ), 0 ) * 36;
			}
			Sound_play( *m_random.process, m_random.temp, "sound/" + wave.path, "_random", wave.volume, wave.pitch, origin ? &*origin : nullptr, wave.soundlevel );
		}
	}
	SoundscapePlayer(){
		QObject::connect( &m_timer, &QTimer::timeout, [this]{ playRandom(); } );
		QObject::connect( qApp, &QCoreApplication::aboutToQuit, [this]{ stop(); } ); // afplay outlives its parent
	}
	~SoundscapePlayer(){
		stop();
	}
	const std::string& name() const {
		return m_name;
	}
	void stop(){
		m_timer.stop();
		for ( auto& voice : m_loops ) {
			voice->process->disconnect();
			voice->process->kill();
			voice->process->waitForFinished( 300 );
			QFile::remove( voice->temp );
		}
		m_loops.clear();
		if ( m_random.process->state() != QProcess::NotRunning ) {
			m_random.process->kill();
			m_random.process->waitForFinished( 300 );
		}
		if ( !m_random.temp.isEmpty() )
			QFile::remove( m_random.temp );
		m_randomWaves.clear();
		m_name.clear();
	}
	void play( const std::string& name ){
		stop();
		std::vector<Wave> looping;
		soundscapeWaves( name, looping, m_randomWaves );
		m_name = name;
		m_positions.clear();
		m_placed = soundscapePositions( m_positions );
		for ( const Wave& wave : looping ) {
			std::optional<Vector3> origin;
			if ( !place( wave, origin ) )
				continue;
			if ( m_loops.size() == 32 ) // ponytail: a process per voice (playWave's handle or player), 32 at most
				break;
			auto& voice = *m_loops.emplace_back( std::make_unique<Voice>() );
			const auto start = [&voice, wave, origin]{
				const std::string path = "sound/" + wave.path;
				playWave( *voice.process, voice.temp, soundFile( path ), path.ends_with( ".mp3" ), QString::number( quintptr( &voice ) ), wave.volume, wave.pitch,
				          origin ? &*origin : nullptr, wave.soundlevel, true );
			};
			QObject::connect( voice.process.get(), &QProcess::finished, start ); // looped by its player, mixed ones by the mixer
			start();
		}
		if ( !m_randomWaves.empty() ) {
			m_timer.start( 4000 );
			playRandom();
		}
	}
};

SoundscapePlayer& soundscapePlayer(){
	static SoundscapePlayer player;
	return player;
}
}

// the selection's soundscape is heard: one env_soundscape selected; "" stops
void Soundscape_preview( const char* name ){
	if ( string_empty( name ) || string_equal_nocase( name, "Nothing" ) ) {
		if ( !soundscapePlayer().name().empty() )
			soundscapePlayer().stop();
	}
	else if ( lower( name ) != lower( soundscapePlayer().name() ) )
		soundscapePlayer().play( name );
}

namespace
{
// scripts/sentences.txt: a sentence's text by its lowercase name, its "{Len ...}" commands cut; read again for another game
const std::map<std::string, std::string>& sentences(){
	static std::string game;
	static std::map<std::string, std::string> all;
	if ( game != std::string( EnginePath_get() ) + gamename_get() ) {
		game = std::string( EnginePath_get() ) + gamename_get();
		all.clear();
		const std::string text = VFS_readText( "scripts/sentences.txt" );
		for ( std::size_t from = 0; from < text.size(); ) {
			const std::size_t to = std::min( text.find_first_of( "\r\n", from ), text.size() );
			std::string line = text.substr( from, to - from );
			from = to + 1;
			line.erase( 0, line.find_first_not_of( " \t" ) );
			const std::size_t space = line.find( ' ' );
			if ( line.empty() || line[0] == '/' || space == std::string::npos )
				continue;
			std::string words = line.substr( space + 1, line.find( '{' ) - space - 1 );
			words.erase( words.find_last_not_of( " \t" ) + 1 );
			all[lower( line.substr( 0, space ) )] = words;
		}
	}
	return all;
}

// a sentence as one wave, its words one after another as Source's VOX says them (vox.cpp): from its directory ("vox/"
// unless its text starts with one), ',' and '.' between words as the _comma and _period ones, a word's "(p.. v.. s.. e..)"
// its pitch and volume percents and the part of it said, such a block on its own the following words'
// ponytail: time compression (t) is not applied
QByteArray sentenceWave( const std::string& name ){
	const auto found = sentences().find( lower( name ) );
	if ( found == sentences().end() )
		return {};
	std::string text = found->second, directory = "vox/";
	if ( const auto slash = text.rfind( '/' ); slash != std::string::npos ) {
		directory = text.substr( 0, slash + 1 );
		text.erase( 0, slash + 1 );
	}
	struct Params { float pitch = 100, volume = 100, start = 0, end = 100; } all;
	const auto parse = []( const std::string& block, Params& params ){
		for ( std::size_t i = 0; i + 1 < block.size(); ++i )
			if ( std::strchr( "pvse", block[i] ) != nullptr && std::isdigit( static_cast<unsigned char>( block[i + 1] ) ) )
				( block[i] == 'p' ? params.pitch : block[i] == 'v' ? params.volume : block[i] == 's' ? params.start : params.end ) = float( std::atoi( block.c_str() + i + 1 ) );
	};
	const auto block = [&]( std::size_t& i, Params& params ){ // the "(...)" at i, i moved past it
		const std::size_t close = std::min( text.find( ')', i ), text.size() );
		parse( text.substr( i + 1, close - i - 1 ), params );
		i = close + 1;
	};
	Pcm out;
	const auto say = [&]( const std::string& word, const Params& params ){ // its mono samples resampled to the first word's rate by its pitch
		Pcm pcm;
		if ( !pcmRead( soundFile( "sound/" + directory + word + ".wav" ), pcm ) )
			return;
		if ( out.rate == 0 )
			out.rate = pcm.rate;
		const std::size_t frames = pcm.samples.size() / pcm.channels;
		const double end = std::min( frames * params.end / 100.0, frames - 1.0 ), step = pcm.rate * params.pitch / 100.0 / out.rate;
		for ( double at = frames * params.start / 100.0; at < end && step > 0; at += step ) {
			const std::size_t i = std::size_t( at );
			const float a = pcm.samples[i * pcm.channels], b = pcm.samples[( i + 1 ) * pcm.channels];
			out.samples.push_back( ( a + ( b - a ) * float( at - i ) ) * params.volume / 100 );
		}
	};
	for ( std::size_t i = 0; i < text.size(); ) {
		const char c = text[i];
		if ( c == ' ' || c == '\t' )
			++i;
		else if ( c == '(' )
			block( i, all );
		else if ( c == ',' || c == '.' ) {
			if ( text.find_first_not_of( " \t", i + 1 ) != std::string::npos ) // not at the end
				say( c == ',' ? "_comma" : "_period", all );
			++i;
		}
		else {
			const std::size_t end = std::min( text.find_first_of( " \t,.(", i ), text.size() );
			const std::string word = text.substr( i, end - i );
			Params params = all;
			i = end;
			if ( i < text.size() && text[i] == '(' )
				block( i, params );
			say( word, params );
		}
	}
	return out.samples.empty() ? QByteArray() : pcmWav( out );
}
}

// one ambient_generic selected: its "message" (soundscript, raw wave or "!" sentence) is heard once, from where it stands
// (raw waves and sentences by its radius as CAmbientGeneric's ComputeSoundlevel, soundscripts by theirs; "play everywhere":
// flat); "" forgets it, so reselecting replays. The Response Context dialog plays its lines through it, flat
void Sound_previewOnce( const char* message ){
	static std::string last;
	static QProcess player;
	static QString temp;
	static bool hooked = false;
	if ( !hooked ) {
		hooked = true;
		QObject::connect( qApp, &QCoreApplication::aboutToQuit, []{ player.kill(); } );
	}
	std::string name = message;
	if ( name == last )
		return;
	last = name;
	if ( name.empty() )
		return;
	std::optional<Vector3> at;
	float soundlevel = 0;
	if ( GlobalSelectionSystem().countSelected() == 1 )
		if ( const Entity* entity = Node_getEntity( GlobalSelectionSystem().ultimateSelected().path().top() ) )
			if ( Vector3 origin; string_equal_nocase( entity->getClassName(), "ambient_generic" ) && !( std::atoi( entity->getKeyValue( "spawnflags" ) ) & 1 )
			  && string_parse_vector3( entity->getKeyValue( "origin" ), origin ) ) {
				const float radius = string_empty( entity->getKeyValue( "radius" ) ) ? 1250 : float( std::atof( entity->getKeyValue( "radius" ) ) );
				at = origin;
				soundlevel = radius > 0 ? 40 + 20 * std::log10( radius / 36 ) : 0;
			}
	if ( name[0] == '!' ) {
		playWave( player, temp, sentenceWave( name.substr( 1 ) ), false, "_ambient", 1, 1, at ? &*at : nullptr, soundlevel );
		return;
	}
	static std::map<std::string, float> levels;
	static const std::map<std::string, std::string> scripts = loadSoundscripts( &levels );
	const auto found = std::find_if( scripts.begin(), scripts.end(), [&]( const auto& script ){ return string_equal_nocase( script.first.c_str(), name.c_str() ); } );
	if ( found != scripts.end() ) {
		soundlevel = levels.contains( found->first ) ? levels[found->first] : 75;
		name = found->second;
	}
	else {
		name.erase( 0, name.find_first_not_of( "^)(*#@<>!?}$" ) );
		std::replace( name.begin(), name.end(), '\\', '/' );
	}
	if ( !name.empty() )
		Sound_play( player, temp, "sound/" + name, "_ambient", 1, 1, at ? &*at : nullptr, soundlevel );
}

// pick a soundscape: the list with what each plays, Play/Stop; returns the chosen name, "" on Cancel
std::string SoundscapeBrowser_dialog( const char* current ){
	const std::string previewed = soundscapePlayer().name();
	soundscapePlayer().stop();
	QDialog dialog( MainFrame_getWindow(), Qt::Dialog | Qt::WindowCloseButtonHint );
	dialog.setWindowTitle( "Soundscape Browser" );
	dialog.resize( 760, 560 );
	auto *vbox = new QVBoxLayout( &dialog );
	auto *filter = new QLineEdit;
	filter->setPlaceholderText( "Filter" );
	filter->setClearButtonEnabled( true );
	auto *row = new QHBoxLayout;
	auto *list = new QListWidget;
	auto *details = new QListWidget;
	row->addWidget( list, 2 );
	row->addWidget( details, 3 );
	auto *buttons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
	auto *play = buttons->addButton( "Play", QDialogButtonBox::ActionRole );
	auto *stop = buttons->addButton( "Stop", QDialogButtonBox::ActionRole );
	vbox->addWidget( filter );
	vbox->addLayout( row, 1 );
	vbox->addWidget( buttons );
	for ( const auto& [ name, entries ] : soundscapes() )
		list->addItem( name.c_str() );
	QObject::connect( filter, &QLineEdit::textChanged, [list]( const QString& text ){
		for ( int i = 0; i < list->count(); ++i )
			list->item( i )->setHidden( !list->item( i )->text().contains( text, Qt::CaseInsensitive ) );
	} );
	QObject::connect( list, &QListWidget::currentTextChanged, [details]( const QString& name ){
		details->clear();
		const auto found = soundscapes().find( name.toStdString() );
		if ( found != soundscapes().end() )
			for ( const SoundscapeEntry& entry : found->second )
				for ( const std::string& wave : entry.waves )
					details->addItem( QString( "%1%2  %3" ).arg( entry.kind.c_str() )
					                  .arg( entry.position >= 0 ? QString( " (position%1)" ).arg( entry.position ) : QString() ).arg( wave.c_str() ) );
	} );
	QObject::connect( play, &QPushButton::clicked, [list]{
		if ( list->currentItem() != nullptr )
			soundscapePlayer().play( list->currentItem()->text().toStdString() );
	} );
	QObject::connect( stop, &QPushButton::clicked, []{ soundscapePlayer().stop(); } );
	QObject::connect( list, &QListWidget::itemDoubleClicked, [list]{ soundscapePlayer().play( list->currentItem()->text().toStdString() ); } );
	QObject::connect( buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept );
	QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
	const auto items = list->findItems( QString( current ), Qt::MatchFixedString );
	if ( !items.isEmpty() )
		list->setCurrentItem( items.front() );
	const bool ok = dialog.exec() == QDialog::Accepted && list->currentItem() != nullptr;
	soundscapePlayer().stop();
	if ( !previewed.empty() )
		soundscapePlayer().play( previewed );
	return ok ? list->currentItem()->text().toStdString() : std::string();
}
