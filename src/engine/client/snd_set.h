/*
Copyright (C) 2026 The kp-engine contributors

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
 * snd_set.h: layered sound sets.
 *
 * One original sound name (sound/X.wav) can be described by a text file beside it, sound/X.wav.props: the files that play instead of the
 * original (variations), in layers (own / other perspective, distance, indoor / outdoor), with their gains. This file is the parser, the
 * resolved set, the picker and the gain arithmetic, with NO engine dependency (as cl_animcore.c): the engine (snd_setplay.c), the validator
 * (kpvalidate, in kp-tools) link it, so a rule exists once.
 */
#ifndef SND_SET_H
#define SND_SET_H

#define SS_MAX_LAYERS		8
#define SS_MAX_FILES		16
#define SS_MAX_LINES		256
#define SS_MAX_TEXT			65536
#define SS_MAX_PATH			64			// a sound name below sound/, terminator included (the engine's MAX_QPATH)
#define SS_MAX_MSGS			32
#define SS_MAX_SECONDS		30			// a layer file may be at most this long (effects are decoded whole, never streamed)
#define SS_MAX_VOICES		8

// variation
#define SS_SHUFFLE			0
#define SS_RANDOM			1
#define SS_SEQUENCE			2
// pick
#define SS_TOGETHER			0
#define SS_OWNPICK			1
// listener
#define SS_ANY				0
#define SS_OWN				1
#define SS_OTHER			2
// channel
#define SS_ORIGINAL			0
#define SS_FREE				1
// environment
#define SS_ENV_ANY			0
#define SS_INDOOR			1
#define SS_OUTDOOR			2

// the keys a file writes (ss_set_t.keys, ss_layer_t.keys): the engine refuses a key of a stage that is not built yet with one line naming it
#define SSK_USE				0x0001
#define SSK_VARIATION		0x0002
#define SSK_FILES			0x0004
#define SSK_PICK			0x0008
#define SSK_VOLUME			0x0010
#define SSK_PITCH			0x0020
#define SSK_LISTENER		0x0040
#define SSK_CHANNEL			0x0080
#define SSK_VOICES			0x0100
#define SSK_CUTFADE			0x0200
#define SSK_DELAY			0x0400
#define SSK_FADEIN			0x0800
#define SSK_FADEOUT			0x1000
#define SSK_ENVIRONMENT		0x2000
#define SSK_LAYERBLOCK		0x4000		// a `layer NAME:` block

typedef struct
{
	char		name[32];				// the block's name ("" for the one layer of a file without blocks)
	int			line;					// the line of its `layer NAME:` (0: no block)
	int			nfiles;
	char		files[SS_MAX_FILES][SS_MAX_PATH];
	int			pick;					// SS_TOGETHER | SS_OWNPICK
	float		vol[2];					// dB: a random value in [vol[0], vol[1]] per trigger (equal: fixed)
	float		cents[2];				// cents, likewise
	int			listener;				// SS_ANY | SS_OWN | SS_OTHER
	int			channel;				// SS_ORIGINAL | SS_FREE
	int			voices;					// SS_FREE layers: voices of this layer per entity
	float		cut_fade_ms;			// how a cut or released voice ends (0: the 1999 hard cut)
	float		delay_ms;
	int			has_fade_in, has_fade_out;
	float		fade_in[2], fade_out[2];	// world units: silent up to [0], full from [1] / full up to [0], silent from [1]
	int			env;					// SS_ENV_ANY | SS_INDOOR | SS_OUTDOOR
	unsigned	keys;					// SSK_* written for this layer (its block and the defaults)
} ss_layer_t;

typedef struct
{
	char		use[SS_MAX_PATH];		// non-empty: this sound plays the set of that sound (the file's only key)
	int			use_line;
	int			variation;
	int			nlayers;
	ss_layer_t	layers[SS_MAX_LAYERS];
	unsigned	keys;					// every SSK_* the file writes
	int			errors, warnings;
	int			nmsg;					// the first SS_MAX_MSGS findings, for the validator and the tests
	struct { int line, warn; char text[200]; }	msg[SS_MAX_MSGS];
} ss_set_t;

// every finding goes through this (warn: 1 = a warning, 0 = an error); file = the label given to the parser
typedef void (*ss_report_t) (void *ctx, int warn, const char *file, int line, const char *text);

// parse the text of FILE (label) describing the sound `self` (its name below sound/, used for the `use` self-check). Every rule that needs no
// file is checked here. Returns the number of errors; the set is usable only with 0.
int			SS_Parse (const char *text, int len, const char *label, const char *self, ss_set_t *set, ss_report_t report, void *ctx);

// what a caller knows of a layer file (the engine: its loaded cache; the validator: the decoded file)
typedef struct
{
	int			found;					// the file exists (sound/NAME, or the NAME.ogg beside a .wav name)
	const char	*refused;				// non-NULL: the sound loader refuses it, and why
	int			frames, rate, channels;	// length in sample frames at `rate`
	int			loopstart;				// -1: none
} ss_file_t;
typedef int (*ss_fileinfo_t) (void *ctx, const char *name, ss_file_t *out);

// the rules that need the files: every layer file exists, loads, has no loop point, is at most 30 s; a stereo file in a `listener = other` layer
// is a warning (strict: an error). Returns the number of errors added.
int			SS_CheckFiles (ss_set_t *set, const char *label, ss_fileinfo_t info, void *ictx, int strict, ss_report_t report, void *ctx);

// a finding added by the caller (the engine's `use` and stage checks): counted and kept like the parser's
void		SS_Finding (ss_set_t *set, const char *label, int line, int warn, ss_report_t report, void *ctx, const char *fmt, ...);

int			SS_CheckPath (const char *s);			// the path rules (game-relative, no "..", no drive, no leading slash, under 64 characters, printable) and a .wav / .ogg name: 1 = good
const char	*SS_KeyName (unsigned ssk);				// "volume", "cut fade", ...

//=============================================================================
// the picker: a private generator (never the C library's rand (): the client's rand () order is part of the picture and of the 1999 variant pick)

typedef struct { unsigned s; } ss_rng_t;

unsigned	SS_Seed (const char *name);				// the fixed seed of a set: a hash of its sound's name (never 0)
unsigned	SS_Rand (ss_rng_t *r);					// xorshift32
int			SS_RandInt (ss_rng_t *r, int n);		// 0..n-1
float		SS_Rand01 (ss_rng_t *r);				// [0, 1)

typedef struct
{
	int				n, mode, pos, last;
	unsigned char	order[SS_MAX_FILES];
} ss_picker_t;

void		SS_PickerInit (ss_picker_t *p, int n, int mode);
int			SS_Pick (ss_picker_t *p, ss_rng_t *r);	// the next file index

//=============================================================================
// gain arithmetic

float		SS_DbToGain (float db);					// 10^(db / 20); exactly 1 at 0 dB
float		SS_CentsToRatio (float cents);			// 2^(cents / 1200); exactly 1 at 0
int			SS_GainQ16 (float gain);				// gain * 65536, rounded; exactly 65536 at 1 (the unity gain takes the 1999 integer arithmetic)
float		SS_Fade (int has_in, const float *in, int has_out, const float *out, float dist);	// the same from the fade values alone
float		SS_FadeGain (const ss_layer_t *L, float dist);	// the layer's distance gain (fade in times fade out, equal-power curves); 1 without fades
int			SS_LayerCanPlay (const ss_layer_t *L, int own);	// the layer plays for an own (1) / another entity's (0) sound at some distance

#endif
