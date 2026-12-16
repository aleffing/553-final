// Query parsing and response helpers shared by all handlers.
//
// Every handler returns the HTTP status it sent (200, 400, 500), or -1 if the
// send itself failed; main.cpp's dispatcher uses that for the error counters.
#pragma once
#include <esp_http_server.h>
#include <stddef.h>
#include <stdint.h>

static const size_t kQueryMax = 512;  // esp_http_server's default max URI length

// Copies the query string into buf (empty string if there is none).
void readQuery(httpd_req_t* req, char* buf, size_t len);
// URL-decodes one parameter. False if missing or empty (like Go's Query().Get() == "").
bool getParam(const char* query, const char* key, char* out, size_t out_len);
// Parses an integer parameter strictly, like Go's strconv.Atoi.
bool getInt(const char* query, const char* key, int32_t* out);
// Escapes a string for use inside JSON quotes.
void jsonEscape(const char* in, char* out, size_t out_len);

// Writes all of buf to the client. False if the connection failed.
bool sendAll(httpd_req_t* req, const char* buf, size_t len);
// Sends the whole response (status line, headers incl. X-Node, body) in one write.
int sendBody(httpd_req_t* req, int status, const char* type, const char* body, size_t len);
// 200 + JSON. Bodies end in "\n", like Go's json.Encoder.
int sendJson(httpd_req_t* req, const char* body);
// Plain-text error, formatted like Go's http.Error.
int sendError(httpd_req_t* req, int status, const char* msg);
// 400 "Malformed request to `/<endpoint>` endpoint!" (the Lab 2 frontend's message).
int sendMalformed(httpd_req_t* req);
// 500 with the gRPC NotFound text the Lab 2 frontend returns on a lookup miss.
int sendNotFound(httpd_req_t* req);
