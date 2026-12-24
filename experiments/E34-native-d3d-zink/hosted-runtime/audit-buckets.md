<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Classifying G0 map requests

PROVENANCE: Mesa, MIT.

Apply after audit.patch. Fixed128 buckets retain cumulative map counts/bytes by
resource dimensions, format, bind, effective usage, requested box, runtime import
and user-pointer status. Overflow is explicit; nonzero overflow rejects exhaustive
classification. Existing cumulative samples emit each occupied bucket. Persistent
user-pointer mappings include the effective flag even when absent from the request.

Control063 repeats the known3x1 image-readback test and verifies3 READ maps/144
bytes, zero overflow and correct pixels. See M561 evidence. No actual-copy-byte
claim is made, and persistent writes still require caller/ownership inspection.

DWM010 repeats the DWM009 GDI-only overlap/scanout procedure with this candidate.
ETW uses1024KiB buffers, minimum64/maximum256 buffers, capped128MiB trace file.
The same60-second rollback watchdog and75-second window lifetime apply. Compare
map buckets between steady samples before the final diagnostic capture, correlate
loss-free DMA execution to DWM, and audit KMD blit counters. Reject G0 if copies
remain unexplained, ETW loses required events, or the image oracle differs.

Result: [M562 DWM010](../../../evidence/windows/2026-09-27-E34-dwm010/RESULT.md)
retains 8000 correct composition pixels, 589 matched DWM DMA pairs with zero
ETW loss, classified map histories and the persistent-write source audit.
The bounded run supports no recurring CPU full-frame presentation copy;
complete G0/M13 acceptance and permanent deployment remain open.
