// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The experiment list and its sources (ddi-trace.h): the environment variable, the application profile in
// HKLM\SOFTWARE\amdgpu-wddm\D3D12\Applications\<image>, the machine-wide value under
// HKLM\SOFTWARE\amdgpu-wddm\D3D12, the "none" value, the refusals and the "-off" form every driver default is
// read through. The registry part is read only: this test creates no key, so its own image has no profile, the
// machine-wide value does not exist on a build machine, and both resolve to None without the variable.
// The test runs in the flavour of the shell it is built with (build-umd-d3d12.ps1, -Lab or not): a lab build
// checks that the variable wins, a release build that it changes nothing (BD-167).
// The class of each switch name (experiment-class.h, kD3D12Switches): both flavours check the rule of both builds,
// because admit_switches takes the flavour as a parameter.
#include "ddi-trace.h"
#include "shader-model-limit.h"
#include <cassert>
#include <cstdio>
#include <string>

using native12::DdiExperimentSource;
namespace detail = native12::ddi_detail;

static const char kVariable[] = "AMDGPU_WDDM_D3D12_EXPERIMENT";

static native12::DdiExperimentValue with_variable(const char* value) {
    assert(SetEnvironmentVariableA(kVariable, value));
    return detail::read_experiment();
}

// The list that a build of one flavour honours, and the names that it drops.
struct Admitted {
    std::string kept, dropped;
    native12::SwitchAdmission count;
};
static Admitted admit(const char* list, bool lab_build) {
    char text[256]{}, dropped[256]{};
    std::snprintf(text, sizeof(text), "%s", list);
    Admitted out;
    out.count = native12::admit_switches(text, native12::kD3D12Switches, lab_build, dropped);
    out.kept = text;
    out.dropped = dropped;
    return out;
}

int main() {
    // Syntax: lower-case letters, digits, hyphens and commas only.
    assert(detail::experiment_syntax(""));
    assert(detail::experiment_syntax("present-cached,raytracing-tier,a1"));
    assert(!detail::experiment_syntax("Present-cached"));
    assert(!detail::experiment_syntax("a b"));
    assert(!detail::experiment_syntax("a;b"));

    // Matching names whole entries only.
    assert(native12::ddi_experiment_listed("a,bb,c", "bb"));
    assert(native12::ddi_experiment_listed("a,bb,c", "c"));
    assert(native12::ddi_experiment_listed("a,bb,c", "a"));
    assert(!native12::ddi_experiment_listed("a,bb,c", "b"));
    assert(!native12::ddi_experiment_listed("a,bb,c", "bb,c"));
    assert(!native12::ddi_experiment_listed("a,bb,c", ""));
    assert(!native12::ddi_experiment_listed("", "a"));
    assert(!native12::ddi_experiment_listed(nullptr, "a"));

    // M15.14: the increment-2 token carries a geometry, and the parser still reads it exactly, because
    // increment 3 counts it as an explicit on (scanout-mode.h). The parser itself stays strict: a token
    // that is not a geometry is no geometry. The off switch is no geometry either.
    unsigned width = 0, height = 0;
    width = height = 7;
    assert(!native12::ddi_experiment_scanout("scanout-flip-off", &width, &height));
    assert(width == 7 && height == 7);
    assert(detail::experiment_syntax("scanout-flip-off"));
    width = height = 0;
    assert(native12::ddi_experiment_scanout("scanout-flip-1920x1200", &width, &height));
    assert(width == 1920 && height == 1200);
    width = height = 0;
    assert(native12::ddi_experiment_scanout("raytracing-tier,scanout-flip-1280x720,present-cached", &width, &height));
    assert(width == 1280 && height == 720);
    for (const char* refused : {"scanout-flip", "scanout-flip-", "scanout-flip-1920", "scanout-flip-1920x",
                                "scanout-flip-x1200", "scanout-flip-0x1200", "scanout-flip-1920x0",
                                "scanout-flip-1920x1200x2", "scanout-flip-1920-1200", "scanout-flip-123456x1200",
                                "scanout-flip-1920x1200-", "ascanout-flip-1920x1200", "", "a,b"}) {
        width = height = 7;
        assert(!native12::ddi_experiment_scanout(refused, &width, &height));
        assert(width == 7 && height == 7);   // a refusal writes neither output
    }
    assert(!native12::ddi_experiment_scanout(nullptr, &width, &height));
    assert(!native12::ddi_experiment_scanout("scanout-flip-1920x1200", nullptr, &height));
    assert(!native12::ddi_experiment_scanout("scanout-flip-1920x1200", &width, nullptr));
    // The token is also syntax the experiment reader accepts, so it can actually be set.
    assert(detail::experiment_syntax("scanout-flip-1920x1200"));

    // The profile key: the image file name after the last separator, either kind.
    wchar_t key[128]{};
    assert(detail::application_profile_key(L"C:\\Games\\bin\\x64_dx12\\witcher3.exe", key, 128));
    assert(!std::wcscmp(key, L"SOFTWARE\\amdgpu-wddm\\D3D12\\Applications\\witcher3.exe"));
    assert(detail::application_profile_key(L"C:/Games/witcher3.exe", key, 128));
    assert(!std::wcscmp(key, L"SOFTWARE\\amdgpu-wddm\\D3D12\\Applications\\witcher3.exe"));
    assert(detail::application_profile_key(L"witcher3.exe", key, 128));
    assert(!detail::application_profile_key(L"C:\\Games\\", key, 128));
    assert(!detail::application_profile_key(L"C:\\Games\\witcher3.exe", key, 40));

    native12::DdiExperimentValue v{};
    // The two registry sources together: the profile's list, then the machine-wide list.
    v = detail::combine_experiment(1, "present-cached", 1, "deferred-replay-off");
    assert(v.source == DdiExperimentSource::ProfileAndMachine && !std::strcmp(v.text, "present-cached,deferred-replay-off"));
    v = detail::combine_experiment(0, "", 1, "deferred-replay-off");
    assert(v.source == DdiExperimentSource::Machine && !std::strcmp(v.text, "deferred-replay-off"));
    v = detail::combine_experiment(1, "present-cached", 0, "");
    assert(v.source == DdiExperimentSource::Profile && !std::strcmp(v.text, "present-cached"));
    v = detail::combine_experiment(0, "", 0, "");
    assert(v.source == DdiExperimentSource::None && !v.text[0]);
    // A profile of exactly "none" turns the machine-wide switches off for that game too.
    v = detail::combine_experiment(1, "none", 1, "deferred-replay-off");
    assert(v.source == DdiExperimentSource::Profile && !v.text[0]);
    // A machine-wide "none" or empty value adds nothing.
    v = detail::combine_experiment(1, "present-cached", 1, "none");
    assert(v.source == DdiExperimentSource::ProfileAndMachine && !std::strcmp(v.text, "present-cached"));
    v = detail::combine_experiment(1, "present-cached", 1, "");
    assert(!std::strcmp(v.text, "present-cached"));
    v = detail::combine_experiment(0, "", 1, "none");
    assert(v.source == DdiExperimentSource::Machine && !v.text[0]);
    // An invalid value of either source gives no switch at all.
    v = detail::combine_experiment(-1, "", 1, "deferred-replay-off");
    assert(v.source == DdiExperimentSource::Invalid && !v.text[0]);
    v = detail::combine_experiment(1, "present-cached", -1, "");
    assert(v.source == DdiExperimentSource::Invalid && !v.text[0]);
    v = detail::combine_experiment(1, "Present-Cached", 1, "deferred-replay-off");
    assert(v.source == DdiExperimentSource::Invalid && !v.text[0]);
    // The longest single value fits; a joined list too long for the buffer is refused, never cut.
    const std::string full(255, 'a');
    v = detail::combine_experiment(1, full.c_str(), 0, "");
    assert(v.source == DdiExperimentSource::Profile && std::strlen(v.text) == 255);
    v = detail::combine_experiment(1, std::string(200, 'a').c_str(), 1, std::string(54, 'b').c_str());
    assert(v.source == DdiExperimentSource::ProfileAndMachine && std::strlen(v.text) == 255);
    v = detail::combine_experiment(1, std::string(200, 'a').c_str(), 1, std::string(55, 'b').c_str());
    assert(v.source == DdiExperimentSource::Invalid && !v.text[0]);
    // A switch of the machine-wide list is found in the joined list.
    v = detail::combine_experiment(1, "present-cached", 1, "scanout-flip-off");
    assert(native12::ddi_experiment_listed(v.text, "scanout-flip-off") && native12::ddi_experiment_listed(v.text, "present-cached"));

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    // Lab build: the variable wins whenever it is present.
    v = with_variable("raytracing-tier,present-cached");
    assert(v.source == DdiExperimentSource::Environment && !std::strcmp(v.text, "raytracing-tier,present-cached"));
    v = with_variable("none");
    assert(v.source == DdiExperimentSource::Environment && !v.text[0]);
    v = with_variable("");
    assert(v.source == DdiExperimentSource::Environment && !v.text[0]);
    v = with_variable("Raytracing-Tier");
    assert(v.source == DdiExperimentSource::Invalid && !v.text[0]);
    const std::string long_list(300, 'a');
    v = with_variable(long_list.c_str());
    assert(v.source == DdiExperimentSource::Invalid && !v.text[0]);
    const std::string longest(255, 'a');
    v = with_variable(longest.c_str());
    assert(v.source == DdiExperimentSource::Environment && std::strlen(v.text) == 255);

    // The "-off" form: every driver default is read through it, and it matches whole entries only. This is the
    // first read of the process (ddi_experiment_value), so the list stays in force for the checks below.
    v = with_variable("deferred-replay-off,raytracing-tier12-off,import-residency-release-on");
    assert(v.source == DdiExperimentSource::Environment);
    assert(native12::ddi_experiment_off("deferred-replay"));
    // A lab build honours the lab switches.
    assert(native12::ddi_experiment("raytracing-tier12-off"));
    assert(native12::ddi_experiment("import-residency-release-on"));
    assert(!native12::ddi_experiment_value().dropped[0]);
#else
    // Release build (BD-167): the shell has no lookup of the variable, so no value of it is a source, and the
    // first read of the process (ddi_experiment_value) finds no list either.
    for (const char* value : {"raytracing-tier,present-cached", "none", "", "Raytracing-Tier", "deferred-replay-off"}) {
        v = with_variable(value);
        assert(v.source == DdiExperimentSource::None && !v.text[0]);
    }
    assert(!native12::ddi_experiment_off("deferred-replay"));
    assert(native12::ddi_experiment_listed("deferred-replay-off", "deferred-replay-off"));
    assert(!native12::ddi_experiment("raytracing-tier12-off"));
    assert(!native12::ddi_experiment("import-residency-release-on"));
#endif
    assert(!native12::ddi_experiment_off("deferred-repla"));
    assert(!native12::ddi_experiment_off("replay"));
    assert(!native12::ddi_experiment_off(""));
    assert(!native12::ddi_experiment_off(nullptr));
    // The positive name of a default is accepted and turns nothing off.
    assert(!native12::ddi_experiment_listed("raytracing-tier,recording-bind", "raytracing-tier-off"));
    // The shader model switches (adapter-caps.cpp): valid syntax, matched whole, neither one implies the other.
    assert(detail::experiment_syntax("shader-model-67-off,shader-model-68-off"));
    assert(native12::ddi_experiment_listed("present-cached,shader-model-68-off", "shader-model-68-off"));
    assert(!native12::ddi_experiment_listed("shader-model-68-off", "shader-model-67-off"));
    assert(!native12::ddi_experiment_listed("shader-model-67", "shader-model-67-off"));
    // Their place among the sources of the shader model limit: below the program's own value of the setting
    // ShaderModelLimit, above its value for all programs.
    {
        using amdgpu_wddm::app_settings::Source;
        using amdgpu_wddm::app_settings::Value;
        const auto model = [](Value v, bool off67, bool off68) { return native12::shader_model_limit(v, off67, off68).model; };
        const D3D_SHADER_MODEL none{};
        assert(model({}, false, false) == none);
        assert(model({}, false, true) == D3D_SHADER_MODEL_6_7 && model({}, true, false) == D3D_SHADER_MODEL_6_6);
        assert(model({}, true, true) == D3D_SHADER_MODEL_6_6);
        assert(model({605, Source::Global}, false, false) == D3D_SHADER_MODEL_6_5);
        assert(model({605, Source::Global}, false, true) == D3D_SHADER_MODEL_6_7);
        for (const Source own : {Source::Application, Source::Environment}) {
            assert(model({501, own}, true, true) == D3D_SHADER_MODEL_5_1);
            assert(model({609, own}, false, true) == D3D_SHADER_MODEL_6_9);
            assert(model({0, own}, true, true) == none);
        }
        assert(!std::strcmp(native12::shader_model_limit({}, true, true).source, "shader-model-67-off"));
        assert(!std::strcmp(native12::shader_model_limit({605, Source::Application}, true, true).source, "application"));
    }
    // A name too long for the "-off" buffer is no switch, never an accidental off.
    assert(!native12::ddi_experiment_off(std::string(60, 'a').c_str()));

    // The table: each name is in the syntax of the list, and no name has two rows.
    for (const native12::SwitchRow& row : native12::kD3D12Switches) {
        assert(row.name[0] && detail::experiment_syntax(row.name) && !std::strchr(row.name, ','));
        unsigned rows = 0;
        for (const native12::SwitchRow& other : native12::kD3D12Switches)
            if (!std::strcmp(row.name, other.name)) ++rows;
        assert(rows == 1);
        // A release build drops each lab name and keeps each other name. A lab build keeps each name.
        const std::string token = row.parameter ? std::string(row.name) + "1920x1200" : std::string(row.name);
        const Admitted release = admit(token.c_str(), false), lab = admit(token.c_str(), true);
        const bool lab_only = row.cls == native12::SwitchClass::Lab;
        assert(release.kept == (lab_only ? "" : token) && release.dropped == (lab_only ? token : ""));
        assert(release.count.lab == (lab_only ? 1u : 0u) && !release.count.unknown);
        assert(lab.kept == token && lab.dropped.empty() && lab.count.kept == 1);
    }
    // The switches that can stop the GPU or lose the device are lab names. This list is the reason for the rule.
    for (const char* name : {"import-residency-release-on", "release-two-phase-off", "import-progress-gate-off",
                             "import-quarantine-off", "fence-wait-accept-off", "shared-create-retry-off",
                             "raytracing-tier12-off"}) {
        const native12::SwitchRow* row = native12::switch_row(native12::kD3D12Switches, name);
        assert(row && row->cls == native12::SwitchClass::Lab);
        assert(admit(name, false).kept.empty());
    }
    // BD-373 step 5: the ENGINE LAYOUT record of buffers is a default, so its off switch is a Feature name that a
    // release shell honours, and the old lab name is accepted and changes nothing.
    {
        const native12::SwitchRow* off = native12::switch_row(native12::kD3D12Switches, "engine-layout-buffers-off");
        assert(off && off->cls == native12::SwitchClass::Feature);
        assert(admit("engine-layout-buffers-off", false).kept == "engine-layout-buffers-off");
        const native12::SwitchRow* old = native12::switch_row(native12::kD3D12Switches, "engine-layout-buffers");
        assert(old && old->cls == native12::SwitchClass::Accepted);
        assert(admit("engine-layout-buffers", false).kept == "engine-layout-buffers");
    }
    // private-tiled (64-bit default Probe, 32-bit opt-in) and private-tiled-off (rollback to Linear) are
    // SwitchClass::Feature switches honoured in both release and lab builds.
    {
        const native12::SwitchRow* on = native12::switch_row(native12::kD3D12Switches, "private-tiled");
        assert(on && on->cls == native12::SwitchClass::Feature && !on->parameter);
        assert(admit("private-tiled", false).kept == "private-tiled" && admit("private-tiled", false).dropped.empty());
        assert(admit("private-tiled", true).kept == "private-tiled" && admit("private-tiled", true).dropped.empty());
        const native12::SwitchRow* off = native12::switch_row(native12::kD3D12Switches, "private-tiled-off");
        assert(off && off->cls == native12::SwitchClass::Feature && !off->parameter);
        assert(admit("private-tiled-off", false).kept == "private-tiled-off" && admit("private-tiled-off", false).dropped.empty());
        assert(admit("private-tiled-off", true).kept == "private-tiled-off" && admit("private-tiled-off", true).dropped.empty());
        v = detail::combine_experiment(1, "private-tiled-off", 0, "");
        assert(v.source == DdiExperimentSource::Profile && native12::ddi_experiment_listed(v.text, "private-tiled-off"));
    }
    // private-slab-off (Wave 9B rollback for PrivateCommittedSlabPool) is a SwitchClass::Feature switch in both flavours.
    {
        const native12::SwitchRow* off = native12::switch_row(native12::kD3D12Switches, "private-slab-off");
        assert(off && off->cls == native12::SwitchClass::Feature && !off->parameter);
        assert(admit("private-slab-off", false).kept == "private-slab-off" && admit("private-slab-off", false).dropped.empty());
        assert(admit("private-slab-off", true).kept == "private-slab-off" && admit("private-slab-off", true).dropped.empty());
    }
    // shadow-primary-off is a SwitchClass::Feature rollback in both flavours; shadow-primary is Lab-only (compiled out of release).
    {
        const native12::SwitchRow* off = native12::switch_row(native12::kD3D12Switches, "shadow-primary-off");
        assert(off && off->cls == native12::SwitchClass::Feature && !off->parameter);
        assert(admit("shadow-primary-off", false).kept == "shadow-primary-off" && admit("shadow-primary-off", false).dropped.empty());
        assert(admit("shadow-primary-off", true).kept == "shadow-primary-off" && admit("shadow-primary-off", true).dropped.empty());
        const native12::SwitchRow* lab = native12::switch_row(native12::kD3D12Switches, "shadow-primary");
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        assert(lab && lab->cls == native12::SwitchClass::Lab && !lab->parameter);
        assert(admit("shadow-primary", true).kept == "shadow-primary" && admit("shadow-primary", true).dropped.empty());
        const Admitted rel = admit("shadow-primary", false);
        assert(rel.kept.empty() && rel.dropped == "shadow-primary" && rel.count.lab == 1u);
#else
        assert(lab == nullptr);
        const Admitted rel = admit("shadow-primary", false);
        assert(rel.kept.empty() && rel.dropped == "shadow-primary" && rel.count.unknown == 1u);
#endif
    }
    // adaptive-replay-off (Fast-Path 1C rollback) is a SwitchClass::Feature switch in both flavours.
    {
        const native12::SwitchRow* off = native12::switch_row(native12::kD3D12Switches, "adaptive-replay-off");
        assert(off && off->cls == native12::SwitchClass::Feature && !off->parameter);
        assert(admit("adaptive-replay-off", false).kept == "adaptive-replay-off" && admit("adaptive-replay-off", false).dropped.empty());
        assert(admit("adaptive-replay-off", true).kept == "adaptive-replay-off" && admit("adaptive-replay-off", true).dropped.empty());
    }
    // null-draw-ceiling (Stage 0b ceiling probe) is strictly compiled into the lab flavour only.
    {
        const native12::SwitchRow* row = native12::switch_row(native12::kD3D12Switches, "null-draw-ceiling");
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        assert(row && row->cls == native12::SwitchClass::Lab && !row->parameter);
        assert(admit("null-draw-ceiling", true).kept == "null-draw-ceiling" && admit("null-draw-ceiling", true).dropped.empty());
        const Admitted rel = admit("null-draw-ceiling", false);
        assert(rel.kept.empty() && rel.dropped == "null-draw-ceiling" && rel.count.lab == 1u);
#else
        assert(row == nullptr);
        const Admitted rel = admit("null-draw-ceiling", false);
        assert(rel.kept.empty() && rel.dropped == "null-draw-ceiling" && rel.count.unknown == 1u);
#endif
    }
    // A mixed list keeps its order. A name with no row is dropped in each flavour, and so is a name that only
    // starts as a row does.
    Admitted mixed = admit("present-cached,import-quarantine-off,x-future,deferred-replay-off,scanout-flip-1280x720", false);
    assert(mixed.kept == "present-cached,deferred-replay-off,scanout-flip-1280x720");
    assert(mixed.dropped == "import-quarantine-off,x-future");
    assert(mixed.count.kept == 3 && mixed.count.lab == 1 && mixed.count.unknown == 1);
    mixed = admit("present-cached,import-quarantine-off,x-future,deferred-replay-off", true);
    assert(mixed.kept == "present-cached,import-quarantine-off,deferred-replay-off" && mixed.dropped == "x-future");
    assert(admit("deferred-replay-offx,deferred-repla,replay", true).kept.empty());
    assert(admit("", false).kept.empty() && admit(",,", false).kept.empty());
    // The old names of the defaults stay, so a stored profile that names them still resolves.
    assert(admit("raytracing-tier,recording-bind,retire-handoff,deferred-replay,scanout-flip", false).count.kept == 5);
    // The longest list fits the record of the dropped names.
    assert(admit(std::string(255, 'a').c_str(), false).dropped.size() == 255);
    // The whole name of a parameter row is a row of its own, and the bare start of a parameter is no name.
    assert(native12::switch_row(native12::kD3D12Switches, "scanout-flip-off")->cls == native12::SwitchClass::Feature);
    assert(!native12::switch_row(native12::kD3D12Switches, "scanout-flip-"));
    assert(!native12::switch_row(native12::kD3D12Switches, nullptr));

    // Phase 3 (Profile G): subtractive DX12 Ultimate bisect switches are SwitchClass::Feature (honoured in both
    // release and lab builds via registry; env ignored in release) and NO additive/fake capability switch exists.
    for (const char* name : {"feature-level-12-2-off", "vrs-tier-off", "sampler-feedback-off"}) {
        const native12::SwitchRow* row = native12::switch_row(native12::kD3D12Switches, name);
        assert(row && row->cls == native12::SwitchClass::Feature && !row->parameter);
        assert(admit(name, false).kept == name && admit(name, false).dropped.empty());
        assert(admit(name, true).kept == name && admit(name, true).dropped.empty());
    }
    for (const native12::SwitchRow& row : native12::kD3D12Switches) {
        assert(!std::strstr(row.name, "emulate"));
        assert(!std::strstr(row.name, "-force"));
        assert(std::strcmp(row.name, "vrs-emulate-on") != 0);
        assert(std::strcmp(row.name, "feature-level-12-2-force") != 0);
    }

    // linear-algebra-tier1 is SwitchClass::Lab: dropped in release (always Tier 0), opt-in in lab only when
    // paired with ABI 1.17 conversion entry points (still Tier 0 by default and on ABI <= 1.16).
    {
        const native12::SwitchRow* row = native12::switch_row(native12::kD3D12Switches, "linear-algebra-tier1");
        assert(row && row->cls == native12::SwitchClass::Lab && !row->parameter);
        auto allow_la = [](bool la_valid, const char* sw, bool lab_build) {
            const Admitted a = admit(sw, lab_build);
            return la_valid && native12::ddi_experiment_listed(a.kept.c_str(), "linear-algebra-tier1");
        };
        // 1. Default (no switch, ABI 1.17): Tier 0 in both release and lab.
        assert(!allow_la(true, "", false));
        assert(!allow_la(true, "", true));
        // 2. Release (lab_build=false) + switch + ABI 1.17: dropped as lab-only -> Tier 0.
        const Admitted rel = admit("linear-algebra-tier1", false);
        assert(rel.kept.empty() && rel.dropped == "linear-algebra-tier1" && rel.count.lab == 1u);
        assert(!allow_la(true, "linear-algebra-tier1", false));
        // 3. Lab (lab_build=true) + switch + ABI 1.17: admitted -> Tier 1.0.
        const Admitted lab = admit("linear-algebra-tier1", true);
        assert(lab.kept == "linear-algebra-tier1" && lab.dropped.empty() && lab.count.kept == 1u);
        assert(allow_la(true, "linear-algebra-tier1", true));
        // 4. Lab (lab_build=true) + switch + ABI 1.16 (!la_valid): still fails closed -> Tier 0.
        assert(!allow_la(false, "linear-algebra-tier1", true));
    }

    // Without the variable: this image has no profile and the build machine has no machine-wide value.
    assert(SetEnvironmentVariableA(kVariable, nullptr));
    v = detail::resolve_experiment();
    assert(v.source == DdiExperimentSource::None && !v.text[0]);
    char text[256]{};
    assert(detail::application_profile(text, sizeof(text)) == 0 && !text[0]);
    assert(detail::machine_experiment(text, sizeof(text)) == 0 && !text[0]);

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    std::puts("PASS ddi experiment sources (lab build): syntax, matching, profile key, machine-wide value, profile and "
              "machine-wide lists joined, variable precedence, none, refusals, the -off form of every default, switch classes");
#else
    std::puts("PASS ddi experiment sources (release build): syntax, matching, profile key, machine-wide value, profile "
              "and machine-wide lists joined, no variable source, the -off form of every default, switch classes");
#endif
    return 0;
}
