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
  Unit *u = parse_unit(argv[1], src, "main");
  printf("parsed %d declarations\n", u->decls.n);
  return 0;
}
