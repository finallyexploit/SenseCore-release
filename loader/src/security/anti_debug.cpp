#include "security/anti_debug.hpp"
#include "security/vmp.hpp"
#include "security/xorstr.hpp"

#include <windows.h>
#include <winternl.h>

namespace security
{
    namespace
    {
        using fn_nt_query_information_process = NTSTATUS(NTAPI*)(
            HANDLE ProcessHandle,
            ULONG ProcessInformationClass,
            PVOID ProcessInformation,
            ULONG ProcessInformationLength,
            PULONG ReturnLength);

        bool check_peb_flags()
        {
            VMP_MUTATE("anti_debug::check_peb_flags");
#if defined(_M_X64) || defined(__x86_64__)
            const auto* peb = reinterpret_cast<const uint8_t*>(__readgsqword(0x60));
            const uint8_t being_debugged = peb[0x02];
            const uint32_t nt_global_flag = *reinterpret_cast<const uint32_t*>(peb + 0xBC);
#else
            const auto* peb = reinterpret_cast<const uint8_t*>(__readfsdword(0x30));
            const uint8_t being_debugged = peb[0x02];
            const uint32_t nt_global_flag = *reinterpret_cast<const uint32_t*>(peb + 0x68);
#endif
            if (being_debugged != 0)
                return true;

            // FLG_HEAP_ENABLE_TAIL_CHECK | FLG_HEAP_ENABLE_FREE_CHECK | FLG_HEAP_VALIDATE_PARAMETERS
            if ((nt_global_flag & 0x70u) != 0)
                return true;

            VMP_END();
            return false;
        }

        bool check_nt_debug_ports()
        {
            VMP_ULTRA("anti_debug::check_nt_debug_ports");
            const auto ntdll_name = XORWSTR(L"ntdll.dll");
            HMODULE ntdll = GetModuleHandleW(ntdll_name.c_str());
            if (!ntdll)
            {
                VMP_END();
                return false;
            }

            const auto proc_name = XORSTR("NtQueryInformationProcess");
            auto nt_query = reinterpret_cast<fn_nt_query_information_process>(
                GetProcAddress(ntdll, proc_name.c_str()));
            if (!nt_query)
            {
                VMP_END();
                return false;
            }

            // ProcessDebugPort (0x07)
            DWORD_PTR debug_port = 0;
            if (nt_query(GetCurrentProcess(), 0x07, &debug_port, sizeof(debug_port), nullptr) >= 0 && debug_port != 0)
            {
                VMP_END();
                return true;
            }

            // ProcessDebugObjectHandle (0x1E)
            HANDLE debug_obj = nullptr;
            if (nt_query(GetCurrentProcess(), 0x1E, &debug_obj, sizeof(debug_obj), nullptr) >= 0 && debug_obj != nullptr)
            {
                VMP_END();
                return true;
            }

            // ProcessDebugFlags (0x1F) -> 0 means debugger is present
            ULONG debug_flags = 1;
            if (nt_query(GetCurrentProcess(), 0x1F, &debug_flags, sizeof(debug_flags), nullptr) >= 0 && debug_flags == 0)
            {
                VMP_END();
                return true;
            }

            VMP_END();
            return false;
        }

        bool check_hardware_breakpoints()
        {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(GetCurrentThread(), &ctx))
            {
                if (ctx.Dr0 != 0 || ctx.Dr1 != 0 || ctx.Dr2 != 0 || ctx.Dr3 != 0)
                    return true;
            }
            return false;
        }
    }

    integrity_status check_environment(bool allow_vm)
    {
        VMP_ULTRA("anti_debug::check_environment");

        if (!VMP_CHECK_CRC())
        {
            VMP_END();
            return integrity_status::crc_mismatch;
        }

        if (VMP_IS_DEBUGGER() || IsDebuggerPresent() || check_peb_flags() || check_nt_debug_ports())
        {
            VMP_END();
            return integrity_status::debugger_detected;
        }

        if (check_hardware_breakpoints())
        {
            VMP_END();
            return integrity_status::hardware_breakpoint_detected;
        }

        if (!allow_vm && VMP_IS_VM())
        {
            VMP_END();
            return integrity_status::vm_detected;
        }

        VMP_END();
        return integrity_status::ok;
    }
}
