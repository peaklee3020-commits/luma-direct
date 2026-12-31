// Render only a fixture DC and drive only this diagnostic's private window.
#define wWinMain LumaProbeEntry
#include "display-check.cpp"
#undef wWinMain
#include <fstream>
void exportPanel(const char* name, int dpi) {
    auto& r = report;
    r.scale = dpi;
    const int width = r.px(designW), height = r.px(designH);
    BITMAPINFO bmi{};
    auto& hdr = bmi.bmiHeader;
    hdr.biSize = sizeof(hdr);
    hdr.biPlanes = 1;
    hdr.biBitCount = 32;
    hdr.biWidth = width;
    hdr.biHeight = -height;
    HDC dc = CreateCompatibleDC(nullptr);
    void* pixels = nullptr;
    auto dib = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &pixels, nullptr, 0);
    assert(dc && dib && pixels);
    auto old = SelectObject(dc, dib);
    r.draw(dc);
    SetViewportOrgEx(dc, r.px(458), r.px(499), nullptr);
    r.button(dc, false, r.done, false, false);
    SetViewportOrgEx(dc, r.px(582), r.px(499), nullptr);
    r.button(dc, true, true, false, false);
    GdiFlush();
    BITMAPFILEHEADER head{};
    head.bfType = 0x4d42;
    head.bfOffBits = sizeof(hdr) + sizeof(head);
    head.bfSize = head.bfOffBits + width * height * 4;
    std::ofstream f(name, std::ios::binary);
    assert(f.write((char*)&head, sizeof(head)));
    assert(f.write((char*)&hdr, sizeof(hdr)));
    assert(f.write((char*)pixels, width * height * 4));
    f.close();
    SelectObject(dc, old);
    DeleteObject(dib);
    DeleteDC(dc);
}
int wmain() {
    setbuf(stdout, nullptr);
    // The Wine adapter can offer BGRA presentation without a video device.
    // Exercise the probe on an actual flip chain as well as on its fallback.
    {
        Device display;
        assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                           D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                           &display.device, nullptr, &display.context)));
        for (auto size : sizes) {
            Cell cell;
            runRGB(display, size, cell);
            printf("RGB probe %ux%u %s %u/%u\n", size.w, size.h, cell.cpuRGB ? "GDI" : "DXGI", cell.valid,
                   cell.tested);
            assert(!cell.cpuRGB && cell.state == State::Passed && cell.valid == frames &&
                   cell.tested == frames);
        }
    }
    auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.hInstance = instance;
    wc.lpszClassName = L"LumaOfflineFixture";
    wc.lpfnWndProc = proc;
    assert(RegisterClassW(&wc));
    HWND w =
        CreateWindowW(wc.lpszClassName, L"Test", WS_OVERLAPPED | WS_SYSMENU | WS_CAPTION | WS_CLIPCHILDREN, 0,
                      0, 720, 560, nullptr, nullptr, instance, nullptr);
    assert(w && !IsWindowVisible(w));
    report.layout(w, 96, 0, 0, false);
    exportPanel("target/display-check/start.bmp", 96);
    report.begin(w);
    for (int pass = 0; pass < 2; ++pass) {
        assert(!IsWindowEnabled(report.again));
        for (auto end = GetTickCount64() + 60000; GetTickCount64() < end && !report.retryable;) {
            MSG m{};
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
                DispatchMessageW(&m);
            Sleep(10);
        }
        assert(report.retryable && IsWindowEnabled(report.again));
        assert(report.cells[0][0].state == State::Passed && report.cells[0][2].state == State::Passed);
        assert(report.cells.size() == 8 && std::size(englishRows) == 8);
        for (const auto& cell : report.cells.back())
            assert(cell.state == State::Passed && cell.valid == frames && cell.tested == frames);
        exportPanel("target/display-check/done.bmp", 96);
        if (!pass)
            SendMessageW(report.again, BM_CLICK, 0, 0);
    }
    report.cells[2][0] = {State::Mismatch, 29, 32};
    exportPanel("target/display-check/color.bmp", 144);
    SendMessageW(report.again, BM_CLICK, 0, 0);
    assert(!report.retryable);
    SendMessageW(report.close, BM_CLICK, 0, 0);
    assert(!IsWindow(w) && !report.worker.joinable());
    puts("PASS hidden diagnostic UI, two runs, retry, cancel during third run and worker shutdown");
}
