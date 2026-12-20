#ifndef INPUT_H
#define INPUT_H

#include <io/pad.h>

typedef struct {
    int buttons_down;    // Buttons currently pressed this frame
    int buttons_pressed; // Buttons that just transitioned to pressed
    short ly, lx, ry, rx;
    unsigned char lt, rt; // L2 / R2, 0..255, max across connected pads
} ps3_pad_state_t;

void ps3input_start();
void ps3input_stop();
void ps3input_get_data(ps3_pad_state_t *state);
void ps3input_set_rumble(int port, unsigned short low_freq, unsigned short high_freq);

#endif
