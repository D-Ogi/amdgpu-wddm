/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Per-frame UAV addresses are disjoint. Only the diagnostic PS writes here.
// One upload before the first measured draw, one copy after the last.
struct RateObservation {
    static constexpr UINT stride = 16;
    static constexpr UINT bytes = stride * kRateCount;
    ID3D12Resource *zero = nullptr, *gpu = nullptr, *cpu = nullptr;

    bool Init(ID3D12Device* device) {
        auto buffer = [&](D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state,
                          ID3D12Resource** out) {
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = type;
            auto desc = MakeBufferDesc(bytes);
            if (type == D3D12_HEAP_TYPE_DEFAULT)
                desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
                &desc, state, nullptr, IID_PPV_ARGS(out)));
        };
        if (!buffer(D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, &zero) ||
            !buffer(D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST, &gpu) ||
            !buffer(D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, &cpu)) return false;
        const D3D12_RANGE noReads{};
        void* data = nullptr;
        if (FAILED(zero->Map(0, &noReads, &data)) || !data) return false;
        std::memset(data, 0, bytes);
        zero->Unmap(0, nullptr);
        return true;
    }

    void Bind(ID3D12GraphicsCommandList* cmd, UINT index) {
        if (!index) {
            cmd->CopyBufferRegion(gpu, 0, zero, 0, bytes);
            auto barrier = MakeBarrier(gpu, D3D12_RESOURCE_STATE_COPY_DEST,
                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmd->ResourceBarrier(1, &barrier);
        }
        cmd->SetGraphicsRootUnorderedAccessView(9, gpu->GetGPUVirtualAddress() + index * stride);
    }

    void Finish(ID3D12GraphicsCommandList* cmd) {
        auto barrier = MakeBarrier(gpu, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                   D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd->ResourceBarrier(1, &barrier);
        cmd->CopyBufferRegion(cpu, 0, gpu, 0, bytes);
    }

    bool Read(BenchResult& result) const {
        const D3D12_RANGE range{0, bytes};
        void* data = nullptr;
        if (!cpu || FAILED(cpu->Map(0, &range, &data)) || !data) return false;
        const auto* words = static_cast<const uint32_t*>(data);
        for (UINT i = 0; i < kRateCount; ++i) {
            const auto* record = words + i * (stride / sizeof(uint32_t));
            result.observedRateMasks.push_back(record[0]);
            result.coarsePositions.push_back(record[1]);
        }
        const D3D12_RANGE noWrites{};
        cpu->Unmap(0, &noWrites);
        return true;
    }

    void Release() {
        SafeRel12(cpu);
        SafeRel12(gpu);
        SafeRel12(zero);
    }
};
