/* Remote pointer and keyboard as uinput devices ("deskstream-*"). */
#ifndef DESKSTREAM_INPUT_H
#define DESKSTREAM_INPUT_H

struct input;

/* The virtual desktop's size; it must be the rightmost output. */
struct input *input_open(int screen_w, int screen_h);
void input_close(struct input *in);

/* Desktop coordinates (0..screen_w-1, 0..screen_h-1). */
void input_move(struct input *in, int x, int y);
/* 0 left, 1 middle, 2 right, 3 back, 4 forward (DOM MouseEvent.button). */
void input_button(struct input *in, int button, int down);
/* Wheel notches, DOM direction (positive dy = scroll down). */
void input_wheel(struct input *in, int dx, int dy);
/* Linux evdev key code. */
void input_key(struct input *in, int code, int down);
/* Release everything that is held (client went away). */
void input_release_all(struct input *in);

#endif
