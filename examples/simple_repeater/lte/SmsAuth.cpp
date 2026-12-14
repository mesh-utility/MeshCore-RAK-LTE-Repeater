#include "SmsAuth.h"

#include <sha512.h>

#include <string.h>

static void hmacSha512(const uint8_t* key, size_t keyLen, const uint8_t* msg, size_t msgLen,
                       uint8_t out[64]) {
  uint8_t kpad[128];
  memset(kpad, 0, sizeof(kpad));
  if (keyLen > sizeof(kpad)) {
    sha512(key, keyLen, kpad);
  } else if (keyLen) {
    memcpy(kpad, key, keyLen);
  }
  uint8_t ipad[128];
  uint8_t opad[128];
  for (int i = 0; i < 128; i++) {
    ipad[i] = (uint8_t)(kpad[i] ^ 0x36);
    opad[i] = (uint8_t)(kpad[i] ^ 0x5c);
  }
  sha512_context ctx;
  uint8_t inner[64];
  sha512_init(&ctx);
  sha512_update(&ctx, ipad, 128);
  if (msgLen) sha512_update(&ctx, msg, msgLen);
  sha512_final(&ctx, inner);
  sha512_init(&ctx);
  sha512_update(&ctx, opad, 128);
  sha512_update(&ctx, inner, 64);
  sha512_final(&ctx, out);
}

static int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static char lower(char c) {
  if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
  return c;
}

const char* smsAuthCmdText(SmsCmd cmd) {
  switch (cmd) {
    case SMS_CMD_UPDATE_CHECK: return "update check";
    case SMS_CMD_UPDATE_START: return "update start";
    case SMS_CMD_CHECKIN: return "checkin";
    case SMS_CMD_LOC: return "loc";
    case SMS_CMD_AUTO_ON: return "auto on";
    case SMS_CMD_AUTO_OFF: return "auto off";
    default: return nullptr;
  }
}

static SmsCmd cmdFromText(const char* s) {
  if (!s) return SMS_CMD_NONE;
  if (strcmp(s, "update check") == 0) return SMS_CMD_UPDATE_CHECK;
  if (strcmp(s, "update start") == 0) return SMS_CMD_UPDATE_START;
  if (strcmp(s, "checkin") == 0) return SMS_CMD_CHECKIN;
  if (strcmp(s, "loc") == 0) return SMS_CMD_LOC;
  if (strcmp(s, "auto on") == 0) return SMS_CMD_AUTO_ON;
  if (strcmp(s, "auto off") == 0) return SMS_CMD_AUTO_OFF;
  return SMS_CMD_NONE;
}

bool smsAuthMac(const char* key, size_t keyLen, const char* counterDigits, const char* cmdText,
                char macHex[SMS_AUTH_MAC_HEX + 1]) {
  if (!key || !counterDigits || !cmdText || !macHex) return false;
  if (keyLen < SMS_AUTH_KEY_MIN || keyLen > SMS_AUTH_KEY_MAX) return false;
  if (!counterDigits[0] || !cmdText[0]) return false;
  char msg[96];
  size_t cn = strlen(counterDigits);
  size_t dn = strlen(cmdText);
  // "rak|" + counter + "|" + cmd
  if (cn > 10 || dn > 24) return false;
  if (4 + cn + 1 + dn + 1 > sizeof(msg)) return false;
  memcpy(msg, "rak|", 4);
  memcpy(msg + 4, counterDigits, cn);
  msg[4 + cn] = '|';
  memcpy(msg + 5 + cn, cmdText, dn);
  size_t n = 5 + cn + dn;
  msg[n] = 0;
  uint8_t dig[64];
  hmacSha512((const uint8_t*)key, keyLen, (const uint8_t*)msg, n, dig);
  static const char* hexd = "0123456789abcdef";
  for (int i = 0; i < 8; i++) {
    macHex[i * 2] = hexd[dig[i] >> 4];
    macHex[i * 2 + 1] = hexd[dig[i] & 0x0f];
  }
  macHex[16] = 0;
  return true;
}

static bool ctEqual(const char* a, const char* b, size_t n) {
  unsigned diff = 0;
  for (size_t i = 0; i < n; i++) {
    char ca = a[i];
    char cb = b[i];
    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
    diff |= (unsigned)(ca ^ cb);
  }
  return diff == 0;
}

static void setErr(SmsAuthResult* out, SmsAuthErr e) {
  if (!out) return;
  out->err = e;
  out->cmd = SMS_CMD_NONE;
  out->counter = 0;
  out->cmd_text[0] = 0;
}

bool smsAuthCheck(const char* body, const char* key, size_t keyLen, uint32_t lastCounter,
                  SmsAuthResult* out) {
  setErr(out, SMS_AUTH_FORMAT);
  if (!body || !out) return false;
  size_t n = strlen(body);
  if (n > SMS_AUTH_MAX_BODY) {
    setErr(out, SMS_AUTH_LONG);
    return false;
  }
  while (n && (body[n - 1] == ' ' || body[n - 1] == '\t' || body[n - 1] == '\r')) n--;
  size_t i = 0;
  while (i < n && (body[i] == ' ' || body[i] == '\t')) i++;
  if (i >= n) return false;

  // Tokens, at most 6 (rak, counter, up to 2 cmd words, mac, and one spare).
  const char* tok[6];
  size_t tlen[6];
  int nt = 0;
  while (i < n && nt < 6) {
    size_t s = i;
    while (i < n && body[i] != ' ' && body[i] != '\t') i++;
    tok[nt] = body + s;
    tlen[nt] = i - s;
    nt++;
    while (i < n && (body[i] == ' ' || body[i] == '\t')) i++;
  }
  if (i < n) {
    setErr(out, SMS_AUTH_FORMAT);
    return false;
  }
  if (nt < 4) return false;
  if (tlen[0] != 3 || lower(tok[0][0]) != 'r' || lower(tok[0][1]) != 'a' || lower(tok[0][2]) != 'k') {
    return false;
  }
  // Counter: decimal, no sign, fits in uint32.
  if (tlen[1] == 0 || tlen[1] > 10) {
    setErr(out, SMS_AUTH_OVERFLOW);
    return false;
  }
  uint32_t counter = 0;
  for (size_t k = 0; k < tlen[1]; k++) {
    if (tok[1][k] < '0' || tok[1][k] > '9') {
      setErr(out, SMS_AUTH_FORMAT);
      return false;
    }
    uint32_t digit = (uint32_t)(tok[1][k] - '0');
    if (counter > 429496729u || (counter == 429496729u && digit > 5)) {
      setErr(out, SMS_AUTH_OVERFLOW);
      return false;
    }
    counter = counter * 10u + digit;
  }
  if (tlen[nt - 1] != SMS_AUTH_MAC_HEX) {
    setErr(out, SMS_AUTH_MAC);
    return false;
  }
  for (size_t k = 0; k < tlen[nt - 1]; k++) {
    if (hexNibble(tok[nt - 1][k]) < 0) {
      setErr(out, SMS_AUTH_MAC);
      return false;
    }
  }
  // Command tokens are everything between counter and mac.
  char cmd[24];
  size_t cn = 0;
  cmd[0] = 0;
  for (int t = 2; t < nt - 1; t++) {
    if (t > 2) {
      if (cn + 1 >= sizeof(cmd)) {
        setErr(out, SMS_AUTH_CMD);
        return false;
      }
      cmd[cn++] = ' ';
    }
    for (size_t k = 0; k < tlen[t]; k++) {
      if (cn + 1 >= sizeof(cmd)) {
        setErr(out, SMS_AUTH_CMD);
        return false;
      }
      cmd[cn++] = lower(tok[t][k]);
    }
  }
  cmd[cn] = 0;
  SmsCmd sc = cmdFromText(cmd);
  if (sc == SMS_CMD_NONE) {
    setErr(out, SMS_AUTH_CMD);
    return false;
  }
  if (!key || keyLen < SMS_AUTH_KEY_MIN || keyLen > SMS_AUTH_KEY_MAX) {
    setErr(out, SMS_AUTH_KEY);
    return false;
  }
  char counterDigits[12];
  if (tlen[1] >= sizeof(counterDigits)) {
    setErr(out, SMS_AUTH_OVERFLOW);
    return false;
  }
  memcpy(counterDigits, tok[1], tlen[1]);
  counterDigits[tlen[1]] = 0;
  char expect[SMS_AUTH_MAC_HEX + 1];
  if (!smsAuthMac(key, keyLen, counterDigits, cmd, expect)) {
    setErr(out, SMS_AUTH_KEY);
    return false;
  }
  char got[SMS_AUTH_MAC_HEX + 1];
  memcpy(got, tok[nt - 1], SMS_AUTH_MAC_HEX);
  got[SMS_AUTH_MAC_HEX] = 0;
  if (!ctEqual(got, expect, SMS_AUTH_MAC_HEX)) {
    setErr(out, SMS_AUTH_MAC);
    return false;
  }
  if (counter <= lastCounter) {
    setErr(out, SMS_AUTH_REPLAY);
    return false;
  }
  // Strictly greater also rejects a wrap: there is no uint32 greater than
  // 4294967295, so a saturated counter rejects every later message.
  out->err = SMS_AUTH_OK;
  out->cmd = sc;
  out->counter = counter;
  memcpy(out->cmd_text, cmd, cn + 1);
  return true;
}
