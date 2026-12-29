/*
   Copyright (C) 2001-2006, William Joseph.
   All Rights Reserved.

   This file is part of GtkRadiant.

   GtkRadiant is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2 of the License, or
   (at your option) any later version.

   GtkRadiant is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with GtkRadiant; if not, write to the Free Software
   Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 */

#pragma once

#include "generic/constant.h"
#include "generic/callback.h"
#include "generic/vector.h"
#include "itexdef.h"
#include "math/vector.h"
#include <vector>

// carries points and vectors from a face's plane points as they were to where they are now: VMF dispinfo is written
// for the plane as read (startposition, normals, offsets), the face may have moved, turned or been mirrored since
class PlanePointsMap
{
	Vector3 m_was, m_now, m_e[3], m_n[3];
	double m_det;
	static void frame( const Vector3 p[3], Vector3 e[3] ){
		e[0] = p[1] - p[0];
		e[1] = p[2] - p[0];
		e[2] = vector3_cross( e[0], e[1] );
	}
public:
	PlanePointsMap( const Vector3 was[3], const Vector3 now[3] ) : m_was( was[0] ), m_now( now[0] ){
		frame( was, m_e );
		frame( now, m_n );
		m_det = vector3_dot( m_e[0], vector3_cross( m_e[1], m_e[2] ) );
	}
	bool valid() const {
		return m_det != 0;
	}
	Vector3 vector( const Vector3& v ) const {
		return m_n[0] * float( vector3_dot( v, vector3_cross( m_e[1], m_e[2] ) ) / m_det )
		     + m_n[1] * float( vector3_dot( v, vector3_cross( m_e[2], m_e[0] ) ) / m_det )
		     + m_n[2] * float( vector3_dot( v, vector3_cross( m_e[0], m_e[1] ) ) / m_det );
	}
	Vector3 point( const Vector3& p ) const {
		return m_now + vector( p - m_was );
	}
	bool turns() const { // the vectors change, not just the points' place
		return vector3_length( vector( Vector3( 1, 0, 0 ) ) - Vector3( 1, 0, 0 ) ) > 1e-4f
		    || vector3_length( vector( Vector3( 0, 1, 0 ) ) - Vector3( 0, 1, 0 ) ) > 1e-4f
		    || vector3_length( vector( Vector3( 0, 0, 1 ) ) - Vector3( 0, 0, 1 ) ) > 1e-4f;
	}
};

enum EBrushType
{
	eBrushTypeQuake,
	eBrushTypeQuake2,
	eBrushTypeQuake2BP,
	eBrushTypeQuake2Valve220,
	eBrushTypeQuake3,
	eBrushTypeQuake3BP,
	eBrushTypeQuake3Valve220,
	eBrushTypeDoom3,
	eBrushTypeQuake4,
	eBrushTypeValve220,
	eBrushTypeValveSource,
};


namespace scene
{
class Node;
}

#if 0
class IBrushFace
{
public:
	virtual const char* GetShader() const = 0;
	virtual void SetShader( const char* name ) = 0;
	virtual const TextureProjection& GetTexdef() const = 0;
	virtual void GetTexdef( TextureProjection& projection ) const = 0;
	virtual void SetTexdef( const TextureProjection& projection ) = 0;
	virtual void GetFlags( ContentsFlagsValue& flags ) const = 0;
	virtual void SetFlags( const ContentsFlagsValue& flags ) = 0;
	virtual void ShiftTexdef( float s, float t ) = 0;
	virtual void ScaleTexdef( float s, float t ) = 0;
	virtual void RotateTexdef( float angle ) = 0;
	virtual void FitTexture( float s_repeat, float t_repeat ) = 0;
	virtual bool isDetail() const = 0;
	virtual void setDetail( bool detail ) = 0;
};

class IBrush
{
public:
	STRING_CONSTANT( Name, "IBrush" );
	virtual void reserve( std::size_t count ) = 0;
	virtual void clear() = 0;
	virtual void copy( const IBrush& other ) = 0;
	virtual IBrushFace* addPlane( const Vector3& p0, const Vector3& p1, const Vector3& p2, const char* shader, const TextureProjection& projection ) = 0;
	virtual const AABB& localAABB() const = 0;
	virtual void removeEmptyFaces() = 0;
};

class IBrushFaceInstance
{
public:
	virtual IBrushFace& getFace() = 0;
	virtual const IBrushFace& getFace() const = 0;
	virtual bool isSelected() const = 0;
	virtual void setSelected( SelectionSystem::EComponentMode mode, bool select ) const = 0;
};

class IBrushInstance
{
public:
	STRING_CONSTANT( Name, "IBrushInstance" );
	virtual void forEachFaceInstance( const BrushInstanceVisitor& visitor ) = 0;
};
#endif

class _QERFaceData
{
public:
	_QERFaceData() : m_shader( "" ), contents( 0 ), flags( 0 ), value( 0 ){
	}
	DoubleVector3 m_p0;
	DoubleVector3 m_p1;
	DoubleVector3 m_p2;
	texdef_t m_texdef;
	const char* m_shader;
	int contents;
	int flags;
	int value;
	int id = 0;               // face id the map file gave it (VMF side id), 0 if none
	bool contributes = true;  // false for faces outside the brush volume, which map exporters skip
	const char* extra = "";   // map format data kept for the face as read (VMF: dispinfo, smoothing_groups...)
};

typedef Callback<void(const _QERFaceData&)> BrushFaceDataCallback;

class BrushCreator
{
public:
	INTEGER_CONSTANT( Version, 1 );
	STRING_CONSTANT( Name, "brush" );
	virtual scene::Node& createBrush() = 0;
	virtual EBrushType getFormat() const = 0;
	virtual void toggleFormat( EBrushType type ) const = 0;
	virtual void Brush_forEachFace( scene::Node& brush, const BrushFaceDataCallback& callback ) = 0;
	virtual bool Brush_addFace( scene::Node& brush, const _QERFaceData& faceData ) = 0;
	/// \brief Sets the file ids of the brush's faces, in face order.
	virtual void Brush_setFaceIds( scene::Node& brush, const int* ids, std::size_t count ) = 0;
	/// \brief Sets the map format data kept for the brush's faces, in face order.
	virtual void Brush_setFaceExtras( scene::Node& brush, const char* const* extras, std::size_t count ) = 0;
	/// \brief An id above every face id in the scene, for a face that has none.
	virtual int nextFaceId() = 0;
	/// \brief The face's displacement surface as triangles, 3 points each; false when the face (in face order) has none.
	virtual bool Brush_faceDisplacement( scene::Node& brush, std::size_t index, std::vector<Vector3>& triangles ) = 0;
	// the face's polygon and each corner's texture coordinates, as drawn
	virtual void Brush_faceWinding( scene::Node& brush, std::size_t index, std::vector<Vector3>& points, std::vector<Vector2>& uvs ) = 0;
};

#include "modulesystem.h"

template<typename Type>
class GlobalModule;
typedef GlobalModule<BrushCreator> GlobalBrushModule;

template<typename Type>
class GlobalModuleRef;
typedef GlobalModuleRef<BrushCreator> GlobalBrushModuleRef;

inline BrushCreator& GlobalBrushCreator(){
	return GlobalBrushModule::getTable();
}
