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
 * cl_dlsched.h: how fast and in what order the client downloads.
 * No engine dependency: cl_parse.c / cl_main.c use it.
 *
 * Sources: the community patch's user-facing readme (patch.txt: "Faster downloading", "PAK downloading tweaks"); the chunk protocol
 * (download5 / nextdl2 / svc_pushdownload) is the engine's own, read from cl_parse.c. The request pacing (DLS_Ctl*, DLS_PickChunks,
 * DLS_PacketDue) follows the patch's client (see below and cl_xdl.h);
 * the rest was not taken from the patch's code.
 *
 *  - Chunk requests (nextdl2 N): the 1999 client allowed rate * 0.00125 chunks in flight (31 at the default rate, 5 at rate 4000) and sent one
 *    request per rendered frame. The engine now paces them with DLS_Ctl* / DLS_PickChunks / DLS_PacketDue below.
 *    DLS_Window / DLS_FindFreeSlot (the first, unpaced design) remain for CL_FindFreeDownloadSlot and the unit test's comparison;
 *    the token bucket (DLS_Bucket*) spaces the old one-block-at-a-time protocol ("nextdl") by max_download_rate.
 *  - PAK files go first: DLS_CollectPaks picks the .pak names out of the server's list (the configstrings) so the client can fetch them before any
 *    other file.
 *  - A file in the root of the mod directory (a name without '/') is looked for in that directory only (DLS_RootOnly), so a copy in main does
 *    not stand in for a mod file.
 */
#ifndef CL_DLSCHED_H
#define CL_DLSCHED_H

#define DLS_CHUNK			1024		// bytes of one chunk
#define DLS_MAX_WINDOW		256			// chunks in flight at most (256 KB)
#define DLS_MIN_WINDOW		8
#define DLS_REREQUEST_MS	3000		// a chunk not answered in this time is asked for again
#define DLS_MAX_BURST		16			// requests sent in one pump call

/* chunks in flight allowed for a limit in bytes per second (0 = unlimited): a quarter second of data, between DLS_MIN_WINDOW and DLS_MAX_WINDOW */
int DLS_Window (int max_rate);

/* the 1999 window for a client rate, kept for the comparison in the unit test: rate * 0.00125 + 2 (the old test "n++ > limit" lets limit + 1 in flight and stops at the next) */
int DLS_StockWindow (float rate);

/*
 * The next chunk to ask for: the first not received chunk that was not asked for within timeout_ms. got[i] != 0: received; reqtime[i]: when it was
 * asked for (0 = never). -1: nothing now (window full, or only the last chunk is left while earlier ones are outstanding); -2: all received.
 */
int DLS_FindFreeSlot (int nblocks, const char *got, const int *reqtime, int now, int window, int timeout_ms);

typedef struct
{
	int		rate;			// bytes per second, 0 = unlimited
	int		last;			// ms of the last refill
	double	tokens;			// bytes that may be sent now
} dls_bucket_t;

void DLS_BucketInit (dls_bucket_t *b, int rate, int now);
void DLS_BucketSetRate (dls_bucket_t *b, int rate, int now);
/* spends bytes when they are available (always when unlimited); the bucket holds at most a quarter second (at least 4 KB) */
int DLS_BucketTake (dls_bucket_t *b, int now, int bytes);

/*
 * Request pacing. Behaviour from the community patch's client (wsock32.dll p12, CL_SendCmd; see cl_xdl.h);
 * the code is its own:
 *  - Requests ride on the client's packets, at most one packet each 1000 / download_pps ms (kpded2 kicks clients that send more than its
 *    sv_maxpps, 120 in its readme's suggested settings): up to DLS_NATIVE_PER_PACKET "nextdl2 N" commands (1 KB chunks), or one
 *    "nextdl2 a b c" (XDL_PER_PACKET chunks of 1366 bytes) on a kpded2 transfer. Either is a batch of about 4 KB.
 *  - A batch may go every 4000 / rate ms, rate in KB/s: it starts at DLS_START_KB and is held to the server's cap ("\x7Fp dlr", default
 *    DLS_SERVER_CAP_KB) and to max_download_rate. It follows the loss (re-requests / requests), evaluated when more requests than the window
 *    went out or when at least 20 re-requests are over a tenth: at 10% or more it is cut by that share, at most by 20% (10% after a run of
 *    growth), not below DLS_MIN_KB; between 5 and 10% it grows by 10 KB/s (2.5% above 400 KB/s); under 5% it grows by half until the first
 *    loss, then by 10 KB/s for four evaluations and by half from the fifth on.
 *  - Window (chunks in flight): rate * 0.75 on kpded2 transfers, rate on 1 KB chunks (about a second of data).
 *  - A chunk not here after the last measured round trip + 50 ms (2 s before the first measurement) is asked for again.
 *  - The last chunk waits until no other is outstanding, unless the server allows it ("dlr" flags bit 0).
 */
#define DLS_START_KB			250
#define DLS_MIN_KB				60
#define DLS_SERVER_CAP_KB		500
#define DLS_NATIVE_PER_PACKET	4
#define DLS_DEFAULT_PPS			100
#define DLS_MIN_PPS				10
#define DLS_MAX_PPS				250
#define DLS_MAX_CTL_WINDOW		4096
#define DLS_FIRST_TIMEOUT_MS	2000

typedef struct
{
	float	rate;			// KB/s the controller allows
	int		server_cap;		// KB/s, from "\x7Fp dlr"
	int		user_cap;		// KB/s, from max_download_rate (0 = none)
	int		sent, resent;	// requests since the last evaluation, and how many of them were repeats
	int		phase;			// -1 until the first loss, then counts the low-loss evaluations
	double	acc;			// ms gathered toward the next fixed batch (DLS_CtlDue)
	double	budget;			// bytes gathered toward the next dynamic batch (DLS_CtlAvail)
	int		last;			// ms of the last DLS_CtlDue / DLS_CtlAvail
	int		rtt;			// ms (round trip + margin), 0 = not measured
} dls_ctl_t;

void DLS_CtlInit (dls_ctl_t *c, int now);
float DLS_CtlRate (dls_ctl_t *c);						// the KB/s in force (the rate held to the caps)
int DLS_CtlDue (dls_ctl_t *c, int now);					// a fixed 4 KB batch may be asked for now
int DLS_CtlAvail (dls_ctl_t *c, int now, int chunk_bytes, int max_chunks);	// dynamic chunks allowed right now at current rate
void DLS_CtlSpend (dls_ctl_t *c, int chunks, int chunk_bytes);				// deducts chunks actually requested
void DLS_CtlPrime (dls_ctl_t *c, int now, int chunk_bytes, int max_chunks);	// primes initial burst when a new file begins
int DLS_CtlWindow (dls_ctl_t *c, int xdl);				// chunks in flight
int DLS_CtlTimeout (const dls_ctl_t *c);				// ms before a chunk is asked for again
/* requests went out (resent of them repeats); window as DLS_CtlWindow; adapts the rate when it is time */
void DLS_CtlCount (dls_ctl_t *c, int requested, int resent, int window);

/*
 * The chunks to ask for now, in order, at most maxpick, into out. got[i]: received; reqtime[i]: ms of the last request (0 never), set to now
 * for each pick. *resent: how many picks had been asked for before. Returns the number of picks.
 */
int DLS_PickChunks (int n, const char *got, int *reqtime, int now, int timeout_ms, int window, int maxpick, int lastok, int *out, int *resent);

/* the packet rate cvar's value made valid (DLS_MIN_PPS .. DLS_MAX_PPS; 0 or less is the default) */
int DLS_ClampPps (float v);
/* a packet may go now: at least 1000 / pps ms after the last one */
int DLS_PacketDue (int now, int last_sent, int pps);

int DLS_IsPakName (const char *name);			// "*.pak", any case, in any directory
int DLS_RootOnly (const char *name);			// no '/' or '\': the file lives in the root of the mod directory
int DLS_ModDirSafe (const char *dir);			// safe single folder or packs/<name>, never "main" or "packs"
int DLS_SplitModPath (const char *name, char *moddir, int moddir_size, const char **relpath_out);
int DLS_DownloadPathSafe (const char *name);		// rejects .., :, \, leading /, executables/scripts

/* Normalizes an extensionless sound/ download path ("sound/killa/oldelev" -> "sound/killa/oldelev.wav")
   without weakening FS_DownloadAllowed. Returns 1 and writes out if normalized, 0 otherwise. */
int DLS_NormalizeSoundPath (const char *path, char *out, int outsize);

/* True when an MDX path is a player/actor body-part model whose skins come from CS_MODELSKINS / CS_PLAYERSKINS
   rather than the placeholder skin names baked into the MDX header (matches gl_rmload.c). */
int DLS_IsActorBodyPartMdx (const char *name);

/* Resolves a CS_MODELSKINS entry (e.g. "models/actors/runt/legs.mdx" + "sno" -> "models/actors/thug/legs_sno.tga")
   using the exact actor directory/head remapping rules of Mod_FindActorSkin. Returns 1 on a safe path, 0 otherwise. */
int DLS_FormatModelSkinPath (const char *model_name, const char *skin_code, char *out, int outsize);

/* the .pak names among n strings (each at most 63 characters), in list order, repeats (any case) dropped, at most maxout; returns how many */
int DLS_CollectPaks (const char strs[][64], int n, char out[][64], int maxout);

/* non-.pak @<moddir>/<relpath> entries among n strings, validated by DLS_DownloadPathSafe */
int DLS_CollectModFiles (const char strs[][64], int n, char out[][64], int maxout);

/* backup name for a stale file: path + ".bak", else ".bak1" ... ".bak99"; exists(ctx, name) tells whether a name is taken. Returns 0 when all are taken. */
typedef int (*dls_exists_t) (void *ctx, const char *name);
int DLS_BackupName (char *out, int outsize, const char *path, dls_exists_t exists, void *ctx);

#endif
