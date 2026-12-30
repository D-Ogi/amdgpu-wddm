/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bench_common.h"
#include "drive_timing.h"
#include "scene_desc.h"

#include <dxgi1_6.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <numeric>
#include <sstream>

namespace nagi {

const char* RateUsage(const BenchResult& r) {
    if (r.error == "vrs_tier2_unsupported") return "unsupported";
    if (!r.ok || !r.valid) return "incomplete";
    if (r.segment.ends_with("_off")) return "off";
    if (r.segment != "diagnostic_requested" || r.coarseTiles.size() != kRateCount)
        return "unverified";
    if (r.coarseObserved) return "observed_2x2";
    return std::any_of(r.coarseTiles.begin(), r.coarseTiles.end(),
                       [](uint64_t n) { return n != 0; })
        ? "requested_but_unobserved" : "full_rate_only";
}

namespace {

static constexpr float kPi = 3.14159265358979323846f;

inline Float3 Add3(Float3 a, Float3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Float3 Sub3(Float3 a, Float3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Float3 Mul3(Float3 a, float s)  { return { a.x * s, a.y * s, a.z * s }; }
inline Float3 Lerp3(Float3 a, Float3 b, float t) {
    return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t };
}
inline float Dot3(Float3 a, Float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Float3 Cross3(Float3 a, Float3 b) {
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
inline Float3 Norm3(Float3 v) {
    const float l = std::sqrt(Dot3(v, v));
    return (l > 1e-6f) ? Mul3(v, 1.0f / l) : Float3{ 0.0f, 1.0f, 0.0f };
}

Float4 QuatSlerp(Float4 a, Float4 b, float t) {
    float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0.0f) {
        dot = -dot;
        b = { -b.x, -b.y, -b.z, -b.w };
    }
    Float4 r;
    if (dot > 0.9995f) {
        r = { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t };
    } else {
        const float th0 = std::acos(std::clamp(dot, -1.0f, 1.0f));
        const float th = th0 * t;
        const float s0 = std::cos(th) - dot * std::sin(th) / std::sin(th0);
        const float s1 = std::sin(th) / std::sin(th0);
        r = { a.x * s0 + b.x * s1, a.y * s0 + b.y * s1, a.z * s0 + b.z * s1, a.w * s0 + b.w * s1 };
    }
    const float len = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w);
    if (len > 1e-6f) {
        const float il = 1.0f / len;
        r = { r.x * il, r.y * il, r.z * il, r.w * il };
    }
    return r;
}

// Row-vector TRS matrix: local = Scale(s) * Rot(q) * Translate(t)
Mat4 MakeTRSRowVector(Float3 t, Float4 q, Float3 s) {
    const float x = q.x, y = q.y, z = q.z, w = q.w;
    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;

    Mat4 m{};
    m.m[0]  = s.x * (1.0f - 2.0f * (yy + zz));
    m.m[1]  = s.x * (2.0f * (xy + wz));
    m.m[2]  = s.x * (2.0f * (xz - wy));
    m.m[3]  = 0.0f;

    m.m[4]  = s.y * (2.0f * (xy - wz));
    m.m[5]  = s.y * (1.0f - 2.0f * (xx + zz));
    m.m[6]  = s.y * (2.0f * (yz + wx));
    m.m[7]  = 0.0f;

    m.m[8]  = s.z * (2.0f * (xz + wy));
    m.m[9]  = s.z * (2.0f * (yz - wx));
    m.m[10] = s.z * (1.0f - 2.0f * (xx + yy));
    m.m[11] = 0.0f;

    m.m[12] = t.x;
    m.m[13] = t.y;
    m.m[14] = t.z;
    m.m[15] = 1.0f;
    return m;
}

static constexpr float kHeroScale = 1.48f; // ~4.6 m tall hero idol centerpiece on stage

static constexpr Float3 kUltraDancerOff[3] = {
    {  0.00f, 0.0f,  0.00f },
    { -2.05f, 0.0f, -2.55f },
    {  5.35f, 0.0f, -0.35f },
};

double WrapDanceTime(const StudioModel& model, double timeSec) {
    const double loopDur = model.LoopDuration();
    if (loopDur <= 0.0) return 0.0;
    double t = std::fmod(timeSec, loopDur);
    if (t < 0.0) t += loopDur;
    return t;
}

void EvalStudioPose(const StudioModel& model, double timeSec,
                    Float3 worldPos, float scale, float yawRad, float mirrorY,
                    float rimBoost, float tintMix, BoneCB& out) {
    std::memset(&out, 0, sizeof(out));
    const uint32_t n = model.numJoints;
    Float3 trans[kMaxBones];
    Float4 rots[kMaxBones];
    Mat4   world[kMaxBones];

    for (uint32_t k = 0; k < n; ++k) {
        trans[k] = model.joints[k].restT;
        rots[k]  = model.joints[k].restR;
    }

    if (model.animFrames > 1 && model.animJointCount > 0) {
        if (model.packVersion >= 2 && !model.animRotQ16.empty()) {
            const double tLoop = WrapDanceTime(model, timeSec);
            const double fpos  = std::clamp(tLoop * (double)model.animFps, 0.0, (double)(model.animFrames - 1));
            const uint32_t f0  = (uint32_t)fpos;
            const uint32_t f1  = std::min(f0 + 1u, model.animFrames - 1u);
            const float frac   = (float)(fpos - (double)f0);

            if (model.transJointCount > 0 && !model.animTrans.empty()) {
                const size_t tStride = (size_t)model.transJointCount * 3;
                const float* tp0 = model.animTrans.data() + (size_t)f0 * tStride;
                const float* tp1 = model.animTrans.data() + (size_t)f1 * tStride;
                for (uint32_t j = 0; j < model.transJointCount; ++j) {
                    const uint32_t jIdx = model.transJointIds[j];
                    if (jIdx >= n) continue;
                    const Float3 a{ tp0[j * 3 + 0], tp0[j * 3 + 1], tp0[j * 3 + 2] };
                    const Float3 b{ tp1[j * 3 + 0], tp1[j * 3 + 1], tp1[j * 3 + 2] };
                    trans[jIdx] = Lerp3(a, b, frac);
                }
            }

            const size_t rStride = (size_t)model.animJointCount * 4;
            const int16_t* rp0 = model.animRotQ16.data() + (size_t)f0 * rStride;
            const int16_t* rp1 = model.animRotQ16.data() + (size_t)f1 * rStride;
            constexpr float kInvQ16 = 1.0f / 32767.0f;
            for (uint32_t j = 0; j < model.animJointCount; ++j) {
                const uint32_t jIdx = model.animJointIds[j];
                if (jIdx >= n) continue;
                const Float4 q0{ rp0[j * 4 + 0] * kInvQ16, rp0[j * 4 + 1] * kInvQ16, rp0[j * 4 + 2] * kInvQ16, rp0[j * 4 + 3] * kInvQ16 };
                const Float4 q1{ rp1[j * 4 + 0] * kInvQ16, rp1[j * 4 + 1] * kInvQ16, rp1[j * 4 + 2] * kInvQ16, rp1[j * 4 + 3] * kInvQ16 };
                rots[jIdx] = QuatSlerp(q0, q1, frac);
            }
        } else {
            const double fpos = std::fmod(std::max(0.0, timeSec) * (double)model.animFps, (double)(model.animFrames - 1));
            const uint32_t f0 = (uint32_t)fpos;
            const uint32_t f1 = (f0 + 1) % model.animFrames;
            const float frac = (float)(fpos - (double)f0);

            if (model.pelvisJointIdx < n && !model.animRootY.empty()) {
                trans[model.pelvisJointIdx].y = model.animRootY[f0] + (model.animRootY[f1] - model.animRootY[f0]) * frac;
            }
            const size_t stride = (size_t)model.animJointCount * 4;
            const float* p0 = model.animRotations.data() + (size_t)f0 * stride;
            const float* p1 = model.animRotations.data() + (size_t)f1 * stride;
            for (uint32_t j = 0; j < model.animJointCount; ++j) {
                const uint32_t jIdx = model.animJointIds[j];
                if (jIdx >= n) continue;
                const Float4 q0{ p0[j * 4 + 0], p0[j * 4 + 1], p0[j * 4 + 2], p0[j * 4 + 3] };
                const Float4 q1{ p1[j * 4 + 0], p1[j * 4 + 1], p1[j * 4 + 2], p1[j * 4 + 3] };
                rots[jIdx] = QuatSlerp(q0, q1, frac);
            }
        }
    }

    for (uint32_t ti = 0; ti < n; ++ti) {
        const uint32_t k = model.topoOrder[ti];
        const Mat4 local = MakeTRSRowVector(trans[k], rots[k], model.joints[k].restS);
        const int32_t p = model.joints[k].parent;
        world[k] = (p < 0) ? local : MultiplyMatrix(local, world[p]);
    }

    for (uint32_t k = 0; k < n; ++k) {
        const Mat4 sk = MultiplyMatrix(model.joints[k].ibm, world[k]);
        out.boneCols[k * 3 + 0] = { sk.m[0], sk.m[4], sk.m[8],  sk.m[12] };
        out.boneCols[k * 3 + 1] = { sk.m[1], sk.m[5], sk.m[9],  sk.m[13] };
        out.boneCols[k * 3 + 2] = { sk.m[2], sk.m[6], sk.m[10], sk.m[14] };
    }
    out.nagiTransform = { worldPos.x, worldPos.y, worldPos.z, scale };
    out.nagiParams    = { yawRad, mirrorY, rimBoost, tintMix };

    Float3 pelvisDelta{ 0.0f, 0.0f, 0.0f };
    if (model.pelvisJointIdx < n) {
        const Mat4& pw = world[model.pelvisJointIdx];
        const Float3& rt = model.joints[model.pelvisJointIdx].restT;
        pelvisDelta = { pw.m[12] - rt.x, pw.m[13] - rt.y, pw.m[14] - rt.z };
    }
    out.boundsOffset = { pelvisDelta.x, pelvisDelta.y, pelvisDelta.z, 1.65f };
}

void PackHudLine(HudCB& cb, int lineIdx, const char* text) {
    char buf[32];
    std::memset(buf, ' ', sizeof(buf));
    size_t len = text ? std::strlen(text) : 0;
    if (len > 32) len = 32;
    for (size_t i = 0; i < len; ++i) {
        char c = text[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        buf[i] = c;
    }
    const int base = lineIdx * 8;
    for (int w = 0; w < 8; ++w) {
        cb.chars[base + w] =
            ((uint32_t)(uint8_t)buf[w * 4 + 0]) |
            ((uint32_t)(uint8_t)buf[w * 4 + 1] << 8) |
            ((uint32_t)(uint8_t)buf[w * 4 + 2] << 16) |
            ((uint32_t)(uint8_t)buf[w * 4 + 3] << 24);
    }
}

inline uint32_t RotR32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

} // namespace

// ---- Shared Matrix & Camera Math ----

Mat4 BuildViewMatrixWithRoll(Float3 eye, Float3 target, float rollDeg) {
    const Float3 fwd = Norm3(Sub3(target, eye));
    const Float3 worldUp = (std::fabs(fwd.y) > 0.995f) ? Float3{ 0.0f, 0.0f, -1.0f } : Float3{ 0.0f, 1.0f, 0.0f };
    const Float3 level = Norm3(Cross3(fwd, worldUp));
    const Float3 above = Cross3(level, fwd);
    const float roll = rollDeg * (kPi / 180.0f);
    const float cr = std::cos(roll);
    const float sr = std::sin(roll);
    const Float3 right = Add3(Mul3(level, cr), Mul3(above, -sr));
    const Float3 up    = Add3(Mul3(above, cr), Mul3(level,  sr));
    Mat4 m{};
    m.m[0]  = right.x; m.m[1]  = up.x; m.m[2]  = fwd.x; m.m[3]  = 0.0f;
    m.m[4]  = right.y; m.m[5]  = up.y; m.m[6]  = fwd.y; m.m[7]  = 0.0f;
    m.m[8]  = right.z; m.m[9]  = up.z; m.m[10] = fwd.z; m.m[11] = 0.0f;
    m.m[12] = -Dot3(right, eye);
    m.m[13] = -Dot3(up,    eye);
    m.m[14] = -Dot3(fwd,   eye);
    m.m[15] = 1.0f;
    return m;
}

Mat4 BuildViewMatrix(Float3 eye, Float3 target) {
    return BuildViewMatrixWithRoll(eye, target, 0.0f);
}

Mat4 BuildPerspectiveMatrix(float fovYRad, float aspect, float zn, float zf) {
    const float ys = 1.0f / std::tan(fovYRad * 0.5f);
    const float xs = ys / aspect;
    const float q  = zf / (zf - zn);
    Mat4 m{};
    m.m[0]  = xs;
    m.m[5]  = ys;
    m.m[10] = q;
    m.m[11] = 1.0f;
    m.m[14] = -zn * q;
    return m;
}

Mat4 MultiplyMatrix(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            r.m[i * 4 + j] =
                a.m[i * 4 + 0] * b.m[0 * 4 + j] +
                a.m[i * 4 + 1] * b.m[1 * 4 + j] +
                a.m[i * 4 + 2] * b.m[2 * 4 + j] +
                a.m[i * 4 + 3] * b.m[3 * 4 + j];
        }
    }
    return r;
}

bool InvertMatrix(const Mat4& in, Mat4& out) {
    const float* m = in.m;
    float inv[16];
    inv[0]  =  m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4]  = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8]  =  m[4]*m[9]*m[15]  - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14]  + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
    inv[1]  = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5]  =  m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9]  = -m[0]*m[9]*m[15]  + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] =  m[0]*m[9]*m[14]  - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
    inv[2]  =  m[1]*m[6]*m[15]  - m[1]*m[7]*m[14]  - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7]  - m[13]*m[3]*m[6];
    inv[6]  = -m[0]*m[6]*m[15]  + m[0]*m[7]*m[14]  + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7]  + m[12]*m[3]*m[6];
    inv[10] =  m[0]*m[5]*m[15]  - m[0]*m[7]*m[13]  - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7]  - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14]  + m[0]*m[6]*m[13]  + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6]  + m[12]*m[2]*m[5];
    inv[3]  = -m[1]*m[6]*m[11]  + m[1]*m[7]*m[10]  + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7]   + m[9]*m[3]*m[6];
    inv[7]  =  m[0]*m[6]*m[11]  - m[0]*m[7]*m[10]  - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7]   - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11]  + m[0]*m[7]*m[9]   + m[4]*m[1]*m[11] - m[4]*m[3]*m[9]  - m[8]*m[1]*m[7]   + m[8]*m[3]*m[5];
    inv[15] =  m[0]*m[5]*m[10]  - m[0]*m[6]*m[9]   - m[4]*m[1]*m[10] + m[4]*m[2]*m[9]  + m[8]*m[1]*m[6]   - m[8]*m[2]*m[5];
    const float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    if (std::fabs(det) < 1e-12f) return false;
    const float id = 1.0f / det;
    for (int i = 0; i < 16; ++i) out.m[i] = inv[i] * id;
    return true;
}

void SetFrameCamera(FrameCB& cb, Float3 eye, Float3 target, float fovDeg, uint32_t width, uint32_t height) {
    const float aspect = (height > 0) ? ((float)width / (float)height) : (16.0f / 9.0f);
    const Mat4 vp = MultiplyMatrix(BuildViewMatrix(eye, target), BuildPerspectiveMatrix(fovDeg * kPi / 180.0f, aspect, 0.15f, 320.0f));
    Mat4 ivp{};
    InvertMatrix(vp, ivp);
    std::memcpy(cb.viewProj, vp.m, sizeof(float) * 16);
    std::memcpy(cb.invViewProj, ivp.m, sizeof(float) * 16);
    cb.camPosTime = { eye.x, eye.y, eye.z, cb.camPosTime.w };
}

uint32_t GetCubemapSize(Preset preset) {
    switch (preset) {
    case Preset::Low:    return 256u;
    case Preset::Medium: return 256u;
    case Preset::High:   return 384u;
    case Preset::Ultra:  return 512u;
    default:             return 384u;
    }
}

void BuildCubemapFaceConstants(const FrameCB& mainCb, uint32_t cubeSize, FrameCB outFaces[6]) {
    if (mainCb.displayParams.w >= 0.5f) {
        BuildStreetCubemapFaceConstants(mainCb, cubeSize, outFaces);
    } else {
        BuildConcertCubemapFaceConstants(mainCb, cubeSize, outFaces);
    }
}

// ---- Studio Model Loader & Bone Skinning ----

bool LoadStudioModel(const std::string& path, StudioModel& out, std::string& outErr) {
    out = StudioModel{};
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        outErr = "Cannot open studio pack: " + path;
        return false;
    }

    char magic[8]{};
    if (!ifs.read(magic, 8)) {
        outErr = "Invalid nagi_studio.npack header";
        return false;
    }
    ifs.seekg(0, std::ios::beg);

    uint32_t numVerts = 0, numIndices = 0, camFrames = 0;

    if (std::memcmp(magic, "NAGIPK02", 8) == 0) {
        struct PackHeaderV2 {
            char     magic[8];
            uint32_t version;
            uint32_t numVerts;
            uint32_t numIndices;
            uint32_t numJoints;
            uint32_t atlasSize;
            uint32_t animFrames;
            uint32_t animJointCount;
            uint32_t transJointCount;
            uint32_t pelvisJointIdx;
            float    animFps;
            uint32_t camFrames;
            float    followLift;
            float    followDistance;
            float    danceScale;
            float    songDuration;
            uint32_t flags;
        } hdr{};
        static_assert(sizeof(PackHeaderV2) == 72, "PackHeaderV2 must be 72 bytes");
        if (!ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr)) || hdr.version != 2) {
            outErr = "Invalid NAGIPK02 header";
            return false;
        }
        if (hdr.numJoints == 0 || hdr.numJoints > kMaxBones || hdr.atlasSize == 0 ||
            hdr.numVerts == 0 || hdr.numIndices == 0) {
            outErr = "Corrupt NAGIPK02 counts";
            return false;
        }
        out.packVersion     = 2;
        out.atlasSize       = hdr.atlasSize;
        out.numJoints       = hdr.numJoints;
        out.animFrames      = hdr.animFrames;
        out.animJointCount  = hdr.animJointCount;
        out.transJointCount = hdr.transJointCount;
        out.pelvisJointIdx  = hdr.pelvisJointIdx;
        out.animFps         = hdr.animFps;
        out.followLift      = hdr.followLift;
        out.followDistance  = hdr.followDistance;
        out.danceScale      = hdr.danceScale;
        out.songDuration    = hdr.songDuration;
        numVerts            = hdr.numVerts;
        numIndices          = hdr.numIndices;
        camFrames           = hdr.camFrames;

        out.topoOrder.resize(hdr.numJoints);
        ifs.read(reinterpret_cast<char*>(out.topoOrder.data()), (std::streamsize)(out.topoOrder.size() * sizeof(uint16_t)));

        out.joints.resize(hdr.numJoints);
        for (uint32_t k = 0; k < hdr.numJoints; ++k) {
            StudioJoint& j = out.joints[k];
            ifs.read(reinterpret_cast<char*>(&j.parent), sizeof(int32_t));
            ifs.read(reinterpret_cast<char*>(&j.restT), sizeof(Float3));
            ifs.read(reinterpret_cast<char*>(&j.restR), sizeof(Float4));
            ifs.read(reinterpret_cast<char*>(&j.restS), sizeof(Float3));
            ifs.read(reinterpret_cast<char*>(j.ibm.m), sizeof(float) * 16);
        }

        out.animJointIds.resize(hdr.animJointCount);
        ifs.read(reinterpret_cast<char*>(out.animJointIds.data()), (std::streamsize)(out.animJointIds.size() * sizeof(uint16_t)));

        out.transJointIds.resize(hdr.transJointCount);
        ifs.read(reinterpret_cast<char*>(out.transJointIds.data()), (std::streamsize)(out.transJointIds.size() * sizeof(uint16_t)));

        out.animTrans.resize((size_t)hdr.animFrames * hdr.transJointCount * 3);
        ifs.read(reinterpret_cast<char*>(out.animTrans.data()), (std::streamsize)(out.animTrans.size() * sizeof(float)));

        out.animRotQ16.resize((size_t)hdr.animFrames * hdr.animJointCount * 4);
        ifs.read(reinterpret_cast<char*>(out.animRotQ16.data()), (std::streamsize)(out.animRotQ16.size() * sizeof(int16_t)));

        out.camFrames.resize(camFrames);
        ifs.read(reinterpret_cast<char*>(out.camFrames.data()), (std::streamsize)(out.camFrames.size() * sizeof(StudioCameraFrame)));
    } else if (std::memcmp(magic, "NAGIPK01", 8) == 0) {
        struct PackHeaderV1 {
            char     magic[8];
            uint32_t version;
            uint32_t numVerts;
            uint32_t numIndices;
            uint32_t numJoints;
            uint32_t atlasSize;
            uint32_t animFrames;
            uint32_t animJointCount;
            uint32_t pelvisJointIdx;
            float    animFps;
            uint32_t pad;
        } hdr{};
        static_assert(sizeof(PackHeaderV1) == 48, "PackHeaderV1 must be 48 bytes");
        if (!ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr)) || hdr.version != 1) {
            outErr = "Invalid NAGIPK01 header";
            return false;
        }
        if (hdr.numJoints == 0 || hdr.numJoints > kMaxBones || hdr.atlasSize == 0 ||
            hdr.numVerts == 0 || hdr.numIndices == 0) {
            outErr = "Corrupt NAGIPK01 counts";
            return false;
        }
        out.packVersion    = 1;
        out.atlasSize      = hdr.atlasSize;
        out.numJoints      = hdr.numJoints;
        out.animFrames     = hdr.animFrames;
        out.animJointCount = hdr.animJointCount;
        out.pelvisJointIdx = hdr.pelvisJointIdx;
        out.animFps        = hdr.animFps;
        numVerts           = hdr.numVerts;
        numIndices         = hdr.numIndices;

        out.topoOrder.resize(hdr.numJoints);
        ifs.read(reinterpret_cast<char*>(out.topoOrder.data()), (std::streamsize)(out.topoOrder.size() * sizeof(uint16_t)));

        out.joints.resize(hdr.numJoints);
        for (uint32_t k = 0; k < hdr.numJoints; ++k) {
            StudioJoint& j = out.joints[k];
            ifs.read(reinterpret_cast<char*>(&j.parent), sizeof(int32_t));
            ifs.read(reinterpret_cast<char*>(&j.restT), sizeof(Float3));
            ifs.read(reinterpret_cast<char*>(&j.restR), sizeof(Float4));
            ifs.read(reinterpret_cast<char*>(&j.restS), sizeof(Float3));
            ifs.read(reinterpret_cast<char*>(j.ibm.m), sizeof(float) * 16);
        }

        out.animJointIds.resize(hdr.animJointCount);
        ifs.read(reinterpret_cast<char*>(out.animJointIds.data()), (std::streamsize)(out.animJointIds.size() * sizeof(uint16_t)));

        out.animRootY.resize(hdr.animFrames);
        ifs.read(reinterpret_cast<char*>(out.animRootY.data()), (std::streamsize)(out.animRootY.size() * sizeof(float)));

        out.animRotations.resize((size_t)hdr.animFrames * hdr.animJointCount * 4);
        ifs.read(reinterpret_cast<char*>(out.animRotations.data()), (std::streamsize)(out.animRotations.size() * sizeof(float)));
    } else {
        outErr = "Unsupported nagi_studio.npack magic";
        return false;
    }

    out.vertices.resize(numVerts);
    ifs.read(reinterpret_cast<char*>(out.vertices.data()), (std::streamsize)(out.vertices.size() * sizeof(NagiVertex)));

    out.indices.resize(numIndices);
    ifs.read(reinterpret_cast<char*>(out.indices.data()), (std::streamsize)(out.indices.size() * sizeof(uint32_t)));

    out.atlasRgba.resize((size_t)out.atlasSize * out.atlasSize * 4);
    ifs.read(reinterpret_cast<char*>(out.atlasRgba.data()), (std::streamsize)out.atlasRgba.size());

    if (!ifs.good()) {
        outErr = "Truncated nagi_studio.npack file";
        return false;
    }

    // Build greedy sequential meshlets (<= 64 verts, <= 126 prims)
    out.meshlets.clear();
    out.meshletVerts.clear();
    out.meshletPrims.clear();
    const size_t triCount = out.indices.size() / 3;
    const uint32_t vertLimit = (uint32_t)out.vertices.size();
    out.meshlets.reserve(triCount / 90 + 1);
    out.meshletVerts.reserve(out.vertices.size() * 2);
    out.meshletPrims.reserve(triCount);

    uint32_t curVerts[kMeshletMaxVerts];
    uint32_t curPrims[kMeshletMaxPrims];
    uint32_t curVertCount = 0;
    uint32_t curPrimCount = 0;

    auto flushMeshlet = [&]() {
        if (curPrimCount == 0 || curVertCount == 0) {
            curVertCount = 0;
            curPrimCount = 0;
            return;
        }
        const Float3 p0 = out.vertices[curVerts[0]].pos;
        Float3 minP = p0, maxP = p0;
        for (uint32_t k = 1; k < curVertCount; ++k) {
            const Float3 p = out.vertices[curVerts[k]].pos;
            minP.x = std::min(minP.x, p.x); minP.y = std::min(minP.y, p.y); minP.z = std::min(minP.z, p.z);
            maxP.x = std::max(maxP.x, p.x); maxP.y = std::max(maxP.y, p.y); maxP.z = std::max(maxP.z, p.z);
        }
        const Float3 center{
            0.5f * (minP.x + maxP.x),
            0.5f * (minP.y + maxP.y),
            0.5f * (minP.z + maxP.z)
        };
        float maxDistSq = 0.0f;
        for (uint32_t k = 0; k < curVertCount; ++k) {
            const Float3 d = Sub3(out.vertices[curVerts[k]].pos, center);
            const float d2 = Dot3(d, d);
            if (d2 > maxDistSq) maxDistSq = d2;
        }
        const float radius = std::sqrt(maxDistSq) * 1.45f + 0.35f;

        StudioMeshlet ml{};
        ml.vertOffset = (uint32_t)out.meshletVerts.size();
        ml.vertCount  = curVertCount;
        ml.primOffset = (uint32_t)out.meshletPrims.size();
        ml.primCount  = curPrimCount;
        ml.bounds     = { center.x, center.y, center.z, radius };

        out.meshletVerts.insert(out.meshletVerts.end(), curVerts, curVerts + curVertCount);
        out.meshletPrims.insert(out.meshletPrims.end(), curPrims, curPrims + curPrimCount);
        out.meshlets.push_back(ml);

        curVertCount = 0;
        curPrimCount = 0;
    };

    auto findLocalVert = [&](uint32_t gv) -> uint32_t {
        for (uint32_t k = 0; k < curVertCount; ++k) {
            if (curVerts[k] == gv) return k;
        }
        return UINT32_MAX;
    };

    for (size_t t = 0; t < triCount; ++t) {
        const uint32_t g0 = out.indices[t * 3 + 0];
        const uint32_t g1 = out.indices[t * 3 + 1];
        const uint32_t g2 = out.indices[t * 3 + 2];
        if (g0 >= vertLimit || g1 >= vertLimit || g2 >= vertLimit) continue;

        uint32_t l0 = findLocalVert(g0);
        uint32_t l1 = findLocalVert(g1);
        uint32_t l2 = findLocalVert(g2);

        uint32_t need = 0;
        if (l0 == UINT32_MAX) need++;
        if (l1 == UINT32_MAX && g1 != g0) need++;
        if (l2 == UINT32_MAX && g2 != g0 && g2 != g1) need++;

        if (curPrimCount >= kMeshletMaxPrims || (curVertCount + need) > kMeshletMaxVerts) {
            flushMeshlet();
            l0 = l1 = l2 = UINT32_MAX;
        }

        if (l0 == UINT32_MAX) { l0 = curVertCount; curVerts[curVertCount++] = g0; }
        if (g1 == g0) {
            l1 = l0;
        } else if (l1 == UINT32_MAX) {
            l1 = curVertCount; curVerts[curVertCount++] = g1;
        }
        if (g2 == g0) {
            l2 = l0;
        } else if (g2 == g1) {
            l2 = l1;
        } else if (l2 == UINT32_MAX) {
            l2 = curVertCount; curVerts[curVertCount++] = g2;
        }

        curPrims[curPrimCount++] = (l0 & 0xFFu) | ((l1 & 0xFFu) << 8u) | ((l2 & 0xFFu) << 16u);
    }
    flushMeshlet();

    out.loaded = true;
    return true;
}

uint32_t BuildStudioBoneDraws(const StudioModel& model, Preset preset, double timeSec,
                              BoneCB outDraws[kMaxNagiDraws], bool meshletView) {
    if (!model.loaded) return 0;
    const Float4 mp = { (float)model.meshlets.size(), meshletView ? 1.0f : 0.0f, 0.0f, 0.0f };
    uint32_t count = 0;
    if (preset == Preset::Ultra) {
        EvalStudioPose(model, timeSec, kUltraDancerOff[0], kHeroScale,         0.0f, -1.0f, 1.0f,  0.0f,  outDraws[0]);
        EvalStudioPose(model, timeSec, kUltraDancerOff[1], kHeroScale * 0.92f, 0.0f, -1.0f, 1.25f, 0.08f, outDraws[1]);
        EvalStudioPose(model, timeSec, kUltraDancerOff[2], kHeroScale * 0.95f, 0.0f, -1.0f, 1.25f, 0.06f, outDraws[2]);

        EvalStudioPose(model, timeSec, kUltraDancerOff[0], kHeroScale,         0.0f,  1.0f, 1.0f,  0.0f,  outDraws[3]);
        EvalStudioPose(model, timeSec, kUltraDancerOff[1], kHeroScale * 0.92f, 0.0f,  1.0f, 1.25f, 0.08f, outDraws[4]);
        EvalStudioPose(model, timeSec, kUltraDancerOff[2], kHeroScale * 0.95f, 0.0f,  1.0f, 1.25f, 0.06f, outDraws[5]);
        count = 6;
    } else {
        EvalStudioPose(model, timeSec, { 0.0f, 0.0f, 0.0f }, kHeroScale, 0.0f, -1.0f, 1.0f, 0.0f, outDraws[0]);
        EvalStudioPose(model, timeSec, { 0.0f, 0.0f, 0.0f }, kHeroScale, 0.0f,  1.0f, 1.0f, 0.0f, outDraws[1]);
        count = 2;
    }
    for (uint32_t i = 0; i < count; ++i) {
        outDraws[i].meshParams = mp;
    }
    return count;
}

// ---- HUD ----

void BuildHudConstants(ApiKind api, Preset preset, uint32_t width, uint32_t height,
                       const char* gpuName, double liveFps, double liveMs, double low1Fps,
                       uint64_t trisPerFrame, double progress01, bool enabled,
                       const float* spark64, HudCB& out, const char* smTag) {
    (void)height;
    std::memset(&out, 0, sizeof(out));
    const float scale = (width >= 1920) ? 1.25f : 1.0f;
    out.hudRect = { 20.0f * scale, 20.0f * scale, 430.0f * scale, 152.0f * scale };

    float maxMs = 16.7f;
    if (spark64) {
        for (int i = 0; i < 64; ++i) if (spark64[i] > maxMs) maxMs = spark64[i];
        maxMs = std::min(std::max(maxMs * 1.2f, 4.0f), 100.0f);
        for (int i = 0; i < 16; ++i) {
            out.spark[i] = { spark64[i * 4 + 0], spark64[i * 4 + 1], spark64[i * 4 + 2], spark64[i * 4 + 3] };
        }
    }
    out.hudFlags = { enabled ? 1.0f : 0.0f, (float)std::clamp(progress01, 0.0, 1.0), maxMs, (float)(uint32_t)api };

    switch (api) {
    case ApiKind::D3D11:  out.accentColor = { 0.15f, 0.85f, 1.00f, 0.80f }; break;
    case ApiKind::D3D12:  out.accentColor = { 0.25f, 1.00f, 0.58f, 0.80f }; break;
    case ApiKind::Vulkan: out.accentColor = { 1.00f, 0.28f, 0.42f, 0.80f }; break;
    }

    const char* tag = (smTag && smTag[0]) ? smTag : "SM5.0";
    char l0[64], l1[64], l2[64], l3[64];
    std::snprintf(l0, sizeof(l0), "NAGI BENCH // %s %s", ApiName(api), tag);
    std::snprintf(l1, sizeof(l1), "FPS %6.1f  MS %5.2f  1%% %5.1f", liveFps, liveMs, low1Fps);
    std::snprintf(l2, sizeof(l2), "%ux%u %s %.2fM TRIS", width, height, PresetName(preset), (double)trisPerFrame / 1e6);
    std::snprintf(l3, sizeof(l3), "%.32s", gpuName ? gpuName : "GPU");
    PackHudLine(out, 0, l0);
    PackHudLine(out, 1, l1);
    PackHudLine(out, 2, l2);
    PackHudLine(out, 3, l3);
}

void SetHudLine(HudCB& cb, int line, const char* text) {
    PackHudLine(cb, line, text);
}

// ---- BMP Writers ----

bool SaveBmpBGRA(const std::string& path, uint32_t width, uint32_t height, const uint8_t* bgra, uint32_t rowPitch) {
    if (!bgra || width == 0 || height == 0) return false;
    const uint32_t dstStride = width * 4;
    const uint32_t pixelBytes = dstStride * height;
    uint8_t header[54]{};
    header[0] = 'B'; header[1] = 'M';
    const uint32_t fileSize = 54 + pixelBytes;
    std::memcpy(header + 2, &fileSize, 4);
    const uint32_t offBits = 54;
    std::memcpy(header + 10, &offBits, 4);
    const uint32_t dibSize = 40;
    std::memcpy(header + 14, &dibSize, 4);
    const int32_t w = (int32_t)width, h = -(int32_t)height;
    std::memcpy(header + 18, &w, 4);
    std::memcpy(header + 22, &h, 4);
    const uint16_t planes = 1, bpp = 32;
    std::memcpy(header + 26, &planes, 2);
    std::memcpy(header + 28, &bpp, 2);
    std::memcpy(header + 34, &pixelBytes, 4);

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(header), 54);
    for (uint32_t y = 0; y < height; ++y) {
        ofs.write(reinterpret_cast<const char*>(bgra + (size_t)y * rowPitch), dstStride);
    }
    return ofs.good();
}

bool SaveBmpRGBA(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgba, uint32_t rowPitch) {
    if (!rgba || width == 0 || height == 0) return false;
    std::vector<uint8_t> tmp((size_t)width * height * 4);
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* src = rgba + (size_t)y * rowPitch;
        uint8_t* dst = tmp.data() + (size_t)y * width * 4;
        for (uint32_t x = 0; x < width; ++x) {
            dst[x * 4 + 0] = src[x * 4 + 2];
            dst[x * 4 + 1] = src[x * 4 + 1];
            dst[x * 4 + 2] = src[x * 4 + 0];
            dst[x * 4 + 3] = 255;
        }
    }
    return SaveBmpBGRA(path, width, height, tmp.data(), width * 4);
}

// ---- Stats (Legacy frame-count + time-weighted 1% low) ----

FrameStats ComputeFrameStats(const std::vector<double>& frameTimesMs, double elapsedSeconds) {
    FrameStats st{};
    if (frameTimesMs.empty()) return st;
    st.measuredFrames = (uint32_t)frameTimesMs.size();
    const double sumMs = std::accumulate(frameTimesMs.begin(), frameTimesMs.end(), 0.0);
    st.avgMs = sumMs / (double)st.measuredFrames;
    st.avgFps = (elapsedSeconds > 0.0) ? ((double)st.measuredFrames / elapsedSeconds)
                                       : ((st.avgMs > 0.0) ? (1000.0 / st.avgMs) : 0.0);

    std::vector<double> sorted = frameTimesMs;
    std::sort(sorted.begin(), sorted.end());
    st.minMs = sorted.front();
    st.maxMs = sorted.back();

    auto pct = [&](double p) -> double {
        const size_t idx = std::min((size_t)(p * (double)(sorted.size() - 1)), sorted.size() - 1);
        return sorted[idx];
    };
    st.p50Ms = pct(0.50);
    st.p95Ms = pct(0.95);
    st.p99Ms = pct(0.99);

    // Legacy frame-count 1% and 0.1% lows (100% unchanged from frozen nagi-bench)
    auto lowPctFps = [&](double frac) -> double {
        const size_t count = std::max<size_t>(1, (size_t)std::ceil((double)sorted.size() * frac));
        double worstSum = 0.0;
        for (size_t i = sorted.size() - count; i < sorted.size(); ++i) worstSum += sorted[i];
        const double worstAvgMs = worstSum / (double)count;
        return (worstAvgMs > 0.0) ? (1000.0 / worstAvgMs) : 0.0;
    };
    st.low1PctFps  = lowPctFps(0.01);
    st.low01PctFps = lowPctFps(0.001);

    // Time-weighted 1% low: descend from worst frame until worstSumMs >= 0.01 * totalMeasuredMs.
    const double targetMs = 0.01 * sumMs;
    double worstSumMs = 0.0;
    size_t worstCount = 0;
    for (auto it = sorted.rbegin(); it != sorted.rend(); ++it) {
        worstSumMs += *it;
        ++worstCount;
        if (worstSumMs >= targetMs) break;
    }
    st.low1PctTimeFps = (worstSumMs > 0.0) ? (1000.0 * (double)worstCount / worstSumMs) : 0.0;
    return st;
}

void ComputeStats(BenchResult& res) {
    if (res.frameTimesMs.empty()) return;
    const FrameStats st = ComputeFrameStats(res.frameTimesMs, res.elapsedSeconds);
    res.measuredFrames = st.measuredFrames;
    res.avgFps         = st.avgFps;
    res.avgMs          = st.avgMs;
    res.minMs          = st.minMs;
    res.maxMs          = st.maxMs;
    res.p50Ms          = st.p50Ms;
    res.p95Ms          = st.p95Ms;
    res.p99Ms          = st.p99Ms;
    res.low1PctFps     = st.low1PctFps;
    res.low1PctTimeFps = st.low1PctTimeFps;
    res.low01PctFps    = st.low01PctFps;
}

void ComputeSceneStats(SceneResult& res) {
    if (res.frameTimesMs.empty()) return;
    const FrameStats st = ComputeFrameStats(res.frameTimesMs, res.elapsedSeconds);
    res.measuredFrames = st.measuredFrames;
    res.avgFps         = st.avgFps;
    res.avgMs          = st.avgMs;
    res.minMs          = st.minMs;
    res.maxMs          = st.maxMs;
    res.p50Ms          = st.p50Ms;
    res.p95Ms          = st.p95Ms;
    res.p99Ms          = st.p99Ms;
    res.low1PctFps     = st.low1PctFps;
    res.low1PctTimeFps = st.low1PctTimeFps;
    res.low01PctFps    = st.low01PctFps;
}

void FinalizeSceneStatus(SceneResult& scene, const std::string& error, bool cancelled) {
    if (!error.empty()) {
        scene.status = "failed";
        scene.valid = false;
        if (scene.invalidReason.empty()) scene.invalidReason = error;
    } else {
        if (cancelled && scene.valid) {
            scene.valid = false;
            scene.invalidReason = "user_cancelled";
        }
        scene.status = scene.valid ? "ok" : "invalid";
    }
}

void FinalizeSuiteValidity(BenchResult& res) {
    double totalMeasuredElapsed = 0.0;
    bool hasStub = false;
    bool hasRealFailure = false;
    std::string realFailureReason;

    for (const auto& sr : res.scenes) {
        if (sr.status == "stub") {
            hasStub = true;
            continue;
        }
        totalMeasuredElapsed += sr.elapsedSeconds;
        if (!sr.valid && !hasRealFailure) {
            hasRealFailure = true;
            realFailureReason = sr.invalidReason;
        }
    }

    if (hasRealFailure) {
        res.valid = false;
        res.invalidReason = realFailureReason;
    } else if (!res.error.empty()) {
        res.valid = false;
        res.invalidReason = res.error;
    } else if (hasStub) {
        res.valid = false;
        res.invalidReason = "contains_stub_scenes";
    } else {
        res.valid = true;
        res.invalidReason.clear();
    }

    res.elapsedSeconds = std::max(totalMeasuredElapsed, 0.001);
}

uint64_t EstimateGeometryBytes(const SceneGeometry& geom, const StudioModel* studio) {
    uint64_t bytes = 0;
    bytes += (uint64_t)geom.vertices.size() * sizeof(Vertex);
    bytes += (uint64_t)geom.indices.size() * sizeof(uint32_t);
    bytes += (uint64_t)geom.solidInstances.size() * sizeof(InstanceData);
    bytes += (uint64_t)geom.particleInstances.size() * sizeof(InstanceData);
    if (studio && studio->loaded) {
        bytes += (uint64_t)studio->vertices.size() * sizeof(NagiVertex);
        bytes += (uint64_t)studio->indices.size() * sizeof(uint32_t);
        bytes += (uint64_t)studio->meshlets.size() * sizeof(StudioMeshlet);
        bytes += (uint64_t)studio->meshletVerts.size() * sizeof(uint32_t);
        bytes += (uint64_t)studio->meshletPrims.size() * sizeof(uint32_t);
        bytes += (uint64_t)studio->atlasRgba.size();
    }
    return bytes;
}

// ---- Deterministic SHA-256 & suite_hash ----

std::string ComputeSha256Hex(const void* data, size_t size) {
    static constexpr uint32_t kRound[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };

    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    const auto* src = static_cast<const uint8_t*>(data);
    const uint64_t bitLen = (uint64_t)size * 8ull;
    const size_t padLen = ((size + 9u + 63u) / 64u) * 64u;
    std::vector<uint8_t> msg(padLen, 0u);
    if (size > 0 && src) std::memcpy(msg.data(), src, size);
    msg[size] = 0x80u;
    for (int i = 0; i < 8; ++i) {
        msg[padLen - 1u - (size_t)i] = (uint8_t)((bitLen >> (i * 8)) & 0xFFu);
    }

    for (size_t off = 0; off < padLen; off += 64u) {
        uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            const size_t b = off + (size_t)i * 4u;
            w[i] = ((uint32_t)msg[b] << 24) | ((uint32_t)msg[b + 1] << 16) |
                   ((uint32_t)msg[b + 2] << 8) | (uint32_t)msg[b + 3];
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = RotR32(w[i - 15], 7) ^ RotR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = RotR32(w[i - 2], 17) ^ RotR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = RotR32(e, 6) ^ RotR32(e, 11) ^ RotR32(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = hh + S1 + ch + kRound[i] + w[i];
            const uint32_t S0 = RotR32(a, 2) ^ RotR32(a, 13) ^ RotR32(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;

            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    char hex[65]{};
    for (int i = 0; i < 8; ++i) {
        std::snprintf(hex + i * 8, 9, "%08x", h[i]);
    }
    return std::string(hex, 64u);
}

std::string ComputeSuiteHash(BenchMode mode, uint32_t width, uint32_t height, Preset preset,
                             const std::string& shaderModel,
                             const std::vector<SceneResult>& scenes) {
    std::ostringstream oss;
    oss << "nagi_suite_v1"
        << "|mode=" << BenchModeName(mode)
        << "|res=" << width << "x" << height
        << "|preset=" << PresetName(preset)
        << "|sm=" << shaderModel;

    size_t tableCount = 0;
    const SceneDesc* table = GetSceneTable(tableCount);
    for (const auto& sr : scenes) {
        double nominalDur = 0.0;
        for (size_t i = 0; i < tableCount; ++i) {
            if (table[i].id == sr.id) {
                nominalDur = (mode == BenchMode::Full) ? table[i].fullSec : table[i].shortSec;
                break;
            }
        }
        char buf[160];
        std::snprintf(buf, sizeof(buf), "|scene=%u:%s:%s:%.3f:%016llx",
                      (uint32_t)sr.id, sr.key.c_str(),
                      (sr.status == "stub") ? "stub" : "impl",
                      nominalDur,
                      (unsigned long long)sr.materialManifestHash);
        oss << buf;
    }
    const std::string canonical = oss.str();
    return ComputeSha256Hex(canonical.data(), canonical.size());
}

static std::string JsonEscapeLocal(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\' || c == '"') { out.push_back('\\'); out.push_back(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}

void WriteBenchResultsJson(std::ostream& jf, const BenchConfig& cfg,
                           const std::vector<BenchResult>& results, bool hasPassLog) {
    auto isGpuLimited = [](const BenchResult& r) { return r.waitMs + r.presentMs > 0.10 * r.avgMs; };
    auto isCpuSeg = [](const std::string& seg) {
        return seg == "concert" || seg == "parallel" || seg == "shortlists" || seg == "fullcpu";
    };

    jf << "{\n  \"results\": [\n";
    for (size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        jf << "    {\n";
        if (cfg.vrsPair) {
            // cfg.streetPass holds the last pass, even when writing the first result.
            const bool requested = r.segment.ends_with("_requested") || r.segment.ends_with("_1x1");
            if (cfg.compactPair)
                jf << "      \"compact_bloom\": " << (r.segment.ends_with("_reduced_off") ? "true" : "false") << ",\n";
            if (cfg.vrsBloom) jf << "      \"vrs_target\": \"bloom\",\n";
            jf << "      \"vrs_diagnostics\": " << (cfg.vrsDiagnostics ? "true" : "false") << ",\n"
               << "      \"vrs_first_frame\": " << kRateStart << ",\n"
               << "      \"vrs_measured_frames\": " << r.driveSamples.size() << ",\n"
               << (cfg.vrsBloom ? "      \"vrs_bloom_ps_invocations\": " : "      \"vrs_opaque_ps_invocations\": ");
            if (r.ratePsInvocations.empty()) {
                jf << "null";
            } else {
                jf << "[";
                for (size_t j = 0; j < r.ratePsInvocations.size(); ++j)
                    jf << (j ? ", " : "") << r.ratePsInvocations[j];
                jf << "]";
            }
            jf << ",\n";
            jf << (cfg.vrsBloom ? "      \"vrs_bloom_interval_us\": " : "      \"vrs_map_interval_us\": ");
            if (r.rateIntervalUs.size() == kRateCount) {
                jf << "[";
                for (size_t j = 0; j < r.rateIntervalUs.size(); ++j)
                    jf << (j ? ", " : "") << r.rateIntervalUs[j];
                jf << "],\n";
            } else {
                jf << "null,\n";
            }
            jf << "      \"vrs_image_comparison\": ";
            // A failed 1x1 control still has a complete comparison.
            if (r.rateError.count == std::size(kRateFrames)) {
                jf << "{\"frames\":[";
                for (size_t j = 0; j < std::size(kRateFrames); ++j)
                    jf << (j ? "," : "") << kRateFrames[j];
                jf << "],\"mean_rgb_mae_8bit\":" << r.rateError.mean
                   << ",\"worst_rgb_mae_8bit\":" << r.rateError.worst
                   << ",\"worst_frame\":" << r.rateError.worstFrame
                   << ",\"max_channel_error_8bit\":" << r.rateError.peak
                   << ",\"max_channel_frame\":" << r.rateError.peakFrame << "},\n";
            } else {
                jf << "null,\n";
            }
            jf << "      \"vrs_tile_size_px\": ";
            if (r.rateTileSize) jf << r.rateTileSize;
            else jf << "null";
            jf << ",\n      \"vrs_requested_2x2_tiles\": ";
            if (r.coarseTiles.empty()) {
                jf << "null";
            } else {
                jf << "[";
                for (size_t j = 0; j < r.coarseTiles.size(); ++j)
                    jf << (j ? ", " : "") << r.coarseTiles[j];
                jf << "]";
            }
            jf << ",\n";
            jf << "      \"vrs_opaque_rate_masks\": ";
            if (r.observedRateMasks.empty()) {
                jf << "null";
            } else {
                jf << "[";
                for (size_t j = 0; j < r.observedRateMasks.size(); ++j)
                    jf << (j ? ", " : "") << r.observedRateMasks[j];
                jf << "]";
            }
            jf << ",\n";
            jf << "      \"vrs_2x2_sample_xy\": ";
            if (r.coarsePositions.empty()) {
                jf << "null";
            } else {
                jf << "[";
                for (size_t j = 0; j < r.coarsePositions.size(); ++j) {
                    if (j) jf << ", ";
                    if (const auto p = r.coarsePositions[j])
                        jf << "[" << ((p - 1) & 0xffffu) << ", " << ((p - 1) >> 16) << "]";
                    else jf << "null";
                }
                jf << "]";
            }
            jf << ",\n";
            const bool map = !cfg.vrsBloom && requested && r.ok && r.valid;
            const bool verified = cfg.vrsDiagnostics && map && r.coarseObserved;
            const char* usage = RateUsage(r);
            jf << "      \"vrs_usage\": \"" << usage << "\",\n"
               << "      \"vrs_execution\": \"unknown\",\n"
               << "      \"vrs_map_cost_included\": " << (map ? "true" : "false") << ",\n";
            jf << "      \"vrs_requested\": " << (requested ? "true" : "false") << ",\n"
               << "      \"vrs_usage_verified\": "
               << (verified ? "true" : "false") << ",\n"
               << "      \"vrs_fps_change_percent\": null,\n"
               << "      \"vrs_outside_release_score\": true,\n";
        }
        jf << "      \"api\": \"" << ApiName(r.api) << "\",\n"
           << "      \"mode\": \"" << BenchModeName(r.mode) << "\",\n"
           << "      \"ok\": " << (r.ok ? "true" : "false") << ",\n"
           << "      \"valid\": " << (r.valid ? "true" : "false") << ",\n"
           << "      \"invalid_reason\": \"" << JsonEscapeLocal(r.invalidReason) << "\",\n"
           << "      \"error\": \"" << JsonEscapeLocal(r.error) << "\",\n"
           << "      \"gpu\": \"" << JsonEscapeLocal(r.gpuName) << "\",\n"
           << "      \"vendor_id\": " << r.vendorId << ",\n"
           << "      \"device_id\": " << r.deviceId << ",\n"
           << "      \"width\": " << r.width << ",\n"
           << "      \"height\": " << r.height << ",\n"
           << "      \"preset\": \"" << PresetName(r.preset) << "\",\n"
           << "      \"shader_model\": \"" << JsonEscapeLocal(r.shaderModel) << "\",\n"
           << "      \"used_mesh_shaders\": " << (r.usedMeshShaders ? "true" : "false") << ",\n"
           << "      \"geom_only\": " << (r.geomOnly ? "true" : "false") << ",\n"
           << "      \"triangles_per_frame\": " << r.trianglesPerFrame << ",\n"
           << "      \"init_load_ms\": " << r.initLoadMs << ",\n"
           << "      \"switch_upload_ms\": " << r.switchUploadMs << ",\n"
           << "      \"settle_max_ms\": " << r.settleMaxMs << ",\n"
           << "      \"suite_hash\": \"" << JsonEscapeLocal(r.suiteHash) << "\",\n";

        if (r.segment == "drive" || cfg.vrsPair) {
            jf << "      \"shot_frame\": " << cfg.shotFrame << ",\n"
               << "      \"traffic_shadows\": " << (cfg.trafficShadows ? "true" : "false") << ",\n"
               << "      \"no_car_beads\": " << (cfg.noCarBeads ? "true" : "false") << ",\n"
               << "      \"foliage\": \"" << (cfg.foliage == Hedge::Cutout ? "a" : cfg.foliage == Hedge::Opaque ? "b" : "off") << "\",\n"
               << "      \"previous_body\": " << (cfg.previousBody ? "true" : "false") << ",\n"
               << "      \"car_finish\": " << (cfg.carFinish ? "true" : "false") << ",\n"
               << "      \"time_of_day\": \"" << (cfg.streetTime ? cfg.streetTime->name : "night") << "\",\n"
               << "      \"street_surfaces\": " << (cfg.streetSurfaces ? "true" : "false") << ",\n"
               << "      \"glass_facades\": " << (cfg.glassFacades ? "true" : "false") << ",\n"
               << "      \"road_filter\": " << (r.roadFilter ? "true" : "false") << ",\n"
               << "      \"wet_asphalt\": " << (cfg.wetAsphalt ? "true" : "false") << ",\n"
               << "      \"night_light\": " << (cfg.nightLight ? "true" : "false") << ",\n"
               << "      \"traffic_lights\": " << (cfg.trafficLights ? "true" : "false") << ",\n"
               << "      \"tire_spray\": " << (cfg.tireSpray ? "true" : "false") << ",\n"
               << "      \"rail_brackets\": " << (cfg.railBrackets ? "true" : "false") << ",\n"
               << "      \"no_motion\": " << (cfg.noMotion ? "true" : "false") << ",\n"
               << "      \"no_paint_reflection\": " << (cfg.noPaintReflection ? "true" : "false") << ",\n"
               << "      \"street_uploads\": " << r.streetUploads << ",\n"
               << "      \"street_waits\": " << r.streetWaits << ",\n";
        }

        jf << "      \"measured_frames\": " << r.measuredFrames << ",\n"
           << "      \"elapsed_s\": " << r.elapsedSeconds << ",\n"
           << "      \"avg_fps\": ";
        if (r.nullAvgFps || r.mode == BenchMode::Validate) {
            jf << "null,\n";
        } else {
            jf << r.avgFps << ",\n";
        }
        jf << "      \"avg_ms\": " << r.avgMs << ",\n"
           << "      \"min_ms\": " << r.minMs << ",\n"
           << "      \"max_ms\": " << r.maxMs << ",\n"
           << "      \"p50_ms\": " << r.p50Ms << ",\n"
           << "      \"p95_ms\": " << r.p95Ms << ",\n"
           << "      \"p99_ms\": " << r.p99Ms << ",\n"
           << "      \"low_1pct_fps\": " << r.low1PctFps << ",\n"
           << "      \"low_1pct_time_fps\": " << r.low1PctTimeFps << ",\n"
           << "      \"low_01pct_fps\": " << r.low01PctFps << ",\n";

        if (r.segment == "drive" || cfg.vrsPair) {
            jf << "      \"gpu_stamps\": " << (hasPassLog ? "true" : "false") << ",\n"
               << "      \"drive_frames\": " << cfg.driveFrames << ",\n"
               << "      \"from_seconds\": " << cfg.fromSeconds << ",\n"
               << "      \"fixed_step\": " << (cfg.fixedStep ? "true" : "false") << ",\n";
            if (!r.driveSamples.empty()) {
                WriteDriveSamples(jf, r);
            }
        } else if (isCpuSeg(r.segment)) {
            jf << "      \"draws_per_frame\": " << r.drawsPerFrame << ",\n"
               << "      \"sim_ms\": " << r.simMs << ",\n"
               << "      \"record_ms\": " << r.recordMs << ",\n"
               << "      \"submit_ms\": " << r.submitMs << ",\n"
               << "      \"present_ms\": " << r.presentMs << ",\n"
               << "      \"wait_ms\": " << r.waitMs << ",\n"
               << "      \"process_cpu_ms\": " << r.processCpuMs << ",\n"
               << "      \"background_units_per_s\": " << r.backgroundUnits << ",\n"
               << "      \"limit\": \"" << (isGpuLimited(r) ? "gpu" : "cpu") << "\",\n"
               << "      \"work_hash\": \"" << std::hex << r.workHash << std::dec << "\",\n";
        }

        jf << "      \"scenes\": [";
        for (size_t si = 0; si < r.scenes.size(); ++si) {
            const auto& sr = r.scenes[si];
            jf << (si ? ",\n" : "\n")
               << "        {\n"
               << "          \"id\": \"" << JsonEscapeLocal(sr.key) << "\",\n"
               << "          \"status\": \"" << JsonEscapeLocal(sr.status) << "\",\n"
               << "          \"measured_frames\": " << sr.measuredFrames << ",\n"
               << "          \"elapsed_s\": " << sr.elapsedSeconds << ",\n"
               << "          \"avg_fps\": ";
            if (sr.nullAvgFps || r.mode == BenchMode::Validate || sr.status == "stub") {
                jf << "null,\n";
            } else {
                jf << sr.avgFps << ",\n";
            }
            jf << "          \"avg_ms\": " << sr.avgMs << ",\n"
               << "          \"p95_ms\": " << sr.p95Ms << ",\n"
               << "          \"p99_ms\": " << sr.p99Ms << ",\n"
               << "          \"low_1pct_fps\": " << sr.low1PctFps << ",\n"
               << "          \"low_1pct_time_fps\": " << sr.low1PctTimeFps << ",\n"
               << "          \"switch_upload_ms\": " << sr.switchUploadMs << ",\n"
               << "          \"settle_max_ms\": " << sr.settleMaxMs << ",\n"
               << "          \"valid\": " << (sr.valid ? "true" : "false") << ",\n"
               << "          \"invalid_reason\": \"" << JsonEscapeLocal(sr.invalidReason) << "\"\n"
               << "        }";
        }
        jf << (r.scenes.empty() ? "],\n" : "\n      ],\n");
        jf << "      \"segment\": \"" << JsonEscapeLocal(r.segment) << "\"\n"
           << "    }" << (i + 1 < results.size() ? "," : "") << "\n";
    }
    jf << "  ]\n}\n";
}

std::string ResolveSidecarPath(const char* relativePath) {
    if (!relativePath || !relativePath[0]) return {};
    char exePath[MAX_PATH]{};
    const DWORD n = GetModuleFileNameA(nullptr, exePath, MAX_PATH - 1);
    if (n > 0) {
        std::string dir(exePath, n);
        size_t sep = dir.find_last_of("\\/");
        if (sep != std::string::npos) {
            const std::string exeDir = dir.substr(0, sep + 1);
            const std::string cand1 = exeDir + relativePath;
            if (GetFileAttributesA(cand1.c_str()) != INVALID_FILE_ATTRIBUTES) return cand1;
            const std::string cand2 = exeDir + "..\\" + relativePath;
            if (GetFileAttributesA(cand2.c_str()) != INVALID_FILE_ATTRIBUTES) return cand2;
        }
    }
    if (GetFileAttributesA(relativePath) != INVALID_FILE_ATTRIBUTES) return relativePath;
    return {};
}

// ---- DXGI Adapter Enumeration ----

std::vector<AdapterInfo> EnumerateDxgiAdapters() {
    std::vector<AdapterInfo> out;
    IDXGIFactory6* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory6), reinterpret_cast<void**>(&factory))) || !factory) {
        return out;
    }
    for (UINT i = 0; ; ++i) {
        IDXGIAdapter1* ad = nullptr;
        if (factory->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND) break;
        if (!ad) continue;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(ad->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
            char mb[256]{};
            WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, mb, sizeof(mb) - 1, nullptr, nullptr);
            out.push_back({ (uint32_t)out.size(), desc.VendorId, desc.DeviceId,
                            desc.DedicatedVideoMemory / (1024ULL * 1024ULL), mb });
        }
        ad->Release();
    }
    factory->Release();
    return out;
}

bool AdapterMatchesFilter(const std::string& name, uint32_t index, const std::string& filter) {
    if (filter.empty()) return true;
    bool allDigits = true;
    for (char c : filter) {
        if (c < '0' || c > '9') { allDigits = false; break; }
    }
    if (allDigits) {
        const unsigned long idx = std::strtoul(filter.c_str(), nullptr, 10);
        if (idx < 16ul && (uint32_t)idx == index) return true;
    }
    std::string loName = name, loFilt = filter;
    for (char& c : loName) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    for (char& c : loFilt) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return loName.find(loFilt) != std::string::npos;
}

// ---- Flat POD SceneDesc Table ----

const SceneDesc* GetSceneTable(size_t& outCount) {
    static const SceneDesc kTable[(size_t)SceneId::Count] = {
        GetConcertSceneDesc(),
        GetS1StreetSceneDesc(),
        GetStubSceneDesc(SceneId::S2_Overpass),
        GetStubSceneDesc(SceneId::S3_City),
        GetStubSceneDesc(SceneId::S4_Highway),
        GetStubSceneDesc(SceneId::S5_Plaza),
        GetStubSceneDesc(SceneId::S6_Forest),
    };
    outCount = (size_t)SceneId::Count;
    return kTable;
}

const SceneDesc* FindSceneById(SceneId id) {
    size_t count = 0;
    const SceneDesc* table = GetSceneTable(count);
    for (size_t i = 0; i < count; ++i) {
        if (table[i].id == id) return &table[i];
    }
    return nullptr;
}

const SceneDesc* FindSceneByKey(const std::string& key) {
    std::string lo = key;
    for (char& c : lo) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (lo == "dance") lo = "concert";
    if (lo == "drive" || lo == "street") lo = "s1";
    size_t count = 0;
    const SceneDesc* table = GetSceneTable(count);
    for (size_t i = 0; i < count; ++i) {
        if (lo == table[i].key) return &table[i];
    }
    return nullptr;
}

} // namespace nagi
