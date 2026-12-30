/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Self-tests for gpu::UploadExport (4-px/thread NV12 upload+export including non-multiple-of-4
// widths) and dxva::FrameDecoder cutover (RestoreContextState == TRUE and atomic DPB rollback).
#pragma once
#include "../dxva/frame_decoder.h"
#include "../gpu/raw_buffer.h"
#include "../gpu/upload_export.h"
#include "../reference/reconstruct.h"
#include "decoder_bounds.h"
#include "dxva_frames.h"
#include "host_model.h"
#include "nv12_target.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace bc250::h264dec::tests {

inline unsigned UploadExportAndFrameDecoderSelfTest() {
    unsigned failures = 0;
    auto check = [&](bool ok, const char *what) {
        if (!ok) {
            ++failures;
            std::fprintf(stderr, "upload_export_gate FAIL: %s\n", what);
        }
    };

    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *immediate = nullptr;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                                 D3D11_SDK_VERSION, &device, nullptr, &immediate))) {
        std::fprintf(stderr, "upload_export_gate FAIL: no WARP device\n");
        return 1;
    }

    auto cleanupDevice = [&]() {
        gpu::ReleaseCom(immediate);
        gpu::ReleaseCom(device);
    };

    // 1. Buffer sizing & parameter validation (1080p = 1920x1088 -> 3,133,440 B).
    {
        gpu::UploadExport ue;
        std::string err;
        check(!ue.Initialize(nullptr, 16, 16, err), "refuse null device");
        check(!ue.Initialize(device, 0, 16, err), "refuse zero width");
        check(!ue.Initialize(device, 17, 16, err), "refuse odd width");
        check(!ue.Initialize(device, 16, 15, err), "refuse odd height");
        check(ue.Initialize(device, 1920, 1088, err) && ue.BufferBytes() == 3133440u,
              "1080p upload buffer is 3,133,440 bytes");
    }

    // 2. Byte-exact NV12 export across aligned macroblock sizes and non-multiple-of-4 edge widths.
    {
        struct Shape { uint32_t w, h; };
        const Shape shapes[] = {{16, 16}, {48, 32}, {192, 128}, {18, 10}, {22, 14}, {34, 18}};
        for (const Shape &sh : shapes) {
            gpu::UploadExport ue;
            Nv12Target target;
            std::string err;
            if (!ue.Initialize(device, sh.w, sh.h, err) ||
                !target.Create(device, sh.w, sh.h, 0, err)) {
                check(false, "UploadExport/Nv12Target init");
                continue;
            }
            const int strideY = int(sh.w) + 37; // deliberate padded stride
            const uint32_t cw = sh.w / 2u, ch = sh.h / 2u;
            const int strideC = int(cw) + 19;
            std::vector<uint8_t> yBuf(size_t(strideY) * sh.h, 0xCC);
            std::vector<uint8_t> cbBuf(size_t(strideC) * ch, 0xAA);
            std::vector<uint8_t> crBuf(size_t(strideC) * ch, 0x55);
            std::vector<uint8_t> expect(size_t(sh.w) * sh.h + size_t(sh.w) * ch, 0);

            for (uint32_t y = 0; y < sh.h; ++y) {
                for (uint32_t x = 0; x < sh.w; ++x) {
                    const uint8_t v = static_cast<uint8_t>((x * 41u + y * 97u + sh.w * 7u) & 0xFFu);
                    yBuf[size_t(y) * strideY + x] = v;
                    expect[size_t(y) * sh.w + x] = v;
                }
            }
            uint8_t *expC = expect.data() + size_t(sh.w) * sh.h;
            for (uint32_t y = 0; y < ch; ++y) {
                for (uint32_t x = 0; x < cw; ++x) {
                    const uint8_t cb = static_cast<uint8_t>((x * 53u + y * 71u + 13u) & 0xFFu);
                    const uint8_t cr = static_cast<uint8_t>((x * 29u + y * 113u + 67u) & 0xFFu);
                    cbBuf[size_t(y) * strideC + x] = cb;
                    crBuf[size_t(y) * strideC + x] = cr;
                    expC[size_t(y) * sh.w + 2u * x] = cb;
                    expC[size_t(y) * sh.w + 2u * x + 1u] = cr;
                }
            }

            ID3D11DeviceContext *deferred = nullptr;
            ID3D11CommandList *list = nullptr;
            bool ok = SUCCEEDED(device->CreateDeferredContext(0, &deferred)) &&
                      ue.RecordRaw(deferred, yBuf.data(), strideY, cbBuf.data(), crBuf.data(), strideC,
                                   target.Planes(), err) &&
                      SUCCEEDED(deferred->FinishCommandList(FALSE, &list));
            if (ok) immediate->ExecuteCommandList(list, TRUE);
            gpu::ReleaseCom(list);
            gpu::ReleaseCom(deferred);

            std::vector<uint8_t> got;
            ok = ok && target.Read(immediate, got, err) && target.Difference(expect, got).empty();
            check(ok, "UploadExport byte-exact NV12 (aligned and non-multiple-of-4 widths)");
        }
    }

    // 3. FrameDecoder RestoreContextState == TRUE + atomic DPB rollback safety on invalid frame.
    {
        // Build a valid 2-frame Baseline stream (1x1 IDR on slot 0, then 1x1 P-skip referencing slot 0).
        std::vector<uint8_t> stream = detail::MakeMinimalStream(1, 1, {0, 0, 0, 0});
        {
            // Append a P-slice (frame_num = 1, mb_skip_run = 1) copying slot 0.
            detail::BitWriter w;
            w.Ue(0);      // first_mb_in_slice
            w.Ue(0);      // slice_type = P
            w.Ue(0);      // pic_parameter_set_id
            w.Bits(1, 4); // frame_num = 1
            w.Bit(0);     // num_ref_idx_active_override_flag
            w.Bit(0);     // ref_pic_list_modification_flag_l0
            w.Bit(0);     // adaptive_ref_pic_marking_mode_flag
            w.Se(0);      // slice_qp_delta
            w.Ue(1);      // mb_skip_run = 1
            w.FinishRbsp();
            detail::AppendAnnexBNal(stream, 0x41, w.bytes);
        }

        std::vector<DxvaFrame> frames;
        std::vector<std::vector<uint8_t>> expectNv12;
        host::StreamDecoder sd;
        sd.SetPictureWatcher([&](const DecodedPicture &, const host::PictureSurfaces &surf, const Frame &cpu) {
            if (!surf.reconstructed || !surf.params || !surf.scaling) return;
            DxvaFrame df;
            MakeDxvaFrame(*surf.params, *surf.scaling, surf.slices, surf.sliceCount,
                          static_cast<uint32_t>(frames.size() + 1u), df);
            frames.push_back(std::move(df));
            std::vector<uint8_t> nv12;
            ToNv12(cpu, nv12);
            expectNv12.push_back(std::move(nv12));
        });
        const bool decoded = sd.DecodeStream(stream.data(), stream.size(), [](const host::OutputPicture &) {});
        check(decoded && frames.size() == 2, "captured 2-frame IDR+P stream for FrameDecoder test");

        if (decoded && frames.size() == 2) {
            // Set application compute state on immediate context to prove RestoreContextState == TRUE.
            const char *src = "[numthreads(1,1,1)] void AppCS() {}";
            ID3DBlob *blob = nullptr;
            ID3D11ComputeShader *appShader = nullptr;
            ID3D11Buffer *appCb = nullptr;
            ID3D11Buffer *appSrvBuf = nullptr;
            ID3D11ShaderResourceView *appSrv = nullptr;
            ID3D11Buffer *appUavBuf = nullptr;
            ID3D11UnorderedAccessView *appUav = nullptr;

            bool appReady = SUCCEEDED(D3DCompile(src, std::strlen(src), "app", nullptr, nullptr, "AppCS",
                                                 "cs_5_0", 0, 0, &blob, nullptr)) &&
                            SUCCEEDED(device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                                                  nullptr, &appShader));
            gpu::ReleaseCom(blob);
            {
                D3D11_BUFFER_DESC cbd{};
                cbd.ByteWidth = 16;
                cbd.Usage = D3D11_USAGE_DEFAULT;
                cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                appReady = appReady && SUCCEEDED(device->CreateBuffer(&cbd, nullptr, &appCb));
                const uint32_t zero[4] = {};
                appReady = appReady &&
                           SUCCEEDED(gpu::MakeRawBuffer(device, 16, zero, false, &appSrvBuf, &appSrv, nullptr)) &&
                           SUCCEEDED(gpu::MakeRawBuffer(device, 16, zero, true, &appUavBuf, nullptr, &appUav));
            }
            check(appReady, "created application compute state probes");

            if (appReady) {
                immediate->CSSetShader(appShader, nullptr, 0);
                immediate->CSSetConstantBuffers(0, 1, &appCb);
                immediate->CSSetShaderResources(0, 1, &appSrv);
                immediate->CSSetUnorderedAccessViews(0, 1, &appUav, nullptr);

                dxva::FrameDecoder fd;
                Nv12Target target;
                std::string err;
                bool ok = fd.Initialize(device, 1, 1, 4, dxva::SliceForm::shortForm, err) &&
                          target.Create(device, 16, 16, 0, err);
                check(ok, "FrameDecoder + Nv12Target init");

                auto runFrame = [&](const DxvaFrame &f, dxva::FrameResult &res) -> bool {
                    return fd.Begin(f.pp.CurrPic.Index7Bits, err) &&
                           fd.Submit(dxva::BufferKind::pictureParams, &f.pp, sizeof(f.pp), err) &&
                           fd.Submit(dxva::BufferKind::qmatrix, &f.qmatrix, sizeof(f.qmatrix), err) &&
                           fd.Submit(dxva::BufferKind::sliceControl, f.slices.data(),
                                     uint32_t(f.slices.size() * sizeof(f.slices[0])), err) &&
                           fd.Submit(dxva::BufferKind::bitstream, f.bitstream.data(),
                                     uint32_t(f.bitstream.size()), err) &&
                           fd.End(immediate, target.Planes(), res, err);
                };

                // Frame 0: valid IDR into slot 0.
                dxva::FrameResult res0{};
                ok = ok && runFrame(frames[0], res0);
                std::vector<uint8_t> got0;
                ok = ok && target.Read(immediate, got0, err) && target.Difference(expectNv12[0], got0).empty();
                check(ok, "FrameDecoder frame 0 NV12 byte-exact");

                // Verify immediate context compute state was 100% restored!
                ID3D11ComputeShader *gotSh = nullptr;
                ID3D11Buffer *gotCb = nullptr;
                ID3D11ShaderResourceView *gotSrv = nullptr;
                ID3D11UnorderedAccessView *gotUav = nullptr;
                immediate->CSGetShader(&gotSh, nullptr, nullptr);
                immediate->CSGetConstantBuffers(0, 1, &gotCb);
                immediate->CSGetShaderResources(0, 1, &gotSrv);
                immediate->CSGetUnorderedAccessViews(0, 1, &gotUav);
                check(gotSh == appShader && gotCb == appCb && gotSrv == appSrv && gotUav == appUav,
                      "FrameDecoder::End restores immediate context compute state (RestoreContextState == TRUE)");
                gpu::ReleaseCom(gotUav);
                gpu::ReleaseCom(gotSrv);
                gpu::ReleaseCom(gotCb);
                gpu::ReleaseCom(gotSh);

                // Inject an invalid frame targeting slot 0: must fail and leave slot 0 intact!
                DxvaFrame bad = frames[0];
                bad.pp.log2_max_frame_num_minus4 = 200; // invalid log2 limit -> PictureStatus::invalid
                dxva::FrameResult badRes{};
                const bool badOk = runFrame(bad, badRes);
                check(!badOk && badRes.status == PictureStatus::invalid,
                      "FrameDecoder refuses invalid PictureParams without committing slot 0");

                // Frame 1: P-skip referencing slot 0 must still reproduce exact slot 0 pixels.
                dxva::FrameResult res1{};
                const bool ok1 = runFrame(frames[1], res1);
                std::vector<uint8_t> got1;
                check(ok1 && target.Read(immediate, got1, err) && target.Difference(expectNv12[1], got1).empty(),
                      "FrameDecoder P-skip after failed slot-0 overwrite matches reference byte-exact");
            }

            gpu::ReleaseCom(appUav);
            gpu::ReleaseCom(appUavBuf);
            gpu::ReleaseCom(appSrv);
            gpu::ReleaseCom(appSrvBuf);
            gpu::ReleaseCom(appCb);
            gpu::ReleaseCom(appShader);
        }
    }

    cleanupDevice();
    return failures;
}

} // namespace bc250::h264dec::tests
