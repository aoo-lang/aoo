#ifndef AOO_TEST_ANSWER_H
#define AOO_TEST_ANSWER_H

typedef struct { int a, b; } Pair;
typedef struct { long long a, b, c; } Triple;
extern int counter;
extern const int offset;
Pair increment(Pair value);
Triple expand(Pair value);
int sum(Triple value);
int extras(int count, ...);
#ifdef WITH_ANSWER
int match(int value);
#endif

#endif