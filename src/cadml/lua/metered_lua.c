/* SPDX-License-Identifier: Apache-2.0
** Copyright 2026 miosal@cadml.org
**
** Lua's own sources, unchanged, compiled so that they count what they do.
**
** The count hook sees VM instructions only. One instruction or library call
** can loop for as long as the script likes: over a pattern, a list, the
** arguments of a function. So `for` and `while` are macros here that count
** every turn, and the C library calls that read a whole text count its
** length. The VM's own loop (lvm.c) is left to the hook, and the garbage
** collector (lgc.c) works in proportion to the memory a script asks for,
** which has its own limit. Weak tables are the exception, so all are strong.
*/

#define LUA_CORE
#define LUA_LIB

#include "lprefix.h"

#include <ctype.h>
#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"

#include "metered_lua.h"

#if defined(_MSC_VER)
#define PER_THREAD __declspec(thread)
#else
#define PER_THREAD _Thread_local
#endif

static PER_THREAD lua_State *running;
static PER_THREAD int64_t *budget;      /* null: nothing is counted */

void cadml_lua_meter (lua_State *L, int64_t *left) {
  running = L;
  budget = left;
}

/* Inside the VM no error may be raised, so ask, once, for the hook to run
** at every instruction. (`lua_sethook` has a loop that comes back here.) */
static void work (size_t steps) {
  if (budget && *budget >= 0 && (*budget -= (int64_t)steps) < 0)
    lua_sethook(running, lua_gethook(running), LUA_MASKCOUNT, 1);
}

/* In library functions, which may raise. */
static void library_work (size_t steps) {
  if (budget && (*budget -= (int64_t)steps) < 0)
    luaL_error(running, "scripts ran too long");
}

/* Reading a text costs one step for every 16 bytes read. */
#define TEXT(bytes)     ((bytes) / 16 + 1)

static size_t counted_strlen (const char *s) {
  size_t size = strlen(s);
  work(TEXT(size));
  return size;
}

static void *counted_memchr (const void *s, int c, size_t size) {
  const char *found = (const char *)memchr(s, c, size);
  work(TEXT(found ? (size_t)(found - (const char *)s) : size));
  return (void *)found;
}

#define strlen(s)       counted_strlen(s)
#define memchr(s,c,n)   counted_memchr(s, c, n)
#define memcmp(a,b,n)   (work(TEXT(n)), memcmp(a, b, n))
#define strcoll(a,b)    ((void)strlen(a), strcoll(a, b))
#define strtod(s,end)   (work(strlen(s)), strtod(s, end))
#define strspn(s,set)   ((void)strlen(s), strspn(s, set))

#include "lvm.c"

#define strchr(s,c)     ((void)(s), (char *)0)      /* looks for `__mode` */
#include "lgc.c"
#undef strchr

#define while(...)      while (work(1), (__VA_ARGS__))
#define for(...)        for (__VA_ARGS__) if (work(1), 0) {} else

#include "lobject.c"
#include "ltm.c"
#include "lstring.c"
#include "ltable.c"
#include "ldo.c"
#include "lapi.c"
#include "lfunc.c"
#include "ldebug.c"
#include "lcode.c"

/* No hook runs while a script is parsed; each token is a place to stop. */
#define luaX_next(ls)   (library_work(1), luaX_next(ls))
#include "lparser.c"
#undef luaX_next

#undef while
#undef for
#define while(...)      while (library_work(1), (__VA_ARGS__))
#define for(...)        for (__VA_ARGS__) if (library_work(1), 0) {} else

#include "lbaselib.c"
#include "ltablib.c"

/* match() moves through a pattern with `goto`, past a `switch`. */
#define switch(x)       switch (library_work(1), (x))

#include "lstrlib.c"
