#include "skeet/client/welcome_toast.hpp"

#include <windows.h>
#include <mmsystem.h>
#include <winhttp.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace skeet::ui
{
    namespace
    {
        constexpr CLSID k_clsid_wic_factory = {
            0xcacaf262, 0x9370, 0x4615, { 0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a }
        };
        constexpr GUID k_guid_wic_32bpp_rgba = {
            0xf5c7ad2d, 0x6a8d, 0x43dd, { 0xa7, 0xa8, 0xa2, 0x99, 0x35, 0x26, 0x1a, 0xe9 }
        };

        std::vector<uint8_t> download_bytes_http(const std::string& url)
        {
            if (url.empty())
                return {};

            HMODULE mod = LoadLibraryW(L"winhttp.dll");
            if (!mod) return {};

            auto p_crack = reinterpret_cast<decltype(&WinHttpCrackUrl)>(GetProcAddress(mod, "WinHttpCrackUrl"));
            auto p_open = reinterpret_cast<decltype(&WinHttpOpen)>(GetProcAddress(mod, "WinHttpOpen"));
            auto p_connect = reinterpret_cast<decltype(&WinHttpConnect)>(GetProcAddress(mod, "WinHttpConnect"));
            auto p_open_req = reinterpret_cast<decltype(&WinHttpOpenRequest)>(GetProcAddress(mod, "WinHttpOpenRequest"));
            auto p_send = reinterpret_cast<decltype(&WinHttpSendRequest)>(GetProcAddress(mod, "WinHttpSendRequest"));
            auto p_recv = reinterpret_cast<decltype(&WinHttpReceiveResponse)>(GetProcAddress(mod, "WinHttpReceiveResponse"));
            auto p_avail = reinterpret_cast<decltype(&WinHttpQueryDataAvailable)>(GetProcAddress(mod, "WinHttpQueryDataAvailable"));
            auto p_read = reinterpret_cast<decltype(&WinHttpReadData)>(GetProcAddress(mod, "WinHttpReadData"));
            auto p_close = reinterpret_cast<decltype(&WinHttpCloseHandle)>(GetProcAddress(mod, "WinHttpCloseHandle"));
            if (!p_crack || !p_open || !p_connect || !p_open_req || !p_send || !p_recv || !p_avail || !p_read || !p_close)
                return {};

            std::wstring wurl(url.begin(), url.end());
            URL_COMPONENTS uc{};
            uc.dwStructSize = sizeof(uc);
            wchar_t host[256]{};
            wchar_t path[1024]{};
            uc.lpszHostName = host;
            uc.dwHostNameLength = 256;
            uc.lpszUrlPath = path;
            uc.dwUrlPathLength = 1024;
            if (!p_crack(wurl.c_str(), 0, 0, &uc))
                return {};

            HINTERNET ses = p_open(L"SenseCore-Toast/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            if (!ses) return {};
            HINTERNET con = p_connect(ses, host, uc.nPort, 0);
            if (!con) { p_close(ses); return {}; }

            DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
            HINTERNET req = p_open_req(con, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
            std::vector<uint8_t> data;
            if (req && p_send(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                p_recv(req, nullptr))
            {
                DWORD avail = 0;
                while (p_avail(req, &avail) && avail > 0)
                {
                    size_t cur = data.size();
                    data.resize(cur + avail);
                    DWORD read = 0;
                    if (!p_read(req, data.data() + cur, avail, &read) || read == 0)
                    {
                        data.resize(cur);
                        break;
                    }
                    data.resize(cur + read);
                    if (data.size() > 2 * 1024 * 1024) break;
                }
            }
            if (req) p_close(req);
            p_close(con);
            p_close(ses);
            return data;
        }

        ID3D11ShaderResourceView* create_avatar_srv(ID3D11Device* device, const std::vector<uint8_t>& raw)
        {
            if (!device || raw.empty())
                return nullptr;

            ComPtr<IWICImagingFactory> wic;
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapDecoder> decoder;
            ComPtr<IWICBitmapFrameDecode> frame;
            ComPtr<IWICFormatConverter> conv;

            if (FAILED(CoCreateInstance(k_clsid_wic_factory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
                FAILED(wic->CreateStream(&stream)) ||
                FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(raw.data()), static_cast<DWORD>(raw.size()))) ||
                FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
                FAILED(decoder->GetFrame(0, &frame)) ||
                FAILED(wic->CreateFormatConverter(&conv)) ||
                FAILED(conv->Initialize(frame.Get(), k_guid_wic_32bpp_rgba, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                return nullptr;

            UINT w = 0, h = 0;
            conv->GetSize(&w, &h);
            std::vector<uint32_t> pixels(w * h);
            if (FAILED(conv->CopyPixels(nullptr, w * 4, w * h * 4, reinterpret_cast<BYTE*>(pixels.data()))))
                return nullptr;

            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = w;
            desc.Height = h;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            D3D11_SUBRESOURCE_DATA init{ pixels.data(), w * 4, 0 };
            ComPtr<ID3D11Texture2D> tex;
            ID3D11ShaderResourceView* srv = nullptr;
            if (SUCCEEDED(device->CreateTexture2D(&desc, &init, &tex)))
                device->CreateShaderResourceView(tex.Get(), nullptr, &srv);
            return srv;
        }

        void play_achievement_chime()
        {
            HMODULE winmm = LoadLibraryW(L"winmm.dll");
            if (!winmm) return;
            auto p_play = reinterpret_cast<decltype(&PlaySoundW)>(GetProcAddress(winmm, "PlaySoundW"));
            if (!p_play) return;

            if (!p_play(L"assets\\achievement.wav", nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT))
            {
                p_play(L"SystemNotification", nullptr, SND_ALIAS | SND_ASYNC);
            }
        }
    }

    void welcome_toast::trigger(ID3D11Device* device, const welcome_toast_config& cfg)
    {
        if (avatar_srv_)
        {
            avatar_srv_->Release();
            avatar_srv_ = nullptr;
        }

        line1_ = "Hello, " + cfg.username;
        line2_ = "Successfully loaded";
        line3_ = "Subscription: " + std::to_string(cfg.days_remaining) + " days remaining";
        duration_ = cfg.duration_sec > 0.5f ? cfg.duration_sec : 5.0f;
        elapsed_ = 0.0f;
        active_ = true;

        if (device && !cfg.avatar_url.empty())
        {
            auto bytes = download_bytes_http(cfg.avatar_url);
            avatar_srv_ = create_avatar_srv(device, bytes);
        }

        play_achievement_chime();
    }

    void welcome_toast::render(float delta_sec)
    {
        if (!active_)
            return;

        elapsed_ += delta_sec;
        if (elapsed_ >= duration_)
        {
            active_ = false;
            if (avatar_srv_)
            {
                avatar_srv_->Release();
                avatar_srv_ = nullptr;
            }
            return;
        }

        float alpha = 1.0f;
        if (elapsed_ < 0.35f)
            alpha = elapsed_ / 0.35f;
        else if (elapsed_ > duration_ - 0.45f)
            alpha = std::max(0.0f, (duration_ - elapsed_) / 0.45f);

        const float slide_x = 18.0f - (1.0f - std::min(1.0f, elapsed_ / 0.28f)) * 280.0f;
        const float y = 18.0f;
        const float w = 270.0f;
        const float h = 64.0f;

        (void)slide_x;
        (void)y;
        (void)w;
        (void)h;
        (void)alpha;
    }
}
