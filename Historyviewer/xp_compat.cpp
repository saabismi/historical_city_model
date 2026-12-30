// Newer MinGW compilers (GCC 5 and later) link a few functions of Windows
// Vista into every program, and Windows XP then refuses to start it: "The
// procedure entry point GetThreadId could not be located in KERNEL32.dll".
// These replacements are linked instead, so that the program runs on Windows
// XP. Older compilers, such as the one in Code::Blocks 10.05, don't need them.

#if defined(__MINGW32__) && defined(__i386__) && __GNUC__ >= 5

#include <windows.h>

extern "C" {

// Used by the compiler's own library only. No thread of it is ever started.
static DWORD WINAPI threadId(HANDLE) { return 0; }

// A condition variable may wake up without a reason, so it is allowed to
// wait a moment and let the caller check again.
static void WINAPI conditionNothing(void*) {}
static BOOL WINAPI conditionSleep(void*, CRITICAL_SECTION* section, DWORD) {
    LeaveCriticalSection(section);
    Sleep(1);
    EnterCriticalSection(section);
    return TRUE;
}

// The names that the linker looks for when a function comes from a DLL.
extern const void* const importThreadId __asm__("__imp__GetThreadId@4");
extern const void* const importInitialize
    __asm__("__imp__InitializeConditionVariable@4");
extern const void* const importWake __asm__("__imp__WakeConditionVariable@4");
extern const void* const importWakeAll
    __asm__("__imp__WakeAllConditionVariable@4");
extern const void* const importSleep
    __asm__("__imp__SleepConditionVariableCS@12");

const void* const importThreadId = (const void*)threadId;
const void* const importInitialize = (const void*)conditionNothing;
const void* const importWake = (const void*)conditionNothing;
const void* const importWakeAll = (const void*)conditionNothing;
const void* const importSleep = (const void*)conditionSleep;

}

#endif
