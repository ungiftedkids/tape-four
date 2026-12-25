#pragma once
#include <cstdio>
#define ANDROID_LOG_INFO 4
#define __android_log_print(p, t, ...) (fprintf(stderr, "%s: ", t), fprintf(stderr, __VA_ARGS__), fputc('\n', stderr))
