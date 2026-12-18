/* check.c - module loading, symbol tables, type resolution, constants */
#include "hk.h"
#include <libgen.h>

Options opts = {.checked = true, .bounds = true};

/* ------------------------------------------------------------------- map */

static unsigned hash_str(const char *s) {
  unsigned h = 2166136261u;
  for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
  return h;
}

void *map_get(Map *m, const char *k) {
  if (!m->cap) return NULL;
  for (unsigned i = hash_str(k) & (unsigned)(m->cap - 1);; i = (i + 1) & (unsigned)(m->cap - 1)) {
    if (!m->e[i].k) return NULL;
    if (!strcmp(m->e[i].k, k)) return m->e[i].v;
  }
}

static void map_grow(Map *m) {
  MapEnt *old = m->e;
  int oldcap = m->cap;
  m->cap = oldcap ? oldcap * 2 : 16;
  m->e = xcalloc(sizeof(MapEnt) * (size_t)m->cap);
  m->n = 0;
  for (int i = 0; i < oldcap; i++)
    if (old[i].k) map_put(m, old[i].k, old[i].v);
  free(old);
}

void map_put(Map *m, const char *k, void *v) {
  if ((m->n + 1) * 10 > m->cap * 7) map_grow(m);
  for (unsigned i = hash_str(k) & (unsigned)(m->cap - 1);; i = (i + 1) & (unsigned)(m->cap - 1)) {
    if (!m->e[i].k) { m->e[i].k = k; m->e[i].v = v; m->n++; return; }
    if (!strcmp(m->e[i].k, k)) { m->e[i].v = v; return; }
  }
}
