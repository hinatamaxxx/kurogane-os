#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <linux/reboot.h>
#include <linux/usb/functionfs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/klog.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <unistd.h>

/* Minimal Native Linux FunctionFS ADB Daemon for Kurogane OS
 * Zero Android dependencies! Supports:
 *   - adb devices (shows KUROGANE01 device)
 *   - adb reboot  (instant clean reboot to stock!)
 *   - adb shell <cmd> (dmesg | log | cat <file> | ls <dir> | reboot)
 */

#define A_CNXN 0x4e584e43u
#define A_OPEN 0x4e45504fu
#define A_OKAY 0x59414b4fu
#define A_CLSE 0x45534c43u
#define A_WRTE 0x45545257u
#define A_VERSION 0x01000001u
#define MAX_PAYLOAD 65536

struct adb_msg {
    uint32_t command;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t data_length;
    uint32_t data_crc32;
    uint32_t magic;
};

/* Standard ADB FunctionFS v2 descriptors (FS + HS + SS) */
struct __attribute__((packed)) ffs_adb_descs {
    struct usb_functionfs_descs_head_v2 header;
    uint32_t fs_count;
    uint32_t hs_count;
    uint32_t ss_count;
    struct {
        struct usb_interface_descriptor intf;
        struct usb_endpoint_descriptor_no_audio sink;
        struct usb_endpoint_descriptor_no_audio source;
    } fs_descs, hs_descs;
    struct {
        struct usb_interface_descriptor intf;
        struct usb_endpoint_descriptor_no_audio sink;
        struct usb_ss_ep_comp_descriptor sink_comp;
        struct usb_endpoint_descriptor_no_audio source;
        struct usb_ss_ep_comp_descriptor source_comp;
    } ss_descs;
};

static const struct ffs_adb_descs g_descs = {
    .header = {
        .magic = FUNCTIONFS_DESCRIPTORS_MAGIC_V2,
        .length = sizeof(struct ffs_adb_descs),
        .flags = FUNCTIONFS_HAS_FS_DESC | FUNCTIONFS_HAS_HS_DESC | FUNCTIONFS_HAS_SS_DESC,
    },
    .fs_count = 3,
    .hs_count = 3,
    .ss_count = 5,
    .fs_descs = {
        .intf = {
            .bLength = sizeof(struct usb_interface_descriptor),
            .bDescriptorType = USB_DT_INTERFACE,
            .bInterfaceNumber = 0,
            .bNumEndpoints = 2,
            .bInterfaceClass = 0xff,
            .bInterfaceSubClass = 0x42,
            .bInterfaceProtocol = 0x01,
            .iInterface = 1,
        },
        .sink = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 1 | USB_DIR_OUT,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 64,
        },
        .source = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 2 | USB_DIR_IN,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 64,
        },
    },
    .hs_descs = {
        .intf = {
            .bLength = sizeof(struct usb_interface_descriptor),
            .bDescriptorType = USB_DT_INTERFACE,
            .bInterfaceNumber = 0,
            .bNumEndpoints = 2,
            .bInterfaceClass = 0xff,
            .bInterfaceSubClass = 0x42,
            .bInterfaceProtocol = 0x01,
            .iInterface = 1,
        },
        .sink = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 1 | USB_DIR_OUT,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 512,
        },
        .source = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 2 | USB_DIR_IN,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 512,
        },
    },
    .ss_descs = {
        .intf = {
            .bLength = sizeof(struct usb_interface_descriptor),
            .bDescriptorType = USB_DT_INTERFACE,
            .bInterfaceNumber = 0,
            .bNumEndpoints = 2,
            .bInterfaceClass = 0xff,
            .bInterfaceSubClass = 0x42,
            .bInterfaceProtocol = 0x01,
            .iInterface = 1,
        },
        .sink = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 1 | USB_DIR_OUT,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 1024,
        },
        .sink_comp = {
            .bLength = sizeof(struct usb_ss_ep_comp_descriptor),
            .bDescriptorType = USB_DT_SS_ENDPOINT_COMP,
        },
        .source = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 2 | USB_DIR_IN,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 1024,
        },
        .source_comp = {
            .bLength = sizeof(struct usb_ss_ep_comp_descriptor),
            .bDescriptorType = USB_DT_SS_ENDPOINT_COMP,
        },
    },
};

struct __attribute__((packed)) ffs_adb_strings {
    struct usb_functionfs_strings_head header;
    uint16_t code;
    char str1[14];
};

static const struct ffs_adb_strings g_strings = {
    .header = {
        .magic = FUNCTIONFS_STRINGS_MAGIC,
        .length = sizeof(struct ffs_adb_strings),
        .str_count = 1,
        .lang_count = 1,
    },
    .code = 0x0409,
    .str1 = "ADB Interface",
};

static void write_str(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd >= 0) { (void)write(fd, val, strlen(val)); close(fd); }
}

static void klog(const char *msg) {
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)write(fd, "kurogane-adbd: ", 14);
        (void)write(fd, msg, strlen(msg));
        (void)write(fd, "\n", 1);
        close(fd);
    }
}

static uint32_t adb_crc(const void *buf, uint32_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < len; i++) sum += p[i];
    return sum;
}

static int write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n <= 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int read_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n <= 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int send_pkt(int ep_in, uint32_t cmd, uint32_t arg0, uint32_t arg1, const void *data, uint32_t len) {
    struct adb_msg m;
    m.command = cmd;
    m.arg0 = arg0;
    m.arg1 = arg1;
    m.data_length = len;
    m.data_crc32 = data ? adb_crc(data, len) : 0;
    m.magic = cmd ^ 0xffffffffu;
    if (write_all(ep_in, &m, sizeof(m)) < 0) return -1;
    if (len > 0 && data) {
        if (write_all(ep_in, data, len) < 0) return -1;
    }
    return 0;
}

static void handle_shell_cmd(int ep_in, uint32_t local_id, uint32_t remote_id, const char *cmd) {
    char out[3800];
    size_t pos = 0;
    if (strncmp(cmd, "reboot", 6) == 0) {
        const char *r = "Rebooting Kurogane OS to stock...\n";
        send_pkt(ep_in, A_WRTE, local_id, remote_id, r, (uint32_t)strlen(r));
        send_pkt(ep_in, A_CLSE, local_id, remote_id, NULL, 0);
        sync();
        usleep(200000);
        reboot(LINUX_REBOOT_CMD_RESTART);
        return;
    } else if (strncmp(cmd, "ums-on", 6) == 0 || strncmp(cmd, "ums-off", 7) == 0) {
        int on = (cmd[4] == 'o' && cmd[5] == 'n');
        FILE *uf = fopen("/tmp/wos_ums_cmd", "w");
        if (uf) { fputc(on ? '1' : '0', uf); fclose(uf); }
        pos = (size_t)snprintf(out, sizeof(out), "ums-%s requested\n", on ? "on" : "off");
    } else if (strncmp(cmd, "restart-ui", 10) == 0) {
        /* 2-second hot-swap UI restart (zero reboot to stock!) */
        DIR *pd = opendir("/proc");
        int killed = 0;
        if (pd) {
            struct dirent *de;
            while ((de = readdir(pd)) != NULL) {
                if (de->d_name[0] < '1' || de->d_name[0] > '9') continue;
                char cp[64], comm[64] = "";
                snprintf(cp, sizeof(cp), "/proc/%.16s/comm", de->d_name);
                FILE *cf = fopen(cp, "r");
                if (cf) {
                    if (fgets(comm, sizeof(comm), cf) && strncmp(comm, "kurogane-ui", 10) == 0) {
                        kill((pid_t)atoi(de->d_name), SIGTERM);
                        killed++;
                    }
                    fclose(cf);
                }
            }
            closedir(pd);
        }
        pos = (size_t)snprintf(out, sizeof(out), "restart-ui: sent SIGTERM to %d kurogane-ui proc(s)\n", killed);
    } else if (strncmp(cmd, "dmesg", 5) == 0) {
        char kbuf[16384];
        int n = klogctl(3, kbuf, sizeof(kbuf) - 1);
        if (n > 0) {
            int start = (n > 3500) ? (n - 3500) : 0;
            pos = (size_t)(n - start);
            memcpy(out, kbuf + start, pos);
        }
    } else if (strncmp(cmd, "cat ", 4) == 0) {
        FILE *f = fopen(cmd + 4, "r");
        if (f) { pos = fread(out, 1, sizeof(out) - 1, f); fclose(f); }
        else   { pos = (size_t)snprintf(out, sizeof(out), "cat err %d\n", errno); }
    } else if (strncmp(cmd, "ls ", 3) == 0) {
        DIR *d = opendir(cmd + 3);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL && pos + 80 < sizeof(out)) {
                pos += (size_t)snprintf(out + pos, sizeof(out) - pos, "%s\n", de->d_name);
            }
            closedir(d);
        } else {
            pos = (size_t)snprintf(out, sizeof(out), "ls err %d\n", errno);
        }
    } else {
        pos = (size_t)snprintf(out, sizeof(out),
            "Kurogane OS Native ADBD OK (cmds: reboot | dmesg | cat <path> | ls <dir>)\n");
    }
    if (pos > 0) send_pkt(ep_in, A_WRTE, local_id, remote_id, out, (uint32_t)pos);
    send_pkt(ep_in, A_CLSE, local_id, remote_id, NULL, 0);
}

/* Live status for kurogane-ui System tab: "OK", "HOST", or "E<step>:<errno>" */
static void set_status(const char *st) {
    int fd = open("/run/kurogane-adbd.status", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) { (void)write(fd, st, strlen(st)); close(fd); }
}

static int fail(int step, const char *what) {
    int err = errno;
    char buf[96];
    snprintf(buf, sizeof(buf), "%s failed: errno=%d (%s)", what, err, strerror(err));
    klog(buf);
    snprintf(buf, sizeof(buf), "E%d:%d", step, err);
    set_status(buf);
    return step;
}

int main(void) {
    int ep0 = -1;
    set_status("E0:wait");
    for (int i = 0; i < 30; i++) {
        ep0 = open("/dev/usb-ffs/adb/ep0", O_RDWR | O_CLOEXEC);
        if (ep0 >= 0) break;
        usleep(200000);
    }
    if (ep0 < 0) return fail(1, "open ep0");

    /* kurogane_init.c already wrote functions=mtp,adb + enable=1, so the strings
     * write below reaches android.c functionfs_ready_callback() with android_dev set. */
    if (write(ep0, &g_descs, sizeof(g_descs)) < 0) return fail(2, "write descs to ep0");
    if (write(ep0, &g_strings, sizeof(g_strings)) < 0) return fail(3, "write strings to ep0");

    int ep_out = open("/dev/usb-ffs/adb/ep1", O_RDONLY | O_CLOEXEC);
    if (ep_out < 0) return fail(4, "open ep1");
    int ep_in  = open("/dev/usb-ffs/adb/ep2", O_WRONLY | O_CLOEXEC);
    if (ep_in < 0) return fail(5, "open ep2");

    /* Same as the proven kexec-init.c "on property:sys.usb.ffs.ready=1" block */
    write_str("/sys/class/android_usb/android0/enable", "0");
    write_str("/sys/class/android_usb/android0/idVendor", "0fce");
    write_str("/sys/class/android_usb/android0/idProduct", "51ed");
    write_str("/sys/class/android_usb/android0/functions", "mass_storage,adb");
    write_str("/sys/class/android_usb/android0/enable", "1");
    write_str("/sys/bus/platform/devices/6a00000.ssusb/mode", "peripheral");
    set_status("OK");
    klog("native kurogane-adbd v5.5 READY on 0fce:51ed (ep0 strings accepted, ep1+ep2 open)");

    uint8_t *payload = malloc(MAX_PAYLOAD + 1);
    if (!payload) return fail(6, "malloc payload");
    uint32_t next_local_id = 1;
    int up_fd = -1;
    uint32_t up_lid = 0, up_rid = 0;

    while (1) {
        struct adb_msg m;
        if (read_all(ep_out, &m, sizeof(m)) < 0) {
            /* Reopen ep1/ep2 cleanly if USB was unplugged/replugged (ESHUTDOWN/ENODEV) */
            if (errno == ESHUTDOWN || errno == ENODEV || errno == EPIPE || errno == EBADF) {
                set_status("REOPEN");
                if (up_fd >= 0) { close(up_fd); up_fd = -1; }
                if (ep_out >= 0) { close(ep_out); ep_out = -1; }
                if (ep_in  >= 0) { close(ep_in);  ep_in  = -1; }
                usleep(200000);
                ep_out = open("/dev/usb-ffs/adb/ep1", O_RDONLY | O_CLOEXEC);
                ep_in  = open("/dev/usb-ffs/adb/ep2", O_WRONLY | O_CLOEXEC);
                if (ep_out >= 0 && ep_in >= 0) set_status("OK");
            } else {
                usleep(100000);
            }
            continue;
        }
        uint32_t dlen = m.data_length;
        if (dlen > MAX_PAYLOAD) {
            /* Drain oversized payload in chunks so USB framing never desyncs */
            uint32_t rem = dlen;
            while (rem > 0) {
                uint32_t chunk = rem > MAX_PAYLOAD ? MAX_PAYLOAD : rem;
                if (read_all(ep_out, payload, chunk) < 0) break;
                if (m.command == A_WRTE && up_fd >= 0 && m.arg1 == up_lid)
                    (void)write_all(up_fd, payload, chunk);
                rem -= chunk;
            }
            if (m.command == A_WRTE && up_fd >= 0 && m.arg1 == up_lid)
                send_pkt(ep_in, A_OKAY, up_lid, up_rid, NULL, 0);
            continue;
        }
        if (dlen > 0) {
            if (read_all(ep_out, payload, dlen) < 0) continue;
        }
        payload[dlen] = '\0';

        if (m.command == A_CNXN) {
            const char *banner = "device::ro.product.name=KuroganeOS;ro.product.model=602SO;ro.product.device=KuroganeOS;";
            send_pkt(ep_in, A_CNXN, A_VERSION, MAX_PAYLOAD, banner, (uint32_t)strlen(banner));
            set_status("HOST");
        } else if (m.command == A_WRTE && up_fd >= 0 && m.arg1 == up_lid) {
            if (dlen > 0) (void)write_all(up_fd, payload, dlen);
            send_pkt(ep_in, A_OKAY, up_lid, up_rid, NULL, 0);
        } else if (m.command == A_CLSE && up_fd >= 0 && m.arg1 == up_lid) {
            close(up_fd);
            up_fd = -1;
            send_pkt(ep_in, A_CLSE, up_lid, up_rid, NULL, 0);
        } else if (m.command == A_OPEN) {
            uint32_t lid = next_local_id++;
            uint32_t rid = m.arg0;
            const char *dest = (const char *)payload;
            if (strncmp(dest, "upload:", 7) == 0) {
                mkdir("/tmp/Music", 0755);
                if (up_fd >= 0) { close(up_fd); up_fd = -1; }
                up_fd = open(dest + 7, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
                if (up_fd >= 0) {
                    up_lid = lid;
                    up_rid = rid;
                    send_pkt(ep_in, A_OKAY, lid, rid, NULL, 0);
                } else {
                    send_pkt(ep_in, A_CLSE, lid, rid, NULL, 0);
                }
                continue;
            }
            send_pkt(ep_in, A_OKAY, lid, rid, NULL, 0);
            if (strncmp(dest, "reboot:", 7) == 0) {
                klog("ADB reboot requested -> clean reboot to stock!");
                send_pkt(ep_in, A_CLSE, lid, rid, NULL, 0);
                sync();
                usleep(200000);
                reboot(LINUX_REBOOT_CMD_RESTART);
            } else if (strncmp(dest, "shell:", 6) == 0) {
                handle_shell_cmd(ep_in, lid, rid, dest + 6);
            } else if (strncmp(dest, "shell,v2", 8) == 0) {
                const char *colon = strchr(dest, ':');
                handle_shell_cmd(ep_in, lid, rid, colon ? colon + 1 : "");
            } else {
                send_pkt(ep_in, A_CLSE, lid, rid, NULL, 0);
            }
        }
    }
    return 0;
}
