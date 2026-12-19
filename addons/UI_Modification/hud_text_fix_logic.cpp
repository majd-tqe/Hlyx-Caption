/*
 * Hlyx Caption — original project source
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Hlyx Caption Contributors
 */

#include "hud_text_fix_logic.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace HudTextFixLogic {
namespace {

struct CodePoint {
    uint32_t value = 0;
    size_t byteStart = 0;
    size_t byteLength = 0;
};

bool DecodeUtf8(const std::string& text, std::vector<CodePoint>& out) {
    out.clear();
    size_t i = 0;
    while (i < text.size()) {
        const size_t start = i;
        const uint8_t lead = static_cast<uint8_t>(text[i]);
        uint32_t cp = 0;
        size_t length = 0;

        if (lead <= 0x7F) {
            cp = lead;
            length = 1;
        } else if (lead >= 0xC2 && lead <= 0xDF) {
            cp = lead & 0x1F;
            length = 2;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            cp = lead & 0x0F;
            length = 3;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            cp = lead & 0x07;
            length = 4;
        } else {
            return false;
        }

        if (length > text.size() - i) return false;
        for (size_t n = 1; n < length; ++n) {
            const uint8_t trail = static_cast<uint8_t>(text[i + n]);
            if ((trail & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (trail & 0x3F);
        }

        // Reject overlong encodings, UTF-16 surrogates, and values beyond
        // Unicode. The lead-byte constraints above already reject the most
        // common overlong forms; these checks make the rule explicit.
        if ((length == 2 && cp < 0x80) ||
            (length == 3 && cp < 0x800) ||
            (length == 4 && cp < 0x10000) ||
            cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            return false;
        }

        out.push_back({ cp, start, length });
        i += length;
    }
    return true;
}

Rgb UnpackRgb(uint32_t packed) {
    return {
        static_cast<uint8_t>(packed & 0xFF),
        static_cast<uint8_t>((packed >> 8) & 0xFF),
        static_cast<uint8_t>((packed >> 16) & 0xFF)
    };
}

Rgb Blend(const Rgb& base, const Rgb& alternate, int alternateWeight) {
    const int baseWeight = 255 - alternateWeight;
    auto channel = [&](uint8_t b, uint8_t a) {
        return static_cast<uint8_t>((alternateWeight * a + baseWeight * b) >> 8);
    };
    return { channel(base.r, alternate.r),
             channel(base.g, alternate.g),
             channel(base.b, alternate.b) };
}

Rgb Effect2Color(const Rgb& base, const Rgb& alternate,
                  float elapsed, float fxTime, float characterPhaseStart,
                  float fadeStart, int fadeAlpha) {
    if (characterPhaseStart > elapsed) return { 0, 0, 0 };

    if (elapsed > fadeStart) {
        // In the engine's effect-2 fade branch color2 is zeroed and the
        // per-character RGB is attenuated by the same alpha as the draw call.
        return Blend(base, Rgb{ 0, 0, 0 }, fadeAlpha);
    }

    const float timeSinceCharacterPhase = elapsed - characterPhaseStart;
    if (timeSinceCharacterPhase > fxTime) return Blend(base, { 0, 0, 0 }, 0);

    float weight = fxTime > 0.0f ? 254.5f - (timeSinceCharacterPhase / fxTime) * 255.0f : 0.0f;
    int integerWeight = static_cast<int>(weight); // matches cvttss2si
    integerWeight = std::max(0, std::min(255, integerWeight));
    return Blend(base, alternate, integerWeight);
}

} // namespace

bool IsValidBmpUtf8(const std::string& text) {
    std::vector<CodePoint> codePoints;
    if (!DecodeUtf8(text, codePoints)) return false;
    return std::none_of(codePoints.begin(), codePoints.end(),
        [](const CodePoint& cp) { return cp.value > 0xFFFF; });
}

bool ContainsArabicUtf8(const std::string& text) {
    std::vector<CodePoint> codePoints;
    if (!DecodeUtf8(text, codePoints)) return false;
    for (const CodePoint& cp : codePoints) {
        const uint32_t c = cp.value;
        if ((c >= 0x0600 && c <= 0x06FF) ||
            (c >= 0x0750 && c <= 0x077F) ||
            (c >= 0x0870 && c <= 0x089F) ||
            (c >= 0x08A0 && c <= 0x08FF) ||
            (c >= 0xFB50 && c <= 0xFDFF) ||
            (c >= 0xFE70 && c <= 0xFEFF) ||
            (c >= 0x1EE00 && c <= 0x1EEFF)) {
            return true;
        }
    }
    return false;
}

bool IsValidUtf8(const std::string& text) {
    std::vector<CodePoint> points;
    return !text.empty() && DecodeUtf8(text, points);
}

bool IsNoVrIconStream(const std::string& text) {
    std::vector<CodePoint> points;
    if (!DecodeUtf8(text, points)) return false;
    std::string symbols;
    size_t slots = 0;
    bool wristPockets = true;
    for (const CodePoint& cp : points) {
        // No locale-dependent isspace and no stripping of arbitrary Unicode
        // formatting characters or punctuation from actual prose.
        if (cp.value == ' ' || (cp.value >= '\t' && cp.value <= '\r')) continue;
        if (++slots > 3) return false;
        symbols.append(text, cp.byteStart, cp.byteLength);
        switch (cp.value) {
        case '$': case '^': case '*': case '<': case '>': case '\'': case '|': case '~':
            break;
        default:
            wristPockets = false;
        }
    }
    // An empty/whitespace-only update clears empty pocket slots/heart backgrounds.
    if (slots == 0 || (wristPockets && slots <= 2)) return true;

    // Exact states from hudhearts.lua, not every combination of this alphabet.
    // Explicit UTF-8 bytes avoid depending on the compiler source code page.
    static const char* const hearts[] = {
        "{{{", "{{}", "{{\xC2\xA7", "{{\xC2\xB0", "{{", "{}",
        "{\xC2\xA7", "{\xC2\xB0", "{", "}", "\xC2\xA7", "\xC2\xB0",
        "\xC2\xB4\xC2\xB4`", "\xC2\xB4\xC2\xB4\xC2\xB3",
        "\xC2\xB4\xC2\xB4\xC2\xB2", "\xC2\xB4\xC2\xB4{",
        "\xC2\xB4`{", "\xC2\xB4\xC2\xB3{", "\xC2\xB4\xC2\xB2{",
        "\xC2\xB4{{", "`{{", "\xC2\xB3{{", "\xC2\xB2{{"
    };
    for (const char* state : hearts) {
        if (symbols == state) return true;
    }
    return false;
}

bool IsSupportedEffect(int effect) { return effect >= 0 && effect <= 2; }

int ComputeFadeAlpha(int effect, float elapsed, float fadeIn, float fadeStart, float fadeOut) {
    if (!IsSupportedEffect(effect)) return 255;
    if (effect != 2 && elapsed < fadeIn && fadeIn > 0.0f)
        return std::max(0, std::min(255, static_cast<int>((fadeIn - elapsed) / fadeIn * 255.0f)));
    if (effect != 2 && elapsed > fadeStart && fadeOut <= 0.0f) return 255;
    return ComputeEffect2FadeAlpha(elapsed, fadeStart, fadeOut);
}

Rgb ComputeUniformColor(uint32_t color, int fadeAlpha) {
    return Blend(UnpackRgb(color), { 0, 0, 0 }, std::max(0, std::min(255, fadeAlpha)));
}

double ObservationLease(double interval) {
    // Accommodate engine/Present cadence differences, but never retain a HUD
    // snapshot for its advertised hold time after the engine stops drawing it.
    return std::max(0.05, std::min(0.25, interval * 2.0));
}

bool IsObservationLive(double now, double observedAt, double interval) {
    return now >= observedAt && now - observedAt <= ObservationLease(interval);
}

std::vector<std::string> SplitLinesPreservingOrder(const std::string& text) {
    std::vector<std::string> lines;
    size_t start = 0;
    for (;;) {
        const size_t newline = text.find('\n', start);
        if (newline == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, newline - start));
        start = newline + 1;
    }
    return lines;
}

bool CountUtf16CodeUnits(const std::string& text, size_t& count) {
    std::vector<CodePoint> codePoints;
    if (!DecodeUtf8(text, codePoints)) return false;
    count = 0;
    for (const CodePoint& cp : codePoints)
        count += cp.value > 0xFFFF ? 2 : 1;
    return true;
}

bool BuildEffect2Segments(const std::string& line,
                          float elapsed,
                          float characterStep,
                          float fxTime,
                          float fadeStart,
                          int fadeAlpha,
                          uint32_t color1,
                          uint32_t color2,
                          size_t& characterIndex,
                          std::vector<StyledSegment>& outSegments) {
    outSegments.clear();
    std::vector<CodePoint> codePoints;
    if (!DecodeUtf8(line, codePoints) ||
        !std::isfinite(elapsed) || !std::isfinite(characterStep) ||
        !std::isfinite(fxTime) || !std::isfinite(fadeStart) ||
        characterStep < 0.0f || fxTime < 0.0f) {
        return false;
    }

    const Rgb base = UnpackRgb(color1);
    const Rgb alternate = UnpackRgb(color2);
    fadeAlpha = std::max(0, std::min(255, fadeAlpha));
    float characterPhaseStart = 0.0f;
    for (size_t i = 0; i < characterIndex; ++i) characterPhaseStart += characterStep;

    for (const CodePoint& cp : codePoints) {
        // Effect 2 colors individual UTF-16 units. A supplementary character
        // needs two different colors on one shaped scalar: fail open rather
        // than inventing a surrogate-pair color policy.
        if (cp.value > 0xFFFF || cp.value == '\n') return false;
        // In game_text effect 2, the engine draws every character. Fade In
        // staggers a per-character color transition; FX Time controls how
        // long that character returns from color2 to color1.
        characterPhaseStart += characterStep; // Engine accumulates float additions, not multiplication.
        if (!std::isfinite(characterPhaseStart)) return false;
        const Rgb color = Effect2Color(base, alternate, elapsed, fxTime,
                                       characterPhaseStart, fadeStart, fadeAlpha);
        const std::string piece = line.substr(cp.byteStart, cp.byteLength);
        if (!outSegments.empty() && outSegments.back().color == color) {
            outSegments.back().text += piece;
        } else {
            outSegments.push_back({ piece, color });
        }
        ++characterIndex;
    }
    return true;
}

int ComputeEffect2FadeAlpha(float elapsed, float fadeStart, float fadeOutTime) {
    if (!std::isfinite(elapsed) || !std::isfinite(fadeStart) ||
        !std::isfinite(fadeOutTime) || elapsed <= fadeStart || fadeOutTime <= 0.0f) {
        return 0;
    }
    const float fraction = ((elapsed - fadeStart) / fadeOutTime) * 255.0f;
    if (fraction >= 255.0f) return 255;
    if (fraction <= 0.0f) return 0;
    return static_cast<int>(fraction); // matches cvttss2si
}

bool ShouldSuppress(const SuppressionGate& gate) {
    return gate.enabled && gate.validText && gate.supportedEffect &&
           gate.glyphCoverage && gate.replacementPrepared;
}

std::vector<int> ParseSignature(const std::string& signature) {
    std::vector<int> result;
    size_t i = 0;
    while (i < signature.size()) {
        while (i < signature.size() && (signature[i] == ' ' || signature[i] == '\t')) ++i;
        if (i == signature.size()) break;

        const size_t start = i;
        while (i < signature.size() && signature[i] != ' ' && signature[i] != '\t') ++i;
        const std::string token = signature.substr(start, i - start);
        if (token == "?" || token == "??") {
            result.push_back(-1);
            continue;
        }
        if (token.size() != 2) return {};
        char* end = nullptr;
        const long value = std::strtol(token.c_str(), &end, 16);
        if (!end || *end != '\0' || value < 0 || value > 0xFF) return {};
        result.push_back(static_cast<int>(value));
    }
    return result;
}

size_t CountPatternMatches(const uint8_t* data, size_t dataSize,
                           const std::vector<int>& pattern) {
    if (!data || pattern.empty() || pattern.size() > dataSize) return 0;
    size_t matches = 0;
    for (size_t i = 0; i <= dataSize - pattern.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < pattern.size(); ++j) {
            if (pattern[j] != -1 && data[i + j] != static_cast<uint8_t>(pattern[j])) {
                match = false;
                break;
            }
        }
        if (match) ++matches;
    }
    return matches;
}

bool AcceptExactlyOneMatch(size_t matchCount) {
    return matchCount == 1;
}

} // namespace HudTextFixLogic
