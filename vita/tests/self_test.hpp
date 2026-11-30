#pragma once
#include <cstdio>

// Returns the number of failed checks, writes a machine-readable text log.
int run_vita_self_tests(FILE* out);
