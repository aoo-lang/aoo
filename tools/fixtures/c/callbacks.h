#pragma once

typedef struct { double x, y, z; } Vector;
typedef struct { int x, y; } Point;
typedef Vector (*Transform)(Vector, Point);
typedef struct { Transform run; int (*extra)(int); } Handlers;

Vector apply(Vector value, Point delta, Transform transform);
Vector translate(Vector value, Point delta);
static inline int plusOne(int x) { return x + 1; }