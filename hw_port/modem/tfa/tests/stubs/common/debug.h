#include <stdio.h>
extern int t_errors, t_notices; extern char t_last[256];
#define ERROR(...)  do { t_errors++;  snprintf(t_last, sizeof(t_last), __VA_ARGS__); } while (0)
#define NOTICE(...) do { t_notices++; snprintf(t_last, sizeof(t_last), __VA_ARGS__); } while (0)
