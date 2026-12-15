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

// gl_crash.h -- problem reports: the build identity, a session record that survives a crash or a silent exit, the crash
// handler and the r_bugreport / r_crashtest commands (gl_crash.c)

#ifndef GL_CRASH_H
#define GL_CRASH_H

// "kp-refgl 1.1.2 (abcdef123456, MSVC 194435207, pdb <32 hex digits>/<age>)": the build line of the start-up text and of
// every report ("+" after the commit: built with uncommitted changes)
const char	*CR_BuildString (void);

// after the import table is filled in: wraps the console print, error, cvar and command imports to keep a record
void	CR_HookImports (void);
// after the export table is filled in: wraps the entry points that mark the current stage
void	CR_WrapExports (refexport_t *re);

// R_Init (first) and R_Shutdown (last): the session record, the crash handler and the report commands
void	CR_Start (void);
void	CR_Stop (void);

// what the renderer is doing, for the record
void	CR_SetGLStrings (const char *vendor, const char *renderer, const char *version);
void	CR_Asset (const char *name);

#endif	// GL_CRASH_H
