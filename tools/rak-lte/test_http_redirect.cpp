// Host checks for HTTP redirect parsing. No Arduino.
#include "HttpRedirect.h"

#include <stdio.h>
#include <string.h>

static int gFail = 0;

static void expect(const char* name, int ok) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) gFail++;
}

static void fill(char* dst, size_t n, char c) {
  for (size_t i = 0; i < n; i++) dst[i] = c;
  dst[n] = 0;
}

int main() {
  const char* msg =
      "HTTP/1.1 302 Found\r\n"
      "Content-Type: text/plain\r\n"
      "LoCaTiOn: https://release-assets.githubusercontent.com/a/b\r\n"
      "X-Ignored: 1\r\n"
      "\r\n"
      "gone\r\n";
  HttpParsed p;
  expect("parse 302", httpParseResponse(msg, strlen(msg), &p) && p.saw_status && p.status == 302 && p.has_location &&
                          strcmp(p.location, "https://release-assets.githubusercontent.com/a/b") == 0);

  const char* fold =
      "HTTP/1.0 301 Moved\n"
      "Location: https://example.com/aa\n"
      " bb\n"
      "\n";
  expect("obs fold", httpParseResponse(fold, strlen(fold), &p) && p.status == 301 &&
                         strcmp(p.location, "https://example.com/aa bb") == 0);

  const char* first =
      "HTTP/1.1 302 X\r\n"
      "Location: https://example.com/one\r\n"
      "Location: https://example.com/two\r\n"
      "\r\n";
  expect("first location wins", httpParseResponse(first, strlen(first), &p) &&
                                    strcmp(p.location, "https://example.com/one") == 0);

  HttpDecision d;
  const char* base = "https://github.com/owner/repo/releases/latest/download/rak-lte.manifest";
  httpDecideRedirect(302, "https://example.com/x", true, base, 0, &d);
  expect("absolute https", d.act == HTTP_ACT_FOLLOW && strcmp(d.next, "https://example.com/x") == 0);

  httpDecideRedirect(302, "http://example.com/x", true, base, 0, &d);
  expect("http refused", d.act == HTTP_ACT_FAIL && d.err && strcmp(d.err, "scheme") == 0);

  httpDecideRedirect(302, "/owner/repo/x", true, base, 0, &d);
  expect("path absolute", d.act == HTTP_ACT_FOLLOW && strcmp(d.next, "https://github.com/owner/repo/x") == 0);

  httpDecideRedirect(302, "other.bin", true, base, 0, &d);
  expect("relative", d.act == HTTP_ACT_FOLLOW &&
                         strcmp(d.next, "https://github.com/owner/repo/releases/latest/download/other.bin") == 0);

  httpDecideRedirect(302, "../y", true, "https://github.com/owner/repo/a/b", 0, &d);
  expect("dotdot", d.act == HTTP_ACT_FOLLOW && strcmp(d.next, "https://github.com/owner/repo/y") == 0);

  httpDecideRedirect(302, "//cdn.example/q", true, base, 0, &d);
  expect("protocol relative", d.act == HTTP_ACT_FOLLOW && strcmp(d.next, "https://cdn.example/q") == 0);

  httpDecideRedirect(302, "https://example.com/a#frag", true, base, 0, &d);
  expect("fragment stripped", d.act == HTTP_ACT_FOLLOW && strcmp(d.next, "https://example.com/a") == 0);

  for (int code = 301; code <= 308; code++) {
    int follow = (code == 301 || code == 302 || code == 303 || code == 307 || code == 308);
    httpDecideRedirect(code, "https://example.com/z", true, base, 0, &d);
    if (follow) {
      if (d.act != HTTP_ACT_FOLLOW) expect("follow code", 0);
    } else if (d.act != HTTP_ACT_FAIL) {
      expect("other code", 0);
    }
  }
  expect("status codes classified", gFail == 0);

  httpDecideRedirect(200, nullptr, false, base, 0, &d);
  expect("200 done", d.act == HTTP_ACT_DONE);
  httpDecideRedirect(204, nullptr, false, base, 0, &d);
  expect("204 done", d.act == HTTP_ACT_DONE);
  httpDecideRedirect(404, "https://example.com/z", true, base, 0, &d);
  expect("404 fail", d.act == HTTP_ACT_FAIL && strcmp(d.err, "http") == 0);

  httpDecideRedirect(302, "https://example.com/z", true, base, 3, &d);
  expect("fourth hop", d.act == HTTP_ACT_FAIL && strcmp(d.err, "hops") == 0);
  httpDecideRedirect(308, "https://example.com/z", true, base, 2, &d);
  expect("third hop still followed", d.act == HTTP_ACT_FOLLOW);

  char longu[1600];
  memcpy(longu, "https://release-assets.githubusercontent.com/", 45);
  fill(longu + 45, 1500 - 45, 'a');
  expect("1.5kb url ok", httpUrlOk(longu) && strlen(longu) == 1500);
  httpDecideRedirect(302, longu, true, base, 0, &d);
  expect("1.5kb followed", d.act == HTTP_ACT_FOLLOW && strcmp(d.next, longu) == 0);

  char too[2200];
  memcpy(too, "https://example.com/", 20);
  fill(too + 20, 2100, 'b');
  expect("over 2048 rejected", !httpUrlOk(too) && strlen(too) > 2048);
  httpDecideRedirect(302, too, true, base, 0, &d);
  expect("over 2048 decision", d.act == HTTP_ACT_FAIL && d.err && strcmp(d.err, "url") == 0);

  char edge[HTTP_URL_MAX + 1];
  memcpy(edge, "https://example.com/", 20);
  fill(edge + 20, HTTP_URL_MAX - 20, 'c');
  expect("2048 inclusive", httpUrlOk(edge) && strlen(edge) == HTTP_URL_MAX);

  char host[80];
  char path[80];
  expect("split", httpSplitHttps("https://example.com/a/b?x=1", host, sizeof(host), path, sizeof(path)) &&
                      strcmp(host, "example.com") == 0 && strcmp(path, "/a/b?x=1") == 0);

  const char* wrapped =
      "HTTP/1.1 200 OK\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n"
      "board=abc\n";
  char body[64];
  expect("payload body", httpPayloadBody(wrapped, strlen(wrapped), body, sizeof(body)) && strcmp(body, "board=abc") == 0);
  expect("no status is body", httpPayloadBody("board=abc\n", 10, body, sizeof(body)) && strcmp(body, "board=abc\n") == 0);

  return gFail ? 1 : 0;
}
