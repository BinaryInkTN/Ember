#ifndef EMBER_COMPAT_ANDROID_LOOPER_H
#define EMBER_COMPAT_ANDROID_LOOPER_H

/*
 * NDK r28 marks ALooper_pollAll() as removed since API 1, even though the
 * symbol is still exported by libandroid for binary compatibility.  AromaUI
 * still uses it, so provide a small inline replacement built on the supported
 * ALooper_pollOnce() entry point without modifying the SDK sources.
 */
#include_next <android/looper.h>

#ifndef EMBER_ALOOPER_POLL_ALL_DEFINED
#define EMBER_ALOOPER_POLL_ALL_DEFINED
static inline int ember_alooper_pollAll(int timeoutMillis, int *outFd,
                                        int *outEvents, void **outData)
{
    int result;
    do {
        result = ALooper_pollOnce(timeoutMillis, outFd, outEvents, outData);
    } while (result == ALOOPER_POLL_CALLBACK);
    return result;
}
#undef ALooper_pollAll
#define ALooper_pollAll ember_alooper_pollAll
#endif

#endif
