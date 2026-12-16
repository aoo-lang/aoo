void failCaptureAllocation(void);
void startCountingCaptureAllocations(void);
int captureAllocations(void);
int captureReleases(void);
void observeCaptureAllocation(const void* value);
typedef int (*CaptureCallback)(int);
CaptureCallback getCaptureCallback(void);