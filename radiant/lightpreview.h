#pragma once

#include "math/vector.h"
#include "math/matrix.h"
#include <vector>

// "Render Light": the map's light, light_spot and light_environment as vrad reads them (camwindow.cpp gathers them,
// renderstate.cpp lights the textured surfaces with them per pixel)
struct PreviewLight
{
	Vector3 origin{ 0, 0, 0 }, direction{ 0, 0, -1 }, colour{ 0, 0, 0 }; // colour linear; direction a spot's aim
	float constant = 1, linear = 0, quadratic = 0, radius = 0;           // 1 / ( c + l d + q d^2 ), none past radius ( 0: no cut )
	float inner = -2, outer = -2, exponent = 0;                          // a spot's cone cosines; -2: a point light
};

struct LightPreview
{
	static constexpr std::size_t max = 32; // the nearest to the camera, as many as the shader takes
	bool on = false;                       // set while the camera draws with Render Light on
	std::size_t budget = max;              // how many of the nearest it lights: fewer while the frames are slow
	std::size_t total = 0;                 // the map's lights, for the FPS line
	std::vector<PreviewLight> lights;
	Vector3 sunDirection{ 0, 0, -1 }, sunColour{ 0, 0, 0 }, ambient{ 0, 0, 0 };
	bool shadows = false;                     // the sun's shadow map is drawn and used
	Matrix4 sunViewProj = g_matrix4_identity; // world -> the shadow map's clip space
	float shadowBias = 0, shadowTexel = 0;    // in the map's 0..1 depth; 1 / its size
	float shadowNormal = 0;                   // units the lookup moves off the surface along its normal
	// Compiled Ambient: vrad's ambient cubes nearest the camera (sides +x -x +y -y +z -z, linear); empty: the ambient above
	static constexpr std::size_t maxAmbient = 16;
	struct Ambient { Vector3 origin; Vector3 cube[6]; };
	std::vector<Ambient> ambientSamples;
};
// the sun's shadow map (renderstate.cpp): the scene is drawn into it between these; begin false: it can't be made
bool LightShadow_begin( int size );
void LightShadow_end();
extern LightPreview g_lightPreview;
