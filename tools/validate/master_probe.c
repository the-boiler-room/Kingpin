/*
 * master_probe.c: asks the master server for the list with the engine's own code (cl_master.c + cl_srvlist.c) and prints it. Needs the network (one TCP
 * connection to the master); not part of the automatic tests. build-opt.cmd masterprobe, then build-opt\masterprobe\master_probe.exe [host[:port]]
 */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include "../../src/engine/client/cl_master.h"
#include "../../src/engine/client/cl_srvlist.h"

int main (int argc, char **argv)
{
	WSADATA		wsa;
	const char	*data;
	char		err[200];
	int			len, r, i, n, total, final, waited = 0;
	static srvl_entry_t	e[256];

	WSAStartup (MAKEWORD (1, 1), &wsa);
	CL_MasterStart (argc > 1 ? argv[1] : "master.kingpin.info", "1.22");
	while (!(r = CL_MasterResult (&data, &len, err, sizeof(err))) && waited < 20000)
	{
		Sleep (50);
		waited += 50;
	}
	if (r <= 0)
	{
		printf ("failed after %i ms: %s\n", waited, r < 0 ? err : "no result");
		return 1;
	}
	n = SRVL_MasterParseList (data, len, e, 256, &total, &final, NULL, NULL);
	printf ("%i bytes in %i ms; %i servers (%i stored), final=%i\n", len, waited, total, n, final);
	for (i = 0; i < n; i++)
		printf ("  %s\n", e[i].text);
	return final && n > 0 ? 0 : 2;
}
