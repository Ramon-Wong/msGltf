// SPDX-License-Identifier: MIT
// MilkShape 3D -> glTF 2.0 (.glb): geometry, normals, UVs, materials, textures,
// skeleton + skinning (multi-bone weights) and keyframe animation.
#include <windows.h>
#include <commdlg.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include <cmath>
#include <string>
#include <vector>
#include <map>
#include "msPlugIn.h"
#include "msLib.h"
#include "stb_image.h"
#include "stb_image_write.h"   // implementations are compiled in stb_impl.cpp

#define ANIM_FPS 24.0f   // MilkShape's plugin API does not expose the frame rate; change if yours differs

typedef std::vector<unsigned char> Bytes;

// ---------------- small helpers ----------------
static std::string Num(float f) {
    char b[48];
    snprintf(b, sizeof(b), "%.9g", f);
    for (char* p = b; *p; ++p) if (*p == ',') *p = '.';   // host may use a decimal-comma locale
    return b;
}
static std::string Int(long v) { return std::to_string(v); }
static std::string Esc(const char* s) {
    std::string r;
    for (; *s; ++s) r += (*s == '"' || *s == '\\' || (unsigned char)*s < 32) ? '_' : *s;
    return r;
}
static std::string Join(const std::vector<std::string>& v) {
    std::string r;
    for (size_t i = 0; i < v.size(); i++) { if (i) r += ","; r += v[i]; }
    return r;
}
static void Pad4(Bytes& v) { while (v.size() % 4) v.push_back(0); }
static bool Readable(const void* p, size_t n) { return p && !IsBadReadPtr(p, n); }
static FILE* g_log = NULL;   // breadcrumb log: if the host ever crashes, the last line shows where
static void Log(const char* fmt, ...) {
    if (!g_log) return;
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
    fputc('\n', g_log); fflush(g_log);
}
static bool Finite3(const float* v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) && fabsf(v[0]) < 1e7f && fabsf(v[1]) < 1e7f && fabsf(v[2]) < 1e7f; }

static bool FileExists(const std::string& p) {
    DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static std::string FindTexture(std::string tex, const std::string& outDir) {
    for (size_t i = 0; i < tex.size(); i++) if (tex[i] == '/') tex[i] = '\\';
    std::string base = tex;
    size_t s = base.find_last_of('\\');
    if (s != std::string::npos) base = base.substr(s + 1);
    std::string rel = tex;
    if (rel.compare(0, 2, ".\\") == 0) rel = rel.substr(2);
    std::string cand[3] = { tex, outDir + rel, outDir + base };
    for (int i = 0; i < 3; i++) if (!cand[i].empty() && FileExists(cand[i])) return cand[i];
    return "";
}

// ---------------- images (STB) ----------------
static bool ReadWholeFile(const char* path, Bytes& out) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return false; }
    out.resize((size_t)n);
    size_t r = fread(out.data(), 1, (size_t)n, f);
    fclose(f);
    return r == (size_t)n;
}
static void StbToVec(void* ctx, void* data, int size) {
    Bytes* v = (Bytes*)ctx;
    v->insert(v->end(), (unsigned char*)data, (unsigned char*)data + size);
}
// glTF can only embed PNG or JPEG; anything else STB can read is re-encoded as PNG.
static bool ConvertForGlb(const Bytes& f, Bytes& out, const char*& mime) {
    if (f.size() > 3 && f[0] == 0xFF && f[1] == 0xD8 && f[2] == 0xFF) { out = f; mime = "image/jpeg"; return true; }
    if (f.size() > 8 && f[0] == 137 && f[1] == 'P' && f[2] == 'N' && f[3] == 'G') { out = f; mime = "image/png"; return true; }
    int w = 0, h = 0, n = 0;
    if (!stbi_info_from_memory(f.data(), (int)f.size(), &w, &h, &n)) return false;
    int want = (n == 4 || n == 2) ? 4 : 3;
    unsigned char* px = stbi_load_from_memory(f.data(), (int)f.size(), &w, &h, &n, want);
    if (!px) return false;
    out.clear();
    int ok = stbi_write_png_to_func(StbToVec, &out, w, h, want, px, w * want);
    stbi_image_free(px);
    if (!ok || out.empty()) return false;
    mime = "image/png";
    return true;
}

// ---------------- rigid transforms and quaternions ----------------
// Euler convention of MilkShape (verified against its matrix code): R = Rz(e2) * Ry(e1) * Rx(e0)
struct Xf { float r[9]; float t[3]; };   // row-major rotation + translation
static Xf XfFrom(const float* e, const float* t) {
    float cr = cosf(e[0]), sr = sinf(e[0]), cp = cosf(e[1]), sp = sinf(e[1]), cy = cosf(e[2]), sy = sinf(e[2]);
    Xf x;
    x.r[0] = cp * cy; x.r[1] = sr * sp * cy - cr * sy; x.r[2] = cr * sp * cy + sr * sy;
    x.r[3] = cp * sy; x.r[4] = sr * sp * sy + cr * cy; x.r[5] = cr * sp * sy - sr * cy;
    x.r[6] = -sp;     x.r[7] = sr * cp;                x.r[8] = cr * cp;
    memcpy(x.t, t, sizeof(x.t));
    return x;
}
static Xf XfMul(const Xf& a, const Xf& b) {
    Xf o;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++)
            o.r[i * 3 + j] = a.r[i * 3] * b.r[j] + a.r[i * 3 + 1] * b.r[3 + j] + a.r[i * 3 + 2] * b.r[6 + j];
        o.t[i] = a.r[i * 3] * b.t[0] + a.r[i * 3 + 1] * b.t[1] + a.r[i * 3 + 2] * b.t[2] + a.t[i];
    }
    return o;
}
static void QuatFromEuler(const float* e, float* q) {   // x y z w
    float cr = cosf(e[0] * 0.5f), sr = sinf(e[0] * 0.5f), cp = cosf(e[1] * 0.5f), sp = sinf(e[1] * 0.5f), cy = cosf(e[2] * 0.5f), sy = sinf(e[2] * 0.5f);
    q[0] = sr * cp * cy - cr * sp * sy; q[1] = cr * sp * cy + sr * cp * sy;
    q[2] = cr * cp * sy - sr * sp * cy; q[3] = cr * cp * cy + sr * sp * sy;
}
static void QMul(const float* a, const float* b, float* o) {
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

// ---------------- bones ----------------
struct Key { float t; float v[3]; };
struct Bone {
    std::string name, parent;
    float pos[3], rot[3];
    int parentIdx = -1;
    std::vector<Key> pk, rk;
    Xf local, world;
    std::vector<int> children;
};

// Reads one keyframe. The exact signature of *_KeyAt isn't known, so the call is made with two scratch
// buffers (sentinel-filled) and the result is recognized from whatever the function did:
//   (time*, vec3)  /  (vec3, time*)  /  one 4-float record  /  a returned pointer to a record {time, x, y, z}.
// Extra arguments are harmless in the cdecl convention, so none of these can overrun memory.
static std::string g_keyFail;
static bool GetKey(uintptr_t (__cdecl *fn)(msBone*, int, void*, void*), msBone* b, int k, float& t, float* v) {
    unsigned int A[4], B[4];
    memset(A, 0xFF, sizeof(A)); memset(B, 0xFF, sizeof(B));
    uintptr_t ret = fn(b, k, A, B);
    int ca = 0, cb = 0;
    for (int i = 0; i < 4; i++) { if (A[i] != 0xFFFFFFFFu) ca++; if (B[i] != 0xFFFFFFFFu) cb++; }
    if (ca == 1 && cb == 3) { memcpy(&t, A, 4); memcpy(v, B, 12); return true; }
    if (ca == 3 && cb == 1) { memcpy(v, A, 12); memcpy(&t, B, 4); return true; }
    if (ca == 4 && cb == 0) { memcpy(&t, A, 4); memcpy(v, A + 1, 12); return true; }
    if (ca == 0 && cb == 4) { memcpy(&t, B, 4); memcpy(v, B + 1, 12); return true; }
    if (ca == 0 && cb == 0) {
        const unsigned char* rec = (const unsigned char*)ret;
        if (Readable(rec, 16)) { memcpy(&t, rec, 4); memcpy(v, rec + 4, 12); return true; }
    }
    if (g_keyFail.empty()) {
        char m[160];
        snprintf(m, sizeof(m), "key accessor wrote %d+%d values, returned 0x%08X", ca, cb, (unsigned)ret);
        g_keyFail = m;
    }
    return false;
}

static bool ReadBones(const MsApi& api, msModel* pModel, std::vector<Bone>& bones, std::string& note, bool& keysOk) {
    keysOk = false; g_keyFail.clear();
    if (!api.msModel_GetBoneCount || !api.msModel_GetBoneAt || !api.msBone_GetName || !api.msBone_GetParentName ||
        !api.msBone_GetPosition || !api.msBone_GetRotation) { note = "bone functions not found"; return false; }
    int n = api.msModel_GetBoneCount(pModel);
    if (n <= 0) { note = "model has no bones"; return false; }
    if (n > 512) { note = "too many bones"; return false; }

    bool haveKeyFns = api.msBone_GetPositionKeyCount && api.msBone_GetRotationKeyCount &&
                      api.msBone_GetPositionKeyAt && api.msBone_GetRotationKeyAt;
    keysOk = haveKeyFns;
    if (!haveKeyFns) g_keyFail = "key functions not found";
    for (int i = 0; i < n; i++) {
        msBone* b = api.msModel_GetBoneAt(pModel, i);
        if (!b) { note = "null bone"; return false; }
        Bone bn;
        char nm[96] = { 0 }, pn[96] = { 0 };
        api.msBone_GetName(b, nm, 64); api.msBone_GetParentName(b, pn, 64);
        nm[63] = 0; pn[63] = 0;
        bn.name = nm; bn.parent = pn;
        float p[4] = { 0, 0, 0, 0 }, r[4] = { 0, 0, 0, 0 };
        api.msBone_GetPosition(b, p); api.msBone_GetRotation(b, r);
        if (!Finite3(p) || !Finite3(r)) { note = "bone " + Int(i) + " has invalid transform"; return false; }
        memcpy(bn.pos, p, 12); memcpy(bn.rot, r, 12);

        if (haveKeyFns && keysOk) {
            for (int pass = 0; pass < 2 && keysOk; pass++) {
                int cnt = pass == 0 ? api.msBone_GetPositionKeyCount(b) : api.msBone_GetRotationKeyCount(b);
                if (cnt < 0 || cnt > 100000) { keysOk = false; g_keyFail = "bad key count " + Int(cnt); break; }
                for (int k = 0; k < cnt; k++) {
                    Key key;
                    bool ok = pass == 0 ? GetKey(api.msBone_GetPositionKeyAt, b, k, key.t, key.v)
                                        : GetKey(api.msBone_GetRotationKeyAt, b, k, key.t, key.v);
                    if (ok && (!std::isfinite(key.t) || fabsf(key.t) > 1e7f || !Finite3(key.v))) { if (g_keyFail.empty()) g_keyFail = "key values out of range (t=" + Num(key.t) + ")"; ok = false; }
                    if (!ok) { keysOk = false; break; }
                    (pass == 0 ? bn.pk : bn.rk).push_back(key);
                }
            }
        }
        bones.push_back(bn);
    }
    if (!keysOk) for (size_t i = 0; i < bones.size(); i++) { bones[i].pk.clear(); bones[i].rk.clear(); }

    // hierarchy by parent name
    std::map<std::string, int> byName;
    for (size_t i = 0; i < bones.size(); i++) if (!byName.count(bones[i].name)) byName[bones[i].name] = (int)i;
    for (size_t i = 0; i < bones.size(); i++) {
        if (bones[i].parent.empty()) continue;
        std::map<std::string, int>::iterator it = byName.find(bones[i].parent);
        if (it != byName.end() && it->second != (int)i) bones[i].parentIdx = it->second;
    }
    // world bind transforms (independent of array order); break any parent cycles
    for (int attempt = 0; attempt < 2; attempt++) {
        std::vector<char> done(bones.size(), 0);
        for (size_t pass = 0; pass <= bones.size(); pass++)
            for (size_t i = 0; i < bones.size(); i++) {
                if (done[i]) continue;
                int pi = bones[i].parentIdx;
                if (pi >= 0 && !done[pi]) continue;
                bones[i].local = XfFrom(bones[i].rot, bones[i].pos);
                bones[i].world = pi >= 0 ? XfMul(bones[pi].world, bones[i].local) : bones[i].local;
                done[i] = 1;
            }
        bool all = true;
        for (size_t i = 0; i < bones.size(); i++) if (!done[i]) { bones[i].parentIdx = -1; all = false; }
        if (all) break;
    }
    for (size_t i = 0; i < bones.size(); i++) if (bones[i].parentIdx >= 0) bones[bones[i].parentIdx].children.push_back((int)i);
    return true;
}

// ---------------- vertex -> bone influences ----------------
// Both the primary bone and the extra weights are read straight from the host's memory, with every
// pointer checked first. (Layouts follow the .ms3d format: msVertex = flags, xyz, uv, boneIndex (22 bytes);
// msVertexEx = 3 bone ids (signed byte) + 3 weights (unsigned byte, percent) + extra.)
// exState: 0 = no extra weights, 1 = extra weights used, 2 = record looked invalid and was ignored.
static void Influences(const MsApi& api, msVertex* v, const float* pos, msVertexEx* vex, int boneCount, int staticJoint,
                       unsigned short* J, float* W, bool& multi, int& exState) {
    multi = false; exState = 0;

    int primary = -1;
    const unsigned char* vb = (const unsigned char*)v;
    bool rawOk = false;
    if (Readable(vb, 22)) {
        float x, y, z; memcpy(&x, vb + 1, 4); memcpy(&y, vb + 5, 4); memcpy(&z, vb + 9, 4);
        rawOk = fabsf(x - pos[0]) < 1e-4f && fabsf(y - pos[1]) < 1e-4f && fabsf(z - pos[2]) < 1e-4f;   // layout matches the accessor
    }
    if (rawOk) primary = (signed char)vb[21];
    else if (api.msVertex_GetBoneIndex) primary = (int)(signed char)api.msVertex_GetBoneIndex(v);

    int idx[4]; double w[4]; int n = 0;
    int exI[3] = { -1, -1, -1 }; double exW[3] = { 0, 0, 0 }; bool haveEx = false;
    const unsigned char* eb = (const unsigned char*)vex;
    if (vex && Readable(eb, 14)) {
        bool valid = true; int total = 0;
        for (int i = 0; i < 3; i++) {
            int id = (signed char)eb[i], wt = eb[3 + i];
            if (id < -1 || id >= boneCount || wt > 100) valid = false;
            exI[i] = id; exW[i] = wt; if (id >= 0) total += wt;
        }
        if (total > 100) valid = false;
        if (valid) { haveEx = total > 0; exState = haveEx ? 1 : 0; } else exState = 2;
    }
    double sum = 0;
    if (haveEx) for (int i = 0; i < 3; i++) if (exI[i] >= 0 && exW[i] > 0) sum += exW[i];
    if (primary >= 0 && primary < boneCount) { idx[n] = primary; w[n] = haveEx ? (100.0 - sum > 0 ? 100.0 - sum : 0) : 1.0; n++; }
    if (haveEx) for (int i = 0; i < 3; i++) if (exI[i] >= 0 && exW[i] > 0) { idx[n] = exI[i]; w[n] = exW[i]; n++; }
    double tot = 0; for (int i = 0; i < n; i++) tot += w[i];
    if (n == 0 || tot <= 0) { idx[0] = (primary >= 0 && primary < boneCount) ? primary : staticJoint; w[0] = 1; n = 1; tot = 1; }
    int used = 0;
    for (int i = 0; i < 4; i++) {
        if (i < n && w[i] > 0) { J[i] = (unsigned short)idx[i]; W[i] = (float)(w[i] / tot); used++; }
        else { J[i] = 0; W[i] = 0; }
    }
    multi = used > 1;
}

// ---------------- output records ----------------
struct MatOut { std::string name; float color[4]; int image; };
struct PrimOut {
    std::string name; int material = 0;
    int aPos = 0, aNrm = 0, aUv = 0, aIdx = 0, aJ = -1, aW = -1;
};

class CGltfPlugin final : public cMsPlugIn {
public:
    CGltfPlugin() { strcpy(szTitle, "Export glTF (.glb)"); }

    void* MS_THISCALL DtorSlot(unsigned int flags) override {
        if (flags & 1) delete this;
        return this;
    }
    int MS_THISCALL GetType() override { return cMsPlugIn::eTypeTool; }
    const char* MS_THISCALL GetTitle() override { return szTitle; }

    int MS_THISCALL Execute(msModel* pModel) override {
        if (!pModel) { Err("No model pointer received."); return -1; }

        MsApi api; char missing[1024];
        if (MsApi_Load(&api, missing, sizeof(missing))) {
            Err((std::string("Missing msLib functions:\n") + missing).c_str()); return -1;
        }

        // ---- ask for the output path ----
        char path[MAX_PATH] = "model.glb";
        OPENFILENAMEA ofn; memset(&ofn, 0, sizeof(ofn));
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner   = GetActiveWindow();
        ofn.lpstrFilter = "glTF Binary (*.glb)\0*.glb\0All files\0*.*\0";
        ofn.lpstrFile   = path;
        ofn.nMaxFile    = MAX_PATH;
        ofn.lpstrDefExt = "glb";
        ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (!GetSaveFileNameA(&ofn)) return 0;   // cancelled

        std::string outDir = path;
        size_t sl = outDir.find_last_of("\\/");
        outDir = (sl == std::string::npos) ? "" : outDir.substr(0, sl + 1);

        g_log = fopen((outDir + "msGltf_log.txt").c_str(), "w");
        Log("start export -> %s", path);

        // ---- binary buffer + bufferViews + accessors ----
        Bytes bin;
        std::vector<std::string> views, accs;
        auto addView = [&](size_t off, size_t len, int target) -> int {
            std::string s = "{\"buffer\":0,\"byteOffset\":" + Int((long)off) + ",\"byteLength\":" + Int((long)len);
            if (target) s += ",\"target\":" + Int(target);
            views.push_back(s + "}");
            return (int)views.size() - 1;
        };
        auto pushBlob = [&](const void* data, size_t n, int target) -> int {
            size_t off = bin.size();
            bin.insert(bin.end(), (const unsigned char*)data, (const unsigned char*)data + n);
            Pad4(bin);
            return addView(off, n, target);
        };
        auto addAcc = [&](int view, int comp, size_t count, const char* type, const std::string& extra) -> int {
            accs.push_back("{\"bufferView\":" + Int(view) + ",\"componentType\":" + Int(comp) + ",\"count\":" + Int((long)count) +
                           ",\"type\":\"" + type + "\"" + extra + "}");
            return (int)accs.size() - 1;
        };

        // ---- skeleton ----
        std::vector<Bone> bones;
        std::string boneNote; bool keysOk = false;
        bool skinning = ReadBones(api, pModel, bones, boneNote, keysOk);
        int Bn = skinning ? (int)bones.size() : 0;
        int staticJoint = Bn;            // extra identity joint for vertices with no bone (emitted only if used)
        bool staticUsed = false;

        Log("bones read: skinning=%d count=%d keysOk=%d note=%s keyFail=%s", (int)skinning, Bn, (int)keysOk, boneNote.c_str(), g_keyFail.c_str());

        // ---- geometry ----
        std::vector<PrimOut> prims;
        std::vector<std::vector<float> > bonePts((size_t)Bn);
        int matCount = api.msModel_GetMaterialCount(pModel);
        int meshCount = api.msModel_GetMeshCount(pModel);
        int totalV = 0, totalT = 0, skipped = 0, faceNormals = 0, multiVerts = 0, staticVerts = 0, exUsed = 0, exRejected = 0;
        float bmin[3] = { 1e30f, 1e30f, 1e30f }, bmax[3] = { -1e30f, -1e30f, -1e30f };

        for (int i = 0; i < meshCount; i++) {
            msMesh* m = api.msModel_GetMeshAt(pModel, i);
            int vc = api.msMesh_GetVertexCount(m);
            int tc = api.msMesh_GetTriangleCount(m);
            int nc = api.msMesh_GetVertexNormalCount(m);
            Log("mesh %d: %d vertices, %d triangles", i, vc, tc);
            if (vc <= 0 || tc <= 0) continue;

            std::vector<float> vp((size_t)vc * 3), vt((size_t)vc * 2), nn((size_t)(nc > 0 ? nc : 0) * 3), vw((size_t)vc * 4);
            std::vector<unsigned short> vj((size_t)vc * 4);
            for (int j = 0; j < vc; j++) {
                msVertex* v = api.msMesh_GetVertexAt(m, j);
                msVec3 p; msVec2 t;
                api.msVertex_GetVertex(v, p);
                api.msVertex_GetTexCoords(v, t);
                memcpy(&vp[(size_t)j * 3], p, sizeof(msVec3));
                vt[(size_t)j * 2] = t[0];
                vt[(size_t)j * 2 + 1] = t[1];          // glTF UV origin is top-left / flip it if you have too
                for (int k = 0; k < 3; k++) { if (p[k] < bmin[k]) bmin[k] = p[k]; if (p[k] > bmax[k]) bmax[k] = p[k]; }
                if (skinning) {
                    bool multi = false; int exState = 0;
                    if ((j % 64) == 0) Log("  mesh %d vertex %d/%d", i, j, vc);
                    msVertexEx* vex = api.msMesh_GetVertexExAt ? api.msMesh_GetVertexExAt(m, j) : NULL;
                    Influences(api, v, p, vex, Bn, staticJoint, &vj[(size_t)j * 4], &vw[(size_t)j * 4], multi, exState);
                    if (multi) multiVerts++;
                    if (exState == 1) exUsed++; else if (exState == 2) exRejected++;
                    int best = 0;
                    for (int q = 1; q < 4; q++) if (vw[(size_t)j * 4 + q] > vw[(size_t)j * 4 + best]) best = q;
                    int bj = vj[(size_t)j * 4 + best];
                    if (bj == staticJoint) { staticUsed = true; staticVerts++; }
                    else { bonePts[bj].push_back(p[0]); bonePts[bj].push_back(p[1]); bonePts[bj].push_back(p[2]); }
                }
            }
            std::vector<char> nvalid((size_t)(nc > 0 ? nc : 0), 1);   // zero-length / non-finite normals are replaced by face normals
            for (int j = 0; j < nc; j++) {
                msVec3 n;
                api.msMesh_GetVertexNormalAt(m, j, n);
                float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (l > 1e-8f && std::isfinite(l)) { n[0] /= l; n[1] /= l; n[2] /= l; }
                else nvalid[(size_t)j] = 0;
                memcpy(&nn[(size_t)j * 3], n, sizeof(msVec3));
            }

            // MS3D has one normal per triangle corner; glTF has one per vertex,
            // so vertices are split wherever (vertex, normal) pairs differ.
            std::vector<float> P, N, UV, WT;
            std::vector<unsigned short> JT;
            std::vector<uint32_t> I;
            std::map<uint64_t, uint32_t> remap;
            float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
            for (int j = 0; j < tc; j++) {
                msTriangle* t = api.msMesh_GetTriangleAt(m, j);
                word vi[3], ni[3];
                api.msTriangle_GetVertexIndices(t, vi);
                api.msTriangle_GetNormalIndices(t, ni);
                if (vi[0] >= vc || vi[1] >= vc || vi[2] >= vc) { skipped++; continue; }

                const float* a = &vp[(size_t)vi[0] * 3]; const float* b = &vp[(size_t)vi[1] * 3]; const float* c = &vp[(size_t)vi[2] * 3];
                float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
                float fn[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
                float fl = sqrtf(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
                if (fl > 1e-12f) { fn[0] /= fl; fn[1] /= fl; fn[2] /= fl; } else { fn[0] = 0; fn[1] = 1; fn[2] = 0; }

                uint32_t tri3[3];
                for (int k = 0; k < 3; k++) {
                    bool nOk = (int)ni[k] < nc && nvalid[(size_t)ni[k]];
                    uint64_t key = ((uint64_t)vi[k] << 32) | (nOk ? (uint64_t)ni[k] : 0xFFFFFFFFull);
                    std::map<uint64_t, uint32_t>::iterator it = remap.find(key);
                    uint32_t idx;
                    if (it != remap.end()) idx = it->second;
                    else {
                        idx = (uint32_t)(P.size() / 3);
                        remap[key] = idx;
                        const float* p = &vp[(size_t)vi[k] * 3];
                        const float* n = nOk ? &nn[(size_t)ni[k] * 3] : fn;
                        if (!nOk) faceNormals++;
                        for (int q = 0; q < 3; q++) {
                            P.push_back(p[q]); N.push_back(n[q]);
                            if (p[q] < mn[q]) mn[q] = p[q];
                            if (p[q] > mx[q]) mx[q] = p[q];
                        }
                        UV.push_back(vt[(size_t)vi[k] * 2]); UV.push_back(vt[(size_t)vi[k] * 2 + 1]);
                        for (int q = 0; q < 4; q++) { JT.push_back(vj[(size_t)vi[k] * 4 + q]); WT.push_back(vw[(size_t)vi[k] * 4 + q]); }
                    }
                    tri3[k] = idx;
                }
                if (tri3[0] == tri3[1] || tri3[1] == tri3[2] || tri3[0] == tri3[2]) { skipped++; continue; }   // degenerate triangle
                I.push_back(tri3[0]); I.push_back(tri3[1]); I.push_back(tri3[2]);
            }
            if (I.empty()) continue;

            PrimOut po;
            char nm[64] = "";
            api.msMesh_GetName(m, nm, sizeof(nm));
            po.name = nm[0] ? Esc(nm) : ("mesh" + Int(i));
            int mi = api.msMesh_GetMaterialIndex(m);
            po.material = (mi >= 0 && mi < matCount) ? mi : matCount;   // matCount = default material
            size_t vCount = P.size() / 3;
            po.aPos = addAcc(pushBlob(P.data(), P.size() * 4, 34962), 5126, vCount, "VEC3",
                ",\"min\":[" + Num(mn[0]) + "," + Num(mn[1]) + "," + Num(mn[2]) + "],\"max\":[" + Num(mx[0]) + "," + Num(mx[1]) + "," + Num(mx[2]) + "]");
            po.aNrm = addAcc(pushBlob(N.data(), N.size() * 4, 34962), 5126, vCount, "VEC3", "");
            po.aUv  = addAcc(pushBlob(UV.data(), UV.size() * 4, 34962), 5126, vCount, "VEC2", "");
            po.aIdx = addAcc(pushBlob(I.data(), I.size() * 4, 34963), 5125, I.size(), "SCALAR", "");
            if (skinning) {
                po.aJ = addAcc(pushBlob(JT.data(), JT.size() * 2, 34962), 5123, vCount, "VEC4", "");
                po.aW = addAcc(pushBlob(WT.data(), WT.size() * 4, 34962), 5126, vCount, "VEC4", "");
            }
            totalV += (int)vCount; totalT += (int)(I.size() / 3);
            prims.push_back(po);
        }
        if (prims.empty()) { Err("The model has no geometry to export."); return -1; }

        Log("geometry done");
        // ---- materials and textures ----
        std::vector<MatOut> mats;
        struct Img { int view; const char* mime; };
        std::vector<Img> images;
        std::map<std::string, int> imageByPath;
        std::string report;
        int texOk = 0, texMissing = 0, texBad = 0;

        for (int i = 0; i < matCount; i++) {
            msMaterial* mt = api.msModel_GetMaterialAt(pModel, i);
            MatOut mo; mo.image = -1;
            char nm[128] = "";
            if (api.msMaterial_GetName) api.msMaterial_GetName(mt, nm, sizeof(nm));
            mo.name = nm[0] ? Esc(nm) : ("material" + Int(i));
            float d[4] = { 0.8f, 0.8f, 0.8f, 1.0f };
            if (api.msMaterial_GetDiffuse) api.msMaterial_GetDiffuse(mt, d);
            for (int q = 0; q < 4; q++) mo.color[q] = d[q];
            mo.color[3] = 1.0f;

            char tex[MAX_PATH] = "";
            if (api.msMaterial_GetTexture) api.msMaterial_GetTexture(mt, tex, sizeof(tex));
            tex[sizeof(tex) - 1] = 0;
            if (tex[0]) {
                std::string found = FindTexture(tex, outDir);
                if (found.empty()) {
                    texMissing++; report += std::string("\n  not found: ") + tex;
                } else if (imageByPath.count(found)) {
                    mo.image = imageByPath[found];
                } else {
                    Bytes file, conv; const char* mime = NULL;
                    if (ReadWholeFile(found.c_str(), file) && ConvertForGlb(file, conv, mime)) {
                        Img im; im.view = pushBlob(conv.data(), conv.size(), 0); im.mime = mime;
                        images.push_back(im);
                        mo.image = (int)images.size() - 1;
                        imageByPath[found] = mo.image;
                        texOk++;
                    } else {
                        texBad++; report += std::string("\n  unsupported format: ") + found;
                    }
                }
                if (mo.image >= 0) { mo.color[0] = mo.color[1] = mo.color[2] = 1.0f; }
            }
            mats.push_back(mo);
        }
        bool needDefault = false;
        for (size_t k = 0; k < prims.size(); k++) if (prims[k].material == matCount) needDefault = true;
        if (needDefault) { MatOut def; def.name = "default"; def.image = -1;
          def.color[0] = def.color[1] = def.color[2] = 0.8f; def.color[3] = 1.0f; mats.push_back(def); }

        Log("materials done");
        // ---- skin (inverse bind matrices) ----
        int skinCount = Bn + (staticUsed ? 1 : 0);
        int ibmAcc = -1;
        if (skinning) {
            std::vector<float> ibm((size_t)skinCount * 16, 0.0f);
            for (int i = 0; i < skinCount; i++) {
                float* m = &ibm[(size_t)i * 16];
                if (i < Bn) {
                    const Xf& w = bones[i].world;
                    for (int c = 0; c < 3; c++) for (int r = 0; r < 3; r++) m[c * 4 + r] = w.r[c * 3 + r];   // R^T, column-major
                    for (int r = 0; r < 3; r++) m[12 + r] = -(w.r[0 * 3 + r] * w.t[0] + w.r[1 * 3 + r] * w.t[1] + w.r[2 * 3 + r] * w.t[2]);
                } else { m[0] = m[5] = m[10] = 1.0f; }
                m[15] = 1.0f;
            }
            ibmAcc = addAcc(pushBlob(ibm.data(), ibm.size() * 4, 0), 5126, (size_t)skinCount, "MAT4", "");
        }

        // ---- animation ----
        std::vector<std::string> samplers, channels;
        float animEnd = 0.0f;
        if (skinning && keysOk) {
            for (int i = 0; i < Bn; i++) {
                const Bone& b = bones[i];
                float qr[4]; QuatFromEuler(b.rot, qr);
                for (int pass = 0; pass < 2; pass++) {
                    const std::vector<Key>& ks = pass == 0 ? b.pk : b.rk;
                    if (ks.empty()) continue;
                    std::vector<float> ts, vs;
                    float lastQ[4] = { 0, 0, 0, 0 };
                    for (size_t k = 0; k < ks.size(); k++) {
                        float t = (ks[k].t - 1.0f) / ANIM_FPS;       // plugin key times are frame numbers starting at 1
                        if (t < 0) t = 0;
                        if (!ts.empty() && t <= ts.back()) continue; // glTF needs strictly increasing times
                        ts.push_back(t);
                        if (pass == 0) {   // translation = restPos + restRot * keyPos
                            const float* r = b.local.r; const float* kv = ks[k].v;
                            vs.push_back(b.pos[0] + r[0] * kv[0] + r[1] * kv[1] + r[2] * kv[2]);
                            vs.push_back(b.pos[1] + r[3] * kv[0] + r[4] * kv[1] + r[5] * kv[2]);
                            vs.push_back(b.pos[2] + r[6] * kv[0] + r[7] * kv[1] + r[8] * kv[2]);
                        } else {           // rotation = restRot * keyRot (keep neighbouring quaternions in the same hemisphere)
                            float qk[4], q[4]; QuatFromEuler(ks[k].v, qk); QMul(qr, qk, q);
                            if (!vs.empty() && (lastQ[0] * q[0] + lastQ[1] * q[1] + lastQ[2] * q[2] + lastQ[3] * q[3]) < 0)
                                for (int z = 0; z < 4; z++) q[z] = -q[z];
                            memcpy(lastQ, q, sizeof(q));
                            for (int z = 0; z < 4; z++) vs.push_back(q[z]);
                        }
                    }
                    if (ts.empty()) continue;
                    if (ts.back() > animEnd) animEnd = ts.back();
                    int inAcc = addAcc(pushBlob(ts.data(), ts.size() * 4, 0), 5126, ts.size(), "SCALAR",
                                       ",\"min\":[" + Num(ts.front()) + "],\"max\":[" + Num(ts.back()) + "]");
                    int outAcc = addAcc(pushBlob(vs.data(), vs.size() * 4, 0), 5126, ts.size(), pass == 0 ? "VEC3" : "VEC4", "");
                    int sIdx = (int)samplers.size();
                    samplers.push_back("{\"input\":" + Int(inAcc) + ",\"output\":" + Int(outAcc) + ",\"interpolation\":\"LINEAR\"}");
                    channels.push_back("{\"sampler\":" + Int(sIdx) + ",\"target\":{\"node\":" + Int(i) + ",\"path\":\"" + (pass == 0 ? "translation" : "rotation") + "\"}}");
                }
            }
        }

        // ---- nodes ----
        std::vector<std::string> nodes, sceneNodes, meshes, mjson;
        for (int i = 0; i < Bn; i++) {
            const Bone& b = bones[i];
            float q[4]; QuatFromEuler(b.rot, q);
            std::string s = "{\"name\":\"" + Esc(b.name.c_str()) + "\",\"translation\":[" + Num(b.pos[0]) + "," + Num(b.pos[1]) + "," + Num(b.pos[2]) +
                            "],\"rotation\":[" + Num(q[0]) + "," + Num(q[1]) + "," + Num(q[2]) + "," + Num(q[3]) + "]";
            if (!b.children.empty()) {
                std::vector<std::string> ch;
                for (size_t c = 0; c < b.children.size(); c++) ch.push_back(Int(b.children[c]));
                s += ",\"children\":[" + Join(ch) + "]";
            }
            nodes.push_back(s + "}");
            if (b.parentIdx < 0) sceneNodes.push_back(Int(i));
        }
        if (skinning && staticUsed) { nodes.push_back("{\"name\":\"ms_static\"}"); sceneNodes.push_back(Int(Bn)); }
        int nodeBase = (int)nodes.size();
        for (size_t k = 0; k < prims.size(); k++) {
            const PrimOut& p = prims[k];
            std::string attrs = "\"POSITION\":" + Int(p.aPos) + ",\"NORMAL\":" + Int(p.aNrm) + ",\"TEXCOORD_0\":" + Int(p.aUv);
            if (p.aJ >= 0) attrs += ",\"JOINTS_0\":" + Int(p.aJ) + ",\"WEIGHTS_0\":" + Int(p.aW);
            meshes.push_back("{\"name\":\"" + p.name + "\",\"primitives\":[{\"attributes\":{" + attrs + "},\"indices\":" + Int(p.aIdx) +
                             ",\"material\":" + Int(p.material) + ",\"mode\":4}]}");
            nodes.push_back("{\"mesh\":" + Int((long)k) + (skinning ? ",\"skin\":0" : "") + ",\"name\":\"" + p.name + "\"}");
            sceneNodes.push_back(Int(nodeBase + (int)k));
        }

        // ---- materials / images JSON ----
        std::vector<std::string> mj, ij, tj;
        for (size_t i = 0; i < mats.size(); i++) {
            const MatOut& mo = mats[i];
            mj.push_back("{\"name\":\"" + mo.name + "\",\"doubleSided\":true,\"pbrMetallicRoughness\":{\"baseColorFactor\":[" +
                Num(mo.color[0]) + "," + Num(mo.color[1]) + "," + Num(mo.color[2]) + "," + Num(mo.color[3]) + "]" +
                (mo.image >= 0 ? ",\"baseColorTexture\":{\"index\":" + Int(mo.image) + "}" : "") + ",\"metallicFactor\":0,\"roughnessFactor\":1}}");
        }
        for (size_t j = 0; j < images.size(); j++) {
            ij.push_back("{\"bufferView\":" + Int(images[j].view) + ",\"mimeType\":\"" + images[j].mime + "\"}");
            tj.push_back("{\"sampler\":0,\"source\":" + Int((long)j) + "}");
        }

        // ---- JSON ----
        std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"msGltf\"},\"scene\":0,\"scenes\":[{\"nodes\":[" + Join(sceneNodes) + "]}],"
                           "\"nodes\":[" + Join(nodes) + "],\"meshes\":[" + Join(meshes) + "],\"materials\":[" + Join(mj) + "],";
        if (!images.empty())
            json += "\"images\":[" + Join(ij) + "],\"textures\":[" + Join(tj) + "],"
                    "\"samplers\":[{\"magFilter\":9729,\"minFilter\":9987,\"wrapS\":10497,\"wrapT\":10497}],";
        if (skinning) {
            std::vector<std::string> jl;
            for (int i = 0; i < skinCount; i++) jl.push_back(Int(i));
            json += "\"skins\":[{\"name\":\"skeleton\",\"inverseBindMatrices\":" + Int(ibmAcc) + ",\"joints\":[" + Join(jl) + "]}],";
        }
        if (!channels.empty())
            json += "\"animations\":[{\"name\":\"anim\",\"samplers\":[" + Join(samplers) + "],\"channels\":[" + Join(channels) + "]}],";
        json += "\"accessors\":[" + Join(accs) + "],\"bufferViews\":[" + Join(views) + "],\"buffers\":[{\"byteLength\":" + Int((long)bin.size()) + "}]}";
        while (json.size() % 4) json += ' ';

        Log("json built, writing file");
        // ---- write GLB ----
        uint32_t jsonLen = (uint32_t)json.size(), binLen = (uint32_t)bin.size();
        uint32_t total = 12 + 8 + jsonLen + 8 + binLen;
        FILE* f = fopen(path, "wb");
        if (!f) { Err((std::string("Could not open for writing:\n") + path).c_str()); return -1; }
        uint32_t hdr[3] = { 0x46546C67u, 2u, total };
        uint32_t jh[2]  = { jsonLen, 0x4E4F534Au };
        uint32_t bh[2]  = { binLen,  0x004E4942u };
        bool ok = fwrite(hdr, 4, 3, f) == 3 &&
                  fwrite(jh, 4, 2, f) == 2 && fwrite(json.data(), 1, jsonLen, f) == jsonLen &&
                  fwrite(bh, 4, 2, f) == 2 && fwrite(bin.data(), 1, binLen, f) == binLen;
        ok = (fclose(f) == 0) && ok;
        if (!ok) { Err("Write error while saving the file."); return -1; }

        Log("file written");
        // ---- bind-pose sanity check: is each bone near the vertices it controls? ----
        int nearOk = 0, nearChecked = 0;
        float diag = sqrtf((bmax[0] - bmin[0]) * (bmax[0] - bmin[0]) + (bmax[1] - bmin[1]) * (bmax[1] - bmin[1]) + (bmax[2] - bmin[2]) * (bmax[2] - bmin[2]));
        for (int i = 0; i < Bn; i++) {
            float md = -1.0f;
            for (size_t k = 0; k + 2 < bonePts[i].size(); k += 3) {
                float dx = bonePts[i][k] - bones[i].world.t[0], dy = bonePts[i][k + 1] - bones[i].world.t[1], dz = bonePts[i][k + 2] - bones[i].world.t[2];
                float dd = sqrtf(dx * dx + dy * dy + dz * dz);
                if (md < 0 || dd < md) md = dd;
            }
            if (md >= 0) { nearChecked++; if (diag > 0 && md < 0.05f * diag) nearOk++; }
        }

        char head[MAX_PATH + 600];
        snprintf(head, sizeof(head),
                 "Exported %d mesh(es), %d vertices, %d triangles (%d invalid/degenerate dropped)\n"
                 "Textures: %d embedded, %d not found, %d unsupported\n%u bytes:\n%s",
                 (int)prims.size(), totalV, totalT, skipped, texOk, texMissing, texBad, total, path);
        std::string msg = head;
        if (faceNormals) msg += "\n(" + Int(faceNormals) + " corners had no normal; face normals used)";
        if (skinning) {
            int roots = 0; for (int i = 0; i < Bn; i++) if (bones[i].parentIdx < 0) roots++;
            msg += "\n\nSkeleton: " + Int(Bn) + " joints (" + Int(roots) + " root), " + Int(multiVerts) + " vertices with multiple bone weights";
            if (staticVerts) msg += ", " + Int(staticVerts) + " vertices without a bone";
 if (exUsed || exRejected) msg += ", extra weights used on " + Int(exUsed) + " vertices" + (exRejected ? " (" + Int(exRejected) + " records looked invalid and were ignored)" : "");
            msg += "\nBind check: " + Int(nearOk) + " of " + Int(nearChecked) + " bones sit near their vertices";
            if (!channels.empty()) {
                char a[160]; snprintf(a, sizeof(a), "\nAnimation: %d channels, %.2f s at %.0f fps assumed", (int)channels.size(), animEnd, (double)ANIM_FPS);
                msg += a;
            } else msg += keysOk ? "\nAnimation: no keyframes" : "\nAnimation: keyframes could not be read, skipped (" + g_keyFail + ")";
        } else msg += "\n\nNo skeleton exported: " + boneNote;
        if (!api.msMaterial_GetTexture || !api.msMaterial_GetDiffuse || !api.msMaterial_GetName)
            msg += "\n\nSome material functions were not found; exports containing \"Material\":\n" + MsApi_ListExports(api.lib, "Material");
        if (!report.empty()) msg += "\n" + report + "\n\nTip: save the .glb in the same folder as the textures.";
        Log("done");
        if (g_log) { fclose(g_log); g_log = NULL; }
        MessageBoxA(NULL, msg.c_str(), "glTF export", (texMissing || texBad) ? (MB_OK | MB_ICONWARNING) : (MB_OK | MB_ICONINFORMATION));
        return 0;
    }

private:
    static void Err(const char* t) { MessageBoxA(NULL, t, "glTF export", MB_OK | MB_ICONERROR); }
    char szTitle[64];
};

extern "C" __declspec(dllexport) cMsPlugIn* CreatePlugIn() {
    return new CGltfPlugin();
}
