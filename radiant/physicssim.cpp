// Entity > Physics: drop, throw or push the selected props (point entities with a .mdl) and let them settle on the world,
// played back in the views and written as their origin / angles in one undo step.
// The simulation is Black Mesa's own physics, vphysics.so (IVP) from the game's bin folder (bmsgame.cpp), set up as
// the game does: gravity 600, 15 ms steps, the model's .phy and its key values (mass, damping, surface property),
// scripts/surfaceproperties. A prop_ragdoll (a jointed .phy) is an object per solid, from the pose it shows, held by
// the .phy's ragdoll constraints; it lies the way it fell as its "angleOverride" (what the game's wc_update_entity writes).
// ponytail: world brushes and displacements use the "default" surface property, not their materials' $surfaceprop;
// a .phy's collisionrules block is not read (the parts of one joint do not collide, everything else does).

#include "brush.h"
#include "bmsgame.h"
#include "camwindow.h"
#include "commands.h"
#include "gtkmisc.h"
#include "mainframe.h"
#include "ientity.h"
#include "iscenegraph.h"
#include "iselection.h"
#include "ishaders.h"
#include "iundo.h"
#include "imagelib.h"
#include "imodel.h"
#include "kvtext.h"
#include "scenelib.h"
#include "dialog.h"
#include "gtkutil/widget.h"
#include "string/string.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QMenu>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cctype>
#include <map>
#include <set>

ModelAnimated* Physics_modelUnder( const scene::Path& path ); // choreowindow.cpp

namespace
{
struct V
{
	double x = 0, y = 0, z = 0;
};
V operator+( V a, V b ){ return { a.x + b.x, a.y + b.y, a.z + b.z }; }
V operator-( V a, V b ){ return { a.x - b.x, a.y - b.y, a.z - b.z }; }
V operator-( V a ){ return { -a.x, -a.y, -a.z }; }
V operator*( V a, double s ){ return { a.x * s, a.y * s, a.z * s }; }
double dot( V a, V b ){ return a.x * b.x + a.y * b.y + a.z * b.z; }
V cross( V a, V b ){ return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
double len( V a ){ return std::sqrt( dot( a, a ) ); }
V vmin( V a, V b ){ return { std::min( a.x, b.x ), std::min( a.y, b.y ), std::min( a.z, b.z ) }; }
V vmax( V a, V b ){ return { std::max( a.x, b.x ), std::max( a.y, b.y ), std::max( a.z, b.z ) }; }
bool overlap( V amin, V amax, V bmin, V bmax, double pad = 0 ){
	return amin.x <= bmax.x + pad && bmin.x <= amax.x + pad && amin.y <= bmax.y + pad && bmin.y <= amax.y + pad
	    && amin.z <= bmax.z + pad && bmin.z <= amax.z + pad;
}

struct M // rotation, m[row][col]; its columns are the forward, left and up axes
{
	double m[3][3];
};
V mul( const M& r, V v ){ return { r.m[0][0] * v.x + r.m[0][1] * v.y + r.m[0][2] * v.z, r.m[1][0] * v.x + r.m[1][1] * v.y + r.m[1][2] * v.z, r.m[2][0] * v.x + r.m[2][1] * v.y + r.m[2][2] * v.z }; }
M mulM( const M& a, const M& b ){
	M r;
	for ( int i = 0; i < 3; ++i )
		for ( int j = 0; j < 3; ++j )
			r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
	return r;
}

constexpr double c_deg = 3.14159265358979323846 / 180;
M matrixForAngles( V a ){ // Source's AngleMatrix: pitch yaw roll
	const double sp = std::sin( a.x * c_deg ), cp = std::cos( a.x * c_deg ), sy = std::sin( a.y * c_deg ), cy = std::cos( a.y * c_deg ),
	             sr = std::sin( a.z * c_deg ), cr = std::cos( a.z * c_deg );
	return { { { cp * cy, sp * sr * cy - cr * sy, sp * cr * cy + sr * sy },
	           { cp * sy, sp * sr * sy + cr * cy, sp * cr * sy - sr * cy },
	           { -sp, sr * cp, cr * cp } } };
}
V anglesForMatrix( const M& r ){ // Source's MatrixAngles
	const double xy = std::sqrt( r.m[0][0] * r.m[0][0] + r.m[1][0] * r.m[1][0] );
	if ( xy > 0.001 )
		return { std::atan2( -r.m[2][0], xy ) / c_deg, std::atan2( r.m[1][0], r.m[0][0] ) / c_deg, std::atan2( r.m[2][1], r.m[2][2] ) / c_deg };
	return { std::atan2( -r.m[2][0], xy ) / c_deg, std::atan2( -r.m[0][1], r.m[1][1] ) / c_deg, 0 };
}

struct Plane
{
	V n;
	double d;
};
struct Hull
{
	std::vector<V> points;
	std::vector<Plane> planes; // outward
};
struct Shape
{
	std::vector<Hull> hulls; // model space, inches
	double mass = 50;
	V com, inertia; // mass centre in model space; principal inertia about it (mass·in²)
	std::string surfaceprop = "default";
	double damping = 0, rotdamping = 0, inertiaScale = 1; // per second; the .phy's "inertia" multiplier
};

std::string lower( std::string s ){
	for ( char& c : s )
		c = char( std::tolower( static_cast<unsigned char>( c ) ) );
	return s;
}

std::string readFile( const std::string& path ){
	ArchiveFile* file = GlobalFileSystem().openFile( path.c_str() );
	if ( file == nullptr )
		return {};
	ScopedArchiveBuffer buffer( *file );
	std::string data( reinterpret_cast<const char*>( buffer.buffer ), buffer.length );
	file->release();
	return data;
}
template<typename T>
T rd( const std::string& b, std::size_t at ){
	T v{};
	if ( at + sizeof( T ) <= b.size() )
		std::memcpy( &v, b.data() + at, sizeof( T ) );
	return v;
}
V fromIVP( float x, float y, float z ){ // metres, y down: Source inches, z up
	return { x / 0.0254, z / 0.0254, -y / 0.0254 };
}

// the model's .phy (VPHY compact surfaces: a ledge tree of convex hulls per solid) and its keyvalues: each solid's
// hulls (in its bone's space when the model is jointed), mass, mass centre, inertia and surface; a ragdoll's joints
struct Phy
{
	std::vector<Shape> solids;
	std::vector<V> inertiaPerMass;
	std::vector<std::string> bones; // each solid's bone, lowercase
	struct Limits
	{
		int parent, child;
		double lo[3], hi[3]; // degrees, about the child bone's x, y and z
	};
	std::vector<Limits> joints;
};
const Phy& phyForModel( const std::string& model ){
	static std::map<std::string, Phy> phys;
	if ( const auto it = phys.find( model ); it != phys.end() )
		return it->second;
	Phy& out = phys[model];
	const std::string phy = readFile( model.substr( 0, model.size() - 4 ) + ".phy" );
	const int header = rd<int>( phy, 0 ), solids = rd<int>( phy, 8 );
	std::size_t at = header;
	for ( int i = 0; i < solids && at + 4 <= phy.size(); ++i ) {
		const std::size_t d = at + 4, surface = d + ( phy.compare( d, 4, "VPHY" ) == 0 ? 28 : 0 );
		at = d + rd<int>( phy, at );
		Shape& s = out.solids.emplace_back();
		s.mass = 0;
		s.com = fromIVP( rd<float>( phy, surface ), rd<float>( phy, surface + 4 ), rd<float>( phy, surface + 8 ) );
		const double k = 1 / ( 0.0254 * 0.0254 ); // per unit mass, m²
		out.inertiaPerMass.push_back( { rd<float>( phy, surface + 12 ) * k, rd<float>( phy, surface + 20 ) * k, rd<float>( phy, surface + 16 ) * k } );
		std::vector<std::size_t> nodes{ surface + rd<int>( phy, surface + 32 ) };
		for ( int guard = 0; !nodes.empty() && guard < 65536; ++guard ) {
			const std::size_t node = nodes.back();
			nodes.pop_back();
			if ( const int right = rd<int>( phy, node ); right != 0 ) {
				nodes.push_back( node + 28 );
				nodes.push_back( node + right );
				continue;
			}
			const std::size_t ledge = node + rd<int>( phy, node + 4 ), points = ledge + rd<int>( phy, ledge );
			const int triangles = rd<short>( phy, ledge + 12 );
			Hull hull;
			std::map<int, int> index;
			std::vector<int> corners;
			for ( int t = 0; t < triangles; ++t )
				for ( int e = 0; e < 3; ++e ) {
					const int p = rd<unsigned short>( phy, ledge + 16 + t * 16 + 4 + e * 4 );
					if ( index.emplace( p, int( hull.points.size() ) ).second )
						hull.points.push_back( fromIVP( rd<float>( phy, points + p * 16 ), rd<float>( phy, points + p * 16 + 4 ), rd<float>( phy, points + p * 16 + 8 ) ) );
					corners.push_back( index[p] );
				}
			if ( hull.points.size() < 4 )
				continue;
			V centre;
			for ( const V& p : hull.points )
				centre = centre + p * ( 1.0 / hull.points.size() );
			for ( std::size_t t = 0; t + 2 < corners.size(); t += 3 ) {
				const V a = hull.points[corners[t]];
				V n = cross( hull.points[corners[t + 1]] - a, hull.points[corners[t + 2]] - a );
				if ( len( n ) < 1e-9 )
					continue;
				n = n * ( 1 / len( n ) );
				if ( dot( n, centre - a ) > 0 )
					n = -n;
				hull.planes.push_back( { n, dot( n, a ) } );
			}
			s.hulls.push_back( std::move( hull ) );
		}
	}
	out.bones.resize( out.solids.size() );
	// solid { "index" "name" "mass" "surfaceprop" } and ragdollconstraint { "parent" "child" }
	const auto t = KeyValues_tokenize( phy.substr( std::min<std::size_t>( at, phy.size() ) ) );
	for ( std::size_t i = 0; i + 1 < t.size(); ) {
		if ( t[i + 1] != "{" ) {
			++i;
			continue;
		}
		const std::string block = lower( t[i] );
		std::map<std::string, std::string> kv;
		for ( i += 2; i + 1 < t.size() && t[i] != "}"; i += 2 )
			kv[lower( t[i] )] = t[i + 1];
		++i;
		if ( block == "solid" ) {
			const int index = std::atoi( kv["index"].c_str() );
			if ( index < 0 || std::size_t( index ) >= out.solids.size() )
				continue;
			out.solids[index].mass = std::atof( kv["mass"].c_str() );
			if ( kv.count( "surfaceprop" ) )
				out.solids[index].surfaceprop = kv["surfaceprop"];
			out.solids[index].damping = std::atof( kv["damping"].c_str() );
			out.solids[index].rotdamping = std::atof( kv["rotdamping"].c_str() );
			if ( kv.count( "inertia" ) && std::atof( kv["inertia"].c_str() ) > 0 )
				out.solids[index].inertiaScale = std::atof( kv["inertia"].c_str() );
			out.bones[index] = lower( kv["name"] );
		}
		else if ( block == "ragdollconstraint" && kv.count( "parent" ) && kv.count( "child" ) ) {
			Phy::Limits l{ std::atoi( kv["parent"].c_str() ), std::atoi( kv["child"].c_str() ) };
			for ( int a = 0; a < 3; ++a ) {
				const std::string axis( 1, char( 'x' + a ) );
				l.lo[a] = kv.count( axis + "min" ) ? std::atof( kv[axis + "min"].c_str() ) : -180;
				l.hi[a] = kv.count( axis + "max" ) ? std::atof( kv[axis + "max"].c_str() ) : 180;
			}
			out.joints.push_back( l );
		}
	}
	for ( std::size_t i = 0; i < out.solids.size(); ++i )
		out.solids[i].inertia = out.inertiaPerMass[i] * ( ( out.solids[i].mass > 0 ? out.solids[i].mass : 5 ) * out.solids[i].inertiaScale );
	return out;
}

// the whole model as one body (all its solids in model space); a box of the .mdl's hull when it has no .phy
const Shape* shapeForModel( const std::string& model ){
	static std::map<std::string, Shape> shapes;
	if ( const auto it = shapes.find( model ); it != shapes.end() )
		return it->second.hulls.empty() ? nullptr : &it->second;
	Shape& s = shapes[model];
	const Phy& phy = phyForModel( model );
	double mass = 0;
	for ( const Shape& solid : phy.solids ) {
		s.hulls.insert( s.hulls.end(), solid.hulls.begin(), solid.hulls.end() );
		mass += solid.mass;
		if ( s.surfaceprop == "default" )
			s.surfaceprop = solid.surfaceprop;
	}
	if ( !s.hulls.empty() ) {
		if ( mass > 0 )
			s.mass = mass;
		s.com = phy.solids[0].com;
		s.inertia = phy.inertiaPerMass[0] * s.mass;
	}
	else { // no collision model: the .mdl's hull box
		const std::string mdl = readFile( model );
		if ( mdl.size() < 128 )
			return nullptr;
		const V lo{ rd<float>( mdl, 104 ), rd<float>( mdl, 108 ), rd<float>( mdl, 112 ) }, hi{ rd<float>( mdl, 116 ), rd<float>( mdl, 120 ), rd<float>( mdl, 124 ) };
		if ( !( hi.x > lo.x && hi.y > lo.y && hi.z > lo.z ) )
			return nullptr;
		Hull box;
		for ( int i = 0; i < 8; ++i )
			box.points.push_back( { i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z } );
		box.planes = { { { 1, 0, 0 }, hi.x }, { { -1, 0, 0 }, -lo.x }, { { 0, 1, 0 }, hi.y }, { { 0, -1, 0 }, -lo.y }, { { 0, 0, 1 }, hi.z }, { { 0, 0, -1 }, -lo.z } };
		s.hulls.push_back( box );
		s.com = ( lo + hi ) * 0.5;
		const V e = hi - lo;
		s.inertia = V{ e.y * e.y + e.z * e.z, e.x * e.x + e.z * e.z, e.x * e.x + e.y * e.y } * ( s.mass / 12 );
	}
	return &s;
}

V parseVector( const char* value ){
	V v;
	std::sscanf( value, "%lf %lf %lf", &v.x, &v.y, &v.z );
	return v;
}
V entityAngles( const Entity& e ){
	if ( !string_empty( e.getKeyValue( "angles" ) ) )
		return parseVector( e.getKeyValue( "angles" ) );
	return { 0, std::atof( e.getKeyValue( "angle" ) ), 0 };
}
std::vector<std::byte> phyBytes( const std::string& model ){
	const std::string phy = readFile( model.substr( 0, model.size() - 4 ) + ".phy" );
	const auto* p = reinterpret_cast<const std::byte*>( phy.data() );
	return { p, p + phy.size() };
}
std::array<float, 12> matrix34( const M& r, V o ){
	return { float( r.m[0][0] ), float( r.m[0][1] ), float( r.m[0][2] ), float( o.x ),
	         float( r.m[1][0] ), float( r.m[1][1] ), float( r.m[1][2] ), float( o.y ),
	         float( r.m[2][0] ), float( r.m[2][1] ), float( r.m[2][2] ), float( o.z ) };
}

// a simulated object and what it moves: a prop's entity, or a ragdoll's solid
struct Body
{
	int object;
	Entity* entity;
	const Shape* shape; // the model's hulls, for the camera ray of Push
	int ragdoll = -1, part = -1;
	bool lost = false; // fell out of the world: it stays where it was
	M r;
	V o;
	void read(){
		float m[12];
		bmsphys::matrix( object, m );
		for ( int row = 0; row < 3; ++row )
			for ( int col = 0; col < 3; ++col )
				r.m[row][col] = m[row * 4 + col];
		o = { m[3], m[7], m[11] };
	}
};
struct Ragdoll
{
	Entity* entity;
	int first, count, root; // its bodies
	V last; // the game's CheckSettleStationaryRagdoll: where the root was when it last moved, and when
	double lastChange = 0;
	bool asleep = false;
};

bool solidBrush( const char* classname ){
	return string_equal( classname, "worldspawn" ) || string_equal( classname, "func_detail" );
}
bool passable( const char* shader ){ // tool textures props pass through, and water
	static const char* const tools[] = { "toolstrigger", "toolsplayerclip", "toolsnpcclip", "toolshint", "toolsskip", "toolsareaportal",
	                                     "toolsoccluder", "toolsfog", "toolsblocklos", "toolsblock_los", "toolsblockbullets", "toolsorigin", "toolsinvisibleladder" };
	for ( const char* t : tools )
		if ( std::strstr( shader, t ) != nullptr )
			return true;
	IShader* material = GlobalShaderSystem().getShaderForName( shader );
	const bool water = string_equal( material->getMaterialInfo( "shader" ), "water" );
	material->DecRef();
	return water;
}

std::vector<std::pair<std::string, std::string>> surfaceFiles(){ // as the game's physics.cpp reads them
	std::vector<std::pair<std::string, std::string>> files;
	const auto manifest = KeyValues_tokenize( VFS_readText( "scripts/surfaceproperties_manifest.txt" ) );
	for ( std::size_t f = 0; f + 1 < manifest.size(); ++f )
		if ( string_equal_nocase( manifest[f].c_str(), "file" ) )
			files.emplace_back( manifest[f + 1], VFS_readText( manifest[f + 1].c_str() ) );
	return files;
}

enum class Action { Drop, Throw, Push };

void Physics_run( Action action ){
	struct Selected
	{
		Entity* entity;
		scene::Path path;
	};
	std::vector<Selected> selected;
	class Visitor : public SelectionSystem::Visitor
	{
		std::vector<Selected>& m_selected;
	public:
		Visitor( std::vector<Selected>& selected ) : m_selected( selected ){
		}
		void visit( scene::Instance& instance ) const override {
			if ( Entity* e = Node_getEntity( instance.path().top() ) )
				if ( !e->isContainer() && string_equal_suffix_nocase( e->getKeyValue( "model" ), ".mdl" ) )
					m_selected.push_back( { e, instance.path() } );
		}
	};
	GlobalSelectionSystem().foreachSelected( Visitor( selected ) );
	if ( selected.empty() ) {
		globalWarningStream() << "Physics: select props with a model (prop_physics and the like)\n";
		return;
	}
	if ( !bmsphys::begin( surfaceFiles() ) ) {
		globalErrorStream() << "Physics: Black Mesa's vphysics.so could not be loaded:\n" << BmsGame_error();
		return;
	}

	std::vector<Body> bodies;
	std::vector<Ragdoll> ragdolls;
	V lo{ 1e30, 1e30, 1e30 }, hi = -lo;
	for ( Selected& s : selected ) {
		const std::string model = s.entity->getKeyValue( "model" );
		const Phy& phy = phyForModel( model );
		const M er = matrixForAngles( entityAngles( *s.entity ) );
		const V eo = parseVector( s.entity->getKeyValue( "origin" ) );
		lo = vmin( lo, eo );
		hi = vmax( hi, eo );
		ModelAnimated* animated = phy.joints.empty() || phy.solids.size() < 2 ? nullptr : Physics_modelUnder( s.path );
		if ( animated != nullptr ) { // a ragdoll: each solid at its bone as it is drawn now
			const auto bones = animated->poseBones();
			const auto bind = animated->ragdollBind();
			std::vector<std::array<float, 12>> boneToWorld;
			for ( std::size_t i = 0; i < phy.solids.size(); ++i ) {
				const auto bone = std::find_if( bones.begin(), bones.end(), [&]( const auto& b ){ return b.first == phy.bones[i]; } );
				if ( bone == bones.end() )
					break;
				const auto& m = bone->second; // column-major: m[col * 4 + row]
				M br;
				for ( int row = 0; row < 3; ++row )
					for ( int col = 0; col < 3; ++col )
						br.m[row][col] = m[col * 4 + row];
				boneToWorld.push_back( matrix34( mulM( er, br ), eo + mul( er, V{ m[12], m[13], m[14] } ) ) );
			}
			if ( boneToWorld.size() == phy.solids.size() ) {
				const std::vector<int> objects = bmsphys::addRagdoll( phyBytes( model ), boneToWorld, bind );
				if ( !objects.empty() && std::find( objects.begin(), objects.end(), -1 ) == objects.end() ) {
					std::vector<bool> child( objects.size() );
					for ( const Phy::Limits& l : phy.joints )
						if ( l.child >= 0 && std::size_t( l.child ) < child.size() )
							child[l.child] = true;
					const int root = int( std::find( child.begin(), child.end(), false ) - child.begin() );
					ragdolls.push_back( { s.entity, int( bodies.size() ), int( objects.size() ), root < int( objects.size() ) ? root : 0 } );
					for ( std::size_t i = 0; i < objects.size(); ++i )
						bodies.push_back( { objects[i], s.entity, &phy.solids[i], int( ragdolls.size() - 1 ), int( i ) } );
					continue;
				}
			}
		}
		const float origin[3] = { float( eo.x ), float( eo.y ), float( eo.z ) };
		const V a = entityAngles( *s.entity );
		const float angles[3] = { float( a.x ), float( a.y ), float( a.z ) };
		const int object = bmsphys::addProp( phyBytes( model ), origin, angles, true );
		if ( object >= 0 )
			bodies.push_back( { object, s.entity, shapeForModel( model ) } );
		else
			globalWarningStream() << "Physics: " << model.c_str() << " has no collision model (.phy)\n";
	}
	if ( bodies.empty() ) {
		bmsphys::end();
		return;
	}
	lo = lo - V{ 4096, 4096, 4096 };
	hi = hi + V{ 4096, 4096, 4096 };

	// the world around them: solid brushes, displacements, the other props
	int brushes = 0, triangles = 0, props = 0;
	double floor = 1e30; // below the lowest brush a prop has left the world
	std::vector<std::array<float, 9>> soup;
	Scene_forEachVisibleBrush( GlobalSceneGraph(), [&]( BrushInstance& brush ){
		const Entity* owner = brush.parent() != nullptr ? Node_getEntity( brush.parent()->path().top() ) : nullptr;
		if ( owner == nullptr || !solidBrush( owner->getClassName() ) )
			return;
		std::vector<std::array<float, 4>> planes;
		V mins{ 1e30, 1e30, 1e30 }, maxs = -mins;
		bool skip = false, displacement = false;
		Brush_forEachFace( brush.getBrush(), [&]( Face& face ){
			const Plane3& p = face.getPlane().plane3();
			planes.push_back( { float( p.normal().x() ), float( p.normal().y() ), float( p.normal().z() ), float( p.dist() ) } );
			for ( const WindingVertex& w : face.getWinding() ) {
				mins = vmin( mins, V{ w.vertex.x(), w.vertex.y(), w.vertex.z() } );
				maxs = vmax( maxs, V{ w.vertex.x(), w.vertex.y(), w.vertex.z() } );
			}
			skip |= passable( face.GetShader() );
			const Face::DispMesh* mesh = face.isDisplacement() ? face.displacementMesh() : nullptr;
			if ( mesh == nullptr )
				return;
			displacement = true;
			for ( std::size_t i = 0; i + 2 < mesh->indices.size(); i += 3 ) {
				std::array<float, 9> t;
				V tmin{ 1e30, 1e30, 1e30 }, tmax = -tmin;
				for ( int c = 0; c < 3; ++c ) {
					const Vector3& v = mesh->points[mesh->indices[i + c]];
					t[c * 3] = v.x(), t[c * 3 + 1] = v.y(), t[c * 3 + 2] = v.z();
					tmin = vmin( tmin, V{ v.x(), v.y(), v.z() } );
					tmax = vmax( tmax, V{ v.x(), v.y(), v.z() } );
				}
				if ( overlap( tmin, tmax, lo, hi ) ) {
					soup.push_back( t );
					floor = std::min( floor, tmin.z );
				}
			}
		} );
		if ( !skip && !displacement && overlap( mins, maxs, lo, hi ) ) {
			bmsphys::addBrush( planes );
			floor = std::min( floor, mins.z );
			++brushes;
		}
	} );
	bmsphys::addTriangles( soup );
	triangles = int( soup.size() );
	Scene_forEachEntity( [&]( scene::Instance& instance ){
		Entity* e = Node_getEntity( instance.path().top() );
		if ( e == nullptr || Instance_isSelected( instance ) || !instance.path().top().get().visible()
		  || !string_equal_prefix( e->getClassName(), "prop_" ) || string_equal( e->getKeyValue( "solid" ), "0" )
		  || string_equal( e->getClassName(), "prop_ragdoll" ) || !string_equal_suffix_nocase( e->getKeyValue( "model" ), ".mdl" ) )
			return; // ponytail: an unselected ragdoll is no obstacle; its solids as static objects if props should pile on one
		const V o = parseVector( e->getKeyValue( "origin" ) );
		if ( !overlap( o, o, lo, hi ) )
			return;
		const V a = entityAngles( *e );
		const float origin[3] = { float( o.x ), float( o.y ), float( o.z ) }, angles[3] = { float( a.x ), float( a.y ), float( a.z ) };
		props += bmsphys::addProp( phyBytes( e->getKeyValue( "model" ) ), origin, angles, false ) >= 0;
	} );
	floor = ( floor < 1e30 ? floor : lo.z + 4096 ) - 256;
	for ( Body& b : bodies )
		b.read();
	for ( Ragdoll& r : ragdolls )
		r.last = bodies[r.first + r.root].o;

	CamWnd* camwnd = g_pParentWnd->GetCamWnd();
	const Vector3 eye = camwnd != nullptr ? Camera_getOrigin( *camwnd ) : Vector3( 0, 0, 0 );
	const Vector3 view = camwnd != nullptr ? Camera_getViewVector( *camwnd ) : Vector3( 1, 0, 0 );
	const V from{ eye.x(), eye.y(), eye.z() }, dir{ -view.x(), -view.y(), -view.z() }; // vpn points back
	if ( action == Action::Throw )
		for ( Body& b : bodies ) {
			const V v = dir * 600 + V{ 0, 0, 150 };
			const float velocity[3] = { float( v.x ), float( v.y ), float( v.z ) };
			bmsphys::setVelocity( b.object, velocity );
		}
	if ( action == Action::Push ) { // where the camera looks hits the nearest prop: a blow there
		int hit = -1;
		double hitT = 1e30;
		for ( std::size_t i = 0; i < bodies.size(); ++i ) {
			const Body& b = bodies[i];
			for ( const Hull& hull : b.shape->hulls ) {
				double enter = 0, exit = 1e30;
				for ( const Plane& local : hull.planes ) {
					const V n = mul( b.r, local.n );
					const double d = local.d + dot( n, b.o );
					const double denom = dot( n, dir ), num = d - dot( n, from );
					if ( denom == 0 ) {
						if ( num < 0 )
							exit = -1;
					}
					else if ( denom < 0 )
						enter = std::max( enter, num / denom );
					else
						exit = std::min( exit, num / denom );
				}
				if ( enter <= exit && enter < hitT )
					hitT = enter, hit = int( i );
			}
		}
		for ( std::size_t i = 0; i < bodies.size(); ++i ) {
			if ( hit >= 0 && int( i ) != hit )
				continue;
			const V at = hit >= 0 ? from + dir * hitT : bodies[i].o, p = dir * ( bmsphys::mass( bodies[i].object ) * 350 );
			const float impulse[3] = { float( p.x ), float( p.y ), float( p.z ) }, point[3] = { float( at.x ), float( at.y ), float( at.z ) };
			bmsphys::applyImpulse( bodies[i].object, impulse, point );
		}
	}

	// simulate in the game's 15 ms steps; keep 30 frames a second
	std::vector<std::vector<std::pair<V, V>>> frames;
	const double dt = 0.015, frame = 1.0 / 30;
	double time = 0, still = 0, nextFrame = 0;
	while ( time < 15 && still < 0.5 ) {
		if ( time < 1.5 ) // a ragdoll made at rest (standing) sleeps at once: the game's are made moving, from an animation
			for ( const Body& b : bodies )
				if ( b.ragdoll >= 0 && !ragdolls[b.ragdoll].asleep )
					bmsphys::wake( b.object );
		bmsphys::simulate( float( dt ) );
		time += dt;
		bool moving = false;
		for ( Body& b : bodies ) { // a prop is still when it no longer moves
			const V o = b.o;
			const M r = b.r;
			b.read();
			b.lost |= b.o.z < floor;
			double turn = 0;
			for ( int i = 0; i < 3; ++i )
				for ( int j = 0; j < 3; ++j )
					turn = std::max( turn, std::fabs( b.r.m[i][j] - r.m[i][j] ) );
			moving |= b.ragdoll < 0 && !b.lost && ( len( b.o - o ) > 0.01 || turn > 2e-4 ); // under 0.7 in/s and 0.8°/s
		}
		// a ragdoll's joints keep it trembling: the game puts it to sleep once its root has stayed within 1..10 units for 5 s
		for ( Ragdoll& r : ragdolls ) {
			if ( r.asleep )
				continue;
			const V root = bodies[r.first + r.root].o, delta = root - r.last;
			const double tolerance = std::clamp( time, 1.0, 10.0 );
			if ( std::fabs( delta.x ) > tolerance || std::fabs( delta.y ) > tolerance || std::fabs( delta.z ) > tolerance )
				r.last = root, r.lastChange = time;
			else if ( time - r.lastChange >= 5 ) {
				r.asleep = true;
				for ( int p = 0; p < r.count; ++p )
					bmsphys::sleep( bodies[r.first + p].object );
			}
			moving |= !r.asleep && !bodies[r.first + r.root].lost;
		}
		still = moving ? 0 : still + dt;
		if ( time >= nextFrame || still >= 0.5 || time >= 15 ) {
			nextFrame += frame;
			frames.emplace_back();
			for ( const Body& b : bodies )
				frames.back().emplace_back( b.o, anglesForMatrix( b.r ) );
		}
	}

	UndoableCommand undo( action == Action::Drop ? "physicsDrop" : action == Action::Throw ? "physicsThrow" : "physicsPush" );
	QElapsedTimer clock;
	clock.start();
	const auto clean = []( double a ){ return std::fabs( a ) < 1e-3 ? 0 : a; };
	for ( std::size_t f = 0; f < frames.size(); ++f ) {
		for ( std::size_t i = 0; i < bodies.size(); ++i ) {
			const Body& b = bodies[i];
			if ( b.lost || b.ragdoll >= 0 )
				continue;
			const auto [ o, a ] = frames[f][i];
			char value[96];
			std::snprintf( value, sizeof( value ), "%g %g %g", o.x, o.y, o.z );
			b.entity->setKeyValue( "origin", value );
			std::snprintf( value, sizeof( value ), "%g %g %g", clean( a.x ), clean( a.y ), clean( a.z ) );
			b.entity->setKeyValue( "angles", value );
			b.entity->setKeyValue( "angle", "" );
		}
		for ( const Ragdoll& r : ragdolls ) { // the root solid's bone at the origin, every solid's angles in "angleOverride"
			if ( std::any_of( bodies.begin() + r.first, bodies.begin() + r.first + r.count, []( const Body& b ){ return b.lost; } ) )
				continue;
			std::string override;
			for ( int p = 0; p < r.count; ++p ) {
				const V a = frames[f][r.first + p].second;
				char part[96];
				std::snprintf( part, sizeof( part ), "%s%d,%.2f %.2f %.2f", p == 0 ? "" : ",", p, a.x, a.y, a.z );
				override += part;
			}
			const V o = frames[f][r.first + r.root].first;
			char value[96];
			std::snprintf( value, sizeof( value ), "%g %g %g", o.x, o.y, o.z );
			r.entity->setKeyValue( "origin", value );
			r.entity->setKeyValue( "angleOverride", override.c_str() );
		}
		SceneChangeNotify();
		// ponytail: the playback holds the editor (input waits) for up to 15 s; a timer if it should be cancellable
		while ( clock.elapsed() < qint64( f * frame * 1000 ) )
			QCoreApplication::processEvents( QEventLoop::ExcludeUserInputEvents, 5 );
		QCoreApplication::processEvents( QEventLoop::ExcludeUserInputEvents );
	}
	std::set<Entity*> moved;
	for ( const Body& b : bodies )
		moved.insert( b.entity );
	char report[256];
	std::snprintf( report, sizeof( report ), "Physics (vphysics.so): %zu props (%zu ragdolls) against %d brushes, %d displacement triangles, %d props; %s after %.2f s\n",
	               moved.size(), ragdolls.size(), brushes, triangles, props, still >= 0.5 ? "settled" : "still moving", time );
	globalOutputStream() << report;
	std::set<Entity*> lost;
	for ( const Body& b : bodies )
		if ( b.lost && lost.insert( b.entity ).second )
			globalWarningStream() << "Physics: " << b.entity->getClassName() << " " << b.entity->getKeyValue( "model" ) << " fell out of the world; left where it was\n";
	bmsphys::end();
}
}

// Show Collision: the selected entities' models with their .phy hulls (what Physics collides with), orange
bool g_showCollision = false;
ToggleItem g_showCollision_item{ BoolExportCaller( g_showCollision ) };
void Physics_selectionChanged( scene::Instance& instance, bool selected ){
	if ( ( g_showCollision || !selected ) && Node_getEntity( instance.path().top() ) != nullptr )
		if ( ModelAnimated* model = Physics_modelUnder( instance.path() ) )
			model->setPreviewHelpers( -1, g_showCollision && selected );
}
void Physics_toggleCollision(){
	g_showCollision = !g_showCollision;
	g_showCollision_item.update();
	class Selected : public SelectionSystem::Visitor
	{
	public:
		void visit( scene::Instance& instance ) const override {
			Physics_selectionChanged( instance, true );
		}
	};
	GlobalSelectionSystem().foreachSelected( Selected() ); // on or off by the flag
	SceneChangeNotify();
}

void Physics_registerCommands(){
	GlobalToggles_insert( "PhysicsShowCollision", makeCallbackF( Physics_toggleCollision ), ToggleItem::AddCallbackCaller( g_showCollision_item ) );
	GlobalCommands_insert( "PhysicsDrop", makeCallbackF( +[](){ Physics_run( Action::Drop ); } ) );
	GlobalCommands_insert( "PhysicsThrow", makeCallbackF( +[](){ Physics_run( Action::Throw ); } ) );
	GlobalCommands_insert( "PhysicsPush", makeCallbackF( +[](){ Physics_run( Action::Push ); } ) );
}

void Physics_constructMenu( QMenu* menu ){
	QMenu* physics = menu->addMenu( "Physics" );
	create_menu_item_with_mnemonic( physics, "&Drop (fall and settle)", "PhysicsDrop" );
	create_menu_item_with_mnemonic( physics, "&Throw (where the camera looks)", "PhysicsThrow" );
	create_menu_item_with_mnemonic( physics, "&Push (a blow where the camera looks)", "PhysicsPush" );
	physics->addSeparator();
	create_check_menu_item_with_mnemonic( physics, "Show &Collision (the selected models')", "PhysicsShowCollision" );
}
