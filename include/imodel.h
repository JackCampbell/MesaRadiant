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

namespace scene
{
class Node;
}

class ArchiveFile;

#include <array>
#include <string>
#include <vector>

/// instance cast of animated models (Source .mdl): list sequences and pose a preview
struct PoseLayer	///< a sequence played over the base one (a choreo gesture): added if it is a delta animation, else blended in
{
	int sequence = -1;
	float time = 0, weight = 1;
	float headYaw = 0, headPitch = 0;	///< the head turned (degrees, model space: yaw left, pitch down), a choreo look-at
};

class ModelAnimated
{
public:
	STRING_CONSTANT( Name, "ModelAnimated" );
	virtual std::vector<std::string> sequences() const = 0;	///< empty when the model has no animation
	virtual float sequenceDuration( int sequence ) const = 0;	///< seconds
	virtual int sequenceFrames( int sequence ) const = 0;	///< frame count, at least 1
	virtual int currentSequence() const = 0;	///< the one shown: the entity's, else the model's default (idle); -1 without animation
	virtual void setPreviewPose( int sequence, float time, const std::vector<float>& flex = {}, const PoseLayer& layer = {}, const std::vector<float>& delayedFlex = {} ) = 0;	///< sequence < 0: back to the entity's/default pose; flex: a value per flexControllers(); delayedFlex: the same smoothed over time, for vertices that follow late (Source flex delay)
	virtual std::vector<std::string> flexControllers() const { return {}; }	///< face (flex) controller names, empty without any
	virtual std::vector<float> flexDefaults() const { return {}; }	///< the face it has unanimated: its manifest character's flex_data
	virtual void animate( float time ) = 0;	///< plays the entity's sequence (its default one without a key) at time seconds; time < 0 stops
	virtual int skinCount() const = 0;	///< 1 without alternative skins
	virtual std::vector<std::pair<std::string, int>> bodyGroups() const = 0;	///< name and choice count of each body group; "body" = sum of choice * product of the earlier counts
	virtual std::vector<std::string> attachments() const { return {}; }	///< attachment point names
	virtual bool hasCollision() const { return false; }	///< a collision model (.phy) was found
	virtual std::vector<std::pair<std::string, std::array<float, 16>>> poseBones() const { return {}; }
	virtual std::vector<std::array<float, 12>> ragdollBind() const { return {}; }	///< per .phy solid: its bone in its parent solid's bone, bind pose (3×4 row-major, origin last in each row); identity for the root	///< each bone as drawn: lowercase name, its matrix in model space (column-major 4×4)
	virtual void setPreviewHelpers( int attachment, bool collision ) {}
	virtual void setPreviewLook( int skin, int body ) {}
	virtual std::string skinName( int skin ) const { return {}; }	///< what sets a skin apart: the first material it swaps
	virtual std::vector<std::string> bodyChoiceNames( std::size_t group ) const { return {}; }	///< a body group's submodels	///< shown instead of the entity's (or manifest's) skin and body; -1: theirs	///< draw an attachment's axes (-1: none) and the collision model
};

class ModelLoader
{
public:
	INTEGER_CONSTANT( Version, 1 );
	STRING_CONSTANT( Name, "model" );
	virtual scene::Node& loadModel( ArchiveFile& file ) = 0;
};

template<typename Type>
class Modules;
typedef Modules<ModelLoader> ModelModules;

template<typename Type>
class ModulesRef;
typedef ModulesRef<ModelLoader> ModelModulesRef;
