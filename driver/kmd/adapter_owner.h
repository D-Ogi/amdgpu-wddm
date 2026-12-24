/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
/* Per-PDO ownership table from AddDevice through completed RemoveDevice.
   Stop/start and retained power keep ownership. Default admission limit is 1
   (single-adapter hardware policy until all multi-adapter hardware gates pass),
   configurable up to BC250_ADAPTER_OWNER_SLOTS for multi-adapter tests and
   bring-up. An uncertain stop permanently poisons new admission until image
   unload while letting already-owned sibling adapters finish teardown cleanly;
   no freed device pointer remains stored.
   IRQL: AdapterOwnerClaim, AdapterOwnerRelease, and AdapterOwnerSetLimit run
   at IRQL <= DISPATCH_LEVEL (serialized by a KSPIN_LOCK). AdapterOwnerIs,
   AdapterOwnerGetLimit, and AdapterOwnerCount are lock-free and wait-free
   (safe at HIGH_LEVEL / bugcheck reset). */
#define BC250_ADAPTER_OWNER_SLOTS 8u

int AdapterOwnerClaim(void* identity);
int AdapterOwnerIs(void* identity);
void AdapterOwnerRelease(void* identity, int uncertain);
unsigned AdapterOwnerGetLimit(void);
unsigned AdapterOwnerSetLimit(unsigned maxAdapters);
unsigned AdapterOwnerCount(void);
