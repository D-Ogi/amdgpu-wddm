/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "ddi-direct-flip.h"
#include "../d3d12/stdio-log.h"
#include "../../contract/front-flip-log.h"

namespace bc250::umd {
namespace flip_sink {
#if defined(BC250_TEST_FLIP_LOG)
bool enabled() noexcept;
ULONGLONG now() noexcept;
void print(const char *format,...) noexcept;
#else
using amdgpu_wddm_log::enabled;
using amdgpu_wddm_log::print;
inline ULONGLONG now() noexcept { return GetTickCount64(); }
#endif
}

static_assert(BC250_DIRECT_FLIP_RULE_COUNT==bc250front::kFlipRules);
inline void flip_summary(bc250front::FlipLog &log,void *device,const char *at) noexcept {
    const auto t=bc250front::FlipLogTotals(&log);
    char rules[512];
    bc250front::FlipLogRules(&log,rules,sizeof(rules));
    flip_sink::print("d3d11 check_direct_flip summary device=%p at=%s calls=%ld true=%ld false=%ld "
        "immediate=%ld lines=%ld unchanged=%ld suppressed=%ld rules=%s\n",
        device,at,t.calls,t.supported,t.refused,long(log.immediate),t.lines,long(log.unchanged),t.suppressed,rules);
}

// A swap chain can alternate handles without a change of decision. Key only the fields we report.
inline void flip_note(bc250front::FlipLog &log,void *device,unsigned rule,UINT flags,
    const bc250_scanout_caps &caps,const RuntimeSurface *a,const RuntimeSurface *b) noexcept {
    using namespace bc250front;
    const auto client=a ? direct_flip_resource_of(*a) : bc250_direct_flip_resource{};
    const auto comp=b ? direct_flip_resource_of(*b) : bc250_direct_flip_resource{};
    auto key=FlipKeyStart();
    auto add=[&](unsigned value) { key=FlipKeyAdd(key,value); };
    add(rule); add(flags); add(caps.flags); add(caps.post_width); add(caps.post_height);
    auto shape=[&](const bc250_direct_flip_resource &r) {
        add(r.recorded); add(r.opened); add(r.primary); add(r.shared);
        add(r.width); add(r.height); add(r.pitch); add(r.format);
    };
    shape(client); shape(comp);
    if (FlipLogAnswer(&log,rule,(flags&BC250_DIRECT_FLIP_CHECK_IMMEDIATE)!=0,key)==FlipLine::change)
        flip_sink::print("d3d11 check_direct_flip call=%ld flags=%08x answer=%u rule=%s "
            "caps_flags=%08x source=%ux%u device=%p "
            "client recorded=%d opened=%d primary=%d shared=%d %ux%u pitch=%u fmt=%u "
            "compositor recorded=%d opened=%d primary=%d shared=%d %ux%u pitch=%u fmt=%u\n",
            FlipLogTotals(&log).calls,flags,rule==BC250_DIRECT_FLIP_OK ? 1u : 0u,
            bc250_direct_flip_refusal_text(rule),caps.flags,caps.post_width,caps.post_height,device,
            client.recorded,client.opened,client.primary,client.shared,client.width,client.height,client.pitch,client.format,
            comp.recorded,comp.opened,comp.primary,comp.shared,comp.width,comp.height,comp.pitch,comp.format);
    if (FlipLogSummaryDue(&log,flip_sink::now(),kFlipSummaryMs)) flip_summary(log,device,"periodic");
}
}
