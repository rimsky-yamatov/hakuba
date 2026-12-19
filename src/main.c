/* main.c - the hakuba command line driver */
#include "hk.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__aarch64__)
#define HOST_TARGET "aarch64-linux"
#elif defined(__riscv)
#define HOST_TARGET "riscv64-linux"
#else
#define HOST_TARGET "x86_64-linux"
#endif

static void usage(FILE *f) {
  fprintf(f,
          "hakuba %s - a small systems language on the Raicho IR\n"
          "\n"
          "usage:\n"
          "  hakuba build FILE.hkb [options]   compile to an executable (default), object or IR\n"
          "  hakuba run   FILE.hkb [options]   build, then run the program\n"
          "  hakuba check FILE.hkb             type-check and verify only\n"
          "  hakuba version\n"
          "\n"
          "options:\n"
          "  -o FILE            output file (default: FILE without extension)\n"
          "  -t TARGET          x86_64-linux, aarch64-linux, riscv64-linux, x86_64-windows,\n"
          "                     x86_64-macos, aarch64-macos, ...   (default: %s)\n"
          "  --emit KIND        exe | obj | rcht | rchb  (default: exe)\n"
          "  -P PRESET          optimisation pipeline: O0, FAST, FULL (default FULL)\n"
          "  --interp           run: use the reference interpreter (detects undefined behaviour;\n"
          "                     program output is not shown)\n"
          "  --no-overflow-check  wrap on integer overflow instead of trapping\n"
          "  --no-bounds-check    do not check array and slice indices\n"
          "  --link FILE        link another module in: .hkb is not allowed here, but .c (compiled\n"
          "                     with rcc), .rchb and .rcht files are. Repeatable.\n"
          "  --kernel           freestanding object flags (no unwind, no debug info)\n"
          "  -g0                no debug line tables\n"
          "  --std DIR          read the standard library from DIR\n"
          "  --                 run: pass the remaining arguments to the program\n",
          HK_VERSION, HOST_TARGET);
}

static int write_cb(void *ctx, const void *d, size_t n) { return fwrite(d, 1, n, (FILE *)ctx) != n; }

static void print_diags(const char *file, rch_diag_list *dl) {
  if (!dl) return;
  bool verbose = getenv("HAKUBA_VERBOSE") != NULL;
  for (size_t i = 0; i < rch_v1_diag_count(dl); i++) {
    /* warnings are dead code the optimiser removes; show them on request */
    if (rch_v1_diag_severity(dl, i) != RCH_SEV_ERROR && !verbose) continue;
    uint32_t line = rch_v1_diag_line(dl, i);
    fprintf(stderr, "%s:", file);
    if (line) fprintf(stderr, "%u:%u:", line, rch_v1_diag_col(dl, i));
    fprintf(stderr, " %s %s: %s\n", rch_v1_diag_severity(dl, i) == RCH_SEV_ERROR ? "error" : "warning",
            rch_v1_diag_code(dl, i), rch_v1_diag_message(dl, i));
  }
}

#define MAX_LINKS 64

typedef struct Cli {
  const char *cmd, *in, *out, *target, *preset, *emit, *fmt;
  const char *links[MAX_LINKS];
  int nlinks;
  bool interp;
  unsigned copts;
  int prog_argc;
  char **prog_argv;
} Cli;

static char *default_out(const char *in, const char *ext) {
  const char *b = strrchr(in, '/');
  b = b ? b + 1 : in;
  const char *dot = strrchr(b, '.');
  return xasprintf("%.*s%s", (int)(dot ? dot - b : (long)strlen(b)), b, ext);
}

static rch_module *compile_source(const char *file) {
  types_init();
  ModVec mods = {0};
  load_program(file, &mods);
  rch_module *m = gen_program(&mods);
  rch_diag_list *dl = NULL;
  rch_status st = rch_v1_verify(m, RCH_VERIFY_FULL, &dl);
  print_diags(file, dl);
  rch_v1_diag_free(dl);
  if (st != RCH_OK) {
    fprintf(stderr, "hakuba: internal error: the generated IR does not verify\n");
    exit(3);
  }
  return m;
}

static int emit_ir(rch_module *m, const char *out, bool binary) {
  FILE *f = (!out || !strcmp(out, "-")) ? stdout : fopen(out, "wb");
  if (!f) { fprintf(stderr, "hakuba: cannot write %s\n", out); return 1; }
  rch_status st = binary ? rch_v1_module_write(m, write_cb, f) : rch_v1_text_print(m, write_cb, f);
  if (f != stdout) fclose(f);
  return st == RCH_OK ? 0 : 1;
}

/* The interpreter keeps its own memory regions, so pointer arguments are not
 * host addresses: output cannot be forwarded. rt_write only reports success. */
static uint64_t ext_write(void *ctx, const uint64_t *a, size_t n) {
  (void)ctx;
  return n >= 3 ? a[2] : 0;
}

static int run_interp(rch_module *m, Cli *c) {
  (void)c;
  rch_interp *it = rch_v1_interp_new(m);
  if (!it) { fprintf(stderr, "hakuba: cannot create the interpreter\n"); return 1; }
  rch_v1_interp_set_extern(it, "rt_write", ext_write, NULL);
  rch_run_result r;
  int rc = 0;
  if (rch_v1_interp_run(it, "main", NULL, 0, &r) != RCH_OK) { fprintf(stderr, "hakuba: run failed\n"); rc = 1; }
  else if (r.kind == RCH_RUN_OK) rc = (int)(r.value & 0xff);
  else if (r.kind == RCH_RUN_TRAP) { fprintf(stderr, "hakuba: trap 0x%x\n", r.trap_code); rc = 132; }
  else { fprintf(stderr, "hakuba: undefined behaviour detected: %s\n", r.reason); rc = 134; }
  rch_v1_interp_free(it);
  return rc;
}

static int build_native(rch_module *m, Cli *c, const char *out, bool exe) {
  rch_target *t = rch_v1_target_get(c->target);
  if (!t) { fprintf(stderr, "hakuba: unsupported target '%s'\n", c->target); return 2; }
  rch_pipeline *p = rch_v1_pipeline_parse(c->preset);
  if (!p) { fprintf(stderr, "hakuba: bad pipeline preset '%s'\n", c->preset); return 2; }
  const char *fmt = c->fmt;
  if (!fmt) fmt = strstr(c->target, "windows") || strstr(c->target, "mingw") ? "pe" : strstr(c->target, "macos") || strstr(c->target, "darwin") ? "macho" : "elf";
  int format = !strcmp(fmt, "elf") ? RCH_EXE_ELF : !strcmp(fmt, "pe") ? RCH_EXE_PE : !strcmp(fmt, "macho") ? RCH_EXE_MACHO : -1;
  if (exe && format < 0) { fprintf(stderr, "hakuba: unknown executable format '%s'\n", fmt); return 2; }
  rch_obj *o = NULL;
  rch_diag_list *dl = NULL;
  rch_status st = rch_v1_compile_ex(m, t, p, RCH_RA_FAST, c->copts, &o, &dl);
  print_diags(c->in, dl);
  rch_v1_diag_free(dl);
  rch_v1_pipeline_free(p);
  if (st != RCH_OK) { fprintf(stderr, "hakuba: code generation failed (%d)\n", (int)st); return 1; }
  int rc = 0;
  FILE *f = (!out || !strcmp(out, "-")) ? stdout : fopen(out, "wb");
  if (!f) { fprintf(stderr, "hakuba: cannot write %s\n", out); rch_v1_obj_free(o); return 1; }
  if (exe) {
    char err[256] = "";
    st = rch_v1_obj_write_exe(o, format, NULL, write_cb, f, err, sizeof err);
    if (st != RCH_OK) { fprintf(stderr, "hakuba: link failed: %s\n", err[0] ? err : "error"); rc = 1; }
  } else if (rch_v1_obj_write(o, write_cb, f) != RCH_OK) rc = 1;
  if (f != stdout) fclose(f);
  if (rc == 0 && exe && out && strcmp(out, "-") && format != RCH_EXE_PE) chmod(out, 0755);
  rch_v1_obj_free(o);
  return rc;
}

static bool has_suffix(const char *s, const char *suf) {
  size_t a = strlen(s), b = strlen(suf);
  return a >= b && !strcmp(s + a - b, suf);
}

/* Finds the rcc binary: $HAKUBA_RCC, next to this executable, in the submodule, or on PATH. */
static char *find_rcc(const char *argv0) {
  const char *env = getenv("HAKUBA_RCC");
  if (env) return xstrdup(env);
  char self[4096];
  ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
  if (n > 0) {
    self[n] = 0;
    char *slash = strrchr(self, '/');
    if (slash) {
      *slash = 0;
      const char *rel[] = {"%s/rcc", "%s/../third_party/rcc/build/rcc"};
      for (int i = 0; i < 2; i++) {
        char *cand = xasprintf(rel[i], self);
        if (access(cand, X_OK) == 0) return cand;
      }
    }
  }
  (void)argv0;
  return xstrdup("rcc");
}

static rch_module *load_ir_file(const char *path, bool text) {
  size_t len;
  char *buf = read_file(path, &len);
  if (!buf) { fprintf(stderr, "hakuba: cannot read %s\n", path); exit(1); }
  rch_diag_list *dl = NULL;
  rch_module *m = text ? rch_v1_text_parse(rch_host_default(), buf, len, &dl)
                       : rch_v1_module_load_ex(rch_host_default(), buf, len, &dl);
  if (!m) {
    print_diags(path, dl);
    fprintf(stderr, "hakuba: cannot load %s\n", path);
    exit(1);
  }
  rch_v1_diag_free(dl);
  return m;
}

/* Brings in every --link input and merges it with the Hakuba module. */
static rch_module *link_inputs(rch_module *m, Cli *c, const char *argv0) {
  if (!c->nlinks) return m;
  rch_module *mods[MAX_LINKS + 1];
  int n = 0;
  mods[n++] = m;
  for (int i = 0; i < c->nlinks; i++) {
    const char *f = c->links[i];
    if (has_suffix(f, ".c")) {
      char tmpl[] = "/tmp/hakuba-c-XXXXXX";
      int fd = mkstemp(tmpl);
      if (fd < 0) { perror("hakuba: mkstemp"); exit(1); }
      close(fd);
      char *rcc = find_rcc(argv0);
      char *cmd = xasprintf("\"%s\" -c \"%s\" -emit-rchb -o \"%s\"", rcc, f, tmpl);
      if (system(cmd) != 0) {
        fprintf(stderr, "hakuba: rcc failed on %s (set HAKUBA_RCC, or build third_party/rcc)\n", f);
        unlink(tmpl);
        exit(1);
      }
      mods[n++] = load_ir_file(tmpl, false);
      unlink(tmpl);
    } else if (has_suffix(f, ".rchb")) {
      mods[n++] = load_ir_file(f, false);
    } else if (has_suffix(f, ".rcht")) {
      mods[n++] = load_ir_file(f, true);
    } else {
      fprintf(stderr, "hakuba: don't know how to link %s (expected .c, .rchb or .rcht)\n", f);
      exit(2);
    }
  }
  rch_module *out = NULL;
  rch_diag_list *dl = NULL;
  if (rch_v1_link_modules(mods, (size_t)n, &out, &dl) != RCH_OK) {
    for (size_t k = 0; dl && k < rch_v1_diag_count(dl); k++)
      fprintf(stderr, "link: %s: %s\n", rch_v1_diag_code(dl, k), rch_v1_diag_message(dl, k));
    rch_v1_diag_free(dl);
    exit(1);
  }
  rch_v1_diag_free(dl);
  for (int k = 0; k < n; k++) rch_v1_module_free(mods[k]);
  return out;
}

int main(int argc, char **argv) {
  Cli c = {0};
  c.target = HOST_TARGET;
  c.preset = "FULL";
  c.emit = "exe";
  c.copts = RCH_OPT_PIC;
  if (argc < 2) { usage(stderr); return 2; }
  c.cmd = argv[1];
  if (!strcmp(c.cmd, "version") || !strcmp(c.cmd, "--version")) { printf("hakuba %s\n", HK_VERSION); return 0; }
  if (!strcmp(c.cmd, "help") || !strcmp(c.cmd, "--help") || !strcmp(c.cmd, "-h")) { usage(stdout); return 0; }
  if (strcmp(c.cmd, "build") && strcmp(c.cmd, "run") && strcmp(c.cmd, "check")) {
    fprintf(stderr, "hakuba: unknown command '%s'\n\n", c.cmd);
    usage(stderr);
    return 2;
  }
  for (int i = 2; i < argc; i++) {
    const char *a = argv[i];
    if (!strcmp(a, "--")) { c.prog_argc = argc - i - 1; c.prog_argv = argv + i + 1; break; }
    else if (!strcmp(a, "-o") && i + 1 < argc) c.out = argv[++i];
    else if (!strcmp(a, "-t") && i + 1 < argc) c.target = argv[++i];
    else if (!strcmp(a, "-P") && i + 1 < argc) c.preset = argv[++i];
    else if (!strcmp(a, "-F") && i + 1 < argc) c.fmt = argv[++i];
    else if (!strcmp(a, "--emit") && i + 1 < argc) c.emit = argv[++i];
    else if (!strcmp(a, "--std") && i + 1 < argc) opts.std_dir = argv[++i];
    else if (!strcmp(a, "--link") && i + 1 < argc) {
      if (c.nlinks == MAX_LINKS) { fprintf(stderr, "hakuba: too many --link inputs\n"); return 2; }
      c.links[c.nlinks++] = argv[++i];
    }
    else if (!strcmp(a, "--interp")) c.interp = true;
    else if (!strcmp(a, "--no-overflow-check")) opts.checked = false;
    else if (!strcmp(a, "--no-bounds-check")) opts.bounds = false;
    else if (!strcmp(a, "--kernel")) c.copts |= RCH_OPT_KERNEL;
    else if (!strcmp(a, "-g0")) c.copts |= RCH_OPT_NO_DEBUG;
    else if (a[0] == '-' && a[1]) { fprintf(stderr, "hakuba: unknown option '%s'\n", a); return 2; }
    else if (!c.in) c.in = a;
    else { fprintf(stderr, "hakuba: more than one input file\n"); return 2; }
  }
  if (!c.in) { fprintf(stderr, "hakuba: no input file\n"); return 2; }

  rch_module *m = compile_source(c.in);
  if (!strcmp(c.cmd, "check")) return 0;
  m = link_inputs(m, &c, argv[0]);

  if (!strcmp(c.cmd, "run")) {
    if (c.interp) return run_interp(m, &c);
    char tmpl[] = "/tmp/hakuba-run-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) { perror("hakuba: mkstemp"); return 1; }
    close(fd);
    int rc = build_native(m, &c, tmpl, true);
    if (rc) { unlink(tmpl); return rc; }
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
      char **av = xmalloc(sizeof(char *) * (size_t)(c.prog_argc + 2));
      av[0] = tmpl;
      for (int i = 0; i < c.prog_argc; i++) av[i + 1] = c.prog_argv[i];
      av[c.prog_argc + 1] = NULL;
      execv(tmpl, av);
      _exit(127);
    }
    int status = 0;
    if (pid > 0)
      while (waitpid(pid, &status, 0) < 0) {}
    unlink(tmpl);
    if (WIFSIGNALED(status)) {
      int sig = WTERMSIG(status);
      fprintf(stderr, "hakuba: the program was terminated by signal %d%s\n", sig, sig == 4 ? " (trap)" : "");
      return 128 + sig;
    }
    return WEXITSTATUS(status);
  }

  const char *emit = c.emit;
  if (!strcmp(emit, "rcht")) return emit_ir(m, c.out ? c.out : "-", false);
  if (!strcmp(emit, "rchb")) return emit_ir(m, c.out ? c.out : default_out(c.in, ".rchb"), true);
  if (!strcmp(emit, "obj")) return build_native(m, &c, c.out ? c.out : default_out(c.in, ".o"), false);
  if (!strcmp(emit, "exe")) return build_native(m, &c, c.out ? c.out : default_out(c.in, ""), true);
  fprintf(stderr, "hakuba: unknown --emit kind '%s'\n", emit);
  return 2;
}
