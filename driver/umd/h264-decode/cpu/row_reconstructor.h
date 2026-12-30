/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Single-thread row-sink H.264 High Profile reconstructor with trailing-1-row AVX2 deblocking.
// Consumes PictureDecoder::DecodeRows directly via RowSinkInterface and handles multi-slice,
// arbitrary slice order, and concealment fallback bit-exact with reference::Reconstruct.
#pragma once
#include "cpu_store.h"
#include "../syntax/row_syntax.h"
#include <stdint.h>
#include <memory>
#include <vector>

namespace bc250::h264dec::cpu {

// Non-reallocating chunked pool for SliceRecord and implicit weight tables.
// Fixed-size chunk pointer tables ensure concurrent readers never observe
// vector reallocation while the producer appends new slices or tables.
class SlicePool {
public:
    static constexpr unsigned kSliceChunkSize = 64;
    static constexpr unsigned kMaxOverflowSliceChunks = 1023; // covers all 65536 uint16_t slice indices
    static constexpr unsigned kInlineImplicitTables = 8;
    static constexpr unsigned kImplicitChunkSize = 16;
    static constexpr unsigned kMaxOverflowImplicitChunks = 2304; // covers 36872 implicit tables
    static constexpr unsigned kImplicitTableSize = 32 * 32;

    void Reset();
    void PushSlice(const SliceRecord &sr, const int16_t *implicitWeights, size_t implicitCount);

    uint32_t SliceCount() const { return m_sliceCount; }
    const SliceRecord &Slice(uint16_t idx) const;
    const int16_t *Implicit(uint32_t tableIdx) const;

private:
    SliceRecord m_inlineSlices[kSliceChunkSize]{};
    std::unique_ptr<SliceRecord[]> m_overflowSlices[kMaxOverflowSliceChunks];
    uint32_t m_sliceCount = 0;

    int16_t m_inlineImplicit[kInlineImplicitTables][kImplicitTableSize]{};
    std::unique_ptr<int16_t[]> m_overflowImplicit[kMaxOverflowImplicitChunks];
    uint32_t m_implicitCount = 0;
};

// 64-byte cache-line edge metadata for deblocking across a macroblock boundary.
struct alignas(64) DeblockEdgeMeta {
    int16_t mv[2][4][2];       // [list][edge 4x4 index 0..3][x, y]
    uint8_t refSurface[2][2];  // [list][edge 8x8 quadrant 0..1]
    int8_t refIdx[2][2];       // [list][edge 8x8 quadrant 0..1], -1 when unused or intra
    uint8_t kind;              // MbKind
    uint8_t qpY;
    uint8_t qpCb;
    uint8_t qpCr;
    uint8_t nzEdge;            // 4-bit mask of nonZeroLuma along the edge
    uint8_t uniformL0;         // 1 if uniform L0 inter MB (all 4 edge blocks share mv[0][0] & refSurface[0][0])
    uint8_t pad[18];
};
static_assert(sizeof(DeblockEdgeMeta) == 64, "DeblockEdgeMeta must fit one 64-byte cache line");

class RowReconstructor final : public RowSinkInterface {
public:
    RowReconstructor() = default;
    ~RowReconstructor() override = default;
    RowReconstructor(const RowReconstructor &) = delete;
    RowReconstructor &operator=(const RowReconstructor &) = delete;

    // Prepares for a new picture. `dst` must be allocated for (widthMbs, heightMbs) and must not alias any ref.
    bool BeginPicture(uint16_t widthMbs, uint16_t heightMbs,
                      const CpuPicture *const *refs, unsigned refCount,
                      const CpuPicture *concealRef, CpuPicture &dst);

    // RowSinkInterface implementation.
    void OnSliceHeader(const SliceRecord &sr, const int16_t *implicitWeights, size_t implicitCount) override;
    MbRowPacket &AcquireRow(uint16_t mby, uint16_t widthMbs, uint16_t startX) override;
    void CommitRow(MbRowPacket &pkt) override;

    // Processes a completed row packet directly (callable from a dedicated worker thread).
    void ProcessPacket(const MbRowPacket &pkt);

    // Completes any pending trailing deblocking, concealment/fallback raster pass, and border padding.
    void EndPicture();

    // Discards active picture state and fallback stash without throwing or allocating.
    void AbortPicture() noexcept;

    // Optional fault-injection callback for host tests (nullptr in normal execution).
    enum class FaultSite : uint8_t { stashPacket = 0, endPicture = 1 };
    using FaultHook = void (*)(FaultSite site, void *ctx);
    void SetFaultHook(FaultHook hook, void *ctx) noexcept {
        m_faultHook = hook;
        m_faultCtx = ctx;
    }

    // Direct access to the non-reallocating slice pool (for external producer/consumer wiring).
    SlicePool &Slices() { return m_slices; }

private:
    struct PendingRow {
        std::vector<MbCompact> mbs;
        std::vector<MbMotion> fullMotion;
        void Reset(uint16_t widthMbs) {
            mbs.resize(widthMbs);
            fullMotion.clear();
        }
    };

    struct FallbackStash {
        std::vector<MbCompact> mbs;
        std::vector<uint8_t> present;
        std::vector<MbMotion> fullMotion;
        std::vector<int16_t> coeffs;
        std::vector<uint8_t> pcm;

        void Reset(uint32_t mbCount) {
            mbs.resize(mbCount);
            present.assign(mbCount, 0);
            fullMotion.clear();
            coeffs.clear();
            pcm.clear();
        }
        void Clear() noexcept {
            mbs.clear();
            present.clear();
            fullMotion.clear();
            coeffs.clear();
            pcm.clear();
        }
    };

    const CpuPicture *Surface(uint8_t idx) const {
        if (idx == kNoSurface || idx >= m_refCount) return nullptr;
        return m_refs[idx];
    }

    void ReconstructMb(int mbx, int mby, const MbCompact &mb, const MbMotion *fullMot,
                       const int16_t *coeffsBase, const uint8_t *pcmBase);
    void ReconstructIntraChroma(int mbx, int mby, const MbCompact &mb, const int16_t *&cptr);
    void ReconstructInterUniform(int mbx, int mby, const MbCompact &mb, const SliceRecord &sr);
    void ReconstructInterFull(int mbx, int mby, const MbMotion &mot, const SliceRecord &sr);
    void ReconstructInterRect(int mbx, int mby, int bx4, int by4, int bw4, int bh4,
                              unsigned part, unsigned blkIdx, const MbMotion &mot, const SliceRecord &sr);
    void ConcealMb(int mbx, int mby);

    void StoreRowMbMeta(PendingRow &row, int mbx, const MbCompact &mb, const MbMotion *fullMot);
    void AdvanceCompletedRow(int mby);
    void DeblockRow(int mby, const PendingRow &row);
    void StashPacket(const MbRowPacket &pkt);

    uint16_t m_widthMbs = 0;
    uint16_t m_heightMbs = 0;
    uint32_t m_mbCount = 0;
    const CpuPicture *m_refs[kMaxSlots]{};
    unsigned m_refCount = 0;
    const CpuPicture *m_concealRef = nullptr;
    CpuPicture *m_dst = nullptr;
    bool m_active = false;

    SlicePool m_slices;
    MbRowPacket m_scratchPacket;

    // Streaming raster state: rows [0 .. m_reconRows - 1] are fully reconstructed,
    // rows [0 .. m_deblockedRows - 1] are deblocked, and rows [0 .. m_paddedRows - 1] have L/R padding.
    uint32_t m_contiguousCursor = 0;
    int m_reconRows = 0;
    int m_partialX = 0;
    int m_deblockedRows = 0;
    int m_paddedRows = 0;
    bool m_fallbackMode = false;

    PendingRow m_rowBuf[2];
    int m_currBuf = 0; // index of row currently being reconstructed; 1 - m_currBuf is previous completed row
    std::vector<DeblockEdgeMeta> m_topEdge;
    FallbackStash m_stash;
    FaultHook m_faultHook = nullptr;
    void *m_faultCtx = nullptr;
};

} // namespace bc250::h264dec::cpu
