#include "panel.h"
#include <MinHook.h>
#include <d3d11_1.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <wincodec.h>
#include <windowsx.h>
#include <Xinput.h>
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

namespace upc::social {
    namespace {
        using winrt::com_ptr;
        using Clock = std::chrono::steady_clock;

        std::string fmt(_Printf_format_string_ const char* format, ...) {
            char buffer[512];
            va_list args;
            va_start(args, format);
            const int length = std::vsnprintf(buffer, sizeof(buffer), format, args);
            va_end(args);
            return length > 0 ? std::string(buffer, std::min<size_t>(static_cast<size_t>(length), sizeof(buffer) - 1)) : std::string();
        }

        std::atomic<bool> capturing{ false };
        std::mutex mutex;
        std::shared_ptr<Session> pending;
        std::shared_ptr<Session> hotkey_session;
        struct Input { UINT message; WPARAM wparam; LPARAM lparam; };
        std::vector<Input> inputs;

        HWND game{};
        WNDPROC game_procedure{};
        std::atomic<bool> attached{ false };

        using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
        using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
        using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
        using ResizeBuffers1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*);
        using ExecuteFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
        using PadFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
        PresentFn original_present{};
        Present1Fn original_present1{};
        ResizeBuffersFn original_resize_buffers{};
        ResizeBuffers1Fn original_resize_buffers1{};
        ExecuteFn original_execute{};
        PadFn original_pad{}, original_pad_ex{};

        std::atomic<ID3D12CommandQueue*> game_queue{ nullptr };
        void* execute_target{};
        std::atomic<bool> execute_hooked{ false };
        void release_queue_hook();

        struct Pad { WORD buttons = 0; short x = 0, y = 0; };

        class PlayStationPad {
        public:
            ~PlayStationPad() { close(); }
            bool read(Pad& pad) {
                if (device == INVALID_HANDLE_VALUE && !open()) return false;
                for (int i = 0; i < 16; ++i) {
                    DWORD size = 0;
                    if (reading && !GetOverlappedResult(device, &overlapped, &size, FALSE)) {
                        if (GetLastError() == ERROR_IO_INCOMPLETE) break;
                        close();
                        return false;
                    }
                    if (reading) decode(size);
                    ResetEvent(overlapped.hEvent);
                    reading = ReadFile(device, report.data(), static_cast<DWORD>(report.size()), nullptr, &overlapped)
                        || GetLastError() == ERROR_IO_PENDING;
                    if (!reading) { close(); return false; }
                }
                pad = last;
                return true;
            }

        private:
            HANDLE device = INVALID_HANDLE_VALUE;
            OVERLAPPED overlapped{};
            std::vector<BYTE> report;
            Pad last{};
            USHORT product = 0;
            bool reading = false;
            Clock::time_point searched{};

            bool open() {
                if (Clock::now() - searched < std::chrono::seconds(3)) return false;
                searched = Clock::now();
                GUID hid{};
                HidD_GetHidGuid(&hid);
                const auto set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
                if (set == INVALID_HANDLE_VALUE) return false;
                SP_DEVICE_INTERFACE_DATA item{ sizeof(item) };
                for (DWORD i = 0; device == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(set, nullptr, &hid, i, &item); ++i) {
                    alignas(SP_DEVICE_INTERFACE_DETAIL_DATA_W) BYTE buffer[2048];
                    auto detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer);
                    detail->cbSize = sizeof(*detail);
                    if (!SetupDiGetDeviceInterfaceDetailW(set, &item, detail, sizeof(buffer), nullptr, nullptr)) continue;
                    const auto handle = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
                    if (handle == INVALID_HANDLE_VALUE) continue;
                    HIDD_ATTRIBUTES attributes{ sizeof(attributes) };
                    PHIDP_PREPARSED_DATA parsed{};
                    HIDP_CAPS caps{};
                    if (HidD_GetAttributes(handle, &attributes) && attributes.VendorID == 0x054c && HidD_GetPreparsedData(handle, &parsed)) {
                        HidP_GetCaps(parsed, &caps);
                        HidD_FreePreparsedData(parsed);
                    }
                    if (caps.UsagePage == 1 && caps.Usage == 5) {
                        device = handle;
                        product = attributes.ProductID;
                        report.assign(caps.InputReportByteLength, 0);
                        overlapped = {};
                        overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                    }
                    else CloseHandle(handle);
                }
                SetupDiDestroyDeviceInfoList(set);
                return device != INVALID_HANDLE_VALUE;
            }

            void close() {
                if (device == INVALID_HANDLE_VALUE) return;
                CancelIo(device);
                CloseHandle(device);
                CloseHandle(overlapped.hEvent);
                device = INVALID_HANDLE_VALUE;
                reading = false;
                last = {};
            }

            void decode(DWORD size) {
                const bool dualsense = product == 0x0ce6 || product == 0x0df2;
                // Stick and button offsets for USB, Bluetooth simple and Bluetooth full reports.
                size_t stick = 1, buttons = 0;
                if (report[0] == 0x01) buttons = dualsense && report.size() == 64 ? 8 : 5;
                else if (report[0] == 0x31) { stick = 2; buttons = 9; }
                else if (report[0] == 0x11) { stick = 3; buttons = 7; }
                else return;
                if (size <= buttons) return;
                const BYTE value = report[buttons], hat = value & 0x0f;
                WORD result = 0;
                if (hat == 7 || hat == 0 || hat == 1) result |= XINPUT_GAMEPAD_DPAD_UP;
                if (hat >= 1 && hat <= 3) result |= XINPUT_GAMEPAD_DPAD_RIGHT;
                if (hat >= 3 && hat <= 5) result |= XINPUT_GAMEPAD_DPAD_DOWN;
                if (hat >= 5 && hat <= 7) result |= XINPUT_GAMEPAD_DPAD_LEFT;
                if (value & 0x10) result |= XINPUT_GAMEPAD_X;
                if (value & 0x20) result |= XINPUT_GAMEPAD_A;
                if (value & 0x40) result |= XINPUT_GAMEPAD_B;
                if (value & 0x80) result |= XINPUT_GAMEPAD_Y;
                last = { result, static_cast<short>((report[stick] - 128) * 256), static_cast<short>((128 - report[stick + 1]) * 256 - 1) };
            }
        };

        const char Shader[] = R"(
cbuffer Frame : register(b0) {
    float2 screen; float panel; float linear_output;
    float2 step; float2 cursor;
};
Texture2D source : register(t0);
Texture2D art : register(t1);
SamplerState smooth_sampler : register(s0);
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD; };
Vertex fullscreen(uint id : SV_VertexID) {
    Vertex v;
    v.uv = float2((id << 1) & 2, id & 2);
    v.position = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return v;
}
float4 blur(Vertex v) : SV_Target {
    static const float weight[5] = { 0.227027, 0.194595, 0.121622, 0.054054, 0.016216 };
    float4 sum = source.Sample(smooth_sampler, v.uv) * weight[0];
    for (int i = 1; i < 5; ++i)
        sum += (source.Sample(smooth_sampler, v.uv + step * i) + source.Sample(smooth_sampler, v.uv - step * i)) * weight[i];
    return sum;
}
float edge(float2 p, float2 a, float2 b) { return (p.x - a.x) * (b.y - a.y) - (p.y - a.y) * (b.x - a.x); }
bool inside(float2 p, float2 a, float2 b, float2 c) {
    float x = edge(p, a, b), y = edge(p, b, c), z = edge(p, c, a);
    return (x >= 0 && y >= 0 && z >= 0) || (x <= 0 && y <= 0 && z <= 0);
}
float4 compose(Vertex v) : SV_Target {
    float2 pixel = v.position.xy;
    float3 color = source.Sample(smooth_sampler, v.uv).rgb * (linear_output > 0.5 ? 0.12 : 0.38);
    if (pixel.x < panel) {
        color = art.Sample(smooth_sampler, float2(pixel.x / panel, v.uv.y)).rgb;
        if (linear_output > 0.5) color = pow(color, 2.2);
    }
    float2 p = (pixel - cursor) / max(screen.y / 1080, 1);
    if (inside(p, float2(-1.5, -3), float2(-1.5, 22), float2(17, 16))) color = 0;
    if (inside(p, float2(0, 0), float2(0, 19), float2(13.5, 13.5))) color = 1;
    return float4(color, 1);
}
)";

        struct Constants { float screen[2], panel, linear; float step[2], cursor[2]; };

        struct Surface {
            com_ptr<ID3D11Texture2D> texture;
            com_ptr<ID3D11ShaderResourceView> view;
            com_ptr<ID3D11RenderTargetView> target;
        };

        Surface surface(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT format, UINT bind,
            D3D11_USAGE usage = D3D11_USAGE_DEFAULT, UINT cpu_access = 0) {
            D3D11_TEXTURE2D_DESC description{ width, height, 1, 1, format,{ 1, 0 }, usage, bind, cpu_access, 0 };
            Surface result;
            winrt::check_hresult(device->CreateTexture2D(&description, nullptr, result.texture.put()));
            winrt::check_hresult(device->CreateShaderResourceView(result.texture.get(), nullptr, result.view.put()));
            if (bind & D3D11_BIND_RENDER_TARGET)
                winrt::check_hresult(device->CreateRenderTargetView(result.texture.get(), nullptr, result.target.put()));
            return result;
        }

        struct BackBuffer {
            com_ptr<ID3D11Texture2D> texture;
            com_ptr<ID3D11RenderTargetView> target;
        };

        struct Overlay {
            std::unique_ptr<Panel> panel;
            com_ptr<ID3D11Device> device;
            com_ptr<ID3D11DeviceContext1> context;
            com_ptr<ID3D11On12Device> on12;
            com_ptr<ID3DDeviceContextState> state;
            com_ptr<ID3D11VertexShader> vertex;
            com_ptr<ID3D11PixelShader> blur, compose;
            com_ptr<ID3D11SamplerState> sampler;
            com_ptr<ID3D11Buffer> constants;
            Surface copy, first, second, art;
            std::vector<BackBuffer> back_buffers;
            IDXGISwapChain* cached_chain{};
            D3D11_TEXTURE2D_DESC screen{};
            com_ptr<ID2D1Factory> shapes;
            com_ptr<IDWriteFactory> writer;
            com_ptr<IWICImagingFactory> imaging;
            com_ptr<IWICBitmap> bitmap;
            com_ptr<ID2D1RenderTarget> canvas;
            PlayStationPad playstation;
            Device last_device = Device::Keyboard;
            bool first_frame = true, closing = false, mouse = false, reported = false;
            WORD held = 0;
            Clock::time_point repeat{};
            POINT pointer{ -1, -1 };

            explicit Overlay(std::shared_ptr<Session> session, IDXGISwapChain* chain) : panel(std::make_unique<Panel>(std::move(session))) {
                if (SUCCEEDED(chain->GetDevice(__uuidof(ID3D11Device), device.put_void()))) {
                    log(Level::Detail, "Social", "The game draws with DirectX 11");
                }
                else {
                    ID3D12CommandQueue* queue = game_queue.load();
                    if (!queue) throw std::runtime_error("The game's DirectX 12 command queue is not known yet.");
                    com_ptr<ID3D12Device> device12;
                    winrt::check_hresult(queue->GetDevice(__uuidof(ID3D12Device), device12.put_void()));
                    IUnknown* queues[]{ queue };
                    winrt::check_hresult(D3D11On12CreateDevice(device12.get(), D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                        queues, 1, 0, device.put(), nullptr, nullptr));
                    on12 = device.as<ID3D11On12Device>();
                    log(Level::Detail, "Social", "The game draws with DirectX 12; the Social panel follows it");
                }
                DXGI_SWAP_CHAIN_DESC chainDesc{};
                if (SUCCEEDED(chain->GetDesc(&chainDesc))) {
                    log(Level::Detail, "Social", fmt("Swap chain: format=%u buffers=%u effect=%u flags=0x%x size=%ux%u windowed=%d",
                        chainDesc.BufferDesc.Format, chainDesc.BufferCount, chainDesc.SwapEffect, chainDesc.Flags,
                        chainDesc.BufferDesc.Width, chainDesc.BufferDesc.Height, chainDesc.Windowed ? 1 : 0));
                }
                com_ptr<ID3D11DeviceContext> immediate;
                device->GetImmediateContext(immediate.put());
                context = immediate.as<ID3D11DeviceContext1>();
                if (!on12) {
                    const auto level = device->GetFeatureLevel();
                    const UINT flags = device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED
                        ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED : 0;
                    winrt::check_hresult(device.as<ID3D11Device1>()->CreateDeviceContextState(flags, &level, 1,
                        D3D11_SDK_VERSION, __uuidof(ID3D11Device1), nullptr, state.put()));
                }
                auto compile = [](const char* entry, const char* target) {
                    com_ptr<ID3DBlob> code, errors;
                    winrt::check_hresult(D3DCompile(Shader, sizeof(Shader) - 1, nullptr, nullptr, nullptr, entry, target, 0, 0,
                        code.put(), errors.put()));
                    return code;
                    };
                const auto vs = compile("fullscreen", "vs_4_0"), bs = compile("blur", "ps_4_0"), cs = compile("compose", "ps_4_0");
                winrt::check_hresult(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, vertex.put()));
                winrt::check_hresult(device->CreatePixelShader(bs->GetBufferPointer(), bs->GetBufferSize(), nullptr, blur.put()));
                winrt::check_hresult(device->CreatePixelShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr, compose.put()));
                D3D11_SAMPLER_DESC sampling{};
                sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
                sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
                sampling.MaxLOD = D3D11_FLOAT32_MAX;
                winrt::check_hresult(device->CreateSamplerState(&sampling, sampler.put()));
                D3D11_BUFFER_DESC buffer{ sizeof(Constants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER,
                    D3D11_CPU_ACCESS_WRITE, 0, 0 };
                winrt::check_hresult(device->CreateBuffer(&buffer, nullptr, constants.put()));
                winrt::check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, shapes.put()));
                winrt::check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                    reinterpret_cast<IUnknown**>(writer.put())));
                const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) winrt::check_hresult(apartment);
                winrt::check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                    __uuidof(IWICImagingFactory), imaging.put_void()));
            }

            ~Overlay() { release_back_buffers(); }

            void resize(const D3D11_TEXTURE2D_DESC& description) {
                screen = description;
                const UINT width = description.Width, height = description.Height;
                copy = surface(device.get(), width, height, description.Format, D3D11_BIND_SHADER_RESOURCE);
                first = surface(device.get(), std::max(1u, width / 4), std::max(1u, height / 4), description.Format,
                    D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
                second = surface(device.get(), std::max(1u, width / 4), std::max(1u, height / 4), description.Format,
                    D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
                const float scale = height / PanelHeight;
                const UINT panel_width = static_cast<UINT>(PanelWidth * scale + 0.5f);
                art = surface(device.get(), panel_width, height, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_SHADER_RESOURCE,
                    D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
                bitmap = nullptr;
                canvas = nullptr;
                winrt::check_hresult(imaging->CreateBitmap(panel_width, height, GUID_WICPixelFormat32bppPBGRA,
                    WICBitmapCacheOnLoad, bitmap.put()));
                winrt::check_hresult(shapes->CreateWicBitmapRenderTarget(bitmap.get(), D2D1::RenderTargetProperties(), canvas.put()));
                canvas->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
                canvas->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                first_frame = true;
            }

            void redraw() {
                if (!first_frame && !panel->dirty()) return;
                first_frame = false;
                canvas->BeginDraw();
                panel->draw(*canvas, *writer);
                winrt::check_hresult(canvas->EndDraw());
                WICRect whole{ 0, 0 };
                UINT width = 0, height = 0, stride = 0, size = 0;
                winrt::check_hresult(bitmap->GetSize(&width, &height));
                whole.Width = width;
                whole.Height = height;
                com_ptr<IWICBitmapLock> lock;
                BYTE* pixels = nullptr;
                winrt::check_hresult(bitmap->Lock(&whole, WICBitmapLockRead, lock.put()));
                winrt::check_hresult(lock->GetStride(&stride));
                winrt::check_hresult(lock->GetDataPointer(&size, &pixels));
                D3D11_MAPPED_SUBRESOURCE mapped{};
                winrt::check_hresult(context->Map(art.texture.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
                auto* dst = static_cast<BYTE*>(mapped.pData);
                const UINT copy_bytes = std::min(stride, mapped.RowPitch);
                for (UINT row = 0; row < height; ++row)
                    std::memcpy(dst + static_cast<size_t>(row) * mapped.RowPitch, pixels + static_cast<size_t>(row) * stride, copy_bytes);
                context->Unmap(art.texture.get(), 0);
            }

            void release_back_buffers() {
                back_buffers.clear();
                cached_chain = nullptr;
                if (context) {
                    context->OMSetRenderTargets(0, nullptr, nullptr);
                    if (on12) {
                        context->ClearState();
                        context->Flush();
                    }
                }
            }

            void input() {
                std::vector<Input> events;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    events.swap(inputs);
                }
                RECT client{};
                GetClientRect(game, &client);
                const float to_x = client.right ? static_cast<float>(screen.Width) / client.right : 1;
                const float to_y = client.bottom ? static_cast<float>(screen.Height) / client.bottom : 1;
                const float scale = screen.Height / PanelHeight;
                POINT now{};
                if (GetCursorPos(&now) && ScreenToClient(game, &now) && (now.x != pointer.x || now.y != pointer.y)) {
                    const bool moved = pointer.x >= 0;
                    pointer = now;
                    if (moved) {
                        use(Device::Keyboard);
                        mouse = true;
                        panel->point(now.x * to_x / scale, now.y * to_y / scale);
                    }
                }
                for (const auto& event : events) {
                    if (closing) break;
                    switch (event.message) {
                    case WM_KEYDOWN: {
                        use(Device::Keyboard);
                        const auto key = event.wparam;
                        if (key == VK_UP) panel->press(Button::Up);
                        else if (key == VK_DOWN) panel->press(Button::Down);
                        else if (key == VK_LEFT) panel->press(Button::Left);
                        else if (key == VK_RIGHT) panel->press(Button::Right);
                        else if (key == VK_RETURN) panel->press(Button::Accept);
                        else if (key == VK_ESCAPE) panel->press(Button::Back);
                        else if (key == VK_F2 && (GetKeyState(VK_SHIFT) & 0x8000)) panel->press(Button::Exit);
                        else if (key == VK_TAB) panel->press(Button::Exit);
                        else if (key == VK_BACK) panel->press(Button::Erase);
                        break;
                    }
                    case WM_CHAR: panel->type(static_cast<wchar_t>(event.wparam)); break;
                    case WM_LBUTTONDOWN:
                    case WM_LBUTTONDBLCLK:
                        use(Device::Keyboard);
                        mouse = true;
                        panel->click(GET_X_LPARAM(event.lparam) * to_x / scale, GET_Y_LPARAM(event.lparam) * to_y / scale);
                        break;
                    case WM_MOUSEWHEEL: panel->scroll(GET_WHEEL_DELTA_WPARAM(event.wparam) * 0.8f); break;
                    }
                }
                controllers();
            }

            void use(Device device_used) {
                last_device = device_used;
                if (device_used != Device::Keyboard) mouse = false;
                panel->set_device(device_used);
            }

            Pad read_controllers(Device& source) {
                Pad pad;
                if (original_pad) for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) {
                    XINPUT_STATE current{};
                    if (original_pad(i, &current) != ERROR_SUCCESS) continue;
                    if (source != Device::Xbox) pad = { current.Gamepad.wButtons, current.Gamepad.sThumbLX, current.Gamepad.sThumbLY };
                    source = Device::Xbox;
                    if (current.Gamepad.wButtons) { pad.buttons = current.Gamepad.wButtons; break; }
                }
                Pad other;
                if (playstation.read(other) && (source == Device::Keyboard || other.buttons)) {
                    pad = other;
                    source = Device::PlayStation;
                }
                return pad;
            }

            void controllers() {
                Device source = Device::Keyboard;
                const Pad pad = read_controllers(source);
                WORD now = pad.buttons;
                if (pad.y > 16000) now |= XINPUT_GAMEPAD_DPAD_UP;
                if (pad.y < -16000) now |= XINPUT_GAMEPAD_DPAD_DOWN;
                if (pad.x < -16000) now |= XINPUT_GAMEPAD_DPAD_LEFT;
                if (pad.x > 16000) now |= XINPUT_GAMEPAD_DPAD_RIGHT;
                if (first_input && source != Device::Keyboard) use(source);
                first_input = false;
                constexpr WORD directions = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN |
                    XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT;
                WORD pressed = now & ~held;
                const auto time = Clock::now();
                if (pressed & directions) repeat = time + std::chrono::milliseconds(400);
                else if ((now & directions) && time > repeat) {
                    pressed |= now & directions;
                    repeat = time + std::chrono::milliseconds(110);
                }
                held = now;
                if (!pressed || closing) return;
                use(source);
                const std::pair<int, Button> mapping[]{
                    { XINPUT_GAMEPAD_DPAD_UP, Button::Up },{ XINPUT_GAMEPAD_DPAD_DOWN, Button::Down },
                    { XINPUT_GAMEPAD_DPAD_LEFT, Button::Left },{ XINPUT_GAMEPAD_DPAD_RIGHT, Button::Right },
                    { XINPUT_GAMEPAD_A, Button::Accept },{ XINPUT_GAMEPAD_B, Button::Back },
                    { XINPUT_GAMEPAD_Y, Button::Exit },{ XINPUT_GAMEPAD_X, Button::Erase } };
                for (const auto& [mask, button] : mapping) if (pressed & mask) panel->press(button);
            }
            bool first_input = true;

            bool released() const {
                for (int key : {VK_ESCAPE, VK_RETURN, VK_TAB, VK_LBUTTON}) if (GetAsyncKeyState(key) & 0x8000) return false;
                return !held;
            }

            void pass(ID3D11PixelShader* shader, ID3D11ShaderResourceView* input_view, ID3D11RenderTargetView* output,
                UINT width, UINT height, const Constants& values) {
                ID3D11ShaderResourceView* none[2]{};
                context->PSSetShaderResources(0, 2, none);
                context->OMSetRenderTargets(1, &output, nullptr);
                const D3D11_VIEWPORT viewport{ 0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1 };
                context->RSSetViewports(1, &viewport);
                D3D11_MAPPED_SUBRESOURCE mapped{};
                winrt::check_hresult(context->Map(constants.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
                std::memcpy(mapped.pData, &values, sizeof(values));
                context->Unmap(constants.get(), 0);
                ID3D11ShaderResourceView* views[]{ input_view, art.view.get() };
                context->PSSetShaderResources(0, 2, views);
                context->PSSetShader(shader, nullptr, 0);
                context->Draw(3, 0);
            }

            bool frame(IDXGISwapChain* chain) {
                if (cached_chain != chain) release_back_buffers();
                UINT back_index = 0;
                if (on12) {
                    com_ptr<IDXGISwapChain3> flip;
                    winrt::check_hresult(chain->QueryInterface(__uuidof(IDXGISwapChain3), flip.put_void()));
                    back_index = flip->GetCurrentBackBufferIndex();
                }
                if (back_index >= back_buffers.size()) back_buffers.resize(back_index + 1);
                BackBuffer& cached = back_buffers[back_index];
                if (!cached.texture) {
                    if (on12) {
                        com_ptr<ID3D12Resource> buffer;
                        winrt::check_hresult(chain->GetBuffer(back_index, __uuidof(ID3D12Resource), buffer.put_void()));
                        const D3D11_RESOURCE_FLAGS bind{ D3D11_BIND_RENDER_TARGET };
                        winrt::check_hresult(on12->CreateWrappedResource(buffer.get(), &bind, D3D12_RESOURCE_STATE_PRESENT,
                            D3D12_RESOURCE_STATE_PRESENT, __uuidof(ID3D11Texture2D), cached.texture.put_void()));
                    }
                    else winrt::check_hresult(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), cached.texture.put_void()));
                    winrt::check_hresult(device->CreateRenderTargetView(cached.texture.get(), nullptr, cached.target.put()));
                    cached_chain = chain;
                }
                ID3D11Texture2D* back = cached.texture.get();
                ID3D11RenderTargetView* output = cached.target.get();
                D3D11_TEXTURE2D_DESC description{};
                back->GetDesc(&description);
                if (description.Width != screen.Width || description.Height != screen.Height || description.Format != screen.Format) {
                    D3D11_TEXTURE2D_DESC single = description;
                    single.SampleDesc = { 1, 0 };
                    resize(single);
                }
                input();
                panel->tick();
                closing = closing || panel->closed();
                if (closing) return !released();

                com_ptr<ID3DDeviceContextState> previous;
                if (on12) {
                    ID3D11Resource* wrapped[]{ back };
                    on12->AcquireWrappedResources(wrapped, 1);
                }
                else context->SwapDeviceContextState(state.get(), previous.put());
                redraw();
                if (description.SampleDesc.Count > 1)
                    context->ResolveSubresource(copy.texture.get(), 0, back, 0, description.Format);
                else context->CopyResource(copy.texture.get(), back);
                context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                context->VSSetShader(vertex.get(), nullptr, 0);
                ID3D11SamplerState* samplers[]{ sampler.get() };
                context->PSSetSamplers(0, 1, samplers);
                ID3D11Buffer* buffers[]{ constants.get() };
                context->PSSetConstantBuffers(0, 1, buffers);

                const UINT small_width = std::max(1u, screen.Width / 4), small_height = std::max(1u, screen.Height / 4);
                const float unit = screen.Height / 2160.0f;
                Constants values{};
                values.screen[0] = static_cast<float>(screen.Width);
                values.screen[1] = static_cast<float>(screen.Height);
                ID3D11ShaderResourceView* source = copy.view.get();
                for (int round = 0; round < 1; ++round) {
                    values.step[0] = unit / small_width;
                    values.step[1] = 0;
                    pass(blur.get(), source, first.target.get(), small_width, small_height, values);
                    values.step[0] = 0;
                    values.step[1] = unit / small_height;
                    pass(blur.get(), first.view.get(), second.target.get(), small_width, small_height, values);
                    source = second.view.get();
                }
                values.panel = PanelWidth * screen.Height / PanelHeight;
                values.linear = screen.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || screen.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
                    || screen.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
                RECT client{};
                GetClientRect(game, &client);
                values.cursor[0] = mouse && client.right ? pointer.x * static_cast<float>(screen.Width) / client.right : -100;
                values.cursor[1] = mouse && client.bottom ? pointer.y * static_cast<float>(screen.Height) / client.bottom : -100;
                pass(compose.get(), source, output, screen.Width, screen.Height, values);

                ID3D11ShaderResourceView* none[2]{};
                context->PSSetShaderResources(0, 2, none);
                context->OMSetRenderTargets(0, nullptr, nullptr);
                if (on12) {
                    ID3D11Resource* wrapped[]{ back };
                    on12->ReleaseWrappedResources(wrapped, 1);
                    context->Flush();
                }
                else context->SwapDeviceContextState(previous.get(), nullptr);
                if (!reported) {
                    reported = true;
                    const HRESULT removed = device->GetDeviceRemovedReason();
                    log(Level::Detail, "Social", fmt("Drew the first frame: %s, back buffer format=%u %ux%u samples=%u, device status=0x%lx",
                        on12 ? "DirectX 12 (D3D11On12)" : "DirectX 11", screen.Format, screen.Width, screen.Height,
                        description.SampleDesc.Count, static_cast<unsigned long>(removed)));
                }
                return true;
            }
        };

        std::unique_ptr<Overlay> overlay;

        void finish() {
            overlay.reset();
            log(Level::Info, "Social", "Closed the Social panel");
            capturing = false;
            publish_event(OverlayHidden);
        }

        bool attach(HWND window);

        void render(IDXGISwapChain* chain) {
            DXGI_SWAP_CHAIN_DESC description{};
            if (FAILED(chain->GetDesc(&description)) || !attach(description.OutputWindow)) return;
            if (!capturing) return;
            try {
                if (!overlay) {
                    com_ptr<ID3D11Device> d3d11;
                    if (FAILED(chain->GetDevice(__uuidof(ID3D11Device), d3d11.put_void())) && !game_queue.load()) return;
                    std::shared_ptr<Session> session;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        session = std::move(pending);
                        inputs.clear();
                    }
                    if (!session) return;
                    overlay = std::make_unique<Overlay>(std::move(session), chain);
                }
                release_queue_hook();
                if (!overlay->frame(chain)) finish();
            }
            catch (const winrt::hresult_error& error) {
                log(Level::Problem, "Social", "The Social panel had to close: " + winrt::to_string(error.message()));
                finish();
            }
            catch (const std::exception& error) {
                log(Level::Problem, "Social", std::string("The Social panel had to close: ") + error.what());
                finish();
            }
        }

        thread_local bool presenting = false;

        HRESULT STDMETHODCALLTYPE hooked_present(IDXGISwapChain* chain, UINT interval, UINT flags) {
            if (!presenting && !(flags & DXGI_PRESENT_TEST)) render(chain);
            const bool nested = presenting;
            presenting = true;
            const auto result = original_present(chain, interval, flags);
            presenting = nested;
            return result;
        }

        HRESULT STDMETHODCALLTYPE hooked_present1(IDXGISwapChain1* chain, UINT interval, UINT flags,
            const DXGI_PRESENT_PARAMETERS* parameters) {
            if (!presenting && !(flags & DXGI_PRESENT_TEST)) render(chain);
            const bool nested = presenting;
            presenting = true;
            const auto result = original_present1(chain, interval, flags, parameters);
            presenting = nested;
            return result;
        }

        HRESULT STDMETHODCALLTYPE hooked_resize_buffers(IDXGISwapChain* chain, UINT count, UINT width, UINT height,
            DXGI_FORMAT format, UINT flags) {
            if (overlay) overlay->release_back_buffers();
            return original_resize_buffers(chain, count, width, height, format, flags);
        }

        HRESULT STDMETHODCALLTYPE hooked_resize_buffers1(IDXGISwapChain3* chain, UINT count, UINT width, UINT height,
            DXGI_FORMAT format, UINT flags, const UINT* node_mask,
            IUnknown* const* present_queue) {
            if (overlay) overlay->release_back_buffers();
            return original_resize_buffers1(chain, count, width, height, format, flags, node_mask, present_queue);
        }

        void STDMETHODCALLTYPE hooked_execute(ID3D12CommandQueue* self, UINT count, ID3D12CommandList* const* lists) {
            if (!game_queue.load() && self && self->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                ID3D12CommandQueue* expected = nullptr;
                self->AddRef();
                if (!game_queue.compare_exchange_strong(expected, self)) self->Release();
            }
            original_execute(self, count, lists);
        }

        DWORD silence(DWORD result, XINPUT_STATE* state) {
            if (capturing && result == ERROR_SUCCESS) state->Gamepad = {};
            return result;
        }
        DWORD WINAPI hooked_pad(DWORD user, XINPUT_STATE* state) { return silence(original_pad(user, state), state); }
        DWORD WINAPI hooked_pad_ex(DWORD user, XINPUT_STATE* state) { return silence(original_pad_ex(user, state), state); }

        LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
            if (!capturing && message == WM_KEYDOWN && !(lparam & 0x40000000) &&
                wparam == VK_F2 && (GetKeyState(VK_SHIFT) & 0x8000)) {
                std::shared_ptr<Session> session;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    session = hotkey_session;
                }
                if (session) show_overlay(std::move(session));
                return 0;
            }
            if (capturing) {
                const bool keyboard = message >= WM_KEYFIRST && message <= WM_KEYLAST;
                const bool mouse = message >= WM_MOUSEFIRST && message <= WM_MOUSELAST;
                const bool system = message == WM_SYSKEYDOWN || message == WM_SYSKEYUP || message == WM_SYSCHAR;
                if ((keyboard && !system) || mouse) {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (inputs.size() < 256) inputs.push_back({ message, wparam, lparam });
                    return 0;
                }
                if (message == WM_INPUT) return DefWindowProcW(window, message, wparam, lparam);
                if (message == WM_SETCURSOR && LOWORD(lparam) == HTCLIENT) {
                    SetCursor(nullptr);
                    return TRUE;
                }
            }
            return CallWindowProcW(game_procedure, window, message, wparam, lparam);
        }

        bool is_game_window(HWND window) {
            DWORD process = 0;
            GetWindowThreadProcessId(window, &process);
            if (process != GetCurrentProcessId() || !IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return false;
            RECT area{};
            return GetClientRect(window, &area) && area.right >= 640;
        }

        // The game window is the one the game actually draws into, not the first large window that appears.
        bool attach(HWND window) {
            if (!window) return false;
            if (window == game) return true;
            if (game && IsWindow(game) && IsWindowVisible(game)) return false;
            if (!is_game_window(window)) return false;
            if (game && IsWindow(game))
                SetWindowLongPtrW(game, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(game_procedure));
            // Saved before swapping, because the window thread may call us immediately.
            game_procedure = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(window, GWLP_WNDPROC));
            game = window;
            SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(window_procedure));
            log(Level::Info, "Social", "Attached to the game window; Shift+F2 is ready");
            attached = true;
            return true;
        }

        void hook(void* target, void* replacement, void* original) {
            const auto created = MH_CreateHook(target, replacement, static_cast<void**>(original));
            const auto enabled = created == MH_OK || created == MH_ERROR_ALREADY_CREATED ? MH_EnableHook(target) : created;
            if (enabled != MH_OK && enabled != MH_ERROR_ENABLED)
                throw std::runtime_error("Cannot hook the game for the friends overlay.");
        }

        void hook_presentation() {
            const auto window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, nullptr, nullptr);
            DXGI_SWAP_CHAIN_DESC description{};
            description.BufferCount = 1;
            description.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            description.OutputWindow = window;
            description.SampleDesc.Count = 1;
            description.Windowed = TRUE;
            com_ptr<IDXGISwapChain> chain;
            com_ptr<ID3D11Device> device;
            const auto result = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                D3D11_SDK_VERSION, &description, chain.put(), device.put(), nullptr, nullptr);
            if (SUCCEEDED(result)) {
                hook((*reinterpret_cast<void***>(chain.get()))[8], &hooked_present, &original_present);
                hook((*reinterpret_cast<void***>(chain.get()))[13], &hooked_resize_buffers, &original_resize_buffers);
                if (const auto newer = chain.try_as<IDXGISwapChain1>())
                    hook((*reinterpret_cast<void***>(newer.get()))[22], &hooked_present1, &original_present1);
                if (const auto swap3 = chain.try_as<IDXGISwapChain3>())
                    hook((*reinterpret_cast<void***>(swap3.get()))[39], &hooked_resize_buffers1, &original_resize_buffers1);
            }
            DestroyWindow(window);
            winrt::check_hresult(result);
        }

        void hook_command_queue() {
            com_ptr<ID3D12Device> device;
            if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), device.put_void()))) return;
            D3D12_COMMAND_QUEUE_DESC description{};
            description.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            com_ptr<ID3D12CommandQueue> queue;
            if (FAILED(device->CreateCommandQueue(&description, __uuidof(ID3D12CommandQueue), queue.put_void()))) return;
            // Vtable slot 10: IUnknown(3) + ID3D12Object(4) + ID3D12DeviceChild(1) + two before it.
            execute_target = (*reinterpret_cast<void***>(queue.get()))[10];
            hook(execute_target, &hooked_execute, &original_execute);
            execute_hooked = true;
        }

        void release_queue_hook() {
            if (game_queue.load() && execute_hooked.exchange(false)) {
                MH_DisableHook(execute_target);
                log(Level::Detail, "Social", "Stopped watching the command queue; it is known now");
            }
        }

        void hook_controllers() {
            const auto xinput = LoadLibraryW(L"xinput1_4.dll");
            if (!xinput) return;
            hook(GetProcAddress(xinput, "XInputGetState"), &hooked_pad, &original_pad);
            // Ordinal 100 is the variant that also reports the Guide button.
            if (const auto extended = GetProcAddress(xinput, MAKEINTRESOURCEA(100)))
                hook(extended, &hooked_pad_ex, &original_pad_ex);
        }

        void install() {
            static std::mutex install_mutex;
            static bool installed = false;

            std::lock_guard<std::mutex> lock(install_mutex);

            if (installed) return;
            const auto status = MH_Initialize();
            if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED)
                throw std::runtime_error("Cannot start the hook library.");
            hook_presentation();
            hook_command_queue();
            hook_controllers();
            installed = true;
        }
    }

    void show_overlay(std::shared_ptr<Session> session) {
        if (capturing) return;
        try {
            install();
            {
                std::lock_guard<std::mutex> lock(mutex);
                pending = std::move(session);
            }
            capturing = true;
            log(Level::Info, "Social", "Opened the Social panel");
        }
        catch (const winrt::hresult_error& error) {
            log(Level::Problem, "Social", "The Social panel could not open: " + winrt::to_string(error.message()));
            publish_event(OverlayHidden);
        }
        catch (const std::exception& error) {
            log(Level::Problem, "Social", std::string("The Social panel could not open: ") + error.what());
            publish_event(OverlayHidden);
        }
    }

    // Experiment: holds the first caller until the window is attached, for 3 seconds at most.
    void wait_for_attach() {
        static std::atomic<bool> waited{ false };
        if (waited.exchange(true)) return;
        const auto start = Clock::now();
        while (!attached && Clock::now() - start < std::chrono::seconds(3)) Sleep(10);
        const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        log(Level::Info, "Social", fmt("%s after waiting %lld ms",
            attached ? "Window attached" : "Gave up on the window", static_cast<long long>(spent)));
    }

    void enable_hotkey(std::shared_ptr<Session> session) {
        if (!session) return;

        {
            std::lock_guard<std::mutex> lock(mutex);
            hotkey_session = std::move(session);
        }

        static std::atomic<bool> started{ false };

        if (started.exchange(true)) return;

        std::thread([] {
            try {
                install();
                return;
            }
            catch (const winrt::hresult_error& error) {
                log(Level::Problem, "Social", "Hotkey installation failed: " + winrt::to_string(error.message()));
            }
            catch (const std::exception& error) {
                log(Level::Problem, "Social", std::string("Hotkey installation failed: ") + error.what());
            }
            started.store(false);
            }).detach();
    }

}