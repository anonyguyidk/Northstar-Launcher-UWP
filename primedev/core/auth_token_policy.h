#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace northstar::uwp {

// Deliberately independent of any live Xbox or EA service semantics. A caller
// supplies the time and the credential material; this policy only classifies
// the material it is given.
enum class AuthState
{
    Missing,
    Invalid,
    Expired,
    NotYetValid,
    Valid,
    OfflineFallback,
    LanOnlyFallback
};

struct Credential
{
    std::string remid;
    std::string sid;
    std::string bearer_token;
    std::optional<std::int64_t> expires_at_unix;
    std::optional<std::int64_t> not_before_unix;
};

struct AuthClassification
{
    AuthState state{AuthState::Missing};
    std::string reason;
};

inline constexpr std::size_t kMaxRemidLength = 1024;
inline constexpr std::size_t kMaxSidLength = 1024;
inline constexpr std::size_t kMaxBearerTokenLength = 4096;

inline bool is_authenticated(AuthState state)
{
    return state == AuthState::Valid;
}

inline bool is_fallback(AuthState state)
{
    return state == AuthState::OfflineFallback || state == AuthState::LanOnlyFallback;
}

inline bool credential_is_blank(const Credential& credential)
{
    return credential.remid.empty() && credential.sid.empty() && credential.bearer_token.empty();
}

inline bool contains_unsafe_character(std::string_view value)
{
    for (const unsigned char ch : value)
    {
        if (ch <= 0x20U || ch >= 0x7fU)
        {
            return true;
        }
    }
    return false;
}

// The credential fields are intentionally not parsed as free-form display
// strings. Whitespace and control characters are rejected so a malformed
// configuration cannot be mistaken for a usable credential.
inline AuthClassification classify_credential(const Credential& credential, std::int64_t now_unix)
{
    if (credential_is_blank(credential))
    {
        return {AuthState::Missing, "credentials missing"};
    }

    if (credential.remid.empty() || credential.sid.empty() || credential.bearer_token.empty())
    {
        return {AuthState::Invalid, "credentials incomplete"};
    }

    if (credential.remid.size() > kMaxRemidLength || credential.sid.size() > kMaxSidLength ||
        credential.bearer_token.size() > kMaxBearerTokenLength)
    {
        return {AuthState::Invalid, "credentials malformed"};
    }

    if (contains_unsafe_character(credential.remid) || contains_unsafe_character(credential.sid) ||
        contains_unsafe_character(credential.bearer_token))
    {
        return {AuthState::Invalid, "credentials malformed"};
    }

    if (credential.expires_at_unix.has_value() && now_unix >= *credential.expires_at_unix)
    {
        return {AuthState::Expired, "credentials expired"};
    }

    if (credential.not_before_unix.has_value() && now_unix < *credential.not_before_unix)
    {
        return {AuthState::NotYetValid, "credentials not yet valid"};
    }

    return {AuthState::Valid, "credentials valid"};
}

// Secret redaction is deliberately lossy. It never returns a prefix, suffix,
// or length that could help reconstruct a credential.
inline std::string redact_secret(std::string_view secret)
{
    return secret.empty() ? std::string{"[missing]"} : std::string{"[redacted]"};
}

inline std::string redact_authorization_header(std::string_view header_value)
{
    return header_value.empty() ? std::string{"[missing]"} : std::string{"[redacted]"};
}

inline std::string redact_credential(const Credential& credential)
{
    std::string result = "remid=";
    result += redact_secret(credential.remid);
    result += ", sid=";
    result += redact_secret(credential.sid);
    result += ", bearer=";
    result += redact_secret(credential.bearer_token);
    return result;
}

} // namespace northstar::uwp
