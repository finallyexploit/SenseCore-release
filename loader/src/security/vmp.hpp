#pragma once

// VMProtect Ultimate 3.9.4 SDK wrapper.
// Enable CMake option -DUSE_VMPROTECT=ON and place VMProtectSDK.h / .lib
// into external/vmprotect/ when building protected releases.

#if defined(USE_VMPROTECT) && USE_VMPROTECT == 1
    #include <VMProtectSDK.h>

    #define VMP_ULTRA(name)     VMProtectBeginUltra(name)
    #define VMP_VIRT(name)      VMProtectBeginVirtualization(name)
    #define VMP_MUTATE(name)    VMProtectBeginMutation(name)
    #define VMP_END()           VMProtectEnd()

    #define VMP_STR_A(s)        VMProtectDecryptStringA(s)
    #define VMP_STR_W(s)        VMProtectDecryptStringW(s)
    #define VMP_FREE_STR(p)     VMProtectFreeString(p)

    #define VMP_IS_DEBUGGER()   (VMProtectIsDebuggerPresent(TRUE) != FALSE)
    #define VMP_IS_VM()         (VMProtectIsVirtualMachinePresent() != FALSE)
    #define VMP_CHECK_CRC()     (VMProtectIsValidImageCRC() != FALSE)
#else
    #define VMP_ULTRA(name)     ((void)0)
    #define VMP_VIRT(name)      ((void)0)
    #define VMP_MUTATE(name)    ((void)0)
    #define VMP_END()           ((void)0)

    #define VMP_STR_A(s)        (s)
    #define VMP_STR_W(s)        (s)
    #define VMP_FREE_STR(p)     ((void)0)

    #define VMP_IS_DEBUGGER()   (false)
    #define VMP_IS_VM()         (false)
    #define VMP_CHECK_CRC()     (true)
#endif
