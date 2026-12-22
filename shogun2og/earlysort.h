#pragma once
#include <windows.h>

// itemsort's half of the early sorts, for keysplit's helpers; empty until its hooks are in.
typedef struct {
    void (*sort_a)(BYTE *first, BYTE *last);
    void (*sort_b)(BYTE *first, BYTE *last);
    // For the drawing thread, while it waits for them.
    void (*help)(void);
} EarlySort;
