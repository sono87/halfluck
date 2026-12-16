/* Classic Controller -> N64 pad (libogc side; see ultra/os_cont.c for the GC pad). */
#include <gccore.h>
#include <math.h>
#include <wiiuse/wpad.h>
#include "../ultra/host_input.h"
#include "log.h"
#include "texture_pack.h"

/* N64 button bits (PR/os.h) */
#define N64_A 0x8000
#define N64_B 0x4000
#define N64_Z 0x2000
#define N64_START 0x1000
#define N64_DU 0x0800
#define N64_DD 0x0400
#define N64_DL 0x0200
#define N64_DR 0x0100
#define N64_L 0x0020
#define N64_R 0x0010
#define N64_CU 0x0008
#define N64_CD 0x0004
#define N64_CL 0x0002
#define N64_CR 0x0001

#define STICK_N64_MAX 80
#define CSTICK_THRESHOLD 20

/* Stick reading from the raw positions with our own calibration.
 * libogc's ang/mag come from the calibration block the extension reports, and
 * third-party pads (8BitDo receivers, Wii U Pro style pads, some nunchuks)
 * report a block whose centre does not match the real rest position: the
 * player then walks on his own although the stick has no drift. So: the rest
 * position is taken when the extension is first seen (stick untouched), the
 * range grows with what the stick actually reaches, and a deadzone like the
 * GameCube pad's sits around the rest position. */
typedef struct {
    int valid, exp_type;
    float cx, cy;              /* rest position (raw units) */
    float px, nx, py, ny;      /* reach right/left/up/down from the rest position */
} stick_cal_t;

static stick_cal_t stick_cal[4][2]; /* [channel][left/right stick] */

#define STICK_DEADZONE 0.15f   /* fraction of the reach */

static void stick_cal_reset(int ch)
{
    stick_cal[ch & 3][0].valid = stick_cal[ch & 3][1].valid = 0;
}

static int cal_sane(const joystick_t *js)
{
    return js->min.x < js->center.x && js->center.x < js->max.x &&
           js->min.y < js->center.y && js->center.y < js->max.y &&
           js->max.x - js->min.x >= 8 && js->max.y - js->min.y >= 8;
}

static void js_xy_cal(const joystick_t *js, int ch, int which, int exp_type, int *x, int *y)
{
    stick_cal_t *c = &stick_cal[ch & 3][which & 1];
    float rx = js->pos.x, ry = js->pos.y, dx, dy, fx, fy, m;
    if (!c->valid || c->exp_type != exp_type) {
        float ncx, ncy, span;
        if (cal_sane(js)) {
            ncx = js->center.x;
            ncy = js->center.y;
            span = 0.5f * (float)((js->max.x - js->min.x) < (js->max.y - js->min.y) ? (js->max.x - js->min.x)
                                                                                    : (js->max.y - js->min.y));
        } else {
            /* raw scale guess: 6-bit left / 5-bit right on a real Classic, 8-bit on HD pads */
            int big = js->pos.x > 63 || js->pos.y > 63;
            float full = big ? 255.0f : (which ? 31.0f : 63.0f);
            ncx = ncy = full * 0.5f;
            span = full * 0.35f;
        }
        if (span < 4.0f) span = 4.0f;
        /* rest position = where the stick is now, unless it is clearly held over */
        if (fabsf(rx - ncx) < 0.6f * span && fabsf(ry - ncy) < 0.6f * span) {
            c->cx = rx;
            c->cy = ry;
        } else {
            c->cx = ncx;
            c->cy = ncy;
        }
        c->px = c->nx = c->py = c->ny = span * 0.8f;
        c->valid = 1;
        c->exp_type = exp_type;
        log_printf("input: stick %d poort %d raw %d,%d cal min %d,%d mid %d,%d max %d,%d -> rust %.1f,%.1f bereik %.1f\n",
                   which, ch + 1, js->pos.x, js->pos.y, js->min.x, js->min.y, js->center.x, js->center.y,
                   js->max.x, js->max.y, c->cx, c->cy, c->px);
    }
    dx = rx - c->cx;
    dy = ry - c->cy;
    /* the reach only grows: a full push always gives full speed */
    if (dx > c->px) c->px = dx;
    if (-dx > c->nx) c->nx = -dx;
    if (dy > c->py) c->py = dy;
    if (-dy > c->ny) c->ny = -dy;
    fx = dx >= 0 ? dx / c->px : dx / c->nx;
    fy = dy >= 0 ? dy / c->py : dy / c->ny;
    m = sqrtf(fx * fx + fy * fy);
    if (m <= STICK_DEADZONE) {
        *x = *y = 0;
        return;
    }
    {
        /* radial deadzone, rescaled so movement starts smoothly at its edge */
        float s = (m > 1.0f ? 1.0f : m);
        s = (s - STICK_DEADZONE) / (1.0f - STICK_DEADZONE) / m;
        *x = (int)(fx * s * STICK_N64_MAX);
        *y = (int)(fy * s * STICK_N64_MAX);
    }
}

static int8_t clamp(int v)
{
    if (v > STICK_N64_MAX) v = STICK_N64_MAX;
    if (v < -STICK_N64_MAX) v = -STICK_N64_MAX;
    return (int8_t)v;
}

volatile int host_home_pressed; /* HOME on any Wii Remote / Classic: back to the loader */

static mutex_t input_mtx = LWP_MUTEX_NULL;
void host_input_lock(void)
{
    if (input_mtx == LWP_MUTEX_NULL) LWP_MutexInit(&input_mtx, false);
    LWP_MutexLock(input_mtx);
}
void host_input_unlock(void) { LWP_MutexUnlock(input_mtx); }

static int graphics_combo_seen;

int host_graphics_combo(int pressed)
{
    graphics_combo_seen |= pressed;
    return pressed;
}

void host_finish_graphics_poll(void)
{
    static int held;
    if (graphics_combo_seen && !held) wii_graphics_request_toggle();
    held = graphics_combo_seen;
    graphics_combo_seen = 0;
}

void host_wpad_scan(void) { WPAD_ScanPads(); }
void host_wpad_rumble(int ch, int on) { WPAD_Rumble(ch, on); }

int host_classic_read(int ch, host_pad_t *p)
{
    u32 type, b;
    int x, y;
    if (WPAD_Probe(ch, &type) != WPAD_ERR_NONE) {
        stick_cal_reset(ch);
        return 0;
    }
    WPADData *d = WPAD_Data(ch);
    if (!d || d->err != WPAD_ERR_NONE || d->exp.type != WPAD_EXP_CLASSIC) return 0;
    b = d->btns_h;
    {
        static u32 last_b[4];
        static int nlog;
        if (b != last_b[ch & 3] && nlog < 400) {
            nlog++;
            log_printf("input raw: Classic poort %d knoppen %08x\n", ch + 1, (unsigned)b);
            last_b[ch & 3] = b;
        }
    }
    if (b & (WPAD_CLASSIC_BUTTON_HOME | WPAD_BUTTON_HOME)) host_home_pressed = 1;
    /* L+R+ZL/ZR+PLUS: quit to the loader (same combo as on a GameCube pad) */
    if ((b & WPAD_CLASSIC_BUTTON_FULL_L) && (b & WPAD_CLASSIC_BUTTON_FULL_R) && (b & WPAD_CLASSIC_BUTTON_PLUS) &&
        (b & (WPAD_CLASSIC_BUTTON_ZL | WPAD_CLASSIC_BUTTON_ZR)))
        host_home_pressed = 1;
    p->button = 0;
    p->stick_x = p->stick_y = 0;
    if (ch == 0 && host_graphics_combo(
        (b & (WPAD_CLASSIC_BUTTON_FULL_L | WPAD_CLASSIC_BUTTON_FULL_R | WPAD_CLASSIC_BUTTON_UP)) ==
             (WPAD_CLASSIC_BUTTON_FULL_L | WPAD_CLASSIC_BUTTON_FULL_R | WPAD_CLASSIC_BUTTON_UP))) return 1;
    js_xy_cal(&d->exp.classic.ljs, ch, 0, WPAD_EXP_CLASSIC, &x, &y);
    p->stick_x = clamp(x);
    p->stick_y = clamp(y);
    if (b & WPAD_CLASSIC_BUTTON_A) p->button |= N64_A;
    if (b & WPAD_CLASSIC_BUTTON_B) p->button |= N64_B;
    if (b & WPAD_CLASSIC_BUTTON_ZR) p->button |= N64_Z;
    if (b & (WPAD_CLASSIC_BUTTON_ZL | WPAD_CLASSIC_BUTTON_FULL_R)) p->button |= N64_R;
    if (b & WPAD_CLASSIC_BUTTON_FULL_L) p->button |= N64_L;
    if (b & WPAD_CLASSIC_BUTTON_PLUS) p->button |= N64_START;
    if (b & WPAD_CLASSIC_BUTTON_UP) p->button |= N64_DU;
    if (b & WPAD_CLASSIC_BUTTON_DOWN) p->button |= N64_DD;
    if (b & WPAD_CLASSIC_BUTTON_LEFT) p->button |= N64_DL;
    if (b & WPAD_CLASSIC_BUTTON_RIGHT) p->button |= N64_DR;
    if (b & WPAD_CLASSIC_BUTTON_X) p->button |= N64_CU;
    if (b & WPAD_CLASSIC_BUTTON_Y) p->button |= N64_CL;
    js_xy_cal(&d->exp.classic.rjs, ch, 1, WPAD_EXP_CLASSIC, &x, &y);
    if (x > CSTICK_THRESHOLD) p->button |= N64_CR;
    if (x < -CSTICK_THRESHOLD) p->button |= N64_CL;
    if (y > CSTICK_THRESHOLD) p->button |= N64_CU;
    if (y < -CSTICK_THRESHOLD) p->button |= N64_CD;
    return 1;
}

/* Wii Remote, with or without Nunchuk.
 *  + Nunchuk:  stick = stick, B (trigger) = Z (fire), Z = R (aim), C = A (weapon),
 *              A = B (action/reload), D-pad = C buttons (look/strafe),
 *              + = Start, - = L, 1/2 = D-pad up/down
 *  sideways:   D-pad = stick, 2 = Z (fire), 1 = B (action), A = A (weapon),
 *              B = R (aim), + = Start, - = C-down */
int host_wiimote_read(int ch, host_pad_t *p)
{
    u32 type, b;
    int x, y;
    if (WPAD_Probe(ch, &type) != WPAD_ERR_NONE) {
        stick_cal_reset(ch);
        return 0;
    }
    WPADData *d = WPAD_Data(ch);
    if (!d || d->err != WPAD_ERR_NONE) return 0;
    if (d->exp.type == WPAD_EXP_NONE) stick_cal_reset(ch);
    if (d->exp.type != WPAD_EXP_NONE && d->exp.type != WPAD_EXP_NUNCHUK) return 0;
    b = d->btns_h;
    {
        static u32 last_b[4];
        static int nlog;
        if (b != last_b[ch & 3] && nlog < 400) {
            nlog++;
            log_printf("input raw: Wii Remote poort %d (exp %d) knoppen %08x\n", ch + 1, d->exp.type, (unsigned)b);
            last_b[ch & 3] = b;
        }
    }
    if (b & WPAD_BUTTON_HOME) host_home_pressed = 1;
    p->button = 0;
    p->stick_x = p->stick_y = 0;
    if (ch == 0 && host_graphics_combo(
        (b & (WPAD_BUTTON_PLUS | WPAD_BUTTON_MINUS | WPAD_BUTTON_UP)) ==
             (WPAD_BUTTON_PLUS | WPAD_BUTTON_MINUS | WPAD_BUTTON_UP))) return 1;
    if (d->exp.type == WPAD_EXP_NUNCHUK) {
        js_xy_cal(&d->exp.nunchuk.js, ch, 0, WPAD_EXP_NUNCHUK, &x, &y);
        p->stick_x = clamp(x);
        p->stick_y = clamp(y);
        if (b & WPAD_BUTTON_B) p->button |= N64_Z;
        if (b & WPAD_NUNCHUK_BUTTON_Z) p->button |= N64_R;
        if (b & WPAD_NUNCHUK_BUTTON_C) p->button |= N64_A;
        if (b & WPAD_BUTTON_A) p->button |= N64_B;
        if (b & WPAD_BUTTON_UP) p->button |= N64_CU;
        if (b & WPAD_BUTTON_DOWN) p->button |= N64_CD;
        if (b & WPAD_BUTTON_LEFT) p->button |= N64_CL;
        if (b & WPAD_BUTTON_RIGHT) p->button |= N64_CR;
        if (b & WPAD_BUTTON_PLUS) p->button |= N64_START;
        if (b & WPAD_BUTTON_MINUS) p->button |= N64_L;
        if (b & WPAD_BUTTON_1) p->button |= N64_DU;
        if (b & WPAD_BUTTON_2) p->button |= N64_DD;
    } else {
        /* held sideways: the remote's UP points left */
        if (b & WPAD_BUTTON_UP) p->stick_x = -STICK_N64_MAX;
        if (b & WPAD_BUTTON_DOWN) p->stick_x = STICK_N64_MAX;
        if (b & WPAD_BUTTON_RIGHT) p->stick_y = STICK_N64_MAX;
        if (b & WPAD_BUTTON_LEFT) p->stick_y = -STICK_N64_MAX;
        if (b & WPAD_BUTTON_2) p->button |= N64_Z;
        if (b & WPAD_BUTTON_1) p->button |= N64_B;
        if (b & WPAD_BUTTON_A) p->button |= N64_A;
        if (b & WPAD_BUTTON_B) p->button |= N64_R;
        if (b & WPAD_BUTTON_PLUS) p->button |= N64_START;
        if (b & WPAD_BUTTON_MINUS) p->button |= N64_CD;
    }
    return 1;
}
