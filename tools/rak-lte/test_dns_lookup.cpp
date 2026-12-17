// Host test for DnsLookup.h: one lookup round against a fake modem with a virtual clock.
// Checks the 15 s deadline over every AT command (CGCONTRDP, QICLOSE, QIOPEN, QISENDEX, QIRD, the
// answer wait), the second server being skipped when the budget is gone, and the immediate abort on
// +QIURC: "pdpdeact" (before, between and during commands).
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "DnsLookup.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL dns lookup line %d: %s\n", __LINE__, #c); fails++; } } while (0)

struct Cmd { std::string name; uint32_t timeoutMs; uint32_t at; uint32_t leftBefore; };

struct Fake {
  uint32_t t = 100000;          // virtual clock (starts away from 0)
  uint32_t t0 = 100000;
  uint32_t cap = LTE_DNS_FIRST_CAP_MS;
  std::vector<Cmd> log;
  bool allHang = false;         // every command runs its full timeout and fails
  uint32_t cgMs = 150;          // CGCONTRDP duration when it answers
  bool cgOk = true;
  bool openOk[2] = {true, true};   // server i opens OK (else the QIOPEN runs out its timeout)
  bool answers[2] = {false, false};  // server i answers its query
  uint32_t qirdEmptyMs = 100;   // QIRD with no data
  int64_t deactAt = -1;         // absolute time the network sends pdpdeact (-1 never)
  bool deactSeen = false;
  int server = -1;
  int opens = 0, closes = 0, sends = 0, reads = 0;

  uint32_t elapsed() const { return t - t0; }
  uint32_t left() const { return cap > elapsed() ? cap - elapsed() : 0; }
  void note(const char* n, uint32_t ms) { log.push_back({n, ms, t, left()}); }
  // Run a command that would take natural ms (or its whole timeout when hanging). Returns true on success.
  // A pdpdeact that lands inside the command ends it there (waitSt cancels the command).
  bool run(uint32_t ms, uint32_t natural, bool ok) {
    uint32_t dur = (allHang || !ok) ? ms : natural;
    bool fail = allHang || !ok;
    if (!fail && natural > ms) { dur = ms; fail = true; }
    if (deactAt >= 0 && (int64_t)t + dur > deactAt) {
      t = (uint32_t)(deactAt > (int64_t)t ? deactAt : t);
      deactSeen = true;
      return false;
    }
    t += dur;
    return !fail;
  }
  // ---- Ops ----
  uint32_t now() { return t; }
  bool pdpDeact() { return deactSeen || (deactAt >= 0 && (int64_t)t >= deactAt); }
  bool networkDns(uint32_t ms, char* d1, size_t c1, char* d2, size_t c2) {
    note("CGCONTRDP", ms);
    bool ok = run(ms, cgMs, cgOk);
    d1[0] = d2[0] = 0;
    if (ok) { strncpy(d1, "10.0.0.1", c1); strncpy(d2, "10.0.0.2", c2); }
    return ok;
  }
  void closeUdp(uint32_t ms) { note("QICLOSE", ms); closes++; run(ms, 80, true); }
  bool openUdp(const char* s, uint32_t ms) {
    note("QIOPEN", ms); opens++;
    server = strcmp(s, "10.0.0.1") == 0 ? 0 : 1;
    return run(ms, 300, openOk[server]);
  }
  bool sendQuery(uint32_t ms) { note("QISENDEX", ms); sends++; return run(ms, 120, true); }
  int readAnswer(uint32_t ms) {
    note("QIRD", ms); reads++;
    if (answers[server]) return run(ms, 100, true) ? 1 : -1;
    return run(ms, qirdEmptyMs, true) ? 0 : -1;
  }
  void pause(uint32_t ms) { note("pause", ms); t += ms; }
};

// Every AT timeout stays inside the budget. Only a QICLOSE may exceed what is left, to 1 s at most.
static bool timeoutsInBudget(const Fake& f) {
  for (const Cmd& c : f.log) {
    if (c.name == "pause") continue;
    if (c.name == "QICLOSE") {
      if (c.timeoutMs > LTE_DNS_CLOSE_MAX_MS) return false;
      if (c.timeoutMs > c.leftBefore && c.timeoutMs > LTE_DNS_CLOSE_MIN_MS) return false;
    } else if (c.timeoutMs > c.leftBefore) {
      return false;
    }
  }
  return true;
}

static int round1(Fake& f, int attempts = 2, uint32_t* left = nullptr) {
  char d1[20], d2[20];
  uint32_t l = 0;
  int oc = lteDnsRound(f, f.cap, attempts, d1, sizeof(d1), d2, sizeof(d2), &l);
  if (left) *left = l;
  return oc;
}

int main() {
  // Helper math.
  CHECK(lteDnsAt(8000, 15000) == 8000);
  CHECK(lteDnsAt(8000, 3000) == 3000);
  CHECK(lteDnsAt(8000, 0) == 0);
  CHECK(lteDnsCloseMs(15000) == 2000);
  CHECK(lteDnsCloseMs(1500) == 1500);
  CHECK(lteDnsCloseMs(10) == 1000);
  CHECK(lteDnsCloseMs(0) == 1000);
  CHECK(lteDnsMissCheckReg(LTE_DNS_NO_ANSWER, 9000));
  CHECK(!lteDnsMissCheckReg(LTE_DNS_NO_ANSWER, 800));       // budget spent: rebuild now
  CHECK(!lteDnsMissCheckReg(LTE_DNS_PDPDEACT, 9000));       // context gone: rebuild now
  CHECK(lteDnsMissCheckReg(LTE_DNS_UDP_OPEN, 9000));

  { // A. healthy: answers from server 1, fast
    Fake f; f.answers[0] = true;
    uint32_t left = 0;
    CHECK(round1(f, 2, &left) == LTE_DNS_OK);
    CHECK(f.elapsed() < 1500 && f.opens == 1 && f.closes == 2);   // pre-close + final close
    CHECK(left > 13000);
    CHECK(timeoutsInBudget(f));
  }
  { // B. dead context: every command (CGCONTRDP, QICLOSE, QIOPEN, QISENDEX, QIRD) runs its full timeout
    Fake f; f.allHang = true; f.cgOk = true;
    int oc = round1(f);
    CHECK(oc == LTE_DNS_NO_ANSWER || oc == LTE_DNS_NO_SERVER || oc == LTE_DNS_UDP_OPEN);
    CHECK(f.elapsed() <= LTE_DNS_FIRST_CAP_MS + LTE_DNS_CLOSE_MIN_MS);   // 15 s + at most one 1 s close
    CHECK(timeoutsInBudget(f));
    // The old code (ed7451d3) could spend 8 s on each QICLOSE and 10 s on each QIRD.
    for (const Cmd& c : f.log) { if (c.name == "QICLOSE") CHECK(c.timeoutMs <= 2000); }
  }
  { // B2. CGCONTRDP fine, then every QIOPEN hangs: both servers get a share, nothing runs past 15 s (+1 s)
    Fake f; f.openOk[0] = f.openOk[1] = false;
    f.allHang = false;
    int oc = round1(f);
    CHECK(oc == LTE_DNS_UDP_OPEN);
    CHECK(f.opens == 2);
    CHECK(f.elapsed() <= LTE_DNS_FIRST_CAP_MS + LTE_DNS_CLOSE_MIN_MS);
    CHECK(timeoutsInBudget(f));
  }
  { // B3. open OK, send OK, QIRD always empty: the 4 s waits and two attempts per server stop at the cap
    Fake f; f.qirdEmptyMs = 100;
    int oc = round1(f);
    CHECK(oc == LTE_DNS_NO_ANSWER);
    CHECK(f.elapsed() <= LTE_DNS_FIRST_CAP_MS + LTE_DNS_CLOSE_MIN_MS);
    CHECK(f.opens == 2);                                       // each server tried within its share
    CHECK(timeoutsInBudget(f));
  }
  { // B4. QIRD that runs out its timeout on every poll (dead context): its timeout is cut to the server's share
    Fake f; f.qirdEmptyMs = 60000;    // longer than any timeout: the command fails at its timeout
    int oc = round1(f);
    CHECK(oc == LTE_DNS_NO_ANSWER);
    CHECK(f.elapsed() <= LTE_DNS_FIRST_CAP_MS + LTE_DNS_CLOSE_MIN_MS);
    for (const Cmd& c : f.log) { if (c.name == "QIRD") CHECK(c.timeoutMs <= 7500); }   // old code: 10 s
    CHECK(timeoutsInBudget(f));
  }
  { // C. server 1 dead (open hangs its share), server 2 answers inside its share
    Fake f; f.openOk[0] = false; f.answers[1] = true;
    int oc = round1(f);
    CHECK(oc == LTE_DNS_OK);
    CHECK(f.opens == 2);
    CHECK(f.elapsed() <= LTE_DNS_FIRST_CAP_MS);
    CHECK(f.log.size() > 3 && timeoutsInBudget(f));
    // the first QIOPEN was cut to server 1's share (half of what was left), not the old 20 s
    for (const Cmd& c : f.log) { if (c.name == "QIOPEN") { CHECK(c.timeoutMs <= 7500); break; } }
  }
  { // D. CGCONTRDP takes most of the budget (7.9 s of a 9 s round): 1.1 s left, no server is tried at all
    Fake f; f.cap = 9000; f.cgMs = 7900;
    char d1[20], d2[20]; uint32_t l = 0;
    int oc = lteDnsRound(f, f.cap, 2, d1, sizeof(d1), d2, sizeof(d2), &l);
    CHECK(oc == LTE_DNS_NO_ANSWER);
    CHECK(f.opens == 0 && f.sends == 0 && f.reads == 0);
    CHECK(f.elapsed() <= 9000 && l == 1100);
  }
  { // D2. server 1 spends its share, server 2 then gets what is left and is cut to it
    Fake f; f.openOk[0] = false; f.openOk[1] = false;
    char d1[20], d2[20]; uint32_t l = 0;
    lteDnsRound(f, f.cap, 2, d1, sizeof(d1), d2, sizeof(d2), &l);
    uint32_t first = 0, second = 0; int n = 0;
    for (const Cmd& c : f.log) if (c.name == "QIOPEN") { (n++ ? second : first) = c.timeoutMs; }
    CHECK(n == 2 && first >= 7000 && first <= 7500);
    CHECK(second > 0 && second <= 7500);
  }
  { // D3. one DNS server only: its open gets the whole budget, cut to it, and nothing runs past 15 s + 1 s
    struct One : Fake {
      bool networkDns(uint32_t ms, char* d1, size_t c1, char* d2, size_t c2) {
        bool ok = Fake::networkDns(ms, d1, c1, d2, c2); d2[0] = 0; return ok;
      }
    } g;
    g.openOk[0] = false;
    char d1[20], d2[20]; uint32_t l = 0;
    int oc = lteDnsRound(g, g.cap, 2, d1, sizeof(d1), d2, sizeof(d2), &l);
    CHECK(oc == LTE_DNS_UDP_OPEN);
    CHECK(g.opens == 1);
    CHECK(g.elapsed() <= LTE_DNS_FIRST_CAP_MS + LTE_DNS_CLOSE_MIN_MS);
    CHECK(timeoutsInBudget(g));
  }
  { // E. pdpdeact in the middle of the first QIOPEN (t+3000): out at once, no 2nd server, no QICLOSE after
    Fake f; f.openOk[0] = false;
    f.deactAt = (int64_t)f.t0 + 3000;
    int oc = round1(f);
    CHECK(oc == LTE_DNS_PDPDEACT);
    CHECK(f.elapsed() == 3000);
    CHECK(f.opens == 1);
    int closesAfter = 0; bool seen = false;
    for (const Cmd& c : f.log) { if (c.name == "QIOPEN") seen = true; else if (seen && c.name == "QICLOSE") closesAfter++; }
    CHECK(closesAfter == 0);
  }
  { // F. pdpdeact while waiting for the answer (between QIRD polls): out at once
    Fake f; f.qirdEmptyMs = 100;
    f.deactAt = (int64_t)f.t0 + 2000;
    int oc = round1(f);
    CHECK(oc == LTE_DNS_PDPDEACT);
    CHECK(f.elapsed() <= 2200);              // at most the poll in progress
    CHECK(f.opens == 1);
    CHECK(f.log.back().name != "QICLOSE");   // the socket died with the context
  }
  { // G. pdpdeact already there when the round starts: no AT command at all
    Fake f; f.deactSeen = true;
    int oc = round1(f);
    CHECK(oc == LTE_DNS_PDPDEACT);
    CHECK(f.log.empty() && f.elapsed() == 0);
  }
  { // H. pdpdeact during CGCONTRDP
    Fake f; f.deactAt = (int64_t)f.t0 + 40;
    int oc = round1(f);
    CHECK(oc == LTE_DNS_PDPDEACT);
    CHECK(f.log.size() == 1 && f.log[0].name == "CGCONTRDP");
  }
  { // I. CGCONTRDP answers nothing useful (no server): reported as such, quickly
    Fake f; f.cgOk = false; f.cgMs = 200;
    int oc = round1(f);
    CHECK(oc == LTE_DNS_NO_SERVER);
    CHECK(f.opens == 0);
  }
  { // J. server 1 answers on the second query send
    struct Two : Fake {
      int polls = 0;
      int readAnswer(uint32_t ms) {
        note("QIRD", ms); reads++;
        polls++;
        run(ms, 100, true);
        return sends >= 2 ? 1 : 0;
      }
    } g;
    char d1[20], d2[20]; uint32_t l;
    int oc = lteDnsRound(g, g.cap, 2, d1, sizeof(d1), d2, sizeof(d2), &l);
    CHECK(oc == LTE_DNS_OK && g.sends == 2 && g.opens == 1);
    CHECK(g.elapsed() >= LTE_DNS_RECV_WAIT_MS);   // waited the 4 s for the first send
    CHECK(g.elapsed() <= LTE_DNS_FIRST_CAP_MS);
  }
  if (fails) return 1;
  printf("ok dns lookup\n");
  return 0;
}

