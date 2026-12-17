/* What pushine3d.c (USB, display, MIDI transport, panel I/O) and surface.c (the control mapping) share */
#pragma once
#include <stddef.h>
#include <stdint.h>

extern int verbose;
void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(...) logf_(__VA_ARGS__)
#define DBG(...) do { if (verbose) logf_(__VA_ARGS__); } while (0)

/* MIDI to Live, on the Live port */
void midi_send(const uint8_t *data, size_t len);

/* Panel LEDs, one byte each: (color << 2) | state. State 0 dim, 1 dim flashing, 2 bright, 3 flashing. */
enum { NUM_LEDS = 103, LED_REPORT_SPLIT = 62, LED_STRIP = 62, NUM_STRIP_LEDS = 25, LED_PAD = 87 };
void set_leds(const uint8_t leds[NUM_LEDS]);       /* all of them; written when they differ */

/* The framebuffer: 32 bit XRGB, the Push display at rows fb_y0 .. fb_y0 + PUSH_H - 1 */
enum { PUSH_H = 160 };
extern uint32_t *fb;
extern int fb_w, fb_h, fb_stride, fb_y0;
/* While on, Live's frames are not drawn, and the caller owns the whole framebuffer. Off draws the last frame. */
void display_hold(int on);

/* surface.c: called with panel input (panel thread) and Live's messages (MIDI thread) */
void surface_start(void);
void surface_reset(void);                         /* a new USB connection: forget what Live set */
void surface_button(int button, int pressed);
void surface_knob(int knob, int steps);           /* steps: relative, already scaled */
void surface_encoder(int delta);                  /* 4-D encoder turn */
void surface_pad(int pad, int kind, int value);   /* pad id 0 = top left; kind as in report 0x02 */
void surface_strip(int position);                 /* first finger; 0 = not touched */
void surface_tick(void);                          /* every ~20 ms: timers, LEDs, status bands */
void surface_live_message(uint8_t status, uint8_t d0, uint8_t d1);
void surface_live_sysex(const uint8_t *m, size_t len);    /* Ableton SysEx F0 00 21 1D 01 01 ... */
