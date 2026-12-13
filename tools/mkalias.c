/*
mkalias: give the linker a second name for a symbol, at the same address, without a second definition in the source.

    mkalias write OBJ ALIAS TARGET [MAP]     write OBJ, a COFF object defining ALIAS as an absolute symbol at the address that the
                                             linker map MAP gives TARGET (0 if MAP is missing or has no TARGET: a placeholder)
    mkalias check OBJ TARGET MAP             exit 1 unless the alias in OBJ is TARGET's address in MAP (the linker's map does not
                                             list absolute symbols, so the object's value is compared with the final map)

ref_gl.dll needs this once: retail names its sfx_sprite_type_images array twice (R_SFX_Sprites_Init's two "sprites/ripple.tga"
case bodies use different names, so VC6 does not cross-jump them). The Makefile links once with the placeholder, reads
TARGET's address from the map, writes the real alias object, links again and checks that the final map agrees. An absolute symbol
does not take part in the layout, so the address is the same in both links. Symbol names are the decorated ones (_name).
Standard C only; the object is 20 + 18 + 4 + strlen(ALIAS) + 1 bytes.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long rd32 (unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned long)p[3] << 24); }
static void wr16 (unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void wr32 (unsigned char *p, unsigned long v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }

/* Looks NAME up in the "Publics by Value" part of a linker map: "0003:00033940       _name      10062940 ...".
   Returns 1 and the Rva+Base column in *va. *seg is the section number of the line (0 = absolute). */
static int lookup (const char *map, const char *name, unsigned long *va, unsigned long *seg)
{
	FILE		*f;
	char		line[1024], sym[512];
	unsigned long	s, off, v;
	int			found = 0;

	f = fopen (map, "r");
	if (!f)
		return 0;
	while (fgets (line, sizeof line, f))
	{
		if (sscanf (line, " %lx:%lx %511s %lx", &s, &off, sym, &v) == 4 && !strcmp (sym, name))
		{
			*va = v;
			*seg = s;
			found = 1;
			break;
		}
	}
	fclose (f);
	return found;
}

int main (int argc, char **argv)
{
	unsigned long	va = 0, seg = 0, ava = 0;

	if (argc >= 5 && !strcmp (argv[1], "write"))
	{
		FILE			*f;
		unsigned char	buf[20 + 18 + 4 + 256];
		size_t			n = strlen (argv[3]), len;

		if (n < 9 || n > 200)	/* long form (strtab) only: that is what the 8 byte name field cannot hold */
		{
			fprintf (stderr, "mkalias: symbol name %s must be 9..200 characters\n", argv[3]);
			return 2;
		}
		if (argc >= 6 && lookup (argv[5], argv[4], &va, &seg))
			printf ("mkalias: %s = %s = 0x%08lX\n", argv[3], argv[4], va);
		else
			printf ("mkalias: %s = 0x00000000 (placeholder)\n", argv[3]);

		memset (buf, 0, sizeof buf);
		wr16 (buf + 0, 0x14c);			/* Machine: i386 */
		wr32 (buf + 8, 20);				/* PointerToSymbolTable */
		wr32 (buf + 12, 1);				/* NumberOfSymbols */
		/* symbol: Name = {0, strtab offset 4}, Value, SectionNumber -1 (absolute), Type 0, StorageClass 2 (external) */
		wr32 (buf + 20 + 4, 4);
		wr32 (buf + 20 + 8, va);
		wr16 (buf + 20 + 12, 0xFFFF);
		buf[20 + 16] = 2;
		wr32 (buf + 38, 4 + n + 1);		/* string table size */
		memcpy (buf + 42, argv[3], n + 1);
		len = 42 + n + 1;

		f = fopen (argv[2], "wb");
		if (!f || fwrite (buf, 1, len, f) != len)
		{
			fprintf (stderr, "mkalias: cannot write %s\n", argv[2]);
			return 1;
		}
		fclose (f);
		return 0;
	}
	if (argc == 5 && !strcmp (argv[1], "check"))
	{
		FILE			*f;
		unsigned char	buf[64];

		f = fopen (argv[2], "rb");
		if (!f || fread (buf, 1, 32, f) != 32 || rd32 (buf + 12) != 1)
		{
			fprintf (stderr, "mkalias: %s is not an alias object\n", argv[2]);
			return 1;
		}
		fclose (f);
		ava = rd32 (buf + 20 + 8);
		if (!lookup (argv[4], argv[3], &va, &seg))
		{
			fprintf (stderr, "mkalias: %s is not in %s\n", argv[3], argv[4]);
			return 1;
		}
		if (ava != va)
		{
			fprintf (stderr, "mkalias: FAIL: the alias in %s is 0x%08lX, but %s is now at 0x%08lX\n", argv[2], ava, argv[3], va);
			return 1;
		}
		printf ("mkalias: alias == %s == 0x%08lX\n", argv[3], va);
		return 0;
	}
	fprintf (stderr, "usage: mkalias write OBJ ALIAS TARGET [MAP] | mkalias check OBJ TARGET MAP\n");
	return 2;
}
