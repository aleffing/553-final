#include "http_util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"  // NODE_ID for the X-Node header

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Decodes '+' and %XX into out.
static void urlDecode(const char* in, char* out, size_t out_len) {
  size_t o = 0;
  for (size_t i = 0; in[i] && o + 1 < out_len; i++) {
    if (in[i] == '+') {
      out[o++] = ' ';
    } else if (in[i] == '%' && hexVal(in[i + 1]) >= 0 && hexVal(in[i + 2]) >= 0) {
      out[o++] = (char)(hexVal(in[i + 1]) * 16 + hexVal(in[i + 2]));
      i += 2;
    } else {
      out[o++] = in[i];
    }
  }
  out[o] = '\0';
}

void readQuery(httpd_req_t* req, char* buf, size_t len) {
  buf[0] = '\0';
  size_t qlen = httpd_req_get_url_query_len(req);
  if (qlen == 0 || qlen + 1 > len || httpd_req_get_url_query_str(req, buf, len) != ESP_OK)
    buf[0] = '\0';
}

bool getParam(const char* query, const char* key, char* out, size_t out_len) {
  char raw[kQueryMax];
  if (httpd_query_key_value(query, key, raw, sizeof(raw)) != ESP_OK) return false;
  urlDecode(raw, out, out_len);
  return out[0] != '\0';
}

bool getInt(const char* query, const char* key, int32_t* out) {
  char val[24];
  if (!getParam(query, key, val, sizeof(val))) return false;
  char* end;
  errno = 0;
  long v = strtol(val, &end, 10);
  if (*end != '\0' || errno == ERANGE) return false;
  *out = (int32_t)v;
  return true;
}

void jsonEscape(const char* in, char* out, size_t out_len) {
  size_t o = 0;
  for (size_t i = 0; in[i] && o + 7 < out_len; i++) {
    unsigned char c = (unsigned char)in[i];
    if (c == '"' || c == '\\') {
      out[o++] = '\\';
      out[o++] = (char)c;
    } else if (c < 0x20) {
      o += snprintf(out + o, out_len - o, "\\u%04x", c);
    } else {
      out[o++] = (char)c;
    }
  }
  out[o] = '\0';
}

// Writes all of buf to the client (httpd_send may write only part of it).
static bool sendAll(httpd_req_t* req, const char* buf, size_t len) {
  while (len > 0) {
    int n = httpd_send(req, buf, len);
    if (n <= 0) return false;
    buf += n;
    len -= (size_t)n;
  }
  return true;
}

// Sends status line, headers and body in ONE write. httpd_resp_send() writes the
// headers and the body separately; a relay in between (the Windows port forward)
// then forwards two pieces, and Nagle + delayed ACK hold the second back ~40 ms.
int sendBody(httpd_req_t* req, int status, const char* type, const char* body, size_t len) {
  static char out[4096];  // static: httpd is single-threaded, keeps the stack small
  const char* reason = status == 200   ? "OK"
                       : status == 400 ? "Bad Request"
                                       : "Internal Server Error";
  int h = snprintf(out, sizeof(out),
                   "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nX-Node: %s\r\n\r\n",
                   status, reason, type, (unsigned)len, NODE_ID);
  if (h < 0 || (size_t)h >= sizeof(out)) return -1;

  bool ok;
  if ((size_t)h + len <= sizeof(out)) {
    memcpy(out + h, body, len);
    ok = sendAll(req, out, (size_t)h + len);
  } else {  // larger than the buffer (only a very full /stats): two writes
    ok = sendAll(req, out, (size_t)h) && sendAll(req, body, len);
  }
  return ok ? status : -1;
}

int sendJson(httpd_req_t* req, const char* body) {
  return sendBody(req, 200, "application/json", body, strlen(body));
}

int sendError(httpd_req_t* req, int status, const char* msg) {
  char body[160];
  int n = snprintf(body, sizeof(body), "%s\n", msg);
  return sendBody(req, status, "text/plain; charset=utf-8", body, (size_t)n);
}

int sendMalformed(httpd_req_t* req) {
  const char* q = strchr(req->uri, '?');
  int path_len = q ? (int)(q - req->uri) : (int)strlen(req->uri);
  char msg[96];
  snprintf(msg, sizeof(msg), "Malformed request to `%.*s` endpoint!", path_len, req->uri);
  return sendError(req, 400, msg);
}

int sendNotFound(httpd_req_t* req) {
  return sendError(req, 500,
                   "rpc error: code = NotFound desc = Item does not exist in cache or database");
}
