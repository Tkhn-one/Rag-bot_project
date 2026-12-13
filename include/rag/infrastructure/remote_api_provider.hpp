#pragma once

#include "rag/application/ports.hpp"

namespace rag {

struct HttpRequest {
    std::string_view url;
    std::string_view bearerToken;
    std::string_view jsonBody;
    std::stop_token stop = {};
};

struct HttpResponse {
    unsigned status;
    std::string body;
};

class IHttpTransport {
public:
    virtual ~IHttpTransport() = default;
    virtual Result<HttpResponse> post(const HttpRequest& request) = 0;
};

enum class RemoteService { OpenAI, Xai, GroqCloud };

class ISecretStore {
public:
    virtual ~ISecretStore() = default;
    virtual Result<std::string> apiKey(RemoteService service) const = 0;
};

class RemoteApiProvider final : public ILlmProvider {
public:
    static constexpr std::string_view endpoint = "https://api.openai.com/v1/responses";
    static constexpr std::string_view xaiEndpoint = "https://api.x.ai/v1/responses";
    static constexpr std::string_view groqEndpoint = "https://api.groq.com/openai/v1/responses";
    static constexpr std::string_view endpointFor(RemoteService service) {
        switch (service) {
        case RemoteService::OpenAI: return endpoint;
        case RemoteService::Xai: return xaiEndpoint;
        case RemoteService::GroqCloud: return groqEndpoint;
        }
        return {};
    }
    static constexpr std::string_view defaultModel = "gpt-5.4-mini-2026-03-17";

    RemoteApiProvider(IHttpTransport& transport, const ISecretStore& secrets, std::string modelId,
                      std::string credentialScope, RemoteService service = RemoteService::OpenAI);

    using ResolveScope = std::function<Result<std::string>()>;
    RemoteApiProvider(IHttpTransport& transport, const ISecretStore& secrets, std::string modelId,
                      ResolveScope resolveScope, RemoteService service = RemoteService::OpenAI);

    ModelProfile profile() const override { return profile_; }
    Result<ModelProfile> admittedProfile() const override;
    Result<std::size_t> evidenceCount(const GenerationRequest& request) const override;
    Result<GenerationResult> generate(const GenerationRequest& request) override;

private:
    IHttpTransport& transport_;
    const ISecretStore& secrets_;
    RemoteService service_;
    ModelProfile profile_;
    ResolveScope resolveScope_;
};

enum class ApiKeySource { CredentialManager, DevelopmentEnvironment };

class WindowsApiSecrets final : public ISecretStore {
public:
    explicit WindowsApiSecrets(ApiKeySource source) : source_(source) {}
    Result<std::string> apiKey(RemoteService service) const override;
    static Result<bool> saveKey(RemoteService service, std::wstring_view key, std::wstring_view scope);
    static Result<bool> removeKey(RemoteService service);
    static Result<std::string> credentialScope(RemoteService service);
    static constexpr const wchar_t* target(RemoteService service) {
        if (service == RemoteService::GroqCloud) return L"Rag-bot/GroqCloud";
        return service == RemoteService::Xai ? L"Rag-bot/xAI" : L"Rag-bot/OpenAI";
    }

private:
    ApiKeySource source_;
};

class WinHttpTransport final : public IHttpTransport {
public:
    Result<HttpResponse> post(const HttpRequest& request) override;
};

}  // namespace rag
