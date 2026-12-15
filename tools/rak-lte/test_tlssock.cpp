#include "TlsSock.h"
#include <stdio.h>
#include <string.h>
static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
int main() {
  uint8_t q[300];
  int n = tsDnsBuildQuery(q, sizeof(q), "lte-portal.mesh-utility.org", 0x1234);
  CHECK(n == 12 + 29 + 4);
  CHECK(q[12] == 10 && memcmp(q + 13, "lte-portal", 10) == 0);
  { uint8_t z[300]; CHECK(tsDnsBuildQuery(z, sizeof(z), "", 1) < 0); CHECK(tsDnsBuildQuery(z, sizeof(z), "a..b", 1) < 0); }
  // Reply: question + CNAME + A
  uint8_t r[200];
  memcpy(r, q, n);
  r[2] = 0x81; r[3] = 0x80; r[7] = 2;
  int o = n;
  uint8_t cname[] = {0xC0, 0x0C, 0, 5, 0, 1, 0, 0, 0, 60, 0, 4, 1, 'x', 0xC0, 0x0C};
  memcpy(r + o, cname, sizeof(cname)); o += sizeof(cname);
  uint8_t a[] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 104, 21, 3, 7};
  memcpy(r + o, a, sizeof(a)); o += sizeof(a);
  char ip[20];
  CHECK(tsDnsParseA(r, o, 0x1234, ip, sizeof(ip)) && strcmp(ip, "104.21.3.7") == 0);
  CHECK(!tsDnsParseA(r, o, 0x1235, ip, sizeof(ip)));
  CHECK(!tsDnsParseA(r, o - 3, 0x1234, ip, sizeof(ip)));
  r[3] = 0x83;  // NXDOMAIN
  CHECK(!tsDnsParseA(r, o, 0x1234, ip, sizeof(ip)));
  const char* h1 = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\ncontent-length: 5\r\n\r\nhel";
  CHECK(tsHttpStatus(h1, strlen(h1)) == 200);
  CHECK(tsHttpComplete(h1, strlen(h1)) == 0);
  const char* h2 = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello";
  CHECK(tsHttpComplete(h2, strlen(h2)) == 1);
  CHECK(tsHttpBodyOffset(h2, strlen(h2)) == 38);
  char loc[64];
  const char* h3 = "HTTP/1.1 302 Found\r\nLocation: https://x.example/a?b=1\r\nContent-Length: 0\r\n\r\n";
  CHECK(tsHttpStatus(h3, strlen(h3)) == 302 && tsHttpComplete(h3, strlen(h3)) == 1);
  CHECK(tsHttpHeader(h3, strlen(h3), "location", loc, sizeof(loc)) && strcmp(loc, "https://x.example/a?b=1") == 0);
  char ch[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n";
  CHECK(tsHttpComplete(ch, strlen(ch)) == 1);
  size_t nl = tsHttpDechunk(ch, strlen(ch));
  int bo = tsHttpBodyOffset(ch, nl);
  CHECK(bo > 0 && strcmp(ch + bo, "abcde") == 0);
  const char* h4 = "HTTP/1.0 200 OK\r\nServer: x\r\n\r\nbody until close";
  CHECK(tsHttpComplete(h4, strlen(h4)) == 0);
  char req[] = "POST /ingest/x HTTP/1.1\r\nHost: h\r\n\r\nHTTP/1.1 ";
  tsReqTo10(req, strlen(req));
  CHECK(strncmp(req, "POST /ingest/x HTTP/1.0\r\n", 25) == 0);
  CHECK(strstr(req + 25, "HTTP/1.1") != nullptr);
  CHECK(tsHttpStatus("garbage here", 12) == -1);
  printf(fails ? "FAILED %d\n" : "PASS test_tlssock\n", fails);
  return fails ? 1 : 0;
}
