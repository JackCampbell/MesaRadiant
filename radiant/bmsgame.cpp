// MesaRadiant: Black Mesa's own libraries (<engine path>/bin), the only file built against the Source SDK
// headers (MESARADIANT_SOURCE_SDK, kept out of this repository). The game's .so files export nothing but
// CreateInterface, so everything here goes through Valve interfaces (vtables) and plain C exports.

#include "bmsgame.h"

#include <dlfcn.h>
#include <cctype>
#include <cstring>
#include <string>
#include <map>
#include <set>
#include <cstdint>
#include <strings.h>

#include "filesystem.h"
#include <lzma.h>

namespace
{
std::string g_error;
std::string g_bin; // <engine>/bin/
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
	g_bin = bin;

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

// physics: vphysics.so, created as the game's physics.cpp / physics_shared.cpp / ragdoll_shared.cpp do
#include "vphysics_interface.h"
#include "vcollide_parse.h"
#include "vphysics/performance.h"
#include "vphysics/constraints.h"

namespace
{
IPhysics* g_physics = nullptr;
IPhysicsCollision* g_collision = nullptr;
IPhysicsSurfaceProps* g_surfaces = nullptr;
bool g_physicsTried = false;
CreateInterfaceFn g_physicsFactory = nullptr;
void* physicsFactory( const char* name, int* rc ){
	return g_physicsFactory( name, rc );
}

struct World
{
	IPhysicsEnvironment* env = nullptr;
	std::vector<IPhysicsObject*> objects;
	std::vector<CPhysCollide*> collides; // the brushes' and displacements'
	std::vector<vcollide_t> vcollides;
	std::vector<IPhysicsConstraintGroup*> groups;
	std::set<std::pair<int, int>> jointed; // object pairs a constraint holds: they do not collide (the game's default rules)
} g_world;

// the game's g_Collisions: here only "the two parts of a joint do not collide"
struct Solver : IPhysicsCollisionSolver
{
	int ShouldCollide( IPhysicsObject* a, IPhysicsObject* b, void*, void* ) override {
		const int i = int( reinterpret_cast<std::intptr_t>( a->GetGameData() ) ), j = int( reinterpret_cast<std::intptr_t>( b->GetGameData() ) );
		return !g_world.jointed.count( { std::min( i, j ), std::max( i, j ) } );
	}
	int ShouldSolvePenetration( IPhysicsObject*, IPhysicsObject*, void*, void*, float ) override { return 1; }
	bool ShouldFreezeObject( IPhysicsObject* ) override { return true; }
	int AdditionalCollisionChecksThisTick( int ) override { return 0; }
	bool ShouldFreezeContacts( IPhysicsObject**, int ) override { return true; }
} g_solver;

const objectparams_t c_defaultParams = { nullptr, 1.0f, 1.0f, 0.1f, 0.1f, 0.05f, "DEFAULT", nullptr, 0.f, 1.0f, true };

int addObject( IPhysicsObject* object ){
	if ( object == nullptr )
		return -1;
	const int index = int( g_world.objects.size() );
	object->SetGameData( reinterpret_cast<void*>( std::intptr_t( index ) ) );
	g_world.objects.push_back( object );
	return index;
}
IPhysicsObject* objectAt( int object ){
	return object >= 0 && std::size_t( object ) < g_world.objects.size() ? g_world.objects[object] : nullptr;
}
void toMatrix( const float m[12], matrix3x4_t& out ){
	for ( int r = 0; r < 3; ++r )
		for ( int c = 0; c < 4; ++c )
			out[r][c] = m[r * 4 + c];
}
// the .phy: header (size 16, id, solid count, checksum), then the solids and the key values
vcollide_t* loadCollide( const std::vector<std::byte>& phy ){
	if ( phy.size() < 16 )
		return nullptr;
	int header, solids;
	std::memcpy( &header, phy.data(), 4 );
	std::memcpy( &solids, phy.data() + 8, 4 );
	if ( header != 16 || solids <= 0 )
		return nullptr;
	vcollide_t& vc = g_world.vcollides.emplace_back();
	std::memset( &vc, 0, sizeof( vc ) );
	g_collision->VCollideLoad( &vc, solids, reinterpret_cast<const char*>( phy.data() ) + 16, int( phy.size() - 16 ), false );
	return vc.solidCount > 0 ? &vc : nullptr;
}
int surfaceIndex( const char* name ){
	const int index = g_surfaces->GetSurfaceIndex( name );
	return index >= 0 ? index : g_surfaces->GetSurfaceIndex( "default" );
}
}

bool bmsphys::begin( const std::vector<std::pair<std::string, std::string>>& surfaceFiles ){
	end();
	if ( !g_physicsTried ) {
		g_physicsTried = true;
		const std::string bin = g_bin; // set by BmsGame_load
		if ( void* lib = openLibrary( bin, "vphysics.so" ) ) {
			g_physicsFactory = reinterpret_cast<CreateInterfaceFn>( dlsym( lib, "CreateInterface" ) );
			if ( g_physicsFactory ) {
				g_physics = static_cast<IPhysics*>( g_physicsFactory( VPHYSICS_INTERFACE_VERSION, nullptr ) );
				g_collision = static_cast<IPhysicsCollision*>( g_physicsFactory( VPHYSICS_COLLISION_INTERFACE_VERSION, nullptr ) );
				g_surfaces = static_cast<IPhysicsSurfaceProps*>( g_physicsFactory( VPHYSICS_SURFACEPROPS_INTERFACE_VERSION, nullptr ) );
			}
			if ( !g_physics || !g_collision || !g_surfaces || !g_physics->Connect( physicsFactory ) || g_physics->Init() != INIT_OK ) {
				g_error += "vphysics.so: no " VPHYSICS_INTERFACE_VERSION "\n";
				g_physics = nullptr;
			}
			else
				for ( const auto& [ name, text ] : surfaceFiles )
					g_surfaces->ParseSurfaceData( name.c_str(), text.c_str() );
		}
	}
	if ( !g_physics )
		return false;
	g_world.env = g_physics->CreateEnvironment();
	physics_performanceparams_t perf;
	perf.Defaults();
	perf.maxVelocity = 3500; // sv_maxvelocity
	perf.maxCollisionsPerObjectPerTimestep = 10;
	g_world.env->SetPerformanceSettings( &perf );
	g_world.env->SetCollisionSolver( &g_solver );
	g_world.env->SetSimulationTimestep( 0.015f );
	g_world.env->SetGravity( Vector( 0, 0, -600 ) );
	return true;
}

void bmsphys::end(){
	if ( g_world.env == nullptr )
		return;
	g_physics->DestroyEnvironment( g_world.env ); // its objects and constraints with it
	for ( CPhysCollide* c : g_world.collides )
		g_collision->DestroyCollide( c );
	for ( vcollide_t& vc : g_world.vcollides )
		g_collision->VCollideUnload( &vc );
	g_world = World();
}

void bmsphys::addBrush( const std::vector<std::array<float, 4>>& planes ){
	if ( g_world.env == nullptr || planes.size() < 4 )
		return;
	std::vector<float> flat;
	for ( const auto& p : planes )
		flat.insert( flat.end(), p.begin(), p.end() );
	CPhysConvex* convex = g_collision->ConvexFromPlanes( flat.data(), int( planes.size() ), 0.01f );
	if ( convex == nullptr )
		return;
	CPhysCollide* collide = g_collision->ConvertConvexToCollide( &convex, 1 );
	g_world.collides.push_back( collide );
	objectparams_t params = c_defaultParams;
	addObject( g_world.env->CreatePolyObjectStatic( collide, surfaceIndex( "default" ), Vector( 0, 0, 0 ), QAngle( 0, 0, 0 ), &params ) );
}

void bmsphys::addTriangles( const std::vector<std::array<float, 9>>& triangles ){
	if ( g_world.env == nullptr || triangles.empty() )
		return;
	CPhysPolysoup* soup = g_collision->PolysoupCreate();
	for ( const auto& t : triangles )
		g_collision->PolysoupAddTriangle( soup, Vector( t[0], t[1], t[2] ), Vector( t[3], t[4], t[5] ), Vector( t[6], t[7], t[8] ), 0 );
	CPhysCollide* collide = g_collision->ConvertPolysoupToCollide( soup, false );
	g_collision->PolysoupDestroy( soup );
	if ( collide == nullptr )
		return;
	g_world.collides.push_back( collide );
	objectparams_t params = c_defaultParams;
	addObject( g_world.env->CreatePolyObjectStatic( collide, surfaceIndex( "default" ), Vector( 0, 0, 0 ), QAngle( 0, 0, 0 ), &params ) );
}

int bmsphys::addProp( const std::vector<std::byte>& phy, const float origin[3], const float angles[3], bool dynamic ){
	if ( g_world.env == nullptr )
		return -1;
	vcollide_t* vc = loadCollide( phy );
	if ( vc == nullptr )
		return -1;
	solid_t solid{};
	solid.params = c_defaultParams;
	IVPhysicsKeyParser* parse = g_collision->VPhysicsKeyParserCreate( vc->pKeyValues );
	while ( !parse->Finished() ) { // PhysModelParseSolidByIndex( solid 0 )
		if ( !strcasecmp( parse->GetCurrentBlockName(), "solid" ) ) {
			solid_t s{};
			s.params = c_defaultParams;
			parse->ParseSolid( &s, nullptr );
			if ( s.index == 0 ) {
				solid = s;
				break;
			}
		}
		else
			parse->SkipBlock();
	}
	g_collision->VPhysicsKeyParserDestroy( parse );
	solid.params.enableCollisions = true;
	const Vector o( origin[0], origin[1], origin[2] );
	const QAngle a( angles[0], angles[1], angles[2] );
	const int surface = surfaceIndex( solid.surfaceprop );
	IPhysicsObject* object = dynamic ? g_world.env->CreatePolyObject( vc->solids[0], surface, o, a, &solid.params )
	                                 : g_world.env->CreatePolyObjectStatic( vc->solids[0], surface, o, a, &solid.params );
	if ( object && dynamic )
		object->Wake();
	return addObject( object );
}

std::vector<int> bmsphys::addRagdoll( const std::vector<std::byte>& phy, const std::vector<std::array<float, 12>>& boneToWorld,
                                      const std::vector<std::array<float, 12>>& childInParent ){
	std::vector<int> objects;
	vcollide_t* vc = g_world.env ? loadCollide( phy ) : nullptr;
	if ( vc == nullptr )
		return objects;
	objects.assign( vc->solidCount, -1 );
	constraint_groupparams_t groupParams;
	groupParams.Defaults();
	IPhysicsConstraintGroup* group = g_world.env->CreateConstraintGroup( groupParams );
	g_world.groups.push_back( group );
	IVPhysicsKeyParser* parse = g_collision->VPhysicsKeyParserCreate( vc->pKeyValues );
	while ( !parse->Finished() ) {
		const char* block = parse->GetCurrentBlockName();
		if ( !strcasecmp( block, "solid" ) ) { // RagdollAddSolid
			solid_t solid{};
			solid.params = c_defaultParams;
			parse->ParseSolid( &solid, nullptr );
			if ( solid.index < 0 || solid.index >= vc->solidCount || std::size_t( solid.index ) >= boneToWorld.size() )
				continue;
			solid.params.rotInertiaLimit = 0.1f;
			solid.params.enableCollisions = true;
			IPhysicsObject* object = g_world.env->CreatePolyObject( vc->solids[solid.index], surfaceIndex( solid.surfaceprop ), Vector( 0, 0, 0 ), QAngle( 0, 0, 0 ), &solid.params );
			if ( object == nullptr )
				continue;
			matrix3x4_t m;
			toMatrix( boneToWorld[solid.index].data(), m );
			object->SetPositionMatrix( m, true );
			objects[solid.index] = addObject( object );
		}
		else if ( !strcasecmp( block, "ragdollconstraint" ) ) { // RagdollAddConstraint
			constraint_ragdollparams_t constraint;
			parse->ParseRagdollConstraint( &constraint, nullptr );
			const int parent = constraint.parentIndex, child = constraint.childIndex;
			if ( parent == child || parent < 0 || child < 0 || parent >= int( objects.size() ) || child >= int( objects.size() )
			  || objects[parent] < 0 || objects[child] < 0 || std::size_t( child ) >= childInParent.size() )
				continue;
			toMatrix( childInParent[child].data(), constraint.constraintToAttached );
			for ( int r = 0; r < 3; ++r )
				for ( int c = 0; c < 4; ++c )
					constraint.constraintToReference[r][c] = r == c ? 1 : 0;
			g_world.env->CreateRagdollConstraint( g_world.objects[objects[child]], g_world.objects[objects[parent]], group, constraint );
			g_world.jointed.insert( { std::min( objects[parent], objects[child] ), std::max( objects[parent], objects[child] ) } );
		}
		else
			parse->SkipBlock();
	}
	g_collision->VPhysicsKeyParserDestroy( parse );
	group->Activate(); // also wakes the parts
	return objects;
}

void bmsphys::setVelocity( int object, const float velocity[3] ){
	if ( IPhysicsObject* o = objectAt( object ) ) {
		const Vector v( velocity[0], velocity[1], velocity[2] );
		o->Wake();
		o->SetVelocity( &v, nullptr );
	}
}

void bmsphys::applyImpulse( int object, const float impulse[3], const float worldPoint[3] ){
	if ( IPhysicsObject* o = objectAt( object ) ) {
		o->Wake();
		o->ApplyForceOffset( Vector( impulse[0], impulse[1], impulse[2] ), Vector( worldPoint[0], worldPoint[1], worldPoint[2] ) );
	}
}

float bmsphys::mass( int object ){
	const IPhysicsObject* o = objectAt( object );
	return o ? o->GetMass() : 0;
}

void bmsphys::wake( int object ){
	if ( IPhysicsObject* o = objectAt( object ) )
		o->Wake();
}

void bmsphys::sleep( int object ){
	if ( IPhysicsObject* o = objectAt( object ) ) {
		const Vector zero( 0, 0, 0 );
		const AngularImpulse none( 0, 0, 0 );
		o->SetVelocity( &zero, &none );
		o->Sleep();
	}
}

void bmsphys::simulate( float seconds ){
	if ( g_world.env )
		g_world.env->Simulate( seconds );
}

void bmsphys::matrix( int object, float out[12] ){
	matrix3x4_t m;
	if ( const IPhysicsObject* o = objectAt( object ) )
		o->GetPositionMatrix( &m );
	for ( int r = 0; r < 3; ++r )
		for ( int c = 0; c < 4; ++c )
			out[r * 4 + c] = m[r][c];
}
