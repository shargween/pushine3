/*
 * The control mapping: Maschine+ panel -> Push 3 MIDI to Live, Live's lights -> panel LEDs, and the status bands
 * above and below the Push display.
 *
 * Live's Push script does the work (modes, clips, devices, confirmations). This file only translates.
 *
 * SHIFT belongs to the Maschine+. A SHIFT mapping to another Push button sends that Push button. Push
 * Shift (CC 49) goes to Live only while SHIFT is held, for controls without a SHIFT mapping (knobs, jog, screen
 * buttons) and for "Push Shift + button" mappings. push_shift_set() sends it on first use and releases it with
 * SHIFT.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>

#include "draw.h"
#include "pushine3.h"

/* ------------------------------------------------------------------------------------------------------------ */
/* Maschine+ panel numbers */

enum {
    B_PUSH_ENCODER = 0, B_ENC_UP = 2, B_ENC_RIGHT = 3, B_ENC_DOWN = 4, B_ENC_LEFT = 5, B_SHIFT = 6, B_BUTTON_8 = 7,
    B_A = 8, B_H = 15, B_NOTES = 16, B_VOLUME = 17, B_SWING = 18, B_TEMPO = 19, B_NOTE_REPEAT = 20, B_LOCK = 21,
    B_PAD_MODE = 24, B_KEYBOARD = 25, B_CHORDS = 26, B_STEP = 27, B_FIXED_VEL = 28, B_SCENE = 29, B_PATTERN = 30,
    B_EVENTS = 31, B_VARIATION = 33, B_DUPLICATE = 34, B_SELECT = 35, B_SOLO = 36, B_MUTE = 37, B_PITCH = 38,
    B_MOD = 39, B_PERFORM = 40, B_RESTART = 41, B_ERASE = 42, B_TAP = 43, B_FOLLOW = 44, B_PLAY = 45, B_REC = 46,
    B_STOP = 47, B_MACRO = 48, B_SETTINGS = 49, B_RIGHT = 50, B_SAMPLING = 51, B_MIXER = 52, B_PLUGIN = 53,
    B_CHANNEL = 56, B_ARRANGER = 57, B_BROWSER = 58, B_LEFT = 59, B_FILE = 60, B_AUTO = 61, B_BUTTON_1 = 64,
    B_TOUCH_ENCODER = 71, B_TOUCH_KNOB_8 = 72, B_TOUCH_KNOB_1 = 79, NUM_BUTTONS = 80,
};

/* LED of each button, or -1 */
static const int8_t button_led[NUM_BUTTONS] = {
    [0 ... NUM_BUTTONS - 1] = -1,
    [B_CHANNEL] = 0, [B_PLUGIN] = 1, [B_ARRANGER] = 2, [B_MIXER] = 3, [B_BROWSER] = 4, [B_SAMPLING] = 5,
    [B_LEFT] = 6, [B_RIGHT] = 7, [B_FILE] = 8, [B_SETTINGS] = 9, [B_AUTO] = 10, [B_MACRO] = 11,
    [B_BUTTON_1] = 12, [B_BUTTON_1 + 1] = 13, [B_BUTTON_1 + 2] = 14, [B_BUTTON_1 + 3] = 15,
    [B_BUTTON_1 + 4] = 16, [B_BUTTON_1 + 5] = 17, [B_BUTTON_1 + 6] = 18, [B_BUTTON_8] = 19,
    [B_VOLUME] = 20, [B_SWING] = 21, [B_NOTE_REPEAT] = 22, [B_TEMPO] = 23, [B_LOCK] = 24,
    [B_PITCH] = 25, [B_MOD] = 26, [B_PERFORM] = 27, [B_NOTES] = 28,
    [B_A] = 29, [B_A + 1] = 30, [B_A + 2] = 31, [B_A + 3] = 32, [B_A + 4] = 33, [B_A + 5] = 34, [B_A + 6] = 35,
    [B_H] = 36, [B_RESTART] = 37, [B_ERASE] = 38, [B_TAP] = 39, [B_FOLLOW] = 40, [B_PLAY] = 41, [B_REC] = 42,
    [B_STOP] = 43, [B_SHIFT] = 44, [B_FIXED_VEL] = 45, [B_PAD_MODE] = 46, [B_KEYBOARD] = 47, [B_CHORDS] = 48,
    [B_STEP] = 49, [B_SCENE] = 50, [B_PATTERN] = 51, [B_EVENTS] = 52, [B_VARIATION] = 53, [B_DUPLICATE] = 54,
    [B_SELECT] = 55, [B_SOLO] = 56, [B_MUTE] = 57,
    [B_ENC_UP] = 58, [B_ENC_LEFT] = 59, [B_ENC_RIGHT] = 60, [B_ENC_DOWN] = 61,
};

/* Pad ids (0 top left, row = id / 4) -> the pad numbers printed on the Maschine+ (1 bottom left) */
static const uint8_t pad_number[16] = { 13, 14, 15, 16, 9, 10, 11, 12, 5, 6, 7, 8, 1, 2, 3, 4 };

/* LED colors (Maschine palette) and states */
enum { C_RED = 1, C_ORANGE = 2, C_YELLOW = 5, C_GREEN = 7, C_CYAN = 9, C_BLUE = 11, C_WHITE = 31 };
enum { S_DIM = 0, S_DIM_FLASH = 1, S_BRIGHT = 2, S_FLASH = 3 };
static uint8_t led_byte(int color, int state)
{
    return color ? (uint8_t)(color << 2 | state) : 0;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Push 3 numbers (CCs unless noted) */

enum {
    P_TAP_TEMPO = 3, P_METRONOME = 9, P_TEMPO = 14, P_TEMPO_PRESS = 15, P_LOWER_ROW = 20, P_MASTER = 28,
    P_STOP_CLIP = 29, P_SETUP = 30, P_LAYOUT = 31, P_ADD = 32, P_SWAP = 33, P_SESSION_SCREEN = 34,
    P_CONVERT = 35, P_SCENE_TOP = 43, P_NAV_LEFT = 44, P_NAV_RIGHT = 45, P_NAV_UP = 46, P_NAV_DOWN = 47,
    P_SELECT = 48, P_SHIFT = 49, P_NOTE = 50, P_SESSION = 51, P_OCTAVE_DOWN = 54, P_OCTAVE_UP = 55,
    P_REPEAT = 56, P_ACCENT = 57, P_SCALE = 58, P_MUTE = 60, P_SOLO = 61, P_PAGE_LEFT = 62, P_PAGE_RIGHT = 63,
    P_JOG = 70, P_ENCODER_1 = 71, P_VOLUME = 79, P_SETS = 80, P_SAVE = 82, P_LOCK = 83, P_PLAY = 85,
    P_RECORD = 86, P_DUPLICATE = 88, P_AUTOMATE = 89, P_NEW = 92, P_JOG_PRESS = 94, P_UPPER_ROW = 102,
    P_DEVICE = 110, P_MIX = 112, P_CLIP = 113, P_QUANTIZE = 116, P_DOUBLE_LOOP = 117, P_DELETE = 118,
    P_UNDO = 119,
};
enum { N_ENCODER_TOUCH_1 = 0, N_VOLUME_TOUCH = 8, N_TEMPO_TOUCH = 10, N_JOG_TOUCH = 11, N_STRIP_TOUCH = 12,
       N_FIRST_PAD = 36 };

/* ------------------------------------------------------------------------------------------------------------ */
/* The button mapping */

enum { A_NONE, A_CC, A_SHIFT_CC, A_LOCAL, A_UNSUPPORTED };
enum {
    L_JOG_VOLUME = 1, L_JOG_SWING, L_JOG_TEMPO, L_STRIP_PITCH, L_STRIP_MOD, L_STRIP_PERFORM, L_STRIP_CENTER,
    L_STRIP_MOD_RESET, L_LAYOUT, L_OVERVIEW, L_SESSION, L_SCENE_OVERLAY, L_REPEAT_LATCH, L_STOP, L_RESTART,
    L_STEP,
};
struct action {
    uint8_t kind, arg;
    const char *label;
};
#define CC(n, l) { A_CC, n, l }
#define SHIFTED(n, l) { A_SHIFT_CC, n, l }
#define LOCAL(n, l) { A_LOCAL, n, l }
#define NO(l) { A_UNSUPPORTED, 0, l }
struct mapping {
    struct action tap, shift;
    int tap_on_release;       /* also a hold modifier: the tap acts at release, if it was short and not used */
};

static const struct mapping mapping[NUM_BUTTONS] = {
    /* views */
    [B_CHANNEL] = { CC(P_MIX, "Track mix"), CC(P_MASTER, "Master track") },
    [B_PLUGIN] = { CC(P_DEVICE, "Device"), CC(P_SWAP, "Hot-swap") },
    [B_ARRANGER] = { CC(P_SESSION_SCREEN, "Session screen"), NO("Arrangement view") },
    [B_MIXER] = { CC(P_MIX, "Mix"), CC(P_MASTER, "Master track") },
    [B_BROWSER] = { CC(P_ADD, "Add / browse"), CC(P_SWAP, "Hot-swap") },
    [B_SAMPLING] = { CC(P_CLIP, "Clip"), CC(P_CONVERT, "Convert") },
    [B_LEFT] = { CC(P_PAGE_LEFT, "Page left"), SHIFTED(P_NAV_LEFT, "Previous 8 tracks") },
    [B_RIGHT] = { CC(P_PAGE_RIGHT, "Page right"), SHIFTED(P_NAV_RIGHT, "Next 8 tracks") },
    [B_FILE] = { CC(P_SETS, "Sets"), CC(P_SAVE, "Save"), 1 },      /* held: the power off dialog */
    [B_SETTINGS] = { CC(P_SETUP, "Setup"), NO("Help") },
    [B_AUTO] = { CC(P_AUTOMATE, "Automate"), SHIFTED(P_AUTOMATE, "Re-enable automation") },
    [B_MACRO] = { NO("Device macros"), NO("Device on/off") },
    /* performance */
    [B_VOLUME] = { LOCAL(L_JOG_VOLUME, "Jog: master volume"), NO("Jog: track volume") },
    [B_SWING] = { LOCAL(L_JOG_SWING, "Jog: swing"), NO("Jog: clip nudge") },
    [B_TEMPO] = { LOCAL(L_JOG_TEMPO, "Jog: tempo"), LOCAL(L_JOG_TEMPO, "Jog: tempo") },
    [B_NOTE_REPEAT] = { CC(P_REPEAT, "Repeat"), LOCAL(L_REPEAT_LATCH, "Repeat rates on A-H") },
    [B_LOCK] = { CC(P_LOCK, "Lock"), CC(P_LOCK, "Lock") },
    [B_PITCH] = { LOCAL(L_STRIP_PITCH, "Strip: pitch bend"), LOCAL(L_STRIP_CENTER, "Strip: center pitch") },
    [B_MOD] = { LOCAL(L_STRIP_MOD, "Strip: modulation"), LOCAL(L_STRIP_MOD_RESET, "Strip: modulation 0") },
    [B_PERFORM] = { LOCAL(L_STRIP_PERFORM, "Strip: Push touch strip"), NO("Assign strip") },
    [B_NOTES] = { NO("Strip: clip scrub"), NO("Strip: loop position") },
    /* transport */
    [B_RESTART] = { LOCAL(L_RESTART, "Restart"), NO("Loop on/off") },
    [B_ERASE] = { CC(P_DELETE, "Delete"), NO("Clear envelope") },
    [B_TAP] = { CC(P_TAP_TEMPO, "Tap tempo"), CC(P_METRONOME, "Metronome") },
    [B_FOLLOW] = { NO("Follow"), NO("Grid resolution") },
    [B_PLAY] = { CC(P_PLAY, "Play"), SHIFTED(P_PLAY, "Shift+Play") },
    [B_REC] = { CC(P_RECORD, "Session record"), SHIFTED(P_RECORD, "Arrangement record") },
    [B_STOP] = { LOCAL(L_STOP, "Stop"), SHIFTED(P_STOP_CLIP, "Stop all clips") },
    /* pad modes */
    [B_FIXED_VEL] = { CC(P_ACCENT, "Accent"), NO("16 velocities") },
    [B_PAD_MODE] = { LOCAL(L_LAYOUT, "Layout"), LOCAL(L_OVERVIEW, "8x8 overview"), 1 },
    [B_KEYBOARD] = { CC(P_NOTE, "Note"), CC(P_SCALE, "Scale") },
    [B_CHORDS] = { NO("Chord mode"), NO("Chord settings") },
    [B_STEP] = { LOCAL(L_STEP, "Step sequencer (Layout)"), NO("Step resolution") },
    [B_SCENE] = { LOCAL(L_SESSION, "Session"), LOCAL(L_SCENE_OVERLAY, "Scene launch on A-H"), 1 },
    [B_PATTERN] = { CC(P_CLIP, "Clip"), CC(P_NEW, "New") },
    [B_EVENTS] = { CC(P_CLIP, "Clip"), CC(P_QUANTIZE, "Quantize") },
    [B_VARIATION] = { NO("Variation"), CC(P_UNDO, "Undo") },
    [B_DUPLICATE] = { CC(P_DUPLICATE, "Duplicate"), CC(P_DOUBLE_LOOP, "Double loop") },
    [B_SELECT] = { CC(P_SELECT, "Select"), NO("Rename") },
    [B_SOLO] = { CC(P_SOLO, "Solo"), NO("Arm") },
    [B_MUTE] = { CC(P_MUTE, "Mute"), CC(P_STOP_CLIP, "Stop clip") },
};

/* SHIFT + pad, by printed pad number - 1 */
static const struct action pad_shortcut[16] = {
    CC(P_UNDO, "Undo"), SHIFTED(P_UNDO, "Redo"), CC(P_NAV_LEFT, "Previous"), CC(P_NAV_RIGHT, "Next"),
    CC(P_QUANTIZE, "Quantize"), NO("Quantize 50%"), NO("Nudge left"), NO("Nudge right"),
    NO("Clear notes"), NO("Clear automation"), NO("Copy"), NO("Paste"),
    NO("Semitone down"), NO("Semitone up"), CC(P_OCTAVE_DOWN, "Octave down"), CC(P_OCTAVE_UP, "Octave up"),
};

/* Push modifiers that act on a target (pad, group button) */
static int is_action_modifier(int cc)
{
    return cc == P_DELETE || cc == P_DUPLICATE || cc == P_SELECT || cc == P_SOLO || cc == P_MUTE ||
           cc == P_STOP_CLIP;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* State */

enum { MODE_SESSION, MODE_NOTES, MODE_STEP, NUM_MODES };
static const char *const mode_name[NUM_MODES] = { "SESSION", "NOTES", "STEP" };
static const int mode_color[NUM_MODES] = { C_GREEN, C_BLUE, C_YELLOW };
enum { JOG_NAVIGATE, JOG_VOLUME, JOG_SWING, JOG_TEMPO };
static const char *const jog_name[] = { "Navigate", "Master volume", "Swing", "Tempo" };
enum { STRIP_PUSH, STRIP_PITCH, STRIP_MOD };
static const char *const strip_name[] = { "Push touch strip", "Pitch bend", "Modulation" };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int held[NUM_BUTTONS];
static uint64_t press_ms[NUM_BUTTONS];
static int used[NUM_BUTTONS];                /* a hold modifier was used with another control */
static struct action active[NUM_BUTTONS];   /* what a press sent, to release the same */
static int mp_shift, push_shift;

static int step_mode;           /* Layout toggles Live's note pads between the instrument and the sequencer */
static int quadrant[NUM_MODES][2] = { { 0, 0 }, { 0, 1 }, { 0, 0 } };     /* qx, qy */
static int overview_latched, scene_overlay, repeat_latched;
static int jog = JOG_NAVIGATE, live_swing_mode;
static uint64_t jog_touch_until;
static int jog_touch_note = -1;              /* volume or tempo touch, sent while the jog turns */
static int jog_nav_touched;                   /* jog touch note sent in JOG_NAVIGATE */
static int strip_mode = STRIP_PUSH, strip_touched, strip_max = 1024;     /* the strip reports 1..1024 */
static int strip_touch_sent;                  /* strip touch note sent in STRIP_PUSH */
static int strip_value;                      /* 0..16383 while touched */

static int pad_note_held[16] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
static struct action pad_action[16];
static int group_cc[8];

/* What Live sent */
static uint8_t live_cc[128], live_cc_ch[128], live_note[128], live_note_ch[128];
static uint8_t palette[128][4];              /* r, g, b, white, 0..255 */
static int palette_seen;
static uint8_t strip_config = 0x78, strip_lights[32];

/* Hold FILE: the power off dialog. B8 or the 4-D press powers off, any other button (B5 shown) cancels. */
enum { POWER_HOLD_MS = 2000, POWER_DIALOG_MS = 15000 };
static int power_dialog;
static uint64_t power_dialog_until;

static char message[96];
static uint64_t message_until;
static int status_dirty = 1;

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    message_until = now_ms() + 2500;
    status_dirty = 1;
    DBG("status: %s", message);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* MIDI out */

static void cc(int n, int value)
{
    uint8_t m[3] = { 0xB0, (uint8_t)n, (uint8_t)(value & 0x7f) };
    DBG("-> CC %d %d", n, value);
    midi_send(m, 3);
}

static void note(int n, int velocity)
{
    uint8_t m[3] = { velocity ? 0x90 : 0x80, (uint8_t)n, (uint8_t)(velocity & 0x7f) };
    DBG("-> note %d %d", n, velocity);
    midi_send(m, 3);
}

static void pitch_bend(int value)
{
    uint8_t m[3] = { 0xE0, (uint8_t)(value & 0x7f), (uint8_t)(value >> 7 & 0x7f) };
    midi_send(m, 3);
}

static void click(int n)
{
    cc(n, 127);
    cc(n, 0);
}

/* Sets the state of Push Shift in Live */
static void push_shift_set(int on)
{
    if (on != push_shift) {
        cc(P_SHIFT, on ? 127 : 0);
        push_shift = on;
    }
}

/* For controls without a SHIFT mapping of their own: Push Shift while SHIFT is held */
static void pass_shift(void)
{
    push_shift_set(mp_shift);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Pads: the 8x8 grid in quadrants */

static int pad_mode(void)
{
    /* Live lights the Session button or the Note button for its current matrix mode */
    int session = live_cc[P_SESSION], notes = live_cc[P_NOTE];
    int lum_s = palette_seen ? palette[session][3] : session, lum_n = palette_seen ? palette[notes][3] : notes;
    if (session && lum_s > lum_n)
        return MODE_SESSION;
    return step_mode ? MODE_STEP : MODE_NOTES;
}

/* Push note of a pad in the current quadrant: logical x 0..7 left to right, y 0..7 top to bottom */
static int pad_push_note(int pad)
{
    const int *q = quadrant[pad_mode()];
    int x = 4 * q[0] + pad % 4, y = 4 * q[1] + pad / 4;
    return N_FIRST_PAD + (7 - y) * 8 + x;
}

static void release_pads(void)
{
    for (int p = 0; p < 16; p++) {
        if (pad_note_held[p] >= 0)
            note(pad_note_held[p], 0);
        pad_note_held[p] = -1;
    }
}

static void set_quadrant(int qx, int qy)
{
    int *q = quadrant[pad_mode()];
    qx = qx < 0 ? 0 : qx > 1 ? 1 : qx;
    qy = qy < 0 ? 0 : qy > 1 ? 1 : qy;
    if (q[0] == qx && q[1] == qy)
        return;
    DBG("quadrant %d,%d -> %d,%d", q[0], q[1], qx, qy);
    release_pads();
    q[0] = qx;
    q[1] = qy;
    status_dirty = 1;
}

/*
 * Selectors of the overview: the bottom left 2x2 pads are a map of the quarters of the grid. Pad 5 is top left,
 * 6 top right, 1 bottom left, 2 bottom right. Returns 0 for the other pads.
 */
static int overview_selector(int p, int *qx, int *qy)
{
    int row = p / 4, col = p % 4;           /* pad id: row 0 at the top */
    if (row < 2 || col > 1)
        return 0;
    *qx = col;
    *qy = row - 2;
    return 1;
}

static int overview_open(void)
{
    if (overview_latched)
        return 1;
    return held[B_PAD_MODE] && !mp_shift && (used[B_PAD_MODE] || now_ms() - press_ms[B_PAD_MODE] >= 250);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Actions */

static int playing(void);

/* A touch note goes off at the release of its control or at the end of its mode */
static void release_jog_touch(void)
{
    if (jog_nav_touched)
        note(N_JOG_TOUCH, 0);
    jog_nav_touched = 0;
}

static void release_strip_touch(void)
{
    if (strip_touch_sent)
        note(N_STRIP_TOUCH, 0);
    strip_touch_sent = 0;
}

static void local_action(int id, int pressed)
{
    if (!pressed)
        return;
    switch (id) {
    case L_JOG_VOLUME:
    case L_JOG_SWING:
    case L_JOG_TEMPO: {
        int want = id == L_JOG_VOLUME ? JOG_VOLUME : id == L_JOG_SWING ? JOG_SWING : JOG_TEMPO;
        jog = jog == want ? JOG_NAVIGATE : want;
        if (jog != JOG_NAVIGATE)
            release_jog_touch();
        /* Push 3 has one encoder for tempo and swing. A press on it switches between them. */
        if ((jog == JOG_SWING) != live_swing_mode && (jog == JOG_SWING || jog == JOG_TEMPO)) {
            click(P_TEMPO_PRESS);
            live_swing_mode = jog == JOG_SWING;
        }
        break;
    }
    case L_STRIP_PITCH:
        release_strip_touch();
        strip_mode = STRIP_PITCH;
        break;
    case L_STRIP_MOD:
        release_strip_touch();
        if (strip_mode == STRIP_PITCH)
            pitch_bend(8192);
        strip_mode = STRIP_MOD;
        break;
    case L_STRIP_PERFORM:
        if (strip_mode == STRIP_PITCH)
            pitch_bend(8192);
        strip_mode = STRIP_PUSH;
        break;
    case L_STRIP_CENTER:
        pitch_bend(8192);
        break;
    case L_STRIP_MOD_RESET: {
        uint8_t m[3] = { 0xB0, 1, 0 };
        midi_send(m, 3);
        break;
    }
    case L_LAYOUT:
    case L_STEP:
        click(P_LAYOUT);
        step_mode = !step_mode;
        break;
    case L_OVERVIEW:
        overview_latched = !overview_latched;
        break;
    case L_SESSION:
        click(P_SESSION);
        break;
    case L_SCENE_OVERLAY:
        scene_overlay = !scene_overlay;
        break;
    case L_REPEAT_LATCH:
        repeat_latched = !repeat_latched;
        cc(P_REPEAT, repeat_latched ? 127 : 0);     /* held: the rates are on the scene buttons */
        break;
    case L_STOP:
        if (playing())
            click(P_PLAY);
        break;
    case L_RESTART:
        if (playing())
            click(P_PLAY);
        click(P_PLAY);           /* Live plays from the start marker */
        break;
    default:
        break;
    }
    status_dirty = 1;
}

static void act(const struct action *a, int pressed)
{
    switch (a->kind) {
    case A_CC:
        if (pressed) {
            push_shift_set(0);
            if (a->arg == P_NOTE)
                step_mode = 0;
        }
        cc(a->arg, pressed ? 127 : 0);
        break;
    case A_SHIFT_CC:
        if (pressed)
            push_shift_set(1);
        cc(a->arg, pressed ? 127 : 0);
        break;
    case A_LOCAL:
        local_action(a->arg, pressed);
        break;
    case A_UNSUPPORTED:
        if (pressed)
            say("%s: not supported", a->label);
        break;
    default:
        break;
    }
}

static int action_modifiers_held(void)
{
    int n = 0;
    for (int b = 0; b < NUM_BUTTONS; b++)
        if (held[b] && (active[b].kind == A_CC || active[b].kind == A_SHIFT_CC) && is_action_modifier(active[b].arg))
            n++;
    return n;
}

static void group_button(int i, int pressed)
{
    if (!pressed) {
        if (group_cc[i])
            cc(group_cc[i], 0);
        group_cc[i] = 0;
        return;
    }
    int n = action_modifiers_held(), target;
    if (n > 1) {
        say("More than one of ERASE, DUPLICATE, SELECT, SOLO, MUTE held: release all but one");
        return;
    }
    if (n == 1) {
        target = P_LOWER_ROW + i;            /* the modifier acts on the track */
        push_shift_set(0);
    } else if (held[B_NOTE_REPEAT] || repeat_latched || held[B_SCENE] || scene_overlay || mp_shift) {
        target = P_SCENE_TOP - i;           /* scene launch; with Repeat held, the repeat rate */
        used[B_NOTE_REPEAT] |= held[B_NOTE_REPEAT];
        used[B_SCENE] |= held[B_SCENE];
        push_shift_set(0);
    } else {
        target = P_LOWER_ROW + i;            /* track select */
    }
    group_cc[i] = target;
    cc(target, 127);
}

/* Waits for the power off command: only its failure needs telling */
static void *power_off_wait(void *arg)
{
    pid_t pid = (pid_t)(intptr_t)arg;
    int status = 0;
    if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status)) {
        pthread_mutex_lock(&lock);
        say("Power off failed");
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

static void power_off(void)
{
    char *const argv[] = { "ni-system-tools-cli", "power", "off", NULL };
    extern char **environ;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
#ifdef __GLIBC__
    posix_spawn_file_actions_addclosefrom_np(&fa, 3);   /* not the USB, panel and MIDI handles */
#endif
    pid_t pid;
    int err = posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (err) {
        say("Power off failed: %s", strerror(err));
        return;
    }
    say("Powering off");
    pthread_t t;
    if (!pthread_create(&t, NULL, power_off_wait, (void *)(intptr_t)pid))
        pthread_detach(t);
}

/* Returns 1 if the dialog took the event */
static int power_dialog_button(int b, int pressed)
{
    if (!power_dialog || !pressed || (b >= B_TOUCH_KNOB_8 && b <= B_TOUCH_KNOB_1) || b == B_TOUCH_ENCODER)
        return 0;
    power_dialog = 0;
    display_hold(0);
    active[b].kind = A_NONE;
    used[b] = 1;
    if (b == B_BUTTON_8 || b == B_PUSH_ENCODER)
        power_off();
    else
        say("Power off canceled");
    return 1;
}

static void button(int b, int pressed)
{
    uint64_t now = now_ms();
    if (pressed) {
        held[b] = 1;
        press_ms[b] = now;
        used[b] = 0;
    } else {
        held[b] = 0;
    }
    status_dirty = 1;

    if (power_dialog_button(b, pressed))
        return;
    if (b == B_SHIFT) {
        mp_shift = pressed;
        if (!pressed)
            push_shift_set(0);
        return;
    }
    if (b >= B_TOUCH_KNOB_8 && b <= B_TOUCH_KNOB_1) {
        note(N_ENCODER_TOUCH_1 + (B_TOUCH_KNOB_1 - b), pressed ? 127 : 0);
        return;
    }
    if (b == B_TOUCH_ENCODER) {
        if (!pressed) {
            release_jog_touch();
        } else if (jog == JOG_NAVIGATE) {
            note(N_JOG_TOUCH, 127);
            jog_nav_touched = 1;
        }
        return;
    }
    if (b >= B_A && b <= B_H) {
        group_button(b - B_A, pressed);
        return;
    }
    if ((b >= B_BUTTON_1 && b < B_BUTTON_1 + 7) || b == B_BUTTON_8) {
        int i = b == B_BUTTON_8 ? 7 : b - B_BUTTON_1;
        if (pressed)
            pass_shift();
        cc(P_UPPER_ROW + i, pressed ? 127 : 0);
        return;
    }
    if (b == B_PUSH_ENCODER) {
        if (pressed)
            pass_shift();
        cc(P_JOG_PRESS, pressed ? 127 : 0);
        return;
    }
    if (b == B_ENC_UP || b == B_ENC_DOWN || b == B_ENC_LEFT || b == B_ENC_RIGHT) {
        if (pressed && mp_shift) {           /* SHIFT + nudge: the quadrant */
            const int *q = quadrant[pad_mode()];
            int dx = b == B_ENC_LEFT ? -1 : b == B_ENC_RIGHT ? 1 : 0, dy = b == B_ENC_UP ? -1 : b == B_ENC_DOWN ? 1 : 0;
            set_quadrant(q[0] + dx, q[1] + dy);
            active[b].kind = A_NONE;
            return;
        }
        if (pressed) {
            int n = b == B_ENC_UP     ? P_NAV_UP
                    : b == B_ENC_DOWN ? P_NAV_DOWN
                    : b == B_ENC_LEFT ? P_NAV_LEFT
                                      : P_NAV_RIGHT;
            active[b] = (struct action)CC(n, "");
            cc(n, 127);
        } else if (active[b].kind == A_CC) {
            cc(active[b].arg, 0);
            active[b].kind = A_NONE;
        }
        return;
    }
    if (pressed && b == B_LOCK && overview_latched) {
        overview_latched = 0;
        active[b].kind = A_NONE;
        return;
    }
    if (pressed && b == B_NOTE_REPEAT && repeat_latched) {
        local_action(L_REPEAT_LATCH, 1);
        active[b].kind = A_NONE;
        return;
    }

    const struct mapping *m = &mapping[b];
    if (pressed) {
        if (m->tap_on_release && !mp_shift) {
            active[b].kind = A_NONE;         /* decided at release */
            return;
        }
        active[b] = mp_shift ? m->shift : m->tap;
        act(&active[b], 1);
    } else {
        if (m->tap_on_release && active[b].kind == A_NONE) {
            if (!used[b] && now - press_ms[b] < (b == B_FILE ? POWER_HOLD_MS : 250)) {
                act(&m->tap, 1);
                act(&m->tap, 0);
            }
            return;
        }
        act(&active[b], 0);
        active[b].kind = A_NONE;
    }
}

static void pad(int p, int kind, int value)
{
    if (kind != 4)
        DBG("pad %d kind %d value %d", p, kind, value);
    if (kind == 1 && power_dialog)
        return;
    if (kind == 1) {                          /* hit */
        if (overview_open() || (held[B_PAD_MODE] && !mp_shift)) {     /* a chord with PAD MODE acts at once */
            pad_action[p].kind = A_NONE;
            int qx, qy;
            used[B_PAD_MODE] = 1;             /* no Layout at release */
            if (!overview_selector(p, &qx, &qy))
                return;                       /* only the four selector pads act */
            overview_latched = 0;
            set_quadrant(qx, qy);
            return;
        }
        int mods = action_modifiers_held();
        if (mods > 1) {
            say("More than one of ERASE, DUPLICATE, SELECT, SOLO, MUTE held: release all but one");
            return;
        }
        if (mp_shift && !mods) {
            pad_action[p] = pad_shortcut[pad_number[p] - 1];
            if (pad_action[p].kind != A_UNSUPPORTED)
                say("SHIFT + pad %d: %s", pad_number[p], pad_action[p].label);
            act(&pad_action[p], 1);
            return;
        }
        push_shift_set(0);
        int n = pad_push_note(p);
        int velocity = 1 + value * 126 / 4095;
        if (pad_note_held[p] >= 0)
            note(pad_note_held[p], 0);
        pad_note_held[p] = n;
        note(n, velocity);
    } else if (kind == 3) {                   /* released */
        if (pad_action[p].kind != A_NONE) {
            act(&pad_action[p], 0);
            pad_action[p].kind = A_NONE;
        }
        if (pad_note_held[p] >= 0) {
            note(pad_note_held[p], 0);     /* the note it started, whatever the quadrant now */
            pad_note_held[p] = -1;
        }
    } else if (kind == 4 && pad_note_held[p] >= 0) {     /* pressure: polyphonic aftertouch */
        uint8_t m[3] = { 0xA0, (uint8_t)pad_note_held[p], (uint8_t)(value >> 5) };
        midi_send(m, 3);
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Encoders and the touch strip */

static void relative(int n, int steps)
{
    if (steps > 63)
        steps = 63;
    if (steps < -63)
        steps = -63;
    cc(n, steps & 0x7f);
}

static void encoder(int delta)
{
    if (jog == JOG_NAVIGATE) {
        pass_shift();
        relative(P_JOG, delta);
        return;
    }
    /* Volume, tempo, swing: touched while turning, so that Live shows the value */
    int touch = jog == JOG_VOLUME ? N_VOLUME_TOUCH : N_TEMPO_TOUCH;
    if (jog_touch_note != touch) {
        if (jog_touch_note >= 0)
            note(jog_touch_note, 0);
        note(touch, 127);
        jog_touch_note = touch;
    }
    jog_touch_until = now_ms() + 800;
    pass_shift();                             /* Shift: fine tempo, groove amount */
    relative(jog == JOG_VOLUME ? P_VOLUME : P_TEMPO, delta);
}

static void strip(int position)
{
    if (position > strip_max)
        strip_max = position;
    int touched = position > 0;
    int value = touched ? position * 16383 / (strip_max > 1 ? strip_max : 1) : 0;
    if (!touched)
        release_strip_touch();
    if (strip_mode == STRIP_PUSH) {
        if (touched && !strip_touch_sent) {
            note(N_STRIP_TOUCH, 127);
            strip_touch_sent = 1;
        }
        if (touched) {
            pitch_bend(value);
        } else if (strip_touched && strip_config & 0x20) {       /* auto return: to the center or the bottom */
            pitch_bend(strip_config & 0x40 ? 8192 : 0);
        }
    } else if (strip_mode == STRIP_PITCH) {
        pitch_bend(touched ? value : 8192);
    } else if (touched) {
        uint8_t m[3] = { 0xB0, 1, (uint8_t)(value >> 7) };
        midi_send(m, 3);
    }
    strip_touched = touched;
    if (touched)
        strip_value = value;
    else if (strip_mode == STRIP_PITCH || (strip_mode == STRIP_PUSH && strip_config & 0x20))
        strip_value = strip_mode == STRIP_PITCH || strip_config & 0x40 ? 8192 : 0;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* LEDs from Live's colors */

/* The Maschine LED palette, approximately */
static const uint32_t ni_rgb[17] = {
    0x000000, 0xff2020, 0xff7a10, 0xffa040, 0xffc020, 0xfff020, 0xa0ff20, 0x20ff40, 0x40ffa0, 0x20ffff,
    0x20c0ff, 0x2060ff, 0x8060ff, 0xa040ff, 0xc020ff, 0xff20ff, 0xff2090,
};

/* Live color index -> LED byte. mono: a white LED. Channel 0 is steady, 6..15 pulse or blink. */
static uint8_t live_led(int index, int channel, int mono)
{
    if (!index)
        return 0;
    int r = 255, g = 255, b = 255, w = 255;
    if (palette_seen) {
        r = palette[index][0];
        g = palette[index][1];
        b = palette[index][2];
        w = palette[index][3];
    }
    int max = r > g ? r : g;
    max = b > max ? b : max;
    /* White LEDs use the white channel of the palette. Live sends 14 for half-lit (white 28), 122 or 127 for on. */
    int lum = mono ? w : max;
    if (lum < 8)
        return 0;
    int bright = lum >= (mono ? 0x40 : 0x60);
    int state = channel >= 6 ? (bright ? S_FLASH : S_DIM_FLASH) : (bright ? S_BRIGHT : S_DIM);
    if (mono)
        return led_byte(C_WHITE, state);
    int min = r < g ? r : g;
    min = b < min ? b : min;
    if (max < 8 || (max - min) * 4 < max)
        return led_byte(C_WHITE, state);  /* grey or white */
    /* the nearest Maschine color, by direction in RGB space */
    int best = C_WHITE;
    double best_d = 1e9;
    for (int c = 1; c <= 16; c++) {
        double cr = (ni_rgb[c] >> 16) / 255.0, cg = (ni_rgb[c] >> 8 & 0xff) / 255.0, cb = (ni_rgb[c] & 0xff) / 255.0;
        double d = (cr - r / (double)max) * (cr - r / (double)max) + (cg - g / (double)max) * (cg - g / (double)max) +
                   (cb - b / (double)max) * (cb - b / (double)max);
        if (d < best_d) {
            best_d = d;
            best = c;
        }
    }
    return led_byte(best, state);
}

static int playing(void)
{
    /* Live lights Play green while playing, white while stopped */
    int i = live_cc[P_PLAY];
    if (!i || !palette_seen)
        return 0;
    return palette[i][1] > palette[i][0] + 40 && palette[i][1] > palette[i][2] + 40;
}

static uint8_t mono(int on)
{
    return led_byte(C_WHITE, on ? S_BRIGHT : S_DIM);
}

static void update_leds(void)
{
    uint8_t l[NUM_LEDS] = { 0 };
    for (int b = 0; b < NUM_BUTTONS; b++) {
        int led = button_led[b];
        if (led < 0)
            continue;
        const struct mapping *m = &mapping[b];
        const struct action *a = mp_shift ? &m->shift : &m->tap;
        if (held[b] && a->kind != A_UNSUPPORTED) {
            l[led] = mono(1);
        } else if (a->kind == A_CC || a->kind == A_SHIFT_CC) {
            uint8_t v = live_led(live_cc[a->arg], live_cc_ch[a->arg], 1);
            l[led] = v ? v : mono(0);
        } else if (a->kind == A_LOCAL) {
            l[led] = mono(0);
        }
    }
    l[button_led[B_SHIFT]] = mono(mp_shift);
    l[button_led[B_VOLUME]] = mono(jog == JOG_VOLUME);
    l[button_led[B_SWING]] = mono(jog == JOG_SWING);
    l[button_led[B_TEMPO]] = mono(jog == JOG_TEMPO);
    l[button_led[B_PITCH]] = mono(strip_mode == STRIP_PITCH);
    l[button_led[B_MOD]] = mono(strip_mode == STRIP_MOD);
    l[button_led[B_PERFORM]] = mono(strip_mode == STRIP_PUSH);
    l[button_led[B_PAD_MODE]] = mono(overview_open() || held[B_PAD_MODE]);
    l[button_led[B_STEP]] = mono(pad_mode() == MODE_STEP);
    l[button_led[B_SCENE]] = mono(pad_mode() == MODE_SESSION || scene_overlay || held[B_SCENE]);
    l[button_led[B_KEYBOARD]] = mono(pad_mode() == MODE_NOTES);
    l[button_led[B_PLAY]] = live_led(live_cc[P_PLAY], live_cc_ch[P_PLAY], 0);
    if (!l[button_led[B_PLAY]])
        l[button_led[B_PLAY]] = mono(0);
    l[button_led[B_STOP]] = mono(held[B_STOP]);
    l[button_led[B_RESTART]] = mono(held[B_RESTART]);
    if (repeat_latched)
        l[button_led[B_NOTE_REPEAT]] = led_byte(C_WHITE, S_FLASH);

    /* Screen buttons: Push's upper row */
    for (int i = 0; i < 8; i++) {
        int b = i == 7 ? B_BUTTON_8 : B_BUTTON_1 + i;
        l[button_led[b]] = held[b] ? mono(1) : live_led(live_cc[P_UPPER_ROW + i], live_cc_ch[P_UPPER_ROW + i], 1);
    }
    if (power_dialog) {                       /* B5 cancels, B8 powers off */
        for (int i = 0; i < 7; i++)
            l[button_led[B_BUTTON_1 + i]] = i == 4 ? mono(1) : 0;
        l[button_led[B_BUTTON_8]] = led_byte(C_WHITE, S_FLASH);
    }
    /* Groups: tracks, or scenes (repeat rates) while that is what they do */
    int scenes = held[B_NOTE_REPEAT] || repeat_latched || held[B_SCENE] || scene_overlay || mp_shift;
    for (int i = 0; i < 8; i++) {
        int n = scenes ? P_SCENE_TOP - i : P_LOWER_ROW + i;
        uint8_t v = live_led(live_cc[n], live_cc_ch[n], 0);
        l[button_led[B_A + i]] = held[B_A + i] ? led_byte(C_WHITE, S_BRIGHT) : v;
    }
    /* 4-D encoder arrows: where Live can navigate */
    static const int arrows[4][2] = { { B_ENC_UP, P_NAV_UP }, { B_ENC_DOWN, P_NAV_DOWN }, { B_ENC_LEFT, P_NAV_LEFT },
                                      { B_ENC_RIGHT, P_NAV_RIGHT } };
    for (int i = 0; i < 4; i++) {
        uint8_t v = live_cc[arrows[i][1]] ? led_byte(C_BLUE, S_BRIGHT) : led_byte(C_BLUE, S_DIM);
        l[button_led[arrows[i][0]]] = held[arrows[i][0]] ? led_byte(C_WHITE, S_BRIGHT) : v;
    }

    /* Pads */
    int mode = pad_mode();
    for (int p = 0; p < 16; p++) {
        if (overview_open()) {
            const int *q = quadrant[mode];
            int qx, qy;
            if (!overview_selector(p, &qx, &qy))
                l[LED_PAD + p] = 0;
            else if (qx == q[0] && qy == q[1])
                l[LED_PAD + p] = led_byte(C_WHITE, S_BRIGHT);
            else
                l[LED_PAD + p] = led_byte(mode_color[mode], S_DIM);
            continue;
        }
        int n = pad_push_note(p);
        uint8_t v = live_led(live_note[n], live_note_ch[n], 0);
        if (pad_note_held[p] >= 0)
            v = led_byte(C_WHITE, S_BRIGHT);
        l[LED_PAD + p] = v;
    }

    /* Touch strip: Live's lights when it draws them (bit 0 of the strip mode), else the position */
    for (int i = 0; i < NUM_STRIP_LEDS; i++) {
        int on = 0;
        if (strip_mode == STRIP_PUSH && strip_config & 0x01) {
            int k = i * 31 / (NUM_STRIP_LEDS - 1);           /* Push LED 0 is at the bottom, the left here */
            int level = strip_lights[k];
            on = level >= 4 ? 2 : level ? 1 : 0;
        } else {
            int pos = strip_value * (NUM_STRIP_LEDS - 1) / 16383;
            int from_center = strip_mode == STRIP_PITCH || (strip_mode == STRIP_PUSH && strip_config & 0x10);
            int center = (NUM_STRIP_LEDS - 1) / 2;
            if (from_center)
                on = (i >= center && i <= pos) || (i <= center && i >= pos) ? 2 : 0;
            else
                on = (strip_touched || strip_value) && i <= pos ? 2 : 0;
        }
        l[LED_STRIP + i] = on ? led_byte(C_CYAN, on == 2 ? S_BRIGHT : S_DIM) : 0;
    }

    if (power_dialog)
        for (int p = 0; p < 16; p++)
            l[LED_PAD + p] = led_byte(C_RED, S_DIM);

    set_leds(l);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Status bands: above and below the Push display */

enum { BAND_H = 56, TEXT_GREY = 0x8c8c8c, TEXT_WHITE = 0xe8e8e8, TEXT_YELLOW = 0xf2c230, TEXT_RED = 0xff5a5a,
       TEXT_GREEN = 0x1fc98a };

/*
 * The power off dialog, on the whole framebuffer: the caller holds the display (display_hold).
 * Left display: the question. Right display: Cancel under B5 and Power off under B8, and the time left.
 */
static void draw_power_dialog(void)
{
    enum { W = 960, H = 272, HALF = W / 2, BW = W / 8 };
    enum { BG = 0x0d0d0f, RED = 0xe5484d, TEXT = 0xf2f2f4, DIM = 0x8e8e96, LINE = 0x5a5a62, TRACK = 0x26262b };
    static uint32_t px[W * H];
    struct canvas c = { px, W, H };
    if (fb_w != W || fb_h != H)
        return;
    canvas_clear(&c, BG);

    /* Left display */
    draw_power_icon(&c, HALF / 2, 78, 26, 6, RED);
    draw_text_centered(&c, FONT_BIG, 0, HALF, 122, "Power off?", TEXT);
    draw_text_centered(&c, FONT_LABEL, 0, HALF, 182, "The Maschine+ shuts down,", DIM);
    draw_text_centered(&c, FONT_LABEL, 0, HALF, 202, "and Live loses its Push.", DIM);

    /* Right display: the buttons under B5 and B8 */
    int x5 = HALF, x8 = W - BW;
    draw_round_rect(&c, x5 + 10, 14, x5 + BW - 10, 62, 10, 2, LINE);
    draw_text_centered(&c, FONT_BOLD, x5, x5 + BW, 29, "Cancel", TEXT);
    draw_round_rect(&c, x8 + 10, 14, x8 + BW - 10, 62, 10, 0, RED);
    draw_text_centered(&c, FONT_BOLD, x8, x8 + BW, 29, "Power off", 0xffffff);
    draw_text_centered(&c, FONT_LABEL, HALF, W, 128, "B8 or the 4-D encoder: power off", TEXT);
    draw_text_centered(&c, FONT_LABEL, HALF, W, 152, "Any other button: cancel", DIM);

    /* The time left until the dialog closes */
    uint64_t now = now_ms(), left = power_dialog_until > now ? power_dialog_until - now : 0;
    int bx0 = HALF + 60, bx1 = W - 60, bx = bx0 + (int)((bx1 - bx0) * left / POWER_DIALOG_MS);
    draw_round_rect(&c, bx0, 222, bx1, 226, 2, 0, TRACK);
    if (bx > bx0 + 4)
        draw_round_rect(&c, bx0, 222, bx, 226, 2, 0, DIM);
    canvas_show(&c, 0);
}

static void draw_status(void)
{
    static uint32_t px[BAND_H * 960];
    if (!fb || fb_w > 960 || fb_y0 < BAND_H)
        return;
    struct canvas band = { px, fb_w, BAND_H };
    char s[128];
    int w = fb_w, mode = pad_mode();
    const int *q = quadrant[mode];
    static const char *const qname[2][2] = { { "TL", "BL" }, { "TR", "BR" } };

    if (power_dialog) {
        draw_power_dialog();
        return;
    }

    /* Above: pads, jog, strip, modifiers */
    canvas_clear(&band, 0);
    uint32_t mode_text = mode_color[mode] == C_GREEN ? TEXT_GREEN : TEXT_WHITE;
    int x = draw_text(&band, FONT_LABEL, 12, 10, mode_name[mode], mode_text);
    if (mode == MODE_SESSION)
        snprintf(s, sizeof s, "   8x8 %s   tracks %d-%d, scenes %d-%d", qname[q[0]][q[1]], 4 * q[0] + 1,
                 4 * q[0] + 4, 4 * q[1] + 1, 4 * q[1] + 4);
    else
        snprintf(s, sizeof s, "   8x8 %s   columns %d-%d, rows %d-%d", qname[q[0]][q[1]], 4 * q[0] + 1,
                 4 * q[0] + 4, 4 * q[1] + 1, 4 * q[1] + 4);
    draw_text(&band, FONT_LABEL, x, 10, s, TEXT_GREY);
    snprintf(s, sizeof s, "JOG %s     STRIP %s", jog_name[jog], strip_name[strip_mode]);
    x = w - 12 - text_width(FONT_LABEL, s);
    draw_text(&band, FONT_LABEL, x, 10, s, jog == JOG_NAVIGATE ? TEXT_GREY : TEXT_YELLOW);
    x = 12;
    if (mp_shift)
        x = draw_text(&band, FONT_LABEL, x, 32, "SHIFT  ", TEXT_YELLOW);
    static const struct { int b; const char *name; } mods[] = {
        { B_ERASE, "DELETE  " }, { B_DUPLICATE, "DUPLICATE  " }, { B_SELECT, "SELECT  " }, { B_SOLO, "SOLO  " },
        { B_MUTE, "MUTE  " }, { B_FIXED_VEL, "ACCENT  " },
    };
    for (size_t i = 0; i < sizeof mods / sizeof mods[0]; i++)
        if (held[mods[i].b]) {
            const struct action *a = &active[mods[i].b];
            x = draw_text(&band, FONT_LABEL, x, 32, a->kind == A_CC && mp_shift ? a->label : mods[i].name, TEXT_WHITE);
        }
    if (repeat_latched)
        x = draw_text(&band, FONT_LABEL, x, 32, "REPEAT LATCHED  ", TEXT_YELLOW);
    canvas_show(&band, fb_y0 - BAND_H);

    /* Below: what a held or latched control does now, or the last message */
    canvas_clear(&band, 0);
    const char *hint = NULL;
    uint32_t color = TEXT_GREY;
    if (overview_open())
        hint = "8x8 OVERVIEW: pads 5 6 / 1 2 are the grid's quarters (top left, top right / bottom left, bottom right)";
    else if (held[B_NOTE_REPEAT] || repeat_latched)
        hint = "A 1/4   B 1/4T   C 1/8   D 1/8T   E 1/16   F 1/16T   G 1/32   H 1/32T";
    else if (held[B_SCENE] || scene_overlay)
        hint = "A-H: launch scenes 1-8";
    else if (mp_shift)
        hint = "A-H scenes  |  pads: 1 undo  2 redo  3/4 prev/next  5 quantize  15/16 octave  |  4-D: quadrant";
    if (message_until > now_ms()) {
        hint = message;
        color = strstr(message, "not supported") || strstr(message, "More than") ? TEXT_RED : TEXT_WHITE;
    }
    if (hint)
        draw_text(&band, FONT_LABEL, 12, 10, hint, color);
    canvas_show(&band, fb_y0 + PUSH_H);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Entry points */

void surface_start(void)
{
    pthread_mutex_lock(&lock);
    update_leds();
    draw_status();
    pthread_mutex_unlock(&lock);
}

void surface_reset(void)
{
    pthread_mutex_lock(&lock);
    memset(live_cc, 0, sizeof live_cc);
    memset(live_cc_ch, 0, sizeof live_cc_ch);
    memset(live_note, 0, sizeof live_note);
    memset(live_note_ch, 0, sizeof live_note_ch);
    memset(palette, 0, sizeof palette);
    palette_seen = 0;
    strip_config = 0x78;
    memset(strip_lights, 0, sizeof strip_lights);
    /* What this side assumed about Live's state. Live starts with Shift and Repeat released, in tempo mode. */
    push_shift = 0;
    repeat_latched = 0;
    live_swing_mode = 0;
    step_mode = 0;
    if (jog == JOG_SWING)
        jog = JOG_NAVIGATE;
    jog_touch_note = -1;
    jog_nav_touched = 0;
    strip_touch_sent = 0;
    for (int p = 0; p < 16; p++)
        pad_note_held[p] = -1;
    for (int b = 0; b < NUM_BUTTONS; b++)
        active[b].kind = A_NONE;
    status_dirty = 1;
    pthread_mutex_unlock(&lock);
}

void surface_button(int b, int pressed)
{
    if (b < 0 || b >= NUM_BUTTONS)
        return;
    pthread_mutex_lock(&lock);
    DBG("button %d %s", b, pressed ? "down" : "up");
    button(b, pressed);
    pthread_mutex_unlock(&lock);
}

void surface_knob(int k, int steps)
{
    pthread_mutex_lock(&lock);
    if (!power_dialog) {
        pass_shift();                         /* Shift: fine adjustment */
        relative(P_ENCODER_1 + k, steps);
    }
    pthread_mutex_unlock(&lock);
}

void surface_encoder(int delta)
{
    pthread_mutex_lock(&lock);
    if (!power_dialog)
        encoder(delta);
    pthread_mutex_unlock(&lock);
}

void surface_pad(int p, int kind, int value)
{
    if (p < 0 || p >= 16)
        return;
    pthread_mutex_lock(&lock);
    pad(p, kind, value);
    pthread_mutex_unlock(&lock);
}

void surface_strip(int position)
{
    pthread_mutex_lock(&lock);
    strip(position);
    pthread_mutex_unlock(&lock);
}

void surface_tick(void)
{
    static int last_overview, last_message;
    pthread_mutex_lock(&lock);
    uint64_t now = now_ms();
    if (jog_touch_note >= 0 && now > jog_touch_until) {
        note(jog_touch_note, 0);
        jog_touch_note = -1;
    }
    if (held[B_FILE] && !used[B_FILE] && active[B_FILE].kind == A_NONE && now - press_ms[B_FILE] >= POWER_HOLD_MS) {
        used[B_FILE] = 1;                     /* no Sets at release */
        display_hold(1);
        power_dialog = 1;
        power_dialog_until = now + POWER_DIALOG_MS;
        status_dirty = 1;
    }
    static uint64_t dialog_drawn;
    if (power_dialog && now - dialog_drawn >= 100) {
        dialog_drawn = now;
        status_dirty = 1;
    }
    if (power_dialog && now > power_dialog_until) {
        power_dialog = 0;
        display_hold(0);
        status_dirty = 1;
    }
    int overview = overview_open(), msg = message_until > now;
    if (overview != last_overview || msg != last_message)
        status_dirty = 1;
    last_overview = overview;
    last_message = msg;
    update_leds();
    if (status_dirty) {
        status_dirty = 0;
        draw_status();
    }
    pthread_mutex_unlock(&lock);
}

void surface_live_message(uint8_t status, uint8_t d0, uint8_t d1)
{
    pthread_mutex_lock(&lock);
    int ch = status & 0x0f;
    switch (status & 0xF0) {
    case 0xB0:
        if (live_cc[d0] != d1)
            DBG("<- CC %d %d ch %d", d0, d1, ch);
        live_cc[d0] = d1;
        live_cc_ch[d0] = (uint8_t)ch;
        if (d0 == P_SESSION || d0 == P_NOTE)
            status_dirty = 1;
        break;
    case 0x90:
        live_note[d0] = d1;
        live_note_ch[d0] = (uint8_t)ch;
        break;
    case 0x80:
        live_note[d0] = 0;
        break;
    default:
        break;
    }
    pthread_mutex_unlock(&lock);
}

void surface_live_sysex(const uint8_t *m, size_t len)
{
    if (len < 8)
        return;
    pthread_mutex_lock(&lock);
    switch (m[6]) {
    case 0x03:            /* palette entry: index, r, g, b, white; each 7 bits + 1 bit */
        if (len >= 17) {
            int i = m[7] & 0x7f;
            for (int c = 0; c < 4; c++)
                palette[i][c] = (uint8_t)(m[8 + 2 * c] | (m[9 + 2 * c] & 1) << 7);
            palette_seen = 1;
        }
        break;
    case 0x17:            /* touch strip mode */
        strip_config = m[7];
        DBG("touch strip mode 0x%02x", strip_config);
        break;
    case 0x19:            /* touch strip lights: 2 LEDs of 3 bits per byte, LED 0 at the bottom */
        for (size_t i = 0; i < 16 && 7 + i < len - 1; i++) {
            strip_lights[2 * i] = m[7 + i] & 7;
            strip_lights[2 * i + 1] = m[7 + i] >> 3 & 7;
        }
        break;
    default:
        break;
    }
    pthread_mutex_unlock(&lock);
}
