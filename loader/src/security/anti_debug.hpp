#pragma once

namespace security
{
    enum class integrity_status
    {
        ok = 0,
        debugger_detected,
        hardware_breakpoint_detected,
        crc_mismatch,
        vm_detected
    };

    // Runs multi-layer anti-debug, anti-tamper, and VMProtect integrity checks.
    integrity_status check_environment(bool allow_vm = true);
}
