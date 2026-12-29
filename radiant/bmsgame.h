#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

// MesaRadiant: Black Mesa's own libraries (<engine path>/bin/*.so), loaded when first needed.
// Only their interfaces are used (CreateInterface); see bmsgame.cpp.

// loads the libraries once; false (and BmsGame_error) when they could not be loaded
bool BmsGame_load( const char* enginePath );
const char* BmsGame_error();

// a VPK (its *_dir.vpk) mounted in the game's file system (filesystem_stdio.so); -1 when it can't be
int BmsVpk_open( const char* dirVpk );
void BmsVpk_close( int vpk );
bool BmsVpk_contains( int vpk, const char* name );
bool BmsVpk_read( int vpk, const char* name, std::vector<std::byte>& out );
// every file under root ("" = all), as paths relative to the VPK
void BmsVpk_forEach( int vpk, const char* root, const std::function<void( const char* )>& visit );

// a Valve "LZMA" block (scenes.image entries), with the game's liblzma.5.dylib
bool BmsLzma_decompress( const std::byte* data, std::size_t size, std::vector<std::byte>& out );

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
