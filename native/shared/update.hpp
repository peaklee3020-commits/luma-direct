#pragma once
#include "common.hpp"
#include <array>
#include <thread>

namespace luma::updates {
// This repository is the only update channel. Never execute URLs or commands from release metadata.
constexpr char latest[] = "https://api.github.com/repos/peaklee3020-commits/luma-direct/releases/latest";
constexpr char releases[] = "https://github.com/peaklee3020-commits/luma-direct/releases";
constexpr unsigned interval = 24 * 60 * 60;
inline bool allowedHost(const std::string& name) {
    return name == "api.github.com" || name == "github.com" ||
           name == "release-assets.githubusercontent.com" || name == "objects.githubusercontent.com" ||
           name == "github-releases.githubusercontent.com";
}
inline bool due(uint64_t now, uint64_t last, bool enabled) {
    return enabled && (!last || now < last || now - last >= interval);
}

enum class Phase { Idle, Checking, Current, Available, Downloading, Preparing, Ready, Failed };
enum class Failure { None, Network, Metadata, Unsigned, Integrity, Location, Identity, Install };
inline const char* explain(Failure f) {
    switch (f) {
    case Failure::Network:
        return "暂时无法从 GitHub 获取完整数据，请检查网络或稍后重试。";
    case Failure::Metadata:
        return "GitHub 返回的版本信息异常，本次未安装。";
    case Failure::Unsigned:
        return "新版缺少已签名的更新文件，请稍后重试或前往发布页查看。";
    case Failure::Integrity:
        return "签名或安装包校验失败，已停止升级。请稍后重试。";
    case Failure::Location:
        return "当前安装位置无法原位更新。请确认磁盘空间和目录写入权限，或从发布页手动安装。";
    case Failure::Identity:
        return "新版的应用签名与当前版本不一致。请核对发布说明，确认来源后手动安装。";
    default:
        return "无法完成升级，请稍后重试或从发布页手动安装。";
    }
}
using Hash = std::array<uint8_t, 32>;
using Cancel = std::atomic<bool>;
struct Prepared {
    virtual ~Prepared() = default;
};
struct Staged {
    std::shared_ptr<Prepared> prepared;
    Failure failure = Failure::None;
};
struct Snapshot {
    Phase phase = Phase::Idle;
    Failure failure = Failure::None;
    LDUpdateInfo info{};
    uint64_t received = 0;
    std::shared_ptr<Prepared> prepared;
    bool working() const {
        return phase == Phase::Checking || phase == Phase::Downloading || phase == Phase::Preparing;
    }
    unsigned percent() const {
        return unsigned(info.size ? std::min<uint64_t>(received * 100 / info.size, 100) : 0);
    }
    bool available() const { return phase == Phase::Available || phase == Phase::Ready; }
};

class Sink {
    const Cancel& stopped;
    std::atomic<uint64_t>* progress;
    bool valid = true;

  public:
    const size_t limit;
    Bytes bytes;
    Sink(const Cancel& stop, size_t cap, std::atomic<uint64_t>* counter = nullptr)
        : stopped(stop), progress(counter), limit(cap) {}
    bool cancelled() const { return stopped.load(); }
    bool ok() const { return valid && !cancelled(); }
    bool write(const void* data, size_t n) {
        if (!ok() || n > limit - bytes.size() || (!data && n))
            return valid = false;
        if (n) {
            const auto* p = static_cast<const uint8_t*>(data);
            bytes.insert(bytes.end(), p, p + n);
            if (progress)
                progress->store(bytes.size());
        }
        return true;
    }
};
using Fetch = std::function<bool(const std::string&, Sink&)>;
using Stage = std::function<Staged(const LDUpdateInfo&, const Bytes&, const Hash&, const Cancel&)>;

// The worker owns its own state until it stops. Fetch and Stage never retain a window or run UI.
// The UI thread alone can commit a staged install, after reserving an idle host.
class Client {
    struct State {
        mutable std::mutex mutex;
        Snapshot view{};
        Cancel stop{false};
        std::atomic<uint64_t> received{};
        unsigned platform;
        Fetch fetch;
        Stage stage;
        State(unsigned p, Fetch f, Stage s) : platform(p), fetch(std::move(f)), stage(std::move(s)) {}

        void set(Phase phase, Failure failure = Failure::None, std::shared_ptr<Prepared> result = {}) {
            std::lock_guard lock(mutex);
            if (stop) {
                view = {};
                return;
            }
            view.phase = phase;
            view.failure = failure;
            view.prepared = std::move(result);
        }
        void fail(Failure f) { set(Phase::Failed, f); }

        void check() {
            Sink meta(stop, 512 * 1024);
            if (!fetch(latest, meta) || !meta.ok())
                return fail(Failure::Network);
            LDUpdateInfo info{};
            int found = ld_update_latest(meta.bytes.data(), meta.bytes.size(), platform, &info);
            if (found < 0)
                return fail(found == -2 ? Failure::Unsigned : Failure::Metadata);
            std::lock_guard lock(mutex);
            if (stop) {
                view = {};
                return;
            }
            view.info = info;
            view.phase = found ? Phase::Available : Phase::Current;
        }

        void download(const LDUpdateInfo& info) {
            const auto base = std::string(releases) + "/download/v" + info.version + "/";
            const auto manifest = base + "SHA256SUMS-" + info.version + ".txt";
            Sink sums(stop, 16384), sig(stop, 64);
            if (!fetch(manifest, sums) || !sums.ok() || !fetch(manifest + ".sig", sig) || !sig.ok())
                return fail(Failure::Network);
            Hash digest{};
            if (!ld_update_manifest(&info, platform, sums.bytes.data(), sums.bytes.size(), sig.bytes.data(),
                                    sig.bytes.size(), digest.data()))
                return fail(Failure::Integrity);
            Sink package(stop, size_t(info.size), &received);
            package.bytes.reserve(size_t(info.size));
            if (!fetch(base + info.asset, package) || !package.ok())
                return fail(Failure::Network);
            if (package.bytes.size() != info.size ||
                !ld_update_digest(package.bytes.data(), package.bytes.size(), digest.data()))
                return fail(Failure::Integrity);
            {
                std::lock_guard lock(mutex);
                if (stop) {
                    view = {};
                    return;
                }
                view.phase = Phase::Preparing;
            }
            Staged staged = stage(info, package.bytes, digest, stop);
            if (!staged.prepared)
                return fail(staged.failure == Failure::None ? Failure::Install : staged.failure);
            set(Phase::Ready, Failure::None, std::move(staged.prepared));
        }
    };
    std::shared_ptr<State> state;

    bool start(bool install) {
        LDUpdateInfo info{};
        {
            std::lock_guard lock(state->mutex);
            auto& s = state->view;
            if (s.working() || s.phase == Phase::Ready || (install && s.phase != Phase::Available))
                return false;
            if (install)
                info = s.info;
            state->stop = false;
            state->received = 0;
            s = {};
            s.info = info;
            s.phase = install ? Phase::Downloading : Phase::Checking;
        }
        try {
            std::thread([worker = state, install, info] {
                try {
                    if (install)
                        worker->download(info);
                    else
                        worker->check();
                } catch (...) {
                    worker->fail(install ? Failure::Install : Failure::Network);
                }
            }).detach();
        } catch (...) {
            state->fail(Failure::Install);
        }
        return true;
    }

  public:
    Client(unsigned platform, Fetch fetch, Stage stage)
        : state(std::make_shared<State>(platform, std::move(fetch), std::move(stage))) {}
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    ~Client() { cancel(); }
    bool check() { return start(false); }
    bool download() { return start(true); }
    void cancel() {
        std::lock_guard lock(state->mutex);
        state->stop = true;
        if (!state->view.working())
            state->view = {};
    }
    Snapshot read() const {
        std::lock_guard lock(state->mutex);
        auto result = state->view;
        result.received = state->received.load();
        return result;
    }
};
} // namespace luma::updates
