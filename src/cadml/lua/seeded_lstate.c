/* SPDX-License-Identifier: Apache-2.0
** Copyright 2026 miosal@cadml.org
**
** Lua's state with a fixed seed for its string hashes. With a random one the
** order in which `pairs` visits a table, and so a compiled file, differs
** from run to run. */

#define luai_makeseed(L) 0x43414d4cu
#include "lstate.c"
