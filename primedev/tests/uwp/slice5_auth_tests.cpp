#include "core/auth_token_policy.h"
#include "core/uwp_auth_loader.h"

#include <cstddef>
#include <functional>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

using northstar::uwp::AuthConfig;
using northstar::uwp::AuthConfigParseResult;
using northstar::uwp::AuthLoadResult;
using northstar::uwp::AuthState;
using northstar::uwp::Credential;
using northstar::uwp::ExchangeRequest;
using northstar::uwp::ExchangeResult;
using northstar::uwp::ExchangeTransport;
using northstar::uwp::FallbackPolicy;

int failures = 0;

void check(bool condition, const char* label, int line)
{
    if (!condition)
    {
        std::cerr << "FAIL line " << line << ": " << label << '\n';
        ++failures;
    }
}

bool contains(std::string_view haystack, std::string_view needle)
{
    return haystack.find(needle) != std::string_view::npos;
}

void check_state(AuthState actual, AuthState expected, const char* label, int line)
{
    if (actual != expected)
    {
        std::cerr << "FAIL line " << line << ": " << label << '\n';
        ++failures;
    }
}

std::string valid_config_json()
{
    return R"({"endpoint":"https://example.invalid/auth","fallback":"offline","credentials":{"remid":"FAKE_REMID_5A","sid":"FAKE_SID_5A","bearer_token":"FAKE_BEARER_SECRET_5A_0123456789","expires_at":"2000000000"}})";
}

void test_json_extraction()
{
    const AuthConfigParseResult parsed = northstar::uwp::parse_auth_config(valid_config_json());
    check(parsed.ok, "valid config parses", __LINE__);
    check(parsed.config.credential.remid == "FAKE_REMID_5A", "remid extracted", __LINE__);
    check(parsed.config.credential.sid == "FAKE_SID_5A", "sid extracted", __LINE__);
    check(parsed.config.credential.bearer_token == "FAKE_BEARER_SECRET_5A_0123456789",
          "bearer extracted", __LINE__);
    check(parsed.config.credential.expires_at_unix.has_value(), "expiry extracted", __LINE__);
}

void test_explicit_fields()
{
    const AuthConfigParseResult parsed = northstar::uwp::parse_auth_config_fields(
        "https://example.invalid/exchange", "FAKE_REMID", "FAKE_SID", "FAKE_BEARER", "lan_only",
        "2000000000", "1000");
    check(parsed.ok, "explicit fields parse", __LINE__);
    check(parsed.config.fallback_policy == FallbackPolicy::LanOnly, "LAN policy parsed", __LINE__);
    check(parsed.config.credential.not_before_unix.has_value(), "not-before parsed", __LINE__);
}

void test_malformed_and_oversize()
{
    const AuthConfigParseResult malformed = northstar::uwp::parse_auth_config("{\"remid\":");
    check(!malformed.ok, "malformed config rejected", __LINE__);

    const AuthConfigParseResult whitespace = northstar::uwp::parse_auth_config_fields(
        "https://example.invalid", " FAKE_REMID ", "FAKE_SID", "FAKE_BEARER", "offline");
    check(whitespace.ok, "explicit fields remain parseable", __LINE__);
    check_state(northstar::uwp::classify_credential(whitespace.config.credential, 1000).state,
                AuthState::Invalid, "whitespace credential invalid", __LINE__);

    std::string oversized(300U * 1024U, 'x');
    const AuthConfigParseResult too_large = northstar::uwp::parse_auth_config(oversized);
    check(!too_large.ok, "oversize config rejected", __LINE__);

    const AuthConfigParseResult bad_endpoint = northstar::uwp::parse_auth_config_fields(
        "not-an-endpoint", "FAKE_REMID", "FAKE_SID", "FAKE_BEARER", "offline");
    check(!bad_endpoint.ok, "malformed endpoint rejected", __LINE__);
}

void test_time_policy()
{
    Credential credential;
    credential.remid = "FAKE_REMID";
    credential.sid = "FAKE_SID";
    credential.bearer_token = "FAKE_BEARER";
    credential.expires_at_unix = 2000;
    credential.not_before_unix = 1000;

    check_state(northstar::uwp::classify_credential(credential, 999).state, AuthState::NotYetValid,
                "not-before enforced", __LINE__);
    check_state(northstar::uwp::classify_credential(credential, 1000).state, AuthState::Valid,
                "inclusive start valid", __LINE__);
    check_state(northstar::uwp::classify_credential(credential, 1999).state, AuthState::Valid,
                "pre-expiry valid", __LINE__);
    check_state(northstar::uwp::classify_credential(credential, 2000).state, AuthState::Expired,
                "expiry enforced", __LINE__);

    Credential missing;
    check_state(northstar::uwp::classify_credential(missing, 1000).state, AuthState::Missing,
                "missing classified", __LINE__);

    Credential malformed;
    malformed.remid = "FAKE_REMID";
    malformed.sid = "FAKE_SID";
    malformed.bearer_token = "FAKE BEARER";
    check_state(northstar::uwp::classify_credential(malformed, 1000).state, AuthState::Invalid,
                "malformed classified", __LINE__);
}

void test_redaction()
{
    const std::string fake_secret = "FAKE_BEARER_SECRET_5A_0123456789";
    Credential credential;
    credential.remid = "FAKE_REMID_5A";
    credential.sid = "FAKE_SID_5A";
    credential.bearer_token = fake_secret;

    const std::string log_line = "auth " + northstar::uwp::redact_credential(credential) +
                                 " header=" +
                                 northstar::uwp::redact_authorization_header("Bearer " + fake_secret);
    check(!contains(log_line, fake_secret), "complete secret absent from redacted log", __LINE__);
    check(!contains(log_line, fake_secret.substr(0, 8)), "secret prefix absent", __LINE__);
    check(!contains(log_line, fake_secret.substr(fake_secret.size() - 8U)), "secret suffix absent",
          __LINE__);
    check(log_line.find("[redacted]") != std::string::npos, "redacted label present", __LINE__);
    check(northstar::uwp::redact_secret("") == "[missing]", "missing label stable", __LINE__);

    const AuthConfigParseResult parsed = northstar::uwp::parse_auth_config(valid_config_json());
    const AuthLoadResult loaded = northstar::uwp::load_auth(parsed.config, 1000, nullptr);
    check(!contains(loaded.reason, fake_secret), "complete secret absent from result", __LINE__);
}

void test_fallbacks()
{
    AuthConfig offline;
    offline.fallback_policy = FallbackPolicy::Offline;
    const AuthLoadResult offline_result = northstar::uwp::load_auth(offline, 1000, nullptr);
    check_state(offline_result.state, AuthState::OfflineFallback, "offline fallback selected", __LINE__);
    check(!offline_result.authenticated, "offline fallback not authenticated", __LINE__);

    AuthConfig lan = offline;
    lan.fallback_policy = FallbackPolicy::LanOnly;
    const AuthLoadResult lan_result = northstar::uwp::load_auth(lan, 1000, nullptr);
    check_state(lan_result.state, AuthState::LanOnlyFallback, "LAN fallback selected", __LINE__);
    check(!lan_result.authenticated, "LAN fallback not authenticated", __LINE__);

    const AuthConfigParseResult parsed = northstar::uwp::parse_auth_config(valid_config_json());
    const AuthLoadResult no_transport = northstar::uwp::load_auth(parsed.config, 1000, nullptr);
    check_state(no_transport.state, AuthState::OfflineFallback, "no transport falls back", __LINE__);
    check(!no_transport.authenticated, "no transport never claims authenticated", __LINE__);
}

void test_exchange_seam()
{
    const AuthConfigParseResult parsed = northstar::uwp::parse_auth_config(valid_config_json());
    int calls = 0;

    ExchangeTransport successful = [&](const ExchangeRequest& request) -> std::optional<ExchangeResult> {
        ++calls;
        check(request.endpoint == "https://example.invalid/auth", "fake transport receives endpoint",
              __LINE__);
        check(request.credential.bearer_token == "FAKE_BEARER_SECRET_5A_0123456789",
              "fake transport receives candidate credential", __LINE__);
        ExchangeResult result;
        result.success = true;
        result.response_json =
            R"({"remid":"FAKE_RETURN_REMID","sid":"FAKE_RETURN_SID","bearer_token":"FAKE_RETURN_BEARER","expires_at":"2000000000"})";
        return result;
    };
    const AuthLoadResult success = northstar::uwp::load_auth(parsed.config, 1000, &successful);
    check_state(success.state, AuthState::Valid, "fake exchange success authenticates", __LINE__);
    check(success.authenticated, "fake exchange authenticated flag", __LINE__);
    check(success.credential.has_value(), "validated exchange credential returned", __LINE__);
    check(success.credential &&
              success.credential->bearer_token == "FAKE_RETURN_BEARER",
          "returned bearer belongs to exchange result", __LINE__);
    check(calls == 1, "fake transport called once", __LINE__);

    calls = 0;
    ExchangeTransport failed = [&](const ExchangeRequest&) -> std::optional<ExchangeResult> {
        ++calls;
        ExchangeResult result;
        result.success = false;
        result.error = "synthetic failure";
        return result;
    };
    const AuthLoadResult failure = northstar::uwp::load_auth(parsed.config, 1000, &failed);
    check_state(failure.state, AuthState::OfflineFallback, "fake exchange failure falls back", __LINE__);
    check(!failure.authenticated, "failed exchange never authenticates", __LINE__);
    check(calls == 1, "failed fake transport called once", __LINE__);

    calls = 0;
    ExchangeTransport empty = [&](const ExchangeRequest&) -> std::optional<ExchangeResult> {
        ++calls;
        return std::nullopt;
    };
    const AuthLoadResult no_result = northstar::uwp::load_auth(parsed.config, 1000, &empty);
    check_state(no_result.state, AuthState::OfflineFallback, "empty exchange result falls back", __LINE__);
    check(calls == 1, "empty fake transport called once", __LINE__);

    calls = 0;
    ExchangeTransport throwing = [&](const ExchangeRequest&) -> std::optional<ExchangeResult> {
        ++calls;
        throw std::runtime_error("synthetic transport error");
    };
    const AuthLoadResult thrown = northstar::uwp::load_auth(parsed.config, 1000, &throwing);
    check_state(thrown.state, AuthState::OfflineFallback, "throwing transport falls back", __LINE__);
    check(calls == 1, "throwing fake transport called once", __LINE__);

    AuthConfig invalid_endpoint = parsed.config;
    invalid_endpoint.endpoint = "not-an-endpoint";
    calls = 0;
    const AuthLoadResult rejected = northstar::uwp::load_auth(invalid_endpoint, 1000, &empty);
    check_state(rejected.state, AuthState::OfflineFallback, "invalid direct endpoint falls back", __LINE__);
    check(calls == 0, "invalid direct endpoint never reaches transport", __LINE__);

    AuthConfig explicit_response = parsed.config;
    explicit_response.exchange_response =
        R"({"remid":"FAKE_EXPLICIT_REMID","sid":"FAKE_EXPLICIT_SID","bearer_token":"FAKE_EXPLICIT_BEARER","expires_at":"2000000000"})";
    const AuthLoadResult provided = northstar::uwp::load_auth(explicit_response, 1000, nullptr);
    check_state(provided.state, AuthState::Valid, "explicit response authenticates", __LINE__);
    check(provided.authenticated, "explicit response authenticated flag", __LINE__);
}

void test_local_state_non_uwp()
{
#if !defined(NORTHSTAR_UWP_STORAGE_APPCONTAINER)
    const auto loaded = northstar::uwp::load_local_state_config();
    check(!loaded.ok, "non-UWP local state is unavailable", __LINE__);
    check(!loaded.error.empty(), "non-UWP local state reports generic error", __LINE__);
#endif
}

} // namespace

int main()
{
    test_json_extraction();
    test_explicit_fields();
    test_malformed_and_oversize();
    test_time_policy();
    test_redaction();
    test_fallbacks();
    test_exchange_seam();
    test_local_state_non_uwp();

    if (failures != 0)
    {
        std::cerr << "Slice 5A auth tests failed: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "Slice 5A auth tests passed: all checks succeeded\n";
    return 0;
}
