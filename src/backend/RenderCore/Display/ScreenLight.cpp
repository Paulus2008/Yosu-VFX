#include "ScreenLight.h"

#include <QWindow>

#if defined(_WIN32)
#include <dxgi1_6.h>

#include <memory>

namespace {

struct Release {
    void operator()(IUnknown* object) const { object->Release(); }
};
template <typename T>
using Com = std::unique_ptr<T, Release>;

} // namespace

ScreenLight ScreenLight::of(const QWindow& window) {
    const HMONITOR monitor = MonitorFromWindow(reinterpret_cast<HWND>(window.winId()), MONITOR_DEFAULTTONEAREST);
    IDXGIFactory1* made = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&made)))) {
        return {};
    }
    const Com<IDXGIFactory1> factory(made);
    IDXGIAdapter1* nextAdapter = nullptr;
    for (UINT a = 0; factory->EnumAdapters1(a, &nextAdapter) == S_OK; ++a) {
        const Com<IDXGIAdapter1> adapter(nextAdapter);
        IDXGIOutput* nextOutput = nullptr;
        for (UINT o = 0; adapter->EnumOutputs(o, &nextOutput) == S_OK; ++o) {
            const Com<IDXGIOutput> output(nextOutput);
            IDXGIOutput6* detailed = nullptr;
            DXGI_OUTPUT_DESC1 about{};
            if (FAILED(output->QueryInterface(__uuidof(IDXGIOutput6), reinterpret_cast<void**>(&detailed)))) {
                continue;
            }
            const Com<IDXGIOutput6> screen(detailed);
            if (SUCCEEDED(screen->GetDesc1(&about)) && about.Monitor == monitor) {
                return {true, about.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, about.MaxLuminance};
            }
        }
    }
    return {};
}
#else
// Only the surface knows it: what it offers counts.
ScreenLight ScreenLight::of(const QWindow&) { return {}; }
#endif
