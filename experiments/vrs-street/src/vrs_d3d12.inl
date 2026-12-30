/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Included in the D3D12 backend after MakeBarrier. The direct list produces
// the image for the following frame. No separate queue or CPU readback.
struct StreetRateMap {
    ID3D12GraphicsCommandList5* list = nullptr;
    ID3D12Resource* mask = nullptr;
    ID3D12Resource* image = nullptr;
    ID3D12RootSignature* root = nullptr;
    ID3D12PipelineState* classify = nullptr;
    ID3D12PipelineState* expand = nullptr;
    UINT width = 0, height = 0, tile = 0, cols = 0, rows = 0;
    bool ready = false;

    void Release() {
        SafeRel12(classify);
        SafeRel12(expand);
        SafeRel12(root);
        SafeRel12(mask);
        SafeRel12(image);
        SafeRel12(list);
        ready = false;
    }

    bool Init(ID3D12Device* dev, ID3D12GraphicsCommandList* cmd, UINT w, UINT h,
              D3D12_CPU_DESCRIPTOR_HANDLE uav, UINT stride, std::string& error) {
        auto fail = [&](const char* reason) {
            Release();
            error = reason;
            return false;
        };
        D3D12_FEATURE_DATA_D3D12_OPTIONS6 caps{};
        if (FAILED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &caps, sizeof(caps))))
            return fail("vrs_capability_query_failed");
        if (caps.VariableShadingRateTier < D3D12_VARIABLE_SHADING_RATE_TIER_2)
            return fail("vrs_tier2_unsupported");
        if (!w || !h || !caps.ShadingRateImageTileSize) return fail("vrs_invalid_grid");
        if (FAILED(cmd->QueryInterface(IID_PPV_ARGS(&list)))) return fail("vrs_command_list_unavailable");
        width = w;
        height = h;
        tile = caps.ShadingRateImageTileSize;
        cols = 1u + (w - 1u) / tile;
        rows = 1u + (h - 1u) / tile;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC tex{};
        tex.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tex.Width = cols;
        tex.Height = rows;
        tex.DepthOrArraySize = tex.MipLevels = 1;
        tex.SampleDesc.Count = 1;
        tex.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        tex.Format = DXGI_FORMAT_R32_UINT;
        if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &tex,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&mask))))
            return fail("vrs_mask_allocation_failed");
        tex.Format = DXGI_FORMAT_R8_UINT;
        if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &tex,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&image))))
            return fail("vrs_image_allocation_failed");
        dev->CreateUnorderedAccessView(mask, nullptr, nullptr, uav);
        uav.ptr += stride;
        dev->CreateUnorderedAccessView(image, nullptr, nullptr, uav);

        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        D3D12_ROOT_PARAMETER params[5]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[1].Constants = {1, 0, 4};
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[2].Constants = {2, 0, 1};
        for (UINT i = 0; i < 2; ++i) {
            ranges[i].RangeType = i ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV : D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ranges[i].NumDescriptors = 2;
            params[3+i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[3+i].DescriptorTable = {1, &ranges[i]};
        }
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 5;
        desc.pParameters = params;
        ID3DBlob* blob = nullptr;
        if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr)))
            return fail("vrs_signature_serialization_failed");
        const HRESULT hr = dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                     IID_PPV_ARGS(&root));
        blob->Release();
        if (FAILED(hr)) return fail("vrs_signature_failed");
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = root;
        pso.CS = {kDxil_Vrs_Classify, kDxil_Vrs_Classify_Size};
        if (FAILED(dev->CreateComputePipelineState(&pso, IID_PPV_ARGS(&classify))))
            return fail("vrs_classification_pipeline_failed");
        pso.CS = {kDxil_Vrs_ExpandDetail, kDxil_Vrs_ExpandDetail_Size};
        if (FAILED(dev->CreateComputePipelineState(&pso, IID_PPV_ARGS(&expand))))
            return fail("vrs_expansion_pipeline_failed");
        return true;
    }

    void Bind(bool use) const {
        const D3D12_SHADING_RATE_COMBINER ops[2] = {
            D3D12_SHADING_RATE_COMBINER_PASSTHROUGH, D3D12_SHADING_RATE_COMBINER_OVERRIDE};
        list->RSSetShadingRateImage(use ? image : nullptr);
        list->RSSetShadingRate(D3D12_SHADING_RATE_1X1, use ? ops : nullptr);
    }

    void Build(D3D12_GPU_VIRTUAL_ADDRESS frame, D3D12_GPU_DESCRIPTOR_HANDLE inputs,
               D3D12_GPU_DESCRIPTOR_HANDLE outputs, ID3D12Resource* hdr, ID3D12Resource* depth) {
        constexpr auto ps = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        constexpr auto cs = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        constexpr auto rw = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        constexpr auto rate = D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
        D3D12_RESOURCE_BARRIER before[] = {
            MakeBarrier(hdr, ps, cs), MakeBarrier(depth, ps, cs), MakeBarrier(image, rate, rw)};
        list->ResourceBarrier(ready ? 3u : 2u, before);
        list->SetComputeRootSignature(root);
        list->SetComputeRootConstantBufferView(0, frame);
        const UINT values[] = {width, height, tile, 0};
        list->SetComputeRoot32BitConstants(1, 4, values, 0);
        list->SetComputeRoot32BitConstant(2, D3D12_SHADING_RATE_2X2, 0);
        list->SetComputeRootDescriptorTable(3, inputs);
        list->SetComputeRootDescriptorTable(4, outputs);
        D3D12_RESOURCE_BARRIER sync{};
        sync.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        sync.UAV.pResource = mask;
        if (ready) list->ResourceBarrier(1, &sync);
        list->SetPipelineState(classify);
        list->Dispatch(cols, rows, 1);
        list->ResourceBarrier(1, &sync);
        list->SetPipelineState(expand);
        list->Dispatch((cols+7)/8, (rows+7)/8, 1);
        D3D12_RESOURCE_BARRIER after[] = {
            MakeBarrier(hdr, cs, ps), MakeBarrier(depth, cs, ps), MakeBarrier(image, rw, rate)};
        list->ResourceBarrier(3, after);
        ready = true;
    }
};
