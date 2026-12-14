#pragma once

/* RazOS configuration for TinyCC.
 *
 * Upstream generates this file with ./configure; RazOS builds TCC through
 * SCons, so this is the hand-written equivalent. Sizes and paths describe
 * what exists on a RazOS image (see image/root/usr). */

#define TCC_VERSION "0.9.27"

/* Installed runtime (headers, libtcc1.a, crt files). Overridable with -B. */
#define CONFIG_TCCDIR "/usr/lib/tcc"

/* {B} is replaced by CONFIG_TCCDIR (or the -B option) at runtime. */
#define CONFIG_TCC_SYSINCLUDEPATHS "{B}/include:/usr/include"
#define CONFIG_TCC_LIBPATHS "{B}/lib:/usr/lib"
#define CONFIG_TCC_CRTPREFIX "{B}/lib"

/* RazOS has no dynamic loader: only static ELFs can be produced. */
#define CONFIG_TCC_ELFINTERP "-"

/* No dlopen-based loading: the TCC runtime is linked statically. */
#define CONFIG_TCC_STATIC 1

/* No gdb backtrace session and no bounds-checking runtime on RazOS. */
#define CONFIG_TCCBOOT 1
