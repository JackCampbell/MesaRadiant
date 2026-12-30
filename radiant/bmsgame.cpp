// MesaRadiant: Black Mesa's own libraries (<engine path>/bin), the only file built against the Source SDK
// headers (MESARADIANT_SOURCE_SDK, kept out of this repository). The game's .so files export nothing but
// CreateInterface, so everything here goes through Valve interfaces (vtables) and plain C exports.

#include "bmsgame.h"

#include <CoreGraphics/CoreGraphics.h> // first: its MacTypes Rect before ours
#include <dlfcn.h>
#include <cctype>
#include <cstring>
#include <string>
#include <map>
#include <set>
#include <cstdint>
#include <strings.h>

#include "filesystem.h"
#include "SoundEmitterSystem/isoundemittersystembase.h"
#include "scenefilecache/ISceneFileCache.h"
#include "scenefilecache/SceneImageFile.h"

namespace
{
std::string g_error;
std::string g_bin; // <engine>/bin/
bool g_tried = false;
IFileSystem* g_fs = nullptr;
std::string g_compiledBsp; // a compile's .bsp mounted to GAME for the Game Renderer's cubemaps (BmsRender_setCompiled)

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
	return g_fs != nullptr;
}

const char* BmsGame_error(){
	return g_error.c_str();
}

namespace
{
// a mount as AddSearchPath takes it: "x.vpk" for x_dir.vpk (the file system opens x_dir.vpk itself, else x.vpk alone);
// "" for x_000.vpk, a data file of x_dir.vpk
std::string searchPathName( std::string name ){
	const std::size_t size = name.size();
	if ( size > 8 && name.compare( size - 8, 8, "_dir.vpk" ) == 0 )
		name.replace( size - 8, 8, ".vpk" );
	else if ( size > 8 && name[size - 8] == '_' && name.compare( size - 4, 4, ".vpk" ) == 0
	       && std::isdigit( name[size - 7] ) && std::isdigit( name[size - 6] ) && std::isdigit( name[size - 5] ) )
		return {};
	return name;
}
}

int BmsVpk_open( const char* dirVpk ){
	if ( !g_fs )
		return -1;
	const std::string name = searchPathName( dirVpk );
	if ( name.empty() )
		return -1;
	const int vpk = g_nextVpk++;
	g_fs->AddSearchPath( name.c_str(), pathId( vpk ).c_str() );
	g_vpks[vpk] = name;
	return vpk;
}

// every mount waits on the file system's job threads (AsyncFinishAll suspends the pool: ~110 ms each); suspended once
// around a batch of mounts, the nested waits return at once
void BmsGame_suspendAsync( bool suspend ){
	if ( g_fs )
		suspend ? g_fs->AsyncSuspend() : g_fs->AsyncResume();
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

// Compiled lighting: vrad_dll.so's own BSP loader (utils/common/bsplib.cpp LoadBSPFile, which reads Black Mesa's
// lumps, compressed ones too) fills the tool's globals; the library exports only CreateInterface, so they are found
// by name in its symbol table. Its IVRadDLL::Init is not used: that starts a whole vrad run (log file, spew, lights).
#include "bspfile.h"
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <sys/stat.h>
#include <algorithm>
#include <cmath>

namespace
{
void* localSymbol( const char* image, const char* name ){
	const std::string suffix = std::string( "/" ) + image, want = std::string( "_" ) + name;
	for ( uint32_t i = 0; i < _dyld_image_count(); ++i ) {
		const std::string path = _dyld_get_image_name( i );
		if ( path.size() < suffix.size() || path.compare( path.size() - suffix.size(), suffix.size(), suffix ) != 0 )
			continue;
		auto* header = reinterpret_cast<const mach_header_64*>( _dyld_get_image_header( i ) );
		const intptr_t slide = _dyld_get_image_vmaddr_slide( i );
		const segment_command_64* linkedit = nullptr;
		const symtab_command* symtab = nullptr;
		auto* command = reinterpret_cast<const load_command*>( header + 1 );
		for ( uint32_t c = 0; c < header->ncmds; ++c, command = reinterpret_cast<const load_command*>( reinterpret_cast<const char*>( command ) + command->cmdsize ) ) {
			if ( command->cmd == LC_SEGMENT_64 && strcmp( reinterpret_cast<const segment_command_64*>( command )->segname, SEG_LINKEDIT ) == 0 )
				linkedit = reinterpret_cast<const segment_command_64*>( command );
			else if ( command->cmd == LC_SYMTAB )
				symtab = reinterpret_cast<const symtab_command*>( command );
		}
		if ( !linkedit || !symtab )
			return nullptr;
		const char* base = reinterpret_cast<const char*>( linkedit->vmaddr + slide - linkedit->fileoff );
		auto* symbols = reinterpret_cast<const nlist_64*>( base + symtab->symoff );
		const char* strings = base + symtab->stroff;
		for ( uint32_t s = 0; s < symtab->nsyms; ++s )
			if ( ( symbols[s].n_type & N_STAB ) == 0 && ( symbols[s].n_type & N_TYPE ) == N_SECT && want == strings + symbols[s].n_un.n_strx )
				return reinterpret_cast<void*>( symbols[s].n_value + slide );
		return nullptr;
	}
	return nullptr;
}

// vrad's Error() ends the process: what it would refuse is refused here first
bool bspReadable( const char* path ){
	FILE* file = fopen( path, "rb" );
	if ( !file )
		return false;
	dheader_t header;
	const bool read = fread( &header, sizeof( header ), 1, file ) == 1;
	fseek( file, 0, SEEK_END );
	const long size = ftell( file );
	fclose( file );
	if ( !read || header.ident != IDBSPHEADER || header.version < MINBSPVERSION || header.version > BSPVERSION )
		return false;
	for ( const lump_t& lump : header.lumps )
		if ( lump.fileofs < 0 || lump.filelen < 0 || long( lump.fileofs ) + lump.filelen > size )
			return false;
	return header.lumps[LUMP_FACES].version == LUMP_FACES_VERSION
	    && ( header.lumps[LUMP_LIGHTING].filelen == 0 || header.lumps[LUMP_LIGHTING].version == LUMP_LIGHTING_VERSION )
	    && ( header.lumps[LUMP_LIGHTING_HDR].filelen == 0 || header.lumps[LUMP_LIGHTING_HDR].version == LUMP_LIGHTING_VERSION );
}

struct LuxelRect { int face, w, h, x = 0, y = 0; };
}

namespace
{
template<typename T> T* vradSymbol( const char* name ){
	return static_cast<T*>( localSymbol( "vrad_dll.so", name ) );
}
const Vector& planeNormal( const dplane_t& plane ){
	return plane.normal;
}
// what LoadBSPFile left besides the lightmaps; the HDR set when vrad ran with HDR, else the LDR one
bool compiledLoad( BmsLightmaps& out ){
	auto* numNodes = vradSymbol<int>( "numnodes" );
	auto* nodes = vradSymbol<dnode_t>( "dnodes" );
	auto* planes = vradSymbol<dplane_t>( "dplanes" );
	auto* numPlanes = vradSymbol<int>( "numplanes" );
	auto* numLeafs = vradSymbol<int>( "numleafs" );
	auto* leafs = vradSymbol<dleaf_t>( "dleafs" );
	auto* visSize = vradSymbol<int>( "visdatasize" );
	auto* vis = vradSymbol<byte>( "dvisdata" );
	auto* vertexes = vradSymbol<dvertex_t>( "dvertexes" );
	auto* ambientIndexHdr = vradSymbol<CUtlVector<dleafambientindex_t>>( "g_LeafAmbientIndexHDR" );
	auto* ambientIndexLdr = vradSymbol<CUtlVector<dleafambientindex_t>>( "g_LeafAmbientIndexLDR" );
	auto* ambientHdr = vradSymbol<CUtlVector<dleafambientlighting_t>>( "g_LeafAmbientLightingHDR" );
	auto* ambientLdr = vradSymbol<CUtlVector<dleafambientlighting_t>>( "g_LeafAmbientLightingLDR" );
	auto* numLightsHdr = vradSymbol<int>( "numworldlightsHDR" );
	auto* numLightsLdr = vradSymbol<int>( "numworldlightsLDR" );
	auto* lightsHdr = vradSymbol<dworldlight_t>( "dworldlightsHDR" );
	auto* lightsLdr = vradSymbol<dworldlight_t>( "dworldlightsLDR" );
	auto* occluders = vradSymbol<CUtlVector<doccluderdata_t>>( "g_OccluderData" );
	auto* occluderPolys = vradSymbol<CUtlVector<doccluderpolydata_t>>( "g_OccluderPolyData" );
	auto* occluderIndices = vradSymbol<CUtlVector<int>>( "g_OccluderVertexIndices" );
	auto* cubemaps = vradSymbol<dcubemapsample_t>( "g_CubemapSamples" );
	auto* numCubemaps = vradSymbol<int>( "g_nCubemapSamples" );
	if ( !numNodes || !nodes || !planes || !numPlanes || !numLeafs || !leafs || !visSize || !vis || !vertexes || !ambientIndexHdr
	  || !ambientIndexLdr || !ambientHdr || !ambientLdr || !numLightsHdr || !numLightsLdr || !lightsHdr || !lightsLdr || !occluders
	  || !occluderPolys || !occluderIndices || !cubemaps || !numCubemaps )
		return false;

	for ( int i = 0; i < *numNodes; ++i ) {
		const dnode_t& node = nodes[i];
		if ( node.planenum < 0 || node.planenum >= *numPlanes )
			return out.nodes.clear(), true;
		const Vector& n = planeNormal( planes[node.planenum] );
		out.nodes.push_back( { { n.x, n.y, n.z }, planes[node.planenum].dist, { node.children[0], node.children[1] } } );
	}
	const bool hdrAmbient = ambientIndexHdr->Count() == *numLeafs && ambientHdr->Count() > 0;
	const CUtlVector<dleafambientindex_t>& ambientIndex = hdrAmbient ? *ambientIndexHdr : *ambientIndexLdr;
	const CUtlVector<dleafambientlighting_t>& ambient = hdrAmbient ? *ambientHdr : *ambientLdr;
	const auto linear = []( const ColorRGBExp32& c, float* rgb ){
		const float scale = std::ldexp( 1.f, c.exponent ) / 255.f;
		rgb[0] = c.r * scale;
		rgb[1] = c.g * scale;
		rgb[2] = c.b * scale;
	};
	for ( int i = 0; i < *numLeafs; ++i ) {
		const dleaf_t& leaf = leafs[i];
		BmsLightmaps::Leaf out_leaf{ leaf.cluster, { float( leaf.mins[0] ), float( leaf.mins[1] ), float( leaf.mins[2] ) },
		                                          { float( leaf.maxs[0] ), float( leaf.maxs[1] ), float( leaf.maxs[2] ) }, {} };
		if ( i < ambientIndex.Count() ) {
			const dleafambientindex_t& index = ambientIndex[i];
			for ( int k = 0; k < index.ambientSampleCount && index.firstAmbientSample + k < ambient.Count(); ++k ) {
				const dleafambientlighting_t& sample = ambient[index.firstAmbientSample + k];
				BmsLightmaps::AmbientSample a;
				const byte fraction[3] = { sample.x, sample.y, sample.z };
				for ( int c = 0; c < 3; ++c )
					a.origin[c] = out_leaf.mins[c] + ( out_leaf.maxs[c] - out_leaf.mins[c] ) * ( fraction[c] / 255.f );
				for ( int side = 0; side < 6; ++side )
					linear( sample.cube.m_Color[side], a.cube[side] );
				out_leaf.samples.push_back( int( out.ambient.size() ) );
				out.ambient.push_back( a );
			}
		}
		out.leaves.push_back( std::move( out_leaf ) );
	}

	// vvis's PVS: a cluster's row run-length coded, zero bytes as a 0 and their count
	if ( *visSize >= int( sizeof( dvis_t ) ) ) {
		const dvis_t* header = reinterpret_cast<const dvis_t*>( vis );
		out.clusters = header->numclusters;
		out.rowBytes = ( out.clusters + 7 ) >> 3;
		if ( out.clusters > 0 && int( sizeof( int ) * ( 1 + 2 * out.clusters ) ) <= *visSize ) {
			out.pvs.assign( std::size_t( out.clusters ) * out.rowBytes, 0 );
			for ( int c = 0; c < out.clusters; ++c ) {
				const int offset = header->bitofs[c][DVIS_PVS];
				if ( offset <= 0 || offset >= *visSize ) {
					std::fill_n( &out.pvs[std::size_t( c ) * out.rowBytes], out.rowBytes, 0xff );
					continue;
				}
				const byte* in = vis + offset, *end = vis + *visSize;
				std::uint8_t* row = &out.pvs[std::size_t( c ) * out.rowBytes];
				for ( int b = 0; b < out.rowBytes && in < end; ) {
					if ( *in ) {
						row[b++] = *in++;
						continue;
					}
					if ( in + 1 >= end )
						break;
					b += in[1];
					in += 2;
				}
			}
		}
	}

	const int numLights = *numLightsHdr > 0 ? *numLightsHdr : *numLightsLdr;
	const dworldlight_t* lights = *numLightsHdr > 0 ? lightsHdr : lightsLdr;
	for ( int i = 0; i < numLights; ++i ) {
		const dworldlight_t& l = lights[i];
		out.lights.push_back( { { l.origin.x, l.origin.y, l.origin.z }, { l.intensity.x, l.intensity.y, l.intensity.z },
		                        { l.normal.x, l.normal.y, l.normal.z }, int( l.type ), l.stopdot, l.stopdot2, l.exponent, l.radius } );
	}

	for ( const doccluderdata_t& occluder : *occluders )
		for ( int p = 0; p < occluder.polycount; ++p ) {
			if ( occluder.firstpoly + p >= occluderPolys->Count() )
				break;
			const doccluderpolydata_t& poly = ( *occluderPolys )[occluder.firstpoly + p];
			if ( poly.planenum < 0 || poly.planenum >= *numPlanes )
				continue;
			const Vector& n = planeNormal( planes[poly.planenum] );
			BmsLightmaps::Occluder o{ { n.x, n.y, n.z }, planes[poly.planenum].dist, {} };
			for ( int v = 0; v < poly.vertexcount && poly.firstvertexindex + v < occluderIndices->Count(); ++v ) {
				const Vector& point = vertexes[( *occluderIndices )[poly.firstvertexindex + v]].point;
				o.points.insert( o.points.end(), { point.x, point.y, point.z } );
			}
			if ( o.points.size() >= 9 )
				out.occluders.push_back( std::move( o ) );
		}

	for ( int i = 0; i < *numCubemaps; ++i )
		out.cubemaps.push_back( { { cubemaps[i].origin[0], cubemaps[i].origin[1], cubemaps[i].origin[2] }, cubemaps[i].size } );
	return true;
}
}

bool BmsGame_loadLightmaps( const char* bspPath, BmsLightmaps& out ){
	out = {};
	if ( !g_fs ) {
		g_error = "the game's filesystem_stdio.so is not loaded\n";
		return false;
	}
	static bool opened = false;
	if ( !opened ) {
		opened = true;
		if ( !openLibrary( g_bin, "vrad_dll.so" ) )
			return false;
	}
	auto** fileSystem = static_cast<IBaseFileSystem**>( localSymbol( "vrad_dll.so", "g_pFileSystem" ) );
	auto** fullFileSystem = static_cast<IFileSystem**>( localSymbol( "vrad_dll.so", "g_pFullFileSystem" ) );
	auto load = reinterpret_cast<void(*)( const char* )>( localSymbol( "vrad_dll.so", "_Z11LoadBSPFilePKc" ) );
	auto* numFaces = static_cast<int*>( localSymbol( "vrad_dll.so", "numfaces" ) );
	auto* numFacesHdr = static_cast<int*>( localSymbol( "vrad_dll.so", "numfaces_hdr" ) );
	auto* faces = static_cast<dface_t*>( localSymbol( "vrad_dll.so", "dfaces" ) );
	auto* facesHdr = static_cast<dface_t*>( localSymbol( "vrad_dll.so", "dfaces_hdr" ) );
	auto* models = static_cast<dmodel_t*>( localSymbol( "vrad_dll.so", "dmodels" ) );
	auto* vertexes = static_cast<dvertex_t*>( localSymbol( "vrad_dll.so", "dvertexes" ) );
	auto* edges = static_cast<dedge_t*>( localSymbol( "vrad_dll.so", "dedges" ) );
	auto* surfedges = static_cast<int*>( localSymbol( "vrad_dll.so", "dsurfedges" ) );
	auto* texinfo = static_cast<CUtlVector<texinfo_t>*>( localSymbol( "vrad_dll.so", "texinfo" ) );
	auto* lightLdr = static_cast<CUtlVector<byte>*>( localSymbol( "vrad_dll.so", "dlightdataLDR" ) );
	auto* lightHdr = static_cast<CUtlVector<byte>*>( localSymbol( "vrad_dll.so", "dlightdataHDR" ) );
	auto* dispinfo = static_cast<CUtlVector<ddispinfo_t>*>( localSymbol( "vrad_dll.so", "g_dispinfo" ) );
	auto* dispVerts = static_cast<CUtlVector<CDispVert>*>( localSymbol( "vrad_dll.so", "g_DispVerts" ) );
	if ( !fileSystem || !fullFileSystem || !load || !numFaces || !numFacesHdr || !faces || !facesHdr || !models || !vertexes
	  || !edges || !surfedges || !texinfo || !lightLdr || !lightHdr || !dispinfo || !dispVerts ) {
		g_error = "vrad_dll.so: its BSP loader was not found\n";
		return false;
	}
	if ( !bspReadable( bspPath ) ) {
		g_error = std::string( bspPath ) + ": not a Black Mesa .bsp (VBSP version " + std::to_string( BSPVERSION ) + ")\n";
		return false;
	}
	*fileSystem = g_fs;
	*fullFileSystem = g_fs;
	load( bspPath );

	out.hdr = lightHdr->Count() > 0 && *numFacesHdr > 0;
	const CUtlVector<byte>& light = out.hdr ? *lightHdr : *lightLdr;
	const dface_t* lit = out.hdr ? facesHdr : faces;
	const int count = out.hdr ? *numFacesHdr : *numFaces;
	if ( light.Count() == 0 ) {
		g_error = std::string( bspPath ) + ": no lighting (vrad has not run on it)\n";
		return false;
	}
	if ( !compiledLoad( out ) ) {
		g_error = "vrad_dll.so: its BSP tables were not found\n";
		return false;
	}

	// the world's faces (brush entities are drawn where their entity puts them: not here) that have a lightmap
	std::vector<LuxelRect> rects;
	const int last = std::min( count, models[0].firstface + models[0].numfaces );
	for ( int i = models[0].firstface; i < last; ++i ) {
		const dface_t& face = lit[i];
		if ( face.lightofs < 0 || face.styles[0] == 255 || face.texinfo < 0 || face.texinfo >= texinfo->Count() || face.numedges < 3 )
			continue;
		if ( ( *texinfo )[face.texinfo].flags & ( SURF_SKY | SURF_NODRAW | SURF_NOLIGHT ) )
			continue;
		const int w = face.m_LightmapTextureSizeInLuxels[0] + 1, h = face.m_LightmapTextureSizeInLuxels[1] + 1;
		if ( w <= 0 || h <= 0 || face.lightofs + w * h * 4 > light.Count() )
			continue;
		if ( face.dispinfo >= 0 && ( face.dispinfo >= dispinfo->Count() || face.numedges != 4 ) )
			continue;
		rects.push_back( { i, w, h } );
	}
	if ( rects.empty() ) {
		g_error = std::string( bspPath ) + ": no lit world faces\n";
		return false;
	}

	// one atlas, rows of lightmaps tallest first, each with a 1 luxel border of its own edge (no bleeding when filtered)
	std::vector<LuxelRect*> order;
	for ( LuxelRect& rect : rects )
		order.push_back( &rect );
	std::sort( order.begin(), order.end(), []( const LuxelRect* a, const LuxelRect* b ){ return a->h > b->h; } );
	std::size_t area = 0;
	int widest = 0;
	for ( const LuxelRect& rect : rects ) {
		area += std::size_t( rect.w + 2 ) * ( rect.h + 2 );
		widest = std::max( widest, rect.w + 2 );
	}
	out.width = std::max( widest, 256 );
	while ( std::size_t( out.width ) * out.width < area )
		out.width *= 2;
	int x = 0, y = 0, row = 0;
	for ( LuxelRect* rect : order ) {
		if ( x + rect->w + 2 > out.width ) {
			x = 0;
			y += row;
			row = 0;
		}
		rect->x = x;
		rect->y = y;
		x += rect->w + 2;
		row = std::max( row, rect->h + 2 );
	}
	out.height = y + row;
	out.rgba.assign( std::size_t( out.width ) * out.height * 4, 0 );

	const auto luxel = []( const byte* sample, std::uint8_t* pixel ){
		// ColorRGBExp32: linear light, 1 = white; shown in gamma (as the game's 2.2), halved for the 2x modulate
		const float scale = std::ldexp( 1.f, static_cast<signed char>( sample[3] ) ) / 255.f;
		for ( int c = 0; c < 3; ++c )
			pixel[c] = std::uint8_t( std::min( 255.f, std::pow( std::max( 0.f, sample[c] * scale ), 1 / 2.2f ) * 127.5f + 0.5f ) );
		pixel[3] = 255;
	};
	const auto corner = [&]( const dface_t& face, int k ) -> Vector {
		const int edge = surfedges[face.firstedge + k];
		return vertexes[edge >= 0 ? edges[edge].v[0] : edges[-edge].v[1]].point;
	};
	const auto vertex = [&]( const Vector& p, float u, float v ){
		out.vertices.insert( out.vertices.end(), { p.x, p.y, p.z, u / out.width, v / out.height } );
	};
	for ( const LuxelRect& rect : rects ) {
		const int firstVertex = int( out.vertices.size() / 5 );
		const dface_t& face = lit[rect.face];
		const byte* samples = &light[face.lightofs]; // the first lightmap of style 0: the flat one when bumped
		for ( int py = 0; py < rect.h + 2; ++py )
			for ( int px = 0; px < rect.w + 2; ++px ) {
				const int lx = std::clamp( px - 1, 0, rect.w - 1 ), ly = std::clamp( py - 1, 0, rect.h - 1 );
				luxel( samples + ( ly * rect.w + lx ) * 4, &out.rgba[( std::size_t( rect.y + py ) * out.width + rect.x + px ) * 4] );
			}
		const float ox = rect.x + 1, oy = rect.y + 1;
		const texinfo_t& info = ( *texinfo )[face.texinfo];
		if ( face.dispinfo < 0 ) {
			// a luxel's centre is at whole lightmap coordinates (bsplib's CalcFaceExtents)
			const auto uv = [&]( const Vector& p, int axis ){
				const float* vec = info.lightmapVecsLuxelsPerWorldUnits[axis];
				return p.x * vec[0] + p.y * vec[1] + p.z * vec[2] + vec[3] - face.m_LightmapTextureMinsInLuxels[axis] + 0.5f;
			};
			const Vector first = corner( face, 0 );
			for ( int k = 1; k + 1 < face.numedges; ++k ) {
				const Vector b = corner( face, k ), c = corner( face, k + 1 );
				vertex( first, ox + uv( first, 0 ), oy + uv( first, 1 ) );
				vertex( b, ox + uv( b, 0 ), oy + uv( b, 1 ) );
				vertex( c, ox + uv( c, 0 ), oy + uv( c, 1 ) );
			}
		}
		else {
			// as public/builddisp.cpp: the corners from the one nearest startPosition, the grid between the opposite
			// edges 0-1 and 3-2, each vertex moved along its field; luxels from (0.5, 0.5) at corner 0 to the far corner
			const ddispinfo_t& disp = ( *dispinfo )[face.dispinfo];
			Vector points[4];
			int start = 0;
			float nearest = FLT_MAX;
			for ( int k = 0; k < 4; ++k ) {
				const float d = ( corner( face, k ) - disp.startPosition ).LengthSqr();
				if ( d < nearest ) {
					nearest = d;
					start = k;
				}
			}
			for ( int k = 0; k < 4; ++k )
				points[k] = corner( face, ( k + start ) % 4 );
			const int n = ( 1 << disp.power ) + 1;
			if ( disp.m_iDispVertStart < 0 || disp.m_iDispVertStart + n * n > dispVerts->Count() )
				continue;
			std::vector<std::array<float, 5>> grid( n * n );
			const float U = face.m_LightmapTextureSizeInLuxels[0], V = face.m_LightmapTextureSizeInLuxels[1];
			for ( int i = 0; i < n; ++i )
				for ( int j = 0; j < n; ++j ) {
					const float fi = float( i ) / ( n - 1 ), fj = float( j ) / ( n - 1 );
					const Vector a = points[0] + ( points[1] - points[0] ) * fi, b = points[3] + ( points[2] - points[3] ) * fi;
					const CDispVert& field = ( *dispVerts )[disp.m_iDispVertStart + i * n + j];
					const Vector p = a + ( b - a ) * fj + field.m_vVector * field.m_flDist;
					grid[i * n + j] = { p.x, p.y, p.z, ox + 0.5f + U * fj, oy + 0.5f + V * fi };
				}
			for ( int i = 0; i + 1 < n; ++i )
				for ( int j = 0; j + 1 < n; ++j )
					for ( int k : { i * n + j, ( i + 1 ) * n + j, ( i + 1 ) * n + j + 1, i * n + j, ( i + 1 ) * n + j + 1, i * n + j + 1 } )
						vertex( Vector( grid[k][0], grid[k][1], grid[k][2] ), grid[k][3], grid[k][4] );
		}
		BmsLightmaps::LitFace litFace{ firstVertex, int( out.vertices.size() / 5 ) - firstVertex, {} };
		float mins[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, maxs[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
		for ( std::size_t v = std::size_t( firstVertex ) * 5; v < out.vertices.size(); v += 5 )
			for ( int k = 0; k < 3; ++k ) {
				mins[k] = std::min( mins[k], out.vertices[v + k] - 1 );
				maxs[k] = std::max( maxs[k], out.vertices[v + k] + 1 );
			}
		out.forLeaves( mins, maxs, [&]( const BmsLightmaps::Leaf& leaf ){
			if ( leaf.cluster >= 0 && std::find( litFace.clusters.begin(), litFace.clusters.end(), leaf.cluster ) == litFace.clusters.end() )
				litFace.clusters.push_back( leaf.cluster );
			return false;
		} );
		out.litFaces.push_back( std::move( litFace ) );
		++out.faces;
	}
	return true;
}

int BmsLightmaps::leafAt( const float point[3] ) const {
	if ( nodes.empty() )
		return -1;
	int n = 0;
	while ( n >= 0 ) {
		const Node& node = nodes[n];
		n = node.children[point[0] * node.normal[0] + point[1] * node.normal[1] + point[2] * node.normal[2] - node.dist >= 0 ? 0 : 1];
	}
	return -n - 1;
}

bool BmsLightmaps::forLeaves( const float mins[3], const float maxs[3], const std::function<bool( const Leaf& )>& visit ) const {
	if ( nodes.empty() )
		return false;
	static thread_local std::vector<int> stack;
	stack.assign( 1, 0 );
	while ( !stack.empty() ) {
		const int n = stack.back();
		stack.pop_back();
		if ( n < 0 ) {
			if ( -n - 1 < int( leaves.size() ) && visit( leaves[-n - 1] ) )
				return true;
			continue;
		}
		const Node& node = nodes[n];
		float centre = -node.dist, extent = 0;
		for ( int k = 0; k < 3; ++k ) {
			centre += ( mins[k] + maxs[k] ) * 0.5f * node.normal[k];
			extent += ( maxs[k] - mins[k] ) * 0.5f * std::fabs( node.normal[k] );
		}
		if ( centre + extent >= 0 )
			stack.push_back( node.children[0] );
		if ( centre - extent < 0 )
			stack.push_back( node.children[1] );
	}
	return false;
}

// ---- the game's "GAME" search path, soundemittersystem.so, scenefilecache.so

namespace
{
void* gameFactory( const char* name, int* rc ){ // what the game's systems connect to: the editor's file system instance
	const bool fs = g_fs && std::strcmp( name, FILESYSTEM_INTERFACE_VERSION ) == 0;
	if ( rc )
		*rc = fs ? IFACE_OK : IFACE_FAILED;
	return fs ? g_fs : nullptr;
}
template<typename System>
System* gameSystem( const char* library, const char* version ){
	void* lib = g_fs ? openLibrary( g_bin, library ) : nullptr;
	const auto create = lib ? reinterpret_cast<CreateInterfaceFn>( dlsym( lib, "CreateInterface" ) ) : nullptr;
	auto* system = create ? static_cast<System*>( create( version, nullptr ) ) : nullptr;
	if ( !system || !system->Connect( gameFactory ) || system->Init() != INIT_OK ) {
		g_error += std::string( library ) + ": no " + version + "\n";
		return nullptr;
	}
	return system;
}
ISoundEmitterSystemBase* g_sounds = nullptr;
bool g_soundsTried = false;
ISceneFileCache* g_scenes = nullptr;
bool g_scenesTried = false;

ISoundEmitterSystemBase* sounds(){
	if ( !g_soundsTried ) {
		g_soundsTried = true;
		g_sounds = gameSystem<ISoundEmitterSystemBase>( "soundemittersystem.so", SOUNDEMITTERSYSTEM_INTERFACE_VERSION );
		if ( g_sounds && !g_sounds->ModInit() ) {
			g_error += "soundemittersystem.so: scripts/game_sounds_manifest.txt not loaded\n";
			g_sounds = nullptr;
		}
	}
	return g_sounds;
}

ISceneFileCache* scenes(){
	if ( !g_scenesTried && g_fs ) {
		g_scenesTried = true;
		// the cache's Init() ends the process on a scenes.image of another id or version: checked first
		SceneImageHeader_t header{};
		if ( FileHandle_t file = g_fs->Open( "scenes/scenes.image", "rb", "GAME" ) ) {
			const bool read = g_fs->Read( &header, sizeof( header ), file ) == int( sizeof( header ) );
			g_fs->Close( file );
			if ( !read || header.nId != SCENE_IMAGE_ID || header.nVersion != SCENE_IMAGE_VERSION ) {
				g_error += "scenes/scenes.image: not a version " + std::to_string( SCENE_IMAGE_VERSION ) + " scene image\n";
				return nullptr;
			}
		}
		g_scenes = gameSystem<ISceneFileCache>( "scenefilecache.so", SCENE_FILE_CACHE_INTERFACE_VERSION );
	}
	return g_scenes;
}
}

void BmsGame_setGamePaths( const std::vector<std::string>& mounts ){
	if ( !g_fs )
		return;
	g_fs->AsyncSuspend();
	g_fs->RemoveSearchPaths( "GAME" );
	g_compiledBsp.clear(); // mounted again by the next frame
	for ( const std::string& mount : mounts )
		if ( const std::string name = searchPathName( mount ); !name.empty() )
			g_fs->AddSearchPath( name.c_str(), "GAME" );
	g_fs->AsyncResume();
}

bool BmsSounds_list( std::vector<BmsSoundscript>& out ){
	ISoundEmitterSystemBase* system = sounds();
	if ( !system )
		return false;
	for ( int i = system->First(); i != system->InvalidIndex(); i = system->Next( i ) ) {
		BmsSoundscript& script = out.emplace_back();
		script.name = system->GetSoundName( i );
		if ( const CSoundParametersInternal* params = system->InternalGetParametersForSound( i ) ) {
			if ( params->NumSoundNames() > 0 ) {
				CUtlSymbol wave = params->GetSoundNames()[0].symbol;
				script.wave = system->GetWaveName( wave );
			}
			script.soundlevel = params->GetSoundLevel().start;
		}
	}
	return true;
}

void BmsSounds_reload(){
	if ( g_sounds )
		g_sounds->Flush();
}

std::string BmsSounds_wave( const char* name, const char* actorModel ){
	ISoundEmitterSystemBase* system = sounds();
	CSoundParameters params;
	if ( !system || !system->GetParametersForSound( name, params, actorModel && *actorModel ? system->GetActorGender( actorModel ) : GENDER_NONE ) )
		return {};
	return params.soundname;
}

bool BmsScenes_read( const char* path, std::vector<std::byte>& out ){
	ISceneFileCache* cache = scenes();
	const std::size_t size = cache ? cache->GetSceneBufferSize( path ) : 0;
	if ( size == 0 )
		return false;
	out.resize( size );
	return cache->GetSceneData( path, reinterpret_cast<byte*>( out.data() ), size );
}

bool BmsScenes_has( const char* path ){
	ISceneFileCache* cache = scenes();
	return cache && cache->GetSceneBufferSize( path ) > 0;
}

std::string BmsScenes_string( int index ){
	ISceneFileCache* cache = scenes();
	const char* string = cache && index >= 0 && index < 0x8000 ? cache->GetSceneString( short( index ) ) : nullptr;
	return string ? string : "";
}

// ---- the 3D view drawn by the game's renderer: launcher.so's SDL window manager, materialsystem.so, shaderapimetal.so

#include "tier0/icommandline.h"
#include "icvar.h"
#include "tier1/convar.h"
#include "appframework/ilaunchermgr.h"
#include "materialsystem/imaterialsystem.h"
#include "materialsystem/itexture.h"
#include "texture_group_names.h"
#include "materialsystem/imaterial.h"
#include "materialsystem/imesh.h"
#include "materialsystem/materialsystem_config.h"
#include <OpenGL/OpenGL.h>

// the inline mesh builders reach for these (tier2's meshutils, static in the game; tier0's DevMsg, not linked here)
void DevMsg( const tchar*, ... ){
}
void GenerateSequentialIndexBuffer( unsigned short* p, int n, int first ){
	for ( int i = 0; i < n; ++i )
		p[i] = first + i;
}
void GenerateQuadIndexBuffer( unsigned short* p, int n, int first ){
	for ( int i = 0, v = first; i < n; i += 6, v += 4 ) {
		p[i] = v; p[i + 1] = v + 1; p[i + 2] = v + 2; p[i + 3] = v; p[i + 4] = v + 2; p[i + 5] = v + 3;
	}
}
void GeneratePolygonIndexBuffer( unsigned short* p, int n, int first ){
	for ( int i = 0, v = 1; i < n; i += 3, ++v ) {
		p[i] = first; p[i + 1] = first + v; p[i + 2] = first + v + 1;
	}
}
void GenerateLineStripIndexBuffer( unsigned short* p, int n, int first ){
	for ( int i = 0, v = first; i < n; i += 2, ++v ) {
		p[i] = v; p[i + 1] = v + 1;
	}
}
void GenerateLineLoopIndexBuffer( unsigned short* p, int n, int first ){
	if ( n < 2 )
		return;
	p[0] = first + n / 2 - 1; p[1] = first;
	for ( int i = 2, v = first; i < n; i += 2, ++v ) {
		p[i] = v; p[i + 1] = v + 1;
	}
}

namespace
{
// ponytail: one back buffer the size of the biggest display, the view drawn in its corner (no mode change on resize)
int c_backWidth = 0, c_backHeight = 0;
ILauncherMgr* g_launcher = nullptr;
IMaterialSystem* g_materials = nullptr;
std::vector<CreateInterfaceFn> g_renderFactories;
std::vector<IAppSystem*> g_renderSystems; // their QueryInterface too: the material system hands out its shader API's
bool g_renderTried = false;
bool g_renderReady = false;
std::map<std::string, IMaterial*> g_renderMaterials;

void* renderFactory( const char* name, int* rc ){
	void* found = nullptr;
	if ( std::strcmp( name, SDLMGR_INTERFACE_VERSION ) == 0 )
		found = g_launcher;
	else if ( std::strcmp( name, FILESYSTEM_INTERFACE_VERSION ) == 0 )
		found = g_fs;
	for ( IAppSystem* system : g_renderSystems )
		if ( !found )
			found = system->QueryInterface( name );
	for ( CreateInterfaceFn create : g_renderFactories )
		if ( !found )
			found = create( name, nullptr );
	if ( rc )
		*rc = found ? IFACE_OK : IFACE_FAILED;
	return found;
}

bool renderLibrary( const char* name ){
	void* lib = openLibrary( g_bin, name );
	const auto create = lib ? reinterpret_cast<CreateInterfaceFn>( dlsym( lib, "CreateInterface" ) ) : nullptr;
	if ( create )
		g_renderFactories.push_back( create );
	return create != nullptr;
}

bool renderFail( const char* what ){
	g_error += std::string( "game renderer: " ) + what + "\n";
	g_materials = nullptr;
	return false;
}

bool renderInit(){
	if ( g_renderTried )
		return g_materials != nullptr;
	g_renderTried = true;
	if ( !g_fs )
		return renderFail( "no file system" );
	if ( !renderLibrary( "libvstdlib.so" ) || !renderLibrary( "launcher.so" ) || !renderLibrary( "materialsystem.so" ) )
		return renderFail( "libraries not loaded" );

	// the SDL window manager makes a Metal window (libtometal.so) with this on the command line
	void* tier0 = openLibrary( g_bin, "libtier0.so" );
	const auto commandLine = tier0 ? reinterpret_cast<ICommandLine*( * )()>( dlsym( tier0, "CommandLine_Tier0" ) ) : nullptr;
	if ( !commandLine )
		return renderFail( "libtier0.so: no CommandLine_Tier0" );
	const char* line = commandLine()->GetCmdLine();
	commandLine()->CreateCmdLine( ( std::string( line && *line ? line : "mesaradiant" ) + " -macrenderer_metal" ).c_str() );

	auto* cvar = static_cast<ICvar*>( renderFactory( CVAR_INTERFACE_VERSION, nullptr ) );
	if ( !cvar || !cvar->Connect( renderFactory ) || cvar->Init() != INIT_OK )
		return renderFail( "libvstdlib.so: no " CVAR_INTERFACE_VERSION );

	const std::string root = g_bin.substr( 0, g_bin.size() - 4 ); // <engine>/
	g_fs->AddSearchPath( ( root + "platform/platform_misc.vpk" ).c_str(), "PLATFORM" );
	g_fs->AddSearchPath( ( root + "platform" ).c_str(), "PLATFORM" );
	g_fs->AddSearchPath( g_bin.c_str(), "EXECUTABLE_PATH" );

	const auto createLauncher = reinterpret_cast<ILauncherMgr*( * )()>( localSymbol( "launcher.so", "_Z12CreateSDLMgrv" ) );
	g_launcher = createLauncher ? createLauncher() : nullptr;
	if ( !g_launcher || !g_launcher->Connect( renderFactory ) || g_launcher->Init() != INIT_OK )
		return renderFail( "launcher.so: no SDL window manager" );

	g_materials = static_cast<IMaterialSystem*>( renderFactory( MATERIAL_SYSTEM_INTERFACE_VERSION, nullptr ) );
	if ( !g_materials )
		return renderFail( "materialsystem.so: no " MATERIAL_SYSTEM_INTERFACE_VERSION );
	g_materials->SetShaderAPI( ( g_bin + "shaderapimetal.so" ).c_str() );
	g_renderSystems.push_back( g_materials );
	if ( !g_materials->Connect( renderFactory ) )
		return renderFail( "materialsystem.so: not connected" );
	g_materials->SetAdapter( 0, MATERIAL_INIT_ALLOCATE_FULLSCREEN_TEXTURE ); // before Init, else nothing reads back
	g_materials->EnableEditorMaterials(); // as Hammer: editor shaders, white lightmaps
	if ( g_materials->Init() != INIT_OK )
		return renderFail( "materialsystem.so: Init failed" );
	{
		CGDirectDisplayID displays[16];
		uint32_t count = 0;
		CGGetActiveDisplayList( 16, displays, &count );
		for ( uint32_t i = 0; i < count; ++i )
			if ( CGDisplayModeRef mode = CGDisplayCopyDisplayMode( displays[i] ) ) {
				c_backWidth = std::max( c_backWidth, int( CGDisplayModeGetPixelWidth( mode ) ) );
				c_backHeight = std::max( c_backHeight, int( CGDisplayModeGetPixelHeight( mode ) ) );
				CGDisplayModeRelease( mode );
			}
		if ( c_backWidth == 0 ) {
			c_backWidth = 2560;
			c_backHeight = 1600;
		}
	}
	if ( !g_launcher->CreateGameWindow( "MesaRadiant", true, c_backWidth, c_backHeight ) )
		return renderFail( "no window" );
	// the window stays hidden: the frames are read back, never shown (SDL2, as launcher.so links it)
	void* sdl = openLibrary( g_bin, "libSDL2-2.0.0.dylib" );
	if ( const auto hide = sdl ? reinterpret_cast<void ( * )( void* )>( dlsym( sdl, "SDL_HideWindow" ) ) : nullptr )
		hide( g_launcher->GetWindowRef() );
	MaterialSystem_Config_t config = g_materials->GetCurrentConfigForVideoCard();
	config.SetFlag( MATSYS_VIDCFG_FLAGS_WINDOWED, true );
	config.m_VideoMode.m_Width = c_backWidth;
	config.m_VideoMode.m_Height = c_backHeight;
	config.m_VideoMode.m_Format = IMAGE_FORMAT_BGRA8888;
	config.m_VideoMode.m_RefreshRate = 0;
	config.SetFlag( MATSYS_VIDCFG_FLAGS_STENCIL, true );
	config.SetFlag( MATSYS_VIDCFG_FLAGS_DISABLE_BUMPMAP, true );
	config.bEditMode = true;
	g_materials->OverrideConfig( config, false );
	if ( !g_materials->SetMode( g_launcher->GetWindowRef(), config ) )
		return renderFail( "materialsystem.so: SetMode failed" );
	if ( ConVar* queue = cvar->FindVar( "mat_queue_mode" ) )
		queue->SetValue( 0 ); // drawn on this thread
	g_renderReady = true;
	return true;
}

// the game's setup and frames make their own context current: the editor's (and its bound framebuffer) back after
struct KeepContext
{
	CGLContextObj context = CGLGetCurrentContext();
	~KeepContext(){
		CGLSetCurrentContext( context );
	}
};

IMaterial* renderMaterial( const char* name ){
	std::string path = name;
	if ( path.compare( 0, 10, "materials/" ) == 0 )
		path.erase( 0, 10 );
	if ( path.size() > 4 && path.compare( path.size() - 4, 4, ".vmt" ) == 0 )
		path.resize( path.size() - 4 );
	IMaterial*& material = g_renderMaterials[path];
	if ( !material ) {
		material = g_materials->FindMaterial( path.c_str(), TEXTURE_GROUP_WORLD );
		material->IncrementReferenceCount();
	}
	return material;
}
}

bool BmsRender_init(){
	KeepContext keep;
	return renderInit();
}

bool BmsRender_ready(){
	return g_renderReady;
}

namespace
{
std::vector<BmsLightmaps::Cubemap> g_cubemaps;
std::vector<ITexture*> g_cubemapTextures; // g_cubemaps' textures, then the map's cubemapdefault (the last: the fallback)
ITexture* findCubemap( const std::string& name ){
	// the engine's names: the LDR one (the frames draw LDR), else vrad's HDR one
	for ( const std::string& candidate : { name, name + ".hdr" } ) {
		ITexture* texture = g_materials->FindTexture( candidate.c_str(), TEXTURE_GROUP_CUBE_MAP, false );
		if ( texture != nullptr && !texture->IsError() ) {
			texture->IncrementReferenceCount();
			return texture;
		}
	}
	return nullptr;
}
}

int BmsRender_setCompiled( const std::string& bspPath, const std::vector<BmsLightmaps::Cubemap>& cubemaps ){
	if ( !g_renderReady || bspPath == g_compiledBsp )
		return -1;
	for ( ITexture* texture : g_cubemapTextures )
		if ( texture != nullptr )
			texture->DecrementReferenceCount();
	g_cubemapTextures.clear();
	if ( !g_compiledBsp.empty() )
		g_fs->RemoveSearchPath( g_compiledBsp.c_str(), "GAME" );
	g_compiledBsp = bspPath;
	g_cubemaps = cubemaps;
	if ( bspPath.empty() )
		return 0;
	g_fs->AddSearchPath( bspPath.c_str(), "GAME", PATH_ADD_TO_HEAD );
	std::string map = bspPath.substr( bspPath.find_last_of( '/' ) + 1 );
	map.resize( map.size() - 4 );
	for ( const BmsLightmaps::Cubemap& c : cubemaps )
		g_cubemapTextures.push_back( findCubemap( "maps/" + map + "/c" + std::to_string( c.origin[0] ) + "_" + std::to_string( c.origin[1] ) + "_" + std::to_string( c.origin[2] ) ) );
	ITexture* fallback = findCubemap( "maps/" + map + "/cubemapdefault" );
	if ( fallback == nullptr )
		fallback = findCubemap( "engine/defaultcubemap" );
	g_cubemapTextures.push_back( fallback );
	return int( std::count_if( g_cubemapTextures.begin(), g_cubemapTextures.end(), []( ITexture* t ){ return t != nullptr; } ) );
}

bool BmsRender_frame( int& width, int& height, const float modelview[16], const float projection[16], const float clear[3],
                      const std::vector<BmsRenderFace>& faces, std::vector<std::uint8_t>& rgba ){
	if ( !g_renderReady )
		return false;
	KeepContext keep;
	width = std::clamp( width, 1, c_backWidth );
	height = std::clamp( height, 1, c_backHeight );
	rgba.resize( std::size_t( width ) * height * 4 );

	// by material and the cubemap nearest the face's middle (vbsp's choice for env_cubemap materials)
	std::map<std::pair<IMaterial*, ITexture*>, std::vector<const BmsRenderFace*>> byMaterial;
	for ( const BmsRenderFace& face : faces ) {
		if ( face.vertices.size() < 15 )
			continue;
		ITexture* cubemap = g_cubemapTextures.empty() ? nullptr : g_cubemapTextures.back();
		if ( !g_cubemaps.empty() ) {
			float middle[3] = { 0, 0, 0 };
			const std::size_t n = face.vertices.size() / 5;
			for ( std::size_t i = 0; i < n; ++i )
				for ( int k = 0; k < 3; ++k )
					middle[k] += face.vertices[i * 5 + k] / n;
			float best = FLT_MAX;
			for ( std::size_t c = 0; c < g_cubemaps.size(); ++c ) {
				float d = 0;
				for ( int k = 0; k < 3; ++k )
					d += ( middle[k] - g_cubemaps[c].origin[k] ) * ( middle[k] - g_cubemaps[c].origin[k] );
				if ( d < best && g_cubemapTextures[c] != nullptr ) {
					best = d;
					cubemap = g_cubemapTextures[c];
				}
			}
		}
		byMaterial[{ renderMaterial( face.material ), cubemap }].push_back( &face );
	}

	g_materials->BeginFrame( 0.016f );
	{
		CMatRenderContextPtr context( g_materials );
		context->Viewport( 0, 0, width, height );
		context->ClearColor3ub( std::uint8_t( clear[0] * 255 ), std::uint8_t( clear[1] * 255 ), std::uint8_t( clear[2] * 255 ) );
		context->ClearBuffers( true, true );
		VMatrix view, proj; // Source's: row-major, column vectors; OpenGL's arrays are column-major
		for ( int r = 0; r < 4; ++r )
			for ( int c = 0; c < 4; ++c ) {
				view.m[r][c] = modelview[c * 4 + r];
				proj.m[r][c] = projection[c * 4 + r];
			}
		for ( int c = 0; c < 4; ++c ) // OpenGL's depth -1..1 to the shader API's 0..1
			proj.m[2][c] = 0.5f * ( proj.m[2][c] + proj.m[3][c] );
		context->MatrixMode( MATERIAL_PROJECTION );
		context->LoadMatrix( proj );
		context->MatrixMode( MATERIAL_VIEW );
		context->LoadMatrix( view );
		context->MatrixMode( MATERIAL_MODEL );
		context->LoadIdentity();
		context->SetToneMappingScaleLinear( Vector( 1, 1, 1 ) );
		context->BindLightmapPage( MATERIAL_SYSTEM_LIGHTMAP_PAGE_WHITE );

		for ( const auto& [ key, list ] : byMaterial ) {
			const auto [ material, cubemap ] = key;
			context->BindLocalCubemap( cubemap );
			context->Bind( material );
			IMesh* mesh = context->GetDynamicMesh();
			int maxVertices = 0, maxIndices = 0;
			context->GetMaxToRender( mesh, false, &maxVertices, &maxIndices );
			for ( std::size_t first = 0; first < list.size(); ) {
				int vertices = 0, indices = 0;
				std::size_t last = first;
				for ( ; last < list.size(); ++last ) {
					const int n = int( list[last]->vertices.size() / 5 );
					if ( vertices + n > maxVertices || indices + ( n - 2 ) * 3 > maxIndices )
						break;
					vertices += n;
					indices += ( n - 2 ) * 3;
				}
				if ( last == first ) // a face bigger than one draw takes: never written past the mesh
					break;
				CMeshBuilder builder;
				builder.Begin( mesh, MATERIAL_TRIANGLES, vertices, indices );
				int base = 0;
				for ( std::size_t i = first; i < last; ++i ) {
					const BmsRenderFace& face = *list[i];
					const int n = int( face.vertices.size() / 5 );
					for ( int v = 0; v < n; ++v ) {
						const float* p = &face.vertices[v * 5];
						builder.Position3f( p[0], p[1], p[2] );
						builder.Normal3fv( face.normal );
						builder.TexCoord2f( 0, p[3], p[4] );
						builder.TexCoord2f( 1, 0, 0 );
						builder.Color4ub( 255, 255, 255, 255 );
						builder.AdvanceVertex();
					}
					for ( int t = 1; t + 1 < n; ++t ) {
						builder.FastIndex( base );
						builder.FastIndex( base + t );
						builder.FastIndex( base + t + 1 );
					}
					base += n;
				}
				builder.End();
				mesh->Draw();
				first = last;
			}
		}
		context->ReadPixels( 0, 0, width, height, rgba.data(), IMAGE_FORMAT_RGBA8888 );
	}
	g_materials->EndFrame();
	// no SwapBuffers: libtometal's Present pops the autorelease pool it pushed at the last one, which the editor's
	// event loop has drained since (a fatal objc error); the frame is read back, never shown
	return true;
}
