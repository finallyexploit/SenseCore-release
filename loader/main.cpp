#include <iostream>

#include <d3d9.h>

#pragma comment(lib, "d3d9.lib")

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <imgui/imgui_impl_dx9.h>
#include <imgui/imgui_impl_win32.h>

#include "stb_image.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <filesystem>
#include <fstream>

#include "net/api_client.hpp"
#include "core/payload_handler.hpp"
#include "security/hwid.hpp"

#include "resources/cs.h"
#include "resources/inject_line.h"
#include "resources/login_line.h"

#include "fonts/verdana.h"
#include "fonts/verdanab.h"

LPDIRECT3D9           d3d;
LPDIRECT3DDEVICE9     device;
D3DPRESENT_PARAMETERS d3d_parameters;
HWND                  window;
WNDCLASSEX            wc;

static int   inject_form_width = { 520 }, inject_form_height = { 400 };
static int   login_form_width = { 300 }, login_form_height = { 230 };
static char  username[32] = "";
static char  password[512] = "";
static bool  g_remember_me = false;
static float alpha = 1.f;
static float speed = 0.013f;
static bool  decrease = false;
static bool  selected[] = { false, false, false, false, false };
static std::atomic<bool> form_jump[] = { false, false, false };
static bool  csgo_selected = true;

// ---- runtime state -------------------------------------------------------
static std::mutex                    g_mu;
static std::vector<std::string>      g_status;
static std::atomic<bool>             g_busy{ false };
static std::string                   g_session;
static std::string                   g_username;
static std::string                   g_group;
static std::string                   g_avatar_url;
static std::string                   g_login_error;
static std::string                   g_hwid;
static int64_t                       g_days = 0;
static bool                          g_toast = false;
static std::chrono::steady_clock::time_point g_toast_until;
static IDirect3DTexture9*            g_avatar_texture = nullptr;
static std::string                   g_updated_text;
static char                          g_window_title[12]{};

static void status_push(const std::string& text)
{
	std::lock_guard<std::mutex> lock(g_mu);
	if (g_status.size() >= 6)
		g_status.erase(g_status.begin());
	g_status.push_back(text);
}

static IDirect3DTexture9* inject_line = {};
static IDirect3DTexture9* login_line = {};
static IDirect3DTexture9* csgo = {};

static IDirect3DTexture9* texture_from_memory(const void* data, int size);

typedef struct {
	DWORD r, g, b, a;
} RGBA;

static void init_front();
static LRESULT CALLBACK wnd_proc_h(HWND h, UINT m, WPARAM w, LPARAM l);
static bool ui_create_device();
static void ui_cleanup_device();
static void ui_draw_rect(int x, int y, int w, int h, RGBA* color, int thickness);
static void ui_draw_filled_rect(int x, int y, int w, int h, RGBA* color);
static void ui_draw_text(int x, int y, RGBA* color, const char* str);

// ---- avatar / toast ------------------------------------------------------
static std::vector<unsigned char> g_avatar_bytes;
static std::atomic<bool>          g_avatar_pending{ false };

static bool http_get(const std::wstring& host, uint16_t port, bool https,
                     const std::wstring& path, std::vector<unsigned char>& out)
{
	HINTERNET session = WinHttpOpen(L"SenseCore/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
	                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!session)
		return false;

	WinHttpSetTimeouts(session, 4000, 4000, 8000, 8000);
	HINTERNET connect = WinHttpConnect(session, host.c_str(), port, 0);
	HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr,
	                                                 WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
	                                                 https ? WINHTTP_FLAG_SECURE : 0) : nullptr;

	bool ok = request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
	                                        WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
	          WinHttpReceiveResponse(request, nullptr);

	if (ok)
	{
		DWORD available = 0;
		do
		{
			available = 0;
			if (!WinHttpQueryDataAvailable(request, &available) || available == 0)
				break;
			std::vector<unsigned char> chunk(available);
			DWORD read = 0;
			if (!WinHttpReadData(request, chunk.data(), available, &read) || read == 0)
				break;
			out.insert(out.end(), chunk.begin(), chunk.begin() + read);
		} while (available > 0);
	}

	if (request) WinHttpCloseHandle(request);
	if (connect) WinHttpCloseHandle(connect);
	WinHttpCloseHandle(session);
	return ok && !out.empty();
}

static void fetch_avatar_async(const std::string& url)
{
	// url: http://host:port/path
	if (url.empty())
		return;

	std::string rest = url;
	const auto scheme = rest.find("://");
	if (scheme != std::string::npos)
		rest = rest.substr(scheme + 3);
	const auto slash = rest.find('/');
	if (slash == std::string::npos)
		return;

	std::string authority = rest.substr(0, slash);
	const std::string path = rest.substr(slash);
	uint16_t port = 80;
	const auto colon = authority.find(':');
	if (colon != std::string::npos)
	{
		port = static_cast<uint16_t>(std::stoi(authority.substr(colon + 1)));
		authority = authority.substr(0, colon);
	}

	std::wstring host(authority.begin(), authority.end());
	std::wstring wpath(path.begin(), path.end());

	std::thread([host, port, wpath]() {
		std::vector<unsigned char> bytes;
		if (http_get(host, port, false, wpath, bytes))
		{
			std::lock_guard<std::mutex> lock(g_mu);
			g_avatar_bytes = std::move(bytes);
			g_avatar_pending = true;
		}
	}).detach();
}

static std::filesystem::path creds_file_path()
{
	wchar_t base[MAX_PATH]{};
	if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH) || !base[0])
		return {};
	return std::filesystem::path(base) / L"SenseCore" / L"credentials.dat";
}

static void clear_saved_credentials()
{
	const auto path = creds_file_path();
	if (!path.empty())
	{
		std::error_code ec;
		std::filesystem::remove(path, ec);
	}
}

static void save_saved_credentials(const std::string& user, const std::string& pass)
{
	const auto path = creds_file_path();
	if (path.empty())
		return;
	std::error_code ec;
	std::filesystem::create_directories(path.parent_path(), ec);

	std::string plain = user + '\n' + pass;
	DATA_BLOB in_blob{ static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(plain.data()) };
	DATA_BLOB out_blob{};
	if (CryptProtectData(&in_blob, L"SenseCore", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out_blob))
	{
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		if (out)
			out.write(reinterpret_cast<const char*>(out_blob.pbData), out_blob.cbData);
		LocalFree(out_blob.pbData);
	}
	SecureZeroMemory(plain.data(), plain.size());
}

static void load_saved_credentials()
{
	const auto path = creds_file_path();
	if (path.empty())
		return;
	std::ifstream in(path, std::ios::binary);
	if (!in)
		return;
	std::vector<BYTE> enc((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	if (enc.empty())
		return;

	DATA_BLOB in_blob{ static_cast<DWORD>(enc.size()), enc.data() };
	DATA_BLOB out_blob{};
	if (CryptUnprotectData(&in_blob, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out_blob))
	{
		std::string plain(reinterpret_cast<const char*>(out_blob.pbData), out_blob.cbData);
		SecureZeroMemory(out_blob.pbData, out_blob.cbData);
		LocalFree(out_blob.pbData);
		const auto nl = plain.find('\n');
		if (nl != std::string::npos)
		{
			const std::string u = plain.substr(0, nl);
			const std::string p = plain.substr(nl + 1);
			snprintf(username, sizeof(username), "%s", u.c_str());
			snprintf(password, sizeof(password), "%s", p.c_str());
			g_remember_me = true;
		}
		SecureZeroMemory(plain.data(), plain.size());
	}
}

static void begin_login()
{
	if (g_busy.exchange(true))
		return;

	const std::string user(username);
	const std::string pass(password);
	const bool remember = g_remember_me;

	std::thread([user, pass, remember]() {
		CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		g_hwid = security::collect_hwid();
		net::api_client client;
		auto result = client.authenticate(user, pass, g_hwid);

		{
			std::lock_guard<std::mutex> lock(g_mu);
			if (result.ok)
			{
				if (remember)
					save_saved_credentials(user, pass);
				else
					clear_saved_credentials();
				g_session = result.session_token;
				g_username = result.username;
				g_group = result.group_name;
				g_avatar_url = result.avatar_url;
				g_days = result.days_remaining;
				g_login_error.clear();
				g_status.clear();
				g_status.push_back("Connected");
				g_status.push_back("Welcome back, " + result.username + " (" + result.group_name + ")");
				g_status.push_back("Subscription: " + std::to_string(result.days_remaining) + " days remaining");
				if (!result.motd.empty())
					g_status.push_back(result.motd);
				form_jump[1] = true;
			}
			else
			{
				g_login_error = result.error;
				form_jump[0] = false;
			}
		}

		if (result.ok && !result.avatar_url.empty())
			fetch_avatar_async(result.avatar_url);

		g_busy = false;
	}).detach();
}

static void begin_load()
{
	if (g_busy.exchange(true))
		return;

	if (g_days <= 0)
	{
		status_push("Нет активной подписки — оформите её в профиле на форуме");
		g_busy = false;
		return;
	}

	status_push("Requesting encrypted payload...");

	std::thread([]() {
		net::api_client client;
		auto payload = client.fetch_payload(g_session, g_hwid, "csgo", net::build_channel::release);
		if (!payload.ok)
		{
			status_push("Error: " + payload.error);
			g_busy = false;
			return;
		}

		status_push("Secure connection established");

		core::launch_context ctx;
		ctx.launch_token = payload.launch_token;
		ctx.watermark_id = payload.watermark_id;
		ctx.username = g_username;
		ctx.avatar_url = g_avatar_url;
		ctx.hwid = g_hwid;
		ctx.days_remaining = g_days;
		ctx.verified_module = std::move(payload.module_bytes);

		const auto handoff = core::handle_verified_payload(
		    ctx, [](const std::string& step) { status_push(step); });

		status_push(handoff.status_message);
		if (handoff.ok)
		{
			std::lock_guard<std::mutex> lock(g_mu);
		}
		g_busy = false;
	}).detach();
}

static void generate_random_title(char out[16])
{
	static const char alphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
	srand(static_cast<unsigned>(GetTickCount64() ^ GetCurrentProcessId()));
	for (int i = 0; i < 10; ++i)
		out[i] = alphabet[rand() % (sizeof(alphabet) - 1)];
	out[10] = 0;
}

static void cleanup_old_loader_clones(const std::wstring& dir)
{
	std::wstring pattern = dir + L"\\*.exe";
	WIN32_FIND_DATAW fd{};
	HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
	if (find == INVALID_HANDLE_VALUE)
		return;
	do
	{
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
	} while (FindNextFileW(find, &fd));
	FindClose(find);
}

static bool relaunch_with_random_process_name(HANDLE& single_mutex)
{
	wchar_t temp[MAX_PATH]{};
	if (!GetTempPathW(MAX_PATH, temp))
		return false;
	std::wstring dir = std::wstring(temp) + L"SenseCoreLdr";
	CreateDirectoryW(dir.c_str(), nullptr);
	cleanup_old_loader_clones(dir);

	wchar_t self_path[MAX_PATH]{};
	if (!GetModuleFileNameW(nullptr, self_path, MAX_PATH))
		return false;

	char title[16]{};
	generate_random_title(title);
	std::wstring wtitle(title, title + std::strlen(title));
	std::wstring clone_path = dir + L"\\" + wtitle + L".exe";
	if (!CopyFileW(self_path, clone_path.c_str(), FALSE))
		return false;

	if (single_mutex)
	{
		ReleaseMutex(single_mutex);
		CloseHandle(single_mutex);
		single_mutex = nullptr;
	}

	std::wstring cmd = L"\"" + clone_path + L"\" --sc-title=" + wtitle;
	std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
	mutable_cmd.push_back(L'\0');

	STARTUPINFOW si{ sizeof(si) };
	PROCESS_INFORMATION pi{};
	if (!CreateProcessW(clone_path.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE,
	                    0, nullptr, nullptr, &si, &pi))
	{
		return false;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return true;
}

int APIENTRY WinMain(HINSTANCE, HINSTANCE, LPSTR lpCmdLine, int)
{
	HANDLE single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\SenseCoreLoaderSingleInstance");
	if (single_mutex && GetLastError() == ERROR_ALREADY_EXISTS)
	{
		CloseHandle(single_mutex);
		MessageBoxW(nullptr, L"SenseCore Loader is already running.", L"SenseCore", MB_OK | MB_ICONINFORMATION);
		return 0;
	}

	const char* tag = lpCmdLine ? std::strstr(lpCmdLine, "--sc-title=") : nullptr;
	if (tag)
	{
		const char* val = tag + 11;
		int len = 0;
		while (val[len] && val[len] != ' ' && len < 15)
		{
			g_window_title[len] = val[len];
			++len;
		}
		g_window_title[len] = 0;
	}
	else if (relaunch_with_random_process_name(single_mutex))
	{
		return 0;
	}

	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	init_front();
	if (single_mutex)
		CloseHandle(single_mutex);
	return 0;
}

static void init_front()
{
	if (g_window_title[0] == 0)
		generate_random_title(g_window_title);

	SYSTEMTIME st{};
	GetLocalTime(&st);
	char updated[64]{};
	const int hour12 = (st.wHour % 12) == 0 ? 12 : (st.wHour % 12);
	snprintf(updated, sizeof(updated), "Updated %d/%d/%d %d:%02d %s", st.wMonth, st.wDay, st.wYear, hour12, st.wMinute, st.wHour < 12 ? "AM" : "PM");
	g_updated_text = updated;
	WNDCLASSEX wc = { sizeof(WNDCLASSEX), CS_CLASSDC, wnd_proc_h, 0L, 0L, GetModuleHandleA(NULL), 0, 0, 0, 0, "UnnamedClass", 0 };
	wc.style = WS_EX_TOOLWINDOW;

	RegisterClassExA(&wc);

	load_saved_credentials();

	const int start_x = (GetSystemMetrics(SM_CXSCREEN) - login_form_width) / 2;
	const int start_y = (GetSystemMetrics(SM_CYSCREEN) - login_form_height) / 2;
	window = CreateWindowExA(WS_EX_APPWINDOW, wc.lpszClassName, g_window_title, WS_POPUP | WS_VISIBLE | WS_MINIMIZEBOX | WS_SYSMENU, start_x, start_y, login_form_width, login_form_height, NULL, NULL, wc.hInstance, NULL);

	if (!ui_create_device()) {
		ui_cleanup_device();
		UnregisterClassA(wc.lpszClassName, wc.hInstance);
		return;
	}

	ShowWindow(window, SW_SHOW);
	UpdateWindow(window);

	ImGui::CreateContext();

	ImGui::GetIO().IniFilename = {};





	login_line = texture_from_memory(&m_login_line, sizeof(m_login_line));
	inject_line = texture_from_memory(&m_inject_line, sizeof(m_inject_line));
	csgo = texture_from_memory(&m_csgo_icon, sizeof(m_csgo_icon));
	ImGui::GetIO().VerdanaBold = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(&font_verdanabold, sizeof(font_verdanabold), 11.f);
	ImGui::GetIO().Verdana = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(&font_verdana, sizeof(font_verdana), 11.f);

	ImGui_ImplWin32_Init(window);
	ImGui_ImplDX9_Init(device);

	MSG msg;
	ZeroMemory(&msg, sizeof(msg));

	while (msg.message != WM_QUIT)
	{
		if (PeekMessageA(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
			TranslateMessage(&msg);
			DispatchMessageA(&msg);
			continue;
		}


		const int want_w = form_jump[1].load() ? inject_form_width : login_form_width;
		const int want_h = form_jump[1].load() ? inject_form_height : login_form_height;
		static int cur_w = login_form_width, cur_h = login_form_height;
		if (want_w != cur_w || want_h != cur_h)
		{
			cur_w = want_w;
			cur_h = want_h;
			const int wx = (GetSystemMetrics(SM_CXSCREEN) - cur_w) / 2;
			const int wy = (GetSystemMetrics(SM_CYSCREEN) - cur_h) / 2;
			SetWindowPos(window, nullptr, wx, wy, cur_w, cur_h, SWP_NOZORDER | SWP_SHOWWINDOW);
			d3d_parameters.BackBufferWidth = cur_w;
			d3d_parameters.BackBufferHeight = cur_h;
			ImGui_ImplDX9_InvalidateDeviceObjects();
			device->Reset(&d3d_parameters);
			ImGui_ImplDX9_CreateDeviceObjects();
		}

		ImGui_ImplDX9_NewFrame();
		ImGui_ImplWin32_NewFrame();

		ImGui::NewFrame();
		{
		}

		if (g_avatar_pending.exchange(false))
		{
			std::lock_guard<std::mutex> lock(g_mu);
			if (!g_avatar_bytes.empty())
				g_avatar_texture = texture_from_memory(g_avatar_bytes.data(),
				                                       static_cast<int>(g_avatar_bytes.size()));
		}
		{
			ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
			ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);

			ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.76f, 0.76f, 0.76f, 1));
			ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 1));
			ImGui::PushStyleColor(ImGuiCol_BorderShadow, ImVec4(0, 0, 0, 1));
			ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.16f, 0.16f, 0.16f, 1.00f));
			ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.16f, 0.16f, 0.16f, 1.00f));
			ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.16f, 0.16f, 0.16f, 1.00f));
			ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.11f, 0.11f, 0.11f, 1.00f));
			ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.11f, 0.11f, 0.11f, 1.00f));
			ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.11f, 0.11f, 0.11f, 1.00f));
			ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, ImVec4(0, 0, 0, 0));

			static RGBA background_color = { 19, 19, 19, 255 };
			static RGBA white = { 255, 255, 255, 255 };
			static RGBA black = { 0, 0, 0, 255 };
			static RGBA grey = { 47, 47, 47, 255 };
			static RGBA dark_grey = { 35, 35, 35, 255 };
			static RGBA normal_grey = { 23, 23, 23, 255 };
			static RGBA normal_grey2 = { 21, 21, 21, 255 };
			static RGBA outline_window = { 60, 61, 60, 255 };
			static RGBA outline_window_next = { 40, 40, 40, 255 };

			/* ohh shit */

			switch (form_jump[1].load()) {
			case true: {
				ImGui::SetNextWindowPos(ImVec2(0, 0));
				ImGui::SetNextWindowSize(ImVec2(inject_form_width, inject_form_height));

				ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 1.f);

				if (ImGui::Begin("##MainForm", 0,
					ImGuiWindowFlags_NoResize |
					ImGuiWindowFlags_NoCollapse |
					ImGuiWindowFlags_NoMove |
					ImGuiWindowFlags_NoTitleBar))
				{
					ui_draw_filled_rect(ImGui::GetWindowPos().x + 0, ImGui::GetWindowPos().y + 0, inject_form_width, inject_form_height, &background_color);

					ImGui::SetCursorPos(ImVec2(7, 7));
					ImGui::Image(inject_line, ImVec2(506, 2));

					ui_draw_rect(ImGui::GetWindowPos().x + 0, ImGui::GetWindowPos().y + 0, inject_form_width, inject_form_height, &black, 1);
					ui_draw_rect(ImGui::GetWindowPos().x + 2, ImGui::GetWindowPos().y + 2, inject_form_width - 4, inject_form_height - 4, &outline_window_next, 6);
					ui_draw_rect(ImGui::GetWindowPos().x + 1, ImGui::GetWindowPos().y + 1, inject_form_width - 2, inject_form_height - 2, &outline_window, 1);
					ui_draw_rect(ImGui::GetWindowPos().x + 5, ImGui::GetWindowPos().y + 5, inject_form_width - 10,inject_form_height - 10, &outline_window, 1);

					ui_draw_rect(ImGui::GetWindowPos().x + 26, ImGui::GetWindowPos().y + 35, 275, 125, &black, 1);
					ui_draw_rect(ImGui::GetWindowPos().x + 27, ImGui::GetWindowPos().y + 36, 273, 123, &grey, 1);
					ui_draw_filled_rect(ImGui::GetWindowPos().x + 28, ImGui::GetWindowPos().y + 37, 271, 121, &dark_grey);

					ui_draw_rect(ImGui::GetWindowPos().x + 314, ImGui::GetWindowPos().y + 35, 180, 125, &black, 1);
					ui_draw_rect(ImGui::GetWindowPos().x + 315, ImGui::GetWindowPos().y + 36, 178, 123, &grey, 1);

					ui_draw_rect(ImGui::GetWindowPos().x + 26, ImGui::GetWindowPos().y + 175, 470 - 2, 200, &black, 1);
					ui_draw_rect(ImGui::GetWindowPos().x + 27, ImGui::GetWindowPos().y + 176, 468 - 2, 198, &grey, 1);

					ui_draw_filled_rect(ImGui::GetWindowPos().x + 28, ImGui::GetWindowPos().y + 177, 466 - 2, 196, &normal_grey);

					ui_draw_rect(ImGui::GetWindowPos().x + 46, ImGui::GetWindowPos().y + 195, 430 - 2, 160, &black, 1);
					ui_draw_rect(ImGui::GetWindowPos().x + 47, ImGui::GetWindowPos().y + 196, 428 - 2, 158, &grey, 1);
					ui_draw_filled_rect(ImGui::GetWindowPos().x + 48, ImGui::GetWindowPos().y + 197, 426 - 2, 156, &dark_grey);

					ui_draw_filled_rect(ImGui::GetWindowPos().x + 322, ImGui::GetWindowPos().y + 34, 44, 6, &normal_grey2);
					ui_draw_filled_rect(ImGui::GetWindowPos().x + 37, ImGui::GetWindowPos().y + 173, 39, 6, &normal_grey2);

					ImGui::SetCursorPos(ImVec2(33, 40));
					ImGui::Selectable("##CSGO", &csgo_selected, 0, ImVec2(261, 40));

					ImGui::SetCursorPos(ImVec2(40, 45));
					ImGui::Image(csgo, ImVec2(30, 30));

					ImGui::SetCursorPos(ImVec2(85, 45));
					if (csgo_selected)
					{
						ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.65f, 0.87f, 0.35f, 1.00f));
						ImGui::PushFont(ImGui::GetIO().VerdanaBold);
					}
					else
					{
						ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.9f, 0.9f, 0.9f, 1.00f));
						ImGui::PushFont(ImGui::GetIO().Verdana);
					}

					ImGui::Text("Counter-Strike: Global Offensive");

					ImGui::PopStyleColor();
					ImGui::PopFont();

					ImGui::SetCursorPos(ImVec2(85, 59));

					ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.9f, 0.9f, 0.9f, 1.00f));
					ImGui::PushFont(ImGui::GetIO().Verdana);

					ImGui::Text("%s", g_updated_text.c_str());

					ImGui::PopFont();
					ImGui::PopStyleColor();

					ImGui::SetCursorPos(ImVec2(324, 29));
					ImGui::Text("Options");

					ImGui::SetCursorPos(ImVec2(40, 169));
					ImGui::Text("Status");

					ImGui::SetCursorPos(ImVec2(320, 55));
					if (ImGui::Button("Load", ImVec2(138, 36)))
					{
						begin_load();
					}

					ImGui::SetCursorPos(ImVec2(320, 105));
					if (ImGui::Button("Exit", ImVec2(138, 36)))
					{
						ExitProcess(1);
					}

					ImGui::PopFontShadow();

					ImGui::PushFont(ImGui::GetIO().Verdana);

					std::vector<std::string> status_lines;
					{
						std::lock_guard<std::mutex> lock(g_mu);
						status_lines = g_status;
					}

					for (size_t line_index = 0; line_index < status_lines.size(); ++line_index)
					{
						ImGui::SetCursorPos(ImVec2(52, 199 + static_cast<float>(line_index) * 17.f));
						ImGui::Selectable(status_lines[line_index].c_str(), false, 0, ImVec2(416, 0));
					}

					ImGui::PopFont();

					ImGui::End();
				}

				ImGui::PopStyleVar();
				break;
			}
			case false: {
				ImGui::SetNextWindowPos(ImVec2(0, 0));
				ImGui::SetNextWindowSize(ImVec2(login_form_width, login_form_height));

				ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 1.f);

				if (ImGui::Begin("##LoginForm", 0,
					ImGuiWindowFlags_NoResize |
					ImGuiWindowFlags_NoCollapse |
					ImGuiWindowFlags_NoMove |
					ImGuiWindowFlags_NoTitleBar))
				{
					ui_draw_filled_rect(ImGui::GetWindowPos().x + 0, ImGui::GetWindowPos().y + 0, login_form_width, login_form_height, &background_color);

					ImGui::SetCursorPos(ImVec2(7, 7));
					ImGui::Image(inject_line, ImVec2(286, 2));

					ui_draw_rect(ImGui::GetWindowPos().x + 0, ImGui::GetWindowPos().y + 0, login_form_width, login_form_height, &black, 1);
					ui_draw_rect(ImGui::GetWindowPos().x + 2, ImGui::GetWindowPos().y + 2, login_form_width - 4, login_form_height - 4, &outline_window_next, 6);
					ui_draw_rect(ImGui::GetWindowPos().x + 1, ImGui::GetWindowPos().y + 1, login_form_width - 2, login_form_height - 2, &outline_window, 1);
					ui_draw_rect(ImGui::GetWindowPos().x + 5, ImGui::GetWindowPos().y + 5, login_form_width - 10, login_form_height - 10, &outline_window, 1);

					if (form_jump[0] == false)
					{
						ImGui::SetCursorPos(ImVec2(80, 100));

						ImGui::PushFont(ImGui::GetIO().Verdana);
						ImGui::PushFontShadow(0xFF000000);

						ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.35f, 0.35f, 0.35f, 1));
						ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0.30f, 0.30f, 0.30f, 1));
						ImGui::PushItemWidth(160);

						ImGui::SetCursorPos(ImVec2(70, 37));
						ImGui::InputTextWithHint("##Login", "Username", username, IM_ARRAYSIZE(username));

						ImGui::SetCursorPos(ImVec2(70, 72));
						ImGui::InputTextWithHint("##Password", "Password", password, IM_ARRAYSIZE(password), ImGuiInputTextFlags_Password);

						ImGui::PopStyleColor();
						ImGui::PopItemWidth();
						ImGui::PopStyleColor();

						// Cheat-style square Remember me toggle under password
						{
							ImGui::SetCursorPos(ImVec2(70, 103));
							ImGui::InvisibleButton("##RememberMe", ImVec2(115, 14));
							if (ImGui::IsItemClicked())
								g_remember_me = !g_remember_me;
							const bool hovered = ImGui::IsItemHovered();

							const ImVec2 wp = ImGui::GetWindowPos();
							ImDrawList* dl = ImGui::GetWindowDrawList();
							const ImVec2 box_min(wp.x + 70.0f, wp.y + 105.0f);
							const ImVec2 box_max(box_min.x + 10.0f, box_min.y + 10.0f);
							dl->AddRectFilled(box_min, box_max,
								g_remember_me ? IM_COL32(166, 222, 89, 255)
								              : (hovered ? IM_COL32(46, 46, 46, 255) : IM_COL32(34, 34, 34, 255)));
							dl->AddRect(ImVec2(box_min.x - 1.0f, box_min.y - 1.0f),
								ImVec2(box_max.x + 1.0f, box_max.y + 1.0f), IM_COL32(0, 0, 0, 255));
							dl->AddRect(box_min, box_max, IM_COL32(60, 60, 60, 255));

							const ImVec4 lbl_col = g_remember_me
								? ImVec4(0.78f, 0.78f, 0.78f, 1.0f)
								: (hovered ? ImVec4(0.65f, 0.65f, 0.65f, 1.0f) : ImVec4(0.45f, 0.45f, 0.45f, 1.0f));
							ImGui::PushStyleColor(ImGuiCol_Text, lbl_col);
							ImGui::SetCursorPos(ImVec2(86, 103));
							ImGui::TextUnformatted("Remember me");
							ImGui::PopStyleColor();
						}

						ImGui::PopFontShadow();
						ImGui::PopFont();

						{
							std::lock_guard<std::mutex> lock(g_mu);
							if (!g_login_error.empty())
							{
								ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.32f, 0.32f, 1.f));
								ImGui::SetCursorPos(ImVec2(65, 122));
								ImGui::Text("%s", g_login_error.c_str());
								ImGui::PopStyleColor();
							}
						}

						ImGui::PushFont(ImGui::GetIO().VerdanaBold);
						ImGui::PushFontShadow(0xFF000000);

						ImGui::SetCursorPos(ImVec2(65, 140));
						if (ImGui::Button("Login", ImVec2(138, 27)))
						{
							form_jump[0] = true;
							begin_login();
						}

						ImGui::SetCursorPos(ImVec2(65, 175));
						if (ImGui::Button("Exit", ImVec2(138, 27)))
							ExitProcess(1);

						ImGui::PopFontShadow();
						ImGui::PopFont();

						ImGui::PushFont(ImGui::GetIO().Verdana);
						ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.42f, 0.42f, 0.42f, 1.0f));
						const char* credit = "sensecore - by finallyexploit";
						ImGui::SetCursorPos(ImVec2(
							(ImGui::GetWindowSize().x - ImGui::CalcTextSize(credit).x) * 0.5f, 207));
						ImGui::TextUnformatted(credit);
						ImGui::PopStyleColor();
						ImGui::PopFont();
					}
					else if (form_jump[1] == false)
					{
						ImGui::PushFont(ImGui::GetIO().Verdana);

						ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(196, 196, 196, alpha));

						std::string text = "Connecting...";
						ImGui::SetCursorPos(ImVec2((ImGui::GetWindowSize().x - ImGui::CalcTextSize(text.c_str()).x) * 0.5f, 85));
						ImGui::Text(text.c_str());

						ImGui::PopStyleColor();

						ImGui::PopFont();

						if (decrease)
						{
							alpha -= speed;
							alpha += (alpha < 0.00f) * alpha;
							decrease = alpha > 0.17f;
						}
						else
						{
							alpha += speed;
							alpha -= (alpha > 1.f) * (alpha - 1.f);
							decrease = alpha >= 1.f;
						}

						ImGui::PushFont(ImGui::GetIO().VerdanaBold);
						ImGui::PushFontShadow(0xFF000000);

						ImGui::SetCursorPos(ImVec2(65, 155));
						if (ImGui::Button("Exit", ImVec2(138, 27)))
							ExitProcess(1);

						ImGui::PopFontShadow();
						ImGui::PopFont();
					}

					ImGui::End();
				}

				ImGui::PopStyleVar();
				break;
			}
			}

			ImGui::PopStyleColor();
			ImGui::PopStyleColor();
			ImGui::PopStyleColor();
			ImGui::PopStyleColor();
			ImGui::PopStyleColor();
			ImGui::PopStyleColor();
			ImGui::PopStyleColor();
			ImGui::PopStyleColor();
			ImGui::PopStyleColor();
			ImGui::PopStyleColor();

			ImGui::PopStyleVar();
			ImGui::PopStyleVar();
			ImGui::PopStyleVar();
		}



		if (!ImGui::IsAnyItemHovered() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
		{
			const ImVec2 delta = ImGui::GetIO().MouseDelta;
			if (delta.x != 0.0f || delta.y != 0.0f)
			{
				RECT rc{};
				GetWindowRect(window, &rc);
				SetWindowPos(window, nullptr, rc.left + static_cast<int>(delta.x), rc.top + static_cast<int>(delta.y), 0, 0, SWP_NOSIZE | SWP_NOZORDER);
			}
		}
		ImGui::EndFrame();

		device->Clear(0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
		if (device->BeginScene() >= 0)
		{
			ImGui::Render();
			ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());

			device->EndScene();
		}

		if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
		{
			ImGui::UpdatePlatformWindows();
			ImGui::RenderPlatformWindowsDefault();
		}

		const HRESULT result = device->Present(0, 0, 0, 0);
		if (result == D3DERR_DEVICELOST && device->TestCooperativeLevel() == D3DERR_DEVICENOTRESET)
		{
			ImGui_ImplDX9_InvalidateDeviceObjects();

			const HRESULT hr = device->Reset(&d3d_parameters);

			if (hr == D3DERR_INVALIDCALL)
				IM_ASSERT(0);

			ImGui_ImplDX9_CreateDeviceObjects();
		}
	}

	ImGui_ImplDX9_Shutdown();
	ImGui_ImplWin32_Shutdown();
	ImGui::DestroyContext();

	ui_cleanup_device();
}

static bool ui_create_device()
{
	if ((d3d = Direct3DCreate9(D3D_SDK_VERSION)) == 0)
		return false;

	ZeroMemory(&d3d_parameters, sizeof(d3d_parameters));

	d3d_parameters.Windowed = TRUE;
	d3d_parameters.SwapEffect = D3DSWAPEFFECT_DISCARD;
	d3d_parameters.BackBufferFormat = D3DFMT_UNKNOWN;
	d3d_parameters.BackBufferWidth = login_form_width;
	d3d_parameters.BackBufferHeight = login_form_height;
	d3d_parameters.EnableAutoDepthStencil = TRUE;
	d3d_parameters.AutoDepthStencilFormat = D3DFMT_D16;
	d3d_parameters.PresentationInterval = D3DPRESENT_INTERVAL_ONE;

	if (d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &d3d_parameters, &device) < 0)
		return false;

	return true;
}

static void ui_cleanup_device()
{
	if (device)
	{
		device->Release();
		device = nullptr;
	}

	if (d3d)
	{
		d3d->Release();
		d3d = nullptr;
	}

	UnregisterClassA(wc.lpszClassName, wc.hInstance);
}

static LRESULT CALLBACK wnd_proc_h(HWND h, UINT m, WPARAM w, LPARAM l)
{
	if (m == WM_CLOSE || m == WM_DESTROY || m == WM_ENDSESSION)
		ExitProcess(0);

	LRESULT ImGui_ImplWin32_WndProcHandler(HWND h, UINT m, WPARAM w, LPARAM l);
	ImGui_ImplWin32_WndProcHandler(h, m, w, l);

	return DefWindowProcA(h, m, w, l);
}

static void ui_draw_rect(int x, int y, int w, int h, RGBA* color, int thickness)
{
	ImGui::GetWindowDrawList()->AddRect(ImVec2(x, y), ImVec2(x + w, y + h),
		ImGui::ColorConvertFloat4ToU32(ImVec4(color->r / 255.0, color->g / 255.0, color->b / 255.0, color->a / 255.0)), 0, 0, thickness);
}

static void ui_draw_filled_rect(int x, int y, int w, int h, RGBA* color)
{
	ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), ImGui::ColorConvertFloat4ToU32(ImVec4(color->r / 255.0, color->g / 255.0, color->b / 255.0, color->a / 255.0)), 0, 0);
}

static void ui_draw_text(int x, int y, RGBA* color, const char* str)
{
	ImGui::GetWindowDrawList()->AddText(ImVec2(x, y - 1), ImGui::ColorConvertFloat4ToU32(ImVec4(1 / 255.0, 1 / 255.0, 1 / 255.0, 255 / 255.0)), str);
	ImGui::GetWindowDrawList()->AddText(ImVec2(x, y + 1), ImGui::ColorConvertFloat4ToU32(ImVec4(1 / 255.0, 1 / 255.0, 1 / 255.0, 255 / 255.0)), str);
	ImGui::GetWindowDrawList()->AddText(ImVec2(x - 1, y), ImGui::ColorConvertFloat4ToU32(ImVec4(1 / 255.0, 1 / 255.0, 1 / 255.0, 255 / 255.0)), str);
	ImGui::GetWindowDrawList()->AddText(ImVec2(x + 1, y), ImGui::ColorConvertFloat4ToU32(ImVec4(1 / 255.0, 1 / 255.0, 1 / 255.0, 255 / 255.0)), str);
	ImGui::GetWindowDrawList()->AddText(ImVec2(x, y), ImGui::ColorConvertFloat4ToU32(ImVec4(color->r / 255.0, color->g / 255.0, color->b / 255.0, color->a / 255.0)), str);
}

static IDirect3DTexture9* texture_from_memory(const void* data, int size)
{
	int w = 0, h = 0, channels = 0;
	stbi_uc* pixels = stbi_load_from_memory(static_cast<const stbi_uc*>(data), size, &w, &h, &channels, 4);
	if (!pixels)
		return nullptr;

	IDirect3DTexture9* texture = nullptr;
	if (SUCCEEDED(device->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture, nullptr)))
	{
		D3DLOCKED_RECT locked{};
		if (SUCCEEDED(texture->LockRect(0, &locked, nullptr, 0)))
		{
			for (int y = 0; y < h; ++y)
			{
				auto* dst = static_cast<unsigned char*>(locked.pBits) + y * locked.Pitch;
				const auto* src = pixels + y * w * 4;
				for (int x = 0; x < w; ++x)
				{
					dst[x * 4 + 0] = src[x * 4 + 2];
					dst[x * 4 + 1] = src[x * 4 + 1];
					dst[x * 4 + 2] = src[x * 4 + 0];
					dst[x * 4 + 3] = src[x * 4 + 3];
				}
			}
			texture->UnlockRect(0);
		}
	}
	stbi_image_free(pixels);
	return texture;
}
