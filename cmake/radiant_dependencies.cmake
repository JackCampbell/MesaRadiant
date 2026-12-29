
cmake_policy(SET CMP0077 NEW)
cmake_policy(SET CMP0135 NEW)

include(FetchContent)

find_package(Math)

# zlib-ng

FetchContent_Declare(
	ZLIB
	GIT_REPOSITORY "https://github.com/zlib-ng/zlib-ng"
	GIT_TAG "stable"
	EXCLUDE_FROM_ALL
	OVERRIDE_FIND_PACKAGE
)
set(ZLIB_COMPAT ON CACHE BOOL "" FORCE)
set(ZLIB_ALIASES ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(ZLIB)
set(ZLIB_INCLUDE_DIR ${zlib_BINARY_DIR})
# FIXME: scary hack
if(MSVC)
	set(ZLIB_LIBRARIES $<TARGET_FILE:zlibstatic>)
else()
	set(ZLIB_LIBRARIES zlibstatic)
endif()

# pugixml

FetchContent_Declare(
	pugixml
	GIT_REPOSITORY "https://github.com/zeux/pugixml.git"
	GIT_TAG "v1.16"
	EXCLUDE_FROM_ALL
	GIT_SHALLOW TRUE
	GIT_PROGRESS TRUE
)
FetchContent_MakeAvailable(pugixml)

# libxml2

FetchContent_Declare(
	LibXml2
	GIT_REPOSITORY "https://gitlab.gnome.org/GNOME/libxml2.git"
	GIT_TAG "v2.15.4"
	EXCLUDE_FROM_ALL
	OVERRIDE_FIND_PACKAGE
	GIT_SHALLOW TRUE
	GIT_PROGRESS TRUE
)
set(LIBXML2_WITH_ICONV OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(LibXml2)

# stb

FetchContent_Declare(
	stb
	GIT_REPOSITORY "https://github.com/nothings/stb.git"
	GIT_SHALLOW TRUE
	GIT_PROGRESS TRUE
)
FetchContent_MakeAvailable(stb)

# assimp

if(RADIANT_USE_ASSIMP)
	FetchContent_Declare(
		assimp
		GIT_REPOSITORY https://github.com/assimp/assimp.git
		GIT_TAG "v6.0.5"
		EXCLUDE_FROM_ALL
		OVERRIDE_FIND_PACKAGE
		GIT_SHALLOW TRUE
		GIT_PROGRESS TRUE
	)
	set(ASSIMP_BUILD_ZLIB OFF CACHE BOOL "" FORCE)
	set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
	set(ASSIMP_INJECT_DEBUG_POSTFIX OFF CACHE BOOL "" FORCE)
	set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
	set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
	set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)
	FetchContent_MakeAvailable(assimp)

	if(TARGET assimp)
		find_path(MINIZIP_INCLUDE_DIR unzip.h PATH_SUFFIXES minizip)
		if(MINIZIP_INCLUDE_DIR)
			target_include_directories(assimp PRIVATE ${MINIZIP_INCLUDE_DIR})
		endif()
	endif()

	message(STATUS "Building with assimp")
endif()

# qt6

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Svg OpenGL OpenGLWidgets)

message(STATUS "Qt6 version is ${Qt6_VERSION}")
