void resetFileCalls(unsigned int scenario);
unsigned int fileWriteCalls(void);
unsigned int fileCloseCalls(void);
unsigned long long fileWrittenBytes(void);
void *fixtureCreateFile(const unsigned short *path, unsigned long access, unsigned long share, void *security, unsigned long disposition, unsigned long flags, void *template_file);
int fixtureWriteFile(void *file, const void *buffer, unsigned long count, unsigned long *transferred, void *overlapped);
int fixtureCloseHandle(void *handle);