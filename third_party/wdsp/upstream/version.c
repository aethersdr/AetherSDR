/*  version.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2017, 2026 Warren Pratt, NR0V

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.

The author can be reached by email at

warren@pratt.one

*/

#include "comm.h"

static const char build_id[] = "release 2.2.0, 2026-12-10 13:51 UTC";

PORT
int GetWDSPVersion()
{
	const int version = 220;
	return version;
}

PORT
int GetWDSPBuildInfo (char* info, int size)
{
	char s[192];
	const int v = GetWDSPVersion ();
	int n = snprintf (s, sizeof (s), "WDSP %d.%d.%d (%s)", v / 100, (v / 10) % 10, v % 10, build_id);
	if (n < 0) n = 0;
	if (n > (int)sizeof (s) - 1) n = (int)sizeof (s) - 1;
	if (info != NULL && size > 0)
	{
		int m = n < size - 1 ? n : size - 1;
		memcpy (info, s, (size_t)m);
		info[m] = 0;
	}
	return n;
}
