#include "http_util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

int sendBody(httpd_req_t* req, int status, const char* type, const char* body, size_t len) {
  httpd_resp_set_status(req, status == 200   ? "200 OK"
                             : status == 400 ? "400 Bad Request"
                                             : "500 Internal Server Error");
  httpd_resp_set_type(req, type);
  return httpd_resp_send(req, body, len) == ESP_OK ? status : -1;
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
