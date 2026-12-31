#pragma once
#include "platform.hpp"
#include "../shared/update.hpp"
#include <winhttp.h>

namespace luma::updates {
struct HttpHandle {
    HINTERNET value;
    explicit HttpHandle(HINTERNET v) : value(v) {}
    ~HttpHandle() {
        if (value)
            WinHttpCloseHandle(value);
    }
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
};

inline bool fetchWindows(const std::string& address, Sink& sink) {
    HttpHandle session(WinHttpOpen(L"LumaDirect-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.value || !WinHttpSetTimeouts(session.value, 10000, 10000, 15000, 20000))
        return false;
    std::wstring url(address.begin(), address.end());
    const auto end = Clock::now() + std::chrono::seconds(sink.limit > 512 * 1024 ? 600 : 35);
    for (unsigned hop = 0; hop <= 5 && !sink.cancelled() && Clock::now() < end; ++hop) {
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = parts.dwUserNameLength =
            parts.dwPasswordLength = DWORD(-1);
        if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS ||
            parts.nPort != 443 || parts.dwUserNameLength || parts.dwPasswordLength ||
            !parts.dwHostNameLength || !parts.dwUrlPathLength)
            return false;
        std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        if (std::any_of(host.begin(), host.end(), [](wchar_t c) { return c > 127; }) ||
            !allowedHost(std::string(host.begin(), host.end())))
            return false;
        std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (parts.dwExtraInfoLength)
            path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        HttpHandle connection(WinHttpConnect(session.value, host.c_str(), 443, 0));
        if (!connection.value)
            return false;
        HttpHandle request(WinHttpOpenRequest(connection.value, L"GET", path.c_str(), nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              WINHTTP_FLAG_SECURE));
        DWORD disable = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
        if (!request.value ||
            !WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
            !WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0,
                                0, 0) ||
            !WinHttpReceiveResponse(request.value, nullptr))
            return false;
        DWORD status = 0, len = sizeof(status);
        if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX))
            return false;
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            wchar_t location[8192]{};
            len = sizeof(location);
            if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                                     location, &len, WINHTTP_NO_HEADER_INDEX))
                return false;
            url = location;
            continue;
        }
        if (status != 200)
            return false;
        uint8_t buffer[64 * 1024];
        while (!sink.cancelled() && Clock::now() < end) {
            DWORD n = 0;
            if (!WinHttpReadData(request.value, buffer, sizeof(buffer), &n))
                return false;
            if (!n)
                return sink.ok();
            if (!sink.write(buffer, n))
                return false;
        }
        return false;
    }
    return false;
}
} // namespace luma::updates
