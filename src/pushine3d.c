/*
 * pushine3d: makes a Maschine+ behave like an Ableton Push 3 towards Ableton Live 12, over the USB OTG port.
 *
 * The USB gadget (push3-gadget.sh) has two functions:
 *   - a FunctionFS function, served here: interface 0, vendor class, bulk OUT 0x01 and bulk IN 0x81. Live's Push3
 *     helper sends the display frames on it, and its handshake (system info, firmware versions).
 *   - the kernel's MIDI function (f_midi), three ports (Live, User, External). Its ALSA raw MIDI device carries the
 *     controls to Live and Live's messages to the device.
 *
 * Threads:
 *   ep0       FunctionFS events (bind, enable, disable)
 *   display   bulk OUT: frames to the framebuffer, handshake commands answered on bulk IN
 *   panel     the Maschine+ panel's HID reports to surface.c, LED reports from it
 *   midi      MIDI from Live: identity request and SysEx queries answered here, lights to surface.c
 *
 * What Live 12.4 expects from a Push 3:
 *   - device descriptor: idVendor 0x2982, idProduct 0x1969, bDeviceClass 0xEF ("rev B")
 *   - CoreMIDI model "Ableton Push 3" (the USB product string). The first source is the Live port.
 *   - bulk handshake: 16-byte requests F8 F8 13 13 <cmd> 00 00 00 <arg u32> 00.., 40-byte replies
 *   - display: 16-byte header FF CC AA 88 0.., then 160 lines of 2048 bytes (960 px BGR565 + 128 padding),
 *     XORed with E7 F3 E7 FF
 */
#define _GNU_SOURCE
#include <alsa/asoundlib.h>
#include <dirent.h>
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/fb.h>
#include <linux/usb/ch9.h>
#include <linux/usb/functionfs.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "pushine3.h"

/* ------------------------------------------------------------------------------------------------------------ */
/* Settings */

static const char *ffs_dir = "/dev/ffs-push3";
static const char *midi_dev = "hw:Push3,0,0";
static double knob_scale = 0.5;       /* MIDI steps per panel knob step */
int verbose;
static atomic_int running = 1, exit_status;
static pthread_t t_signal;

void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/*
 * Stops the daemon with exit status 1, so that systemd restarts it. For a lost device: a retry in place cannot
 * help.
 */
static void fail(const char *what, int err)
{
    LOG("%s: %s: stopping", what, strerror(err));
    exit_status = 1;
    running = 0;
    pthread_kill(t_signal, SIGUSR1);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Identity of the emulated Push 3 */

/* The firmware this Live ships (Push3.app/Contents/Resources/python/Push2/firmware/push3/push3_fw_1.5.4) */
#define FW_PACKAGE_MAJOR 1
#define FW_PACKAGE_MINOR 5
#define FW_PACKAGE_BUILD 4
#define XMOS_MAJOR 1
#define XMOS_MINOR 0
#define XMOS_BUILD 91
#define BOARD_REVISION 2
static uint32_t serial_number = 0x004d2b33;   /* "M+3" */

/* ------------------------------------------------------------------------------------------------------------ */
/* MIDI to and from Live */

static snd_rawmidi_t *midi_in, *midi_out;

/*
 * midi_send() only queues: a stalled host never blocks a caller. The writer thread empties the
 * queue into the non-blocking ALSA port. When the queue is full, midi_send() drops the whole message.
 */
static pthread_mutex_t midi_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t midi_cond = PTHREAD_COND_INITIALIZER;
static uint8_t midi_q[1 << 16];
static size_t midi_head, midi_tail;           /* only grow; index into midi_q modulo its size */
static unsigned midi_dropped;
enum { MIDI_STALE_MS = 200 };                 /* output that the host has not taken for this long is dropped */

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* Drops the queued output: old controls must not reach Live after the host comes back */
static void midi_flush(void)
{
    pthread_mutex_lock(&midi_lock);
    if (midi_head != midi_tail)
        LOG("midi: %zu bytes that the host did not take dropped", midi_head - midi_tail);
    midi_tail = midi_head;
    pthread_mutex_unlock(&midi_lock);
}

void midi_send(const uint8_t *data, size_t len)
{
    if (!midi_out)
        return;
    pthread_mutex_lock(&midi_lock);
    if (midi_head - midi_tail + len > sizeof midi_q) {
        midi_dropped++;
    } else {
        for (size_t i = 0; i < len; i++)
            midi_q[(midi_head + i) % sizeof midi_q] = data[i];
        midi_head += len;
        pthread_cond_signal(&midi_cond);
    }
    pthread_mutex_unlock(&midi_lock);
}

static void *midi_writer_thread(void *arg)
{
    (void)arg;
    uint8_t chunk[512];
    unsigned dropped_logged = 0;
    uint64_t progress = monotonic_ms();
    while (running) {
        pthread_mutex_lock(&midi_lock);
        if (midi_head == midi_tail) {
            struct timespec t;
            clock_gettime(CLOCK_REALTIME, &t);
            t.tv_nsec += 100000000;
            if (t.tv_nsec >= 1000000000) {
                t.tv_sec++;
                t.tv_nsec -= 1000000000;
            }
            pthread_cond_timedwait(&midi_cond, &midi_lock, &t);
        }
        size_t n = midi_head - midi_tail;
        if (n > sizeof chunk)
            n = sizeof chunk;
        for (size_t i = 0; i < n; i++)
            chunk[i] = midi_q[(midi_tail + i) % sizeof midi_q];
        unsigned dropped = midi_dropped;
        pthread_mutex_unlock(&midi_lock);

        if (dropped != dropped_logged) {
            LOG("midi: the host does not read, %u messages dropped", dropped - dropped_logged);
            dropped_logged = dropped;
        }
        uint64_t now = monotonic_ms();
        if (!n) {
            progress = now;
            continue;
        }
        if (now - progress > MIDI_STALE_MS) {
            midi_flush();
            progress = now;
            continue;
        }
        ssize_t w = snd_rawmidi_write(midi_out, chunk, n);
        if (w == -EAGAIN) {
            usleep(1000);
            continue;
        }
        if (w == -ENODEV) {
            fail("midi write", ENODEV);
            break;
        }
        if (w < 0) {
            DBG("midi write: %s", snd_strerror((int)w));
            usleep(10000);
            continue;
        }
        pthread_mutex_lock(&midi_lock);
        if (midi_head - midi_tail >= (size_t)w)       /* not flushed meanwhile */
            midi_tail += (size_t)w;
        pthread_mutex_unlock(&midi_lock);
        progress = now;
    }
    return NULL;
}

static void send_identity_reply(void)
{
    uint8_t m[] = {
        0xF0, 0x7E, 0x01, 0x06, 0x02,
        0x00, 0x21, 0x1D, 0x69, 0x32, 0x03, 0x00,            /* Ableton, Push 3 */
        XMOS_MAJOR, XMOS_MINOR, XMOS_BUILD & 0x7f, (XMOS_BUILD >> 7) & 0x7f,
        serial_number & 0x7f, (serial_number >> 7) & 0x7f, (serial_number >> 14) & 0x7f,
        (serial_number >> 21) & 0x7f, (serial_number >> 28) & 0x7f,
        BOARD_REVISION,
        0xF7,
    };
    LOG("identity request: replying as Push 3, firmware %d.%d.%d", XMOS_MAJOR, XMOS_MINOR, XMOS_BUILD);
    midi_send(m, sizeof m);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* The Maschine+ panel: HID over usbfs */

enum {
    REPORT_CONTROLS = 0x01, REPORT_PADS = 0x02, REPORT_LEDS_1 = 0x80, REPORT_LEDS_2 = 0x81, REPORT_COMMAND = 0xF4,
    NUM_BUTTONS = 80, ENCODER_OFFSET = 10, KNOBS_OFFSET = 11, NUM_KNOBS = 8, KNOB_STEPS = 1000,
    STRIP_OFFSET = 29,          /* first finger, 16 bit; 0 = not touched */
};

static int panel_fd = -1;
static int panel_iface, panel_ep_in, panel_ep_out;

/* The LED state from surface.c. The LED thread writes it to the panel. */
static uint8_t leds[NUM_LEDS];
static int leds_dirty = 1;
static pthread_mutex_t leds_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t leds_cond = PTHREAD_COND_INITIALIZER;

static int read_sysfs_hex(const char *path, int *value)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    int ok = fscanf(f, "%x", value) == 1;
    fclose(f);
    return ok ? 0 : -1;
}

static int read_sysfs_int(const char *path, int *value)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    int ok = fscanf(f, "%d", value) == 1;
    fclose(f);
    return ok ? 0 : -1;
}

static int read_sysfs_str(const char *path, char *buf, size_t len)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    if (!fgets(buf, (int)len, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    buf[strcspn(buf, "\n")] = 0;
    return 0;
}

static int panel_open(void)
{
    DIR *d = opendir("/sys/bus/usb/devices");
    if (!d)
        return -1;
    struct dirent *e;
    char dev[256] = "", path[1024];
    while ((e = readdir(d))) {
        int vid, pid;
        snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/idVendor", e->d_name);
        if (read_sysfs_hex(path, &vid))
            continue;
        snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/idProduct", e->d_name);
        if (read_sysfs_hex(path, &pid))
            continue;
        if (vid == 0x17cc && pid == 0x1820) {
            snprintf(dev, sizeof dev, "%s", e->d_name);
            break;
        }
    }
    closedir(d);
    if (!dev[0]) {
        static int logged;
        if (!logged++)
            LOG("no Maschine+ panel (USB 17cc:1820) yet");
        return -1;
    }

    /* The HID interface and its interrupt endpoints */
    d = opendir("/sys/bus/usb/devices");
    if (!d)
        return -1;
    int found = 0;
    while (!found && (e = readdir(d))) {
        size_t n = strlen(dev);
        if (strncmp(e->d_name, dev, n) || e->d_name[n] != ':')
            continue;
        int cls;
        snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/bInterfaceClass", e->d_name);
        if (read_sysfs_hex(path, &cls) || cls != 3)
            continue;
        snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/bInterfaceNumber", e->d_name);
        if (read_sysfs_hex(path, &panel_iface))
            continue;
        char ifdir[512];
        snprintf(ifdir, sizeof ifdir, "/sys/bus/usb/devices/%s", e->d_name);
        DIR *id = opendir(ifdir);
        if (!id)
            continue;
        struct dirent *ee;
        while ((ee = readdir(id))) {
            if (strncmp(ee->d_name, "ep_", 3))
                continue;
            char type[32];
            snprintf(path, sizeof path, "%s/%s/type", ifdir, ee->d_name);
            if (read_sysfs_str(path, type, sizeof type) || strcmp(type, "Interrupt"))
                continue;
            int addr;
            snprintf(path, sizeof path, "%s/%s/bEndpointAddress", ifdir, ee->d_name);
            if (read_sysfs_hex(path, &addr))
                continue;
            if (addr & 0x80)
                panel_ep_in = addr;
            else
                panel_ep_out = addr;
        }
        closedir(id);
        found = 1;
    }
    closedir(d);
    if (!found || !panel_ep_in || !panel_ep_out) {
        LOG("the panel has no HID interface with interrupt endpoints");
        return -1;
    }

    int bus, devnum;
    snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/busnum", dev);
    if (read_sysfs_int(path, &bus))
        return -1;
    snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/devnum", dev);
    if (read_sysfs_int(path, &devnum))
        return -1;
    snprintf(path, sizeof path, "/dev/bus/usb/%03d/%03d", bus, devnum);
    panel_fd = open(path, O_RDWR);
    if (panel_fd < 0) {
        LOG("open %s: %s", path, strerror(errno));
        return -1;
    }
    struct usbdevfs_disconnect_claim claim = { .interface = (unsigned)panel_iface,
                                               .flags = USBDEVFS_DISCONNECT_CLAIM_EXCEPT_DRIVER };
    strcpy(claim.driver, "usbfs");
    if (ioctl(panel_fd, USBDEVFS_DISCONNECT_CLAIM, &claim) < 0) {
        LOG("claim the panel's HID interface: %s (is the demo or Maschine running?)", strerror(errno));
        close(panel_fd);
        panel_fd = -1;
        return -1;
    }
    LOG("panel %s, HID interface %d, endpoints 0x%02x 0x%02x", path, panel_iface, panel_ep_in, panel_ep_out);
    return 0;
}

static int panel_write_report(uint8_t id, const uint8_t *payload, size_t len)
{
    uint8_t buf[128];
    buf[0] = id;
    memcpy(buf + 1, payload, len);
    struct usbdevfs_bulktransfer t = { .ep = (unsigned)panel_ep_out, .len = (unsigned)(len + 1),
                                       .timeout = 1000, .data = buf };
    return ioctl(panel_fd, USBDEVFS_BULK, &t);
}

/*
 * Panel input: one interrupt IN URB stays submitted, and poll() tells when it completes. A URB canceled at a
 * timeout could lose a report, and a lost pad release leaves a note on.
 */
static struct usbdevfs_urb in_urb;
static uint8_t in_buf[64];
static int in_submitted;

static int panel_submit_in(void)
{
    memset(&in_urb, 0, sizeof in_urb);
    in_urb.type = USBDEVFS_URB_TYPE_INTERRUPT;
    in_urb.endpoint = (unsigned char)panel_ep_in;
    in_urb.buffer = in_buf;
    in_urb.buffer_length = sizeof in_buf;
    in_submitted = ioctl(panel_fd, USBDEVFS_SUBMITURB, &in_urb) == 0;
    return in_submitted ? 0 : -1;
}

/*
 * Waits up to timeout_ms for a report. Returns its length, 0 for no report in time, or -1 with errno set. errno
 * ENODEV: the panel is gone.
 */
static int panel_read_report(uint8_t *buf, size_t len, int timeout_ms)
{
    if (!in_submitted && panel_submit_in())
        return -1;
    struct pollfd pfd = { .fd = panel_fd, .events = POLLOUT };
    int r = poll(&pfd, 1, timeout_ms);
    if (r <= 0)
        return r < 0 && errno != EINTR ? -1 : 0;
    struct usbdevfs_urb *done;
    if (ioctl(panel_fd, USBDEVFS_REAPURBNDELAY, &done) < 0)
        return errno == EAGAIN ? 0 : -1;
    in_submitted = 0;
    int status = done->status, n = done->actual_length;
    if (status) {
        errno = -status;
        return -1;
    }
    if ((size_t)n > len)
        n = (int)len;
    memcpy(buf, in_buf, (size_t)n);
    if (panel_submit_in() && errno == ENODEV)
        return -1;
    return n;
}

static void panel_close(void)
{
    if (panel_fd < 0)
        return;
    if (in_submitted) {
        struct usbdevfs_urb *done;
        ioctl(panel_fd, USBDEVFS_DISCARDURB, &in_urb);
        ioctl(panel_fd, USBDEVFS_REAPURB, &done);
        in_submitted = 0;
    }
    uint8_t off[NUM_LEDS] = { 0 };
    panel_write_report(REPORT_LEDS_1, off, LED_REPORT_SPLIT);
    panel_write_report(REPORT_LEDS_2, off + LED_REPORT_SPLIT, NUM_LEDS - LED_REPORT_SPLIT);
    unsigned iface = (unsigned)panel_iface;
    ioctl(panel_fd, USBDEVFS_RELEASEINTERFACE, &iface);
    struct usbdevfs_ioctl cmd = { .ifno = panel_iface, .ioctl_code = USBDEVFS_CONNECT, .data = NULL };
    ioctl(panel_fd, USBDEVFS_IOCTL, &cmd);
    close(panel_fd);
    panel_fd = -1;
}

void set_leds(const uint8_t l[NUM_LEDS])
{
    pthread_mutex_lock(&leds_lock);
    if (memcmp(leds, l, sizeof leds)) {
        memcpy(leds, l, sizeof leds);
        leds_dirty = 1;
        pthread_cond_signal(&leds_cond);
    }
    pthread_mutex_unlock(&leds_lock);
}

/* Writes the LEDs when they change, at most every 10 ms. Input never waits for an LED write. */
static void *led_thread(void *arg)
{
    (void)arg;
    uint8_t copy[NUM_LEDS];
    while (running) {
        pthread_mutex_lock(&leds_lock);
        if (!leds_dirty) {
            struct timespec t;
            clock_gettime(CLOCK_REALTIME, &t);
            t.tv_nsec += 100000000;
            if (t.tv_nsec >= 1000000000) {
                t.tv_sec++;
                t.tv_nsec -= 1000000000;
            }
            pthread_cond_timedwait(&leds_cond, &leds_lock, &t);
        }
        int dirty = leds_dirty;
        memcpy(copy, leds, sizeof copy);
        leds_dirty = 0;
        pthread_mutex_unlock(&leds_lock);
        if (!dirty || !running)
            continue;
        if (panel_write_report(REPORT_LEDS_1, copy, LED_REPORT_SPLIT) < 0 ||
            panel_write_report(REPORT_LEDS_2, copy + LED_REPORT_SPLIT, NUM_LEDS - LED_REPORT_SPLIT) < 0) {
            int err = errno;
            if (err == ENODEV) {
                fail("panel LED write", err);
                break;
            }
            DBG("panel LED write: %s", strerror(err));
            pthread_mutex_lock(&leds_lock);
            leds_dirty = 1;                   /* again, after the pause below */
            pthread_mutex_unlock(&leds_lock);
            usleep(50000);
        }
        usleep(10000);
    }
    return NULL;
}

static void *panel_thread(void *arg)
{
    (void)arg;
    uint8_t buf[64];
    uint8_t buttons[10] = { 0 };
    int knob_pos[NUM_KNOBS];
    double knob_acc[NUM_KNOBS] = { 0 };
    int have_controls = 0, encoder_pos = 0, strip_pos = 0;

    static const uint8_t standalone[32] = { 0x01, 0x40, 0x02 };
    panel_write_report(REPORT_COMMAND, standalone, sizeof standalone);
    surface_start();

    enum { TICK_MS = 20 };
    uint64_t next_tick = monotonic_ms();
    while (running) {
        uint64_t now = monotonic_ms();
        if (now >= next_tick) {
            surface_tick();
            next_tick = now - next_tick < TICK_MS ? next_tick + TICK_MS : now + TICK_MS;
        }
        int n = panel_read_report(buf, sizeof buf, (int)(next_tick - now < TICK_MS ? next_tick - now : TICK_MS));
        if (n < 0) {
            if (errno == ENODEV || errno == ESHUTDOWN) {
                fail("panel read", errno);
                break;
            }
            LOG("panel read: %s", strerror(errno));
            usleep(100000);
            continue;
        }
        if (n < 1)
            continue;
        if (buf[0] == REPORT_CONTROLS && n >= 1 + STRIP_OFFSET + 2) {
            const uint8_t *r = buf + 1;
            /*
             * The panel reports only changes, so the first report can already carry a press. Buttons start
             * released, and the loop below sends the presses of the first report too. Knobs and the encoder
             * report positions, and the first report gives their start.
             */
            if (!have_controls) {
                for (int k = 0; k < NUM_KNOBS; k++)
                    knob_pos[k] = r[KNOBS_OFFSET + 2 * k] | r[KNOBS_OFFSET + 2 * k + 1] << 8;
                encoder_pos = r[ENCODER_OFFSET] & 0x0f;
                have_controls = 1;
            }
            for (int b = 0; b < NUM_BUTTONS; b++) {
                int was = buttons[b / 8] >> (b % 8) & 1, is = r[b / 8] >> (b % 8) & 1;
                if (was != is)
                    surface_button(b, is);
            }
            memcpy(buttons, r, 10);
            /* Knob positions wrap at 1000. The knobs send relative steps, scaled by knob_scale. */
            for (int k = 0; k < NUM_KNOBS; k++) {
                int pos = r[KNOBS_OFFSET + 2 * k] | r[KNOBS_OFFSET + 2 * k + 1] << 8;
                int delta = pos - knob_pos[k];
                knob_pos[k] = pos;
                if (delta > KNOB_STEPS / 2)
                    delta -= KNOB_STEPS;
                else if (delta < -KNOB_STEPS / 2)
                    delta += KNOB_STEPS;
                if (!delta)
                    continue;
                knob_acc[k] += delta * knob_scale;
                int steps = (int)knob_acc[k];
                if (!steps)
                    continue;
                knob_acc[k] -= steps;
                surface_knob(k, steps);
            }
            /* The 4-D encoder position wraps at 16 */
            int enc = r[ENCODER_OFFSET] & 0x0f;
            int ed = enc - encoder_pos;
            encoder_pos = enc;
            if (ed > 8)
                ed -= 16;
            else if (ed < -8)
                ed += 16;
            if (ed)
                surface_encoder(ed);
            int strip = r[STRIP_OFFSET] | r[STRIP_OFFSET + 1] << 8;
            if (strip != strip_pos) {
                strip_pos = strip;
                DBG("strip %d", strip);
                surface_strip(strip);
            }
        } else if (buf[0] == REPORT_PADS) {
            for (int i = 1; i + 2 < n; i += 3) {
                int pad = buf[i], kind = buf[i + 1] >> 4, value = (buf[i + 1] & 0x0f) << 8 | buf[i + 2];
                if (!pad && !kind && !value)
                    break;
                surface_pad(pad, kind, value);
            }
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* MIDI from Live */

static void on_sysex(const uint8_t *m, size_t len)
{
    if (verbose || len < 64) {
        char hex[3 * 64 + 8];
        size_t o = 0;
        for (size_t i = 0; i < len && i < 64; i++)
            o += (size_t)snprintf(hex + o, sizeof hex - o, "%02X ", m[i]);
        DBG("<- sysex (%zu) %s%s", len, hex, len > 64 ? "..." : "");
    }
    /* Universal identity request: F0 7E <device> 06 01 F7 */
    if (len >= 6 && m[1] == 0x7E && m[3] == 0x06 && m[4] == 0x01) {
        /* Live asks once per session, also when it restarts on the same USB connection */
        surface_reset();
        send_identity_reply();
        return;
    }
    /* Ableton: F0 00 21 1D 01 01 <command> ... */
    if (len >= 8 && m[1] == 0x00 && m[2] == 0x21 && m[3] == 0x1D && m[4] == 0x01 && m[5] == 0x01) {
        uint8_t cmd = m[6];
        surface_live_sysex(m, len);
        switch (cmd) {
        case 0x07: {      /* get LED brightness */
            uint8_t r[] = { 0xF0, 0x00, 0x21, 0x1D, 0x01, 0x01, 0x07, 127, 0xF7 };
            midi_send(r, sizeof r);
            break;
        }
        case 0x09: {      /* get display brightness */
            uint8_t r[] = { 0xF0, 0x00, 0x21, 0x1D, 0x01, 0x01, 0x09, 0x7f, 0x01, 0xF7 };
            midi_send(r, sizeof r);
            break;
        }
        case 0x42: {      /* firmware update results: polled until byte 1 of the value is not 0..3 (updating) */
            uint8_t r[] = { 0xF0, 0x00, 0x21, 0x1D, 0x01, 0x01, 0x42, 0x05, 0x05, 0xF7 };
            midi_send(r, sizeof r);
            break;
        }
        default:
            break;
        }
    }
}

static void *midi_thread(void *arg)
{
    (void)arg;
    uint8_t buf[256];
    uint8_t sysex[16384];
    size_t sx = 0;
    int in_sysex = 0;
    uint8_t status = 0, data[2];
    int nd = 0;
    while (running) {
        ssize_t n = snd_rawmidi_read(midi_in, buf, sizeof buf);
        if (n == -EAGAIN) {
            usleep(1000);
            continue;
        }
        if (n == -ENODEV) {
            fail("midi read", ENODEV);
            break;
        }
        if (n < 0) {
            LOG("midi read: %s", snd_strerror((int)n));
            usleep(100000);
            continue;
        }
        for (ssize_t i = 0; i < n; i++) {
            uint8_t b = buf[i];
            if (b >= 0xF8)
                continue;              /* real time (clock, start, stop), also inside SysEx */
            if (b == 0xF0) {
                in_sysex = 1;
                sx = 0;
                sysex[sx++] = b;
                continue;
            }
            if (in_sysex) {
                if (sx < sizeof sysex)
                    sysex[sx++] = b;
                if (b == 0xF7) {
                    in_sysex = 0;
                    on_sysex(sysex, sx);
                } else if (b & 0x80) {
                    in_sysex = 0;      /* aborted */
                } else {
                    continue;
                }
                if (b == 0xF7)
                    continue;
            }
            if (b & 0x80) {
                status = b;
                nd = 0;
                continue;
            }
            if (!status)
                continue;
            data[nd++] = b;
            int need = ((status & 0xF0) == 0xC0 || (status & 0xF0) == 0xD0) ? 1 : 2;
            if (nd < need)
                continue;
            nd = 0;
            surface_live_message(status, data[0], data[1]);
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Display: Push frames to the Maschine+ framebuffer */

enum { PUSH_W = 960, PUSH_LINE = 2048, PUSH_FRAME = PUSH_H * PUSH_LINE };

uint32_t *fb;
int fb_w, fb_h, fb_stride;                /* stride in pixels */
int fb_y0;
/* Frames from Live. The display thread fills rx, and render_frame() swaps rx and frame under fb_lock. */
static uint8_t frame_bufs[2][PUSH_FRAME];
static uint8_t *frame = frame_bufs[0], *rx = frame_bufs[1];
static uint32_t shown[PUSH_H][PUSH_W];
static void draw_placeholder(void);
static unsigned long frames_shown;

/*
 * fb_lock serializes the Push area of the framebuffer between the display thread and display_hold(). While
 * fb_held is set, the display thread keeps the frames from Live but does not draw them.
 */
static pthread_mutex_t fb_lock = PTHREAD_MUTEX_INITIALIZER;
static int fb_held, frame_valid;

static int find_fb(const char *name, char *dev, size_t len)
{
    for (int i = 0; i < 8; i++) {
        char path[64], n[64];
        snprintf(path, sizeof path, "/sys/class/graphics/fb%d/name", i);
        if (read_sysfs_str(path, n, sizeof n))
            continue;
        if (!strcmp(n, name)) {
            snprintf(dev, len, "/dev/fb%d", i);
            return 0;
        }
    }
    return -1;
}

static int fb_open(void)
{
    char dev[32];
    if (find_fb("ni_mh1071_displ", dev, sizeof dev)) {
        LOG("no framebuffer in the single layout (ni_mh1071_displ): run push3-gadget.sh start, or "
            "modprobe ni_mh1071_display layout=single");
        return -1;
    }
    int fd = open(dev, O_RDWR);
    if (fd < 0) {
        LOG("open %s: %s", dev, strerror(errno));
        return -1;
    }
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &var) || ioctl(fd, FBIOGET_FSCREENINFO, &fix)) {
        LOG("framebuffer info: %s", strerror(errno));
        close(fd);
        return -1;
    }
    if (var.bits_per_pixel != 32 || var.xres < PUSH_W || var.yres < PUSH_H ||
        fix.smem_len < (size_t)fix.line_length * var.yres || fix.line_length < var.xres * 4) {
        LOG("framebuffer %s: %ux%u, %u bits per pixel: not 32-bit XRGB of at least %dx%d", dev, var.xres, var.yres,
            var.bits_per_pixel, PUSH_W, PUSH_H);
        close(fd);
        return -1;
    }
    /* The driver may come up blanked after a rebind: unblank, as fbcon would */
    if (ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK))
        LOG("unblank %s: %s", dev, strerror(errno));
    fb_w = (int)var.xres;
    fb_h = (int)var.yres;
    fb_stride = (int)(fix.line_length / 4);
    fb = mmap(NULL, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (fb == MAP_FAILED) {
        LOG("mmap framebuffer: %s", strerror(errno));
        fb = NULL;
        return -1;
    }
    fb_y0 = (fb_h - PUSH_H) / 2;           /* vertically centered */
    for (int y = 0; y < fb_h; y++)
        memset(fb + (size_t)y * fb_stride, 0, (size_t)fb_w * 4);
    draw_placeholder();
    LOG("framebuffer %s %dx%d, Push display at rows %d..%d", dev, fb_w, fb_h, fb_y0, fb_y0 + PUSH_H - 1);
    return 0;
}

/* Until Live sends a frame: the Push display's area in dark blue. Called with fb_lock held. */
static void draw_placeholder_locked(void)
{
    frame_valid = 0;
    if (!fb)
        return;
    int x0 = (fb_w - PUSH_W) / 2;
    for (int y = 0; y < PUSH_H; y++)
        for (int x = 0; x < PUSH_W; x++)
            shown[y][x] = fb[(size_t)(fb_y0 + y) * fb_stride + x0 + x] = 0x101830;
}

static uint32_t bgr565_to_xrgb(uint16_t v)
{
    uint32_t r = v & 0x1f, g = (v >> 5) & 0x3f, b = (v >> 11) & 0x1f;
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);
    return r << 16 | g << 8 | b;
}

/* Called with fb_lock held */
static void render_frame_locked(void)
{
    frame_valid = 1;
    if (!fb)
        return;
    static const uint8_t mask[4] = { 0xE7, 0xF3, 0xE7, 0xFF };
    int w = PUSH_W, x0 = (fb_w - PUSH_W) / 2;
    uint32_t line[PUSH_W];
    for (int y = 0; y < PUSH_H; y++) {
        const uint8_t *p = frame + (size_t)y * PUSH_LINE;
        for (int x = 0; x < PUSH_W; x++) {
            uint16_t v = (uint16_t)((p[2 * x] ^ mask[(2 * x) & 3]) | (p[2 * x + 1] ^ mask[(2 * x + 1) & 3]) << 8);
            line[x] = bgr565_to_xrgb(v);
        }
        if (!memcmp(line, shown[y], sizeof line))
            continue;              /* the driver sends only what changed: leave unchanged rows alone */
        memcpy(shown[y], line, sizeof line);
        memcpy(fb + (size_t)(fb_y0 + y) * fb_stride + x0, line, (size_t)w * 4);
    }
    if (++frames_shown == 1)
        LOG("first display frame shown");
}

static void render_frame(void)
{
    pthread_mutex_lock(&fb_lock);
    uint8_t *t = frame;
    frame = rx;
    rx = t;
    if (fb_held)
        frame_valid = 1;
    else
        render_frame_locked();
    pthread_mutex_unlock(&fb_lock);
}

static void draw_placeholder(void)
{
    pthread_mutex_lock(&fb_lock);
    if (fb_held)
        frame_valid = 0;
    else
        draw_placeholder_locked();
    pthread_mutex_unlock(&fb_lock);
}

void display_hold(int on)
{
    pthread_mutex_lock(&fb_lock);
    if (fb_held && !on) {
        memset(shown, 0xff, sizeof shown);      /* no frame row matches: everything is drawn again */
        if (frame_valid)
            render_frame_locked();
        else
            draw_placeholder_locked();
    }
    fb_held = on;
    pthread_mutex_unlock(&fb_lock);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* FunctionFS: descriptors, ep0 events, the display endpoints */

struct ep_pair {
    struct usb_interface_descriptor intf;
    struct usb_endpoint_descriptor_no_audio out, in;
} __attribute__((packed));

struct ep_pair_ss {
    struct usb_interface_descriptor intf;
    struct usb_endpoint_descriptor_no_audio out;
    struct usb_ss_ep_comp_descriptor out_comp;
    struct usb_endpoint_descriptor_no_audio in;
    struct usb_ss_ep_comp_descriptor in_comp;
} __attribute__((packed));

/* Static initializers need constants, so LE16 and LE32 assume a little endian target (x86-64) */
#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "big endian: the USB descriptors below need byte swapping"
#endif
#define LE16(x) (x)
#define LE32(x) (x)

#define INTF_DESC { .bLength = sizeof(struct usb_interface_descriptor), .bDescriptorType = USB_DT_INTERFACE, \
                    .bInterfaceNumber = 0, .bAlternateSetting = 0, .bNumEndpoints = 2, \
                    .bInterfaceClass = USB_CLASS_VENDOR_SPEC, .bInterfaceSubClass = 0, .bInterfaceProtocol = 0, \
                    .iInterface = 1 }
#define EP_DESC(addr, size) { .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT, \
                              .bEndpointAddress = (addr), .bmAttributes = USB_ENDPOINT_XFER_BULK, \
                              .wMaxPacketSize = LE16(size) }
#define SS_COMP { .bLength = USB_DT_SS_EP_COMP_SIZE, .bDescriptorType = USB_DT_SS_ENDPOINT_COMP }

static const struct {
    struct usb_functionfs_descs_head_v2 header;
    __le32 fs_count, hs_count, ss_count;
    struct ep_pair fs, hs;
    struct ep_pair_ss ss;
} __attribute__((packed)) descriptors = {
    .header = {
        .magic = LE32(FUNCTIONFS_DESCRIPTORS_MAGIC_V2),
        .flags = LE32(FUNCTIONFS_HAS_FS_DESC | FUNCTIONFS_HAS_HS_DESC | FUNCTIONFS_HAS_SS_DESC),
        .length = LE32(sizeof descriptors),
    },
    .fs_count = LE32(3), .hs_count = LE32(3), .ss_count = LE32(5),
    .fs = { INTF_DESC, EP_DESC(0x01, 64), EP_DESC(0x81, 64) },
    .hs = { INTF_DESC, EP_DESC(0x01, 512), EP_DESC(0x81, 512) },
    .ss = { INTF_DESC, EP_DESC(0x01, 1024), SS_COMP, EP_DESC(0x81, 1024), SS_COMP },
};

#define STR_INTERFACE "Ableton Push 3 Display"
static const struct {
    struct usb_functionfs_strings_head header;
    struct {
        __le16 code;
        const char str1[sizeof STR_INTERFACE];
    } __attribute__((packed)) lang0;
} __attribute__((packed)) strings = {
    .header = {
        .magic = LE32(FUNCTIONFS_STRINGS_MAGIC),
        .length = LE32(sizeof strings),
        .str_count = LE32(1),
        .lang_count = LE32(1),
    },
    .lang0 = { LE16(0x0409), STR_INTERFACE },
};

static int ep0_fd = -1, ep_out_fd = -1, ep_in_fd = -1;
static atomic_int display_reset;       /* set by the ep0 thread: the display shows the placeholder again */

static void *ep0_thread(void *arg)
{
    (void)arg;
    static const char *names[] = { "BIND", "UNBIND", "ENABLE", "DISABLE", "SETUP", "SUSPEND", "RESUME" };
    struct usb_functionfs_event ev[4];
    while (running) {
        ssize_t n = read(ep0_fd, ev, sizeof ev);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == ENODEV) {
                fail("ep0 read", errno);
                break;
            }
            LOG("ep0 read: %s", strerror(errno));
            sleep(1);
            continue;
        }
        for (size_t i = 0; i < (size_t)n / sizeof ev[0]; i++) {
            unsigned t = ev[i].type;
            LOG("usb: %s", t < sizeof names / sizeof names[0] ? names[t] : "?");
            switch (t) {
            case FUNCTIONFS_SUSPEND:
                midi_flush();
                break;
            case FUNCTIONFS_ENABLE:
            case FUNCTIONFS_DISABLE:
            case FUNCTIONFS_UNBIND:
                midi_flush();
                /* A new connection starts without the state that the previous Live set */
                surface_reset();
                display_reset = 1;
                break;
            case FUNCTIONFS_SETUP: {
                const struct usb_ctrlrequest *s = &ev[i].u.setup;
                LOG("usb: setup request %02x %02x %04x %04x %04x, stalled", s->bRequestType, s->bRequest,
                    le16toh(s->wValue), le16toh(s->wIndex), le16toh(s->wLength));
                /* FunctionFS stalls a request when ep0 is read for an IN request, or written for an OUT request */
                if (s->bRequestType & USB_DIR_IN) {
                    if (read(ep0_fd, NULL, 0) < 0) { /* stalled */ }
                } else {
                    if (write(ep0_fd, NULL, 0) < 0) { /* stalled */ }
                }
                break;
            }
            default:
                break;
            }
        }
    }
    return NULL;
}

/* Replies to the Push3 helper's handshake on bulk IN */
/*
 * The handshake replies go out on their own thread: a write on bulk IN blocks until the host reads, and the display
 * thread must keep reading frames meanwhile. The next reply replaces a reply still in wait.
 */
static pthread_mutex_t reply_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t reply_cond = PTHREAD_COND_INITIALIZER;
static uint8_t reply[40];
static int reply_pending;

static void send_reply(const uint8_t r[40])
{
    pthread_mutex_lock(&reply_lock);
    if (reply_pending)
        LOG("handshake: the host did not read the previous reply");
    memcpy(reply, r, sizeof reply);
    reply_pending = 1;
    pthread_cond_signal(&reply_cond);
    pthread_mutex_unlock(&reply_lock);
}

static void *reply_thread(void *arg)
{
    (void)arg;
    uint8_t r[40];
    while (running) {
        pthread_mutex_lock(&reply_lock);
        while (!reply_pending && running)
            pthread_cond_wait(&reply_cond, &reply_lock);
        memcpy(r, reply, sizeof r);
        reply_pending = 0;
        pthread_mutex_unlock(&reply_lock);
        if (running && write(ep_in_fd, r, sizeof r) < 0)
            LOG("bulk IN write: %s", strerror(errno));
    }
    return NULL;
}

static void handle_command(const uint8_t *req)
{
    uint8_t cmd = req[4];
    uint32_t arg = (uint32_t)req[8] | (uint32_t)req[9] << 8 | (uint32_t)req[10] << 16 | (uint32_t)req[11] << 24;
    uint8_t r[40] = { 0 };
    switch (cmd) {
    case 0x0A:      /* system info */
        r[0] = 0xFE; r[1] = 0x00; r[2] = 0xF0; r[3] = 0xFF;   /* 0xFFF000FE */
        r[4] = 1;                    /* sysinfo version */
        r[5] = 0;                    /* engineering run: none */
        r[7] = 1;                    /* flash lock: set, so that Live never flashes firmware onto this device */
        r[13] = 0xFF;                /* compute module: not installed */
        r[14] = 0xFF;                /* battery: not installed */
        r[16] = serial_number & 0xff; r[17] = serial_number >> 8 & 0xff;
        r[18] = serial_number >> 16 & 0xff; r[19] = serial_number >> 24 & 0xff;
        {
            struct timespec ts;
            clock_gettime(CLOCK_BOOTTIME, &ts);
            uint32_t up = (uint32_t)ts.tv_sec;
            memcpy(r + 20, &up, 4);
        }
        /* firmware package version: major in the top byte, minor, build in the low 16 bits */
        r[24] = FW_PACKAGE_BUILD & 0xff; r[25] = FW_PACKAGE_BUILD >> 8;
        r[26] = FW_PACKAGE_MINOR; r[27] = FW_PACKAGE_MAJOR;
        LOG("handshake: system info");
        break;
    case 0x01: {    /* firmware version of one component */
        r[0] = 0xFF; r[1] = 0x00; r[2] = 0xF0; r[3] = 0xFF;   /* 0xFFF000FF */
        /*
         * Versions of the firmware files in this Live. The helper reads major and minor from different
         * bytes for each component. The XMOS version comes from the identity reply.
         */
        switch (arg) {
        case 6:  r[32] = 1; r[33] = 20; break;      /* pmc 1.20 */
        case 8:  r[32] = 1; r[33] = 9; break;       /* apc 1.9 */
        case 7:  r[34] = 0; r[32] = 13; break;      /* xySensor 0.13 */
        case 0:  r[32] = 0; break;                  /* startupImage */
        case 9:  r[32] = 0; r[34] = 7; break;       /* imagery 0.7 */
        default: break;
        }
        LOG("handshake: firmware version %u", arg);
        break;
    }
    default:
        LOG("handshake: unknown command %02x (arg %u), no reply", cmd, arg);
        return;
    }
    send_reply(r);
}

static void *display_thread(void *arg)
{
    (void)arg;
    static uint8_t buf[16384];
    size_t fill = 0;
    int in_frame = 0;
    while (running) {
        if (atomic_exchange(&display_reset, 0)) {
            draw_placeholder();
            in_frame = 0;
        }
        ssize_t n = read(ep_out_fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == ESHUTDOWN || errno == EAGAIN || errno == ECONNRESET) {
                usleep(50000);         /* not connected yet, or the host went away */
                in_frame = 0;
                continue;
            }
            LOG("bulk OUT read: %s", strerror(errno));
            usleep(200000);
            continue;
        }
        if (n == 16 && buf[0] == 0xFF && buf[1] == 0xCC && buf[2] == 0xAA && buf[3] == 0x88) {
            if (in_frame && fill >= PUSH_FRAME - 16)
                render_frame();
            in_frame = 1;
            fill = 0;
            continue;
        }
        if (n == 16 && buf[0] == 0xF8 && buf[1] == 0xF8 && buf[2] == 0x13 && buf[3] == 0x13) {
            handle_command(buf);
            continue;
        }
        if (!in_frame) {
            DBG("bulk OUT: %zd bytes outside a frame", n);
            continue;
        }
        size_t take = (size_t)n;
        if (fill + take > PUSH_FRAME)
            take = PUSH_FRAME - fill;
        memcpy(rx + fill, buf, take);
        fill += take;
        if (fill == PUSH_FRAME || (n % 512 && fill >= PUSH_FRAME - 16)) {
            render_frame();
            in_frame = 0;
        }
    }
    return NULL;
}

static int ffs_open(void)
{
    char path[256];
    snprintf(path, sizeof path, "%s/ep0", ffs_dir);
    ep0_fd = open(path, O_RDWR);
    if (ep0_fd < 0) {
        LOG("open %s: %s (run push3-gadget.sh start first)", path, strerror(errno));
        return -1;
    }
    if (write(ep0_fd, &descriptors, sizeof descriptors) < 0) {
        LOG("write descriptors: %s", strerror(errno));
        return -1;
    }
    if (write(ep0_fd, &strings, sizeof strings) < 0) {
        LOG("write strings: %s", strerror(errno));
        return -1;
    }
    snprintf(path, sizeof path, "%s/ep1", ffs_dir);
    ep_out_fd = open(path, O_RDWR);
    snprintf(path, sizeof path, "%s/ep2", ffs_dir);
    ep_in_fd = open(path, O_RDWR);
    if (ep_out_fd < 0 || ep_in_fd < 0) {
        LOG("open the endpoints: %s", strerror(errno));
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------------------------ */

static int midi_open(int wait_s)
{
    for (int i = 0; i <= wait_s * 10; i++) {
        if (!running)
            return -1;
        if (!snd_rawmidi_open(&midi_in, &midi_out, midi_dev, 0)) {
            snd_rawmidi_nonblock(midi_out, 1);
            LOG("MIDI %s open", midi_dev);
            return 0;
        }
        usleep(100000);
    }
    LOG("open MIDI %s failed: the gadget is not bound yet?", midi_dev);
    return -1;
}

/* SIGINT, SIGTERM, SIGHUP stop the daemon. SIGUSR1 comes from fail(). All threads but this one block them. */
static void *signal_thread(void *arg)
{
    sigset_t *set = arg;
    int sig = 0;
    sigwait(set, &sig);
    if (sig != SIGUSR1)
        LOG("signal %d", sig);
    running = 0;
    return NULL;
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [--ffs DIR] [--midi DEVICE] [--knob-scale X] [--ready-file PATH] [-v]\n"
            "  --ffs DIR          FunctionFS mount of the gadget's display function (%s)\n"
            "  --midi DEVICE      ALSA raw MIDI device of the gadget's Live port (%s)\n"
            "  --knob-scale X     MIDI encoder steps per knob step (%.2f)\n"
            "  --ready-file PATH  created once the FunctionFS descriptors are written (the UDC can be bound)\n",
            argv0, ffs_dir, midi_dev, knob_scale);
}

int main(int argc, char **argv)
{
    const char *ready_file = NULL;
    static const struct option opts[] = {
        { "ffs", required_argument, 0, 'f' }, { "midi", required_argument, 0, 'm' },
        { "knob-scale", required_argument, 0, 'k' }, { "ready-file", required_argument, 0, 'r' },
        { "verbose", no_argument, 0, 'v' }, { "help", no_argument, 0, 'h' }, { 0, 0, 0, 0 },
    };
    int c;
    while ((c = getopt_long(argc, argv, "f:m:k:r:vh", opts, NULL)) != -1) {
        switch (c) {
        case 'f': ffs_dir = optarg; break;
        case 'm': midi_dev = optarg; break;
        case 'k': knob_scale = atof(optarg); break;
        case 'r': ready_file = optarg; break;
        case 'v': verbose = 1; break;
        default: usage(argv[0]); return c == 'h' ? 0 : 2;
        }
    }
    setvbuf(stderr, NULL, _IOLBF, 0);

    signal(SIGPIPE, SIG_IGN);
    static sigset_t stop_signals;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    sigaddset(&stop_signals, SIGHUP);
    sigaddset(&stop_signals, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &stop_signals, NULL);       /* inherited by every thread created below */
    pthread_create(&t_signal, NULL, signal_thread, &stop_signals);

    /* The display, the USB function, MIDI and the panel are all required: without one, exit 1 for a restart */
    if (fb_open() || ffs_open())
        return 1;
    if (ready_file) {
        int fd = open(ready_file, O_CREAT | O_WRONLY, 0644);
        if (fd >= 0)
            close(fd);
    }

    pthread_t t_ep0, t_disp, t_reply, t_panel, t_leds, t_midi, t_midi_out;
    pthread_create(&t_ep0, NULL, ep0_thread, NULL);
    pthread_create(&t_disp, NULL, display_thread, NULL);
    pthread_create(&t_reply, NULL, reply_thread, NULL);

    /* The MIDI function's ALSA card appears when the gadget is bound to the UDC, after the descriptors above */
    if (midi_open(30))
        return 1;
    pthread_create(&t_midi, NULL, midi_thread, NULL);
    pthread_create(&t_midi_out, NULL, midi_writer_thread, NULL);
    /* At boot, the panel may enumerate after the service starts */
    int panel = -1;
    for (int i = 0; i < 100 && running && (panel = panel_open()); i++)
        usleep(100000);
    if (panel)
        return 1;
    pthread_create(&t_panel, NULL, panel_thread, NULL);
    pthread_create(&t_leds, NULL, led_thread, NULL);

    pthread_join(t_signal, NULL);
    LOG("stopping");
    pthread_cond_broadcast(&reply_cond);
    pthread_join(t_panel, NULL);
    pthread_cond_signal(&leds_cond);
    pthread_join(t_leds, NULL);
    panel_close();
    display_hold(1);                          /* the display thread may still receive a frame */
    for (int y = 0; y < fb_h; y++)
        memset(fb + (size_t)y * fb_stride, 0, (size_t)fb_w * 4);
    return exit_status;
}
