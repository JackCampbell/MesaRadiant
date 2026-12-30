#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <cstdint>

// MesaRadiant: Black Mesa's own libraries (<engine path>/bin/*.so), loaded when first needed.
// Only their interfaces are used (CreateInterface); see bmsgame.cpp.

// loads the libraries once; false (and BmsGame_error) when they could not be loaded
bool BmsGame_load( const char* enginePath );
const char* BmsGame_error();

// a VPK (its *_dir.vpk) mounted in the game's file system (filesystem_stdio.so); -1 when it can't be
int BmsVpk_open( const char* dirVpk );
void BmsGame_suspendAsync( bool suspend );
void BmsVpk_close( int vpk );
bool BmsVpk_contains( int vpk, const char* name );
bool BmsVpk_read( int vpk, const char* name, std::vector<std::byte>& out );
// every file under root ("" = all), as paths relative to the VPK
void BmsVpk_forEach( int vpk, const char* root, const std::function<void( const char* )>& visit );

// Black Mesa's vphysics.so (IVP), the game's own physics: one world at a time. Source units: inches, degrees;
// a 3x4 matrix is row-major (rotation columns forward, left, up, then the origin), as Source's matrix3x4_t.
namespace bmsphys
{
// gravity 600, 15 ms steps; surface properties: the game's scripts/surfaceproperties*.txt (name, text)
bool begin( const std::vector<std::pair<std::string, std::string>>& surfaceFiles );
void end();
// static world: a brush from its outward planes (normal, distance), triangles (a displacement)
void addBrush( const std::vector<std::array<float, 4>>& planes );
void addTriangles( const std::vector<std::array<float, 9>>& triangles );
// a model's .phy file: its first solid at the entity's origin and angles; the object, or -1
int addProp( const std::vector<std::byte>& phy, const float origin[3], const float angles[3], bool dynamic );
// a jointed .phy: each solid at its bone (boneToWorld by solid index), held by the file's ragdoll constraints;
// childInParent[child]: the child solid's bone in its parent's bone space, bind pose. The objects by solid, -1 missing
std::vector<int> addRagdoll( const std::vector<std::byte>& phy, const std::vector<std::array<float, 12>>& boneToWorld,
                             const std::vector<std::array<float, 12>>& childInParent );
void setVelocity( int object, const float velocity[3] );
void applyImpulse( int object, const float impulse[3], const float worldPoint[3] );
float mass( int object );
void wake( int object );
void sleep( int object ); // stopped and asleep (the game's PhysForceRagdollToSleep)
void simulate( float seconds );
void matrix( int object, float out[12] );
}

// the lightmaps vrad baked into a compiled map, read by the game's vrad_dll.so: the world's lit faces (brushes and
// displacements) as triangles, x y z u v per vertex, u v into one atlas of their luxels (rgba, half the light so
// a 2x modulate shows up to twice as bright); false (and BmsGame_error) when the .bsp can not be read
struct BmsLightmaps
{
	int width = 0, height = 0;
	std::vector<std::uint8_t> rgba;
	std::vector<float> vertices;
	int faces = 0;
	bool hdr = false;

	// the rest of what vrad and vvis left in the map, all in world units and linear light (1 = white)
	// litFaces: each lightmapped face's triangles in vertices, and the PVS clusters of the leaves it is in
	struct LitFace { int firstVertex, vertexCount; std::vector<int> clusters; };
	std::vector<LitFace> litFaces;
	// the lights vrad used (instances merged): type 1 point, 2 spot, 3 sun, 5 sky ambient, 0 surface; spot cone as cosines
	struct Light { float origin[3], colour[3], direction[3]; int type; float inner, outer, exponent, radius; };
	std::vector<Light> lights;
	// the leaves' ambient light cubes (what lights models in the game): +x -x +y -y +z -z
	struct AmbientSample { float origin[3]; float cube[6][3]; };
	std::vector<AmbientSample> ambient;
	// vvis: the BSP tree, its leaves' clusters and what each cluster can see
	struct Node { float normal[3], dist; int children[2]; }; // a child < 0: leaf -( child + 1 )
	struct Leaf { int cluster; float mins[3], maxs[3]; std::vector<int> samples; }; // samples: into ambient
	std::vector<Node> nodes;
	std::vector<Leaf> leaves;
	int clusters = 0, rowBytes = 0;
	std::vector<std::uint8_t> pvs; // clusters rows of rowBytes, bit c: cluster c seen
	// func_occluder polygons (x y z per point) and the env_cubemap samples vbsp built
	struct Occluder { float normal[3], dist; std::vector<float> points; };
	std::vector<Occluder> occluders;
	struct Cubemap { int origin[3]; int size; };
	std::vector<Cubemap> cubemaps;

	int leafAt( const float point[3] ) const;
	// the leaves a box reaches, each visited until visit returns true (then true)
	bool forLeaves( const float mins[3], const float maxs[3], const std::function<bool( const Leaf& )>& visit ) const;
	bool sees( int fromCluster, int cluster ) const {
		return fromCluster < 0 || cluster < 0 || pvs.empty() || ( pvs[std::size_t( fromCluster ) * rowBytes + ( cluster >> 3 )] >> ( cluster & 7 ) & 1 );
	}
};
bool BmsGame_loadLightmaps( const char* bspPath, BmsLightmaps& out );

// the editor's mounts (folders, *_dir.vpk), first wins: the game's "GAME" search path, which soundemittersystem.so and
// scenefilecache.so read through. BmsGame_mountGame (plugin.cpp) sets them from the editor's file system, once
void BmsGame_setGamePaths( const std::vector<std::string>& mounts );
bool BmsGame_mountGame();

// soundemittersystem.so: the soundscripts as the game loads them (scripts/game_sounds_manifest.txt); the first wave of
// each as written (channel characters and all); BmsSounds_reload after a soundscript was written
struct BmsSoundscript { std::string name, wave; float soundlevel = 75; };
bool BmsSounds_list( std::vector<BmsSoundscript>& out );
void BmsSounds_reload();
// the wave the game picks for the soundscript, $gender filled in for that actor's model; "" when it has none
std::string BmsSounds_wave( const char* name, const char* actorModel );

// scenefilecache.so: a scene of scenes/scenes.image by its path ("scenes/x.vcd"), as a binary .vcd whose strings are
// indices into the image's string pool
bool BmsScenes_read( const char* path, std::vector<std::byte>& out );
bool BmsScenes_has( const char* path );
std::string BmsScenes_string( int index );

// the 3D view drawn by the game's own renderer: materialsystem.so with shaderapimetal.so (libtometal.so) in a hidden
// SDL window, read back. Faces: their material ("materials/" and ".vmt" may be on it), plane normal, x y z u v per
// winding point (u v as the editor's, 0..1 over the texture). modelview / projection: OpenGL's, column-major.
// BmsRender_init sets it up once (outside a paint: the SDL window's events repaint); false (and BmsGame_error) when it
// can't run. rgba: top row first, width * height clamped to the back buffer (the biggest display): both given back
bool BmsRender_init();
bool BmsRender_ready();
struct BmsRenderFace
{
	const char* material;
	float normal[3];
	std::vector<float> vertices;
};
bool BmsRender_frame( int& width, int& height, const float modelview[16], const float projection[16], const float clear[3],
                      const std::vector<BmsRenderFace>& faces, std::vector<std::uint8_t>& rgba );
// the map's last compile for the frames' env_cubemap reflections: its .bsp mounted (the cubemaps vbsp packed into it) and
// each face given the nearest of its cubemaps; an empty path: none. Gives how many cubemap textures it found (with the
// map's cubemapdefault), -1 when the path is the one already set
int BmsRender_setCompiled( const std::string& bspPath, const std::vector<BmsLightmaps::Cubemap>& cubemaps );
