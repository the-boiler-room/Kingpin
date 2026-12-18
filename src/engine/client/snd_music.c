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
snd_music.c: CD tracks and level music as Ogg Vorbis / MP3 files.

When the server asks for CD track N (configstring CS_CDTRACK, or the `cd` / `ogg` commands), CDAudio_Play first asks S_MusicPlay: it probes
music/TrackNN.{ogg,mp3} then music/NN.{ogg,mp3} from the game directories, ranked by gamedir priority (.ogg preferred over .mp3 at equal
priority, TrackNN preferred over NN at equal priority), and only when none exists the CD code runs as it always did.

When CS_CDTRACK carries a filename/path (e.g. from worldspawn `music`), S_MusicPlayString resolves <spec>, music/<spec>, sound/<spec>
(auto-probing .ogg/.mp3 if the extension is omitted) and streams through the same unified MUS_OGG / MUS_MP3 path into s_rawsamples.

Looping for numeric tracks is the CD code's: a looping track repeats cd_loopcount times, then cd_looptrack loops forever. Named level music
loops itself gaplessly forever through the same resampler.

Cvars: ogg_enable (1), ogg_volume (0.7), ogg_pausewithgame (0), s_ext_audio (1).
*/

#define KPLOG_AREA	LA_SOUND		// this file's prints are in this log area (qcommon.h, kplog.h)
#include <ctype.h>
#include "client.h"
#include "snd_loc.h"
#include "snd_codec.h"

extern void CDAudio_StopDevice (void);

cvar_t	*ogg_enable;
cvar_t	*ogg_volume;
cvar_t	*ogg_pausewithgame;
static cvar_t	*s_ext_audio;

#define MUS_CHUNK	1024		// frames decoded / resampled at a time

typedef enum
{
	MUS_NONE = 0,
	MUS_OGG,
	MUS_MP3
} mus_kind_t;

static struct
{
	byte			*file;			// the whole file (Z_Malloc'ed by FS_LoadFile)
	mus_kind_t		kind;
	snd_ogg_t		*ogg;
	snd_mp3_t		*mp3;
	snd_resampler_t	rs;
	qboolean		rs_valid;
	int				channels, rate, frames;
	char			name[MAX_QPATH];
	int				track;			// the CD track number it stands for (0 for named level music)
	qboolean		is_custom;		// true when opened from a filename/path via S_MusicPlayString
	qboolean		looping;
	int				loopcounter;	// times the track has finished (cd_loopcount)
	qboolean		paused;
	qboolean		ending;			// decoded to the end, not looping: the resampler's tail is drained, then it stops
	int				want_track;		// the last numeric request (to start again when ogg_enable goes back to 1)
	char			want_spec[MAX_QPATH];	// the last named request (to start again when ogg_enable goes back to 1)
	qboolean		want_loop;
	float			in[MUS_CHUNK * 2], out[MUS_CHUNK * 2];
} mus;

static qboolean S_MusicEndsWith (const char *s, const char *e)
{
	int		a = (int)strlen (s), b = (int)strlen (e);

	return a >= b && !Q_strcasecmp ((char *)s + a - b, (char *)e);
}

static qboolean S_MusicStartsWith (const char *s, const char *p)
{
	return !Q_strncasecmp ((char *)s, (char *)p, (int)strlen (p));
}

static qboolean S_MusicExtEnabled (void)
{
	if (!s_ext_audio)
		s_ext_audio = Cvar_Get ("s_ext_audio", "1", CVAR_ARCHIVE);
	return s_ext_audio && s_ext_audio->value != 0;
}

static int S_MusicRead (float *out, int maxframes)
{
	if (mus.kind == MUS_OGG)
		return SND_OggRead (mus.ogg, out, maxframes);
	if (mus.kind == MUS_MP3)
		return SND_Mp3Read (mus.mp3, out, maxframes);
	return 0;
}

static int S_MusicRewind (void)
{
	if (mus.kind == MUS_OGG)
		return SND_OggRewind (mus.ogg);
	if (mus.kind == MUS_MP3)
		return SND_Mp3Rewind (mus.mp3);
	return 0;
}

static int S_MusicTell (void)
{
	if (mus.kind == MUS_OGG)
		return SND_OggTell (mus.ogg);
	if (mus.kind == MUS_MP3)
		return SND_Mp3Tell (mus.mp3);
	return 0;
}

static void S_MusicClose (void)
{
	if (mus.ogg)
		SND_OggClose (mus.ogg);
	if (mus.mp3)
		SND_Mp3Close (mus.mp3);
	if (mus.file)
		FS_FreeFile (mus.file);
	if (mus.rs_valid)
		SND_RsFree (&mus.rs);
	mus.kind = MUS_NONE;
	mus.ogg = NULL;
	mus.mp3 = NULL;
	mus.file = NULL;
	mus.rs_valid = false;
	mus.name[0] = 0;
	mus.is_custom = false;
	mus.paused = false;
	mus.ending = false;
}

void S_MusicStop (void)
{
	S_MusicClose ();
	mus.track = 0;
}

/*
The file for CD track N: music/TrackNN.{ogg,mp3} then music/NN.{ogg,mp3}.
Higher-priority game directory always wins; at equal rank .ogg beats .mp3 and TrackNN beats NN.
Empty name: none exists.
*/
static void S_MusicFind (int track, char *name, int size)
{
	char		cand[4][MAX_QPATH];
	int			ncand = 0, i, best_rank = -1;
	qboolean	ext = S_MusicExtEnabled ();

	name[0] = 0;
	if (track < 1)
		return;
	Com_sprintf (cand[ncand++], MAX_QPATH, "music/Track%02i.ogg", track);
	if (ext)
		Com_sprintf (cand[ncand++], MAX_QPATH, "music/Track%02i.mp3", track);
	Com_sprintf (cand[ncand++], MAX_QPATH, "music/%02i.ogg", track);
	if (ext)
		Com_sprintf (cand[ncand++], MAX_QPATH, "music/%02i.mp3", track);

	for (i = 0; i < ncand; i++)
	{
		int	r = FS_FileGamedir (cand[i]);

		if (r > best_rank)
		{
			best_rank = r;
			Com_sprintf (name, size, "%s", cand[i]);
		}
	}
}

/*
True if SPEC is a pure integer string (optional leading/trailing whitespace and +/- sign).
*/
static qboolean S_MusicParseTrack (const char *spec, int *track_out)
{
	const char	*p = spec;
	int			digits = 0;

	if (!p)
		return false;
	while (*p && isspace ((unsigned char)*p))
		p++;
	if (*p == '+' || *p == '-')
		p++;
	while (*p && isdigit ((unsigned char)*p))
	{
		digits = 1;
		p++;
	}
	while (*p && isspace ((unsigned char)*p))
		p++;
	if (!digits || *p != 0)
		return false;
	if (track_out)
		*track_out = atoi (spec);
	return true;
}

/*
Resolve a filename/path spec (e.g. worldspawn `music` in CS_CDTRACK):
probes <spec>, music/<spec>, sound/<spec>, auto-probing .ogg then .mp3 if extension omitted.
Higher-priority game directory wins; at equal rank .ogg beats .mp3 and earlier prefix wins.
*/
static void S_MusicFindString (const char *spec, char *name, int size)
{
	static const char *const	prefixes[3] = { "", "music/", "sound/" };
	char		clean[MAX_QPATH], cand[MAX_QPATH];
	const char	*s, *e;
	int			n, p, best_rank = -1;
	qboolean	has_ogg, has_mp3, ext = S_MusicExtEnabled ();

	name[0] = 0;
	if (!spec)
		return;
	s = spec;
	while (*s && isspace ((unsigned char)*s))
		s++;
	e = s + strlen (s);
	while (e > s && isspace ((unsigned char)e[-1]))
		e--;
	while (s < e && (*s == '/' || *s == '\\'))
		s++;
	n = (int)(e - s);
	if (n <= 0 || n >= (int)sizeof(clean))
		return;
	memcpy (clean, s, n);
	clean[n] = 0;
	for (p = 0; p < n; p++)
		if (clean[p] == '\\')
			clean[p] = '/';
	if (strstr (clean, ".."))
		return;

	has_ogg = S_MusicEndsWith (clean, ".ogg");
	has_mp3 = S_MusicEndsWith (clean, ".mp3");
	if (has_mp3 && !ext)
		return;

	for (p = 0; p < 3; p++)
	{
		if (p == 1 && S_MusicStartsWith (clean, "music/"))
			continue;
		if (p == 2 && S_MusicStartsWith (clean, "sound/"))
			continue;
		if (has_ogg || has_mp3)
		{
			int	r;

			Com_sprintf (cand, sizeof(cand), "%s%s", prefixes[p], clean);
			r = FS_FileGamedir (cand);
			if (r > best_rank)
			{
				best_rank = r;
				Com_sprintf (name, size, "%s", cand);
			}
		}
		else
		{
			int	r;

			Com_sprintf (cand, sizeof(cand), "%s%s.ogg", prefixes[p], clean);
			r = FS_FileGamedir (cand);
			if (r > best_rank)
			{
				best_rank = r;
				Com_sprintf (name, size, "%s", cand);
			}
			if (ext)
			{
				Com_sprintf (cand, sizeof(cand), "%s%s.mp3", prefixes[p], clean);
				r = FS_FileGamedir (cand);
				if (r > best_rank)
				{
					best_rank = r;
					Com_sprintf (name, size, "%s", cand);
				}
			}
		}
	}
}

// opens NAME for TRACK (or custom level music when is_custom is true); false (with one console line) when it cannot be played
static qboolean S_MusicOpen (const char *name, int track, qboolean is_custom)
{
	const char	*why;
	int			len;
	byte		*data;
	qboolean	is_mp3 = S_MusicEndsWith (name, ".mp3");

	S_MusicClose ();
	if (is_mp3 && !S_MusicExtEnabled ())
		return false;
	len = FS_LoadFile ((char *)name, (void **)&data);
	if (!data)
	{
		Com_Printf ("%s: rejected: cannot be read\n", name);
		return false;
	}
	if (is_mp3)
	{
		why = SND_Mp3Open (data, len, &mus.mp3, &mus.channels, &mus.rate, &mus.frames);
		if (!why)
			mus.kind = MUS_MP3;
	}
	else
	{
		why = SND_OggOpen (data, len, &mus.ogg, &mus.channels, &mus.rate, &mus.frames);
		if (!why)
			mus.kind = MUS_OGG;
	}
	if (why)
	{
		Com_Printf ("%s: rejected: %s\n", name, why);
		FS_FreeFile (data);
		mus.kind = MUS_NONE;
		mus.ogg = NULL;
		mus.mp3 = NULL;
		return false;
	}
	mus.file = data;
	mus.track = track;
	mus.is_custom = is_custom;
	Com_sprintf (mus.name, sizeof(mus.name), "%s", name);
	if (is_custom)
		Com_DPrintf ("music: %s (%i Hz, %s, %.1f s)\n", name, mus.rate, mus.channels == 2 ? "stereo" : "mono",
			(double)mus.frames / mus.rate);
	else
		Com_DPrintf ("music: %s for CD track %i (%i Hz, %s, %.1f s)\n", name, track, mus.rate, mus.channels == 2 ? "stereo" : "mono",
			(double)mus.frames / mus.rate);
	return true;
}

/*
CDAudio_Play's first step. True: a digital track plays (or keeps playing), the CD stays silent. False: no digital music for this track,
the CD code runs as before.
*/
qboolean S_MusicPlay (int track, qboolean looping)
{
	char	name[MAX_QPATH];

	mus.want_track = track;
	mus.want_spec[0] = 0;
	mus.want_loop = looping;
	if (!ogg_enable || !ogg_enable->value)
	{
		S_MusicStop ();
		return false;
	}
	if (track < 1)
	{
		S_MusicStop ();		// track 0: no music (as the CD code)
		return false;
	}
	if (mus.kind != MUS_NONE && !mus.is_custom && mus.track == track && !mus.ending)
	{
		mus.looping = looping;	// already playing this track: carry on (the CD code returns too)
		mus.paused = false;
		return true;
	}
	S_MusicFind (track, name, sizeof(name));
	if (!name[0])
	{
		S_MusicStop ();
		if (FS_HasFiles ("music/", ".ogg") || (S_MusicExtEnabled () && FS_HasFiles ("music/", ".mp3")))
			Com_Printf ("music: no music/Track%02i.{ogg,mp3} or music/%02i.{ogg,mp3} for CD track %i\n", track, track, track);
		return false;
	}
	if (!S_MusicOpen (name, track, false))
	{
		S_MusicStop ();
		return false;
	}
	mus.looping = looping;
	mus.loopcounter = 0;
	return true;
}

/*
Plays CS_CDTRACK or a console music spec:
- Pure positive integer -> probes music/TrackNN.{ogg,mp3}, music/NN.{ogg,mp3}, then falls back to MCI CD audio.
- Filename/path (e.g. worldspawn `music`) -> probes <spec>, music/<spec>, sound/<spec> (.ogg/.mp3) and streams via MUS_OGG / MUS_MP3.
- Empty or <= 0 -> stops music and CD audio.
*/
void S_MusicPlayString (const char *spec, qboolean looping)
{
	char		name[MAX_QPATH];
	const char	*p;
	int			track = 0;

	if (!spec)
		spec = "";
	p = spec;
	while (*p && isspace ((unsigned char)*p))
		p++;
	if (!*p)
	{
		mus.want_spec[0] = 0;
		mus.want_track = 0;
		mus.want_loop = false;
		CDAudio_Stop ();
		return;
	}
	if (S_MusicParseTrack (p, &track))
	{
		mus.want_spec[0] = 0;
		if (track < 1)
		{
			mus.want_track = 0;
			CDAudio_Stop ();
			return;
		}
		CDAudio_Play (track, looping);
		return;
	}

	// filename/path spec (worldspawn `music` or explicit file)
	Com_sprintf (mus.want_spec, sizeof(mus.want_spec), "%s", p);
	mus.want_track = 0;
	mus.want_loop = looping;
	if (!ogg_enable || !ogg_enable->value || !S_MusicExtEnabled ())
	{
		S_MusicStop ();
		CDAudio_StopDevice ();
		return;
	}
	S_MusicFindString (p, name, sizeof(name));
	if (!name[0])
	{
		Com_Printf ("music: no file found for '%s'\n", p);
		S_MusicStop ();
		CDAudio_StopDevice ();
		return;
	}
	if (mus.kind != MUS_NONE && mus.is_custom && !Q_strcasecmp (mus.name, name) && !mus.ending)
	{
		mus.looping = looping;
		mus.paused = false;
		CDAudio_StopDevice ();
		return;
	}
	if (!S_MusicOpen (name, 0, true))
	{
		S_MusicStop ();
		CDAudio_StopDevice ();
		return;
	}
	mus.looping = looping;
	mus.loopcounter = 0;
	CDAudio_StopDevice ();
}

// the end of the file: loop as the CD code does (or loop named level music forever), or let the tail play out
static void S_MusicEnd (void)
{
	char	name[MAX_QPATH];
	int		next;

	if (!mus.looping)
	{
		SND_RsFlush (&mus.rs);
		mus.ending = true;
		return;
	}
	if (mus.is_custom || mus.track <= 0)
	{
		if (!S_MusicRewind ())
		{
			Com_Printf ("%s: cannot rewind; music stopped\n", mus.name);
			S_MusicStop ();
		}
		return;
	}
	next = mus.track;
	if (++mus.loopcounter >= Cvar_Get ("cd_loopcount", "4", 0)->value)
		next = (int)Cvar_Get ("cd_looptrack", "6", 0)->value;
	if (next == mus.track)
	{
		if (!S_MusicRewind ())
		{
			Com_Printf ("%s: cannot rewind; music stopped\n", mus.name);
			S_MusicStop ();
		}
		return;
	}
	// the CD code switches to cd_looptrack for good (looping); without a file for it the music ends
	S_MusicFind (next, name, sizeof(name));
	if (!name[0] || !S_MusicOpen (name, next, false))
	{
		if (!name[0])
			Com_Printf ("music: no music/Track%02i.{ogg,mp3} or music/%02i.{ogg,mp3} for cd_looptrack %i; music stopped\n", next, next, next);
		S_MusicStop ();
		return;
	}
	mus.looping = true;
	mus.loopcounter = -1000000;		// cd_looptrack loops for ever
}

/*
S_Update_: put music into the raw-sample stream up to ENDTIME (what this mix will paint). Called once a mix, after the device clock.
*/
void S_MusicFill (int endtime)
{
	int		n, i, c, lim;
	float	vol, l, r;

	if (mus.kind == MUS_NONE)
		return;
	if (mus.paused || (ogg_pausewithgame->value && cl_paused->value))
		return;
	if (!mus.rs_valid || mus.rs.outrate != dma.speed || mus.rs.inrate != mus.rate || mus.rs.channels != mus.channels)
	{
		if (mus.rs_valid)
			SND_RsFree (&mus.rs);
		SND_RsInit (&mus.rs, mus.channels, mus.rate, dma.speed);
		mus.rs_valid = true;
	}
	if (s_rawend < paintedtime)
		s_rawend = paintedtime;
	lim = paintedtime + MAX_RAW_SAMPLES - 1;
	if (endtime > lim)
		endtime = lim;
	vol = ogg_volume->value < 0 ? 0 : ogg_volume->value;

	while (s_rawend < endtime)
	{
		if (SND_RsAvail (&mus.rs) <= 0)
		{
			if (mus.ending)
			{
				S_MusicStop ();
				return;
			}
			n = S_MusicRead (mus.in, MUS_CHUNK);
			if (n < 0 || (n == 0 && ((mus.kind == MUS_OGG && S_MusicTell () < mus.frames) || (mus.kind == MUS_MP3 && S_MusicTell () == 0))))
			{
				Com_Printf ("%s: rejected: decoding stopped at sample frame %i of %i (corrupt or truncated); music stopped\n", mus.name,
					S_MusicTell (), mus.frames);
				S_MusicStop ();
				return;
			}
			if (n == 0)
			{
				S_MusicEnd ();
				if (mus.kind == MUS_NONE)
					return;
				if (mus.rs.inrate != mus.rate || mus.rs.channels != mus.channels)
					return;		// cd_looptrack has another format: the next mix sets the resampler up again
				continue;
			}
			SND_RsPush (&mus.rs, mus.in, n);
			continue;
		}
		n = endtime - s_rawend;
		if (n > MUS_CHUNK)
			n = MUS_CHUNK;
		n = SND_RsPull (&mus.rs, mus.out, n);
		for (i = 0; i < n; i++)
		{
			c = s_rawend & (MAX_RAW_SAMPLES - 1);
			l = mus.out[i * mus.channels] * vol;
			r = mus.channels == 2 ? mus.out[i * 2 + 1] * vol : l;
			l = l > 1 ? 1 : l < -1 ? -1 : l;
			r = r > 1 ? 1 : r < -1 ? -1 : r;
			s_rawsamples[c].left = (int)(l * 32767.0f) * 256;
			s_rawsamples[c].right = (int)(r * 32767.0f) * 256;
			s_rawend++;
		}
	}
}

// once a frame (CL_Frame): ogg_enable switched off stops the music, switched on starts the last requested track again
void S_MusicUpdate (void)
{
	static int	was = -1;
	int			now = ogg_enable->value != 0;

	if (was != -1 && now != was)
	{
		if (!now)
			S_MusicStop ();
		else if (mus.want_spec[0])
			S_MusicPlayString (mus.want_spec, mus.want_loop);
		else if (mus.want_track > 0)
			CDAudio_Play (mus.want_track, mus.want_loop);
	}
	was = now;
}

/*
The music part of the `cd` and `ogg` commands. True: handled (the CD code does nothing more).
*/
qboolean S_MusicCommand (char *command, char *arg)
{
	char		name[MAX_QPATH];
	int			t = 0;
	qboolean	loop;

	if (!Q_strcasecmp (command, "play") || !Q_strcasecmp (command, "loop"))
	{
		loop = !Q_strcasecmp (command, "loop");
		if (!ogg_enable->value || !arg || !arg[0])
			return false;
		if (S_MusicParseTrack (arg, &t))
		{
			S_MusicFind (t, name, sizeof(name));
			if (!name[0])
				return false;
			if (mus.kind != MUS_NONE && !mus.is_custom && mus.track == t)
				S_MusicStop ();		// an explicit command starts the track from the beginning
			CDAudio_Play (t, loop);
			return true;
		}
		if (!S_MusicExtEnabled ())
			return false;
		S_MusicFindString (arg, name, sizeof(name));
		if (!name[0])
			return false;
		if (mus.kind != MUS_NONE && mus.is_custom && !Q_strcasecmp (mus.name, name))
			S_MusicStop ();		// an explicit command starts the file from the beginning
		S_MusicPlayString (arg, loop);
		return true;
	}
	if (mus.kind == MUS_NONE)
		return false;
	if (!Q_strcasecmp (command, "stop"))
		CDAudio_Stop ();
	else if (!Q_strcasecmp (command, "pause"))
		mus.paused = true;
	else if (!Q_strcasecmp (command, "resume"))
		mus.paused = false;
	else if (!Q_strcasecmp (command, "info"))
	{
		if (mus.is_custom)
			Com_Printf ("%s %s %s, %i Hz, %s, %i of %i sample frames\n", mus.paused ? "Paused" : "Currently",
				mus.looping ? "looping" : "playing", mus.name, mus.rate, mus.channels == 2 ? "stereo" : "mono", S_MusicTell (), mus.frames);
		else
			Com_Printf ("%s %s track %i: %s, %i Hz, %s, %i of %i sample frames\n", mus.paused ? "Paused" : "Currently",
				mus.looping ? "looping" : "playing", mus.track, mus.name, mus.rate, mus.channels == 2 ? "stereo" : "mono", S_MusicTell (), mus.frames);
	}
	else
		return false;
	return true;
}

static void S_Ogg_f (void)
{
	char	*cmd = Cmd_Argv (1);

	if (Cmd_Argc () < 2)
	{
		Com_Printf ("usage: ogg play N|file | loop N|file | stop | pause | resume | info\n");
		return;
	}
	if (S_MusicCommand (cmd, Cmd_Argv (2)))
		return;
	if (!Q_strcasecmp (cmd, "play") || !Q_strcasecmp (cmd, "loop"))
	{
		int	t = 0;

		if (S_MusicParseTrack (Cmd_Argv (2), &t))
			Com_Printf ("no music/Track%02i.{ogg,mp3} or music/%02i.{ogg,mp3}%s\n", t, t, ogg_enable->value ? "" : " (ogg_enable is 0)");
		else
			Com_Printf ("no music file found for '%s'%s\n", Cmd_Argv (2), ogg_enable->value ? "" : " (ogg_enable is 0)");
	}
	else if (!Q_strcasecmp (cmd, "info") || !Q_strcasecmp (cmd, "stop") || !Q_strcasecmp (cmd, "pause") || !Q_strcasecmp (cmd, "resume"))
		Com_Printf ("no digital music playing\n");
	else
		Com_Printf ("usage: ogg play N|file | loop N|file | stop | pause | resume | info\n");
}

void S_MusicInit (void)
{
	ogg_enable = Cvar_Get ("ogg_enable", "1", CVAR_ARCHIVE);
	ogg_volume = Cvar_Get ("ogg_volume", "0.7", CVAR_ARCHIVE);
	ogg_pausewithgame = Cvar_Get ("ogg_pausewithgame", "0", CVAR_ARCHIVE);
	s_ext_audio = Cvar_Get ("s_ext_audio", "1", CVAR_ARCHIVE);
	Cmd_AddCommand ("ogg", S_Ogg_f);
}
