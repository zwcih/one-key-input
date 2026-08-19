#include "LlmSpeechBackend.h"
#include "../polish/TranslationPrompt.h"
#include "../net/HttpClient.h"
#include "../util/Strings.h"

#include <spdlog/spdlog.h>
#include <nlohmann/json.hpp>

#include <chrono>

namespace onekey::transcribe {

namespace {

// System prompt = transcription instruction + a polish ladder mirroring the
// STT+refine path (raw / tidy / formal). The audio is the input; the model
// transcribes then polishes in one shot.
constexpr const char* kSysCommon =
    "你是一个语音输入助手。用户提供一段录音（见音频附件）。"
    "请先把录音准确转写成文字，";

constexpr const char* kSysTidy =
    "然后整理成通顺的书面表达：去掉口头禅（嗯、啊、那个、然后这种）、"
    "修正明显口误、加合适的中英文标点，保留原意与语气，不要扩写或增加新内容。";

constexpr const char* kSysFormal =
    "然后改写成正式书面语：去除口语化表达、调整句序使其严谨、加合适的标点，"
    "保留原意，不增加新事实。";

constexpr const char* kSysRaw =
    "尽量逐字转写，只补必要的标点，不要润色、增删或改写内容。";

constexpr const char* kSysTail =
    "录音里夹杂的英文专有名词、产品名、代码符号、技术术语保持英文原样，不要翻译成中文。"
    "只输出最终文字，不要任何解释、前后缀或对录音内容的回答。";

std::string BuildPolishSystemPrompt(const std::string& mode,
                                    const polish::PolishContext& ctx) {
    std::string sys = kSysCommon;
    if (mode == "formal")      sys += kSysFormal;
    else if (mode == "raw")    sys += kSysRaw;
    else                        sys += kSysTidy;   // default / "tidy"
    sys += kSysTail;
    if (!ctx.surrounding_text.empty()) {
        sys += "\n\n";
        sys += util::WideToUtf8(ctx.surrounding_text);
    }
    return sys;
}

bool IsAzureFlavor(const std::string& provider, const std::string& endpoint) {
    return provider == "openai-azure" ||
           endpoint.find("openai.azure.com") != std::string::npos;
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
    for (size_t i = 0; i < samples; ++i) {
        AppendU16LE(wav, static_cast<uint16_t>(pcm[i]));
    }
    return wav;
}

std::string Base64Encode(const uint8_t* data, size_t n) {
    static constexpr char kTbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((n + 2) / 3) * 4);
    size_t i = 0;
    for (; i + 3 <= n; i += 3) {
        uint32_t x = (static_cast<uint32_t>(data[i]) << 16) |
                     (static_cast<uint32_t>(data[i + 1]) << 8) |
                     static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTbl[(x >> 18) & 0x3F]);
        out.push_back(kTbl[(x >> 12) & 0x3F]);
        out.push_back(kTbl[(x >> 6) & 0x3F]);
        out.push_back(kTbl[x & 0x3F]);
    }
    size_t rem = n - i;
    if (rem == 1) {
        uint32_t x = static_cast<uint32_t>(data[i]) << 16;
        out.push_back(kTbl[(x >> 18) & 0x3F]);
        out.push_back(kTbl[(x >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2) {
        uint32_t x = (static_cast<uint32_t>(data[i]) << 16) |
                     (static_cast<uint32_t>(data[i + 1]) << 8);
        out.push_back(kTbl[(x >> 18) & 0x3F]);
        out.push_back(kTbl[(x >> 12) & 0x3F]);
        out.push_back(kTbl[(x >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

LlmSpeechBackend::LlmSpeechBackend(const config::LlmSpeechConfig& cfg)
    : cfg_(cfg),
      azure_flavor_(IsAzureFlavor(cfg.provider, cfg.endpoint)) {
    spdlog::info("[llm_speech] configured provider={} deploy={} include_context={}",
                 cfg_.provider, cfg_.deployment, cfg_.include_context);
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

    // Build system + user (audio) messages. Translation mode borrows the same
    // structured translator prompt the STT path uses; the audio replaces the
    // transcript.
    const std::string& style = ctx.style.empty() ? std::string("tidy") : ctx.style;
    bool is_translate = (style == "translate");

    std::string system_prompt;
    if (is_translate) {
        polish::TranslationPromptInput tin;
        tin.target_language        = ctx.target_language.empty()
                                       ? std::string("en") : ctx.target_language;
        tin.source_language        = ctx.source_language;
        tin.detected_peer_language = ctx.detected_peer_language;
        tin.app_label              = ctx.focus_app;
        tin.scene_hint             = ctx.scene_hint;
        tin.recent_text            = ctx.recent_text;
        tin.user_typed             = ctx.user_typed;
        tin.vocab_hints            = ctx.vocab_hints;
        // raw_transcript intentionally left empty — the model reads the audio.
        system_prompt = polish::BuildSystemPrompt(tin, "tidy");
        system_prompt =
            "你是一个语音输入翻译助手。用户提供一段录音（见音频附件）。"
            "请先把录音准确转写，再按下述要求翻译。\n" + system_prompt;
    } else {
        system_prompt = BuildPolishSystemPrompt(style, ctx);
    }

    // Encode audio as base64 WAV for the input_audio content part.
    std::vector<uint8_t> wav = EncodeWavPcm16Mono(pcm, samples);
    std::string wav_b64 = Base64Encode(wav.data(), wav.size());

    nlohmann::json user_content = nlohmann::json::array({
        { {"type", "input_audio"},
          {"input_audio", { {"data", wav_b64}, {"format", "wav"} }} }
    });

    nlohmann::json body = {
        {"messages", nlohmann::json::array({
            { {"role", "system"}, {"content", system_prompt} },
            { {"role", "user"},   {"content", user_content} }
        })},
        {"modalities", nlohmann::json::array({"text"})},
        {"max_completion_tokens", cfg_.max_tokens},
    };
    if (!azure_flavor_) {
        body["model"] = cfg_.deployment;
    }

    // Resolve URL — same shape as OpenAIPolisher.
    std::string url;
    if (azure_flavor_) {
        std::string base = cfg_.endpoint;
        while (!base.empty() && base.back() == '/') base.pop_back();
        url = base + "/openai/deployments/" + cfg_.deployment +
              "/chat/completions?api-version=" + cfg_.api_version;
    } else {
        std::string base = cfg_.endpoint.empty()
                             ? std::string("https://api.openai.com") : cfg_.endpoint;
        while (!base.empty() && base.back() == '/') base.pop_back();
        if (base.find("/v1") == std::string::npos) base += "/v1";
        url = base + "/chat/completions";
    }

    cpr::Header headers{
        {"Content-Type", "application/json"},
        {"Expect", ""},
    };
    if (azure_flavor_) {
        headers["api-key"] = cfg_.key;
    } else if (!cfg_.key.empty()) {
        headers["Authorization"] = "Bearer " + cfg_.key;
    }

    spdlog::info("[llm_speech] POST {} audio={}KB style={}",
                 url, wav.size() / 1024, style);

    auto t0 = std::chrono::steady_clock::now();
    // Non-streaming: one request, whole utterance back. Reuse the streaming
    // transport but accumulate the body ourselves (simpler than a second
    // client path) — audio requests can be large so allow a generous timeout.
    std::string resp_body;
    auto on_chunk = [&](std::string_view data) -> bool {
        resp_body.append(data.data(), data.size());
        return true;
    };
    auto resp = net::PostJsonStream(url, headers, body.dump(), on_chunk, 120000);
    auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - t0).count();

    if (!resp.ok()) {
        std::string err = "llm_speech http " + std::to_string(resp.status);
        if (!resp.error_msg.empty()) err += ": " + resp.error_msg;
        spdlog::error("[llm_speech] {} body_head={}", err, resp_body.substr(0, 500));
        if (on_token) on_token(L"", true);
        return;
    }

    // Parse non-streaming chat completion: choices[0].message.content.
    std::string text;
    try {
        auto j = nlohmann::json::parse(resp_body);
        if (j.contains("choices") && j["choices"].is_array() &&
            !j["choices"].empty()) {
            const auto& msg = j["choices"][0]["message"];
            if (msg.contains("content") && msg["content"].is_string()) {
                text = msg["content"].get<std::string>();
            }
        }
    } catch (const std::exception& e) {
        spdlog::error("[llm_speech] parse failed: {} body_head={}",
                      e.what(), resp_body.substr(0, 500));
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
