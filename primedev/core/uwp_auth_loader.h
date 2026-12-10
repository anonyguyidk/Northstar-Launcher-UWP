#pragma once

#include "core/auth_token_policy.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace northstar::uwp {

enum class FallbackPolicy
{
    Offline,
    LanOnly
};

struct AuthConfig
{
    std::string endpoint;
    FallbackPolicy fallback_policy{FallbackPolicy::Offline};
    Credential credential;
    std::string exchange_response;
    std::size_t max_input_bytes{64U * 1024U};
};

struct AuthConfigParseResult
{
    bool ok{false};
    AuthConfig config;
    std::string error;
};

struct ExchangeRequest
{
    std::string endpoint;
    Credential credential;
};

struct ExchangeResult
{
    bool success{false};
    std::optional<Credential> credential;
    std::string response_json;
    std::string error;
};

using ExchangeTransport = std::function<std::optional<ExchangeResult>(const ExchangeRequest&)>;

struct AuthLoadResult
{
    AuthState state{AuthState::OfflineFallback};
    bool authenticated{false};
    std::string reason;
    // Present only after a validated exchange. Never include this in logs.
    std::optional<Credential> credential;
};

struct LocalStateLoadResult
{
    bool ok{false};
    AuthConfig config;
    std::string error;
};

// Parses a bounded JSON object. Credential aliases are accepted for common
// response shapes, but parsing never logs or returns the secret values.
AuthConfigParseResult parse_auth_config(std::string_view config_text,
                                        std::size_t max_input_bytes = 64U * 1024U);
AuthConfigParseResult parse_auth_config_fields(std::string_view endpoint, std::string_view remid,
                                               std::string_view sid, std::string_view bearer_token,
                                               std::string_view fallback, std::string_view expires_at = {},
                                               std::string_view not_before = {});

// Extracts and validates credential fields from a bounded JSON object.
std::optional<Credential> parse_credential_json(std::string_view json, std::string* error = nullptr);

// Applies the explicit credential policy, then performs exactly one injected
// exchange if and when one is available. There is deliberately no default
// transport and no implicit network behavior.
AuthLoadResult load_auth(const AuthConfig& config, std::int64_t now_unix,
                         const ExchangeTransport* transport = nullptr);

// ApplicationData::Current().LocalFolder() seam. The real on-disk format and
// UWP behavior require verification on a packaged Windows target.
LocalStateLoadResult load_local_state_config(
    const std::string& relative_file_name = "northstar-auth.json");

// Exposed for the platform-independent loader and for host tests.
std::string sanitize_endpoint(std::string_view endpoint, std::string* error = nullptr);
FallbackPolicy parse_fallback_policy(std::string_view value);

} // namespace northstar::uwp
