/* Log to Dolphin's OSREPORT channel and buffer for a file on SD. */
#include <gccore.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "log.h"

#define LOG_CAP (2 * 1024 * 1024)
static char log_buf[LOG_CAP];
static size_t log_len;

void log_printf(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
    SYS_Report("%s", line);
    {
        extern void netlog_put(const char *s, int n);
        netlog_put(line, n);
    }
    {
        u32 level = IRQ_Disable(); /* called from every game thread */
        if (log_len + n < LOG_CAP) {
            memcpy(log_buf + log_len, line, n);
            log_len += n;
        }
        IRQ_Restore(level);
    }
}

static mutex_t log_mtx = LWP_MUTEX_NULL;
static int log_frozen;

/* final flush done: later flushes (watchdog) must not truncate the file */
void log_freeze(void)
{
    if (log_mtx == LWP_MUTEX_NULL) LWP_MutexInit(&log_mtx, false);
    LWP_MutexLock(log_mtx);
    log_frozen = 1;
    LWP_MutexUnlock(log_mtx);
}

int log_flush(const char *path)
{
    FILE *f;
    int r = -1;
    if (log_mtx == LWP_MUTEX_NULL) LWP_MutexInit(&log_mtx, false);
    LWP_MutexLock(log_mtx);
    if (log_frozen) { LWP_MutexUnlock(log_mtx); return 0; }
    f = fopen(path, "wb");
    if (f) {
        fwrite(log_buf, 1, log_len, f);
        fclose(f);
        r = 0;
    }
    LWP_MutexUnlock(log_mtx);
    return r;
}

/* Debug: log a line and write the log to SD immediately (slow). */
void wii_trace(const char *s)
{
    log_printf("TRACE %s\n", s);
    { extern const char *app_path(const char *); log_flush(app_path("halfluck.log")); }
}

/* ------------------------------------------------------------------ netlog
 * Optional live log over the network: if <appdir>/netlog holds "a.b.c.d[:port]",
 * a low-priority thread brings up the network (Wi-Fi or USB LAN adapter) and
 * sends every log line as UDP datagrams to that PC (default port 5007).
 * Without the file nothing network-related is touched. */
#include <network.h>
#include <stdlib.h>
#include <unistd.h>

#define NET_RING 65536
static char net_ring[NET_RING];
static volatile u32 net_head, net_tail; /* head: write, tail: read */
static volatile int net_on;
static char net_ip[32];
static u16 net_port = 5007;
static lwp_t net_thread;
static u8 net_stack[16384] __attribute__((aligned(32)));

static void net_ring_put(const char *s, int n)
{
    u32 level = IRQ_Disable();
    if (NET_RING - (net_head - net_tail) > (u32)n) {
        int i;
        for (i = 0; i < n; i++) net_ring[(net_head + i) & (NET_RING - 1)] = s[i];
        net_head += n;
    }
    IRQ_Restore(level);
}

void netlog_put(const char *s, int n) { if (net_on) net_ring_put(s, n); }

static void *net_main(void *arg)
{
    struct sockaddr_in sa;
    s32 sock, r = -1;
    int tries;
    char pkt[1400];
    (void)arg;
    for (tries = 0; tries < 20; tries++) {
        r = net_init();
        if (r >= 0) break;
        usleep(250000);
    }
    if (r < 0) { log_printf("netlog: network init failed (%d)\n", (int)r); net_on = 0; return NULL; }
    for (tries = 0; tries < 20; tries++) {
        sock = net_socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
        if (sock >= 0) break;
        usleep(250000);
    }
    if (sock < 0) { log_printf("netlog: no socket (%d)\n", (int)sock); net_on = 0; return NULL; }
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_len = sizeof(sa);
    sa.sin_port = htons(net_port);
    sa.sin_addr.s_addr = inet_addr(net_ip);
    {
        u32 ip = net_gethostip();
        log_printf("netlog: Wii %u.%u.%u.%u -> %s:%u\n", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255,
                   net_ip, (unsigned)net_port);
    }
    for (;;) {
        u32 avail = net_head - net_tail, n, i, cut;
        if (!avail) { usleep(50000); continue; }
        n = avail < sizeof(pkt) ? avail : sizeof(pkt);
        for (i = 0; i < n; i++) pkt[i] = net_ring[(net_tail + i) & (NET_RING - 1)];
        /* end packets on a line boundary when there is one */
        cut = n;
        if (n == sizeof(pkt)) for (i = n; i > 0; i--) if (pkt[i - 1] == '\n') { cut = i; break; }
        net_sendto(sock, pkt, cut, 0, (struct sockaddr *)&sa, sizeof(sa));
        net_tail += cut;
    }
    return NULL;
}

void netlog_start(const char *cfg_path)
{
    FILE *f = fopen(cfg_path, "rb");
    char buf[64], *c;
    int n;
    if (!f) return;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n <= 0) return;
    buf[n] = 0;
    for (c = buf; *c && *c != '\r' && *c != '\n' && *c != ' '; c++);
    *c = 0;
    c = strchr(buf, ':');
    if (c) { *c = 0; net_port = (u16)atoi(c + 1); }
    if (!buf[0] || strlen(buf) >= sizeof(net_ip)) return;
    strcpy(net_ip, buf);
    net_on = 1;
    LWP_CreateThread(&net_thread, net_main, NULL, net_stack, sizeof(net_stack), 30);
}
