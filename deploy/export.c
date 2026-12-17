/* Export exactly the same landing page the built-in server returns. */
#include <stdio.h>
#include "../src/web.h"

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  FILE *out = fopen(argv[1], "wb");
  if (!out)
    return 1;
  int ok = fputs(head, out) >= 0 && fputs(landing, out) >= 0;
  return fclose(out) == 0 && ok ? 0 : 1;
}
