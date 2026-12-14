#include "HttpRedirect.h"

#include <string.h>

static bool isSpace(char c) { return c == ' ' || c == '\t'; }

static void clearParsed(HttpParsed* out) {
  if (!out) return;
  out->status = 0;
  out->saw_status = false;
  out->has_location = false;
  out->location[0] = 0;
}

static bool startsHttp(const char* s, size_t n) {
  return n >= 5 && (s[0] == 'H' || s[0] == 'h') && (s[1] == 'T' || s[1] == 't') &&
         (s[2] == 'T' || s[2] == 't') && (s[3] == 'P' || s[3] == 'p') && s[4] == '/';
}

static bool headerNameIs(const char* s, size_t n, const char* lit) {
  size_t i = 0;
  for (; lit[i]; i++) {
    if (i >= n) return false;
    char c = s[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (c != lit[i]) return false;
  }
  return i == n;
}

bool httpUrlOk(const char* url) {
  if (!url) return false;
  if (strncmp(url, "https://", 8) != 0) return false;
  size_t n = strlen(url);
  if (n < 12 || n > HTTP_URL_MAX) return false;
  if (url[8] == 0 || url[8] == '/' || url[8] == '?' || url[8] == '#') return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)url[i];
    if (c <= 32 || c >= 127 || c == '"' || c == ' ' || c == '\\') return false;
  }
  return true;
}

static bool copyFit(char* dst, size_t cap, const char* src, size_t n) {
  if (!dst || n + 1 > cap) return false;
  if (n) memcpy(dst, src, n);
  dst[n] = 0;
  return true;
}

bool httpParseResponse(const char* text, size_t len, HttpParsed* out) {
  clearParsed(out);
  if (!text || !out) return false;
  bool first = true;
  bool inHeaders = false;
  bool sawLoc = false;
  size_t locN = 0;
  bool locOverflow = false;
  size_t i = 0;
  while (i < len) {
    size_t start = i;
    while (i < len && text[i] != '\n') i++;
    size_t end = i;
    if (i < len && text[i] == '\n') i++;
    if (end > start && text[end - 1] == '\r') end--;
    size_t n = (end > start) ? (end - start) : 0;
    const char* s = text + start;
    if (inHeaders && n == 0) break;
    if (n == 0) {
      first = false;
      continue;
    }
    if (inHeaders && (s[0] == ' ' || s[0] == '\t')) {
      if (!sawLoc || locOverflow) continue;
      size_t b = 0;
      while (b < n && isSpace(s[b])) b++;
      if (b >= n) continue;
      if (locN + 1 + (n - b) > HTTP_URL_MAX) {
        locOverflow = true;
        out->has_location = false;
        out->location[0] = 0;
        continue;
      }
      if (locN && locN < HTTP_URL_MAX) out->location[locN++] = ' ';
      memcpy(out->location + locN, s + b, n - b);
      locN += n - b;
      out->location[locN] = 0;
      continue;
    }
    if (!inHeaders) {
      if (startsHttp(s, n)) {
        out->saw_status = true;
        size_t p = 0;
        while (p < n && s[p] != ' ' && s[p] != '\t') p++;
        while (p < n && isSpace(s[p])) p++;
        int code = 0;
        bool any = false;
        while (p < n && s[p] >= '0' && s[p] <= '9') {
          any = true;
          code = code * 10 + (s[p] - '0');
          if (code > 999) break;
          p++;
        }
        if (any) out->status = code;
        inHeaders = true;
        first = false;
        continue;
      }
      if (first) {
        // Not an HTTP message. Leave status unset.
        return true;
      }
      first = false;
      continue;
    }
    size_t colon = 0;
    while (colon < n && s[colon] != ':') colon++;
    if (colon >= n) continue;
    size_t nameEnd = colon;
    while (nameEnd > 0 && isSpace(s[nameEnd - 1])) nameEnd--;
    if (headerNameIs(s, nameEnd, "location")) {
      if (sawLoc && !locOverflow) continue;
      size_t v = colon + 1;
      while (v < n && isSpace(s[v])) v++;
      size_t vn = n - v;
      while (vn && isSpace(s[v + vn - 1])) vn--;
      sawLoc = true;
      if (vn > HTTP_URL_MAX) {
        locOverflow = true;
        out->has_location = false;
        out->location[0] = 0;
        locN = 0;
      } else {
        locOverflow = false;
        memcpy(out->location, s + v, vn);
        locN = vn;
        out->location[locN] = 0;
        out->has_location = vn > 0;
      }
    }
  }
  if (locOverflow) return false;
  return true;
}

static bool hasScheme(const char* s) {
  const char* p = s;
  if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'))) return false;
  p++;
  while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '+' ||
         *p == '-' || *p == '.') {
    p++;
  }
  return p[0] == ':' && p[1] == '/' && p[2] == '/';
}

static const char* originEnd(const char* url) {
  const char* p = strstr(url, "://");
  if (!p) return nullptr;
  p += 3;
  while (*p && *p != '/' && *p != '?' && *p != '#') p++;
  return p;
}

static bool append(char* dst, size_t cap, size_t* n, const char* s, size_t sn) {
  if (*n + sn + 1 > cap) return false;
  if (sn) memcpy(dst + *n, s, sn);
  *n += sn;
  dst[*n] = 0;
  return true;
}

// Mutable copy of a Location value. Also the OTA AT snapshot (see httpStageBuf).
static char gWork[HTTP_URL_MAX + 1];
static HttpParsed gParsed;
static HttpDecision gDecision;

char* httpStageBuf() { return gWork; }
size_t httpStageCap() { return sizeof(gWork); }
HttpParsed* httpParsedScratch() { return &gParsed; }
HttpDecision* httpDecisionScratch() { return &gDecision; }

// Segments only shrink and stay in order, so compacting toward the front does
// not clobber a segment that has not been copied yet.
static bool normalizePath(char* path) {
  bool trail = false;
  size_t len = strlen(path);
  if (len > 1 && path[len - 1] == '/') trail = true;
  if (len > HTTP_URL_MAX) return false;
  const char* seg[64];
  size_t seglen[64];
  int ns = 0;
  size_t i = 0;
  if (path[0] == '/') i = 1;
  while (path[i]) {
    size_t start = i;
    while (path[i] && path[i] != '/') i++;
    size_t n = i - start;
    if (path[i] == '/') i++;
    if (n == 0 || (n == 1 && path[start] == '.')) continue;
    if (n == 2 && path[start] == '.' && path[start + 1] == '.') {
      if (ns > 0) ns--;
      continue;
    }
    if (ns >= 64) return false;
    seg[ns] = path + start;
    seglen[ns] = n;
    ns++;
  }
  size_t w = 0;
  path[w++] = '/';
  for (int s = 0; s < ns; s++) {
    if (s) {
      if (w + 1 > HTTP_URL_MAX) return false;
      path[w++] = '/';
    }
    if (w + seglen[s] > HTTP_URL_MAX) return false;
    memmove(path + w, seg[s], seglen[s]);
    w += seglen[s];
  }
  if (trail && ns > 0) {
    if (w + 1 > HTTP_URL_MAX) return false;
    path[w++] = '/';
  }
  path[w] = 0;
  return true;
}

static bool resolve(const char* base, const char* loc, char* out, size_t cap, const char** err) {
  if (err) *err = "url";
  if (!loc || !out || cap < 2) return false;
  if (out == gWork) return false;
  while (*loc == ' ' || *loc == '\t') loc++;
  size_t ln = strlen(loc);
  while (ln && (loc[ln - 1] == ' ' || loc[ln - 1] == '\t')) ln--;
  if (!copyFit(gWork, sizeof(gWork), loc, ln)) {
    if (err) *err = "url";
    return false;
  }
  char* raw = gWork;
  // Drop a fragment. It is not sent to the origin.
  char* hash = strchr(raw, '#');
  if (hash) *hash = 0;
  if (raw[0] == 0) {
    if (err) *err = "redirect";
    return false;
  }
  for (size_t i = 0; raw[i]; i++) {
    unsigned char c = (unsigned char)raw[i];
    if (c <= 32 || c >= 127 || c == '"' || c == '\\') {
      if (err) *err = "url";
      return false;
    }
  }
  if (hasScheme(raw)) {
    if (strncmp(raw, "https://", 8) != 0) {
      if (err) *err = "scheme";
      return false;
    }
    if (!copyFit(out, cap, raw, strlen(raw)) || !httpUrlOk(out)) {
      if (err) *err = "url";
      return false;
    }
    if (err) *err = nullptr;
    return true;
  }
  if (raw[0] == '/' && raw[1] == '/') {
    size_t n = 0;
    if (!append(out, cap, &n, "https:", 6) || !append(out, cap, &n, raw, strlen(raw)) || !httpUrlOk(out)) {
      if (err) *err = "url";
      return false;
    }
    if (err) *err = nullptr;
    return true;
  }
  if (!base || !httpUrlOk(base)) {
    if (err) *err = "url";
    return false;
  }
  const char* oe = originEnd(base);
  if (!oe || oe == base) {
    if (err) *err = "url";
    return false;
  }
  size_t originN = (size_t)(oe - base);
  char* qmark = strchr(raw, '?');
  const char* query = "";
  if (qmark) {
    query = qmark + 1;
    *qmark = 0;
  }
  const char* pathPart = raw;
  // Build the path in `out`, then slide it right to make room for the origin.
  if (pathPart[0] == '/') {
    if (!copyFit(out, cap, pathPart, strlen(pathPart))) return false;
  } else if (pathPart[0] == 0 && qmark) {
    const char* bp = oe;
    const char* bq = strchr(oe, '?');
    size_t pn = bq ? (size_t)(bq - bp) : strlen(bp);
    if (pn == 0) {
      out[0] = '/';
      out[1] = 0;
    } else if (!copyFit(out, cap, bp, pn)) {
      return false;
    }
  } else {
    const char* bp = (*oe == '/') ? oe : "/";
    const char* bq = strchr(bp, '?');
    size_t pn = bq ? (size_t)(bq - bp) : strlen(bp);
    if (pn == 0) {
      out[0] = '/';
      out[1] = 0;
    } else if (!copyFit(out, cap, bp, pn)) {
      return false;
    }
    char* slash = strrchr(out, '/');
    size_t dir = slash ? (size_t)(slash - out + 1) : 1;
    if (dir >= cap) return false;
    if (dir + strlen(pathPart) >= cap) return false;
    memcpy(out + dir, pathPart, strlen(pathPart) + 1);
  }
  if (out[0] == 0) {
    out[0] = '/';
    out[1] = 0;
  }
  if (!normalizePath(out)) {
    if (err) *err = "url";
    return false;
  }
  size_t pathLen = strlen(out);
  size_t qlen = qmark ? (1 + strlen(query)) : 0;
  if (originN + pathLen + qlen + 1 > cap) return false;
  memmove(out + originN, out, pathLen + 1);
  memcpy(out, base, originN);
  if (qmark) {
    size_t n = originN + pathLen;
    out[n++] = '?';
    memcpy(out + n, query, strlen(query) + 1);
  }
  if (!httpUrlOk(out)) {
    if (err) *err = "url";
    return false;
  }
  if (err) *err = nullptr;
  return true;
}

void httpDecideRedirect(int status, const char* location, bool hasLocation, const char* currentUrl,
                        int hopsFollowed, HttpDecision* out) {
  if (!out) return;
  out->act = HTTP_ACT_FAIL;
  out->err = "http";
  out->next[0] = 0;
  if (status == 200 || status == 204) {
    out->act = HTTP_ACT_DONE;
    out->err = nullptr;
    return;
  }
  if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
    if (hopsFollowed >= 3) {
      out->err = "hops";
      return;
    }
    if (!hasLocation || !location || !location[0]) {
      out->err = "redirect";
      return;
    }
    const char* why = nullptr;
    if (!resolve(currentUrl, location, out->next, sizeof(out->next), &why)) {
      out->err = why ? why : "url";
      out->next[0] = 0;
      return;
    }
    out->act = HTTP_ACT_FOLLOW;
    out->err = nullptr;
    return;
  }
  out->err = "http";
}

bool httpSplitHttps(const char* url, char* host, size_t hostCap, char* path, size_t pathCap) {
  if (!httpUrlOk(url) || !host || !path || hostCap < 2 || pathCap < 2) return false;
  const char* oe = originEnd(url);
  if (!oe) return false;
  const char* hostStart = url + 8;
  size_t hostN = (size_t)(oe - hostStart);
  if (hostN == 0 || hostN + 1 > hostCap) return false;
  memcpy(host, hostStart, hostN);
  host[hostN] = 0;
  if (*oe == 0) {
    if (pathCap < 2) return false;
    path[0] = '/';
    path[1] = 0;
    return true;
  }
  // Drop fragment if any remained.
  size_t pn = strlen(oe);
  const char* hash = strchr(oe, '#');
  if (hash) pn = (size_t)(hash - oe);
  if (pn + 1 > pathCap) return false;
  memcpy(path, oe, pn);
  path[pn] = 0;
  return true;
}

bool httpPayloadBody(const char* text, size_t len, char* out, size_t cap) {
  if (!out || cap == 0) return false;
  if (!text) {
    out[0] = 0;
    return false;
  }
  // Same acceptance rule as httpParseResponse: a Location longer than
  // HTTP_URL_MAX fails the parse. No second 2 KB buffer, and `out` may alias
  // `text` (the body is memmove'd after the scan).
  bool saw = false;
  bool first = true;
  bool locOverflow = false;
  size_t i = 0;
  size_t bodyAt = 0;
  bool foundBlank = false;
  while (i < len) {
    size_t start = i;
    while (i < len && text[i] != '\n') i++;
    size_t end = i;
    if (i < len && text[i] == '\n') i++;
    if (end > start && text[end - 1] == '\r') end--;
    size_t n = (end > start) ? (end - start) : 0;
    const char* s = text + start;
    if (saw && n == 0) {
      bodyAt = i;
      foundBlank = true;
      break;
    }
    if (!saw) {
      if (n >= 5 && startsHttp(s, n)) {
        saw = true;
        first = false;
        continue;
      }
      if (first) break;
      first = false;
      continue;
    }
    size_t colon = 0;
    while (colon < n && s[colon] != ':') colon++;
    if (colon < n) {
      size_t nameEnd = colon;
      while (nameEnd > 0 && isSpace(s[nameEnd - 1])) nameEnd--;
      if (headerNameIs(s, nameEnd, "location")) {
        size_t v = colon + 1;
        while (v < n && isSpace(s[v])) v++;
        size_t vn = n - v;
        while (vn && isSpace(s[v + vn - 1])) vn--;
        if (vn > HTTP_URL_MAX) locOverflow = true;
      }
    }
  }
  if (locOverflow) {
    out[0] = 0;
    return false;
  }
  if (!saw) {
    if (len + 1 > cap) return false;
    if (out != text && len) memmove(out, text, len);
    out[len] = 0;
    return true;
  }
  if (!foundBlank) {
    out[0] = 0;
    return false;
  }
  size_t n = len - bodyAt;
  while (n && (text[bodyAt + n - 1] == '\n' || text[bodyAt + n - 1] == '\r' || text[bodyAt + n - 1] == ' ')) n--;
  if (n + 1 > cap) return false;
  if (n) memmove(out, text + bodyAt, n);
  out[n] = 0;
  return true;
}
