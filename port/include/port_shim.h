/* port_shim.h: force-included first in every game file of the port build
 * (port/cmake/game.cmake). Host definitions for what the N64 build gets from
 * SN64 GCC itself. Never seen by the matching build. */
#ifndef PORT_SHIM_H
#define PORT_SHIM_H

#ifndef TARGET_PORT
#error "port_shim.h is for the port build only"
#endif

/* Asm labels (`extern void f(void) __asm__("Name")`) are taken verbatim by the
 * compiler, but Mach-O names C symbols with a leading underscore.
 * port/tools/hostify.py rewrites each label as T2_LABEL_PREFIX "Name". */
#define T2_STR_(x) #x
#define T2_STR(x) T2_STR_(x)
#define T2_LABEL_PREFIX T2_STR(__USER_LABEL_PREFIX__)

/* ── 32-bit vs 64-bit port targets (todo-25a: the ARM / Nintendo 3DS build) ────────────────────
 * TARGET_PORT says "this is a port build". It is NOT the same statement as "the host widened the
 * N64 struct layout", and several port layout fixes read as if it were: a pointer is 8 bytes on
 * the x86-64/arm64 hosts and 4 on the N64 — and on a 32-bit port target (arm-none-eabi) it is 4
 * again, so there the N64 offsets are already correct and the 64-bit fix must NOT apply. Sites
 * that encode a 64-bit layout switch on T2_HOST_PTR64 instead of TARGET_PORT.
 * Measured falsifier (todo-25a census, docs/decisions.md): CStaticObject is 0xA0 on x86-64 and
 * 0x90 — exactly the N64 size — on arm-none-eabi; its 64-bit host twins (DrawnProp, SpawnSource)
 * are 0xA0/0xA0 on the host and 0x8C/0x8C on ARM, i.e. wrong there until they take the N64 branch.
 * This header is force-included in every game TU (port/cmake/game.cmake), so the macro is visible
 * wherever the game structs are; include/structs/controller.h carries a tripwire for a TU that
 * sees TARGET_PORT without ever seeing this file. */
#if defined(TARGET_PORT) && defined(__SIZEOF_POINTER__) && (__SIZEOF_POINTER__ == 8)
#define T2_HOST_PTR64 1
#endif

/* The libultra/libc functions the port implements itself are called under t2_ names, so they
 * cannot clash with libultraship's or the host libc's (docs/port/LINK.md). */
#include "t2_rename.h"

#endif
