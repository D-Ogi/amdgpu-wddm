// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The log line of each release of borrowed memory (an allocation that the runtime opened, Backing::adopted, BD-075),
// linked against the native engine-ddi.lib (no harness macro), as the shell's DLL links it. No engine, no GPU: the
// test builds a DeviceContext, one engine queue and the backing of an opened heap by hand, as release-gate-test does,
// and releases the backing through backing_release, the path of the heap's last reference.
//
// The lines go to the release flavour's own sink: the file of the timed switch, which this process joins through its
// marker (stdio-log.h, open_sink) in a ProgramData folder of its own below the working directory. So the test reads
// what a tester's recording holds, in either flavour, and needs no registry value.
//
// What it proves:
//   1. A borrowed release with idle queues runs inside its destroy and writes one line with the release, the memory,
//      the place and the status.
//   2. The release of a linear primary (in_ddi, not borrowed) writes no such line.
//   3. A borrowed release whose work is still pending at the end of the in-DDI bound writes one line when it leaves its
//      destroy, and one more when a later call releases it, with that call's status (here kOwnerExpired).
//   4. A borrowed release whose retirement cannot be proven (a removed device) writes one line that says so.
//   5. The lines of releases inside their destroy with status 0 stop after their budget, with one line that says so;
//      the lines of the other outcomes have a budget of their own and still come.
#include "internal.h"
#include "../../stdio-log.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <share.h>
#include <string>

namespace {
int failures = 0;
void check(bool ok, const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", text);
    failures += ok ? 0 : 1;
}

// The stub retirement fence. engine-ddi reads GetCompletedValue only (completed_value, context.cpp).
class Fence final : public ID3D12Fence {
public:
    UINT64 value = 0;
    ULONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return value; }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Signal(UINT64) override { return E_NOTIMPL; }
};

struct Shell {
    unsigned freed = 0;
    HRESULT free_result = S_OK;
};
HRESULT APIENTRY free_memory(void* shell, const engine_ddi::ImportedMemory*) {
    ++static_cast<Shell*>(shell)->freed;
    return static_cast<Shell*>(shell)->free_result;
}
void APIENTRY device_error(void*, HRESULT) {}
void APIENTRY list_error(void*, D3D12DDI_HRTCOMMANDLIST, HRESULT) {}
BOOL APIENTRY device_lost(void*) { return FALSE; }
HRESULT APIENTRY bind_table(void*, D3D12DDI_HRTCOMMANDLIST, uint32_t) { return S_OK; }

// One device context with one DIRECT engine queue (release-gate-test.cpp, Fixture), one phase.
struct Fixture {
    Shell shell;
    Fence fence;
    engine_ddi::DeviceContext context;
    engine_ddi::EngineQueue queue{};
    Fixture() {
        context.hooks = {sizeof(engine_ddi::ShellHooks), &shell, device_error, list_error, device_lost,
                         bind_table, nullptr, free_memory};
        context.release_two_phase = false;
        queue.context = &context;
        queue.fence = &fence;
        queue.id = 1;
        queue.slot = 0;
        queue.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        InitializeSRWLock(&queue.submit_lock);
        context.queues[0] = &queue;
        context.queue_mask = 1;
    }
    // submit_locked's effect on the state word: the work becomes uncovered, then one signal covers it.
    uint64_t submit() {
        const uint64_t value = (queue.state.fetch_or(1) >> 1) + 1;
        queue.state.store(value << 1);
        return value;
    }
    // The last reference of a heap's backing goes, as the heap's destroy drops it (resources.cpp, backing_release).
    // borrowed: an opened heap (open_placeable_heap); else the memory of a linear primary.
    void release(uint64_t id, bool borrowed) {
        auto* b = engine_ddi::make_new<engine_ddi::Backing>();
        b->release_node = engine_ddi::make_new<engine_ddi::PendingRelease>();
        b->refs.store(1);
        b->device = &context;
        b->imported = true;
        b->linear = !borrowed;
        b->adopted = borrowed;
        b->id = id;
        b->memory.size = sizeof(engine_ddi::ImportedMemory);
        b->memory.gpu_va = 0x40000000ull + id * 0x10000ull;
        b->memory.byte_size = 0x10000;
        engine_ddi::backing_release(b);
    }
};

std::string log_path;

std::string read_log() {
    std::string text;
    FILE* f = _fsopen(log_path.c_str(), "rb", _SH_DENYNO);
    if (!f) return text;
    char chunk[4096];
    size_t n = 0;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) text.append(chunk, n);
    std::fclose(f);
    return text;
}

unsigned count(const std::string& text, const std::string& what) {
    unsigned n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) ++n;
    return n;
}

// The one line of release id that starts with "engine-ddi: borrowed release <id>: va 0x..., 65536 bytes, <place>"
// and ends with tail before its time, or an empty string when there is not exactly one.
std::string line_of(const std::string& text, uint64_t id, const char* place) {
    char head[160];
    std::snprintf(head, sizeof(head), "engine-ddi: borrowed release %llu: va 0x%llx, 65536 bytes, %s",
                  static_cast<unsigned long long>(id),
                  static_cast<unsigned long long>(0x40000000ull + id * 0x10000ull), place);
    if (count(text, head) != 1) return {};
    const size_t at = text.find(head);
    const size_t end = text.find('\n', at);
    return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

// The switch's file of this process, joined through its marker, as RADV and the engines join the shell's file.
bool join_recording() {
    char cwd[MAX_PATH]{};
    const DWORD n = GetCurrentDirectoryA(sizeof(cwd), cwd);
    if (!n || n >= sizeof(cwd)) return false;
    const std::string root = std::string(cwd) + "\\borrowed-release-test";
    std::string folder = root;
    CreateDirectoryA(root.c_str(), nullptr);
    for (const char* part : {"\\amdgpu-wddm", "\\logs", "\\games"}) {   // stdio-log.h, game_log::kFolder
        folder += part;
        CreateDirectoryA(folder.c_str(), nullptr);
    }
    log_path = folder + "\\borrowed-release-test.log";
    FILE* f = _fsopen(log_path.c_str(), "wb", _SH_DENYNO);     // a new, empty file for this run
    if (!f) return false;
    std::fclose(f);
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const unsigned long long until =
        ((static_cast<unsigned long long>(now.dwHighDateTime) << 32) | now.dwLowDateTime) + 36000000000ull;
    char marker[48];
    std::snprintf(marker, sizeof(marker), "%lu;%016llX", GetCurrentProcessId(), until);
    return SetEnvironmentVariableA("ProgramData", root.c_str()) &&
           SetEnvironmentVariableA("AMDGPU_WDDM_LOG", ("file:" + log_path).c_str()) &&
           SetEnvironmentVariableA("AMDGPU_WDDM_GAMELOG", marker);
}
} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (!join_recording()) {
        std::printf("FAIL  the test cannot make its recording folder\nFAILED\n");
        return 1;
    }
    check(amdgpu_wddm_log::enabled(), "the process writes into the switch's file of its marker");

    // 1. Idle queues: the release runs inside its destroy.
    {
        Fixture f;
        f.release(1, true);
        const std::string line = line_of(read_log(), 1, "released inside its destroy in ");
        check(f.shell.freed == 1 && !line.empty() && line.find(" us, status 00000000, utc ") != std::string::npos,
              "idle queues: one line, released inside its destroy with status 0 (freed %u): %s", f.shell.freed,
              line.c_str());
    }

    // 2. A linear primary is in_ddi but not borrowed: no line.
    {
        Fixture f;
        f.release(2, false);
        check(f.shell.freed == 1 && count(read_log(), "borrowed release 2:") == 0,
              "linear primary: released (freed %u) and no borrowed release line", f.shell.freed);
    }

    // 3. Work pending past the bound: a line when the release leaves its destroy, one when a later call releases it.
    {
        Fixture f;
        f.context.in_ddi_bound_ms = 1;
        f.shell.free_result = HRESULT_FROM_WIN32(ERROR_INVALID_OWNER);
        const uint64_t value = f.submit();
        f.release(3, true);
        const std::string left = line_of(read_log(), 3, "left its destroy after ");
        const bool held = !f.shell.freed && f.context.pending.load() == 1;
        f.fence.value = value;
        f.context.process_retired();
        const std::string text = read_log();
        const std::string later = line_of(text, 3, "released at a later call ");
        check(held && f.shell.freed == 1 && !left.empty() &&
                  left.find(" us with its work pending; the import stays until a later call releases it, utc ") !=
                      std::string::npos &&
                  !later.empty() && later.find(" us after its destroy, status 8007051b, utc ") != std::string::npos &&
                  count(text, "borrowed release 3:") == 2,
              "pending past the bound: two lines (held %u, freed %u): %s | %s", unsigned(held), f.shell.freed,
              left.c_str(), later.c_str());
    }

    // 4. A removed device: the retirement cannot be proven and the release never runs.
    {
        Fixture f;
        f.submit();
        f.fence.value = engine_ddi::kFenceRemoved;
        f.release(4, true);
        f.context.process_retired();
        const std::string text = read_log();
        const std::string line = line_of(text, 4, "left its destroy after ");
        check(!f.shell.freed && !line.empty() &&
                  line.find(" us with its retirement unproven (removed device or lost queue); the import stays for "
                            "the life of the device, utc ") != std::string::npos &&
                  count(text, "borrowed release 4:") == 1,
              "removed device: one line, unproven (freed %u): %s", f.shell.freed, line.c_str());
    }

    // 5. The budget of releases inside their destroy with status 0, and the other outcomes past it.
    {
        const char* budget_line =
            "engine-ddi: borrowed releases: 256 lines of releases inside their destroy with status 0 are written; "
            "later ones are not\n";
        Fixture f;
        uint64_t id = 100;
        for (unsigned i = 0; i < 300; ++i) f.release(id++, true);
        std::string text = read_log();
        const unsigned routine = count(text, " bytes, released inside its destroy in ");
        check(routine == 256 && count(text, budget_line) == 1,
              "budget: 256 lines of releases inside their destroy with status 0, then one line (lines %u, budget "
              "line %u)",
              routine, count(text, budget_line));
        f.shell.free_result = E_OUTOFMEMORY;
        f.release(id, true);
        text = read_log();
        const std::string failed = line_of(text, id, "released inside its destroy in ");
        check(!failed.empty() && failed.find(" us, status 8007000e, utc ") != std::string::npos,
              "budget: a release inside its destroy that failed still writes its line: %s", failed.c_str());
    }

    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
