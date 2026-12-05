#include "h264_util.h"
#include <string.h>

/* Calls fn(nal, len) for every NAL unit in an Annex-B buffer. */
template <class F> static void ForEachNal(const uint8_t *p, size_t n, F fn) {
    size_t i = 0, start = (size_t)-1;
    while (i + 3 <= n) {
        bool sc3 = p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1;
        if (sc3) {
            if (start != (size_t)-1) {
                size_t end = i;
                while (end > start && p[end - 1] == 0) end--;   /* 4-byte start code / trailing zeros */
                if (end > start) fn(p + start, end - start);
            }
            i += 3;
            start = i;
            continue;
        }
        i++;
    }
    if (start != (size_t)-1 && start < n) fn(p + start, n - start);
}

size_t ExtractSpsPps(const uint8_t *au, size_t n, uint8_t *out, size_t cap) {
    const uint8_t *sps = nullptr, *pps = nullptr;
    size_t spsN = 0, ppsN = 0;
    ForEachNal(au, n, [&](const uint8_t *nal, size_t len) {
        int t = nal[0] & 0x1F;
        if (t == 7 && !sps) { sps = nal; spsN = len; }
        if (t == 8 && !pps) { pps = nal; ppsN = len; }
    });
    if (!sps || !pps) return 0;
    size_t need = 4 + spsN + 4 + ppsN;
    if (need > cap) return 0;
    static const uint8_t sc[4] = { 0, 0, 0, 1 };
    size_t o = 0;
    memcpy(out + o, sc, 4); o += 4;
    memcpy(out + o, sps, spsN); o += spsN;
    memcpy(out + o, sc, 4); o += 4;
    memcpy(out + o, pps, ppsN); o += ppsN;
    return o;
}

bool HasIdr(const uint8_t *au, size_t n) {
    bool idr = false;
    ForEachNal(au, n, [&](const uint8_t *nal, size_t) { if ((nal[0] & 0x1F) == 5) idr = true; });
    return idr;
}
