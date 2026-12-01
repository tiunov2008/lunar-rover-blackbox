// =====================================================================
//  rawlog.cpp — см. rawlog.h
// =====================================================================
#include "rawlog.h"
#include "config.h"

void rawPrintMeta(Out& o, const BlackBox& box, uint32_t endT_ms) {
  o.str("DUMP,BEGIN,1\r\n");
  box.printConfigCsv(o);
  o.str("H,"); o.num(REC_HZ); o.str(",0,0,"); o.num((long)endT_ms); o.str(","); o.num(box.ended()); o.str("\r\n");
  o.str("DUMP,EMPTY\r\n");
  for (int i = 0; i < box.eventCount(); i++) box.printEventCsv(o, i);
  box.printSummaryCsv(o);
  o.str("DUMP,END\r\n");
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void rawPrintB64(Out& o, const uint8_t* b, int n) {
  char line[2 + 128 + 3];
  int k = 0;
  line[k++] = 'R'; line[k++] = ',';
  for (int i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)b[i] << 16 | (i + 1 < n ? b[i + 1] << 8 : 0) | (i + 2 < n ? b[i + 2] : 0);
    line[k++] = B64[v >> 18 & 63];
    line[k++] = B64[v >> 12 & 63];
    line[k++] = i + 1 < n ? B64[v >> 6 & 63] : '=';
    line[k++] = i + 2 < n ? B64[v & 63] : '=';
  }
  line[k++] = '\r'; line[k++] = '\n'; line[k] = 0;
  o.str(line);
}

int rawFromB64(const char* s, uint8_t* out, int cap) {
  uint32_t v = 0;
  int bits = 0, n = 0;
  for (; *s && *s != '\r' && *s != '\n'; s++) {
    if (*s == '=') break;
    const char* p = strchr(B64, *s);
    if (!p || !*s) return -1;
    v = v << 6 | (uint32_t)(p - B64);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (n >= cap) return -1;
      out[n++] = (uint8_t)(v >> bits);
    }
  }
  return n;
}
