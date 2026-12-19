#pragma once

extern int errno;

#define EPERM   1
#define ENOENT  2
#define ESRCH   3
#define EINTR   4
#define EIO     5
#define EBADF   9
#define EAGAIN  11
#define ENOMEM  12
#define EACCES  13
#define EFAULT  14
#define EISDIR  21
#define EINVAL  22
#define ENOSPC  28
#define EPIPE   32
#define ERANGE  34
#define ENOSYS  38

const char* strerror(int err);
void perror(const char* s);
