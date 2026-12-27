/* A library file that includes a client header: must not build with lowend's flags. */
#include "client_api.h"

int lib_includes_client(void) { return client_api(); }
