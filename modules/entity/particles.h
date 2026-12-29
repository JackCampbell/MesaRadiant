#pragma once

// Source particle systems (particles/*.pcf), for the editor's preview of info_particle_system and friends

#include "math/vector.h"
#include <functional>
#include <map>
#include <vector>

class Renderer;
class MaterialSurface;

// one particle as drawn
struct ParticleSprite
{
	const char* material;
	Vector3 centre;
	float radius;
	Vector4 colour;
	Vector4 uv;          // u0 v0 u1 v1 of its sprite-sheet frame
	float roll;          // radians, in the sprite's plane
	Vector3 tail;        // render_sprite_trail: from the centre back along its path; zero for a sprite
	int orientation;     // render_animated_sprites' orientation_type: 0 faces the viewer, 1 turns about z only, 2 lies along `normal`
	Vector3 normal;
};
// adds it to the surface drawing its material, facing the viewer as its orientation says
void particle_addSprite( MaterialSurface& surface, const ParticleSprite& sprite, const Vector3& viewer );

// what one system's colliding particles (Collision via traces) hit around its control point: traced on first use, again
// when the point moves or the scene changes; kept by whoever draws the system
struct ParticleCollision
{
	Vector3 origin{ 1e9f, 0, 0 };
	unsigned scene = 0;    // entity_sceneChangeCount() when traced
	float tracedAt = -1e9f;
	std::map<int, std::vector<std::pair<Vector3, Vector3>>> planes; // by collision mode (1, 2): a point on each plane, its normal
	std::vector<float> heights; // modes 0 and 3: the floor's height at size x size points cell apart, from origin - reach in x and y
	int size = 0;
	float cell = 0, reach = 0, wanted = 64; // wanted: how far out particles went, the next field's reach
};

// the particles of the named system (and its children) as they would be `time` seconds after starting, at a control
// point at origin with axes forward, left, up: sprite() for each one alive; false when no .pcf defines that name
// collision: where its particles collide with the world; none collide without one
bool particles_simulate( const char* name, const Vector3& origin, const Vector3 axes[3], float time,
                         const std::function<void( const ParticleSprite& )>& sprite, ParticleCollision* collision = nullptr );
// the names of every particle system, as their .pcf spells them
void particles_forEach( const std::function<void( const char* name )>& visit );
// the named system at the origin, facing +x, for the particle browser's preview
// the preview's shaders go back to the cache: before the shader cache shuts down
void particles_release();
void particles_render( Renderer& renderer, const char* name, const Vector3& viewer, float time, Vector3& mins, Vector3& maxs ); // mins/maxs grow to hold the sprites
