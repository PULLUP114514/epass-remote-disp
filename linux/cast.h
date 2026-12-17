#pragma once
#include <stdbool.h>
#include <stdint.h>

bool heartbeat(void);
bool stopping(void);
int open_portal(bool virtual_screen, bool landscape, uint32_t *node, bool *kwin_virtual);
int open_remote(void);
void notify_encoder(const char *body);
void close_portal(void);
bool portal_closed(void);
