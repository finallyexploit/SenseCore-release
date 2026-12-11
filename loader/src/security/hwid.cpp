#include "security/hwid.hpp"
#include "security/crypto.hpp"
#include "security/vmp.hpp"
#include "security/xorstr.hpp"

#include <windows.h>
#include <intrin.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace security
{
    namespace
    {
        void append_cpuid(std::vector<uint8_t>& out)
        {
            int info[4]{};
            __cpuid(info, 0);
            out.insert(out.end(), reinterpret_cast<const uint8_t*>(info),
                       reinterpret_cast<const uint8_t*>(info) + sizeof(info));

            __cpuid(info, 1);
            // Mask out APIC ID (bits 24..31 of EBX) so core scheduling doesn't alter HWID
            info[1] &= 0x00FFFFFF;
            out.insert(out.end(), reinterpret_cast<const uint8_t*>(info),
                       reinterpret_cast<const uint8_t*>(info) + sizeof(info));

            for (int leaf = 0x80000002; leaf <= 0x80000004; ++leaf)
            {
                __cpuid(info, leaf);
                out.insert(out.end(), reinterpret_cast<const uint8_t*>(info),
                           reinterpret_cast<const uint8_t*>(info) + sizeof(info));
            }
        }

        void append_smbios_uuid(std::vector<uint8_t>& out)
        {
            constexpr DWORD signature = 'RSMB';
            const UINT size = GetSystemFirmwareTable(signature, 0, nullptr, 0);
            if (size < 16 || size > 1024 * 512)
                return;

            std::vector<uint8_t> buf(size);
            if (GetSystemFirmwareTable(signature, 0, buf.data(), size) != size)
                return;

            // RawSMBIOSData header is 8 bytes; scan formatted structures for Type 1 (System Info)
            size_t offset = 8;
            while (offset + 4 < buf.size())
            {
                const uint8_t type = buf[offset];
                const uint8_t len = buf[offset + 1];
                if (len < 4 || offset + len > buf.size())
                    break;

                if (type == 1 && len >= 0x18)
                {
                    // SMBIOS Type 1 offset 0x08..0x17 is the 16-byte System UUID
                    out.insert(out.end(), buf.begin() + offset + 0x08, buf.begin() + offset + 0x18);
                    break;
                }
                if (type == 127)
                    break;

                offset += len;
                // Skip unformatted string-set terminated by double null
                while (offset + 1 < buf.size() && (buf[offset] != 0 || buf[offset + 1] != 0))
                    ++offset;
                offset += 2;
            }
        }

        void append_volume_serial(std::vector<uint8_t>& out)
        {
            wchar_t sys_dir[MAX_PATH]{};
            if (GetSystemDirectoryW(sys_dir, MAX_PATH) >= 3)
            {
                wchar_t root[4] = { sys_dir[0], L':', L'\\', L'\0' };
                DWORD serial = 0;
                if (GetVolumeInformationW(root, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0))
                {
                    out.insert(out.end(), reinterpret_cast<const uint8_t*>(&serial),
                               reinterpret_cast<const uint8_t*>(&serial) + sizeof(serial));
                }
            }
        }
    }

    std::string collect_hwid()
    {
        VMP_ULTRA("hwid::collect_hwid");

        std::vector<uint8_t> raw;
        raw.reserve(256);

        const auto salt = XORSTR("SC-HWID-V1");
        const char* salt_ptr = salt.c_str();
        raw.insert(raw.end(), reinterpret_cast<const uint8_t*>(salt_ptr),
                   reinterpret_cast<const uint8_t*>(salt_ptr) + std::strlen(salt_ptr));

        append_cpuid(raw);
        append_smbios_uuid(raw);
        append_volume_serial(raw);

        auto digest = crypto::sha256(raw.data(), raw.size());
        SecureZeroMemory(raw.data(), raw.size());

        VMP_END();
        return crypto::to_hex(digest.data(), digest.size());
    }
}
