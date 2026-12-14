#include "AtCmd.h"

#include <stdlib.h>
#include <string.h>

void atCopyTyped(const char* src, AtUser* out) {
  if (!out) return;
  out->text[0] = 0;
  out->len = 0;
  out->ok = 0;
  out->tooLong = 0;
  if (!src) return;
  while (*src == ' ' || *src == '\t') src++;
  size_t n = 0;
  while (src[n] != 0) {
    if (n >= AT_USER_MAX) {
      out->tooLong = 1;
      return;
    }
    n++;
  }
  if (n == 0) return;
  memcpy(out->text, src, n);
  out->text[n] = 0;
  out->len = (uint16_t)n;
  out->ok = 1;
}

AtCliKind atParseCli(const char* line, int* timeoutSec, AtUser* cmd) {
  if (cmd) {
    cmd->text[0] = 0;
    cmd->len = 0;
    cmd->ok = 0;
    cmd->tooLong = 0;
  }
  if (!line) return AT_CLI_NONE;
  if (strncmp(line, "lte at! ", 8) == 0) {
    const char* p = line + 8;
    char* end = nullptr;
    long s = strtol(p, &end, 10);
    if (timeoutSec) *timeoutSec = (end == p) ? -1 : (int)s;
    if (end != p) {
      while (*end == ' ' || *end == '\t') end++;
      if (cmd) atCopyTyped(end, cmd);
    }
    return AT_CLI_BANG;
  }
  if (strncmp(line, "lte at ", 7) == 0) {
    if (timeoutSec) *timeoutSec = -1;
    if (cmd) atCopyTyped(line + 7, cmd);
    return AT_CLI_AT;
  }
  return AT_CLI_NONE;
}

int atSkipsSimGate(const char* cmd, uint16_t len) {
  if (!cmd || len == 0) return 0;
  if (len > AT_USER_MAX) len = AT_USER_MAX;
  char tmp[AT_USER_MAX + 1];
  memcpy(tmp, cmd, len);
  tmp[len] = 0;
  for (uint16_t i = 0; i < len; i++) {
    if (tmp[i] >= 'A' && tmp[i] <= 'Z') tmp[i] = (char)(tmp[i] - 'A' + 'a');
  }
  while (len > 0 && (tmp[len - 1] == ' ' || tmp[len - 1] == '\t' || tmp[len - 1] == '\r')) {
    tmp[--len] = 0;
  }
  if (len > 0 && tmp[len - 1] == '?') tmp[--len] = 0;
  if (strcmp(tmp, "at") == 0) return 1;
  if (strcmp(tmp, "ati") == 0) return 1;
  if (strcmp(tmp, "at+cgmr") == 0) return 1;
  if (strcmp(tmp, "at+gsn") == 0) return 1;
  if (strcmp(tmp, "at+cgsn") == 0) return 1;
  return 0;
}
