// A C environment for the platform-independent design examples.
#include <stddef.h>
#define EOF (-1)
size_t strlen(const char *text);
void *malloc(size_t size);
void free(void *pointer);
long strtol(const char *text, char **end, int base);
char *getenv(const char *key);
void *memcpy(void *dst, const void *src, size_t count);
void qsort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *));
int printf(const char *format, ...);

struct stat { int mode; };
int stat(const char *path, struct stat *value);
struct Event { int type; int in; };
int match(const char *pattern);
typedef struct File FILE;
FILE *fopen(const char *name, const char *mode);
typedef struct { float x; float y; } Vector2;
union Value { int i; float f; unsigned char bytes[4]; };
struct Flags { unsigned ready : 1; unsigned mode : 3; int count; };
struct Tagged { int kind; union { int i; float f; }; };
struct __attribute__((packed)) Packed { char c; int i; };
enum Color { RED, GREEN = 4 };
extern int counter;
extern const int limit;
long double precise(void);
void draw(Vector2 center, float radius);
void fill(char *buffer, size_t size);
_Noreturn void stop(int code);
struct Handlers { int (*on_key)(int code); void (*on_quit)(void); };