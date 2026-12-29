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

#include "archive.h"

#include "idatastream.h"
#include "iarchive.h"
#include "qerplugin.h"
#include "archivelib.h"
#include "string/string.h"

#include <cstring>
#include <vector>

// MesaRadiant: VPKs are read with Black Mesa's own file system (bin/filesystem_stdio.so, see radiant/bmsgame.cpp)

class BufferInputStream : public InputStream
{
	std::vector<std::byte> m_data;
	std::size_t m_pos = 0;
public:
	BufferInputStream( std::vector<std::byte>&& data ) : m_data( std::move( data ) ){}
	size_type read( byte_type* buffer, size_type length ) override {
		const std::size_t len = std::min<std::size_t>( length, m_data.size() - m_pos );
		std::memcpy( buffer, m_data.data() + m_pos, len );
		m_pos += len;
		return len;
	}
	std::size_t size() const {
		return m_data.size();
	}
};

class BufferTextInputStream : public TextInputStream
{
	BufferInputStream m_stream;
public:
	BufferTextInputStream( std::vector<std::byte>&& data ) : m_stream( std::move( data ) ){}
	std::size_t read( char* buffer, std::size_t length ) override {
		return m_stream.read( reinterpret_cast<InputStream::byte_type*>( buffer ), length );
	}
};

class VpkArchiveFile final : public ArchiveFile
{
	CopiedString m_name;
	BufferInputStream m_stream;
public:
	VpkArchiveFile( const char* name, std::vector<std::byte>&& data ) : m_name( name ), m_stream( std::move( data ) ){}
	void release() override {
		delete this;
	}
	std::size_t size() const override {
		return m_stream.size();
	}
	const char* getName() const override {
		return m_name.c_str();
	}
	InputStream& getInputStream() override {
		return m_stream;
	}
};

class VpkArchiveTextFile final : public ArchiveTextFile
{
	BufferTextInputStream m_stream;
public:
	VpkArchiveTextFile( std::vector<std::byte>&& data ) : m_stream( std::move( data ) ){}
	void release() override {
		delete this;
	}
	TextInputStream& getInputStream() override {
		return m_stream;
	}
};

class VpkArchive final : public Archive
{
	int m_vpk;
public:
	VpkArchive( const char* name ) : m_vpk( GlobalRadiant().bmsVpkOpen( name ) ){}
	~VpkArchive(){
		if ( m_vpk >= 0 )
			GlobalRadiant().bmsVpkClose( m_vpk );
	}
	void release() override {
		delete this;
	}
	ArchiveFile* openFile( const char* name ) override {
		std::vector<std::byte> data;
		return m_vpk >= 0 && GlobalRadiant().bmsVpkRead( m_vpk, name, data ) ? new VpkArchiveFile( name, std::move( data ) ) : nullptr;
	}
	ArchiveTextFile* openTextFile( const char* name ) override {
		std::vector<std::byte> data;
		return m_vpk >= 0 && GlobalRadiant().bmsVpkRead( m_vpk, name, data ) ? new VpkArchiveTextFile( std::move( data ) ) : nullptr;
	}
	bool containsFile( const char* name ) override {
		return m_vpk >= 0 && GlobalRadiant().bmsVpkContains( m_vpk, name );
	}
	void forEachFile( VisitorFunc visitor, const char* root ) override {
		if ( m_vpk >= 0 )
			GlobalRadiant().bmsVpkForEach( m_vpk, root, [&]( const char* path ){ visitor.file( path ); } );
	}
};

Archive* OpenArchive( const char* name ){
	return new VpkArchive( name );
}
