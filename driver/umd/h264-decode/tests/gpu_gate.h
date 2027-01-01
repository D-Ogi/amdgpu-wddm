/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The byte-equality gate of the GPU back end: the GPU passes must give the same bytes as the CPU
// reference. The self-test below makes pictures that hold each macroblock kind and each prediction mode
// the passes cover, and compares the two reconstructions. h264dec_host --decode --gpu runs the same
// comparison on every picture of a stream.
#pragma once
#include <string>

namespace bc250::h264dec::gpu {

// Builds pictures, reconstructs each one on the CPU and on the GPU and compares them byte for byte.
// Gives the number of cases that differ, 0 when all of them agree. `report` gets one line for each
// case, and the first difference of a case that fails. A device that cannot be created is a failure,
// because the gate must never pass by doing nothing.
unsigned GateSelfTest(std::string &report);

// The submission pattern of the shell's back end, in tests/submit_gate.cpp. The decoder shares the
// engine's device with the application, so it records its passes on a deferred context and runs the
// command list with RestoreContextState TRUE. This measures that the application's compute state comes
// back and that the recorded dispatch ran. It does not measure the engine, which has to show the same
// thing in amdgpu_wddm_dxvk_engine_test. 0 is a pass, and a device that cannot be created is a failure.
unsigned SubmitPatternSelfTest(std::string &report);

} // namespace bc250::h264dec::gpu
