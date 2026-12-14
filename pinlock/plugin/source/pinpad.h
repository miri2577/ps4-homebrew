// Selbst gezeichneter Ziffernblock des Plugins (siehe pinpad.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>

void pl_log(const char *fmt, ...);
// 1 = bestätigt (out = PIN), 0 = abgebrochen, -1 = Anzeige nicht möglich.
// Bleibt zwischen mehreren Versuchen offen; danach pinpad_close().
int pinpad_ask(int32_t user, const char *titleid, const char *name, const char *line2, bool warn, char *out,
               int max_len);
void pinpad_close(void);
// Adresse von scePadInit (für den Hook gegen doppelte Initialisierung)
void *pinpad_pad_init_addr(void);
