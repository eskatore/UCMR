// linux_compat.h - force-included into the runtime's C++ sources on Linux only (gpu/CMakeLists.txt), the counterpart
// of gpu/shim/gow3_win_compat.h: the two Windows spellings that shared sources use and that have a plain meaning on
// Linux, so those sources stay as they are.
#pragma once
#ifndef _WIN32
#include <cerrno>
#include <cmath>   // u2mp/session.cpp uses std::lround and gets <cmath> only through libc++ headers
#include <cstdlib>

// x86-64 has one C calling convention; the Windows keyword marks it in function pointer types.
#define __cdecl

// _putenv_s(name, value): set (or replace) one environment variable of this process; an empty value removes it, as on
// Windows.
inline int _putenv_s(const char *name, const char *value) {
    const int failed = *value ? setenv(name, value, 1) : unsetenv(name);
    return failed == 0 ? 0 : errno;
}
#endif
#if defined(__APPLE__) && !defined(GOW3_HAVE_GETTID)
// macOS (force-included there as well): gettid, as gpu/shim/gow3_mac_compat.h gives the GPU library: the calling
// thread's Mach thread port, unique among the running threads
#define GOW3_HAVE_GETTID 1
#include <pthread.h>
static inline int gettid(void) { return (int)pthread_mach_thread_np(pthread_self()); }
#endif
#if defined(__APPLE__) && !defined(GOW3_HAVE_PIPE2)
// macOS: the Linux spellings shared POSIX sources use for descriptors no started program inherits and for sockets
// whose writes never raise SIGPIPE. pipe2 with O_CLOEXEC is pipe plus FD_CLOEXEC on both ends; a socket's
// SOCK_CLOEXEC has no macOS flag (the programs the runtime starts close every other descriptor themselves);
// MSG_NOSIGNAL is the process ignoring SIGPIPE (probe.cpp main), so such a write fails with EPIPE, as on Linux.
// The macOS 27 SDK declares a pipe2 of its own, available only from macOS 27 on; the runtime still runs on older
// systems, so it keeps this one under its own name and points pipe2 at it after <unistd.h>.
#define GOW3_HAVE_PIPE2 1
#include <fcntl.h>
#include <unistd.h>
#define pipe2 gow3_pipe2
static inline int gow3_pipe2(int fd[2], int flags) {
    if (pipe(fd) != 0) return -1;
    if (flags & O_CLOEXEC) {
        fcntl(fd[0], F_SETFD, FD_CLOEXEC);
        fcntl(fd[1], F_SETFD, FD_CLOEXEC);
    }
    if (flags & O_NONBLOCK) {
        fcntl(fd[0], F_SETFL, fcntl(fd[0], F_GETFL) | O_NONBLOCK);
        fcntl(fd[1], F_SETFL, fcntl(fd[1], F_GETFL) | O_NONBLOCK);
    }
    return 0;
}
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#endif
