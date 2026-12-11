#pragma once

// Manual (reflective) mapping for the SenseCore client DLL.
//
// STATUS: experimental, NOT wired into the production path. payload_handler.hpp
// still stages the payload to a delete-on-close file and calls LoadLibraryW.
// Read sensecore/docs/MANUAL_MAP_STATUS.md before enabling this.
//
// Verified working on a live x86 process: SEC_IMAGE mapping (MEM_IMAGE pages,
// correct protections), relocations, import resolution, TLS for existing
// threads, CRT entry point, export lookup by RVA.
//
// Blocked by (each reproduced on this machine):
//   * GetModuleHandleExW(FROM_ADDRESS) needs the loader's internal address
//     index; a fabricated list entry does not satisfy it (error 126).
//   * the loader does not pre-allocate TLS blocks for TlsAlloc slots on newly
//     created threads, so thread_local crashes there;
//   * an LDR entry that the loader will actually process makes it call
//     DllMain(DLL_THREAD_ATTACH) under the loader lock, which deadlocks.
//
// The client refuses to run from arbitrary memory: it identifies itself with
// GetModuleHandleExW(FROM_ADDRESS), validates that its own pages are MEM_IMAGE
// and re-enumerates the loader module list through LdrEnumerateLoadedModules.
// This mapper therefore:
//   * maps the payload as a real image section (SEC_IMAGE) so every page stays
//     MEM_IMAGE with the section's own protections, and the staging file is
//     deleted the moment the section exists;
//   * applies base relocations and resolves the import table itself;
//   * hands the module a genuine TLS slot and initialises every live thread;
//   * links a fabricated LDR_DATA_TABLE_ENTRY into all three PEB module lists;
//   * runs the image's entry point (CRT initialisation) on a fresh thread.
//
// Everything is x86 -> x86: the loader and the game are both 32-bit.

#include <windows.h>
#include <tlhelp32.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace core::mm
{
    struct mapped
    {
        bool ok = false;
        uintptr_t base = 0;
        uint32_t tls_index = 0xFFFFFFFFu;
        bool relocated = false;
        std::uint32_t preferred_base = 0;
        LONG map_status = 0;
        std::string error;
    };

    namespace detail
    {
        // ---- ntdll, resolved lazily so the loader keeps its import list tame ----
        using fn_NtCreateSection = LONG(NTAPI*)(PHANDLE, ULONG, void*, PLARGE_INTEGER, ULONG,
                                                ULONG, HANDLE);
        using fn_NtMapViewOfSection = LONG(NTAPI*)(HANDLE, HANDLE, void**, ULONG_PTR, SIZE_T,
                                                   PLARGE_INTEGER, PSIZE_T, ULONG, ULONG, ULONG);
        using fn_NtUnmapViewOfSection = LONG(NTAPI*)(HANDLE, void*);
        using fn_NtQueryInformationProcess = LONG(NTAPI*)(HANDLE, ULONG, void*, ULONG, PULONG);
        using fn_NtQueryInformationThread = LONG(NTAPI*)(HANDLE, ULONG, void*, ULONG, PULONG);
        using fn_NtSuspendProcess = LONG(NTAPI*)(HANDLE);
        using fn_NtResumeProcess = LONG(NTAPI*)(HANDLE);

        struct nt_api
        {
            HMODULE module = nullptr;
            fn_NtCreateSection create_section = nullptr;
            fn_NtMapViewOfSection map_view = nullptr;
            fn_NtUnmapViewOfSection unmap_view = nullptr;
            fn_NtQueryInformationProcess query_process = nullptr;
            fn_NtQueryInformationThread query_thread = nullptr;
            fn_NtSuspendProcess suspend_process = nullptr;
            fn_NtResumeProcess resume_process = nullptr;

            bool load()
            {
                if (module)
                    return create_section != nullptr;
                module = GetModuleHandleW(L"ntdll.dll");
                if (!module)
                    module = LoadLibraryW(L"ntdll.dll");
                if (!module)
                    return false;
                create_section = reinterpret_cast<fn_NtCreateSection>(
                    GetProcAddress(module, "NtCreateSection"));
                map_view = reinterpret_cast<fn_NtMapViewOfSection>(
                    GetProcAddress(module, "NtMapViewOfSection"));
                unmap_view = reinterpret_cast<fn_NtUnmapViewOfSection>(
                    GetProcAddress(module, "NtUnmapViewOfSection"));
                query_process = reinterpret_cast<fn_NtQueryInformationProcess>(
                    GetProcAddress(module, "NtQueryInformationProcess"));
                query_thread = reinterpret_cast<fn_NtQueryInformationThread>(
                    GetProcAddress(module, "NtQueryInformationThread"));
                suspend_process = reinterpret_cast<fn_NtSuspendProcess>(
                    GetProcAddress(module, "NtSuspendProcess"));
                resume_process = reinterpret_cast<fn_NtResumeProcess>(
                    GetProcAddress(module, "NtResumeProcess"));
                return create_section && map_view && unmap_view && query_process &&
                       query_thread && suspend_process && resume_process;
            }
        };

        inline nt_api& nt()
        {
            static nt_api api;
            return api;
        }

        // ---- PE32 parsing (local copy of the payload bytes) ----
        struct pe32
        {
            const uint8_t* data = nullptr;
            std::size_t size = 0;
            const IMAGE_DOS_HEADER* dos = nullptr;
            const IMAGE_NT_HEADERS32* nt = nullptr;
            const IMAGE_SECTION_HEADER* sections = nullptr;
            WORD section_count = 0;

            std::uint32_t rva_to_offset(std::uint32_t rva) const
            {
                if (rva < nt->OptionalHeader.SizeOfHeaders)
                    return rva;
                for (WORD i = 0; i < section_count; ++i)
                {
                    const auto& section = sections[i];
                    const auto span = section.Misc.VirtualSize > section.SizeOfRawData
                                          ? section.Misc.VirtualSize
                                          : section.SizeOfRawData;
                    if (rva >= section.VirtualAddress && rva < section.VirtualAddress + span)
                    {
                        const auto delta = rva - section.VirtualAddress;
                        if (delta >= section.SizeOfRawData)
                            return 0xFFFFFFFFu; // zero-filled part, no file bytes
                        return section.PointerToRawData + delta;
                    }
                }
                return 0xFFFFFFFFu;
            }

            const uint8_t* rva_ptr(std::uint32_t rva) const
            {
                const auto offset = rva_to_offset(rva);
                if (offset == 0xFFFFFFFFu || offset >= size)
                    return nullptr;
                return data + offset;
            }

            std::uint32_t image_base() const { return nt->OptionalHeader.ImageBase; }
            std::uint32_t image_size() const { return nt->OptionalHeader.SizeOfImage; }
            std::uint32_t headers_size() const { return nt->OptionalHeader.SizeOfHeaders; }
            std::uint32_t entry_rva() const { return nt->OptionalHeader.AddressOfEntryPoint; }

            std::uint32_t directory_rva(int index) const
            {
                if (index < 0 || index >= IMAGE_NUMBEROF_DIRECTORY_ENTRIES)
                    return 0;
                return nt->OptionalHeader.DataDirectory[index].VirtualAddress;
            }

            std::uint32_t directory_size(int index) const
            {
                if (index < 0 || index >= IMAGE_NUMBEROF_DIRECTORY_ENTRIES)
                    return 0;
                return nt->OptionalHeader.DataDirectory[index].Size;
            }

            bool parse(const std::string& image, std::string& err)
            {
                data = reinterpret_cast<const uint8_t*>(image.data());
                size = image.size();
                if (size < sizeof(IMAGE_DOS_HEADER))
                {
                    err = "payload too small";
                    return false;
                }
                dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(data);
                if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 ||
                    static_cast<std::size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS32) > size)
                {
                    err = "invalid DOS header";
                    return false;
                }
                nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(data + dos->e_lfanew);
                if (nt->Signature != IMAGE_NT_SIGNATURE)
                {
                    err = "invalid NT signature";
                    return false;
                }
                const auto& file = nt->FileHeader;
                const auto& optional = nt->OptionalHeader;
                if (file.Machine != IMAGE_FILE_MACHINE_I386 ||
                    optional.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC)
                {
                    err = "payload is not a PE32 x86 image";
                    return false;
                }
                if (!(file.Characteristics & IMAGE_FILE_DLL))
                {
                    err = "payload is not a DLL";
                    return false;
                }
                if (!file.NumberOfSections ||
                    file.SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER32))
                {
                    err = "unsupported section table";
                    return false;
                }
                sections = IMAGE_FIRST_SECTION(nt);
                section_count = file.NumberOfSections;
                if (optional.SizeOfImage < 0x1000 || (optional.SizeOfImage & 0xFFF) != 0)
                {
                    err = "invalid SizeOfImage";
                    return false;
                }
                if (optional.SizeOfHeaders > size)
                {
                    err = "headers exceed the payload";
                    return false;
                }
                const auto section_end = reinterpret_cast<const uint8_t*>(sections) -
                                         data + std::size_t(section_count) * sizeof(IMAGE_SECTION_HEADER);
                if (section_end > size)
                {
                    err = "section table exceeds the payload";
                    return false;
                }
                return true;
            }
        };

        // ---- small cross-process helpers ----
        inline bool write_remote(HANDLE process, void* address, const void* source,
                                 std::size_t length)
        {
            return WriteProcessMemory(process, address, source, length, nullptr) != FALSE;
        }

        inline bool read_remote(HANDLE process, const void* address, void* destination,
                                std::size_t length)
        {
            return ReadProcessMemory(process, address, destination, length, nullptr) != FALSE;
        }

        // Temporarily makes a remote range writable and restores the original
        // protection afterwards. Image sections are copy-on-write, so the write
        // stays private to the target and never touches the payload file.
        class write_window
        {
        public:
            write_window(HANDLE process, void* address, std::size_t length)
                : process_(process), address_(address), length_(length)
            {
                MEMORY_BASIC_INFORMATION info{};
                if (VirtualQueryEx(process, address, &info, sizeof(info)) == sizeof(info))
                {
                    old_ = info.Protect;
                    DWORD ignored = 0;
                    changed_ = VirtualProtectEx(process, address, length, PAGE_EXECUTE_READWRITE,
                                                &ignored) != FALSE;
                }
            }

            ~write_window()
            {
                if (changed_)
                {
                    DWORD ignored = 0;
                    VirtualProtectEx(process_, address_, length_, old_, &ignored);
                }
            }

            bool ok() const { return changed_; }
            bool write(const void* source, std::size_t length, std::size_t offset = 0) const
            {
                return write_remote(process_, static_cast<uint8_t*>(address_) + offset, source,
                                    length);
            }

        private:
            HANDLE process_ = nullptr;
            void* address_ = nullptr;
            std::size_t length_ = 0;
            DWORD old_ = 0;
            bool changed_ = false;
        };

        inline bool remote_call(HANDLE process, void* function, void* argument, DWORD& exit_code,
                                std::string& err)
        {
            DWORD code = 0;
            HANDLE thread = CreateRemoteThread(
                process, nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(function), argument,
                0, nullptr);
            if (!thread)
            {
                err = "CreateRemoteThread failed (" + std::to_string(GetLastError()) + ")";
                return false;
            }
            const DWORD wait = WaitForSingleObject(thread, 30000);
            GetExitCodeThread(thread, &code);
            CloseHandle(thread);
            if (wait != WAIT_OBJECT_0)
            {
                DWORD process_code = 0;
                GetExitCodeProcess(process, &process_code);
                err = "remote call timed out (process=" + std::to_string(process_code) + ")";
                return false;
            }
            exit_code = code;
            return true;
        }

        inline DWORD find_remote_module(DWORD pid, const wchar_t* module)
        {
            HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
            if (snapshot == INVALID_HANDLE_VALUE)
                return 0;
            MODULEENTRY32W entry{ sizeof(entry) };
            DWORD base = 0;
            if (Module32FirstW(snapshot, &entry))
            {
                do
                {
                    if (_wcsicmp(entry.szModule, module) == 0)
                    {
                        base = static_cast<DWORD>(reinterpret_cast<uintptr_t>(entry.modBaseAddr));
                        break;
                    }
                } while (Module32NextW(snapshot, &entry));
            }
            CloseHandle(snapshot);
            return base;
        }

        inline std::wstring win32_error_text(DWORD code)
        {
            wchar_t* buffer = nullptr;
            const DWORD length = FormatMessageW(
                FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                    FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
            std::wstring text = length && buffer ? buffer : L"";
            if (buffer)
                LocalFree(buffer);
            while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n'))
                text.pop_back();
            return text;
        }

        inline bool remote_load_library(HANDLE process, DWORD pid, const std::wstring& name,
                                        DWORD& out_base, std::string& err)
        {
            const auto existing = find_remote_module(pid, name.c_str());
            if (existing)
            {
                out_base = existing;
                return true;
            }

            const auto bytes = (name.size() + 1) * sizeof(wchar_t);
            void* remote = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE,
                                          PAGE_READWRITE);
            if (!remote)
            {
                err = "VirtualAllocEx(path) failed";
                return false;
            }
            bool ok = write_remote(process, remote, name.c_str(), bytes);

            // Resolve LoadLibraryW inside the target: ASLR places kernel32 at a
            // different base in each process.
            const HMODULE local_kernel = GetModuleHandleW(L"kernel32.dll");
            const auto local_fn =
                reinterpret_cast<uintptr_t>(GetProcAddress(local_kernel, "LoadLibraryW"));
            const auto local_base = reinterpret_cast<uintptr_t>(local_kernel);
            auto remote_kernel = static_cast<uintptr_t>(find_remote_module(pid, L"kernel32.dll"));
            if (!remote_kernel)
                remote_kernel = local_base;
            const auto target_fn = remote_kernel + (local_fn - local_base);

            DWORD code = 0;
            if (ok)
                ok = remote_call(process, reinterpret_cast<void*>(target_fn), remote, code, err);

            VirtualFreeEx(process, remote, 0, MEM_RELEASE);

            if (!ok)
                return false;
            if (!code)
            {
                err = "target rejected LoadLibraryW";
                return false;
            }
            out_base = code;
            return true;
        }

        // ---- stage the payload as a delete-on-close file, then as an image section ----
        inline void cleanup_stale_staging(const std::wstring& dir)
        {
            if (dir.empty())
                return;
            std::wstring pattern = dir;
            if (pattern.back() != L'\\' && pattern.back() != L'/')
                pattern += L'\\';
            const std::wstring prefix = pattern;
            pattern += L"sc_mm_*.tmp";
            WIN32_FIND_DATAW fd{};
            HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
            if (find == INVALID_HANDLE_VALUE)
                return;
            do
            {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    DeleteFileW((prefix + fd.cFileName).c_str());
            } while (FindNextFileW(find, &fd));
            FindClose(find);
        }

        inline std::vector<std::wstring> staging_directories()
        {
            std::vector<std::wstring> dirs;

            wchar_t temp[MAX_PATH]{};
            if (GetTempPathW(MAX_PATH, temp))
                dirs.push_back(temp);

            wchar_t local[MAX_PATH]{};
            if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH))
                dirs.push_back(std::wstring(local) + L"\\SenseCore");

            wchar_t exe[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, exe, MAX_PATH))
            {
                std::wstring path = exe;
                const auto slash = path.find_last_of(L"\\/");
                if (slash != std::wstring::npos)
                    dirs.push_back(path.substr(0, slash));
            }

            for (const auto& d : dirs)
                cleanup_stale_staging(d);

            return dirs;
        }

        inline bool create_image_section(const std::string& image, HANDLE& section,
                                         std::string& err)
        {
            HANDLE file = INVALID_HANDLE_VALUE;
            DWORD last_error = 0;
            std::wstring last_path;

            for (const auto& dir : staging_directories())
            {
                if (dir.empty())
                    continue;
                std::error_code ignored;
                std::filesystem::create_directories(dir, ignored);

                std::wstring path = dir;
                if (path.back() != L'\\' && path.back() != L'/')
                    path += L'\\';
                path += L"sc_mm_";
                path += std::to_wstring(GetCurrentProcessId());
                path += L"_";
                path += std::to_wstring(GetTickCount64() & 0xFFFFFF);
                path += L".tmp";

                file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE,
                                   FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
                if (file != INVALID_HANDLE_VALUE)
                    break;
                last_error = GetLastError();
                last_path = path;
            }

            if (file == INVALID_HANDLE_VALUE)
            {
                err = "cannot create staging file (" + std::to_string(last_error) + ") at " +
                      std::string(last_path.begin(), last_path.end());
                return false;
            }

            std::size_t written = 0;
            bool ok = true;
            while (written < image.size())
            {
                const auto chunk = static_cast<DWORD>(
                    (image.size() - written) > 0x100000 ? 0x100000 : (image.size() - written));
                DWORD done = 0;
                if (!WriteFile(file, image.data() + written, chunk, &done, nullptr) || !done)
                {
                    err = "cannot write staging file (" + std::to_string(GetLastError()) + ")";
                    ok = false;
                    break;
                }
                written += done;
            }
            FlushFileBuffers(file);

            HANDLE created = nullptr;
            if (ok)
            {
                const LONG status = nt().create_section(
                    &created, SECTION_ALL_ACCESS, nullptr, nullptr, PAGE_READONLY, SEC_IMAGE, file);
                if (status < 0 || !created)
                {
                    err = "NtCreateSection(SEC_IMAGE) failed (" + std::to_string(status) + ")";
                    ok = false;
                }
            }

            // Closing the last file handle removes the name immediately; the
            // section keeps the file object (and its bytes) alive until the
            // mapping is gone.
            CloseHandle(file);

            if (!ok)
                return false;
            section = created;
            return true;
        }

        // ---- relocations ----
        //
        // The targets are rewritten from the payload bytes instead of being
        // read-modify-written: the memory manager relocates image sections on
        // its own (and, on some builds, for an address that is not the base we
        // asked for), so whatever is in the view cannot be trusted.
        inline bool apply_relocations(HANDLE process, const pe32& image, std::uintptr_t base,
                                      std::string& err)
        {
            const auto delta = static_cast<std::uint32_t>(base - image.nt->OptionalHeader.ImageBase);

            const auto directory_rva = image.directory_rva(IMAGE_DIRECTORY_ENTRY_BASERELOC);
            const auto directory_size = image.directory_size(IMAGE_DIRECTORY_ENTRY_BASERELOC);
            if (!directory_rva || !directory_size)
                return true; // nothing to fix

            const auto* block = image.rva_ptr(directory_rva);
            if (!block)
            {
                err = "relocation directory is not readable";
                return false;
            }

            std::size_t consumed = 0;
            while (consumed + sizeof(IMAGE_BASE_RELOCATION) <= directory_size)
            {
                const auto* header = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(block + consumed);
                if (!header->SizeOfBlock || !header->VirtualAddress)
                    break;
                if (consumed + header->SizeOfBlock > directory_size)
                {
                    err = "relocation block overruns its directory";
                    return false;
                }

                const auto count = (header->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
                const auto* entries = reinterpret_cast<const WORD*>(header + 1);
                if (!count)
                {
                    consumed += header->SizeOfBlock;
                    continue;
                }

                // Read the page as it is, then overwrite every relocation target
                // with the value the payload declares. Only the listed dwords
                // change, so the rest of the page (code, data, strings) survives
                // whatever the memory manager did to it.
                std::vector<std::uint8_t> page(0x1000, 0);
                void* page_address = reinterpret_cast<void*>(base + header->VirtualAddress);
                if (!read_remote(process, page_address, page.data(), page.size()))
                {
                    err = "cannot read relocation page";
                    return false;
                }
                struct cross_patch
                {
                    std::uint32_t rva;
                    std::uint32_t value;
                };
                std::vector<cross_patch> cross_patches;

                for (std::size_t i = 0; i < count; ++i)
                {
                    const WORD entry = entries[i];
                    const WORD type = entry >> 12;
                    const WORD offset = entry & 0x0FFF;
                    if (type == IMAGE_REL_BASED_ABSOLUTE)
                        continue;
                    if (type != IMAGE_REL_BASED_HIGHLOW)
                    {
                        err = "unsupported relocation type " + std::to_string(type);
                        return false;
                    }
                    const auto target_rva = header->VirtualAddress + offset;
                    std::uint32_t file_value = 0;
                    const auto* source = image.rva_ptr(target_rva);
                    if (!source)
                    {
                        err = "relocation target is outside the payload";
                        return false;
                    }
                    std::memcpy(&file_value, source, sizeof(file_value));
                    const std::uint32_t patched = file_value + delta;
                    if (offset + 4 <= page.size())
                        std::memcpy(page.data() + offset, &patched, sizeof(patched));
                    else
                        cross_patches.push_back({ target_rva, patched });
                }

                write_window window(process, page_address, page.size());
                if (!window.ok() || !window.write(page.data(), page.size()))
                {
                    err = "cannot patch relocation page";
                    return false;
                }

                for (const auto& cp : cross_patches)
                {
                    write_window cross(process, reinterpret_cast<void*>(base + cp.rva), sizeof(cp.value));
                    if (!cross.ok() || !cross.write(&cp.value, sizeof(cp.value)))
                    {
                        err = "cannot write cross-page relocation";
                        return false;
                    }
                }

                consumed += header->SizeOfBlock;
            }
            return true;
        }

        inline bool equals_ignore_case(const std::string& left, const std::string& right)
        {
            if (left.size() != right.size())
                return false;
            for (std::size_t i = 0; i < left.size(); ++i)
            {
                char a = left[i];
                char b = right[i];
                if (a >= 'A' && a <= 'Z')
                    a = static_cast<char>(a + 32);
                if (b >= 'A' && b <= 'Z')
                    b = static_cast<char>(b + 32);
                if (a != b)
                    return false;
            }
            return true;
        }

        // ---- imports ----
        struct local_module_cache
        {
            struct entry
            {
                std::string name;
                HMODULE module = nullptr;
            };
            std::vector<entry> modules;

            HMODULE obtain(const std::string& name)
            {
                for (auto& item : modules)
                    if (equals_ignore_case(item.name, name))
                        return item.module;
                HMODULE handle = LoadLibraryA(name.c_str());
                modules.push_back({ name, handle });
                return handle;
            }
        };

        inline FARPROC resolve_pe_export(HMODULE mod, LPCSTR symbol, local_module_cache& cache,
                                         int depth = 0)
        {
            if (!mod || !symbol || depth > 16)
                return nullptr;
            const auto base = reinterpret_cast<const std::uint8_t*>(mod);
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                return nullptr;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE ||
                nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC)
                return nullptr;
            const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
            if (!dir.VirtualAddress || !dir.Size)
                return nullptr;
            const auto* exp =
                reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
            const auto* functions =
                reinterpret_cast<const std::uint32_t*>(base + exp->AddressOfFunctions);
            const auto* names =
                reinterpret_cast<const std::uint32_t*>(base + exp->AddressOfNames);
            const auto* ordinals =
                reinterpret_cast<const std::uint16_t*>(base + exp->AddressOfNameOrdinals);

            std::uint32_t rva = 0;
            const auto raw = reinterpret_cast<std::uintptr_t>(symbol);
            if (raw <= 0xFFFFu)
            {
                const auto ord = static_cast<std::uint32_t>(raw);
                if (ord < exp->Base)
                    return nullptr;
                const auto idx = ord - exp->Base;
                if (idx >= exp->NumberOfFunctions)
                    return nullptr;
                rva = functions[idx];
            }
            else
            {
                for (std::uint32_t i = 0; i < exp->NumberOfNames; ++i)
                {
                    const char* entry_name = reinterpret_cast<const char*>(base + names[i]);
                    if (std::strcmp(entry_name, symbol) == 0)
                    {
                        const auto idx = ordinals[i];
                        if (idx < exp->NumberOfFunctions)
                            rva = functions[idx];
                        break;
                    }
                }
            }
            if (!rva)
                return nullptr;
            if (rva >= dir.VirtualAddress && rva < dir.VirtualAddress + dir.Size)
            {
                const char* fwd = reinterpret_cast<const char*>(base + rva);
                const char* dot = std::strchr(fwd, '.');
                if (!dot || dot == fwd || !dot[1])
                    return nullptr;
                std::string fwd_dll(fwd, dot);
                fwd_dll += ".dll";
                HMODULE fwd_mod = cache.obtain(fwd_dll);
                if (!fwd_mod)
                    return nullptr;
                if (dot[1] == '#')
                {
                    const auto ord =
                        static_cast<std::uintptr_t>(std::strtoul(dot + 2, nullptr, 10));
                    return resolve_pe_export(fwd_mod, reinterpret_cast<LPCSTR>(ord), cache,
                                             depth + 1);
                }
                return resolve_pe_export(fwd_mod, dot + 1, cache, depth + 1);
            }
            return reinterpret_cast<FARPROC>(const_cast<std::uint8_t*>(base + rva));
        }

        inline bool resolve_imports(HANDLE process, DWORD pid, const pe32& image,
                                    std::uintptr_t base, std::string& err)
        {
            const auto directory_rva = image.directory_rva(IMAGE_DIRECTORY_ENTRY_IMPORT);
            if (!directory_rva)
                return true;

            local_module_cache cache;
            std::uint32_t descriptor_index = 0;

            for (;; ++descriptor_index)
            {
                const auto* descriptor = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(
                    image.rva_ptr(directory_rva + descriptor_index * sizeof(IMAGE_IMPORT_DESCRIPTOR)));
                if (!descriptor || !descriptor->Name)
                    break;

                const char* dll_name = reinterpret_cast<const char*>(image.rva_ptr(descriptor->Name));
                if (!dll_name)
                {
                    err = "import descriptor has an unreadable name";
                    return false;
                }
                const std::string name(dll_name);

                const std::wstring wide_name(name.begin(), name.end());
                DWORD remote_module = 0;
                if (!remote_load_library(process, pid, wide_name, remote_module, err))
                {
                    err = "cannot load " + name + ": " + err;
                    return false;
                }

                HMODULE local_module = cache.obtain(name);
                if (!local_module)
                {
                    err = "cannot resolve " + name + " locally";
                    return false;
                }

                const auto local_base = reinterpret_cast<uintptr_t>(local_module);
                const auto thunk_rva = descriptor->OriginalFirstThunk ? descriptor->OriginalFirstThunk
                                                                      : descriptor->FirstThunk;
                std::uint32_t index = 0;
                for (;; ++index)
                {
                    const auto* thunk = reinterpret_cast<const std::uint32_t*>(
                        image.rva_ptr(thunk_rva + index * sizeof(std::uint32_t)));
                    if (!thunk || !*thunk)
                        break;
                    const std::uint32_t value = *thunk;

                    FARPROC resolved = nullptr;
                    if (value & IMAGE_ORDINAL_FLAG32)
                    {
                        const auto ord = reinterpret_cast<LPCSTR>(value & 0xFFFFu);
                        resolved = resolve_pe_export(local_module, ord, cache);
                        if (!resolved)
                            resolved = GetProcAddress(local_module, ord);
                    }
                    else
                    {
                        const char* symbol =
                            reinterpret_cast<const char*>(image.rva_ptr(value & 0x7FFFFFFFu));
                        if (symbol)
                        {
                            resolved = resolve_pe_export(local_module, symbol + 2, cache); // skip Hint
                            if (!resolved)
                                resolved = GetProcAddress(local_module, symbol + 2);
                        }
                    }
                    if (!resolved)
                    {
                        err = "unresolved import in " + name;
                        return false;
                    }

                    // Map the resolved address through its real owner module.
                    MEMORY_BASIC_INFORMATION owner_info{};
                    if (VirtualQuery(reinterpret_cast<const void*>(resolved), &owner_info,
                                     sizeof(owner_info)) != sizeof(owner_info) ||
                        !owner_info.AllocationBase)
                    {
                        err = "cannot locate the owner of an import";
                        return false;
                    }
                    const auto local_owner =
                        reinterpret_cast<uintptr_t>(owner_info.AllocationBase);
                    wchar_t owner_path[MAX_PATH]{};
                    if (!GetModuleFileNameW(static_cast<HMODULE>(owner_info.AllocationBase),
                                            owner_path, MAX_PATH))
                    {
                        err = "cannot name the owner of an import";
                        return false;
                    }
                    std::wstring owner_name = owner_path;
                    const auto slash = owner_name.find_last_of(L"\\/");
                    if (slash != std::wstring::npos)
                        owner_name = owner_name.substr(slash + 1);

                    DWORD remote_owner = 0;
                    if (!remote_load_library(process, pid, owner_name, remote_owner, err))
                    {
                        err = "cannot load the owner of an import: " + err;
                        return false;
                    }
                    const auto remote_value = static_cast<std::uint32_t>(
                        remote_owner + (reinterpret_cast<uintptr_t>(resolved) - local_owner));

                    void* slot = reinterpret_cast<void*>(base + descriptor->FirstThunk +
                                                         index * sizeof(std::uint32_t));
                    write_window window(process, slot, sizeof(std::uint32_t));
                    if (!window.ok() || !window.write(&remote_value, sizeof(remote_value)))
                    {
                        err = "cannot patch the import table";
                        return false;
                    }
                }
            }
            return true;
        }

        // ---- TLS ----
        struct tls_directory
        {
            std::uint32_t start_raw = 0;
            std::uint32_t end_raw = 0;
            std::uint32_t address_index = 0;
            std::uint32_t address_callbacks = 0;
            std::uint32_t zero_fill = 0;
            std::uint32_t characteristics = 0;
        };

        inline bool read_tls_directory(const pe32& image, tls_directory& out, std::string& err)
        {
            out = {};
            const auto rva = image.directory_rva(IMAGE_DIRECTORY_ENTRY_TLS);
            if (!rva)
                return false;
            const auto* directory =
                reinterpret_cast<const IMAGE_TLS_DIRECTORY32*>(image.rva_ptr(rva));
            if (!directory)
            {
                err = "TLS directory is unreadable";
                return true;
            }
            out.start_raw = directory->StartAddressOfRawData;
            out.end_raw = directory->EndAddressOfRawData;
            out.address_index = directory->AddressOfIndex;
            out.address_callbacks = directory->AddressOfCallBacks;
            out.zero_fill = directory->SizeOfZeroFill;
            out.characteristics = directory->Characteristics;
            return true;
        }

        inline bool initialise_thread_tls(HANDLE process, DWORD pid, std::uint32_t index,
                                          const std::vector<std::uint8_t>& image_template,
                                          std::uint32_t zero_fill, std::string& err)
        {
            const std::size_t block_size =
                [&]
            {
                std::size_t wanted = image_template.size() + zero_fill;
                if (wanted < 0x1000)
                    wanted = 0x1000;
                return (wanted + 0xFFF) & ~std::size_t(0xFFF);
            }();

            HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snapshot == INVALID_HANDLE_VALUE)
            {
                err = "thread enumeration failed";
                return false;
            }

            THREADENTRY32 entry{ sizeof(entry) };
            bool ok = true;
            if (Thread32First(snapshot, &entry))
            {
                do
                {
                    if (entry.th32OwnerProcessID != pid)
                        continue;
                    HANDLE thread = OpenThread(THREAD_QUERY_INFORMATION, FALSE,
                                               entry.th32ThreadID);
                    if (!thread)
                        continue;

                    struct
                    {
                        LONG exit_status;
                        void* teb;
                        void* client_id[2];
                        std::uint32_t affinity;
                        LONG priority;
                        LONG base_priority;
                    } info{};
                    if (nt().query_thread(thread, 0, &info, sizeof(info), nullptr) >= 0 && info.teb)
                    {
                        // x86 TEB: ThreadLocalStoragePointer at +0x2C.
                        std::uint32_t pointer_array = 0;
                        if (read_remote(process,
                                        static_cast<const std::uint8_t*>(info.teb) + 0x2C,
                                        &pointer_array, sizeof(pointer_array)) &&
                            pointer_array)
                        {
                            void* slot_address = reinterpret_cast<void*>(
                                pointer_array + index * sizeof(std::uint32_t));
                            std::uint32_t existing = 0;
                            if (read_remote(process, slot_address, &existing, sizeof(existing)) &&
                                !existing)
                            {
                                void* block = VirtualAllocEx(process, nullptr, block_size,
                                                             MEM_COMMIT | MEM_RESERVE,
                                                             PAGE_READWRITE);
                                if (block)
                                {
                                    if (!image_template.empty())
                                        write_remote(process, block, image_template.data(),
                                                     image_template.size());
                                    write_window window(process, slot_address,
                                                        sizeof(std::uint32_t));
                                    const std::uint32_t value =
                                        static_cast<std::uint32_t>(
                                            reinterpret_cast<uintptr_t>(block));
                                    if (!window.ok() ||
                                        !window.write(&value, sizeof(value)))
                                        ok = false;
                                }
                            }
                        }
                    }
                    CloseHandle(thread);
                } while (Thread32Next(snapshot, &entry));
            }
            CloseHandle(snapshot);
            if (!ok)
                err = "cannot seed a thread's TLS slot";
            return ok;
        }

        // ---- PEB module list ----
        struct peb_offsets
        {
            static constexpr std::uint32_t ldr = 0x0C;         // PEB->Ldr
            static constexpr std::uint32_t load_order = 0x0C;  // PEB_LDR_DATA
            static constexpr std::uint32_t memory_order = 0x14;
            static constexpr std::uint32_t init_order = 0x1C;
        };

        // x86 LDR_DATA_TABLE_ENTRY prefix. Field offsets are the ones the
        // client asserts in loaded_modules.hpp (DllBase 0x18, SizeOfImage 0x20,
        // BaseDllName 0x2C).
#pragma pack(push, 1)
        struct ldr_entry
        {
            std::uint32_t load_flink;
            std::uint32_t load_blink;
            std::uint32_t memory_flink;
            std::uint32_t memory_blink;
            std::uint32_t init_flink;
            std::uint32_t init_blink;
            std::uint32_t dll_base;       // 0x18
            std::uint32_t entry_point;    // 0x1C
            std::uint32_t size_of_image;  // 0x20
            std::uint16_t full_name_length;  // 0x24
            std::uint16_t full_name_maximum;
            std::uint32_t full_name_buffer;
            std::uint16_t base_name_length;  // 0x2C
            std::uint16_t base_name_maximum;
            std::uint32_t base_name_buffer;
            std::uint32_t flags;             // 0x34
            std::uint16_t load_count;        // 0x38
            std::uint16_t tls_index;         // 0x3A
            std::uint32_t hash_flink;        // 0x3C
            std::uint32_t hash_blink;        // 0x40
            std::uint32_t field_44;          // 0x44 timestamp/checksum
            std::uint32_t field_48;
            std::uint32_t field_4C;
            std::uint32_t inline_50;         // 0x50..0x58 point at entry+0xB0
            std::uint32_t inline_54;
            std::uint32_t inline_58;
            std::uint32_t field_5C;
            std::uint32_t field_60;
            std::uint32_t field_64;
            std::uint32_t field_68;
            std::uint32_t field_6C;
            std::uint32_t field_70;
            std::uint32_t field_74;
            std::uint32_t field_78;
            std::uint32_t field_7C;
        };
#pragma pack(pop)
        static_assert(offsetof(ldr_entry, dll_base) == 0x18, "LDR entry layout");
        static_assert(offsetof(ldr_entry, size_of_image) == 0x20, "LDR entry layout");
        static_assert(offsetof(ldr_entry, base_name_length) == 0x2C, "LDR entry layout");

        // LDRP_IMAGE_DLL | LDRP_ENTRY_PROCESSED | LDRP_ENTRY_INSERTED |
        // LDRP_PROCESS_ATTACH_CALLED | LDRP_DONT_CALL_FOR_THREADS.
        constexpr std::uint32_t ldr_flags_complete = 0x000CC004u;

        inline bool allocate_and_write(HANDLE process, const void* bytes, std::size_t length,
                                       std::uint32_t& out_address)
        {
            void* remote = VirtualAllocEx(process, nullptr, length, MEM_COMMIT | MEM_RESERVE,
                                          PAGE_READWRITE);
            if (!remote)
                return false;
            if (!write_remote(process, remote, bytes, length))
            {
                VirtualFreeEx(process, remote, 0, MEM_RELEASE);
                return false;
            }
            out_address = static_cast<std::uint32_t>(reinterpret_cast<uintptr_t>(remote));
            return true;
        }

        inline bool link_module(HANDLE process, DWORD pid, std::uintptr_t base, const pe32& image,
                                const std::wstring& full_name, const std::wstring& base_name,
                                std::uint32_t tls_index, std::uint32_t entry_point,
                                std::uint32_t flags, std::string& err)
        {
            struct basic_process_information
            {
                void* reserved1;
                void* peb;
                void* reserved2[2];
                std::uintptr_t unique_process_id;
                void* reserved3;
            } info{};

            if (nt().query_process(process, 0, &info, sizeof(info), nullptr) < 0 || !info.peb)
            {
                err = "cannot query the target PEB";
                return false;
            }

            std::uint32_t loader = 0;
            if (!read_remote(process, static_cast<const std::uint8_t*>(info.peb) + peb_offsets::ldr,
                             &loader, sizeof(loader)) ||
                !loader)
            {
                err = "target PEB has no loader data";
                return false;
            }

            std::uint32_t first_entry = 0;
            if (!read_remote(process,
                             reinterpret_cast<const void*>(loader + peb_offsets::load_order),
                             &first_entry, sizeof(first_entry)) ||
                !first_entry)
            {
                err = "target module list is empty";
                return false;
            }
            (void)first_entry;

            std::uint32_t entry_address = 0;
            std::uint32_t full_name_address = 0;
            std::uint32_t base_name_address = 0;

            ldr_entry entry{};
            entry.dll_base = static_cast<std::uint32_t>(base);
            entry.entry_point = entry_point;
            entry.size_of_image = image.image_size();
            entry.flags = flags;
            // Keep the load count high: the client releases its own reference
            // through FreeLibraryAndExitThread, and a manually mapped image must
            // never be unmapped from under the running client.
            entry.load_count = 0x7FFF;
            // LDR_DATA_TABLE_ENTRY.TlsIndex indexes ntdll's *static* TLS module
            // array. Our module is not in that array: exposing a slot index here
            // makes LdrpAllocateTlsForThread read past its bookkeeping on every
            // new thread. 0xFFFF is the documented "no static TLS" value; the
            // CRT's own index lives in AddressOfIndex, which was patched above.
            entry.tls_index = 0xFFFF;

            const auto full_bytes = (full_name.size() + 1) * sizeof(wchar_t);
            const auto base_bytes = (base_name.size() + 1) * sizeof(wchar_t);

            if (!allocate_and_write(process, full_name.c_str(), full_bytes, full_name_address) ||
                !allocate_and_write(process, base_name.c_str(), base_bytes, base_name_address))
            {
                err = "cannot allocate module names in the target";
                return false;
            }

            entry.full_name_length = static_cast<std::uint16_t>(full_name.size() * sizeof(wchar_t));
            entry.full_name_maximum = static_cast<std::uint16_t>(full_bytes);
            entry.full_name_buffer = full_name_address;
            entry.base_name_length = static_cast<std::uint16_t>(base_name.size() * sizeof(wchar_t));
            entry.base_name_maximum = static_cast<std::uint16_t>(base_bytes);
            entry.base_name_buffer = base_name_address;

            constexpr std::uint32_t entry_size = 0x200;
            void* remote_entry = VirtualAllocEx(process, nullptr, entry_size,
                                                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!remote_entry)
            {
                err = "cannot allocate the module entry";
                return false;
            }
            entry_address = static_cast<std::uint32_t>(reinterpret_cast<uintptr_t>(remote_entry));

            // Windows 11 keeps a small inline block at entry+0xB0 referenced by
            // the three pointers at +0x50; the loader dereferences it while
            // initialising a thread.
            entry.inline_50 = entry_address + 0xB0;
            entry.inline_54 = entry_address + 0xB0;
            entry.inline_58 = entry_address + 0xB0;

            // Snapshot the list heads, then splice the entry in at the tail of
            // each list while the target is frozen.
            const std::uint32_t heads[3] = { loader + peb_offsets::load_order,
                                             loader + peb_offsets::memory_order,
                                             loader + peb_offsets::init_order };
            std::uint32_t blink[3]{};
            for (int i = 0; i < 3; ++i)
            {
                std::uint32_t link = 0;
                if (!read_remote(process, reinterpret_cast<const void*>(heads[i] + 4), &link,
                                 sizeof(link)) ||
                    !link)
                {
                    err = "target module list is malformed";
                    return false;
                }
                blink[i] = link;
            }

            std::uint32_t hash_blink = 0;
            (void)hash_blink;

            entry.load_flink = heads[0];
            entry.load_blink = blink[0];
            entry.memory_flink = heads[1];
            entry.memory_blink = blink[1];
            entry.init_flink = heads[2];
            entry.init_blink = blink[2];

            if (!write_remote(process, remote_entry, &entry, sizeof(entry)))
            {
                err = "cannot write the module entry";
                return false;
            }

            for (int i = 0; i < 3; ++i)
            {
                const std::uint32_t link_addr = entry_address + static_cast<std::uint32_t>(i * 8);
                if (!write_remote(process, reinterpret_cast<void*>(blink[i]), &link_addr,
                                  sizeof(link_addr)) ||
                    !write_remote(process, reinterpret_cast<void*>(heads[i] + 4), &link_addr,
                                  sizeof(link_addr)))
                {
                    err = "cannot splice the module into the loader lists";
                    return false;
                }
            }
            return true;
        }

        inline bool run_entry_point(HANDLE process, DWORD pid, std::uintptr_t base,
                                    std::uint32_t entry_rva, std::string& err,
                                    bool ping_only = false,
                                    std::uint32_t tls_index = 0xFFFFFFFFu,
                                    std::uint32_t tls_block = 0)
        {
            // ret 4: pops the thread start argument as well.
            std::uint8_t stub[64]{};
            std::size_t length = 0;
            const auto push = [&](std::uint8_t opcode, std::uint32_t value)
            {
                stub[length++] = opcode;
                std::memcpy(stub + length, &value, sizeof(value));
                length += sizeof(value);
            };

            if (ping_only)
            {
                // Diagnostic path: create a thread that only calls Sleep(1).
                const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
                const auto local_sleep =
                    reinterpret_cast<uintptr_t>(GetProcAddress(kernel, "Sleep"));
                const auto local_base = reinterpret_cast<uintptr_t>(kernel);
                auto remote_kernel = static_cast<uintptr_t>(find_remote_module(pid, L"kernel32.dll"));
                if (!remote_kernel)
                    remote_kernel = local_base;
                const auto sleep_address = remote_kernel + (local_sleep - local_base);
                stub[length++] = 0x6A; // push 1
                stub[length++] = 0x01;
                push(0xB8, static_cast<std::uint32_t>(sleep_address)); // mov eax, Sleep
                stub[length++] = 0xFF; // call eax
                stub[length++] = 0xD0;
                stub[length++] = 0xC2; // ret 4
                stub[length++] = 0x04;
                stub[length++] = 0x00;
            }
            else
            {
                // The CRT reads its variables through TlsSlots[_tls_index]. The
                // entry thread is created after initialise_thread_tls() ran, so
                // its slot is still NULL and the first __declspec(thread)
                // access would fault. Publish the block from inside the new
                // thread, after LdrpInitializeThread has finished.
                if (tls_index != 0xFFFFFFFFu && tls_block)
                {
                    stub[length++] = 0x64; // mov eax, fs:[0x2C]
                    stub[length++] = 0xA1;
                    push(0x00, 0x2C); // placeholder opcode ignored below
                    length -= 5;
                    const std::uint32_t teb_offset = 0x2C;
                    std::memcpy(stub + length, &teb_offset, sizeof(teb_offset));
                    length += sizeof(teb_offset);
                    stub[length++] = 0x85; // test eax, eax
                    stub[length++] = 0xC0;
                    stub[length++] = 0x74; // jz over the store
                    stub[length++] = 0x0A;
                    stub[length++] = 0xC7; // mov dword ptr [eax+index*4], block
                    stub[length++] = 0x80;
                    const std::uint32_t slot_offset = tls_index * sizeof(std::uint32_t);
                    std::memcpy(stub + length, &slot_offset, sizeof(slot_offset));
                    length += sizeof(slot_offset);
                    std::memcpy(stub + length, &tls_block, sizeof(tls_block));
                    length += sizeof(tls_block);
                }
                stub[length++] = 0x6A; // push 0  (lpReserved)
                stub[length++] = 0x00;
                stub[length++] = 0x6A; // push 1  (DLL_PROCESS_ATTACH)
                stub[length++] = 0x01;
                push(0x68, static_cast<std::uint32_t>(base)); // push hInstance
                push(0xB8, static_cast<std::uint32_t>(base + entry_rva)); // mov eax, entry
                stub[length++] = 0xFF; // call eax
                stub[length++] = 0xD0;
                // ret 4: also pops the single argument CreateRemoteThread pushed for
                // the thread start routine, so the stack is balanced when the
                // thread trampoline resumes.
                stub[length++] = 0xC2;
                stub[length++] = 0x04;
                stub[length++] = 0x00;
            }

            void* remote = VirtualAllocEx(process, nullptr, length, MEM_COMMIT | MEM_RESERVE,
                                          PAGE_EXECUTE_READWRITE);
            if (!remote)
            {
                err = "cannot allocate the entry stub";
                return false;
            }
            bool ok = write_remote(process, remote, stub, length);
            DWORD code = 0;
            if (ok)
                ok = remote_call(process, remote, nullptr, code, err);
            VirtualFreeEx(process, remote, 0, MEM_RELEASE);
            return ok;
        }
    } // namespace detail

    // Maps `image` (raw file bytes of a PE32 DLL) into `process`. The payload
    // never touches the target's disk view: the staging file is delete-on-close
    // and disappears as soon as the image section exists.
    inline mapped map_module(HANDLE process, DWORD pid, const std::string& image,
                             const std::wstring& module_name,
                             std::uintptr_t forced_base = 0, bool run_entry = true,
                             bool ping_thread = false, bool skip_tls = false, bool link_peb = true,
                             std::uint32_t ldr_flags = detail::ldr_flags_complete)
    {
        mapped result;
        using namespace detail;

        if (!nt().load())
        {
            result.error = "ntdll entry points are unavailable";
            return result;
        }

        pe32 parsed;
        if (!parsed.parse(image, result.error))
            return result;

        HANDLE section = nullptr;
        if (!create_image_section(image, section, result.error))
            return result;

        auto preferred =
            static_cast<std::uintptr_t>(forced_base ? forced_base
                                                    : parsed.nt->OptionalHeader.ImageBase);
        std::uintptr_t base = preferred;
        SIZE_T view_size = 0;
        LONG status = nt().map_view(section, process, reinterpret_cast<void**>(&base), 0, 0,
                                    nullptr, &view_size, 1 /*ViewShare*/, 0, PAGE_READONLY);
        if (status < 0)
        {
            // Preferred base busy: let the kernel choose and relocate.
            base = 0;
            view_size = 0;
            status = nt().map_view(section, process, reinterpret_cast<void**>(&base), 0, 0,
                                   nullptr, &view_size, 1, 0, PAGE_READONLY);
        }
        CloseHandle(section);

        if (status < 0 || !base)
        {
            result.error = "NtMapViewOfSection failed (0x" + std::to_string(status) + ")";
            return result;
        }

        result.base = base;
        result.map_status = status;
        result.preferred_base = parsed.image_base();
        result.relocated = base != parsed.image_base();

#ifdef SC_MM_TRACE
        {
            std::uint8_t probe_bytes[5]{};
            ReadProcessMemory(process, reinterpret_cast<void*>(base + 0x12B7), probe_bytes, 5,
                              nullptr);
            std::fprintf(stderr, "[mm] after map: %02X %02X %02X %02X %02X (status=0x%08X)\n",
                         probe_bytes[0], probe_bytes[1], probe_bytes[2], probe_bytes[3],
                         probe_bytes[4], static_cast<unsigned>(status));
        }
#endif

        if (!apply_relocations(process, parsed, base, result.error))
        {
            nt().unmap_view(process, reinterpret_cast<void*>(base));
            return result;
        }

        if (!resolve_imports(process, pid, parsed, base, result.error))
        {
            nt().unmap_view(process, reinterpret_cast<void*>(base));
            return result;
        }

        // TLS: hand the image a real TLS slot, seed every live thread, then
        // publish the slot index so the CRT finds its own variables.
        tls_directory tls;
        std::string tls_error;
        const bool has_tls = !skip_tls && read_tls_directory(parsed, tls, tls_error);
        std::uint32_t entry_tls_block = 0;
        if (has_tls)
        {
            const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
            const auto tls_alloc =
                reinterpret_cast<uintptr_t>(GetProcAddress(kernel, "TlsAlloc"));
            DWORD slot = 0;
            if (!tls_alloc || !remote_call(process, reinterpret_cast<void*>(tls_alloc), nullptr,
                                           slot, result.error))
            {
                if (result.error.empty())
                    result.error = "TlsAlloc is unavailable";
                nt().unmap_view(process, reinterpret_cast<void*>(base));
                return result;
            }
            if (slot == 0xFFFFFFFFu)
            {
                result.error = "no free TLS slot in the target";
                nt().unmap_view(process, reinterpret_cast<void*>(base));
                return result;
            }
            result.tls_index = slot;

            const auto raw_size = tls.end_raw > tls.start_raw ? tls.end_raw - tls.start_raw : 0;
            std::vector<std::uint8_t> image_template(raw_size, 0);
            if (raw_size)
            {
                const auto* raw = parsed.rva_ptr(tls.start_raw -
                                                 parsed.nt->OptionalHeader.ImageBase);
                if (raw)
                    std::memcpy(image_template.data(), raw, raw_size);
            }

            if (!initialise_thread_tls(process, pid, slot, image_template, tls.zero_fill,
                                       result.error))
            {
                nt().unmap_view(process, reinterpret_cast<void*>(base));
                return result;
            }

            if (run_entry)
            {
                std::size_t wanted = image_template.size() + tls.zero_fill;
                if (wanted < 0x1000)
                    wanted = 0x1000;
                const std::size_t block_size = (wanted + 0xFFF) & ~std::size_t(0xFFF);
                void* block = VirtualAllocEx(process, nullptr, block_size,
                                             MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                if (block)
                {
                    if (!image_template.empty())
                        write_remote(process, block, image_template.data(), image_template.size());
                    entry_tls_block = static_cast<std::uint32_t>(reinterpret_cast<uintptr_t>(block));
                }
            }

            // AddressOfIndex is an absolute VA in the payload; both the
            // preferred base and the mapped base are x86 addresses.
            void* index_address = reinterpret_cast<void*>(
                base + (tls.address_index - parsed.nt->OptionalHeader.ImageBase));
            write_window window(process, index_address, sizeof(std::uint32_t));
            if (!window.ok() || !window.write(&slot, sizeof(slot)))
            {
                result.error = "cannot publish the TLS index";
                nt().unmap_view(process, reinterpret_cast<void*>(base));
                return result;
            }
        }

        // Freeze the target only while the loader lists are spliced so the
        // snapshot cannot race a real LoadLibrary in another thread.
        const LONG suspended = link_peb ? nt().suspend_process(process) : -1;
        const auto full_name = module_name;
        const auto base_name = module_name;
        const bool linked =
            !link_peb || link_module(process, pid, base, parsed, full_name, base_name,
                                     result.tls_index,
                                     0,
                                     ldr_flags, result.error);
        LONG resumed = -1;
        if (suspended >= 0)
            resumed = nt().resume_process(process);
#ifdef SC_MM_TRACE
        std::fprintf(stderr, "[mm] suspend=0x%08X resume=0x%08X linked=%d\n",
                     static_cast<unsigned>(suspended), static_cast<unsigned>(resumed),
                     linked ? 1 : 0);
#endif

        if (!linked)
        {
            nt().unmap_view(process, reinterpret_cast<void*>(base));
            return result;
        }

        if (ping_thread)
        {
            if (!run_entry_point(process, pid, base, parsed.entry_rva(), result.error, true))
            {
                nt().unmap_view(process, reinterpret_cast<void*>(base));
                return result;
            }
        }
        else if (run_entry &&
                 !run_entry_point(process, pid, base, parsed.entry_rva(), result.error, false,
                                  result.tls_index, entry_tls_block))
        {
            nt().unmap_view(process, reinterpret_cast<void*>(base));
            return result;
        }

        result.ok = true;
        return result;
    }

    // Export RVA read straight from the payload bytes (the manual path never
    // lays a file down, so injector::export_rva cannot be used).
    inline std::uintptr_t export_rva_from_memory(const std::string& image, const char* wanted)
    {
        detail::pe32 parsed;
        std::string ignored;
        if (!parsed.parse(image, ignored))
            return 0;
        const auto directory_rva = parsed.directory_rva(IMAGE_DIRECTORY_ENTRY_EXPORT);
        const auto directory_size = parsed.directory_size(IMAGE_DIRECTORY_ENTRY_EXPORT);
        if (!directory_rva || !directory_size)
            return 0;
        const auto* directory =
            reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(parsed.rva_ptr(directory_rva));
        if (!directory)
            return 0;
        const auto* names = reinterpret_cast<const std::uint32_t*>(
            parsed.rva_ptr(directory->AddressOfNames));
        const auto* ordinals = reinterpret_cast<const std::uint16_t*>(
            parsed.rva_ptr(directory->AddressOfNameOrdinals));
        const auto* functions = reinterpret_cast<const std::uint32_t*>(
            parsed.rva_ptr(directory->AddressOfFunctions));
        if (!names || !ordinals || !functions)
            return 0;
        for (std::uint32_t i = 0; i < directory->NumberOfNames; ++i)
        {
            const char* name = reinterpret_cast<const char*>(parsed.rva_ptr(names[i]));
            if (name && std::strcmp(name, wanted) == 0)
                return functions[ordinals[i]];
        }
        return 0;
    }

    inline bool unmap_module(HANDLE process, std::uintptr_t base)
    {
        if (VirtualFreeEx(process, reinterpret_cast<void*>(base), 0, MEM_RELEASE))
            return true;
        if (!detail::nt().load())
            return false;
        return detail::nt().unmap_view(process, reinterpret_cast<void*>(base)) >= 0;
    }

    inline void wipe_pe_header(DWORD pid, std::uintptr_t base)
    {
        if (!pid || !base)
            return;
        HANDLE process = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_WRITE, FALSE, pid);
        if (!process)
            return;
        std::array<std::byte, 0x1000> zeros{};
        DWORD old_prot = 0;
        if (VirtualProtectEx(process, reinterpret_cast<void*>(base), zeros.size(),
                             PAGE_READWRITE, &old_prot))
        {
            WriteProcessMemory(process, reinterpret_cast<void*>(base), zeros.data(), zeros.size(),
                               nullptr);
            DWORD ignored = 0;
            VirtualProtectEx(process, reinterpret_cast<void*>(base), zeros.size(), old_prot,
                             &ignored);
        }
        CloseHandle(process);
    }
} // namespace core::mm
