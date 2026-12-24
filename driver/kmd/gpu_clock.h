/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The GPU clock counter and its pairing with the CPU's, for DxgkDdiCalibrateGpuClock (wddm.c, BD-056).
//
// The counter is the SMUIO golden TSC, 100 MHz, the clock the CP writes RELEASE_MEM/EOP timestamps in. amdgpu reads
// it on GC 10.1.3 in gfx_v10_0_get_gpu_clock_counter() (driver/amdgpu-import/reference/gfx_v10_0.c:7694-7706, MIT):
// upper, lower, upper again, and if the upper half moved in between, lower once more under the new upper half (the
// low word carries over every ~42 s). This header does the same through a read callback, and brackets each read with
// the CPU counter so that the caller gets the pair with the smallest window, the CPU time taken at its middle.
// Pure: no WDK header, so driver/kmd/test/gpu_clock_test.c checks it on the host.
#pragma once
#include "asic_ip.h"

#define GPU_CLOCK_SAMPLES 3u        // pairs taken per calibration; the narrowest one is kept

#define BC250_CLOCK_TSC_DEFAULT_HZ          100000000ull
// Linux v7.3 drivers/gpu/drm/amd/amdgpu/soc21.c:258-267 (soc21_get_xclk): Phoenix/Hawk Point APUs
// run the nominal 100 MHz reference clock with spread spectrum at 99.81 MHz (9981 x 10 kHz).
#define BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ   99810000ull
// Linux v7.3 drivers/gpu/drm/amd/include/asic_reg/smuio/smuio_13_0_6_offset.h:44-47 (BASE_IDX 1):
// regGOLDEN_TSC_COUNT_UPPER = 0x002d, regGOLDEN_TSC_COUNT_LOWER = 0x002e (DWORD offsets from SMUIO base 1).
#define BC250_SMUIO_13_0_6_GOLDEN_TSC_UPPER_DW 0x002Dul
#define BC250_SMUIO_13_0_6_GOLDEN_TSC_LOWER_DW 0x002Eul

// Start-latched per-adapter golden TSC descriptor stored in non-paged BC250_DEVICE so both
// PASSIVE_LEVEL DxgkDdiCalibrateGpuClock and DIRQL VSync timestamping read from one source with
// zero pointer chasing or dynamic IP lookup.
typedef struct _BC250_CLOCK_TSC_DESC {
    unsigned long long FrequencyHz;
    unsigned long UpperByteOffset;
    unsigned long LowerByteOffset;
    unsigned char MmioValid;
} BC250_CLOCK_TSC_DESC;

// One register read: returns 0 and sets *Value, or nonzero when the read could not be made.
typedef int (*GPU_CLOCK_READ)(void* Context, unsigned long Offset, unsigned long* Value);
// The CPU counter (KeQueryPerformanceCounter in the driver).
typedef unsigned long long (*GPU_CLOCK_CPU)(void* Context);

typedef struct _GPU_CLOCK_PAIR {
    unsigned long long Gpu;         // the 64-bit counter
    unsigned long long Cpu;         // the CPU counter at the middle of the window
    unsigned long long Window;      // CPU ticks between the reads before and after the register reads
    unsigned long Upper, Lower;     // the raw halves, for the log
} GPU_CLOCK_PAIR;

// amdgpu's hi/lo/hi read. 0 on success; 1 when a read failed; 2 when both halves read all ones (a BAR that answers
// nothing: device powered down or gone), which is not a counter value.
static __inline int GpuClockRead(void* Context, GPU_CLOCK_READ Read, unsigned long UpperOffset, unsigned long LowerOffset,
                                 unsigned long* Upper, unsigned long* Lower)
{
    unsigned long hi = 0, lo = 0, check = 0;
    if (Read(Context, UpperOffset, &hi) || Read(Context, LowerOffset, &lo) || Read(Context, UpperOffset, &check)) return 1;
    if (check != hi) {
        if (Read(Context, LowerOffset, &lo)) return 1;
        hi = check;
    }
    if (hi == 0xFFFFFFFFul && lo == 0xFFFFFFFFul) return 2;
    *Upper = hi;
    *Lower = lo;
    return 0;
}

// GPU_CLOCK_SAMPLES pairs, the one with the smallest CPU window kept (the first of equals). Returns as GpuClockRead
// does, for the first failing read; Pair is filled only on 0.
static __inline int GpuClockCalibrate(void* Context, GPU_CLOCK_READ Read, GPU_CLOCK_CPU Cpu, unsigned long UpperOffset,
                                      unsigned long LowerOffset, GPU_CLOCK_PAIR* Pair)
{
    unsigned int i;
    int found = 0;
    for (i = 0; i < GPU_CLOCK_SAMPLES; i++) {
        unsigned long hi = 0, lo = 0;
        unsigned long long before = Cpu(Context), after, window;
        int error = GpuClockRead(Context, Read, UpperOffset, LowerOffset, &hi, &lo);
        after = Cpu(Context);
        if (error) return error;
        window = after >= before ? after - before : 0;
        if (!found || window < Pair->Window) {
            Pair->Gpu = (unsigned long long)hi << 32 | lo;
            Pair->Cpu = before + window / 2;
            Pair->Window = window;
            Pair->Upper = hi;
            Pair->Lower = lo;
            found = 1;
        }
    }
    return 0;
}

static __inline int GpuClockHasCyanSkillfishTsc(unsigned GcVersion)
{
    return GcVersion == BC250_IP_VERSION(10, 1, 3) ? 1 : 0;
}

static __inline int GpuClockHasPhoenixTsc(unsigned GcVersion)
{
    return (GcVersion == BC250_IP_VERSION(11, 0, 1) || GcVersion == BC250_IP_VERSION(11, 0, 4)) ? 1 : 0;
}

// Convert VBIOS gfx_info v3.0 golden_tsc_count_lower_refclk (10 kHz units) to Hz, applying Linux v7.3
// soc21.c:258-267 (soc21_get_xclk) APU spread-spectrum adjustment (10000 -> 9981 -> 99.81 MHz).
static __inline unsigned long long GpuClockPhoenixRefclkHz(unsigned Refclk10Khz)
{
    if (Refclk10Khz == 0u || Refclk10Khz == 10000u)
        return BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ;
    return (unsigned long long)Refclk10Khz * 10000ull;
}

static __inline int GpuClockOffsetInBar(unsigned long ByteOffset, unsigned long BarBytes)
{
    if (ByteOffset == 0ul || (ByteOffset & 3ul) != 0ul || BarBytes < 4ul)
        return 0;
    return ByteOffset <= BarBytes - 4ul ? 1 : 0;
}

// Effective GPU timestamp frequency in Hz: live non-zero CounterFreqKhz (populated later in start,
// e.g. from VFCT/VBIOS) takes precedence over the start-latched ClockTsc baseline; otherwise use
// Desc->FrequencyHz, falling back to BC250_CLOCK_TSC_DEFAULT_HZ (100 MHz).
static __inline unsigned long long GpuClockEffectiveHz(const BC250_CLOCK_TSC_DESC* Desc, unsigned CounterFreqKhz)
{
    if (CounterFreqKhz != 0u)
        return (unsigned long long)CounterFreqKhz * 1000ull;
    if (Desc != 0 && Desc->FrequencyHz != 0ull)
        return Desc->FrequencyHz;
    return BC250_CLOCK_TSC_DEFAULT_HZ;
}

// Resolve a per-adapter start-latched golden TSC descriptor. Fail closed (MmioValid = 0, offsets = 0)
// whenever MMIO is absent, BAR5 does not cover both 4-byte-aligned 32-bit registers, SMUIO base 1 is
// unavailable or overflows, or the GC IP family has no proven golden TSC register layout.
static __inline void GpuClockResolveDesc(
    unsigned GcVersion,
    unsigned CounterFreqKhz,
    int HasMmio,
    unsigned long MmioLength,
    unsigned long CyanUpperByteOffset,
    unsigned long CyanLowerByteOffset,
    int HasSmuioBase1,
    unsigned long SmuioBase1Dword,
    BC250_CLOCK_TSC_DESC* Out)
{
    if (Out == 0)
        return;
    Out->UpperByteOffset = 0ul;
    Out->LowerByteOffset = 0ul;
    Out->MmioValid = 0u;
    if (GpuClockHasPhoenixTsc(GcVersion)) {
        Out->FrequencyHz = CounterFreqKhz != 0u
            ? (unsigned long long)CounterFreqKhz * 1000ull
            : BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ;
        if (HasMmio != 0 && HasSmuioBase1 != 0 && SmuioBase1Dword != 0ul &&
            SmuioBase1Dword <= 0x3FFFFFFFul - BC250_SMUIO_13_0_6_GOLDEN_TSC_LOWER_DW) {
            const unsigned long upper = (SmuioBase1Dword + BC250_SMUIO_13_0_6_GOLDEN_TSC_UPPER_DW) * 4ul;
            const unsigned long lower = (SmuioBase1Dword + BC250_SMUIO_13_0_6_GOLDEN_TSC_LOWER_DW) * 4ul;
            if (GpuClockOffsetInBar(upper, MmioLength) && GpuClockOffsetInBar(lower, MmioLength)) {
                Out->UpperByteOffset = upper;
                Out->LowerByteOffset = lower;
                Out->MmioValid = 1u;
            }
        }
        return;
    }
    Out->FrequencyHz = CounterFreqKhz != 0u
        ? (unsigned long long)CounterFreqKhz * 1000ull
        : BC250_CLOCK_TSC_DEFAULT_HZ;
    if (GpuClockHasCyanSkillfishTsc(GcVersion) && HasMmio != 0 &&
        CyanUpperByteOffset != CyanLowerByteOffset &&
        GpuClockOffsetInBar(CyanUpperByteOffset, MmioLength) &&
        GpuClockOffsetInBar(CyanLowerByteOffset, MmioLength)) {
        Out->UpperByteOffset = CyanUpperByteOffset;
        Out->LowerByteOffset = CyanLowerByteOffset;
        Out->MmioValid = 1u;
    }
}

// Ticks of a From Hz counter in a To Hz counter (the fallback: the CPU counter at 10 MHz into 100 MHz ticks). Exact,
// and free of overflow while the result fits in 64 bits and the frequencies are below 2^32 (at 100 MHz: 5800 years).
static __inline unsigned long long GpuClockScale(unsigned long long Ticks, unsigned long long FromHz, unsigned long long ToHz)
{
    return Ticks / FromHz * ToHz + Ticks % FromHz * ToHz / FromHz;
}
