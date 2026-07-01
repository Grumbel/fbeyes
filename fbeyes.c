/*
 * fbeyes.c — an xeyes clone that talks directly to the Linux framebuffer
 * device (/dev/fb0). No X11, no Wayland — just open(), mmap(), ioctl().
 *
 * How it works:
 *   - /dev/fb0 is a character device exposing raw video memory. It's the
 *     kernel's fbdev subsystem (drivers/video/fbdev, or the simple-fb /
 *     efifb / DRM-fbdev-emulation shim on modern systems).
 *   - FBIOGET_VSCREENINFO / FBIOGET_FSCREENINFO ioctls tell us resolution,
 *     bits-per-pixel, and the RGB bit layout.
 *   - mmap() on the fd gives us a pointer straight into video memory.
 *   - We render into a malloc'd shadow buffer each frame and memcpy it to
 *     the mmap'd region in one shot (double buffering — avoids flicker/tearing).
 *   - Optionally we ask the console (/dev/tty0) to switch to KD_GRAPHICS
 *     mode so the text console (cursor, kernel log lines) doesn't get
 *     drawn on top of our pixels.
 *
 * Build:
 *   gcc -O2 -o fbeyes fbeyes.c -lm
 *
 * Run (must be on a real virtual terminal — Ctrl+Alt+F3 style, not inside
 * an SSH session or an X terminal — and typically needs root or membership
 * in the 'video' group):
 *   sudo ./fbeyes
 *
 * Quit with Ctrl+C.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/fb.h>
#include <linux/kd.h>

static int fbfd = -1;
static int ttyfd = -1;
static uint8_t *fbmem = NULL;
static uint8_t *backbuf = NULL;
static size_t fbsize = 0;
static struct fb_var_screeninfo vinfo;
static struct fb_fix_screeninfo finfo;
static int console_switched = 0;

static void restore_and_exit(int sig) {
    (void)sig;
    if (console_switched && ttyfd >= 0) {
        ioctl(ttyfd, KDSETMODE, KD_TEXT);
    }
    if (fbmem) munmap(fbmem, fbsize);
    if (backbuf) free(backbuf);
    if (fbfd >= 0) close(fbfd);
    if (ttyfd >= 0) close(ttyfd);
    _exit(0);
}

/* Pack an 8-bit-per-channel RGB triple into whatever pixel format the
 * framebuffer actually uses, based on the offsets/lengths the kernel
 * reported for this mode (handles 16bpp 565, 24/32bpp 888, etc). */
static inline uint32_t pack_color(uint8_t r, uint8_t g, uint8_t b) {
    uint32_t rr = vinfo.red.length   >= 8 ? r : (r >> (8 - vinfo.red.length));
    uint32_t gg = vinfo.green.length >= 8 ? g : (g >> (8 - vinfo.green.length));
    uint32_t bb = vinfo.blue.length  >= 8 ? b : (b >> (8 - vinfo.blue.length));
    return (rr << vinfo.red.offset) | (gg << vinfo.green.offset) | (bb << vinfo.blue.offset);
}

static inline void put_pixel(int x, int y, uint32_t color) {
    if (x < 0 || y < 0 || (uint32_t)x >= vinfo.xres || (uint32_t)y >= vinfo.yres) return;
    long loc = (long)y * finfo.line_length + (long)x * (vinfo.bits_per_pixel / 8);
    int bytes = vinfo.bits_per_pixel / 8;
    memcpy(backbuf + loc, &color, bytes);
}

static void fill_rect(int x0, int y0, int w, int h, uint32_t color) {
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++)
            put_pixel(x, y, color);
}

/* Filled circle via simple squared-distance test. Fine for eye-sized circles. */
static void fill_circle(int cx, int cy, int radius, uint32_t color) {
    int r2 = radius * radius;
    for (int y = -radius; y <= radius; y++) {
        int yy = y * y;
        if (yy > r2) continue;
        int dx = (int)sqrt((double)(r2 - yy));
        for (int x = -dx; x <= dx; x++)
            put_pixel(cx + x, cy + y, color);
    }
}

/* Ring (outline) by filling the band between radius and radius-thickness. */
static void ring_circle(int cx, int cy, int radius, int thickness, uint32_t color) {
    int r2 = radius * radius;
    int inner = radius - thickness;
    int ir2 = inner > 0 ? inner * inner : 0;
    for (int y = -radius; y <= radius; y++) {
        for (int x = -radius; x <= radius; x++) {
            int d2 = x * x + y * y;
            if (d2 <= r2 && d2 >= ir2)
                put_pixel(cx + x, cy + y, color);
        }
    }
}

typedef struct { double x, y; } vec2;

int main(void) {
    signal(SIGINT, restore_and_exit);
    signal(SIGTERM, restore_and_exit);

    fbfd = open("/dev/fb0", O_RDWR);
    if (fbfd < 0) {
        perror("open /dev/fb0 (try running as root / with access to the framebuffer)");
        return 1;
    }

    if (ioctl(fbfd, FBIOGET_VSCREENINFO, &vinfo) < 0) {
        perror("ioctl FBIOGET_VSCREENINFO");
        return 1;
    }
    if (ioctl(fbfd, FBIOGET_FSCREENINFO, &finfo) < 0) {
        perror("ioctl FBIOGET_FSCREENINFO");
        return 1;
    }

    fprintf(stderr, "fb: %ux%u, %ubpp, line_length=%u\n",
            vinfo.xres, vinfo.yres, vinfo.bits_per_pixel, finfo.line_length);

    fbsize = (size_t)finfo.line_length * vinfo.yres;
    fbmem = mmap(NULL, fbsize, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
    if (fbmem == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    backbuf = malloc(fbsize);
    if (!backbuf) { perror("malloc"); return 1; }

    /* Best-effort: stop the text console from drawing over us. Failure is
     * fine (e.g. running under something other than a raw VT) — we still
     * draw, just possibly with a blinking cursor on top. */
    ttyfd = open("/dev/tty0", O_RDWR);
    if (ttyfd >= 0) {
        if (ioctl(ttyfd, KDSETMODE, KD_GRAPHICS) == 0)
            console_switched = 1;
    }

    srand((unsigned)time(NULL));

    uint32_t COL_BG      = pack_color(30, 30, 34);
    uint32_t COL_WHITE   = pack_color(245, 245, 245);
    uint32_t COL_OUTLINE = pack_color(10, 10, 10);
    uint32_t COL_PUPIL   = pack_color(15, 15, 20);

    int W = vinfo.xres, H = vinfo.yres;
    int eye_r = (W < H ? W : H) / 6;
    if (eye_r < 20) eye_r = 20;
    int pupil_r = eye_r / 3;
    int move_r = eye_r - pupil_r - eye_r / 8; /* how far pupil can wander */

    int cy = H / 2;
    int cx1 = W / 2 - eye_r - eye_r / 2;
    int cx2 = W / 2 + eye_r + eye_r / 2;

    vec2 cur = {0, 0};
    vec2 target = {0, 0};
    int frames_to_target = 0;

    struct timespec ts = {0, 16 * 1000 * 1000}; /* ~60fps */

    for (;;) {
        /* Occasionally pick a new random target for the pupils to drift to,
         * like idle xeyes glancing around the screen. */
        if (frames_to_target <= 0) {
            double angle = ((double)rand() / RAND_MAX) * 2.0 * M_PI;
            double mag = ((double)rand() / RAND_MAX) * move_r;
            target.x = cos(angle) * mag;
            target.y = sin(angle) * mag;
            frames_to_target = 40 + rand() % 80; /* pause between glances */
        } else {
            frames_to_target--;
        }

        /* Smoothly ease current position toward target. */
        cur.x += (target.x - cur.x) * 0.08;
        cur.y += (target.y - cur.y) * 0.08;

        /* Draw frame into shadow buffer. */
        fill_rect(0, 0, W, H, COL_BG);

        ring_circle(cx1, cy, eye_r, eye_r / 6 + 1, COL_OUTLINE);
        fill_circle(cx1, cy, eye_r - eye_r / 6, COL_WHITE);
        fill_circle(cx1 + (int)cur.x, cy + (int)cur.y, pupil_r, COL_PUPIL);

        ring_circle(cx2, cy, eye_r, eye_r / 6 + 1, COL_OUTLINE);
        fill_circle(cx2, cy, eye_r - eye_r / 6, COL_WHITE);
        fill_circle(cx2 + (int)cur.x, cy + (int)cur.y, pupil_r, COL_PUPIL);

        memcpy(fbmem, backbuf, fbsize);

        nanosleep(&ts, NULL);
    }

    restore_and_exit(0);
    return 0;
}
