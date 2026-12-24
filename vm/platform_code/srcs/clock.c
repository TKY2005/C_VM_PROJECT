#include<pthread.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<math.h>

#include<VM/vm_interrupts.h>
#include<VM/vm.h>
#include<VM/vm_settings.h>
#include<Timing/clock.h>
#include<Timing/timer_deadline.h>
#include<Timing/clock_internal.h>

// Lifecycle operations belong to the VM/CPU thread. Samples and worker flags
// use this mutex; never hold it while calling the interrupt layer.
static pthread_mutex_t sample_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sample_updated = PTHREAD_COND_INITIALIZER;
static pthread_t sample_thread;
static bool sample_thread_started;
static bool sample_running;
static bool timer_running;
static bool timer_paused;
static bool timer_enqueuing;
static uint64_t sampled_ns;

typedef struct timer_schedule {
    uint64_t period_ns;
    uint64_t deadline_ns;
} timer_schedule;

// Owned by the timer worker; all access is protected by sample_mutex.
static timer_schedule* active_timer_schedule;

static void* clock_sample_task(void* unused) {
    (void)unused;
    pthread_mutex_lock(&sample_mutex);
    while (sample_running) {
        pthread_mutex_unlock(&sample_mutex);
        uint64_t now;
        int result = clock_source_read_ns(&now);
        pthread_mutex_lock(&sample_mutex);
        if (result != 0) {
            fprintf(stderr, "Unable to read monotonic VM clock.\n");
            sample_running = false;
        } else {
            sampled_ns = now;
        }
        pthread_cond_broadcast(&sample_updated);
        if (!sample_running) break;
        pthread_mutex_unlock(&sample_mutex);
        clock_source_poll_wait();
        pthread_mutex_lock(&sample_mutex);
    }
    pthread_mutex_unlock(&sample_mutex);
    return NULL;
}

int vm_clock_start(void) {
    if (sample_thread_started) {
        pthread_mutex_lock(&sample_mutex);
        int result = sample_running ? 0 : -1;
        pthread_mutex_unlock(&sample_mutex);
        return result;
    }
    uint64_t initial_ns;
    if (clock_source_init() != 0 || clock_source_read_ns(&initial_ns) != 0) {
        fprintf(stderr, "Unable to initialize monotonic VM clock.\n");
        clock_source_shutdown();
        return -1;
    }
    sampled_ns = initial_ns;
    sample_running = true;
    int result = pthread_create(&sample_thread, NULL, clock_sample_task, NULL);
    if (result != 0) {
        fprintf(stderr, "Unable to start VM clock thread (error %d).\n", result);
        sample_running = false;
        clock_source_shutdown();
        return -1;
    }
    sample_thread_started = true;
    return 0;
}

uint64_t vm_clock_now_ns(void) {
    pthread_mutex_lock(&sample_mutex);
    uint64_t now = sampled_ns;
    pthread_mutex_unlock(&sample_mutex);
    return now;
}

void* timer_tick_task(void* arg) {
    timer_schedule* schedule = arg;

    pthread_mutex_lock(&sample_mutex);
    while (timer_running && sample_running) {
        if (timer_paused) {
            pthread_cond_wait(&sample_updated, &sample_mutex);
            continue;
        }
        int due = timer_deadline_advance(sampled_ns, schedule->period_ns, &schedule->deadline_ns);
        if (due < 0) {
            fprintf(stderr, "Timer deadline overflow.\n");
            timer_running = false;
            break;
        }
        if (due == 0) {
            pthread_cond_wait(&sample_updated, &sample_mutex);
            continue;
        }
        // Pause must wait until this enqueue finishes, without holding the
        // sample mutex across a call into the interrupt controller.
        timer_enqueuing = true;
        pthread_mutex_unlock(&sample_mutex);
        int result = ic_interrupt_enqueue(&vm_ic, TIMER_INTERRUPT_VECTOR);
        pthread_mutex_lock(&sample_mutex);
        timer_enqueuing = false;
        pthread_cond_broadcast(&sample_updated);
        if (result < 0) {
            fprintf(stderr, "Unable to enqueue timer interrupt.\n");
            timer_running = false;
        }
    }
    active_timer_schedule = NULL;
    free(schedule);
    pthread_mutex_unlock(&sample_mutex);
    return NULL;
}

pthread_t* clock_timer_start(uint64_t interval) {
    // Preserve the existing multiplier semantics: larger values lengthen the
    // interval. Unlike the old cycle conversion, the unit is now real ms.
    long double period = (long double)interval * 1000000.0L * vm_conf.timer_speedup_factor;
    if (interval == 0 || !isfinite(period) || period < 1.0L || period >= (long double)UINT64_MAX) {
        fprintf(stderr, "Timer interval and multiplier must produce a positive, representable period.\n");
        return NULL;
    }
    timer_schedule* schedule = malloc(sizeof(*schedule));
    pthread_t* thread = malloc(sizeof(*thread));
    if (schedule == NULL || thread == NULL) {
        fprintf(stderr, "Unable to allocate timer state.\n");
        free(schedule);
        free(thread);
        return NULL;
    }
    schedule->period_ns = (uint64_t)period;

    pthread_mutex_lock(&sample_mutex);
    // Anchor a new run to fresh host time, even if the sampler was descheduled.
    // Only the sampler publishes samples, so cached time cannot move backwards.
    uint64_t start_ns;
    if (!sample_running || timer_thread != NULL || clock_source_read_ns(&start_ns) != 0 ||
        schedule->period_ns > UINT64_MAX - start_ns) {
        fprintf(stderr, "VM clock unavailable, timer already started, or deadline overflow.\n");
        pthread_mutex_unlock(&sample_mutex);
        free(schedule);
        free(thread);
        return NULL;
    }
    schedule->deadline_ns = start_ns + schedule->period_ns;
    timer_running = true;
    timer_paused = false;
    timer_enqueuing = false;
    active_timer_schedule = schedule;
    int result = pthread_create(thread, NULL, timer_tick_task, schedule);
    if (result != 0) {
        fprintf(stderr, "Unable to start timer thread (error %d).\n", result);
        timer_running = false;
        active_timer_schedule = NULL;
        pthread_mutex_unlock(&sample_mutex);
        free(schedule);
        free(thread);
        return NULL;
    }
    timer_thread = thread;
    pthread_mutex_unlock(&sample_mutex);
    return thread;
}

int clock_timer_pause(void) {
    pthread_mutex_lock(&sample_mutex);
    if (!timer_running || active_timer_schedule == NULL || timer_paused) {
        pthread_mutex_unlock(&sample_mutex);
        return 0;
    }
    timer_paused = true;
    while (timer_enqueuing) pthread_cond_wait(&sample_updated, &sample_mutex);
    pthread_mutex_unlock(&sample_mutex);
    return 1;
}

int clock_timer_resume(void) {
    pthread_mutex_lock(&sample_mutex);
    if (!timer_running || active_timer_schedule == NULL || !timer_paused) {
        pthread_mutex_unlock(&sample_mutex);
        return 0;
    }
    // Use fresh host time, not a sample cached before debugger exit.
    uint64_t now;
    if (!sample_running || clock_source_read_ns(&now) != 0 ||
        active_timer_schedule->period_ns > UINT64_MAX - now) {
        fprintf(stderr, "Unable to resume periodic timer.\n");
        pthread_mutex_unlock(&sample_mutex);
        return -1;
    }
    active_timer_schedule->deadline_ns = now + active_timer_schedule->period_ns;
    timer_paused = false;
    pthread_cond_broadcast(&sample_updated);
    pthread_mutex_unlock(&sample_mutex);
    return 0;
}

void clock_timer_stop(pthread_t* thread) {
    if (thread == NULL) return;
    pthread_mutex_lock(&sample_mutex);
    timer_running = false;
    pthread_cond_broadcast(&sample_updated);
    pthread_mutex_unlock(&sample_mutex);
    int result = pthread_join(*thread, NULL);
    if (result != 0) {
        fprintf(stderr, "Unable to join timer thread (error %d).\n", result);
        return;
    }
    if (timer_thread == thread) timer_thread = NULL;
    free(thread);
}

void clock_shutdown(void) {
    clock_timer_stop(timer_thread);
    if (sample_thread_started) {
        pthread_mutex_lock(&sample_mutex);
        sample_running = false;
        pthread_cond_broadcast(&sample_updated);
        pthread_mutex_unlock(&sample_mutex);
        int result = pthread_join(sample_thread, NULL);
        if (result != 0) {
            fprintf(stderr, "Unable to join VM clock thread (error %d).\n", result);
            return;
        }
        sample_thread_started = false;
        clock_source_shutdown();
    }
    clock_platform_shutdown();
}

int clock_getinterval(uint32_t* result) {
    *result = vm_conf.timer_interval;
}
