#pragma once
enum { ANDROID_LOG_UNKNOWN, ANDROID_LOG_DEFAULT, ANDROID_LOG_VERBOSE, ANDROID_LOG_DEBUG, ANDROID_LOG_INFO, ANDROID_LOG_WARN, ANDROID_LOG_ERROR, ANDROID_LOG_FATAL };
#include <stdarg.h>
int __android_log_write(int, const char*, const char*);
int __android_log_print(int, const char*, const char*, ...);
int __android_log_vprint(int, const char*, const char*, va_list);
