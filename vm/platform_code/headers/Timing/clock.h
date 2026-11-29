#ifndef CLOCK_H
#define CLOCK_H

#include<stdint.h>
#include<pthread.h>

#define TIMER_INTERRUPT_VECTOR 0x20

#define TIMER_INTERVAL_PORT 0x25

void clock_configure(uint64_t frequency_hz);
void clock_reset(void);
void clock_tick(void);
void clock_shutdown(void);
// Start once at VM initialization; clock_shutdown joins the clock and timer workers.
int vm_clock_start(void);
// Latest monotonic sample, in nanoseconds since clock-service startup.
uint64_t vm_clock_now_ns(void);

void* timer_tick_task(void* arg);

pthread_t* clock_timer_start(uint64_t interval);
void clock_timer_stop(pthread_t* timer_thread);

int clock_getinterval(uint32_t* result);

#endif
