/*
Copyright (C) 2026 The Community Kingpin contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/
/*
 * kptimescale.h: the timescale clock of the main loop (new in this engine; kptimescale.c).
 */
#ifndef KPTIMESCALE_H
#define KPTIMESCALE_H

#define TS_MAXWAIT	100		// real milliseconds a frame may be held back while less than 1 game millisecond has built up

typedef struct
{
	double	acc;			// game milliseconds owed (scaled real time not yet handed out; negative: handed out ahead)
	int		wait;			// real milliseconds since the last frame that ran
} ts_clock_t;

// Scales a frame's real milliseconds by scale. Returns the game milliseconds this frame runs (>= 1), or 0 when the frame is to be
// skipped (less than 1 game millisecond has built up, and fewer than TS_MAXWAIT real milliseconds have passed).
int TS_Scale (ts_clock_t *c, int msec, float scale);
void TS_Reset (ts_clock_t *c);

#endif
