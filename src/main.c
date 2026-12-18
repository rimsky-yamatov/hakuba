/* main.c - the hakuba command line driver */
#include "hk.h"

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: hakuba <build|run|check> file.hkb\n");
    return 2;
  }
  size_t n;
  char *src = read_file(argv[1], &n);
  if (!src) { fprintf(stderr, "hakuba: cannot read %s\n", argv[1]); return 1; }
  int nt;
  Token *t = lex_all(argv[1], src, &nt);
  for (int i = 0; i < nt; i++) printf("%d:%d %s%s%s\n", t[i].loc.line, t[i].loc.col, tok_name(t[i].k), t[i].text ? " " : "", t[i].text ? t[i].text : "");
  return 0;
}
