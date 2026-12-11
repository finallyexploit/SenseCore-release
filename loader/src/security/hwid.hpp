#pragma once

#include <string>

namespace security
{
    // Generates a stable 64-char hex SHA-256 hardware identifier from
    // CPUID, SMBIOS system UUID, and system volume serial number.
    std::string collect_hwid();
}
