<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# ADR 0007: hardware bring-up (M4-M6) runs inside the display-only miniport, driven through gated escapes

Date: 2026-09-21. Status: accepted. Point 2 narrowed on 2026-09-27, point 4 narrowed on 2026-10-12. The
convention "every gate defaults to 0, every install resets it, opening one is an act of an experiment" was right
for bring-up. From M12 on the driver has validated production paths (full WDDM, MMIO, DCN write and VidPN flip,
native PTE copy) that must come up by themselves after an install: those gates become configuration with a
documented production profile and defaults of "on" once a path is validated, the boot-loop guard of ADR 0006
point 3 stays the safety net, and the experiment convention keeps applying to paths not yet validated.

Point 4 said every escape is for administrators. The driver has since grown reads that an ordinary program on
this machine needs, so the rule now has two classes. A reply built from state the driver has already published
(the DPM snapshot, start health, the log ring, interop and CU state, the fan reading) answers every caller. So
does one bounded reading of the clock and the temperature, which the escape serves from the last published
reading while that is fresh and refreshes at most at the rate the driver's own governor already reads
(BD-062, `driver/kmd/smu.c`). Everything that changes the hardware, and every operation that holds a shared
mailbox for a sequence of messages, still validates the caller's token - including the CPU readback, which is why
it stayed an administrator's in 0.7.211. Points 1, 3, 5 and 6 stand.

## Context

- Our miniport owns `1002:13FE` and runs the display without touching a register (E06, facts M28).
- `D3DKMTEscape` reaches `DxgkDdiEscape` of a display-only driver (facts M29). ADR 0006 left the control
  channel for M4-M6 open. This closes it.
- Bring-up is a long series of small hardware steps (a scratch write, GART registers, an interrupt ring, a
  PSP command, a first packet). Each one can hang the SoC. Each one has to be an experiment with evidence.
- Only one driver can own the PCI function, so the steps cannot live in a second PnP driver. `bc250rd` is a
  software-only driver that maps the same BAR for reads. It stays, as the witness that does not share code
  or state with the driver under test.

## Decision

1. **Bring-up code lives in `bc250kmd`, in files of its own (`mmio.c`, later `gart.c`, `ih.c`, `psp.c`,
   `ring.c`), and nothing in the display path calls it.** With every gate closed the binary behaves as the
   M3 driver: that is the state after every install.
2. **Gates are registry values under `Services\bc250kmd\Parameters`, read once per device start, default 0,
   reset to 0 by every install.** `EnableMmio` maps BAR5 and allows reads. `EnableMmioWrite` allows writes.
   Later steps get their own gates. Opening a gate is an act of an experiment, recorded in its evidence.
3. **Every register access goes through two generated tables** (`regs.generated.h` from `gen_regs.py`, which
   takes offsets from `tools/regcalc`): reads are limited to the list that was read on this unit without harm
   and without side effects (facts M16, M25), writes to registers named in `WRITABLE` with the experiment that
   justified each. Code that needs a register uses its generated name. No literal offsets.
4. **Escapes are the control channel and they are for administrators** (narrowed 2026-10-12: see the status
   note above for the two classes of read that answer every caller). The handler validates the caller's token.
   Generic commands stay primitive (`READ_REG`, `WRITE_REG`). A multi-step hardware sequence that must not be
   interrupted half-way becomes its own command implemented in the kernel, not a script of register writes
   from user mode.
5. **Every write experiment has an independent witness and a way back**: the value is read back through
   `bc250rd` (its own mapping, its own code), a sweep against a noise floor proves that nothing else changed,
   and the old value is restored where that makes sense.
6. **From display-only to a full WDDM driver (M7) the bring-up files move over unchanged**. Only the entry
   point and the VidMm/VidSch DDIs are new (ADR 0006 point 6).

## Consequences

- One binary carries both the lab's working display and experimental hardware code. The gates, the tables
  and the start budget are what keeps the first from depending on the second.
- An escape is a synchronous call in the caller's context at PASSIVE_LEVEL: fine for register work and ring
  setup, not a data path. M7 replaces it with the real submission path.
- A hang during an experiment still needs a hand on the reset button at the lab. Experiments therefore keep
  announcing themselves on the overlay and keep the underclock in place.
