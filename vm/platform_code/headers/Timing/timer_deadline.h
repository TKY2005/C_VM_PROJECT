#ifndef TIMER_DEADLINE_H
#define TIMER_DEADLINE_H

#include<stdint.h>

// Coalesce overdue periods and keep the next deadline on the original grid.
// Returns 1 when due, 0 when early, or -1 for invalid/overflowing deadlines.
static inline int timer_deadline_advance(uint64_t now, uint64_t period, uint64_t* deadline) {
    if (period == 0) return -1;
    if (now < *deadline) return 0;
    uint64_t remaining = period - (now - *deadline) % period;
    if (remaining > UINT64_MAX - now) return -1;
    *deadline = now + remaining;
    return 1;
}

#endif
