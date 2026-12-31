#pragma once
#include "common.hpp"
#include <array>
#include <cstdio>
namespace luma {
struct DeleteVault {
    void operator()(LDVault* v) const { ld_vault_free(v); }
};
using Vault = std::unique_ptr<LDVault, DeleteVault>;
inline Vault copyVault(const Vault& vault) {
    return Vault(ld_vault_clone(vault.get()));
}
inline bool enabled(const Vault& vault) {
    return vault && (ld_vault_flags(vault.get()) & 1);
}
inline std::string deviceLabel(const Vault& vault, unsigned index) {
    uint8_t label[280]{};
    auto n = ld_vault_label(vault.get(), index, label, sizeof(label));
    return std::string(reinterpret_cast<char*>(label), n);
}
inline std::vector<std::string> trustedPeers(const Vault& vault) {
    std::vector<std::string> peers;
    if (!vault)
        return peers;
    uint8_t ip[128]{};
    for (unsigned i = 0; i < 16; ++i) {
        auto n = ld_vault_peer(vault.get(), i, ip, sizeof(ip));
        if (!n)
            break;
        peers.emplace_back(reinterpret_cast<char*>(ip), n);
    }
    return peers;
}
// The OS key store is only accessed on the UI thread. Never replace a
// working configuration until the new value has actually been persisted.
Vault readVault();
bool storeVault(const LDVault*);
// Main-thread generation. Two quick enrollments can reuse an earlier
// unique_ptr address, so a pointer alone cannot identify a saved snapshot.
inline uint64_t savedVaultVersion = 0;
inline bool commit(Vault& active, Vault&& candidate) {
    if (!candidate || !storeVault(candidate.get()))
        return false;
    active = std::move(candidate);
    ++savedVaultVersion;
    return true;
}
inline bool enroll(Vault& active, const Connection& link) {
    if (!active)
        return false;
    Vault next = copyVault(active);
    return ld_vault_enroll(link->s, next.get()) && commit(active, std::move(next));
}
struct SecretBuffer {
    uint8_t data[8192]{};
    ~SecretBuffer() {
        volatile uint8_t* p = data;
        for (size_t n = 0; n < sizeof(data); n++)
            p[n] = 0;
    }
};
inline const char* copyStatus(const Connection& c, bool hosting = true, bool showFiles = true) {
#ifdef _WIN32
    if (const char* hint = c->clipboardHint.load())
        return hint;
#endif
    const auto info = showFiles ? ld_file_info(c->s) : LDFileInfo{};
    switch (info.state) {
    case LD_FILES_PREPARING:
        return "整理文件中";
    case LD_FILES_OFFERED:
        return hosting ? "等待对方领取" : "F5 发文件";
    case LD_FILES_AVAILABLE:
        return "F5 收文件";
    case LD_FILES_SAVED:
        return "已保存到本机收件目录";
    case LD_FILES_SENT:
        return "文件已同步";
    case LD_FILES_RECEIVED:
        return "文件可粘贴";
    case LD_FILES_CUT_READY:
        return "等待粘贴移动";
    case LD_FILES_MOVED:
        return "已移动并备份";
    case LD_FILES_KEPT:
        return "原件已保留";
    case LD_FILES_FAILED:
        return "传输失败，请重新复制";
    case LD_FILES_SENDING:
    case LD_FILES_RECEIVING: {
        thread_local char label[48];
        unsigned pct = info.total_bytes ? unsigned(info.done_bytes * 100 / info.total_bytes) : 0;
        std::snprintf(label, sizeof label, "%s %u%%", info.state == LD_FILES_SENDING ? "发送" : "接收", pct);
        return label;
    }
    default:
        break;
    }
    switch (ld_copy_status(c->s)) {
    case LD_COPY_SENDING:
        return "剪贴板同步中";
    case LD_COPY_WRITTEN:
        return "已写入对方剪贴板";
    case LD_COPY_UNCONFIRMED:
        return "剪贴板写入未确认";
    default:
        return showFiles && ld_file_enabled(c->s) ? "剪贴板与文件" : "剪贴板";
    }
}
struct ClipItem : LDCopy {
    ClipItem() : LDCopy{} {}
    ClipItem(const ClipItem&) = delete;
    void discard() {
        ld_copy_free(this);
        kind = 0;
    }
    ~ClipItem() { discard(); }
};
} // namespace luma
