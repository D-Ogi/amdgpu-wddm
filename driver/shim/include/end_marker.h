/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* end_marker.h - what a start does with a part of the driver that was in use when the machine died.
 *
 * Two parts can be at fault when the machine dies: the GPU desktop path (InteropSession, driver/kmd/interop.c) and the
 * automatic clock (DpmSession, driver/kmd/dpm.c). Each of them has one marker on the disk:
 *
 *   absent              not in use, and there is no unclean end to remember
 *   V                   in use. V is never 0 and says something about the use (a boot id, a clock)
 *   UNCLEAN             not in use. The machine died with the part in use, and no clean boot came after that
 *   UNCLEAN | V         in use, after such a death
 *
 * This is one value, so one write moves it from a state to the next one. A write that fails or that a power cut stops
 * leaves the state of before, and the next start makes the same decision again.
 *
 * A desktop on the GPU and a loaded GPU use the two parts all the time. Thus the marker is there after every death of
 * the machine: a power cut, the reset button, a fault of another driver. One death is no evidence against the part. The
 * start after it keeps the part and remembers the death. In these cases it closes the part durably:
 *   - The machine died again, and no clean boot was between the two deaths.
 *   - An earlier start was never confirmed. A part that kills the machine during the boot must close before the
 *     boot-loop guard refuses the whole driver (BC250_MAX_UNCONFIRMED_STARTS, guard.c).
 *   - The caller has evidence of its own against the part.
 *
 * A clean boot is one whose start was confirmed and that left no use on the disk. The next boot forgets the death. A
 * restart of the driver is no new boot, and a resume from sleep or hibernation is none (fast startup included).
 *
 * Plain C without a header of the system: the two policies and their host tests include it.
 */
#ifndef END_MARKER_H
#define END_MARKER_H

#define END_MARKER_UNCLEAN 0x20000000u		/* no boot id reaches this bit, and no DpmSession value has it */

struct end_marker_facts {
	int present;				/* the marker is on the disk */
	unsigned int value;
	int this_boot;				/* a use of this same boot wrote it: the machine did not die since */
	int boot_confirmed;			/* an earlier start of this same boot was confirmed */
	int starts_confirmed;			/* no earlier start waits for its confirmation */
	int against;				/* evidence of the caller: one death closes the part */
};

struct end_marker_plan {
	int died;				/* the machine died with the part in use */
	int close;				/* close the part durably */
	int unclean;				/* a death to remember: every value of this start has the UNCLEAN bit */
	int store;				/* first of all, write value. After an error this start runs closed */
	unsigned int value;
	int remove;				/* last of all, delete the marker. After an error of the close, keep it */
};

/* The value of a part in use. */
static __inline unsigned int end_marker_in_use(unsigned int value, int unclean)
{
	value &= ~END_MARKER_UNCLEAN;
	if (value == 0u) value = 1u;
	return unclean ? value | END_MARKER_UNCLEAN : value;
}

/* A marker with this value says that the part is, or was, in use. */
static __inline int end_marker_is_use(unsigned int value)
{
	return value != END_MARKER_UNCLEAN;
}

static __inline void end_marker_start(const struct end_marker_facts *f, struct end_marker_plan *p)
{
	const int use = f->present && end_marker_is_use(f->value);
	const int before = f->present && (f->value & END_MARKER_UNCLEAN) != 0u;
	const int after_clean_boot = !f->this_boot && !f->boot_confirmed && f->starts_confirmed;

	p->died = use && !f->this_boot;
	p->close = p->died && (before || !f->starts_confirmed || f->against);
	p->unclean = p->died || (before && !after_clean_boot);
	/* A death that closes the part goes to the disk too, for the start that finds a close which stopped half-way. */
	p->value = p->close ? end_marker_in_use(f->value, 1) : END_MARKER_UNCLEAN;
	p->store = p->unclean && p->value != f->value;
	p->remove = p->close || (f->present && !p->unclean);
}

#endif
