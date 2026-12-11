#include "core/uwp_auth_loader.h"
#include "config/profile.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#if defined(NORTHSTAR_UWP_STORAGE_APPCONTAINER)
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.FileProperties.h>
#include <winrt/Windows.Storage.Streams.h>
#endif

namespace northstar::uwp {
namespace {

constexpr std::size_t kAbsoluteMaxInputBytes = 256U * 1024U;
constexpr std::size_t kMaxEndpointLength = 2048U;

struct JsonValue
{
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue>;
    using Variant = std::variant<std::nullptr_t, bool, std::int64_t, std::string, Array, Object>;

    Variant data{nullptr};

    JsonValue() = default;
    JsonValue(const JsonValue& other) : data(other.data) {}
    JsonValue(JsonValue&& other) noexcept : data(std::move(other.data)) {}
    JsonValue& operator=(const JsonValue& other) { data = other.data; return *this; }
    JsonValue& operator=(JsonValue&& other) noexcept { data = std::move(other.data); return *this; }
    template <typename T, typename = std::enable_if_t<!std::is_same_v<std::decay_t<T>, JsonValue>>>
    JsonValue(T&& value) : data(std::forward<T>(value))
    {
    }
    template <typename T, typename = std::enable_if_t<!std::is_same_v<std::decay_t<T>, JsonValue>>>
    JsonValue& operator=(T&& value)
    {
        data = std::forward<T>(value);
        return *this;
    }
};

class JsonParser
{
public:
    explicit JsonParser(std::string_view input) : input_(input) {}

    bool parse(JsonValue& value)
    {
        skip_space();
        if (!parse_value(value))
        {
            return false;
        }
        skip_space();
        return pos_ == input_.size();
    }

private:
    bool at_end() const { return pos_ >= input_.size(); }
    char peek() const { return input_[pos_]; }

    void skip_space()
    {
        while (!at_end() && std::isspace(static_cast<unsigned char>(input_[pos_])) != 0)
        {
            ++pos_;
        }
    }

    bool consume(char expected)
    {
        if (at_end() || input_[pos_] != expected)
        {
            return false;
        }
        ++pos_;
        return true;
    }

    bool parse_value(JsonValue& value)
    {
        if (at_end())
        {
            return false;
        }

        switch (peek())
        {
        case '{':
            return parse_object(value);
        case '[':
            return parse_array(value);
        case '"':
        {
            std::string parsed;
            if (!parse_string(parsed))
            {
                return false;
            }
            value = std::move(parsed);
            return true;
        }
        case 't':
            if (!literal("true"))
            {
                return false;
            }
            value = true;
            return true;
        case 'f':
            if (!literal("false"))
            {
                return false;
            }
            value = false;
            return true;
        case 'n':
            if (!literal("null"))
            {
                return false;
            }
            value = nullptr;
            return true;
        default:
            return parse_number(value);
        }
    }

    bool literal(std::string_view expected)
    {
        if (input_.substr(pos_, expected.size()) != expected)
        {
            return false;
        }
        pos_ += expected.size();
        return true;
    }

    bool parse_number(JsonValue& value)
    {
        const std::size_t start = pos_;
        if (!at_end() && peek() == '-')
        {
            ++pos_;
        }
        if (at_end() || std::isdigit(static_cast<unsigned char>(peek())) == 0)
        {
            return false;
        }
        while (!at_end() && std::isdigit(static_cast<unsigned char>(peek())) != 0)
        {
            ++pos_;
        }
        if (start == pos_)
        {
            return false;
        }

        std::string text(input_.substr(start, pos_ - start));
        try
        {
            std::size_t consumed = 0;
            const long long number = std::stoll(text, &consumed);
            if (consumed != text.size())
            {
                return false;
            }
            value = static_cast<std::int64_t>(number);
            return true;
        }
        catch (const std::exception&)
        {
            return false;
        }
    }

    bool parse_string(std::string& output)
    {
        if (!consume('"'))
        {
            return false;
        }
        output.clear();
        while (!at_end())
        {
            const unsigned char ch = static_cast<unsigned char>(input_[pos_++]);
            if (ch == '"')
            {
                return true;
            }
            if (ch < 0x20U)
            {
                return false;
            }
            if (ch != '\\')
            {
                output.push_back(static_cast<char>(ch));
                continue;
            }
            if (at_end())
            {
                return false;
            }
            const char escaped = input_[pos_++];
            switch (escaped)
            {
            case '"': output.push_back('"'); break;
            case '\\': output.push_back('\\'); break;
            case '/': output.push_back('/'); break;
            case 'b': output.push_back('\b'); break;
            case 'f': output.push_back('\f'); break;
            case 'n': output.push_back('\n'); break;
            case 'r': output.push_back('\r'); break;
            case 't': output.push_back('\t'); break;
            case 'u':
            {
                std::uint32_t code = 0;
                if (!parse_hex4(code))
                {
                    return false;
                }
                append_utf8(code, output);
                break;
            }
            default:
                return false;
            }
        }
        return false;
    }

    bool parse_hex4(std::uint32_t& code)
    {
        if (pos_ + 4U > input_.size())
        {
            return false;
        }
        code = 0;
        for (std::size_t index = 0; index < 4U; ++index)
        {
            const char ch = input_[pos_++];
            code <<= 4U;
            if (ch >= '0' && ch <= '9')
            {
                code += static_cast<std::uint32_t>(ch - '0');
            }
            else if (ch >= 'a' && ch <= 'f')
            {
                code += static_cast<std::uint32_t>(ch - 'a' + 10);
            }
            else if (ch >= 'A' && ch <= 'F')
            {
                code += static_cast<std::uint32_t>(ch - 'A' + 10);
            }
            else
            {
                return false;
            }
        }
        return true;
    }

    static void append_utf8(std::uint32_t code, std::string& output)
    {
        if (code <= 0x7fU)
        {
            output.push_back(static_cast<char>(code));
        }
        else if (code <= 0x7ffU)
        {
            output.push_back(static_cast<char>(0xc0U | (code >> 6U)));
            output.push_back(static_cast<char>(0x80U | (code & 0x3fU)));
        }
        else
        {
            output.push_back(static_cast<char>(0xe0U | (code >> 12U)));
            output.push_back(static_cast<char>(0x80U | ((code >> 6U) & 0x3fU)));
            output.push_back(static_cast<char>(0x80U | (code & 0x3fU)));
        }
    }

    bool parse_array(JsonValue& value)
    {
        if (!consume('['))
        {
            return false;
        }
        JsonValue::Array values;
        skip_space();
        if (consume(']'))
        {
            value = std::move(values);
            return true;
        }
        while (true)
        {
            JsonValue item;
            skip_space();
            if (!parse_value(item))
            {
                return false;
            }
            values.push_back(std::move(item));
            skip_space();
            if (consume(']'))
            {
                value = std::move(values);
                return true;
            }
            if (!consume(','))
            {
                return false;
            }
        }
    }

    bool parse_object(JsonValue& value)
    {
        if (!consume('{'))
        {
            return false;
        }
        JsonValue::Object members;
        skip_space();
        if (consume('}'))
        {
            value = std::move(members);
            return true;
        }
        while (true)
        {
            skip_space();
            std::string key;
            if (!parse_string(key))
            {
                return false;
            }
            skip_space();
            if (!consume(':'))
            {
                return false;
            }
            skip_space();
            JsonValue item;
            if (!parse_value(item))
            {
                return false;
            }
            members[key] = std::move(item);
            skip_space();
            if (consume('}'))
            {
                value = std::move(members);
                return true;
            }
            if (!consume(','))
            {
                return false;
            }
        }
    }

    std::string_view input_;
    std::size_t pos_{0};
};

bool parse_json_object(std::string_view text, JsonValue::Object& object)
{
    JsonParser parser(text);
    JsonValue value;
    if (!parser.parse(value))
    {
        return false;
    }
    const auto* members = std::get_if<JsonValue::Object>(&value.data);
    if (members == nullptr)
    {
        return false;
    }
    object = *members;
    return true;
}

const JsonValue* find_first(const JsonValue::Object& object,
                            std::initializer_list<std::string_view> names)
{
    for (const std::string_view name : names)
    {
        const auto found = object.find(std::string(name));
        if (found != object.end())
        {
            return &found->second;
        }
    }
    return nullptr;
}

bool value_as_string(const JsonValue* value, std::string& output)
{
    if (value == nullptr)
    {
        return false;
    }
    const auto* text = std::get_if<std::string>(&value->data);
    if (text == nullptr)
    {
        return false;
    }
    output = *text;
    return true;
}

bool value_as_integer(const JsonValue* value, std::int64_t& output)
{
    if (value == nullptr)
    {
        return false;
    }
    if (const auto* number = std::get_if<std::int64_t>(&value->data))
    {
        output = *number;
        return true;
    }
    const auto* text = std::get_if<std::string>(&value->data);
    if (text == nullptr)
    {
        return false;
    }
    try
    {
        std::size_t consumed = 0;
        const long long number = std::stoll(*text, &consumed);
        if (consumed != text->size())
        {
            return false;
        }
        output = static_cast<std::int64_t>(number);
        return true;
    }
    catch (const std::exception&)
    {
        return false;
    }
}

bool parse_iso8601(std::string_view text, std::int64_t& output)
{
    // Supports UTC "YYYY-MM-DDTHH:MM:SSZ". Leap seconds and fractional seconds
    // are intentionally rejected instead of being guessed.
    if (text.size() != 20U || text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
        text[13] != ':' || text[16] != ':' || text[19] != 'Z')
    {
        return false;
    }
    for (const std::size_t index : {0U, 1U, 2U, 3U, 5U, 6U, 8U, 9U, 11U, 12U, 14U, 15U, 17U, 18U})
    {
        if (std::isdigit(static_cast<unsigned char>(text[index])) == 0)
        {
            return false;
        }
    }

    const int year = std::stoi(std::string(text.substr(0, 4U)));
    const int month = std::stoi(std::string(text.substr(5, 2U)));
    const int day = std::stoi(std::string(text.substr(8, 2U)));
    const int hour = std::stoi(std::string(text.substr(11, 2U)));
    const int minute = std::stoi(std::string(text.substr(14, 2U)));
    const int second = std::stoi(std::string(text.substr(17, 2U)));
    if (year < 1970 || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 ||
        second > 59)
    {
        return false;
    }

    static constexpr int days_per_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    int max_day = days_per_month[month - 1] + ((month == 2 && leap) ? 1 : 0);
    if (day > max_day)
    {
        return false;
    }

    std::int64_t days = 0;
    for (int current_year = 1970; current_year < year; ++current_year)
    {
        const bool current_leap = current_year % 4 == 0 &&
                                  (current_year % 100 != 0 || current_year % 400 == 0);
        days += current_leap ? 366 : 365;
    }
    for (int current_month = 1; current_month < month; ++current_month)
    {
        days += days_per_month[current_month - 1];
        if (current_month == 2 && leap)
        {
            ++days;
        }
    }
    days += day - 1;
    output = days * 86400 + hour * 3600 + minute * 60 + second;
    return true;
}

bool parse_timestamp(std::string_view text, std::int64_t& output)
{
    if (text.empty())
    {
        return false;
    }
    if (text.size() == 20U && parse_iso8601(text, output))
    {
        return true;
    }
    try
    {
        std::size_t consumed = 0;
        const long long number = std::stoll(std::string(text), &consumed);
        if (consumed != text.size())
        {
            return false;
        }
        output = static_cast<std::int64_t>(number);
        return true;
    }
    catch (const std::exception&)
    {
        return false;
    }
}

bool timestamp_from_value(const JsonValue* value, std::optional<std::int64_t>& output)
{
    if (value == nullptr)
    {
        return true;
    }
    std::int64_t number = 0;
    if (value_as_integer(value, number))
    {
        output = number;
        return true;
    }
    std::string text;
    if (value_as_string(value, text) && parse_timestamp(text, number))
    {
        output = number;
        return true;
    }
    return false;
}

bool extract_credential(const JsonValue::Object& object, Credential& credential,
                        std::string& error)
{
    const JsonValue* remid = find_first(object, {"remid", "remId"});
    const JsonValue* sid = find_first(object, {"sid", "session_id", "sessionId"});
    const JsonValue* bearer = find_first(object,
                                         {"bearer_token", "bearerToken", "access_token", "accessToken",
                                          "token"});
    const JsonValue* expires = find_first(object,
                                          {"expires_at", "expiresAt", "expiry", "expires"});
    const JsonValue* not_before = find_first(object,
                                             {"not_before", "notBefore", "not_before_unix"});

    if (remid != nullptr && !value_as_string(remid, credential.remid))
    {
        error = "credential remid malformed";
        return false;
    }
    if (sid != nullptr && !value_as_string(sid, credential.sid))
    {
        error = "credential sid malformed";
        return false;
    }
    if (bearer != nullptr && !value_as_string(bearer, credential.bearer_token))
    {
        error = "credential token malformed";
        return false;
    }
    if (!timestamp_from_value(expires, credential.expires_at_unix))
    {
        error = "credential expiry malformed";
        return false;
    }
    if (!timestamp_from_value(not_before, credential.not_before_unix))
    {
        error = "credential validity start malformed";
        return false;
    }
    return true;
}

Credential credential_from_fields(std::string_view remid, std::string_view sid,
                                  std::string_view bearer, std::string_view expires_at,
                                  std::string_view not_before, std::string& error)
{
    Credential credential;
    credential.remid.assign(remid);
    credential.sid.assign(sid);
    credential.bearer_token.assign(bearer);

    if (!expires_at.empty())
    {
        std::int64_t timestamp = 0;
        if (!parse_timestamp(expires_at, timestamp))
        {
            error = "credential expiry malformed";
            return credential;
        }
        credential.expires_at_unix = timestamp;
    }
    if (!not_before.empty())
    {
        std::int64_t timestamp = 0;
        if (!parse_timestamp(not_before, timestamp))
        {
            error = "credential validity start malformed";
            return credential;
        }
        credential.not_before_unix = timestamp;
    }
    return credential;
}

bool fallback_from_value(const JsonValue* value, FallbackPolicy& fallback)
{
    if (value == nullptr)
    {
        return true;
    }
    std::string text;
    if (!value_as_string(value, text))
    {
        return false;
    }
    std::string normalized;
    for (const char ch : text)
    {
        if (ch != '-' && ch != '_' && ch != ' ')
        {
            normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
    }
    if (normalized == "offline")
    {
        fallback = FallbackPolicy::Offline;
        return true;
    }
    if (normalized == "lan" || normalized == "lanonly")
    {
        fallback = FallbackPolicy::LanOnly;
        return true;
    }
    return false;
}

AuthState fallback_state(FallbackPolicy policy)
{
    return policy == FallbackPolicy::LanOnly ? AuthState::LanOnlyFallback : AuthState::OfflineFallback;
}

AuthLoadResult fallback_result(FallbackPolicy policy, std::string reason)
{
    AuthLoadResult result;
    result.state = fallback_state(policy);
    result.authenticated = false;
    result.reason = std::move(reason);
    return result;
}

bool bounded_size(std::string_view text, std::size_t configured_limit)
{
    const std::size_t limit = std::min(configured_limit, kAbsoluteMaxInputBytes);
    return text.size() <= limit;
}

} // namespace

std::string sanitize_endpoint(std::string_view endpoint, std::string* error)
{
    if (endpoint.empty())
    {
        if (error != nullptr)
        {
            *error = "endpoint missing";
        }
        return {};
    }
    if (endpoint.size() > kMaxEndpointLength)
    {
        if (error != nullptr)
        {
            *error = "endpoint oversized";
        }
        return {};
    }
    for (const unsigned char ch : endpoint)
    {
        if (ch <= 0x20U || ch >= 0x7fU)
        {
            if (error != nullptr)
            {
                *error = "endpoint malformed";
            }
            return {};
        }
    }
    const std::size_t scheme_end = endpoint.find("://");
    if (scheme_end == std::string_view::npos)
    {
        if (error != nullptr)
        {
            *error = "endpoint malformed";
        }
        return {};
    }
    const std::string_view scheme = endpoint.substr(0, scheme_end);
    if (scheme != "https" && scheme != "http")
    {
        if (error != nullptr)
        {
            *error = "endpoint malformed";
        }
        return {};
    }
    const std::string_view authority = endpoint.substr(scheme_end + 3U);
    if (authority.empty() || authority.find('@') != std::string_view::npos ||
        authority.find('#') != std::string_view::npos)
    {
        if (error != nullptr)
        {
            *error = "endpoint malformed";
        }
        return {};
    }
    if (error != nullptr)
    {
        error->clear();
    }
    return std::string(endpoint);
}

FallbackPolicy parse_fallback_policy(std::string_view value)
{
    std::string normalized;
    for (const char ch : value)
    {
        if (ch != '-' && ch != '_' && ch != ' ')
        {
            normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
    }
    if (normalized == "lan" || normalized == "lanonly")
    {
        return FallbackPolicy::LanOnly;
    }
    return FallbackPolicy::Offline;
}

AuthConfigParseResult parse_auth_config(std::string_view config_text, std::size_t max_input_bytes)
{
    AuthConfigParseResult result;
    if (!bounded_size(config_text, max_input_bytes))
    {
        result.error = "config oversized";
        return result;
    }

    JsonValue::Object object;
    if (!parse_json_object(config_text, object))
    {
        result.error = "config malformed";
        return result;
    }

    const JsonValue* endpoint = find_first(object, {"endpoint", "masterserver_endpoint"});
    if (endpoint != nullptr)
    {
        std::string endpoint_text;
        if (!value_as_string(endpoint, endpoint_text))
        {
            result.error = "endpoint malformed";
            return result;
        }
        std::string endpoint_error;
        result.config.endpoint = sanitize_endpoint(endpoint_text, &endpoint_error);
        if (!endpoint_error.empty())
        {
            result.error = endpoint_error;
            return result;
        }
    }

    const JsonValue* fallback = find_first(object, {"fallback", "fallback_policy"});
    if (!fallback_from_value(fallback, result.config.fallback_policy))
    {
        result.error = "fallback policy malformed";
        return result;
    }

    const JsonValue* credentials = find_first(object, {"credentials", "credential"});
    const JsonValue::Object* credential_object = nullptr;
    if (credentials != nullptr)
    {
        credential_object = std::get_if<JsonValue::Object>(&credentials->data);
        if (credential_object == nullptr)
        {
            result.error = "credentials malformed";
            return result;
        }
    }
    else
    {
        credential_object = &object;
    }

    std::string credential_error;
    if (!extract_credential(*credential_object, result.config.credential, credential_error))
    {
        result.error = credential_error;
        return result;
    }

    const JsonValue* response = find_first(object, {"exchange_response", "response_json"});
    if (response != nullptr && !value_as_string(response, result.config.exchange_response))
    {
        result.error = "exchange response malformed";
        return result;
    }

    result.ok = true;
    return result;
}

AuthConfigParseResult parse_auth_config_fields(std::string_view endpoint, std::string_view remid,
                                               std::string_view sid, std::string_view bearer_token,
                                               std::string_view fallback, std::string_view expires_at,
                                               std::string_view not_before)
{
    AuthConfigParseResult result;
    const std::size_t total = endpoint.size() + remid.size() + sid.size() + bearer_token.size() +
                              fallback.size() + expires_at.size() + not_before.size();
    if (total > kAbsoluteMaxInputBytes)
    {
        result.error = "config oversized";
        return result;
    }

    std::string endpoint_error;
    result.config.endpoint = sanitize_endpoint(endpoint, &endpoint_error);
    if (!endpoint_error.empty())
    {
        result.error = endpoint_error;
        return result;
    }
    result.config.fallback_policy = parse_fallback_policy(fallback);

    std::string credential_error;
    result.config.credential = credential_from_fields(remid, sid, bearer_token, expires_at, not_before,
                                                      credential_error);
    if (!credential_error.empty())
    {
        result.error = credential_error;
        return result;
    }

    result.ok = true;
    return result;
}

std::optional<Credential> parse_credential_json(std::string_view json, std::string* error)
{
    if (error != nullptr)
    {
        error->clear();
    }
    if (!bounded_size(json, kAbsoluteMaxInputBytes))
    {
        if (error != nullptr)
        {
            *error = "credential response oversized";
        }
        return std::nullopt;
    }

    JsonValue::Object object;
    if (!parse_json_object(json, object))
    {
        if (error != nullptr)
        {
            *error = "credential response malformed";
        }
        return std::nullopt;
    }

    Credential credential;
    std::string extraction_error;
    if (!extract_credential(object, credential, extraction_error))
    {
        if (error != nullptr)
        {
            *error = extraction_error;
        }
        return std::nullopt;
    }
    return credential;
}

AuthLoadResult load_auth(const AuthConfig& config, std::int64_t now_unix,
                         const ExchangeTransport* transport)
{
    const AuthClassification classification = classify_credential(config.credential, now_unix);
    if (classification.state != AuthState::Valid)
    {
        return fallback_result(config.fallback_policy, classification.reason);
    }

    std::optional<ExchangeResult> exchange;
    if (!config.exchange_response.empty())
    {
        ExchangeResult provided;
        provided.success = true;
        provided.response_json = config.exchange_response;
        exchange = std::move(provided);
    }
    else if (transport != nullptr && *transport != nullptr)
    {
        std::string endpoint_error;
        const std::string endpoint = sanitize_endpoint(config.endpoint, &endpoint_error);
        if (!endpoint_error.empty())
        {
            return fallback_result(config.fallback_policy, "exchange endpoint invalid");
        }
        ExchangeRequest request;
        request.endpoint = endpoint;
        request.credential = config.credential;
        try
        {
            exchange = (*transport)(request);
        }
        catch (...)
        {
            return fallback_result(config.fallback_policy, "exchange failed");
        }
    }

    if (!exchange.has_value())
    {
        return fallback_result(config.fallback_policy, "exchange unavailable");
    }
    if (!exchange->success)
    {
        return fallback_result(config.fallback_policy, "exchange failed");
    }

    std::optional<Credential> returned_credential = exchange->credential;
    if (!returned_credential.has_value() && !exchange->response_json.empty())
    {
        std::string response_error;
        returned_credential = parse_credential_json(exchange->response_json, &response_error);
        if (!returned_credential.has_value())
        {
            return fallback_result(config.fallback_policy, "exchange result unusable");
        }
    }
    if (!returned_credential.has_value())
    {
        return fallback_result(config.fallback_policy, "exchange result unusable");
    }

    const AuthClassification returned_classification = classify_credential(*returned_credential, now_unix);
    if (returned_classification.state != AuthState::Valid)
    {
        return fallback_result(config.fallback_policy, "exchange credentials invalid");
    }

    AuthLoadResult result;
    result.state = AuthState::Valid;
    result.authenticated = true;
    result.reason = "authenticated";
    result.credential = std::move(returned_credential);
    return result;
}

LocalStateLoadResult load_local_state_config(const std::string& relative_file_name)
{
    LocalStateLoadResult result;
#if defined(NORTHSTAR_UWP_STORAGE_APPCONTAINER)
    // [Needs Verification] Validate the packaged UWP file format and lifecycle.
    if (relative_file_name.empty() || relative_file_name.size() > 256U ||
        relative_file_name.find('/') != std::string::npos ||
        relative_file_name.find('\\') != std::string::npos)
    {
        result.error = "local state filename malformed";
        return result;
    }

    try
    {
        const auto folder = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
        const auto file = folder.GetFileAsync(winrt::to_hstring(relative_file_name)).get();
        const auto properties = file.GetBasicPropertiesAsync().get();
        if (properties.Size() > kAbsoluteMaxInputBytes)
        {
            result.error = "local state oversized";
            return result;
        }
        const std::string text = winrt::to_string(winrt::Windows::Storage::FileIO::ReadTextAsync(file).get());

        AuthConfigParseResult parsed = parse_auth_config(text);
        if (!parsed.ok)
        {
            result.error = parsed.error;
            return result;
        }
        result.config = std::move(parsed.config);
        result.ok = true;
        return result;
    }
    catch (const std::exception&)
    {
        result.error = "local state load failed";
        return result;
    }
    catch (...)
    {
        result.error = "local state load failed";
        return result;
    }
#else
    (void)relative_file_name;
    result.error = "local state unavailable on this platform";
    return result;
#endif
}

} // namespace northstar::uwp
