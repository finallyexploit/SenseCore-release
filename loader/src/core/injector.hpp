#pragma once

// External x86 injector for csgo.exe plus the SenseCore session handoff.
// Everything here is header-only so the loader target only needs one new TU
// (core/payload_handler.cpp) if it ever grows; currently inline.

#include <windows.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <winreg.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace core::inject
{
    struct status
    {
        bool ok = false;
        std::string message;
    };

    inline DWORD find_pid(const wchar_t* exe)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
            return 0;

        PROCESSENTRY32W pe{ sizeof(pe) };
        DWORD pid = 0;
        if (Process32FirstW(snap, &pe))
        {
            do
            {
                if (_wcsicmp(pe.szExeFile, exe) == 0 && pe.cntThreads > 2)
                {
                    pid = pe.th32ProcessID;
                    break;
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
        return pid;
    }

    inline BOOL CALLBACK game_window_proc(HWND hwnd, LPARAM lp)
    {
        wchar_t cls[64]{};
        GetClassNameW(hwnd, cls, 64);
        if (_wcsicmp(cls, L"Valve001") == 0 && IsWindowVisible(hwnd))
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid)
            {
                *reinterpret_cast<DWORD*>(lp) = pid;
                return FALSE;
            }
        }
        return TRUE;
    }

    // The legacy build rewrites its PEB image name (Toolhelp reports "c"), so
    // the game window is the reliable anchor. Toolhelp stays as a fallback.
    inline DWORD find_game_pid()
    {
        DWORD pid = 0;
        EnumWindows(game_window_proc, reinterpret_cast<LPARAM>(&pid));
        if (pid)
            return pid;
        pid = find_pid(L"csgo.exe");
        if (!pid)
            pid = find_pid(L"c");
        return pid;
    }

    inline std::wstring steam_root()
    {
        wchar_t buf[MAX_PATH]{};
        DWORD size = sizeof(buf);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath",
                         RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS && buf[0])
            return buf;

        wchar_t pf[MAX_PATH]{};
        DWORD len = GetEnvironmentVariableW(L"ProgramFiles(x86)", pf, MAX_PATH);
        if (!len)
            len = GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH);
        if (!len)
            return {};
        return std::wstring(pf, len) + L"\\Steam";
    }

    // Every library root from steamapps/libraryfolders.vdf plus the main one.
    inline std::vector<std::filesystem::path> steam_libraries()
    {
        std::vector<std::filesystem::path> libs;
        const auto root = steam_root();
        if (root.empty())
            return libs;

        libs.emplace_back(root);

        std::ifstream vdf(std::filesystem::path(root) / L"steamapps" / L"libraryfolders.vdf");
        std::string line;
        while (std::getline(vdf, line))
        {
            const auto key = line.find("\"path\"");
            if (key == std::string::npos)
                continue;
            const auto first = line.find('"', key + 6);
            const auto second = first == std::string::npos ? first : line.find('"', first + 1);
            if (second == std::string::npos)
                continue;
            std::string value = line.substr(first + 1, second - first - 1);
            std::wstring wide(value.begin(), value.end());
            for (auto& ch : wide)
                if (ch == L'/')
                    ch = L'\\';
            if (!wide.empty())
                libs.emplace_back(wide);
        }
        return libs;
    }

    // Locate the legacy CS:GO executable (app 4465480) across Steam libraries.
    inline std::filesystem::path find_game_exe()
    {
        for (const auto& lib : steam_libraries())
        {
            const auto steamapps = lib / L"steamapps";

            std::ifstream acf(steamapps / L"appmanifest_4465480.acf");
            std::string line;
            while (std::getline(acf, line))
            {
                const auto key = line.find("\"installdir\"");
                if (key == std::string::npos)
                    continue;
                const auto first = line.find('"', key + 11);
                const auto second = first == std::string::npos ? first : line.find('"', first + 1);
                if (second == std::string::npos)
                    continue;
                std::string value = line.substr(first + 1, second - first - 1);
                std::wstring wide(value.begin(), value.end());
                const auto candidate = steamapps / L"common" / wide / L"csgo.exe";
                if (std::filesystem::exists(candidate))
                    return candidate;
            }

            for (const wchar_t* name : { L"csgo legacy", L"Counter-Strike Global Offensive" })
            {
                const auto candidate = steamapps / L"common" / name / L"csgo.exe";
                if (std::filesystem::exists(candidate))
                    return candidate;
            }
        }
        return {};
    }

    inline bool wait_for_pid(const wchar_t* exe, int timeout_ms, DWORD& out_pid);
    inline uintptr_t module_base(DWORD pid, const wchar_t* module);

    inline bool wait_for_game(DWORD& pid, int timeout_ms)    {
        const DWORD start = GetTickCount();
        while (GetTickCount() - start < static_cast<DWORD>(timeout_ms))
        {
            pid = find_game_pid();
            if (pid)
                return true;
            // Steam can pop a modal "Error!" dialog instead of starting the game.
            if (FindWindowW(nullptr, L"Error!"))
            {
                pid = 0;
                return false;
            }
            Sleep(500);
        }
        pid = 0;
        return false;
    }

    // The client only initializes once the match modules are mapped. At the
    // main menu matchmaking.dll/server.dll are absent, so the loader waits for
    // the player to connect instead of injecting too early.
    inline bool modules_ready(DWORD pid)
    {
        static const wchar_t* const required[] = {
            L"matchmaking.dll", L"server.dll", L"client.dll", L"engine.dll",
            L"materialsystem.dll", L"studiorender.dll", L"shaderapidx9.dll",
            L"serverbrowser.dll"};

        for (const auto* name : required)
            if (!module_base(pid, name))
                return false;
        return true;
    }

    inline bool process_alive(DWORD pid)
    {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h)
            return false;
        DWORD code = 0;
        const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
        CloseHandle(h);
        return alive;
    }

    inline std::string missing_modules(DWORD pid)
    {
        static const wchar_t* const required[] = {
            L"matchmaking.dll", L"server.dll", L"client.dll", L"engine.dll",
            L"materialsystem.dll", L"studiorender.dll", L"shaderapidx9.dll",
            L"serverbrowser.dll"};

        std::string out;
        for (const auto* name : required)
        {
            if (module_base(pid, name))
                continue;
            if (!out.empty())
                out += ", ";
            for (const wchar_t* p = name; *p; ++p)
                out.push_back(static_cast<char>(*p));
        }
        return out;
    }

    inline bool wait_for_modules(DWORD& pid, int timeout_ms,
                                 const std::function<void(const std::string&)>& on_tick = {})
    {
        const DWORD start = GetTickCount();
        int tick = 0;
        while (GetTickCount() - start < static_cast<DWORD>(timeout_ms))
        {
            if (modules_ready(pid))
                return true;
            if (!process_alive(pid))
                return false; // game closed

            if (on_tick && (tick % 5) == 0)
            {
                const auto missing = missing_modules(pid);
                if (!missing.empty())
                    on_tick("Waiting: " + missing);
            }
            ++tick;
            Sleep(1000);
        }
        return false;
    }

    inline bool ensure_steam(std::string& err)
    {
        DWORD pid = 0;
        if (wait_for_pid(L"steam.exe", 1, pid))
            return true;

        const auto root = steam_root();
        if (root.empty())
        {
            err = "Steam not installed";
            return false;
        }
        const auto steam = std::filesystem::path(root) / L"steam.exe";
        if (!std::filesystem::exists(steam))
        {
            err = "steam.exe not found";
            return false;
        }
        ShellExecuteW(nullptr, L"open", steam.c_str(), L"-silent", nullptr, SW_SHOWNORMAL);
        if (!wait_for_pid(L"steam.exe", 30000, pid))
        {
            err = "Steam did not start";
            return false;
        }
        return true;
    }

    // Start CS:GO ourselves: direct exe first (no Steam overlay), protocol second.
    inline bool launch_game(std::string& err)
    {
        if (!ensure_steam(err))
            return false;

        const auto exe = find_game_exe();
        if (!exe.empty())
        {
            const std::wstring cmd = L"\"" + exe.wstring() + L"\" -insecure -novid";
            STARTUPINFOW si{ sizeof(si) };
            PROCESS_INFORMATION pi{};
            std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
            mutable_cmd.push_back(L'\0');
            const auto workdir = exe.parent_path().wstring();
            if (CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, FALSE,
                               0, nullptr, workdir.c_str(), &si, &pi))
            {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                return true;
            }
        }

        const auto rc = ShellExecuteW(nullptr, L"open", L"steam://rungameid/4465480//-insecure",
                                      nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(rc) <= 32)
        {
            err = "CS:GO not found (app 4465480)";
            return false;
        }
        return true;
    }

    inline bool wait_for_pid(const wchar_t* exe, int timeout_ms, DWORD& out_pid)
    {
        const DWORD start = GetTickCount();
        while (GetTickCount() - start < static_cast<DWORD>(timeout_ms))
        {
            out_pid = find_pid(exe);
            if (out_pid)
                return true;
            Sleep(500);
        }
        out_pid = 0;
        return false;
    }

    inline uintptr_t module_base(DWORD pid, const wchar_t* module)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snap == INVALID_HANDLE_VALUE)
            return 0;

        MODULEENTRY32W me{ sizeof(me) };
        uintptr_t base = 0;
        if (Module32FirstW(snap, &me))
        {
            do
            {
                if (_wcsicmp(me.szModule, module) == 0)
                {
                    base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
                    break;
                }
            } while (Module32NextW(snap, &me));
        }
        CloseHandle(snap);
        return base;
    }

    inline bool wait_for_module(DWORD pid, const wchar_t* module, int timeout_ms, uintptr_t& base)
    {
        const DWORD start = GetTickCount();
        while (GetTickCount() - start < static_cast<DWORD>(timeout_ms))
        {
            base = module_base(pid, module);
            if (base)
                return true;
            Sleep(200);
        }
        return false;
    }

    inline bool create_remote_thread(HANDLE proc, uintptr_t fn, uintptr_t arg,
                                     DWORD* out_code, std::string& err)
    {
        HANDLE th = CreateRemoteThread(proc, nullptr, 0,
                                       reinterpret_cast<LPTHREAD_START_ROUTINE>(fn),
                                       reinterpret_cast<LPVOID>(arg), 0, nullptr);
        if (!th)
        {
            err = "CreateRemoteThread failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        WaitForSingleObject(th, 30000);
        DWORD code = 0;
        GetExitCodeThread(th, &code);
        CloseHandle(th);
        if (out_code)
            *out_code = code;
        return true;
    }

    // LoadLibraryW on a remote path.
    inline bool inject_dll(DWORD pid, const std::wstring& dll_path, std::string& err)
    {
        HANDLE proc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_LIMITED_INFORMATION |
                                      PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                                  FALSE, pid);
        if (!proc)
        {
            err = "OpenProcess failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }

        const size_t bytes = (dll_path.size() + 1) * sizeof(wchar_t);
        void* remote = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!remote)
        {
            err = "VirtualAllocEx failed";
            CloseHandle(proc);
            return false;
        }

        bool ok = WriteProcessMemory(proc, remote, dll_path.c_str(), bytes, nullptr) != FALSE;

        // Resolve LoadLibraryW in the *target* address space: ASLR can place
        // kernel32 at a different base than in the loader.
        const HMODULE local_kernel = GetModuleHandleW(L"kernel32.dll");
        const auto local_fn = reinterpret_cast<uintptr_t>(GetProcAddress(local_kernel, "LoadLibraryW"));
        const uintptr_t local_base = reinterpret_cast<uintptr_t>(local_kernel);
        uintptr_t remote_base = module_base(pid, L"kernel32.dll");
        if (!remote_base)
            remote_base = local_base;
        const uintptr_t load_library = remote_base + (local_fn - local_base);

        DWORD code = 0;
        if (ok)
            ok = create_remote_thread(proc, load_library, reinterpret_cast<uintptr_t>(remote), &code, err);

        VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
        CloseHandle(proc);

        if (!ok)
            return false;
        if (code == 0)
        {
            err = "Target rejected LoadLibraryW";
            return false;
        }
        return true;
    }

    // RVA of an export read straight from the file's PE headers.
    inline uintptr_t export_rva(const std::filesystem::path& file, const char* wanted)
    {
        HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return 0;

        HANDLE map = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr);
        const auto* base = static_cast<const uint8_t*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0));
        uintptr_t result = 0;

        if (base)
        {
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic == IMAGE_DOS_SIGNATURE)
            {
                const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
                if (nt->Signature == IMAGE_NT_SIGNATURE)
                {
                    // The file is mapped raw: RVAs must be translated through
                    // the section table, not used as file offsets directly.
                    const auto rva = [&](DWORD va) -> const uint8_t*
                    {
                        const auto* sec = IMAGE_FIRST_SECTION(nt);
                        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
                        {
                            if (va >= sec->VirtualAddress && va < sec->VirtualAddress + sec->Misc.VirtualSize)
                                return base + sec->PointerToRawData + (va - sec->VirtualAddress);
                        }
                        return base + va;
                    };

                    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
                    if (dir.VirtualAddress && dir.Size)
                    {
                        const auto* exp = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(rva(dir.VirtualAddress));
                        const auto* names = reinterpret_cast<const DWORD*>(rva(exp->AddressOfNames));
                        const auto* ords = reinterpret_cast<const WORD*>(rva(exp->AddressOfNameOrdinals));
                        const auto* funcs = reinterpret_cast<const DWORD*>(rva(exp->AddressOfFunctions));
                        for (DWORD i = 0; i < exp->NumberOfNames; ++i)
                        {
                            const char* name = reinterpret_cast<const char*>(rva(names[i]));
                            if (std::strcmp(name, wanted) == 0)
                            {
                                result = funcs[ords[i]];
                                break;
                            }
                        }
                    }
                }
            }
            UnmapViewOfFile(base);
        }
        if (map)
            CloseHandle(map);
        CloseHandle(h);
        return result;
    }

    // Writes the argument block into the target and invokes a __cdecl export
    // that takes a single pointer.
    inline bool call_one_arg_export(DWORD pid, uintptr_t fn, const void* arg, size_t arg_size,
                                    std::string& err)
    {
        HANDLE proc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_LIMITED_INFORMATION |
                                      PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                                  FALSE, pid);
        if (!proc)
        {
            err = "OpenProcess failed";
            return false;
        }

        void* remote = VirtualAllocEx(proc, nullptr, arg_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!remote)
        {
            err = "VirtualAllocEx(arg) failed";
            CloseHandle(proc);
            return false;
        }

        bool ok = WriteProcessMemory(proc, remote, arg, arg_size, nullptr) != FALSE;
        if (ok)
            ok = create_remote_thread(proc, fn, reinterpret_cast<uintptr_t>(remote), nullptr, err);

        VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
        CloseHandle(proc);
        return ok;
    }
}
