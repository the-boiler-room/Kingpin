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
 * cl_xdl.h: the download and packet forms a kpded2 server sends to a "patched" client.
 * No engine dependency: cl_parse.c uses it.
 *
 * The wire format follows the community patch's client (wsock32.dll v1.21p12).
 * The code here is its own; no patch code was copied. What the patched client does:
 *   CL_SendConnectPacket       connect string + " cmp=1" when net_compress is not 0
 *   CL_ParseServerMessage      svc 25 and 26 are accepted; svc_strings[25] "svc_cpacket", [26] "svc_xdownload"
 *   CL_ParseServerMessage      the end-of-message work (netgraph, demo) only for the outer message
 *   CL_ParseServerMessage      svc_stufftext "\x7Fp ..." commands from kpded2, never put in the command buffer
 *   CL_SendCmd                 chunk requests ("nextdl2 a b c") ride on the client's packet; request pacing (KB/s)
 *
 * svc_cpacket (25):   [short len] [len bytes: raw DEFLATE]. The output (at most XDL_CPACKET_MAX bytes) is a run of ordinary server messages.
 * svc_xdownload (26): [short len] [long id] [long blk], and when blk <= 0 (the first packet of a file) [long size] [long usize]; then len bytes.
 *   id is the download5 id (cls.dl_start). The transfer is cut in XDL_CHUNK byte chunks; the first packet (blk <= 0) carries chunk 0 and
 *   -blk is the resume point in KB (what download5 asked for). usize != 0: the transfer is a raw DEFLATE stream of size bytes whose output is
 *   the file from the resume point on, usize the whole file's size. usize == 0: the transfer is the file's bytes from the resume point, size
 *   the whole file's size. Later packets (blk > 0) carry chunk blk. The client asks for chunks 1.. with "nextdl2 a b c" (up to 3 per packet).
 * "\x7Fp ..." commands (svc_stufftext): "dlr <KB/s> <flags>" the server's download rate cap and, in flags bit 0, that the last chunk may be
 *   asked for while others are outstanding; "cmp" asks for the client's compression level, answered with the client command
 *   "\x7Fp cmp <net_compress>"; "error <text>" a message to show; "fps <N>" the server runs N frames a second (sent only to
 *   clients that gave the connect word "fps"); "upd <N> [x]" the snapshots a second this client gets (also at the start of demos kpded2
 *   records above 10, with x 1); "snp" the server rounds this client's position to the nearest eighth (connect word "snp"). The client
 *   asks for an update rate with the client command "\x7Fp upd <N>".
 */
#ifndef CL_XDL_H
#define CL_XDL_H

#include "cl_inflate.h"

#define XDL_CHUNK			1366			// bytes of one chunk
#define XDL_PER_PACKET		3				// baseline chunk numbers in one "nextdl2"
#define XDL_MAX_PER_PACKET	30				// maximum chunk numbers packed into one "nextdl2" (fits in ~190 bytes UDP, <= kpded2 burst cap)
#define XDL_CPACKET_MAX		65536			// output of one svc_cpacket (the patch's buffer is 8 KB; this is generous)
#define XDL_MAX_STREAM		(1024 * 1024 * 1024)	// a transfer larger than this is refused (memory: the transfer is kept until it is written)
#define XDL_CONNECT_CAP		" cmp=1"		// appended to the connect string
#define XDL_CONNECT_FPS		" fps"			// connect word: this client follows "\x7Fp fps" / "upd" (an update rate other than 10)
#define XDL_CONNECT_SNP		" snp"			// connect word: this client's prediction rounds like the server once told "\x7Fp snp"
#define XDL_FPS_MIN			10				// update rates accepted from "fps" / "upd"
#define XDL_FPS_MAX			250

#define XDL_MORE			0
#define XDL_DONE			1
#define XDL_IGNORED			2				// a duplicate or a chunk of no use
#define XDL_ERROR			-1

/* receives the file's bytes, in order, from the resume point on; returns 0 on a write error */
typedef int (*xdl_sink_t) (void *ctx, const unsigned char *data, int len);

typedef struct
{
	int				active;
	int				id;
	int				compressed;
	int				file_size;		// the whole file
	int				offset;			// bytes already on disk (resume point)
	int				stream_len;		// bytes in the transfer
	int				nchunks;
	unsigned char	*data;			// the transfer, chunk by chunk
	char			*got;			// per chunk: received
	int				*reqtime;		// per chunk: when it was last asked for (0 = never)
	int				recvd;			// chunks received
	int				next;			// first chunk not received (everything before it was passed on)
	int				fed;			// transfer bytes passed on
	unsigned		out;			// file bytes given to the sink
	int				rtt;			// ms from request to arrival of the last chunk that had one, plus 50 (the patch's re-request time); 0 none
	inf_t			*inf;
} xdl_t;

/* starts a transfer from the first packet's header; returns 0, or XDL_ERROR with a message in err */
int XDL_Begin (xdl_t *x, int id, int blk, int size, int usize, char *err, int errsize);

/* one chunk arrived (idx 0 comes with the header); now in ms. Returns XDL_MORE, XDL_DONE (the whole file was given to the sink),
   XDL_IGNORED, or XDL_ERROR with a message in err */
int XDL_Chunk (xdl_t *x, int idx, const unsigned char *data, int len, int now, xdl_sink_t sink, void *ctx, char *err, int errsize);

void XDL_Free (xdl_t *x);

/* the share of the file on disk, 0..100 */
int XDL_Percent (const xdl_t *x);

/* "nextdl2 a b c" for n chunk numbers into out; returns the length (without the terminating zero) */
int XDL_FormatRequest (char *out, int outsize, const int *chunks, int n);

/* the "\x7Fp" server commands */
enum { XDL_P_NONE, XDL_P_DLR, XDL_P_CMP, XDL_P_ERROR, XDL_P_MODSTACK, XDL_P_RGT, XDL_P_FPS, XDL_P_UPD, XDL_P_SNP, XDL_P_OTHER,
	// KPX sideband (engine-filtered for legacy clients): "opts k=v;..." synced server options, "optsend" end of the option burst,
	// "itm" / "itmc" / "escale" / "bmwin" / "cradar" client visuals (cl_kpx_fx.c), "httpdl" native HTTP/HTTPS FastDL (cl_httpdl.c),
	// "kpxnet <hex_mask> [dict_id]" Wave 2 capability offer, "clk <ppm>" Wave 2 B4 gentle clock dilation
	XDL_P_OPTS, XDL_P_OPTSEND, XDL_P_KPXFX, XDL_P_HTTPDL, XDL_P_KPXNET, XDL_P_CLK };

typedef struct
{
	int		kind;
	int		a, b;					// dlr: rate cap in KB/s, flags; fps: N; upd: N, x (0 when missing)
	char	text[256];				// error: the message; other: the command word
	const char	*args;				// opts / kpxfx / httpdl: the rest of the line after the command word (points into the parsed string)
} xdl_pcmd_t;

/* recognises a "\x7Fp ..." command; XDL_P_NONE for any other stuffed text */
int XDL_ParsePatchCmd (const char *s, xdl_pcmd_t *p);

/* milliseconds between two snapshots at fps updates a second from a server running sv_fps frames a second (0: not known): the server's
   own time step when fps divides sv_fps, else 1000 / fps. 100 for 10; 0 when fps is out of range */
int XDL_UpdateMsec (int sv_fps, int fps);

#endif
