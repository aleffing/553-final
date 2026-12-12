// Detail service: restaurant details keyed by name (services/detail.go).
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "http_util.h"
#include "welp.h"

struct Detail {
  char name[64];
  char location[96];
  char style[48];
  int32_t capacity;
};
static Detail g_details[kMaxDetails];
static int g_count = 0;  // entries are never deleted, so [0, g_count) are in use

static Detail* findDetail(const char* name, bool create) {
  for (int i = 0; i < g_count; i++)
    if (strcmp(g_details[i].name, name) == 0) return &g_details[i];
  if (!create || g_count == kMaxDetails) return nullptr;
  Detail* d = &g_details[g_count++];
  strlcpy(d->name, name, sizeof(d->name));
  return d;
}

int postDetail(httpd_req_t* req) {
  char q[kQueryMax], name[64], location[96], style[48];
  int32_t capacity;
  readQuery(req, q, sizeof(q));
  if (!getParam(q, "restaurant_name", name, sizeof(name)) ||
      !getParam(q, "location", location, sizeof(location)) ||
      !getParam(q, "style", style, sizeof(style)) || !getInt(q, "capacity", &capacity))
    return sendMalformed(req);

  Detail* d = findDetail(name, true);
  if (!d) return sendError(req, 500, "table full");
  strlcpy(d->location, location, sizeof(d->location));
  strlcpy(d->style, style, sizeof(d->style));
  d->capacity = capacity;
  return sendJson(req, "{\"status\":true}\n");
}

int getDetail(httpd_req_t* req) {
  char q[kQueryMax], name[64];
  readQuery(req, q, sizeof(q));
  if (!getParam(q, "restaurant_name", name, sizeof(name))) return sendMalformed(req);

  Detail* d = findDetail(name, false);
  if (!d) return sendNotFound(req);

  char en[2 * sizeof(d->name)], el[2 * sizeof(d->location)], es[2 * sizeof(d->style)];
  jsonEscape(d->name, en, sizeof(en));
  jsonEscape(d->location, el, sizeof(el));
  jsonEscape(d->style, es, sizeof(es));
  char body[512];
  snprintf(body, sizeof(body),
           "{\"restaurant_name\":\"%s\",\"location\":\"%s\",\"style\":\"%s\",\"capacity\":%ld}\n",
           en, el, es, (long)d->capacity);
  return sendJson(req, body);
}
