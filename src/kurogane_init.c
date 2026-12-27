#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/reboot.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <net/if.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int write_str(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = write(fd, val, strlen(val));
    int err = errno;
    close(fd);
    errno = err;
    return (n < 0) ? -1 : 0;
}

static void klog(const char *msg) {
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)write(fd, "kurogane-os: ", 12);
        (void)write(fd, msg, strlen(msg));
        (void)write(fd, "\n", 1);
        close(fd);
    }
    int lfd = open("/tmp/kurogane.log", O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (lfd >= 0) {
        (void)write(lfd, "kurogane-os: ", 12);
        (void)write(lfd, msg, strlen(msg));
        (void)write(lfd, "\n", 1);
        close(lfd);
    }
}

static void setup_usb_adb(void) {
    mkdir("/dev/usb-ffs", 0770);
    mkdir("/dev/usb-ffs/adb", 0770);
    chmod("/dev/usb-ffs", 0770);
    chmod("/dev/usb-ffs/adb", 0770);

    if (mount("adb", "/dev/usb-ffs/adb", "functionfs", 0, "uid=0,gid=0") < 0) {
        char buf[128];
        snprintf(buf, sizeof(buf), "functionfs mount failed: %s", strerror(errno));
        klog(buf);
        return;
    }

    /* Proven Trial #79/#85 order (kexec-init.c usb_adb_rc "on fs" + "on post-fs"):
     * functions + enable=1 MUST be written BEFORE the daemon writes ep0 strings.
     * android.c functionfs_ready_callback() returns -ENODEV while
     * ffs_function.android_dev is NULL, which is only set by functions_store();
     * ffs_function_enable() keeps the pull-up off until ep0 is ready. */
    static const char *const usb_cfg[][2] = {
        { "enable", "0" },
        { "f_ffs/aliases", "adb" },
        { "iSerial", "KUROGANE01" },
        { "iManufacturer", "Kurogane Project" },
        { "iProduct", "602SO" },
        { "idVendor", "0fce" },
        { "idProduct", "51ed" },
        { "bDeviceClass", "0" },
        { "bDeviceSubClass", "0" },
        { "bDeviceProtocol", "0" },
        { "functions", "mass_storage,adb" },
        { "f_mass_storage/lun/ro", "0" },
        { "f_mass_storage/lun/nofua", "0" },
        { "f_mass_storage/lun/file", "" },
        { "enable", "1" },
    };
    for (size_t i = 0; i < sizeof(usb_cfg) / sizeof(usb_cfg[0]); i++) {
        char path[96];
        snprintf(path, sizeof(path), "/sys/class/android_usb/android0/%s", usb_cfg[i][0]);
        if (write_str(path, usb_cfg[i][1]) < 0) {
            char buf[160];
            snprintf(buf, sizeof(buf), "USB write %s=%s failed: errno=%d", usb_cfg[i][0], usb_cfg[i][1], errno);
            klog(buf);
        }
    }
    write_str("/sys/bus/platform/devices/6a00000.ssusb/mode", "peripheral");

    if (access("/sbin/kurogane-adbd", X_OK) == 0) {
        pid_t p = fork();
        if (p == 0) {
            execl("/sbin/kurogane-adbd", "kurogane-adbd", NULL);
            klog("exec /sbin/kurogane-adbd failed");
            _exit(127);
        }
        klog("Native /sbin/kurogane-adbd launched (0fce:51ed)");
    }
}

static void mknod_from_sys_class(const char *sys_dir, const char *dev_dir, mode_t type_mode) {
    DIR *d = opendir(sys_dir);
    if (!d) return;
    mkdir(dev_dir, 0755);
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char sysdev[256], devpath[256], buf[64] = {0};
        snprintf(sysdev, sizeof(sysdev), "%s/%.64s/dev", sys_dir, de->d_name);
        int fd = open(sysdev, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            unsigned int maj = 0, min = 0;
            if (sscanf(buf, "%u:%u", &maj, &min) == 2) {
                snprintf(devpath, sizeof(devpath), "%s/%.64s", dev_dir, de->d_name);
                mknod(devpath, type_mode, makedev(maj, min));
            }
        }
    }
    closedir(d);
}

static void setup_sound_and_sd(void) {
    /* Populate /dev/snd for WCD9335 Tasha DAC (controlC0, pcmC0D*p) */
    mknod_from_sys_class("/sys/class/sound", "/dev/snd", S_IFCHR | 0666);
    /* Populate /dev/ttyHS0 for BCM4359 Bluetooth UART */
    mknod_from_sys_class("/sys/class/tty", "/dev", S_IFCHR | 0660);

    /* Populate /dev/block/mmcblk* and mount SD card at /mnt/sd (vfat/ext4, rw) */
    mkdir("/dev/block", 0755);
    mkdir("/mnt", 0755);
    mkdir("/mnt/sd", 0755);
    mknod_from_sys_class("/sys/class/block", "/dev/block", S_IFBLK | 0660);
    const char *sd_devs[] = { "/dev/block/mmcblk0p1", "/dev/block/mmcblk1p1", "/dev/block/mmcblk0", NULL };
    int mounted = 0;
    for (int i = 0; sd_devs[i] && !mounted; i++) {
        if (access(sd_devs[i], F_OK) != 0) continue;
        if (mount(sd_devs[i], "/mnt/sd", "vfat", 0, "utf8,shortname=mixed") == 0 ||
            mount(sd_devs[i], "/mnt/sd", "vfat", 0, NULL) == 0 ||
            mount(sd_devs[i], "/mnt/sd", "ext4", 0, NULL) == 0) {
            mounted = 1;
            klog("SD card mounted at /mnt/sd");
            unlink("/mnt/sd/kurogane-boot/.boot_pending");
        }
    }
    if (!mounted) {
        klog("SD card not mounted yet (will retry from UI once sdhci probes)");
    }
}

static void start_hwkey_reboot_daemon(void) {
    /* Hardware-button clean return to stock (works even without touch!):
     *   - Hold VOLUME DOWN for 2 seconds, OR
     *   - Press CAMERA button 3 times within 3 seconds
     */
    if (fork() != 0) return;
    sleep(3);
    mknod_from_sys_class("/sys/class/input", "/dev/input", S_IFCHR | 0660);

    int fds[16];
    int nfds = 0;
    DIR *d = opendir("/dev/input");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL && nfds < 16) {
            if (strncmp(de->d_name, "event", 5) != 0) continue;
            char path[128];
            snprintf(path, sizeof(path), "/dev/input/%.64s", de->d_name);
            int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) continue;
            char name[96] = {0};
            ioctl(fd, EVIOCGNAME(sizeof(name)), name);
            if (strstr(name, "key") || strstr(name, "gpio") || strstr(name, "pwr") || strstr(name, "qpnp")) {
                fds[nfds++] = fd;
            } else {
                close(fd);
            }
        }
        closedir(d);
    }
    if (nfds == 0) _exit(0);

    struct pollfd pfds[16];
    for (int i = 0; i < nfds; i++) { pfds[i].fd = fds[i]; pfds[i].events = POLLIN; }

    int cam_presses = 0;
    time_t cam_first = 0;

    while (1) {
        int rc = poll(pfds, nfds, 250);
        time_t now = time(NULL);
        if (rc <= 0) continue;
        for (int i = 0; i < nfds; i++) {
            if (!(pfds[i].revents & POLLIN)) continue;
            struct input_event ev;
            while (read(fds[i], &ev, sizeof(ev)) == sizeof(ev)) {
                if (ev.type != EV_KEY) continue;
                /* Press CAMERA shutter button 3 times within 3s -> clean reboot to stock!
                 * (Volume Up/Down are dedicated to Kurogane OS volume control in kurogane-ui) */
                if ((ev.code == KEY_CAMERA || ev.code == KEY_CAMERA_FOCUS) && ev.value == 1) {
                    if (cam_presses == 0 || (now - cam_first > 3)) {
                        cam_presses = 1; cam_first = now;
                    } else {
                        cam_presses++;
                        if (cam_presses >= 3) {
                            klog("HWKEY: Camera pressed 3x -> clean reboot to stock!");
                            sync();
                            reboot(LINUX_REBOOT_CMD_RESTART);
                        }
                    }
                }
            }
        }
    }
    _exit(0);
}

static int read_cmdline_autotest_sec(void) {
    FILE *f = fopen("/proc/cmdline", "r");
    if (!f) return 0;
    char buf[2048] = {0};
    (void)fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    char *p = strstr(buf, "kurogane_autotest=");
    if (!p) return 0;
    int sec = atoi(p + 18);
    return (sec > 15 && sec <= 600) ? sec : 0;
}

static void start_autotest_daemon(int sec) {
    if (sec <= 0) return;
    if (fork() != 0) return;
    char msg[256];
    snprintf(msg, sizeof(msg), "WOS-AUTOTEST: armed for %ds", sec);
    klog(msg);
    sleep(15);

    /* Refresh /dev/snd and report complete hardware probe to /dev/kmsg (E12 readable!) */
    mknod_from_sys_class("/sys/class/sound", "/dev/snd", S_IFCHR | 0666);
    int has_ctl = (access("/dev/snd/controlC0", F_OK) == 0);
    int has_pcm = (access("/dev/snd/pcmC0D0p", F_OK) == 0);
    int has_bt  = (access("/dev/ttyHS0", F_OK) == 0);

    char usb_st[48] = "na", h2w_st[16] = "na";
    FILE *uf = fopen("/sys/class/android_usb/android0/state", "r");
    if (uf) { if (fgets(usb_st, sizeof(usb_st), uf)) usb_st[strcspn(usb_st, "\r\n")] = 0; fclose(uf); }
    FILE *hf = fopen("/sys/class/switch/h2w/state", "r");
    if (hf) { if (fgets(h2w_st, sizeof(h2w_st), hf)) h2w_st[strcspn(h2w_st, "\r\n")] = 0; fclose(hf); }

    snprintf(msg, sizeof(msg), "WOS-TEST: ctl=%d pcm0=%d bt_tty=%d usb=%s h2w=%s",
             has_ctl, has_pcm, has_bt, usb_st, h2w_st);
    klog(msg);

    if (sec > 15) sleep((unsigned int)(sec - 15));
    klog("WOS-AUTOTEST: timer expired -> clean reboot to stock");
    sync();
    reboot(LINUX_REBOOT_CMD_RESTART);
    _exit(0);
}

static void boost_cpu_performance(void) {
    /* Lock cpu0 to max Kryo frequency for instant 60fps UI responsiveness */
    write_str("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "performance");
    write_str("/sys/devices/system/cpu/cpu0/cpufreq/scaling_min_freq", "1593600");
    klog("CPU0 governor set to performance");
}

static void load_wlan_module_async(void) {
    pid_t p = fork();
    if (p == 0) {
        /* Enable pci_msm debug_mask=1 so handle_aer_irq logs exact AER registers */
        write_str("/sys/module/pci_msm/parameters/debug_mask", "1");
        int fd = open("/kexec-modules/wlan.ko", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            long rc = syscall(SYS_finit_module, fd,
                "firmware_path=/system/etc/firmware/wlan/bcmdhd/fw_bcmdhd.bin", 0);
            close(fd);
            if (rc == 0 || errno == EEXIST) {
                chmod("/sys/module/wlan/parameters/firmware_path", 0666);
                chmod("/sys/module/wlan/parameters/nvram_path", 0666);
                klog("wlan.ko loaded early (Trial #423 path)");
            } else {
                klog("wlan.ko early finit_module failed");
            }
        }
        _exit(0);
    }
}

int main(void) {
    mkdir("/proc", 0755);
    mkdir("/sys", 0755);
    mkdir("/dev", 0755);
    mkdir("/tmp", 0777);
    mkdir("/run", 0755);
    mkdir("/etc", 0755);
    mkdir("/system", 0755);
    mkdir("/system/bin", 0755);

    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    /* Eliminate the 60-second userspace firmware_class timeout (clearpad_post_probe
     * calls request_firmware() with no ueventd helper -> 1s instead of 60s!). */
    write_str("/sys/class/firmware/timeout", "1");
    /* CONFIG_DEVTMPFS is not set in Sony 3.18 kernel -> tmpfs + mknod! */
    mount("tmpfs", "/dev", "tmpfs", MS_NOSUID, "mode=0755");
    mkdir("/dev/pts", 0755);
    mkdir("/dev/input", 0755);
    mkdir("/dev/graphics", 0755);
    mknod("/dev/null",         S_IFCHR | 0666, makedev(1, 3));
    mknod("/dev/zero",         S_IFCHR | 0666, makedev(1, 5));
    mknod("/dev/random",       S_IFCHR | 0666, makedev(1, 8));
    mknod("/dev/urandom",      S_IFCHR | 0666, makedev(1, 9));
    mknod("/dev/kmsg",         S_IFCHR | 0600, makedev(1, 11));
    mknod("/dev/tty",          S_IFCHR | 0666, makedev(5, 0));
    mknod("/dev/ptmx",         S_IFCHR | 0666, makedev(5, 2));
    mknod("/dev/fb0",          S_IFCHR | 0600, makedev(29, 0));
    mknod("/dev/graphics/fb0", S_IFCHR | 0600, makedev(29, 0));
    mount("devpts", "/dev/pts", "devpts", 0, NULL);
    mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);
    mount("tmpfs", "/tmp", "tmpfs", 0, NULL);
    mount("tmpfs", "/run", "tmpfs", 0, NULL);

    klog("=== KUROGANE OS v1.0 BOOTING (touch fd held + USB pre-ep0 config) ===");

    boost_cpu_performance();
    setup_sound_and_sd();
    setup_usb_adb();
    load_wlan_module_async();
    start_hwkey_reboot_daemon();
    start_autotest_daemon(read_cmdline_autotest_sec());

    /* Launch native Kurogane OS UI with 2-second SD hot-swap support!
     * If /mnt/sd/kurogane-bin/kurogane-ui exists, copy to /tmp/kurogane-ui (0755) and exec it
     * so future UI/audio updates need ZERO reboot back to stock Android! */
    while (1) {
        const char *ui_bin = "/bin/kurogane-ui";
        struct stat st;
        if (stat("/mnt/sd/kurogane-bin/kurogane-ui", &st) == 0 && st.st_size > 32768) {
            int in = open("/mnt/sd/kurogane-bin/kurogane-ui", O_RDONLY | O_CLOEXEC);
            int out = (in >= 0) ? open("/tmp/kurogane-ui", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755) : -1;
            if (in >= 0 && out >= 0) {
                unsigned char buf[32768]; ssize_t rn;
                while ((rn = read(in, buf, sizeof(buf))) > 0) (void)write(out, buf, (size_t)rn);
                close(out); close(in);
                chmod("/tmp/kurogane-ui", 0755);
                ui_bin = "/tmp/kurogane-ui";
                klog("Hot-swap: launching /tmp/kurogane-ui from SD kurogane-bin/");
            } else {
                if (in >= 0) close(in);
                if (out >= 0) close(out);
            }
        }
        pid_t ui = fork();
        if (ui == 0) {
            execl(ui_bin, "kurogane-ui", NULL);
            execl("/bin/kurogane-ui", "kurogane-ui", NULL);
            _exit(127);
        }
        if (ui > 0) {
            int wst = 0;
            waitpid(ui, &wst, 0);
            klog("kurogane-ui exited, restarting in 1s");
        }
        sleep(1);
    }
    return 0;
}
