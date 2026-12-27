/* The twelve example functions built through the G-IR builder, shared by the tests. */
#ifndef IR_EXAMPLES_H
#define IR_EXAMPLES_H

#include "g_ir.h"

/* Initialises m (ptr64) and builds the examples into it. Every builder call that fails and
 * every check inside the examples adds one to ir_ex_failures. */
void ir_examples_build(g_mod *m);
extern int ir_ex_failures;

#endif
