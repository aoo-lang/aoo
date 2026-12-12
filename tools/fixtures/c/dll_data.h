typedef struct { int x, y; } Data;

#ifdef DATA_EXPORTS
__declspec(dllexport) Data shared_data = {17, 25};
#else
__declspec(dllimport) extern Data shared_data;
#endif