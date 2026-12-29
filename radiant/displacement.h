#pragma once

#include "math/vector.h"
#include <string>
#include <vector>

class Face;
class View;

// a VMF side's dispinfo, for the face where it is now (Face::m_extra keeps it for the plane as read, "plane")
struct DispInfo
{
	int power = 3;
	Vector3 start;
	int flags = 0; // 2 no physics, 4 no hull, 8 no ray collision
	float elevation = 0;
	int subdiv = 0;
	std::vector<Vector3> normals, offsets, offsetNormals;
	std::vector<float> distances, alphas;
	std::vector<int> triangleTags;
	std::string allowedVerts = "-1 -1 -1 -1 -1 -1 -1 -1 -1 -1";
	bool multiblend = false; // Lightmapped_4WayBlend data: x is 1, y z w lay textures 2 3 4 over it
	std::vector<Vector4> blend, alphaBlend;
	std::vector<Vector3> blendColours[4];
	std::string unknown; // other dispinfo children, as KeyValues text

	int size() const {
		return ( 1 << power ) + 1;
	}
	int count() const {
		return size() * size();
	}
};

// extra: Face::m_extra; now: the face's plane points. rest gets the side's other keys (smoothing_groups...)
bool Disp_read( const char* extra, const DoubleVector3* now, DispInfo& disp, std::string* rest = nullptr );
std::string Disp_text( const DispInfo& disp, const DoubleVector3* now, const std::string& rest );
// the 4 corners clockwise seen from the front (Source's winding) from the one at start; index: of each in winding
bool Disp_corners( const DoubleVector3* winding, std::size_t count, const Vector3& normal, const Vector3& start, Vector3 corners[4], int index[4] );
// vertex k (row i, column j: k = i * size + j) of the flat face, and displaced
Vector3 Disp_base( const Vector3 corners[4], int size, int k );
Vector3 Disp_vertex( const DispInfo& disp, const Vector3& base, const Vector3& normal, int k );
// sets vertex k's normal and distance so it is at point
void Disp_setVertex( DispInfo& disp, int k, const Vector3& base, const Vector3& normal, const Vector3& point );
// triangle k / 2 of quad (row i, column j): Source's diagonals alternate
void Disp_triangles( int size, std::vector<unsigned int>& indices );
// walkable (1) and buildable (8) triangle tags from the slopes, as Hammer writes them
void Disp_updateTags( DispInfo& disp, const std::vector<Vector3>& points, const Vector3& up );
// those tags again on every displacement whose surface changed since (moved, rotated, mirrored), as Hammer's
// CMapDisp::Create does; before a save
void Disp_refreshTags();

// tools, for the Brush > Displacement window
void Displacement_registerCommands();
void Displacement_constructMenu( class QMenu* menu );

// world-space ray through pixel (x, y) of the 3D view
bool Camera_ray( const View& view, int width, int height, float x, float y, Vector3& origin, Vector3& dir );

// painting in the 3D view while a paint mode of the Displacement window is on
bool DispPaint_active();
bool DispPaint_painting();
void DispPaint_begin( const View& view, int width, int height, float x, float y, bool primary );
void DispPaint_drag( const View& view, int width, int height, float x, float y );
void DispPaint_end();
