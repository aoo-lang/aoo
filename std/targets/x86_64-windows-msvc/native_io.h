#pragma once

__declspec(dllimport) unsigned long __stdcall GetLastError(void);
__declspec(dllimport) void __stdcall SetLastError(unsigned long code);
__declspec(dllimport) int __stdcall MultiByteToWideChar(unsigned int code_page, unsigned long flags, const char *source, int source_count, unsigned short *target, int target_count);
__declspec(dllimport) void * __stdcall CreateFileW(const unsigned short *name, unsigned long access, unsigned long share, void *security, unsigned long disposition, unsigned long flags, void *template_file);
__declspec(dllimport) int __stdcall ReadFile(void *file, void *buffer, unsigned long count, unsigned long *transferred, void *overlapped);
__declspec(dllimport) int __stdcall WriteFile(void *file, const void *buffer, unsigned long count, unsigned long *transferred, void *overlapped);
__declspec(dllimport) int __stdcall SetFilePointerEx(void *file, long long distance, long long *position, unsigned long method);
__declspec(dllimport) int __stdcall GetFileSizeEx(void *file, long long *size);
__declspec(dllimport) int __stdcall CloseHandle(void *handle);
__declspec(dllimport) unsigned short * __stdcall GetCommandLineW(void);
__declspec(dllimport) unsigned long __stdcall GetEnvironmentVariableW(const unsigned short *name, unsigned short *target, unsigned long capacity);
__declspec(dllimport) unsigned long __stdcall GetFileAttributesW(const unsigned short *path);
__declspec(dllimport) int __stdcall DeleteFileW(const unsigned short *path);
__declspec(dllimport) int __stdcall RemoveDirectoryW(const unsigned short *path);
__declspec(dllimport) int __stdcall MoveFileExW(const unsigned short *from, const unsigned short *to, unsigned long flags);
__declspec(dllimport) int __stdcall CopyFileW(const unsigned short *from, const unsigned short *to, int fail_if_exists);
__declspec(dllimport) int __stdcall CreateDirectoryW(const unsigned short *path, void *security);

typedef struct AooFindData {
    unsigned long attributes;
    unsigned long time_words[6];
    unsigned long size_high, size_low, reserved_first, reserved_second;
    unsigned short name[260];
    unsigned short alternate_name[14];
} AooFindData;

__declspec(dllimport) void * __stdcall FindFirstFileW(const unsigned short *pattern, AooFindData *data);
__declspec(dllimport) int __stdcall FindNextFileW(void *search, AooFindData *data);
__declspec(dllimport) int __stdcall FindClose(void *search);
__declspec(dllimport) void * __stdcall GetStdHandle(unsigned long which);
__declspec(dllimport) int __stdcall ReadConsoleW(void *handle, void *buffer, unsigned long count, unsigned long *transferred, void *control);