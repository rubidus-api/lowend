/* A client that includes only the public header: must build. */
#include "lowend.h"

int client_ok_version(void) { return LOWEND_VERSION_MAJOR; }
