typedef int (*EmptyCallback)();

struct EmptyCallbacks {
    EmptyCallback probe;
};

int ready();
int connect_before(int port);
int connect_before();
int connect_after();
int connect_after(int port);
int invoke_empty(EmptyCallback probe);
void* find_address(int present);
void* only_address(void);
long long (*find_placeholder(int present))();
int invoke_address(void* address, int value);