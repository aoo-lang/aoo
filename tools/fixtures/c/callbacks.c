#include "callbacks.h"

extern Vector fromAOO(Vector, Point);
extern Transform imported(void);
extern Transform localCallback(void);
extern int callbacks(Transform);
extern char narrow(char);

Vector apply(Vector value, Point delta, Transform transform) {
    return transform(value, delta);
}

Vector translate(Vector value, Point delta) {
    value.x += delta.x;
    value.y += delta.y;
    return value;
}

int main(void) {
    Vector value = {1, 2, 3};
    Point delta = {4, 5};
    Vector result = fromAOO(value, delta);
    if (result.x != 5 || result.y != 7 || result.z != 3 || value.x != 1) return 1;
    if (imported() != translate || localCallback() != fromAOO || narrow(37) != 38) return 2;
    if (callbacks(0) != 0) return 3;
    return callbacks(translate);
}