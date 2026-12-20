#include "geosatchel.h"

/* The build's MAJOR.MINOR.PATCH, from the GS_VERSION compile definition set by
   CMake from version.txt. */
const char *gs_version(void)
{
    return GS_VERSION;
}
