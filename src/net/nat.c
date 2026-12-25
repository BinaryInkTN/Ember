#define _DEFAULT_SOURCE
#include "nat.h"

#ifdef _WIN32
#include "win32_compat.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#define ONION_PORT 17888

#ifndef TOR_STALL_MS
#define TOR_STALL_MS 90000
#define TOR_RETRY_MS 2000
#define TOR_SLOW_RETRY_MS 60000
#endif

static HANDLE tor_process;
static int tor_pid;
static int local_port, attempt, percent_seen;
static bool published, env_published;
static int64_t progress_at, retry_at;
static int socks_port;
static int tor_attempted;
static char tor_log[440];

typedef struct { int app_fd, port, socks; char host[80]; } Dial;

static int64_t mono_ms(void)
{
    return (int64_t)GetTickCount64();
}


static int read_all(int fd, int app_fd, unsigned char *buf, size_t n,
                    int64_t end)
{
    while (n) {
        int64_t left = end - mono_ms();
        if (left <= 0)
            return 0;
        int timeout = left > 1000 ? 1000 : (int)left;
        WSAPOLLFD p[2];
        p[0].fd = EMBER_SOCK(fd);
        p[0].events = POLLRDNORM;
        p[0].revents = 0;
        p[1].fd = EMBER_SOCK(app_fd);
        p[1].events = 0;
        p[1].revents = 0;
        int ready = WSAPoll(p, 2, timeout);
        if (ready == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAEINTR)
                continue;
            return 0;
        }
        if (ready == 0)
            continue;
        if (p[1].revents & (POLLHUP | POLLERR | POLLNVAL))
            return 0;
        if (!(p[0].revents & (POLLRDNORM | POLLIN)))
            continue;
        int got = recv(fd, (char *)buf,
                       (int)(n > 0x7fffffff ? 0x7fffffff : n), 0);
        if (got < 0) {
            if (errno == EINTR)
                continue;
            return 0;
        }
        if (got == 0)
            return 0;
        buf += got;
        n -= (size_t)got;
    }
    return 1;
}


static int socks_connect(const Dial *d)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)d->socks);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    unsigned char m[300] = {5, 1, 0};
    size_t len = strlen(d->host);
    int64_t end = mono_ms() + 150000;
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0 ||
        send(fd, (const char *)m, 3, 0) != 3 ||
        !read_all(fd, d->app_fd, m, 2, end) || m[0] != 5 || m[1] != 0)
        goto fail;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    memcpy(m, (unsigned char[]){5, 1, 0, 3, (unsigned char)len}, 5);
    memcpy(m + 5, d->host, len);
    m[5 + len] = (unsigned char)(d->port >> 8);
    m[6 + len] = (unsigned char)d->port;
    if (send(fd, (const char *)m, (int)(len + 7), 0) != (int)(len + 7) ||
        !read_all(fd, d->app_fd, m, 4, end)) {
        fprintf(stderr, "[tor] cannot reach %s (no SOCKS reply)\n", d->host);
        goto fail;
    }
    if (m[0] != 5 || m[1] != 0) {

        fprintf(stderr, "[tor] cannot reach %s (SOCKS reply %d)\n", d->host,
                m[1]);
        goto fail;
    }
    size_t discard_len = 0;
    if (m[3] == 1) {
        discard_len = 4 + 2;
    } else if (m[3] == 4) {
        discard_len = 16 + 2;
    } else if (m[3] == 3) {
        unsigned char name_len = 0;
        if (!read_all(fd, d->app_fd, &name_len, 1, end)) {
            fprintf(stderr, "[tor] cannot reach %s (short SOCKS reply)\n",
                    d->host);
            goto fail;
        }
        discard_len = (size_t)name_len + 2;
    } else {
        fprintf(stderr, "[tor] cannot reach %s (bad SOCKS address type %u)\n",
                d->host, (unsigned)m[3]);
        goto fail;
    }
    unsigned char discard[260];
    if (!read_all(fd, d->app_fd, discard, discard_len, end)) {
        fprintf(stderr, "[tor] cannot reach %s (short SOCKS reply)\n", d->host);
        goto fail;
    }
    return fd;
fail:
    if (fd >= 0)
        close(fd);
    return -1;
}

static void *tunnel(void *arg)
{
    Dial *d = arg;
    int remote = socks_connect(d);
    int fds[2] = {d->app_fd, remote};
    char buf[4096];
    while (remote >= 0) {
        WSAPOLLFD p[2];
        p[0].fd = EMBER_SOCK(d->app_fd);
        p[0].events = POLLRDNORM;
        p[0].revents = 0;
        p[1].fd = EMBER_SOCK(remote);
        p[1].events = POLLRDNORM;
        p[1].revents = 0;
        int ready = WSAPoll(p, 2, -1);
        if (ready == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAEINTR)
                continue;
            break;
        }
        if (ready == 0)
            continue;
        int i = p[0].revents ? 0 : 1;
        ssize_t n = recv(fds[i], buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = send(fds[!i], buf + off, (size_t)(n - off), 0);
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (w == 0)
                break;
            off += w;
        }
        if (off < n)
            break;
    }
    if (remote >= 0)
        close(remote);
    close(d->app_fd);
    free(d);
    return NULL;
}

static bool make_socketpair(int pair[2])
{
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0)
        return false;
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(listener);
        return false;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(listener, (struct sockaddr *)&addr, &alen) != 0 ||
        listen(listener, 1) != 0) {
        close(listener);
        return false;
    }
    int a = socket(AF_INET, SOCK_STREAM, 0);
    if (a < 0) {
        close(listener);
        return false;
    }
    if (connect(a, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(a);
        close(listener);
        return false;
    }
    int b = accept(listener, NULL, NULL);
    close(listener);
    if (b < 0) {
        close(a);
        return false;
    }
    pair[0] = a;
    pair[1] = b;
    return true;
}

int nat_dial(const char *host, int port)
{
    int pair[2];
    pthread_t thread;
    Dial *d = calloc(1, sizeof(*d));
    if (!d || !host || !socks_port || strlen(host) >= sizeof(d->host) ||
        !make_socketpair(pair)) {
        free(d);
        return -1;
    }
    snprintf(d->host, sizeof(d->host), "%s", host);
    d->port = port;
    d->socks = socks_port;
    d->app_fd = pair[1];
    if (pthread_create(&thread, NULL, tunnel, d)) {
        close(pair[0]);
        close(pair[1]);
        free(d);
        return -1;
    }
    pthread_detach(thread);
    return pair[0];
}

static void ensure_dir(const char *path)
{
    if (path && path[0])
        _mkdir(path);
}

static bool file_exists(const char *path)
{
    DWORD attr = GetFileAttributesA(path);
    return attr != INVALID_FILE_ATTRIBUTES &&
           !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void short_path(const char *in, char *out, size_t size)
{
    DWORD n = GetShortPathNameA(in, out, (DWORD)size);
    if (n == 0 || n >= size)
        snprintf(out, size, "%s", in);
}

static bool try_bundled_dir(const char *base, char *out, size_t size)
{
    static const char *const layouts[] = {"tor", "tor-bundle/tor",
                                          "tor-bundle-win/tor"};
    if (!base || !base[0])
        return false;
    for (size_t i = 0; i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
        snprintf(out, size, "%s/%s/tor.exe", base, layouts[i]);
        if (file_exists(out))
            return true;
    }
    return false;
}

static bool find_tor_windows(char *out, size_t size)
{
    const char *override = getenv("AROMA_TOR_BIN");
    if (override && override[0] && file_exists(override)) {
        snprintf(out, size, "%s", override);
        return true;
    }
    char dir[1024] = "";
    DWORD n = GetModuleFileNameA(NULL, dir, (DWORD)sizeof(dir));
    if (n > 0 && n < sizeof(dir)) {
        char *slash = strrchr(dir, '\\');
        char *slash2 = strrchr(dir, '/');
        if (slash2 > slash)
            slash = slash2;
        if (slash)
            *slash = '\0';
        if (try_bundled_dir(dir, out, size))
            return true;
    }
    if (try_bundled_dir(getenv("AROMA_RESOURCES_DIR"), out, size) ||
        try_bundled_dir(getenv("AROMA_APP_DIR"), out, size))
        return true;
    char cwd[1024];
    if (_getcwd(cwd, sizeof(cwd)) && try_bundled_dir(cwd, out, size))
        return true;
    char found[1024];
    if (SearchPathA(NULL, "tor.exe", NULL, (DWORD)sizeof(found), found, NULL) >
        0) {
        snprintf(out, size, "%s", found);
        return true;
    }
    out[0] = '\0';
    return false;
}


static int free_socks_port(int tcp_port)
{
    for (int i = 0; i < 50; ++i) {
        int port = 19000 + (tcp_port + i) % 1000;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            break;
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bool ok = bind(fd, (struct sockaddr *)&a, sizeof(a)) == 0;
        close(fd);
        if (ok)
            return port;
    }
    return 19000 + tcp_port % 1000;
}

static void tor_root(char *out, size_t size)
{
    const char *chat_dir = getenv("AROMA_CHAT_DATA_DIR");
    out[0] = '\0';
    if (chat_dir && chat_dir[0]) {
        ensure_dir(chat_dir);
        snprintf(out, size, "%s/tor-state", chat_dir);
        return;
    }
    const char *local = getenv("LOCALAPPDATA");
    if (local && local[0]) {
        char base[400];
        snprintf(base, sizeof(base), "%s/aroma_community_chat", local);
        ensure_dir(base);
        snprintf(out, size, "%s/tor-state", base);
    } else {
        char cwd[400];
        if (_getcwd(cwd, sizeof(cwd)))
            snprintf(out, size, "%s/tor-state", cwd);
    }
}


static void start_tor(void)
{
    int tcp_port = local_port;
    percent_seen = 0;
    published = false;
    retry_at = 0;
    progress_at = mono_ms();
    ++attempt;
    if (tor_process)
        return;

    char root_raw[400], root[400];
    tor_root(root_raw, sizeof(root_raw));
    if (!root_raw[0])
        return;
    ensure_dir(root_raw);
    short_path(root_raw, root, sizeof(root));

    char data[440], onion[440], name[480], service[64], socks[32], owner[32];
    snprintf(data, sizeof(data), "%s/data", root);
    snprintf(onion, sizeof(onion), "%s/onion", root);
    snprintf(name, sizeof(name), "%s/hostname", onion);
    ensure_dir(root);
    ensure_dir(data);
    ensure_dir(onion);

    char tor_path[1024] = "";
    if (!find_tor_windows(tor_path, sizeof(tor_path))) {
        fprintf(stderr, "[tor] tor.exe not found\n");
        return;
    }
    char tor_path_short[1024];
    short_path(tor_path, tor_path_short, sizeof(tor_path_short));

    snprintf(tor_log, sizeof(tor_log), "%s/tor.log", root);
    remove(tor_log);
    socks_port = free_socks_port(tcp_port);
    snprintf(socks, sizeof(socks), "127.0.0.1:%d", socks_port);
    snprintf(service, sizeof(service), "%d 127.0.0.1:%d", ONION_PORT, tcp_port);
    snprintf(owner, sizeof(owner), "%d", (int)GetCurrentProcessId());
    remove(name);


    char geo_args[2600] = "";
    char bindir[1024];
    snprintf(bindir, sizeof(bindir), "%s", tor_path_short);
    char *slash = strrchr(bindir, '\\');
    char *slash2 = strrchr(bindir, '/');
    if (slash2 > slash)
        slash = slash2;
    if (slash) {
        *slash = '\0';
        char geoip[1200], geoip6[1200];
        snprintf(geoip, sizeof(geoip), "%s/../data/geoip", bindir);
        snprintf(geoip6, sizeof(geoip6), "%s/../data/geoip6", bindir);
        if (file_exists(geoip))
            snprintf(geo_args + strlen(geo_args),
                     sizeof(geo_args) - strlen(geo_args),
                     " --GeoIPFile \"%s\"", geoip);
        if (file_exists(geoip6))
            snprintf(geo_args + strlen(geo_args),
                     sizeof(geo_args) - strlen(geo_args),
                     " --GeoIPv6File \"%s\"", geoip6);
    }

    char cmd[8192];
    snprintf(cmd, sizeof(cmd),
             "\"%s\" --DataDirectory \"%s\" --SocksPort %s "
             "--HiddenServiceDir \"%s\" --HiddenServicePort \"%s\" "
             "--__OwningControllerProcess %s%s --Log \"notice file %s\"",
             tor_path_short, data, socks, onion, service, owner, geo_args,
             tor_log);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    if (!CreateProcessA(tor_path_short, cmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, root, &si, &pi)) {
        fprintf(stderr, "[tor] could not start tor.exe (error %lu)\n",
                (unsigned long)GetLastError());
        tor_process = NULL;
        tor_pid = 0;
        return;
    }
    CloseHandle(pi.hThread);
    tor_process = pi.hProcess;
    tor_pid = (int)pi.dwProcessId;
}

void nat_open(int tcp_port)
{
    if (tor_attempted)
        return;
    tor_attempted = 1;
    local_port = tcp_port;
    attempt = 0;
    start_tor();
}

static void stop_tor(void)
{
    if (tor_process) {
        TerminateProcess(tor_process, 1);
        WaitForSingleObject(tor_process, 2000);
        CloseHandle(tor_process);
    }
    tor_process = NULL;
    tor_pid = 0;
}


static void read_address(void)
{
    char name[480], text[80] = "", port[8];
    const char *slash = strrchr(tor_log, '/');
    if (!slash)
        return;
    snprintf(name, sizeof(name), "%.*s/onion/hostname", (int)(slash - tor_log),
             tor_log);
    FILE *f = fopen(name, "r");
    if (!f)
        return;
    if (!fgets(text, sizeof(text), f))
        text[0] = '\0';
    fclose(f);
    text[strcspn(text, "\r\n")] = '\0';
    size_t text_len = strlen(text);
    while (text_len > 0 &&
           (text[text_len - 1] == ' ' || text[text_len - 1] == '\t'))
        text[--text_len] = '\0';
    char *start = text;
    while (*start == ' ' || *start == '\t')
        ++start;
    if (start != text) {
        memmove(text, start, strlen(start) + 1);
        text_len = strlen(text);
    }
    if (text_len <= 6 || strcmp(text + text_len - 6, ".onion") != 0)
        return;
    snprintf(port, sizeof(port), "%d", ONION_PORT);
    _putenv_s("AROMA_P2P_PUBLIC_HOST", text);
    _putenv_s("AROMA_P2P_PUBLIC_PORT", port);
    published = env_published = true;
    fprintf(stderr, "[tor] friend code address: %s\n", text);
}

static void read_progress(void)
{
    FILE *f = fopen(tor_log, "r");
    if (!f)
        return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        const char *p = strstr(line, "Bootstrapped ");
        if (p && atoi(p + 13) > percent_seen) {
            percent_seen = atoi(p + 13);
            progress_at = mono_ms();
        }
    }
    fclose(f);
}


static void poll_tor(void)
{
    int64_t now = mono_ms();
    if (tor_process && WaitForSingleObject(tor_process, 0) == WAIT_OBJECT_0) {
        fprintf(stderr, "[tor] stopped\n");
        CloseHandle(tor_process);
        tor_process = NULL;
        tor_pid = 0;
    }
    if (tor_process) {
        if (!published)
            read_address();
        read_progress();
        if (published && percent_seen >= 100)
            attempt = 1;
        else if (now - progress_at > TOR_STALL_MS) {
            fprintf(stderr, "[tor] stalled at %d%%\n", percent_seen);
            stop_tor();
        }
    }
    if (tor_process)
        return;
    if (!retry_at) {
        int shift = attempt > 1 ? attempt - 1 : 0;
        retry_at = now + (attempt >= NAT_MAX_ATTEMPTS
                              ? TOR_SLOW_RETRY_MS
                              : (int64_t)TOR_RETRY_MS << shift);
    } else if (now >= retry_at) {
        fprintf(stderr, "[tor] retrying (attempt %d)\n", attempt + 1);
        start_tor();
    }
}

int nat_attempt(void)
{
    return attempt;
}

bool nat_wait_address(int timeout_ms)
{
    int64_t end = mono_ms() + timeout_ms;
    while (tor_attempted && !published && mono_ms() < end) {
        poll_tor();
        Sleep(100);
    }
    return published;
}

NatState nat_status(int *percent)
{
    if (percent)
        *percent = 0;
    if (!tor_attempted)
        return NAT_OFF;
    poll_tor();
    if (percent)
        *percent = percent_seen;
    if (tor_pid > 0 && published && percent_seen >= 100)
        return NAT_READY;
    if (attempt > NAT_MAX_ATTEMPTS ||
        (attempt == NAT_MAX_ATTEMPTS && tor_pid <= 0))
        return NAT_FAILED;
    return NAT_CONNECTING;
}

void nat_close(void)
{
    stop_tor();
    tor_attempted = 0;
    published = false;
    socks_port = 0;
    percent_seen = 0;
    retry_at = 0;
}

void nat_forget(void)
{
    nat_close();
    if (env_published) {
        _putenv_s("AROMA_P2P_PUBLIC_HOST", "");
        _putenv_s("AROMA_P2P_PUBLIC_PORT", "");
        env_published = false;
    }
    static const char *const files[] = {"hostname", "hs_ed25519_public_key",
                                        "hs_ed25519_secret_key"};
    char root[400], path[480];
    tor_root(root, sizeof(root));
    for (size_t i = 0; root[0] && i < 3; ++i) {
        snprintf(path, sizeof(path), "%s/onion/%s", root, files[i]);
        remove(path);
    }
}
#else

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <dlfcn.h>
#include <limits.h>
#endif

#define ONION_PORT 17888

#ifndef TOR_STALL_MS
#define TOR_STALL_MS 90000
#define TOR_RETRY_MS 2000
#define TOR_SLOW_RETRY_MS 60000
#endif

static pid_t tor_pid;
static int local_port, attempt, percent_seen;
static bool published, env_published;
static int64_t progress_at, retry_at;
static int socks_port;
static int tor_attempted;
static char tor_log[440];

typedef struct { int app_fd, port, socks; char host[80]; } Dial;

extern char **environ;

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}


static int read_all(int fd, int app_fd, unsigned char *buf, size_t n,
                    int64_t end)
{
    while (n) {
        int64_t left = end - mono_ms();
        if (left <= 0)
            return 0;
        struct pollfd p[2] = {{fd, POLLIN, 0}, {app_fd, 0, 0}};
        int ready = poll(p, 2, (int)left);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready <= 0 || (p[1].revents & (POLLHUP | POLLERR | POLLNVAL)))
            return 0;
        ssize_t got = recv(fd, buf, n, 0);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            return 0;
        buf += got;
        n -= (size_t)got;
    }
    return 1;
}


static int socks_connect(const Dial *d)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)d->socks);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    unsigned char m[300] = {5, 1, 0};
    size_t len = strlen(d->host);
    int64_t end = mono_ms() + 150000;
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) ||
        send(fd, m, 3, MSG_NOSIGNAL) != 3 ||
        !read_all(fd, d->app_fd, m, 2, end) || m[1])
        goto fail;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &(int){1}, sizeof(int));
    memcpy(m, (unsigned char[]){5, 1, 0, 3, (unsigned char)len}, 5);
    memcpy(m + 5, d->host, len);
    m[5 + len] = (unsigned char)(d->port >> 8);
    m[6 + len] = (unsigned char)d->port;
    if (send(fd, m, len + 7, MSG_NOSIGNAL) != (ssize_t)(len + 7) ||
        (m[1] = 0, !read_all(fd, d->app_fd, m, 10, end)) || m[1]) {

        fprintf(stderr, "[tor] cannot reach %s (SOCKS reply %d)\n", d->host,
                m[1]);
        goto fail;
    }
    return fd;
fail:
    if (fd >= 0)
        close(fd);
    return -1;
}

static void *tunnel(void *arg)
{
    Dial *d = arg;
    int remote = socks_connect(d);
    struct pollfd p[2] = {{d->app_fd, POLLIN, 0}, {remote, POLLIN, 0}};
    char buf[4096];
    while (remote >= 0) {
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        int i = p[0].revents ? 0 : 1;
        ssize_t n = recv(p[i].fd, buf, sizeof(buf), 0), off = 0;
        if (n < 0 && errno == EINTR)
            continue;
        while (n > 0 && off < n) {
            ssize_t w = send(p[!i].fd, buf + off, (size_t)(n - off),
                             MSG_NOSIGNAL);
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0)
                break;
            off += w;
        }
        if (n <= 0 || off < n)
            break;
    }
    if (remote >= 0)
        close(remote);
    close(d->app_fd);
    free(d);
    return NULL;
}

int nat_dial(const char *host, int port)
{
    int pair[2];
    pthread_t thread;
    Dial *d = calloc(1, sizeof(*d));
    if (!d || !socks_port || strlen(host) >= sizeof(d->host) ||
        socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) {
        free(d);
        return -1;
    }
    snprintf(d->host, sizeof(d->host), "%s", host);
    d->port = port;
    d->socks = socks_port;
    d->app_fd = pair[1];
    if (pthread_create(&thread, NULL, tunnel, d)) {
        close(pair[0]);
        close(pair[1]);
        free(d);
        return -1;
    }
    pthread_detach(thread);
    return pair[0];
}

#ifdef __ANDROID__

static bool android_find_tor(char *out, size_t size)
{
    const char *override = getenv("AROMA_TOR_BIN");
    if (override && override[0] && access(override, X_OK) == 0) {
        int n = snprintf(out, size, "%s", override);
        return n > 0 && (size_t)n < size;
    }
    FILE *maps = fopen("/proc/self/maps", "r");
    if (maps) {
        char line[8192];
        while (fgets(line, sizeof(line), maps)) {
            char *path = strchr(line, '/');
            if (!path || !strstr(path, "libaroma_app.so"))
                continue;
            char *end = strpbrk(path, "\r\n");
            if (end)
                *end = '\0';
            char *slash = strrchr(path, '/');
            if (!slash)
                continue;
            *slash = '\0';
            int n = snprintf(out, size, "%s/libtor.so", path);
            if (n > 0 && (size_t)n < size && access(out, X_OK) == 0) {
                fclose(maps);
                return true;
            }
        }
        fclose(maps);
    }
    Dl_info info;
    if (dladdr((void *)&nat_open, &info) && info.dli_fname) {
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s", info.dli_fname);
        char *slash = strrchr(path, '/');
        if (slash) {
            *slash = '\0';
            int n = snprintf(out, size, "%s/libtor.so", path);
            if (n > 0 && (size_t)n < size && access(out, X_OK) == 0)
                return true;
        }
    }
    return false;
}
#endif

#ifndef __ANDROID__

typedef struct {
    char bundled[4200], libs[8400], system[4200];
} TorBinary;

static bool try_bundled(const char *root, TorBinary *t)
{
    static const char *const layouts[] = {"tor", "tor-bundle/tor"};
    for (size_t j = 0; root && root[0] && j < 2; ++j) {
        snprintf(t->bundled, sizeof(t->bundled), "%s/%s/tor", root,
                 layouts[j]);
        if (access(t->bundled, X_OK))
            continue;

        const char *old = getenv("LD_LIBRARY_PATH");
        snprintf(t->libs, sizeof(t->libs), "LD_LIBRARY_PATH=%s/%s%s%s", root,
                 layouts[j], old && old[0] ? ":" : "",
                 old && old[0] ? old : "");
        return true;
    }
    t->bundled[0] = '\0';
    return false;
}


static void find_tor(TorBinary *t)
{
    memset(t, 0, sizeof(*t));
    char dir[4096] = "", cwd[4096] = "";
    ssize_t n = readlink("/proc/self/exe", dir, sizeof(dir) - 1);
    if (n > 0) {
        dir[n] = '\0';
        char *slash = strrchr(dir, '/');
        if (slash)
            *slash = '\0';
    }
    if (!try_bundled(dir, t) &&
        !try_bundled(getenv("AROMA_RESOURCES_DIR"), t) &&
        !try_bundled(getenv("AROMA_APP_DIR"), t) &&
        getcwd(cwd, sizeof(cwd)))
        try_bundled(cwd, t);

    const char *path = getenv("PATH");
    if (!path || !path[0])
        path = "/usr/local/bin:/usr/bin:/bin";
    while (*path) {
        size_t len = strcspn(path, ":");
        if (len) {
            snprintf(t->system, sizeof(t->system), "%.*s/tor", (int)len, path);
            if (!access(t->system, X_OK))
                return;
        }
        path += len + (path[len] == ':');
    }
    t->system[0] = '\0';
}


static char **env_with(char *libs)
{
    size_t n = 0, out = 0;
    while (environ[n])
        ++n;
    char **env = calloc(n + 2, sizeof(*env));
    if (!env)
        return NULL;
    for (size_t i = 0; i < n; ++i)
        if (strncmp(environ[i], "LD_LIBRARY_PATH=", 16))
            env[out++] = environ[i];
    env[out] = libs;
    return env;
}
#endif


static int free_socks_port(int tcp_port)
{
    for (int i = 0; i < 50; ++i) {
        int port = 19000 + (tcp_port + i) % 1000;
        int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            break;
        struct sockaddr_in a = {0};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int));
        bool ok = !bind(fd, (struct sockaddr *)&a, sizeof(a));
        close(fd);
        if (ok)
            return port;
    }
    return 19000 + tcp_port % 1000;
}


static void seal_fds(long max)
{
    for (int fd = 3; fd < max; ++fd)
        fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static void tor_root(char *out, size_t size)
{
    const char *chat_dir = getenv("AROMA_CHAT_DATA_DIR");
    const char *home = getenv("HOME");
    out[0] = '\0';

    if (chat_dir && chat_dir[0]) {
        mkdir(chat_dir, 0700);
        snprintf(out, size, "%s/tor-state", chat_dir);
    } else if (home && home[0]) {
        snprintf(out, size, "%s/.aroma-tor", home);
    }
}


static void start_tor(void)
{
    int tcp_port = local_port;
    percent_seen = 0;
    published = false;
    retry_at = 0;
    progress_at = mono_ms();
    ++attempt;
    char root[400], data[440], onion[440], name[480], service[64], socks[32],
        owner[32];
    if (tor_pid)
        return;
    tor_root(root, sizeof(root));
    if (!root[0])
        return;
    snprintf(data, sizeof(data), "%s/data", root);
    snprintf(onion, sizeof(onion), "%s/onion", root);
    snprintf(name, sizeof(name), "%s/hostname", onion);
    mkdir(root, 0700);
#ifdef __ANDROID__
    mkdir(data, 0700);
    mkdir(onion, 0700);
    char tor_path[PATH_MAX];
    if (!android_find_tor(tor_path, sizeof(tor_path))) {
        fprintf(stderr, "[tor] bundled Android Tor library not found\n");
        return;
    }
#endif
    char log_rule[460];
    snprintf(tor_log, sizeof(tor_log), "%s/tor.log", root);
    snprintf(log_rule, sizeof(log_rule), "notice file %s", tor_log);
    unlink(tor_log);
    socks_port = free_socks_port(tcp_port);
    snprintf(socks, sizeof(socks), "127.0.0.1:%d", socks_port);
    snprintf(service, sizeof(service), "%d 127.0.0.1:%d", ONION_PORT, tcp_port);
    snprintf(owner, sizeof(owner), "%d", (int)getpid());
    unlink(name);
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0 || max_fd > 65536)
        max_fd = 65536;
#ifdef __ANDROID__
    char *argv[] = {"tor", "--ignore-missing-torrc",
                    "--DataDirectory", data, "--SocksPort", socks,
                    "--HiddenServiceDir", onion, "--HiddenServicePort",
                    service, "--__OwningControllerProcess", owner,
                    "--Log", "warn stderr", "--Log", log_rule, NULL};
#else
    char *argv[] = {"tor", "--DataDirectory", data, "--SocksPort", socks,
                    "--HiddenServiceDir", onion, "--HiddenServicePort",
                    service, "--__OwningControllerProcess", owner,
                    "--Log", "warn stderr", "--Log", log_rule, NULL};
    static TorBinary bin;
    find_tor(&bin);
    char **env = bin.bundled[0] ? env_with(bin.libs) : NULL;
#endif
    tor_pid = fork();
    if (tor_pid == 0) {
        seal_fds(max_fd);
#ifdef __ANDROID__
        execv(tor_path, argv);
#else
        if (env)
            execve(bin.bundled, argv, env);
        if (bin.system[0])
            execv(bin.system, argv);
#endif
        static const char msg[] = "[tor] could not start tor: is it installed?\n";
        if (write(STDERR_FILENO, msg, sizeof(msg) - 1) < 0) {
        }
        _exit(127);
    }
#ifndef __ANDROID__
    free(env);
#endif
    if (tor_pid < 0)
        tor_pid = 0;
}

void nat_open(int tcp_port)
{
    if (tor_attempted)
        return;
    tor_attempted = 1;
    local_port = tcp_port;
    attempt = 0;
    start_tor();
}

static void stop_tor(int sig)
{
    if (tor_pid > 0) {
        kill(tor_pid, sig);

        int64_t end = mono_ms() + 2000;
        for (;;) {
            pid_t done = waitpid(tor_pid, NULL, WNOHANG);
            if (done == tor_pid || (done < 0 && errno != EINTR))
                break;
            if (mono_ms() >= end) {
                kill(tor_pid, SIGKILL);
                while (waitpid(tor_pid, NULL, 0) < 0 && errno == EINTR) {
                }
                break;
            }
            usleep(10000);
        }
    }
    tor_pid = 0;
}


static void read_address(void)
{
    char name[480], text[80] = "", port[8];
    const char *slash = strrchr(tor_log, '/');
    if (!slash)
        return;
    snprintf(name, sizeof(name), "%.*s/onion/hostname", (int)(slash - tor_log),
             tor_log);
    FILE *f = fopen(name, "r");
    if (!f)
        return;
    if (!fgets(text, sizeof(text), f))
        text[0] = '\0';
    fclose(f);
    text[strcspn(text, "\r\n")] = '\0';
    size_t text_len = strlen(text);
    while (text_len > 0 &&
           (text[text_len - 1] == ' ' || text[text_len - 1] == '\t'))
        text[--text_len] = '\0';
    char *start = text;
    while (*start == ' ' || *start == '\t')
        ++start;
    if (start != text) {
        memmove(text, start, strlen(start) + 1);
        text_len = strlen(text);
    }
    if (text_len <= 6 || strcmp(text + text_len - 6, ".onion") != 0)
        return;
    snprintf(port, sizeof(port), "%d", ONION_PORT);
    setenv("AROMA_P2P_PUBLIC_HOST", text, 1);
    setenv("AROMA_P2P_PUBLIC_PORT", port, 1);
    published = env_published = true;
    fprintf(stderr, "[tor] friend code address: %s\n", text);
}

static void read_progress(void)
{
    FILE *f = fopen(tor_log, "r");
    if (!f)
        return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        const char *p = strstr(line, "Bootstrapped ");
        if (p && atoi(p + 13) > percent_seen) {
            percent_seen = atoi(p + 13);
            progress_at = mono_ms();
        }
    }
    fclose(f);
}


static void poll_tor(void)
{
    int64_t now = mono_ms();
    pid_t done = tor_pid > 0 ? waitpid(tor_pid, NULL, WNOHANG) : 0;
    if (tor_pid > 0 && (done == tor_pid || (done < 0 && errno == ECHILD))) {
        fprintf(stderr, "[tor] stopped\n");
        tor_pid = 0;
    }
    if (tor_pid > 0) {
        if (!published)
            read_address();
        read_progress();
        if (published && percent_seen >= 100)
            attempt = 1;
        else if (now - progress_at > TOR_STALL_MS) {
            fprintf(stderr, "[tor] stalled at %d%%\n", percent_seen);
            stop_tor(SIGKILL);
        }
    }
    if (tor_pid > 0)
        return;
    if (!retry_at) {
        int shift = attempt > 1 ? attempt - 1 : 0;
        retry_at = now + (attempt >= NAT_MAX_ATTEMPTS
                              ? TOR_SLOW_RETRY_MS
                              : (int64_t)TOR_RETRY_MS << shift);
    } else if (now >= retry_at) {
        fprintf(stderr, "[tor] retrying (attempt %d)\n", attempt + 1);
        start_tor();
    }
}

int nat_attempt(void)
{
    return attempt;
}

bool nat_wait_address(int timeout_ms)
{
    int64_t end = mono_ms() + timeout_ms;
    while (tor_attempted && !published && mono_ms() < end) {
        poll_tor();
        usleep(100000);
    }
    return published;
}

NatState nat_status(int *percent)
{
    if (percent)
        *percent = 0;
    if (!tor_attempted)
        return NAT_OFF;
    poll_tor();
    if (percent)
        *percent = percent_seen;
    if (tor_pid > 0 && published && percent_seen >= 100)
        return NAT_READY;
    if (attempt > NAT_MAX_ATTEMPTS ||
        (attempt == NAT_MAX_ATTEMPTS && tor_pid <= 0))
        return NAT_FAILED;
    return NAT_CONNECTING;
}

void nat_close(void)
{
    stop_tor(SIGTERM);
    tor_attempted = 0;
    published = false;
    socks_port = 0;
    percent_seen = 0;
    retry_at = 0;
}

void nat_forget(void)
{
    nat_close();
    if (env_published) {
        unsetenv("AROMA_P2P_PUBLIC_HOST");
        unsetenv("AROMA_P2P_PUBLIC_PORT");
        env_published = false;
    }
    static const char *const files[] = {"hostname", "hs_ed25519_public_key",
                                        "hs_ed25519_secret_key"};
    char root[400], path[480];
    tor_root(root, sizeof(root));
    for (size_t i = 0; root[0] && i < 3; ++i) {
        snprintf(path, sizeof(path), "%s/onion/%s", root, files[i]);
        unlink(path);
    }
}

#endif
