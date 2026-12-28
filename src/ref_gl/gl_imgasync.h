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
// gl_imgasync.h: an image that is loaded on the persistent loader thread (r_async).
// The queue and persistent worker live in gl_imgasync.c; the decode/upload helpers live in gl_image.c.

#ifndef GL_IMGASYNC_H
#define GL_IMGASYNC_H

// a file path of a job: a requested name, or a replacement of it (hires/ + name)
#define	GLJ_PATH	(MAX_QPATH + 16)
// the files that can stand in for X.tga: X.png, X.jpg, hires/X.tga, hires/X.png, hires/X.jpg
#define	GLJ_OVERLAYS	5
// the files a job may read: those and the original
#define	GLJ_FILES	(GLJ_OVERLAYS + 1)
// the console lines a load can print: one for each file tried, two for the one taken
#define	GLJ_LOGS	8
#define GLJ_LOGLEN	256

// a file the main thread read for a job (data: ri.FS_LoadFile's buffer, which the main thread frees in GL_ImageJobFree;
// NULL and len -1: the file is not there)
typedef struct
{
	char	path[GLJ_PATH];
	byte	*data;
	int		len;
	int		rank;		// ri.FS_FileGamedir of the path (valid when len > 0)
} gl_jobfile_t;

typedef enum
{
	GLR_NONE,			// nothing loaded
	GLR_TGA,			// the original TGA
	GLR_PCX,			// the original PCX: 8-bit pixels and their palette
	GLR_DECODED,		// a PNG or JPEG: a replacement beside the original, or the file asked for
	GLR_HIRES_TGA,		// hires/X.tga
	GLR_HIRES_DECODED	// hires/X.png or hires/X.jpg
} glr_kind_t;

// what the load of an image found (pixels and palette are malloc'ed)
typedef struct
{
	glr_kind_t	kind;
	byte		*pixels, *palette;
	int			w, h;				// the decoded size
	int			logw, logh;			// the size the image reports (image_t width and height)
} gl_imgres_t;

typedef struct
{
	int		level;
	char	text[GLJ_LOGLEN];
} gl_joblog_t;

// one image's load, from the request on the main thread to the upload on the main thread. The loader thread reads the
// files the main thread put here and writes res, failed and the log lines; it calls nothing of the engine's
typedef struct gl_imgjob_s
{
	image_t			*image;			// the placeholder the request returned
	char			name[MAX_QPATH];
	int				developer, hires;	// the cvars developer and r_hires, as the main thread read them
	int				width, height;	// the size the image reports: the original's, whichever file replaces it
	int				spec_alpha;		// the image was asked for with the upload rule of a world texture (GL_FindWorldImage)
	int				nfiles;
	gl_jobfile_t	files[GLJ_FILES];

	int				failed;			// the thread could not load it (a bad or short file): the main thread loads the image itself
	gl_imgres_t		res;
	int				nlogs;
	gl_joblog_t		logs[GLJ_LOGS];	// what the load printed, for the main thread to print
} gl_imgjob_t;

// every function here is called on the main thread, except GL_ImageJobRun, which runs on the loader thread

// gl_imgasync.c
void		GL_ImageAsyncInit (void);				// GL_InitImages: starts the persistent loader thread
void		GL_ImageAsyncShutdown (void);			// GL_ShutdownImages: drains, stops, and joins the loader thread
qboolean	GL_ImageAsyncWanted (void);
gl_imgjob_t	*GL_ImageAsyncSlot (void);
void		GL_ImageAsyncSubmit (void);
void		GL_ImageAsyncFlush (qboolean upload);	// waits for the loader thread to finish queued jobs; uploads or drops them

// gl_image.c
void		GL_ImageJobRun (gl_imgjob_t *job);		// on the loader thread
void		GL_ImageJobDone (gl_imgjob_t *job);
void		GL_ImageJobDiscard (gl_imgjob_t *job);
void		GL_ImageJobFree (gl_imgjob_t *job);

#endif
