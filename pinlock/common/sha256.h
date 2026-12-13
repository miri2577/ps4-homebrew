// Minimal-SHA-256 (gemeinfrei, nach FIPS 180-4) für den PIN-Hash.
#pragma once
#include <stddef.h>
#include <stdint.h>

void sha256(const void *data, size_t len, uint8_t out[32]);
// Hex-String (64 Zeichen + NUL).
void sha256_hex(const void *data, size_t len, char out[65]);
