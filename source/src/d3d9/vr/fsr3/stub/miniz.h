// FNVVR: the shader blobs are not compressed (vr_fsr3_shaders.h); miniz is not needed
#pragma once
typedef unsigned char mz_uint8;
typedef unsigned long mz_ulong;
#define MZ_OK 0
static inline int mz_uncompress(unsigned char*, mz_ulong*, const unsigned char*, mz_ulong) { return -1; }
