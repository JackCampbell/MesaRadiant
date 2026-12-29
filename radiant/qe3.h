/*
   Copyright (C) 1999-2006 Id Software, Inc. and contributors.
   For a list of contributors, see the accompanying CONTRIBUTORS file.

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

#include "string/string.h"
#include <vector>

//
// system functions
//
void    Sys_SetTitle( const char *text, bool modified );

void RunBSP( size_t buildIdx );
void RunBatch( const std::vector<CopiedString>& commands );

void QE_InitVFS();

void QE_brushCountChanged();

bool ConfirmModified( const char* title );


// most of the QE globals are stored in this structure
typedef struct
{
	/*!
	   win32: engine full path.
	   unix: user home full path + engine dir.
	 */
	CopiedString m_userEnginePath;
	/*!
	   cache for m_userEnginePath + mod subdirectory.
	 */
	CopiedString m_userGamePath;
} QEGlobals_t;

extern QEGlobals_t g_qeglobals;

// gameinfo.txt's SearchPaths as QE_InitVFS read them, for the File System dialog
#include <string>
#include <vector>
struct GameInfoSearchPath
{
	std::string key, value;             // as written: "game+mod", "|gameinfo_path|."
	std::vector<std::string> resolved;  // the folders it stands for
	bool mounted;                       // a game, mod or platform path: the editor's file system has it
};
extern std::vector<GameInfoSearchPath> g_gameInfoSearchPaths;

class SimpleCounter;
extern SimpleCounter g_brushCount;
extern SimpleCounter g_patchCount;
extern SimpleCounter g_entityCount;

void QE_Build_InitVariables();
