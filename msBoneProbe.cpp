// SPDX-License-Identifier: MIT
// msBoneProbe - read-only diagnostic. Writes a text report about bones, keyframes,
// vertex->bone binding, and the exports of msModelLib.dll. Exports nothing else.
#include <windows.h>
#include <commdlg.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <string>
#include <vector>
#include <map>
#include "msPlugIn.h"
#include "msLib.h"

static void P(std::string& r, const char* fmt, ...) {
    char b[1024];
    va_list a; va_start(a, fmt); vsnprintf(b, sizeof(b), fmt, a); va_end(a);
    r += b;
}
static bool Readable(const void* p, size_t n) { return p && !IsBadReadPtr(p, n); }
template <class T> static T RdAt(const unsigned char* b, size_t off) { T v; memcpy(&v, b + off, sizeof(T)); return v; }
static const unsigned char* PtrAt(const unsigned char* b, size_t off) { return (const unsigned char*)(uintptr_t)RdAt<uint32_t>(b, off); }

// ---- raw layouts (1-byte packed, from the xbdev MilkShape SDK notes) ----
// msModel: nNumMeshes@0 pMeshes@8 nNumMaterials@12 pMaterials@20 nNumBones@24 pBones@32 nFrame@36 nTotalFrames@40
// msBone (116 bytes): nFlags@0 name[32]@4 parent[32]@36 pos[3]@68 rot[3]@80
//   nPosKeys@92 pPosKeys@100 nRotKeys@104 pRotKeys@112 ; key = {float time; float v[3]} (16 bytes)
// msVertex (22 bytes): flags@0 xyz@1 u@13 v@17 boneIndex@21 (signed char)
static const size_t BONE_SIZE = 116, KEY_SIZE = 16, VERT_SIZE = 22;

struct Xf { float r[9]; float t[3]; };   // row-major rotation + translation
static Xf XfFrom(const float* e, const float* t) {   // Rz(e2)*Ry(e1)*Rx(e0), same as _SetRotationRadians
    float cr = cosf(e[0]), sr = sinf(e[0]), cp = cosf(e[1]), sp = sinf(e[1]), cy = cosf(e[2]), sy = sinf(e[2]);
    Xf x;
    x.r[0] = cp * cy; x.r[1] = sr * sp * cy - cr * sy; x.r[2] = cr * sp * cy + sr * sy;
    x.r[3] = cp * sy; x.r[4] = sr * sp * sy + cr * cy; x.r[5] = cr * sp * sy - sr * cy;
    x.r[6] = -sp;     x.r[7] = sr * cp;                x.r[8] = cr * cp;
    memcpy(x.t, t, sizeof(x.t));
    return x;
}
static Xf XfMul(const Xf& a, const Xf& b) {          // a * b
    Xf o;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++)
            o.r[i * 3 + j] = a.r[i * 3] * b.r[j] + a.r[i * 3 + 1] * b.r[3 + j] + a.r[i * 3 + 2] * b.r[6 + j];
        o.t[i] = a.r[i * 3] * b.t[0] + a.r[i * 3 + 1] * b.t[1] + a.r[i * 3 + 2] * b.t[2] + a.t[i];
    }
    return o;
}

struct BoneInfo {
    std::string name, parent;
    float pos[3], rot[3];
    int nPos = 0, nRot = 0, parentIdx = -1;
    const unsigned char *pPos = NULL, *pRot = NULL;
};

class CProbe final : public cMsPlugIn {
public:
    CProbe() { strcpy(szTitle, "Bone probe (report)"); }
    void* MS_THISCALL DtorSlot(unsigned int flags) override { if (flags & 1) delete this; return this; }
    int MS_THISCALL GetType() override { return cMsPlugIn::eTypeTool; }
    const char* MS_THISCALL GetTitle() override { return szTitle; }

    int MS_THISCALL Execute(msModel* pModel) override {
        if (!pModel) { Msg("No model pointer.", true); return -1; }
        MsApi api; char missing[512];
        if (MsApi_Load(&api, missing, sizeof(missing))) { Msg((std::string("Missing:\n") + missing).c_str(), true); return -1; }

        char path[MAX_PATH] = "msBoneProbe.txt";
        OPENFILENAMEA ofn; memset(&ofn, 0, sizeof(ofn));
        ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = GetActiveWindow();
        ofn.lpstrFilter = "Text (*.txt)\0*.txt\0"; ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
        ofn.lpstrDefExt = "txt"; ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (!GetSaveFileNameA(&ofn)) return 0;

        std::string R, S;   // R = full report, S = popup summary
        P(R, "=== msBoneProbe report ===\n\n");

        // ---- 1. exports of msModelLib.dll ----
        std::string all = MsApi_ListExports(api.lib, NULL);
        int nExp = 0; for (size_t i = 0; i < all.size(); i++) if (all[i] == '\n') nExp++;
        P(R, "[1] msModelLib.dll exports: %d names\n%s\n", nExp, all.c_str());

        static const char* cand[] = { "msModel_GetBoneCount", "msModel_GetBoneAt", "msModel_FindBoneByName",
            "msBone_GetName", "msBone_GetParentName", "msBone_GetPosition", "msBone_GetRotation",
            "msBone_GetPositionKeyCount", "msBone_GetRotationKeyCount", "msBone_GetPositionKeyAt", "msBone_GetRotationKeyAt",
            "msVertex_GetBoneIndex", "msModel_GetFrame", "msModel_GetTotalFrames", "msModel_GetAnimationFPS" };
        P(R, "[2] candidate accessor names:\n");
        for (size_t i = 0; i < sizeof(cand) / sizeof(cand[0]); i++)
            P(R, "  %-32s %s\n", cand[i], GetProcAddress(api.lib, cand[i]) ? "FOUND" : "missing");
        std::string ex1 = MsApi_ListExports(api.lib, "Ex"), ex2 = MsApi_ListExports(api.lib, "Weight");
        P(R, "  names containing \"Ex\":\n%s  names containing \"Weight\":\n%s\n", ex1.c_str(), ex2.c_str());

        // ---- 3. raw model layout check ----
        const unsigned char* mb = (const unsigned char*)pModel;
        int accMeshes = api.msModel_GetMeshCount(pModel), accMats = api.msModel_GetMaterialCount(pModel);
        if (!Readable(mb, 68)) { Msg("Model memory not readable.", true); return -1; }
        int rawMeshes = RdAt<int>(mb, 0), rawMats = RdAt<int>(mb, 12), nBones = RdAt<int>(mb, 24);
        int nFrame = RdAt<int>(mb, 36), nTotal = RdAt<int>(mb, 40);
        const unsigned char* pBones = PtrAt(mb, 32);
        bool layoutOk = rawMeshes == accMeshes && rawMats == accMats && nBones >= 0 && nBones <= 1024;
        P(R, "[3] raw model layout: meshes raw=%d api=%d, materials raw=%d api=%d, bones raw=%d, frame=%d, totalFrames=%d => %s\n\n",
          rawMeshes, accMeshes, rawMats, accMats, nBones, nFrame, nTotal, layoutOk ? "OK" : "MISMATCH");
        P(S, "Raw layout check: %s (bones=%d, frame %d/%d)\n", layoutOk ? "OK" : "MISMATCH", nBones, nFrame, nTotal);

        // ---- 4. vertex packing check + per-bone binding ----
        std::vector<int> cnt(nBones > 0 ? nBones : 0, 0);
        std::vector<std::vector<float> > pts(cnt.size());
        int vTotal = 0, vUnbound = 0, vBad = 0, packMismatch = 0;
        float bmin[3] = { 1e30f, 1e30f, 1e30f }, bmax[3] = { -1e30f, -1e30f, -1e30f };
        for (int i = 0; i < accMeshes; i++) {
            msMesh* m = api.msModel_GetMeshAt(pModel, i);
            int vc = api.msMesh_GetVertexCount(m);
            for (int j = 0; j < vc; j++) {
                msVertex* v = api.msMesh_GetVertexAt(m, j);
                const unsigned char* vb = (const unsigned char*)v;
                msVec3 p; api.msVertex_GetVertex(v, p);
                vTotal++;
                for (int k = 0; k < 3; k++) { if (p[k] < bmin[k]) bmin[k] = p[k]; if (p[k] > bmax[k]) bmax[k] = p[k]; }
                if (!Readable(vb, VERT_SIZE)) { packMismatch++; continue; }
                float rx = RdAt<float>(vb, 1), ry = RdAt<float>(vb, 5), rz = RdAt<float>(vb, 9);
                if (fabsf(rx - p[0]) > 1e-4f || fabsf(ry - p[1]) > 1e-4f || fabsf(rz - p[2]) > 1e-4f) { packMismatch++; continue; }
                int bi = (signed char)vb[21];
                if (bi == -1) vUnbound++;
                else if (bi < 0 || bi >= (int)cnt.size()) vBad++;
                else { cnt[bi]++; pts[bi].push_back(p[0]); pts[bi].push_back(p[1]); pts[bi].push_back(p[2]); }
            }
        }
        float diag = sqrtf((bmax[0] - bmin[0]) * (bmax[0] - bmin[0]) + (bmax[1] - bmin[1]) * (bmax[1] - bmin[1]) + (bmax[2] - bmin[2]) * (bmax[2] - bmin[2]));
        bool packOk = vTotal > 0 && packMismatch == 0;
        P(R, "[4] vertices: total=%d unbound(-1)=%d outOfRangeBone=%d packingMismatch=%d => packing %s; model bbox diagonal=%.3f\n\n",
          vTotal, vUnbound, vBad, packMismatch, packOk ? "OK" : "SUSPECT");
        P(S, "Vertices: %d total, %d unbound, %d bad index, packing %s\n", vTotal, vUnbound, vBad, packOk ? "OK" : "SUSPECT");

        // ---- 5. bones ----
        std::vector<BoneInfo> bones;
        int totPos = 0, totRot = 0, badBones = 0;
        float tMin = 1e30f, tMax = -1e30f;
        if (layoutOk && Readable(pBones, (size_t)nBones * BONE_SIZE)) {
            for (int i = 0; i < nBones; i++) {
                const unsigned char* b = pBones + (size_t)i * BONE_SIZE;
                BoneInfo bi; char nm[33] = { 0 }, pn[33] = { 0 };
                memcpy(nm, b + 4, 32); memcpy(pn, b + 36, 32);
                bi.name = nm; bi.parent = pn;
                memcpy(bi.pos, b + 68, 12); memcpy(bi.rot, b + 80, 12);
                bi.nPos = RdAt<int>(b, 92); bi.pPos = PtrAt(b, 100);
                bi.nRot = RdAt<int>(b, 104); bi.pRot = PtrAt(b, 112);
                if (bi.nPos < 0 || bi.nPos > 100000 || (bi.nPos && !Readable(bi.pPos, (size_t)bi.nPos * KEY_SIZE))) { bi.nPos = 0; badBones++; }
                if (bi.nRot < 0 || bi.nRot > 100000 || (bi.nRot && !Readable(bi.pRot, (size_t)bi.nRot * KEY_SIZE))) { bi.nRot = 0; badBones++; }
                totPos += bi.nPos; totRot += bi.nRot;
                bones.push_back(bi);
            }
        }
        std::map<std::string, int> byName; int dup = 0;
        for (size_t i = 0; i < bones.size(); i++) { if (byName.count(bones[i].name)) dup++; byName[bones[i].name] = (int)i; }
        int roots = 0, order = 0, orphan = 0;
        for (size_t i = 0; i < bones.size(); i++) {
            if (bones[i].parent.empty()) { roots++; continue; }
            std::map<std::string, int>::iterator it = byName.find(bones[i].parent);
            if (it == byName.end()) { orphan++; continue; }
            bones[i].parentIdx = it->second;
            if (it->second > (int)i) order++;
        }

        // world bind transforms, independent of array order
        std::vector<Xf> world(bones.size()); std::vector<char> done(bones.size(), 0);
        for (size_t pass = 0; pass <= bones.size(); pass++)
            for (size_t i = 0; i < bones.size(); i++) {
                if (done[i]) continue;
                int pi = bones[i].parentIdx;
                if (pi >= 0 && !done[pi]) continue;
                Xf loc = XfFrom(bones[i].rot, bones[i].pos);
                world[i] = pi >= 0 ? XfMul(world[pi], loc) : loc;
                done[i] = 1;
            }
        int cyc = 0, nearOk = 0, nearChecked = 0;

        P(R, "[5] bones: %d  roots=%d orphans=%d parent-after-child=%d duplicateNames=%d badKeyArrays=%d\n", (int)bones.size(), roots, orphan, order, dup, badBones);
        for (size_t i = 0; i < bones.size(); i++) {
            const BoneInfo& b = bones[i];
            if (!done[i]) { cyc++; P(R, "  bone %d \"%s\": in a parent cycle\n", (int)i, b.name.c_str()); continue; }
            float md = -1.0f;
            for (size_t k = 0; k + 2 < pts[i].size(); k += 3) {
                float dx = pts[i][k] - world[i].t[0], dy = pts[i][k + 1] - world[i].t[1], dz = pts[i][k + 2] - world[i].t[2];
                float d = sqrtf(dx * dx + dy * dy + dz * dz);
                if (md < 0 || d < md) md = d;
            }
            if (md >= 0) { nearChecked++; if (diag > 0 && md < 0.05f * diag) nearOk++; }
            P(R, "  [%d] \"%s\" parent=\"%s\"(%d) verts=%d localPos=(%.3f %.3f %.3f) localRot=(%.4f %.4f %.4f) worldOrigin=(%.3f %.3f %.3f) nearestBoundVertex=%.3f posKeys=%d rotKeys=%d\n",
              (int)i, b.name.c_str(), b.parent.c_str(), b.parentIdx, i < cnt.size() ? cnt[i] : 0,
              b.pos[0], b.pos[1], b.pos[2], b.rot[0], b.rot[1], b.rot[2], world[i].t[0], world[i].t[1], world[i].t[2], md, b.nPos, b.nRot);
        }

        // ---- 6. keyframes (all of them) ----
        P(R, "\n[6] keyframes (time, x y z):\n");
        for (size_t i = 0; i < bones.size(); i++) {
            const BoneInfo& b = bones[i];
            if (!b.nPos && !b.nRot) continue;
            P(R, "  bone [%d] \"%s\"\n", (int)i, b.name.c_str());
            for (int k = 0; k < b.nPos; k++) {
                const unsigned char* kp = b.pPos + (size_t)k * KEY_SIZE;
                float t = RdAt<float>(kp, 0); if (t < tMin) tMin = t; if (t > tMax) tMax = t;
                P(R, "    pos %3d: t=%.4f  %.4f %.4f %.4f\n", k, t, RdAt<float>(kp, 4), RdAt<float>(kp, 8), RdAt<float>(kp, 12));
            }
            for (int k = 0; k < b.nRot; k++) {
                const unsigned char* kp = b.pRot + (size_t)k * KEY_SIZE;
                float t = RdAt<float>(kp, 0); if (t < tMin) tMin = t; if (t > tMax) tMax = t;
                P(R, "    rot %3d: t=%.4f  %.4f %.4f %.4f\n", k, t, RdAt<float>(kp, 4), RdAt<float>(kp, 8), RdAt<float>(kp, 12));
            }
        }
        P(R, "\nkey totals: pos=%d rot=%d; key time range [%.4f, %.4f]; model nFrame=%d nTotalFrames=%d\n", totPos, totRot, totPos + totRot ? tMin : 0.0f, totPos + totRot ? tMax : 0.0f, nFrame, nTotal);
        P(R, "bind check: %d of %d bones with bound vertices have their origin within 5%% of model size of a bound vertex\n", nearOk, nearChecked);

        P(S, "Bones: %d (roots %d, orphans %d, parent-after-child %d, dup names %d, cycles %d)\n", (int)bones.size(), roots, orphan, order, dup, cyc);
        P(S, "Keys: %d pos + %d rot, time range [%.3f .. %.3f]\n", totPos, totRot, totPos + totRot ? tMin : 0.0f, totPos + totRot ? tMax : 0.0f);
        P(S, "Bind check (Euler convention): %d/%d bones near their vertices\n", nearOk, nearChecked);
        P(S, "msModelLib exports: %d names\nReport: %s\n\nPlease send me this report file.", nExp, path);

        FILE* f = fopen(path, "wb");
        if (!f) { Msg((std::string("Could not write ") + path).c_str(), true); return -1; }
        fwrite(R.data(), 1, R.size(), f); fclose(f);
        Msg(S.c_str(), false);
        return 0;
    }

private:
    static void Msg(const char* t, bool err) { MessageBoxA(NULL, t, "Bone probe", MB_OK | (err ? MB_ICONERROR : MB_ICONINFORMATION)); }
    char szTitle[64];
};

extern "C" __declspec(dllexport) cMsPlugIn* CreatePlugIn() { return new CProbe(); }
