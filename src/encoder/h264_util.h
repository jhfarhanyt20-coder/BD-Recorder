/* Pure H.264 helpers (unit-tested). */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* Builds the MP4 sequence header (Annex-B: 00 00 00 01 SPS 00 00 00 01 PPS)
 * from an Annex-B access unit. Returns its size, or 0 if SPS/PPS are missing
 * or out is too small. */
size_t ExtractSpsPps(const uint8_t *au, size_t n, uint8_t *out, size_t cap);

/* True if the Annex-B access unit contains an IDR slice (NAL type 5). */
bool HasIdr(const uint8_t *au, size_t n);
