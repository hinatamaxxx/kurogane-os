#ifndef KUROGANE_BT_H
#define KUROGANE_BT_H

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

/* Linux HCI UART line discipline constants (matches Kernel #250 CONFIG_BT_HCIUART_H4) */
#ifndef N_HCI
#define N_HCI 15
#endif
#ifndef HCIUARTSETPROTO
#define HCIUARTSETPROTO _IOW('U', 200, int)
#endif
#ifndef HCI_UART_H4
#define HCI_UART_H4 0
#endif

typedef enum {
    WOS_OUT_SPEAKER   = 0,
    WOS_OUT_HEADPHONE = 1,
    WOS_OUT_BLUETOOTH = 2
} wos_audio_route_t;

typedef struct {
    int hci_attached;
    int uart_fd;
    int airpods_connected;
    char device_name[64];
    char status[64];
} kurogane_bt_state_t;

static kurogane_bt_state_t g_bt = { 0, -1, 0, "Bluetooth Headphones", "BT Standby" };

static void wos_bt_unblock_rfkill(void) {
    DIR *d = opendir("/sys/class/rfkill");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "rfkill", 6) != 0) continue;
        char tpath[128], spath[128], tbuf[32] = {0};
        snprintf(tpath, sizeof(tpath), "/sys/class/rfkill/%.32s/type", de->d_name);
        int tfd = open(tpath, O_RDONLY | O_CLOEXEC);
        if (tfd < 0) continue;
        (void)read(tfd, tbuf, sizeof(tbuf) - 1);
        close(tfd);
        if (strstr(tbuf, "bluetooth")) {
            snprintf(spath, sizeof(spath), "/sys/class/rfkill/%.32s/state", de->d_name);
            int sfd = open(spath, O_WRONLY | O_CLOEXEC);
            if (sfd >= 0) { (void)write(sfd, "1", 1); close(sfd); }
        }
    }
    closedir(d);
}

/* Attach BCM4359 Bluetooth UART (/dev/ttyHS0) to Linux BlueZ HCI0 (H4) */
static int wos_bt_enable_hci(void) {
    if (g_bt.hci_attached) return 0;
    wos_bt_unblock_rfkill();
    int fd = open("/dev/ttyHS0", O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(g_bt.status, sizeof(g_bt.status), "BT UART missing (%d)", errno);
        return -1;
    }
    struct termios ti;
    if (tcgetattr(fd, &ti) == 0) {
        cfmakeraw(&ti);
        ti.c_cflag |= (CLOCAL | CREAD | CRTSCTS);
        cfsetospeed(&ti, B115200);
        cfsetispeed(&ti, B115200);
        tcsetattr(fd, TCSANOW, &ti);
    }
    int ldisc = N_HCI;
    if (ioctl(fd, TIOCSETD, &ldisc) < 0) {
        snprintf(g_bt.status, sizeof(g_bt.status), "HCI UART needs #250 (%d)", errno);
        close(fd);
        return -1;
    }
    int proto = HCI_UART_H4;
    (void)ioctl(fd, HCIUARTSETPROTO, proto);
    g_bt.uart_fd = fd;
    g_bt.hci_attached = 1;
    snprintf(g_bt.status, sizeof(g_bt.status), "BCM4359 BT HCI0 Ready");
    return 0;
}

/* Seamless AirPods / BT A2DP connection detector:
 * Checks BlueZ / bluealsa active sink state (/run/wos_bt_connected or /sys/class/bluetooth/hci0:*)
 * Returns 1 when AirPods / BT audio is connected, 0 otherwise. */
static int wos_bt_is_audio_connected(void) {
    if (access("/run/wos_bt_connected", F_OK) == 0) {
        g_bt.airpods_connected = 1;
        return 1;
    }
    DIR *d = opendir("/sys/class/bluetooth");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            /* Kernel creates /sys/class/bluetooth/hci0:<handle> on active ACL link */
            if (strncmp(de->d_name, "hci0:", 5) == 0) {
                closedir(d);
                g_bt.airpods_connected = 1;
                snprintf(g_bt.status, sizeof(g_bt.status), "AirPods Connected");
                return 1;
            }
        }
        closedir(d);
    }
    g_bt.airpods_connected = 0;
    return 0;
}

/* Seamless 3-way Output Priority Arbitration (exact smartphone / DAP behavior):
 *   1. AirPods / Bluetooth A2DP (when connected)
 *   2. 3.5mm Hi-Fi Headphones (when plugged into jack)
 *   3. Dual Front Stereo Speakers (default fallback)
 */
static wos_audio_route_t wos_select_seamless_route(int jack_inserted) {
    if (wos_bt_is_audio_connected()) return WOS_OUT_BLUETOOTH;
    if (jack_inserted)               return WOS_OUT_HEADPHONE;
    return WOS_OUT_SPEAKER;
}

#endif /* KUROGANE_BT_H */
