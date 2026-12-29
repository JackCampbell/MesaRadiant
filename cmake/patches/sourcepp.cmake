# Applied by FetchContent PATCH_COMMAND in the sourcepp source dir; idempotent.
# QuatCompressed64 used uint32_t 21-bit fields, which cannot straddle 32-bit units: the struct became
# 12 bytes instead of Source's 8, so RAW_ROT2 bone rotations decoded to garbage/NaN and the
# animation stream after them was misread (npc_human_scientist, inbound_tram drawn wrong).
set(file "include/sourcepp/Math.h")
file(READ "${file}" content)
string(REPLACE
	"	uint32_t x : 21;\n	uint32_t y : 21;\n	uint32_t z : 21;\n	uint32_t wn : 1;"
	"	uint64_t x : 21;\n	uint64_t y : 21;\n	uint64_t z : 21;\n	uint64_t wn : 1;"
	content "${content}")
string(REPLACE
	"static_assert(std::is_trivially_copyable_v<QuatCompressed64>);"
	"static_assert(std::is_trivially_copyable_v<QuatCompressed64>);\nstatic_assert(sizeof(QuatCompressed64) == 8);"
	content "${content}")
string(REPLACE
	"static_assert(sizeof(QuatCompressed64) == 8);\nstatic_assert(sizeof(QuatCompressed64) == 8);"
	"static_assert(sizeof(QuatCompressed64) == 8);"
	content "${content}")
# Source decodes compressed quaternions as (v - half) / (half + 0.5) and w from the remainder; mdlpp's
# v / half - 1 reaches +-1, so near-zero w became sqrt(negative) = NaN (head bones vanished in poses)
foreach(c x y z)
	string(REPLACE "(static_cast<double>(this->${c}) / 1048575.5) - 1.0f" "(static_cast<double>(this->${c}) - 1048576.0) / 1048576.5" content "${content}")
	string(REPLACE "(static_cast<float>(this->${c}) / 32767.5f) - 1.f" "(static_cast<float>(this->${c}) - 32768.f) / 32768.f" content "${content}")
endforeach()
string(REPLACE "(static_cast<float>(this->z) / 16383.5f) - 1.f" "(static_cast<float>(this->z) - 16384.f) / 16384.f" content "${content}")
string(REPLACE "std::sqrt(1.0 - fx * fx - fy * fy - fz * fz)" "std::sqrt(std::max(0.0, 1.0 - fx * fx - fy * fy - fz * fz))" content "${content}")
string(REPLACE "std::sqrt(1.f - fx * fx - fy * fy - fz * fz)" "std::sqrt(std::max(0.f, 1.f - fx * fx - fy * fy - fz * fz))" content "${content}")
file(WRITE "${file}" "${content}")

# mstudiomodel_t::vertexindex is a byte offset (Source divides it by sizeof(mstudiovertex_t) == 48);
# mdlpp added it as a vertex index, so every bodypart after the first indexed garbage vertices.
set(file "src/mdlpp/mdlpp.cpp")
file(READ "${file}" content)
string(REPLACE "+ mdlModel.verticesOffset)" "+ mdlModel.verticesOffset / 48)" content "${content}")
file(WRITE "${file}" "${content}")
