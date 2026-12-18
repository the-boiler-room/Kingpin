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
 * cl_master.h: the background fetch of the server list from the master server (see cl_master.c, cl_srvlist.h for the protocol).
 */
#ifndef CL_MASTER_H
#define CL_MASTER_H

/* starts a fetch from "host[:port]" in a background thread; returns 0 when one is already running */
int CL_MasterStart (const char *spec, const char *gamever);

/* 0: nothing finished (running or idle). 1: the reply is in *data / *len (valid until CL_MasterDone). -1: it failed, err says why (idle again). */
int CL_MasterResult (const char **data, int *len, char *err, int errsize);

/* the reply of a result of 1 has been used */
void CL_MasterDone (void);

/* the master the last fetch was started for ("host[:port]"): what a result is about, whatever cl_master says by then */
const char *CL_MasterSpec (void);

#endif
