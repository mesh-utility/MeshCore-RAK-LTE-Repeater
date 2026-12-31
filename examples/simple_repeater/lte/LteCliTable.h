#pragma once

// One list of LTE commands. Help text, the host allowlist check, and
// lteCliFind all use this table. The firmware dispatcher still runs the
// command; lteCliFind is the same acceptance rule for host tests.
//
// A row with a null help line is an undocumented alias (kept so old
// configs and old typed names still work). It is not printed by lte help.
//
// Access bits: serial USB, mesh admin, any mesh sender, dashboard allowlist.
// Dashboard allowlist matching stays in RemoteCmd.cpp (exact bytes). The
// host test checks these bits against that function.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum : uint8_t {
  LTE_ACC_SERIAL = 1,
  LTE_ACC_ADMIN = 2,
  LTE_ACC_MESH = 4,
  LTE_ACC_REMOTE = 8
};

struct LteCliRow {
  const char* name;
  const char* args;
  const char* help;
  uint8_t access;
  uint8_t page; // 1 actions, 2 settings, 3 update. 0 = alias only
};

inline const LteCliRow* lteCliRows(int* n) {
  static const LteCliRow kRows[] = {
      {"lte status", "", "lte status  one-line state. USB also prints the long dump",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 1},
      {"lte test", "[scan]", "lte test [scan]  modem self-test. scan runs AT+COPS=?",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte gps auto", "", "lte gps auto  one automatic location now",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte gps", "", "lte gps  GNSS fix, up to 5 min",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte at!", "<sec> <cmd>", "lte at! <sec> <cmd>  AT timeout 1..180 s. Bytes are sent as typed",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte at", "<cmd>", "lte at <cmd>  one AT command. Commas and quotes stay as typed",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte modem reset", "", "lte modem reset  AT+CFUN=1,1, then one power cycle if it does not answer",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 1},
      {"lte abort", "", "lte abort  stop the running job. The modem stays on",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte checkin", "", "lte checkin  queue one check-in. OK if one is already running",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte unenroll", "", "lte unenroll  clear the enroll key, device id, and token",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 1},
      {"lte last", "[n]", "lte last [n]  paged result of the last LTE job",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte ver", "", "lte ver  name, version, seq, build, and board",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte help", "[1|2|3]", "lte help [1|2|3]  one short line per command, paged",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte timeout", "<sec>", "lte timeout <sec>  AT timeout 1..180 s, default 10. Not saved",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte idle", "<sec>", "lte idle <sec>  end an idle AT session after 10..600 s. Not saved",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 1},
      {"lte simdet", "[auto|on|off]", "lte simdet [auto|on|off]  SIM detect pin. Serial or mesh admin",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 1},

      {"get lte", "", "get lte  mode, interval, minv, id, and modem",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 2},
      {"lte.url", "", "get lte.url  built-in check-in server. Read-only",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 2},
      {"lte.id", "<id>", "get/set lte.id <id>  not a dashboard command",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 2},
      {"lte.token", "<token>", "get/set lte.token <token>  get never prints the token",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 2},
      {"lte.enroll", "<key>|none", "get/set lte.enroll <key>|none  a valid key checks in now. Serial or admin",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 2},
      {"lte.loc", "hidden|coarse|precise", "get/set lte.loc hidden|coarse|precise  default precise",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 2},
      {"lte.apn", "auto|1nce|simbase|hologram|<apn>", "get/set lte.apn auto|1nce|simbase|hologram|<apn>  auto: from SIM ICCID; presets: sensor.net, simbase, hologram",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 2},
      {"lte.interval", "<sec>", "get/set lte.interval <sec>  60..604800, default 86400 (24 h heartbeat)",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 2},
      {"lte.minv", "<mV>", "get/set lte.minv <mV>  stored 3000..4300. Does not gate",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 2},
      {"lte.mode", "off|periodic", "get/set lte.mode off|periodic  periodic is the heartbeat. Modem stays on",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 2},
      {"lte.tls", "verify|off", "get/set lte.tls verify|off  off is USB serial only",
       LTE_ACC_SERIAL, 2},
      {"lte.gps", "on|off", "get/set lte.gps on|off  automatic GNSS, default on",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 2},
      {"lte.gps.interval", "<hours>", "get/set lte.gps.interval <hours>  0..168, default 12",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 2},
      {"lte.gps.move", "<m>", "get/set lte.gps.move <m>  10..20000, default 200",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 2},
      {"lte.gps.mesh", "off|coarse", "get/set lte.gps.mesh off|coarse  default coarse",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 2},
      {"lte.gps.grid", "<m>", "get/set lte.gps.grid <m>  100..50000, default 1000",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 2},
      {"lte.gps.last", "-", "get lte.gps.last  last auto fix. set - clears that RAM summary",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 2},
      {"lte.clock.auto", "on|off", "get/set lte.clock.auto on|off  GPS or network sets the clock",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 2},
      {"lte.timeout", "<sec>", "get/set lte.timeout <sec>  same as lte timeout",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 2},
      {"lte.idle", "<sec>", "get/set lte.idle <sec>  same as lte idle",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 2},
      {"lte.simdet", "auto|on|off", "get/set lte.simdet auto|on|off  same as lte simdet. Serial or admin",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 2},
      {"lte.udp", "on|off", "get/set lte.udp on|off  encrypted binary UDP check-in (HTTPS fallback), default on",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 2},
      {"lte.push", "on|off", "get/set lte.push on|off  UDP listen while registered, default on. Serial or admin",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 2},
      {"lte.push.port", "<port>", "get/set lte.push.port <1024..65535>  default 4010. Serial or admin",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 2},

      {"lte update check", "", "lte update check  fetch the signed manifest and compare",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 3},
      {"lte update start", "[force]", "lte update start [force]  download a signed update. force is serial or admin",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 3},
      {"lte update status", "", "lte update status  phase, result, and the last flash",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 3},
      {"lte update auto", "", "lte update auto  auto-update on or off, hours, and the last result",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 3},
      {"lte update abort", "", "lte update abort  stop before the flasher starts",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 3},
      {"lte update clear", "", "lte update clear  delete the staged update files",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 3},
      {"lte update local", "[sha] [name]", "lte update local [sha] [name]  serial only, no signature",
       LTE_ACC_SERIAL, 3},
      {"lte ufs put", "<name> <size>", "lte ufs put <name> <size>  serial upload",
       LTE_ACC_SERIAL, 3},
      {"lte ufs ls", "", "lte ufs ls  list modem files. Serial only",
       LTE_ACC_SERIAL, 3},
      {"lte ufs rm", "<name>", "lte ufs rm <name>  delete one modem file. Serial only",
       LTE_ACC_SERIAL, 3},
      {"lte.ota.url", "<https>|- ", "get/set lte.ota.url <https>|-  blank or - uses the channel. Serial or admin",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 3},
      {"lte.ota.channel", "beta|stable", "get/set lte.ota.channel beta|stable  default beta. Serial or admin",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 3},
      {"lte.ota.minv", "<mV>", "get/set lte.ota.minv <mV>  stored 3300..4300. Does not gate",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 3},
      {"lte.ota.pubkey", "<64 hex>|default", "get/set lte.ota.pubkey <64 hex>|default  none is refused. Serial or admin",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN), 3},
      {"lte.ota.auto", "on|off", "get/set lte.ota.auto on|off  look for an update on a check-in. Default off",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 3},
      {"lte.ota.check", "<hours>", "get/set lte.ota.check <hours>  1..720, default 24. Old name lte.ota.auto.hours",
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH | LTE_ACC_REMOTE), 3},
      {"lte.ota.auto.hours", "<hours>", nullptr,
       (uint8_t)(LTE_ACC_SERIAL | LTE_ACC_ADMIN | LTE_ACC_MESH), 0},
  };
  if (n) *n = (int)(sizeof(kRows) / sizeof(kRows[0]));
  return kRows;
}

// Compact mesh pages. USB serial prints the table. Each is at most 159 chars.
inline const char* lteCliHelpPage1(int ota) {
  return ota ? "lte: status test[ scan] gps[ auto] at <c> at! <s> <c> reset abort checkin unenroll last [n] ver help 2|3"
             : "lte: status test[ scan] gps[ auto] at <c> at! <s> <c> reset abort checkin unenroll last [n] ver help 2";
}

inline const char* lteCliHelpPage2() {
  return "get lte.url  set/get id token enroll loc apn interval minv mode tls gps* push clock timeout idle simdet";
}

inline const char* lteCliUrlFixedReply() { return "Err - lte.url is fixed in firmware"; }

inline const char* lteCliOffRemovedReply() { return "Err - LTE stays on (lte off removed)"; }

static_assert(sizeof("lte: status test[ scan] gps[ auto] at <c> at! <s> <c> reset abort checkin unenroll last [n] ver help 2|3") <= 160,
              "lte help page 1 must be <=159 chars");
static_assert(sizeof("get lte.url  set/get id token enroll loc apn interval minv mode tls gps* push clock timeout idle simdet") <= 160,
              "lte help page 2 must be <=159 chars");

inline int lteCliCount() {
  int n = 0;
  lteCliRows(&n);
  return n;
}

inline const LteCliRow* lteCliAt(int i) {
  int n = 0;
  const LteCliRow* rows = lteCliRows(&n);
  if (i < 0 || i >= n) return nullptr;
  return &rows[i];
}

inline const LteCliRow* lteCliByName(const char* name) {
  if (!name) return nullptr;
  int n = 0;
  const LteCliRow* rows = lteCliRows(&n);
  for (int i = 0; i < n; i++) {
    if (strcmp(rows[i].name, name) == 0) return &rows[i];
  }
  return nullptr;
}

// Longest command name that matches. "lte at!" wins over "lte at".
// "set lte.gps.interval 12" matches lte.gps.interval, not lte.gps.
// "get lte" matches the summary row. Unknown names return null.
inline const LteCliRow* lteCliFind(const char* cmd) {
  if (!cmd) return nullptr;
  while (*cmd == ' ') cmd++;
  if (strncmp(cmd, "get ", 4) == 0 || strncmp(cmd, "set ", 4) == 0) {
    int isGet = (cmd[0] == 'g');
    const char* k = cmd + 4;
    while (*k == ' ') k++;
    char key[48];
    int i = 0;
    while (k[i] && k[i] != ' ' && i < (int)sizeof(key) - 1) {
      key[i] = k[i];
      i++;
    }
    key[i] = 0;
    if (isGet && strcmp(key, "lte") == 0) return lteCliByName("get lte");
    const LteCliRow* best = nullptr;
    size_t bl = 0;
    int n = 0;
    const LteCliRow* rows = lteCliRows(&n);
    for (int r = 0; r < n; r++) {
      const char* name = rows[r].name;
      if (strncmp(name, "lte.", 4) != 0) continue;
      size_t L = strlen(name);
      if (strcmp(key, name) == 0 && L >= bl) {
        bl = L;
        best = &rows[r];
      }
    }
    return best;
  }
  if (strcmp(cmd, "lte") == 0) return lteCliByName("lte help");
  const LteCliRow* best = nullptr;
  size_t bl = 0;
  int n = 0;
  const LteCliRow* rows = lteCliRows(&n);
  for (int i = 0; i < n; i++) {
    const char* name = rows[i].name;
    if (strncmp(name, "lte", 3) != 0 || strncmp(name, "lte.", 4) == 0) continue;
    if (strcmp(name, "get lte") == 0) continue;
    size_t L = strlen(name);
    int match = (strcmp(cmd, name) == 0) || (strncmp(cmd, name, L) == 0 && cmd[L] == ' ');
    if (match && L >= bl) {
      bl = L;
      best = &rows[i];
    }
  }
  return best;
}

// Documented help lines, one per line. Aliases are omitted.
// Returns the length, or -1 if it does not fit.
inline int lteCliHelpText(char* dst, size_t cap) {
  if (!dst || cap == 0) return -1;
  size_t u = 0;
  dst[0] = 0;
  int n = 0;
  const LteCliRow* rows = lteCliRows(&n);
  for (int i = 0; i < n; i++) {
    if (!rows[i].help) continue;
    size_t L = strlen(rows[i].help);
    if (u + L + 2 >= cap) return -1;
    memcpy(dst + u, rows[i].help, L);
    u += L;
    dst[u++] = '\n';
    dst[u] = 0;
  }
  return (int)u;
}

// 1 when every documented help line contains its command name, each help
// line is unique and at most 159 characters, and every such line is in blob.
inline int lteCliHelpConsistent(const char* blob) {
  if (!blob) return 0;
  int n = 0;
  const LteCliRow* rows = lteCliRows(&n);
  for (int i = 0; i < n; i++) {
    if (!rows[i].help) continue;
    if (strlen(rows[i].help) > 159) return 0;
    if (!strstr(rows[i].help, rows[i].name)) return 0;
    if (!strstr(blob, rows[i].help)) return 0;
    for (int j = i + 1; j < n; j++) {
      if (rows[j].help && strcmp(rows[i].help, rows[j].help) == 0) return 0;
    }
  }
  const char* p = blob;
  while (*p) {
    const char* eol = strchr(p, '\n');
    size_t L = eol ? (size_t)(eol - p) : strlen(p);
    int found = 0;
    if (L > 0) {
      for (int i = 0; i < n; i++) {
        if (!rows[i].help) continue;
        if (strlen(rows[i].help) == L && strncmp(rows[i].help, p, L) == 0) found = 1;
      }
      if (!found) return 0;
    }
    if (!eol) break;
    p = eol + 1;
  }
  return 1;
}
