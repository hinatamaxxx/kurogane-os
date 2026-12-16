/*
 * Kurogane OS Smartphone-Style Async Wi-Fi Engine (BCM4359 nl80211 + wpa_supplicant + Built-in DHCPv4)
 *  - 100% non-blocking background threads (ZERO UI freeze!)
 *  - Talks directly to /tmp/wpa_ctrl/wlan0 Unix socket (SCAN / SCAN_RESULTS / CONNECT / STATUS)
 *  - Copies static ARM64 /mnt/sd/kurogane-bin/wpa_supplicant -> /tmp/wpa_supplicant (0755)
 *  - Built-in pure-C DHCPv4 client sets IP, netmask, default route, and /etc/resolv.conf
 */
#ifndef KUROGANE_WIFI_H
#define KUROGANE_WIFI_H

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define WOS_WIFI_MAX_APS 24
typedef struct {
    char ssid[64];
    int rssi;
    int secure;
} wos_wifi_ap_t;

typedef struct {
    int module_loaded;
    int iface_up;
    int wpa_started;
    int connected;
    char ssid[64];
    char psk[64];
    char ip_addr[32];
    char status[64];
    wos_wifi_ap_t aps[WOS_WIFI_MAX_APS];
    int ap_count;
} kurogane_wifi_state_t;

static kurogane_wifi_state_t g_wifi = { 0, 0, 0, 0, "", "", "0.0.0.0", "Standby", {{{0}, 0, 0}}, 0 };
static volatile int g_wifi_busy  = 0;
static volatile int g_wifi_dirty = 0;
static volatile uint32_t g_wifi_gw_ip = 0;
static volatile time_t g_wifi_last_dhcp_sec = 0;
static volatile int g_wifi_watchdog_started = 0;
static pthread_mutex_t g_wifi_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_wifi_heal_mtx = PTHREAD_MUTEX_INITIALIZER;

static time_t wos_wifi_mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
}

static void wos_wifi_set_status(const char *msg) {
    pthread_mutex_lock(&g_wifi_mtx);
    snprintf(g_wifi.status, sizeof(g_wifi.status), "%.63s", msg);
    g_wifi_dirty = 1;
    pthread_mutex_unlock(&g_wifi_mtx);
}

static void wos_wifi_load_conf(void) {
    const char *paths[] = { "/mnt/sd/kurogane_wifi.conf", "/mnt/sd/Music/kurogane_wifi.conf", NULL };
    for (int i = 0; paths[i]; i++) {
        FILE *f = fopen(paths[i], "r");
        if (!f) continue;
        char line[160];
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (strncmp(line, "SSID=", 5) == 0)
                snprintf(g_wifi.ssid, sizeof(g_wifi.ssid), "%.63s", line + 5);
            else if (strncmp(line, "PSK=", 4) == 0)
                snprintf(g_wifi.psk, sizeof(g_wifi.psk), "%.63s", line + 4);
        }
        fclose(f);
        break;
    }
}

static int wos_wifi_save_conf(void) {
    FILE *f = fopen("/mnt/sd/kurogane_wifi.conf", "w");
    if (!f) return -1;
    fprintf(f, "SSID=%s\nPSK=%s\n", g_wifi.ssid, g_wifi.psk);
    fclose(f);
    sync();
    return 0;
}

static void wos_wifi_refresh_ip(void) {
    g_wifi.connected = 0;
    snprintf(g_wifi.ip_addr, sizeof(g_wifi.ip_addr), "0.0.0.0");
    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) != 0) return;
    for (struct ifaddrs *ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if (strcmp(ifa->ifa_name, "wlan0") != 0) continue;
        struct sockaddr_in *sin = (struct sockaddr_in *)ifa->ifa_addr;
        inet_ntop(AF_INET, &sin->sin_addr, g_wifi.ip_addr, sizeof(g_wifi.ip_addr));
        if (strcmp(g_wifi.ip_addr, "0.0.0.0") != 0) {
            g_wifi.connected = 1;
            char msg[64];
            snprintf(msg, sizeof(msg), "Connected (%s)", g_wifi.ip_addr);
            wos_wifi_set_status(msg);
        }
    }
    freeifaddrs(ifaddr);
}

/* Stage static wpa_supplicant binary from SD (/mnt/sd/kurogane-bin/) to /tmp/wpa_supplicant (0755) */
static int wos_wifi_ensure_wpa_bin(void) {
    if (access("/tmp/wpa_supplicant", X_OK) == 0) return 0;
    if (access("/sbin/wpa_supplicant", X_OK) == 0) return 0;
    const char *srcs[] = { "/mnt/sd/kurogane-bin/wpa_supplicant", "/mnt/sd/wpa_supplicant", NULL };
    for (int i = 0; srcs[i]; i++) {
        int in = open(srcs[i], O_RDONLY | O_CLOEXEC);
        if (in < 0) continue;
        int out = open("/tmp/wpa_supplicant", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
        if (out < 0) { close(in); continue; }
        unsigned char buf[16384];
        ssize_t n;
        while ((n = read(in, buf, sizeof(buf))) > 0) (void)write(out, buf, (size_t)n);
        close(in); close(out);
        chmod("/tmp/wpa_supplicant", 0755);
        return 0;
    }
    return -1;
}

/* Direct Unix Datagram RPC to /tmp/wpa_ctrl/wlan0 */
static int wos_wpa_cmd(const char *cmd, char *reply, size_t reply_sz) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un loc, dst;
    memset(&loc, 0, sizeof(loc));
    loc.sun_family = AF_UNIX;
    snprintf(loc.sun_path, sizeof(loc.sun_path), "/tmp/wos_wpa_%d", (int)getpid());
    unlink(loc.sun_path);
    if (bind(fd, (struct sockaddr *)&loc, sizeof(loc)) < 0) { close(fd); return -1; }

    memset(&dst, 0, sizeof(dst));
    dst.sun_family = AF_UNIX;
    snprintf(dst.sun_path, sizeof(dst.sun_path), "/tmp/wpa_ctrl/wlan0");
    if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) < 0) {
        unlink(loc.sun_path); close(fd); return -1;
    }
    if (send(fd, cmd, strlen(cmd), 0) < 0) {
        unlink(loc.sun_path); close(fd); return -1;
    }
    struct pollfd pfd = { fd, POLLIN, 0 };
    int got = -1;
    if (poll(&pfd, 1, 2000) > 0 && (pfd.revents & POLLIN)) {
        ssize_t n = recv(fd, reply, reply_sz - 1, 0);
        if (n >= 0) { reply[n] = '\0'; got = (int)n; }
    }
    unlink(loc.sun_path);
    close(fd);
    return got;
}

static int wos_wifi_ensure_daemon(void) {
    /* Wait briefly if early kurogane_init wlan.ko load is still finishing */
    for (int i = 0; i < 20 && access("/sys/class/net/wlan0", F_OK) != 0; i++) usleep(100000);
    if (access("/sys/class/net/wlan0", F_OK) != 0) {
        int fd = open("/kexec-modules/wlan.ko", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            (void)syscall(SYS_finit_module, fd,
                "firmware_path=/kexec-wifi-fw/fw_bcmdhd.bin nvram_path=/kexec-wifi-fw/bcmdhd.cal", 0);
            close(fd);
        }
        for (int i = 0; i < 20 && access("/sys/class/net/wlan0", F_OK) != 0; i++) usleep(100000);
    }
    if (access("/sys/class/net/wlan0", F_OK) != 0) {
        wos_wifi_set_status("wlan0 not found");
        return -1;
    }
    g_wifi.module_loaded = 1;

    /* Bring wlan0 UP */
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s >= 0) {
        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        strncpy(ifr.ifr_name, "wlan0", IFNAMSIZ - 1);
        if (ioctl(s, SIOCGIFFLAGS, &ifr) == 0) {
            if (!(ifr.ifr_flags & IFF_UP)) {
                ifr.ifr_flags |= IFF_UP;
                if (ioctl(s, SIOCSIFFLAGS, &ifr) < 0) {
                    close(s);
                    wos_wifi_set_status("wlan0 UP failed (retry)");
                    return -1;
                }
            }
            g_wifi.iface_up = 1;
        }
        close(s);
    }

    if (access("/tmp/wpa_ctrl/wlan0", F_OK) == 0) {
        g_wifi.wpa_started = 1;
        return 0;
    }
    if (wos_wifi_ensure_wpa_bin() != 0) {
        wos_wifi_set_status("Need /mnt/sd/kurogane-bin/wpa_supplicant");
        return -1;
    }

    mkdir("/tmp/wpa_ctrl", 0755);
    FILE *cf = fopen("/tmp/wpa.conf", "w");
    if (cf) {
        fprintf(cf, "ctrl_interface=/tmp/wpa_ctrl\nap_scan=1\n");
        fclose(cf);
    }
    const char *bin = (access("/tmp/wpa_supplicant", X_OK) == 0) ? "/tmp/wpa_supplicant" : "/sbin/wpa_supplicant";
    if (fork() == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); close(dn); }
        execl(bin, "wpa_supplicant", "-B", "-Dnl80211", "-iwlan0", "-c/tmp/wpa.conf", NULL);
        _exit(127);
    }
    for (int i = 0; i < 40; i++) {
        if (access("/tmp/wpa_ctrl/wlan0", F_OK) == 0) {
            g_wifi.wpa_started = 1;
            return 0;
        }
        usleep(100000);
    }
    wos_wifi_set_status("wpa_supplicant start timeout");
    return -1;
}

/* ===================== Built-in Pure-C DHCPv4 Client (Zero External udhcpc Needed!) ===================== */
typedef struct __attribute__((packed)) {
    uint8_t  op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t  chaddr[16];
    uint8_t  sname[64];
    uint8_t  file[128];
    uint32_t magic;
    uint8_t  opts[312];
} wos_dhcp_pkt_t;

static int wos_dhcp_acquire(const char *ifname) {
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
    if (s < 0) return -1;

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    if (ioctl(s, SIOCGIFHWADDR, &ifr) < 0) { close(s); return -1; }
    uint8_t mac[6];
    memcpy(mac, ifr.ifr_hwaddr.sa_data, 6);

    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, ifname, (socklen_t)strlen(ifname));

    struct sockaddr_in baddr;
    memset(&baddr, 0, sizeof(baddr));
    baddr.sin_family = AF_INET;
    baddr.sin_port = htons(68);
    baddr.sin_addr.s_addr = INADDR_ANY;
    if (bind(s, (struct sockaddr *)&baddr, sizeof(baddr)) < 0) { close(s); return -1; }

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(67);
    dst.sin_addr.s_addr = INADDR_BROADCAST;

    uint32_t xid = (uint32_t)time(NULL) ^ 0x574F5301u;
    uint32_t offer_ip = 0, server_ip = 0, mask_ip = htonl(0xFFFFFF00u), gw_ip = 0, dns_ip = 0;

    for (int phase = 0; phase < 2; phase++) {
        wos_dhcp_pkt_t pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.op = 1; pkt.htype = 1; pkt.hlen = 6;
        pkt.xid = htonl(xid);
        pkt.flags = htons(0x8000);
        memcpy(pkt.chaddr, mac, 6);
        pkt.magic = htonl(0x63825363u);

        int o = 0;
        pkt.opts[o++] = 53; pkt.opts[o++] = 1; pkt.opts[o++] = (phase == 0) ? 1 : 3; /* DISCOVER / REQUEST */
        if (phase == 1) {
            pkt.opts[o++] = 50; pkt.opts[o++] = 4; memcpy(pkt.opts + o, &offer_ip, 4); o += 4;
            if (server_ip) { pkt.opts[o++] = 54; pkt.opts[o++] = 4; memcpy(pkt.opts + o, &server_ip, 4); o += 4; }
        }
        pkt.opts[o++] = 55; pkt.opts[o++] = 3; pkt.opts[o++] = 1; pkt.opts[o++] = 3; pkt.opts[o++] = 6;
        pkt.opts[o++] = 255;

        int got_reply = 0;
        for (int tries = 0; tries < 3 && !got_reply; tries++) {
            (void)sendto(s, &pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst));
            struct pollfd pfd = { s, POLLIN, 0 };
            if (poll(&pfd, 1, 2000) > 0 && (pfd.revents & POLLIN)) {
                wos_dhcp_pkt_t rp;
                ssize_t n = recv(s, &rp, sizeof(rp), 0);
                if (n >= 244 && rp.op == 2 && rp.xid == htonl(xid) && rp.magic == htonl(0x63825363u)) {
                    uint8_t mtype = 0;
                    int p = 0;
                    while (p < 308 && rp.opts[p] != 255) {
                        if (rp.opts[p] == 0) { p++; continue; }
                        uint8_t code = rp.opts[p++], len = rp.opts[p++];
                        if (p + len > 312) break;
                        if (code == 53 && len >= 1) mtype = rp.opts[p];
                        else if (code == 1 && len >= 4)  memcpy(&mask_ip, rp.opts + p, 4);
                        else if (code == 3 && len >= 4)  memcpy(&gw_ip, rp.opts + p, 4);
                        else if (code == 6 && len >= 4)  memcpy(&dns_ip, rp.opts + p, 4);
                        else if (code == 54 && len >= 4) memcpy(&server_ip, rp.opts + p, 4);
                        p += len;
                    }
                    if ((phase == 0 && mtype == 2) || (phase == 1 && mtype == 5)) {
                        offer_ip = rp.yiaddr;
                        got_reply = 1;
                    }
                }
            }
        }
        if (!got_reply) { close(s); return -1; }
    }
    close(s);

    /* Apply IPv4 address, netmask, default route, and /etc/resolv.conf */
    int cfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (cfd < 0) return -1;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = offer_ip;
    (void)ioctl(cfd, SIOCSIFADDR, &ifr);
    sin->sin_addr.s_addr = mask_ip;
    (void)ioctl(cfd, SIOCSIFNETMASK, &ifr);

    if (gw_ip) {
        g_wifi_gw_ip = gw_ip;
        struct rtentry rt;
        memset(&rt, 0, sizeof(rt));
        ((struct sockaddr_in *)&rt.rt_dst)->sin_family = AF_INET;
        ((struct sockaddr_in *)&rt.rt_genmask)->sin_family = AF_INET;
        ((struct sockaddr_in *)&rt.rt_gateway)->sin_family = AF_INET;
        ((struct sockaddr_in *)&rt.rt_gateway)->sin_addr.s_addr = gw_ip;
        rt.rt_flags = RTF_UP | RTF_GATEWAY;
        rt.rt_dev = (char *)ifname;
        (void)ioctl(cfd, SIOCADDRT, &rt);
    }
    close(cfd);
    g_wifi_last_dhcp_sec = wos_wifi_mono_sec();

    FILE *rf = fopen("/etc/resolv.conf", "w");
    if (rf) {
        if (dns_ip) {
            char dbuf[32];
            inet_ntop(AF_INET, &dns_ip, dbuf, sizeof(dbuf));
            fprintf(rf, "nameserver %s\n", dbuf);
        }
        fprintf(rf, "nameserver 8.8.8.8\n");
        fclose(rf);
    }
    return 0;
}

/* ===================== Async Background Workers (ZERO UI Blocking!) ===================== */
static void *wos_wifi_scan_thread(void *arg) {
    (void)arg;
    wos_wifi_set_status("Starting Wi-Fi...");
    if (wos_wifi_ensure_daemon() != 0) {
        g_wifi_busy = 0;
        return NULL;
    }

    wos_wifi_set_status("Scanning Wi-Fi...");
    char rep[8192];
    (void)wos_wpa_cmd("SCAN", rep, sizeof(rep));
    /* Fast early-exit poll: return as soon as APs appear (~1.0-1.6s instead of fixed wait) */
    int got_res = 0;
    const useconds_t waits[3] = { 1000000, 700000, 900000 };
    for (int w = 0; w < 3; w++) {
        usleep(waits[w]);
        if (wos_wpa_cmd("SCAN_RESULTS", rep, sizeof(rep)) > 0) {
            got_res = 1;
            if (strchr(rep, '\t') != NULL) break;
        }
    }

    if (got_res) {
        wos_wifi_ap_t tmp[WOS_WIFI_MAX_APS];
        int cnt = 0;
        char *line = strtok(rep, "\n");
        while (line) {
            if (strncmp(line, "bssid", 5) != 0) {
                char *t1 = strchr(line, '\t');
                char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
                char *t3 = t2 ? strchr(t2 + 1, '\t') : NULL;
                char *t4 = t3 ? strchr(t3 + 1, '\t') : NULL;
                if (t4 && t4[1] != '\0' && cnt < WOS_WIFI_MAX_APS) {
                    int rssi = atoi(t2 + 1);
                    int sec = (strstr(t3 + 1, "WPA") != NULL || strstr(t3 + 1, "WEP") != NULL);
                    char ssid[64];
                    snprintf(ssid, sizeof(ssid), "%.63s", t4 + 1);
                    ssid[strcspn(ssid, "\r\n")] = '\0';
                    if (ssid[0]) {
                        int dup = -1;
                        for (int i = 0; i < cnt; i++) {
                            if (strcmp(tmp[i].ssid, ssid) == 0) { dup = i; break; }
                        }
                        if (dup >= 0) {
                            if (rssi > tmp[dup].rssi) tmp[dup].rssi = rssi;
                        } else {
                            snprintf(tmp[cnt].ssid, sizeof(tmp[cnt].ssid), "%s", ssid);
                            tmp[cnt].rssi = rssi;
                            tmp[cnt].secure = sec;
                            cnt++;
                        }
                    }
                }
            }
            line = strtok(NULL, "\n");
        }
        /* Sort strongest RSSI first */
        for (int i = 0; i < cnt; i++) {
            for (int j = i + 1; j < cnt; j++) {
                if (tmp[j].rssi > tmp[i].rssi) {
                    wos_wifi_ap_t sw = tmp[i]; tmp[i] = tmp[j]; tmp[j] = sw;
                }
            }
        }
        pthread_mutex_lock(&g_wifi_mtx);
        memcpy(g_wifi.aps, tmp, (size_t)cnt * sizeof(wos_wifi_ap_t));
        g_wifi.ap_count = cnt;
        pthread_mutex_unlock(&g_wifi_mtx);
        char msg[64];
        snprintf(msg, sizeof(msg), cnt > 0 ? "Found %d networks" : "No networks found", cnt);
        wos_wifi_set_status(msg);
    } else {
        wos_wifi_set_status("Scan failed");
    }
    wos_wifi_refresh_ip();
    g_wifi_busy = 0;
    g_wifi_dirty = 1;
    return NULL;
}

static void *wos_wifi_connect_thread(void *arg) {
    (void)arg;
    wos_wifi_set_status("Connecting...");
    (void)wos_wifi_save_conf();
    if (wos_wifi_ensure_daemon() != 0) {
        g_wifi_busy = 0;
        return NULL;
    }

    char cmd[256], rep[1024];
    (void)wos_wpa_cmd("REMOVE_NETWORK all", rep, sizeof(rep));
    if (wos_wpa_cmd("ADD_NETWORK", rep, sizeof(rep)) <= 0) {
        wos_wifi_set_status("ADD_NETWORK failed");
        g_wifi_busy = 0;
        return NULL;
    }
    int nid = atoi(rep);
    snprintf(cmd, sizeof(cmd), "SET_NETWORK %d ssid \"%s\"", nid, g_wifi.ssid);
    (void)wos_wpa_cmd(cmd, rep, sizeof(rep));
    if (g_wifi.psk[0]) {
        snprintf(cmd, sizeof(cmd), "SET_NETWORK %d psk \"%s\"", nid, g_wifi.psk);
        (void)wos_wpa_cmd(cmd, rep, sizeof(rep));
    } else {
        snprintf(cmd, sizeof(cmd), "SET_NETWORK %d key_mgmt NONE", nid);
        (void)wos_wpa_cmd(cmd, rep, sizeof(rep));
    }
    snprintf(cmd, sizeof(cmd), "ENABLE_NETWORK %d", nid);
    (void)wos_wpa_cmd(cmd, rep, sizeof(rep));
    (void)wos_wpa_cmd("REASSOCIATE", rep, sizeof(rep));

    int authed = 0;
    for (int i = 0; i < 30; i++) {
        usleep(500000);
        if (wos_wpa_cmd("STATUS", rep, sizeof(rep)) > 0) {
            if (strstr(rep, "wpa_state=COMPLETED")) { authed = 1; break; }
        }
    }
    if (!authed) {
        wos_wifi_set_status("Auth failed (check password)");
        g_wifi_busy = 0;
        return NULL;
    }

    wos_wifi_set_status("Acquiring IP (DHCP)...");
    if (wos_dhcp_acquire("wlan0") == 0) {
        wos_wifi_refresh_ip();
    } else {
        wos_wifi_set_status("WPA OK, DHCP timeout");
    }
    g_wifi_busy = 0;
    g_wifi_dirty = 1;
    return NULL;
}

static void wos_wifi_scan_async(void) {
    if (g_wifi_busy) return;
    g_wifi_busy = 1;
    g_wifi_dirty = 1;
    pthread_t th;
    if (pthread_create(&th, NULL, wos_wifi_scan_thread, NULL) == 0) pthread_detach(th);
    else g_wifi_busy = 0;
}

/* Fast non-blocking IPv4 TCP reachability probe (verifies real L2+L3+ARP+WAN connectivity in <=1.5s) */
static int wos_wifi_probe_net(void) {
    static const char *probe_ips[] = { "8.8.8.8", "1.1.1.1", NULL };
    static const uint16_t probe_ports[] = { 53, 443 };
    for (int i = 0; probe_ips[i]; i++) {
        int s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (s < 0) continue;
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(probe_ports[i]);
        inet_pton(AF_INET, probe_ips[i], &sa.sin_addr);
        int rc = connect(s, (struct sockaddr *)&sa, sizeof(sa));
        int ok = 0;
        if (rc == 0) {
            ok = 1;
        } else if (errno == EINPROGRESS) {
            struct pollfd pfd = { s, POLLOUT, 0 };
            if (poll(&pfd, 1, 1500) > 0 && (pfd.revents & POLLOUT)) {
                int soerr = 0;
                socklen_t sl = sizeof(soerr);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0) ok = 1;
            }
        }
        close(s);
        if (ok) return 0;
    }
    return -1;
}

/* Keep router ARP entry fresh & prevent bcmdhd/router idle-kick during long screen-off playback */
static void wos_wifi_arp_keepalive(void) {
    uint32_t gw = g_wifi_gw_ip;
    if (!gw) return;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(53);
    sa.sin_addr.s_addr = gw;
    unsigned char b = 0;
    (void)sendto(s, &b, 1, MSG_DONTWAIT, (struct sockaddr *)&sa, sizeof(sa));
    close(s);
}

/* Re-add saved SSID/PSK into wpa_supplicant and wait for COMPLETED */
static int wos_wifi_reassoc_wait(int force_bounce) {
    char cmd[256], rep[1024];
    if (wos_wifi_ensure_daemon() != 0) return -1;
    if (force_bounce) {
        (void)wos_wpa_cmd("DISCONNECT", rep, sizeof(rep));
        usleep(400000);
    }
    if (wos_wpa_cmd("STATUS", rep, sizeof(rep)) <= 0 || !strstr(rep, "wpa_state=COMPLETED")) {
        if (g_wifi.ssid[0]) {
            (void)wos_wpa_cmd("REMOVE_NETWORK all", rep, sizeof(rep));
            if (wos_wpa_cmd("ADD_NETWORK", rep, sizeof(rep)) > 0) {
                int nid = atoi(rep);
                snprintf(cmd, sizeof(cmd), "SET_NETWORK %d ssid \"%s\"", nid, g_wifi.ssid);
                (void)wos_wpa_cmd(cmd, rep, sizeof(rep));
                if (g_wifi.psk[0]) {
                    snprintf(cmd, sizeof(cmd), "SET_NETWORK %d psk \"%s\"", nid, g_wifi.psk);
                    (void)wos_wpa_cmd(cmd, rep, sizeof(rep));
                } else {
                    snprintf(cmd, sizeof(cmd), "SET_NETWORK %d key_mgmt NONE", nid);
                    (void)wos_wpa_cmd(cmd, rep, sizeof(rep));
                }
                snprintf(cmd, sizeof(cmd), "ENABLE_NETWORK %d", nid);
                (void)wos_wpa_cmd(cmd, rep, sizeof(rep));
            }
        }
        (void)wos_wpa_cmd("REASSOCIATE", rep, sizeof(rep));
        for (int i = 0; i < 16; i++) {
            usleep(500000);
            if (wos_wpa_cmd("STATUS", rep, sizeof(rep)) > 0 && strstr(rep, "wpa_state=COMPLETED"))
                return 0;
        }
        return -1;
    }
    return 0;
}

/* Synchronous self-heal: verifies real WAN connectivity, renews DHCP lease, and bounces WPA if bcmdhd/ARP wedged! */
static int wos_wifi_self_heal_sync(void) {
    if (!g_wifi.ssid[0]) return -1;
    pthread_mutex_lock(&g_wifi_heal_mtx);
    static time_t last_heal_sec = 0;
    time_t now = wos_wifi_mono_sec();
    if (wos_wifi_probe_net() == 0) {
        if (g_wifi_last_dhcp_sec > 0 && (now - g_wifi_last_dhcp_sec) >= 1800) {
            (void)wos_dhcp_acquire("wlan0");
            wos_wifi_refresh_ip();
        }
        pthread_mutex_unlock(&g_wifi_heal_mtx);
        return 0;
    }
    if (last_heal_sec > 0 && (now - last_heal_sec) < 6) {
        pthread_mutex_unlock(&g_wifi_heal_mtx);
        return -1;
    }
    last_heal_sec = now;

    /* Step 1: Ensure WPA COMPLETED + renew DHCP lease (fixes 24h lease expiry & stale router ARP!) */
    if (wos_wifi_reassoc_wait(0) == 0) {
        if (wos_dhcp_acquire("wlan0") == 0) {
            wos_wifi_refresh_ip();
            if (wos_wifi_probe_net() == 0) {
                pthread_mutex_unlock(&g_wifi_heal_mtx);
                return 0;
            }
        }
    }
    /* Step 2: Hard WPA bounce (fixes bcmdhd silent TX/GTK stall while operstate=up!) */
    if (wos_wifi_reassoc_wait(1) == 0) {
        if (wos_dhcp_acquire("wlan0") == 0) {
            wos_wifi_refresh_ip();
            int ok = wos_wifi_probe_net();
            pthread_mutex_unlock(&g_wifi_heal_mtx);
            return ok;
        }
    }
    pthread_mutex_unlock(&g_wifi_heal_mtx);
    return -1;
}

/* Background Wi-Fi Keep-Alive & DHCP Lease Renewal Watchdog (keeps screen-off streaming alive indefinitely!) */
static void *wos_wifi_watchdog_thread(void *arg) {
    (void)arg;
    int fail_streak = 0;
    for (;;) {
        for (int s = 0; s < 30; s++) usleep(1000000); /* 30s interval */
        if (!g_wifi.ssid[0] || g_wifi_busy) continue;
        wos_wifi_arp_keepalive();
        time_t now = wos_wifi_mono_sec();
        /* Proactively renew DHCP lease every 30 minutes BEFORE home-router lease expiry! */
        if (g_wifi.connected && g_wifi_last_dhcp_sec > 0 && (now - g_wifi_last_dhcp_sec) >= 1800) {
            pthread_mutex_lock(&g_wifi_heal_mtx);
            (void)wos_dhcp_acquire("wlan0");
            wos_wifi_refresh_ip();
            pthread_mutex_unlock(&g_wifi_heal_mtx);
        }
        /* Detect silent L2/L3 drop (e.g., ARP Flags=0x0 or AP rekey) and self-heal automatically */
        if (wos_wifi_probe_net() == 0) {
            fail_streak = 0;
        } else {
            fail_streak++;
            if (fail_streak >= 2) {
                (void)wos_wifi_self_heal_sync();
                fail_streak = 0;
            }
        }
    }
    return NULL;
}

static void wos_wifi_ensure_watchdog(void) {
    if (__sync_bool_compare_and_swap(&g_wifi_watchdog_started, 0, 1)) {
        pthread_t th;
        if (pthread_create(&th, NULL, wos_wifi_watchdog_thread, NULL) == 0) pthread_detach(th);
        else g_wifi_watchdog_started = 0;
    }
}

static void wos_wifi_connect_async(void) {
    if (g_wifi_busy || !g_wifi.ssid[0]) return;
    wos_wifi_ensure_watchdog();
    g_wifi_busy = 1;
    pthread_t th;
    if (pthread_create(&th, NULL, wos_wifi_connect_thread, NULL) == 0) pthread_detach(th);
    else g_wifi_busy = 0;
}

static int wos_wifi_bring_up(void) {
    wos_wifi_load_conf();
    wos_wifi_scan_async();
    return 0;
}

static void wos_wifi_autoconnect_if_saved(void) {
    wos_wifi_load_conf();
    if (g_wifi.ssid[0]) {
        wos_wifi_connect_async();
    }
}

#endif /* KUROGANE_WIFI_H */
