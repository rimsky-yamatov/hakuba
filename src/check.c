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

/* --------------------------------------------------------- module loading */

static Map loaded; /* key -> Mod */

static const char *std_lookup(const char *name) {
  if (opts.std_dir) {
    char *path = xasprintf("%s/%s.hkb", opts.std_dir, name);
    char *src = read_file(path, NULL);
    if (src) return src;
  }
  for (const StdSource *s = std_sources; s->name; s++)
    if (!strcmp(s->name, name)) return s->src;
  return NULL;
}

static const char *path_stem(const char *path) {
  const char *b = strrchr(path, '/');
  b = b ? b + 1 : path;
  const char *dot = strrchr(b, '.');
  return xstrndup(b, dot ? (size_t)(dot - b) : strlen(b));
}

static Mod *load_one(const char *key, const char *file, const char *src, bool root, ModVec *order);

static Mod *import_module(Mod *from, Decl *imp, ModVec *order) {
  const char *path = imp->path;
  if (!strncmp(path, "std/", 4)) {
    const char *name = path + 4;
    const char *key = xasprintf("std/%s", name);
    Mod *m = map_get(&loaded, key);
    if (m) return m;
    const char *src = std_lookup(name);
    if (!src) hk_error(imp->loc, "no standard library module '%s'", path);
    return load_one(key, xasprintf("<std>/%s.hkb", name), src, false, order);
  }
  char *dir = xstrdup(from->u->file);
  dir = dirname(dir);
  const char *rel = strstr(path, ".hkb") ? path : xasprintf("%s.hkb", path);
  char *file = xasprintf("%s/%s", dir, rel);
  char *rp = realpath(file, NULL);
  const char *key = rp ? rp : file;
  Mod *m = map_get(&loaded, key);
  if (m) {
    if (!m->u) hk_error(imp->loc, "import cycle through '%s'", path);
    return m;
  }
  char *src = read_file(file, NULL);
  if (!src) hk_error(imp->loc, "cannot read imported file '%s'", file);
  return load_one(key, file, src, false, order);
}

static Mod *load_one(const char *key, const char *file, const char *src, bool root, ModVec *order) {
  Mod *m = xcalloc(sizeof *m);
  m->key = key;
  m->root = root;
  m->name = path_stem(file);
  map_put(&loaded, key, m); /* registered before parsing imports: m->u == NULL marks "in progress" */
  Unit *u = parse_unit(file, src, m->name);
  for (int i = 0; i < u->decls.n; i++) {
    Decl *d = u->decls.p[i];
    if (d->k != D_IMPORT) continue;
    m->u = u; /* needed by import_module for relative paths */
    Mod *dep = import_module(m, d, order);
    m->u = NULL;
    Sym *s = xcalloc(sizeof *s);
    s->k = SYM_MODULE;
    s->mod = dep;
    s->name = d->alias ? d->alias : dep->name;
    s->decl = d;
    s->state = 2;
    if (map_get(&m->imports, s->name)) hk_error(d->loc, "module '%s' imported twice", s->name);
    map_put(&m->imports, s->name, s);
  }
  m->u = u;
  VEC_PUSH(*order, m);
  return m;
}

Mod *load_program(const char *file, ModVec *order) {
  char *src = read_file(file, NULL);
  if (!src) hk_error((Loc){0}, "cannot read '%s'", file);
  char *rp = realpath(file, NULL);
  return load_one(rp ? rp : file, file, src, true, order);
}
