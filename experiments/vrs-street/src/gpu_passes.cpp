/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "gpu_passes.h"

#include <algorithm>
#include <cstdio>
#include <fstream>

namespace nagi {

const char* GpuPassName(GpuPass p) {
    switch (p) {
    case GpuPass::Shadow:       return "shadow";
    case GpuPass::Cubemap:      return "cubemap";
    case GpuPass::Sky:          return "sky";
    case GpuPass::Mirror:       return "mirror";
    case GpuPass::Floor:        return "floor";
    case GpuPass::Opaque:       return "opaque";
    case GpuPass::Character:    return "character";
    case GpuPass::Crowd:        return "crowd";
    case GpuPass::Glass:        return "glass";
    case GpuPass::Volumetrics:  return "volumetrics";
    case GpuPass::Particles:    return "particles";
    case GpuPass::SsssH:        return "ssss_h";
    case GpuPass::SsssV:        return "ssss_v";
    case GpuPass::DofMotion:    return "dof_motion";
    case GpuPass::BloomExtract: return "bloom_extract";
    case GpuPass::BloomBlur:    return "bloom_blur";
    case GpuPass::FlareExtract: return "flare_extract";
    case GpuPass::FlareBlur:    return "flare_blur";
    case GpuPass::FlareGhosts:  return "flare_ghosts";
    case GpuPass::Composite:    return "composite";
    case GpuPass::Capture:      return "capture";
    default:                    return "unknown";
    }
}

void GpuPassLog::BeginApi(const char* apiName) {
    m_api = (apiName && apiName[0]) ? apiName : "UNKNOWN";
    m_apiFrames = 0;
    m_frames.reserve(m_frames.size() + kMaxFramesPerApi);
}

void GpuPassLog::AddFrame(uint32_t frameIndex, const double* usPerPass, double frameUs) {
    AddFrame(frameIndex, m_scene, usPerPass, frameUs);
}

void GpuPassLog::AddFrame(uint32_t frameIndex, const char* sceneKey, const double* usPerPass, double frameUs) {
    if (m_apiFrames >= kMaxFramesPerApi) {
        ++m_overflow;
        return;
    }
    FrameRow row{};
    row.api = m_api;
    row.scene = (sceneKey && sceneKey[0]) ? sceneKey : "concert";
    row.index = frameIndex;
    row.frameUs = frameUs;
    for (uint32_t i = 0; i < kGpuPassCount; ++i) {
        row.us[i] = usPerPass ? usPerPass[i] : 0.0;
    }
    m_frames.push_back(row);
    ++m_apiFrames;
}

bool GpuPassLog::Write(std::string& outError) const {
    std::ofstream f(m_path, std::ios::binary | std::ios::trunc);
    if (!f) {
        outError = "cannot open '" + m_path + "' for writing";
        return false;
    }
    std::string buf;
    buf.reserve(1u << 20);
    if (m_multiScene) {
        buf += "api,frame,scene,pass,us\n";
    } else {
        buf += "api,frame,pass,us\n";
    }
    char line[192];
    for (const FrameRow& row : m_frames) {
        if (m_multiScene) {
            for (uint32_t i = 0; i < kGpuPassCount; ++i) {
                const int n = std::snprintf(line, sizeof(line), "%s,%u,%s,%s,%.3f\n",
                                            row.api, row.index, row.scene, GpuPassName((GpuPass)i), row.us[i]);
                if (n > 0) buf.append(line, (size_t)n);
            }
            const int n = std::snprintf(line, sizeof(line), "%s,%u,%s,frame_total,%.3f\n",
                                        row.api, row.index, row.scene, row.frameUs);
            if (n > 0) buf.append(line, (size_t)n);
        } else {
            // Preserve exact legacy 20-pass + frame_total format (omits GpuPass::Shadow).
            for (uint32_t i = 0; i < kGpuPassCount; ++i) {
                if ((GpuPass)i == GpuPass::Shadow) continue;
                const int n = std::snprintf(line, sizeof(line), "%s,%u,%s,%.3f\n",
                                            row.api, row.index, GpuPassName((GpuPass)i), row.us[i]);
                if (n > 0) buf.append(line, (size_t)n);
            }
            const double legacyTotal = std::max(0.0, row.frameUs - row.us[(uint32_t)GpuPass::Shadow]);
            const int n = std::snprintf(line, sizeof(line), "%s,%u,frame_total,%.3f\n",
                                        row.api, row.index, legacyTotal);
            if (n > 0) buf.append(line, (size_t)n);
        }
        if (buf.size() > (1u << 20)) {
            f.write(buf.data(), (std::streamsize)buf.size());
            buf.clear();
        }
    }
    if (!buf.empty()) f.write(buf.data(), (std::streamsize)buf.size());
    f.close();
    if (!f) {
        outError = "write to '" + m_path + "' failed";
        return false;
    }
    return true;
}

} // namespace nagi
