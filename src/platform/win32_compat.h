#ifndef EMBER_WIN32_COMPAT_H
#define EMBER_WIN32_COMPAT_H


#ifndef _WIN32
#error "win32_compat.h is for Windows builds only"
#endif

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <io.h>
#include <direct.h>
#include <process.h>
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#ifndef SHUT_RD
#define SHUT_RD SD_RECEIVE
#endif
#ifndef SHUT_WR
#define SHUT_WR SD_SEND
#endif
#ifndef SHUT_RDWR
#define SHUT_RDWR SD_BOTH
#endif
#ifndef poll
#define poll WSAPoll
#endif

#define EMBER_SOCK(fd) ((SOCKET)(uintptr_t)(uint32_t)(fd))

static inline int ember_wsa_errno(int code)
{
    switch (code) {
    case WSAEWOULDBLOCK: return EWOULDBLOCK;
    case WSAEINPROGRESS: return EINPROGRESS;
    case WSAEINTR: return EINTR;
    case WSAECONNRESET: return ECONNRESET;
    case WSAECONNREFUSED: return ECONNREFUSED;
    case WSAETIMEDOUT: return ETIMEDOUT;
    case WSAEADDRINUSE: return EADDRINUSE;
    case WSAEINVAL: return EINVAL;
    case WSAENOTSOCK: return EBADF;
    case WSAENETUNREACH: return ENETUNREACH;
    case WSAEHOSTUNREACH: return EHOSTUNREACH;
#ifdef EALREADY
    case WSAEALREADY: return EALREADY;
#endif
#ifdef EADDRNOTAVAIL
    case WSAEADDRNOTAVAIL: return EADDRNOTAVAIL;
#endif
#ifdef EMSGSIZE
    case WSAEMSGSIZE: return EMSGSIZE;
#endif
    default: return EIO;
    }
}

static inline bool ember_random_bytes(void *buf, size_t len)
{
    if (!buf || len == 0)
        return true;
    return BCryptGenRandom(NULL, (PUCHAR)buf, (ULONG)len,
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

static inline int ember_socket(int domain, int type, int protocol)
{
    SOCKET s = socket(domain, type, protocol);
    if (s == INVALID_SOCKET) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return (int)(uintptr_t)s;
}

static inline int ember_bind(int fd, const struct sockaddr *addr, socklen_t len)
{
    if (bind(EMBER_SOCK(fd), addr, len) == SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return 0;
}

static inline int ember_listen(int fd, int backlog)
{
    if (listen(EMBER_SOCK(fd), backlog) == SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return 0;
}

static inline int ember_connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    if (connect(EMBER_SOCK(fd), addr, len) == SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return 0;
}

static inline int ember_accept(int fd, struct sockaddr *addr, socklen_t *len)
{
    SOCKET s = accept(EMBER_SOCK(fd), addr, len);
    if (s == INVALID_SOCKET) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return (int)(uintptr_t)s;
}

static inline int ember_getsockname(int fd, struct sockaddr *addr, socklen_t *len)
{
    if (getsockname(EMBER_SOCK(fd), addr, len) == SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return 0;
}

static inline int ember_getsockopt(int fd, int level, int optname,
                                   void *optval, socklen_t *optlen)
{
    int len = optlen ? (int)*optlen : 0;
    if (getsockopt(EMBER_SOCK(fd), level, optname, (char *)optval, &len) ==
        SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    if (optlen)
        *optlen = len;
    return 0;
}

static inline int ember_setsockopt(int fd, int level, int optname,
                                   const void *optval, socklen_t optlen)
{
    if (setsockopt(EMBER_SOCK(fd), level, optname, (const char *)optval,
                   (int)optlen) == SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return 0;
}

static inline int ember_send(int fd, const void *buf, size_t len, int flags)
{
    int rc = send(EMBER_SOCK(fd), (const char *)buf, (int)len, flags);
    if (rc == SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return rc;
}

static inline int ember_recv(int fd, void *buf, size_t len, int flags)
{
    int rc = recv(EMBER_SOCK(fd), (char *)buf, (int)len, flags);
    if (rc == SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return rc;
}

static inline int ember_sendto(int fd, const void *buf, size_t len, int flags,
                               const struct sockaddr *to, socklen_t tolen)
{
    int rc = sendto(EMBER_SOCK(fd), (const char *)buf, (int)len, flags, to, tolen);
    if (rc == SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return rc;
}

static inline int ember_recvfrom(int fd, void *buf, size_t len, int flags,
                                 struct sockaddr *from, socklen_t *fromlen)
{
    int rc = recvfrom(EMBER_SOCK(fd), (char *)buf, (int)len, flags, from, fromlen);
    if (rc == SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return rc;
}

static inline int ember_select(int nfds, fd_set *readfds, fd_set *writefds,
                               fd_set *exceptfds, struct timeval *timeout)
{
    int rc = select(nfds, readfds, writefds, exceptfds, timeout);
    if (rc == SOCKET_ERROR)
        errno = ember_wsa_errno(WSAGetLastError());
    return rc;
}

static inline int ember_shutdown(int fd, int how)
{
    if (shutdown(EMBER_SOCK(fd), how) == SOCKET_ERROR) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return 0;
}

static inline int ember_closesocket(int fd)
{
    return closesocket(EMBER_SOCK(fd));
}

static inline int ember_mkdir(const char *path)
{
    if (_mkdir(path) != 0 && errno != EEXIST)
        return -1;
    return 0;
}


static inline bool ember_replace_file(const char *src, const char *dst)
{
    return MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING) != 0;
}

static inline int ember_set_nonblocking(int fd)
{
    u_long mode = 1;
    if (ioctlsocket(EMBER_SOCK(fd), FIONBIO, &mode) != 0) {
        errno = ember_wsa_errno(WSAGetLastError());
        return -1;
    }
    return 0;
}


#define socket ember_socket
#define bind ember_bind
#define listen ember_listen
#define connect ember_connect
#define accept ember_accept
#define getsockname ember_getsockname
#define getsockopt ember_getsockopt
#define setsockopt ember_setsockopt
#define send ember_send
#define recv ember_recv
#define sendto ember_sendto
#define recvfrom ember_recvfrom
#define select ember_select
#define shutdown ember_shutdown
#define close ember_closesocket

#endif
