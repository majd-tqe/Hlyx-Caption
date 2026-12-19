/*
 * Hlyx Caption — original project source
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Hlyx Caption Contributors
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace HudTextFixLogic {

struct Rgb {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;

    bool operator==(const Rgb& other) const {
        return r == other.r && g == other.g && b == other.b;
    }
    bool operator!=(const Rgb& other) const { return !(*this == other); }
};

struct StyledSegment {
    std::string text;
    Rgb color;
};

struct SuppressionGate {
    bool enabled = false;
    bool validText = false;
    bool supportedEffect = false;
    bool glyphCoverage = false;
    bool replacementPrepared = false;
};

// Strict UTF-8 checks. Invalid, overlong, surrogate, and truncated sequences
// are rejected so malformed localized data always takes the engine path.
bool IsValidBmpUtf8(const std::string& text);
bool ContainsArabicUtf8(const std::string& text);
bool IsValidUtf8(const std::string& text);
// Preserve verified NoVR heart states and one/two wrist-pocket slots, allowing
// ASCII whitespace. Not a general punctuation/font detector: exact symbol-only
// prose matching these encodings also stays with the engine; unknown icons do not.
bool IsNoVrIconStream(const std::string& text);
bool IsSupportedEffect(int effect);
int ComputeFadeAlpha(int effect, float elapsed, float fadeIn, float fadeStart, float fadeOut);
Rgb ComputeUniformColor(uint32_t color, int fadeAlpha);
double ObservationLease(double interval);
bool IsObservationLive(double now, double observedAt, double interval);

// Split at LF without reordering or rewriting any line. Empty and trailing
// lines are retained to preserve engine line spacing.
std::vector<std::string> SplitLinesPreservingOrder(const std::string& text);
bool CountUtf16CodeUnits(const std::string& text, size_t& count);

// Compute the exact per-character color sweep used by this verified effect-2
// path. game_text Fade In Time is the per-character step; FX Time is the color
// transition duration. characterIndex advances in logical UTF-16 order
// (newlines are handled by the caller and do not consume a per-character step).
bool BuildEffect2Segments(const std::string& line,
                          float elapsed,
                          float characterStep,
                          float fxTime,
                          float fadeStart,
                          int fadeAlpha,
                          uint32_t color1,
                          uint32_t color2,
                          size_t& characterIndex,
                          std::vector<StyledSegment>& outSegments);

int ComputeEffect2FadeAlpha(float elapsed, float fadeStart, float fadeOutTime);
bool ShouldSuppress(const SuppressionGate& gate);

// Pattern bytes use -1 for a wildcard. The scanner is deliberately generic so
// signature cardinality and fail-closed policy can be tested without a game.
std::vector<int> ParseSignature(const std::string& signature);
size_t CountPatternMatches(const uint8_t* data, size_t dataSize,
                           const std::vector<int>& pattern);
bool AcceptExactlyOneMatch(size_t matchCount);

} // namespace HudTextFixLogic

// Snapshot captured at the localized game_text boundary. The identity is an
// opaque object address used only as a renderer state key; no later dereference
// is performed from the render thread.
struct HudTextMessage {
    bool tutorial = false;
    bool hasBox = false;
    float boxSize = 0.0f;
    uint32_t boxColor = 0;
    int viewportWidth = 0, viewportHeight = 0;
    uintptr_t identity = 0;
    std::string token;
    std::string localizedText;
    int effect = -1;
    float x = 0.0f;
    float y = 0.0f;
    float fadeIn = 0.0f;
    float fadeOut = 0.0f;
    float holdTime = 0.0f;
    float fxTime = 0.0f;
    float elapsed = 0.0f;
    int fontHeight = 0;
    uint32_t color1 = 0;
    uint32_t color2 = 0;
};
