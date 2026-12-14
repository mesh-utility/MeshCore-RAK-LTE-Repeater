#pragma once

// HTTP response-header parse and redirect decision. C++11, no Arduino.
// Host-tested. The firmware follows at most 3 redirects, https only.

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

// Longest URL the firmware will follow, not counting the NUL.
// The live buffer is HTTP_URL_MAX + 1 bytes.
#define HTTP_URL_MAX 2048

struct HttpParsed {
  int status;
  bool saw_status;
  bool has_location;
  char location[HTTP_URL_MAX + 1];
};

// Status line plus Location (header name case-insensitive). CRLF or LF.
// Obs-fold (a continuation line that starts with SP or HTAB) is joined.
// location is the raw header value, trimmed, not resolved.
// A value longer than HTTP_URL_MAX sets has_location false and returns false
// only when a Location was present and did not fit; otherwise returns true.
bool httpParseResponse(const char* text, size_t len, HttpParsed* out);

// https, length 12..HTTP_URL_MAX, no space, quote, or control byte.
bool httpUrlOk(const char* url);

enum HttpAct : uint8_t { HTTP_ACT_DONE = 0, HTTP_ACT_FOLLOW = 1, HTTP_ACT_FAIL = 2 };

struct HttpDecision {
  HttpAct act;
  const char* err;  // "http", "scheme", "url", "hops", "redirect", or null
  char next[HTTP_URL_MAX + 1];
};

// hopsFollowed is how many redirects have already been taken (0 on the first
// response). A 301/302/303/307/308 when hopsFollowed >= 3 fails with "hops".
// 200 is DONE. Anything else is FAIL "http". http is refused. Relative
// Location is resolved against currentUrl.
void httpDecideRedirect(int status, const char* location, bool hasLocation,
                        const char* currentUrl, int hopsFollowed, HttpDecision* out);

// Split https://host[:port]/path?query into host and path (path includes the
// leading slash and the query). Returns false if url is not httpUrlOk.
bool httpSplitHttps(const char* url, char* host, size_t hostCap, char* path, size_t pathCap);

// Body after the header block. If text has no HTTP status line, the whole
// text is copied. Returns false if it does not fit. `out` may alias `text`.
bool httpPayloadBody(const char* text, size_t len, char* out, size_t cap);

// One BSS stage for the firmware. Redirect resolution uses it as scratch, and
// the OTA job uses it as the AT-response snapshot. Those two uses do not
// overlap. Host tests may ignore it.
char* httpStageBuf();
size_t httpStageCap();

// Shared parse/decision objects so check-in and OTA do not each keep a 2 KB
// Location and a 2 KB next URL. Not re-entrant.
HttpParsed* httpParsedScratch();
HttpDecision* httpDecisionScratch();
