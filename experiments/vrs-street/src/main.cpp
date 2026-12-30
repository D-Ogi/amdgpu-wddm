/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bench_common.h"
#include "audio_player.h"
#include "crowd.h"
#include "drive_timing.h"
#include "gpu_passes.h"
#include "job_pool.h"
#include "scene_desc.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// D3D12 Agility SDK 1.621.0 exports (enables SM 6.9 + Mesh Shaders on Windows 11)
extern "C" {
    __declspec(dllexport) extern const UINT D3D12SDKVersion = 621;
    __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}

namespace nagi {


struct WindowState {
    bool quit = false;
    bool paused = false;
    bool toggleHud = false;
    bool toggleMeshletView = false;
    bool cycleCamera = false;
    bool toggleMute = false;
    int  presetReq = -1;
};

static LRESULT CALLBACK BenchWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<WindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_CLOSE:
    case WM_DESTROY:
        if (st) st->quit = true;
        return 0;
    case WM_KEYDOWN:
        if (st) {
            if (wp == VK_ESCAPE) st->quit = true;
            else if (wp == VK_SPACE) st->paused = !st->paused;
            else if (wp == 'H') st->toggleHud = true;
            else if (wp == 'M') st->toggleMeshletView = true;
            else if (wp == 'C') st->cycleCamera = true;
            else if (wp == 'A') st->toggleMute = true;
            else if (wp == '1') st->presetReq = (int)Preset::Low;
            else if (wp == '2') st->presetReq = (int)Preset::Medium;
            else if (wp == '3') st->presetReq = (int)Preset::High;
            else if (wp == '4') st->presetReq = (int)Preset::Ultra;
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static HWND CreateBenchWindow(uint32_t width, uint32_t height, bool fullscreen, const char* title, WindowState* st) {
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
        wc.lpfnWndProc = BenchWndProc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"NagiBenchWindowClass";
        RegisterClassExW(&wc);
        registered = true;
    }

    DWORD style = fullscreen
        ? (WS_POPUP | WS_VISIBLE)
        : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE);
    RECT rc{ 0, 0, (LONG)width, (LONG)height };
    if (!fullscreen) AdjustWindowRect(&rc, style, FALSE);

    int x = fullscreen ? 0 : CW_USEDEFAULT;
    int y = fullscreen ? 0 : CW_USEDEFAULT;
    int w = fullscreen ? GetSystemMetrics(SM_CXSCREEN) : (rc.right - rc.left);
    int h = fullscreen ? GetSystemMetrics(SM_CYSCREEN) : (rc.bottom - rc.top);

    wchar_t wTitle[160]{};
    MultiByteToWideChar(CP_UTF8, 0, title, -1, wTitle, 159);

    HWND hwnd = CreateWindowExW(0, L"NagiBenchWindowClass", wTitle, style, x, y, w, h, nullptr, nullptr, hinst, nullptr);
    if (hwnd) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
    }
    return hwnd;
}

static double NowSec() {
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
}

static double ProcessCpuMs() {
    FILETIME created{}, exited{}, kernel{}, user{};
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    auto ms = [](const FILETIME& t) {
        return (double)(((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime) * 1e-4;
    };
    return ms(kernel) + ms(user);
}

static bool IsGpuLimited(const BenchResult& r) {
    return r.waitMs + r.presentMs > 0.10 * r.avgMs;
}

// ---- CPU-limited segments ----
static constexpr uint32_t kOtherCores = UINT32_MAX;
static const CrowdConfig kCpuSegments[] = {
    { "concert",    1200, 4, 1,  1,  1, 0 },
    { "parallel",   1200, 4, 8, 16,  1, 0 },
    { "shortlists", 1200, 4, 1, 96, 24, 0 },
    { "fullcpu",    1200, 4, 1,  1,  1, kOtherCores },
};
static constexpr uint32_t kUltraFans = 1900;
static constexpr uint32_t kUltraFrames = 240;

static bool SelectSegments(const std::string& name, std::vector<CrowdConfig>& out) {
    out.clear();
    if (name == "dance" || name == "all") out.push_back({ "dance" });
    if (name == "drive") out.push_back({ "drive" });
    for (const CrowdConfig& s : kCpuSegments) {
        if (name == s.name || name == "cpu" || name == "all") out.push_back(s);
    }
    return !out.empty();
}

static std::string WithSuffix(const std::string& path, const std::string& tag, bool addSuffix) {
    if (path.empty() || !addSuffix) return path;
    const size_t dot = path.find_last_of('.');
    std::string suf = "_" + tag;
    for (char& c : suf) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (dot == std::string::npos) return path + suf + ".bmp";
    return path.substr(0, dot) + suf + path.substr(dot);
}

static std::unique_ptr<IBenchBackend> CreateBackend(ApiKind api) {
    switch (api) {
    case ApiKind::D3D11:  return std::unique_ptr<IBenchBackend>(CreateD3D11Backend());
    case ApiKind::D3D12:  return std::unique_ptr<IBenchBackend>(CreateD3D12Backend());
    case ApiKind::Vulkan: return std::unique_ptr<IBenchBackend>(CreateVulkanBackend());
    }
    return nullptr;
}

static void PumpWindowEvents(HWND hwnd, WindowState& wst, bool& showHud, bool& meshletView,
                             CameraMode& camMode, AudioPlayer* audio, bool audioActive, bool& lastPaused,
                             bool adjustPauseClocks, double& pausedAt, double& startT,
                             bool measuring, double& measureStartT, double& lastPresent) {
    if (!hwnd) return;
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (wst.toggleHud) { showHud = !showHud; wst.toggleHud = false; }
    if (wst.toggleMeshletView) { meshletView = !meshletView; wst.toggleMeshletView = false; }
    if (wst.cycleCamera) {
        camMode = (CameraMode)(((uint32_t)camMode + 1u) % 3u);
        wst.cycleCamera = false;
    }
    if (wst.toggleMute) {
        if (audioActive && audio) audio->SetMuted(!audio->IsMuted());
        wst.toggleMute = false;
    }
    if (wst.paused != lastPaused) {
        if (audioActive && audio) audio->SetPaused(wst.paused);
        if (adjustPauseClocks) {
            if (wst.paused) {
                pausedAt = NowSec();
            } else {
                const double pauseDur = NowSec() - pausedAt;
                startT += pauseDur;
                if (measuring) measureStartT += pauseDur;
                lastPresent += pauseDur;
            }
        }
        lastPaused = wst.paused;
    }
}

// Run one complete API session using 1 persistent HWND and 1 persistent IBenchBackend across all scenes.
static BenchResult RunApiSession(ApiKind api,
                                 const BenchConfig& baseCfg,
                                 const std::vector<const SceneDesc*>& sceneList,
                                 const StudioModel* studio,
                                 AudioPlayer* audio,
                                 const std::string& shotBasePath,
                                 GpuPassLog* passLog) {
    BenchConfig cfg = baseCfg;
    BenchResult res{};
    res.api = api;
    res.mode = cfg.mode;
    res.preset = cfg.preset;
    res.width = cfg.width;
    res.height = cfg.height;
    res.geomOnly = cfg.geomOnly;
    res.nullAvgFps = (cfg.mode == BenchMode::Validate);

    const bool multiScene = (cfg.mode != BenchMode::Single);
    const bool cpuSegment = (!multiScene && cfg.crowd.fans > 0);
    const bool legacyDrive = (!multiScene && !cpuSegment && !sceneList.empty() && sceneList[0]->id == SceneId::S1_Street);

    if (multiScene) {
        res.segment = BenchModeName(cfg.mode);
    } else if (cpuSegment) {
        res.segment = cfg.crowd.name;
        cfg.enableMeshShaders = false;
    } else if (legacyDrive) {
        res.segment = "drive";
    } else {
        res.segment = "dance";
    }

    const bool hasStudio = (studio && studio->loaded);
    WindowState wst{};
    HWND hwnd = nullptr;
    if (!cfg.offscreen) {
        char title[160];
        std::snprintf(title, sizeof(title), "Nagi Bench%s // %s // %s // %s // %ux%u",
                      (hasStudio && !legacyDrive) ? " Studio" : "",
                      ApiName(api), BenchModeName(cfg.mode), PresetName(cfg.preset), cfg.width, cfg.height);
        hwnd = CreateBenchWindow(cfg.width, cfg.height, cfg.fullscreen, title, &wst);
        if (!hwnd) {
            res.error = "CreateWindowExW failed";
            return res;
        }
        if (cfg.fullscreen) {
            cfg.width = (uint32_t)GetSystemMetrics(SM_CXSCREEN);
            cfg.height = (uint32_t)GetSystemMetrics(SM_CYSCREEN);
            res.width = cfg.width;
            res.height = cfg.height;
        }
    }

    std::unique_ptr<IBenchBackend> backend = CreateBackend(api);
    if (!backend) {
        res.error = "Unsupported API backend";
        if (hwnd) DestroyWindow(hwnd);
        return res;
    }

    std::unique_ptr<CrowdSim> crowd;
    if (cpuSegment) {
        crowd = std::make_unique<CrowdSim>(cfg.crowd, cfg.width, cfg.height);
        backend->SetCrowd(crowd.get());
    }

    if (passLog) {
        passLog->SetMultiScene(multiScene);
        passLog->BeginApi(ApiName(api));
        backend->SetPassLog(passLog);
    }

    const double initStart = NowSec();
    if (!backend->InitDevice(hwnd, cfg, res.error)) {
        if (hwnd) DestroyWindow(hwnd);
        return res;
    }
    const double initWallMs = (NowSec() - initStart) * 1000.0;
    res.initLoadMs = (backend->GetInitLoadMs() > 0.0) ? backend->GetInitLoadMs() : initWallMs;

    const GpuInfo gpu = backend->GetGpuInfo();
    res.gpuName = gpu.name;
    res.vendorId = gpu.vendorId;
    res.deviceId = gpu.deviceId;
    res.usedMeshShaders = backend->UsedMeshShaders();
    res.shaderModel = backend->ActiveShaderModel();

    if (cpuSegment) {
        std::printf("  [%s %s] CPU segment '%s': %u %sfans | %u sim + %u record threads | %u lists in %u submits | %u background threads | %u frames\n",
                    ApiName(api), res.shaderModel.c_str(), cfg.crowd.name, cfg.crowd.fans,
                    cfg.crowd.detailed ? "detailed " : "", cfg.crowd.simThreads, cfg.crowd.recordThreads,
                    cfg.crowd.lists, cfg.crowd.submits, cfg.crowd.backgroundThreads, cfg.crowd.frames);
    }
    std::printf("  [%s %s] GPU: %s (VEN_%04X DEV_%04X) | %ux%u | %s | mode=%s | init %.1f ms%s\n",
                ApiName(api), res.shaderModel.c_str(), res.gpuName.c_str(), res.vendorId, res.deviceId,
                cfg.width, cfg.height, PresetName(cfg.preset), BenchModeName(cfg.mode),
                res.initLoadMs, res.usedMeshShaders ? " [MeshShaders]" : "");
    std::fflush(stdout);

    bool showHud = cfg.showHud;
    bool meshletView = cfg.meshletView;
    CameraMode camMode = cfg.cameraMode;
    uint32_t globalFrameIdx = 0;

    for (size_t sceneIdx = 0; sceneIdx < sceneList.size() && !wst.quit; ++sceneIdx) {
        const SceneDesc* desc = sceneList[sceneIdx];
        if (!desc) continue;

        SceneResult sr{};
        sr.id = desc->id;
        sr.key = desc->key;
        sr.nullAvgFps = (cfg.mode == BenchMode::Validate);

        if (!desc->implemented) {
            sr.status = "stub";
            sr.nullAvgFps = true;
            sr.valid = false;
            sr.invalidReason = "stub_scene_not_implemented";
            res.scenes.push_back(std::move(sr));
            continue;
        }

        if (passLog) passLog->SetCurrentScene(desc->key);

        const StudioModel* sceneStudio = (desc->id == SceneId::Concert && hasStudio) ? studio : nullptr;
        SceneAssets assets{};
        std::string sceneErr;
        if (!desc->buildAssets(cfg, sceneStudio, assets, sceneErr)) {
            res.error = std::string(desc->key) + " buildAssets: " + sceneErr;
            sr.status = "failed";
            sr.valid = false;
            sr.invalidReason = res.error;
            res.scenes.push_back(std::move(sr));
            break;
        }
        if (cpuSegment) FitShowcaseToConcert(assets.geom);

        sr.trianglesPerFrame = assets.geom.trianglesPerFrame;
        sr.roadFilter = assets.usesRoadFilter;
        sr.materialManifestHash = assets.materials.ManifestHash();
        res.trianglesPerFrame = std::max(res.trianglesPerFrame, assets.geom.trianglesPerFrame);
        if (legacyDrive) res.roadFilter = assets.usesRoadFilter;

        const double loadStart = NowSec();
        if (!backend->LoadScene(assets, sceneErr)) {
            res.error = std::string(desc->key) + " LoadScene: " + sceneErr;
            sr.status = "failed";
            sr.valid = false;
            sr.invalidReason = res.error;
            res.scenes.push_back(std::move(sr));
            break;
        }
        const double loadWallMs = (NowSec() - loadStart) * 1000.0;
        sr.switchUploadMs = (backend->GetLastSwitchUploadMs() > 0.0) ? backend->GetLastSwitchUploadMs() : loadWallMs;
        res.switchUploadMs += sr.switchUploadMs;

        // Determine scene start time
        const bool isConcert = (desc->id == SceneId::Concert);
        double initialTime = 0.0;
        if (isConcert) {
            initialTime = (sceneStudio && sceneStudio->HasDanceCamera()) ? 0.0 : (sceneStudio ? 1.55 : 2.4);
        } else if (legacyDrive) {
            initialTime = DriveTime(cfg.fromSeconds, -cfg.warmupSeconds);
        } else {
            initialTime = 0.0;
        }

        SceneRuntime runtime{};
        StreetStream::Batch initialBatch{};
        if (!desc->seekAndWarmup(cfg, assets, initialTime, runtime, initialBatch, sceneErr)) {
            res.error = std::string(desc->key) + " seekAndWarmup: " + sceneErr;
            sr.status = "failed";
            sr.valid = false;
            sr.invalidReason = res.error;
            res.scenes.push_back(std::move(sr));
            break;
        }

        // Untimed WarmupProbeFrame touching every active PSO + WaitIdle(), zero timestamp logging.
        {
            FrameInput probeInput{};
            if (!desc->evaluateFrame(cfg, assets, initialTime, 0u, meshletView, runtime, probeInput, sceneErr)) {
                res.error = std::string(desc->key) + " probe evaluateFrame: " + sceneErr;
                FinalizeSceneStatus(sr, res.error, false);
                res.scenes.push_back(std::move(sr));
                break;
            }
            float zeroSpark[64]{};
            BuildHudConstants(api, cfg.preset, cfg.width, cfg.height, res.gpuName.c_str(),
                              60.0, 16.6, 60.0, assets.geom.trianglesPerFrame,
                              0.0, showHud, zeroSpark, probeInput.hud, res.shaderModel.c_str());
            if (cpuSegment && crowd) {
                const CrowdFrame& cf = crowd->Step(0.0, probeInput.cb);
                backend->SetCrowdFrame(&cf);
            }
            // In legacy single-segment drive mode, hold initialBatch for frame 0 so timing.py sees 7 uploads on frame 0.
            const StreetStream::Batch emptyBatch{};
            const StreetStream::Batch& probeBatch = legacyDrive ? emptyBatch : initialBatch;
            if (!backend->WarmupProbeFrame(probeInput, probeBatch)) {
                res.error = std::string(desc->key) + " WarmupProbeFrame: " + backend->GetLastError();
                FinalizeSceneStatus(sr, res.error, false);
                res.scenes.push_back(std::move(sr));
                break;
            }
            if (!legacyDrive) {
                runtime.streetUploads += initialBatch.count;
                if (initialBatch.stalled) runtime.streetWaits += 1u;
                initialBatch = StreetStream::Batch{};
            }
            // Reset Concert camera history so frame 0 of the timed loop is byte-identical to cold start.
            runtime.concertCamera.Reset();
        }

        // Optional audio playback on Concert in single-segment windowed mode (never on Street/offscreen/fixedStep)
        bool audioActive = false;
        if (isConcert && !multiScene && audio && audio->IsLoaded() &&
            !cfg.offscreen && !cfg.noAudio && !cfg.fixedStep) {
            std::string audioErr;
            if (audio->Start(true, audioErr)) {
                audioActive = true;
                std::printf("  [%s] Audio: playing dance soundtrack (%.1fs, %u Hz %uch, press A to mute)\n",
                            ApiName(api), audio->DurationSeconds(), audio->SampleRate(), (unsigned)audio->Channels());
            }
        }

        std::string sceneShotPath;
        if (!shotBasePath.empty()) {
            sceneShotPath = multiScene ? WithSuffix(shotBasePath, desc->key, true) : shotBasePath;
        }

        float spark[64]{};
        uint32_t sparkCursor = 0;
        bool shotTaken = false;
        bool lastPaused = false;
        double pausedAt = 0.0;

        const double targetSec = multiScene
            ? (cfg.secondsExplicit && cfg.seconds > 0.0
                   ? cfg.seconds
                   : ((cfg.mode == BenchMode::Full) ? desc->fullSec : desc->shortSec))
            : cfg.seconds;
        const double warmupSec = (cfg.mode == BenchMode::Validate)
            ? 0.0
            : (multiScene ? kSettleSeconds : cfg.warmupSeconds);
        const bool infiniteMode = (!multiScene && !cpuSegment && cfg.seconds <= 0.0);

        const uint32_t validateFrames = (cfg.mode == BenchMode::Validate)
            ? (cfg.driveFrames ? cfg.driveFrames
                               : std::max<uint32_t>(1u, (uint32_t)std::llround(targetSec * 60.0)))
            : 0u;

        if (legacyDrive && (cfg.vrsPair || !cfg.jsonPath.empty())) {
            const uint32_t cap = cfg.driveFrames ? cfg.driveFrames : 4096u;
            res.driveSamples.reserve(cap);
            res.frameTimesMs.reserve(cap);
        }

        FixedSimClock simClock{};
        simClock.Reset(initialTime);

        double startT = NowSec();
        double prevT = startT;
        double lastPresent = startT;
        double measureStartT = 0.0;
        // The VRS pair uses a frame-based warmup even with zero timed warmup.
        bool measuring = (cfg.mode == BenchMode::Validate) ||
                         (!cfg.vrsPair && !cpuSegment && warmupSec <= 0.0);
        if (measuring) measureStartT = startT;

        double animTime = initialTime;
        double smoothFps = 60.0;
        double smoothMs = 16.6;
        uint32_t sceneFrame = 0;
        uint32_t simFrame = 0;

        std::unique_ptr<BackgroundLoad> background;
        if (cpuSegment) background = std::make_unique<BackgroundLoad>(cfg.crowd.backgroundThreads);
        double cpuStartMs = 0.0;
        uint64_t backgroundStart = 0;
        uint64_t crowdDraws = 0, crowdTriangles = 0;

        // Hoist per-frame structures out of the render loop (zero per-frame heap allocs / 117 KB zeroing).
        BenchConfig evalCfg = cfg;
        FrameInput input{};
        std::vector<double> liveTail;
        liveTail.reserve(120);

        while (!wst.quit) {
            PumpWindowEvents(hwnd, wst, showHud, meshletView, camMode, audio, audioActive, lastPaused,
                             !cpuSegment && (legacyDrive || multiScene),
                             pausedAt, startT, measuring, measureStartT, lastPresent);
            if (wst.quit) break;
            if (cfg.vrsPair && (wst.paused || showHud || meshletView != cfg.meshletView ||
                camMode != cfg.cameraMode || !IsWindowVisible(hwnd) || IsIconic(hwnd) ||
                GetForegroundWindow() != hwnd)) {
                res.error = "vrs_view_changed_or_focus_lost";
                break;
            }
            if (!cpuSegment && (legacyDrive || multiScene) && wst.paused) {
                Sleep(10);
                continue;
            }

            const double now = NowSec();
            double dt = now - prevT;
            prevT = now;
            if (dt <= 0.0) dt = 0.0001;

            const double elapsedTotal = now - startT;
            const bool warmDone = cfg.vrsPair ? sceneFrame >= kRateStart : cpuSegment
                ? (sceneFrame >= cfg.crowd.warmupFrames)
                : (cfg.mode == BenchMode::Validate || elapsedTotal >= warmupSec);

            if (!measuring && warmDone) {
                measuring = true;
                if (legacyDrive && !cfg.vrsPair) simFrame = 0;
                if (cfg.vrsPair) lastPresent = now;
                measureStartT = now;
                sr.frameTimesMs.clear();
                if (!multiScene) res.frameTimesMs.clear();
                cpuStartMs = ProcessCpuMs();
                if (background) backgroundStart = background->Units();
            }

            if (cpuSegment) {
                animTime = (double)sceneFrame / 60.0;
                if (measuring && sr.frameTimesMs.size() >= cfg.crowd.frames) break;
                if (elapsedTotal > 60.0) {
                    res.error = "the CPU segment stopped after 60 s";
                    break;
                }
            }
            if (legacyDrive && cfg.driveFrames && sceneFrame == cfg.driveFrames) break;
            if (cfg.mode == BenchMode::Validate && sceneFrame >= validateFrames) break;

            const double elapsedMeasure = measuring ? (now - measureStartT) : 0.0;
            if (!cpuSegment && cfg.mode != BenchMode::Validate && !infiniteMode &&
                measuring && elapsedMeasure >= targetSec) {
                break;
            }

            // Advance simulation time according to mode
            if (cfg.mode == BenchMode::Validate) {
                animTime = initialTime + (double)sceneFrame * (1.0 / 60.0);
            } else if (multiScene) {
                if (sceneFrame > 0 && !wst.paused) {
                    simClock.Advance(dt, measuring);
                }
                animTime = simClock.RenderTimeSec();
            } else if (legacyDrive) {
                const double rel = !measuring && !cfg.vrsPair
                    ? (elapsedTotal - warmupSec)
                    : (cfg.fixedStep ? ((double)simFrame / 60.0) : elapsedMeasure);
                animTime = (sceneFrame == 0) ? initialTime : DriveTime(cfg.fromSeconds, rel);
                if (!wst.paused) ++simFrame;
            } else if (!cpuSegment) {
                if (!wst.paused) {
                    if (cfg.fixedStep) {
                        animTime += (1.0 / 60.0);
                    } else if (audioActive && audio) {
                        const double audioSec = audio->GetPlaybackSeconds();
                        animTime = (audioSec >= 0.0) ? audioSec : (animTime + std::min(dt, 0.05));
                    } else {
                        animTime += std::min(dt, 0.05);
                    }
                }
            }

            const uint32_t driveStep = legacyDrive ? DriveStep(animTime) : simFrame;

            double progress01 = 0.0;
            if (cpuSegment) {
                progress01 = measuring ? ((double)sr.frameTimesMs.size() / (double)cfg.crowd.frames) : 0.0;
            } else if (cfg.mode == BenchMode::Validate) {
                progress01 = (double)sceneFrame / (double)std::max(1u, validateFrames);
            } else if (infiniteMode) {
                progress01 = 1.0;
            } else if (measuring) {
                progress01 = elapsedMeasure / std::max(targetSec, 0.001);
            }

            // Evaluate scene frame
            evalCfg.cameraMode = camMode;
            if (!desc->evaluateFrame(evalCfg, assets, animTime, sceneFrame, meshletView, runtime, input, sceneErr)) {
                res.error = std::string(desc->key) + " evaluateFrame: " + sceneErr;
                break;
            }

            const double simStart = NowSec();
            const CrowdFrame* crowdFrame = nullptr;
            if (cpuSegment && crowd) {
                crowdFrame = &crowd->Step(animTime, input.cb);
                backend->SetCrowdFrame(crowdFrame);
            }
            const double simMs = (NowSec() - simStart) * 1000.0;

            // Stream tick
            StreetStream::Batch batch{};
            if (legacyDrive && sceneFrame == 0) {
                batch = initialBatch;
                runtime.streetUploads += batch.count;
                if (batch.stalled) runtime.streetWaits += 1u;
            } else if (assets.usesStreetStream) {
                if (!desc->streamTick(evalCfg, assets, animTime, sceneFrame, runtime, batch, sceneErr)) {
                    res.error = sceneErr;
                    break;
                }
            }

            // Rolling 1% low for live HUD
            double liveLow1 = smoothFps;
            if (sr.frameTimesMs.size() >= 10) {
                const size_t n = std::min<size_t>(sr.frameTimesMs.size(), 120);
                liveTail.assign(sr.frameTimesMs.end() - (std::ptrdiff_t)n, sr.frameTimesMs.end());
                std::sort(liveTail.begin(), liveTail.end());
                const double p99 = liveTail[(size_t)(0.99 * (double)(liveTail.size() - 1))];
                if (p99 > 0.0) liveLow1 = 1000.0 / p99;
            }

            float orderedSpark[64];
            for (int i = 0; i < 64; ++i) {
                orderedSpark[i] = spark[(sparkCursor + (uint32_t)i) & 63u];
            }

            BuildHudConstants(api, cfg.preset, cfg.width, cfg.height, res.gpuName.c_str(),
                              smoothFps, smoothMs, liveLow1, assets.geom.trianglesPerFrame,
                              progress01, showHud, orderedSpark, input.hud, res.shaderModel.c_str());
            if (cpuSegment && crowdFrame) {
                char line[64];
                std::snprintf(line, sizeof(line), "CPU %s %u DRAWS", cfg.crowd.name, crowdFrame->drawCount);
                for (char& c : line) if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
                SetHudLine(input.hud, 2, line);
            } else if (multiScene) {
                char line[64];
                std::snprintf(line, sizeof(line), "%s %ux%u %s", desc->name, cfg.width, cfg.height, PresetName(cfg.preset));
                SetHudLine(input.hud, 2, line);
            }

            bool captureNow = false;
            if (!sceneShotPath.empty() && !shotTaken) {
                if (cpuSegment) {
                    captureNow = (sceneFrame + 1 == cfg.crowd.warmupFrames);
                } else if (legacyDrive) {
                    captureNow = (driveStep == cfg.shotFrame);
                } else if (cfg.mode == BenchMode::Validate) {
                    captureNow = (sceneFrame == std::min<uint32_t>(cfg.shotFrame, validateFrames - 1u));
                } else {
                    captureNow = (measuring && progress01 >= 0.45) || (cfg.fixedStep && sceneFrame == 24);
                }
                if (captureNow) shotTaken = true;
            }

            const double fStart = NowSec();
            const uint32_t renderIdx = multiScene ? globalFrameIdx : sceneFrame;
            if (!backend->RenderFrame(input, batch, renderIdx, captureNow, sceneShotPath)) {
                res.error = backend->GetLastError().empty() ? "RenderFrame failed" : backend->GetLastError();
                break;
            }
            const double fEnd = NowSec();
            const double frameMs = (fEnd - fStart) * 1000.0;
            double deltaMs = (sceneFrame == 0) ? frameMs : ((fEnd - lastPresent) * 1000.0);
            lastPresent = fEnd;
            if (deltaMs <= 0.0) deltaMs = 0.01;

            spark[sparkCursor & 63u] = (float)deltaMs;
            ++sparkCursor;

            smoothMs = (sceneFrame == 0) ? deltaMs : (smoothMs * 0.90 + deltaMs * 0.10);
            smoothFps = (smoothMs > 0.0) ? (1000.0 / smoothMs) : 0.0;

            if (!measuring) {
                sr.settleMaxMs = std::max(sr.settleMaxMs, deltaMs);
            } else {
                sr.frameTimesMs.push_back(deltaMs);
                res.frameTimesMs.push_back(deltaMs);
                if (multiScene) res.frameScenes.push_back(desc->key);

                // Fixed 120 Hz >= 10 FPS validity check in timed multi-scene modes (short/full)
                if ((cfg.mode == BenchMode::Short || cfg.mode == BenchMode::Full) &&
                    (deltaMs > kMaxFrameMs10Fps || simClock.hitStepCap)) {
                    sr.valid = false;
                    sr.invalidReason = "frame_exceeded_10fps_limit";
                }

                if (legacyDrive && (cfg.vrsPair || !cfg.jsonPath.empty())) {
                    res.driveSamples.push_back({
                        sceneFrame, driveStep, batch.count, batch.stalled,
                        captureNow, frameMs, backend->GetFrameTimes()
                    });
                }
                if (cpuSegment && crowdFrame) {
                    const FrameTimes t = backend->GetFrameTimes();
                    res.simMs += simMs;
                    res.waitMs += t.waitMs;
                    res.submitMs += t.submitMs;
                    res.presentMs += t.presentMs;
                    res.recordMs += frameMs - t.waitMs - t.submitMs - t.presentMs;
                    crowdDraws += crowdFrame->drawCount;
                    crowdTriangles += crowdFrame->triangles;
                    res.workHash = (res.workHash ^ crowdFrame->hash) * 0x100000001b3ull;
                }
            }

            ++sceneFrame;
            ++globalFrameIdx;
        }

        if (audioActive && audio) audio->Stop();

        if (cpuSegment && !sr.frameTimesMs.empty()) {
            const double n = (double)sr.frameTimesMs.size();
            const double bgSeconds = std::max(NowSec() - measureStartT, 0.001);
            res.processCpuMs = (ProcessCpuMs() - cpuStartMs) / n;
            if (cfg.crowd.backgroundThreads && background) {
                res.backgroundUnits = (double)(background->Units() - backgroundStart) / bgSeconds;
            }
            for (double* v : { &res.simMs, &res.waitMs, &res.submitMs, &res.presentMs, &res.recordMs }) *v /= n;
            res.drawsPerFrame = (double)crowdDraws / n;
            res.trianglesPerFrame = (uint64_t)((double)crowdTriangles / n);
        }
        background.reset();

        if (legacyDrive && cfg.driveFrames && sr.frameTimesMs.size() != (cfg.vrsPair ? kRateCount : cfg.driveFrames) && res.error.empty()) {
            res.error = "Incomplete fixed frame pass";
        }
        if (legacyDrive && !sceneShotPath.empty() && !shotTaken && res.error.empty()) {
            res.error = "Requested frame was not reached";
        }
        if (!wst.quit && !legacyDrive && !cpuSegment && !sceneShotPath.empty() && !shotTaken && res.error.empty()) {
            FrameInput lastIn{};
            if (desc->evaluateFrame(cfg, assets, animTime, sceneFrame, meshletView, runtime, lastIn, sceneErr)) {
                BuildHudConstants(api, cfg.preset, cfg.width, cfg.height, res.gpuName.c_str(),
                                  smoothFps, smoothMs, smoothFps, assets.geom.trianglesPerFrame,
                                  1.0, showHud, spark, lastIn.hud, res.shaderModel.c_str());
                StreetStream::Batch emptyB{};
                backend->RenderFrame(lastIn, emptyB, globalFrameIdx, true, sceneShotPath);
            }
        }

        backend->WaitIdle();

        sr.elapsedSeconds = measuring ? std::max(NowSec() - measureStartT, 0.001) : 0.001;
        sr.streetUploads = runtime.streetUploads;
        sr.streetWaits = runtime.streetWaits;
        res.streetUploads += sr.streetUploads;
        res.streetWaits += sr.streetWaits;
        res.settleMaxMs = std::max(res.settleMaxMs, sr.settleMaxMs);

        ComputeSceneStats(sr);
        FinalizeSceneStatus(sr, res.error, wst.quit);

        res.scenes.push_back(std::move(sr));
        if (!res.error.empty()) break;
    }

    backend->WaitIdle();
    backend->FlushPassLog();
    if (cfg.vrsPair && res.error.empty() && !backend->GetLastError().empty())
        res.error = backend->GetLastError();

    FinalizeSuiteValidity(res);
    if (cfg.vrsDiagnostics) {
        res.nullAvgFps = true;
        for (auto& scene : res.scenes) scene.nullAvgFps = true;
        if (res.valid && (!backend->ReadRateCounts(res) || res.ratePsInvocations.size() != kRateCount ||
                std::find(res.ratePsInvocations.begin(), res.ratePsInvocations.end(), 0) != res.ratePsInvocations.end())) {
            res.valid = false;
            res.invalidReason = "vrs_missing_pipeline_statistics";
        }
        backend->TakeRateImages(res.rateImages);
        if (res.valid && res.rateImages.size() != std::size(kRateFrames)) {
            res.valid = false;
            res.invalidReason = "vrs_missing_image_samples";
        }
        if (res.valid && cfg.UseRateMap() && !backend->ReadRateMap(res)) {
            res.valid = false;
            res.invalidReason = "vrs_missing_or_invalid_rate_map";
        }
        if (res.valid && !cfg.vrsBloom && (res.observedRateMasks.size() != kRateCount ||
                res.coarsePositions.size() != kRateCount ||
                (cfg.UseRateMap() && res.coarseTiles.size() != kRateCount))) {
            res.valid = false;
            res.invalidReason = "vrs_missing_shader_observations";
        }
        for (size_t i = 0; res.valid && !cfg.vrsBloom && i < kRateCount; ++i) {
            const auto mask = res.observedRateMasks[i];
            const bool allowCoarse = cfg.UseRateMap() && res.coarseTiles[i] != 0;
            const bool observed = (mask & 2u) != 0;
            if (!mask || mask > 3 || (!allowCoarse && mask != 1) ||
                observed != (res.coarsePositions[i] != 0)) {
                res.valid = false;
                res.invalidReason = "vrs_unexpected_shader_rate";
            } else if (observed) {
                res.coarseObserved = true;
            }
        }
    }
    ComputeStats(res);
    res.suiteHash = ComputeSuiteHash(res.mode, res.width, res.height, res.preset, res.shaderModel, res.scenes);
    res.ok = res.error.empty();

    backend->Shutdown();
    if (hwnd) DestroyWindow(hwnd);
    return res;
}

static void PrintUsage() {
    std::printf(
        "Nagi Bench - Unified D3D11 / D3D12 / Vulkan Multi-Scene GPU Performance Benchmark\n"
        "Usage: nagi_bench.exe [options]\n"
        "  --api d3d11|d3d12|vulkan|all   API to benchmark (default: all)\n"
        "  --mode single|short|full|validate\n"
        "                                 single = legacy segment run (default when omitted or --segment used)\n"
        "                                 short  = unified short default suite across all scenes (D045, 25-40 s)\n"
        "                                 full   = full-duration showcase across all scenes\n"
        "                                 validate = deterministic fixed 1/60 s step (avg_fps: null)\n"
        "  --scene concert|s1|s2..s6      Filter a specific scene in --mode single|validate\n"
        "  --width N --height N           Resolution (default: 1280x720)\n"
        "  --preset low|medium|high|ultra Scene complexity (default: ultra)\n"
        "  --display sdr|hdr10            Display output mode (default: sdr)\n"
        "  --paper-white N --max-nits N   HDR paper white and peak nits (default: 200 / 1000)\n"
        "  --segment dance|drive|cpu|all|<name>\n"
        "                                 Legacy segments: dance (Concert), drive (S1 Street), concert/parallel/\n"
        "                                 shortlists/fullcpu (CPU crowd), cpu, all\n"
        "  --frames N                     CPU segments: measured frames (default: 600)\n"
        "  --fans N --record-threads N --lists N --submits N --background-threads N\n"
        "                                 CPU segments: override one segment parameter\n"
        "  --validate                     API debug layer (slow, not for benchmark results)\n"
        "  --seconds N                    Timed duration (default: 12 in single, scene table in short/full)\n"
        "  --warmup N                     Warmup seconds in single mode (default: 2 dance / 3 drive)\n"
        "  --from N                       Drive start second in 15 s route (default: 0)\n"
        "  --time night|day               Street lighting (default: night in single drive, day in unified suite)\n"
        "  --drive-frames N               Fixed frame count for drive timing diagnostics\n"
        "  --shot-frame N                 Simulation step for screenshot capture (default: 24)\n"
        "  --textures <dir>               Directory containing PBR texture folders (auto-detected textures/)\n"
        "  --fullscreen                   Borderless fullscreen mode\n"
        "  --vsync                        Enable VSync (default: uncapped/tearing)\n"
        "  --offscreen                    Headless offscreen GPU render (no window)\n"
        "  --no-hud                       Hide on-screen GPU HUD overlay\n"
        "  --vrs-diagnostics              Separate street replay for shader counts and images, no FPS score\n"
        "  --compact-bloom                Compare full and compact bloom, both at 1x1 (D3D12)\n"
        "  --vrs-bloom                    Target bloom blur draws instead of the opaque rate map\n"
        "  --foliage off|a|b              Street only: none (default), cutout sprigs, opaque leaves\n"
        "  --vrs-compare                  D3D12 street only, timed frames 60..179, outside score\n"
        "  --vrs-order A,B                Timed pair of distinct passes from off, 1x1, on (default off,on)\n"
        "                                 Bloom diagnostics also allow off,1x1 to check exact RGB equality\n"
        "  --fixed-step                   Deterministic 60Hz camera step\n"
        "  --model <path.npack>           Path to cooked Nagi Studio asset pack (auto-detected)\n"
        "  --no-model                     Run procedural stage without Nagi Studio model\n"
        "  --audio <path.wav>             Path to dance soundtrack WAV (auto-detected)\n"
        "  --no-audio                     Disable music playback\n"
        "  --camera cinematic|follow|orbit Concert camera mode (default: cinematic)\n"
        "  --sm auto|6.9|6.8|5.0          D3D12 shader model tier (alias: --shader-model)\n"
        "  --no-mesh-shaders              Disable mesh shader path\n"
        "  --meshlet-view                 Colorize per-meshlet clusters\n"
        "  --geom-only                    Empty scissor for dancer draws\n"
        "  --no-traffic-shadows --no-car-beads --previous-body --no-car-finish --no-street-surfaces\n"
        "  --no-glass-facades --no-road-filter --no-wet-asphalt --no-night-light --no-traffic-lights\n"
        "  --no-tire-spray --no-rail-brackets --no-motion --no-paint-reflection\n"
        "                                 Street / Drive diagnostic toggles (gated to Street only)\n"
        "  --adapter <idx|substr>         Select GPU by index or name substring\n"
        "  --list-adapters                List hardware GPUs and exit\n"
        "  --screenshot <prefix.bmp>      Save rendered frame BMP\n"
        "  --json <path.json>             Write machine-readable JSON summary\n"
        "  --csv <path.csv>               Write per-frame frametime CSV\n"
        "  --gpu-passes <path.csv>        Write GPU pass timestamp CSV\n"
    );
}

} // namespace nagi

int main(int argc, char** argv) {
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"));
        if (fn) fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }

    using namespace nagi;
    BenchConfig cfg{};
    std::vector<ApiKind> apis = { ApiKind::D3D11, ApiKind::D3D12, ApiKind::Vulkan };
    bool listAdapters = false;
    bool compareRates = false;
    std::optional<vrs::PassOrder> rateOrder;
    bool segmentExplicit = false;
    bool windowRequested = false;
    std::vector<CrowdConfig> segments = { { "dance" } };
    std::vector<std::pair<uint32_t CrowdConfig::*, uint32_t>> segmentValues;

    auto toLower = [](std::string s) {
        for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        return s;
    };

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto nextVal = [&]() -> std::string {
            return (i + 1 < argc) ? std::string(argv[++i]) : std::string();
        };

        if (a == "--help" || a == "-h") { PrintUsage(); return 0; }
        else if (a == "--list-adapters") listAdapters = true;
        else if (a == "--api") {
            const std::string v = toLower(nextVal());
            if (v == "d3d11" || v == "dx11") apis = { ApiKind::D3D11 };
            else if (v == "d3d12" || v == "dx12") apis = { ApiKind::D3D12 };
            else if (v == "vulkan" || v == "vk") apis = { ApiKind::Vulkan };
            else if (v == "all") apis = { ApiKind::D3D11, ApiKind::D3D12, ApiKind::Vulkan };
            else { std::fprintf(stderr, "Unknown --api '%s'\n", v.c_str()); return 2; }
        }
        else if (a == "--foliage") {
            const std::string v = toLower(nextVal());
            if (v == "off") cfg.foliage = Hedge::Off;
            else if (v == "a") cfg.foliage = Hedge::Cutout;
            else if (v == "b") cfg.foliage = Hedge::Opaque;
            else { std::fprintf(stderr, "Expected --foliage off|a|b.\n"); return 2; }
        }
        else if (a == "--vrs-compare") compareRates = true;
        else if (a == "--vrs-bloom") cfg.vrsBloom = true;
        else if (a == "--compact-bloom") cfg.compactPair = true;
        else if (a == "--vrs-order") {
            rateOrder = vrs::ParseOrder(nextVal());
            if (!rateOrder) {
                std::fprintf(stderr, "Expected two distinct passes from off, 1x1 and on, e.g. --vrs-order on,off.\n");
                return 2;
            }
        }
        else if (a == "--vrs-diagnostics") {
            compareRates = true;
            cfg.vrsDiagnostics = true;
        }
        else if (a == "--mode") {
            const std::string v = toLower(nextVal());
            cfg.modeExplicit = true;
            if (v == "single") cfg.mode = BenchMode::Single;
            else if (v == "short") cfg.mode = BenchMode::Short;
            else if (v == "full") cfg.mode = BenchMode::Full;
            else if (v == "validate") cfg.mode = BenchMode::Validate;
            else { std::fprintf(stderr, "Unknown --mode '%s' (expected single|short|full|validate)\n", v.c_str()); return 2; }
        }
        else if (a == "--scene") {
            cfg.sceneFilter = toLower(nextVal());
        }
        else if (a == "--display") {
            const std::string v = toLower(nextVal());
            if (v == "sdr") cfg.displayMode = DisplayMode::Sdr;
            else if (v == "hdr10" || v == "hdr") cfg.displayMode = DisplayMode::Hdr10;
            else { std::fprintf(stderr, "Unknown --display '%s' (expected sdr|hdr10)\n", v.c_str()); return 2; }
        }
        else if (a == "--paper-white") cfg.paperWhiteNits = (float)std::strtod(nextVal().c_str(), nullptr);
        else if (a == "--max-nits") cfg.maxNits = (float)std::strtod(nextVal().c_str(), nullptr);
        else if (a == "--width") cfg.width = (uint32_t)std::strtoul(nextVal().c_str(), nullptr, 10);
        else if (a == "--height") cfg.height = (uint32_t)std::strtoul(nextVal().c_str(), nullptr, 10);
        else if (a == "--from" || a == "--seconds" || a == "--warmup") {
            double& value = (a == "--from") ? cfg.fromSeconds : ((a == "--seconds") ? cfg.seconds : cfg.warmupSeconds);
            if (!ParseDriveTime(nextVal().c_str(), value)) {
                std::fprintf(stderr, "Invalid time for %s.\n", a.c_str());
                return 2;
            }
            if (a == "--from") windowRequested = true;
            if (a == "--seconds") cfg.secondsExplicit = true;
            if (a == "--warmup") cfg.warmupExplicit = true;
        }
        else if (a == "--segment") {
            const std::string v = toLower(nextVal());
            if (!SelectSegments(v, segments)) { std::fprintf(stderr, "Unknown --segment '%s'\n", v.c_str()); return 2; }
            segmentExplicit = true;
        }
        else if (a == "--fans" || a == "--record-threads" || a == "--lists" || a == "--submits" || a == "--background-threads" || a == "--frames") {
            uint32_t CrowdConfig::* field = (a == "--fans") ? &CrowdConfig::fans
                                          : (a == "--record-threads") ? &CrowdConfig::recordThreads
                                          : (a == "--lists") ? &CrowdConfig::lists
                                          : (a == "--submits") ? &CrowdConfig::submits
                                          : (a == "--frames") ? &CrowdConfig::frames
                                          : &CrowdConfig::backgroundThreads;
            segmentValues.emplace_back(field, (uint32_t)std::strtoul(nextVal().c_str(), nullptr, 10));
        }
        else if (a == "--validate") cfg.validate = true;
        else if (a == "--preset") {
            const std::string v = toLower(nextVal());
            if (v == "low") cfg.preset = Preset::Low;
            else if (v == "medium") cfg.preset = Preset::Medium;
            else if (v == "high") cfg.preset = Preset::High;
            else if (v == "ultra") cfg.preset = Preset::Ultra;
            else { std::fprintf(stderr, "Unknown --preset '%s'\n", v.c_str()); return 2; }
        }
        else if (a == "--fullscreen") cfg.fullscreen = true;
        else if (a == "--vsync") cfg.vsync = true;
        else if (a == "--offscreen") cfg.offscreen = true;
        else if (a == "--no-hud") cfg.showHud = false;
        else if (a == "--fixed-step") cfg.fixedStep = true;
        else if (a == "--model") cfg.modelPath = nextVal();
        else if (a == "--no-model") cfg.noModel = true;
        else if (a == "--audio") cfg.audioPath = nextVal();
        else if (a == "--no-audio") cfg.noAudio = true;
        else if (a == "--textures") cfg.texturesDir = nextVal();
        else if (a == "--camera") {
            const std::string v = toLower(nextVal());
            if (v == "cinematic" || v == "framed" || v == "dance") cfg.cameraMode = CameraMode::Cinematic;
            else if (v == "follow") cfg.cameraMode = CameraMode::Follow;
            else if (v == "orbit") cfg.cameraMode = CameraMode::Orbit;
            else { std::fprintf(stderr, "Unknown --camera '%s'\n", v.c_str()); return 2; }
        }
        else if (a == "--sm" || a == "--shader-model") {
            const std::string v = toLower(nextVal());
            if (v == "auto") cfg.smTarget = ShaderModelTarget::Auto;
            else if (v == "6.9" || v == "6_9" || v == "sm6.9" || v == "sm69") cfg.smTarget = ShaderModelTarget::Sm69;
            else if (v == "6.8" || v == "6_8" || v == "sm6.8" || v == "sm68") cfg.smTarget = ShaderModelTarget::Sm68;
            else if (v == "5.0" || v == "5_0" || v == "sm5.0" || v == "sm50") cfg.smTarget = ShaderModelTarget::Sm50;
            else { std::fprintf(stderr, "Unknown %s '%s' (expected auto|6.9|6.8|5.0)\n", a.c_str(), v.c_str()); return 2; }
        }
        else if (a == "--no-mesh-shaders") cfg.enableMeshShaders = false;
        else if (a == "--meshlet-view") cfg.meshletView = true;
        else if (a == "--geom-only") cfg.geomOnly = true;
        else if (a == "--time") {
            cfg.streetTime = FindStreetTime(toLower(nextVal()));
            if (!cfg.streetTime) { std::fprintf(stderr, "Expected --time night or day\n"); return 2; }
            cfg.streetTimeExplicit = true;
        }
        else if (a == "--no-traffic-shadows") cfg.trafficShadows = false;
        else if (a == "--no-car-beads") cfg.noCarBeads = true;
        else if (a == "--previous-body") cfg.previousBody = true;
        else if (a == "--no-car-finish") cfg.carFinish = false;
        else if (a == "--no-street-surfaces") cfg.streetSurfaces = false;
        else if (a == "--no-glass-facades") cfg.glassFacades = false;
        else if (a == "--no-road-filter") cfg.roadFilter = false;
        else if (a == "--no-wet-asphalt") cfg.wetAsphalt = false;
        else if (a == "--no-night-light") cfg.nightLight = false;
        else if (a == "--no-traffic-lights") cfg.trafficLights = false;
        else if (a == "--no-tire-spray") cfg.tireSpray = false;
        else if (a == "--no-rail-brackets") cfg.railBrackets = false;
        else if (a == "--no-motion") cfg.noMotion = true;
        else if (a == "--no-paint-reflection") cfg.noPaintReflection = true;
        else if (a == "--drive-frames") {
            const std::string n = nextVal();
            if (n.empty() || n.size() > 5 || n.find_first_not_of("0123456789") != std::string::npos) return 2;
            cfg.driveFrames = (uint32_t)std::strtoul(n.c_str(), nullptr, 10);
            if (!cfg.driveFrames || cfg.driveFrames > 20000u) return 2;
        }
        else if (a == "--shot-frame") {
            const std::string n = nextVal();
            if (n.empty() || n.size() > 6 || n.find_first_not_of("0123456789") != std::string::npos) return 2;
            cfg.shotFrame = (uint32_t)std::strtoul(n.c_str(), nullptr, 10);
        }
        else if (a == "--adapter") cfg.adapterFilter = nextVal();
        else if (a == "--screenshot") cfg.screenshotPath = nextVal();
        else if (a == "--json") cfg.jsonPath = nextVal();
        else if (a == "--csv") cfg.csvPath = nextVal();
        else if (a == "--gpu-passes") cfg.gpuPassCsvPath = nextVal();
        else { std::fprintf(stderr, "Unknown option: %s\n", a.c_str()); return 2; }
    }

    if (listAdapters) {
        auto ads = EnumerateDxgiAdapters();
        std::printf("Hardware GPUs:\n");
        for (const auto& ad : ads) {
            std::printf("  [%u] %s (VEN_%04X DEV_%04X, %llu MB VRAM)\n",
                        ad.index, ad.name.c_str(), ad.vendorId, ad.deviceId,
                        (unsigned long long)ad.dedicatedVramMB);
        }
        return 0;
    }

    if (cfg.width < 160) cfg.width = 160;
    if (cfg.height < 120) cfg.height = 120;

    // Default to --mode single when --segment is given or --mode is omitted (preserves legacy screen-one.ps1 / screen-host2.ps1).
    if (!cfg.modeExplicit) {
        cfg.mode = BenchMode::Single;
    }
    if (cfg.mode == BenchMode::Single && !cfg.sceneFilter.empty() && !segmentExplicit) {
        const SceneDesc* sc = FindSceneByKey(cfg.sceneFilter);
        if (!sc) {
            std::fprintf(stderr, "Unknown --scene '%s'\n", cfg.sceneFilter.c_str());
            return 2;
        }
        segments = { { sc->id == SceneId::S1_Street ? "drive" : "dance" } };
    }

    if (cfg.compactPair) {
        if (cfg.vrsBloom || (compareRates && !cfg.vrsDiagnostics) ||
            (rateOrder && ((*rateOrder)[0] == vrs::StreetPass::Map1x1 || (*rateOrder)[1] == vrs::StreetPass::Map1x1))) {
            std::fprintf(stderr, "Use --compact-bloom alone, with --vrs-order off,on or on,off, or with --vrs-diagnostics.\n");
            return 2;
        }
        compareRates = true;
        cfg.vrsBloom = true; // Reuse the four-draw timer and diagnostic readback only.
    }
    if (cfg.vrsBloom && !compareRates) {
        std::fprintf(stderr, "Use --vrs-bloom with --vrs-compare or --vrs-diagnostics.\n");
        return 2;
    }
    const vrs::PassOrder bloomControl{vrs::StreetPass::Off, vrs::StreetPass::Map1x1};
    if (rateOrder && (!compareRates || (cfg.vrsDiagnostics && !(cfg.vrsBloom && *rateOrder == bloomControl)))) {
        std::fprintf(stderr, "Use --vrs-order with a timed pair or off,1x1 with bloom diagnostics.\n");
        return 2;
    }
    if (compareRates) {
        if (cfg.mode != BenchMode::Single || segmentExplicit || cfg.offscreen || cfg.geomOnly ||
            cfg.driveFrames || cfg.warmupExplicit || cfg.secondsExplicit || cfg.fromSeconds != 0 ||
            !cfg.gpuPassCsvPath.empty() || !cfg.screenshotPath.empty() ||
            (!cfg.sceneFilter.empty() && cfg.sceneFilter != "s1") ||
            apis.size() != 1 || apis.front() != ApiKind::D3D12) {
            std::fprintf(stderr, "Use --vrs-compare --api d3d12 with a visible single street scene and no timing overrides.\n");
            return 2;
        }
        cfg.vrsPair = true;
        cfg.driveFrames = kRateStart + kRateCount;
        cfg.warmupExplicit = true;
        cfg.warmupSeconds = 0;
        cfg.seconds = 60;
        cfg.showHud = false;
        cfg.sceneFilter = "s1";
        segments = { { "drive" } };
    }

    // Legacy drive validations (gated to --mode single --segment drive only, never blocking Concert!)
    const bool singleDriveOnly = (cfg.mode == BenchMode::Single && segments.size() == 1 && std::string(segments[0].name) == "drive");
    if (!singleDriveOnly && cfg.foliage != Hedge::Off) {
        std::fprintf(stderr, "Use --foliage with the single street scene.\n");
        return 2;
    }
    if (singleDriveOnly) {
        if (!cfg.warmupExplicit) cfg.warmupSeconds = 3.0;
        if (cfg.driveFrames && (cfg.warmupSeconds != 0.0 || cfg.showHud ||
                                !(cfg.seconds > 0.0 && cfg.seconds <= 170.0))) {
            std::fprintf(stderr, "--drive-frames requires --warmup 0 --no-hud and --seconds in (0, 170].\n");
            return 2;
        }
        if (!segmentValues.empty() || cfg.offscreen) {
            std::fprintf(stderr, "Drive requires a visible window and does not take crowd options.\n");
            return 2;
        }
        if (windowRequested && (cfg.fromSeconds >= 15.0 ||
            (cfg.driveFrames ? (cfg.fromSeconds + (double)cfg.driveFrames / 60.0 > 15.0)
                             : (cfg.seconds <= 0.0 || cfg.fromSeconds + cfg.seconds > 15.0)))) {
            std::fprintf(stderr, "The selected window must fit in the 15 s route.\n");
            return 2;
        }
        cfg.fixedStep = cfg.fixedStep || (cfg.driveFrames != 0);
    }

    // Configure CPU crowd segments
    for (CrowdConfig& s : segments) {
        if (s.fans == 0) continue;
        if (cfg.preset == Preset::Ultra) {
            s.detailed = true;
            s.fans = kUltraFans;
            s.frames = kUltraFrames;
        }
        for (const auto& [field, value] : segmentValues) s.*field = value;
        if (cfg.warmupExplicit) s.warmupFrames = (uint32_t)(std::max(cfg.warmupSeconds, 0.0) * 60.0);
        if (s.backgroundThreads == kOtherCores) s.backgroundThreads = std::max(2u, std::thread::hardware_concurrency()) - 1u;
        s.fans = std::clamp(s.fans, 1u, 4000u);
        s.recordThreads = std::clamp(s.recordThreads, 1u, 64u);
        s.lists = std::clamp(s.lists, 1u, 256u);
        s.submits = std::clamp(s.submits, 1u, s.lists);
        s.frames = std::max(s.frames, 1u);
    }

    // Load Nagi Studio model when Concert can run and --no-model is not set
    StudioModel studio{};
    if (!cfg.noModel && !singleDriveOnly) {
        const std::string mpath = cfg.modelPath.empty() ? ResolveSidecarPath("nagi_studio.npack") : cfg.modelPath;
        if (!mpath.empty()) {
            std::string merr;
            if (LoadStudioModel(mpath, studio, merr)) {
                std::printf("  Loaded Nagi Studio model: %s (v%u, %zu verts, %zu tris, %zu meshlets, %u joints, %u anim frames @ %.0ffps, %zu cam frames, %ux%u atlas)\n",
                            mpath.c_str(), studio.packVersion, studio.vertices.size(), studio.indices.size() / 3,
                            studio.meshlets.size(), studio.numJoints, studio.animFrames, studio.animFps,
                            studio.camFrames.size(), studio.atlasSize, studio.atlasSize);
            } else {
                std::fprintf(stderr, "  Warning: failed to load '%s' (%s); falling back to procedural stage\n",
                             mpath.c_str(), merr.c_str());
            }
        }
    }

    // Load dance soundtrack only for windowed single-segment Concert
    AudioPlayer audio{};
    if (cfg.mode == BenchMode::Single && !singleDriveOnly && !cfg.offscreen && !cfg.noAudio && !cfg.fixedStep) {
        const std::string apath = cfg.audioPath.empty() ? ResolveSidecarPath("nagi_dance.wav") : cfg.audioPath;
        if (!apath.empty()) {
            std::string aerr;
            if (audio.LoadWav(apath, aerr)) {
                std::printf("  Loaded dance soundtrack: %s (%.2fs, %u Hz, %uch)\n",
                            apath.c_str(), audio.DurationSeconds(), audio.SampleRate(), (unsigned)audio.Channels());
            } else {
                std::fprintf(stderr, "  Warning: failed to load audio '%s' (%s); continuing silently\n",
                             apath.c_str(), aerr.c_str());
            }
        }
    }

    std::printf("===============================================================================\n");
    std::printf("  NAGI BENCH%s  |  Mode: %s  |  %ux%u  |  Preset: %s  |  %s\n",
                studio.loaded ? " (STUDIO)" : "",
                BenchModeName(cfg.mode), cfg.width, cfg.height, PresetName(cfg.preset),
                cfg.offscreen ? "OFFSCREEN" : (cfg.fullscreen ? "FULLSCREEN" : "WINDOWED"));
    std::printf("===============================================================================\n");

    const bool multiScene = (cfg.mode != BenchMode::Single);
    std::unique_ptr<GpuPassLog> passLog;
    if (!cfg.gpuPassCsvPath.empty()) {
        passLog = std::make_unique<GpuPassLog>(cfg.gpuPassCsvPath, multiScene);
    }

    std::vector<BenchResult> results;
    if (compareRates) {
        const std::vector<const SceneDesc*> street = {FindSceneById(SceneId::S1_Street)};
        const vrs::PassOrder defaults{vrs::StreetPass::Off, vrs::StreetPass::On};
        for (const auto pass : rateOrder.value_or(defaults)) {
            cfg.streetPass = cfg.compactPair ? vrs::StreetPass::Off : pass;
            cfg.compactBloom = cfg.compactPair && pass == vrs::StreetPass::On;
            const bool enabled = pass != vrs::StreetPass::Off;
            const bool control = pass == vrs::StreetPass::Map1x1;
            const bool second = !results.empty();
            auto run = RunApiSession(ApiKind::D3D12, cfg, street, nullptr, nullptr, {}, nullptr);
            if (cfg.compactPair) {
                run.segment = cfg.vrsDiagnostics ? "diagnostic_compact_" : "compact_";
                run.segment += cfg.compactBloom ? "reduced_off" : "full_off";
            } else {
                run.segment = cfg.vrsDiagnostics ? "diagnostic_" : "vrs_";
                if (cfg.vrsBloom) run.segment += "bloom_";
                if (control) run.segment += cfg.vrsBloom ? "1x1" : "map_1x1";
                else run.segment += enabled ? "requested" : "off";
            }

            if (run.ok && run.valid) {
                bool same = run.driveSamples.size() == kRateCount;
                if (second) {
                    const auto& base = results.front();
                    same = same && base.vendorId == run.vendorId && base.deviceId == run.deviceId &&
                           base.gpuName == run.gpuName && base.shaderModel == run.shaderModel &&
                           base.width == run.width && base.height == run.height && base.suiteHash == run.suiteHash;
                }
                for (size_t i = 0; same && i < run.driveSamples.size(); ++i) {
                    const auto& sample = run.driveSamples[i];
                    same = sample.frame == kRateStart + i && sample.step == sample.frame && !sample.capture;
                    if (second) same = same && sample.step == results.front().driveSamples[i].step;
                }
                if (!same) {
                    run.valid = false;
                    run.invalidReason = "vrs_unmatched_frames_or_device";
                } else if (second && cfg.vrsDiagnostics) {
                    const auto& base = results.front();
                    const size_t row = size_t(run.width) * 4;
                    vrs::ImageError error;
                    for (size_t j = 0; j < std::size(kRateFrames); ++j) {
                        const auto& a = base.rateImages[j];
                        const auto& b = run.rateImages[j];
                        if (a.frame != kRateFrames[j] ||
                            !error.Add(a.frame, b.frame, a.bgra.data(), a.bgra.size(), row,
                                       b.bgra.data(), b.bgra.size(), row, run.width, run.height)) {
                            run.valid = false;
                            run.invalidReason = "vrs_image_pair_mismatch";
                            break;
                        }
                    }
                    if (run.valid) {
                        run.rateError = error;
                        if (control && error.peak != 0) {
                            run.valid = false;
                            run.invalidReason = "vrs_1x1_rgb_mismatch";
                        }
                    }
                    results.front().rateImages.clear();
                    run.rateImages.clear();
                }
            }
            std::printf("%s %s (frames 60..179): %s\n", cfg.compactPair ? "Bloom" : "VRS", run.segment.c_str(),
                        run.ok && run.valid ? "complete" : "incomplete");
            if (cfg.vrsDiagnostics)
                std::printf("  Shader rate: %s | Execution: unknown\n", RateUsage(run));
            results.push_back(std::move(run));
            if (!results.back().ok || !results.back().valid) break;
        }
    } else if (multiScene) {
        std::vector<const SceneDesc*> sceneList;
        size_t tableCount = 0;
        const SceneDesc* table = GetSceneTable(tableCount);
        if (!cfg.sceneFilter.empty()) {
            const SceneDesc* sc = FindSceneByKey(cfg.sceneFilter);
            if (!sc) {
                std::fprintf(stderr, "Unknown --scene '%s'\n", cfg.sceneFilter.c_str());
                return 2;
            }
            sceneList.push_back(sc);
        } else {
            for (size_t i = 0; i < tableCount; ++i) sceneList.push_back(&table[i]);
        }

        const bool multiApi = apis.size() > 1;
        for (ApiKind api : apis) {
            const std::string shot = WithSuffix(cfg.screenshotPath, ApiName(api), multiApi);
            BenchResult r = RunApiSession(api, cfg, sceneList, studio.loaded ? &studio : nullptr,
                                          nullptr, shot, passLog.get());
            if (!r.ok) {
                std::fprintf(stderr, "  [%s] FAILED: %s\n", ApiName(api), r.error.c_str());
            } else {
                std::printf("  [%s %s] DONE (%s, valid=%s): Avg %7.1f FPS (%6.3f ms) | 1%% Low %6.1f | 1%% Time %6.1f | p99 %6.3f ms | %u frames | hash %.12s\n",
                            ApiName(api), r.shaderModel.c_str(), BenchModeName(r.mode),
                            r.valid ? "true" : "false",
                            r.nullAvgFps ? 0.0 : r.avgFps, r.avgMs, r.low1PctFps, r.low1PctTimeFps,
                            r.p99Ms, r.measuredFrames, r.suiteHash.c_str());
            }
            std::fflush(stdout);
            results.push_back(std::move(r));
        }
    } else {
        const bool multiRun = apis.size() * segments.size() > 1;
        for (const CrowdConfig& segment : segments) {
            cfg.crowd = segment;
            const SceneDesc* desc = (std::string(segment.name) == "drive")
                ? FindSceneById(SceneId::S1_Street)
                : FindSceneById(SceneId::Concert);
            std::vector<const SceneDesc*> sceneList = { desc };
            for (ApiKind api : apis) {
                const std::string tag = (std::string(segment.name) == "dance" || std::string(segment.name) == "drive")
                    ? std::string(ApiName(api))
                    : (std::string(segment.name) + "_" + ApiName(api));
                const std::string shot = WithSuffix(cfg.screenshotPath, tag, multiRun);
                BenchResult r = RunApiSession(api, cfg, sceneList, studio.loaded ? &studio : nullptr,
                                              audio.IsLoaded() ? &audio : nullptr, shot, passLog.get());
                if (!r.ok) {
                    std::fprintf(stderr, "  [%s] FAILED: %s\n", ApiName(api), r.error.c_str());
                } else {
                    std::printf("  [%s %s] DONE: Avg %7.1f FPS (%6.3f ms) | 1%% Low %6.1f FPS | 1%% Time %6.1f FPS | p99 %6.3f ms | %u frames\n",
                                ApiName(api), r.shaderModel.c_str(), r.avgFps, r.avgMs,
                                r.low1PctFps, r.low1PctTimeFps, r.p99Ms, r.measuredFrames);
                }
                std::fflush(stdout);
                results.push_back(std::move(r));
            }
        }
    }

    bool allOk = !compareRates || (results.size() == 2 && results[0].valid && results[1].valid);
    bool anyGpu = false, anyCpu = false;
    auto isCpuSeg = [](const std::string& seg) {
        return seg == "concert" || seg == "parallel" || seg == "shortlists" || seg == "fullcpu";
    };
    for (const auto& r : results) {
        allOk = allOk && r.ok;
        (isCpuSeg(r.segment) ? anyCpu : anyGpu) = true;
    }
    const char* rule = "---------------------------------------------------------------------------------------------------";
    if (anyGpu) {
        std::printf("\n%s\n  %-8s | %-9s | %-8s | %9s | %9s | %9s | %9s | %8s | %8s\n%s\n", rule,
                    "API", "Shader", "Mode", "Avg FPS", "1% Low", "1% Time", "Avg ms", "p99 ms", "Frames", rule);
        for (const auto& r : results) {
            if (isCpuSeg(r.segment)) continue;
            if (!r.ok) {
                std::printf("  %-8s | %-9s | %-8s | FAILED (%s)\n",
                            ApiName(r.api), r.shaderModel.c_str(), BenchModeName(r.mode), r.error.c_str());
            } else if (r.nullAvgFps || r.mode == BenchMode::Validate) {
                std::printf("  %-8s | %-9s | %-8s | %9s | %9.1f | %9.1f | %9.3f | %8.3f | %8u\n",
                            ApiName(r.api), r.shaderModel.c_str(), BenchModeName(r.mode), "null",
                            r.low1PctFps, r.low1PctTimeFps, r.avgMs, r.p99Ms, r.measuredFrames);
            } else {
                std::printf("  %-8s | %-9s | %-8s | %9.1f | %9.1f | %9.1f | %9.3f | %8.3f | %8u\n",
                            ApiName(r.api), r.shaderModel.c_str(), BenchModeName(r.mode), r.avgFps,
                            r.low1PctFps, r.low1PctTimeFps, r.avgMs, r.p99Ms, r.measuredFrames);
            }
        }
        std::printf("%s\n", rule);
    }
    if (anyCpu) {
        std::printf("\n  CPU-limited segments, average per frame in ms\n%s%s\n  %-10s | %-6s | %7s | %7s | %7s | %6s | %6s | %6s | %6s | %6s | %7s | %7s | %-5s | %s\n%s%s\n",
                    rule, rule + 40,
                    "Segment", "API", "FPS", "1% Low", "Draws", "Sim", "Record", "Submit", "Pres.", "Wait",
                    "CPU ms", "us/draw", "Limit", "Work", rule, rule + 40);
        for (const auto& r : results) {
            if (!isCpuSeg(r.segment)) continue;
            if (!r.ok) {
                std::printf("  %-10s | %-6s | FAILED (%s)\n", r.segment.c_str(), ApiName(r.api), r.error.c_str());
                continue;
            }
            std::printf("  %-10s | %-6s | %7.1f | %7.1f | %7.0f | %6.3f | %6.3f | %6.3f | %6.3f | %6.3f | %7.3f | %7.3f | %-5s | %08x",
                        r.segment.c_str(), ApiName(r.api), r.avgFps, r.low1PctFps, r.drawsPerFrame,
                        r.simMs, r.recordMs, r.submitMs, r.presentMs, r.waitMs,
                        r.processCpuMs, (r.recordMs + r.submitMs) * 1000.0 / std::max(r.drawsPerFrame, 1.0),
                        IsGpuLimited(r) ? "GPU" : "CPU",
                        (uint32_t)(r.workHash ^ (r.workHash >> 32)));
            if (r.backgroundUnits > 0.0) std::printf(" | background %.0f units/s", r.backgroundUnits);
            std::printf("\n");
            for (const auto& other : results) {
                if (other.ok && other.segment == r.segment && other.workHash != r.workHash) {
                    std::printf("  WARNING: '%s' has different work in %s and %s\n",
                                r.segment.c_str(), ApiName(r.api), ApiName(other.api));
                    allOk = false;
                }
            }
        }
        std::printf("%s%s\n", rule, rule + 40);
    }

    if (!cfg.jsonPath.empty()) {
        std::ofstream jf(cfg.jsonPath, std::ios::binary | std::ios::trunc);
        if (jf) {
            WriteBenchResultsJson(jf, cfg, results, passLog != nullptr);
            jf.close();
        }
        if (jf) {
            std::printf("Wrote JSON: %s\n", cfg.jsonPath.c_str());
        } else {
            std::fprintf(stderr, "Cannot write JSON: %s\n", cfg.jsonPath.c_str());
            allOk = false;
        }
    }

    if (!cfg.csvPath.empty()) {
        std::ofstream cf(cfg.csvPath, std::ios::binary | std::ios::trunc);
        if (cf) {
            if (multiScene) {
                cf << "api,frame,frametime_ms,segment,scene\n";
                for (const auto& r : results) {
                    for (size_t k = 0; k < r.frameTimesMs.size(); ++k) {
                        const char* sc = (k < r.frameScenes.size()) ? r.frameScenes[k].c_str() : "concert";
                        cf << ApiName(r.api) << "," << (compareRates ? k + kRateStart : k) << "," << r.frameTimesMs[k] << "," << r.segment << "," << sc << "\n";
                    }
                }
            } else {
                cf << "api,frame,frametime_ms,segment\n";
                for (const auto& r : results) {
                    for (size_t k = 0; k < r.frameTimesMs.size(); ++k) {
                        cf << ApiName(r.api) << "," << (compareRates ? k + kRateStart : k) << "," << r.frameTimesMs[k] << "," << r.segment << "\n";
                    }
                }
            }
            cf.close();
            if (cf) {
                std::printf("Wrote CSV: %s\n", cfg.csvPath.c_str());
            } else {
                std::fprintf(stderr, "Cannot write CSV: %s\n", cfg.csvPath.c_str());
                allOk = false;
            }
        } else {
            std::fprintf(stderr, "Cannot open CSV: %s\n", cfg.csvPath.c_str());
            allOk = false;
        }
    }

    if (passLog) {
        std::string perr;
        if (passLog->Write(perr)) {
            std::printf("Wrote GPU pass CSV: %s (%u frames, %u dropped, %u over limit %u)\n",
                        passLog->Path().c_str(), passLog->FrameCount(), passLog->DroppedCount(),
                        passLog->OverflowCount(), GpuPassLog::kMaxFramesPerApi);
        } else {
            std::fprintf(stderr, "  GPU pass CSV failed: %s\n", perr.c_str());
            allOk = false;
        }
    }

    return allOk ? 0 : 1;
}
