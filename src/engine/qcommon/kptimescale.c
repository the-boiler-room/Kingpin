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
 * kptimescale.c: the timescale clock of the main loop (new in this engine, not in the original game).
 *
 * Quake II scales a frame's whole milliseconds (msec *= timescale, at least 1). The engine's time is integer milliseconds, so the
 * fraction was thrown away every frame: at 120 fps (8 or 9 ms per frame) any timescale below 0.12 ran at 0.12 (1 ms per frame), and
 * 0.3 ran at 0.24 (2 ms of 8.33). The slow motion of a capture therefore depended on the frame rate (2026-12-05: clips meant to run at
 * 0.05 ran 2.4 times too fast). Here the fraction is carried from frame to frame, so the game clock runs at exactly timescale on
 * average whatever the frame rate. A frame that would get less than one game millisecond is skipped (the engine never runs a 0 ms
 * frame: some effect code divides by the frame time); after TS_MAXWAIT real milliseconds a frame runs anyway with 1 ms, so the
 * screen, the sound mixer and the console keep moving: the slowest effective timescale is 1 / TS_MAXWAIT = 0.01.
 * Tested offline by a unit test (not in this repository yet).
 */
#include "kptimescale.h"

void TS_Reset (ts_clock_t *c)
{
	c->acc = 0;
	c->wait = 0;
}

int TS_Scale (ts_clock_t *c, int msec, float scale)
{
	int		run;

	if (msec < 0)
		msec = 0;
	if (!(scale > 0))
		scale = 0;
	c->acc += (double)msec * scale;
	c->wait += msec;
	if (c->acc < 1.0)
	{
		if (c->wait < TS_MAXWAIT)
			return 0;			// held back: less than a game millisecond so far
		c->acc = 0;				// forced (timescale below 1 / TS_MAXWAIT): 1 ms, and the shortfall is not owed
		c->wait = 0;
		return 1;
	}
	run = (int)c->acc;
	c->acc -= run;
	c->wait = 0;
	return run;
}
