/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The replay of a governor: one number for all decisions of a long run. The load, the die and the power walk toward a
 * goal that changes, on a grid that lands exactly on the limits of the rules. The other tests say which decisions are
 * right. A replay says that a change of the code changed one of them: if that was the purpose, put the new number into
 * the test and name the reason in the commit. */
#ifndef BC250_REPLAY_H
#define BC250_REPLAY_H

static unsigned int replay_next(unsigned int *seed, unsigned int range)
{
	*seed = *seed * 1664525u + 1013904223u;
	return (*seed >> 12) % range;
}

static unsigned int replay_mix(unsigned int hash, unsigned int value)
{
	unsigned int i;

	for (i = 0; i < 4u; i++) hash = (hash ^ ((value >> (8u * i)) & 0xFFu)) * 16777619u;	/* FNV-1a */
	return hash;
}

static int replay_walk(int now, int goal, int step)
{
	if (now < goal) return goal - now < step ? goal : now + step;
	return now - goal < step ? goal : now - step;
}

#endif
