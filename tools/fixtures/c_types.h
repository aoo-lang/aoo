union Mode { unsigned fast : 1; unsigned level : 3; struct { int low; }; };
struct Logger { int level; int (*log)(const char *format, ...); };