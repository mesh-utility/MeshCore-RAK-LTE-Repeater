#pragma once

// Copy and classify a typed AT command. No Arduino types. The bytes stored
// here are what the modem must be given: commas, quotes, '=' and a trailing
// ",1" stay. Bytes after the first NUL are not part of the command.

#include <stddef.h>
#include <stdint.h>

enum { AT_USER_MAX = 139 };

struct AtUser {
  char text[AT_USER_MAX + 1];
  uint16_t len;
  uint8_t ok;      // 1 when text[0..len) is the typed command
  uint8_t tooLong; // 1 when the typed command is longer than AT_USER_MAX
};

// Skip leading spaces. Stop at the first NUL. Reject empty and over-long.
void atCopyTyped(const char* src, AtUser* out);

enum AtCliKind : uint8_t { AT_CLI_NONE = 0, AT_CLI_AT = 1, AT_CLI_BANG = 2 };

// "lte at <cmd>" or "lte at! <sec> <cmd>".
// timeoutSec is -1 for plain "lte at", the parsed number for "lte at!"
// (-1 when the timeout token is missing). cmd is the typed AT text.
AtCliKind atParseCli(const char* line, int* timeoutSec, AtUser* cmd);

// 1 for AT, ATI, AT+CGMR, AT+GSN, AT+CGSN (optional trailing '?').
// Comparison uses exactly len bytes. A SIM command such as AT+CPIN? is 0.
int atSkipsSimGate(const char* cmd, uint16_t len);
