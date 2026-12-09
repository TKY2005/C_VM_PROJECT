#ifndef VM_DISPLAY_H
#define VM_DISPLAY_H

#include<raylib.h>
#include<Memory/framebuffer.h>
#include<utils/tky_queue.h>

#include<pthread.h>
#include<stdatomic.h>
#include<stdbool.h>

#define DISPLAY_INIT_SUCCESS 0
#define DISPLAY_INIT_FAIL -1

#define RESET_HOLD_DURATION 3.0

#define DISP_CMD_PORT 0x22
#define DISP_WIDTH_PORT 0x23
#define DISP_HEIGHT_PORT 0x24

#define KEYBOARD_INTERRUPT_VECTOR 0x21
#define KEYBOARD_DATA_PORT 0x60
#define KEYBOARD_CMD_PORT 0x61

#define KEYBOARD_CMD_CLEARSTATE 0
#define KEYBOARD_CMD_CLEARQUEUE 1
#define KEYBOARD_CMD_CLEARDATA 2

// Modifier tokens must not collide with printable ASCII after byte truncation.
#define KEYBOARD_KEY_SHIFT 0x80
#define KEYBOARD_KEY_CAPS 0x81
#define KEYBOARD_KEY_CONTROL 0x82

typedef struct keyboard_controller {
    tky_queue* key_queue;
    uint8_t data;
} keyboard_controller;

typedef struct vm_display {
    int width, height, refresh;
    Image display_image;
    Texture2D display_screen;
    pthread_t update_thread;
    atomic_bool close_requested;
    bool update_thread_started;

    keyboard_controller* kb;
} vm_display;

typedef struct display_arg {
    vm_display* d;
    framebuffer* fb;
} display_arg;


vm_display* window_start();
void* window_update(void* arg);

int window_close(vm_display* d);

int disp_getw(vm_display* disp, uint16_t* result);
int disp_geth(vm_display* disp, uint16_t* result);
int disp_clear_scr(display_arg* arg);

uint8_t keyboard_keycode(int key);
int keyboard_getkey(keyboard_controller* kb, uint8_t* result);
int keyboard_run_command(keyboard_controller* kb);
int keyboard_clear_state(keyboard_controller* kb);
int keyboard_clear_queue(keyboard_controller* kb);
int keyboard_clear_data(keyboard_controller* kb);

#endif
