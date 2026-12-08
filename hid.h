#pragma once

#include <stdint.h>

enum { HID_QUEUE_SIZE = 32, HID_REPORT_SIZE = 9 };
enum { HID_MOUSE_LEFT = 1, HID_MOUSE_RIGHT = 2 };

typedef struct {
    int fd;
    unsigned head, count;
    uint8_t pressed_report;
    uint8_t queue[HID_QUEUE_SIZE][HID_REPORT_SIZE];
} cast_hid_t;

void cast_hid_move(cast_hid_t *hid, int x, int y, int scroll);
void cast_hid_click(cast_hid_t *hid, uint8_t button);
void cast_hid_key(cast_hid_t *hid, char character);
void cast_hid_discard(cast_hid_t *hid);
void cast_hid_flush(cast_hid_t *hid);
