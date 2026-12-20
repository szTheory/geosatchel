#include "geosatchel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

/* The compiled core must report the version CMake derived from version.txt. */
int main(int argc, char **argv)
{
    CHECK(argc == 2);
    CHECK(strcmp(gs_version(), argv[1]) == 0);
    printf("version: %s\n", gs_version());
    return 0;
}
