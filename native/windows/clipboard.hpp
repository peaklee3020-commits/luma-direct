#pragma once
#include "platform.hpp"
#include <wincodec.h>
#include <shlobj.h>
namespace luma {
Bytes dibToPng(IWICImagingFactory*, const Bytes&);
Bytes pngToDib(IWICImagingFactory*, const uint8_t*, size_t);
std::wstring windowsLineBreaks(const std::wstring&);
std::string wireText(const std::wstring&);
void clipboardWorker(Connection, HWND, DWORD);
void resumeClipboardCache();
} // namespace luma
