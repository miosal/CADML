/* SPDX-License-Identifier: Apache-2.0
** Copyright 2026 miosal@cadml.org */

#ifndef CADML_METERED_LUA_H
#define CADML_METERED_LUA_H

#include <stdint.h>

#include "lua.h"

/* Count the work Lua does on this thread down from `*left`, until called
** with nulls. Below zero, library functions raise an error and the count
** hook of `L` runs at every instruction. */
void cadml_lua_meter (lua_State *L, int64_t *left);

#endif
