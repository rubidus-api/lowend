/* A client that reaches for an internal lowend header: must not build. */
#include "lowend.h"
#include "g_base.h"

int client_internal(void) { return (int)G_OK; }
