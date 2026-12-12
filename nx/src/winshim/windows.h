/* <windows.h> for upstream's game files that are built here as they are
 * (src/h2_interp.c): the toolkit's Win32 layer, and structured exception
 * handling as plain blocks -- a read the guard was for is checked before it
 * is made (see nx_interp.c). */
#ifndef H2NX_WINSHIM_WINDOWS_H
#define H2NX_WINSHIM_WINDOWS_H
#include "platform/win32_compat.h"
#ifndef _WIN32
#define __try if (1)
#define __except(filter) else
#ifndef PAGE_GUARD
#define PAGE_GUARD 0x100
#endif
#endif
#endif
