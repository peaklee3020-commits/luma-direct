#pragma once
#include "payload.hpp"
#include <newdev.h>
#include "../../native/windows/virtual-display-win.hpp"

namespace luma::setup {
inline constexpr GUID displayClass{
    0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
// Private device property. An instance name or matching vendor ID by itself
// is never sufficient proof that the device was created by this installer.
inline constexpr DEVPROPKEY ownerKey{
    {0xab681dbb, 0xa34b, 0x43da, {0x9f, 0x11, 0xc2, 0x61, 0x79, 0x06, 0x49, 0x1b}}, 2};
// DEVPKEY_Device_DriverInfPath from devpkey.h.
inline constexpr DEVPROPKEY infKey{
    {0xa8b865dd, 0x2e3d, 0x4094, {0xad, 0x97, 0xe5, 0x93, 0xa7, 0x0c, 0x75, 0xd6}}, 5};

struct Key {
    HKEY h{};
    ~Key() {
        if (h)
            RegCloseKey(h);
    }
    std::optional<Receipt> read() const {
        wchar_t id[201]{};
        DWORD size = sizeof(id), type = 0;
        auto a = RegQueryValueExW(h, L"InstanceId", nullptr, &type, reinterpret_cast<BYTE*>(id), &size);
        Receipt record;
        DWORD bytes = DWORD(record.token.size()), tokenType = 0;
        auto b = RegQueryValueExW(h, L"OwnerToken", nullptr, &tokenType, record.token.data(), &bytes);
        if (a == ERROR_FILE_NOT_FOUND && b == ERROR_FILE_NOT_FOUND)
            return std::nullopt;
        if (a || b || type != REG_SZ || tokenType != REG_BINARY || bytes != record.token.size() ||
            size < sizeof(wchar_t) || size % sizeof(wchar_t) || id[size / sizeof(wchar_t) - 1] != 0 ||
            (wcslen(id) + 1) * sizeof(wchar_t) != size)
            fail(L"已有设备记录不完整，已保留原状", ERROR_INVALID_DATA);
        record.id = id;
        return record;
    }
};
struct DeviceSet {
    HDEVINFO h = INVALID_HANDLE_VALUE;
    ~DeviceSet() {
        if (h != INVALID_HANDLE_VALUE)
            SetupDiDestroyDeviceInfoList(h);
    }
};
inline std::wstring instance(HDEVINFO set, SP_DEVINFO_DATA& device) {
    wchar_t id[201]{};
    if (!SetupDiGetDeviceInstanceIdW(set, &device, id, DWORD(std::size(id)), nullptr))
        fail(L"无法确认设备实例");
    return id;
}
inline std::vector<std::wstring> ids(HDEVINFO set, SP_DEVINFO_DATA& device, DWORD property) {
    DWORD bytes = 0, type = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set, &device, property, &type, nullptr, 0, &bytes)) {
        auto error = GetLastError();
        if (error == ERROR_INVALID_DATA || error == ERROR_FILE_NOT_FOUND)
            return {};
        if (error != ERROR_INSUFFICIENT_BUFFER)
            fail(L"无法读取显示设备标识", error);
    }
    if (bytes < 2 * sizeof(wchar_t) || bytes > 65536 || bytes % sizeof(wchar_t))
        fail(L"显示设备标识长度异常", ERROR_INVALID_DATA);
    std::vector<wchar_t> text(bytes / sizeof(wchar_t) + 2);
    if (!SetupDiGetDeviceRegistryPropertyW(set, &device, property, &type,
                                           reinterpret_cast<BYTE*>(text.data()), bytes, nullptr) ||
        type != REG_MULTI_SZ)
        fail(L"显示设备标识类型异常", ERROR_INVALID_DATA);
    std::vector<std::wstring> result;
    for (auto p = text.data(); *p; p += wcslen(p) + 1)
        result.emplace_back(p);
    return result;
}

class System {
    HWND parent;
    DeviceSet devices;
    SP_DEVINFO_DATA device{};
    std::wstring staged;
    bool registered = false, marked = false, restart = false;

    void emptySet() {
        devices.h = SetupDiCreateDeviceInfoList(&displayClass, parent);
        if (devices.h == INVALID_HANDLE_VALUE)
            fail(L"无法打开 Windows 显示设备列表");
        device.cbSize = sizeof(device);
    }
    bool exactDevice(const Receipt& record) {
        if (!valid(record) || !IsEqualGUID(device.ClassGuid, displayClass) ||
            !same(record.id, instance(devices.h, device)))
            return false;
        auto hardware = ids(devices.h, device, SPDRP_HARDWAREID);
        return hardware.size() == 1 && same(hardware.front(), hardwareId);
    }
    void noteRestart(BOOL requested) {
        SP_DEVINSTALL_PARAMS_W params{};
        params.cbSize = sizeof(params);
        restart |= requested || (SetupDiGetDeviceInstallParamsW(devices.h, &device, &params) &&
                                 (params.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)));
    }
    void uninstallNode() {
        BOOL reboot = FALSE;
        // Uninstall only the supplied device node, never its vendor package.
        if (!DiUninstallDevice(parent, devices.h, &device, 0, &reboot))
            fail(L"Windows 未能移除专用虚拟显示器");
        noteRestart(reboot);
    }

  public:
    explicit System(HWND window) : parent(window) {}
    System(const System&) = delete;
    System& operator=(const System&) = delete;
    void requireAdmin() const {
        static_assert(sizeof(void*) == 8);
        SYSTEM_INFO info{};
        GetNativeSystemInfo(&info);
        if (info.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64)
            fail(L"此驱动仅支持 x64 版 Windows", ERROR_NOT_SUPPORTED);
        Handle token;
        TOKEN_ELEVATION elevation{};
        DWORD bytes = 0;
        BYTE admin[SECURITY_MAX_SID_SIZE]{};
        DWORD length = sizeof(admin);
        BOOL member = FALSE;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.h) ||
            !GetTokenInformation(token.h, TokenElevation, &elevation, sizeof(elevation), &bytes) ||
            !elevation.TokenIsElevated ||
            !CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admin, &length) ||
            !CheckTokenMembership(nullptr, admin, &member) || !member)
            fail(L"请在本机通过管理员授权后重试", ERROR_ELEVATION_REQUIRED);
    }
    std::optional<Receipt> receipt() const {
        Key key;
        auto rc =
            RegOpenKeyExW(HKEY_LOCAL_MACHINE, registryKey, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key.h);
        if (rc == ERROR_FILE_NOT_FOUND)
            return std::nullopt;
        if (rc)
            fail(L"无法读取专用设备记录", rc);
        return key.read();
    }
    void save(const Receipt& record) const {
        Key key;
        auto rc =
            RegCreateKeyExW(HKEY_LOCAL_MACHINE, registryKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
                            KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key.h, nullptr);
        if (rc)
            fail(L"无法创建专用设备记录", rc);
        if (key.read())
            fail(L"设备记录已变化，未覆盖原记录", ERROR_ALREADY_EXISTS);
        rc = RegSetValueExW(key.h, L"OwnerToken", 0, REG_BINARY, record.token.data(),
                            DWORD(record.token.size()));
        if (rc)
            fail(L"无法保存设备归属", rc);
        rc = RegSetValueExW(key.h, L"InstanceId", 0, REG_SZ, reinterpret_cast<const BYTE*>(record.id.c_str()),
                            DWORD((record.id.size() + 1) * sizeof(wchar_t)));
        if (rc) {
            RegDeleteValueW(key.h, L"OwnerToken");
            fail(L"无法保存设备实例", rc);
        }
    }
    void clear(const Receipt& record) const {
        Key key;
        auto rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, registryKey, 0,
                                KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, &key.h);
        if (rc)
            fail(L"无法打开待清理的设备记录", rc);
        if (key.read() != record)
            fail(L"设备记录已变化，未覆盖原记录", ERROR_INVALID_DATA);
        rc = RegDeleteValueW(key.h, L"InstanceId");
        if (!rc)
            rc = RegDeleteValueW(key.h, L"OwnerToken");
        if (rc)
            fail(L"专用设备记录未能完全清理", rc);
    }
    bool vendorDevice(bool roots) const {
        DeviceSet all;
        all.h = roots ? SetupDiGetClassDevsW(nullptr, L"ROOT", parent, DIGCF_ALLCLASSES)
                      : SetupDiGetClassDevsW(&displayClass, nullptr, parent, 0);
        if (all.h == INVALID_HANDLE_VALUE)
            fail(L"无法检查已有显示设备");
        for (DWORD i = 0;; ++i) {
            SP_DEVINFO_DATA found{};
            found.cbSize = sizeof(found);
            if (!SetupDiEnumDeviceInfo(all.h, i, &found)) {
                if (GetLastError() != ERROR_NO_MORE_ITEMS)
                    fail(L"未能完整检查已有显示设备");
                break;
            }
            if (ours(instance(all.h, found)))
                return true;
            for (auto property : {SPDRP_HARDWAREID, SPDRP_COMPATIBLEIDS})
                for (const auto& id : ids(all.h, found, property))
                    if (vendorId(id))
                        return true;
        }
        return false;
    }
    bool foreign() const {
        // Include disconnected adapters and as-yet unclassified root nodes.
        // Some releases also share a UMDF DLL path across instance IDs.
        if (vendorDevice(false) || vendorDevice(true))
            return true;
        wchar_t directory[MAX_PATH]{};
        auto size = GetSystemDirectoryW(directory, MAX_PATH);
        if (!size || size >= MAX_PATH)
            fail(L"无法检查已有驱动文件");
        const auto dll = std::wstring(directory) + L"\\drivers\\UMDF\\MttVDD.dll";
        if (GetFileAttributesW(dll.c_str()) != INVALID_FILE_ATTRIBUTES)
            return !verifiedFile(files[1], dll);
        const auto error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
            fail(L"无法确认已有驱动文件版本", error);
        return false;
    }
    bool open(const std::wstring& id) {
        emptySet();
        if (SetupDiOpenDeviceInfoW(devices.h, id.c_str(), parent, 0, &device))
            return true;
        auto code = GetLastError();
        if (code == ERROR_NO_SUCH_DEVINST)
            return false;
        fail(L"无法读取已登记的专用显示设备", code);
    }
    bool matches(const Receipt& record) {
        Token actual{};
        DEVPROPTYPE type = 0;
        DWORD bytes = 0;
        return exactDevice(record) &&
               SetupDiGetDevicePropertyW(devices.h, &device, &ownerKey, &type, actual.data(),
                                         DWORD(actual.size()), &bytes, 0) &&
               type == DEVPROP_TYPE_BINARY && bytes == actual.size() && actual == record.token;
    }
    bool remove(const Receipt& record) {
        vdd::detail::PhysicalPixels dpi;
        auto desktop = vdd::Windows{}.read(record.id);
        if (desktop.outputs.empty())
            fail(L"无法确认当前显示布局，请在本机桌面重试", ERROR_BUSY);
        for (const auto& out : desktop.outputs)
            if (out.owned && out.mode.attached() && !desktop.editable())
                fail(L"请先将实体屏幕设为主屏，并断开虚拟屏的镜像或跨屏布局", ERROR_BUSY);
        if (!matches(record) || receipt() != record)
            fail(L"设备归属已变化，拒绝移除", ERROR_INVALID_DATA);
        uninstallNode();
        return restart;
    }
    void stage() { staged = Payload{}.stage(); }
    Receipt create() {
        emptySet();
        if (!SetupDiCreateDeviceInfoW(devices.h, deviceName, &displayClass, L"Luma Direct 虚拟显示器", parent,
                                      DICD_GENERATE_ID, &device))
            fail(L"无法创建新的专用显示设备");
        constexpr wchar_t ids[] = L"Root\\MttVDD\0";
        if (!SetupDiSetDeviceRegistryPropertyW(devices.h, &device, SPDRP_HARDWAREID,
                                               reinterpret_cast<const BYTE*>(ids), sizeof(ids)))
            fail(L"无法设置专用设备的硬件标识");
        return {instance(devices.h, device), randomToken()};
    }
    void registerNode() {
        if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devices.h, &device))
            fail(L"Windows 未能注册新的专用设备");
        registered = true;
    }
    void mark(const Receipt& record) {
        if (!exactDevice(record))
            fail(L"专用设备标识不一致", ERROR_INVALID_DATA);
        if (!SetupDiSetDevicePropertyW(devices.h, &device, &ownerKey, DEVPROP_TYPE_BINARY,
                                       record.token.data(), DWORD(record.token.size()), 0))
            fail(L"无法为专用设备保存归属标记");
        marked = true;
    }
    bool bind() {
        // Ask Windows to rank all compatible staged packages. If another
        // driver wins, leave it alone and roll back this new node.
        if (!SetupDiBuildDriverInfoList(devices.h, &device, SPDIT_COMPATDRIVER) ||
            !SetupDiCallClassInstaller(DIF_SELECTBESTCOMPATDRV, devices.h, &device))
            fail(L"Windows 未能选择兼容的签名驱动");
        SP_DRVINFO_DATA_W driver{};
        driver.cbSize = sizeof(driver);
        if (!SetupDiGetSelectedDriverW(devices.h, &device, &driver))
            fail(L"无法确认已选择的显示驱动");
        DWORD bytes = 0;
        SetupDiGetDriverInfoDetailW(devices.h, &device, &driver, nullptr, 0, &bytes);
        if (bytes < sizeof(SP_DRVINFO_DETAIL_DATA_W) || bytes > 65536)
            fail(L"无法确认显示驱动的文件信息", ERROR_INVALID_DATA);
        std::vector<BYTE> buffer(bytes);
        auto detail = reinterpret_cast<SP_DRVINFO_DETAIL_DATA_W*>(buffer.data());
        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDriverInfoDetailW(devices.h, &device, &driver, detail, bytes, nullptr))
            fail(L"无法确认已选驱动的安装文件");
        if (!same(storePath(detail->InfFileName), staged))
            fail(L"Windows 选择了其他驱动版本，已停止安装以免覆盖或降级", ERROR_REVISION_MISMATCH);
        BOOL reboot = FALSE;
        if (!DiInstallDevice(parent, devices.h, &device, &driver, 0, &reboot))
            fail(L"Windows 未能绑定专用显示驱动");
        noteRestart(reboot);
        wchar_t inf[MAX_PATH]{};
        DEVPROPTYPE type = 0;
        DWORD length = 0;
        if (!SetupDiGetDevicePropertyW(devices.h, &device, &infKey, &type, reinterpret_cast<BYTE*>(inf),
                                       sizeof(inf), &length, 0) ||
            type != DEVPROP_TYPE_STRING || length < 2 * sizeof(wchar_t) || length > sizeof(inf) ||
            length % sizeof(wchar_t) || inf[length / sizeof(wchar_t) - 1] != 0 ||
            !same(storePath(inf), staged))
            fail(L"设备尚未绑定到已验证的驱动包", ERROR_INVALID_DATA);
        return restart;
    }
    bool rollback(const Receipt& record) noexcept {
        try {
            if (!registered || !(marked ? matches(record) : exactDevice(record)))
                return false;
            uninstallNode();
            return true;
        } catch (...) {
            return false;
        }
    }
    bool restartRequired() const { return restart; }
    bool park(const std::wstring& id) const { return vdd::parkNewAdapter(id); }
};
} // namespace luma::setup
