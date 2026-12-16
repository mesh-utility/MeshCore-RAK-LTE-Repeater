#include "PushWake.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int pushAdmit(PushLimit* s, uint32_t nowMs, uint32_t minGapMs, uint16_t perHour) {
  if (!s) return 0;
  if (perHour == 0) return 0;
  if (s->haveLast && (uint32_t)(nowMs - s->lastMs) < minGapMs) return 0;
  if (!s->haveLast || (uint32_t)(nowMs - s->windowStartMs) >= PUSH_HOUR_MS) {
    s->windowStartMs = nowMs;
    s->count = 0;
  }
  if (s->count >= perHour) return 0;
  s->count++;
  s->lastMs = nowMs;
  s->haveLast = 1;
  return 1;
}

void pushUrcInit(PushUrcScan* s) {
  if (!s) return;
  memset(s, 0, sizeof(*s));
  s->recvLen = -1;
  s->openId = -1;
  s->openErr = -1;
}

static const char* skipSp(const char* p) {
  while (*p == ' ' || *p == '\t') p++;
  return p;
}

static int readInt(const char** pp, int* out) {
  const char* p = skipSp(*pp);
  if (*p < '0' || *p > '9') return 0;
  char* end = nullptr;
  long v = strtol(p, &end, 10);
  if (end == p) return 0;
  *out = (int)v;
  *pp = end;
  return 1;
}

static void oneLine(const char* line, int connId, PushUrcScan* s) {
  const char* u = strstr(line, "+QIURC:");
  if (u) {
    u += 7;
    u = skipSp(u);
    if (*u != '"') return;
    u++;
    char kind[16];
    int n = 0;
    while (*u && *u != '"' && n < (int)sizeof(kind) - 1) kind[n++] = *u++;
    kind[n] = 0;
    if (*u != '"') return;
    u++;
    u = skipSp(u);
    if (strcmp(kind, "pdpdeact") == 0) {
      s->pdp = 1;
      return;
    }
    if (*u != ',') return;
    u++;
    int id = -1;
    if (!readInt(&u, &id)) return;
    if (strcmp(kind, "closed") == 0) {
      if (id == connId) s->closed = 1;
      return;
    }
    if (strcmp(kind, "recv") == 0) {
      if (id != connId) return;
      s->recv = 1;
      u = skipSp(u);
      if (*u == ',') {
        u++;
        int len = 0;
        if (readInt(&u, &len)) s->recvLen = len;
      }
      return;
    }
    return;
  }
  const char* o = strstr(line, "+QIOPEN:");
  if (!o) return;
  o += 8;
  int id = -1, err = -1;
  if (!readInt(&o, &id)) return;
  o = skipSp(o);
  if (*o != ',') return;
  o++;
  if (!readInt(&o, &err)) return;
  if (id != connId) return;
  s->opened = 1;
  s->openId = id;
  s->openErr = err;
}

void pushScanUrc(const char* text, int connId, PushUrcScan* s) {
  if (!s) return;
  pushUrcInit(s);
  if (!text) return;
  const char* p = text;
  while (*p) {
    char line[180];
    int n = 0;
    while (*p && *p != '\n' && n < (int)sizeof(line) - 1) {
      if (*p != '\r') line[n++] = *p;
      p++;
    }
    if (*p == '\n') p++;
    line[n] = 0;
    if (n) oneLine(line, connId, s);
  }
}

void pushDecide(const PushUrcScan* s, PushDecide* out) {
  if (!out) return;
  memset(out, 0, sizeof(*out));
  out->recvLen = -1;
  if (!s) return;
  out->recvLen = s->recvLen;
  if (s->recv) out->wake = 1;
  if (s->opened && s->openErr == 0) out->up = 1;
  if (s->closed || s->pdp || (s->opened && s->openErr != 0)) out->reopen = 1;
}

int pushNeedsQird(const PushUrcScan* s) {
  return (s && s->recv && s->recvLen < 0) ? 1 : 0;
}

int pushCeregStat(const char* text, int* stat) {
  if (!text || !stat) return 0;
  int found = 0;
  const char* p = text;
  while ((p = strstr(p, "+CEREG:")) != nullptr) {
    p += 7;
    int a = 0, b = 0;
    while (*p == ' ') p++;
    if (sscanf(p, "%d,%d", &a, &b) == 2) {
      *stat = b;
      found = 1;
    } else if (sscanf(p, "%d", &a) == 1) {
      *stat = a;
      found = 1;
    }
  }
  return found;
}

int pushSessionPlan(int on, int up, int closeFirst, int registered, int tries) {
  if (!on || up || !registered) return PUSH_PLAN_NONE;
  if (tries < 0 || tries >= PUSH_SESSION_TRIES) return PUSH_PLAN_NONE;
  return closeFirst ? PUSH_PLAN_CLOSE_OPEN : PUSH_PLAN_OPEN;
}

int pushOpenCmd(char* dst, size_t cap, unsigned port) {
  if (!dst || cap < 8) return -1;
  if (port < PUSH_PORT_MIN || port > PUSH_PORT_MAX) port = PUSH_PORT_DEFAULT;
  int n = snprintf(dst, cap, "AT+QIOPEN=1,%d,\"UDP SERVICE\",\"127.0.0.1\",0,%u,1", PUSH_CONN_ID, port);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

int pushCloseCmd(char* dst, size_t cap) {
  if (!dst || cap < 8) return -1;
  int n = snprintf(dst, cap, "AT+QICLOSE=%d", PUSH_CONN_ID);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

int pushQirdCmd(char* dst, size_t cap) {
  if (!dst || cap < 8) return -1;
  int n = snprintf(dst, cap, "AT+QIRD=%d,1500", PUSH_CONN_ID);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

int pushStatusField(char* dst, size_t cap, int listenerUp, unsigned port) {
  if (!dst || cap < 4) return -1;
  if (!listenerUp) {
    if (cap < 4) return -1;
    memcpy(dst, "off", 4);
    return 3;
  }
  if (port < PUSH_PORT_MIN || port > PUSH_PORT_MAX) port = PUSH_PORT_DEFAULT;
  int n = snprintf(dst, cap, "udp:%u,up", port);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

bool pushParseOn(const char* text, int* on) {
  if (!text || !on) return false;
  while (*text == ' ') text++;
  if (strcmp(text, "on") == 0) {
    *on = 1;
    return true;
  }
  if (strcmp(text, "off") == 0) {
    *on = 0;
    return true;
  }
  return false;
}

int pushStatusAppend(char* dst, size_t cap, int listenerUp, unsigned port) {
  if (!dst || cap < 2) return -1;
  char field[24];
  if (pushStatusField(field, sizeof(field), listenerUp, port) < 0) return -1;
  char piece[32];
  int pn = snprintf(piece, sizeof(piece), " push=%s", field);
  if (pn < 0) return -1;
  size_t n = strlen(dst);
  if (n + (size_t)pn >= cap) return (int)n;
  memcpy(dst + n, piece, (size_t)pn + 1);
  return (int)(n + (size_t)pn);
}

int pushRecvDataLen(const char* line) {
  if (!line) return -1;
  const char* u = strstr(line, "+QIURC:");
  if (!u) return -1;
  u += 7;
  while (*u == ' ' || *u == '\t') u++;
  if (strncmp(u, "\"recv\"", 6) != 0) return -1;
  u += 6;
  while (*u == ' ') u++;
  if (*u != ',') return 0;
  u++;
  while (*u == ' ') u++;
  if (*u < '0' || *u > '9') return 0;
  while (*u >= '0' && *u <= '9') u++;
  while (*u == ' ') u++;
  if (*u != ',') return 0;
  u++;
  while (*u == ' ') u++;
  if (*u < '0' || *u > '9') return 0;
  int n = 0;
  while (*u >= '0' && *u <= '9') {
    n = n * 10 + (*u - '0');
    if (n > 1500) return 1500;
    u++;
  }
  return n;
}

bool pushParsePort(const char* text, uint16_t* port) {
  if (!text || !port || !text[0]) return false;
  char* end = nullptr;
  unsigned long v = strtoul(text, &end, 10);
  if (end == text || !end || *end) return false;
  if (v < PUSH_PORT_MIN || v > PUSH_PORT_MAX) return false;
  *port = (uint16_t)v;
  return true;
}
