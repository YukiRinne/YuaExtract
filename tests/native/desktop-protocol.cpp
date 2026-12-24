#include "DesktopProtocol.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace Yua::DesktopProtocol;

namespace
{
    void Check(bool value, const char* message)
    {
        if (!value) throw std::runtime_error(message);
    }

    void CheckSharedSamples(const wchar_t* path)
    {
        std::ifstream samples(path, std::ios::binary);
        Check(samples.is_open(), "cannot open the shared samples");
        std::unordered_set<std::wstring> requests, events;
        unsigned int navigation = 0;
        std::string line;
        while (std::getline(samples, line))
        {
            JsonValue message;
            Check(ParseJson(line, message), "bad JSON in shared samples");
            auto type = message.MemberText("type");
            Check(!type.empty(), "missing type");
            if (message.HasMember("protocolVersion"))
            {
                Check(!ReadRequest(line, message), "shared request rejected");
                Check(requests.emplace(type).second, "duplicate request sample");
                if (type == L"saveMeta")
                    Check(message.Member("meta")->MemberText("comment") == L"A \"quoted\" line.\n下一行", "UTF-8 metadata");
            }
            else
            {
                events.emplace(type);
                if (type == L"uiSync")
                {
                    const auto* patch = message.Member("patch");
                    Check(patch && patch->kind == JsonValue::Kind::Object, "missing patch");
                    if (patch->HasMember("tab") || patch->HasMember("logOpen"))
                    {
                        Check(patch->keys.size() == 1, "navigation mixed with state");
                        ++navigation;
                    }
                    else Check(patch->keys.size() == 8 && patch->HasMember("draftMeta"), "incomplete snapshot");
                }
            }
        }
        Check(requests.size() == 41 && events.size() == 17 && navigation == 2, "incomplete shared samples");
    }

    void CheckReader()
    {
        JsonValue request;
        const auto valid = [&](const std::string& text) { return !ReadRequest(text, request); };
        const std::string ready = R"({"id":"1","protocolVersion":1,"type":"ready"})";
        Check(valid(JsonString(ToWide(ready))), "legacy string transport");
        Check(valid(ready + std::string(kMaxMessageBytes - ready.size(), ' ')), "exact size limit");
        Check(!valid(ready + std::string(kMaxMessageBytes - ready.size() + 1, ' ')), "size limit ignored");
        const std::string prefix = R"({"id":"1","protocolVersion":1,)";
        Check(valid(prefix + R"("type":"setTarget","path":"\uD83C\uDF1F"})") &&
              request.MemberText("path") == L"\U0001f31f", "UTF-16 pair");
        Check(valid(prefix + R"("type":"selectExtension","publisher":null,"title":null})"), "null selection");
        Check(valid(prefix + R"("type":"saveMeta","meta":{"title":""}})"), "partial metadata");
        for (const auto suffix : {
            R"("type":"unknown"})", R"("type":"ready","type":"setTarget"})", R"("type":"ready",})",
            R"("type":"setTarget"})", R"("type":"setTarget","path":"\u0000"})",
            R"("type":"setTarget","path":"\udc00"})", R"("type":"setTarget","path":"\ud801\u0100"})",
            R"("type":"runStep","step":1.2})", R"("type":"runStep","step":1.})", R"("type":"runStep","step":01})",
            R"("type":"saveMeta","meta":{"title":false}})", R"("type":"confirmReply","accepted":"false"})" })
            Check(!valid(prefix + suffix), "invalid request accepted");
        Check(!valid(R"({"id":"1","type":"ready"})"), "missing protocol version");
        Check(!valid(R"({"id":"1","protocolVersion":2,"type":"ready"})"), "wrong protocol version");
        for (size_t length : {0u, 64u, 65u})
        {
            const std::string json = JsonObject({{"id", JsonString(std::wstring(length, L'x'))},
                {"type", JsonString(L"ready")}, {"protocolVersion", JsonNumber(kProtocolVersion)}});
            Check(valid(json) == (length == 64), "id length");
        }
        const auto json = UiSyncJson({{"mode", JsonString(L"classic")}, {"sourceOverride", JsonString(L"")}});
        Check(ParseJson(json, request) && request.MemberText("type") == L"uiSync" &&
              request.Member("patch") && request.Member("patch")->HasMember("sourceOverride"), "patch round trip");
    }
}

int wmain(int argc, wchar_t** argv)
{
    try
    {
        Check(argc == 2, "expected path to protocol samples");
        CheckSharedSamples(argv[1]);
        CheckReader();
        std::cout << "pass desktop protocol\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
