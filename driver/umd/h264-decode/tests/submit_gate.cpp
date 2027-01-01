// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A positive control for the submission pattern that the shell's decoder back end must use.
//
// The decoder runs inside a Direct3D 11 user mode driver, so its dispatches go on the engine's own
// device. That device is also the application's: the runtime holds state on the immediate context and
// re-sets only what it believes changed, so a driver that leaves its own compute bindings behind
// corrupts the next frame of the application.
//
// docs/design/h264-compute-decoder.md chooses the deferred context for that reason: the passes are
// recorded on a deferred context of the engine device, and the command list runs on the immediate
// context with RestoreContextState TRUE. This file measures that the pattern does what the design
// says, on a real Direct3D 11 implementation. Two different claims are involved and only one is
// measured here:
//
//   - that the pattern is the right use of the API, and that these calls in this order restore the
//     bindings. That is what this test shows, on WARP.
//   - that the engine implements RestoreContextState. That is a property of the engine, which no test
//     in this repository can show. It has its own row in amdgpu_wddm_dxvk_engine_test, whose list is
//     in docs/design/d3d11-ddi-engine.md, and that row passes: on dxvk t39/dxvk-deferred-restore-state
//     23a0c2abd the engine restores the program, the unordered access view, the shader resource view,
//     the constant buffer and the sampler of the immediate context, and loses all five with FALSE.
//
// FALSE returns the immediate context to its DEFAULT state, not to the state it had before the list.
// So the decoder must never run its command list with FALSE while an application owns the device, and
// the negative control of this file is the only place that may pass it.
//
// The test also covers the second untested step of that path: a compute shader made from a DXBC
// container, which is how the decoder's shaders reach the device. gpu/d3d11_executor.cpp already does
// that for the byte-equality gate, so the control here is the deferred context around it.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include <d3d11_1.h>
#include <d3dcompiler.h>

namespace bc250::h264dec::gpu {

namespace {

template <class T> void Release(T *&p) { if (p) { p->Release(); p = nullptr; } }

// Two one-line shaders. Each writes its own number, so the test can say which one ran. They are
// compiled here rather than taken from shaders/gen, because the question is the submission and not the
// decoder: a shader of the decoder would make the test fail for reasons that are not the subject.
const char *kSource =
    "RWByteAddressBuffer out0 : register(u0);\n"
    "[numthreads(1,1,1)] void CSOne(uint3 t : SV_DispatchThreadID) { out0.Store(0, 111u); }\n"
    "[numthreads(1,1,1)] void CSTwo(uint3 t : SV_DispatchThreadID) { out0.Store(4, 222u); }\n";

bool Compile(const char *entry, std::vector<uint8_t> &out, std::string &error) {
    ID3DBlob *code = nullptr, *errors = nullptr;
    const HRESULT hr = D3DCompile(kSource, strlen(kSource), "submit_gate", nullptr, nullptr, entry,
                                  "cs_5_0", 0, 0, &code, &errors);
    if (FAILED(hr)) {
        error = "the control shader did not compile: ";
        if (errors) error += static_cast<const char *>(errors->GetBufferPointer());
        Release(errors);
        Release(code);
        return false;
    }
    const uint8_t *p = static_cast<const uint8_t *>(code->GetBufferPointer());
    out.assign(p, p + code->GetBufferSize());
    Release(errors);
    Release(code);
    return true;
}

struct Buffer {
    ID3D11Buffer *buffer = nullptr;
    ID3D11UnorderedAccessView *uav = nullptr;
    void Free() { Release(uav); Release(buffer); }
};

bool MakeBuffer(ID3D11Device *device, unsigned bytes, Buffer &b) {
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = bytes;
    bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    if (FAILED(device->CreateBuffer(&bd, nullptr, &b.buffer))) return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
    ud.Format = DXGI_FORMAT_R32_TYPELESS;
    ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    ud.Buffer.NumElements = bytes / 4;
    ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    return SUCCEEDED(device->CreateUnorderedAccessView(b.buffer, &ud, &b.uav));
}

} // namespace

// Returns the number of failures and appends a line for each one.
unsigned SubmitPatternSelfTest(std::string &report) {
    unsigned failures = 0;
    const auto fail = [&](const std::string &why) { report += "    " + why + "\n"; ++failures; };

    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *immediate = nullptr;
    const D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, want, 2,
                                   D3D11_SDK_VERSION, &device, nullptr, &immediate);
    if (FAILED(hr)) {
        // Without a device there is no measurement, so this is a failure and not a skip: a control
        // that reports nothing must not report success.
        fail("no WARP device for the submission control, so the pattern is unmeasured");
        return failures;
    }

    std::string error;
    std::vector<uint8_t> one, two;
    ID3D11ComputeShader *csOne = nullptr, *csTwo = nullptr;
    ID3D11DeviceContext *deferred = nullptr;
    ID3D11CommandList *list = nullptr;
    Buffer app, mine;

    const auto finish = [&]() {
        Release(list);
        Release(deferred);
        Release(csTwo);
        Release(csOne);
        mine.Free();
        app.Free();
        Release(immediate);
        Release(device);
        return failures;
    };

    if (!Compile("CSOne", one, error) || !Compile("CSTwo", two, error)) { fail(error); return finish(); }
    if (FAILED(device->CreateComputeShader(one.data(), one.size(), nullptr, &csOne)) ||
        FAILED(device->CreateComputeShader(two.data(), two.size(), nullptr, &csTwo))) {
        fail("CreateComputeShader refused a DXBC container, which is how the decoder's shaders load");
        return finish();
    }
    if (!MakeBuffer(device, 16, app) || !MakeBuffer(device, 16, mine)) {
        fail("the control buffers could not be created");
        return finish();
    }

    // The application's state. The driver must find it unchanged after its own work.
    immediate->CSSetShader(csOne, nullptr, 0);
    ID3D11UnorderedAccessView *appUav[1] = {app.uav};
    immediate->CSSetUnorderedAccessViews(0, 1, appUav, nullptr);

    // The driver's work, recorded away from the immediate context.
    if (FAILED(device->CreateDeferredContext(0, &deferred))) {
        fail("CreateDeferredContext failed, so the decoder cannot record its passes off the immediate "
             "context");
        return finish();
    }
    deferred->CSSetShader(csTwo, nullptr, 0);
    ID3D11UnorderedAccessView *myUav[1] = {mine.uav};
    deferred->CSSetUnorderedAccessViews(0, 1, myUav, nullptr);
    deferred->Dispatch(1, 1, 1);
    if (FAILED(deferred->FinishCommandList(FALSE, &list))) {
        fail("FinishCommandList failed");
        return finish();
    }
    immediate->ExecuteCommandList(list, TRUE);

    // Did the recorded dispatch run? Without this the test would pass on a command list that does
    // nothing, and a restored state would prove only that nothing happened.
    {
        D3D11_BUFFER_DESC sd = {};
        sd.ByteWidth = 16;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Buffer *staging = nullptr;
        if (FAILED(device->CreateBuffer(&sd, nullptr, &staging))) {
            fail("the readback buffer of the submission control could not be created");
        } else {
            immediate->CopyResource(staging, mine.buffer);
            D3D11_MAPPED_SUBRESOURCE m = {};
            if (FAILED(immediate->Map(staging, 0, D3D11_MAP_READ, 0, &m))) {
                fail("Map of the submission control readback failed");
            } else {
                const uint32_t *v = static_cast<const uint32_t *>(m.pData);
                if (v[1] != 222u) {
                    char line[160];
                    snprintf(line, sizeof(line),
                             "the recorded dispatch did not write its value: word 1 is %u, not 222",
                             v[1]);
                    fail(line);
                }
                immediate->Unmap(staging, 0);
            }
            Release(staging);
        }
    }

    // RestoreContextState TRUE must put the application's bindings back. These two checks are the
    // subject of the file: a driver that fails them corrupts the application's next frame.
    {
        ID3D11ComputeShader *after = nullptr;
        immediate->CSGetShader(&after, nullptr, nullptr);
        if (after != csOne) fail("the compute shader of the application was not restored");
        Release(after);

        ID3D11UnorderedAccessView *uavAfter[1] = {nullptr};
        immediate->CSGetUnorderedAccessViews(0, 1, uavAfter);
        if (uavAfter[0] != app.uav)
            fail("the unordered access view of the application was not restored");
        Release(uavAfter[0]);
    }

    return finish();
}

} // namespace bc250::h264dec::gpu
