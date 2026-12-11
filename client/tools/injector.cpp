#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

namespace {

std::wstring to_lower(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return s;
}

std::wstring get_exe_dir() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return L".";
        }
        if (len < buf.size() - 1) {
            buf.resize(len);
            break;
        }
        buf.resize(buf.size() * 2);
    }
    size_t pos = buf.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : buf.substr(0, pos);
}

std::wstring resolve_full_path(const std::wstring& path) {
    DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (needed == 0) {
        return path;
    }
    std::wstring out(needed, L'\0');
    DWORD len = GetFullPathNameW(path.c_str(), needed, out.data(), nullptr);
    if (len == 0 || len >= needed) {
        return path;
    }
    out.resize(len);
    return out;
}

std::wstring basename_of(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
}

bool file_exists(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

std::string wide_to_utf8(const std::wstring& ws) {
    if (ws.empty()) {
        return {};
    }
    int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), len, nullptr, nullptr);
    return out;
}

struct ModuleInfo {
    uintptr_t base = 0;
    uint32_t size = 0;
    std::wstring name;
    std::wstring path;
};

bool get_process_modules(DWORD pid, std::vector<ModuleInfo>& out_modules, std::string& err) {
    out_modules.clear();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) {
        err = "CreateToolhelp32Snapshot failed (Win32 " + std::to_string(GetLastError()) + ")";
        return false;
    }
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            ModuleInfo info;
            info.base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
            info.size = me.modBaseSize;
            info.name = to_lower(me.szModule);
            info.path = me.szExePath;
            out_modules.push_back(std::move(info));
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return true;
}

const ModuleInfo* find_module(const std::vector<ModuleInfo>& mods, const wchar_t* lower_name) {
    for (const auto& m : mods) {
        if (m.name == lower_name) {
            return &m;
        }
    }
    return nullptr;
}

bool read_file_bytes(const std::wstring& path, std::vector<uint8_t>& data, std::string& err) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        err = "Cannot open DLL file (Win32 " + std::to_string(GetLastError()) + ")";
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f, &size) || size.QuadPart <= 0 || size.QuadPart > 128 * 1024 * 1024) {
        CloseHandle(f);
        err = "Invalid DLL file size";
        return false;
    }
    data.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    BOOL ok = ReadFile(f, data.data(), static_cast<DWORD>(data.size()), &read, nullptr);
    CloseHandle(f);
    if (!ok || read != data.size()) {
        err = "Failed to read DLL file";
        return false;
    }
    return true;
}

const IMAGE_SECTION_HEADER* rva_to_section(
    uint32_t rva, const IMAGE_SECTION_HEADER* sections, uint16_t num_sections) {
    for (uint16_t i = 0; i < num_sections; ++i) {
        uint32_t va = sections[i].VirtualAddress;
        uint32_t span = std::max(sections[i].Misc.VirtualSize, sections[i].SizeOfRawData);
        if (rva >= va && rva < va + span) {
            return &sections[i];
        }
    }
    return nullptr;
}

bool rva_to_file_offset(
    uint32_t rva, const IMAGE_SECTION_HEADER* sections, uint16_t num_sections, size_t file_size, uint32_t& out_offset) {
    const IMAGE_SECTION_HEADER* sec = rva_to_section(rva, sections, num_sections);
    if (!sec) {
        return false;
    }
    uint32_t delta = rva - sec->VirtualAddress;
    if (delta >= sec->SizeOfRawData) {
        return false;
    }
    uint32_t off = sec->PointerToRawData + delta;
    if (off >= file_size) {
        return false;
    }
    out_offset = off;
    return true;
}

bool extract_diagnostic_rvas(const std::wstring& dll_path, uint32_t& out_state_rva, uint32_t& out_error_rva, std::string& err) {
    std::vector<uint8_t> pe;
    if (!read_file_bytes(dll_path, pe, err)) {
        return false;
    }
    if (pe.size() < sizeof(IMAGE_DOS_HEADER)) {
        err = "The requested DLL is not a valid PE image";
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(pe.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 ||
        static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS32) > pe.size()) {
        err = "The requested DLL is not a valid PE image";
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(pe.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
        !(nt->FileHeader.Characteristics & IMAGE_FILE_DLL)) {
        err = "The source client must be a Windows x86 DLL";
        return false;
    }
    uint16_t num_sections = nt->FileHeader.NumberOfSections;
    size_t sec_offset = static_cast<size_t>(dos->e_lfanew) + FIELD_OFFSET(IMAGE_NT_HEADERS32, OptionalHeader) +
                        nt->FileHeader.SizeOfOptionalHeader;
    if (sec_offset + static_cast<size_t>(num_sections) * sizeof(IMAGE_SECTION_HEADER) > pe.size()) {
        err = "Invalid PE section table";
        return false;
    }
    const auto* sections = reinterpret_cast<const IMAGE_SECTION_HEADER*>(pe.data() + sec_offset);

    const auto& exp_dir_entry = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (exp_dir_entry.VirtualAddress == 0 || exp_dir_entry.Size < sizeof(IMAGE_EXPORT_DIRECTORY)) {
        err = "This DLL does not export the source client diagnostics";
        return false;
    }
    uint32_t exp_off = 0;
    if (!rva_to_file_offset(exp_dir_entry.VirtualAddress, sections, num_sections, pe.size(), exp_off) ||
        exp_off + sizeof(IMAGE_EXPORT_DIRECTORY) > pe.size()) {
        err = "Invalid export directory";
        return false;
    }
    const auto* exp_dir = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(pe.data() + exp_off);

    uint32_t names_off = 0, funcs_off = 0, ords_off = 0;
    if (!rva_to_file_offset(exp_dir->AddressOfNames, sections, num_sections, pe.size(), names_off) ||
        !rva_to_file_offset(exp_dir->AddressOfFunctions, sections, num_sections, pe.size(), funcs_off) ||
        !rva_to_file_offset(exp_dir->AddressOfNameOrdinals, sections, num_sections, pe.size(), ords_off)) {
        err = "Invalid export tables";
        return false;
    }

    uint32_t status_func_rva = 0;
    uint32_t error_func_rva = 0;
    bool found_status = false;
    bool found_error = false;

    for (DWORD i = 0; i < exp_dir->NumberOfNames; ++i) {
        if (names_off + (i + 1) * 4 > pe.size() || ords_off + (i + 1) * 2 > pe.size()) {
            break;
        }
        uint32_t name_rva = *reinterpret_cast<const uint32_t*>(pe.data() + names_off + i * 4);
        uint32_t name_off = 0;
        if (!rva_to_file_offset(name_rva, sections, num_sections, pe.size(), name_off)) {
            continue;
        }
        const char* name = reinterpret_cast<const char*>(pe.data() + name_off);
        size_t max_len = pe.size() - name_off;
        size_t actual_len = strnlen(name, max_len);
        if (actual_len == max_len) {
            continue;
        }
        uint16_t ord = *reinterpret_cast<const uint16_t*>(pe.data() + ords_off + i * 2);
        if (ord >= exp_dir->NumberOfFunctions || funcs_off + (ord + 1) * 4 > pe.size()) {
            continue;
        }
        uint32_t func_rva = *reinterpret_cast<const uint32_t*>(pe.data() + funcs_off + ord * 4);
        if (std::strcmp(name, "SkeetGetStatus") == 0) {
            status_func_rva = func_rva;
            found_status = true;
        } else if (std::strcmp(name, "SkeetCopyStartupError") == 0) {
            error_func_rva = func_rva;
            found_error = true;
        }
    }

    if (!found_status || !found_error) {
        err = "This DLL does not export the source client diagnostics";
        return false;
    }

    uint32_t status_off = 0;
    if (!rva_to_file_offset(status_func_rva, sections, num_sections, pe.size(), status_off) ||
        status_off + 6 > pe.size() ||
        pe[status_off] != 0xA1 || pe[status_off + 5] != 0xC3) {
        err = "Unrecognized source status getter; no guessed process offsets are used";
        return false;
    }
    uint32_t status_va = 0;
    std::memcpy(&status_va, pe.data() + status_off + 1, 4);
    uint32_t image_base = nt->OptionalHeader.ImageBase;
    if (status_va < image_base) {
        err = "Invalid status RVA";
        return false;
    }
    out_state_rva = status_va - image_base;

    uint32_t error_off = 0;
    if (!rva_to_file_offset(error_func_rva, sections, num_sections, pe.size(), error_off)) {
        err = "Invalid SkeetCopyStartupError offset";
        return false;
    }

    size_t scan_limit = std::min<size_t>(128, pe.size() - error_off);
    std::vector<uint32_t> candidates;
    for (size_t i = 0; i + 5 <= scan_limit; ++i) {
        uint8_t op = pe[error_off + i];
        if (op == 0xC3 || op == 0xC2) {
            break;
        }
        // Check mov reg, imm32 (0xB8..0xBF)
        if (op >= 0xB8 && op <= 0xBF) {
            uint32_t imm = 0;
            std::memcpy(&imm, pe.data() + error_off + i + 1, 4);
            if (imm >= image_base) {
                uint32_t rva = imm - image_base;
                const IMAGE_SECTION_HEADER* sec = rva_to_section(rva, sections, num_sections);
                if (sec && (sec->Characteristics & IMAGE_SCN_MEM_WRITE)) {
                    uint32_t sec_end = sec->VirtualAddress + std::max(sec->Misc.VirtualSize, sec->SizeOfRawData);
                    if (rva + 4096 <= sec_end &&
                        std::find(candidates.begin(), candidates.end(), rva) == candidates.end()) {
                        candidates.push_back(rva);
                    }
                }
            }
        }
    }

    if (candidates.size() != 1) {
        err = "Source error buffer is not uniquely identified by its actual export";
        return false;
    }
    out_error_rva = candidates[0];

    const IMAGE_SECTION_HEADER* state_sec = rva_to_section(out_state_rva, sections, num_sections);
    if (!state_sec || !(state_sec->Characteristics & IMAGE_SCN_MEM_WRITE) ||
        out_state_rva + 4 > state_sec->VirtualAddress + std::max(state_sec->Misc.VirtualSize, state_sec->SizeOfRawData)) {
        err = "Source diagnostic storage exceeds its writable image section";
        return false;
    }
    return true;
}

bool read_remote(HANDLE proc, uintptr_t addr, void* buf, size_t size, std::string& err) {
    SIZE_T read = 0;
    if (!ReadProcessMemory(proc, reinterpret_cast<LPCVOID>(addr), buf, size, &read) || read != size) {
        err = "ReadProcessMemory failed (Win32 " + std::to_string(GetLastError()) + ")";
        return false;
    }
    return true;
}

bool resolve_remote_export(
    HANDLE proc,
    const std::vector<ModuleInfo>& mods,
    const wchar_t* mod_name,
    const char* symbol_name,
    uintptr_t& out_addr,
    std::string& err,
    int depth = 0) {
    if (depth > 8) {
        err = "Export forwarding cycle";
        return false;
    }
    const ModuleInfo* mod = find_module(mods, mod_name);
    if (!mod) {
        err = "Target module not loaded in process";
        return false;
    }
    IMAGE_DOS_HEADER dos{};
    if (!read_remote(proc, mod->base, &dos, sizeof(dos), err)) {
        return false;
    }
    IMAGE_NT_HEADERS32 nt{};
    if (!read_remote(proc, mod->base + dos.e_lfanew, &nt, sizeof(nt), err)) {
        return false;
    }
    if (nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        err = "LoadLibrary target module is not PE32";
        return false;
    }
    const auto& exp_entry = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    IMAGE_EXPORT_DIRECTORY exp_dir{};
    if (!read_remote(proc, mod->base + exp_entry.VirtualAddress, &exp_dir, sizeof(exp_dir), err)) {
        return false;
    }
    if (exp_dir.NumberOfFunctions > 65536 || exp_dir.NumberOfNames > 65536) {
        err = "Invalid export count";
        return false;
    }
    std::vector<uint32_t> name_rvas(exp_dir.NumberOfNames);
    if (exp_dir.NumberOfNames > 0 &&
        !read_remote(proc, mod->base + exp_dir.AddressOfNames, name_rvas.data(), name_rvas.size() * 4, err)) {
        return false;
    }

    for (DWORD i = 0; i < exp_dir.NumberOfNames; ++i) {
        char buf[129]{};
        size_t to_read = std::min<size_t>(128, mod->size - name_rvas[i]);
        if (!read_remote(proc, mod->base + name_rvas[i], buf, to_read, err)) {
            return false;
        }
        if (std::strcmp(buf, symbol_name) != 0) {
            continue;
        }
        uint16_t ordinal = 0;
        if (!read_remote(proc, mod->base + exp_dir.AddressOfNameOrdinals + i * 2, &ordinal, 2, err) ||
            ordinal >= exp_dir.NumberOfFunctions) {
            err = "Invalid export ordinal";
            return false;
        }
        uint32_t func_rva = 0;
        if (!read_remote(proc, mod->base + exp_dir.AddressOfFunctions + ordinal * 4, &func_rva, 4, err)) {
            return false;
        }
        if (func_rva >= exp_entry.VirtualAddress && func_rva < exp_entry.VirtualAddress + exp_entry.Size) {
            char fwd[129]{};
            if (!read_remote(proc, mod->base + func_rva, fwd, 128, err)) {
                return false;
            }
            std::string fwd_str(fwd);
            size_t dot = fwd_str.rfind('.');
            if (dot == std::string::npos) {
                err = "Invalid forwarded export";
                return false;
            }
            std::string target_mod = to_lower_ascii(fwd_str.substr(0, dot)) + ".dll";
            std::string target_sym = fwd_str.substr(dot + 1);
            std::wstring wmod(target_mod.begin(), target_mod.end());
            return resolve_remote_export(proc, mods, wmod.c_str(), target_sym.c_str(), out_addr, err, depth + 1);
        }
        if (func_rva == 0 || func_rva >= mod->size) {
            err = "Export exceeds target module";
            return false;
        }
        out_addr = mod->base + func_rva;
        return true;
    }
    err = std::string("Missing export: ") + symbol_name;
    return false;
}

bool find_csgo_pids(DWORD requested_pid, const std::wstring& expected_game_path, std::vector<DWORD>& out_pids, std::string& err) {
    out_pids.clear();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        err = "CreateToolhelp32Snapshot(PROCESS) failed";
        return false;
    }
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (requested_pid != 0 && pe.th32ProcessID != requested_pid) {
                continue;
            }
            if (to_lower(pe.szExeFile) != L"csgo.exe") {
                continue;
            }
            if (!expected_game_path.empty()) {
                HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                if (!h) {
                    continue;
                }
                wchar_t path_buf[MAX_PATH * 4]{};
                DWORD len = static_cast<DWORD>(std::size(path_buf));
                BOOL ok = QueryFullProcessImageNameW(h, 0, path_buf, &len);
                CloseHandle(h);
                if (!ok || to_lower(resolve_full_path(path_buf)) != to_lower(expected_game_path)) {
                    continue;
                }
            }
            out_pids.push_back(pe.th32ProcessID);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return true;
}

bool inject_dll(HANDLE proc, const std::vector<ModuleInfo>& mods, const std::wstring& dll_path, std::string& err) {
    static const wchar_t* const kRequired[] = {
        L"client.dll", L"engine.dll", L"serverbrowser.dll", L"gameoverlayrenderer.dll"
    };
    for (const wchar_t* req : kRequired) {
        if (!find_module(mods, req)) {
            err = "Game startup is not ready: required module is absent (" + wide_to_utf8(req) + ")";
            return false;
        }
    }
    uintptr_t load_lib_addr = 0;
    if (!resolve_remote_export(proc, mods, L"kernel32.dll", "LoadLibraryW", load_lib_addr, err)) {
        return false;
    }
    size_t byte_len = (dll_path.size() + 1) * sizeof(wchar_t);
    void* remote_mem = VirtualAllocEx(proc, nullptr, byte_len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote_mem) {
        err = "VirtualAllocEx failed (Win32 " + std::to_string(GetLastError()) + ")";
        return false;
    }
    HANDLE thread = nullptr;
    bool completed = false;
    SIZE_T written = 0;
    if (!WriteProcessMemory(proc, remote_mem, dll_path.c_str(), byte_len, &written) || written != byte_len) {
        err = "WriteProcessMemory failed (Win32 " + std::to_string(GetLastError()) + ")";
        VirtualFreeEx(proc, remote_mem, 0, MEM_RELEASE);
        return false;
    }
    thread = CreateRemoteThread(
        proc, nullptr, 0,
        reinterpret_cast<LPTHREAD_START_ROUTINE>(load_lib_addr),
        remote_mem, 0, nullptr);
    if (!thread) {
        err = "CreateRemoteThread failed (Win32 " + std::to_string(GetLastError()) + ")";
        VirtualFreeEx(proc, remote_mem, 0, MEM_RELEASE);
        return false;
    }
    DWORD wait_res = WaitForSingleObject(thread, 15000);
    if (wait_res != WAIT_OBJECT_0) {
        err = "LoadLibrary thread did not finish; its path allocation is retained";
        CloseHandle(thread);
        return false;
    }
    completed = true;
    DWORD exit_code = 0;
    BOOL got_code = GetExitCodeThread(thread, &exit_code);
    CloseHandle(thread);
    if (completed) {
        VirtualFreeEx(proc, remote_mem, 0, MEM_RELEASE);
    }
    if (!got_code || exit_code == 0) {
        err = "Windows LoadLibraryW rejected the source DLL";
        return false;
    }
    return true;
}

void maybe_pause_on_standalone_console() {
    DWORD pids[2]{};
    DWORD count = GetConsoleProcessList(pids, 2);
    if (count == 1) {
        std::printf("\nPress Enter to exit...");
        std::fflush(stdout);
        std::getchar();
    }
}

void print_usage() {
    std::printf(
        "Usage: inject.exe [options]\n"
        "  --dll <path>        Path to skeet_client.dll (defaults to skeet_client.dll next to inject.exe)\n"
        "  --pid <pid>         Target csgo.exe process ID\n"
        "  --game-path <path>  Filter csgo.exe by executable path\n"
        "  --check             Validate the DLL without opening any game process\n"
        "  --inspect           Read startup status without loading the DLL\n"
        "  --help              Show this help\n");
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    std::wstring dll_path;
    std::wstring game_path;
    DWORD requested_pid = 0;
    bool check_only = false;
    bool inspect_only = false;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--help" || arg == L"-h" || arg == L"-?") {
            print_usage();
            return 0;
        } else if ((arg == L"--dll" || arg == L"-DllPath") && i + 1 < argc) {
            dll_path = argv[++i];
        } else if ((arg == L"--pid" || arg == L"-ProcessId") && i + 1 < argc) {
            requested_pid = static_cast<DWORD>(std::wcstoul(argv[++i], nullptr, 10));
        } else if ((arg == L"--game-path" || arg == L"-GamePath") && i + 1 < argc) {
            game_path = resolve_full_path(argv[++i]);
        } else if (arg == L"--check" || arg == L"-Check") {
            check_only = true;
        } else if (arg == L"--inspect" || arg == L"-Inspect") {
            inspect_only = true;
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", wide_to_utf8(arg).c_str());
            print_usage();
            return 1;
        }
    }

    if (check_only && inspect_only) {
        std::fprintf(stderr, "Loader error: Use either --check or --inspect.\n");
        maybe_pause_on_standalone_console();
        return 1;
    }

    if (dll_path.empty()) {
        dll_path = get_exe_dir() + L"\\skeet_client.dll";
    }
    dll_path = resolve_full_path(dll_path);

    if (!file_exists(dll_path) || to_lower(basename_of(dll_path)) != L"skeet_client.dll") {
        std::fprintf(stderr, "Loader error: skeet_client.dll not found at: %s\n", wide_to_utf8(dll_path).c_str());
        maybe_pause_on_standalone_console();
        return 1;
    }

    uint32_t state_rva = 0, error_rva = 0;
    std::string err;
    if (!extract_diagnostic_rvas(dll_path, state_rva, error_rva, err)) {
        std::fprintf(stderr, "Loader error: %s\n", err.c_str());
        maybe_pause_on_standalone_console();
        return 1;
    }

    if (check_only) {
        std::printf("skeet_client.dll: OK\n");
        return 0;
    }

    std::vector<DWORD> pids;
    if (!find_csgo_pids(requested_pid, game_path, pids, err)) {
        std::fprintf(stderr, "Loader error: %s\n", err.c_str());
        maybe_pause_on_standalone_console();
        return 1;
    }
    if (pids.empty()) {
        std::fprintf(stderr, "Loader error: No matching CS:GO process.\n");
        maybe_pause_on_standalone_console();
        return 1;
    }
    if (pids.size() > 1) {
        std::fprintf(stderr, "Loader error: Select one CS:GO instance with --pid.\n");
        maybe_pause_on_standalone_console();
        return 1;
    }

    DWORD pid = pids[0];
    std::vector<ModuleInfo> mods;
    if (!get_process_modules(pid, mods, err)) {
        std::fprintf(stderr, "Loader error: %s\n", err.c_str());
        maybe_pause_on_standalone_console();
        return 1;
    }

    const ModuleInfo* loaded = find_module(mods, L"skeet_client.dll");
    bool already_loaded = (loaded != nullptr);
    if (already_loaded) {
        if (to_lower(resolve_full_path(loaded->path)) != to_lower(dll_path)) {
            std::fprintf(stderr, "Loader error: A source DLL is already loaded from %s. Restart CS:GO to use %s.\n",
                         wide_to_utf8(loaded->path).c_str(), wide_to_utf8(dll_path).c_str());
            maybe_pause_on_standalone_console();
            return 1;
        }
        inspect_only = true;
    } else if (inspect_only) {
        std::fprintf(stderr, "Loader error: The source DLL is not loaded in this process.\n");
        maybe_pause_on_standalone_console();
        return 1;
    }

    DWORD access = PROCESS_QUERY_INFORMATION | PROCESS_VM_READ;
    if (!inspect_only) {
        access |= PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE;
    }
    HANDLE proc = OpenProcess(access, FALSE, pid);
    if (!proc) {
        std::fprintf(stderr, "Loader error: OpenProcess failed (Win32 %lu)\n", static_cast<unsigned long>(GetLastError()));
        maybe_pause_on_standalone_console();
        return 1;
    }

    int exit_code = 0;
    if (!inspect_only) {
        if (!inject_dll(proc, mods, dll_path, err)) {
            std::fprintf(stderr, "Loader error: %s\n", err.c_str());
            CloseHandle(proc);
            maybe_pause_on_standalone_console();
            return 1;
        }
    }

    ULONGLONG start_ms = GetTickCount64();
    uint32_t previous_state = UINT32_MAX;
    for (;;) {
        if (!get_process_modules(pid, mods, err)) {
            std::fprintf(stderr, "Loader error: %s\n", err.c_str());
            exit_code = 1;
            break;
        }
        loaded = find_module(mods, L"skeet_client.dll");
        if (!loaded) {
            std::fprintf(stderr, "Loader error: The source DLL is no longer loaded in this process.\n");
            exit_code = 1;
            break;
        }
        uint32_t state = 0;
        if (!read_remote(proc, loaded->base + state_rva, &state, sizeof(state), err)) {
            std::fprintf(stderr, "Loader error: %s\n", err.c_str());
            exit_code = 1;
            break;
        }
        if (state != previous_state) {
            if (state == 1) {
                std::printf("Initializing...\n");
                std::fflush(stdout);
            }
            previous_state = state;
        }
        if (state == 3 || state == 4) {
            char reason[4097]{};
            read_remote(proc, loaded->base + error_rva, reason, 4096, err);
            if (reason[0] != '\0') {
                std::fprintf(stderr, "%s\n", reason);
            } else {
                std::fprintf(stderr, "%s\n", (state == 3) ? "Startup failed." : "Cleanup failed.");
            }
            exit_code = 2;
            break;
        }
        if (state != 1 || (GetTickCount64() - start_ms) >= 30000) {
            if (state == 2) {
                std::printf("%s\n", already_loaded ? "Already loaded." : "Loaded.");
                exit_code = 0;
            } else {
                if (state == 1) {
                    std::fprintf(stderr, "Initialization timed out.\n");
                } else {
                    std::fprintf(stderr, "Not ready (status %u).\n", state);
                }
                exit_code = 3;
            }
            break;
        }
        Sleep(250);
    }

    CloseHandle(proc);
    maybe_pause_on_standalone_console();
    return exit_code;
}
