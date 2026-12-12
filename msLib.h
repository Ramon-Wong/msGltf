// SPDX-License-Identifier: MIT
// msLib.h - minimal MilkShape model API, resolved at runtime from msModelLib.dll.
// No SDK .lib needed. Geometry functions are required; material functions are
// optional (the exporter still works without them, just without colors/textures).
#ifndef MSLIB_H
#define MSLIB_H

#include <windows.h>
#include <string.h>
#include <stdint.h>
#include <string>

typedef unsigned short word;
typedef float msVec2[2];
typedef float msVec3[3];
typedef float msVec4[4];

struct msModel;
struct msMesh;
struct msVertex;
struct msTriangle;
struct msMaterial;
struct msBone;
struct msVertexEx;

// REQUIRED: X(return type, name, args)
#define MS_API_LIST(X) \
    X(int,         msModel_GetMeshCount,        (msModel*)) \
    X(msMesh*,     msModel_GetMeshAt,           (msModel*, int)) \
    X(int,         msModel_GetMaterialCount,    (msModel*)) \
    X(msMaterial*, msModel_GetMaterialAt,       (msModel*, int)) \
    X(int,         msMesh_GetVertexCount,       (msMesh*)) \
    X(msVertex*,   msMesh_GetVertexAt,          (msMesh*, int)) \
    X(int,         msMesh_GetTriangleCount,     (msMesh*)) \
    X(msTriangle*, msMesh_GetTriangleAt,        (msMesh*, int)) \
    X(int,         msMesh_GetVertexNormalCount, (msMesh*)) \
    X(void,        msMesh_GetVertexNormalAt,    (msMesh*, int, msVec3)) \
    X(int,         msMesh_GetMaterialIndex,     (msMesh*)) \
    X(void,        msMesh_GetName,              (msMesh*, char*, int)) \
    X(void,        msVertex_GetVertex,          (msVertex*, msVec3)) \
    X(void,        msVertex_GetTexCoords,       (msVertex*, msVec2)) \
    X(void,        msTriangle_GetVertexIndices, (msTriangle*, word*)) \
    X(void,        msTriangle_GetNormalIndices, (msTriangle*, word*))

// OPTIONAL: may be null after loading
#define MS_API_OPTIONAL_LIST(X) \
    X(void,        msMaterial_GetName,          (msMaterial*, char*, int)) \
    X(void,        msMaterial_GetDiffuse,       (msMaterial*, float*)) \
    X(int,         msModel_GetBoneCount,        (msModel*)) \
    X(msBone*,     msModel_GetBoneAt,           (msModel*, int)) \
    X(int,         msBone_GetName,              (msBone*, char*, int)) \
    X(int,         msBone_GetParentName,        (msBone*, char*, int)) \
    X(int,         msBone_GetPosition,          (msBone*, float*)) \
    X(int,         msBone_GetRotation,          (msBone*, float*)) \
    X(int,         msBone_GetPositionKeyCount,  (msBone*)) \
    X(int,         msBone_GetRotationKeyCount,  (msBone*)) \
    X(uintptr_t,   msBone_GetPositionKeyAt,     (msBone*, int, void*, void*)) \
    X(uintptr_t,   msBone_GetRotationKeyAt,     (msBone*, int, void*, void*)) \
    X(int,         msVertex_GetBoneIndex,       (msVertex*)) \
    X(msVertexEx*, msMesh_GetVertexExAt,        (msMesh*, int))

struct MsApi {
#define X(ret, name, args) ret (__cdecl *name) args;
    MS_API_LIST(X)
    MS_API_OPTIONAL_LIST(X)
#undef X
    // Texture-name getter: the export name differs between guesses, so try a few.
    void (__cdecl *msMaterial_GetTexture)(msMaterial*, char*, int);
    const char* textureFuncName;   // which export name matched (or NULL)
    HMODULE lib;                   // msModelLib.dll
};

// Lists the exports of 'mod' whose name contains 'filter' (one per line).
static inline std::string MsApi_ListExports(HMODULE mod, const char* filter) {
    std::string r;
    const unsigned char* base = (const unsigned char*)mod;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    if (!mod || dos->e_magic != IMAGE_DOS_SIGNATURE) return r;
    const IMAGE_NT_HEADERS32* nt = (const IMAGE_NT_HEADERS32*)(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dd.VirtualAddress) return r;
    const IMAGE_EXPORT_DIRECTORY* ex = (const IMAGE_EXPORT_DIRECTORY*)(base + dd.VirtualAddress);
    const DWORD* names = (const DWORD*)(base + ex->AddressOfNames);
    for (DWORD i = 0; i < ex->NumberOfNames; i++) {
        const char* n = (const char*)(base + names[i]);
        if (!filter || strstr(n, filter)) { r += n; r += "\n"; }
    }
    return r;
}

// Returns the number of missing REQUIRED functions (their names go into 'missing').
// Optional functions never count as missing.
static inline int MsApi_Load(MsApi* api, char* missing, size_t missingSize) {
    memset(api, 0, sizeof(*api));
    HMODULE host = GetModuleHandleA("msModelLib.dll");
    if (!host) host = LoadLibraryA("msModelLib.dll");
    if (missing && missingSize) missing[0] = 0;
    if (!host) {
        if (missing && missingSize) strncpy(missing, "msModelLib.dll not found in process\n", missingSize - 1);
        if (missing && missingSize) missing[missingSize - 1] = 0;
        return -1;
    }
    api->lib = host;
    int miss = 0;
#define X(ret, name, args) \
    api->name = (ret (__cdecl *) args) GetProcAddress(host, #name); \
    if (!api->name) { \
        miss++; \
        if (missing && strlen(missing) + strlen(#name) + 2 < missingSize) { \
            strcat(missing, #name); strcat(missing, "\n"); \
        } \
    }
    MS_API_LIST(X)
#undef X
#define X(ret, name, args) api->name = (ret (__cdecl *) args) GetProcAddress(host, #name);
    MS_API_OPTIONAL_LIST(X)
#undef X
    static const char* texNames[] = { "msMaterial_GetDiffuseTexture", "msMaterial_GetTextureFilename", "msMaterial_GetTexture" };
    for (int i = 0; i < 3 && !api->msMaterial_GetTexture; i++) {
        FARPROC p = GetProcAddress(host, texNames[i]);
        if (p) { api->msMaterial_GetTexture = (void (__cdecl *)(msMaterial*, char*, int))p; api->textureFuncName = texNames[i]; }
    }
    return miss;
}

#endif
