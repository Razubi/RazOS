#pragma once

/* Minimal <sys/types.h> for RazOS. The base types come from <unistd.h>
 * (ssize_t) and the fixed-width headers; this adds the traditional POSIX
 * names that ported code expects. It mirrors the style of <sys/stat.h>:
 * present so POSIX-style includes resolve. */

#include <unistd.h>
#include <stddef.h>
#include <stdint.h>

typedef int          pid_t;
typedef long         off_t;
typedef unsigned int mode_t;
typedef unsigned int uid_t;
typedef unsigned int gid_t;
typedef unsigned int dev_t;
typedef unsigned long ino_t;
typedef int          nlink_t;
