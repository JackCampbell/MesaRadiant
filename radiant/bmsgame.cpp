// MesaRadiant: Black Mesa's own libraries (<engine path>/bin), the only file built against the Source SDK
// headers (MESARADIANT_SOURCE_SDK, kept out of this repository). The game's .so files export nothing but
// CreateInterface, so everything here goes through Valve interfaces (vtables) and plain C exports.

#include "bmsgame.h"

#include <dlfcn.h>
#include <cctype>
#include <cstring>
#include <string>
#include <map>

#include "filesystem.h"
#include <lzma.h>

namespace
{
std::string g_error;
bool g_tried = false;
IFileSystem* g_fs = nullptr;

struct Lzma
{
	decltype( &lzma_properties_decode ) properties_decode = nullptr;
	decltype( &lzma_raw_decoder ) raw_decoder = nullptr;
	decltype( &lzma_code ) code = nullptr;
	decltype( &lzma_end ) end = nullptr;
} g_lzma;

std::map<int, std::string> g_vpks; // pathID number -> the .vpk name given to AddSearchPath
int g_nextVpk = 0;

std::string pathId( int vpk ){
	return "MRVPK" + std::to_string( vpk );
}

void* openLibrary( const std::string& bin, const char* name ){
	void* lib = dlopen( ( bin + name ).c_str(), RTLD_NOW | RTLD_LOCAL );
	if ( !lib )
		g_error += std::string( dlerror() ) + "\n";
	return lib;
}
}

bool BmsGame_load( const char* enginePath ){
	if ( g_tried )
		return g_fs != nullptr;
	g_tried = true;
	std::string bin = enginePath;
	if ( !bin.empty() && bin.back() != '/' )
		bin += '/';
	bin += "bin/";

	if ( void* lib = openLibrary( bin, "filesystem_stdio.so" ) ) {
		auto create = reinterpret_cast<CreateInterfaceFn>( dlsym( lib, "CreateInterface" ) );
		g_fs = create ? static_cast<IFileSystem*>( create( FILESYSTEM_INTERFACE_VERSION, nullptr ) ) : nullptr;
		if ( !g_fs || !g_fs->Connect( create ) || g_fs->Init() != INIT_OK ) {
			g_error += "filesystem_stdio.so: no " FILESYSTEM_INTERFACE_VERSION "\n";
			g_fs = nullptr;
		}
	}
	if ( void* lib = openLibrary( bin, "liblzma.5.dylib" ) ) {
		g_lzma.properties_decode = reinterpret_cast<decltype( g_lzma.properties_decode )>( dlsym( lib, "lzma_properties_decode" ) );
		g_lzma.raw_decoder = reinterpret_cast<decltype( g_lzma.raw_decoder )>( dlsym( lib, "lzma_raw_decoder" ) );
		g_lzma.code = reinterpret_cast<decltype( g_lzma.code )>( dlsym( lib, "lzma_code" ) );
		g_lzma.end = reinterpret_cast<decltype( g_lzma.end )>( dlsym( lib, "lzma_end" ) );
	}
	return g_fs != nullptr;
}

const char* BmsGame_error(){
	return g_error.c_str();
}

int BmsVpk_open( const char* dirVpk ){
	if ( !g_fs )
		return -1;
	std::string name = dirVpk; // the file system takes "x.vpk" and opens x_dir.vpk itself, else x.vpk alone
	const std::size_t size = name.size();
	if ( size > 8 && name.compare( size - 8, 8, "_dir.vpk" ) == 0 )
		name.replace( size - 8, 8, ".vpk" );
	else if ( size > 8 && name[size - 8] == '_' && name.compare( size - 4, 4, ".vpk" ) == 0
	       && std::isdigit( name[size - 7] ) && std::isdigit( name[size - 6] ) && std::isdigit( name[size - 5] ) )
		return -1; // x_000.vpk: a data file of x_dir.vpk
	const int vpk = g_nextVpk++;
	g_fs->AddSearchPath( name.c_str(), pathId( vpk ).c_str() );
	g_vpks[vpk] = name;
	return vpk;
}

void BmsVpk_close( int vpk ){
	if ( const auto it = g_vpks.find( vpk ); g_fs && it != g_vpks.end() ) {
		g_fs->RemoveSearchPath( it->second.c_str(), pathId( vpk ).c_str() );
		g_vpks.erase( it );
	}
}

bool BmsVpk_contains( int vpk, const char* name ){
	return g_fs && g_fs->FileExists( name, pathId( vpk ).c_str() );
}

bool BmsVpk_read( int vpk, const char* name, std::vector<std::byte>& out ){
	if ( !g_fs )
		return false;
	FileHandle_t file = g_fs->Open( name, "rb", pathId( vpk ).c_str() );
	if ( !file )
		return false;
	out.resize( g_fs->Size( file ) );
	const bool ok = g_fs->Read( out.data(), int( out.size() ), file ) == int( out.size() );
	g_fs->Close( file );
	return ok;
}

void BmsVpk_forEach( int vpk, const char* root, const std::function<void( const char* )>& visit ){
	if ( !g_fs )
		return;
	const std::string id = pathId( vpk );
	const std::function<void( const std::string& )> walk = [&]( const std::string& dir ){
		std::vector<std::string> dirs;
		FileFindHandle_t find;
		for ( const char* name = g_fs->FindFirstEx( ( dir + "*" ).c_str(), id.c_str(), &find ); name; name = g_fs->FindNext( find ) ) {
			if ( !std::strcmp( name, "." ) || !std::strcmp( name, ".." ) )
				continue;
			if ( g_fs->FindIsDirectory( find ) )
				dirs.push_back( dir + name + "/" );
			else
				visit( ( dir + name ).c_str() );
		}
		g_fs->FindClose( find );
		for ( const auto& sub : dirs )
			walk( sub );
	};
	std::string start = root;
	if ( !start.empty() && start.back() != '/' )
		start += '/';
	walk( start );
}

bool BmsLzma_decompress( const std::byte* data, std::size_t size, std::vector<std::byte>& out ){
	// Valve's header: "LZMA", uncompressed size, compressed size, 5 property bytes, then raw LZMA1
	if ( !g_lzma.code || size < 17 || std::memcmp( data, "LZMA", 4 ) != 0 )
		return false;
	uint32_t actual, packed;
	std::memcpy( &actual, data + 4, 4 );
	std::memcpy( &packed, data + 8, 4 );
	if ( 17 + std::size_t( packed ) > size )
		return false;
	lzma_filter filters[2] = { { LZMA_FILTER_LZMA1, nullptr }, { LZMA_VLI_UNKNOWN, nullptr } };
	if ( g_lzma.properties_decode( &filters[0], nullptr, reinterpret_cast<const uint8_t*>( data + 12 ), 5 ) != LZMA_OK )
		return false;
	lzma_stream stream = LZMA_STREAM_INIT;
	const bool started = g_lzma.raw_decoder( &stream, filters ) == LZMA_OK;
	free( filters[0].options );
	if ( !started )
		return false;
	out.resize( actual );
	stream.next_in = reinterpret_cast<const uint8_t*>( data + 17 );
	stream.avail_in = packed;
	stream.next_out = reinterpret_cast<uint8_t*>( out.data() );
	stream.avail_out = actual;
	lzma_ret ret = LZMA_OK;
	while ( ret == LZMA_OK && stream.avail_out > 0 ) // stops with LZMA_BUF_ERROR when nothing is left to decode
		ret = g_lzma.code( &stream, LZMA_RUN );
	const bool ok = stream.total_out == actual; // raw LZMA1 has no end marker: done when the size is reached
	g_lzma.end( &stream );
	return ok;
}
