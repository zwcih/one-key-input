#include "LlmSpeechBackend.h"
#include "../util/Strings.h"

#include <cpr/cpr.h>
#include <spdlog/spdlog.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstring>
#include <stdexcept>

namespace onekey::transcribe {

namespace {

std::string BuildPrompt(const polish::PolishContext& ctx) {
    std::string prompt;
    if (ctx.style == "translate") {
        prompt =
            "Translate the speech accurately into the requested target language. "
            "Preserve names, product names, technical terms, code, and symbols. "
            "Return only the translation.";
    } else if (ctx.style == "formal") {
        prompt =
            "Transcribe accurately, then render the result as concise formal "
            "written language. Preserve meaning and facts. Return only the text.";
    } else if (ctx.style == "raw") {
        prompt =
            "Transcribe as literally as possible. Add only necessary punctuation. "
            "Do not rewrite, summarize, or answer the speech. Return only the text.";
    } else {
        prompt =
            "Transcribe accurately into clear written language. Remove filler words, "
            "fix obvious slips, and add natural punctuation without adding content. "
            "Preserve names, technical terms, code, and symbols. Return only the text.";
    }
    if (!ctx.surrounding_text.empty()) {
        std::wstring context = ctx.surrounding_text;
        // Keep well below the documented prompt limits while retaining the
        // most relevant focus context.
        if (context.size() > 1000) context.resize(1000);
        prompt += "\nContext and vocabulary hints:\n";
        prompt += util::WideToUtf8(context);
    }
    return prompt;
}

void AppendU32LE(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
}

void AppendU16LE(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
}

void AppendTag(std::vector<uint8_t>& v, const char* tag) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(tag[i]));
}

}  // namespace

std::vector<uint8_t> EncodeWavPcm16Mono(const int16_t* pcm, size_t samples,
                                        int sample_rate) {
    const uint16_t channels       = 1;
    const uint16_t bits_per_sample = 16;
    const uint32_t byte_rate = static_cast<uint32_t>(sample_rate) * channels *
                               (bits_per_sample / 8);
    const uint16_t block_align = channels * (bits_per_sample / 8);
    const uint32_t data_bytes  = static_cast<uint32_t>(samples) * (bits_per_sample / 8);

    std::vector<uint8_t> wav;
    wav.reserve(44 + data_bytes);

    AppendTag(wav, "RIFF");
    AppendU32LE(wav, 36 + data_bytes);      // file size - 8
    AppendTag(wav, "WAVE");

    AppendTag(wav, "fmt ");
    AppendU32LE(wav, 16);                    // PCM fmt chunk size
    AppendU16LE(wav, 1);                     // audio format = PCM
    AppendU16LE(wav, channels);
    AppendU32LE(wav, static_cast<uint32_t>(sample_rate));
    AppendU32LE(wav, byte_rate);
    AppendU16LE(wav, block_align);
    AppendU16LE(wav, bits_per_sample);

    AppendTag(wav, "data");
    AppendU32LE(wav, data_bytes);
    if (samples != 0) {
        const auto old_size = wav.size();
        wav.resize(old_size + data_bytes);
        std::memcpy(wav.data() + old_size, pcm, data_bytes);
    }
    return wav;
}

std::string BuildLlmSpeechUrl(const config::LlmSpeechConfig& cfg) {
    std::string base = cfg.endpoint;
    while (!base.empty() && base.back() == '/') base.pop_back();
    constexpr std::string_view path = "/speechtotext/transcriptions:transcribe";
    if (base.find(path) == std::string::npos) base += path;
    return base + "?api-version=" + cfg.api_version;
}

bool IsLlmSpeechTargetLanguageSupported(std::string_view language) {
    static constexpr std::string_view supported[] = {
        "de", "en", "es", "fr", "it", "ja", "ko", "pt", "zh",
    };
    for (auto candidate : supported) {
        if (language == candidate) return true;
    }
    return false;
}

std::string BuildLlmSpeechDefinition(const polish::PolishContext& ctx) {
    nlohmann::json enhanced = {
        {"enabled", true},
        {"task", ctx.style == "translate" ? "translate" : "transcribe"},
        {"prompt", nlohmann::json::array({BuildPrompt(ctx)})},
    };
    if (ctx.style == "translate") {
        const std::string target =
            ctx.target_language.empty() ? "en" : ctx.target_language;
        if (!IsLlmSpeechTargetLanguageSupported(target)) {
            throw std::invalid_argument(
                "unsupported Azure LLM Speech target language: " + target);
        }
        enhanced["targetLanguage"] = target;
    }
    return nlohmann::json{{"enhancedMode", std::move(enhanced)}}.dump();
}

std::string ParseLlmSpeechText(const std::string& response_body) {
    auto j = nlohmann::json::parse(response_body);
    if (!j.contains("combinedPhrases") || !j["combinedPhrases"].is_array()) {
        return {};
    }
    std::string text;
    for (const auto& phrase : j["combinedPhrases"]) {
        if (!phrase.contains("text") || !phrase["text"].is_string()) continue;
        auto part = phrase["text"].get<std::string>();
        if (part.empty()) continue;
        if (!text.empty()) text += " ";
        text += part;
    }
    return text;
}

LlmSpeechBackend::LlmSpeechBackend(const config::LlmSpeechConfig& cfg)
    : cfg_(cfg) {
    if (cfg_.endpoint.empty()) {
        throw std::runtime_error("llm_speech: endpoint missing");
    }
    if (cfg_.key.empty()) {
        throw std::runtime_error("llm_speech: key missing");
    }
    spdlog::info("[llm_speech] configured Azure Speech endpoint include_context={}",
                 cfg_.include_context);
}

void LlmSpeechBackend::Transcribe(
    const int16_t* pcm, size_t samples,
    const polish::PolishContext& ctx,
    std::function<void(std::wstring_view, bool)> on_token) {

    if (!pcm || samples == 0) {
        spdlog::warn("[llm_speech] empty audio, nothing to transcribe");
        if (on_token) on_token(L"", true);
        return;
    }

    std::vector<uint8_t> wav = EncodeWavPcm16Mono(pcm, samples);
    std::string definition;
    try {
        definition = BuildLlmSpeechDefinition(ctx);
    } catch (const std::exception& e) {
        spdlog::error("[llm_speech] invalid request: {}", e.what());
        if (on_token) on_token(L"", true);
        return;
    }
    const std::string url = BuildLlmSpeechUrl(cfg_);

    spdlog::info("[llm_speech] POST Azure Speech audio={}KB task={}",
                 wav.size() / 1024,
                 ctx.style == "translate" ? "translate" : "transcribe");

    auto t0 = std::chrono::steady_clock::now();
    auto resp = cpr::Post(
        cpr::Url{url},
        cpr::Header{{"Ocp-Apim-Subscription-Key", cfg_.key}, {"Expect", ""}},
        cpr::Multipart{
            {"audio",
             cpr::Buffer{wav.begin(), wav.end(), cpr::fs::path{"audio.wav"}},
             "audio/wav"},
            {"definition", definition, "application/json"},
        },
        cpr::Timeout{120000});
    auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - t0).count();

    if (resp.status_code < 200 || resp.status_code >= 300 || resp.error) {
        std::string err = "llm_speech http " + std::to_string(resp.status_code);
        if (resp.error) err += ": " + resp.error.message;
        spdlog::error("[llm_speech] {} body_head={}", err, resp.text.substr(0, 500));
        if (on_token) on_token(L"", true);
        return;
    }

    std::string text;
    try {
        text = ParseLlmSpeechText(resp.text);
    } catch (const std::exception& e) {
        spdlog::error("[llm_speech] parse failed: {} body_head={}",
                      e.what(), resp.text.substr(0, 500));
        if (on_token) on_token(L"", true);
        return;
    }

    if (text.empty()) {
        spdlog::warn("[llm_speech] model returned empty text");
        if (on_token) on_token(L"", true);
        return;
    }

    spdlog::info("[llm_speech] done in {}ms ({} chars)", total_ms, text.size());
    if (on_token) {
        on_token(util::Utf8ToWide(text), false);
        on_token(L"", true);
    }
}

}  // namespace onekey::transcribe
