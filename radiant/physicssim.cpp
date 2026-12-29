// Entity > Physics: drop, throw or push the selected props (point entities with a .mdl) and let them settle on the world,
// played back in the views and written as their origin / angles in one undo step.
// A small rigid-body solver after Black Mesa's vphysics settings: gravity 600 in/s², the model's .phy convex hulls, its
// mass, mass centre and inertia, and friction / elasticity from scripts/surfaceproperties (IVP multiplies the two sides').
// A prop_ragdoll (a jointed .phy) is a body per solid, from the pose it shows, held at the joints the .phy names;
// it lies the way it fell as its "angleOverride" (what the game's wc_update_entity writes).
// A joint keeps the .phy's angle limits (xmin..zmax): the child's turn from its bind pose in the parent, as a rotation
// vector in the child bone's axes, clamped per axis.
// ponytail: the limits are on that rotation vector, not IVP's own angle decomposition, and a ragdoll's parts do not
// collide with each other; IVP's ragdoll constraint if poses must match the game exactly.
// ponytail: contacts are points inside convexes (hull points in brushes, displacements and other hulls, and back), so
// edge-against-edge is missed and a thin edge can sink into a face; GJK/EPA between hulls if that matters.

#include "brush.h"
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
V mulT( const M& r, V v ){ return { r.m[0][0] * v.x + r.m[1][0] * v.y + r.m[2][0] * v.z, r.m[0][1] * v.x + r.m[1][1] * v.y + r.m[2][1] * v.z, r.m[0][2] * v.x + r.m[1][2] * v.y + r.m[2][2] * v.z }; }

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

struct Q
{
	double w = 1, x = 0, y = 0, z = 0;
};
M matrixForQ( Q q ){
	return { { { 1 - 2 * ( q.y * q.y + q.z * q.z ), 2 * ( q.x * q.y - q.z * q.w ), 2 * ( q.x * q.z + q.y * q.w ) },
	           { 2 * ( q.x * q.y + q.z * q.w ), 1 - 2 * ( q.x * q.x + q.z * q.z ), 2 * ( q.y * q.z - q.x * q.w ) },
	           { 2 * ( q.x * q.z - q.y * q.w ), 2 * ( q.y * q.z + q.x * q.w ), 1 - 2 * ( q.x * q.x + q.y * q.y ) } } };
}
Q qForMatrix( const M& r ){
	const double t = r.m[0][0] + r.m[1][1] + r.m[2][2];
	Q q;
	if ( t > 0 ) {
		const double s = std::sqrt( t + 1 ) * 2;
		q = { s / 4, ( r.m[2][1] - r.m[1][2] ) / s, ( r.m[0][2] - r.m[2][0] ) / s, ( r.m[1][0] - r.m[0][1] ) / s };
	}
	else if ( r.m[0][0] > r.m[1][1] && r.m[0][0] > r.m[2][2] ) {
		const double s = std::sqrt( 1 + r.m[0][0] - r.m[1][1] - r.m[2][2] ) * 2;
		q = { ( r.m[2][1] - r.m[1][2] ) / s, s / 4, ( r.m[0][1] + r.m[1][0] ) / s, ( r.m[0][2] + r.m[2][0] ) / s };
	}
	else if ( r.m[1][1] > r.m[2][2] ) {
		const double s = std::sqrt( 1 + r.m[1][1] - r.m[0][0] - r.m[2][2] ) * 2;
		q = { ( r.m[0][2] - r.m[2][0] ) / s, ( r.m[0][1] + r.m[1][0] ) / s, s / 4, ( r.m[1][2] + r.m[2][1] ) / s };
	}
	else {
		const double s = std::sqrt( 1 + r.m[2][2] - r.m[0][0] - r.m[1][1] ) * 2;
		q = { ( r.m[1][0] - r.m[0][1] ) / s, ( r.m[0][2] + r.m[2][0] ) / s, ( r.m[1][2] + r.m[2][1] ) / s, s / 4 };
	}
	return q;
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

struct Surface
{
	double friction = 0.8, elasticity = 0.25;
};
const Surface& surfaceProp( std::string name ){
	static std::map<std::string, Surface> props;
	if ( props.empty() ) {
		props["default"];
		const auto manifest = KeyValues_tokenize( VFS_readText( "scripts/surfaceproperties_manifest.txt" ) );
		for ( std::size_t f = 0; f + 1 < manifest.size(); ++f ) {
			if ( !string_equal_nocase( manifest[f].c_str(), "file" ) )
				continue;
			const auto t = KeyValues_tokenize( VFS_readText( manifest[f + 1].c_str() ) );
			for ( std::size_t i = 0; i + 1 < t.size(); ) {
				if ( t[i + 1] != "{" ) {
					++i;
					continue;
				}
				std::string block = lower( t[i] );
				Surface s = props["default"];
				for ( i += 2; i + 1 < t.size() && t[i] != "}"; i += 2 ) {
					if ( string_equal_nocase( t[i].c_str(), "base" ) && props.count( lower( t[i + 1] ) ) )
						s = props[lower( t[i + 1] )];
					else if ( string_equal_nocase( t[i].c_str(), "friction" ) )
						s.friction = std::atof( t[i + 1].c_str() );
					else if ( string_equal_nocase( t[i].c_str(), "elasticity" ) )
						s.elasticity = std::atof( t[i + 1].c_str() );
				}
				++i;
				props[block] = s;
			}
		}
	}
	const auto it = props.find( lower( name ) );
	return it != props.end() ? it->second : props["default"];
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

struct Body
{
	const Shape* shape;
	Entity* entity = nullptr; // null: a static obstacle
	bool lost = false; // fell out of the world: it stays where it was
	int ragdoll = -1, part = -1; // a ragdoll's solid: which ragdoll, which solid
	V x, v, w; // mass centre, velocities
	Q q;
	M r;
	Surface surface;
	std::vector<std::vector<V>> points, previous; // per hull, world
	std::vector<std::vector<Plane>> planes;
	V mins, maxs;
	bool dynamic() const { return entity != nullptr && !lost; }
	V origin() const { return x - mul( r, shape->com ); }
	double invMass() const { return dynamic() ? 1 / shape->mass : 0; }
	V invInertia( V a ) const { // world inverse inertia times a
		if ( !dynamic() )
			return {};
		const V b = mulT( r, a ), i = shape->inertia;
		return mul( r, { i.x > 0 ? b.x / i.x : 0, i.y > 0 ? b.y / i.y : 0, i.z > 0 ? b.z / i.z : 0 } );
	}
	void place(){
		r = matrixForQ( q );
		const V o = origin();
		previous = points;
		points.resize( shape->hulls.size() );
		planes.resize( shape->hulls.size() );
		mins = { 1e30, 1e30, 1e30 };
		maxs = -mins;
		for ( std::size_t h = 0; h < shape->hulls.size(); ++h ) {
			points[h].clear();
			for ( const V& p : shape->hulls[h].points ) {
				points[h].push_back( o + mul( r, p ) );
				mins = vmin( mins, points[h].back() );
				maxs = vmax( maxs, points[h].back() );
			}
			planes[h].clear();
			for ( const Plane& p : shape->hulls[h].planes ) {
				const V n = mul( r, p.n );
				planes[h].push_back( { n, p.d + dot( n, o ) } );
			}
		}
		if ( previous.size() != points.size() )
			previous = points;
	}
};

struct Solid // a world brush
{
	std::vector<Plane> planes;
	std::vector<V> corners;
	V mins, maxs;
};
struct Triangle // a displacement's
{
	V a, b, c, n, mins, maxs;
};

// p inside the convex: the face it went in by (from previous, when given) or the nearest one
bool inside( const std::vector<Plane>& planes, V p, const V* previous, V& normal, double& depth ){
	double nearest = 1e30, entered = 1e30;
	V nearestN, enteredN;
	for ( const Plane& pl : planes ) {
		const double s = pl.d - dot( pl.n, p );
		if ( s <= 0 )
			return false;
		if ( s < nearest )
			nearest = s, nearestN = pl.n;
		if ( previous != nullptr && dot( pl.n, *previous ) - pl.d >= -0.05 && s < entered )
			entered = s, enteredN = pl.n;
	}
	normal = entered < 1e30 ? enteredN : nearestN;
	depth = entered < 1e30 ? entered : nearest;
	return true;
}

struct Contact
{
	int a, b; // b < 0: the world
	V p, n; // n pushes a out
	double depth;
	V ra, rb, t1, t2;
	double kn, kt1, kt2, mu, target, pn = 0, pt1 = 0, pt2 = 0;
};

struct Joint // a ball joint: the child solid's bone origin, held at a point fixed in the parent solid
{
	int parent, child;
	V anchor; // in the parent's bone space
	M bind; // the child's bind rotation in the parent
	double lo[3], hi[3]; // its turn from there, radians about the child's axes
};

V rotationVector( const M& r ){ // axis × angle
	const double c = std::clamp( ( r.m[0][0] + r.m[1][1] + r.m[2][2] - 1 ) / 2, -1.0, 1.0 ), angle = std::acos( c ), s = std::sin( angle );
	const V skew{ r.m[2][1] - r.m[1][2], r.m[0][2] - r.m[2][0], r.m[1][0] - r.m[0][1] };
	if ( s > 1e-4 )
		return skew * ( angle / ( 2 * s ) );
	if ( c > 0 )
		return skew * 0.5;
	V axis{ std::sqrt( std::max( 0.0, ( r.m[0][0] + 1 ) / 2 ) ), std::sqrt( std::max( 0.0, ( r.m[1][1] + 1 ) / 2 ) ), std::sqrt( std::max( 0.0, ( r.m[2][2] + 1 ) / 2 ) ) };
	if ( r.m[0][1] < 0 )
		axis.y = -axis.y;
	if ( r.m[0][2] < 0 )
		axis.z = -axis.z;
	return axis * angle;
}
M transposed( const M& r ){
	M t;
	for ( int i = 0; i < 3; ++i )
		for ( int j = 0; j < 3; ++j )
			t.m[i][j] = r.m[j][i];
	return t;
}
struct Ragdoll
{
	Entity* entity;
	int first, count, root; // its bodies; the root solid's index
};

struct World
{
	std::vector<Body> bodies;
	std::vector<Joint> joints;
	std::vector<Ragdoll> ragdolls;
	std::vector<Solid> solids;
	std::vector<Triangle> triangles;
	std::vector<V> dispPoints;
	Surface surface; // the world's: "default"

	void contacts( std::vector<Contact>& out ) const {
		out.clear();
		for ( std::size_t a = 0; a < bodies.size(); ++a ) {
			const Body& A = bodies[a];
			if ( !A.dynamic() )
				continue;
			auto add = [&]( int b, V p, V n, double depth ){
				out.push_back( { int( a ), b, p, n, depth } );
			};
			V n;
			double depth;
			for ( const Solid& s : solids ) {
				if ( !overlap( A.mins, A.maxs, s.mins, s.maxs, 0.5 ) )
					continue;
				for ( std::size_t h = 0; h < A.points.size(); ++h )
					for ( std::size_t i = 0; i < A.points[h].size(); ++i )
						if ( inside( s.planes, A.points[h][i], &A.previous[h][i], n, depth ) )
							add( -1, A.points[h][i], n, depth );
				for ( const V& c : s.corners )
					if ( overlap( c, c, A.mins, A.maxs ) )
						for ( const auto& hull : A.planes )
							if ( inside( hull, c, nullptr, n, depth ) )
								add( -1, c, -n, depth );
			}
			for ( const Triangle& t : triangles ) {
				if ( !overlap( A.mins, A.maxs, t.mins, t.maxs, 1 ) )
					continue;
				for ( std::size_t h = 0; h < A.points.size(); ++h )
					for ( std::size_t i = 0; i < A.points[h].size(); ++i ) {
						const V p = A.points[h][i];
						const double s = dot( t.n, p - t.a );
						if ( s >= 0 || s < -16 || dot( t.n, A.previous[h][i] - t.a ) < -1 )
							continue;
						const V q = p - t.n * s; // on the plane: inside all three edges
						if ( dot( cross( t.b - t.a, q - t.a ), t.n ) >= 0 && dot( cross( t.c - t.b, q - t.b ), t.n ) >= 0 && dot( cross( t.a - t.c, q - t.c ), t.n ) >= 0 )
							add( -1, p, t.n, -s );
					}
			}
			for ( const V& c : dispPoints )
				if ( overlap( c, c, A.mins, A.maxs ) )
					for ( const auto& hull : A.planes )
						if ( inside( hull, c, nullptr, n, depth ) )
							add( -1, c, -n, depth );
			for ( std::size_t b = 0; b < bodies.size(); ++b ) {
				const Body& B = bodies[b];
				if ( b == a || !overlap( A.mins, A.maxs, B.mins, B.maxs, 0.5 ) || ( A.ragdoll >= 0 && A.ragdoll == B.ragdoll ) )
					continue;
				for ( std::size_t h = 0; h < A.points.size(); ++h )
					for ( std::size_t i = 0; i < A.points[h].size(); ++i )
						for ( const auto& hull : B.planes )
							if ( inside( hull, A.points[h][i], &A.previous[h][i], n, depth ) )
								add( int( b ), A.points[h][i], n, depth );
				if ( !B.dynamic() ) // a moving B adds its own points in A
					for ( const auto& hull : B.points )
						for ( const V& p : hull )
							if ( overlap( p, p, A.mins, A.maxs ) )
								for ( const auto& mine : A.planes )
									if ( inside( mine, p, nullptr, n, depth ) )
										add( int( b ), p, -n, depth );
			}
		}
	}

	V velocityAt( int b, V r ) const {
		return b < 0 ? V{} : bodies[b].v + cross( bodies[b].w, r );
	}
	void impulse( Contact& c, V p ){
		Body& A = bodies[c.a];
		A.v = A.v + p * A.invMass();
		A.w = A.w + A.invInertia( cross( c.ra, p ) );
		if ( c.b >= 0 && bodies[c.b].dynamic() ) {
			Body& B = bodies[c.b];
			B.v = B.v - p * B.invMass();
			B.w = B.w - B.invInertia( cross( c.rb, p ) );
		}
	}
	double effectiveMass( const Contact& c, V d ) const {
		const Body& A = bodies[c.a];
		double k = A.invMass() + dot( d, cross( A.invInertia( cross( c.ra, d ) ), c.ra ) );
		if ( c.b >= 0 ) {
			const Body& B = bodies[c.b];
			k += B.invMass() + dot( d, cross( B.invInertia( cross( c.rb, d ) ), c.rb ) );
		}
		return k > 0 ? 1 / k : 0;
	}

	// one step of dt; returns whether anything still moves
	bool step( double dt, std::vector<Contact>& cs ){
		for ( Body& b : bodies )
			if ( b.dynamic() )
				b.v.z -= 600 * dt; // sv_gravity
		contacts( cs );
		for ( Contact& c : cs ) {
			const Body& A = bodies[c.a];
			c.ra = c.p - A.x;
			c.rb = c.b >= 0 ? c.p - bodies[c.b].x : V{};
			c.t1 = std::fabs( c.n.z ) < 0.9 ? cross( c.n, { 0, 0, 1 } ) : cross( c.n, { 1, 0, 0 } );
			c.t1 = c.t1 * ( 1 / len( c.t1 ) );
			c.t2 = cross( c.n, c.t1 );
			c.kn = effectiveMass( c, c.n );
			c.kt1 = effectiveMass( c, c.t1 );
			c.kt2 = effectiveMass( c, c.t2 );
			const Surface& other = c.b >= 0 ? bodies[c.b].surface : surface;
			c.mu = A.surface.friction * other.friction;
			const double vn = dot( A.v + cross( A.w, c.ra ) - velocityAt( c.b, c.rb ), c.n );
			const double bounce = vn < -40 ? -vn * A.surface.elasticity * other.elasticity : 0;
			c.target = std::max( bounce, std::min( 0.2 / dt * std::max( c.depth - 0.1, 0.0 ), 150.0 ) );
		}
		std::vector<Contact> js; // each joint as three axis constraints (a = the child, b = the parent)
		for ( const Joint& j : joints ) {
			const Body& P = bodies[j.parent], & C = bodies[j.child];
			const V at = P.origin() + mul( P.r, j.anchor ), error = C.origin() - at;
			for ( const V axis : { V{ 1, 0, 0 }, V{ 0, 1, 0 }, V{ 0, 0, 1 } } ) {
				Contact c{ j.child, j.parent, at, axis, 0 };
				c.ra = C.origin() - C.x;
				c.rb = at - P.x;
				c.kn = effectiveMass( c, axis );
				c.target = -0.2 / dt * dot( error, axis );
				js.push_back( c );
			}
		}
		struct Limit
		{
			int a, b; // child, parent
			V axis;
			double k, target, sign, total = 0; // sign: +1 keeps the turn up (a lower limit), -1 down, 0 both (a locked axis)
		};
		std::vector<Limit> limits;
		for ( const Joint& j : joints ) {
			const Body& P = bodies[j.parent], & C = bodies[j.child];
			const V turn = rotationVector( mulM( transposed( j.bind ), mulM( transposed( P.r ), C.r ) ) );
			const double t[3] = { turn.x, turn.y, turn.z };
			for ( int a = 0; a < 3; ++a ) {
				const bool locked = j.hi[a] - j.lo[a] < 1e-3;
				const double over = t[a] - j.hi[a], under = j.lo[a] - t[a];
				if ( !locked && over <= 0 && under <= 0 )
					continue;
				const V axis = mul( C.r, V{ a == 0 ? 1.0 : 0, a == 1 ? 1.0 : 0, a == 2 ? 1.0 : 0 } );
				const double k = dot( axis, C.invInertia( axis ) ) + dot( axis, P.invInertia( axis ) );
				if ( k <= 0 )
					continue;
				const double error = over > 0 ? -over : under > 0 ? under : 0; // what the turn must change by
				limits.push_back( { j.child, j.parent, axis, 1 / k, 0.2 / dt * error, locked ? 0.0 : over > 0 ? -1.0 : 1.0 } );
			}
		}
		for ( int iteration = 0; iteration < ( joints.empty() ? 12 : 20 ); ++iteration ) {
			for ( Contact& c : js ) {
				const Body& A = bodies[c.a];
				const V vr = A.v + cross( A.w, c.ra ) - velocityAt( c.b, c.rb );
				impulse( c, c.n * ( c.kn * ( c.target - dot( vr, c.n ) ) ) );
			}
			for ( Limit& l : limits ) {
				Body& C = bodies[l.a], & P = bodies[l.b];
				double p = l.k * ( l.target - dot( C.w - P.w, l.axis ) );
				if ( l.sign != 0 ) { // one-sided: the total only pushes back into range
					const double total = l.sign > 0 ? std::max( l.total + p, 0.0 ) : std::min( l.total + p, 0.0 );
					p = total - l.total;
					l.total = total;
				}
				C.w = C.w + C.invInertia( l.axis * p );
				P.w = P.w - P.invInertia( l.axis * p );
			}
			for ( Contact& c : cs ) {
				const Body& A = bodies[c.a];
				const V vr = A.v + cross( A.w, c.ra ) - velocityAt( c.b, c.rb );
				const double pn = std::max( c.pn + c.kn * ( c.target - dot( vr, c.n ) ), 0.0 );
				impulse( c, c.n * ( pn - c.pn ) );
				c.pn = pn;
				const V vt = bodies[c.a].v + cross( bodies[c.a].w, c.ra ) - velocityAt( c.b, c.rb );
				const double limit = c.mu * c.pn;
				const double p1 = std::clamp( c.pt1 - c.kt1 * dot( vt, c.t1 ), -limit, limit ), p2 = std::clamp( c.pt2 - c.kt2 * dot( vt, c.t2 ), -limit, limit );
				impulse( c, c.t1 * ( p1 - c.pt1 ) + c.t2 * ( p2 - c.pt2 ) );
				c.pt1 = p1;
				c.pt2 = p2;
			}
		}
		bool moving = false;
		for ( std::size_t i = 0; i < bodies.size(); ++i ) {
			Body& b = bodies[i];
			if ( !b.dynamic() )
				continue;
			const bool touching = std::any_of( cs.begin(), cs.end(), [i]( const Contact& c ){ return c.a == int( i ); } );
			if ( touching )
				b.w = b.w * std::max( 0.0, 1 - 0.5 * dt ); // a little rolling resistance, so it comes to rest
			b.v = b.v * std::max( 0.0, 1 - b.shape->damping * dt );
			b.w = b.w * std::max( 0.0, 1 - b.shape->rotdamping * dt );
			const double speed = len( b.v );
			if ( speed > 8192 )
				b.v = b.v * ( 8192 / speed ); // sv_maxvelocity
			if ( b.ragdoll < 0 )
				moving |= speed > 3 || len( b.w ) > 0.1;
			b.x = b.x + b.v * dt;
			const Q& q = b.q;
			const V& w = b.w;
			b.q = { q.w + 0.5 * dt * ( -w.x * q.x - w.y * q.y - w.z * q.z ), q.x + 0.5 * dt * ( w.x * q.w + w.y * q.z - w.z * q.y ),
			        q.y + 0.5 * dt * ( w.y * q.w + w.z * q.x - w.x * q.z ), q.z + 0.5 * dt * ( w.z * q.w + w.x * q.y - w.y * q.x ) };
			const double n = std::sqrt( b.q.w * b.q.w + b.q.x * b.q.x + b.q.y * b.q.y + b.q.z * b.q.z );
			b.q = { b.q.w / n, b.q.x / n, b.q.y / n, b.q.z / n };
			b.r = matrixForQ( b.q );
		}
		for ( const Ragdoll& r : ragdolls ) { // a ragdoll rests when its mass does: a hand may still tremble
			double mass = 0, v = 0, w = 0;
			for ( int p = r.first; p < r.first + r.count; ++p )
				if ( bodies[p].dynamic() ) {
					mass += bodies[p].shape->mass;
					v += len( bodies[p].v ) * bodies[p].shape->mass;
					w += len( bodies[p].w ) * bodies[p].shape->mass;
				}
			moving |= mass > 0 && ( v / mass > 3 || w / mass > 0.2 );
		}
		for ( int pass = 0; pass < 4; ++pass ) // the joints' drift, shared by mass
			for ( const Joint& j : joints ) {
				Body& P = bodies[j.parent], & C = bodies[j.child];
				const double wp = P.invMass(), wc = C.invMass();
				if ( wp + wc <= 0 )
					continue;
				const V error = C.origin() - ( P.origin() + mul( P.r, j.anchor ) );
				C.x = C.x - error * ( wc / ( wp + wc ) );
				P.x = P.x + error * ( wp / ( wp + wc ) );
			}
		for ( Body& b : bodies )
			if ( b.dynamic() )
				b.place();
		return moving;
	}
};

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

bool Body_forEntity( Entity& e, Body& body ){
	const char* model = e.getKeyValue( "model" );
	if ( !string_equal_suffix_nocase( model, ".mdl" ) )
		return false;
	body.shape = shapeForModel( model );
	if ( body.shape == nullptr )
		return false;
	body.r = matrixForAngles( entityAngles( e ) );
	body.q = qForMatrix( body.r );
	body.x = parseVector( e.getKeyValue( "origin" ) ) + mul( body.r, body.shape->com );
	body.surface = surfaceProp( body.shape->surfaceprop );
	body.place();
	return true;
}

// a jointed model (a .phy with ragdoll constraints): a body per solid, placed by the bones it shows now
bool Ragdoll_forEntity( Entity& e, const scene::Path& path, World& world ){
	const char* model = e.getKeyValue( "model" );
	if ( !string_equal_suffix_nocase( model, ".mdl" ) )
		return false;
	const Phy& phy = phyForModel( model );
	ModelAnimated* animated = phy.joints.empty() || phy.solids.size() < 2 ? nullptr : Physics_modelUnder( path );
	if ( animated == nullptr )
		return false;
	const auto bones = animated->poseBones();
	const auto bind = animated->ragdollBind();
	const M er = matrixForAngles( entityAngles( e ) );
	const V eo = parseVector( e.getKeyValue( "origin" ) );
	const int first = int( world.bodies.size() );
	std::vector<Body> parts;
	for ( std::size_t i = 0; i < phy.solids.size(); ++i ) {
		const auto bone = std::find_if( bones.begin(), bones.end(), [&]( const auto& b ){ return b.first == phy.bones[i]; } );
		if ( bone == bones.end() )
			return false;
		const auto& m = bone->second; // column-major: m[col * 4 + row]
		M br;
		for ( int row = 0; row < 3; ++row )
			for ( int col = 0; col < 3; ++col )
				br.m[row][col] = m[col * 4 + row];
		Body b;
		b.shape = &phy.solids[i];
		b.entity = &e;
		b.ragdoll = int( world.ragdolls.size() );
		b.part = int( i );
		b.r = mulM( er, br );
		b.q = qForMatrix( b.r );
		b.x = eo + mul( er, V{ m[12], m[13], m[14] } ) + mul( b.r, b.shape->com );
		b.surface = surfaceProp( b.shape->surfaceprop );
		b.place();
		parts.push_back( std::move( b ) );
	}
	int root = 0;
	std::vector<bool> child( parts.size() );
	for ( const Phy::Limits& l : phy.joints ) {
		const int p = l.parent, c = l.child;
		if ( p < 0 || c < 0 || std::size_t( p ) >= parts.size() || std::size_t( c ) >= parts.size() || p == c )
			continue;
		child[c] = true;
		Joint j{ first + p, first + c, mulT( parts[p].r, parts[c].origin() - parts[p].origin() ) };
		for ( int row = 0; row < 3; ++row )
			for ( int col = 0; col < 3; ++col )
				j.bind.m[row][col] = std::size_t( c ) < bind.size() ? bind[c][row * 3 + col] : row == col;
		for ( int a = 0; a < 3; ++a ) {
			j.lo[a] = l.lo[a] * c_deg;
			j.hi[a] = l.hi[a] * c_deg;
		}
		world.joints.push_back( j );
	}
	while ( std::size_t( root ) + 1 < child.size() && child[root] )
		++root;
	world.bodies.insert( world.bodies.end(), parts.begin(), parts.end() );
	world.ragdolls.push_back( { &e, first, int( parts.size() ), root } );
	return true;
}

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

enum class Action { Drop, Throw, Push };

void Physics_run( Action action ){
	World world;
	world.surface = surfaceProp( "default" );
	class Selected : public SelectionSystem::Visitor
	{
		World& m_world;
	public:
		Selected( World& world ) : m_world( world ){
		}
		void visit( scene::Instance& instance ) const override {
			Body body;
			if ( Entity* e = Node_getEntity( instance.path().top() ) )
				if ( !e->isContainer() && !Ragdoll_forEntity( *e, instance.path(), m_world ) && Body_forEntity( *e, body ) ) {
					body.entity = e;
					m_world.bodies.push_back( body );
				}
		}
	};
	GlobalSelectionSystem().foreachSelected( Selected( world ) );
	if ( world.bodies.empty() ) {
		globalWarningStream() << "Physics: select props with a model (prop_physics and the like)\n";
		return;
	}
	V lo{ 1e30, 1e30, 1e30 }, hi = -lo;
	for ( const Body& b : world.bodies ) {
		lo = vmin( lo, b.mins );
		hi = vmax( hi, b.maxs );
	}
	lo = lo - V{ 4096, 4096, 4096 };
	hi = hi + V{ 4096, 4096, 4096 };

	Scene_forEachVisibleBrush( GlobalSceneGraph(), [&]( BrushInstance& brush ){
		const Entity* owner = brush.parent() != nullptr ? Node_getEntity( brush.parent()->path().top() ) : nullptr;
		if ( owner == nullptr || !solidBrush( owner->getClassName() ) )
			return;
		Solid solid;
		solid.mins = { 1e30, 1e30, 1e30 };
		solid.maxs = -solid.mins;
		bool skip = false, displacement = false;
		Brush_forEachFace( brush.getBrush(), [&]( Face& face ){
			const Plane3& p = face.getPlane().plane3();
			solid.planes.push_back( { { p.normal().x(), p.normal().y(), p.normal().z() }, p.dist() } );
			for ( const WindingVertex& w : face.getWinding() ) {
				const V c{ w.vertex.x(), w.vertex.y(), w.vertex.z() };
				solid.corners.push_back( c );
				solid.mins = vmin( solid.mins, c );
				solid.maxs = vmax( solid.maxs, c );
			}
			skip |= passable( face.GetShader() );
			const Face::DispMesh* mesh = face.isDisplacement() ? face.displacementMesh() : nullptr;
			if ( mesh == nullptr )
				return;
			displacement = true;
			const V up{ p.normal().x(), p.normal().y(), p.normal().z() };
			auto at = [&]( unsigned i ){ return V{ mesh->points[i].x(), mesh->points[i].y(), mesh->points[i].z() }; };
			for ( std::size_t i = 0; i + 2 < mesh->indices.size(); i += 3 ) {
				Triangle t{ at( mesh->indices[i] ), at( mesh->indices[i + 1] ), at( mesh->indices[i + 2] ) };
				if ( dot( cross( t.b - t.a, t.c - t.a ), up ) < 0 ) // wound about the face's normal, for the edge tests
					std::swap( t.b, t.c );
				t.n = cross( t.b - t.a, t.c - t.a );
				if ( len( t.n ) < 1e-9 )
					continue;
				t.n = t.n * ( 1 / len( t.n ) );
				t.mins = vmin( vmin( t.a, t.b ), t.c );
				t.maxs = vmax( vmax( t.a, t.b ), t.c );
				if ( overlap( t.mins, t.maxs, lo, hi ) )
					world.triangles.push_back( t );
			}
			for ( std::size_t i = 0; i < mesh->points.size(); ++i )
				if ( overlap( at( i ), at( i ), lo, hi ) )
					world.dispPoints.push_back( at( i ) );
		} );
		if ( !skip && !displacement && overlap( solid.mins, solid.maxs, lo, hi ) )
			world.solids.push_back( std::move( solid ) );
	} );
	Scene_forEachEntity( [&]( scene::Instance& instance ){
		Entity* e = Node_getEntity( instance.path().top() );
		if ( e == nullptr || Instance_isSelected( instance ) || !instance.path().top().get().visible()
		  || !string_equal_prefix( e->getClassName(), "prop_" ) || string_equal( e->getKeyValue( "solid" ), "0" )
		  || string_equal( e->getClassName(), "prop_ragdoll" ) ) // ponytail: an unselected ragdoll is no obstacle; its solids as static bodies if props should pile on one
			return;
		Body body;
		if ( Body_forEntity( *e, body ) && overlap( body.mins, body.maxs, lo, hi ) )
			world.bodies.push_back( body );
	} );

	CamWnd* camwnd = g_pParentWnd->GetCamWnd();
	const Vector3 eye = camwnd != nullptr ? Camera_getOrigin( *camwnd ) : Vector3( 0, 0, 0 );
	const Vector3 view = camwnd != nullptr ? Camera_getViewVector( *camwnd ) : Vector3( 1, 0, 0 );
	const V from{ eye.x(), eye.y(), eye.z() }, dir{ -view.x(), -view.y(), -view.z() }; // vpn points back
	if ( action == Action::Throw )
		for ( Body& b : world.bodies )
			if ( b.dynamic() )
				b.v = dir * 600 + V{ 0, 0, 150 };
	if ( action == Action::Push ) { // where the camera looks hits the nearest prop: a blow there
		int hitBody = -1;
		double hitT = 1e30;
		for ( std::size_t i = 0; i < world.bodies.size(); ++i )
			for ( const auto& hull : world.bodies[i].planes ) {
				if ( !world.bodies[i].dynamic() )
					break;
				double enter = 0, exit = 1e30;
				for ( const Plane& p : hull ) {
					const double denom = dot( p.n, dir ), num = p.d - dot( p.n, from );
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
					hitT = enter, hitBody = int( i );
			}
		for ( std::size_t i = 0; i < world.bodies.size(); ++i ) {
			Body& b = world.bodies[i];
			if ( !b.dynamic() || ( hitBody >= 0 && int( i ) != hitBody ) )
				continue;
			const V at = hitBody >= 0 ? from + dir * hitT : b.x, p = dir * ( b.shape->mass * 350 );
			b.v = b.v + p * b.invMass();
			b.w = b.w + b.invInertia( cross( at - b.x, p ) );
		}
	}

	double floor = 1e30; // below the lowest brush a body has left the world
	for ( const Solid& s : world.solids )
		floor = std::min( floor, s.mins.z );
	for ( const Triangle& t : world.triangles )
		floor = std::min( floor, t.mins.z );
	floor = ( floor < 1e30 ? floor : lo.z + 4096 ) - 256;

	// simulate; keep 30 frames a second
	std::vector<std::vector<std::pair<V, V>>> frames;
	std::vector<Contact> contacts;
	const double dt = 1.0 / 120, frame = 1.0 / 30;
	double time = 0, still = 0, nextFrame = 0;
	while ( time < 15 && still < 0.5 ) {
		double fastest = 0;
		for ( const Body& b : world.bodies )
			fastest = std::max( fastest, len( b.v ) );
		const int substeps = std::clamp( int( std::ceil( fastest * dt / 3 ) ), 1, 8 );
		bool moving = false;
		for ( int i = 0; i < substeps; ++i )
			moving |= world.step( dt / substeps, contacts );
		for ( Body& b : world.bodies )
			b.lost |= b.entity != nullptr && b.x.z < floor;
		time += dt;
		still = moving ? 0 : still + dt;
		if ( time >= nextFrame || still >= 0.5 || time >= 15 ) {
			nextFrame += frame;
			frames.emplace_back();
			for ( const Body& b : world.bodies )
				if ( b.entity != nullptr )
					frames.back().emplace_back( b.origin(), anglesForMatrix( b.r ) );
		}
	}

	UndoableCommand undo( action == Action::Drop ? "physicsDrop" : action == Action::Throw ? "physicsThrow" : "physicsPush" );
	QElapsedTimer clock;
	clock.start();
	for ( std::size_t f = 0; f < frames.size(); ++f ) {
		std::size_t i = 0;
		for ( Body& b : world.bodies ) {
			if ( b.entity == nullptr || ( i++, b.lost ) || b.ragdoll >= 0 )
				continue;
			const auto [ o, a ] = frames[f][i - 1];
			char value[96];
			std::snprintf( value, sizeof( value ), "%g %g %g", o.x, o.y, o.z );
			b.entity->setKeyValue( "origin", value );
			std::snprintf( value, sizeof( value ), "%g %g %g", std::fabs( a.x ) < 1e-3 ? 0 : a.x, std::fabs( a.y ) < 1e-3 ? 0 : a.y, std::fabs( a.z ) < 1e-3 ? 0 : a.z );
			b.entity->setKeyValue( "angles", value );
			b.entity->setKeyValue( "angle", "" );
		}
		for ( const Ragdoll& r : world.ragdolls ) { // the root solid's bone at the origin, every solid's angles in "angleOverride"
			if ( std::any_of( world.bodies.begin() + r.first, world.bodies.begin() + r.first + r.count, []( const Body& b ){ return b.lost; } ) )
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
	for ( const Body& b : world.bodies )
		if ( b.entity != nullptr )
			moved.insert( b.entity );
	const std::string report = "Physics: " + std::to_string( moved.size() ) + " props (" + std::to_string( world.ragdolls.size() ) + " ragdolls) against " + std::to_string( world.solids.size() )
	                         + " brushes, " + std::to_string( world.triangles.size() ) + " displacement triangles; " + ( still >= 0.5 ? "settled" : "still moving" )
	                         + " after " + std::to_string( int( time * 100 ) / 100.0 ).substr( 0, 5 ) + " s\n";
	globalOutputStream() << report.c_str();
	for ( const Body& b : world.bodies )
		if ( b.lost )
			globalWarningStream() << "Physics: " << b.entity->getClassName() << " " << b.entity->getKeyValue( "model" ) << " fell out of the world; left where it was\n";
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
