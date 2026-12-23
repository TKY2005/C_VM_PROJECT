#include<VM/vm_display.h>
#include<VM/vm_settings.h>
#include<Memory/framebuffer.h>
#include<VM/vm.h>
#include<raylib.h>

#include<stdlib.h>
#include<stdio.h>
#include<stdint.h>
#include<string.h>

static pthread_mutex_t keyboard_mutex = PTHREAD_MUTEX_INITIALIZER;

static int keyboard_lock(void) {
    int result = pthread_mutex_lock(&keyboard_mutex);
    if (result != 0) {
        fprintf(stderr, "Unable to lock keyboard state (error %d).\n", result);
        return -1;
    }
    return 0;
}

static int keyboard_unlock(void) {
    int result = pthread_mutex_unlock(&keyboard_mutex);
    if (result != 0) {
        fprintf(stderr, "Unable to unlock keyboard state (error %d).\n", result);
        return -1;
    }
    return 0;
}

static void keyboard_drain_queue(keyboard_controller* kb) {
    while (!queue_empty(kb->key_queue)) {
        queue_dequeue_front(kb->key_queue);
    }
}

uint8_t keyboard_keycode(int key) {
    switch (key) {
        case KEY_LEFT_SHIFT:
        case KEY_RIGHT_SHIFT: return KEYBOARD_KEY_SHIFT;
        case KEY_CAPS_LOCK: return KEYBOARD_KEY_CAPS;
        case KEY_LEFT_CONTROL:
        case KEY_RIGHT_CONTROL: return KEYBOARD_KEY_CONTROL;
        default: return (uint8_t)key;
    }
}

vm_display* window_start() {
    vm_display* d = (vm_display*) calloc(1, sizeof(vm_display));
    if (d == NULL) return NULL;
    d->width = vm_conf.displayW;
    d->height = vm_conf.displayH;
    d->refresh = vm_conf.displayR;
    atomic_init(&d->close_requested, false);

    d->kb = (keyboard_controller*) calloc(1, sizeof(keyboard_controller));
    d->kb->key_queue = queue_init();
    return d;
}

void* window_update(void* arg) {
    if (arg == NULL) {
        fprintf(stderr, "Display thread received invalid arguments.\n");
        return NULL;
    }
    display_arg* a = (display_arg*) arg;
    framebuffer* fb = a->fb;
    vm_display* d = a->d;
    if (fb == NULL || d == NULL) {
        fprintf(stderr, "Display thread received uninitialized state.\n");
        return NULL;
    }

    if (d->width <= 0 || d->height <= 0 ||
        (size_t)d->width > SIZE_MAX / (size_t)d->height / sizeof(uint32_t)) {
        fprintf(stderr, "Invalid display dimensions: %d x %d.\n", d->width, d->height);
        return NULL;
    }
    size_t texture_size = (size_t)d->width * (size_t)d->height * sizeof(uint32_t);
    if (texture_size > fb->size) {
        fprintf(stderr, "Display frame exceeds the VM framebuffer size.\n");
        return NULL;
    }

    SetTraceLogLevel(LOG_ERROR); // hide raylib's logs, show errors only.

    InitWindow(d->width, d->height, "TKY PC emulator");
    if (!IsWindowReady()) {
        fprintf(stderr, "Unable to initialize display window.\n");
        return NULL;
    }
    d->display_image = GenImageColor(d->width, d->height, BLANK);
    d->display_screen = LoadTextureFromImage(d->display_image);
    UnloadImage(d->display_image);
    if (!IsTextureValid(d->display_screen)) {
        fprintf(stderr, "Unable to initialize display texture.\n");
        CloseWindow();
        return NULL;
    }
    SetTargetFPS(d->refresh);

    int key;
    double end_hold_start = 0;
    bool end_hold_active = false;
    bool end_reset_requested = false;
    while (!atomic_load(&d->close_requested) && !WindowShouldClose()) {

        if (IsKeyDown(KEY_END)) {
            if (!end_hold_active) {
                end_hold_start = GetTime();
                end_hold_active = true;
            }
            else if (!end_reset_requested && GetTime() - end_hold_start >= RESET_HOLD_DURATION) {
                vm_request_reset();
                end_reset_requested = true;
            }
        } else {
            end_hold_active = false;
            end_reset_requested = false;
        }

        if ((IsKeyDown(KEY_RIGHT_CONTROL) && IsKeyDown(KEY_F10)) && !reg_check_flag(vm_cpu->registers, FLG_T)) {
            reg_set_flags(vm_cpu->registers, FLG_T);
            printf("Debugger enabled.\n");
        }

        while ((key = GetKeyPressed()) > 0) {
            if (keyboard_lock() < 0) continue;
            queue_enqueue_back(d->kb->key_queue, (void*) (uintptr_t) keyboard_keycode(key));
            if (!d->kb->data) d->kb->data = (uint8_t) (uintptr_t) queue_dequeue_front(d->kb->key_queue);
            keyboard_unlock();

            ic_interrupt_enqueue(&vm_ic, KEYBOARD_INTERRUPT_VECTOR);
        }

        if (framebuffer_lock(fb) != 0) {
            break;
        }
        UpdateTexture(d->display_screen, fb->mem);
        if (framebuffer_unlock(fb) != 0) {
            break;
        }
        BeginDrawing();
        ClearBackground(BLACK);
        DrawTexture(d->display_screen, 0, 0, WHITE);
        EndDrawing();
    }
    UnloadTexture(d->display_screen);
    CloseWindow();
    return NULL;
}


int window_close(vm_display* d) {
    if (d == NULL) return 0;
    atomic_store(&d->close_requested, true);
    if (d->update_thread_started) {
        int result = pthread_join(d->update_thread, NULL);
        if (result != 0) {
            fprintf(stderr, "Unable to join display thread (error %d).\n", result);
            return -1;
        }
    }

    queue_free(d->kb->key_queue);
    free(d->kb);

    free(d);
    return 0;
}

int disp_getw(vm_display* disp, uint16_t* result) {
    if (disp == NULL) return -1;
    *result = disp->width;
    return 0;
}

int disp_geth(vm_display* disp, uint16_t* result) {
    if (disp == NULL) return -1;
    *result = disp->height;
    return 0;
}

int disp_clear_scr(display_arg* arg) {
    memset(arg->fb->mem, 0x00, arg->fb->size);
    return 0;
}

int keyboard_getkey(keyboard_controller* kb, uint8_t* result) {
    if (kb == NULL || result == NULL) return -1;
    if (keyboard_lock() < 0) return -1;
    *result = kb->data;
    kb->data = 0;
    if (kb->key_queue && !queue_empty(kb->key_queue))
        kb->data = (uint8_t)(uintptr_t)queue_dequeue_front(kb->key_queue);
    return keyboard_unlock();
}

int keyboard_run_command(keyboard_controller* kb) {
    uint8_t command = kb->data;
    switch (command) {
        case KEYBOARD_CMD_CLEARSTATE:
            return keyboard_clear_state(kb);
        case KEYBOARD_CMD_CLEARQUEUE:
            return keyboard_clear_queue(kb);
        case KEYBOARD_CMD_CLEARDATA:
            return keyboard_clear_data(kb);
        default:
            return -1;
    }
}

int keyboard_clear_state(keyboard_controller* kb) {
    if (kb == NULL || kb->key_queue == NULL) return -1;
    if (keyboard_lock() < 0) return -1;
    keyboard_drain_queue(kb);
    kb->data = 0;
    return keyboard_unlock();
}

int keyboard_clear_queue(keyboard_controller* kb) {
    if (kb == NULL || kb->key_queue == NULL) return -1;
    if (keyboard_lock() < 0) return -1;
    keyboard_drain_queue(kb);
    return keyboard_unlock();
}

int keyboard_clear_data(keyboard_controller* kb) {
    if (kb == NULL) return -1;
    if (keyboard_lock() < 0) return -1;
    kb->data = 0;
    return keyboard_unlock();
}
