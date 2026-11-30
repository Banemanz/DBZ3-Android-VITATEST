#pragma once
#include <cstdio>
#include "vita_recomp/probe_report.hpp"

// Returns the number of failed checks; optional report is independent of log I/O.
int run_vita_self_tests(FILE* out, vita_recomp::ProbeReport* report = nullptr);
