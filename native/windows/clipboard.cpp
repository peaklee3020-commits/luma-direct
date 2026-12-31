#include "clipboard.hpp"
#include "../shared/clipboard_data.hpp"
#include "clipboard-move.hpp"
#include "clipboard-owner.hpp"
#include "shell-files.hpp"
#include "../shared/file-receipt.hpp"
#include <charconv>

namespace luma {
static bool sizeAllowed(UINT w, UINT h) {
    return w && h && w <= 8192 && h <= 8192 && w * h <= 16777216;
}
// Convert standard 24/32 bit DIBs in either scan-line order. Limit offsets
// and decoded sizes before reading pixels or creating a WIC bitmap.
Bytes dibToPng(IWICImagingFactory* f, const Bytes& dib) {
    BITMAPINFOHEADER b{};
    if (!f || dib.size() < sizeof b)
        return {};
    memcpy(&b, dib.data(), sizeof b);
    if (b.biSize < sizeof b || b.biSize > dib.size() || b.biPlanes != 1 ||
        (b.biCompression != BI_RGB && b.biCompression != BI_BITFIELDS) ||
        (b.biBitCount != 24 && b.biBitCount != 32) || b.biHeight < -8192 || b.biClrUsed)
        return {};
    UINT w = b.biWidth, h = std::abs(b.biHeight);
    if (!sizeAllowed(w, h))
        return {};
    size_t offset = b.biSize;
    if (b.biCompression == BI_BITFIELDS) {
        if (dib.size() < sizeof(b) + 12)
            return {};
        DWORD masks[3]{};
        memcpy(masks, dib.data() + sizeof b, 12);
        if (masks[0] != 0xff0000 || masks[1] != 0xff00 || masks[2] != 0xff)
            return {};
        if (b.biSize == sizeof b)
            offset += 12;
    }
    unsigned stride = ((w * b.biBitCount + 31) / 32) * 4;
    if (offset + stride * h > dib.size())
        return {};
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
        FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) ||
        FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(w, h)))
        return {};
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (FAILED(frame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat24bppBGR)
        return {};
    Bytes row(w * 3);
    for (UINT y = 0; y < h; ++y) {
        auto in = dib.data() + offset + (b.biHeight > 0 ? h - 1 - y : y) * stride;
        if (b.biBitCount == 32) {
            for (UINT x = 0; x < w; ++x)
                memcpy(row.data() + 3 * x, in + 4 * x, 3);
        } else
            memcpy(row.data(), in, w * 3);
        if (FAILED(frame->WritePixels(1, 3 * w, 3 * w, row.data())))
            return {};
    }
    STATSTG info{};
    if (FAILED(frame->Commit()) || FAILED(enc->Commit()) || FAILED(stream->Stat(&info, STATFLAG_NONAME)) ||
        !info.cbSize.QuadPart || info.cbSize.QuadPart > LD_MAX_COPY ||
        FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr)))
        return {};
    Bytes png(info.cbSize.LowPart);
    ULONG read = 0;
    if (FAILED(stream->Read(png.data(), ULONG(png.size()), &read)) || read != png.size())
        return {};
    return png;
}
Bytes pngToDib(IWICImagingFactory* f, const uint8_t* buf, size_t n) {
    if (!f || !buf || !n || n > LD_MAX_COPY)
        return {};
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> convert;
    UINT w = 0, h = 0, count = 0;
    if (FAILED(f->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(buf), DWORD(n))) ||
        FAILED(f->CreateDecoder(GUID_ContainerFormatPng, nullptr, &dec)) ||
        FAILED(dec->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(dec->GetFrameCount(&count)) || count != 1 || FAILED(dec->GetFrame(0, &frame)) ||
        FAILED(frame->GetSize(&w, &h)) || !sizeAllowed(w, h) || FAILED(f->CreateFormatConverter(&convert)) ||
        FAILED(convert->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                   nullptr, 0, WICBitmapPaletteTypeCustom)))
        return {};
    BITMAPINFOHEADER b{};
    b.biSize = sizeof b;
    b.biWidth = w;
    b.biHeight = -LONG(h);
    b.biPlanes = 1;
    b.biBitCount = 32;
    b.biSizeImage = w * h * 4;
    Bytes out(sizeof b + b.biSizeImage);
    memcpy(out.data(), &b, sizeof b);
    if (FAILED(convert->CopyPixels(nullptr, 4 * w, b.biSizeImage, out.data() + sizeof b)))
        return {};
    return out;
}
std::wstring windowsLineBreaks(const std::wstring& value) {
    std::wstring s;
    wchar_t last = 0;
    for (wchar_t c : value) {
        if (c == L'\n' && last != L'\r')
            s.push_back(L'\r');
        s.push_back(c);
        last = c;
    }
    return s;
}
std::string wireText(const std::wstring& value) {
    std::wstring s;
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == L'\r' && i + 1 < value.size() && value[i + 1] == L'\n')
            continue;
        s.push_back(value[i]);
    }
    return utf8(s);
}

static Bytes getData(UINT format, size_t max, bool* oversized = nullptr) {
    HANDLE mem = GetClipboardData(format);
    if (!mem)
        return {};
    size_t n = GlobalSize(mem);
    if (oversized)
        *oversized = n > max;
    if (!n || n > max)
        return {};
    auto data = static_cast<const BYTE*>(GlobalLock(mem));
    if (!data)
        return {};
    Bytes b(data, data + n);
    GlobalUnlock(mem);
    return b;
}
static bool writeData(UINT format, const void* p, size_t n, bool clear = false) {
    if (!format || !p || !n)
        return false;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, n);
    if (!mem)
        return false;
    auto data = GlobalLock(mem);
    if (data) {
        memcpy(data, p, n);
        GlobalUnlock(mem);
        if ((!clear || EmptyClipboard()) && SetClipboardData(format, mem))
            return true;
    }
    GlobalFree(mem);
    return false;
}
static bool excludeFromHistory(UINT format) {
    if (!format || !IsClipboardFormatAvailable(format))
        return false;
    auto b = getData(format, 32);
    DWORD flag = 0;
    if (b.size() >= 4)
        memcpy(&flag, b.data(), 4);
    return !flag;
}
// CF_HTML offsets are UTF-8 byte offsets, not UTF-16 code units. Extract
// just the fragment, without SourceURL and the surrounding HTML document.
static std::string_view htmlFragment(const Bytes& bytes) {
    if (bytes.empty())
        return {};
    std::string_view doc((const char*)bytes.data(), bytes.size());
    doc = doc.substr(0, doc.find('\0'));
    auto offset = [&](std::string_view key) {
        auto i = doc.find(key);
        if (i == std::string_view::npos)
            return i;
        i += key.size();
        while (i < doc.size() && doc[i] == ' ')
            ++i;
        size_t result = 0;
        auto read = std::from_chars(doc.data() + i, doc.data() + doc.size(), result);
        return read.ec == std::errc() && result <= doc.size() ? result : std::string_view::npos;
    };
    auto start = offset("StartFragment:"), end = offset("EndFragment:");
    if (start < end && end <= doc.size())
        return doc.substr(start, end - start);
    constexpr std::string_view left = "<!--StartFragment-->", right = "<!--EndFragment-->";
    start = doc.find(left);
    end = doc.find(right);
    if (start == std::string_view::npos || end == std::string_view::npos || start + left.size() >= end)
        return {};
    return doc.substr(start + left.size(), end - start - left.size());
}
static std::string windowsHTML(std::string_view fragment) {
    if (fragment.empty() || fragment.size() > LD_MAX_TEXT)
        return {};
    constexpr std::string_view prefix = "<html><body><!--StartFragment-->",
                               suffix = "<!--EndFragment--></body></html>";
    std::string data = "Version:1.0\r\nStartHTML:0000000000\r\nEndHTML:0000000000\r\nStartFragment:"
                       "0000000000\r\nEndFragment:0000000000\r\n";
    auto put = [&](std::string_view key, size_t value) {
        auto n = std::to_string(value);
        data.replace(data.find(key) + key.size() + 10 - n.size(), n.size(), n);
    };
    put("StartHTML:", data.size());
    data += prefix;
    put("StartFragment:", data.size());
    data += fragment;
    put("EndFragment:", data.size());
    data += suffix;
    put("EndHTML:", data.size());
    return data;
}

static bool offerFiles(LDSession* s, const Bytes& raw, bool cut, DWORD version, uint64_t epoch) {
    if (raw.size() < sizeof(DROPFILES) + 2 || !ld_file_enabled(s))
        return false;
    DROPFILES header{};
    memcpy(&header, raw.data(), sizeof header);
    if (header.pFiles < sizeof header || header.pFiles >= raw.size())
        return false;
    auto base = raw.data() + header.pFiles;
    auto bytes = raw.size() - header.pFiles;
    std::wstring paths;
    if (header.fWide) {
        paths.resize(bytes / sizeof(wchar_t));
        memcpy(paths.data(), base, paths.size() * sizeof(wchar_t));
    } else {
        int n = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, (const char*)base, int(bytes), nullptr, 0);
        if (n <= 0)
            return false;
        paths.resize(n);
        if (MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, (const char*)base, int(bytes), paths.data(),
                                n) != n)
            return false;
    }
    std::string wire;
    unsigned count = 0;
    for (size_t from = 0; from < paths.size();) {
        auto end = paths.find(L'\0', from);
        if (end == from) {
            // Parsing a large multi-selection can outlive its source.
            // Never start a transfer for an obsolete clipboard or session.
            return count > 0 && GetClipboardSequenceNumber() == version && ld_copy_epoch(s) == epoch &&
                   ld_file_enabled(s) && ld_file_copy(s, (const uint8_t*)wire.data(), wire.size(), cut);
        }
        if (end == std::wstring::npos || end - from >= 32767 || ++count > 4096)
            return false;
        auto name = paths.substr(from, end - from);
        if (!shellfiles::normalize(name))
            return false;
        auto encoded = utf8(name);
        if (encoded.empty() || wide(encoded) != name || wire.size() + encoded.size() + 1 > LD_MAX_TEXT)
            return false;
        wire += encoded;
        wire += '\0';
        from = end + 1;
    }
    return false;
}
// A FileNameW fallback represents a single real file or directory selected
// in Explorer. Never choose one name from a multi-item or virtual selection.
static bool offerShellFile(LDSession* s, const Bytes& raw, DWORD version, uint64_t epoch) {
    auto paths = shellfiles::paths(raw);
    if (paths.size() != 1)
        return false;
    const auto& name = paths.front();
    if (!filemove::detail::local(name))
        return false;
    const auto drive = GetDriveTypeW(name.substr(0, 3).c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK && drive != DRIVE_CDROM)
        return false;
    if (!filemove::detail::plainDirectories(filemove::detail::parent(name)))
        return false;
    auto bytes = utf8(name);
    if (bytes.empty() || wide(bytes) != name)
        return false;
    bytes.push_back(0);
    return GetClipboardSequenceNumber() == version && ld_copy_epoch(s) == epoch && ld_file_enabled(s) &&
           ld_file_copy(s, (const uint8_t*)bytes.data(), bytes.size(), false);
}

struct ClipboardFormats {
    UINT png = RegisterClipboardFormatW(L"PNG");
    UINT html = RegisterClipboardFormatW(L"HTML Format");
    UINT marker = RegisterClipboardFormatW(L"direct.luma.desktop.clipboard.v2");
    UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    UINT history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    UINT cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
    UINT name = RegisterClipboardFormatW(L"FileNameW");
    UINT items = RegisterClipboardFormatW(L"Shell IDList Array");
};

// Caller owns the clipboard only during this snapshot. Conversion, drive
// checks, transfers and waiting for a delayed producer all happen unlocked.
struct LocalSelection {
    Bytes data, fragment;
    enum Kind { None, Files, Single, Text, Png, Dib } kind = None;
    bool cut = false, retry = false;
    const char* hint = nullptr;

    void read(const ClipboardFormats& f, bool files, unsigned attempts, DWORD version) {
        auto has = [](UINT type) { return type && IsClipboardFormatAvailable(type); };
        if (has(f.marker))
            return;
        if (!f.marker || !f.exclude || !f.history || !f.cloud || has(f.exclude) ||
            excludeFromHistory(f.history) || excludeFromHistory(f.cloud)) {
            hint = "来源限制剪贴板同步";
            return;
        }
        auto fetch = [&](UINT format, size_t limit, Kind type) {
            kind = type;
            // WM_CLIPBOARDUPDATE may arrive before a delayed renderer has
            // bumped the sequence. Request rendering, but do not copy or
            // offer any old contents merely because the window was notified.
            if (GetClipboardSequenceNumber() == version) {
                if (!GetClipboardData(format)) {
                    retry = true;
                    return;
                }
                if (GetClipboardSequenceNumber() == version)
                    return;
            }
            bool oversized = false;
            data = getData(format, limit, &oversized);
            if (oversized)
                hint = "剪贴板内容超出限制";
            else
                retry = data.empty();
        };
        const bool drop = has(CF_HDROP);
        if (drop || has(f.name) || has(f.items)) {
            if (!files) {
                hint = "请在两端开启文件同步后重连";
                return;
            }
            if (drop) {
                fetch(CF_HDROP, 2 * LD_MAX_TEXT + sizeof(DROPFILES) + 64, Files);
                if (!retry) {
                    cut = !data.empty() && filemove::cutSelection() && filemove::explorerSelection();
                    return;
                }
                if (attempts < 4 || !has(f.items))
                    return;
            }
            if (has(f.name) && filemove::explorerSelection()) {
                if (has(f.items)) {
                    const auto items = getData(f.items, 1024 * 1024);
                    if (items.empty()) {
                        retry = true;
                        return;
                    }
                    if (!shellfiles::singleItem(items)) {
                        if (!drop)
                            hint = "未取得完整的文件列表";
                        return;
                    }
                }
                fetch(f.name, 65536, Single);
            } else if (!drop)
                hint = "请复制本地文件或文件夹";
        } else if (has(CF_UNICODETEXT)) {
            fetch(CF_UNICODETEXT, 2 * LD_MAX_TEXT + 64, Text);
            if (!data.empty() && has(f.html))
                fragment = getData(f.html, LD_MAX_TEXT + 8192);
        } else if (has(f.png))
            fetch(f.png, LD_MAX_COPY, Png);
        else if (has(CF_DIB))
            fetch(CF_DIB, 68 * 1024 * 1024, Dib);
        else if (has(CF_DIBV5))
            fetch(CF_DIBV5, 68 * 1024 * 1024, Dib);
    }
    bool offer(const Connection& link, IWICImagingFactory* factory, DWORD version, uint64_t epoch) {
        auto current = [&] {
            return !link->stop && epoch == ld_copy_epoch(link->s) && GetClipboardSequenceNumber() == version;
        };
        if (!current() || data.empty())
            return false;
        if (kind == Files || kind == Single) {
            bool sent = kind == Files ? offerFiles(link->s, data, cut, version, epoch)
                                      : offerShellFile(link->s, data, version, epoch);
            if (!sent)
                hint = "文件无法发送，请重新复制本地文件";
            return sent;
        }
        if (kind == Text && data.size() >= 2) {
            std::wstring local(data.size() / 2, L'\0');
            memcpy(local.data(), data.data(), local.size() * 2);
            local.resize(wcsnlen(local.data(), local.size()));
            auto plain = wireText(local);
            return !plain.empty() && current() && sendFormatted(link->s, plain, htmlFragment(fragment));
        }
        if (kind != Png && kind != Dib)
            return false;
        ld_copy_preparing(link->s, 1);
        if (kind == Dib)
            data = dibToPng(factory, data);
        const bool sent =
            !data.empty() && current() && ld_copy_send(link->s, LD_PNG, data.data(), data.size());
        if (!sent && epoch == ld_copy_epoch(link->s))
            ld_copy_preparing(link->s, 0);
        return sent;
    }
};

static std::string clipboardFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    std::string name;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &path)) && path) {
        name = utf8(path);
        if (wide(name) != path)
            name.clear();
    }
    CoTaskMemFree(path);
    return name;
}
void resumeClipboardCache() {
    const auto inbox = clipboardFolder(FOLDERID_LocalAppData);
    if (!inbox.empty())
        ld_file_cache_resume(reinterpret_cast<const uint8_t*>(inbox.data()), inbox.size());
}
static bool registerFileRoots(LDSession* session) {
    auto bytes = [](const std::string& path) {
        return path.empty() ? nullptr : reinterpret_cast<const uint8_t*>(path.data());
    };
    // Explorer copies from CF_HDROP into the user's chosen destination.
    // Keep its source private, even when Downloads is available for cut backups.
    const auto inbox = clipboardFolder(FOLDERID_LocalAppData);
    const auto downloads = clipboardFolder(FOLDERID_Downloads);
    return ld_file_roots(session, bytes(inbox), inbox.size(), bytes(downloads), downloads.size()) != 0;
}

static Bytes fileDrop(const LDCopy& delivery) {
    std::wstring paths;
    if (!deliveredPaths(delivery, [&](std::string_view name) {
            auto path = wide(std::string(name));
            if (path.empty())
                return false;
            paths += path;
            paths += wchar_t(0);
            return true;
        }))
        return {};
    DROPFILES h{};
    h.fWide = TRUE;
    h.pFiles = sizeof h;
    Bytes result(sizeof h + sizeof(wchar_t) * (paths.size() + 1));
    memcpy(result.data(), &h, sizeof h);
    memcpy(result.data() + sizeof h, paths.c_str(), result.size() - sizeof h);
    return result;
}

void clipboardWorker(Connection link, HWND owner, DWORD version) {
    bool initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    ComPtr<IWICImagingFactory> factory;
    if (initialized)
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    const bool watchCache = ld_file_enabled(link->s) && (!owner || registerFileRoots(link->s));
    // Cache lifetime follows the OS sequence, independent of the formats we
    // can send. A clipboard notification alone does not invalidate a file.
    DWORD cacheStamp = watchCache ? GetClipboardSequenceNumber() : 0;
    if (watchCache)
        ld_file_cache_observe(link->s, cacheStamp);
    auto observeCache = [&](DWORD stamp) {
        if (watchCache && stamp && cacheStamp != stamp) {
            cacheStamp = stamp;
            ld_file_cache_observe(link->s, stamp);
        }
    };
    const ClipboardFormats formats;
    ClipItem incoming;
    // Delayed rendering can leave a format advertised but temporarily unreadable.
    DWORD retryStamp = version;
    unsigned retries = 0;
    auto epoch = ld_copy_epoch(link->s);
    std::wstring value;
    std::string rich;
    Bytes dib, drop;
    bool files = false;
    filemove::Receipt<filemove::MoveWitness> receipt;
    auto report = [&](bool ok, DWORD stamp = 0) {
        if (!ok)
            receipt.clear();
        if (files)
            ld_file_result_at(link->s, incoming.serial, ok, stamp);
        else if (incoming.kind)
            ld_copy_result(link->s, incoming.serial, ok);
        files = false;
        incoming.discard();
        std::wstring().swap(value);
        std::string().swap(rich);
        Bytes().swap(dib);
        Bytes().swap(drop);
    };
    while (!link->stop) {
        auto current = ld_copy_epoch(link->s);
        if (!current || current != epoch) {
            receipt.clear();
            incoming.discard();
            files = false;
            value.clear();
            rich.clear();
            dib.clear();
            drop.clear();
            epoch = current;
            link->clipboardHint = nullptr;
            link->clipboardRefresh = false;
            retries = 0;
            version = GetClipboardSequenceNumber();
            observeCache(version);
            ld_copy_observed(link->s, version, 0);
            Sleep(32);
            continue;
        }
        receipt.tick(link->s, GetClipboardSequenceNumber() != version);
        if (!incoming.kind) {
            files = ld_file_read(link->s, &incoming);
            if (!files)
                ld_copy_read(link->s, &incoming);
            if (incoming.kind)
                receipt.prepare(incoming);
        }
        auto stamp = GetClipboardSequenceNumber();
        observeCache(stamp);
        const bool probe = link->clipboardRefresh.exchange(false);
        if (stamp != version || probe || retries) {
            if (retryStamp != stamp) {
                retries = 0;
                retryStamp = stamp;
            }
            if (OpenClipboard(owner)) {
                LocalSelection local;
                local.read(formats, ld_file_enabled(link->s), retries, version);
                auto readStamp = GetClipboardSequenceNumber();
                CloseClipboard();
                observeCache(readStamp);
                if (link->stop || epoch != ld_copy_epoch(link->s))
                    continue;
                if (readStamp != retryStamp) {
                    retries = 0;
                    retryStamp = readStamp;
                }
                if (readStamp != version && !retries) {
                    report(false);
                    ld_copy_preparing(link->s, 0);
                    ld_file_changed(link->s);
                    link->clipboardHint = nullptr;
                }
                if (local.retry && retries++ < 24) {
                    // Keep a pending paste tied to the same version. Never
                    // consume an older item during this bounded retry.
                    if (readStamp != version)
                        link->clipboardHint = "等待读取剪贴板";
                    Sleep(32);
                    continue;
                }
                retries = 0;
                if (readStamp != version) {
                    version = readStamp;
                    bool sent = local.offer(link, factory.Get(), version, epoch);
                    if (!link->stop && epoch == ld_copy_epoch(link->s)) {
                        link->clipboardHint = local.retry ? "读取失败，请重新复制" : local.hint;
                        ld_copy_observed(link->s, version, sent && GetClipboardSequenceNumber() == version);
                    }
                }
            } else if (probe)
                link->clipboardRefresh = true;
        } else if (incoming.kind) {
            if (files && drop.empty())
                drop = fileDrop(incoming);
            if ((incoming.kind == LD_TEXT || incoming.kind == LD_RICH) && value.empty()) {
                ClipText text(incoming);
                value = windowsLineBreaks(wide(std::string(text.plain)));
                rich = windowsHTML(text.html);
            }
            if (incoming.kind == LD_PNG && dib.empty())
                dib = pngToDib(factory.Get(), incoming.data, incoming.len);
            if (dib.empty() && value.empty() && drop.empty())
                report(false);
            else if (!link->stop && OpenClipboard(owner)) {
                const auto previous = version;
                bool applied = false;
                if (GetClipboardSequenceNumber() == version && !link->stop &&
                    ld_copy_epoch(link->s) == epoch) {
                    bool ok = files ? writeData(CF_HDROP, drop.data(), drop.size(), true)
                              : !value.empty()
                                  ? writeData(CF_UNICODETEXT, value.c_str(), 2 * (value.size() + 1), true)
                                  : writeData(CF_DIB, dib.data(), dib.size(), true);
                    if (ok) {
                        applied = true;
                        link->clipboardHint = nullptr;
                        if (files && !filemove::setDropEffect(receipt.active()))
                            receipt.clear();
                        DWORD flag = 1, zero = 0;
                        if (!rich.empty())
                            writeData(formats.html, rich.c_str(), rich.size() + 1);
                        if (!dib.empty())
                            writeData(formats.png, incoming.data, incoming.len);
                        writeData(formats.marker, &flag, sizeof flag);
                        writeData(formats.cloud, &zero, sizeof zero);
                    }
                    version = GetClipboardSequenceNumber();
                }
                bool closed = CloseClipboard() != 0;
                const auto after = GetClipboardSequenceNumber();
                observeCache(after);
                if (ld_copy_epoch(link->s) == epoch) {
                    const bool stable = applied && closed && version && after == version;
                    report(applied && closed, stable ? version : 0);
                    if (stable && !link->stop && GetClipboardSequenceNumber() == version)
                        ld_copy_mirrored(link->s, previous, version);
                    else
                        ld_copy_observed(link->s, version, 0);
                }
            }
        }
        Sleep(32);
    }
    factory.Reset();
    if (initialized)
        CoUninitialize();
}
} // namespace luma
