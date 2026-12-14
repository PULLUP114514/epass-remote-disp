#include "hid.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

enum { MOUSE_REPORT = 1, KEYBOARD_REPORT = 2, LEFT_SHIFT = 2 };

static void enqueue(cast_hid_t *hid, const uint8_t report[HID_REPORT_SIZE])
{
    unsigned index = (hid->head + hid->count) % HID_QUEUE_SIZE;
    memcpy(hid->queue[index], report, HID_REPORT_SIZE);
    ++hid->count;
}

static void pulse(cast_hid_t *hid, const uint8_t press[HID_REPORT_SIZE])
{
    if (hid->count > HID_QUEUE_SIZE - 2) return;
    uint8_t release[HID_REPORT_SIZE] = {press[0]};
    enqueue(hid, press);
    enqueue(hid, release);
}

void cast_hid_move(cast_hid_t *hid, int x, int y, int scroll)
{
    if (hid->count) {
        uint8_t *last = hid->queue[(hid->head + hid->count - 1) % HID_QUEUE_SIZE];
        if (last[0] == MOUSE_REPORT && (last[2] || last[3] || last[4])) {
            int sum_x = (int8_t)last[2] + x;
            int sum_y = (int8_t)last[3] + y;
            int sum_scroll = (int8_t)last[4] + scroll;
            if (sum_x >= -127 && sum_x <= 127 && sum_y >= -127 && sum_y <= 127 &&
                sum_scroll >= -127 && sum_scroll <= 127) {
                last[2] = (uint8_t)sum_x;
                last[3] = (uint8_t)sum_y;
                last[4] = (uint8_t)sum_scroll;
                if (!sum_x && !sum_y && !sum_scroll) --hid->count;
                return;
            }
        }
    }
    if (hid->count < HID_QUEUE_SIZE) {
        uint8_t report[HID_REPORT_SIZE] = {MOUSE_REPORT, 0, (uint8_t)x, (uint8_t)y, (uint8_t)scroll};
        enqueue(hid, report);
    }
}

void cast_hid_click(cast_hid_t *hid, uint8_t button)
{
    uint8_t report[HID_REPORT_SIZE] = {MOUSE_REPORT, button};
    pulse(hid, report);
}

static uint8_t key_usage(char c, uint8_t *modifiers)
{
    if (c >= 'a' && c <= 'z') return 0x04 + c - 'a';
    if (c >= 'A' && c <= 'Z') {
        *modifiers = LEFT_SHIFT;
        return 0x04 + c - 'A';
    }
    switch (c) {
    case '\n': return 0x28;
    case '\b': return 0x2a;
    case '\t': return 0x2b;
    case ' ': return 0x2c;
    }
    static const char plain[] = "1234567890-=[]\\;'\x60,./";
    static const char shifted[] = "!@#$%^&*()_+{}|:\"~<>?";
    static const uint8_t usages[] = {
        0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
        0x2d, 0x2e, 0x2f, 0x30, 0x31, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38
    };
    _Static_assert(sizeof(plain) == sizeof(usages) + 1 && sizeof(shifted) == sizeof(plain),
                   "USB keyboard map size");
    for (unsigned i = 0; i < sizeof(usages); ++i) {
        if (plain[i] == c) return usages[i];
        if (shifted[i] == c) {
            *modifiers = LEFT_SHIFT;
            return usages[i];
        }
    }
    return 0;
}

void cast_hid_key(cast_hid_t *hid, char character)
{
    uint8_t report[HID_REPORT_SIZE] = {KEYBOARD_REPORT};
    report[3] = key_usage(character, &report[1]);
    if (report[3]) pulse(hid, report);
}

void cast_hid_discard(cast_hid_t *hid)
{
    hid->head = hid->count = 0;
    if (hid->pressed_report) {
        uint8_t release[HID_REPORT_SIZE] = {hid->pressed_report};
        enqueue(hid, release);
    }
}

static ssize_t send_ble(const uint8_t *report, size_t size)
{
    const char digits[] = "0123456789abcdef";
    char command[8 + 2 * HID_REPORT_SIZE] = "ble-hid ";
    for (size_t i = 0; i < size; ++i) {
        command[8 + 2*i] = digits[report[i] >> 4];
        command[9 + 2*i] = digits[report[i] & 15];
    }
    int fd = open("/sys/class/power_supply/epass-bmc/ble_request", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t sent = write(fd, command, 8 + 2 * size);
    int saved = errno;
    close(fd);
    errno = saved;
    return sent == (ssize_t)(8 + 2 * size) ? (ssize_t)size : -1;
}

void cast_hid_flush(cast_hid_t *hid)
{
    while (hid->count) {
        const uint8_t *report = hid->queue[hid->head];
        size_t size = report[0] == MOUSE_REPORT ? 5 : HID_REPORT_SIZE;
        ssize_t sent = hid->fd < 0 ? send_ble(report, size) : write(hid->fd, report, size);
        if (sent == (ssize_t)size) {
            hid->pressed_report = report[1] || (report[0] == KEYBOARD_REPORT && report[3]) ? report[0] : 0;
            hid->head = (hid->head + 1) % HID_QUEUE_SIZE;
            --hid->count;
        } else {
            if (sent >= 0 || (errno != EINTR && errno != EAGAIN)) cast_hid_discard(hid);
            break;
        }
    }
}
