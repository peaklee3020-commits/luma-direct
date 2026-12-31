#pragma once
#include "gpu.hpp"
#include <new>

namespace luma {
// Media Foundation may hold a sample while another frame is displayed, or
// a consumer may retain only its IMFMediaBuffer. Recycle the storage only on
// the buffer's final Release. Each decoder keeps at most one free allocation.
struct DecodeSpare {
    std::mutex mutex;
    ComPtr<IMFMediaBuffer> free;
};

class DecodeLease final : public IMFMediaBuffer {
    std::atomic<ULONG> refs{1};
    std::shared_ptr<DecodeSpare> slot;
    ComPtr<IMFMediaBuffer> backing;
    explicit DecodeLease(std::shared_ptr<DecodeSpare> s) : slot(std::move(s)) {}
    ~DecodeLease() {
        std::lock_guard lock(slot->mutex);
        if (!slot->free)
            slot->free.Swap(backing);
    }

  public:
    static Sample acquire(const std::shared_ptr<DecodeSpare>& slot, DWORD bytes) {
        ComPtr<DecodeLease> lease;
        lease.Attach(new (std::nothrow) DecodeLease(slot));
        if (!lease)
            return {};
        {
            std::lock_guard lock(slot->mutex);
            // Some WRL-compatible implementations copy on move assignment.
            // Swap guarantees sole ownership until the final consumer leaves.
            lease->backing.Swap(slot->free);
        }
        auto& storage = lease->backing;
        if (!storage && FAILED(MFCreateMemoryBuffer(bytes, &storage)))
            return {};
        if (FAILED(storage->SetCurrentLength(0)))
            return {};
        return sampleWithBuffer(lease.Get());
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id != IID_IUnknown && id != __uuidof(IMFMediaBuffer))
            return E_NOINTERFACE;
        *out = static_cast<IMFMediaBuffer*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG remaining = --refs;
        if (!remaining)
            delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE Lock(BYTE** data, DWORD* capacity, DWORD* length) override {
        return backing->Lock(data, capacity, length);
    }
    HRESULT STDMETHODCALLTYPE Unlock() override { return backing->Unlock(); }
    HRESULT STDMETHODCALLTYPE GetCurrentLength(DWORD* n) override { return backing->GetCurrentLength(n); }
    HRESULT STDMETHODCALLTYPE SetCurrentLength(DWORD n) override { return backing->SetCurrentLength(n); }
    HRESULT STDMETHODCALLTYPE GetMaxLength(DWORD* n) override { return backing->GetMaxLength(n); }
};
} // namespace luma
