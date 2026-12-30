/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "api_validation.h"

#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>

#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace nagi {

namespace {

template <typename Queue, typename Message>
void PrintQueue(Queue* queue, const char* api, int worstSeverity) {
    struct Entry { uint32_t count = 0; std::string text; };
    std::map<int, Entry> byId;
    const UINT64 stored = queue->GetNumStoredMessages();
    for (UINT64 i = 0; i < stored; ++i) {
        SIZE_T bytes = 0;
        queue->GetMessage(i, nullptr, &bytes);
        std::vector<char> buffer(bytes);
        auto* m = (Message*)buffer.data();
        if (bytes == 0 || FAILED(queue->GetMessage(i, m, &bytes)) || (int)m->Severity > worstSeverity) continue;
        Entry& e = byId[(int)m->ID];
        if (e.count++ == 0) e.text = m->pDescription ? m->pDescription : "";
    }
    std::printf("  [%s] Validation: %zu different warnings and errors\n", api, byId.size());
    for (const auto& [id, e] : byId) std::printf("    #%d x%u: %s\n", id, e.count, e.text.c_str());
    std::fflush(stdout);
}

} // namespace

void EnableD3D12Validation() {
    ID3D12Debug* debug = nullptr;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
        debug->EnableDebugLayer();
        debug->Release();
    } else {
        std::printf("  [D3D12] Validation: the debug layer is not available\n");
    }
}

void PrintValidationMessages(IUnknown* device, const char* api) {
    if (!device) return;
    ID3D12InfoQueue* q12 = nullptr;
    ID3D11InfoQueue* q11 = nullptr;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&q12)))) {
        PrintQueue<ID3D12InfoQueue, D3D12_MESSAGE>(q12, api, D3D12_MESSAGE_SEVERITY_WARNING);
        q12->Release();
    } else if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&q11)))) {
        PrintQueue<ID3D11InfoQueue, D3D11_MESSAGE>(q11, api, D3D11_MESSAGE_SEVERITY_WARNING);
        q11->Release();
    } else {
        std::printf("  [%s] Validation: no message queue\n", api);
    }
}

} // namespace nagi
