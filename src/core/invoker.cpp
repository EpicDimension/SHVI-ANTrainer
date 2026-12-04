#include "invoker.h"

#include "log.h"

#include <windows.h>

namespace shvi {
namespace {

// No C++ objects in here: __try can't coexist with unwinding in one frame.
int CaptureFault(EXCEPTION_POINTERS* ep, NativeFault* out) {
    if (ep && ep->ExceptionRecord && out) {
        const auto* er = ep->ExceptionRecord;
        out->code = er->ExceptionCode;
        out->addr = reinterpret_cast<std::uintptr_t>(er->ExceptionAddress);
        if (er->NumberParameters >= 2) {
            out->rw = er->ExceptionInformation[0];
            out->accessAddr = er->ExceptionInformation[1];
        }
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

bool CallTargetSeh(const NativeTarget* t, rage::NativeCallContext* ctx, rage::VectorFixupFn fix, NativeFault* fault) {
    __try {
        if (t->handler) {
            t->handler(ctx);
            fix(ctx);
        } else {
            t->thunk(t->fn, ctx);  // writes script-layout results itself
        }
        return true;
    } __except (CaptureFault(GetExceptionInformation(), fault)) {
        return false;
    }
}

}  // namespace

NativeTarget Invoker::Lookup(std::uint64_t hash) {
    if (auto it = directCache_.find(hash); it != directCache_.end()) return it->second;
    NativeTarget h = resolver_ ? resolver_(hash) : NativeTarget{};
    directCache_.emplace(hash, h);  // negative results are cached too
    if (!h.Valid()) SHVI_LOG("invoker: native 0x%016llX is not registered in this build", hash);
    return h;
}

Invoker::CacheEntry& Invoker::LookupEntry(std::uint64_t requestedHash) {
    if (auto it = cache_.find(requestedHash); it != cache_.end()) return it->second;
    const std::uint64_t mappedHash = crossmap_ ? crossmap_->Map(requestedHash) : requestedHash;
    const bool denied = denylist_ && (denylist_->Contains(mappedHash) || denylist_->Contains(requestedHash));
    auto [it, inserted] = cache_.emplace(requestedHash, CacheEntry{NativeTarget{}, mappedHash, denied, false});
    (void)inserted;
    return it->second;
}

void Invoker::Begin(std::uint64_t hash) {
    requestedHash_ = hash;
    hash_ = hash;
    if (lastArgCount_ > 0) std::memset(args_, 0, static_cast<std::size_t>(lastArgCount_) * sizeof(args_[0]));
    lastArgCount_ = 0;
    ctx_.ret = ret_;
    ctx_.argCount = 0;
    ctx_.args = args_;
    ctx_.dataCount = 0;
    std::memset(ret_, 0, sizeof(ret_));
}

void Invoker::Push64(std::uint64_t v) {
    if (ctx_.argCount < kMaxArgs) {
        args_[ctx_.argCount++] = v;
        lastArgCount_ = ctx_.argCount;
    }
}

std::uint64_t* Invoker::CallImpl(bool gated) {
    lastFailed_ = true;
    if (gated && gate_ && !gate_()) return ret_;
    CacheEntry& entry = LookupEntry(requestedHash_);
    hash_ = entry.mappedHash;
    if (gated && entry.denied) {
        ++denied_;
        return ret_;
    }
    if (!entry.resolved) {
        entry.target = resolver_ ? resolver_(entry.mappedHash) : NativeTarget{};
        entry.resolved = true;
        if (!entry.target.Valid()) SHVI_LOG("invoker: native 0x%016llX is not registered in this build", entry.mappedHash);
    }
    if (!entry.target.Valid()) {
        ++unresolved_;
        return ret_;
    }
    NativeFault fault{};
    std::uint32_t savedDepth = beforeCall_ ? beforeCall_() : 0;
    if (!CallTargetSeh(&entry.target, &ctx_, fixup_, &fault)) {
        ++faults_;
        std::memset(ret_, 0, sizeof(ret_));
        std::uintptr_t rva = (imageBase_ && fault.addr >= imageBase_) ? (fault.addr - imageBase_) : 0;
        SHVI_LOG("invoker: native 0x%016llX faulted (code=0x%08X addr=0x%llX rva=+0x%llX rw=%llu target=0x%llX)", hash_,
                 fault.code, static_cast<unsigned long long>(fault.addr), static_cast<unsigned long long>(rva),
                 static_cast<unsigned long long>(fault.rw), static_cast<unsigned long long>(fault.accessAddr));
        if (onFault_) onFault_(hash_, fault, savedDepth);
        return ret_;
    }
    lastFailed_ = false;
    return ret_;
}

}  // namespace shvi
