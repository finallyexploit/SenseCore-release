#include "skeet/client/source_dll.hpp"
#include "skeet/client/source_application.hpp"
#include "skeet/client/session_guard.hpp"
#include "skeet/client/welcome_toast.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {
using skeet::client::SourceApplication;
using skeet::client::SourceDllStatus;
using skeet::client::SourceDllShutdownReadiness;

std::atomic<SourceDllStatus> status{SourceDllStatus::initializing};
std::atomic<SourceApplication*> application{nullptr};
char startup_error[4096]{};

std::atomic<bool> has_session_payload{false};
std::atomic<bool> session_locked{false};
std::atomic<bool> g_manual_mapped{false};
HINSTANCE g_dll_instance = nullptr;
skeet::client::session_payload g_session_payload{};
skeet::client::session_guard g_session_guard;
skeet::ui::welcome_toast g_welcome_toast;


SourceDllShutdownReadiness shutdown_readiness(void*) noexcept {
    switch (status.load(std::memory_order_acquire)) {
    case SourceDllStatus::initializing:
        return SourceDllShutdownReadiness::waiting;
    case SourceDllStatus::ready:
        return SourceDllShutdownReadiness::ready;
    default:
        return SourceDllShutdownReadiness::failed;
    }
}
void finish_application(void*) noexcept {
    status.store(SourceDllStatus::stopping, std::memory_order_release);
    g_session_guard.stop();
    delete application.exchange(nullptr, std::memory_order_acq_rel);
    status.store(SourceDllStatus::stopped, std::memory_order_release);
}
void publish_failure(const char* reason) noexcept {
    std::snprintf(startup_error, sizeof(startup_error), "%s", reason);
    // Publish failure before cancelling a pending UI unload request. The
    // request gate must never admit new teardown during startup rollback.
    status.store(SourceDllStatus::initialization_failed, std::memory_order_release);
    OutputDebugStringA("skeet_client: initialization failed: ");
    OutputDebugStringA(startup_error);
    OutputDebugStringA("\n");
    auto* failed = application.load(std::memory_order_acquire);
    if (failed) {
        if (failed->cancel_initialization()) {
            g_session_guard.stop();
    delete application.exchange(nullptr, std::memory_order_acq_rel);
        } else {
            status.store(SourceDllStatus::cleanup_failed, std::memory_order_release);
            OutputDebugStringA(
                "skeet_client: partial state retained because startup cleanup could not complete\n");
        }
    }
    MessageBoxA(nullptr, startup_error, "skeet_client - initialization failed",
                MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
}
DWORD WINAPI initialize_source_application(void* loaded_module) noexcept {
    HMODULE worker_reference = nullptr;
    bool has_loader_ref = GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
        reinterpret_cast<LPCWSTR>(&initialize_source_application),
        &worker_reference) != 0;
    if (!has_loader_ref) {
        g_manual_mapped.store(true, std::memory_order_release);
        worker_reference = reinterpret_cast<HMODULE>(loaded_module);
    }
    DWORD result = 1;
    try {
        // The loader calls SkeetSetSessionPayload right after mapping, but
        // this worker starts asynchronously and can win the race. Wait for the
        // handoff (max 20s) before deciding that the session is missing.
        for (int wait_tick = 0; wait_tick < 400 && !has_session_payload.load(std::memory_order_acquire); ++wait_tick)
            Sleep(50);

        if (has_session_payload.load(std::memory_order_acquire)) {
            if (!g_session_guard.start(&g_session_payload, []() { finish_application(nullptr); })) {
                publish_failure("Invalid or revoked SenseCore session");
                if (has_loader_ref)
                    FreeLibraryAndExitThread(worker_reference, 1);
                ExitThread(1);
            }
        }
#if defined(SC_REQUIRE_SESSION_TOKEN)
        else {
            publish_failure("Missing SenseCore loader session");
            if (has_loader_ref)
                FreeLibraryAndExitThread(worker_reference, 1);
            ExitThread(1);
        }
#endif
        auto* created =
            new SourceApplication(loaded_module, {nullptr, finish_application, shutdown_readiness});
        application.store(created, std::memory_order_release);
        created->initialize(reinterpret_cast<std::uintptr_t>(loaded_module));
        // This is the last application access on the worker. Publishing ready
        // admits deferred menu unload; its completion may now delete created.
        status.store(SourceDllStatus::ready, std::memory_order_release);
        result = 0;
    } catch (const std::exception& error) {
        publish_failure(error.what());
    } catch (...) {
        publish_failure("Source initialization raised an unknown C++ exception");
    }
    // The worker owns a separate loader reference when loaded via LoadLibrary.
    // Under manual map, exit the thread directly.
    if (has_loader_ref)
        FreeLibraryAndExitThread(worker_reference, result);
    ExitThread(result);
}
}

extern "C" std::uint32_t __cdecl SkeetGetStatus() noexcept {
    return static_cast<std::uint32_t>(status.load(std::memory_order_acquire));
}
extern "C" std::uint32_t __cdecl SkeetCopyStartupError(char* buffer,
                                                       std::uint32_t capacity) noexcept {
    const auto current = status.load(std::memory_order_acquire);
    const char* text = (current == SourceDllStatus::initialization_failed ||
                        current == SourceDllStatus::cleanup_failed)
                           ? startup_error
                           : "";
    const auto length = static_cast<std::uint32_t>(std::strlen(text));
    if (buffer && capacity) {
        const auto copied = length < capacity ? length : capacity - 1;
        std::memcpy(buffer, text, copied);
        buffer[copied] = '\0';
    }
    return length + 1;
}


extern "C" __declspec(dllexport) void __cdecl SkeetSetSessionPayload(const skeet::client::session_payload* payload) noexcept {
    if (!payload || session_locked.load(std::memory_order_acquire))
        return;
    if (std::strlen(payload->launch_token) < 16 || std::strlen(payload->hwid) < 16)
        return;
    std::memcpy(&g_session_payload, payload, sizeof(g_session_payload));
    has_session_payload.store(true, std::memory_order_release);
}

// Called by the loader on a fresh thread right after LoadLibrary. Creating the
// worker from DllMain is unreliable inside a live game process (CreateThread
// can fail under the loader lock and then the whole image is rejected), so the
// module stays inert until this export is invoked.
extern "C" __declspec(dllexport) void __cdecl SkeetLoaderAttach(const skeet::client::session_payload* payload) noexcept {
    if (payload && std::strlen(payload->launch_token) >= 16 && std::strlen(payload->hwid) >= 16) {
        std::memcpy(&g_session_payload, payload, sizeof(g_session_payload));
        has_session_payload.store(true, std::memory_order_release);
        session_locked.store(true, std::memory_order_release);
    }

    static std::atomic<bool> started{false};
    if (started.exchange(true, std::memory_order_acq_rel))
        return;

    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&initialize_source_application), &self)) {
        if (g_dll_instance) {
            self = reinterpret_cast<HMODULE>(g_dll_instance);
        } else {
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<LPCVOID>(&initialize_source_application), &mbi, sizeof(mbi)))
                self = reinterpret_cast<HMODULE>(mbi.AllocationBase);
        }
    }
    if (!self)
        return;

    const auto thread = CreateThread(nullptr, 0, initialize_source_application, self, 0, nullptr);
    if (thread)
        CloseHandle(thread);
}

extern "C" void __cdecl SkeetTriggerWelcomeToast(void* d3d11_device) noexcept {
    if (has_session_payload.load(std::memory_order_acquire)) {
        g_welcome_toast.trigger(
            static_cast<ID3D11Device*>(d3d11_device),
            { g_session_payload.username, g_session_payload.avatar_url, g_session_payload.days_remaining, 5.0f });
    }
}

extern "C" void __cdecl SkeetRenderWelcomeToast(float delta_sec) noexcept {
    g_welcome_toast.render(delta_sec);
}

namespace {
// Minimal crash recorder. The loader runs the client from a manually mapped
// image, so WER reports the fault as "unknown" with no usable stack. This
// writes the exception and the EBP chain to %TEMP% before the process dies.
LONG CALLBACK sensecore_crash_log(EXCEPTION_POINTERS* info) {
    if (!info || !info->ExceptionRecord || !info->ContextRecord)
        return EXCEPTION_CONTINUE_SEARCH;
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (code != 0xC0000005u && code != 0xC0000409u && code != 0x80000003u)
        return EXCEPTION_CONTINUE_SEARCH;
    static volatile LONG busy = 0;
    if (InterlockedExchange(&busy, 1) != 0)
        return EXCEPTION_CONTINUE_SEARCH;
    char path[MAX_PATH]{};
    if (GetTempPathA(MAX_PATH, path)) {
        lstrcatA(path, "sensecore_crash.log");
        HANDLE file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            char text[2048]{};
            int used = wsprintfA(text, "=== crash code=%08X addr=%p flags=%08X\r\n", code,
                                 info->ExceptionRecord->ExceptionAddress,
                                 info->ExceptionRecord->ExceptionFlags);
            const CONTEXT* context = info->ContextRecord;
            DWORD image_base = 0;
            DWORD image_size = 0;
            MEMORY_BASIC_INFORMATION region{};
            if (VirtualQuery(reinterpret_cast<LPCVOID>(&sensecore_crash_log), &region,
                             sizeof(region)) &&
                region.AllocationBase) {
                image_base = static_cast<DWORD>(reinterpret_cast<uintptr_t>(region.AllocationBase));
                if (!IsBadReadPtr(reinterpret_cast<const void*>(image_base), 0x40)) {
                    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image_base);
                    if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 &&
                        !IsBadReadPtr(reinterpret_cast<const void*>(image_base + dos->e_lfanew),
                                      sizeof(IMAGE_NT_HEADERS))) {
                        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
                            image_base + dos->e_lfanew);
                        if (nt->Signature == IMAGE_NT_SIGNATURE)
                            image_size = nt->OptionalHeader.SizeOfImage;
                    }
                }
            }
            used += wsprintfA(
                text + used,
                "base=%08X eip=%08X eip_rva=%X esp=%08X ebp=%08X eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X\r\n",
                image_base, context->Eip,
                image_base && context->Eip >= image_base ? context->Eip - image_base : 0,
                context->Esp, context->Ebp, context->Eax, context->Ebx, context->Ecx,
                context->Edx, context->Esi, context->Edi);
            // EBP is not a frame pointer in this build; scan the raw stack for
            // return addresses that fall inside the mapped client image.
            const auto* stack = reinterpret_cast<const DWORD*>(context->Esp);
            DWORD fault_base = 0;
            DWORD fault_rva = 0;
            DWORD fault_region = 0;
            DWORD access = 0;
            if (info->ExceptionRecord->NumberParameters > 1)
                access = static_cast<DWORD>(info->ExceptionRecord->ExceptionInformation[1]);
            MEMORY_BASIC_INFORMATION fault{};
            if (VirtualQuery(reinterpret_cast<LPCVOID>(info->ExceptionRecord->ExceptionAddress),
                             &fault, sizeof(fault)) &&
                fault.AllocationBase) {
                fault_base = static_cast<DWORD>(reinterpret_cast<uintptr_t>(fault.AllocationBase));
                fault_rva = context->Eip >= fault_base ? context->Eip - fault_base : 0;
                fault_region = static_cast<DWORD>(fault.RegionSize);
            }
            used += wsprintfA(text + used,
                              "fault_base=%08X fault_rva=%X fault_region=%X access=%08X\r\n",
                              fault_base, fault_rva, fault_region, access);
            if (image_base && image_size && !IsBadReadPtr(stack, 256 * sizeof(DWORD))) {
                int logged = 0;
                for (int index = 0; index != 256 && logged != 16; ++index) {
                    const DWORD value = stack[index];
                    if (value >= image_base && value < image_base + image_size) {
                        used += wsprintfA(text + used, "  stack[%03d]=+%X\r\n", index,
                                          value - image_base);
                        ++logged;
                    }
                }
            }
            DWORD written = 0;
            WriteFile(file, text, static_cast<DWORD>(used), &written, nullptr);
            CloseHandle(file);
        }
    }
    InterlockedExchange(&busy, 0);
    return EXCEPTION_CONTINUE_SEARCH;
}
} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_dll_instance = instance;
        AddVectoredExceptionHandler(1, sensecore_crash_log);
    }
    return TRUE;
}
