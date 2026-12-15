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
// sv_demo.c -- the playback controller of a demo server: speed, pause, single step and going back

#include "server.h"

/*
A demo server sends the client recorded messages in the server frames (SV_SendClientMessages): the ones that are due, one or
several a frame. This file decides whether the next frame reads one, how many are due, and counts
them, so the player can slow a demo down, speed it up, stop it, step a frame at a time and go back.
Playback as in MonkeyHarris's community patch: the mouse wheel changes the speed (cl_demoplay.c); cl_demowait keeps a demo that
reaches its end on its last frame, where it can be wound back.

The frames are counted from the message after the one with the stuffed "precache" of the demo. Going back reads the file again
from there (the first frame that follows is not coded against an earlier one) up to the wanted count, with the client taking
each message as it goes. The client may take in a message after the server has read the next ones, so the server keeps the
packet number of each message it sent, and the client names the packet that carried "precache".
*/

#define DEMO_SPEED_MAX	16		// the fastest playback
#define DEMO_SENT		16		// the messages sent that are kept (a power of two)
#define DEMO_BURST_MS	3000	// the most demo time one frame catches up (a long frame cannot stall a fast demo)

typedef struct
{
	int		sequence;		// the packet it went in
	long	pos;			// the file position after it
	int		count;			// messages read up to and with it (0: none kept)
} demo_sent_t;

static struct
{
	float	speed;			// 1 normal, 0 stopped, 0.5 half speed
	qboolean	step;		// one message is to be read (the speed is 0 again after it)
	qboolean	rewinding;	// the file is being read again up to an earlier frame
	int		count;			// messages read from the file's start
	int		base_count;		// count at base_pos (-1: "precache" not seen yet)
	long	start_pos;		// where the demo's messages begin: the file's start
	long	base_pos;		// the file position after the message with "precache"
	int		length;			// the demo file's length
	int		msec;			// milliseconds a recorded message covers (kpded2 demos record more than 10 a second)
	demo_sent_t	sent[DEMO_SENT];
} sv_demo;

static cvar_t	*cl_demowait;

void SV_DemoInit (void)
{
	cl_demowait = Cvar_Get ("cl_demowait", "1", 0);	// the demo stays on its last frame instead of ending
}

// A demo file has been opened (length bytes long)
void SV_DemoBegin (int length)
{
	memset (&sv_demo, 0, sizeof(sv_demo));
	sv_demo.speed = 1;
	sv_demo.base_count = -1;
	sv_demo.start_pos = ftell (sv.demofile);
	sv_demo.length = length;
	sv_demo.msec = 100;
}

qboolean SV_DemoPlaying (void)
{
	return sv.state == ss_demo && sv.demofile;
}

// the speed the demo plays at (1 when none does)
float SV_DemoSpeed (void)
{
	return SV_DemoPlaying () ? sv_demo.speed : 1;
}

// by what the time of the main loop runs: the playback speed, the fastest for a single step, 1 while it is stopped (and in a
// timedemo)
float SV_DemoTimeScale (void)
{
	if (!SV_DemoPlaying () || sv_timedemo->value)
		return 1;
	if (sv_demo.step)
		return DEMO_SPEED_MAX;
	return sv_demo.speed > 0 ? sv_demo.speed : 1;
}

void SV_DemoSetSpeed (float speed)
{
	if (speed < 0)
		speed = 0;
	if (speed > DEMO_SPEED_MAX)
		speed = DEMO_SPEED_MAX;
	sv_demo.speed = speed;
	sv_demo.step = false;
}

// plays one message and stops
void SV_DemoStep (void)
{
	sv_demo.speed = 1;
	sv_demo.step = true;
}

// stopped, or a single step about to be taken (the sound is off)
qboolean SV_DemoStopped (void)
{
	return SV_DemoPlaying () && (sv_demo.speed == 0 || sv_demo.step);
}

qboolean SV_DemoRewinding (void)
{
	return SV_DemoPlaying () && sv_demo.rewinding;
}

// messages read after the one with "precache"
int SV_DemoFrames (void)
{
	return sv_demo.base_count < 0 ? 0 : sv_demo.count - sv_demo.base_count;
}

int SV_DemoFrameMsec (void)
{
	return sv.state == ss_demo ? sv_demo.msec : 100;
}

void SV_DemoSetFrameMsec (int msec)
{
	if (sv.state == ss_demo && msec > 0)
		sv_demo.msec = msec;
}

// how far into the file the demo is, in percent
int SV_DemoPercent (void)
{
	if (!SV_DemoPlaying () || sv_demo.length <= 0)
		return 0;
	return (int)((ftell (sv.demofile) - sv_demo.start_pos) * 100.0 / sv_demo.length);
}

// the client has taken in "precache" from the packet of that number: the messages after it are the demo
void SV_DemoMark (int sequence)
{
	int		i;

	if (!SV_DemoPlaying ())
		return;
	for (i = 0; i < DEMO_SENT; i++)
	{
		if (sv_demo.sent[i].count && sv_demo.sent[i].sequence == sequence)
		{
			sv_demo.base_pos = sv_demo.sent[i].pos;
			sv_demo.base_count = sv_demo.sent[i].count;
			return;
		}
	}
}

/*
==================
SV_DemoHold

True when the next frame reads no message: the demo is stopped (or sv_paused is set). A single step lets one message
through and stops again.
==================
*/
qboolean SV_DemoHold (void)
{
	if (sv_demo.rewinding)
		return false;
	if (sv_demo.speed == 0)
		return true;
	if (sv_demo.step)
	{
		sv_demo.speed = 0;
		sv_demo.step = false;
	}
	return sv_paused->value != 0;
}

/*
==================
SV_DemoFramesDue

How many recorded messages the frame has to send: one per frame time that has passed (SV_Frame), so a demo keeps its speed
at any frame rate and after a long frame. A single step, a stopped or paused demo and timedemo send one a frame.
==================
*/
int SV_DemoFramesDue (void)
{
	int		due, most;

	if (!SV_DemoPlaying () || sv_demo.speed == 0 || sv_demo.step || sv_timedemo->value || sv_paused->value)
		return 1;
	due = 1 + (svs.realtime - (int)sv.time) / sv_demo.msec;
	most = DEMO_BURST_MS / sv_demo.msec;
	return due < most ? due : most;
}

// a message has been read; it goes in the packet the client is sent next
void SV_DemoCount (void)
{
	demo_sent_t	*sent = &sv_demo.sent[sv_demo.count & (DEMO_SENT - 1)];

	sv_demo.count++;
	sent->sequence = svs.clients[0].netchan.outgoing_sequence;
	sent->pos = ftell (sv.demofile);
	sent->count = sv_demo.count;
}

/*
==================
SV_DemoWait

cl_demowait: the demo has reached its end. Stops it there when asked (the client then holds the last frame and the demo can be
wound back); false lets it end.
==================
*/
qboolean SV_DemoWait (void)
{
	if (!cl_demowait->value || sv_timedemo->value || SV_DemoFrames () == 0)
		return false;		// (not before the first frame)
	sv_demo.speed = 0;
	sv_demo.step = false;
	return true;
}

/*
==================
SV_DemoRewindStart

Goes back "back" messages: the file is set to the message after "precache"; the caller then has the server send
messages up to the returned count (SV_DemoFrames) and ends with SV_DemoRewindEnd. Returns 0 when there is no earlier
message to go back to.
==================
*/
int SV_DemoRewindStart (int back)
{
	int		target;

	if (!SV_DemoPlaying () || sv_demo.base_count < 0)
		return 0;
	target = SV_DemoFrames () - back;
	if (target < 1)
		target = 1;
	if (SV_DemoFrames () <= target)
		return 0;
	fseek (sv.demofile, sv_demo.base_pos, SEEK_SET);
	sv_demo.count = sv_demo.base_count;
	sv_demo.rewinding = true;
	return target;
}

// The demo is where it was sent to: stopped there
void SV_DemoRewindEnd (void)
{
	sv_demo.rewinding = false;
	sv_demo.speed = 0;
	sv_demo.step = false;
}

// Plays the demo again from its first message at normal speed (the client takes the server data from the file again)
void SV_DemoRestart (void)
{
	if (!SV_DemoPlaying ())
		return;
	fseek (sv.demofile, sv_demo.start_pos, SEEK_SET);
	sv_demo.count = 0;
	sv_demo.base_count = -1;
	sv_demo.speed = 1;
	sv_demo.step = false;
}
