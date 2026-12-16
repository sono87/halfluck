/*
 * SI devices: controllers (GameCube pad / Classic Controller -> N64 pad),
 * rumble (GC motor / Wiimote), and the 4 Kbit EEPROM saved to SD.
 *
 * Default GC layout (the game's control style 1.1):
 *   stick=stick  A=A  B=B  R=Z (fire)  L=R (aim)  Z=graphics mode
 *   C-stick=C buttons  D-pad=D-pad  Start=Start  X=C-down  Y=C-up
 * Classic Controller: ZR=Z  ZL/R=R  L=L  right stick=C buttons  +=Start
 */
#include <stdio.h>
#include <math.h>
#include <ogc/pad.h>
#include "shim.h"
#include "host_input.h"
void log_printf(const char *fmt, ...);

#define STICK_N64_MAX 80
#define CSTICK_THRESHOLD 40
#define GC_DEADZONE 18   /* raw PAD units, radius */
#define GC_FULL 85       /* raw PAD units that give a full push */

static OSContPad latched[MAXCONTROLLERS];
void (*shim_input_hook)(OSContPad *p0); /* autotest: scripted input on port 1 */
static u8 present_mask;
static s8 device_at[MAXCONTROLLERS] = {-1, -1, -1, -1};
void (*shim_mp_input_hook)(OSContPad *, int);
extern int get_selected_num_players(void);

static s8 clamp_stick(int v)
{
    if (v > STICK_N64_MAX) v = STICK_N64_MAX;
    if (v < -STICK_N64_MAX) v = -STICK_N64_MAX;
    return (s8)v;
}

/* <app folder>/n64layout present -> triggers mapped for an N64 pad */
static int n64_layout(void)
{
    static int layout = -1;
    if (layout < 0) {
        extern const char *app_path(const char *);
        FILE *f = fopen(app_path("n64layout"), "rb");
        layout = f != NULL;
        if (f) fclose(f);
        log_printf("input: trigger-indeling %s\n", layout ? "N64 (bestand n64layout)" : "GameCube");
    }
    return layout;
}

static int read_gc(int ch, OSContPad *p)
{
    u32 b;
    int cx, cy;
    extern unsigned wii_test_gc_buttons(int channel, unsigned buttons);
    b = wii_test_gc_buttons(ch, PAD_ButtonsHeld(ch));
    /* many adapters (and N64/Switch pads behind them) report the triggers only
     * as analog values without the digital end-stop click */
    if (PAD_TriggerL(ch) > 90) b |= PAD_TRIGGER_L;
    if (PAD_TriggerR(ch) > 90) b |= PAD_TRIGGER_R;
    /* L+R+Z+START: quit to the loader */
    if ((b & (PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_TRIGGER_Z | PAD_BUTTON_START)) ==
        (PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_TRIGGER_Z | PAD_BUTTON_START))
        host_home_pressed = 1;
    {
        static u32 last_b[4] = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
        static int nlog;
        if (b != last_b[ch & 3] && nlog < 400) {
            nlog++;
            log_printf("input raw: GC poort %d knoppen %04x trigL %d trigR %d stick %d,%d cstick %d,%d\n", ch + 1,
                       (unsigned)b, PAD_TriggerL(ch), PAD_TriggerR(ch), PAD_StickX(ch), PAD_StickY(ch),
                       PAD_SubStickX(ch), PAD_SubStickY(ch));
            last_b[ch & 3] = b;
        }
    }
    {
        /* Radial deadzone. Pads behind adapters (8BitDo, Switch Online N64 pad)
         * come to rest up to ~14 units off centre (seen in the Wii log), which
         * the old 8-unit square deadzone let through: the player walked on his
         * own. Movement is rescaled so it starts smoothly at the edge and a
         * full push (~88) still gives full speed. */
        int sx = PAD_StickX(ch), sy = PAD_StickY(ch);
        int m2 = sx * sx + sy * sy;
        if (m2 <= GC_DEADZONE * GC_DEADZONE) {
            sx = sy = 0;
        } else {
            float m = sqrtf((float)m2);
            float s = (m - GC_DEADZONE) / (GC_FULL - GC_DEADZONE);
            if (s > 1.0f) s = 1.0f;
            sx = (int)(sx / m * s * STICK_N64_MAX);
            sy = (int)(sy / m * s * STICK_N64_MAX);
        }
        p->stick_x = clamp_stick(sx);
        p->stick_y = clamp_stick(sy);
    }
    int adapter = n64_layout();
    int graphics_chord = (b & (PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_BUTTON_UP)) ==
                              (PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_BUTTON_UP);
    int z_switch = !adapter && (b & PAD_TRIGGER_Z);
    if (ch == 0) host_graphics_combo(graphics_chord || z_switch);
    if (ch == 0 && graphics_chord) {
        p->stick_x = p->stick_y = 0;
        return 1;
    }
    if (b & PAD_BUTTON_A) p->button |= A_BUTTON;
    if (b & PAD_BUTTON_B) p->button |= B_BUTTON;
    if (adapter) {
        /* N64 / Switch Online N64 pad behind a GC adapter: its R arrives as GC R,
         * its Z as GC L and its L as GC Z */
        if (b & PAD_TRIGGER_R) p->button |= R_TRIG;
        if (b & PAD_TRIGGER_L) p->button |= Z_TRIG;
        if (b & PAD_TRIGGER_Z) p->button |= L_TRIG;
    } else {
        if (b & PAD_TRIGGER_R) p->button |= Z_TRIG;
        if (b & PAD_TRIGGER_L) p->button |= R_TRIG;
    }
    if (b & PAD_BUTTON_START) p->button |= START_BUTTON;
    if (b & PAD_BUTTON_UP) p->button |= U_JPAD;
    if (b & PAD_BUTTON_DOWN) p->button |= D_JPAD;
    if (b & PAD_BUTTON_LEFT) p->button |= L_JPAD;
    if (b & PAD_BUTTON_RIGHT) p->button |= R_JPAD;
    if (b & PAD_BUTTON_X) p->button |= D_CBUTTONS;
    if (b & PAD_BUTTON_Y) p->button |= U_CBUTTONS;
    cx = PAD_SubStickX(ch);
    cy = PAD_SubStickY(ch);
    if (cx > CSTICK_THRESHOLD) p->button |= R_CBUTTONS;
    if (cx < -CSTICK_THRESHOLD) p->button |= L_CBUTTONS;
    if (cy > CSTICK_THRESHOLD) p->button |= U_CBUTTONS;
    if (cy < -CSTICK_THRESHOLD) p->button |= D_CBUTTONS;
    return 1;
}

static int read_classic(int ch, OSContPad *p)
{
    host_pad_t h;
    if (!host_classic_read(ch, &h) && !host_wiimote_read(ch, &h)) return 0;
    p->button = h.button;
    p->stick_x = h.stick_x;
    p->stick_y = h.stick_y;
    return 1;
}

static void poll_all(void)
{
    int ch;
    u32 gc;
    host_input_lock();
    gc = PAD_ScanPads();
    host_wpad_scan();
    {
        /* PAD_ScanPads reports a pad only when a fresh SI sample was ready; the
         * game polls more often than SI samples, so keep a pad "present" (with
         * its last held state) until it has been silent for ~1 s of polls */
        static u16 silent[MAXCONTROLLERS] = {999, 999, 999, 999};
        for (ch = 0; ch < MAXCONTROLLERS; ch++) {
            if (gc & (1 << ch)) silent[ch] = 0;
            else if (silent[ch] < 999) silent[ch]++;
            if (silent[ch] < 240) gc |= 1 << ch;
        }
    }
    /* The channel namespaces are independent. GC 1 and Wii Remote 1
     * must be able to occupy two logical N64 ports at the same time. */
    OSContPad inputs[2 * MAXCONTROLLERS] = {{0}};
    u32 available = 0, assigned = 0;
    extern int bossGetStageNum(void);
    int title = bossGetStageNum() == 90;
    int match = !title && get_selected_num_players() >= 2;
    for (ch = 0; ch < MAXCONTROLLERS; ch++) {
        if ((gc & (1 << ch)) && read_gc(ch, &inputs[ch]))
            available |= 1 << ch;
        if (read_classic(ch, &inputs[MAXCONTROLLERS + ch]))
            available |= 1 << (MAXCONTROLLERS + ch);
    }
    if (!match) {
        /* Remove disconnected devices and close gaps in the menus. */
        int next = 0;
        for (ch = 0; ch < MAXCONTROLLERS; ch++) {
            int device = device_at[ch];
            if (device >= 0 && (available & (1 << device))) {
                device_at[next++] = device;
                assigned |= 1 << device;
            }
        }
        for (; next < MAXCONTROLLERS; next++) device_at[next] = -1;
    } else {
        /* Keep ownership of every port through transient disconnects. */
        for (ch = 0; ch < MAXCONTROLLERS; ch++)
            if (device_at[ch] >= 0) assigned |= 1 << device_at[ch];
    }
    present_mask = 0;
    for (ch = 0; ch < MAXCONTROLLERS; ch++) {
        int device = device_at[ch];
        u32 pending = available & ~assigned;
        if (device < 0 && pending) {
            device = __builtin_ctz(pending);
            device_at[ch] = device;
            assigned |= 1 << device;
        }
        if (device >= 0 && (available & (1 << device))) {
            latched[ch] = inputs[device];
            present_mask |= 1 << ch;
        } else {
            memset(&latched[ch], 0, sizeof(latched[ch]));
            latched[ch].errno = CONT_NO_RESPONSE_ERROR;
        }
    }
    {
        static u32 last_gc = 0xFFFFFFFF, last_mask = 0xFFFFFFFF;
        if (gc != last_gc || present_mask != last_mask) {
            log_printf("input: GC pads mask %x, active ports %x (bit0 = poort 1)\n", (unsigned)gc, (unsigned)present_mask);
            last_gc = gc;
            last_mask = present_mask;
        }
    }
    present_mask |= 1; /* port 1 always answers so the game never sees zero pads */
    latched[0].errno = 0;
    host_finish_graphics_poll();
    host_input_unlock();
    if (shim_input_hook) shim_input_hook(&latched[0]);
    if (shim_mp_input_hook) {
        for (ch = 0; ch < MAXCONTROLLERS; ch++)
            if (present_mask & (1 << ch)) shim_mp_input_hook(&latched[ch], ch);
    }
}

static void fill_status(OSContStatus *st)
{
    int ch;
    for (ch = 0; ch < MAXCONTROLLERS; ch++) {
        if (present_mask & (1 << ch)) {
            st[ch].type = CONT_TYPE_NORMAL;
            st[ch].status = CONT_CARD_ON; /* a "rumble pak" is always inserted */
            st[ch].errno = 0;
        } else {
            st[ch].type = 0;
            st[ch].status = 0;
            st[ch].errno = CONT_NO_RESPONSE_ERROR;
        }
    }
}

s32 osContInit(OSMesgQueue *mq, u8 *bitpattern, OSContStatus *st)
{
    poll_all();
    *bitpattern = present_mask;
    fill_status(st);
    return 0;
}

s32 osContReset(OSMesgQueue *mq, OSContStatus *st)
{
    poll_all();
    fill_status(st);
    return 0;
}

s32 osContStartQuery(OSMesgQueue *mq)
{
    poll_all();
    shim_post_event(OS_EVENT_SI);
    return 0;
}

void osContGetQuery(OSContStatus *st) { fill_status(st); }

s32 osContStartReadData(OSMesgQueue *mq)
{
    poll_all();
    shim_post_event(OS_EVENT_SI);
    return 0;
}

void osContGetReadData(OSContPad *data)
{
    memcpy(data, latched, sizeof(latched));
}

s32 osContSetCh(u8 ch) { return 0; }

/* ---------------------------------------------------------------- rumble */

s32 osPfsInit(OSMesgQueue *mq, OSPfs *pfs, int ch)
{
    pfs->channel = ch;
    return PFS_ERR_DEVICE; /* not a controller pak -> the game probes for rumble */
}

s32 osMotorInit(OSMesgQueue *mq, OSPfs *pfs, int ch)
{
    pfs->channel = ch;
    return (present_mask & (1 << ch)) ? 0 : PFS_ERR_NOPACK;
}

static void motor(int ch, int on)
{
    if (ch < 0 || ch >= MAXCONTROLLERS || device_at[ch] < 0) return;
    int device = device_at[ch];
    if (device < MAXCONTROLLERS)
        PAD_ControlMotor(device, on ? PAD_MOTOR_RUMBLE : PAD_MOTOR_STOP);
    else
        host_wpad_rumble(device - MAXCONTROLLERS, on);
}

s32 osMotorStart(OSPfs *pfs) { motor(pfs->channel, 1); return 0; }
s32 osMotorStop(OSPfs *pfs) { motor(pfs->channel, 0); return 0; }

/* ---------------------------------------------------------------- EEPROM */

#define EEPROM_SIZE 512
static u8 eeprom[EEPROM_SIZE];
static int eeprom_loaded;
static char eeprom_path[128] = "sd:/apps/halfluck/halfluck.eep";

void shim_set_eeprom_path(const char *path)
{
    strncpy(eeprom_path, path, sizeof(eeprom_path) - 1);
    eeprom_loaded = 0;
}

static void eeprom_load(void)
{
    FILE *f;
    if (eeprom_loaded) return;
    eeprom_loaded = 1;
    memset(eeprom, 0, sizeof(eeprom));
    f = fopen(eeprom_path, "rb");
    if (f) {
        size_t n = fread(eeprom, 1, sizeof(eeprom), f);
        fclose(f);
        shim_log("eeprom: %s geladen (%u bytes)\n", eeprom_path, (unsigned)n);
    } else {
        shim_log("eeprom: %s bestaat nog niet\n", eeprom_path);
    }
}

static s32 eeprom_save(void)
{
    FILE *f = fopen(eeprom_path, "wb");
    if (!f) {
        shim_log("eeprom: cannot write %s\n", eeprom_path);
        return -1;
    }
    {
        size_t n = fwrite(eeprom, 1, sizeof(eeprom), f);
        int c = fclose(f);
        shim_log("eeprom: opgeslagen in %s (%u bytes%s)\n", eeprom_path, (unsigned)n, c ? ", fclose FOUT" : "");
        return n == sizeof(eeprom) && c == 0 ? 0 : -1;
    }
}

s32 osEepromProbe(OSMesgQueue *mq)
{
    eeprom_load();
    return EEPROM_TYPE_4K;
}

s32 osEepromLongRead(OSMesgQueue *mq, u8 address, u8 *buf, int nbytes)
{
    eeprom_load();
    if (address * 8 + nbytes > EEPROM_SIZE) return -1;
    memcpy(buf, eeprom + address * 8, nbytes);
    return 0;
}

s32 osEepromLongWrite(OSMesgQueue *mq, u8 address, u8 *buf, int nbytes)
{
    eeprom_load();
    if (address * 8 + nbytes > EEPROM_SIZE) return -1;
    if (memcmp(eeprom + address * 8, buf, nbytes) == 0) return 0;
    memcpy(eeprom + address * 8, buf, nbytes);
    return eeprom_save();
}

s32 osEepromRead(OSMesgQueue *mq, u8 address, u8 *buf) { return osEepromLongRead(mq, address, buf, 8); }
s32 osEepromWrite(OSMesgQueue *mq, u8 address, u8 *buf) { return osEepromLongWrite(mq, address, buf, 8); }
