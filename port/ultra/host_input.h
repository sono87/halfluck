/* Host-side input helpers. Plain C types only: this header is shared between
 * libultra-side code and libogc-side code, whose headers cannot be mixed. */
#ifndef GE_HOST_INPUT_H
#define GE_HOST_INPUT_H
#include <stdint.h>

typedef struct {
    uint16_t button; /* N64 button bits */
    int8_t stick_x, stick_y;
} host_pad_t;

int host_classic_read(int ch, host_pad_t *out); /* 1 if a Classic Controller answered */
int host_wiimote_read(int ch, host_pad_t *out); /* Wii Remote (+ Nunchuk) */
void host_wpad_scan(void);
extern volatile int host_home_pressed;
void host_wpad_rumble(int ch, int on);
void host_input_lock(void);   /* PAD/WPAD are not thread-safe: one scanner at a time */
void host_input_unlock(void);
int host_graphics_combo(int pressed);
void host_finish_graphics_poll(void);

#endif
