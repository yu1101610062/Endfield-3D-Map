#pragma once

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>

namespace probe {
inline constexpr DWORD channel_size = 65536;
struct ChannelHeader {
    volatile LONG sequence;
    volatile DWORD length;
};
static_assert(sizeof(ChannelHeader) == 8 && sizeof(LONG) == 4);

inline std::wstring channel_name(DWORD pid) {
    return L"Local\\EndfieldQuarryPositionV1-" + std::to_wstring(pid);
}

class PositionChannel {
public:
    PositionChannel() = default;
    PositionChannel(const PositionChannel&) = delete;
    PositionChannel& operator=(const PositionChannel&) = delete;

    ~PositionChannel() {
        if (header_) UnmapViewOfFile(header_);
        if (mapping_) CloseHandle(mapping_);
    }

    bool create() {
        std::lock_guard lock(mutex_);
        if (header_) return true;

        // Name visibility and access are limited to this logon session and user.
        // Grant readers access even when the producer has an elevated token.
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
        alignas(TOKEN_USER) BYTE user_info[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
        DWORD used = 0;
        const BOOL got_user = GetTokenInformation(token, TokenUser, user_info, sizeof(user_info), &used);
        CloseHandle(token);
        if (!got_user) return false;
        alignas(ACL) BYTE acl_storage[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]{};
        auto* acl = reinterpret_cast<ACL*>(acl_storage);
        SECURITY_DESCRIPTOR descriptor{};
        if (!InitializeAcl(acl, sizeof(acl_storage), ACL_REVISION) ||
            !AddAccessAllowedAce(acl, ACL_REVISION, FILE_MAP_READ, reinterpret_cast<TOKEN_USER*>(user_info)->User.Sid) ||
            !InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE)) return false;
        SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
        const auto name = channel_name(GetCurrentProcessId());
        HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0,
                                            channel_size, name.c_str());
        if (!mapping) return false;
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(mapping);
            return false;
        }
        auto* header = static_cast<ChannelHeader*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, channel_size));
        if (!header) {
            CloseHandle(mapping);
            return false;
        }
        mapping_ = mapping;
        header_ = header; // A new pagefile-backed section starts zero-filled.
        return true;
    }

    bool publish(std::string_view json) {
        if (json.empty() || json.size() > channel_size - sizeof(ChannelHeader)) return false;
        std::lock_guard lock(mutex_);
        if (!header_) return false;
        // InterlockedExchange provides a full Windows memory barrier on either side of the copy.
        InterlockedExchange(&header_->sequence, static_cast<LONG>(last_sequence_ + 1));
        std::memcpy(header_ + 1, json.data(), json.size());
        header_->length = static_cast<DWORD>(json.size());
        last_sequence_ += 2;
        if (!last_sequence_) last_sequence_ = 2; // Reserve zero for an unpublished section.
        InterlockedExchange(&header_->sequence, static_cast<LONG>(last_sequence_));
        return true;
    }

private:
    std::mutex mutex_;
    HANDLE mapping_ = nullptr;
    ChannelHeader* header_ = nullptr;
    std::uint32_t last_sequence_ = 0;
};
} // namespace probe
