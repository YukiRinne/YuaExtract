#pragma once

#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Yua::DesktopProtocol
{
    inline constexpr int kProtocolVersion = 1;
    inline constexpr size_t kMaxMessageBytes = 262144;
    inline constexpr size_t kMaxIdLength = 64;

    // ---------- UTF-8 / UTF-16 ----------

    inline std::string ToUtf8(const std::wstring& text)
    {
        if (text.empty())
        {
            return std::string();
        }
        const int size = ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                               nullptr, 0, nullptr, nullptr);
        if (size <= 0)
        {
            return std::string();
        }
        std::string out(static_cast<size_t>(size), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), &out[0], size, nullptr,
                              nullptr);
        return out;
    }

    inline std::wstring ToWide(const std::string& text)
    {
        if (text.empty())
        {
            return std::wstring();
        }
        const int size = ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
        if (size <= 0)
        {
            return std::wstring();
        }
        std::wstring out(static_cast<size_t>(size), L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), &out[0], size);
        return out;
    }

    inline void AppendUtf8CodePoint(std::string& out, unsigned int code)
    {
        if (code < 0x80u)
        {
            out.push_back(static_cast<char>(code));
        }
        else if (code < 0x800u)
        {
            out.push_back(static_cast<char>(0xC0u | (code >> 6)));
            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
        }
        else if (code < 0x10000u)
        {
            out.push_back(static_cast<char>(0xE0u | (code >> 12)));
            out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
        }
        else
        {
            out.push_back(static_cast<char>(0xF0u | (code >> 18)));
            out.push_back(static_cast<char>(0x80u | ((code >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
        }
    }

    // ---------- 极简 JSON（只覆盖本协议用得到的子集） ----------
    //
    // 请求与事件共享同一套 UTF-8 编解码，不依赖窗口、WebView2 或业务模型。

    struct JsonValue
    {
        enum class Kind
        {
            Null,
            Bool,
            Number,
            String,
            Array,
            Object
        };

        Kind kind = Kind::Null;
        bool boolean = false;
        double number = 0.0;
        std::string text; // UTF-8
        std::vector<JsonValue> items;
        // 对象成员用两个等长数组而不是 vector<pair<string, JsonValue>>：
        // JsonValue 在自身定义内部还是不完整类型，vector 允许，pair 不保证。
        std::vector<std::string> keys;
        std::vector<JsonValue> values;

        const JsonValue* Member(const char* key) const
        {
            for (size_t index = 0; index < keys.size() && index < values.size(); ++index)
            {
                if (keys[index] == key)
                {
                    return &values[index];
                }
            }
            return nullptr;
        }

        std::wstring MemberText(const char* key) const
        {
            const JsonValue* value = Member(key);
            return value != nullptr && value->kind == Kind::String ? ToWide(value->text) : std::wstring();
        }

        bool HasMember(const char* key) const { return Member(key) != nullptr; }

        bool MemberBool(const char* key, bool fallback) const
        {
            const JsonValue* value = Member(key);
            return value != nullptr && value->kind == Kind::Bool ? value->boolean : fallback;
        }

        double MemberNumber(const char* key, double fallback) const
        {
            const JsonValue* value = Member(key);
            return value != nullptr && value->kind == Kind::Number ? value->number : fallback;
        }
    };

    struct JsonParser
    {
        const std::string& Text;
        size_t Pos = 0;
        int Depth = 0;

        explicit JsonParser(const std::string& text) : Text(text) {}

        void SkipSpace()
        {
            while (Pos < Text.size())
            {
                const char ch = Text[Pos];
                if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
                {
                    ++Pos;
                }
                else
                {
                    break;
                }
            }
        }

        bool Literal(const char* word)
        {
            const size_t length = ::strlen(word);
            if (Text.compare(Pos, length, word) != 0)
            {
                return false;
            }
            Pos += length;
            return true;
        }

        bool ReadHexQuad(unsigned int& value)
        {
            if (Pos + 4 > Text.size()) return false;
            value = 0;
            for (int i = 0; i < 4; ++i)
            {
                const char digit = Text[Pos++];
                value <<= 4;
                if (digit >= '0' && digit <= '9') value |= digit - '0';
                else if (digit >= 'a' && digit <= 'f') value |= digit - 'a' + 10;
                else if (digit >= 'A' && digit <= 'F') value |= digit - 'A' + 10;
                else return false;
            }
            return true;
        }

        bool ParseString(std::string& out)
        {
            if (Pos >= Text.size() || Text[Pos] != '"')
            {
                return false;
            }
            ++Pos;
            out.clear();
            while (Pos < Text.size())
            {
                const char ch = Text[Pos++];
                if (ch == '"')
                {
                    return true;
                }
                if (static_cast<unsigned char>(ch) < 0x20u) return false;
                if (ch != '\\')
                {
                    out.push_back(ch);
                    continue;
                }
                if (Pos >= Text.size())
                {
                    return false;
                }
                const char escape = Text[Pos++];
                switch (escape)
                {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u':
                    {
                        unsigned int code = 0;
                        // Win32 路径和命令不接受嵌入的 NUL，也不接受孤立的 UTF-16 代理项。
                        if (!ReadHexQuad(code) || code == 0 || (code >= 0xDC00 && code <= 0xDFFF)) return false;
                        if (code >= 0xD800 && code <= 0xDBFF)
                        {
                            unsigned int low = 0;
                            if (!Literal("\\u") || !ReadHexQuad(low) || low < 0xDC00 || low > 0xDFFF) return false;
                            code = 0x10000u + ((code - 0xD800u) << 10) + (low - 0xDC00u);
                        }
                        AppendUtf8CodePoint(out, code);
                        break;
                    }
                    default:
                        return false;
                }
            }
            return false;
        }

        bool ParseValue(JsonValue& out)
        {
            if (Depth > 24)
            {
                return false;
            }
            SkipSpace();
            if (Pos >= Text.size())
            {
                return false;
            }
            const char ch = Text[Pos];
            if (ch == '{')
            {
                ++Pos;
                ++Depth;
                out.kind = JsonValue::Kind::Object;
                std::unordered_set<std::string> seen;
                SkipSpace();
                if (Pos < Text.size() && Text[Pos] == '}')
                {
                    ++Pos;
                    --Depth;
                    return true;
                }
                for (;;)
                {
                    SkipSpace();
                    std::string key;
                    if (!ParseString(key) || !seen.emplace(key).second)
                    {
                        return false;
                    }
                    SkipSpace();
                    if (Pos >= Text.size() || Text[Pos] != ':')
                    {
                        return false;
                    }
                    ++Pos;
                    JsonValue value;
                    if (!ParseValue(value))
                    {
                        return false;
                    }
                    out.keys.emplace_back(std::move(key));
                    out.values.push_back(std::move(value));
                    SkipSpace();
                    if (Pos < Text.size() && Text[Pos] == ',')
                    {
                        ++Pos;
                        continue;
                    }
                    if (Pos < Text.size() && Text[Pos] == '}')
                    {
                        ++Pos;
                        --Depth;
                        return true;
                    }
                    return false;
                }
            }
            if (ch == '[')
            {
                ++Pos;
                ++Depth;
                out.kind = JsonValue::Kind::Array;
                SkipSpace();
                if (Pos < Text.size() && Text[Pos] == ']')
                {
                    ++Pos;
                    --Depth;
                    return true;
                }
                for (;;)
                {
                    JsonValue value;
                    if (!ParseValue(value))
                    {
                        return false;
                    }
                    out.items.push_back(std::move(value));
                    SkipSpace();
                    if (Pos < Text.size() && Text[Pos] == ',')
                    {
                        ++Pos;
                        continue;
                    }
                    if (Pos < Text.size() && Text[Pos] == ']')
                    {
                        ++Pos;
                        --Depth;
                        return true;
                    }
                    return false;
                }
            }
            if (ch == '"')
            {
                out.kind = JsonValue::Kind::String;
                return ParseString(out.text);
            }
            if (ch == 't')
            {
                out.kind = JsonValue::Kind::Bool;
                out.boolean = true;
                return Literal("true");
            }
            if (ch == 'f')
            {
                out.kind = JsonValue::Kind::Bool;
                out.boolean = false;
                return Literal("false");
            }
            if (ch == 'n')
            {
                out.kind = JsonValue::Kind::Null;
                return Literal("null");
            }
            // from_chars 不受桌面语言的小数点设置影响。JSON 不允许前导零和悬空小数点。
            const size_t firstDigit = Pos + (ch == '-' ? 1 : 0);
            if (firstDigit >= Text.size() || Text[firstDigit] < '0' || Text[firstDigit] > '9') return false;
            if (Text[firstDigit] == '0' && firstDigit + 1 < Text.size() &&
                Text[firstDigit + 1] >= '0' && Text[firstDigit + 1] <= '9') return false;
            const char* start = Text.data() + Pos;
            const auto result = std::from_chars(start, Text.data() + Text.size(), out.number);
            if (result.ec != std::errc{} || result.ptr[-1] == '.') return false;
            const char* point = std::find(start, result.ptr, '.');
            if (point != result.ptr && (point[1] < '0' || point[1] > '9')) return false;
            Pos = result.ptr - Text.data();
            out.kind = JsonValue::Kind::Number;
            return true;
        }
    };

    inline bool ParseJson(const std::string& text, JsonValue& out)
    {
        if (text.size() > kMaxMessageBytes ||
            !::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0))
            return false;
        JsonParser parser(text);
        JsonValue value;
        if (!parser.ParseValue(value)) return false;
        parser.SkipSpace();
        if (parser.Pos != text.size()) return false;
        out = std::move(value);
        return true;
    }

    // ---------- JSON 输出 ----------

    inline std::string JsonString(const std::wstring& value)
    {
        const std::string utf8 = ToUtf8(value);
        std::string out;
        out.reserve(utf8.size() + 2);
        out.push_back('"');
        for (char ch : utf8)
        {
            const unsigned char byte = static_cast<unsigned char>(ch);
            switch (byte)
            {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (byte < 0x20u)
                    {
                        char buffer[8]{};
                        ::sprintf_s(buffer, "\\u%04x", static_cast<unsigned int>(byte));
                        out += buffer;
                    }
                    else
                    {
                        out.push_back(ch);
                    }
                    break;
            }
        }
        out.push_back('"');
        return out;
    }

    inline std::string JsonString(const wchar_t* value) { return JsonString(std::wstring(value ? value : L"")); }

    inline std::string JsonNumber(long long value)
    {
        char buffer[32]{};
        ::sprintf_s(buffer, "%lld", value);
        return buffer;
    }

    inline std::string JsonBool(bool value) { return value ? std::string("true") : std::string("false"); }

    inline std::string JsonDouble(double value)
    {
        char buffer[64]{};
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed, 4);
        if (result.ec != std::errc{} || !std::isfinite(value)) return "null";
        std::string text(buffer, result.ptr);
        if (text.find('.') != std::string::npos)
        {
            while (!text.empty() && text.back() == '0')
            {
                text.pop_back();
            }
            if (!text.empty() && text.back() == '.')
            {
                text.pop_back();
            }
        }
        return text.empty() ? std::string("0") : text;
    }

    inline std::string JsonObject(const std::vector<std::pair<std::string, std::string>>& members)
    {
        std::string out = "{";
        bool first = true;
        for (const auto& member : members)
        {
            if (!first)
            {
                out += ",";
            }
            first = false;
            out += JsonString(ToWide(member.first));
            out += ":";
            out += member.second;
        }
        out += "}";
        return out;
    }

    inline std::string JsonArray(const std::vector<std::string>& items)
    {
        std::string out = "[";
        for (size_t index = 0; index < items.size(); ++index)
        {
            if (index != 0)
            {
                out += ",";
            }
            out += items[index];
        }
        out += "]";
        return out;
    }

    inline std::string UiSyncJson(const std::vector<std::pair<std::string, std::string>>& patch)
    {
        return JsonObject({
            { "type", JsonString(L"uiSync") },
            { "patch", JsonObject(patch) },
        });
    }

    // ---------- 请求类型白名单 ----------

    inline bool IsKnownRequest(const std::wstring& type)
    {
        static const wchar_t* kTypes[] = {
            L"ready",           L"browseExe",      L"setTarget",      L"setMode",
            L"selectExtension", L"runStep",        L"checkStatus",    L"openWorkspace",
            L"openRestoreDir",  L"openRestoreReport", L"cleanDirs",    L"cancelJob",
            L"generateSet",     L"saveMeta",       L"dryRunSet",      L"installSet",
            L"openDraftDir",    L"openLibraryRoot", L"openSelectedSet", L"pickSourceDir",
            L"pickTestDir",     L"refreshLibrary", L"selfCheck",      L"readNotes",
            L"fetchIndex",      L"downloadRemote", L"saveDownloadSources", L"resetDownloadSources",
            L"startRestore",    L"stopRestore",
            L"startCollectDemo", L"stopGame",      L"clearCollectFiles", L"openCollectDir",
            L"enqueueXp3",      L"startBatch",     L"stopBatch",      L"openLegacy",
            L"failDemo",        L"windowControl",  L"confirmReply",
        };
        for (const wchar_t* known : kTypes)
        {
            if (type == known)
            {
                return true;
            }
        }
        return false;
    }

    // 这里只校验传输类型和可安全转换的数值。路径、库状态和交互授权仍由动作处理器检查。
    inline bool ValidPayload(const std::wstring& type, const JsonValue& request)
    {
        using Kind = JsonValue::Kind;
        auto field = [&](const char* key, Kind expected, bool optional = false) {
            const auto* value = request.Member(key);
            return value ? value->kind == expected : optional;
        };
        if (type == L"setTarget") return field("path", Kind::String);
        if (type == L"setMode") return field("mode", Kind::String);
        if (type == L"selectExtension")
            return (field("publisher", Kind::String) || field("publisher", Kind::Null)) &&
                   (field("title", Kind::String) || field("title", Kind::Null));
        if (type == L"runStep")
        {
            const double step = request.MemberNumber("step", 0);
            return step == 1 || step == 2 || step == 3;
        }
        if (type == L"saveMeta")
        {
            if (!field("meta", Kind::Object)) return false;
            const auto& meta = *request.Member("meta");
            for (const auto key : {"publisher", "title", "contributor", "version", "date", "comment"})
            {
                const auto* value = meta.Member(key);
                if (value && value->kind != Kind::String) return false;
            }
        }
        if (type == L"pickSourceDir" || type == L"pickTestDir") return field("clear", Kind::Bool, true);
        if (type == L"fetchIndex") return field("endpoint", Kind::String, true);
        if (type == L"downloadRemote") return field("entryId", Kind::String) && field("force", Kind::Bool, true);
        if (type == L"saveDownloadSources")
        {
            if (!field("sources", Kind::Array)) return false;
            for (const auto& item : request.Member("sources")->items)
            {
                const auto* name = item.Member("name");
                const auto* prefix = item.Member("prefix");
                const auto* enabled = item.Member("enabled");
                if (!name || name->kind != Kind::String || !prefix || prefix->kind != Kind::String ||
                    !enabled || enabled->kind != Kind::Bool) return false;
            }
        }
        if (type == L"startRestore")
        {
            if (!field("opts", Kind::Object)) return false;
            const auto& opts = *request.Member("opts");
            const double threads = opts.MemberNumber("threads", 0);
            const auto* output = opts.Member("outputDir");
            const auto* keep = opts.Member("keepUnresolved");
            const auto* infer = opts.Member("inferNames");
            return threads >= 1 && threads <= 32 && threads == std::floor(threads) &&
                   output && output->kind == Kind::String && keep && keep->kind == Kind::Bool &&
                   infer && infer->kind == Kind::Bool;
        }
        if (type == L"enqueueXp3")
        {
            if (!field("names", Kind::Array) || !field("fromDrop", Kind::Bool, true)) return false;
            for (const auto& name : request.Member("names")->items)
                if (name.kind != Kind::String) return false;
        }
        if (type == L"startBatch") return field("outputDir", Kind::String);
        if (type == L"openLegacy") return field("action", Kind::String) && field("confirmed", Kind::Bool, true);
        if (type == L"confirmReply") return field("action", Kind::String) && field("accepted", Kind::Bool);
        if (type == L"windowControl")
            return field("action", Kind::String) && field("edge", Kind::String, true) && field("force", Kind::Bool, true);
        return true;
    }

    // 成功时才交付可分派的对象。兼容旧壳把 JSON 再包一层字符串的行为。
    inline const wchar_t* ReadRequest(const std::string& json, JsonValue& out)
    {
        if (json.size() > kMaxMessageBytes) return L"消息超过 262144 字节";
        JsonValue request;
        if (!ParseJson(json, request)) return L"消息不是合法 JSON 对象";
        if (request.kind == JsonValue::Kind::String)
        {
            JsonValue inner;
            if (!ParseJson(request.text, inner)) return L"消息不是合法 JSON 对象";
            request = std::move(inner);
        }
        if (request.kind != JsonValue::Kind::Object) return L"消息不是合法 JSON 对象";
        if (request.MemberNumber("protocolVersion", 0) != kProtocolVersion) return L"不支持的 protocolVersion";
        const auto id = request.MemberText("id");
        if (id.empty() || id.size() > kMaxIdLength) return L"id 为空或超过 64 字符";
        const auto type = request.MemberText("type");
        if (!IsKnownRequest(type)) return L"type 不在允许列表里";
        if (!ValidPayload(type, request)) return L"请求参数与消息协议不符";
        out = std::move(request);
        return nullptr;
    }
}
