#pragma once
#include <cstdio>

extern "C" FILE* sim_fopen(const char*, const char*);
#define fopen sim_fopen
