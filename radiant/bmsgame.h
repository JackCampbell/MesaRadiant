#pragma once

#include <cstddef>
#include <functional>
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
